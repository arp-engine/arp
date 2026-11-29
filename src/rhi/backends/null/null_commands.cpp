#include "core/memory/cpu_allocator.h"
#include "core/ownership/bounded_retainer.h"
#include "null_backend_internal.h"
#include "null_bindless.h"
#include "rhi/frontend/command/command_attachment_validation.h"
#include "rhi/frontend/command/command_draw_validation.h"
#include "rhi/frontend/command/command_recorded_state.h"
#include "rhi/frontend/command/command_retention_storage.h"
#include "rhi/frontend/command/compatible_pipeline_binding.h"
#include "rhi/frontend/command/recording_lifecycle.h"
#include "rhi/frontend/command/render_pass_sections.h"
#include "rhi/frontend/descriptor/descriptor_bound_descriptor_slots.h"
#include "rhi/frontend/descriptor/descriptor_resource_validation.h"
#include "rhi/frontend/descriptor/descriptor_set_validation.h"
#include "rhi/frontend/model/command_recording_state.h"
#include "rhi/frontend/model/indirect_sequence_range.h"
#include "rhi/frontend/pipeline/pipeline_state_copy.h"
#include "rhi/frontend/resource/resource_access_usage.h"
#include "rhi/gpu_extensions.h"
#include "rhi/gpu_pipeline.h"
#include "rhi/semantics/command_retention_validation.h"
#include "rhi/semantics/compute_dispatch_recording.h"
#include "rhi/semantics/push_constant_validation_values.h"
#include "rhi/semantics/resource_memory_barrier.h"
#include "rhi/semantics/viewport_scissor_validation.h"

#include <algorithm>
#include <array>
#include <initializer_list>
#include <memory>
#include <optional>
#include <string>
#include <utility>

// region Null command validation
namespace arp::rhi::null_backend {

ValidationResult validateDescriptorTableBinding(
    const PipelineLayout* pipelineLayout, std::uint32_t set, const DescriptorTable& descriptorTable)
{
    if (!pipelineLayout) {
        return {false, "pipeline must be bound before descriptor table"};
    }
    if (!descriptorTable.isCurrentAllocation()) {
        return {false, "descriptor table bind rejected after descriptor arena reset"};
    }

    const auto slot =
        validateDescriptorTableSlot(pipelineLayout->desc(), set, descriptorTable.desc());
    if (!slot.success)
        return slot;
    return validateDescriptorResources(
        descriptorTable, DescriptorContentRequirement::WrittenElements);
}

// endregion Null command validation

// region Null commands

namespace {

enum class ActivePassKind {
    None,
    Render,
    SectionedRender,
    Compute,
    Transfer,
};

struct RecorderState {
    struct VertexBinding {
        std::uint64_t bufferBytes, offsetBytes;
    };

    RecorderState(const CommandEncoderDesc& desc,
        const BindlessCrossExtension* owner,
        ResourceRegistryPtr resources,
        core::UniquePtr<common::CommandRetentionStorage> indices)
        : issuer(owner), registry(std::move(resources)), indexContents(std::move(indices)),
          retainedPipelines(desc.maxBindlessPipelines),
          retainedSnapshots(desc.maxBindlessSnapshots),
          indirectAccesses(desc.maxBindlessIndirectAccesses),
          retainedBindings(desc.maxBindlessSnapshots),
          graphicsAccesses(desc.maxBindlessGraphicsAccesses, BindlessAccessRetention::GraphicsPass),
          maxResourceOwners(desc.maxResourceOwners)
    {
        vertexBindings.resize(desc.maxVertexBufferSlots.value_or(0u));
        if (maxResourceOwners)
            resourceOwners.reserve(*maxResourceOwners);
        lifecycle.observeCommandCount(commandCount);
    }

    const BindlessCrossExtension* issuer = nullptr;
    ResourceRegistryPtr registry;
    core::UniquePtr<common::CommandRetentionStorage> indexContents;
    std::uint64_t recordingIdentity = allocateGpuResourceId().value;
    core::BoundedRetainer<BindlessPipelineState> retainedPipelines;
    core::BoundedRetainer<BindlessSnapshot> retainedSnapshots;
    BindlessIndirectDeclarations indirectAccesses;
    core::BoundedRetainer<BindlessPreparedBinding> retainedBindings;
    BindlessRetainedDeclarations graphicsAccesses;
    std::optional<std::uint32_t> maxResourceOwners;
    core::pmr::Vector<std::uint64_t> resourceOwners{&core::defaultCpuMemoryResource()};
    core::pmr::Vector<std::optional<VertexBinding>> vertexBindings{
        &core::defaultCpuMemoryResource()};
    std::shared_ptr<const BindlessPreparedGraphicsBinding> pendingGraphics;
    std::uint32_t commandCount = 0;
    RecordingLifecycle lifecycle;
    ActivePassKind activePass = ActivePassKind::None;
    CommandValidationResult lastValidation = arp::rhi::CommandValidationResult::recorded(0);
    bool sectionChild = false;
    Status sectionFailure = Status::success();

    CommandValidationResult succeed()
    {
        lastValidation = arp::rhi::CommandValidationResult::recorded(commandCount);
        return lastValidation;
    }

    CommandValidationResult record()
    {
        ++commandCount;
        return succeed();
    }

    CommandValidationResult fail(std::string_view diagnosticId)
    {
        lastValidation = CommandValidationResult::failure(diagnosticId, commandCount);
        if (sectionChild && sectionFailure)
            sectionFailure = lastValidation.status();
        return lastValidation;
    }

    bool hasActivePass() const { return lifecycle.active(); }

    // Null models dependency slots only. Native ownership stays with native
    // backends. A complete dependency batch rolls back its appended suffix on
    // failure, before any command/state/binding is published.
    template <class DependenciesAt>
    bool admitOwners(std::size_t count, DependenciesAt dependenciesAt)
    {
        if (!maxResourceOwners)
            return true;
        const auto originalSize = resourceOwners.size();
        const auto reject = [&](const char* id) {
            resourceOwners.resize(originalSize);
            lifecycle.fail();
            fail(id);
            return false;
        };
        for (std::size_t i = 0u; i < count; ++i) {
            const auto dependencies = dependenciesAt(i);
            if (!dependencies)
                return reject("RHI-NULL-RESOURCE-OWNER-IDENTITY");
            for (const auto id : *dependencies) {
                if (!id
                    || std::find(resourceOwners.begin(), resourceOwners.end(), id)
                        != resourceOwners.end())
                    continue;
                if (resourceOwners.size() == *maxResourceOwners)
                    return reject("RHI-RECORDING-RESOURCE-OWNER-CAPACITY");
                resourceOwners.push_back(id);
            }
        }
        return true;
    }

    bool admitResources(std::initializer_list<GpuResourceId> resources)
    {
        return admitOwners(resources.size(), [&](std::size_t i) {
            return registry ? registry->recordingDependencies(resources.begin()[i])
                            : std::optional<std::array<std::uint64_t, 2u>>{};
        });
    }

    bool admitUpload(GpuResourceId destination)
    {
        if (!maxResourceOwners)
            return true;
        const auto staging = allocateGpuResourceId().value;
        return admitOwners(2u, [&](std::size_t i) -> std::optional<std::array<std::uint64_t, 2u>> {
            if (i == 0u)
                return registry ? registry->recordingDependencies(destination)
                                : std::optional<std::array<std::uint64_t, 2u>>{};
            if (!staging)
                return {};
            return std::array<std::uint64_t, 2u>{staging, 0u};
        });
    }

    template <class Pipeline> bool admitPipeline(const Pipeline& pipeline)
    {
        return admitOwners(1u, [&](std::size_t) -> std::optional<std::array<std::uint64_t, 2u>> {
            const auto id = ordinaryPipelineRecordingIdentity(pipeline, registry);
            if (!id)
                return {};
            return std::array<std::uint64_t, 2u>{id, 0u};
        });
    }

    bool admitDescriptor(const DescriptorSet& set)
    {
        return admitOwners(set.allocation().descriptorCapacity,
            [&](std::size_t i) -> std::optional<std::array<std::uint64_t, 2u>> {
                for (const auto& binding : set.layout().bindings) {
                    if (i >= binding.arrayCount) {
                        i -= binding.arrayCount;
                        continue;
                    }
                    if (!set.hasWrittenBindingElement(
                            binding.binding, static_cast<std::uint32_t>(i)))
                        return std::array<std::uint64_t, 2u>{};
                    const char* id = nullptr;
                    const auto write = set.observeSuccessfulBindingWrite(
                        binding.binding, static_cast<std::uint32_t>(i), id);
                    return write && registry
                        ? registry->recordingDependencies(write->write().resource)
                        : std::optional<std::array<std::uint64_t, 2u>>{};
                }
                return std::array<std::uint64_t, 2u>{};
            });
    }

    bool admitDescriptor(const DescriptorTable& table)
    {
        return admitOwners(table.desc().capacity,
            [&](std::size_t i) -> std::optional<std::array<std::uint64_t, 2u>> {
                if (!table.hasWrittenDescriptor(static_cast<std::uint32_t>(i)))
                    return std::array<std::uint64_t, 2u>{};
                const char* id = nullptr;
                const auto write =
                    table.observeSuccessfulDescriptorWrite(static_cast<std::uint32_t>(i), id);
                return write && registry ? registry->recordingDependencies(write->write().resource)
                                         : std::optional<std::array<std::uint64_t, 2u>>{};
            });
    }

    bool admitAttachments(const RenderPassDesc& desc)
    {
        if (!maxResourceOwners)
            return true;
        if (desc.colorAttachments.empty() && !desc.colorTargetName.empty()) {
            fail("RHI-NULL-RESOURCE-OWNER-IDENTITY");
            return false;
        }
        const auto colorCount = desc.colorAttachments.size();
        return admitOwners(colorCount * 2u + (desc.hasDepthStencilAttachment ? 1u : 0u),
            [&](std::size_t i) -> std::optional<std::array<std::uint64_t, 2u>> {
                GpuResourceId target;
                if (i < colorCount * 2u) {
                    const auto& color = desc.colorAttachments[i / 2u];
                    if (i % 2u && !color.hasResolveTarget)
                        return std::array<std::uint64_t, 2u>{};
                    target = i % 2u ? color.resolveTarget : color.target;
                } else {
                    target = desc.depthStencilAttachment.target;
                }
                return registry ? registry->recordingDependencies(target)
                                : std::optional<std::array<std::uint64_t, 2u>>{};
            });
    }
};

using RecorderStatePtr = std::shared_ptr<RecorderState>;

ResourceBarrierResult transitionStatefulResource(core::MutationJournal& journal,
    StatefulResource* resource,
    ResourceState before,
    ResourceState after)
{
    if (!resource) {
        return {arp::rhi::Status::failure("resource state transition rejected non-Null resource")};
    }
    if (auto* texture = dynamic_cast<StatefulTextureResource*>(resource))
        return texture->transitionState(before, after, &journal);
    if (!resource->beginStateRecording(journal))
        return {arp::rhi::Status::failure("RHI-RESOURCE-STATE-RECORDING-CONFLICT")};
    return resource->transitionState(before, after, &journal);
}

ResourceBarrierResult transitionStatefulTextureSubresource(core::MutationJournal& journal,
    StatefulTextureResource* resource,
    const TextureSubresourceRange& range,
    ResourceState before,
    ResourceState after)
{
    if (!resource) {
        return {arp::rhi::Status::failure(
            "texture subresource state transition rejected non-Null resource")};
    }
    return resource->transitionSubresourceState(range, before, after, &journal);
}

bool isValidExtent(const Extent3D& extent)
{
    return extent.width > 0 && extent.height > 0 && extent.depth > 0;
}

bool isValidRange(const TextureSubresourceRange& range)
{
    return range.mipLevelCount > 0 && range.arrayLayerCount > 0;
}

ValidationResult validateRenderPassDesc(const RenderPassDesc& desc)
{
    const auto operations = semantics::validateRenderPassAttachmentOperations(desc);
    if (!operations.success)
        return operations;
    if (desc.layeredRendering) {
        return {false, "RHI-NULL-LAYERED-RENDERING-NOT-MODELED"};
    }
    if (desc.colorTargetName.empty() && desc.colorAttachments.empty()
        && !desc.hasDepthStencilAttachment) {
        return {false, "render pass requires at least one attachment"};
    }
    if (desc.colorAttachments.size() > 8) {
        return {false, "render pass color attachment capacity exceeded"};
    }
    for (const auto& attachment : desc.colorAttachments) {
        if (!attachment.target.isValid()) {
            return {false, "render pass color attachment target is invalid"};
        }
        if (attachment.format == TextureFormat::Unknown) {
            return {false, "render pass color attachment format is unknown"};
        }
        if (attachment.hasResolveTarget && !attachment.resolveTarget.isValid()) {
            return {false, "render pass resolve target is invalid"};
        }
    }
    if (desc.hasDepthStencilAttachment) {
        if (!desc.depthStencilAttachment.target.isValid()) {
            return {false, "render pass depth/stencil target is invalid"};
        }
        if (!isDepthStencilFormat(desc.depthStencilAttachment.format)) {
            return {false, "render pass depth/stencil attachment requires a depth/stencil format"};
        }
    }
    // Validate multi-subpass structure: attachment indices must be in range,
    // and dependency subpass indices must be in range. AGENTS.md: deterministic
    // diagnostic failure instead of silently accepting malformed subpass layout.
    const auto colorCount = static_cast<std::uint32_t>(desc.colorAttachments.size());
    const auto subpassCount = static_cast<std::uint32_t>(desc.subpasses.size());
    for (std::uint32_t sp = 0; sp < subpassCount; ++sp) {
        const auto& sd = desc.subpasses[sp];
        for (const auto ci : sd.colorAttachmentIndices) {
            if (ci >= colorCount) {
                return {false, "subpass color attachment index out of range"};
            }
        }
        for (const auto ii : sd.inputAttachmentIndices) {
            if (ii >= colorCount) {
                return {false, "subpass input attachment index out of range"};
            }
        }
    }
    for (const auto& dep : desc.subpassDependencies) {
        if (dep.srcSubpass >= subpassCount || dep.dstSubpass >= subpassCount) {
            return {false, "subpass dependency references out-of-range subpass"};
        }
    }
    return {true, ""};
}

ValidationResult validateBarrierDesc(
    const ResourceBarrierDesc& desc, GpuResourceId resource, bool textureBarrier)
{
    if (!resource.isValid() || !desc.resource.isValid() || desc.resource != resource) {
        return {false, "resource barrier target does not match resource"};
    }
    if (desc.before == desc.after) {
        return {false, "resource barrier rejected no-op state transition"};
    }
    if (desc.destinationStages == PipelineStage::None) {
        return {false, "resource barrier requires destination stage metadata"};
    }
    if (desc.after != ResourceState::Undefined && desc.destinationAccess == ResourceAccess::None) {
        return {false, "resource barrier requires destination access metadata"};
    }
    if (textureBarrier && !isValidRange(desc.textureSubresources)) {
        return {false, "resource barrier texture subresource range is invalid"};
    }
    return {true, ""};
}

ResourceBarrierResult applyBarrierMetadata(
    ResourceBarrierResult result, const ResourceBarrierDesc& desc, bool subresourceAware)
{
    result.subresourceAware = subresourceAware;
    result.stageAccessAware = true;
    result.sourceStages = desc.sourceStages;
    result.destinationStages = desc.destinationStages;
    result.sourceAccess = desc.sourceAccess;
    result.destinationAccess = desc.destinationAccess;
    return result;
}

CommandValidationResult validatePassOpen(const RecorderStatePtr& state,
    bool ended,
    ActivePassKind expectedPass,
    const char* invalidScopePrefix = nullptr,
    std::uint32_t additionalCommands = 1u)
{
    if (expectedPass == ActivePassKind::Render
        && state->activePass == ActivePassKind::SectionedRender)
        return state->fail("RHI-GRAPHICS-SECTION-REQUIRED");
    const char* invalidScope = ended        ? "command pass already ended"
        : state->lifecycle.terminal()       ? "command encoder already finished"
        : state->activePass != expectedPass ? "command pass is not active"
                                            : nullptr;
    if (invalidScope) {
        if (!invalidScopePrefix)
            return state->fail(invalidScope);
        core::pmr::String diagnostic(invalidScopePrefix, &core::defaultCpuMemoryResource());
        diagnostic.append(invalidScope);
        return state->fail(diagnostic);
    }
    if (const auto available = state->lifecycle.availability(additionalCommands); !available) {
        state->lastValidation = CommandValidationResult::failure(available, state->commandCount);
        if (state->sectionChild && state->sectionFailure)
            state->sectionFailure = available;
        return state->lastValidation;
    }
    return state->succeed();
}

class NullSubmissionCompletion final : public GpuCompletion {
public:
    GpuCompletionKind kind() const noexcept override { return GpuCompletionKind::Validator; }

    GpuCompletionObservation poll() const noexcept override
    {
        return {GpuCompletionState::Completed, Status::success()};
    }

    Status wait() const override { return Status::success(); }
};

class NullCommandBuffer final : public RecordedStateCommandBuffer,
                                public BindlessCommandBufferExtension {
public:
    NullCommandBuffer(std::uint32_t commandCount,
        core::UniquePtr<core::MutationJournal> states,
        core::BoundedRetainer<BindlessPipelineState> pipelines,
        core::BoundedRetainer<BindlessSnapshot> snapshots,
        core::BoundedRetainer<BindlessPreparedBinding> bindings,
        core::UniquePtr<common::CommandRetentionStorage> indices)
        : RecordedStateCommandBuffer(std::move(states)), commandCount_(commandCount),
          pipelines_(std::move(pipelines)), snapshots_(std::move(snapshots)),
          bindings_(std::move(bindings)), indexContents_(std::move(indices))
    {}

    std::shared_ptr<const GpuCompletion> completion() const noexcept { return completion_; }

    std::uint32_t commandCount() const override { return commandCount_; }

    void* queryInterface(std::string_view extension) noexcept override
    {
        return extension == kExtensionBindlessCross
            ? static_cast<BindlessCommandBufferExtension*>(this)
            : nullptr;
    }

    BindlessFaultReport faultReport(std::uint64_t generation) const noexcept override
    {
        for (const auto& snapshot : snapshots_.values())
            if (snapshot->generation() == generation)
                return {generation, BindlessFaultValidationStatus::NotExecuted, 0u};
        return {generation, BindlessFaultValidationStatus::Unavailable, 0u};
    }

    ValidationResult validateBindless(const BindlessCrossExtension* issuer) const
    {
        for (const auto& pipeline : pipelines_.values())
            if (!pipeline->authorization->issuedBy(issuer, pipeline->authorization))
                return {false, "RHI-BINDLESS-SUBMIT-AUTHORIZATION-INVALID"};
        for (const auto& snapshot : snapshots_.values()) {
            const auto live = snapshot->validate();
            if (!live.success)
                return live;
        }
        for (const auto& binding : bindings_.values()) {
            const auto live = binding->validateOwners();
            if (!live.success)
                return live;
            if (!binding->authorization()
                || !binding->authorization()->issuedBy(issuer, binding->authorization()))
                return {false, "RHI-BINDLESS-SUBMIT-AUTHORIZATION-INVALID"};
        }
        if (indexContents_) {
            if (const auto* id = indexContents_->prepareIndexContentSubmission())
                return {false, id};
            // Validator work completes synchronously and proves no GPU work.
            indexContents_->cancelIndexContentSubmission();
        }
        return {true, {}};
    }

private:
    const std::shared_ptr<const GpuCompletion> completion_ =
        core::makeShared<NullSubmissionCompletion>();
    std::uint32_t commandCount_ = 0;
    core::BoundedRetainer<BindlessPipelineState> pipelines_;
    core::BoundedRetainer<BindlessSnapshot> snapshots_;
    core::BoundedRetainer<BindlessPreparedBinding> bindings_;
    core::UniquePtr<common::CommandRetentionStorage> indexContents_;
};

class NullRenderBundle final : public RenderBundle {
public:
    NullRenderBundle(std::uint32_t commandCount,
        bool patchList,
        std::uint32_t patchControlPointCount,
        bool tessellationFactorBufferBound)
        : commandCount_(commandCount), patchList_(patchList),
          patchControlPointCount_(patchControlPointCount),
          tessellationFactorBufferBound_(tessellationFactorBufferBound)
    {}

    std::uint32_t commandCount() const override { return commandCount_; }

    bool patchList() const { return patchList_; }

    std::uint32_t patchControlPointCount() const { return patchControlPointCount_; }

    bool tessellationFactorBufferBound() const { return tessellationFactorBufferBound_; }

private:
    std::uint32_t commandCount_ = 0;
    bool patchList_ = false;
    std::uint32_t patchControlPointCount_ = 0u;
    bool tessellationFactorBufferBound_ = false;
};

class NullSecondaryCommandBuffer final : public SecondaryCommandBuffer {
public:
    NullSecondaryCommandBuffer(std::uint32_t commandCount,
        bool patchList,
        std::uint32_t patchControlPointCount,
        bool tessellationFactorBufferBound)
        : commandCount_(commandCount), patchList_(patchList),
          patchControlPointCount_(patchControlPointCount),
          tessellationFactorBufferBound_(tessellationFactorBufferBound)
    {}

    std::uint32_t commandCount() const override { return commandCount_; }

    bool softSecondary() const override { return true; }

    bool patchList() const { return patchList_; }

    std::uint32_t patchControlPointCount() const { return patchControlPointCount_; }

    bool tessellationFactorBufferBound() const { return tessellationFactorBufferBound_; }

private:
    std::uint32_t commandCount_ = 0;
    bool patchList_ = false;
    std::uint32_t patchControlPointCount_ = 0u;
    bool tessellationFactorBufferBound_ = false;
};

CommandValidationResult bindIndexedSnapshot(const RecorderStatePtr& state,
    const std::shared_ptr<const BindlessPipelineState>& indexed,
    std::shared_ptr<const BindlessSnapshot>& boundSnapshot,
    const PipelineLayout* pipelineLayout,
    BoundDescriptorSlots& boundDescriptors,
    std::shared_ptr<const BindlessSnapshot> snapshot,
    const BindlessLoweringPlan& selected,
    std::uint64_t generation,
    const BindlessAccessDeclarations& accesses,
    const DescriptorSet* descriptors = nullptr)
{
    boundSnapshot.reset();
    if (!indexed || !indexed->authorization->issuedBy(state->issuer, indexed->authorization))
        return state->fail("RHI-BINDLESS-RECORD-AUTHORIZATION-INVALID");
    if (!snapshot)
        return state->fail("RHI-BINDLESS-RECORD-SNAPSHOT-MISSING");
    if (!snapshot->sharedOwnerMatches(snapshot))
        return state->fail("RHI-BINDLESS-RECORD-SNAPSHOT-OWNER-MISMATCH");
    ValidationResult valid{true, {}};
    if (!descriptors)
        valid = snapshot->descriptorForRecord(selected,
            indexed->authorization->plan(),
            generation,
            accesses,
            indexed->activeStages,
            descriptors);
    if (!valid.success)
        return state->fail(valid.diagnostics);
    if (!state->retainedSnapshots.canRetain(snapshot))
        return state->fail("RHI-BINDLESS-COMMAND-SNAPSHOT-BUDGET");
    if (!descriptors)
        return state->fail("RHI-BINDLESS-RECORD-SNAPSHOT-INVALID");
    valid = validateDescriptorSetBinding(pipelineLayout, snapshot->setIndex(), *descriptors);
    if (!valid.success)
        return state->fail(valid.diagnostics);
    valid = boundDescriptors.bindSet(snapshot->setIndex(), *descriptors, nullptr, 0);
    if (!valid.success)
        return state->fail(valid.diagnostics);
    state->retainedSnapshots.retain(snapshot);
    boundSnapshot = std::move(snapshot);
    return state->record();
}

ValidationResult validateIndexedUse(const RecorderStatePtr& state,
    const std::shared_ptr<const BindlessPipelineState>& indexed,
    const std::shared_ptr<const BindlessSnapshot>& snapshot,
    bool scopeSatisfied = true)
{
    if (!scopeSatisfied)
        return {false, "RHI-BINDLESS-GRAPHICS-PASS-SCOPE-NOT-BOUND"};
    if (!indexed)
        return {true, {}};
    if (!indexed->authorization->issuedBy(state->issuer, indexed->authorization))
        return {false, "RHI-BINDLESS-RECORD-AUTHORIZATION-INVALID"};
    if (!snapshot)
        return {false, "RHI-BINDLESS-RECORD-SNAPSHOT-REQUIRED"};
    return snapshot->validate();
}

class NullRenderPassEncoder final : public RenderPassEncoder,
                                    public CompatiblePipelineBinding,
                                    public BindlessPassExtension,
                                    public RenderPassSections {
public:
    CommandValidationResult bindPreparedGraphicsBinding(
        std::shared_ptr<const BindlessPreparedGraphicsBinding> binding,
        const BindlessAccessDeclarations& accesses) override
    {
        const auto pass = validatePassOpen(state_, ended_, ActivePassKind::Render);
        if (!pass.ok())
            return pass;
        if (!binding || !binding->sharedOwnerMatches(binding)
            || !isPreparedGraphicsBinding(*binding))
            return state_->fail("RHI-BINDLESS-PREPARED-GRAPHICS-PAYLOAD-MISMATCH");
        if (scope_ && (binding != scope_ || !state_->graphicsAccesses.matches(accesses)))
            return state_->fail("RHI-BINDLESS-GRAPHICS-PASS-SCOPE-MISMATCH");
        if (!activePipeline_ || binding->owners()->desc().pipeline.get() != activePipeline_)
            return state_->fail("RHI-BINDLESS-PREPARED-GRAPHICS-PIPELINE-MISMATCH");
        const DescriptorSet* descriptors = nullptr;
        const auto valid = binding->descriptorForRecord(*activePipeline_, accesses, descriptors);
        if (!valid.success)
            return state_->fail(valid.diagnostics);
        if (!state_->retainedBindings.canRetain(binding))
            return state_->fail("RHI-BINDLESS-PREPARED-GRAPHICS-COMMAND-BUDGET");
        const auto& desc = binding->owners()->desc();
        const auto result = bindSnapshotImpl(
            desc.snapshot, desc.plan, desc.generation, accesses, true, descriptors);
        if (result.ok()) {
            state_->retainedBindings.retain(std::move(binding));
            scopeBound_ = true;
        }
        return result;
    }

    std::uint64_t recordingIdentity() const noexcept override { return state_->recordingIdentity; }

    explicit NullRenderPassEncoder(RecorderStatePtr state,
        std::uint32_t subpassCount,
        const RenderPassDesc& desc,
        std::shared_ptr<const BindlessPreparedGraphicsBinding> scope)
        : state_(std::move(state)), boundDescriptors_(state_->lifecycle),
          passDesc_(RenderPassStateCopy::copy(desc)), subpassCount_(subpassCount),
          scope_(std::move(scope))
    {
        std::fill(state_->vertexBindings.begin(), state_->vertexBindings.end(), std::nullopt);
    }

    void* queryInterface(std::string_view extension) noexcept override
    {
        if (extension == RenderPassSections::extension && sectionBudget_.count)
            return static_cast<RenderPassSections*>(this);
        if (extension == CompatiblePipelineBinding::extension)
            return static_cast<CompatiblePipelineBinding*>(this);
        return extension == kExtensionBindlessCross && !sectionBudget_.count
                && !state_->sectionChild
            ? static_cast<BindlessPassExtension*>(this)
            : nullptr;
    }

    Status prepareSections(const RenderPassSectionBudget& budget, std::uint64_t indexMetadataBytes)
    {
        sectionBudget_ = budget;
        CommandEncoderDesc desc;
        desc.maxResourceOwners = budget.ownersPerSection;
        desc.maxVertexBufferSlots = static_cast<std::uint32_t>(state_->vertexBindings.size());
        desc.maxIndexContentObservations = budget.indexObservationsPerSection;
        if (budget.indexObservationsPerSection) {
            const auto required = CommandEncoderDesc::indexContentMetadataBytesRequired(
                budget.indexObservationsPerSection);
            if (!state_->indexContents || !required || required > indexMetadataBytes)
                return Status::failure("RHI-INDEX-CONTENT-RETENTION-BUDGET");
            desc.maxIndexContentMetadataBytes = required;
        }
        for (std::uint32_t i = 0; i != sectionBudget_.count; ++i) {
            const char* diagnostic = nullptr;
            auto indices = common::CommandRetentionStorage::prepareIndexContents(desc, diagnostic);
            if (diagnostic)
                return Status::failure(diagnostic);
            auto recorder = core::makeShared<RecorderState>(
                desc, nullptr, state_->registry, std::move(indices));
            sections_[i].encoder = core::makeUnique<NullRenderPassEncoder>(
                std::move(recorder), 1u, passDesc_, nullptr);
        }
        return Status::success();
    }

    Status recordSection(std::uint32_t index, Record callback, void* data) override
    {
        if (index >= sectionBudget_.count || !callback || sections_[index].started)
            return Status::failure("RHI-GRAPHICS-SECTION-RECORD-STATE");
        auto& section = sections_[index];
        section.started = true;
        auto& recorder = *section.encoder->state_;
        const auto status = state_->lifecycle.initializeGraphicsSection(
            recorder.lifecycle, recorder.commandCount, sectionBudget_.commandsPerSection);
        if (!status)
            return status;
        recorder.activePass = ActivePassKind::Render;
        recorder.sectionChild = true;
        callback(*section.encoder, data);
        if (!recorder.sectionFailure)
            return recorder.sectionFailure;
        recorder.lifecycle.endPass();
        recorder.activePass = ActivePassKind::None;
        if (recorder.indexContents && !recorder.indexContents->sealForSubmission())
            return Status::failure("RHI-GRAPHICS-SECTION-NOT-SEALED");
        section.sealed = true;
        return Status::success();
    }

    Status executeSections() override
    {
        if (!sectionBudget_.count || sectionsExecuted_)
            return Status::failure("RHI-GRAPHICS-SECTIONS-EXECUTE-STATE");
        const auto availability = validatePassOpen(state_, ended_, ActivePassKind::SectionedRender);
        if (!availability)
            return availability.status();
        std::uint64_t commands = 0u;
        for (std::uint32_t i = 0; i != sectionBudget_.count; ++i) {
            if (!sections_[i].sealed)
                return Status::failure("RHI-GRAPHICS-SECTION-NOT-SEALED");
            commands += sections_[i].encoder->state_->commandCount;
        }
        if (commands >= UINT32_MAX)
            return Status::failure("RHI-RECORDING-COMMAND-COUNT-OVERFLOW");
        if (const auto capacity =
                state_->lifecycle.commandCapacity(static_cast<std::uint32_t>(commands) + 1u);
            !capacity)
            return capacity;
        for (std::uint32_t i = 0; i != sectionBudget_.count; ++i) {
            const auto& recorder = *sections_[i].encoder->state_;
            if (!state_->admitOwners(recorder.resourceOwners.size(), [&](std::size_t j) {
                    return std::optional{std::array{recorder.resourceOwners[j], std::uint64_t{0}}};
                }))
                return state_->lastValidation.status();
            if (recorder.indexContents) {
                if (const auto* id =
                        state_->indexContents->retainIndexContentsFrom(*recorder.indexContents)) {
                    state_->lifecycle.fail();
                    return state_->fail(id).status();
                }
            }
        }
        state_->commandCount += static_cast<std::uint32_t>(commands);
        sectionsExecuted_ = true;
        return Status::success();
    }

    CommandValidationResult bindSnapshot(std::shared_ptr<const BindlessSnapshot> snapshot,
        const BindlessLoweringPlan& selected,
        std::uint64_t generation,
        const BindlessAccessDeclarations& accesses) override
    {
        return bindSnapshotImpl(
            std::move(snapshot), selected, generation, accesses, false, nullptr);
    }

private:
    CommandValidationResult bindSnapshotImpl(std::shared_ptr<const BindlessSnapshot> snapshot,
        const BindlessLoweringPlan& selected,
        std::uint64_t generation,
        const BindlessAccessDeclarations& accesses,
        bool prepared,
        const DescriptorSet* descriptors)
    {
        const auto pass = validatePassOpen(state_, ended_, ActivePassKind::Render);
        if (!pass.ok())
            return pass;
        if (scope_ && !prepared)
            return state_->fail("RHI-BINDLESS-GRAPHICS-PASS-SCOPE-PREPARED-BINDING-REQUIRED");
        const auto captured = state_->indirectAccesses.capture(accesses);
        if (!captured.success) {
            boundSnapshot_.reset();
            return state_->fail(captured.diagnostics);
        }
        const auto bound = bindIndexedSnapshot(state_,
            indexed_,
            boundSnapshot_,
            pipelineLayout_,
            boundDescriptors_,
            std::move(snapshot),
            selected,
            generation,
            accesses,
            descriptors);
        if (!bound.ok())
            state_->indirectAccesses.clear();
        return bound;
    }

public:
    CommandValidationResult setPipeline(const RenderPipeline& pipeline) override
    {
        return switchPipeline(pipeline, nullptr);
    }

    CommandValidationResult bindCompatiblePipeline(
        const RenderPipeline& pipeline, bool& preserved) override
    {
        preserved = false;
        return switchPipeline(pipeline, &preserved);
    }

    CommandValidationResult switchPipeline(const RenderPipeline& pipeline, bool* preserved)
    {
        const auto validation = validatePassOpen(state_, ended_, ActivePassKind::Render);
        if (!validation.ok()) {
            return validation;
        }
        if (scope_ && scope_->owners()->desc().pipeline.get() != &pipeline)
            return state_->fail("RHI-BINDLESS-GRAPHICS-PASS-SCOPE-PIPELINE-MISMATCH");
        auto indexed = bindlessState(pipeline);
        if (indexed && state_->sectionChild)
            return state_->fail("RHI-GRAPHICS-SECTION-COMMAND-UNSUPPORTED");
        const auto* vertexLayouts = indexed ? &indexed->renderState.vertexBuffers : nullptr;
        if (!indexed) {
            if (!pipeline.shaderReflection().bindlessContractVersion.empty())
                return state_->fail("RHI-BINDLESS-RECORD-AUTHORIZATION-INVALID");
            if (const auto* id =
                    renderPipelinePassDiagnostic(pipeline, passDesc_, subpassIndex_, vertexLayouts))
                return state_->fail(id);
        }
        for (const auto& layout : *vertexLayouts)
            if (layout.slot >= state_->vertexBindings.size())
                return state_->fail("RHI-VERTEX-INPUT-SLOT-CAPACITY");
        const bool sameLayout = preserved && pipelineBound_ && !indexed_ && !indexed && !scope_
            && state_->lifecycle.validationMode() == CommandValidationMode::Runtime
            && ordinaryLayout_.get() && ordinaryLayout_.get() == pipeline.layout();
        pipelineBound_ = false;
        activePipeline_ = nullptr;
        scopeBound_ = false;
        boundSnapshot_.reset();
        indexed_.reset();
        state_->indirectAccesses.clear();
        if (indexed) {
            const auto compatible = validateBindlessRenderPass(indexed->renderState, passDesc_);
            if (!compatible.success)
                return state_->fail(compatible.diagnostics);
            viewportSet_ = false;
            scissorSet_ = false;
            if (!indexed->authorization->issuedBy(state_->issuer, indexed->authorization))
                return state_->fail("RHI-BINDLESS-RECORD-AUTHORIZATION-INVALID");
            if (!state_->retainedPipelines.canRetain(indexed))
                return state_->fail("RHI-BINDLESS-COMMAND-PIPELINE-BUDGET");
        }
        if (!pipeline.layout()) {
            return state_->fail("render pipeline has no pipeline layout");
        }
        if (!state_->admitPipeline(pipeline))
            return state_->lastValidation;
        pipelineLayout_ = pipeline.layout();
        shaderReflection_ = &pipeline.shaderReflection();
        pushBinding_ = pipeline.pushConstantBinding();
        pipeline_usesPatchListTessellation_ = pipeline.usesPatchListTessellation();
        const bool keepSets = sameLayout && boundDescriptors_.preserveSetsForPipeline();
        if (!keepSets)
            boundDescriptors_.reset();
        if (preserved)
            *preserved = keepSets;
        ordinaryLayout_ = {pipelineLayout_, pipelineLayout_->lifetimeTicket()};
        pipelineBound_ = true;
        activePipeline_ = &pipeline;
        vertexLayouts_ = vertexLayouts;
        if (indexed) {
            state_->retainedPipelines.retain(indexed);
            indexed_ = std::move(indexed);
        }
        return state_->record();
    }

    CommandValidationResult setViewport(const ViewportState& viewport) override
    {
        const auto validation = validatePassOpen(state_,
            ended_,
            ActivePassKind::Render,
            semantics::ViewportScissorDiagCode::kPassNotOpen);
        if (!validation.ok())
            return validation;
        // L2 invariant: pipeline must be bound before dynamic viewport state.
        // Matches the gate drawIndexed applies; prevents setting rasterizer
        // state with no pipeline to anchor it to (AGENTS.md RHI Rule 4: no
        // implicit state). The stable diagnostic code is asserted by
        // rhi_dynamic_viewport_scissor_contract_tests.
        if (!pipelineBound_) {
            return state_->fail(
                std::pmr::string(rhi::semantics::ViewportScissorDiagCode::kNoPipeline)
                + "render pipeline must be bound before setViewport");
        }
        if (indexed_ && !indexed_->renderState.dynamicViewportScissor)
            return state_->fail("RHI-BINDLESS-RECORD-DYNAMIC-STATE-NOT-ENABLED");
        const auto valueResult = rhi::semantics::validateViewportCommand(viewport);
        if (!valueResult.success) {
            return state_->fail(valueResult.diagnostics);
        }
        viewportSet_ = true;
        return state_->record();
    }

    CommandValidationResult setScissor(const ScissorState& scissor) override
    {
        const auto validation = validatePassOpen(state_,
            ended_,
            ActivePassKind::Render,
            semantics::ViewportScissorDiagCode::kPassNotOpen);
        if (!validation.ok())
            return validation;
        if (!pipelineBound_) {
            return state_->fail(
                std::pmr::string(rhi::semantics::ViewportScissorDiagCode::kNoPipeline)
                + "render pipeline must be bound before setScissor");
        }
        if (indexed_ && !indexed_->renderState.dynamicViewportScissor)
            return state_->fail("RHI-BINDLESS-RECORD-DYNAMIC-STATE-NOT-ENABLED");
        const auto valueResult = rhi::semantics::validateScissorCommand(scissor);
        if (!valueResult.success) {
            return state_->fail(valueResult.diagnostics);
        }
        scissorSet_ = true;
        return state_->record();
    }

    CommandValidationResult bindVertexBuffer(
        std::uint32_t slot, const GpuBuffer& buffer, std::uint64_t offsetBytes) override
    {
        const auto validation = validatePassOpen(state_, ended_, ActivePassKind::Render);
        if (!validation.ok())
            return validation;
        if (!resourceRegistryMatches(buffer, state_->registry))
            return state_->fail("RHI-NULL-VERTEX-BUFFER-IDENTITY");
        if ((buffer.desc().usage & ResourceUsage::VertexBuffer) == ResourceUsage::None)
            return state_->fail("RHI-NULL-VERTEX-BUFFER-USAGE");
        if (offsetBytes >= buffer.desc().sizeBytes)
            return state_->fail("RHI-NULL-VERTEX-BUFFER-OFFSET");
        if (slot >= state_->vertexBindings.size())
            return state_->fail("RHI-VERTEX-INPUT-SLOT-CAPACITY");
        if (!state_->admitResources({buffer.id()}))
            return state_->lastValidation;
        state_->vertexBindings[slot] =
            RecorderState::VertexBinding{buffer.desc().sizeBytes, offsetBytes};
        return state_->record();
    }

    CommandValidationResult bindIndexBuffer(
        const GpuBuffer& buffer, IndexFormat format, std::uint64_t offsetBytes) override
    {
        const auto validation = validatePassOpen(state_, ended_, ActivePassKind::Render);
        if (!validation.ok())
            return validation;
        if (!resourceRegistryMatches(buffer, state_->registry))
            return state_->fail("RHI-NULL-INDEX-BUFFER-IDENTITY");
        if ((buffer.desc().usage & ResourceUsage::IndexBuffer) == ResourceUsage::None)
            return state_->fail("RHI-NULL-INDEX-BUFFER-USAGE");
        const auto elementBytes = IndexInputConsumptionContract::elementBytes(format);
        if (!elementBytes)
            return state_->fail("RHI-INDEX-INPUT-FORMAT-UNKNOWN");
        if (offsetBytes >= buffer.desc().sizeBytes || offsetBytes % elementBytes)
            return state_->fail("RHI-NULL-INDEX-BUFFER-OFFSET");
        if (!state_->admitResources({buffer.id()}))
            return state_->lastValidation;
        indexElements_ = (buffer.desc().sizeBytes - offsetBytes) / elementBytes;
        indexContent_ = buffer.initializedIndexContent();
        indexFormat_ = format;
        indexOffset_ = offsetBytes;
        return state_->record();
    }

    CommandValidationResult bindTessellationFactorBuffer(const GpuBuffer& buffer,
        std::uint64_t offsetBytes,
        std::uint32_t instanceStrideBytes) override
    {
        if (state_->sectionChild)
            return state_->fail("RHI-GRAPHICS-SECTION-COMMAND-UNSUPPORTED");
        const auto validation = validatePassOpen(state_, ended_, ActivePassKind::Render);
        if (!validation.ok()) {
            return validation;
        }
        if (pipelineBound_ && !pipeline_usesPatchListTessellation_) {
            return state_->fail("RHI-NULL-TESSELLATION-FACTOR-BUFFER-REQUIRES-PATCHLIST");
        }
        if ((buffer.desc().usage & ResourceUsage::StorageBuffer) == ResourceUsage::None
            || instanceStrideBytes == 0u || (offsetBytes & 3u) != 0u
            || (instanceStrideBytes & 3u) != 0u || offsetBytes > buffer.desc().sizeBytes
            || buffer.desc().sizeBytes - offsetBytes < sizeof(std::uint32_t)) {
            return state_->fail("RHI-NULL-TESSELLATION-FACTOR-BUFFER-DESC-INVALID");
        }
        if (!state_->admitResources({buffer.id()}))
            return state_->lastValidation;
        tessellationFactorBufferBound_ = true;
        return state_->record();
    }

    CommandValidationResult bindDescriptorSet(std::uint32_t set,
        const DescriptorSet& descriptorSet,
        const std::uint32_t* dynamicOffsets,
        std::uint32_t dynamicOffsetCount) override
    {
        const auto validation = validatePassOpen(state_, ended_, ActivePassKind::Render);
        if (!validation.ok()) {
            return validation;
        }
        if (indexed_) {
            boundSnapshot_.reset();
            return state_->fail("RHI-BINDLESS-RECORD-SNAPSHOT-REQUIRED");
        }
        const auto bindingValidation =
            boundDescriptors_.validateSetBinding(pipelineLayout_, set, descriptorSet);
        if (!bindingValidation.success) {
            return state_->fail(bindingValidation.diagnostics);
        }
        if (!state_->admitDescriptor(descriptorSet))
            return state_->lastValidation;
        const auto trackingValidation =
            boundDescriptors_.bindSet(set, descriptorSet, dynamicOffsets, dynamicOffsetCount);
        if (!trackingValidation.success) {
            return state_->fail(trackingValidation.diagnostics);
        }
        return state_->record();
    }

    CommandValidationResult bindDescriptorTable(
        std::uint32_t set, const DescriptorTable& descriptorTable) override
    {
        const auto validation = validatePassOpen(state_, ended_, ActivePassKind::Render);
        if (!validation.ok()) {
            return validation;
        }
        if (indexed_) {
            boundSnapshot_.reset();
            return state_->fail("RHI-BINDLESS-RECORD-SNAPSHOT-REQUIRED");
        }
        const auto bindingValidation =
            validateDescriptorTableBinding(pipelineLayout_, set, descriptorTable);
        if (!bindingValidation.success) {
            return state_->fail(bindingValidation.diagnostics);
        }
        if (!state_->admitDescriptor(descriptorTable))
            return state_->lastValidation;
        const auto trackingValidation = boundDescriptors_.bindTable(set, descriptorTable);
        if (!trackingValidation.success) {
            return state_->fail(trackingValidation.diagnostics);
        }
        return state_->record();
    }

    CommandValidationResult pushConstants(ShaderStage stages,
        std::uint32_t offsetBytes,
        std::uint32_t sizeBytes,
        const void* data) override
    {
        const auto validation = validatePassOpen(state_, ended_, ActivePassKind::Render);
        if (!validation.ok()) {
            return validation;
        }
        auto pcCmdResult =
            rhi::semantics::validatePushConstantCommand(stages, offsetBytes, sizeBytes, data);
        if (!pcCmdResult.success) {
            return state_->fail(pcCmdResult.diagnostics);
        }
        auto pcBindResult = rhi::semantics::validatePushConstantBinding(pushBinding_,
            pipelineLayout_,
            ShaderStage::Vertex | ShaderStage::Fragment,
            stages,
            offsetBytes,
            sizeBytes,
            shaderReflection_,
            state_->lifecycle.validationMode());
        if (!pcBindResult.success) {
            return state_->fail(pcBindResult.diagnostics);
        }
        if (pushState_.hasUnconsumedUpdate()) {
            return state_->fail(
                std::pmr::string(rhi::semantics::PushConstantDiagCode::kDuplicateUnconsumed)
                + "push constants already set without intervening draw/dispatch");
        }
        pushState_.onPush();
        return state_->record();
    }

    CommandValidationResult executeSecondary(const SecondaryCommandBuffer& commandBuffer) override
    {
        if (state_->sectionChild || sectionBudget_.count)
            return state_->fail("RHI-GRAPHICS-SECTION-COMMAND-UNSUPPORTED");
        if (const auto status = state_->lifecycle.validateConsumption(commandBuffer); !status)
            return state_->fail(status.diagnosticIdView());
        if (state_->maxResourceOwners)
            return state_->fail("RHI-NULL-RESOURCE-OWNER-SECONDARY-UNMODELED");
        if (indexed_)
            return state_->fail("RHI-BINDLESS-SECONDARY-CONTRACT-UNAVAILABLE");
        const auto descriptorUse = boundDescriptors_.validateForExecution(
            pipelineLayout_, shaderReflection_, ShaderStage::Vertex | ShaderStage::Fragment);
        if (!descriptorUse.success)
            return state_->fail(descriptorUse.diagnostics);
        const auto validation = validatePassOpen(
            state_, ended_, ActivePassKind::Render, nullptr, commandBuffer.commandCount());
        if (!validation.ok()) {
            return validation;
        }
        if (!pipelineBound_) {
            return state_->fail("render pipeline must be bound before executeSecondary");
        }
        const auto* secondary = dynamic_cast<const NullSecondaryCommandBuffer*>(&commandBuffer);
        if (!secondary) {
            return state_->fail("RHI-NULL-SECONDARY-COMMAND-BUFFER-TYPE-INVALID");
        }
        if (pipeline_usesPatchListTessellation_ != secondary->patchList()
            || (pipeline_usesPatchListTessellation_
                && (!secondary->tessellationFactorBufferBound()
                    || secondary->patchControlPointCount() == 0u
                    || (shaderReflection_
                        && shaderReflection_->metalTessellationControlPointCount != 0u
                        && shaderReflection_->metalTessellationControlPointCount
                            != secondary->patchControlPointCount())))) {
            return state_->fail("RHI-NULL-SECONDARY-PATCH-CONTRACT-MISMATCH");
        }
        state_->commandCount += commandBuffer.commandCount();
        return state_->succeed();
    }

    CommandValidationResult executeRenderBundle(const RenderBundle& bundle) override
    {
        if (state_->sectionChild || sectionBudget_.count)
            return state_->fail("RHI-GRAPHICS-SECTION-COMMAND-UNSUPPORTED");
        if (const auto status = state_->lifecycle.validateConsumption(bundle); !status)
            return state_->fail(status.diagnosticIdView());
        if (state_->maxResourceOwners)
            return state_->fail("RHI-NULL-RESOURCE-OWNER-BUNDLE-UNMODELED");
        if (!pipelineBound_)
            return state_->fail("RHI-BINDLESS-RECORD-PIPELINE-REQUIRED");
        if (indexed_)
            return state_->fail("RHI-BINDLESS-BUNDLE-CONTRACT-UNAVAILABLE");
        const auto descriptorUse = boundDescriptors_.validateForExecution(
            pipelineLayout_, shaderReflection_, ShaderStage::Vertex | ShaderStage::Fragment);
        if (!descriptorUse.success)
            return state_->fail(descriptorUse.diagnostics);
        const auto validation = validatePassOpen(
            state_, ended_, ActivePassKind::Render, nullptr, bundle.commandCount());
        if (!validation.ok()) {
            return validation;
        }
        const auto* renderBundle = dynamic_cast<const NullRenderBundle*>(&bundle);
        if (!renderBundle) {
            return state_->fail("RHI-NULL-RENDER-BUNDLE-TYPE-INVALID");
        }
        if (pipeline_usesPatchListTessellation_ != renderBundle->patchList()
            || (pipeline_usesPatchListTessellation_
                && (!renderBundle->tessellationFactorBufferBound()
                    || renderBundle->patchControlPointCount() == 0u
                    || (shaderReflection_
                        && shaderReflection_->metalTessellationControlPointCount != 0u
                        && shaderReflection_->metalTessellationControlPointCount
                            != renderBundle->patchControlPointCount())))) {
            return state_->fail("RHI-NULL-RENDER-BUNDLE-PATCH-CONTRACT-MISMATCH");
        }
        state_->commandCount += bundle.commandCount();
        return state_->succeed();
    }

    CommandValidationResult drawIndexed(std::uint32_t indexCount,
        std::uint32_t instanceCount,
        std::uint32_t firstIndex,
        std::int32_t baseVertex,
        std::uint32_t firstInstance) override
    {
        const auto validation = validatePassOpen(state_, ended_, ActivePassKind::Render);
        if (!validation.ok()) {
            return validation;
        }
        if (!pipelineBound_) {
            return state_->fail("render pipeline must be bound before drawIndexed");
        }
        if (const auto resources = validateDrawResources(); !resources)
            return resources;
        if (!indexElements_)
            return state_->fail("RHI-NULL-DRAW-INDEXED-REQUIRES-INDEX-BUFFER");
        if (!indexCount)
            return state_->fail("RHI-INDEX-INPUT-DRAW-EMPTY");
        if (!core::containsUnsignedRange(std::uint64_t{0u},
                *indexElements_,
                std::uint64_t{firstIndex},
                std::uint64_t{indexCount}))
            return state_->fail("RHI-NULL-INDEX-BUFFER-RANGE");
        IndexDrawRange fetch;
        if (!vertexLayouts_->empty()) {
            if (!indexContent_)
                return state_->fail("RHI-NULL-INDEX-CONTENT-SOURCE-MISSING");
            if (const auto* id = indexContent_->analyze(indexFormat_,
                    indexOffset_,
                    firstIndex,
                    indexCount,
                    baseVertex,
                    fetch,
                    state_->lifecycle.validationMode()))
                return state_->fail(id);
        }
        if (const auto* id = validateVertexConsumption(
                fetch.vertexCount, fetch.firstVertex, instanceCount, firstInstance))
            return state_->fail(id);
        if (indexContent_) {
            const auto* id = state_->indexContents
                ? state_->indexContents->retainIndexContent(*indexContent_)
                : "RHI-INDEX-CONTENT-RETENTION-MISSING";
            if (id)
                return state_->fail(id);
        }
        pushState_.onConsume();
        return state_->record();
    }

    CommandValidationResult drawIndexedIndirect(const GpuBuffer& indirect,
        std::uint64_t offset,
        std::uint32_t count,
        std::uint32_t stride) override
    {
        if (state_->sectionChild || sectionBudget_.count)
            return state_->fail("RHI-GRAPHICS-SECTION-COMMAND-UNSUPPORTED");
        if (!pipelineBound_)
            return state_->fail("RHI-BINDLESS-RECORD-PIPELINE-REQUIRED");
        if (indexed_) {
            const auto valid = validateBindlessIndirectDrawAccess(
                indirect, offset, count, stride, state_->indirectAccesses);
            if (!valid.success)
                return state_->fail(valid.diagnostics);
            return state_->fail("RHI-BINDLESS-INDIRECT-CONTRACT-UNAVAILABLE");
        }
        const auto pass = validatePassOpen(state_, ended_, ActivePassKind::Render);
        if (!pass.ok())
            return pass;
        if (const auto resources = validateDrawResources(); !resources)
            return resources;
        if (const auto* id = indirectInputDiagnostic(indirect, offset, count, stride))
            return state_->fail(id);
        if (!state_->admitResources({indirect.id()}))
            return state_->lastValidation;
        pushState_.onConsume();
        return state_->record();
    }

    CommandValidationResult drawIndexedIndirectCount(const GpuBuffer& args,
        std::uint64_t argsOffset,
        const GpuBuffer& count,
        std::uint64_t countOffset,
        std::uint32_t maxDrawCount,
        std::uint32_t stride) override
    {
        if (state_->sectionChild || sectionBudget_.count)
            return state_->fail("RHI-GRAPHICS-SECTION-COMMAND-UNSUPPORTED");
        if (!pipelineBound_)
            return state_->fail("RHI-BINDLESS-RECORD-PIPELINE-REQUIRED");
        if (indexed_)
            return state_->fail("RHI-BINDLESS-INDIRECT-CONTRACT-UNAVAILABLE");
        const auto pass = validatePassOpen(state_, ended_, ActivePassKind::Render);
        if (!pass.ok())
            return pass;
        if (const auto resources = validateDrawResources(); !resources)
            return resources;
        if (const auto* id = indirectInputDiagnostic(args, argsOffset, maxDrawCount, stride))
            return state_->fail(id);
        if (!resourceRegistryMatches(count, state_->registry))
            return state_->fail("RHI-NULL-INDIRECT-BUFFER-IDENTITY");
        if ((count.desc().usage & ResourceUsage::IndirectBuffer) == ResourceUsage::None
            || countOffset % sizeof(std::uint32_t)
            || !core::containsUnsignedRange(std::uint64_t{0u},
                count.desc().sizeBytes,
                countOffset,
                std::uint64_t{sizeof(std::uint32_t)}))
            return state_->fail("RHI-NULL-INDIRECT-COUNT-RANGE");
        if (!state_->admitResources({args.id(), count.id()}))
            return state_->lastValidation;
        pushState_.onConsume();
        return state_->record();
    }

    CommandValidationResult draw(std::uint32_t vertexCount,
        std::uint32_t instanceCount,
        std::uint32_t firstVertex,
        std::uint32_t firstInstance) override
    {
        const auto validation = validatePassOpen(state_, ended_, ActivePassKind::Render);
        if (!validation.ok()) {
            return validation;
        }
        if (!pipelineBound_) {
            return state_->fail("render pipeline must be bound before draw");
        }
        if (vertexCount == 0) {
            return state_->fail("draw requires vertexCount > 0");
        }
        if (const auto resources = validateDrawResources(); !resources)
            return resources;
        if (const auto* id =
                validateVertexConsumption(vertexCount, firstVertex, instanceCount, firstInstance))
            return state_->fail(id);
        pushState_.onConsume();
        return state_->record();
    }

    CommandValidationResult writeTimestamp(const QueryPool&, std::uint32_t) override
    {
        if (state_->sectionChild)
            return state_->fail("RHI-GRAPHICS-SECTION-COMMAND-UNSUPPORTED");
        return CommandValidationResult::failure(
            "RHI-NULL-TIMESTAMP-UNSUPPORTED", state_->commandCount);
    }

    CommandValidationResult nextSubpass() override
    {
        if (state_->sectionChild || sectionBudget_.count)
            return state_->fail("RHI-GRAPHICS-SECTION-COMMAND-UNSUPPORTED");
        const auto validation = validatePassOpen(state_, ended_, ActivePassKind::Render);
        if (!validation.ok()) {
            return validation;
        }
        if (indexed_)
            return state_->fail("RHI-BINDLESS-RENDER-PASS-ABI-UNAVAILABLE");
        if (subpassCount_ <= 1u)
            return state_->succeed();
        // Bounds check: reject advancing past the last declared subpass.
        // Matches the Vulkan backend's nextSubpass bounds check.
        if (subpassCount_ > 1 && subpassIndex_ + 1 >= subpassCount_) {
            return state_->fail("null backend nextSubpass exceeds subpass count");
        }
        ++subpassIndex_;
        pipelineBound_ = false;
        activePipeline_ = nullptr;
        vertexLayouts_ = nullptr;
        pipelineLayout_ = nullptr;
        shaderReflection_ = nullptr;
        boundDescriptors_.reset();
        state_->indirectAccesses.clear();
        // L2 invariant: dynamic viewport/scissor does NOT persist across
        // subpass boundaries. Each subpass must re-issue setViewport /
        // setScissor if it needs a non-default rect. Resetting the tracking
        // flags here lets the contract test assert that a setViewport issued
        // before nextSubpass is "forgotten" by the next subpass.
        boundSnapshot_.reset();
        viewportSet_ = false;
        scissorSet_ = false;
        tessellationFactorBufferBound_ = false;
        return state_->record();
    }

    std::uint32_t currentSubpassIndex() const override { return subpassIndex_; }

    CommandValidationResult end() override
    {
        if (state_->sectionChild || (sectionBudget_.count && !sectionsExecuted_))
            return state_->fail("RHI-GRAPHICS-SECTIONS-END-STATE");
        const auto validation = validatePassOpen(state_,
            ended_,
            sectionBudget_.count ? ActivePassKind::SectionedRender : ActivePassKind::Render);
        if (!validation.ok()) {
            return validation;
        }
        if (scope_ && !scopeBound_)
            return state_->fail("RHI-BINDLESS-GRAPHICS-PASS-SCOPE-NOT-BOUND");
        ended_ = true;
        state_->activePass = ActivePassKind::None;
        state_->lifecycle.endPass();
        pushState_.onPassEnd();
        boundDescriptors_.reset();
        boundSnapshot_.reset();
        indexed_.reset();
        state_->indirectAccesses.clear();
        scope_.reset();
        state_->graphicsAccesses.clear();
        return state_->record();
    }

private:
    CommandValidationResult validateDrawResources()
    {
        if (pipeline_usesPatchListTessellation_ && !tessellationFactorBufferBound_) {
            return state_->fail("RHI-NULL-PATCH-DRAW-REQUIRES-TESSELLATION-FACTOR-BUFFER");
        }
        if (indexed_ && indexed_->renderState.dynamicViewportScissor
            && (!viewportSet_ || !scissorSet_))
            return state_->fail("RHI-BINDLESS-RECORD-VIEWPORT-SCISSOR-REQUIRED");
        const auto indexedUse =
            validateIndexedUse(state_, indexed_, boundSnapshot_, !scope_ || scopeBound_);
        if (!indexedUse.success)
            return state_->fail(indexedUse.diagnostics);
        const auto descriptorValidation = boundDescriptors_.validateForExecution(
            pipelineLayout_, shaderReflection_, ShaderStage::Vertex | ShaderStage::Fragment);
        if (!descriptorValidation.success) {
            return state_->fail(descriptorValidation.diagnostics);
        }
        return state_->succeed();
    }

    const char* indirectInputDiagnostic(const GpuBuffer& args,
        std::uint64_t offset,
        std::uint32_t count,
        std::uint32_t stride) const noexcept
    {
        if (!resourceRegistryMatches(args, state_->registry))
            return "RHI-NULL-INDIRECT-BUFFER-IDENTITY";
        if (!IndexedIndirectSequenceRange(args.desc(), offset, count, stride).valid())
            return "RHI-INDIRECT-SEQUENCE-RANGE-INVALID";
        if (!indexElements_)
            return "RHI-NULL-DRAW-INDEXED-REQUIRES-INDEX-BUFFER";
        return validateVertexConsumption(1u, 0u, 1u, 0u);
    }

    const char* validateVertexConsumption(std::uint64_t vertexCount,
        std::uint64_t firstVertex,
        std::uint32_t instanceCount,
        std::uint32_t firstInstance) const noexcept
    {
        if (!instanceCount)
            return "RHI-VERTEX-INPUT-DRAW-EMPTY";
        for (const auto& layout : *vertexLayouts_) {
            const auto& bound = state_->vertexBindings[layout.slot];
            if (!bound)
                return "RHI-VERTEX-INPUT-BINDING-MISSING";
            VertexInputStreamInspection stream{};
            if (const auto* id = VertexInputValidation::inspectStream(layout, stream))
                return id;
            if (const auto* id = VertexInputValidation::validateStreamRange(stream,
                    bound->bufferBytes,
                    bound->offsetBytes,
                    vertexCount,
                    firstVertex,
                    instanceCount,
                    firstInstance))
                return id;
        }
        return nullptr;
    }

    struct Section {
        core::UniquePtr<NullRenderPassEncoder> encoder;
        bool started = false;
        bool sealed = false;
    };

    RecorderStatePtr state_;
    RenderPassSectionBudget sectionBudget_{};
    std::array<Section, RenderPassSectionBudget::maxSections> sections_{};
    bool sectionsExecuted_ = false;
    RenderPassDesc passDesc_;
    std::shared_ptr<const BindlessPipelineState> indexed_;
    std::shared_ptr<const BindlessSnapshot> boundSnapshot_;
    core::LifetimeObserver<const PipelineLayout> ordinaryLayout_;
    const PipelineLayout* pipelineLayout_ = nullptr;
    const ShaderReflectionDesc* shaderReflection_ = nullptr;
    rhi::semantics::PushConstantBindingFacts pushBinding_;
    BoundDescriptorSlots boundDescriptors_;
    rhi::semantics::PushConstantConsumptionState pushState_;
    bool ended_ = false;
    bool pipelineBound_ = false;
    const RenderPipeline* activePipeline_ = nullptr;
    const core::pmr::Vector<VertexBufferLayoutDesc>* vertexLayouts_ = nullptr;
    bool pipeline_usesPatchListTessellation_ = false;
    bool tessellationFactorBufferBound_ = false;
    bool viewportSet_ = false; // tracks setViewport for nextSubpass reset
    bool scissorSet_ = false;  // tracks setScissor for nextSubpass reset
    std::uint32_t subpassIndex_ = 0;
    std::uint32_t subpassCount_ = 1;
    std::optional<std::uint64_t> indexElements_;
    std::optional<GpuBuffer::InitializedIndexContent> indexContent_;
    IndexFormat indexFormat_ = IndexFormat::Uint16;
    std::uint64_t indexOffset_ = 0u;
    std::shared_ptr<const BindlessPreparedGraphicsBinding> scope_;
    bool scopeBound_ = false;
};

class NullComputePassEncoder final : public ComputePassEncoder, public BindlessPassExtension {
public:
    CommandValidationResult bindPreparedComputeBinding(
        std::shared_ptr<const BindlessPreparedComputeBinding> binding,
        const BindlessAccessDeclarations& accesses) override
    {
        const auto pass = validatePassOpen(state_, ended_, ActivePassKind::Compute);
        if (!pass.ok())
            return pass;
        if (!binding || !binding->sharedOwnerMatches(binding)
            || !isPreparedComputeBinding(*binding))
            return state_->fail("RHI-BINDLESS-PREPARED-COMPUTE-PAYLOAD-MISMATCH");
        if (!activePipeline_ || binding->owners()->desc().pipeline.get() != activePipeline_)
            return state_->fail("RHI-BINDLESS-PREPARED-COMPUTE-PIPELINE-MISMATCH");
        const DescriptorSet* descriptors = nullptr;
        const auto valid = binding->descriptorForRecord(
            *binding->owners()->desc().pipeline, accesses, descriptors);
        if (!valid.success)
            return state_->fail(valid.diagnostics);
        if (!state_->retainedBindings.canRetain(binding))
            return state_->fail("RHI-BINDLESS-PREPARED-COMPUTE-COMMAND-BUDGET");
        const auto& desc = binding->owners()->desc();
        const auto result = bindIndexedSnapshot(state_,
            indexed_,
            boundSnapshot_,
            pipelineLayout_,
            boundDescriptors_,
            desc.snapshot,
            desc.plan,
            desc.generation,
            accesses,
            descriptors);
        if (result.ok())
            state_->retainedBindings.retain(std::move(binding));
        return result;
    }

    std::uint64_t recordingIdentity() const noexcept override { return state_->recordingIdentity; }

    explicit NullComputePassEncoder(RecorderStatePtr state)
        : state_(std::move(state)), boundDescriptors_(state_->lifecycle)
    {}

    void* queryInterface(std::string_view extension) noexcept override
    {
        return extension == kExtensionBindlessCross ? static_cast<BindlessPassExtension*>(this)
                                                    : nullptr;
    }

    CommandValidationResult bindSnapshot(std::shared_ptr<const BindlessSnapshot> snapshot,
        const BindlessLoweringPlan& selected,
        std::uint64_t generation,
        const BindlessAccessDeclarations& accesses) override
    {
        const auto pass = validatePassOpen(state_, ended_, ActivePassKind::Compute);
        if (!pass.ok())
            return pass;
        return bindIndexedSnapshot(state_,
            indexed_,
            boundSnapshot_,
            pipelineLayout_,
            boundDescriptors_,
            std::move(snapshot),
            selected,
            generation,
            accesses);
    }

    CommandValidationResult setPipeline(const ComputePipeline& pipeline) override
    {
        const auto validation = validatePassOpen(state_, ended_, ActivePassKind::Compute);
        if (!validation.ok()) {
            return validation;
        }
        pipelineBound_ = false;
        boundSnapshot_.reset();
        indexed_.reset();
        activePipeline_ = nullptr;
        auto indexed = bindlessState(pipeline);
        if (indexed) {
            if (!indexed->authorization->issuedBy(state_->issuer, indexed->authorization))
                return state_->fail("RHI-BINDLESS-RECORD-AUTHORIZATION-INVALID");
            if (!state_->retainedPipelines.canRetain(indexed))
                return state_->fail("RHI-BINDLESS-COMMAND-PIPELINE-BUDGET");
        } else if (!pipeline.shaderReflection().bindlessContractVersion.empty()) {
            return state_->fail("RHI-BINDLESS-RECORD-AUTHORIZATION-INVALID");
        }
        if (!pipeline.layout()) {
            return state_->fail("compute pipeline has no pipeline layout");
        }
        if (!state_->admitPipeline(pipeline))
            return state_->lastValidation;
        pipelineLayout_ = pipeline.layout();
        shaderReflection_ = &pipeline.shaderReflection();
        pushBinding_ = pipeline.pushConstantBinding();
        boundDescriptors_.reset();
        pipelineBound_ = true;
        if (indexed) {
            state_->retainedPipelines.retain(indexed);
            indexed_ = std::move(indexed);
        }
        activePipeline_ = &pipeline;
        return state_->record();
    }

    CommandValidationResult bindDescriptorSet(std::uint32_t set,
        const DescriptorSet& descriptorSet,
        const std::uint32_t* dynamicOffsets,
        std::uint32_t dynamicOffsetCount) override
    {
        const auto validation = validatePassOpen(state_, ended_, ActivePassKind::Compute);
        if (!validation.ok()) {
            return validation;
        }
        if (indexed_) {
            boundSnapshot_.reset();
            return state_->fail("RHI-BINDLESS-RECORD-SNAPSHOT-REQUIRED");
        }
        const auto bindingValidation =
            boundDescriptors_.validateSetBinding(pipelineLayout_, set, descriptorSet);
        if (!bindingValidation.success) {
            return state_->fail(bindingValidation.diagnostics);
        }
        if (!state_->admitDescriptor(descriptorSet))
            return state_->lastValidation;
        const auto trackingValidation =
            boundDescriptors_.bindSet(set, descriptorSet, dynamicOffsets, dynamicOffsetCount);
        if (!trackingValidation.success) {
            return state_->fail(trackingValidation.diagnostics);
        }
        return state_->record();
    }

    CommandValidationResult bindDescriptorTable(
        std::uint32_t set, const DescriptorTable& descriptorTable) override
    {
        const auto validation = validatePassOpen(state_, ended_, ActivePassKind::Compute);
        if (!validation.ok()) {
            return validation;
        }
        if (indexed_) {
            boundSnapshot_.reset();
            return state_->fail("RHI-BINDLESS-RECORD-SNAPSHOT-REQUIRED");
        }
        const auto bindingValidation =
            validateDescriptorTableBinding(pipelineLayout_, set, descriptorTable);
        if (!bindingValidation.success) {
            return state_->fail(bindingValidation.diagnostics);
        }
        if (!state_->admitDescriptor(descriptorTable))
            return state_->lastValidation;
        const auto trackingValidation = boundDescriptors_.bindTable(set, descriptorTable);
        if (!trackingValidation.success) {
            return state_->fail(trackingValidation.diagnostics);
        }
        return state_->record();
    }

    CommandValidationResult pushConstants(ShaderStage stages,
        std::uint32_t offsetBytes,
        std::uint32_t sizeBytes,
        const void* data) override
    {
        const auto validation = validatePassOpen(state_, ended_, ActivePassKind::Compute);
        if (!validation.ok()) {
            return validation;
        }
        auto pcCmdResult =
            rhi::semantics::validatePushConstantCommand(stages, offsetBytes, sizeBytes, data);
        if (!pcCmdResult.success) {
            return state_->fail(pcCmdResult.diagnostics);
        }
        auto pcBindResult = rhi::semantics::validatePushConstantBinding(pushBinding_,
            pipelineLayout_,
            ShaderStage::Compute,
            stages,
            offsetBytes,
            sizeBytes,
            shaderReflection_,
            state_->lifecycle.validationMode());
        if (!pcBindResult.success) {
            return state_->fail(pcBindResult.diagnostics);
        }
        if (pushState_.hasUnconsumedUpdate()) {
            return state_->fail(
                std::pmr::string(rhi::semantics::PushConstantDiagCode::kDuplicateUnconsumed)
                + "push constants already set without intervening draw/dispatch");
        }
        pushState_.onPush();
        return state_->record();
    }

    CommandValidationResult dispatch(std::uint32_t x, std::uint32_t y, std::uint32_t z) override
    {
        const auto validation = validatePassOpen(state_, ended_, ActivePassKind::Compute);
        if (!validation.ok()) {
            return validation;
        }
        if (!pipelineBound_) {
            return state_->fail("compute pipeline must be bound before dispatch");
        }
        const auto indexedUse = validateIndexedUse(state_, indexed_, boundSnapshot_);
        if (!indexedUse.success)
            return state_->fail(indexedUse.diagnostics);
        const auto descriptorValidation = boundDescriptors_.validateForExecution(
            pipelineLayout_, shaderReflection_, ShaderStage::Compute);
        if (!descriptorValidation.success) {
            return state_->fail(descriptorValidation.diagnostics);
        }
        if (const auto groups = state_->lifecycle.validateDispatchGroups({x, y, z}); !groups)
            return state_->fail(groups.diagnosticIdView());
        pushState_.onConsume();
        return state_->record();
    }

    CommandValidationResult dispatchIndirect(
        const GpuBuffer& arguments, std::uint64_t offset) override
    {
        const auto pass = validatePassOpen(state_, ended_, ActivePassKind::Compute);
        if (!pass.ok())
            return pass;
        if (!pipelineBound_)
            return state_->fail("RHI-BINDLESS-RECORD-PIPELINE-REQUIRED");
        if (indexed_)
            return state_->fail("RHI-BINDLESS-INDIRECT-CONTRACT-UNAVAILABLE");
        const auto descriptors = boundDescriptors_.validateForExecution(
            pipelineLayout_, shaderReflection_, ShaderStage::Compute);
        if (!descriptors.success)
            return state_->fail(descriptors.diagnostics);
        if (!resourceRegistryMatches(arguments, state_->registry))
            return state_->fail("RHI-NULL-INDIRECT-BUFFER-IDENTITY");
        if ((arguments.desc().usage & ResourceUsage::IndirectBuffer) == ResourceUsage::None
            || offset % sizeof(std::uint32_t)
            || !core::containsUnsignedRange(std::uint64_t{0u},
                arguments.desc().sizeBytes,
                offset,
                std::uint64_t{3u * sizeof(std::uint32_t)}))
            return state_->fail("RHI-INDIRECT-DISPATCH-RANGE");
        return state_->fail(semantics::kIndirectDispatchContentUnproven);
    }

    CommandValidationResult writeTimestamp(const QueryPool&, std::uint32_t) override
    {
        return CommandValidationResult::failure(
            "RHI-NULL-TIMESTAMP-UNSUPPORTED", state_->commandCount);
    }

    CommandValidationResult end() override
    {
        const auto validation = validatePassOpen(state_, ended_, ActivePassKind::Compute);
        if (!validation.ok()) {
            return validation;
        }
        ended_ = true;
        state_->activePass = ActivePassKind::None;
        state_->lifecycle.endPass();
        pushState_.onPassEnd();
        boundDescriptors_.reset();
        boundSnapshot_.reset();
        indexed_.reset();
        return state_->record();
    }

private:
    RecorderStatePtr state_;
    std::shared_ptr<const BindlessPipelineState> indexed_;
    std::shared_ptr<const BindlessSnapshot> boundSnapshot_;
    const ComputePipeline* activePipeline_ = nullptr;
    const PipelineLayout* pipelineLayout_ = nullptr;
    const ShaderReflectionDesc* shaderReflection_ = nullptr;
    rhi::semantics::PushConstantBindingFacts pushBinding_;
    BoundDescriptorSlots boundDescriptors_;
    rhi::semantics::PushConstantConsumptionState pushState_;
    bool ended_ = false;
    bool pipelineBound_ = false;
};

class NullTransferPassEncoder final : public TransferPassEncoder {
public:
    explicit NullTransferPassEncoder(RecorderStatePtr state) : state_(std::move(state)) {}

    CommandValidationResult copyBufferToBuffer(std::uint64_t sizeBytes) override
    {
        const auto validation = validatePassOpen(
            state_, ended_, ActivePassKind::Transfer, nullptr, sizeBytes ? 1u : 0u);
        if (!validation.ok()) {
            return validation;
        }
        if (sizeBytes == 0) {
            return state_->succeed();
        }
        if (state_->maxResourceOwners)
            return state_->fail("RHI-NULL-RESOURCE-OWNER-IDENTITY");
        return state_->record();
    }

    CommandValidationResult copyBufferToBuffer(const BufferCopyDesc& desc) override
    {
        const auto validation = validateTransferOpen();
        if (!validation.ok()) {
            return validation;
        }
        if (!desc.sourceBuffer.isValid() || !desc.destinationBuffer.isValid()
            || desc.sizeBytes == 0) {
            return state_->fail("buffer-to-buffer copy requires valid buffers and size");
        }
        if (state_->registry
            && state_->registry->bufferGpuTransferWritesSealed(desc.destinationBuffer))
            return state_->fail("RHI-BUFFER-GPU-WRITES-SEALED");
        if (!state_->admitResources({desc.sourceBuffer, desc.destinationBuffer}))
            return state_->lastValidation;
        return state_->record();
    }

    CommandValidationResult copyBufferToTexture(const BufferToTextureCopyDesc& desc) override
    {
        const auto validation = validateTransferOpen();
        if (!validation.ok()) {
            return validation;
        }
        if (!desc.mipLayouts.empty() || !desc.sourceBuffer.isValid()
            || !desc.destinationTexture.isValid() || !isValidRange(desc.textureSubresources)
            || !isValidExtent(desc.extent) || desc.bytesPerRow == 0 || desc.rowsPerImage == 0
            || (desc.bytesPerRow % 256u) != 0u) {
            return state_->fail(
                "buffer-to-texture copy requires valid resources, layout, and extent");
        }
        if (!state_->admitResources({desc.sourceBuffer, desc.destinationTexture}))
            return state_->lastValidation;
        return state_->record();
    }

    CommandValidationResult copyTextureToBuffer(const TextureToBufferCopyDesc& desc) override
    {
        const auto validation = validateTransferOpen();
        if (!validation.ok()) {
            return validation;
        }
        if (!desc.mipLayouts.empty() || !desc.sourceTexture.isValid()
            || !desc.destinationBuffer.isValid() || !isValidRange(desc.textureSubresources)
            || !isValidExtent(desc.extent) || desc.bytesPerRow == 0 || desc.rowsPerImage == 0) {
            return state_->fail(
                "texture-to-buffer copy requires valid resources, layout, and extent");
        }
        if (state_->registry
            && state_->registry->bufferGpuTransferWritesSealed(desc.destinationBuffer))
            return state_->fail("RHI-BUFFER-GPU-WRITES-SEALED");
        if (!state_->admitResources({desc.sourceTexture, desc.destinationBuffer}))
            return state_->lastValidation;
        return state_->record();
    }

    CommandValidationResult copyTextureToTexture(const TextureToTextureCopyDesc& desc) override
    {
        const auto validation = validateTransferOpen();
        if (!validation.ok()) {
            return validation;
        }
        if (!desc.mipLayouts.empty() || !desc.sourceTexture.isValid()
            || !desc.destinationTexture.isValid() || !isValidRange(desc.sourceSubresources)
            || !isValidRange(desc.destinationSubresources) || !isValidExtent(desc.extent)) {
            return state_->fail(
                "texture-to-texture copy requires valid resources, subresources, and extent");
        }
        if (!state_->admitResources({desc.sourceTexture, desc.destinationTexture}))
            return state_->lastValidation;
        return state_->record();
    }

    CommandValidationResult uploadBuffer(const UploadBufferDesc& desc) override
    {
        const auto validation = validateTransferOpen();
        if (!validation.ok()) {
            return validation;
        }
        if (!desc.sourceUploadBuffer.isValid() || !desc.destinationResource.isValid()
            || desc.sizeBytes == 0 || desc.stagingIntent != StagingIntent::Upload
            || !desc.backendOwnedStaging) {
            return state_->fail("upload command requires backend-owned upload staging intent");
        }
        if (state_->registry
            && state_->registry->bufferGpuTransferWritesSealed(desc.destinationResource))
            return state_->fail("RHI-BUFFER-GPU-WRITES-SEALED");
        if (!state_->admitResources({desc.sourceUploadBuffer, desc.destinationResource}))
            return state_->lastValidation;
        return state_->record();
    }

    CommandValidationResult uploadTexture(const UploadTextureDesc& desc) override
    {
        const auto validation = validateTransferOpen();
        if (!validation.ok()) {
            return validation;
        }
        if (!desc.destinationTexture.isValid()) {
            return state_->fail("uploadTexture: destination texture id must be valid");
        }
        if (desc.extent.width == 0 || desc.extent.height == 0 || desc.extent.depth == 0) {
            return state_->fail("uploadTexture: extent must be non-zero");
        }
        if (desc.format == TextureFormat::Unknown) {
            return state_->fail("uploadTexture: format must be specified");
        }
        if (desc.bytesPerRow == 0 || desc.rowsPerImage == 0) {
            return state_->fail("uploadTexture: bytesPerRow and rowsPerImage must be non-zero");
        }
        if (desc.pixelData == nullptr || desc.pixelDataSize == 0) {
            return state_->fail("uploadTexture: pixelData must be non-null with non-zero size");
        }
        if (desc.stagingIntent != StagingIntent::Upload) {
            return state_->fail("uploadTexture: staging intent must be Upload");
        }
        if (!desc.backendOwnedStaging) {
            return state_->fail("uploadTexture: backend-owned staging is required");
        }
        if (!desc.mipLayouts.empty() || desc.subresources.mipLevelCount != 1u) {
            return state_->fail("RHI-NULL-TEXTURE-UPLOAD-PER-MIP-LAYOUT-NOT-MODELED");
        }
        if (isValidRange(desc.subresources) && desc.mipLevel > 0
            && desc.subresources.baseMipLevel != desc.mipLevel) {
            return state_->fail("uploadTexture: mipLevel must match subresources.baseMipLevel");
        }
        if (!state_->admitUpload(desc.destinationTexture))
            return state_->lastValidation;
        // destinationOffset is the L2 sub-rect origin (default (0,0,0) for
        // full-texture uploads). Null does not track destination texture
        // extent, so it cannot bounds-check offset+extent, but it accepts the
        // field so callers exercising the sub-rect upload contract (e.g.
        // dynamic glyph atlas updates) get a non-failing record path.
        return state_->record();
    }

    CommandValidationResult readbackTexture(const ReadbackTextureDesc& desc) override
    {
        const auto validation = validateTransferOpen();
        if (!validation.ok()) {
            return validation;
        }
        if (!desc.sourceResource.isValid() || !desc.destinationReadbackBuffer.isValid()
            || desc.sizeBytes == 0 || desc.stagingIntent != StagingIntent::Readback
            || !desc.backendOwnedStaging) {
            return state_->fail("readback command requires backend-owned readback staging intent");
        }
        if (!desc.mipLayouts.empty() || desc.extent.width != 0u || desc.extent.height != 0u
            || desc.extent.depth != 0u || desc.destinationOffsetBytes != 0u
            || desc.bytesPerRow != 0u || desc.rowsPerImage != 0u
            || desc.sourceSubresources.mipLevelCount != 0u
            || desc.sourceSubresources.arrayLayerCount != 0u) {
            return state_->fail("RHI-NULL-EXPLICIT-READBACK-LAYOUT-NOT-MODELED");
        }
        if (!state_->admitResources({desc.sourceResource, desc.destinationReadbackBuffer}))
            return state_->lastValidation;
        return state_->record();
    }

    CommandValidationResult end() override
    {
        const auto validation = validatePassOpen(state_, ended_, ActivePassKind::Transfer);
        if (!validation.ok()) {
            return validation;
        }
        ended_ = true;
        state_->activePass = ActivePassKind::None;
        state_->lifecycle.endPass();
        return state_->record();
    }

private:
    CommandValidationResult validateTransferOpen()
    {
        return validatePassOpen(state_, ended_, ActivePassKind::Transfer);
    }

    RecorderStatePtr state_;
    bool ended_ = false;
};

class NullRenderBundleEncoder final : public RenderBundleEncoder {
public:
    explicit NullRenderBundleEncoder(RenderBundleDesc desc) : desc_(std::move(desc)) {}

    CommandValidationResult bindTessellationFactorBuffer(const GpuBuffer& buffer,
        std::uint64_t offsetBytes,
        std::uint32_t instanceStrideBytes) override
    {
        if (const auto status = recordingAvailability(); !status)
            return rhi::CommandValidationResult::failure(status, commandCount_);
        if (recording_.terminal()) {
            return arp::rhi::CommandValidationResult::failure(
                "render bundle encoder already finished", commandCount_);
        }
        if (desc_.primitiveTopology != PrimitiveTopology::PatchList
            || desc_.patchControlPointCount == 0u) {
            return arp::rhi::CommandValidationResult::failure(
                "RHI-NULL-RENDER-BUNDLE-TESSELLATION-FACTOR-BUFFER-REQUIRES-PATCHLIST",
                commandCount_);
        }
        if ((buffer.desc().usage & ResourceUsage::StorageBuffer) == ResourceUsage::None
            || instanceStrideBytes == 0u || (offsetBytes & 3u) != 0u
            || (instanceStrideBytes & 3u) != 0u || offsetBytes > buffer.desc().sizeBytes
            || buffer.desc().sizeBytes - offsetBytes < sizeof(std::uint32_t)) {
            return arp::rhi::CommandValidationResult::failure(
                "RHI-NULL-RENDER-BUNDLE-TESSELLATION-FACTOR-BUFFER-DESC-INVALID", commandCount_);
        }
        tessellationFactorBufferBound_ = true;
        return arp::rhi::CommandValidationResult::recorded(commandCount_);
    }

    CommandValidationResult bindIndexBuffer(const GpuBuffer&, IndexFormat, std::uint64_t) override
    {
        if (const auto status = recordingAvailability(); !status)
            return rhi::CommandValidationResult::failure(status, commandCount_);
        if (recording_.terminal()) {
            return arp::rhi::CommandValidationResult::failure(
                "render bundle encoder already finished", commandCount_);
        }
        return arp::rhi::CommandValidationResult::recorded(commandCount_);
    }

    CommandValidationResult drawIndexed(std::uint32_t indexCount,
        std::uint32_t,
        std::uint32_t,
        std::int32_t,
        std::uint32_t) override
    {
        if (const auto status = recordingAvailability(); !status)
            return rhi::CommandValidationResult::failure(status, commandCount_);
        if (recording_.terminal()) {
            return arp::rhi::CommandValidationResult::failure(
                "render bundle encoder already finished", commandCount_);
        }
        if (desc_.primitiveTopology == PrimitiveTopology::PatchList
            && (!tessellationFactorBufferBound_ || desc_.patchControlPointCount == 0u
                || (indexCount % desc_.patchControlPointCount) != 0u)) {
            return arp::rhi::CommandValidationResult::failure(
                "RHI-NULL-RENDER-BUNDLE-PATCH-DRAW-CONTRACT-INVALID", commandCount_);
        }
        ++commandCount_;
        return arp::rhi::CommandValidationResult::recorded(commandCount_);
    }

    CommandValidationResult draw(
        std::uint32_t vertexCount, std::uint32_t, std::uint32_t firstVertex, std::uint32_t) override
    {
        if (const auto status = recordingAvailability(); !status)
            return rhi::CommandValidationResult::failure(status, commandCount_);
        if (recording_.terminal()) {
            return arp::rhi::CommandValidationResult::failure(
                "render bundle encoder already finished", commandCount_);
        }
        if (desc_.primitiveTopology == PrimitiveTopology::PatchList
            && (!tessellationFactorBufferBound_ || desc_.patchControlPointCount == 0u
                || (vertexCount % desc_.patchControlPointCount) != 0u
                || (firstVertex % desc_.patchControlPointCount) != 0u)) {
            return arp::rhi::CommandValidationResult::failure(
                "RHI-NULL-RENDER-BUNDLE-PATCH-DRAW-CONTRACT-INVALID", commandCount_);
        }
        ++commandCount_;
        return arp::rhi::CommandValidationResult::recorded(commandCount_);
    }

    Result<core::UniquePtr<RenderBundle>> executeFinish() override
    {
        using Output = Result<core::UniquePtr<RenderBundle>>;
        if (recording_.terminal()) {
            return Output::failure("RHI-RENDER-BUNDLE-ENCODER-FINISHED");
        }
        if (!recording_.beginFinish())
            return Output::failure("RHI-COMMAND-PASS-RESERVATION-ACTIVE");
        auto result = arp::core::makeUnique<NullRenderBundle>(commandCount_,
            desc_.primitiveTopology == PrimitiveTopology::PatchList,
            desc_.patchControlPointCount,
            tessellationFactorBufferBound_);
        recording_.finish();
        return Output::success(std::move(result));
    }

private:
    RenderBundleDesc desc_;
    std::uint32_t commandCount_ = 0;
    rhi::RecordingLifecycle recording_;
    bool tessellationFactorBufferBound_ = false;
};

class NullSecondaryCommandEncoder final : public SecondaryCommandEncoder {
public:
    explicit NullSecondaryCommandEncoder(SecondaryCommandEncoderDesc desc) : desc_(std::move(desc))
    {}

    CommandValidationResult pushConstants(
        ShaderStage, std::uint32_t, std::uint32_t, const void*) override
    {
        if (const auto status = recordingAvailability(); !status)
            return rhi::CommandValidationResult::failure(status, commandCount_);
        if (recording_.terminal()) {
            return arp::rhi::CommandValidationResult::failure(
                "secondary command encoder already finished", commandCount_);
        }
        // A-04: secondary push recording not supported in this profile.
        return arp::rhi::CommandValidationResult::failure(
            rhi::semantics::PushConstantDiagCode::kSecondaryNotSupported
                + std::pmr::string("secondary push-constant recording is not supported"),
            commandCount_);
    }

    CommandValidationResult bindIndexBuffer(const GpuBuffer&, IndexFormat, std::uint64_t) override
    {
        if (const auto status = recordingAvailability(); !status)
            return rhi::CommandValidationResult::failure(status, commandCount_);
        return recording_.terminal()
            ? arp::rhi::CommandValidationResult::failure(
                  "secondary command encoder already finished", commandCount_)
            : arp::rhi::CommandValidationResult::recorded(commandCount_);
    }

    CommandValidationResult bindTessellationFactorBuffer(const GpuBuffer& buffer,
        std::uint64_t offsetBytes,
        std::uint32_t instanceStrideBytes) override
    {
        if (const auto status = recordingAvailability(); !status)
            return rhi::CommandValidationResult::failure(status, commandCount_);
        if (recording_.terminal()) {
            return arp::rhi::CommandValidationResult::failure(
                "secondary command encoder already finished", commandCount_);
        }
        if (desc_.primitiveTopology != PrimitiveTopology::PatchList
            || desc_.patchControlPointCount == 0u) {
            return arp::rhi::CommandValidationResult::failure(
                "RHI-NULL-SECONDARY-TESSELLATION-FACTOR-BUFFER-REQUIRES-PATCHLIST", commandCount_);
        }
        if ((buffer.desc().usage & ResourceUsage::StorageBuffer) == ResourceUsage::None
            || instanceStrideBytes == 0u || (offsetBytes & 3u) != 0u
            || (instanceStrideBytes & 3u) != 0u || offsetBytes > buffer.desc().sizeBytes
            || buffer.desc().sizeBytes - offsetBytes < sizeof(std::uint32_t)) {
            return arp::rhi::CommandValidationResult::failure(
                "RHI-NULL-SECONDARY-TESSELLATION-FACTOR-BUFFER-DESC-INVALID", commandCount_);
        }
        tessellationFactorBufferBound_ = true;
        return arp::rhi::CommandValidationResult::recorded(commandCount_);
    }

    CommandValidationResult drawIndexed(std::uint32_t indexCount,
        std::uint32_t,
        std::uint32_t,
        std::int32_t,
        std::uint32_t) override
    {
        if (const auto status = recordingAvailability(); !status)
            return rhi::CommandValidationResult::failure(status, commandCount_);
        if (recording_.terminal()) {
            return arp::rhi::CommandValidationResult::failure(
                "secondary command encoder already finished", commandCount_);
        }
        if (desc_.primitiveTopology == PrimitiveTopology::PatchList
            && (!tessellationFactorBufferBound_ || desc_.patchControlPointCount == 0u
                || (indexCount % desc_.patchControlPointCount) != 0u)) {
            return arp::rhi::CommandValidationResult::failure(
                "RHI-NULL-SECONDARY-PATCH-DRAW-CONTRACT-INVALID", commandCount_);
        }
        ++commandCount_;
        return arp::rhi::CommandValidationResult::recorded(commandCount_);
    }

    CommandValidationResult draw(
        std::uint32_t vertexCount, std::uint32_t, std::uint32_t firstVertex, std::uint32_t) override
    {
        if (const auto status = recordingAvailability(); !status)
            return rhi::CommandValidationResult::failure(status, commandCount_);
        if (recording_.terminal()) {
            return arp::rhi::CommandValidationResult::failure(
                "secondary command encoder already finished", commandCount_);
        }
        if (desc_.primitiveTopology == PrimitiveTopology::PatchList
            && (!tessellationFactorBufferBound_ || desc_.patchControlPointCount == 0u
                || (vertexCount % desc_.patchControlPointCount) != 0u
                || (firstVertex % desc_.patchControlPointCount) != 0u)) {
            return arp::rhi::CommandValidationResult::failure(
                "RHI-NULL-SECONDARY-PATCH-DRAW-CONTRACT-INVALID", commandCount_);
        }
        ++commandCount_;
        return arp::rhi::CommandValidationResult::recorded(commandCount_);
    }

    Result<core::UniquePtr<SecondaryCommandBuffer>> executeFinish() override
    {
        using Output = Result<core::UniquePtr<SecondaryCommandBuffer>>;
        if (recording_.terminal()) {
            return Output::failure("RHI-SECONDARY-COMMAND-ENCODER-FINISHED");
        }
        if (!recording_.beginFinish())
            return Output::failure("RHI-COMMAND-PASS-RESERVATION-ACTIVE");
        auto result = arp::core::makeUnique<NullSecondaryCommandBuffer>(commandCount_,
            desc_.primitiveTopology == PrimitiveTopology::PatchList,
            desc_.patchControlPointCount,
            tessellationFactorBufferBound_);
        recording_.finish();
        return Output::success(std::move(result));
    }

private:
    SecondaryCommandEncoderDesc desc_;
    std::uint32_t commandCount_ = 0;
    rhi::RecordingLifecycle recording_;
    bool tessellationFactorBufferBound_ = false;
};

class NullCommandEncoder final : public CommandEncoder, public RenderPassSectionEncoding {
public:
    CommandValidationResult prepareBindlessGraphicsPass(
        std::shared_ptr<const BindlessPreparedGraphicsBinding> binding,
        const BindlessAccessDeclarations& accesses) override
    {
        if (const auto status = recordingAvailability(); !status)
            return rhi::CommandValidationResult::failure(status, recordedCommandCount());
        if (state_->lifecycle.terminal() || state_->hasActivePass() || state_->pendingGraphics)
            return state_->fail("RHI-BINDLESS-GRAPHICS-PASS-SCOPE-RECORDING-INVALID");
        if (!state_->issuer)
            return state_->fail("RHI-BINDLESS-GRAPHICS-PASS-SCOPE-UNAVAILABLE");
        if (!binding || !binding->sharedOwnerMatches(binding)
            || !isPreparedGraphicsBinding(*binding))
            return state_->fail("RHI-BINDLESS-PREPARED-GRAPHICS-PAYLOAD-MISMATCH");
        const auto& desc = binding->owners()->desc();
        auto valid = binding->validateForRecord(*desc.pipeline, accesses);
        if (!valid.success)
            return state_->fail(valid.diagnostics);
        const auto indexed = bindlessState(*desc.pipeline);
        if (!indexed || !indexed->authorization->issuedBy(state_->issuer, indexed->authorization))
            return state_->fail("RHI-BINDLESS-RECORD-AUTHORIZATION-INVALID");
        if (!state_->retainedPipelines.canRetain(indexed)
            || !state_->retainedSnapshots.canRetain(desc.snapshot)
            || !state_->retainedBindings.canRetain(binding))
            return state_->fail("RHI-BINDLESS-GRAPHICS-PASS-SCOPE-COMMAND-BUDGET");
        valid = state_->graphicsAccesses.capture(accesses);
        if (!valid.success)
            return state_->fail(valid.diagnostics);
        state_->retainedPipelines.retain(indexed);
        state_->retainedSnapshots.retain(desc.snapshot);
        state_->retainedBindings.retain(binding);
        state_->pendingGraphics = std::move(binding);
        return state_->record();
    }

    std::uint64_t recordingIdentity() const noexcept override { return state_->recordingIdentity; }

    explicit NullCommandEncoder(const CommandEncoderDesc& desc,
        const BindlessCrossExtension* issuer,
        ResourceRegistryPtr registry,
        core::UniquePtr<common::CommandRetentionStorage> indices)
        : state_(arp::core::makeShared<RecorderState>(
              desc, issuer, std::move(registry), std::move(indices))),
          sectionIndexMetadataBytes_(desc.maxIndexContentMetadataBytes)
    {
        attachRecordingLifecycle(state_->lifecycle);
    }

    ResourceBarrierResult transition(
        GpuBuffer& buffer, ResourceState before, ResourceState after) override
    {
        if (const auto status = recordingAvailability(); !status)
            return rhi::ResourceBarrierResult{status};
        if (state_->lifecycle.terminal()) {
            state_->fail("resource state transition rejected after command encoder finish");
            return {state_->lastValidation.status()};
        }
        if (state_->hasActivePass()) {
            state_->fail("resource state transition rejected while active pass is open");
            return {state_->lastValidation.status()};
        }

        if (!state_->admitResources({buffer.id()}))
            return {state_->lastValidation.status()};
        auto result = transitionStatefulResource(
            *recordedStates_, dynamic_cast<StatefulResource*>(&buffer), before, after);
        if (result.ok()) {
            state_->record();
        } else {
            state_->fail(result.status().diagnosticIdView());
        }
        return result;
    }

    ResourceBarrierResult transition(
        GpuTexture& texture, ResourceState before, ResourceState after) override
    {
        if (const auto status = recordingAvailability(); !status)
            return rhi::ResourceBarrierResult{status};
        if (state_->lifecycle.terminal()) {
            state_->fail("resource state transition rejected after command encoder finish");
            return {state_->lastValidation.status()};
        }
        if (state_->hasActivePass()) {
            state_->fail("resource state transition rejected while active pass is open");
            return {state_->lastValidation.status()};
        }

        if (!state_->admitResources({texture.id()}))
            return {state_->lastValidation.status()};
        auto result = transitionStatefulResource(
            *recordedStates_, dynamic_cast<StatefulResource*>(&texture), before, after);
        if (result.ok()) {
            state_->record();
        } else {
            state_->fail(result.status().diagnosticIdView());
        }
        return result;
    }

    ResourceBarrierResult transition(GpuTexture& texture,
        const TextureSubresourceRange& range,
        ResourceState before,
        ResourceState after) override
    {
        if (const auto status = recordingAvailability(); !status)
            return rhi::ResourceBarrierResult{status};
        if (state_->lifecycle.terminal()) {
            state_->fail(
                "texture subresource state transition rejected after command encoder finish");
            return {state_->lastValidation.status()};
        }
        if (state_->hasActivePass()) {
            state_->fail("texture subresource state transition rejected while active pass is open");
            return {state_->lastValidation.status()};
        }

        if (!state_->admitResources({texture.id()}))
            return {state_->lastValidation.status()};
        auto result = transitionStatefulTextureSubresource(*recordedStates_,
            dynamic_cast<StatefulTextureResource*>(&texture),
            range,
            before,
            after);
        if (result.ok()) {
            state_->record();
        } else {
            state_->fail(result.status().diagnosticIdView());
        }
        return result;
    }

    ResourceBarrierResult transition(GpuBuffer& buffer, const ResourceBarrierDesc& desc) override
    {
        if (const auto status = recordingAvailability(); !status)
            return rhi::ResourceBarrierResult{status};
        if (const auto* id = rhi::semantics::ResourceAccessUsageValidation::validateGeometryBarrier(
                buffer.desc(), desc, desc.before, desc.after)) {
            state_->fail(id);
            return {state_->lastValidation.status()};
        }
        if (state_->lifecycle.terminal()) {
            state_->fail("resource barrier rejected after command encoder finish");
            return {state_->lastValidation.status()};
        }
        if (state_->hasActivePass()) {
            state_->fail("resource barrier rejected while active pass is open");
            return {state_->lastValidation.status()};
        }

        const auto barrierValidation = validateBarrierDesc(desc, buffer.id(), false);
        if (!barrierValidation.success) {
            state_->fail(barrierValidation.diagnostics);
            return {arp::rhi::Status::failure(barrierValidation.diagnostics),
                buffer.id(),
                desc.before,
                desc.after};
        }

        if (!state_->admitResources({buffer.id()}))
            return {state_->lastValidation.status()};
        auto result = transitionStatefulResource(
            *recordedStates_, dynamic_cast<StatefulResource*>(&buffer), desc.before, desc.after);
        result = applyBarrierMetadata(result, desc, false);
        if (result.ok()) {
            state_->record();
        } else {
            state_->fail(result.status().diagnosticIdView());
        }
        return result;
    }

    ResourceBarrierResult transition(GpuTexture& texture, const ResourceBarrierDesc& desc) override
    {
        if (const auto status = recordingAvailability(); !status)
            return rhi::ResourceBarrierResult{status};
        if (const auto* id = rhi::semantics::ResourceAccessUsageValidation::validateGeometryBarrier(
                texture.desc(), desc, desc.before, desc.after)) {
            state_->fail(id);
            return {state_->lastValidation.status()};
        }
        if (state_->lifecycle.terminal()) {
            state_->fail("texture resource barrier rejected after command encoder finish");
            return {state_->lastValidation.status()};
        }
        if (state_->hasActivePass()) {
            state_->fail("texture resource barrier rejected while active pass is open");
            return {state_->lastValidation.status()};
        }

        const auto barrierValidation = validateBarrierDesc(desc, texture.id(), true);
        if (!barrierValidation.success) {
            state_->fail(barrierValidation.diagnostics);
            return {arp::rhi::Status::failure(barrierValidation.diagnostics),
                texture.id(),
                desc.before,
                desc.after};
        }

        if (!state_->admitResources({texture.id()}))
            return {state_->lastValidation.status()};
        auto result = transitionStatefulTextureSubresource(*recordedStates_,
            dynamic_cast<StatefulTextureResource*>(&texture),
            desc.textureSubresources,
            desc.before,
            desc.after);
        result = applyBarrierMetadata(result, desc, true);
        if (result.ok()) {
            state_->record();
        } else {
            state_->fail(result.status().diagnosticIdView());
        }
        return result;
    }

    ResourceBarrierResult memoryBarrier(
        GpuBuffer& buffer, const ResourceMemoryBarrierDesc& desc) override
    {
        if (const auto status = recordingAvailability(); !status)
            return rhi::ResourceBarrierResult{status};
        if (const auto* id = rhi::semantics::ResourceAccessUsageValidation::validateGeometryBarrier(
                buffer.desc(), desc, buffer.state(), buffer.state())) {
            state_->fail(id);
            return {state_->lastValidation.status()};
        }
        if (state_->lifecycle.terminal()) {
            state_->fail("RHI-RESOURCE-MEMORY-BARRIER-RECORDING-FINISHED");
            return {state_->lastValidation.status()};
        }
        if (state_->hasActivePass()) {
            state_->fail("RHI-RESOURCE-MEMORY-BARRIER-ACTIVE-PASS");
            return {state_->lastValidation.status()};
        }
        if (const auto* diagnostics =
                rhi::semantics::validateResourceMemoryBarrierDesc(desc, buffer.id())) {
            state_->fail(diagnostics);
            return {arp::rhi::Status::failure(diagnostics),
                buffer.id(),
                buffer.state(),
                buffer.state()};
        }
        if (dynamic_cast<StatefulResource*>(&buffer) == nullptr) {
            state_->fail("RHI-RESOURCE-MEMORY-BARRIER-BACKEND-RESOURCE-MISSING");
            return {state_->lastValidation.status(), buffer.id(), buffer.state(), buffer.state()};
        }
        if (!state_->admitResources({buffer.id()}))
            return {state_->lastValidation.status()};
        ResourceBarrierResult result{arp::rhi::Status::success()};

        result.resource = buffer.id();
        result.before = buffer.state();
        result.after = buffer.state();
        result.stageAccessAware = true;
        result.sourceStages = desc.sourceStages;
        result.destinationStages = desc.destinationStages;
        result.sourceAccess = desc.sourceAccess;
        result.destinationAccess = desc.destinationAccess;
        state_->record();
        return result;
    }

    ResourceBarrierResult memoryBarrier(
        GpuTexture& texture, const ResourceMemoryBarrierDesc& desc) override
    {
        if (const auto status = recordingAvailability(); !status)
            return rhi::ResourceBarrierResult{status};
        if (const auto* id = rhi::semantics::ResourceAccessUsageValidation::validateGeometryBarrier(
                texture.desc(), desc, texture.state(), texture.state())) {
            state_->fail(id);
            return {state_->lastValidation.status()};
        }
        if (state_->lifecycle.terminal()) {
            state_->fail("RHI-RESOURCE-MEMORY-BARRIER-RECORDING-FINISHED");
            return {state_->lastValidation.status()};
        }
        if (state_->hasActivePass()) {
            state_->fail("RHI-RESOURCE-MEMORY-BARRIER-ACTIVE-PASS");
            return {state_->lastValidation.status()};
        }
        if (const auto* diagnostics =
                rhi::semantics::validateResourceMemoryBarrierDesc(desc, texture.id())) {
            state_->fail(diagnostics);
            return {arp::rhi::Status::failure(diagnostics),
                texture.id(),
                texture.state(),
                texture.state()};
        }
        if (!state_->registry
            || !state_->registry->ownsResource(texture.id(), RegisteredResourceKind::Texture)) {
            state_->fail("RHI-RESOURCE-MEMORY-BARRIER-FOREIGN-RESOURCE");
            return {state_->lastValidation.status()};
        }
        if (dynamic_cast<StatefulTextureResource*>(&texture) == nullptr) {
            state_->fail("RHI-RESOURCE-MEMORY-BARRIER-BACKEND-RESOURCE-MISSING");
            return {
                state_->lastValidation.status(), texture.id(), texture.state(), texture.state()};
        }
        if (!state_->admitResources({texture.id()}))
            return {state_->lastValidation.status()};
        ResourceBarrierResult result{arp::rhi::Status::success()};

        result.resource = texture.id();
        result.before = texture.state();
        result.after = texture.state();
        result.stageAccessAware = true;
        result.sourceStages = desc.sourceStages;
        result.destinationStages = desc.destinationStages;
        result.sourceAccess = desc.sourceAccess;
        result.destinationAccess = desc.destinationAccess;
        state_->record();
        return result;
    }

    rhi::Result<arp::core::UniquePtr<RenderPassEncoder>> executeBeginRenderPass(
        const RenderPassDesc& desc) override
    {
        return beginGraphicsPass(desc, nullptr);
    }

    void* queryInterface(std::string_view extension) noexcept override
    {
#if !defined(__MINGW32__) || defined(_GLIBCXX_ATOMIC_WORD_BUILTINS)
        if (extension == RenderPassSectionEncoding::extension && !state_->pendingGraphics)
            return static_cast<RenderPassSectionEncoding*>(this);
#endif
        return CommandEncoder::queryInterface(extension);
    }

    rhi::Result<core::UniquePtr<RenderPassEncoder>> beginRenderPassSections(
        const RenderPassDesc& desc, const RenderPassSectionBudget& budget) override
    {
        using Output = rhi::Result<core::UniquePtr<RenderPassEncoder>>;
        if (const auto status = recordingAvailability(); !status)
            return Output::failure(status);
        if (!queryInterface(RenderPassSectionEncoding::extension) || !budget.count
            || budget.count > RenderPassSectionBudget::maxSections || !budget.ownersPerSection
            || !budget.commandsPerSection || !desc.subpasses.empty() || desc.layeredRendering)
            return Output::failure("RHI-GRAPHICS-SECTIONS-PASS-UNSUPPORTED");
        return beginGraphicsPass(desc, &budget);
    }

private:
    rhi::Result<core::UniquePtr<RenderPassEncoder>> beginGraphicsPass(
        const RenderPassDesc& desc, const RenderPassSectionBudget* budget)
    {
        const auto renderPassValidation = validateRenderPassDesc(desc);
        if (!renderPassValidation.success) {
            state_->fail(renderPassValidation.diagnostics);
            return rhi::Result<arp::core::UniquePtr<RenderPassEncoder>>::failure(
                state_->lastValidation.status());
        }
        if (state_->pendingGraphics) {
            const auto valid = state_->pendingGraphics->validateOwners();
            if (!valid.success) {
                state_->fail(valid.diagnostics);
                return rhi::Result<arp::core::UniquePtr<RenderPassEncoder>>::failure(
                    state_->lastValidation.status());
            }
            const auto indexed = bindlessState(*state_->pendingGraphics->owners()->desc().pipeline);
            const auto compatible = indexed
                ? validateBindlessRenderPass(indexed->renderState, desc)
                : ValidationResult{false, "RHI-BINDLESS-PREPARED-GRAPHICS-PAYLOAD-MISMATCH"};
            if (!compatible.success) {
                state_->fail(compatible.diagnostics);
                return rhi::Result<arp::core::UniquePtr<RenderPassEncoder>>::failure(
                    state_->lastValidation.status());
            }
        }
        auto reservation = beginPass(
            ActivePassKind::Render, "render pass begin rejected while another active pass is open");
        if (!reservation) {
            return rhi::Result<arp::core::UniquePtr<RenderPassEncoder>>::failure(
                state_->lastValidation.status());
        }
        const auto subpassCount =
            desc.subpasses.empty() ? 1u : static_cast<std::uint32_t>(desc.subpasses.size());
        auto pass = arp::core::makeUnique<NullRenderPassEncoder>(
            state_, subpassCount, desc, state_->pendingGraphics);
        if (budget) {
            if (const auto status = pass->prepareSections(*budget, sectionIndexMetadataBytes_);
                !status)
                return rhi::Result<core::UniquePtr<RenderPassEncoder>>::failure(status);
        }
        if (!state_->admitAttachments(desc))
            return rhi::Result<core::UniquePtr<RenderPassEncoder>>::failure(
                state_->lastValidation.status());
        state_->pendingGraphics.reset();
        state_->activePass = budget ? ActivePassKind::SectionedRender : ActivePassKind::Render;
        reservation.commit();
        state_->record();
        return rhi::Result<arp::core::UniquePtr<RenderPassEncoder>>::success(std::move(pass));
    }

public:
    rhi::Result<arp::core::UniquePtr<ComputePassEncoder>> executeBeginComputePass(
        const ComputePassDesc&) override
    {
        auto reservation = beginPass(ActivePassKind::Compute,
            "compute pass begin rejected while another active pass is open");
        if (!reservation) {
            return rhi::Result<arp::core::UniquePtr<ComputePassEncoder>>::failure(
                state_->lastValidation.status());
        }
        auto pass = arp::core::makeUnique<NullComputePassEncoder>(state_);
        state_->activePass = ActivePassKind::Compute;
        reservation.commit();
        state_->record();
        return rhi::Result<arp::core::UniquePtr<ComputePassEncoder>>::success(std::move(pass));
    }

    rhi::Result<arp::core::UniquePtr<TransferPassEncoder>> executeBeginTransferPass(
        const TransferPassDesc&) override
    {
        auto reservation = beginPass(ActivePassKind::Transfer,
            "transfer pass begin rejected while another active pass is open");
        if (!reservation) {
            return rhi::Result<arp::core::UniquePtr<TransferPassEncoder>>::failure(
                state_->lastValidation.status());
        }
        auto pass = arp::core::makeUnique<NullTransferPassEncoder>(state_);
        state_->activePass = ActivePassKind::Transfer;
        reservation.commit();
        state_->record();
        return rhi::Result<arp::core::UniquePtr<TransferPassEncoder>>::success(std::move(pass));
    }

    rhi::Result<arp::core::UniquePtr<CommandBuffer>> executeFinish() override
    {
        if (state_->lifecycle.terminal()) {
            state_->fail("command encoder already finished");
            return rhi::Result<arp::core::UniquePtr<CommandBuffer>>::failure(
                state_->lastValidation.status());
        }
        if (state_->hasActivePass()) {
            state_->fail("command encoder finish rejected while active pass is open");
            return rhi::Result<arp::core::UniquePtr<CommandBuffer>>::failure(
                state_->lastValidation.status());
        }
        if (state_->pendingGraphics) {
            state_->fail("RHI-BINDLESS-GRAPHICS-PASS-SCOPE-NOT-CONSUMED");
            return rhi::Result<arp::core::UniquePtr<CommandBuffer>>::failure(
                state_->lastValidation.status());
        }
        if (!state_->lifecycle.beginFinish())
            return rhi::Result<arp::core::UniquePtr<CommandBuffer>>::failure(
                "RHI-COMMAND-PASS-RESERVATION-ACTIVE");
        if (state_->indexContents)
            (void)state_->indexContents->sealForSubmission();
        state_->succeed();
        auto commands = arp::core::makeUnique<NullCommandBuffer>(state_->commandCount,
            std::move(recordedStates_),
            std::move(state_->retainedPipelines),
            std::move(state_->retainedSnapshots),
            std::move(state_->retainedBindings),
            std::move(state_->indexContents));
        state_->lifecycle.finish();
        return rhi::Result<arp::core::UniquePtr<CommandBuffer>>::success(std::move(commands));
    }

    rhi::Status pushDebugGroup(std::string_view) override
    {
        if (const auto status = recordingAvailability(0u); !status)
            return status;
        if (state_->lifecycle.terminal())
            return rhi::Status::failure("RHI-COMMAND-ENCODER-FAILED");
        return rhi::Status::success();
    }

    rhi::Status popDebugGroup() override
    {
        if (const auto status = recordingAvailability(0u); !status)
            return status;
        if (state_->lifecycle.terminal())
            return rhi::Status::failure("RHI-COMMAND-ENCODER-FAILED");
        return rhi::Status::success();
    }

    rhi::Status insertDebugMarker(std::string_view) override
    {
        if (const auto status = recordingAvailability(0u); !status)
            return status;
        if (state_->lifecycle.terminal())
            return rhi::Status::failure("RHI-COMMAND-ENCODER-FAILED");
        return rhi::Status::success();
    }

    std::uint32_t recordedCommandCount() const noexcept override { return state_->commandCount; }

private:
    RecordingLifecycle::PassReservation beginPass(
        ActivePassKind passKind, const char* activeDiagnostic)
    {
        if (state_->lifecycle.terminal()) {
            state_->fail("command pass begin rejected after command encoder finish");
            return {};
        }
        if (state_->hasActivePass()) {
            state_->fail(activeDiagnostic);
            return {};
        }
        if (state_->pendingGraphics && passKind != ActivePassKind::Render) {
            state_->fail("RHI-BINDLESS-GRAPHICS-PASS-SCOPE-NOT-CONSUMED");
            return {};
        }
        auto reservation = state_->lifecycle.reservePass(&state_->commandCount);
        if (!reservation)
            state_->fail("RHI-COMMAND-PASS-RESERVATION-ACTIVE");
        return reservation;
    }

    RecorderStatePtr state_;
    const std::uint64_t sectionIndexMetadataBytes_;
    core::UniquePtr<core::MutationJournal> recordedStates_ =
        core::makeUnique<core::MutationJournal>();
};

} // namespace

::arp::rhi::Result<core::UniquePtr<::arp::rhi::CommandEncoder>> createCommandEncoder(
    const CommandEncoderDesc& desc,
    const BindlessCrossExtension* issuer,
    ResourceRegistryPtr registry)
{
    using Output = ::arp::rhi::Result<core::UniquePtr<::arp::rhi::CommandEncoder>>;
    if (const auto* id = ::arp::rhi::semantics::commandRetentionRequestDiagnostic(
            desc, CommandRetentionCapabilities{}))
        return Output::failure(id);
    const char* diagnostic = nullptr;
    auto indices = common::CommandRetentionStorage::prepareIndexContents(desc, diagnostic);
    if (diagnostic)
        return Output::failure(diagnostic);
    return Output::success(arp::core::makeUnique<NullCommandEncoder>(
        desc, issuer, std::move(registry), std::move(indices)));
}

std::shared_ptr<const GpuCompletion> submissionCompletion(const CommandBuffer& commands) noexcept
{
    const auto* buffer = dynamic_cast<const NullCommandBuffer*>(&commands);
    return buffer ? buffer->completion() : nullptr;
}

ValidationResult validateBindlessSubmission(
    const CommandBuffer& commands, const BindlessCrossExtension* issuer)
{
    const auto* buffer = dynamic_cast<const NullCommandBuffer*>(&commands);
    if (!buffer)
        return {false, "RHI-NULL-COMMAND-STATE-OWNER-MISSING"};
    return buffer->validateBindless(issuer);
}

arp::core::UniquePtr<SecondaryCommandEncoder> createSecondaryCommandEncoder(
    const SecondaryCommandEncoderDesc& desc)
{
    return arp::core::makeUnique<NullSecondaryCommandEncoder>(desc);
}

arp::core::UniquePtr<RenderBundleEncoder> createRenderBundleEncoder(const RenderBundleDesc& desc)
{
    return arp::core::makeUnique<NullRenderBundleEncoder>(desc);
}

} // namespace arp::rhi::null_backend

// endregion Null commands
