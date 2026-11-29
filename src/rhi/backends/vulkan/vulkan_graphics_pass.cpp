#include "rhi/backends/vulkan/vulkan_graphics_pass.h"

#include "core/memory/cpu_allocator.h"
#include "rhi/backends/vulkan/vulkan_bindless.h"
#include "rhi/backends/vulkan/vulkan_original_geometry_content.h"
#include "rhi/backends/vulkan/vulkan_runtime.h"
#include "rhi/frontend/bindless/bindless_graphics_binding.h"
#include "rhi/frontend/bindless/bindless_shader_package.h"
#include "rhi/frontend/bindless/bindless_snapshot.h"
#include "rhi/frontend/command/command_arguments.h"
#include "rhi/frontend/command/command_draw_validation.h"
#include "rhi/frontend/command/compatible_pipeline_binding.h"
#include "rhi/frontend/command/render_pass_sections.h"
#include "rhi/frontend/descriptor/descriptor_bound_descriptor_slots.h"
#include "rhi/frontend/descriptor/descriptor_resource_validation.h"
#include "rhi/frontend/descriptor/descriptor_set_validation.h"
#include "rhi/frontend/model/command_recording_state.h"
#include "rhi/frontend/model/indirect_sequence_range.h"
#include "rhi/frontend/pipeline/pipeline_state_copy.h"
#include "rhi/gpu_bindless.h"
#include "rhi/gpu_extensions.h"
#include "rhi/gpu_pipeline.h"
#include "rhi/semantics/bindless_pipeline_interface.h"
#include "rhi/semantics/native_command_lowering.h"
#include "rhi/semantics/push_constant_validation_values.h"
#include "rhi/semantics/vertex_input_validation.h"
#include "rhi/semantics/viewport_scissor_validation.h"

#include <array>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <utility>

namespace arp::rhi_vulkan {

namespace {

// Explicit diagnostic recording only: fixed storage, no per-command logging or
// allocation. Totals are inclusive; draw substeps must not be added to draw.
class VulkanGraphicsCpuDiagnostic final {
public:
    enum Operation {
        Pipeline,
        Vertex,
        Index,
        Descriptor,
        Push,
        Draw,
        Bindings,
        IndexRange,
        VertexRange,
        RetainIndex,
        NativeDraw,
        Count
    };

    class Scope final {
    public:
        Scope(VulkanGraphicsCpuDiagnostic& owner, Operation operation)
            : owner_(owner.enabled_ ? &owner : nullptr), operation_(operation)
        {
            if (owner_)
                started_ = Clock::now();
        }

        ~Scope()
        {
            if (!owner_)
                return;
            const double ms =
                std::chrono::duration<double, std::milli>(Clock::now() - started_).count();
            auto& value = owner_->values_[operation_];
            ++value.calls;
            value.total += ms;
            value.maximum = std::max(value.maximum, ms);
        }

        Scope(const Scope&) = delete;
        Scope& operator=(const Scope&) = delete;

    private:
        using Clock = std::chrono::steady_clock;
        VulkanGraphicsCpuDiagnostic* owner_;
        Operation operation_;
        Clock::time_point started_;
    };

    void countDescriptorSlot(std::uint32_t slot)
    {
        if (enabled_)
            ++descriptorSlots_[std::min<std::size_t>(slot, descriptorSlots_.size() - 1u)];
    }

    void report(std::string_view label) const
    {
        if (!enabled_)
            return;
        static constexpr std::array names{"pipeline",
            "vertex",
            "index",
            "descriptor",
            "push",
            "draw",
            "draw-bindings",
            "draw-index-range",
            "draw-vertex-range",
            "draw-retain-index",
            "draw-native"};
        // One write per pass. cerr's unitbuf would flush every field and turn
        // diagnostic formatting into a large apparent pass-recording cost.
        std::array<char, 4096> text;
        auto written = std::snprintf(text.data(),
            text.size(),
            "[vulkan-graphics-cpu] pass=%.*s",
            int(std::min(label.size(), std::size_t{256})),
            label.data());
        if (written < 0 || std::size_t(written) >= text.size())
            return;
        auto used = std::size_t(written);
        for (std::size_t i = 0; i < values_.size(); ++i) {
            written = std::snprintf(text.data() + used,
                text.size() - used,
                " %s=%g,%llu,%g",
                names[i],
                values_[i].total,
                static_cast<unsigned long long>(values_[i].calls),
                values_[i].maximum);
            if (written < 0 || std::size_t(written) >= text.size() - used)
                return;
            used += std::size_t(written);
        }
        written = std::snprintf(text.data() + used,
            text.size() - used,
            " descriptor-slots=%u,%u,%u,%u\n",
            descriptorSlots_[0],
            descriptorSlots_[1],
            descriptorSlots_[2],
            descriptorSlots_[3]);
        if (written < 0 || std::size_t(written) >= text.size() - used)
            return;
        used += std::size_t(written);
        std::fwrite(text.data(), 1, used, stderr);
    }

private:
    struct Value {
        double total = 0, maximum = 0;
        std::uint64_t calls = 0;
    };

    inline static const bool enabled_ = std::getenv("ARP_VULKAN_RECORD_CPU_DIAG") != nullptr;
    std::array<Value, Count> values_{};
    std::array<std::uint32_t, 4> descriptorSlots_{}; // Slots 0, 1, 2, and all others.
};

rhi::CommandValidationResult commandOk(std::uint32_t count)
{
    return arp::rhi::CommandValidationResult::recorded(count);
}

class VulkanRhiRenderPassEncoder final : public rhi::RenderPassEncoder,
                                         public rhi::CompatiblePipelineBinding,
                                         public rhi::BindlessPassExtension,
                                         public rhi::RenderPassSections {
public:
    VulkanRhiRenderPassEncoder(std::uint32_t& commandCount,
        rhi::RecordingLifecycle& active,
        std::uint64_t recordingIdentity,
        bool indirectFirstInstanceEnabled,
        rhi::BindlessIndirectDeclarations& indirectAccesses,
        const rhi::RenderPassDesc& passDesc,
        std::shared_ptr<VulkanRhiNativeCommandPayload> nativePayload,
        std::shared_ptr<VulkanRhiResourceRegistry> resourceRegistry,
        const rhi::semantics::NativeBackendCapabilityContract* capabilityContract,
        bool bindlessExecutable,
        std::shared_ptr<const rhi::RenderPassArguments> originalPass = {},
        std::optional<std::uint32_t> maxVertexBufferSlots = {})
        : commandCount_(commandCount), active_(active), boundDescriptors_(active),
          recordingIdentity_(recordingIdentity),
          indirectFirstInstanceEnabled_(indirectFirstInstanceEnabled),
          indirectAccesses_(indirectAccesses),
          passDesc_(
              originalPass ? rhi::RenderPassDesc{} : rhi::RenderPassStateCopy::copy(passDesc)),
          originalPass_(std::move(originalPass)), nativePayload_(std::move(nativePayload)),
          resourceRegistry_(std::move(resourceRegistry)), capabilityContract_(capabilityContract),
          bindlessExecutable_(bindlessExecutable)
    {
        if (nativePayload_ && nativePayload_->runtime())
            vertexBindings_.resize(rhi::VertexInputValidation::bindingCapacity(maxVertexBufferSlots,
                nativePayload_->runtime()->nativeLimits().maxVertexInputBindings));
    }

    std::uint64_t recordingIdentity() const noexcept override { return recordingIdentity_; }

    const char* activate(std::shared_ptr<VulkanRhiNativeCommandPayload> payload,
        VulkanRhiColdFailure failure) noexcept
    {
        if (!originalPass_ || nativePayload_ || !payload || !payload->hasOrdinaryAttachments())
            return "RHI-ORDINARY-ATTACHMENT-RECORDING-WRAPPER";
        nativePayload_ = std::move(payload);
        failure_ = failure;
        return nullptr;
    }

    VulkanRhiColdRenderPassObservation coldObservation() const noexcept
    {
        return originalPass_ && !nativePayload_
            ? VulkanRhiColdRenderPassObservation{this, originalPass_.get(), &passDescriptor()}
            : VulkanRhiColdRenderPassObservation{};
    }

    void* queryInterface(std::string_view extension) noexcept override
    {
        if (extension == rhi::RenderPassSections::extension && sectionBudget_.count)
            return static_cast<rhi::RenderPassSections*>(this);
        if (extension == CompatiblePipelineBinding::extension)
            return static_cast<CompatiblePipelineBinding*>(this);
        return bindlessExecutable_ && extension == rhi::kExtensionBindlessCross
            ? static_cast<rhi::BindlessPassExtension*>(this)
            : nullptr;
    }

    rhi::Status prepareSections(const rhi::RenderPassSectionBudget& budget,
        std::optional<std::uint32_t> vertexSlots,
        const core::MutationJournal* passJournal)
    {
        sectionBudget_ = budget;
        sectionVertexSlots_ = vertexSlots;
        retireCompletedVulkanRhiSubmittedCommands(*nativePayload_->runtime());
        for (std::size_t i = 0; i < sectionBudget_.count; ++i) {
            core::pmr::String diagnostics;
            sections_[i] = nativePayload_->createGraphicsSection(budget.ownersPerSection,
                budget.indexObservationsPerSection,
                passJournal,
                diagnostics);
            if (!sections_[i])
                return rhi::Status::failure(diagnostics);
        }
        return rhi::Status::success();
    }

    rhi::Status recordSection(
        std::uint32_t index, rhi::RenderPassSections::Record callback, void* data) override
    {
        if (index >= sectionBudget_.count || !callback || sectionStarted_[index])
            return rhi::Status::failure("RHI-GRAPHICS-SECTION-RECORD-STATE");
        sectionStarted_[index] = true;
        auto& count = sectionCommands_[index];
        rhi::RecordingLifecycle lifecycle;
        if (const auto status = active_.initializeGraphicsSection(
                lifecycle, count, sectionBudget_.commandsPerSection);
            !status)
            return status;
        rhi::BindlessIndirectDeclarations indirect(0u);
        VulkanRhiRenderPassEncoder child(count,
            lifecycle,
            recordingIdentity_,
            false,
            indirect,
            passDesc_,
            sections_[index],
            resourceRegistry_,
            capabilityContract_,
            false,
            {},
            sectionVertexSlots_);
        child.sectionChild_ = true;
        callback(child, data);
        if (!child.sectionFailure_)
            return child.sectionFailure_;
        core::pmr::String diagnostics;
        if (!sections_[index]->sealGraphicsSection(diagnostics))
            return rhi::Status::failure(diagnostics);
        sectionSealed_[index] = true;
        return rhi::Status::success();
    }

    rhi::Status executeSections() override
    {
        if (const auto status = active_.validate(); !status)
            return status;
        if (!sectionBudget_.count || sectionsExecuted_)
            return rhi::Status::failure("RHI-GRAPHICS-SECTIONS-EXECUTE-STATE");
        std::uint64_t commands = 0u;
        for (std::size_t i = 0; i < sectionBudget_.count; ++i) {
            if (!sectionSealed_[i])
                return rhi::Status::failure("RHI-GRAPHICS-SECTION-NOT-SEALED");
            commands += sectionCommands_[i];
        }
        if (commands >= UINT32_MAX)
            return rhi::Status::failure("RHI-RECORDING-COMMAND-COUNT-OVERFLOW");
        if (const auto capacity =
                active_.commandCapacity(static_cast<std::uint32_t>(commands) + 1u);
            !capacity)
            return capacity;
        core::pmr::String diagnostics;
        if (!nativePayload_->executeGraphicsSections(
                sections_.data(), sectionBudget_.count, diagnostics))
            return rhi::Status::failure(diagnostics);
        commandCount_ += static_cast<std::uint32_t>(commands);
        sectionsExecuted_ = true;
        return rhi::Status::success();
    }

    rhi::CommandValidationResult setPipeline(const rhi::RenderPipeline& pipeline) override
    {
        return switchPipeline(pipeline, nullptr);
    }

    rhi::CommandValidationResult bindCompatiblePipeline(
        const rhi::RenderPipeline& pipeline, bool& preserved) override
    {
        preserved = false;
        return switchPipeline(pipeline, &preserved);
    }

    rhi::CommandValidationResult switchPipeline(
        const rhi::RenderPipeline& pipeline, bool* preserved)
    {
        VulkanGraphicsCpuDiagnostic::Scope cpu(
            cpuDiagnostic_, VulkanGraphicsCpuDiagnostic::Pipeline);
        if (const auto status = graphicsAvailability(); !status)
            return commandFail(status, commandCount_);
        if (originalPass_)
            return originalCommand(rhi::CommandUsageKind::BindGraphicsPipeline,
                rhi::CommandScalarArguments::None{},
                &pipeline);
        if (boundSnapshot_) {
            return commandFail("RHI-BINDLESS-PIPELINE-CHANGE-AFTER-SNAPSHOT", commandCount_);
        }
        if (pipeline.nativeHandleExposedToUpperLayer()) {
            return commandFail("Vulkan RHI render pipeline exposed native handle", 0);
        }
        if (!nativePayload_) {
            return commandFail("RHI-VULKAN-NATIVE-RENDER-PASS-PAYLOAD-MISSING", 0);
        }
        const auto authorization = pipeline.bindlessAuthorization();
        if (authorization && !authorization->current(authorization))
            return commandFail("RHI-BINDLESS-PIPELINE-AUTHORIZATION-STALE", 0);
        if (authorization
            && (!bindlessExecutable_
                || authorization->plan().execution != rhi::BindlessExecution::Native
                || !authorization->plan().executable)) {
            return commandFail("RHI-VULKAN-BINDLESS-PIPELINE-AUTHORIZATION-INVALID", commandCount_);
        }
        if (!authorization && !pipeline.shaderReflection().bindlessContractVersion.empty()) {
            return commandFail("RHI-BINDLESS-RECORD-AUTHORIZATION-INVALID", commandCount_);
        }
        std::shared_ptr<const core::pmr::Vector<rhi::VertexBufferLayoutDesc>> vertexBuffers;
        std::shared_ptr<const rhi::VertexInputConsumptionContract> vertexInput;
        if (const auto* id = vulkanRhiRenderPassPipelineDiagnostic(
                pipeline, passDescriptor(), subpassIndex_, vertexBuffers, vertexInput))
            return commandFail(id, commandCount_);
        const auto candidate = vulkanRhiNativePayload(pipeline);
        if (!candidate)
            return commandFail("RHI-VULKAN-NATIVE-PIPELINE-PAYLOAD-MISSING", commandCount_);
        if (const auto* id = nativePayload_->graphicsPipelineBindingDiagnostic(*candidate))
            return commandFail(id, commandCount_);
        // The indexed report owns strings/vectors. Prepare its copy before any
        // irreversible native bind; ordinary pipelines never copy it.
        std::optional<rhi::PipelineValidationReport> candidateReport;
        if (authorization) {
            candidateReport.emplace(pipeline.validationReport());
            std::pmr::string retentionDiagnostic;
            if (!nativePayload_->retainIndexedPipeline(authorization, retentionDiagnostic))
                return commandFail(retentionDiagnostic, 0);
        }
        if (const auto* id = nativePayload_->retainResource(candidate))
            return commandFail(id, commandCount_);
        std::pmr::string diagnostics;
        if (!nativePayload_->recordGraphicsPipelineBind(*candidate, diagnostics)) {
            return commandFail(diagnostics.empty()
                    ? "Vulkan RHI native graphics bind requires a native pipeline"
                    : diagnostics,
                0);
        }
        const auto* layout = pipeline.layout();
        const bool keepSets = preserved && !authorization && !activeAuthorization_ && layout
            && nativeBindingLayout_.get() == layout
            && active_.validationMode() == rhi::CommandValidationMode::Runtime
            && boundDescriptors_.preserveSetsForPipeline();
        if (authorization || nativeBindingLayout_.get() != layout) {
            nativeSetBindings_ = {};
        }
        nativeBindingLayout_ = !authorization && layout
            ? core::LifetimeObserver<const rhi::PipelineLayout>{layout, layout->lifetimeTicket()}
            : core::LifetimeObserver<const rhi::PipelineLayout>{};
        pipelineLayout_ = layout;
        shaderReflection_ = &pipeline.shaderReflection();
        pushBinding_ = pipeline.pushConstantBinding();
        nativeRenderPipeline_ = candidate;
        indirectAccesses_.clear();
        activeAuthorization_ = authorization;
        activePipeline_ = &pipeline;
        vertexBuffers_ = std::move(vertexBuffers);
        vertexInput_ = std::move(vertexInput);
        pipelineBound_ = true;
        if (!keepSets)
            boundDescriptors_.resetBindings();
        if (preserved)
            *preserved = keepSets;
        if (authorization)
            activePipelineReport_ = std::move(*candidateReport);
        return commandOk(++commandCount_);
    }

    rhi::CommandValidationResult bindPreparedGraphicsBinding(
        std::shared_ptr<const rhi::BindlessPreparedGraphicsBinding> binding,
        const rhi::BindlessAccessDeclarations& accesses) override
    {
        if (const auto status = graphicsAvailability(); !status)
            return commandFail(status, commandCount_);
        if (originalPass_)
            return rejectOriginal();
        if (!binding || !binding->originalFactoryOwnerMatches(binding)
            || !isVulkanPreparedGraphicsBinding(*binding))
            return commandFail("RHI-BINDLESS-PREPARED-GRAPHICS-PAYLOAD-MISMATCH", commandCount_);
        if (!activePipeline_ || binding->owners()->desc().pipeline.get() != activePipeline_)
            return commandFail("RHI-BINDLESS-PREPARED-GRAPHICS-PIPELINE-MISMATCH", commandCount_);
        const rhi::DescriptorSet* descriptors = nullptr;
        const auto valid = binding->descriptorForRecord(*activePipeline_, accesses, descriptors);
        if (!valid.success)
            return commandFail(valid.diagnostics, commandCount_);
        if (!nativePayload_ || !nativePayload_->canRetainPreparedBinding(binding))
            return commandFail("RHI-BINDLESS-PREPARED-GRAPHICS-COMMAND-BUDGET", commandCount_);
        const auto& desc = binding->owners()->desc();
        const auto result =
            bindSnapshotImpl(desc.snapshot, desc.plan, desc.generation, accesses, descriptors);
        if (!result.ok())
            return result;
        core::pmr::String diagnostic;
        if (!nativePayload_->retainPreparedBinding(binding, diagnostic))
            return commandFail(diagnostic, commandCount_);
        return result;
    }

    rhi::CommandValidationResult bindSnapshot(std::shared_ptr<const rhi::BindlessSnapshot> snapshot,
        const rhi::BindlessLoweringPlan& selected,
        std::uint64_t generation,
        const rhi::BindlessAccessDeclarations& accesses) override
    {
        return bindSnapshotImpl(std::move(snapshot), selected, generation, accesses, nullptr);
    }

private:
    rhi::CommandValidationResult bindSnapshotImpl(
        std::shared_ptr<const rhi::BindlessSnapshot> snapshot,
        const rhi::BindlessLoweringPlan& selected,
        std::uint64_t generation,
        const rhi::BindlessAccessDeclarations& accesses,
        const rhi::DescriptorSet* descriptors)
    {
        if (const auto status = graphicsAvailability(); !status)
            return commandFail(status, commandCount_);
        if (originalPass_)
            return rejectOriginal();
        if (!bindlessExecutable_ || !activeAuthorization_
            || !activeAuthorization_->current(activeAuthorization_)) {
            return commandFail("RHI-BINDLESS-RECORD-AUTHORIZATION-INVALID", commandCount_);
        }
        if (boundSnapshot_) {
            return commandFail("RHI-BINDLESS-RECORD-SNAPSHOT-ALREADY-BOUND", commandCount_);
        }
        if (!snapshot) {
            return commandFail("RHI-BINDLESS-RECORD-SNAPSHOT-MISSING", commandCount_);
        }
        if (!snapshot->sharedOwnerMatches(snapshot))
            return commandFail("RHI-BINDLESS-RECORD-SNAPSHOT-OWNER-MISMATCH", commandCount_);
        const auto& authorizedPlan = activeAuthorization_->plan();
        const auto& artifact = activeAuthorization_->package().artifact();
        if (const auto* id =
                rhi::semantics::BindlessPipelineInterfaceContract::standaloneSnapshotDiagnostic(
                    artifact))
            return commandFail(id, commandCount_);
        if (!selected.success || !selected.executable
            || selected.execution != rhi::BindlessExecution::Native
            || selected.identity != authorizedPlan.identity
            || selected.deviceIdentity != authorizedPlan.deviceIdentity
            || selected.shaderPackageIdentity != artifact.shaderPackageIdentity
            || artifact.execution != rhi::BindlessExecution::Native
            || snapshot->plan().identity != authorizedPlan.identity) {
            return commandFail("RHI-BINDLESS-RECORD-PLAN-MISMATCH", commandCount_);
        }
        const auto activeStages = activePipeline_->bindlessShaderStages();
        if (activeStages == rhi::ShaderStage::None)
            return commandFail("RHI-BINDLESS-ACTIVE-STAGES-INVALID", commandCount_);
        rhi::ValidationResult valid{true, {}};
        if (!descriptors)
            valid = snapshot->descriptorForRecord(
                selected, authorizedPlan, generation, accesses, activeStages, descriptors);
        if (!valid.success)
            return commandFail(valid.diagnostics, commandCount_);
        valid = indirectAccesses_.capture(accesses);
        if (!valid.success)
            return commandFail(valid.diagnostics, commandCount_);
        if (!snapshot->faultLatchBuffer() || !snapshot->faultReadbackBuffer()) {
            return commandFail("RHI-BINDLESS-FAULT-READBACK-UNAVAILABLE", commandCount_);
        }

        valid = rhi::validateBindlessRenderPass(activePipelineReport_, passDescriptor());
        if (!valid.success)
            return commandFail(valid.diagnostics, commandCount_);

        if (!descriptors) {
            return commandFail("RHI-BINDLESS-RECORD-SNAPSHOT-INVALID", commandCount_);
        }
        const auto capacity = boundDescriptors_.validateSetCapacity(snapshot->setIndex());
        if (!capacity.success)
            return commandFail(capacity.diagnostics, commandCount_);
        valid =
            rhi::validateDescriptorSetBinding(pipelineLayout_, snapshot->setIndex(), *descriptors);
        if (!valid.success)
            return commandFail(valid.diagnostics, commandCount_);
        const auto nativeSet = vulkanRhiNativePayload(*descriptors);
        if (!nativeSet) {
            return commandFail("RHI-VULKAN-NATIVE-DESCRIPTOR-PAYLOAD-MISSING", commandCount_);
        }
        std::pmr::string diagnostics;
        if (!nativePayload_->retainIndexedSnapshot(snapshot, diagnostics)
            || !nativePayload_->recordBindlessFaultLatchClear(
                snapshot, snapshot->faultLatchPriorState(), diagnostics)
            || !nativePayload_->recordDescriptorSetBind(
                *nativeSet, snapshot->setIndex(), nullptr, 0u, diagnostics)) {
            return commandFail(diagnostics, commandCount_);
        }
        // The bounded indexedSnapshots owner already retains the immutable set
        // and its native payload through completion. Do not duplicate it in
        // the ordinary recording resource vector (which can allocate here).
        const auto tracked =
            boundDescriptors_.bindSet(snapshot->setIndex(), *descriptors, nullptr, 0u);
        if (!tracked.success)
            return commandFail(tracked.diagnostics, commandCount_);
        boundSnapshot_ = std::move(snapshot);
        return commandOk(++commandCount_);
    }

public:
    rhi::CommandValidationResult setViewport(const rhi::ViewportState& viewport) override
    {
        if (const auto status = graphicsAvailability(); !status)
            return commandFail(status, commandCount_);
        if (originalPass_)
            return originalCommand(rhi::CommandUsageKind::SetViewport, viewport);
        // L1 value validation - every backend calls this before lowering.
        const auto valueResult = rhi::semantics::validateViewportCommand(viewport);
        if (!valueResult.success) {
            return commandFail(valueResult.diagnostics, 0);
        }
        // L2 invariant: pipeline must be bound before dynamic viewport state
        // (AGENTS.md RHI Rule 4: no implicit state). The stable code is the
        // same one the Null backend emits so contract tests assert uniformly.
        if (!pipelineBound_) {
            return commandFail(rhi::semantics::ViewportScissorDiagCode::kNoPipeline
                    + std::pmr::string("Vulkan RHI setViewport requires a bound pipeline"),
                0);
        }
        // P2 executable-payload gate - matches pushConstants' pattern.
        if (!nativePayload_) {
            return commandFail(rhi::semantics::ViewportScissorDiagCode::kNoExecPayload
                    + std::pmr::string("Vulkan RHI setViewport requires a native command payload"),
                0);
        }
        std::pmr::string diagnostics;
        if (!nativePayload_->recordSetViewport(viewport, diagnostics)) {
            return commandFail(diagnostics, 0);
        }
        return commandOk(++commandCount_);
    }

    rhi::CommandValidationResult setScissor(const rhi::ScissorState& scissor) override
    {
        if (const auto status = graphicsAvailability(); !status)
            return commandFail(status, commandCount_);
        if (originalPass_)
            return originalCommand(rhi::CommandUsageKind::SetScissor, scissor);
        const auto valueResult = rhi::semantics::validateScissorCommand(scissor);
        if (!valueResult.success) {
            return commandFail(valueResult.diagnostics, 0);
        }
        if (!pipelineBound_) {
            return commandFail(rhi::semantics::ViewportScissorDiagCode::kNoPipeline
                    + std::pmr::string("Vulkan RHI setScissor requires a bound pipeline"),
                0);
        }
        if (!nativePayload_) {
            return commandFail(rhi::semantics::ViewportScissorDiagCode::kNoExecPayload
                    + std::pmr::string("Vulkan RHI setScissor requires a native command payload"),
                0);
        }
        std::pmr::string diagnostics;
        if (!nativePayload_->recordSetScissor(scissor, diagnostics)) {
            return commandFail(diagnostics, 0);
        }
        return commandOk(++commandCount_);
    }

    rhi::CommandValidationResult bindVertexBuffer(
        std::uint32_t slot, const rhi::GpuBuffer& buffer, std::uint64_t offsetBytes) override
    {
        VulkanGraphicsCpuDiagnostic::Scope cpu(cpuDiagnostic_, VulkanGraphicsCpuDiagnostic::Vertex);
        if (const auto status = graphicsAvailability(); !status)
            return commandFail(status, commandCount_);
        if (originalPass_)
            return rejectOriginal();
        if (!nativePayload_) {
            return commandFail("RHI-VULKAN-NATIVE-RENDER-PASS-PAYLOAD-MISSING", 0);
        }
        const auto nativeBuffer =
            resourceRegistry_ ? resourceRegistry_->bufferPayload(buffer) : nullptr;
        if (!nativeBuffer)
            return commandFail("RHI-VULKAN-VERTEX-BUFFER-IDENTITY", commandCount_);
        if ((buffer.desc().usage & rhi::ResourceUsage::VertexBuffer) == rhi::ResourceUsage::None)
            return commandFail("RHI-VULKAN-VERTEX-BUFFER-USAGE", commandCount_);
        if (offsetBytes >= buffer.desc().sizeBytes)
            return commandFail("RHI-VULKAN-VERTEX-BUFFER-OFFSET", commandCount_);
        if (slot >= vertexBindings_.size())
            return commandFail("RHI-VULKAN-VERTEX-BUFFER-SLOT", commandCount_);
        if (const auto* id = nativePayload_->retainResource(nativeBuffer))
            return commandFail(id, commandCount_);
        std::pmr::string diagnostics;
        if (!nativePayload_->recordVertexBufferBind(
                slot, *nativeBuffer, offsetBytes, diagnostics)) {
            return commandFail(diagnostics.empty()
                    ? "Vulkan RHI native vertex buffer bind requires a tracked buffer"
                    : diagnostics,
                0);
        }
        vertexBindings_[slot] = VertexBinding{buffer.desc().sizeBytes, offsetBytes};
        return commandOk(++commandCount_);
    }

    rhi::CommandValidationResult bindIndexBuffer(
        const rhi::GpuBuffer& buffer, rhi::IndexFormat format, std::uint64_t offsetBytes) override
    {
        VulkanGraphicsCpuDiagnostic::Scope cpu(cpuDiagnostic_, VulkanGraphicsCpuDiagnostic::Index);
        if (const auto status = graphicsAvailability(); !status)
            return commandFail(status, commandCount_);
        if (originalPass_)
            return rejectOriginal();
        if (!nativePayload_) {
            return commandFail("RHI-VULKAN-NATIVE-RENDER-PASS-PAYLOAD-MISSING", 0);
        }
        const auto nativeBuffer =
            resourceRegistry_ ? resourceRegistry_->bufferPayload(buffer) : nullptr;
        if (!nativeBuffer)
            return commandFail("RHI-VULKAN-INDEX-BUFFER-IDENTITY", commandCount_);
        if ((buffer.desc().usage & rhi::ResourceUsage::IndexBuffer) == rhi::ResourceUsage::None)
            return commandFail("RHI-VULKAN-INDEX-BUFFER-USAGE", commandCount_);
        const auto elementBytes = rhi::IndexInputConsumptionContract::elementBytes(format);
        if (!elementBytes)
            return commandFail("RHI-INDEX-INPUT-FORMAT-UNKNOWN", commandCount_);
        if (offsetBytes >= buffer.desc().sizeBytes || offsetBytes % elementBytes)
            return commandFail("RHI-VULKAN-INDEX-BUFFER-OFFSET", commandCount_);
        if (const auto* id = nativePayload_->retainResource(nativeBuffer))
            return commandFail(id, commandCount_);
        std::pmr::string diagnostics;
        if (!nativePayload_->recordIndexBufferBind(
                *nativeBuffer, format, offsetBytes, diagnostics)) {
            return commandFail(diagnostics.empty()
                    ? "Vulkan RHI native index buffer bind requires a tracked buffer"
                    : diagnostics,
                0);
        }
        indexElements_ = (buffer.desc().sizeBytes - offsetBytes) / elementBytes;
        indexContent_ = VulkanOriginalGeometryContent::forPayload(nativeBuffer);
        ordinaryIndexContent_ = buffer.initializedIndexContent();
        ordinaryIndexRetained_ = false;
        indexRange_.count = 0u;
        indexOffset_ = offsetBytes;
        indexFormat_ = format;
        return commandOk(++commandCount_);
    }

    rhi::CommandValidationResult bindDescriptorSet(std::uint32_t setIndex,
        const rhi::DescriptorSet& set,
        const std::uint32_t* dynamicOffsets,
        std::uint32_t dynamicOffsetCount) override
    {
        VulkanGraphicsCpuDiagnostic::Scope cpu(
            cpuDiagnostic_, VulkanGraphicsCpuDiagnostic::Descriptor);
        cpuDiagnostic_.countDescriptorSlot(setIndex);
        if (const auto status = graphicsAvailability(); !status)
            return commandFail(status, commandCount_);
        if (originalPass_) {
            if (dynamicOffsetCount || dynamicOffsets)
                return rejectOriginal();
            return originalCommand(rhi::CommandUsageKind::BindRenderDescriptor,
                rhi::CommandScalarArguments::DescriptorBinding{setIndex},
                nullptr,
                &set);
        }
        if (activeAuthorization_) {
            return commandFail("RHI-BINDLESS-RECORD-SNAPSHOT-REQUIRED", commandCount_);
        }
        const auto trackingCapacity = boundDescriptors_.validateSetCapacity(setIndex);
        if (!trackingCapacity.success)
            return commandFail(trackingCapacity.diagnostics, commandCount_);
        if (set.stats().nativeHandleExposedToUpperLayer) {
            return commandFail("Vulkan RHI descriptor set exposed native handle", 0);
        }
        const auto resources = validateVulkanDescriptorBinding(set, active_.validationMode());
        if (!resources.success)
            return commandFail(resources.diagnostics, commandCount_);
        if (!nativePayload_) {
            return commandFail("RHI-VULKAN-NATIVE-RENDER-PASS-PAYLOAD-MISSING", 0);
        }
        const auto layout = boundDescriptors_.validateSetLayout(pipelineLayout_, setIndex, set);
        if (!layout.success)
            return commandFail(layout.diagnostics, commandCount_);
        const auto dynamicValidation =
            rhi::validateDynamicOffsetArguments(set.layout(), dynamicOffsets, dynamicOffsetCount);
        if (!dynamicValidation.success) {
            return commandFail(dynamicValidation.diagnostics, 0);
        }
        auto descriptorSet = vulkanRhiNativePayload(set);
        if (const auto* id = nativePayload_->retainResource(descriptorSet))
            return commandFail(id, commandCount_);
        const auto revision = set.contentRevision();
        auto* observed =
            setIndex < nativeSetBindings_.size() ? &nativeSetBindings_[setIndex] : nullptr;
        const bool reusable = observed && !dynamicOffsetCount && nativeBindingLayout_.get()
            && active_.validationMode() == rhi::CommandValidationMode::Runtime;
        // Plain graphics layouts are lowered from this immutable layout object.
        // Keep logical binding, retention and draw-time validation unchanged.
        if (!reusable || observed->payload != descriptorSet.get()
            || observed->revision != revision) {
            std::pmr::string diagnostics;
            if (!nativePayload_->recordDescriptorSetBind(
                    *descriptorSet, setIndex, dynamicOffsets, dynamicOffsetCount, diagnostics)) {
                return commandFail(diagnostics.empty()
                        ? "Vulkan RHI native descriptor bind requires a native descriptor set"
                        : diagnostics,
                    0);
            }
            if (observed)
                *observed =
                    reusable ? NativeSetBinding{descriptorSet.get(), revision} : NativeSetBinding{};
        }
        const auto tracked =
            boundDescriptors_.bindSet(setIndex, set, dynamicOffsets, dynamicOffsetCount);
        if (!tracked.success)
            return commandFail(tracked.diagnostics, commandCount_);
        return commandOk(++commandCount_);
    }

    rhi::CommandValidationResult bindDescriptorTable(
        std::uint32_t, const rhi::DescriptorTable& table) override
    {
        if (const auto status = graphicsAvailability(); !status)
            return commandFail(status, commandCount_);
        if (originalPass_)
            return rejectOriginal();
        if (activeAuthorization_) {
            return commandFail("RHI-BINDLESS-RECORD-SNAPSHOT-REQUIRED", commandCount_);
        }
        (void)table;
        return commandFail("RHI-VULKAN-DESCRIPTOR-TABLE-NATIVE-LOWERING-UNAVAILABLE", 0);
    }

    rhi::CommandValidationResult pushConstants(rhi::ShaderStage stages,
        std::uint32_t offsetBytes,
        std::uint32_t sizeBytes,
        const void* data) override
    {
        VulkanGraphicsCpuDiagnostic::Scope cpu(cpuDiagnostic_, VulkanGraphicsCpuDiagnostic::Push);
        if (const auto status = graphicsAvailability(); !status)
            return commandFail(status, commandCount_);
        if (originalPass_)
            return rejectOriginal();
        auto cmdResult =
            rhi::semantics::validatePushConstantCommand(stages, offsetBytes, sizeBytes, data);
        if (!cmdResult.success) {
            return commandFail(cmdResult.diagnostics, 0);
        }
        auto bindResult = rhi::semantics::validatePushConstantBinding(pushBinding_,
            pipelineLayout_,
            rhi::ShaderStage::Vertex | rhi::ShaderStage::Fragment,
            stages,
            offsetBytes,
            sizeBytes,
            shaderReflection_,
            active_.validationMode());
        if (!bindResult.success) {
            return commandFail(bindResult.diagnostics, 0);
        }
        // P1-C1: duplicate-unconsumed-update detection.
        if (pushState_.hasUnconsumedUpdate()) {
            return commandFail(rhi::semantics::PushConstantDiagCode::kDuplicateUnconsumed
                    + std::pmr::string(
                        "push constants already set without intervening draw/dispatch"),
                0);
        }
        // P2 executable-payload gate.
        if (!nativePayload_) {
            return commandFail(rhi::semantics::PushConstantDiagCode::kNoExecPayload
                    + std::pmr::string(
                        "Vulkan graphics push constants require a native command payload"),
                0);
        }
        std::pmr::string diagnostics;
        if (!nativePayload_->recordPushConstants(
                stages, offsetBytes, sizeBytes, data, diagnostics)) {
            return commandFail(diagnostics, 0);
        }
        pushState_.onPush();
        return commandOk(++commandCount_);
    }

    rhi::CommandValidationResult executeSecondary(
        const rhi::SecondaryCommandBuffer& commandBuffer) override
    {
        if (const auto status = graphicsAvailability(); !status)
            return commandFail(status, commandCount_);
        if (originalPass_)
            return rejectOriginal();
        (void)commandBuffer;
        return commandFail("RHI-VULKAN-SECONDARY-COMMAND-NATIVE-LOWERING-UNAVAILABLE", 0);
    }

    rhi::CommandValidationResult executeRenderBundle(const rhi::RenderBundle&) override
    {
        if (const auto status = graphicsAvailability(); !status)
            return commandFail(status, commandCount_);
        if (originalPass_)
            return rejectOriginal();
        return commandFail("Vulkan RHI render bundle has no executable native payload", 0);
    }

    rhi::CommandValidationResult drawIndexed(std::uint32_t indexCount,
        std::uint32_t instanceCount,
        std::uint32_t firstIndex,
        std::int32_t vertexOffset,
        std::uint32_t firstInstance) override
    {
        VulkanGraphicsCpuDiagnostic::Scope cpu(cpuDiagnostic_, VulkanGraphicsCpuDiagnostic::Draw);
        if (const auto status = graphicsAvailability(); !status)
            return commandFail(status, commandCount_);
        if (originalPass_)
            return rejectOriginal();
        if (activeAuthorization_ && !boundSnapshot_) {
            return commandFail("RHI-BINDLESS-RECORD-SNAPSHOT-REQUIRED", commandCount_);
        }
        {
            VulkanGraphicsCpuDiagnostic::Scope part(
                cpuDiagnostic_, VulkanGraphicsCpuDiagnostic::Bindings);
            if (const auto bindings = validateDrawBindings(); !bindings)
                return bindings;
        }
        if (indexCount == 0) {
            return commandFail("Vulkan RHI draw indexed requires indices", 0);
        }
        if (!nativePayload_) {
            return commandFail("RHI-VULKAN-NATIVE-RENDER-PASS-PAYLOAD-MISSING", 0);
        }
        if (!indexElements_)
            return commandFail("RHI-VULKAN-DRAW-INDEXED-REQUIRES-INDEX-BUFFER", commandCount_);
        if (!core::containsUnsignedRange(std::uint64_t{0u},
                *indexElements_,
                std::uint64_t{firstIndex},
                std::uint64_t{indexCount}))
            return commandFail("RHI-VULKAN-INDEX-BUFFER-RANGE", commandCount_);
        rhi::IndexInputConsumptionContract::DrawRange fetch;
        if (!vertexBuffers_->empty()) {
            VulkanGraphicsCpuDiagnostic::Scope part(
                cpuDiagnostic_, VulkanGraphicsCpuDiagnostic::IndexRange);
            if (ordinaryIndexContent_) {
                if (const auto* id =
                        analyzeOrdinaryIndexRange(firstIndex, indexCount, vertexOffset, fetch))
                    return commandFail(id, commandCount_);
            } else if (!indexContent_) {
                return commandFail("RHI-VULKAN-INDEX-CONTENT-SOURCE-MISSING", commandCount_);
            } else if (const auto* id =
                           VulkanOriginalGeometryContent::analyzeInitializedIndices(indexContent_,
                               indexContent_->originalLease(),
                               indexFormat_,
                               indexOffset_,
                               firstIndex,
                               indexCount,
                               vertexOffset,
                               fetch))
                return commandFail(id, commandCount_);
        }
        {
            VulkanGraphicsCpuDiagnostic::Scope part(
                cpuDiagnostic_, VulkanGraphicsCpuDiagnostic::VertexRange);
            if (const auto* id = validateVertexStreams(
                    fetch.vertexCount, fetch.firstVertex, instanceCount, firstInstance))
                return commandFail(id, commandCount_);
        }
        if (ordinaryIndexContent_) {
            VulkanGraphicsCpuDiagnostic::Scope part(
                cpuDiagnostic_, VulkanGraphicsCpuDiagnostic::RetainIndex);
            const bool reuse = ordinaryIndexRetained_
                && active_.validationMode() == rhi::CommandValidationMode::Runtime;
            if (const auto* id = reuse ? ordinaryIndexContent_->diagnostic()
                                       : nativePayload_->retainIndexContent(*ordinaryIndexContent_))
                return commandFail(id, commandCount_);
            ordinaryIndexRetained_ = true;
        }
        std::pmr::string diagnostics;
        VulkanGraphicsCpuDiagnostic::Scope native(
            cpuDiagnostic_, VulkanGraphicsCpuDiagnostic::NativeDraw);
        if (!nativePayload_->recordDrawIndexed(
                indexCount, instanceCount, firstIndex, vertexOffset, firstInstance, diagnostics)) {
            return commandFail(diagnostics, 0);
        }
        pushState_.onConsume();
        return commandOk(++commandCount_);
    }

    rhi::CommandValidationResult drawIndexedIndirect(const rhi::GpuBuffer& indirectBuffer,
        std::uint64_t indirectOffset,
        std::uint32_t drawCount,
        std::uint32_t stride) override
    {
        if (const auto status = graphicsAvailability(); !status)
            return commandFail(status, commandCount_);
        if (sectionChild_)
            return commandFail("RHI-GRAPHICS-SECTION-COMMAND-UNSUPPORTED", commandCount_);
        if (originalPass_)
            return rejectOriginal();
        if (activeAuthorization_) {
            if (!boundSnapshot_)
                return commandFail("RHI-BINDLESS-RECORD-SNAPSHOT-REQUIRED", commandCount_);
            if (!indirectFirstInstanceEnabled_)
                return commandFail(
                    "RHI-BINDLESS-INDIRECT-FIRST-INSTANCE-UNAVAILABLE", commandCount_);
            if (drawCount != 1u)
                return commandFail("RHI-BINDLESS-INDIRECT-MULTIDRAW-UNAVAILABLE", commandCount_);
            const auto valid = rhi::validateBindlessIndirectDrawAccess(
                indirectBuffer, indirectOffset, drawCount, stride, indirectAccesses_);
            if (!valid.success)
                return commandFail(valid.diagnostics, commandCount_);
        }
        if (const auto bindings = validateDrawBindings(); !bindings)
            return bindings;
        if (!nativePayload_) {
            return commandFail("RHI-VULKAN-NATIVE-RENDER-PASS-PAYLOAD-MISSING", 0);
        }
        const rhi::IndexedIndirectSequenceRange range(
            indirectBuffer.desc(), indirectOffset, drawCount, stride);
        if (const auto* id = validateIndirectInput(indirectBuffer, range))
            return commandFail(id, commandCount_);
        if (!capabilityContract_
            || !rhi::semantics::hasExecutableNativeFeature(
                *capabilityContract_, rhi::semantics::NativeBackendFeature::IndirectDraw))
            return commandFail("RHI-VULKAN-INDIRECT-LOWERING-UNAVAILABLE", commandCount_);
        const auto nativeBuffer = resourceRegistry_->payload(indirectBuffer.id());
        if (const auto* id = nativePayload_->retainResource(nativeBuffer))
            return commandFail(id, commandCount_);
        std::pmr::string diagnostics;
        if (!nativePayload_->recordDrawIndexedIndirect(
                *nativeBuffer, indirectOffset, drawCount, stride, diagnostics)) {
            return commandFail(diagnostics.empty()
                    ? "Vulkan RHI indirect draw requires a tracked args buffer"
                    : diagnostics,
                0);
        }
        pushState_.onConsume();
        return commandOk(++commandCount_);
    }

    rhi::CommandValidationResult drawIndexedIndirectCount(const rhi::GpuBuffer& argsBuffer,
        std::uint64_t argsOffset,
        const rhi::GpuBuffer& countBuffer,
        std::uint64_t countOffset,
        std::uint32_t maxDrawCount,
        std::uint32_t stride) override
    {
        if (const auto status = graphicsAvailability(); !status)
            return commandFail(status, commandCount_);
        if (sectionChild_)
            return commandFail("RHI-GRAPHICS-SECTION-COMMAND-UNSUPPORTED", commandCount_);
        if (originalPass_)
            return rejectOriginal();
        if (activeAuthorization_) {
            return commandFail("RHI-BINDLESS-INDIRECT-DRAW-UNAVAILABLE", commandCount_);
        }
        if (const auto bindings = validateDrawBindings(); !bindings)
            return bindings;
        if (!nativePayload_) {
            return commandFail("RHI-VULKAN-NATIVE-RENDER-PASS-PAYLOAD-MISSING", 0);
        }
        const rhi::IndexedIndirectSequenceRange range(
            argsBuffer.desc(), argsOffset, maxDrawCount, stride);
        if (const auto* id = validateIndirectInput(argsBuffer, range))
            return commandFail(id, commandCount_);
        if (!resourceRegistry_->bufferObjectMatches(countBuffer))
            return commandFail("RHI-VULKAN-INDIRECT-BUFFER-IDENTITY", commandCount_);
        if ((countBuffer.desc().usage & rhi::ResourceUsage::IndirectBuffer)
                == rhi::ResourceUsage::None
            || countOffset % sizeof(std::uint32_t)
            || !core::containsUnsignedRange(std::uint64_t{0u},
                countBuffer.desc().sizeBytes,
                countOffset,
                std::uint64_t{sizeof(std::uint32_t)}))
            return commandFail("RHI-VULKAN-INDIRECT-COUNT-RANGE", commandCount_);
        if (!capabilityContract_
            || !rhi::semantics::hasExecutableNativeFeature(
                *capabilityContract_, rhi::semantics::NativeBackendFeature::DrawIndirectCount))
            return commandFail("RHI-VULKAN-INDIRECT-COUNT-LOWERING-UNAVAILABLE", commandCount_);
        const auto nativeArgs = resourceRegistry_->payload(argsBuffer.id());
        const auto nativeCount = resourceRegistry_->payload(countBuffer.id());
        const std::shared_ptr<VulkanRhiNativeResourcePayload> owners[]{nativeArgs, nativeCount};
        if (const auto* id = nativePayload_->retainResources(owners, 2u))
            return commandFail(id, commandCount_);
        std::pmr::string diagnostics;
        if (!nativePayload_->recordDrawIndexedIndirectCount(*nativeArgs,
                argsOffset,
                *nativeCount,
                countOffset,
                maxDrawCount,
                stride,
                diagnostics)) {
            return commandFail(diagnostics.empty()
                    ? "Vulkan RHI indirect draw count requires tracked args + count buffers"
                    : diagnostics,
                0);
        }
        pushState_.onConsume();
        return commandOk(++commandCount_);
    }

    rhi::CommandValidationResult draw(std::uint32_t vertexCount,
        std::uint32_t instanceCount,
        std::uint32_t firstVertex,
        std::uint32_t firstInstance) override
    {
        if (const auto status = graphicsAvailability(); !status)
            return commandFail(status, commandCount_);
        if (originalPass_)
            return originalCommand(rhi::CommandUsageKind::Draw,
                rhi::CommandScalarArguments::Draw{
                    vertexCount, instanceCount, firstVertex, firstInstance});
        if (activeAuthorization_ && !boundSnapshot_) {
            return commandFail("RHI-BINDLESS-RECORD-SNAPSHOT-REQUIRED", commandCount_);
        }
        if (const auto bindings = validateDrawBindings(); !bindings)
            return bindings;
        if (vertexCount == 0) {
            return commandFail("Vulkan RHI draw requires vertices", 0);
        }
        if (!nativePayload_) {
            return commandFail("RHI-VULKAN-NATIVE-RENDER-PASS-PAYLOAD-MISSING", 0);
        }
        if (const auto* id =
                validateVertexStreams(vertexCount, firstVertex, instanceCount, firstInstance))
            return commandFail(id, commandCount_);
        std::pmr::string diagnostics;
        if (!nativePayload_->recordDraw(
                vertexCount, instanceCount, firstVertex, firstInstance, diagnostics)) {
            return commandFail(diagnostics, 0);
        }
        pushState_.onConsume();
        return commandOk(++commandCount_);
    }

    rhi::CommandValidationResult writeTimestamp(
        const rhi::QueryPool& pool, std::uint32_t queryIndex) override
    {
        if (const auto status = graphicsAvailability(); !status)
            return commandFail(status, commandCount_);
        if (sectionChild_)
            return commandFail("RHI-GRAPHICS-SECTION-COMMAND-UNSUPPORTED", commandCount_);
        if (originalPass_) {
            const auto* id = !nativePayload_
                ? "RHI-MIXED-PASS-TIMING-WRAPPER"
                : nativePayload_->recordOriginalTimestamp(
                      pool, queryIndex, commandCount_, recordingIdentity_);
            if (id) {
                publishOriginalFailure(id);
                return commandFail(id, commandCount_);
            }
            return commandOk(++commandCount_);
        }
        if (timestampDiagnostic_)
            return commandFail(timestampDiagnostic_, commandCount_);
        if (!nativePayload_) {
            return commandFail("Vulkan RHI timestamp write requires a native command payload", 0);
        }
        std::pmr::string diagnostics;
        if (!nativePayload_->recordTimestamp(pool, queryIndex, diagnostics)) {
            return commandFail(diagnostics, 0);
        }
        return commandOk(++commandCount_);
    }

    rhi::CommandValidationResult nextSubpass() override
    {
        if (const auto status = graphicsAvailability(); !status)
            return commandFail(status, commandCount_);
        if (sectionChild_)
            return commandFail("RHI-GRAPHICS-SECTION-COMMAND-UNSUPPORTED", commandCount_);
        if (originalPass_)
            return rejectOriginal();
        if (activeAuthorization_) {
            return commandFail("RHI-BINDLESS-RENDER-PASS-ABI-UNAVAILABLE", commandCount_);
        }
        if (!nativePayload_) {
            return commandFail("RHI-VULKAN-NATIVE-RENDER-PASS-PAYLOAD-MISSING", 0);
        }
        std::pmr::string diagnostics;
        if (!nativePayload_->recordNextSubpass(diagnostics)) {
            return commandFail(diagnostics, 0);
        }
        // recordNextSubpass deliberately no-ops for a single-subpass pass.
        if (passDescriptor().subpasses.size() <= 1u)
            return commandOk(commandCount_);
        ++subpassIndex_;
        pipelineBound_ = false;
        activePipeline_ = nullptr;
        nativeRenderPipeline_.reset();
        pipelineLayout_ = nullptr;
        shaderReflection_ = nullptr;
        boundDescriptors_.reset();
        nativeBindingLayout_ = {};
        nativeSetBindings_ = {};
        indirectAccesses_.clear();
        return commandOk(++commandCount_);
    }

    std::uint32_t currentSubpassIndex() const override { return subpassIndex_; }

    rhi::CommandValidationResult end() override
    {
        if (sectionChild_ || (sectionBudget_.count && !sectionsExecuted_))
            return commandFail("RHI-GRAPHICS-SECTIONS-END-STATE", commandCount_);
        if (const auto status = active_.validate(); !status)
            return commandFail(status, commandCount_);
        auto endAttempt = active_.beginEnd();
        if (originalPass_) {
            if (!nativePayload_)
                return rejectOriginal();
            if (const auto* id = nativePayload_->recordOrdinaryRenderPassEnd(commandCount_)) {
                publishOriginalFailure(id);
                return commandFail(id, commandCount_);
            }
            /* End is committed after bookkeeping. */
            endAttempt.commit();
            return commandOk(++commandCount_);
        }
        if (!nativePayload_) {
            return commandFail("RHI-VULKAN-NATIVE-RENDER-PASS-PAYLOAD-MISSING", 0);
        }
        if (activeAuthorization_ && !boundSnapshot_) {
            return commandFail("RHI-BINDLESS-RECORD-SNAPSHOT-REQUIRED", commandCount_);
        }
        if (!activeAuthorization_ && boundSnapshot_) {
            return commandFail("RHI-BINDLESS-RECORD-AUTHORIZATION-INVALID", commandCount_);
        }
        std::pmr::string diagnostics;
        if (!nativePayload_->recordRenderPassEnd(diagnostics)) {
            return commandFail(diagnostics, 0);
        }
        /* End is committed after bookkeeping. */
        pushState_.onPassEnd();
        boundDescriptors_.reset();
        indirectAccesses_.clear();
        if (boundSnapshot_) {
            std::pmr::string diagnostics;
            if (!nativePayload_->scheduleBindlessFaultReadback(boundSnapshot_, diagnostics)) {
                return commandFail(diagnostics, commandCount_);
            }
            boundSnapshot_.reset();
            activeAuthorization_.reset();
        }
        endAttempt.commit();
        cpuDiagnostic_.report(passDescriptor().label);
        return commandOk(++commandCount_);
    }

private:
    rhi::CommandValidationResult commandFail(rhi::Status status, std::uint32_t count) const
    {
        if (sectionChild_ && sectionFailure_)
            sectionFailure_ = status;
        return rhi::CommandValidationResult::failure(std::move(status), count);
    }

    rhi::CommandValidationResult commandFail(
        std::string_view diagnostics, std::uint32_t count) const
    {
        return commandFail(rhi::Status::failure(diagnostics), count);
    }

    rhi::Status graphicsAvailability() const noexcept
    {
        return sectionBudget_.count ? rhi::Status::failure("RHI-GRAPHICS-SECTION-REQUIRED")
                                    : active_.validate();
    }

    // Declaration/identity checks only. Actual GPU-generated fetch bounds must
    // still come from the initialized-content or approved producer contract.
    const char* validateIndirectInput(
        const rhi::GpuBuffer& args, const rhi::IndexedIndirectSequenceRange& range) const noexcept
    {
        if (!resourceRegistry_ || !resourceRegistry_->bufferObjectMatches(args))
            return "RHI-VULKAN-INDIRECT-BUFFER-IDENTITY";
        if (!range.valid())
            return "RHI-INDIRECT-SEQUENCE-RANGE-INVALID";
        if (!indexElements_)
            return "RHI-VULKAN-DRAW-INDEXED-REQUIRES-INDEX-BUFFER";
        return validateVertexStreams(1u, 0u, 1u, 0u);
    }

    const char* validateVertexStreams(std::uint64_t vertexCount,
        std::uint64_t firstVertex,
        std::uint64_t instanceCount,
        std::uint64_t firstInstance) const noexcept
    {
        if (!instanceCount)
            return "RHI-VERTEX-INPUT-DRAW-EMPTY";
        for (const auto& stream : vertexInput_->streams()) {
            if (stream.slot >= vertexBindings_.size() || !vertexBindings_[stream.slot])
                return "RHI-VERTEX-INPUT-BINDING-MISSING";
            const auto& bound = *vertexBindings_[stream.slot];
            if (const auto* id = rhi::VertexInputValidation::validateStreamRange(stream,
                    bound.sizeBytes,
                    bound.offsetBytes,
                    vertexCount,
                    firstVertex,
                    instanceCount,
                    firstInstance))
                return id;
        }
        return nullptr;
    }

    const char* analyzeOrdinaryIndexRange(std::uint32_t firstIndex,
        std::uint32_t count,
        std::int32_t vertexOffset,
        rhi::IndexDrawRange& output) noexcept
    {
        const auto mode = active_.validationMode();
        if (mode == rhi::CommandValidationMode::Runtime && indexRange_.count == count
            && indexRange_.first == firstIndex && indexRange_.vertexOffset == vertexOffset) {
            // Only the immutable extrema are cached. Pending, failed and stale
            // index content is rejected even when draw arguments match.
            if (const auto* id = ordinaryIndexContent_->diagnostic())
                return id;
            output = indexRange_.range;
            return nullptr;
        }
        const auto* error = ordinaryIndexContent_->analyze(
            indexFormat_, indexOffset_, firstIndex, count, vertexOffset, output, mode);
        if (!error && mode == rhi::CommandValidationMode::Runtime)
            indexRange_ = {firstIndex, count, vertexOffset, output};
        return error;
    }

    rhi::CommandValidationResult validateDrawBindings() const
    {
        if (!pipelineBound_)
            return commandFail("RHI-VULKAN-DRAW-REQUIRES-PIPELINE", commandCount_);
        const char* stateDiagnostic = nullptr;
        VulkanRhiResourceRegistry::DrawReadScope drawRead;
        const auto mode = active_.validationMode();
        const auto inspect = [&](const auto& object) {
            return validateVulkanDescriptorConsumption(object,
                nativePayload_ ? nativePayload_->recordingJournal() : nullptr,
                stateDiagnostic,
                mode,
                mode == rhi::CommandValidationMode::Runtime ? &drawRead : nullptr);
        };
        const auto descriptors = activeAuthorization_
            ? boundDescriptors_.validateLiveBindings()
            : boundDescriptors_.validateForExecution(pipelineLayout_,
                  shaderReflection_,
                  rhi::ShaderStage::Vertex | rhi::ShaderStage::Fragment,
                  inspect);
        if (!descriptors.success)
            return commandFail(descriptors.diagnostics, commandCount_);
        if (stateDiagnostic)
            return commandFail(stateDiagnostic, commandCount_);
        return commandOk(commandCount_);
    }

    template <class Value>
    rhi::CommandValidationResult originalCommand(rhi::CommandUsageKind kind,
        const Value& value,
        const rhi::RenderPipeline* pipeline = nullptr,
        const rhi::DescriptorSet* set = nullptr) noexcept
    {
        const auto scalar = rhi::CommandScalarArguments::capture(kind, value);
        const auto* id = !nativePayload_ || !scalar
            ? "RHI-ORDINARY-GRAPHICS-WRAPPER"
            : nativePayload_->recordOrdinaryGraphicsCommand(commandCount_, *scalar, pipeline, set);
        if (id) {
            publishOriginalFailure(id);
            return commandFail(id, commandCount_);
        }
        return commandOk(++commandCount_);
    }

    void publishOriginalFailure(const char* id) noexcept
    {
        if (failure_.publish)
            failure_.publish(failure_.context, id);
        else if (nativePayload_)
            nativePayload_->rejectRecordingStorage(id);
    }

    rhi::CommandValidationResult rejectOriginal() noexcept
    {
        publishOriginalFailure("RHI-ORDINARY-ATTACHMENT-RECORDING-COMMAND-PROFILE");
        return rhi::CommandValidationResult::failure(
            "RHI-ORDINARY-ATTACHMENT-RECORDING-COMMAND-PROFILE", commandCount_);
    }

    const rhi::RenderPassDesc& passDescriptor() const noexcept
    {
        return originalPass_ ? originalPass_->desc() : passDesc_;
    }

    VulkanGraphicsCpuDiagnostic cpuDiagnostic_;
    rhi::BoundDescriptorSlots boundDescriptors_;

    struct NativeSetBinding {
        const VulkanRhiNativeResourcePayload* payload = nullptr;
        std::uint64_t revision = 0u;
    };

    core::LifetimeObserver<const rhi::PipelineLayout> nativeBindingLayout_;
    std::array<NativeSetBinding, rhi::BoundDescriptorSlots::kMaxTrackedSlots> nativeSetBindings_{};
    std::uint32_t& commandCount_;
    rhi::RecordingPassScope active_;
    static constexpr auto maxSections = VulkanRhiNativeCommandPayload::maxGraphicsSections;
    static_assert(maxSections == rhi::RenderPassSectionBudget::maxSections);
    rhi::RenderPassSectionBudget sectionBudget_{};
    std::optional<std::uint32_t> sectionVertexSlots_;
    std::array<std::shared_ptr<VulkanRhiNativeCommandPayload>, maxSections> sections_{};
    std::array<std::uint32_t, maxSections> sectionCommands_{};
    std::array<bool, maxSections> sectionStarted_{}, sectionSealed_{};
    bool sectionsExecuted_ = false;
    bool sectionChild_ = false;
    mutable rhi::Status sectionFailure_ = rhi::Status::success();
    std::uint64_t recordingIdentity_ = 0u;
    bool indirectFirstInstanceEnabled_ = false;
    rhi::BindlessIndirectDeclarations& indirectAccesses_;
    rhi::RenderPassDesc passDesc_;
    std::shared_ptr<const rhi::RenderPassArguments> originalPass_;
    VulkanRhiColdFailure failure_;
    std::shared_ptr<VulkanRhiNativeCommandPayload> nativePayload_;
    std::shared_ptr<VulkanRhiResourceRegistry> resourceRegistry_;
    const rhi::semantics::NativeBackendCapabilityContract* capabilityContract_ = nullptr;
    const char* const timestampDiagnostic_ = capabilityContract_
        ? rhi::semantics::timestampCommandDiagnostic(*capabilityContract_)
        : "Vulkan RHI timestamp write has no capability contract";

    std::shared_ptr<const rhi::BindlessAuthorization> activeAuthorization_;
    std::shared_ptr<const rhi::BindlessSnapshot> boundSnapshot_;
    const rhi::RenderPipeline* activePipeline_ = nullptr;
    rhi::PipelineValidationReport activePipelineReport_;
    bool bindlessExecutable_ = false;
    std::shared_ptr<VulkanRhiNativeResourcePayload> nativeRenderPipeline_;
    const rhi::PipelineLayout* pipelineLayout_ = nullptr;
    const rhi::ShaderReflectionDesc* shaderReflection_ = nullptr;
    rhi::semantics::PushConstantBindingFacts pushBinding_;
    rhi::semantics::PushConstantConsumptionState pushState_;

    struct VertexBinding {
        std::uint64_t sizeBytes, offsetBytes;
    };

    core::pmr::Vector<std::optional<VertexBinding>> vertexBindings_{
        &core::defaultCpuMemoryResource()};
    std::shared_ptr<const core::pmr::Vector<rhi::VertexBufferLayoutDesc>> vertexBuffers_;
    std::shared_ptr<const rhi::VertexInputConsumptionContract> vertexInput_;
    std::optional<std::uint64_t> indexElements_;
    std::shared_ptr<const VulkanOriginalGeometryContent> indexContent_;
    std::optional<rhi::GpuBuffer::InitializedIndexContent> ordinaryIndexContent_;
    bool ordinaryIndexRetained_ = false;

    struct {
        std::uint32_t first = 0u, count = 0u;
        std::int32_t vertexOffset = 0;
        rhi::IndexDrawRange range;
    } indexRange_;

    std::uint64_t indexOffset_ = 0u;
    rhi::IndexFormat indexFormat_ = rhi::IndexFormat::Uint16;
    bool pipelineBound_ = false; // L2 gate for setViewport/setScissor
    std::uint32_t subpassIndex_ = 0;
};

} // namespace

core::UniquePtr<rhi::RenderPassEncoder> createVulkanRhiColdRenderPassEncoder(
    std::uint32_t& commandCount,
    rhi::RecordingLifecycle& active,
    std::uint64_t recordingIdentity,
    rhi::BindlessIndirectDeclarations& indirectAccesses,
    std::shared_ptr<const rhi::RenderPassArguments> original)
{
    if (!original || !original->hasQuotaBoundSharedOwner(original))
        return {};
    return core::makeUnique<VulkanRhiRenderPassEncoder>(commandCount,
        active,
        recordingIdentity,
        false,
        indirectAccesses,
        original->desc(),
        nullptr,
        nullptr,
        nullptr,
        false,
        original);
}

VulkanRhiColdRenderPassObservation inspectVulkanRhiColdRenderPass(
    const rhi::RenderPassEncoder& pass) noexcept
{
    const auto* original = dynamic_cast<const VulkanRhiRenderPassEncoder*>(&pass);
    return original ? original->coldObservation() : VulkanRhiColdRenderPassObservation{};
}

const char* activateVulkanRhiColdRenderPass(rhi::RenderPassEncoder& pass,
    std::shared_ptr<VulkanRhiNativeCommandPayload> payload,
    VulkanRhiColdFailure failure) noexcept
{
    auto* original = dynamic_cast<VulkanRhiRenderPassEncoder*>(&pass);
    return original ? original->activate(std::move(payload), failure)
                    : "RHI-ORDINARY-ATTACHMENT-RECORDING-WRAPPER";
}

rhi::Result<arp::core::UniquePtr<rhi::RenderPassEncoder>> createVulkanRhiRenderPassEncoder(
    std::uint32_t& commandCount,
    rhi::RecordingLifecycle& active,
    std::uint64_t recordingIdentity,
    bool bindlessExecutable,
    bool indirectFirstInstanceEnabled,
    rhi::BindlessIndirectDeclarations& indirectAccesses,
    const rhi::RenderPassDesc& desc,
    std::shared_ptr<VulkanRhiNativeCommandPayload> nativePayload,
    std::shared_ptr<VulkanRhiResourceRegistry> resourceRegistry,
    const rhi::semantics::NativeBackendCapabilityContract* capabilityContract,
    std::optional<std::uint32_t> maxVertexBufferSlots,
    const rhi::RenderPassSectionBudget* sections,
    const core::MutationJournal* passJournal)
{
    using Output = rhi::Result<arp::core::UniquePtr<rhi::RenderPassEncoder>>;
    if (!nativePayload)
        return Output::failure("RHI-VULKAN-NATIVE-RENDER-PASS-PAYLOAD-MISSING");
    // Resolve and retain every RHI color attachment. MRT lowering must not
    // silently collapse RenderPassDesc::colorAttachments to slot zero.
    core::pmr::Vector<std::shared_ptr<VulkanRhiNativeResourcePayload>> colorTargets;
    colorTargets.reserve(desc.colorAttachments.size() + (desc.hasDepthStencilAttachment ? 1u : 0u));
    if (resourceRegistry) {
        for (const auto& attachment : desc.colorAttachments) {
            auto target = resourceRegistry->payload(attachment.target);
            if (!target)
                return Output::failure(
                    "Vulkan RHI native render pass requires tracked color attachments");
            colorTargets.push_back(std::move(target));
        }
    }
    const auto depthTarget = desc.hasDepthStencilAttachment && resourceRegistry
        ? resourceRegistry->payload(desc.depthStencilAttachment.target)
        : nullptr;
    if (desc.hasDepthStencilAttachment && !depthTarget)
        return Output::failure(
            "Vulkan RHI native render pass requires a tracked color or depth target");
    // Admit the complete attachment set together, including depth, before any
    // native pass mutation. The same storage then supplies color-only targets.
    if (depthTarget)
        colorTargets.push_back(depthTarget);
    if (const auto* id = nativePayload->retainResources(colorTargets.data(), colorTargets.size()))
        return Output::failure(id);
    if (depthTarget)
        colorTargets.pop_back();
    core::pmr::String diagnostics;
    if (colorTargets.empty() && !depthTarget)
        return Output::failure(
            "Vulkan RHI native render pass requires a tracked color or depth target");
    active.nativeOperation();
    if (!nativePayload->recordRenderPassBegin(
            desc, colorTargets, depthTarget.get(), diagnostics, sections != nullptr))
        return Output::failure(diagnostics.empty()
                ? "Vulkan RHI native render pass requires a tracked color or depth target"
                : std::string_view(diagnostics));
    auto pass = arp::core::makeUnique<VulkanRhiRenderPassEncoder>(commandCount,
        active,
        recordingIdentity,
        indirectFirstInstanceEnabled,
        indirectAccesses,
        desc,
        std::move(nativePayload),
        std::move(resourceRegistry),
        capabilityContract,
        bindlessExecutable,
        std::shared_ptr<const rhi::RenderPassArguments>{},
        maxVertexBufferSlots);
    if (sections)
        if (const auto prepared =
                pass->prepareSections(*sections, maxVertexBufferSlots, passJournal);
            !prepared)
            return Output::failure(prepared);
    ++commandCount;
    return Output::success(std::move(pass));
}

} // namespace arp::rhi_vulkan
