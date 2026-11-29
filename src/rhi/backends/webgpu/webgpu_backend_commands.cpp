#include "core/math/unsigned_range.h"
#include "core/memory/cpu_allocator.h"
#include "rhi/backends/webgpu/webgpu_backend_objects.h"
#include "rhi/backends/webgpu/webgpu_native_payloads.h"
#include "rhi/backends/webgpu/webgpu_staging_upload_pool.h"
#include "rhi/frontend/command/command_attachment_validation.h"
#include "rhi/frontend/command/command_encoder_base.h"
#include "rhi/frontend/command/compatible_pipeline_binding.h"
#include "rhi/frontend/command/portable_render_pass_commands.h"
#include "rhi/frontend/command/render_pass_boundary_timing.h"
#include "rhi/frontend/descriptor/descriptor_bound_descriptor_slots.h"
#include "rhi/frontend/descriptor/descriptor_resource_validation.h"
#include "rhi/frontend/descriptor/descriptor_set_validation.h"
#include "rhi/frontend/model/command_indirect_commands.h"
#include "rhi/frontend/model/command_recording_state.h"
#include "rhi/frontend/model/indirect_sequence_range.h"
#include "rhi/frontend/model/transfer_policy.h"
#include "rhi/frontend/transfer/transfer_readback_borrowed_retirement.h"
#include "rhi/gpu_extensions.h"
#include "rhi/gpu_pipeline.h"
#include "rhi/semantics/command_retention_validation.h"
#include "rhi/semantics/command_state_lowering.h"
#include "rhi/semantics/compute_dispatch_recording.h"
#include "rhi/semantics/native_command_lowering.h"
#include "rhi/semantics/push_constant_validation_values.h"
#include "rhi/semantics/resource_memory_barrier.h"
#include "rhi/semantics/transfer_validation.h"
#include "rhi/semantics/viewport_scissor_validation.h"

#include <cstring>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <utility>

namespace arp::rhi_webgpu {

namespace {

rhi::CommandValidationResult commandOk(std::uint32_t count)
{
    return arp::rhi::CommandValidationResult::recorded(count);
}

rhi::CommandValidationResult commandStagingFail(std::uint32_t count, std::string_view diagnosticId)
{
    const auto decision = rhi::semantics::classifyUploadStagingFailure(diagnosticId);
    auto status = rhi::Status::failure(diagnosticId);
    return decision.retryAfterCompletion() ? rhi::CommandValidationResult::deferred(status, count)
                                           : rhi::CommandValidationResult::failure(status, count);
}

rhi::CommandValidationResult commandFail(std::string_view diagnostics, std::uint32_t count)
{
    return arp::rhi::CommandValidationResult::failure(diagnostics, count);
}

std::optional<WebGpuRhiRegisteredResource> findResource(
    const std::shared_ptr<WebGpuRhiResourceRegistry>& registry, rhi::GpuResourceId id)
{
    return registry ? registry->find(id) : std::nullopt;
}

bool hasResourceUsage(rhi::ResourceUsage usage, rhi::ResourceUsage flag)
{
    return static_cast<std::uint32_t>(usage & flag) != 0u;
}

bool hasTextureUsage(rhi::TextureUsage usage, rhi::TextureUsage flag)
{
    return static_cast<std::uint32_t>(usage & flag) != 0u;
}

class WebGpuRhiCommandBuffer final : public rhi::RecordedStateCommandBuffer {
public:
    ~WebGpuRhiCommandBuffer() override
    {
        if (!submitted_ && nativePayload_)
            nativePayload_->discardCommandBatch();
    }

    WebGpuRhiCommandBuffer(std::uint32_t commandCount,
        std::shared_ptr<WebGpuNativeCommandPayload> nativePayload,
        std::shared_ptr<WebGpuRhiStagingUploadPool> stagingUploadPool,
        core::UniquePtr<core::MutationJournal> states)
        : RecordedStateCommandBuffer(std::move(states)), commandCount_(commandCount),
          nativePayload_(std::move(nativePayload)), stagingUploadPool_(std::move(stagingUploadPool))
    {}

    std::uint32_t commandCount() const override { return commandCount_; }

    void* queryInterface(std::string_view) noexcept override { return nullptr; }

    std::shared_ptr<WebGpuNativeCommandPayload> nativePayload() const { return nativePayload_; }

    void markSubmitted() const { submitted_ = true; }

private:
    std::uint32_t commandCount_ = 0;
    std::shared_ptr<WebGpuNativeCommandPayload> nativePayload_;
    std::shared_ptr<WebGpuRhiStagingUploadPool> stagingUploadPool_;
    mutable bool submitted_ = false;
};

class WebGpuRhiRenderBundle;

enum class WebGpuSecondaryCommandKind : std::uint8_t {
    PushConstants,
    DrawIndexed,
    Draw,
};

struct WebGpuSecondaryCommand {
    WebGpuSecondaryCommandKind kind = WebGpuSecondaryCommandKind::Draw;
    rhi::ShaderStage stages = rhi::ShaderStage::None;
    std::uint32_t offsetBytes = 0u;
    std::uint32_t sizeBytes = 0u;
    std::uint32_t pushDataOffset = 0u;
    std::uint32_t vertexOrIndexCount = 0u;
    std::uint32_t instanceCount = 0u;
    std::uint32_t firstElement = 0u;
    std::int32_t vertexOffset = 0;
    std::uint32_t firstInstance = 0u;
};

class WebGpuRhiSecondaryCommandBuffer final : public rhi::SecondaryCommandBuffer {
public:
    WebGpuRhiSecondaryCommandBuffer(core::pmr::Vector<WebGpuSecondaryCommand> commands,
        core::pmr::Vector<std::uint8_t> pushData)
        : commands_(std::move(commands)), pushData_(std::move(pushData))
    {}

    std::uint32_t commandCount() const override
    {
        return static_cast<std::uint32_t>(commands_.size());
    }

    bool softSecondary() const override { return true; }

    const core::pmr::Vector<WebGpuSecondaryCommand>& commands() const { return commands_; }

    const core::pmr::Vector<std::uint8_t>& pushData() const { return pushData_; }

private:
    core::pmr::Vector<WebGpuSecondaryCommand> commands_{&core::defaultCpuMemoryResource()};
    core::pmr::Vector<std::uint8_t> pushData_{&core::defaultCpuMemoryResource()};
};

class WebGpuRhiRenderPassEncoder final : public rhi::RenderPassEncoder,
                                         public rhi::CompatiblePipelineBinding {
public:
    WebGpuRhiRenderPassEncoder(std::uint32_t& commandCount,
        rhi::RecordingLifecycle& active,
        bool indirectFirstInstanceEnabled,
        const rhi::RenderPassDesc& passDesc,
        std::shared_ptr<WebGpuRhiResourceRegistry> registry,
        std::shared_ptr<WebGpuNativeCommandPayload> nativePayload,
        const rhi::semantics::NativeBackendCapabilityContract* capabilityContract,
        std::optional<std::uint32_t> maxVertexBufferSlots)
        : commandCount_(commandCount), active_(active), boundDescriptors_(active),
          indirectFirstInstanceEnabled_(indirectFirstInstanceEnabled), passDesc_(passDesc),
          registry_(std::move(registry)), nativePayload_(std::move(nativePayload)),
          capabilityContract_(capabilityContract), maxVertexBufferSlots_(maxVertexBufferSlots)
    {}

    void* queryInterface(std::string_view extension) noexcept override
    {
        if (sections_ && extension == rhi::RenderPassSections::extension)
            return static_cast<rhi::RenderPassSections*>(sections_.get());
        return extension == rhi::CompatiblePipelineBinding::extension
            ? static_cast<rhi::CompatiblePipelineBinding*>(this)
            : nullptr;
    }

    void setSections(const rhi::RenderPassSectionBudget& budget)
    {
        sections_ = core::makeUnique<rhi::PortableRenderPassSections>(*this, budget);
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
        if (const auto status = active_.validate(); !status)
            return rhi::CommandValidationResult::failure(status, commandCount_);
        if (pipeline.nativeHandleExposedToUpperLayer()) {
            return commandFail("WebGPU RHI render pipeline exposed native handle", commandCount_);
        }
        if (!nativePayload_) {
            return commandFail(
                "WebGPU RHI render pipeline bind requires a native command payload", commandCount_);
        }
        if (pipeline.bindlessAuthorization()
            || !pipeline.shaderReflection().bindlessContractVersion.empty())
            return commandFail("RHI-WEBGPU-BINDLESS-UNSUPPORTED", commandCount_);
        std::pmr::string diagnostics;
        auto nativePipeline = webGpuNativePayloadFor(pipeline);
        if (!nativePipeline)
            return commandFail("RHI-WEBGPU-RENDER-PIPELINE-NATIVE-PAYLOAD", commandCount_);
        const auto* layout = pipeline.layout();
        const bool sameLayout = preserved && layout && ordinaryLayout_.get() == layout
            && active_.validationMode() == rhi::CommandValidationMode::Runtime;
        if (!nativePayload_->recordGraphicsPipelineBind(
                nativePipeline, diagnostics, sameLayout ? preserved : nullptr)) {
            return commandFail(diagnostics, commandCount_);
        }
        pipelineLayout_ = layout;
        ordinaryLayout_ = preserved && layout
            ? core::LifetimeObserver<const rhi::PipelineLayout>{layout, layout->lifetimeTicket()}
            : core::LifetimeObserver<const rhi::PipelineLayout>{};
        shaderReflection_ = &pipeline.shaderReflection();
        pushBinding_ = pipeline.pushConstantBinding();
        pipelineTopology_ = pipeline.primitiveTopology();
        if (preserved && *preserved)
            *preserved = boundDescriptors_.preserveSetsForPipeline();
        if (!preserved || !*preserved)
            boundDescriptors_.resetBindings();
        pipelineBound_ = true;
        return commandOk(++commandCount_);
    }

    rhi::CommandValidationResult setViewport(const rhi::ViewportState& viewport) override
    {
        if (const auto status = active_.validate(); !status)
            return rhi::CommandValidationResult::failure(status, commandCount_);
        const auto valueResult = rhi::semantics::validateViewportCommand(viewport);
        if (!valueResult.success) {
            return commandFail(valueResult.diagnostics, commandCount_);
        }
        if (!pipelineBound_) {
            return commandFail(rhi::semantics::ViewportScissorDiagCode::kNoPipeline
                    + std::pmr::string("WebGPU RHI setViewport requires a bound pipeline"),
                commandCount_);
        }
        if (!nativePayload_) {
            return commandFail(rhi::semantics::ViewportScissorDiagCode::kNoExecPayload
                    + std::pmr::string("WebGPU RHI setViewport requires a native command payload"),
                commandCount_);
        }
        std::pmr::string diagnostics;
        if (!nativePayload_->recordSetViewport(viewport, diagnostics)) {
            return commandFail(diagnostics, commandCount_);
        }
        return commandOk(++commandCount_);
    }

    rhi::CommandValidationResult setScissor(const rhi::ScissorState& scissor) override
    {
        if (const auto status = active_.validate(); !status)
            return rhi::CommandValidationResult::failure(status, commandCount_);
        const auto valueResult = rhi::semantics::validateScissorCommand(scissor);
        if (!valueResult.success) {
            return commandFail(valueResult.diagnostics, commandCount_);
        }
        if (!pipelineBound_) {
            return commandFail(rhi::semantics::ViewportScissorDiagCode::kNoPipeline
                    + std::pmr::string("WebGPU RHI setScissor requires a bound pipeline"),
                commandCount_);
        }
        if (!nativePayload_) {
            return commandFail(rhi::semantics::ViewportScissorDiagCode::kNoExecPayload
                    + std::pmr::string("WebGPU RHI setScissor requires a native command payload"),
                commandCount_);
        }
        std::pmr::string diagnostics;
        if (!nativePayload_->recordSetScissor(scissor, diagnostics)) {
            return commandFail(diagnostics, commandCount_);
        }
        return commandOk(++commandCount_);
    }

    rhi::CommandValidationResult bindVertexBuffer(
        std::uint32_t slot, const rhi::GpuBuffer& buffer, std::uint64_t offsetBytes) override
    {
        if (const auto status = active_.validate(); !status)
            return rhi::CommandValidationResult::failure(status, commandCount_);
        if (maxVertexBufferSlots_ && slot >= *maxVertexBufferSlots_)
            return commandFail("RHI-VERTEX-INPUT-SLOT-CAPACITY", commandCount_);
        if (!webGpuRhiResourceRegistryMatches(buffer, registry_))
            return commandFail("RHI-WEBGPU-VERTEX-BUFFER-IDENTITY", commandCount_);
        if (!hasResourceUsage(buffer.desc().usage, rhi::ResourceUsage::VertexBuffer)
            || (offsetBytes & 3u) != 0u || offsetBytes >= buffer.desc().sizeBytes) {
            return commandFail(
                "WebGPU RHI vertex bind requires VertexBuffer usage and a valid aligned offset",
                commandCount_);
        }
        if (!nativePayload_) {
            return commandFail(
                "WebGPU RHI bindVertexBuffer requires a native command payload", commandCount_);
        }
        const auto nativeBuffer = webGpuNativePayloadFor(buffer);
        std::pmr::string diagnostics;
        if (!nativeBuffer
            || !nativePayload_->recordVertexBufferBind(
                slot, *nativeBuffer, offsetBytes, diagnostics, buffer.id())) {
            return commandFail(diagnostics, commandCount_);
        }
        return commandOk(++commandCount_);
    }

    rhi::CommandValidationResult bindIndexBuffer(
        const rhi::GpuBuffer& buffer, rhi::IndexFormat format, std::uint64_t offsetBytes) override
    {
        if (const auto status = active_.validate(); !status)
            return rhi::CommandValidationResult::failure(status, commandCount_);
        if (!webGpuRhiResourceRegistryMatches(buffer, registry_))
            return commandFail("RHI-WEBGPU-INDEX-BUFFER-IDENTITY", commandCount_);
        if (format != rhi::IndexFormat::Uint16 && format != rhi::IndexFormat::Uint32)
            return commandFail("RHI-INDEX-INPUT-FORMAT-UNKNOWN", commandCount_);
        const auto indexByteCount = format == rhi::IndexFormat::Uint16 ? 2u : 4u;
        if (!hasResourceUsage(buffer.desc().usage, rhi::ResourceUsage::IndexBuffer)
            || (offsetBytes & 3u) != 0u || offsetBytes > buffer.desc().sizeBytes
            || buffer.desc().sizeBytes - offsetBytes < indexByteCount) {
            return commandFail(
                "WebGPU RHI index bind requires IndexBuffer usage and a valid aligned range",
                commandCount_);
        }
        if (!nativePayload_) {
            return commandFail(
                "WebGPU RHI bindIndexBuffer requires a native command payload", commandCount_);
        }
        const auto nativeBuffer = webGpuNativePayloadFor(buffer);
        std::pmr::string diagnostics;
        if (!nativeBuffer
            || !nativePayload_->recordIndexBufferBind(*nativeBuffer,
                format,
                offsetBytes,
                diagnostics,
                buffer.id(),
                buffer.initializedIndexContent() ? &*buffer.initializedIndexContent() : nullptr)) {
            return commandFail(diagnostics, commandCount_);
        }
        return commandOk(++commandCount_);
    }

    rhi::CommandValidationResult bindDescriptorSet(std::uint32_t set,
        const rhi::DescriptorSet& descriptorSet,
        const std::uint32_t* dynamicOffsets,
        std::uint32_t dynamicOffsetCount) override
    {
        if (const auto status = active_.validate(); !status)
            return rhi::CommandValidationResult::failure(status, commandCount_);
        const auto trackingCapacity = boundDescriptors_.validateSetCapacity(set);
        if (!trackingCapacity.success)
            return commandFail(trackingCapacity.diagnostics, commandCount_);
        if (descriptorSet.stats().nativeHandleExposedToUpperLayer) {
            return commandFail("WebGPU RHI descriptor set exposed native handle", commandCount_);
        }
        const auto resources = rhi::validateDescriptorResources(
            descriptorSet, rhi::DescriptorContentRequirement::WrittenElements);
        if (!resources.success)
            return commandFail(resources.diagnostics, commandCount_);
        const auto layout =
            boundDescriptors_.validateSetLayout(pipelineLayout_, set, descriptorSet);
        if (!layout.success)
            return commandFail(layout.diagnostics, commandCount_);
        const auto dynamicValidation = rhi::validateDynamicOffsetArguments(
            descriptorSet.layout(), dynamicOffsets, dynamicOffsetCount);
        if (!dynamicValidation.success) {
            return commandFail(dynamicValidation.diagnostics, commandCount_);
        }
        if (!nativePayload_) {
            return commandFail(
                "WebGPU RHI render descriptor bind requires a native command payload",
                commandCount_);
        }
        std::pmr::string diagnostics;
        auto nativeDescriptorSet = webGpuNativePayloadFor(descriptorSet);
        if (!nativeDescriptorSet) {
            diagnostics = "RHI-WEBGPU-DESCRIPTOR-SET-NATIVE-PAYLOAD-MISSING";
        }
        if (!nativeDescriptorSet
            || !nativePayload_->recordRenderDescriptorSetBind(
                set, nativeDescriptorSet, dynamicOffsets, dynamicOffsetCount, diagnostics)) {
            return commandFail(diagnostics, commandCount_);
        }
        const auto tracked =
            boundDescriptors_.bindSet(set, descriptorSet, dynamicOffsets, dynamicOffsetCount);
        if (!tracked.success)
            return commandFail(tracked.diagnostics, commandCount_);
        return commandOk(++commandCount_);
    }

    rhi::CommandValidationResult bindDescriptorTable(
        std::uint32_t set, const rhi::DescriptorTable& table) override
    {
        if (const auto status = active_.validate(); !status)
            return rhi::CommandValidationResult::failure(status, commandCount_);
        const auto trackingCapacity = boundDescriptors_.validateTableCapacity(set);
        if (!trackingCapacity.success)
            return commandFail(trackingCapacity.diagnostics, commandCount_);
        const auto nativeTable = webGpuNativePayloadFor(table);
        if (!nativeTable)
            return commandFail("RHI-WEBGPU-DESCRIPTOR-TABLE-NATIVE-PAYLOAD-MISSING", commandCount_);
        if (!pipelineLayout_)
            return commandFail("pipeline must be bound before descriptor table", commandCount_);
        const auto slot =
            rhi::validateDescriptorTableSlot(pipelineLayout_->desc(), set, table.desc());
        if (!slot.success)
            return commandFail(slot.diagnostics, commandCount_);
        if (table.stats().nativeHandleExposedToUpperLayer) {
            return commandFail("WebGPU RHI descriptor table exposed native handle", commandCount_);
        }
        const auto resources = rhi::validateDescriptorResources(
            table, rhi::DescriptorContentRequirement::CompleteLayout);
        if (!resources.success)
            return commandFail(resources.diagnostics, commandCount_);
        if (!nativePayload_) {
            return commandFail("WebGPU RHI descriptor table bind requires a native command payload",
                commandCount_);
        }
        std::pmr::string diagnostics;
        if (!nativePayload_->recordRenderDescriptorSetBind(
                set, nativeTable, nullptr, 0u, diagnostics)) {
            return commandFail(diagnostics, commandCount_);
        }
        const auto tracked = boundDescriptors_.bindTable(set, table);
        if (!tracked.success)
            return commandFail(tracked.diagnostics, commandCount_);
        return commandOk(++commandCount_);
    }

    rhi::CommandValidationResult pushConstants(rhi::ShaderStage stages,
        std::uint32_t offsetBytes,
        std::uint32_t sizeBytes,
        const void* data) override
    {
        if (const auto status = active_.validate(); !status)
            return rhi::CommandValidationResult::failure(status, commandCount_);
        auto cmdResult =
            rhi::semantics::validatePushConstantCommand(stages, offsetBytes, sizeBytes, data);
        if (!cmdResult.success) {
            return commandFail(cmdResult.diagnostics, commandCount_);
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
            return commandFail(bindResult.diagnostics, commandCount_);
        }
        if (pushState_.hasUnconsumedUpdate()) {
            return commandFail(rhi::semantics::PushConstantDiagCode::kDuplicateUnconsumed
                    + std::pmr::string(
                        "push constants already set without intervening draw/dispatch"),
                commandCount_);
        }
        // P2 executable-payload gate: production encoder must fail without
        // native payload.  Only Null/explicit diagnostic fixture may be
        // recording-only.
        if (!nativePayload_) {
            return commandFail(rhi::semantics::PushConstantDiagCode::kNoExecPayload
                    + std::pmr::string("WebGPU push constants require a native command payload"),
                commandCount_);
        }
        std::pmr::string diagnostics;
        if (!nativePayload_->recordPushConstants(
                stages, offsetBytes, sizeBytes, data, diagnostics)) {
            return commandFail(diagnostics, commandCount_);
        }
        pushState_.onPush();
        return commandOk(++commandCount_);
    }

    rhi::CommandValidationResult executeSecondary(
        const rhi::SecondaryCommandBuffer& commandBuffer) override
    {
        if (const auto status = active_.validateConsumption(commandBuffer); !status)
            return rhi::CommandValidationResult::failure(status, commandCount_);
        const auto descriptorUse = boundDescriptors_.validateForExecution(pipelineLayout_,
            shaderReflection_,
            rhi::ShaderStage::Vertex | rhi::ShaderStage::Fragment);
        if (!descriptorUse.success)
            return commandFail(descriptorUse.diagnostics, commandCount_);
        const auto* secondary =
            dynamic_cast<const WebGpuRhiSecondaryCommandBuffer*>(&commandBuffer);
        if (!secondary || !nativePayload_) {
            return commandFail(
                "WebGPU RHI secondary command requires an executable CPU-replay payload",
                commandCount_);
        }
        // The private finished secondary type is published only after the
        // complete opt-in workload has passed its selected replay lowering.
        auto pendingPush = pushState_;
        for (const auto& command : secondary->commands()) {
            if (command.kind == WebGpuSecondaryCommandKind::PushConstants) {
                const auto binding = rhi::semantics::validatePushConstantBinding(pushBinding_,
                    pipelineLayout_,
                    rhi::ShaderStage::Vertex | rhi::ShaderStage::Fragment,
                    command.stages,
                    command.offsetBytes,
                    command.sizeBytes,
                    shaderReflection_,
                    active_.validationMode());
                if (!binding.success)
                    return commandFail(binding.diagnostics, commandCount_);
                if (pendingPush.hasUnconsumedUpdate())
                    return commandFail(
                        rhi::semantics::PushConstantDiagCode::kDuplicateUnconsumed, commandCount_);
                pendingPush.onPush();
            } else {
                pendingPush.onConsume();
            }
        }
        for (const auto& command : secondary->commands()) {
            core::pmr::String diagnostics;
            bool recorded = false;
            switch (command.kind) {
            case WebGpuSecondaryCommandKind::PushConstants:
                recorded = nativePayload_->recordPushConstants(command.stages,
                    command.offsetBytes,
                    command.sizeBytes,
                    secondary->pushData().data() + command.pushDataOffset,
                    diagnostics);
                break;
            case WebGpuSecondaryCommandKind::DrawIndexed:
                recorded = nativePayload_->recordDrawIndexed(command.vertexOrIndexCount,
                    command.instanceCount,
                    command.firstElement,
                    command.vertexOffset,
                    command.firstInstance,
                    diagnostics);
                break;
            case WebGpuSecondaryCommandKind::Draw:
                recorded = nativePayload_->recordDraw(command.vertexOrIndexCount,
                    command.instanceCount,
                    command.firstElement,
                    command.firstInstance,
                    diagnostics);
                break;
            }
            if (!recorded) {
                active_.fail();
                return commandFail(diagnostics.empty() ? "RHI-WEBGPU-SECONDARY-REPLAY-FAILED"
                                                       : std::string_view(diagnostics),
                    commandCount_);
            }
        }
        pushState_ = pendingPush;
        commandCount_ += secondary->commandCount();
        return commandOk(commandCount_);
    }

    rhi::CommandValidationResult executeRenderBundle(const rhi::RenderBundle& bundle) override;

    rhi::CommandValidationResult drawIndexed(std::uint32_t indexCount,
        std::uint32_t instanceCount,
        std::uint32_t firstIndex,
        std::int32_t vertexOffset,
        std::uint32_t firstInstance) override
    {
        if (const auto status = active_.validate(); !status)
            return rhi::CommandValidationResult::failure(status, commandCount_);
        const auto descriptorUse = boundDescriptors_.validateForExecution(pipelineLayout_,
            shaderReflection_,
            rhi::ShaderStage::Vertex | rhi::ShaderStage::Fragment);
        if (!descriptorUse.success)
            return commandFail(descriptorUse.diagnostics, commandCount_);
        if (indexCount == 0) {
            return commandFail("WebGPU RHI draw indexed requires indices", commandCount_);
        }
        if (!nativePayload_) {
            return commandFail(
                "WebGPU RHI indexed draw requires a native command payload", commandCount_);
        }
        std::pmr::string diagnostics;
        if (!nativePayload_->recordDrawIndexed(indexCount,
                instanceCount,
                firstIndex,
                vertexOffset,
                firstInstance,
                diagnostics,
                active_.validationMode())) {
            return commandFail(diagnostics, commandCount_);
        }
        pushState_.onConsume();
        return commandOk(++commandCount_);
    }

    rhi::CommandValidationResult drawIndexedIndirect(const rhi::GpuBuffer& indirectBuffer,
        std::uint64_t indirectOffset,
        std::uint32_t drawCount,
        std::uint32_t stride) override
    {
        if (const auto status = active_.validate(); !status)
            return rhi::CommandValidationResult::failure(status, commandCount_);
        const auto descriptorUse = boundDescriptors_.validateForExecution(pipelineLayout_,
            shaderReflection_,
            rhi::ShaderStage::Vertex | rhi::ShaderStage::Fragment);
        if (!descriptorUse.success)
            return commandFail(descriptorUse.diagnostics, commandCount_);
        if (!webGpuRhiResourceRegistryMatches(indirectBuffer, registry_))
            return commandFail("RHI-WEBGPU-INDIRECT-BUFFER-IDENTITY", commandCount_);
        const rhi::IndexedIndirectSequenceRange range(
            indirectBuffer.desc(), indirectOffset, drawCount, stride);
        if (!range.valid()) {
            return commandFail(
                "WebGPU RHI indirect draw has invalid args range or stride", commandCount_);
        }
        if (!nativePayload_) {
            return commandFail(
                "WebGPU RHI indirect draw requires a native command payload", commandCount_);
        }
        const auto nativeBuffer = webGpuNativePayloadFor(indirectBuffer);
        std::pmr::string diagnostics;
        if (!nativeBuffer
            || !nativePayload_->recordDrawIndexedIndirect(
                *nativeBuffer, indirectOffset, drawCount, stride, diagnostics)) {
            return commandFail(diagnostics.empty()
                    ? "WebGPU RHI indirect draw requires a tracked args buffer"
                    : diagnostics,
                commandCount_);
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
        if (const auto status = active_.validate(); !status)
            return rhi::CommandValidationResult::failure(status, commandCount_);
        const auto descriptorUse = boundDescriptors_.validateForExecution(pipelineLayout_,
            shaderReflection_,
            rhi::ShaderStage::Vertex | rhi::ShaderStage::Fragment);
        if (!descriptorUse.success)
            return commandFail(descriptorUse.diagnostics, commandCount_);
        if (!webGpuRhiResourceRegistryMatches(argsBuffer, registry_)
            || !webGpuRhiResourceRegistryMatches(countBuffer, registry_))
            return commandFail("RHI-WEBGPU-INDIRECT-BUFFER-IDENTITY", commandCount_);
        const rhi::IndexedIndirectSequenceRange range(
            argsBuffer.desc(), argsOffset, maxDrawCount, stride);
        if (!range.valid()
            || !hasResourceUsage(countBuffer.desc().usage, rhi::ResourceUsage::IndirectBuffer)
            || countOffset % sizeof(std::uint32_t)
            || !core::containsUnsignedRange(std::uint64_t{0u},
                countBuffer.desc().sizeBytes,
                countOffset,
                std::uint64_t{sizeof(std::uint32_t)})) {
            return commandFail(
                "WebGPU RHI indirect draw count has invalid args/count range or stride",
                commandCount_);
        }
        if (!nativePayload_) {
            return commandFail(
                "WebGPU RHI indirect draw count requires a native command payload", commandCount_);
        }
        const auto nativeArgs = webGpuNativePayloadFor(argsBuffer);
        const auto nativeCount = webGpuNativePayloadFor(countBuffer);
        std::pmr::string diagnostics;
        if (!nativeArgs || !nativeCount
            || !nativePayload_->recordDrawIndexedIndirectCount(*nativeArgs,
                argsOffset,
                *nativeCount,
                countOffset,
                maxDrawCount,
                stride,
                diagnostics)) {
            return commandFail(diagnostics.empty()
                    ? "WebGPU RHI indirect draw count requires tracked args and count buffers"
                    : diagnostics,
                commandCount_);
        }
        pushState_.onConsume();
        return commandOk(++commandCount_);
    }

    rhi::CommandValidationResult draw(std::uint32_t vertexCount,
        std::uint32_t instanceCount,
        std::uint32_t firstVertex,
        std::uint32_t firstInstance) override
    {
        if (const auto status = active_.validate(); !status)
            return rhi::CommandValidationResult::failure(status, commandCount_);
        const auto descriptorUse = boundDescriptors_.validateForExecution(pipelineLayout_,
            shaderReflection_,
            rhi::ShaderStage::Vertex | rhi::ShaderStage::Fragment);
        if (!descriptorUse.success)
            return commandFail(descriptorUse.diagnostics, commandCount_);
        if (vertexCount == 0) {
            return commandFail("WebGPU RHI draw requires vertices", commandCount_);
        }
        if (!nativePayload_) {
            return commandFail("WebGPU RHI draw requires a native command payload", commandCount_);
        }
        std::pmr::string diagnostics;
        if (!nativePayload_->recordDraw(
                vertexCount, instanceCount, firstVertex, firstInstance, diagnostics)) {
            return commandFail(diagnostics, commandCount_);
        }
        pushState_.onConsume();
        return commandOk(++commandCount_);
    }

    rhi::CommandValidationResult writeTimestamp(
        const rhi::QueryPool& queryPool, std::uint32_t queryIndex) override
    {
        if (const auto status = active_.validate(); !status)
            return rhi::CommandValidationResult::failure(status, commandCount_);
        if (timestampDiagnostic_)
            return commandFail(timestampDiagnostic_, commandCount_);
        if (!nativePayload_) {
            return commandFail(
                "WebGPU RHI timestamp write requires a native command payload", commandCount_);
        }
        std::pmr::string diagnostics;
        if (!nativePayload_->recordTimestamp(queryPool, queryIndex, diagnostics)) {
            return commandFail(diagnostics, commandCount_);
        }
        return commandOk(++commandCount_);
    }

    /// WebGPU does not support subpasses. The FrameGraph compiler guarantees
    /// this is never called on WebGPU by auto-lowering SubpassGraph to
    /// separate passes. If called directly, it is a programming error.
    rhi::CommandValidationResult nextSubpass() override
    {
        if (const auto status = active_.validate(); !status)
            return rhi::CommandValidationResult::failure(status, commandCount_);
        return commandFail("WebGPU RHI does not support subpasses", commandCount_);
    }

    std::uint32_t currentSubpassIndex() const override { return 0; }

    rhi::CommandValidationResult end() override
    {
        if (const auto status = active_.validate(); !status)
            return rhi::CommandValidationResult::failure(status, commandCount_);
        if (sections_ && !sections_->completed())
            return commandFail("RHI-PORTABLE-SECTIONS-NOT-EXECUTED", commandCount_);
        auto endAttempt = active_.beginEnd();
        if (!nativePayload_) {
            return commandFail(
                "WebGPU RHI render pass end requires a native command payload", commandCount_);
        }
        std::pmr::string diagnostics;
        if (!nativePayload_->recordRenderPassEnd(diagnostics)) {
            return commandFail(diagnostics, commandCount_);
        }
        /* End is committed after bookkeeping. */
        pushState_.onPassEnd();
        boundDescriptors_.reset();
        endAttempt.commit();
        return commandOk(++commandCount_);
    }

private:
    core::UniquePtr<rhi::PortableRenderPassSections> sections_;
    rhi::BoundDescriptorSlots boundDescriptors_;
    core::LifetimeObserver<const rhi::PipelineLayout> ordinaryLayout_;
    std::uint32_t& commandCount_;
    rhi::RecordingPassScope active_;
    std::uint64_t recordingIdentity_ = 0u;
    bool indirectFirstInstanceEnabled_ = false;
    rhi::RenderPassDesc passDesc_;
    std::shared_ptr<WebGpuRhiResourceRegistry> registry_;
    std::shared_ptr<WebGpuNativeCommandPayload> nativePayload_;
    const rhi::semantics::NativeBackendCapabilityContract* capabilityContract_ = nullptr;
    const char* const timestampDiagnostic_ = capabilityContract_
        ? rhi::semantics::timestampCommandDiagnostic(*capabilityContract_)
        : "WebGPU RHI timestamp write has no capability contract";

    const rhi::PipelineLayout* pipelineLayout_ = nullptr;
    const rhi::ShaderReflectionDesc* shaderReflection_ = nullptr;
    rhi::semantics::PushConstantBindingFacts pushBinding_;
    rhi::PrimitiveTopology pipelineTopology_ = rhi::PrimitiveTopology::TriangleList;
    rhi::semantics::PushConstantConsumptionState pushState_;
    bool pipelineBound_ = false; // L2 gate for setViewport/setScissor
    std::optional<std::uint32_t> maxVertexBufferSlots_;
};

class WebGpuRhiComputePassEncoder final : public rhi::ComputePassEncoder {
public:
    WebGpuRhiComputePassEncoder(std::uint32_t& commandCount,
        rhi::RecordingLifecycle& active,
        std::shared_ptr<WebGpuNativeCommandPayload> nativePayload,
        const rhi::semantics::NativeBackendCapabilityContract* capabilityContract)
        : commandCount_(commandCount), active_(active), boundDescriptors_(active),
          nativePayload_(std::move(nativePayload)), capabilityContract_(capabilityContract)
    {}

    void* queryInterface(std::string_view) noexcept override { return nullptr; }

    rhi::CommandValidationResult setPipeline(const rhi::ComputePipeline& pipeline) override
    {
        if (const auto status = active_.validate(); !status)
            return rhi::CommandValidationResult::failure(status, commandCount_);
        if (pipeline.nativeHandleExposedToUpperLayer()) {
            return commandFail("WebGPU RHI compute pipeline exposed native handle", commandCount_);
        }
        if (!nativePayload_) {
            return commandFail("WebGPU RHI compute pipeline bind requires a native command payload",
                commandCount_);
        }
        if (pipeline.bindlessAuthorization()
            || !pipeline.shaderReflection().bindlessContractVersion.empty())
            return commandFail("RHI-WEBGPU-BINDLESS-UNSUPPORTED", commandCount_);
        std::pmr::string diagnostics;
        auto nativePipeline = webGpuNativePayloadFor(pipeline);
        if (!nativePipeline)
            return commandFail("RHI-WEBGPU-COMPUTE-PIPELINE-NATIVE-PAYLOAD", commandCount_);
        if (!nativePayload_->recordComputePipelineBind(nativePipeline, diagnostics))
            return commandFail(diagnostics, commandCount_);
        pipelineLayout_ = pipeline.layout();
        shaderReflection_ = &pipeline.shaderReflection();
        pushBinding_ = pipeline.pushConstantBinding();
        boundDescriptors_.resetBindings();
        return commandOk(++commandCount_);
    }

    rhi::CommandValidationResult bindDescriptorSet(std::uint32_t set,
        const rhi::DescriptorSet& descriptorSet,
        const std::uint32_t* dynamicOffsets,
        std::uint32_t dynamicOffsetCount) override
    {
        if (const auto status = active_.validate(); !status)
            return rhi::CommandValidationResult::failure(status, commandCount_);
        const auto trackingCapacity = boundDescriptors_.validateSetCapacity(set);
        if (!trackingCapacity.success)
            return commandFail(trackingCapacity.diagnostics, commandCount_);
        if (descriptorSet.stats().nativeHandleExposedToUpperLayer) {
            return commandFail("WebGPU RHI descriptor set exposed native handle", commandCount_);
        }
        const auto resources = rhi::validateDescriptorResources(
            descriptorSet, rhi::DescriptorContentRequirement::WrittenElements);
        if (!resources.success)
            return commandFail(resources.diagnostics, commandCount_);
        const auto layout =
            boundDescriptors_.validateSetLayout(pipelineLayout_, set, descriptorSet);
        if (!layout.success)
            return commandFail(layout.diagnostics, commandCount_);
        const auto dynamicValidation = rhi::validateDynamicOffsetArguments(
            descriptorSet.layout(), dynamicOffsets, dynamicOffsetCount);
        if (!dynamicValidation.success) {
            return commandFail(dynamicValidation.diagnostics, commandCount_);
        }
        if (!nativePayload_) {
            return commandFail(
                "WebGPU RHI compute descriptor bind requires a native command payload",
                commandCount_);
        }
        std::pmr::string diagnostics;
        auto nativeDescriptorSet = webGpuNativePayloadFor(descriptorSet);
        if (!nativeDescriptorSet)
            return commandFail("RHI-WEBGPU-DESCRIPTOR-SET-NATIVE-PAYLOAD-MISSING", commandCount_);
        if (!nativeDescriptorSet
            || !nativePayload_->recordDescriptorSetBind(
                set, nativeDescriptorSet, dynamicOffsets, dynamicOffsetCount, diagnostics)) {
            return commandFail(diagnostics, commandCount_);
        }
        const auto tracked =
            boundDescriptors_.bindSet(set, descriptorSet, dynamicOffsets, dynamicOffsetCount);
        if (!tracked.success)
            return commandFail(tracked.diagnostics, commandCount_);
        return commandOk(++commandCount_);
    }

    rhi::CommandValidationResult bindDescriptorTable(
        std::uint32_t set, const rhi::DescriptorTable& table) override
    {
        if (const auto status = active_.validate(); !status)
            return rhi::CommandValidationResult::failure(status, commandCount_);
        const auto trackingCapacity = boundDescriptors_.validateTableCapacity(set);
        if (!trackingCapacity.success)
            return commandFail(trackingCapacity.diagnostics, commandCount_);
        const auto nativeTable = webGpuNativePayloadFor(table);
        if (!nativeTable)
            return commandFail("RHI-WEBGPU-DESCRIPTOR-TABLE-NATIVE-PAYLOAD-MISSING", commandCount_);
        if (!pipelineLayout_)
            return commandFail("pipeline must be bound before descriptor table", commandCount_);
        const auto slot =
            rhi::validateDescriptorTableSlot(pipelineLayout_->desc(), set, table.desc());
        if (!slot.success)
            return commandFail(slot.diagnostics, commandCount_);
        if (table.stats().nativeHandleExposedToUpperLayer) {
            return commandFail("WebGPU RHI descriptor table exposed native handle", commandCount_);
        }
        const auto resources = rhi::validateDescriptorResources(
            table, rhi::DescriptorContentRequirement::CompleteLayout);
        if (!resources.success)
            return commandFail(resources.diagnostics, commandCount_);
        if (!nativePayload_) {
            return commandFail("WebGPU RHI descriptor table bind requires a native command payload",
                commandCount_);
        }
        std::pmr::string diagnostics;
        if (!nativePayload_->recordDescriptorSetBind(set, nativeTable, nullptr, 0u, diagnostics)) {
            return commandFail(diagnostics, commandCount_);
        }
        const auto tracked = boundDescriptors_.bindTable(set, table);
        if (!tracked.success)
            return commandFail(tracked.diagnostics, commandCount_);
        return commandOk(++commandCount_);
    }

    rhi::CommandValidationResult pushConstants(rhi::ShaderStage stages,
        std::uint32_t offsetBytes,
        std::uint32_t sizeBytes,
        const void* data) override
    {
        if (const auto status = active_.validate(); !status)
            return rhi::CommandValidationResult::failure(status, commandCount_);
        auto cmdResult =
            rhi::semantics::validatePushConstantCommand(stages, offsetBytes, sizeBytes, data);
        if (!cmdResult.success) {
            return commandFail(cmdResult.diagnostics, commandCount_);
        }
        auto bindResult = rhi::semantics::validatePushConstantBinding(pushBinding_,
            pipelineLayout_,
            rhi::ShaderStage::Compute,
            stages,
            offsetBytes,
            sizeBytes,
            shaderReflection_,
            active_.validationMode());
        if (!bindResult.success) {
            return commandFail(bindResult.diagnostics, commandCount_);
        }
        if (pushState_.hasUnconsumedUpdate()) {
            return commandFail(rhi::semantics::PushConstantDiagCode::kDuplicateUnconsumed
                    + std::pmr::string("push constants already set without intervening dispatch"),
                commandCount_);
        }
        // P2 executable-payload gate.
        if (!nativePayload_) {
            return commandFail(rhi::semantics::PushConstantDiagCode::kNoExecPayload
                    + std::pmr::string(
                        "WebGPU compute push constants require a native command payload"),
                commandCount_);
        }
        std::pmr::string diagnostics;
        if (!nativePayload_->recordPushConstants(
                stages, offsetBytes, sizeBytes, data, diagnostics)) {
            return commandFail(diagnostics, commandCount_);
        }
        pushState_.onPush();
        return commandOk(++commandCount_);
    }

    rhi::CommandValidationResult dispatchIndirect(
        const rhi::GpuBuffer& indirectBuffer, std::uint64_t indirectOffset) override
    {
        if (const auto status = active_.validate(); !status)
            return rhi::CommandValidationResult::failure(status, commandCount_);
        const auto descriptorUse = boundDescriptors_.validateForExecution(
            pipelineLayout_, shaderReflection_, rhi::ShaderStage::Compute);
        if (!descriptorUse.success)
            return commandFail(descriptorUse.diagnostics, commandCount_);
        if ((indirectOffset & 3u) != 0u
            || !hasResourceUsage(indirectBuffer.desc().usage, rhi::ResourceUsage::IndirectBuffer)
            || indirectOffset > indirectBuffer.desc().sizeBytes
            || indirectBuffer.desc().sizeBytes - indirectOffset < 12u) {
            return commandFail(
                "WebGPU RHI indirect dispatch has invalid args range or alignment", commandCount_);
        }
        if (!nativePayload_) {
            return commandFail(
                "WebGPU RHI indirect dispatch requires a native command payload", commandCount_);
        }
        return commandFail(rhi::semantics::kIndirectDispatchContentUnproven, commandCount_);
    }

    rhi::CommandValidationResult dispatch(
        std::uint32_t x, std::uint32_t y, std::uint32_t z) override
    {
        if (const auto status = active_.validate(); !status)
            return rhi::CommandValidationResult::failure(status, commandCount_);
        const auto descriptorUse = boundDescriptors_.validateForExecution(
            pipelineLayout_, shaderReflection_, rhi::ShaderStage::Compute);
        if (!descriptorUse.success)
            return commandFail(descriptorUse.diagnostics, commandCount_);
        if (const auto groups = active_.validateDispatchGroups({x, y, z}); !groups)
            return rhi::CommandValidationResult::failure(groups, commandCount_);
        if (!nativePayload_) {
            return commandFail(
                "WebGPU RHI dispatch requires a native command payload", commandCount_);
        }
        std::pmr::string diagnostics;
        if (!nativePayload_->recordDispatch(x, y, z, diagnostics)) {
            return commandFail(diagnostics, commandCount_);
        }
        pushState_.onConsume();
        return commandOk(++commandCount_);
    }

    rhi::CommandValidationResult writeTimestamp(
        const rhi::QueryPool& queryPool, std::uint32_t queryIndex) override
    {
        if (const auto status = active_.validate(); !status)
            return rhi::CommandValidationResult::failure(status, commandCount_);
        if (timestampDiagnostic_)
            return commandFail(timestampDiagnostic_, commandCount_);
        if (!nativePayload_) {
            return commandFail(
                "WebGPU RHI timestamp write requires a native command payload", commandCount_);
        }
        std::pmr::string diagnostics;
        if (!nativePayload_->recordTimestamp(queryPool, queryIndex, diagnostics)) {
            return commandFail(diagnostics, commandCount_);
        }
        return commandOk(++commandCount_);
    }

    rhi::CommandValidationResult end() override
    {
        if (const auto status = active_.validate(); !status)
            return rhi::CommandValidationResult::failure(status, commandCount_);
        auto endAttempt = active_.beginEnd();
        if (!nativePayload_) {
            return commandFail(
                "WebGPU RHI compute pass end requires a native command payload", commandCount_);
        }
        std::pmr::string diagnostics;
        if (!nativePayload_->recordComputePassEnd(diagnostics)) {
            return commandFail(diagnostics, commandCount_);
        }
        /* End is committed after bookkeeping. */
        pushState_.onPassEnd();
        boundDescriptors_.reset();
        endAttempt.commit();
        return commandOk(++commandCount_);
    }

private:
    rhi::BoundDescriptorSlots boundDescriptors_;
    std::uint64_t recordingIdentity_ = 0u;
    std::uint32_t& commandCount_;
    rhi::RecordingPassScope active_;
    std::shared_ptr<WebGpuNativeCommandPayload> nativePayload_;
    const rhi::semantics::NativeBackendCapabilityContract* capabilityContract_ = nullptr;
    const char* const timestampDiagnostic_ = capabilityContract_
        ? rhi::semantics::timestampCommandDiagnostic(*capabilityContract_)
        : "WebGPU RHI timestamp write has no capability contract";

    const rhi::PipelineLayout* pipelineLayout_ = nullptr;
    const rhi::ShaderReflectionDesc* shaderReflection_ = nullptr;
    rhi::semantics::PushConstantBindingFacts pushBinding_;
    rhi::semantics::PushConstantConsumptionState pushState_;
};

class WebGpuRhiTransferPassEncoder final : public rhi::TransferPassEncoder {
public:
    WebGpuRhiTransferPassEncoder(std::uint32_t& commandCount,
        rhi::RecordingLifecycle& active,
        std::shared_ptr<WebGpuRhiResourceRegistry> registry,
        std::shared_ptr<WebGpuNativeCommandPayload> nativePayload,
        std::shared_ptr<WebGpuRhiStagingUploadPool> stagingUploadPool,
        const rhi::semantics::NativeBackendCapabilityContract* capabilityContract)
        : commandCount_(commandCount), active_(active), registry_(std::move(registry)),
          nativePayload_(std::move(nativePayload)), capabilityContract_(capabilityContract),
          stagingUploadPool_(std::move(stagingUploadPool))
    {}

    rhi::CommandValidationResult copyBufferToBuffer(std::uint64_t sizeBytes) override
    {
        if (const auto status = active_.validate(); !status)
            return rhi::CommandValidationResult::failure(status, commandCount_);
        if (sizeBytes == 0u) {
            return commandFail("WebGPU RHI copy requires non-zero bytes", commandCount_);
        }
        // This legacy overload carries no source or destination resource ID,
        // offsets, or usage contract. It can never lower to
        // wgpuCommandEncoderCopyBufferToBuffer; use BufferCopyDesc instead.
        return commandFail(
            "WebGPU RHI buffer copy requires explicit source and destination resources",
            commandCount_);
    }

    rhi::CommandValidationResult copyBufferToBuffer(const rhi::BufferCopyDesc& desc) override
    {
        if (const auto status = active_.validate(); !status)
            return rhi::CommandValidationResult::failure(status, commandCount_);
        if (!desc.sourceBuffer.isValid() || !desc.destinationBuffer.isValid()
            || desc.sizeBytes == 0u || (desc.sourceOffsetBytes & 3u) != 0u
            || (desc.destinationOffsetBytes & 3u) != 0u || (desc.sizeBytes & 3u) != 0u) {
            return commandFail(
                "WebGPU RHI buffer copy requires valid resources and 4-byte-aligned ranges",
                commandCount_);
        }
        const auto source = findResource(registry_, desc.sourceBuffer);
        const auto destination = findResource(registry_, desc.destinationBuffer);
        if (destination && destination->gpuTransferWritesSealed)
            return commandFail("RHI-BUFFER-GPU-WRITES-SEALED", commandCount_);
        if (!source || !destination || source->kind != rhi::DescriptorResourceKind::Buffer
            || destination->kind != rhi::DescriptorResourceKind::Buffer
            || !hasResourceUsage(source->bufferUsage, rhi::ResourceUsage::CopySrc)
            || !hasResourceUsage(destination->bufferUsage, rhi::ResourceUsage::CopyDst)
            || desc.sourceOffsetBytes > source->bufferDesc.sizeBytes
            || desc.sizeBytes > source->bufferDesc.sizeBytes - desc.sourceOffsetBytes
            || desc.destinationOffsetBytes > destination->bufferDesc.sizeBytes
            || desc.sizeBytes > destination->bufferDesc.sizeBytes - desc.destinationOffsetBytes) {
            return commandFail(
                "WebGPU RHI buffer copy resource usage or range is invalid", commandCount_);
        }
        if (!nativePayload_) {
            return commandFail(
                "WebGPU RHI buffer copy requires a native command payload", commandCount_);
        }
        std::pmr::string diagnostics;
        if (!source->buffer || !destination->buffer
            || !nativePayload_->recordBufferCopy(
                *source->buffer, *destination->buffer, desc, diagnostics)) {
            return commandFail(diagnostics, commandCount_);
        }
        return commandOk(++commandCount_);
    }

    rhi::CommandValidationResult copyBufferToTexture(
        const rhi::BufferToTextureCopyDesc& desc) override
    {
        if (const auto status = active_.validate(); !status)
            return rhi::CommandValidationResult::failure(status, commandCount_);
        if (!desc.mipLayouts.empty()) {
            return commandFail(
                "RHI-WEBGPU-BUFFER-TEXTURE-PER-MIP-LAYOUT-NOT-LOWERED", commandCount_);
        }
        if (!desc.sourceBuffer.isValid() || !desc.destinationTexture.isValid()) {
            return commandFail(
                "WebGPU RHI buffer-to-texture copy requires resources", commandCount_);
        }
        const auto source = findResource(registry_, desc.sourceBuffer);
        const auto destination = findResource(registry_, desc.destinationTexture);
        if (!source || !destination || source->kind != rhi::DescriptorResourceKind::Buffer
            || destination->kind != rhi::DescriptorResourceKind::TextureView
            || !hasResourceUsage(source->bufferUsage, rhi::ResourceUsage::CopySrc)
            || !hasTextureUsage(destination->textureUsage, rhi::TextureUsage::CopyDst)
            || !rhi::semantics::TextureTransferValidation::copyLayoutValid(destination->textureDesc,
                desc.textureSubresources,
                desc.extent,
                desc.bytesPerRow,
                desc.rowsPerImage,
                desc.bufferOffsetBytes,
                source->bufferDesc.sizeBytes)) {
            return commandFail(
                "WebGPU RHI buffer-to-texture copy resource, range, format or layout is invalid",
                commandCount_);
        }
        if (!nativePayload_) {
            return commandFail(
                "WebGPU RHI buffer-to-texture copy requires a native command payload",
                commandCount_);
        }
        std::pmr::string diagnostics;
        if (!source->buffer || !destination->texture
            || !nativePayload_->recordBufferToTextureCopy(
                *source->buffer, *destination->texture, desc, diagnostics)) {
            return commandFail(diagnostics, commandCount_);
        }
        return commandOk(++commandCount_);
    }

    rhi::CommandValidationResult copyTextureToBuffer(
        const rhi::TextureToBufferCopyDesc& desc) override
    {
        if (const auto status = active_.validate(); !status)
            return rhi::CommandValidationResult::failure(status, commandCount_);
        if (!desc.mipLayouts.empty()) {
            return commandFail(
                "RHI-WEBGPU-TEXTURE-BUFFER-PER-MIP-LAYOUT-NOT-LOWERED", commandCount_);
        }
        if (!desc.sourceTexture.isValid() || !desc.destinationBuffer.isValid()) {
            return commandFail(
                "WebGPU RHI texture-to-buffer copy requires resources", commandCount_);
        }
        const auto source = findResource(registry_, desc.sourceTexture);
        const auto destination = findResource(registry_, desc.destinationBuffer);
        if (destination && destination->gpuTransferWritesSealed)
            return commandFail("RHI-BUFFER-GPU-WRITES-SEALED", commandCount_);
        if (!source || !destination || source->kind != rhi::DescriptorResourceKind::TextureView
            || destination->kind != rhi::DescriptorResourceKind::Buffer
            || !hasTextureUsage(source->textureUsage, rhi::TextureUsage::CopySrc)
            || !hasResourceUsage(destination->bufferUsage, rhi::ResourceUsage::CopyDst)
            || !rhi::semantics::TextureTransferValidation::copyLayoutValid(source->textureDesc,
                desc.textureSubresources,
                desc.extent,
                desc.bytesPerRow,
                desc.rowsPerImage,
                desc.bufferOffsetBytes,
                destination->bufferDesc.sizeBytes)) {
            return commandFail(
                "WebGPU RHI texture-to-buffer copy resource, range, format or layout is invalid",
                commandCount_);
        }
        if (!nativePayload_) {
            return commandFail(
                "WebGPU RHI texture-to-buffer copy requires a native command payload",
                commandCount_);
        }
        std::pmr::string diagnostics;
        if (!source->texture || !destination->buffer
            || !nativePayload_->recordTextureToBufferCopy(
                *source->texture, *destination->buffer, desc, diagnostics)) {
            return commandFail(diagnostics, commandCount_);
        }
        return commandOk(++commandCount_);
    }

    rhi::CommandValidationResult copyTextureToTexture(
        const rhi::TextureToTextureCopyDesc& desc) override
    {
        if (const auto status = active_.validate(); !status)
            return rhi::CommandValidationResult::failure(status, commandCount_);
        if (!desc.mipLayouts.empty()) {
            return commandFail("RHI-WEBGPU-TEXTURE-COPY-PER-MIP-LAYOUT-NOT-LOWERED", commandCount_);
        }
        if (!desc.sourceTexture.isValid() || !desc.destinationTexture.isValid()) {
            return commandFail("WebGPU RHI texture copy requires resources", commandCount_);
        }
        const auto source = findResource(registry_, desc.sourceTexture);
        const auto destination = findResource(registry_, desc.destinationTexture);
        if (!source || !destination || source->kind != rhi::DescriptorResourceKind::TextureView
            || destination->kind != rhi::DescriptorResourceKind::TextureView
            || !hasTextureUsage(source->textureUsage, rhi::TextureUsage::CopySrc)
            || !hasTextureUsage(destination->textureUsage, rhi::TextureUsage::CopyDst)
            || source->textureDesc.format != destination->textureDesc.format
            || desc.sourceSubresources.arrayLayerCount
                != desc.destinationSubresources.arrayLayerCount
            || !rhi::semantics::TextureTransferValidation::copyExtentValid(
                source->textureDesc, desc.sourceSubresources, desc.extent)
            || !rhi::semantics::TextureTransferValidation::copyExtentValid(
                destination->textureDesc, desc.destinationSubresources, desc.extent)) {
            return commandFail(
                "WebGPU RHI texture copy resource, range, format or extent is invalid",
                commandCount_);
        }
        if (!nativePayload_) {
            return commandFail(
                "WebGPU RHI texture-to-texture copy requires a native command payload",
                commandCount_);
        }
        std::pmr::string diagnostics;
        if (!source->texture || !destination->texture
            || !nativePayload_->recordTextureToTextureCopy(
                *source->texture, *destination->texture, desc, diagnostics)) {
            return commandFail(diagnostics, commandCount_);
        }
        return commandOk(++commandCount_);
    }

    rhi::CommandValidationResult uploadBuffer(const rhi::UploadBufferDesc& desc) override
    {
        if (const auto status = active_.validate(); !status)
            return rhi::CommandValidationResult::failure(status, commandCount_);
        if (!desc.backendOwnedStaging || desc.stagingIntent != rhi::StagingIntent::Upload
            || desc.sizeBytes == 0 || !desc.sourceUploadBuffer.isValid()
            || !desc.destinationResource.isValid()) {
            return commandFail("WebGPU RHI upload requires backend-owned staging, source buffer, "
                               "destination buffer, and bytes",
                commandCount_);
        }
        if (!stagingUploadPool_) {
            return commandFail(
                "WebGPU RHI upload requires a backend-owned staging pool", commandCount_);
        }
        const auto source = findResource(registry_, desc.sourceUploadBuffer);
        const auto destination = findResource(registry_, desc.destinationResource);
        if (destination && destination->gpuTransferWritesSealed)
            return commandFail("RHI-BUFFER-GPU-WRITES-SEALED", commandCount_);
        if (!source || !destination || source->kind != rhi::DescriptorResourceKind::Buffer
            || destination->kind != rhi::DescriptorResourceKind::Buffer
            || !hasResourceUsage(source->bufferUsage, rhi::ResourceUsage::CopySrc)
            || !hasResourceUsage(destination->bufferUsage, rhi::ResourceUsage::CopyDst)
            || desc.sizeBytes > source->bufferDesc.sizeBytes
            || desc.sizeBytes > destination->bufferDesc.sizeBytes) {
            return commandFail(
                "WebGPU RHI upload source or destination buffer usage/range is invalid",
                commandCount_);
        }
        if (!nativePayload_) {
            return commandFail(
                "WebGPU RHI upload requires a native command payload", commandCount_);
        }
        // `sourceUploadBuffer` is already the explicit backend-owned upload
        // resource. WebGPU copies it directly in the native command encoder;
        // reserving another staging-ring slice here only accounts phantom
        // memory and can exhaust the ring while the real source buffer remains
        // valid. Texture uploads still reserve their actual caller-byte
        // footprint because queue.writeTexture copies from host memory.
        const auto copy = rhi::BufferCopyDesc{
            desc.sourceUploadBuffer,
            desc.destinationResource,
            0,
            0,
            desc.sizeBytes,
        };
        const auto copied = copyBufferToBuffer(copy);
        return copied;
    }

    rhi::CommandValidationResult uploadTexture(const rhi::UploadTextureDesc& desc) override
    {
        if (const auto status = active_.validate(); !status)
            return rhi::CommandValidationResult::failure(status, commandCount_);
        if (!desc.backendOwnedStaging || desc.stagingIntent != rhi::StagingIntent::Upload
            || desc.pixelDataSize == 0 || desc.pixelData == nullptr) {
            return commandFail(
                "WebGPU RHI texture upload requires backend-owned staging and valid pixel data",
                commandCount_);
        }
        if (!desc.mipLayouts.empty() || desc.subresources.mipLevelCount != 1u) {
            return commandFail(
                "RHI-WEBGPU-TEXTURE-UPLOAD-PER-MIP-LAYOUT-NOT-LOWERED", commandCount_);
        }
        if (!stagingUploadPool_) {
            return commandFail(
                "WebGPU RHI texture upload requires a backend-owned staging pool", commandCount_);
        }
        if (!nativePayload_) {
            return commandFail(
                "WebGPU RHI texture upload requires a native command payload", commandCount_);
        }
        if (nativePayload_->owningTextureUpload()) {
            std::pmr::string diagnostic;
            const auto destination = findResource(registry_, desc.destinationTexture);
            if (!destination || !destination->texture)
                return commandFail("RHI-PROTOTYPE-BATCH-ORIGINAL-RESOURCE", commandCount_);
            if (!nativePayload_->recordOwnedTextureUpload(
                    *destination->texture, desc, stagingUploadPool_, diagnostic))
                return commandFail(diagnostic, commandCount_);
            return commandOk(++commandCount_);
        }
        // Only the original immediate queue-write payload is implemented.
        // Refuse persistent staging before resource lookup or native mutation.
        if (const auto* id = nativePayload_->preparedRecordingDiagnostic())
            return commandFail(id, commandCount_);
        if (!stagingUploadPool_->prefersQueueWrite()) {
            return commandFail("RHI-WEBGPU-STAGING-COPY-PATH-UNAVAILABLE", commandCount_);
        }
        const auto destination = findResource(registry_, desc.destinationTexture);
        if (!destination || destination->kind != rhi::DescriptorResourceKind::TextureView
            || !hasTextureUsage(destination->textureUsage, rhi::TextureUsage::CopyDst)
            || desc.format == rhi::TextureFormat::Unknown
            || desc.format != destination->textureDesc.format
            || (desc.mipLevel != 0u && desc.mipLevel != desc.subresources.baseMipLevel)
            || (desc.arrayLayer != 0u && desc.arrayLayer != desc.subresources.baseArrayLayer)
            || !rhi::semantics::TextureTransferValidation::textureUploadRegionValid(
                destination->textureDesc, desc.subresources, desc.extent, desc.destinationOffset)
            || !rhi::semantics::TextureTransferValidation::copyLayoutValid(destination->textureDesc,
                desc.subresources,
                desc.extent,
                desc.bytesPerRow,
                desc.rowsPerImage,
                0u,
                desc.pixelDataSize)) {
            return commandFail(
                "WebGPU RHI texture upload destination, range, format or layout is invalid",
                commandCount_);
        }
        const auto sliceCount = rhi::semantics::TextureTransferValidation::copySliceCount(
            destination->textureDesc, desc.subresources, desc.extent);
        const auto rowsPerImage = static_cast<std::uint64_t>(desc.rowsPerImage);
        const auto sliceCount64 = static_cast<std::uint64_t>(sliceCount);
        if (rowsPerImage == 0u || sliceCount64 == 0u
            || rowsPerImage > std::numeric_limits<std::uint64_t>::max() / sliceCount64) {
            return commandFail(
                "WebGPU RHI texture upload staging size overflows the native copy contract",
                commandCount_);
        }
        // rowsPerImage is expressed in texel rows by the RHI/WebGPU copy
        // contract. Compressed payloads contain one physical row per block
        // row, so the final source footprint must use rhi::semantics::TextureTransferValidation::copyRowCount() for the
        // copied extent rather than multiplying the declared texel stride by
        // the whole slice count. The last slice does not require trailing
        // padding after its copied rows.
        const auto sourceRows =
            static_cast<std::uint64_t>(rhi::semantics::TextureTransferValidation::copyRowCount(
                destination->textureDesc.format, desc.extent.height));
        if (sourceRows == 0u
            || (sliceCount64 > 1u
                && rowsPerImage > std::numeric_limits<std::uint64_t>::max() / (sliceCount64 - 1u))
            || (sliceCount64 > 1u
                && rowsPerImage * (sliceCount64 - 1u)
                    > std::numeric_limits<std::uint64_t>::max() - sourceRows)) {
            return commandFail(
                "WebGPU RHI texture upload source row/slice footprint overflows", commandCount_);
        }
        const auto sourceRowCount = rowsPerImage * (sliceCount64 - 1u) + sourceRows;
        if (static_cast<std::uint64_t>(desc.bytesPerRow)
                > std::numeric_limits<std::uint64_t>::max() / sourceRowCount
            || static_cast<std::uint64_t>(desc.bytesPerRow) * sourceRowCount > desc.pixelDataSize) {
            return commandFail(
                "WebGPU RHI texture upload pixel data does not cover the declared row/slice pitch",
                commandCount_);
        }
        // The bridge copies exactly pixelDataSize bytes. This reservation has
        // no GPU submission serial and retires when the immediate API returns.
        const auto immediateQueueWriteReservation =
            stagingUploadPool_->reserveImmediateQueueWrite(desc.pixelDataSize, 256u);
        if (!immediateQueueWriteReservation) {
            return commandStagingFail(
                commandCount_, immediateQueueWriteReservation.status().diagnosticIdView());
        }
        const auto accountedBytes = immediateQueueWriteReservation.value();
        std::pmr::string diagnostics;
        bool recorded;
        try {
            recorded =
                nativePayload_->recordTextureUpload(*destination->texture, desc, diagnostics);
        } catch (...) {
            stagingUploadPool_->releaseImmediateQueueWrite(accountedBytes);
            throw;
        }
        stagingUploadPool_->releaseImmediateQueueWrite(accountedBytes);
        if (!recorded) {
            return commandFail(diagnostics, commandCount_);
        }
        return commandOk(++commandCount_);
    }

    rhi::CommandValidationResult readbackTexture(const rhi::ReadbackTextureDesc& desc) override
    {
        if (const auto status = active_.validate(); !status)
            return rhi::CommandValidationResult::failure(status, commandCount_);
        if (!desc.mipLayouts.empty() || desc.extent.width != 0u || desc.extent.height != 0u
            || desc.extent.depth != 0u || desc.destinationOffsetBytes != 0u
            || desc.bytesPerRow != 0u || desc.rowsPerImage != 0u
            || desc.sourceSubresources.mipLevelCount != 0u
            || desc.sourceSubresources.arrayLayerCount != 0u) {
            return commandFail("RHI-WEBGPU-EXPLICIT-READBACK-LAYOUT-NOT-LOWERED", commandCount_);
        }
        if (!desc.backendOwnedStaging || desc.stagingIntent != rhi::StagingIntent::Readback
            || desc.sizeBytes == 0 || !desc.sourceResource.isValid()
            || !desc.destinationReadbackBuffer.isValid()) {
            return commandFail(
                "WebGPU RHI readback requires backend-owned staging, resources, and bytes",
                commandCount_);
        }
        if (!nativePayload_) {
            return commandFail(
                "WebGPU RHI readback requires a native command payload", commandCount_);
        }
        const auto source = findResource(registry_, desc.sourceResource);
        const auto destination = findResource(registry_, desc.destinationReadbackBuffer);
        if (!source || !destination || source->kind != rhi::DescriptorResourceKind::TextureView
            || destination->kind != rhi::DescriptorResourceKind::Buffer) {
            return commandFail(
                "WebGPU RHI readback requires a tracked source texture and destination buffer",
                commandCount_);
        }
        const auto& texture = source->textureDesc;
        if (texture.extent.width == 0 || texture.extent.height == 0 || texture.extent.depth == 0
            || texture.mipLevelCount != 1 || texture.arrayLayerCount != 1
            || texture.sampleCount != 1) {
            return commandFail("WebGPU RHI readback currently requires a single-sample, "
                               "single-mip, single-layer texture",
                commandCount_);
        }
        const auto bytesPerPixel = rhi::bytesPerPixel(texture.format);
        if (bytesPerPixel == 0) {
            return commandFail(
                "WebGPU RHI readback requires a supported uncompressed texture format",
                commandCount_);
        }
        const auto rowBytes = static_cast<std::uint64_t>(texture.extent.width) * bytesPerPixel;
        const auto alignedRowBytes = (rowBytes + 255u) & ~255ull;
        const auto requiredBytes = alignedRowBytes * texture.extent.height * texture.extent.depth;
        if (alignedRowBytes > std::numeric_limits<std::uint32_t>::max() || requiredBytes == 0
            || requiredBytes > desc.sizeBytes
            || requiredBytes > destination->bufferDesc.sizeBytes) {
            return commandFail(
                "WebGPU RHI readback destination is smaller than the padded texture copy",
                commandCount_);
        }
        const rhi::TextureToBufferCopyDesc copy{
            desc.sourceResource,
            desc.destinationReadbackBuffer,
            rhi::defaultTextureSubresourceRange(texture),
            0,
            static_cast<std::uint32_t>(alignedRowBytes),
            texture.extent.height,
            texture.extent,
        };
        return copyTextureToBuffer(copy);
    }

    rhi::CommandValidationResult end() override
    {
        if (const auto status = active_.validate(); !status)
            return rhi::CommandValidationResult::failure(status, commandCount_);
        auto endAttempt = active_.beginEnd();
        if (!nativePayload_) {
            return commandFail(
                "WebGPU RHI transfer pass end requires a native command payload", commandCount_);
        }
        /* End is committed after bookkeeping. */
        endAttempt.commit();
        return commandOk(++commandCount_);
    }

private:
    std::uint32_t& commandCount_;
    rhi::RecordingPassScope active_;
    std::shared_ptr<WebGpuRhiResourceRegistry> registry_;
    std::shared_ptr<WebGpuNativeCommandPayload> nativePayload_;
    const rhi::semantics::NativeBackendCapabilityContract* capabilityContract_ = nullptr;
    std::shared_ptr<WebGpuRhiStagingUploadPool> stagingUploadPool_;
};

class WebGpuRhiCommandEncoder final : public rhi::CommandEncoderBase,
                                      public WebGpuTextureReadbackRecorder,
                                      public rhi::RenderPassBoundaryTimingEncoding,
                                      public rhi::RenderPassSectionEncoding {
public:
    WebGpuRhiCommandEncoder(std::shared_ptr<WebGpuRhiResourceRegistry> registry,
        std::shared_ptr<WebGpuNativeCommandPayload> nativePayload,
        const rhi::semantics::NativeBackendCapabilityContract* capabilityContract,
        std::shared_ptr<WebGpuRhiStagingUploadPool> stagingUploadPool,
        bool indirectFirstInstanceEnabled,
        std::optional<std::uint32_t> maxVertexBufferSlots)
        : registry_(std::move(registry)), nativePayload_(std::move(nativePayload)),
          capabilityContract_(capabilityContract), stagingUploadPool_(stagingUploadPool),
          maxVertexBufferSlots_(maxVertexBufferSlots),
          indirectFirstInstanceEnabled_(indirectFirstInstanceEnabled)
    {}

    std::shared_ptr<WebGpuNativeCommandPayload> nativePayload() const { return nativePayload_; }

    void* queryInterface(std::string_view id) noexcept override
    {
        if (id == rhi::RenderPassSectionEncoding::extension && nativePayload_)
            return static_cast<rhi::RenderPassSectionEncoding*>(this);
        return id == rhi::RenderPassBoundaryTimingEncoding::extension && nativePayload_
                && nativePayload_->passBoundaryTimingSupported()
            ? static_cast<rhi::RenderPassBoundaryTimingEncoding*>(this)
            : nullptr;
    }

    rhi::Result<core::UniquePtr<rhi::RenderPassEncoder>> beginTimedRenderPass(
        const rhi::RenderPassDesc& desc, std::uint64_t scopeId) override
    {
        if (!scopeId || !nativePayload_ || !nativePayload_->passBoundaryTimingSupported())
            return rhi::Result<core::UniquePtr<rhi::RenderPassEncoder>>::failure(
                "RHI-WEBGPU-PASS-TIMING-SCOPE-OR-ENCODER");

        struct ResetScope {
            std::uint64_t& value;

            ~ResetScope() { value = 0u; }
        } reset{timingScopeId_};

        timingScopeId_ = scopeId;
        return beginRenderPass(desc);
    }

    rhi::Result<core::UniquePtr<rhi::RenderPassEncoder>> beginRenderPassSections(
        const rhi::RenderPassDesc& desc, const rhi::RenderPassSectionBudget& budget) override
    {
        using Output = rhi::Result<core::UniquePtr<rhi::RenderPassEncoder>>;
        if (!nativePayload_ || desc.subpasses.size() > 1
            || !rhi::PortableRenderPassSections::validBudget(budget))
            return Output::failure("RHI-WEBGPU-PORTABLE-SECTIONS-PASS-OR-BUDGET");
        auto pass = beginRenderPass(desc);
        if (pass)
            static_cast<WebGpuRhiRenderPassEncoder&>(*pass.value()).setSections(budget);
        return pass;
    }

    rhi::ResourceBarrierResult transition(
        rhi::GpuBuffer& buffer, const rhi::ResourceBarrierDesc& desc) override
    {
        if (const auto status = recordingAvailability(); !status)
            return rhi::ResourceBarrierResult{status};
        if (hasActivePass()) {
            markCommandFail("RHI-RESOURCE-STATE-ACTIVE-PASS");
            return {lastValidation_.status()};
        }
        if (const auto* id = nativePayload_
                ? nativePayload_->sampledGeometryBarrierDiagnostic(desc)
                : rhi::semantics::GeometryInputAccessLowering::geometryInputBarrierDiagnostic(
                      rhi::Backend::WebGPU, desc)) {
            markCommandFail(id);
            return {lastValidation_.status()};
        }
        if (!recordedStates_) {
            markCommandFail("RHI-RESOURCE-STATE-RECORDING-FINISHED");
            return {lastValidation_.status()};
        }
        if (!nativePayload_) {
            constexpr auto id = "RHI-WEBGPU-BARRIER-NATIVE-PAYLOAD-MISSING";
            markCommandFail(id);
            return {arp::rhi::Status::failure(id),
                buffer.id(),
                desc.before,
                desc.after,
                false,
                true,
                desc.sourceStages,
                desc.destinationStages,
                desc.sourceAccess,
                desc.destinationAccess};
        }
        if (const auto* id = nativePayload_->transitionRecordingDiagnostic()) {
            markCommandFail(id);
            return {arp::rhi::Status::failure(id),
                buffer.id(),
                desc.before,
                desc.after,
                false,
                true,
                desc.sourceStages,
                desc.destinationStages,
                desc.sourceAccess,
                desc.destinationAccess};
        }
        auto result = transitionWebGpuRhiBuffer(buffer, desc, recordedStates_.get());
        if (!result) {
            markCommandFail(result.status().diagnosticIdView());
            return result;
        }
        const auto nativeBuffer = webGpuNativePayloadFor(buffer);
        if (!nativeBuffer) {
            markCommandFail("RHI-WEBGPU-BARRIER-NATIVE-PAYLOAD-MISSING");
            return result.withFailure(lastValidation_.status());
        }
        core::pmr::String diagnostics;
        if (!nativePayload_->recordBufferBarrier(*nativeBuffer, desc, diagnostics)) {
            markCommandFail(diagnostics);
            return result.withFailure(lastValidation_.status());
        }
        markCommandOk();
        return result;
    }

    rhi::ResourceBarrierResult transition(
        rhi::GpuTexture& texture, const rhi::ResourceBarrierDesc& desc) override
    {
        if (const auto status = recordingAvailability(); !status)
            return rhi::ResourceBarrierResult{status};
        if (hasActivePass()) {
            markCommandFail("RHI-RESOURCE-STATE-ACTIVE-PASS");
            return {lastValidation_.status()};
        }
        if (const auto* id =
                rhi::semantics::GeometryInputAccessLowering::geometryInputBarrierDiagnostic(
                    rhi::Backend::WebGPU, desc)) {
            markCommandFail(id);
            return {lastValidation_.status()};
        }
        if (!recordedStates_) {
            markCommandFail("RHI-RESOURCE-STATE-RECORDING-FINISHED");
            return {lastValidation_.status()};
        }
        if (!nativePayload_) {
            constexpr auto id = "RHI-WEBGPU-BARRIER-NATIVE-PAYLOAD-MISSING";
            markCommandFail(id);
            return {arp::rhi::Status::failure(id),
                texture.id(),
                desc.before,
                desc.after,
                true,
                true,
                desc.sourceStages,
                desc.destinationStages,
                desc.sourceAccess,
                desc.destinationAccess};
        }
        if (const auto* id = nativePayload_->transitionRecordingDiagnostic()) {
            markCommandFail(id);
            return {arp::rhi::Status::failure(id),
                texture.id(),
                desc.before,
                desc.after,
                true,
                true,
                desc.sourceStages,
                desc.destinationStages,
                desc.sourceAccess,
                desc.destinationAccess};
        }
        auto result = transitionWebGpuRhiTexture(texture, desc, recordedStates_.get());
        if (!result) {
            markCommandFail(result.status().diagnosticIdView());
            return result;
        }
        const auto nativeTexture = webGpuNativePayloadFor(texture);
        if (!nativeTexture) {
            markCommandFail("RHI-WEBGPU-BARRIER-NATIVE-PAYLOAD-MISSING");
            return result.withFailure(lastValidation_.status());
        }
        if (!nativePayload_->nonTransferRecordingDiagnostic())
            nativePayload_->retainTextureForSubmission(nativeTexture);
        core::pmr::String diagnostics;
        if (!nativePayload_->recordTextureBarrier(*nativeTexture, desc, diagnostics)) {
            markCommandFail(diagnostics);
            return result.withFailure(lastValidation_.status());
        }
        markCommandOk();
        return result;
    }

    rhi::ResourceBarrierResult memoryBarrier(
        rhi::GpuBuffer& buffer, const rhi::ResourceMemoryBarrierDesc& desc) override
    {
        if (const auto status = recordingAvailability(); !status)
            return rhi::ResourceBarrierResult{status};
        if (hasActivePass()) {
            markCommandFail("RHI-RESOURCE-MEMORY-BARRIER-ACTIVE-PASS");
            return {lastValidation_.status()};
        }
        if (const auto* id = nativePayload_
                ? nativePayload_->sampledGeometryBarrierDiagnostic(desc)
                : rhi::semantics::GeometryInputAccessLowering::geometryInputBarrierDiagnostic(
                      rhi::Backend::WebGPU, desc)) {
            markCommandFail(id);
            return {lastValidation_.status()};
        }
        rhi::ResourceBarrierResult result{arp::rhi::Status::success()};
        result.resource = buffer.id();
        result.before = buffer.state();
        result.after = buffer.state();
        result.stageAccessAware = true;
        result.sourceStages = desc.sourceStages;
        result.destinationStages = desc.destinationStages;
        result.sourceAccess = desc.sourceAccess;
        result.destinationAccess = desc.destinationAccess;
        if (!recordedStates_) {
            result = result.withFailure(
                arp::rhi::Status::failure("RHI-RESOURCE-MEMORY-BARRIER-RECORDING-FINISHED"));
            markCommandFail(result.status().diagnosticIdView());
            return result;
        }
        if (const auto* diagnostics =
                rhi::semantics::validateResourceMemoryBarrierDesc(desc, buffer.id())) {
            result = result.withFailure(arp::rhi::Status::failure(diagnostics));
            markCommandFail(result.status().diagnosticIdView());
            return result;
        }
        if (!nativePayload_) {
            result = result.withFailure(
                arp::rhi::Status::failure("RHI-WEBGPU-MEMORY-BARRIER-NATIVE-PAYLOAD-MISSING"));
            markCommandFail(result.status().diagnosticIdView());
            return result;
        }
        if (const auto* id = nativePayload_->transitionRecordingDiagnostic()) {
            result = result.withFailure(arp::rhi::Status::failure(id));
            markCommandFail(result.status().diagnosticIdView());
            return result;
        }
        auto nativeBuffer = webGpuNativePayloadFor(buffer);
        if (!nativeBuffer) {
            result = result.withFailure(
                arp::rhi::Status::failure("RHI-RESOURCE-MEMORY-BARRIER-BACKEND-RESOURCE-MISSING"));
            markCommandFail(result.status().diagnosticIdView());
            return result;
        }
        std::pmr::string diagnostics;
        if (!nativePayload_->recordBufferMemoryBarrier(*nativeBuffer, desc, diagnostics)) {
            result = result.withFailure(arp::rhi::Status::failure(diagnostics));
            markCommandFail(result.status().diagnosticIdView());
            return result;
        }

        markCommandOk();
        return result;
    }

    rhi::ResourceBarrierResult memoryBarrier(
        rhi::GpuTexture& texture, const rhi::ResourceMemoryBarrierDesc& desc) override
    {
        if (const auto status = recordingAvailability(); !status)
            return rhi::ResourceBarrierResult{status};
        if (const auto* id =
                rhi::semantics::GeometryInputAccessLowering::geometryInputBarrierDiagnostic(
                    rhi::Backend::WebGPU, desc)) {
            markCommandFail(id);
            return {lastValidation_.status()};
        }
        rhi::ResourceBarrierResult result{arp::rhi::Status::success()};
        result.resource = texture.id();
        result.before = texture.state();
        result.after = texture.state();
        result.stageAccessAware = true;
        result.sourceStages = desc.sourceStages;
        result.destinationStages = desc.destinationStages;
        result.sourceAccess = desc.sourceAccess;
        result.destinationAccess = desc.destinationAccess;
        if (!recordedStates_) {
            result = result.withFailure(
                arp::rhi::Status::failure("RHI-RESOURCE-MEMORY-BARRIER-RECORDING-FINISHED"));
            markCommandFail(result.status().diagnosticIdView());
            return result;
        }
        if (hasActivePass()) {
            result = result.withFailure(
                arp::rhi::Status::failure("RHI-RESOURCE-MEMORY-BARRIER-ACTIVE-PASS"));
            markCommandFail(result.status().diagnosticIdView());
            return result;
        }
        if (!findResource(registry_, texture.id())) {
            result = result.withFailure(
                arp::rhi::Status::failure("RHI-RESOURCE-MEMORY-BARRIER-FOREIGN-RESOURCE"));
            markCommandFail(result.status().diagnosticIdView());
            return result;
        }
        if (const auto* diagnostics =
                rhi::semantics::validateResourceMemoryBarrierDesc(desc, texture.id())) {
            result = result.withFailure(arp::rhi::Status::failure(diagnostics));
            markCommandFail(result.status().diagnosticIdView());
            return result;
        }
        if (!nativePayload_) {
            result = result.withFailure(
                arp::rhi::Status::failure("RHI-WEBGPU-MEMORY-BARRIER-NATIVE-PAYLOAD-MISSING"));
            markCommandFail(result.status().diagnosticIdView());
            return result;
        }
        if (const auto* id = nativePayload_->memoryBarrierRecordingDiagnostic()) {
            result = result.withFailure(arp::rhi::Status::failure(id));
            markCommandFail(result.status().diagnosticIdView());
            return result;
        }
        auto nativeTexture = webGpuNativePayloadFor(texture);
        if (!nativeTexture) {
            result = result.withFailure(
                arp::rhi::Status::failure("RHI-RESOURCE-MEMORY-BARRIER-BACKEND-RESOURCE-MISSING"));
            markCommandFail(result.status().diagnosticIdView());
            return result;
        }
        std::pmr::string diagnostics;
        if (!nativePayload_->recordTextureMemoryBarrier(*nativeTexture, desc, diagnostics)) {
            result = result.withFailure(arp::rhi::Status::failure(diagnostics));
            markCommandFail(result.status().diagnosticIdView());
            return result;
        }

        markCommandOk();
        return result;
    }

    rhi::Result<arp::core::UniquePtr<rhi::RenderPassEncoder>> executeBeginRenderPass(
        const rhi::RenderPassDesc& desc) override
    {
        auto passReservation = reservePass("RHI-WEBGPU-PASS-ACTIVE");
        if (!passReservation)
            return rhi::Result<arp::core::UniquePtr<rhi::RenderPassEncoder>>::failure(
                lastValidation_.status());
        const auto operations = rhi::semantics::validateRenderPassAttachmentOperations(desc);
        if (!operations.success) {
            markCommandFail(operations.diagnostics);
            return rhi::Result<arp::core::UniquePtr<rhi::RenderPassEncoder>>::failure(
                lastValidation_.status());
        }
        if (!nativePayload_) {
            markCommandFail("RHI-WEBGPU-PASS-NATIVE-PAYLOAD-MISSING");
            return rhi::Result<arp::core::UniquePtr<rhi::RenderPassEncoder>>::failure(
                lastValidation_.status());
        }
        if (const auto* id = nativePayload_->nonTransferRecordingDiagnostic()) {
            markCommandFail(id);
            return rhi::Result<arp::core::UniquePtr<rhi::RenderPassEncoder>>::failure(
                lastValidation_.status());
        }
        if (desc.layeredRendering) {
            markCommandFail("RHI-WEBGPU-LAYERED-RENDERING-NOT-LOWERED");
            return rhi::Result<arp::core::UniquePtr<rhi::RenderPassEncoder>>::failure(
                lastValidation_.status());
        }
        const bool depthOnlyRenderPass =
            desc.colorAttachments.empty() && desc.hasDepthStencilAttachment;
        if (desc.colorAttachments.empty() && !depthOnlyRenderPass) {
            markCommandFail("WebGPU RHI render pass requires an inactive encoder and color or "
                            "depth attachment");
            return rhi::Result<arp::core::UniquePtr<rhi::RenderPassEncoder>>::failure(
                lastValidation_.status());
        }
        for (const auto& attachment : desc.colorAttachments) {
            if (attachment.hasResolveTarget != attachment.resolveTarget.isValid()) {
                markCommandFail(
                    "WebGPU RHI render pass resolve target declaration is inconsistent");
                return rhi::Result<arp::core::UniquePtr<rhi::RenderPassEncoder>>::failure(
                    lastValidation_.status());
            }
            const auto target = findResource(registry_, attachment.target);
            if (!target || target->kind != rhi::DescriptorResourceKind::TextureView
                || !hasTextureUsage(target->textureUsage, rhi::TextureUsage::RenderAttachment)
                || (attachment.format != rhi::TextureFormat::Unknown
                    && attachment.format != target->textureDesc.format)) {
                markCommandFail(
                    "WebGPU RHI render pass color attachment resource or format is invalid");
                return rhi::Result<arp::core::UniquePtr<rhi::RenderPassEncoder>>::failure(
                    lastValidation_.status());
            }
            if (attachment.hasResolveTarget) {
                const auto resolve = findResource(registry_, attachment.resolveTarget);
                if (!resolve || resolve->kind != rhi::DescriptorResourceKind::TextureView
                    || !hasTextureUsage(resolve->textureUsage, rhi::TextureUsage::RenderAttachment)
                    || resolve->textureDesc.sampleCount != 1u
                    || target->textureDesc.sampleCount <= 1u
                    || resolve->textureDesc.format != target->textureDesc.format
                    || resolve->textureDesc.extent.width != target->textureDesc.extent.width
                    || resolve->textureDesc.extent.height != target->textureDesc.extent.height
                    || resolve->textureDesc.extent.depth != target->textureDesc.extent.depth) {
                    markCommandFail("WebGPU RHI render pass resolve target is incompatible with "
                                    "its color target");
                    return rhi::Result<arp::core::UniquePtr<rhi::RenderPassEncoder>>::failure(
                        lastValidation_.status());
                }
            }
        }
        if (desc.hasDepthStencilAttachment) {
            const auto depth = findResource(registry_, desc.depthStencilAttachment.target);
            if (!depth || depth->kind != rhi::DescriptorResourceKind::TextureView
                || !hasTextureUsage(depth->textureUsage, rhi::TextureUsage::RenderAttachment)
                || !rhi::isDepthTextureFormat(depth->textureDesc.format)
                || (desc.depthStencilAttachment.format != rhi::TextureFormat::Unknown
                    && desc.depthStencilAttachment.format != depth->textureDesc.format)) {
                markCommandFail(
                    "WebGPU RHI render pass depth attachment resource or format is invalid");
                return rhi::Result<arp::core::UniquePtr<rhi::RenderPassEncoder>>::failure(
                    lastValidation_.status());
            }
        }
        core::pmr::Vector<const WebGpuNativeTexturePayload*> colorTargets;
        core::pmr::Vector<const WebGpuNativeTexturePayload*> resolveTargets;
        colorTargets.reserve(desc.colorAttachments.size());
        resolveTargets.reserve(desc.colorAttachments.size());
        for (const auto& attachment : desc.colorAttachments) {
            const auto target = findResource(registry_, attachment.target);
            if (!target || !target->texture) {
                markCommandFail("WebGPU RHI render pass color attachment target is unavailable");
                return rhi::Result<arp::core::UniquePtr<rhi::RenderPassEncoder>>::failure(
                    lastValidation_.status());
            }
            nativePayload_->retainTextureForSubmission(target->texture);
            colorTargets.push_back(target->texture.get());
            if (attachment.hasResolveTarget) {
                const auto resolve = findResource(registry_, attachment.resolveTarget);
                if (!resolve || !resolve->texture) {
                    markCommandFail("WebGPU RHI render pass resolve target is unavailable");
                    return rhi::Result<arp::core::UniquePtr<rhi::RenderPassEncoder>>::failure(
                        lastValidation_.status());
                }
                nativePayload_->retainTextureForSubmission(resolve->texture);
                resolveTargets.push_back(resolve->texture.get());
            } else {
                resolveTargets.push_back(nullptr);
            }
        }
        const auto depthTarget = desc.hasDepthStencilAttachment
            ? findResource(registry_, desc.depthStencilAttachment.target)
            : std::optional<WebGpuRhiRegisteredResource>{};
        if (depthTarget && depthTarget->texture) {
            nativePayload_->retainTextureForSubmission(depthTarget->texture);
        }
        std::pmr::string diagnostics;
        if (desc.hasDepthStencilAttachment && (!depthTarget || !depthTarget->texture)) {
            markCommandFail("WebGPU RHI render pass depth attachment target is unavailable");
            return rhi::Result<arp::core::UniquePtr<rhi::RenderPassEncoder>>::failure(
                lastValidation_.status());
        }
        passReservation.nativeOperation();
        if (!nativePayload_->recordRenderPassBegin(desc,
                colorTargets,
                resolveTargets,
                desc.hasDepthStencilAttachment ? depthTarget->texture.get() : nullptr,
                diagnostics,
                timingScopeId_)) {
            markCommandFail(diagnostics);
            return rhi::Result<arp::core::UniquePtr<rhi::RenderPassEncoder>>::failure(
                lastValidation_.status());
        }
        markCommandOk();
        auto publishedPass = arp::core::makeUnique<WebGpuRhiRenderPassEncoder>(commandCount_,
            recordingLifecycle(),
            indirectFirstInstanceEnabled_,
            desc,
            registry_,
            nativePayload_,
            capabilityContract_,
            maxVertexBufferSlots_);
        passReservation.commit();
        return rhi::Result<arp::core::UniquePtr<rhi::RenderPassEncoder>>::success(
            std::move(publishedPass));
    }

    rhi::Result<arp::core::UniquePtr<rhi::ComputePassEncoder>> executeBeginComputePass(
        const rhi::ComputePassDesc& desc) override
    {
        auto passReservation = reservePass("WebGPU RHI command encoder already has an active pass");
        if (!passReservation)
            return rhi::Result<arp::core::UniquePtr<rhi::ComputePassEncoder>>::failure(
                lastValidation_.status());
        if (!nativePayload_) {
            markCommandFail("RHI-WEBGPU-PASS-NATIVE-PAYLOAD-MISSING");
            return rhi::Result<arp::core::UniquePtr<rhi::ComputePassEncoder>>::failure(
                lastValidation_.status());
        }
        if (const auto* id = nativePayload_->nonTransferRecordingDiagnostic()) {
            markCommandFail(id);
            return rhi::Result<arp::core::UniquePtr<rhi::ComputePassEncoder>>::failure(
                lastValidation_.status());
        }
        std::pmr::string diagnostics;
        passReservation.nativeOperation();
        if (!nativePayload_->recordComputePassBegin(desc, diagnostics)) {
            markCommandFail(diagnostics);
            return rhi::Result<arp::core::UniquePtr<rhi::ComputePassEncoder>>::failure(
                lastValidation_.status());
        }
        markCommandOk();
        auto publishedPass = arp::core::makeUnique<WebGpuRhiComputePassEncoder>(
            commandCount_, recordingLifecycle(), nativePayload_, capabilityContract_);
        passReservation.commit();
        return rhi::Result<arp::core::UniquePtr<rhi::ComputePassEncoder>>::success(
            std::move(publishedPass));
    }

    rhi::Result<arp::core::UniquePtr<rhi::TransferPassEncoder>> executeBeginTransferPass(
        const rhi::TransferPassDesc&) override
    {
        auto passReservation = reservePass("WebGPU RHI command encoder already has an active pass");
        if (!passReservation)
            return rhi::Result<arp::core::UniquePtr<rhi::TransferPassEncoder>>::failure(
                lastValidation_.status());
        if (!nativePayload_) {
            markCommandFail("RHI-WEBGPU-PASS-NATIVE-PAYLOAD-MISSING");
            return rhi::Result<arp::core::UniquePtr<rhi::TransferPassEncoder>>::failure(
                lastValidation_.status());
        }
        if (const auto* id = nativePayload_->bufferTransferRecordingDiagnostic()) {
            markCommandFail(id);
            return rhi::Result<arp::core::UniquePtr<rhi::TransferPassEncoder>>::failure(
                lastValidation_.status());
        }
        markCommandOk();
        auto publishedPass = arp::core::makeUnique<WebGpuRhiTransferPassEncoder>(commandCount_,
            recordingLifecycle(),
            registry_,
            nativePayload_,
            stagingUploadPool_,
            capabilityContract_);
        passReservation.commit();
        return rhi::Result<arp::core::UniquePtr<rhi::TransferPassEncoder>>::success(
            std::move(publishedPass));
    }

    bool scheduleTextureReadback(const rhi::GpuTexture& texture,
        std::string_view label,
        std::pmr::string& diagnostics) override
    {
        (void)texture;
        (void)label;
        diagnostics = rhi::BorrowedTextureReadbackRetirementContract::lowering(rhi::Backend::WebGPU)
                          .diagnostic;
        return false;
    }

    rhi::Status pushDebugGroup(std::string_view label) override
    {
        if (const auto status = recordingAvailability(0u); !status)
            return status;
        if (isFinished())
            return rhi::Status::failure("RHI-COMMAND-ENCODER-FAILED");
        if (!nativePayload_)
            return markCommandFail(webGpuGenericRecordingUsageDiagnostic).status();
        core::pmr::String diagnostic{&core::defaultCpuMemoryResource()};
        if (!nativePayload_->recordPushDebugGroup(label, diagnostic))
            return markCommandFail(std::move(diagnostic)).status();
        return rhi::Status::success();
    }

    rhi::Status popDebugGroup() override
    {
        if (const auto status = recordingAvailability(0u); !status)
            return status;
        if (isFinished())
            return rhi::Status::failure("RHI-COMMAND-ENCODER-FAILED");
        if (!nativePayload_)
            return markCommandFail(webGpuGenericRecordingUsageDiagnostic).status();
        core::pmr::String diagnostic{&core::defaultCpuMemoryResource()};
        if (!nativePayload_->recordPopDebugGroup(diagnostic))
            return markCommandFail(std::move(diagnostic)).status();
        return rhi::Status::success();
    }

    rhi::Status insertDebugMarker(std::string_view label) override
    {
        if (const auto status = recordingAvailability(0u); !status)
            return status;
        if (isFinished())
            return rhi::Status::failure("RHI-COMMAND-ENCODER-FAILED");
        if (!nativePayload_)
            return markCommandFail(webGpuGenericRecordingUsageDiagnostic).status();
        core::pmr::String diagnostic{&core::defaultCpuMemoryResource()};
        if (!nativePayload_->recordInsertDebugMarker(label, diagnostic))
            return markCommandFail(std::move(diagnostic)).status();
        return rhi::Status::success();
    }

    rhi::Result<arp::core::UniquePtr<rhi::CommandBuffer>> executeFinish() override
    {
        if (!finishGuard("WebGPU RHI command encoder has an unclosed pass")) {
            return rhi::Result<arp::core::UniquePtr<rhi::CommandBuffer>>::failure(
                lastValidation_.status());
        }
        if (!nativePayload_) {
            markCommandFail("WebGPU RHI command encoder requires a native command payload");
            return rhi::Result<arp::core::UniquePtr<rhi::CommandBuffer>>::failure(
                lastValidation_.status());
        }
        std::pmr::string diagnostics;
        if (!nativePayload_->finish(diagnostics)) {
            markCommandFail(diagnostics);
            return rhi::Result<arp::core::UniquePtr<rhi::CommandBuffer>>::failure(
                lastValidation_.status());
        }
        auto publishedCommand = arp::core::makeUnique<WebGpuRhiCommandBuffer>(
            commandCount_, nativePayload_, stagingUploadPool_, std::move(recordedStates_));
        finishSucceeded();
        return rhi::Result<arp::core::UniquePtr<rhi::CommandBuffer>>::success(
            std::move(publishedCommand));
    }

private:
    std::shared_ptr<WebGpuRhiResourceRegistry> registry_;
    std::shared_ptr<WebGpuNativeCommandPayload> nativePayload_;
    const rhi::semantics::NativeBackendCapabilityContract* capabilityContract_ = nullptr;
    std::shared_ptr<WebGpuRhiStagingUploadPool> stagingUploadPool_;
    std::optional<std::uint32_t> maxVertexBufferSlots_;
    std::uint64_t timingScopeId_ = 0u;
    bool indirectFirstInstanceEnabled_ = false;
};

class WebGpuRhiSecondaryCommandEncoder final : public rhi::SecondaryCommandEncoder {
public:
    WebGpuRhiSecondaryCommandEncoder(const rhi::SecondaryCommandEncoderDesc& desc,
        const rhi::semantics::NativeBackendCapabilityContract& capabilities)
        : capabilities_(capabilities), maximumCommands_(desc.maxCommandCount)
    {
        commands_.reserve(maximumCommands_);
        pushData_.reserve(std::size_t(maximumCommands_) * rhi::kL2AtomicPushConstantLimitBytes);
    }

    rhi::CommandValidationResult bindIndexBuffer(
        const rhi::GpuBuffer&, rhi::IndexFormat, std::uint64_t) override
    {
        if (const auto status = recordingAvailability(); !status)
            return rhi::CommandValidationResult::failure(status, commandCount_);
        return commandFail(
            "WebGPU RHI secondary index-buffer state is not part of the soft replay contract",
            commandCount_);
    }

    rhi::CommandValidationResult pushConstants(rhi::ShaderStage stages,
        std::uint32_t offsetBytes,
        std::uint32_t sizeBytes,
        const void* data) override
    {
        if (const auto status = recordingAvailability(); !status)
            return rhi::CommandValidationResult::failure(status, commandCount_);
        if (recording_.terminal())
            return commandFail("RHI-SECONDARY-COMMAND-ENCODER-FINISHED", commandCount_);
        if (commandCount_ >= maximumCommands_)
            return commandFail("RHI-WEBGPU-SECONDARY-COMMAND-BUDGET", commandCount_);
        const auto validation =
            rhi::semantics::validatePushConstantCommand(stages, offsetBytes, sizeBytes, data);
        if (!validation.success) {
            return commandFail(validation.diagnostics, commandCount_);
        }
        if (pushState_.hasUnconsumedUpdate()) {
            return commandFail(rhi::semantics::PushConstantDiagCode::kDuplicateUnconsumed
                    + std::pmr::string(
                        "secondary push constants already set without an intervening draw"),
                commandCount_);
        }
        const auto pushDataOffset = static_cast<std::uint32_t>(pushData_.size());
        pushData_.resize(pushData_.size() + sizeBytes);
        std::memcpy(pushData_.data() + pushDataOffset, data, sizeBytes);
        commands_.push_back({
            WebGpuSecondaryCommandKind::PushConstants,
            stages,
            offsetBytes,
            sizeBytes,
            pushDataOffset,
        });
        pushState_.onPush();
        return commandOk(++commandCount_);
    }

    rhi::CommandValidationResult drawIndexed(std::uint32_t indexCount,
        std::uint32_t instanceCount,
        std::uint32_t firstIndex,
        std::int32_t vertexOffset,
        std::uint32_t firstInstance) override
    {
        if (const auto status = recordingAvailability(); !status)
            return rhi::CommandValidationResult::failure(status, commandCount_);
        if (recording_.terminal())
            return commandFail("RHI-SECONDARY-COMMAND-ENCODER-FINISHED", commandCount_);
        if (commandCount_ >= maximumCommands_)
            return commandFail("RHI-WEBGPU-SECONDARY-COMMAND-BUDGET", commandCount_);
        if (indexCount == 0u) {
            return commandFail("WebGPU RHI secondary draw requires indices", commandCount_);
        }
        commands_.push_back({
            WebGpuSecondaryCommandKind::DrawIndexed,
            rhi::ShaderStage::None,
            0u,
            0u,
            0u,
            indexCount,
            instanceCount,
            firstIndex,
            vertexOffset,
            firstInstance,
        });
        pushState_.onConsume();
        return commandOk(++commandCount_);
    }

    rhi::CommandValidationResult draw(std::uint32_t vertexCount,
        std::uint32_t instanceCount,
        std::uint32_t firstVertex,
        std::uint32_t firstInstance) override
    {
        if (const auto status = recordingAvailability(); !status)
            return rhi::CommandValidationResult::failure(status, commandCount_);
        if (recording_.terminal())
            return commandFail("RHI-SECONDARY-COMMAND-ENCODER-FINISHED", commandCount_);
        if (commandCount_ >= maximumCommands_)
            return commandFail("RHI-WEBGPU-SECONDARY-COMMAND-BUDGET", commandCount_);
        if (vertexCount == 0u) {
            return commandFail("WebGPU RHI secondary draw requires vertices", commandCount_);
        }
        commands_.push_back({
            WebGpuSecondaryCommandKind::Draw,
            rhi::ShaderStage::None,
            0u,
            0u,
            0u,
            vertexCount,
            instanceCount,
            firstVertex,
            0,
            firstInstance,
        });
        pushState_.onConsume();
        return commandOk(++commandCount_);
    }

    rhi::Result<core::UniquePtr<rhi::SecondaryCommandBuffer>> executeFinish() override
    {
        using Output = rhi::Result<core::UniquePtr<rhi::SecondaryCommandBuffer>>;
        rhi::semantics::CommandWorkloadDesc workload;
        workload.commandCount = commandCount_;
        workload.allowCpuReplay = true;
        workload.usesRenderPass = true;
        for (const auto& command : commands_)
            workload.usesPushConstants = workload.usesPushConstants
                || command.kind == WebGpuSecondaryCommandKind::PushConstants;
        const auto decision = rhi::semantics::lowerCommandWorkload(capabilities_,
            workload,
            rhi::semantics::CommandRecordingIntent::SoftSecondaryCommandBuffer);
        const auto lowering = rhi::semantics::validateNativeCommandLoweringUse(decision,
            rhi::semantics::NativeCommandSemantic::WebGpuSecondaryCommandReplay,
            rhi::FallbackMode::CpuReplay,
            "WebGPU secondary command replay");
        if (!lowering.success)
            return Output::failure(lowering.diagnostics);
        if (!recording_.beginFinish())
            return Output::failure("RHI-SECONDARY-COMMAND-ENCODER-FINISHED");
        auto result = arp::core::makeUnique<WebGpuRhiSecondaryCommandBuffer>(
            std::move(commands_), std::move(pushData_));
        recording_.finish();
        return Output::success(std::move(result));
    }

private:
    const rhi::semantics::NativeBackendCapabilityContract& capabilities_;
    const std::uint32_t maximumCommands_;
    std::uint32_t commandCount_ = 0;
    core::pmr::Vector<WebGpuSecondaryCommand> commands_{&core::defaultCpuMemoryResource()};
    core::pmr::Vector<std::uint8_t> pushData_{&core::defaultCpuMemoryResource()};
    rhi::semantics::PushConstantConsumptionState pushState_;
    rhi::RecordingLifecycle recording_;
};

class WebGpuRhiRenderBundle final : public rhi::RenderBundle {
public:
    WebGpuRhiRenderBundle(std::shared_ptr<WebGpuNativeRenderBundlePayload> payload,
        std::shared_ptr<WebGpuRhiResourceRegistry> registry,
        rhi::PrimitiveTopology topology,
        std::uint32_t commandCount)
        : payload_(std::move(payload)), registry_(std::move(registry)), topology_(topology),
          commandCount_(commandCount)
    {}

    std::uint32_t commandCount() const override { return commandCount_; }

    rhi::PrimitiveTopology primitiveTopology() const { return topology_; }

    const std::shared_ptr<WebGpuNativeRenderBundlePayload>& payload() const { return payload_; }

    const auto& registry() const noexcept { return registry_; }

private:
    std::shared_ptr<WebGpuNativeRenderBundlePayload> payload_;
    std::shared_ptr<WebGpuRhiResourceRegistry> registry_;
    rhi::PrimitiveTopology topology_ = rhi::PrimitiveTopology::TriangleList;
    std::uint32_t commandCount_ = 0u;
};

class WebGpuRhiRenderBundleEncoder final : public rhi::RenderBundleEncoder {
public:
    WebGpuRhiRenderBundleEncoder(rhi::RenderBundleDesc desc,
        std::shared_ptr<WebGpuNativeRenderBundlePayload> payload,
        std::shared_ptr<WebGpuRhiResourceRegistry> registry)
        : desc_(std::move(desc)), payload_(std::move(payload)), registry_(std::move(registry))
    {}

    rhi::CommandValidationResult setPipeline(const rhi::RenderPipeline& pipeline) override
    {
        if (const auto status = commandAvailability(); !status)
            return rhi::CommandValidationResult::failure(status, commandCount_);
        if (recording_.terminal()) {
            return commandFail("RHI-WEBGPU-RENDER-BUNDLE-ENCODER-ALREADY-FINISHED", commandCount_);
        }
        if (pushState_.hasUnconsumedUpdate())
            return commandFail(
                rhi::semantics::PushConstantDiagCode::kDuplicateUnconsumed, commandCount_);
        if (pipeline.bindlessAuthorization()
            || !pipeline.shaderReflection().bindlessContractVersion.empty())
            return commandFail("RHI-WEBGPU-BINDLESS-UNSUPPORTED", commandCount_);
        auto nativePipeline = webGpuNativePayloadFor(pipeline);
        if (!nativePipeline) {
            return commandFail("RHI-WEBGPU-RENDER-BUNDLE-PIPELINE-PAYLOAD-MISSING", commandCount_);
        }
        if (!core::SharedOwnerProjection::sameOwner(
                nativePipeline->creationRegistry.lock(), registry_))
            return commandFail("RHI-WEBGPU-RENDER-BUNDLE-DEVICE-MISMATCH", commandCount_);
        std::pmr::string diagnostics;
        if (!recordWebGpuNativeRenderBundlePipeline(payload_, nativePipeline, diagnostics)) {
            return commandFail(diagnostics.empty()
                    ? "RHI-WEBGPU-RENDER-BUNDLE-PIPELINE-LOWERING-FAILED"
                    : diagnostics,
                commandCount_);
        }
        boundDescriptors_.resetBindings();
        pushBinding_ = pipeline.pushConstantBinding();
        return commandOk(++commandCount_);
    }

    rhi::CommandValidationResult bindVertexBuffer(
        std::uint32_t slot, const rhi::GpuBuffer& buffer, std::uint64_t offsetBytes) override
    {
        if (const auto status = commandAvailability(); !status)
            return rhi::CommandValidationResult::failure(status, commandCount_);
        if (recording_.terminal() || payload_->retainedPipelines.empty()) {
            return commandFail("RHI-WEBGPU-RENDER-BUNDLE-VERTEX-BIND-STATE-INVALID", commandCount_);
        }
        if (!webGpuRhiResourceRegistryMatches(buffer, registry_))
            return commandFail("RHI-WEBGPU-RENDER-BUNDLE-DEVICE-MISMATCH", commandCount_);
        if (!hasResourceUsage(buffer.desc().usage, rhi::ResourceUsage::VertexBuffer)
            || (offsetBytes & 3u) != 0u || offsetBytes >= buffer.desc().sizeBytes) {
            return commandFail(
                "RHI-WEBGPU-RENDER-BUNDLE-VERTEX-BIND-ARGUMENTS-INVALID", commandCount_);
        }
        auto nativeBuffer = webGpuNativePayloadFor(buffer);
        std::pmr::string diagnostics;
        if (!nativeBuffer
            || !recordWebGpuNativeRenderBundleVertexBuffer(
                payload_, slot, nativeBuffer, offsetBytes, diagnostics)) {
            return commandFail(diagnostics.empty()
                    ? "RHI-WEBGPU-RENDER-BUNDLE-VERTEX-PAYLOAD-MISSING"
                    : diagnostics,
                commandCount_);
        }
        return commandOk(++commandCount_);
    }

    rhi::CommandValidationResult bindIndexBuffer(
        const rhi::GpuBuffer& buffer, rhi::IndexFormat format, std::uint64_t offsetBytes) override
    {
        if (const auto status = commandAvailability(); !status)
            return rhi::CommandValidationResult::failure(status, commandCount_);
        if (recording_.terminal() || payload_->retainedPipelines.empty()) {
            return commandFail("RHI-WEBGPU-RENDER-BUNDLE-INDEX-BIND-STATE-INVALID", commandCount_);
        }
        if (!webGpuRhiResourceRegistryMatches(buffer, registry_))
            return commandFail("RHI-WEBGPU-RENDER-BUNDLE-DEVICE-MISMATCH", commandCount_);
        if (!hasResourceUsage(buffer.desc().usage, rhi::ResourceUsage::IndexBuffer)) {
            return commandFail(
                "RHI-WEBGPU-RENDER-BUNDLE-INDEX-BIND-ARGUMENTS-INVALID", commandCount_);
        }
        auto nativeBuffer = webGpuNativePayloadFor(buffer);
        std::pmr::string diagnostics;
        if (!nativeBuffer
            || !recordWebGpuNativeRenderBundleIndexBuffer(payload_,
                nativeBuffer,
                format,
                offsetBytes,
                diagnostics,
                buffer.initializedIndexContent() ? &*buffer.initializedIndexContent() : nullptr)) {
            return commandFail(diagnostics.empty()
                    ? "RHI-WEBGPU-RENDER-BUNDLE-INDEX-PAYLOAD-MISSING"
                    : diagnostics,
                commandCount_);
        }
        return commandOk(++commandCount_);
    }

    rhi::CommandValidationResult bindDescriptorSet(std::uint32_t set,
        const rhi::DescriptorSet& descriptorSet,
        const std::uint32_t* dynamicOffsets,
        std::uint32_t dynamicOffsetCount) override
    {
        if (const auto status = commandAvailability(); !status)
            return rhi::CommandValidationResult::failure(status, commandCount_);
        const auto trackingCapacity = boundDescriptors_.validateSetCapacity(set);
        if (!trackingCapacity.success)
            return commandFail(trackingCapacity.diagnostics, commandCount_);
        if (recording_.terminal() || payload_->retainedPipelines.empty()) {
            return commandFail(
                "RHI-WEBGPU-RENDER-BUNDLE-DESCRIPTOR-BIND-STATE-INVALID", commandCount_);
        }
        if (!webGpuRhiResourceRegistryMatches(descriptorSet, registry_))
            return commandFail("RHI-WEBGPU-RENDER-BUNDLE-DEVICE-MISMATCH", commandCount_);
        if (descriptorSet.stats().nativeHandleExposedToUpperLayer) {
            return commandFail("RHI-WEBGPU-RENDER-BUNDLE-DESCRIPTOR-HANDLE-EXPOSED", commandCount_);
        }
        const auto resources = rhi::validateDescriptorResources(
            descriptorSet, rhi::DescriptorContentRequirement::WrittenElements);
        if (!resources.success)
            return commandFail(resources.diagnostics, commandCount_);
        const auto dynamicValidation = rhi::validateDynamicOffsetArguments(
            descriptorSet.layout(), dynamicOffsets, dynamicOffsetCount);
        if (!dynamicValidation.success) {
            return commandFail(dynamicValidation.diagnostics, commandCount_);
        }
        auto nativeDescriptorSet = webGpuNativePayloadFor(descriptorSet);
        std::pmr::string diagnostics;
        if (!nativeDescriptorSet
            || !recordWebGpuNativeRenderBundleDescriptorSet(payload_,
                set,
                *payload_->retainedPipelines.back(),
                nativeDescriptorSet,
                dynamicOffsets,
                dynamicOffsetCount,
                diagnostics)) {
            return commandFail(diagnostics.empty()
                    ? "RHI-WEBGPU-RENDER-BUNDLE-DESCRIPTOR-LOWERING-FAILED"
                    : diagnostics,
                commandCount_);
        }
        const auto tracked =
            boundDescriptors_.bindSet(set, descriptorSet, dynamicOffsets, dynamicOffsetCount);
        if (!tracked.success)
            return commandFail(tracked.diagnostics, commandCount_);
        return commandOk(++commandCount_);
    }

    rhi::CommandValidationResult pushConstants(rhi::ShaderStage stages,
        std::uint32_t offsetBytes,
        std::uint32_t sizeBytes,
        const void* data) override
    {
        if (const auto status = commandAvailability(); !status)
            return rhi::CommandValidationResult::failure(status, commandCount_);
        if (const auto* diagnostic =
                rhi::semantics::pushConstantCommandDiagnostic(stages, offsetBytes, sizeBytes, data))
            return commandFail(diagnostic, commandCount_);
        if (const auto* diagnostic =
                pushBinding_.diagnostic(rhi::ShaderStage::Vertex | rhi::ShaderStage::Fragment,
                    stages,
                    offsetBytes,
                    sizeBytes))
            return commandFail(diagnostic, commandCount_);
        if (pushState_.hasUnconsumedUpdate())
            return commandFail(
                rhi::semantics::PushConstantDiagCode::kDuplicateUnconsumed, commandCount_);
        std::pmr::string diagnostics;
        if (!recordWebGpuNativeRenderBundlePushConstants(payload_, sizeBytes, data, diagnostics))
            return commandFail(diagnostics, commandCount_);
        pushState_.onPush();
        return commandOk(++commandCount_);
    }

    rhi::CommandValidationResult drawIndexed(std::uint32_t indexCount,
        std::uint32_t instanceCount,
        std::uint32_t firstIndex,
        std::int32_t vertexOffset,
        std::uint32_t firstInstance) override
    {
        if (const auto status = commandAvailability(); !status)
            return rhi::CommandValidationResult::failure(status, commandCount_);
        const auto descriptorUse = boundDescriptors_.validateLiveBindings();
        if (!descriptorUse.success)
            return commandFail(descriptorUse.diagnostics, commandCount_);
        if (recording_.terminal() || !payload_->remainingIndices) {
            return commandFail(
                "RHI-WEBGPU-RENDER-BUNDLE-INDEXED-DRAW-STATE-INVALID", commandCount_);
        }
        std::pmr::string diagnostics;
        if (!recordWebGpuNativeRenderBundleDrawIndexed(payload_,
                indexCount,
                instanceCount,
                firstIndex,
                vertexOffset,
                firstInstance,
                diagnostics)) {
            return commandFail(
                diagnostics.empty() ? "RHI-WEBGPU-RENDER-BUNDLE-INDEXED-DRAW-FAILED" : diagnostics,
                commandCount_);
        }
        pushState_.onConsume();
        return commandOk(++commandCount_);
    }

    rhi::CommandValidationResult draw(std::uint32_t vertexCount,
        std::uint32_t instanceCount,
        std::uint32_t firstVertex,
        std::uint32_t firstInstance) override
    {
        if (const auto status = commandAvailability(); !status)
            return rhi::CommandValidationResult::failure(status, commandCount_);
        const auto descriptorUse = boundDescriptors_.validateLiveBindings();
        if (!descriptorUse.success)
            return commandFail(descriptorUse.diagnostics, commandCount_);
        if (recording_.terminal()) {
            return commandFail("RHI-WEBGPU-RENDER-BUNDLE-DRAW-STATE-INVALID", commandCount_);
        }
        std::pmr::string diagnostics;
        if (!recordWebGpuNativeRenderBundleDraw(
                payload_, vertexCount, instanceCount, firstVertex, firstInstance, diagnostics)) {
            return commandFail(
                diagnostics.empty() ? "RHI-WEBGPU-RENDER-BUNDLE-DRAW-FAILED" : diagnostics,
                commandCount_);
        }
        pushState_.onConsume();
        return commandOk(++commandCount_);
    }

    rhi::Result<core::UniquePtr<rhi::RenderBundle>> executeFinish() override
    {
        using Output = rhi::Result<core::UniquePtr<rhi::RenderBundle>>;
        if (recording_.terminal())
            return Output::failure("RHI-RENDER-BUNDLE-ENCODER-FINISHED");
        if (commandCount_ == 0u)
            return Output::failure("RHI-WEBGPU-RENDER-BUNDLE-COMMANDS-REQUIRED");
        if (!payload_)
            return Output::failure("RHI-WEBGPU-RENDER-BUNDLE-PAYLOAD-INVALID");
        if (!recording_.beginFinish())
            return Output::failure("RHI-COMMAND-PASS-RESERVATION-ACTIVE");
        std::pmr::string diagnostics;
        if (!finishWebGpuNativeRenderBundle(payload_, diagnostics)) {
            return Output::failure(diagnostics);
        }
        auto result = arp::core::makeUnique<WebGpuRhiRenderBundle>(
            std::move(payload_), std::move(registry_), desc_.primitiveTopology, commandCount_);
        recording_.finish();
        return Output::success(std::move(result));
    }

private:
    rhi::Status commandAvailability() const noexcept
    {
        if (const auto status = recordingAvailability(); !status)
            return status;
        return commandCount_ < desc_.maxCommandCount
            ? rhi::Status::success()
            : rhi::Status::failure("RHI-WEBGPU-RENDER-BUNDLE-COMMAND-BUDGET");
    }

    rhi::BoundDescriptorSlots boundDescriptors_;
    rhi::semantics::PushConstantBindingFacts pushBinding_;
    rhi::semantics::PushConstantConsumptionState pushState_;
    rhi::RenderBundleDesc desc_;
    std::shared_ptr<WebGpuNativeRenderBundlePayload> payload_;
    std::shared_ptr<WebGpuRhiResourceRegistry> registry_;
    std::uint32_t commandCount_ = 0u;
    rhi::RecordingLifecycle recording_;
};

rhi::CommandValidationResult WebGpuRhiRenderPassEncoder::executeRenderBundle(
    const rhi::RenderBundle& bundle)
{
    if (const auto status = active_.validateConsumption(bundle); !status)
        return rhi::CommandValidationResult::failure(status, commandCount_);
    if (const auto status = active_.validate("RHI-COMMAND-PASS-NOT-ACTIVE", bundle.commandCount());
        !status)
        return rhi::CommandValidationResult::failure(status, commandCount_);
    const auto* webGpuBundle = dynamic_cast<const WebGpuRhiRenderBundle*>(&bundle);
    if (!webGpuBundle || !nativePayload_) {
        return commandFail("RHI-WEBGPU-RENDER-BUNDLE-PAYLOAD-INVALID", commandCount_);
    }
    if (!core::SharedOwnerProjection::sameOwner(webGpuBundle->registry(), registry_))
        return commandFail("RHI-WEBGPU-RENDER-BUNDLE-DEVICE-MISMATCH", commandCount_);
    if (!pipelineBound_) {
        return commandFail("RHI-WEBGPU-RENDER-BUNDLE-REQUIRES-BOUND-PASS-PIPELINE", commandCount_);
    }
    if (webGpuBundle->primitiveTopology() != pipelineTopology_) {
        return commandFail("RHI-WEBGPU-RENDER-BUNDLE-PIPELINE-TOPOLOGY-MISMATCH", commandCount_);
    }
    // The factory already admitted the native lowering. This private bundle
    // type carries that decision; recording and payload checks remain live.
    std::pmr::string diagnostics;
    if (!executeWebGpuNativeRenderBundle(nativePayload_, webGpuBundle->payload(), diagnostics)) {
        active_.fail();
        return commandFail(
            diagnostics.empty() ? "RHI-WEBGPU-RENDER-BUNDLE-EXECUTE-FAILED" : diagnostics,
            commandCount_);
    }
    commandCount_ += webGpuBundle->commandCount();
    pipelineBound_ = false;
    pipelineLayout_ = nullptr;
    shaderReflection_ = nullptr;
    boundDescriptors_.reset();
    pushState_.onConsume();
    return commandOk(commandCount_);
}

} // namespace

::arp::rhi::Result<core::UniquePtr<::arp::rhi::CommandEncoder>> createWebGpuRhiCommandEncoder(
    const rhi::CommandEncoderDesc& desc,
    std::shared_ptr<WebGpuRhiResourceRegistry> registry,
    WebGpuRhiNativePayloadPolicy nativePayloadPolicy,
    std::shared_ptr<WebGpuNativeCommandStats> commandStats,
    const rhi::semantics::NativeBackendCapabilityContract& capabilityContract,
    const rhi::PrototypeCommandBatchCapabilities& prototypeCapabilities,
    std::uint32_t pushConstantUploadRingByteCapacity,
    std::uint32_t pushConstantMaxBindingSize,
    std::uint32_t pushConstantOffsetAlignment,

    std::shared_ptr<WebGpuRhiStagingUploadPool> stagingUploadPool,
    const rhi::OwnedGraphicsCommandBatchCapabilities& ownedCapabilities,
    const rhi::OwnedTransferCommandBatchCapabilities& transferCapabilities)
{
    using Output = ::arp::rhi::Result<core::UniquePtr<::arp::rhi::CommandEncoder>>;
    rhi::OwnedTransferCommandBatchContract::Decision transferDecision;
    if (const auto* id = rhi::OwnedTransferCommandBatchContract::profileDiagnostic(desc))
        return Output::failure(id);
    if (desc.ownedTransferBatch) {
        transferDecision = rhi::OwnedTransferCommandBatchContract::lowering(
            rhi::Backend::WebGPU, *desc.ownedTransferBatch, transferCapabilities);
        if (!transferDecision.executable || !nativePayloadPolicy.enabled)
            return Output::failure(transferDecision.diagnostic
                    ? transferDecision.diagnostic
                    : "RHI-OWNED-TRANSFER-NATIVE-UNAVAILABLE");
        if (desc.ownedTransferBatch->domain == rhi::OwnedTransferBatchDomain::TextureRegionUpload
            && !stagingUploadPool)
            return Output::failure("RHI-OWNED-TRANSFER-STAGING-UNAVAILABLE");
    }
    rhi::PrototypeCommandBatchContract::Decision prototypeDecision;
    rhi::OwnedGraphicsCommandBatchContract::Decision ownedDecision;
    if (const auto* id = rhi::OwnedGraphicsCommandBatchContract::profileDiagnostic(desc))
        return Output::failure(id);
    if (desc.ownedBatch) {
        ownedDecision = rhi::OwnedGraphicsCommandBatchContract::lowering(
            rhi::Backend::WebGPU, *desc.ownedBatch, ownedCapabilities);
        if (!ownedDecision.executable || !nativePayloadPolicy.enabled)
            return Output::failure(ownedDecision.diagnostic ? ownedDecision.diagnostic
                                                            : "RHI-OWNED-BATCH-NATIVE-UNAVAILABLE");
    }
    if (const auto* id =
            rhi::semantics::CommandRetentionBudgetLowering::ordinaryReservationDiagnostic(
                desc, rhi::Backend::WebGPU))
        return Output::failure(id);
    if (desc.maxIndexContentObservations || desc.maxIndexContentMetadataBytes)
        return Output::failure("RHI-WEBGPU-INDEX-CONTENT-RESERVATION-UNSUPPORTED");
    if (desc.prototypeBatch) {
        prototypeDecision = rhi::PrototypeCommandBatchContract::lowering(
            rhi::Backend::WebGPU, *desc.prototypeBatch, prototypeCapabilities);
        if (desc.retentionBudget || !nativePayloadPolicy.enabled)
            prototypeDecision = {};
        if (!prototypeDecision.executable) {
            return Output::failure(prototypeDecision.diagnostic);
        }
    } else if (desc.retentionBudget) {
        if (const auto* id = rhi::semantics::CommandRetentionBudgetLowering::plan(
                *desc.retentionBudget, rhi::CommandRetentionCapabilities{})
                .diagnosticId)
            return Output::failure(id);
    }
    std::shared_ptr<WebGpuNativeCommandPayload> nativePayload;
    if (nativePayloadPolicy.enabled) {
        std::pmr::string diagnostics;
        nativePayload = createWebGpuNativeCommandPayload(desc.label,
            pushConstantUploadRingByteCapacity,
            pushConstantMaxBindingSize,
            pushConstantOffsetAlignment,
            std::move(commandStats),
            rhi::semantics::hasExecutableOptionalNativeFeature(
                capabilityContract, rhi::semantics::NativeBackendFeature::TimestampQueries)
                && !desc.prototypeBatch && !desc.ownedBatch && !desc.ownedTransferBatch,
            diagnostics);
        if (nativePayloadPolicy.required && !nativePayload) {
            return Output::failure("RHI-WEBGPU-COMMAND-ENCODER-NATIVE-PAYLOAD");
        }
        if (desc.ownedTransferBatch
            && (!nativePayload
                || !nativePayload->prepareOwnedTransferBatch(
                    transferDecision, registry, diagnostics, nativePayload)))
            return Output::failure(
                diagnostics.empty() ? "RHI-OWNED-TRANSFER-PAYLOAD" : diagnostics.c_str());
        if (desc.ownedBatch
            && (!nativePayload
                || !nativePayload->prepareOwnedGraphicsBatch(
                    ownedDecision, registry, diagnostics, nativePayload)))
            return Output::failure(
                diagnostics.empty() ? "RHI-OWNED-BATCH-PAYLOAD" : diagnostics.c_str());
        if (desc.prototypeBatch
            && (!nativePayload
                || !nativePayload->preparePrototypeBatch(
                    prototypeDecision, registry, diagnostics, nativePayload))) {
            return Output::failure(
                diagnostics.empty() ? "RHI-WEBGPU-PROTOTYPE-COMMAND-PAYLOAD" : diagnostics.c_str());
        }
    }
    return Output::success(arp::core::makeUnique<WebGpuRhiCommandEncoder>(std::move(registry),
        std::move(nativePayload),
        &capabilityContract,
        stagingUploadPool,
        webGpuNativeDeviceSupportsIndirectFirstInstance(),
        desc.maxVertexBufferSlots));
}

arp::core::UniquePtr<rhi::SecondaryCommandEncoder> createWebGpuRhiSecondaryCommandEncoder(
    const rhi::SecondaryCommandEncoderDesc& desc,
    const rhi::semantics::NativeBackendCapabilityContract& capabilityContract)
{
    if (desc.primitiveTopology == rhi::PrimitiveTopology::PatchList || !desc.allowCpuReplay
        || !desc.maxCommandCount
        || desc.maxCommandCount > UINT32_MAX / rhi::kL2AtomicPushConstantLimitBytes) {
        return nullptr;
    }
    return arp::core::makeUnique<WebGpuRhiSecondaryCommandEncoder>(desc, capabilityContract);
}

rhi::Result<arp::core::UniquePtr<rhi::RenderBundleEncoder>> createWebGpuRhiRenderBundleEncoder(
    const rhi::RenderBundleDesc& desc,
    WebGpuRhiNativePayloadPolicy nativePayloadPolicy,
    const rhi::semantics::NativeBackendCapabilityContract& capabilityContract,
    std::shared_ptr<WebGpuRhiResourceRegistry> registry,
    const WebGpuNativeDeviceLimits& deviceLimits)
{
    using Output = rhi::Result<arp::core::UniquePtr<rhi::RenderBundleEncoder>>;
    if (desc.primitiveTopology == rhi::PrimitiveTopology::PatchList
        || !nativePayloadPolicy.enabled) {
        return Output::failure("RHI-WEBGPU-RENDER-BUNDLE-ENCODER-CREATION-FAILED");
    }
    rhi::semantics::CommandWorkloadDesc workload;
    workload.commandCount = 1u;
    workload.usesRenderPass = true;
    workload.usesRenderBundle = true;
    const auto decision = rhi::semantics::lowerCommandWorkload(
        capabilityContract, workload, rhi::semantics::CommandRecordingIntent::RenderBundle);
    const auto loweringUse = rhi::semantics::validateNativeCommandLoweringUse(decision,
        rhi::semantics::NativeCommandSemantic::WebGpuRenderBundle,
        rhi::FallbackMode::Native,
        "WebGPU render bundle");
    if (!loweringUse.success)
        return Output::failure(loweringUse.diagnostics);
    if (!registry)
        return Output::failure("RHI-WEBGPU-RENDER-BUNDLE-DEVICE-MISMATCH");
    core::pmr::String diagnostics;
    auto payload = createWebGpuNativeRenderBundlePayload(desc, diagnostics, &deviceLimits);
    if (!payload)
        return Output::failure(diagnostics);
    return Output::success(arp::core::makeUnique<WebGpuRhiRenderBundleEncoder>(
        desc, std::move(payload), std::move(registry)));
}

std::shared_ptr<WebGpuNativeCommandPayload> webGpuNativePayloadFor(
    const rhi::CommandBuffer& commandBuffer)
{
    const auto* webGpuCommandBuffer = dynamic_cast<const WebGpuRhiCommandBuffer*>(&commandBuffer);
    return webGpuCommandBuffer ? webGpuCommandBuffer->nativePayload() : nullptr;
}

std::shared_ptr<WebGpuNativeCommandPayload> webGpuNativePayloadFor(
    const rhi::CommandEncoder& encoder)
{
    const auto* original = dynamic_cast<const WebGpuRhiCommandEncoder*>(&encoder);
    return original ? original->nativePayload() : nullptr;
}

void markWebGpuRhiCommandBufferSubmitted(const rhi::CommandBuffer& commandBuffer)
{
    const auto* webGpuCommandBuffer = dynamic_cast<const WebGpuRhiCommandBuffer*>(&commandBuffer);
    if (webGpuCommandBuffer) {
        webGpuCommandBuffer->markSubmitted();
    }
}

} // namespace arp::rhi_webgpu
