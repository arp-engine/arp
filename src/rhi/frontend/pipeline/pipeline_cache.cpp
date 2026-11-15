#include "rhi/frontend/pipeline/pipeline_definition_identity.h"
#include "rhi/frontend/pipeline/pipeline_state_copy.h"
#include "rhi/gpu_device.h"
#include "rhi/gpu_pipeline.h"

namespace arp::rhi {

PipelineCache::PipelineCache(GpuDevice& device, std::pmr::memory_resource* memoryResource)
    : device_(device),
      memoryResource_(memoryResource ? memoryResource : &core::defaultCpuMemoryResource()),
      renderCache_(memoryResource_), computeCache_(memoryResource_), layoutCache_(memoryResource_),
      sharedRenderCache_(memoryResource_), sharedLayoutCache_(memoryResource_)
{}

struct RenderPipelineLease::State {
    explicit State(const RenderPipelineDesc& source, core::SharedPtr<PipelineLayout> owner)
        : shader(ShaderPackageStateCopy::copy(*source.shaderPackage)), layout(std::move(owner)),
          definition(RenderPipelineStateCopy::copy(source))
    {
        definition.shaderPackage = &shader;
        definition.layout = layout.get();
    }

    ShaderPackageDesc shader;
    core::SharedPtr<PipelineLayout> layout;
    RenderPipelineDesc definition;
    core::UniquePtr<RenderPipeline> pipeline;
};

RenderPipeline* RenderPipelineLease::get() const noexcept
{
    return state_ ? state_->pipeline.get() : nullptr;
}

Result<core::SharedPtr<PipelineLayout>> PipelineCache::acquireSharedPipelineLayout(
    const PipelineLayoutDesc& desc)
try {
    using Output = Result<core::SharedPtr<PipelineLayout>>;
    if (const auto current = device_.availability(); !current.active())
        return Output::failure(failure(Status::failure(current.diagnosticId,
            {{DiagnosticContextField::DeviceGeneration, current.generation}})));

    const auto key = stablePipelineLayoutKey(desc);
    for (auto& entry : sharedLayoutCache_)
        if (entry.key == key && PipelineDefinitionIdentity::matches(entry.layout->desc(), desc)) {
            entry.lastUsedFrameSerial = currentFrameSerial_;
            ++layoutHitCount_;
            return Output::success(entry.layout);
        }
    if (budget_.valid() && entryCount() >= budget_.capacity) {
        ++budgetRejectionCount_;
        return Output::failure(failure(Status::failure("RHI-PIPELINE-CACHE-BUDGET-EXHAUSTED")));
    }
    auto creation = device_.createPipelineLayout(desc);
    if (!creation)
        return Output::failure(creation.status());
    auto layout = core::shareUnique(std::move(creation).takeValue());
    sharedLayoutCache_.push_back({key, layout, currentFrameSerial_});
    peakEntryCount_ = std::max<std::uint64_t>(peakEntryCount_, entryCount());
    ++layoutMissCount_;
    return Output::success(layout);
} catch (const std::bad_alloc&) {
    return Result<core::SharedPtr<PipelineLayout>>::failure(
        failure(Status::failure("RHI-PIPELINE-CACHE-CPU-ALLOCATION")));
}

Result<RenderPipelineLease> PipelineCache::acquireRenderPipelineLease(
    const RenderPipelineDesc& desc)
try {
    using Output = Result<RenderPipelineLease>;
    if (const auto current = device_.availability(); !current.active())
        return Output::failure(failure(Status::failure(current.diagnosticId,
            {{DiagnosticContextField::DeviceGeneration, current.generation}})));

    // Validation cannot be skipped because another descriptor happened to
    // hash the same. In particular a cache hit grants no artifact authority.
    if (!desc.layout || !desc.shaderPackage
        || !validateGeneratedShaderPackageInput(*desc.shaderPackage, false).success
        || !device_.validateRenderPipeline(desc).success)
        return Output::failure(
            failure(Status::failure("RHI-PIPELINE-CACHE-RENDERPIPELINELEASE-REJECTED")));
    auto layoutResult = acquireSharedPipelineLayout(desc.layout->desc());
    if (!layoutResult)
        return Output::failure(layoutResult.status());
    auto layout = std::move(layoutResult).takeValue();
    auto normalized = RenderPipelineStateCopy::copy(desc);
    normalized.layout = layout.get();
    const auto key = stableRenderPipelineStateKey(normalized);
    for (auto& entry : sharedRenderCache_)
        if (entry.key == key
            && PipelineDefinitionIdentity::matches(entry.state->definition, normalized)) {
            entry.lastUsedFrameSerial = currentFrameSerial_;
            ++renderHitCount_;
            RenderPipelineLease lease;
            lease.state_ = entry.state;
            return Output::success(std::move(lease));
        }
    if (budget_.valid() && entryCount() >= budget_.capacity) {
        ++budgetRejectionCount_;
        return Output::failure(failure(Status::failure("RHI-PIPELINE-CACHE-BUDGET-EXHAUSTED")));
    }
    auto state = core::makeShared<RenderPipelineLease::State>(normalized, std::move(layout));
    auto creation = device_.createRenderPipeline(state->definition);
    if (!creation)
        return Output::failure(creation.status());
    state->pipeline = std::move(creation).takeValue();
    sharedRenderCache_.push_back({key, state, currentFrameSerial_});
    peakEntryCount_ = std::max<std::uint64_t>(peakEntryCount_, entryCount());
    ++renderMissCount_;
    RenderPipelineLease lease;
    lease.state_ = std::move(state);
    return Output::success(std::move(lease));
} catch (const std::bad_alloc&) {
    return Result<RenderPipelineLease>::failure(
        failure(Status::failure("RHI-PIPELINE-CACHE-CPU-ALLOCATION")));
}

PipelineCache::~PipelineCache() = default;

Status PipelineCache::failure(Status status) const noexcept
{
    return device_.preparationStatus(std::move(status), DiagnosticOperation::Preparation);
}

Status PipelineCache::configureBudget(const semantics::CacheBudget& budget) noexcept
{
    if (!budget.valid() || entryCount() != 0u)
        return failure(
            Status::failure(!budget.valid() ? "RHI-PIPELINE-CACHE-BUDGET-INVALID"
                                            : "RHI-PIPELINE-CACHE-BUDGET-CONFIGURE-AFTER-USE"));
    budget_ = budget;
    return Status::success();
}

semantics::CacheBudgetStats PipelineCache::budgetStats() const noexcept
{
    return {budget_.valid(),
        budget_.valid() ? budget_.capacity : 0u,
        entryCount(),
        peakEntryCount_,
        budgetRejectionCount_};
}

Result<RenderPipeline*> PipelineCache::acquireRenderPipeline(const RenderPipelineDesc& desc)
try {
    using Output = Result<RenderPipeline*>;
    if (const auto current = device_.availability(); !current.active())
        return Output::failure(failure(Status::failure(current.diagnosticId,
            {{DiagnosticContextField::DeviceGeneration, current.generation}})));

    if (desc.shaderPackage
        && !validateGeneratedShaderPackageInput(*desc.shaderPackage, false).success)
        return Output::failure(
            failure(Status::failure("RHI-PIPELINE-CACHE-RENDERPIPELINE-REJECTED")));
    const auto key = stableRenderPipelineStateKey(desc);
    auto it = renderCache_.find(key);
    if (it != renderCache_.end()) {
        it->second.lastUsedFrameSerial = currentFrameSerial_;
        ++renderHitCount_;
        return Output::success(it->second.pipeline.get());
    }
    if (budget_.valid() && entryCount() >= budget_.capacity) {
        ++budgetRejectionCount_;
        return Output::failure(failure(Status::failure("RHI-PIPELINE-CACHE-BUDGET-EXHAUSTED")));
    }

    auto creation = device_.createRenderPipeline(desc);
    if (!creation)
        return Output::failure(creation.status());
    auto pipeline = std::move(creation).takeValue();
    RenderEntry entry;
    entry.pipeline = std::move(pipeline);
    entry.lastUsedFrameSerial = currentFrameSerial_;
    auto* ptr = entry.pipeline.get();
    renderCache_.emplace(key, std::move(entry));
    peakEntryCount_ = std::max<std::uint64_t>(peakEntryCount_, entryCount());
    ++renderMissCount_;
    return Output::success(ptr);
} catch (const std::bad_alloc&) {
    return Result<RenderPipeline*>::failure(
        failure(Status::failure("RHI-PIPELINE-CACHE-CPU-ALLOCATION")));
}

Result<ComputePipeline*> PipelineCache::acquireComputePipeline(const ComputePipelineDesc& desc)
try {
    using Output = Result<ComputePipeline*>;
    if (const auto current = device_.availability(); !current.active())
        return Output::failure(failure(Status::failure(current.diagnosticId,
            {{DiagnosticContextField::DeviceGeneration, current.generation}})));

    if (desc.shaderPackage
        && !validateGeneratedShaderPackageInput(*desc.shaderPackage, false).success)
        return Output::failure(
            failure(Status::failure("RHI-PIPELINE-CACHE-COMPUTEPIPELINE-REJECTED")));
    const auto key = stableComputePipelineStateKey(desc);
    auto it = computeCache_.find(key);
    if (it != computeCache_.end()) {
        it->second.lastUsedFrameSerial = currentFrameSerial_;
        ++computeHitCount_;
        return Output::success(it->second.pipeline.get());
    }
    if (budget_.valid() && entryCount() >= budget_.capacity) {
        ++budgetRejectionCount_;
        return Output::failure(failure(Status::failure("RHI-PIPELINE-CACHE-BUDGET-EXHAUSTED")));
    }

    auto creation = device_.createComputePipeline(desc);
    if (!creation)
        return Output::failure(creation.status());
    auto pipeline = std::move(creation).takeValue();
    ComputeEntry entry;
    entry.pipeline = std::move(pipeline);
    entry.lastUsedFrameSerial = currentFrameSerial_;
    auto* ptr = entry.pipeline.get();
    computeCache_.emplace(key, std::move(entry));
    peakEntryCount_ = std::max<std::uint64_t>(peakEntryCount_, entryCount());
    ++computeMissCount_;
    return Output::success(ptr);
} catch (const std::bad_alloc&) {
    return Result<ComputePipeline*>::failure(
        failure(Status::failure("RHI-PIPELINE-CACHE-CPU-ALLOCATION")));
}

Result<PipelineLayout*> PipelineCache::acquirePipelineLayout(const PipelineLayoutDesc& desc)
try {
    using Output = Result<PipelineLayout*>;
    if (const auto current = device_.availability(); !current.active())
        return Output::failure(failure(Status::failure(current.diagnosticId,
            {{DiagnosticContextField::DeviceGeneration, current.generation}})));

    const auto key = stablePipelineLayoutKey(desc);
    auto it = layoutCache_.find(key);
    if (it != layoutCache_.end()) {
        it->second.lastUsedFrameSerial = currentFrameSerial_;
        ++layoutHitCount_;
        return Output::success(it->second.layout.get());
    }
    if (budget_.valid() && entryCount() >= budget_.capacity) {
        ++budgetRejectionCount_;
        return Output::failure(failure(Status::failure("RHI-PIPELINE-CACHE-BUDGET-EXHAUSTED")));
    }

    auto creation = device_.createPipelineLayout(desc);
    if (!creation)
        return Output::failure(creation.status());
    auto layout = std::move(creation).takeValue();
    LayoutEntry entry;
    entry.layout = std::move(layout);
    entry.lastUsedFrameSerial = currentFrameSerial_;
    auto* ptr = entry.layout.get();
    layoutCache_.emplace(key, std::move(entry));
    peakEntryCount_ = std::max<std::uint64_t>(peakEntryCount_, entryCount());
    ++layoutMissCount_;
    return Output::success(ptr);
} catch (const std::bad_alloc&) {
    return Result<PipelineLayout*>::failure(
        failure(Status::failure("RHI-PIPELINE-CACHE-CPU-ALLOCATION")));
}

void PipelineCache::onFrameComplete()
{
    ++currentFrameSerial_;
}

void PipelineCache::evictStale(std::uint64_t currentFrameSerial, std::uint32_t maxUnusedFrames)
{
    const auto threshold =
        (currentFrameSerial > maxUnusedFrames) ? currentFrameSerial - maxUnusedFrames : 0;
    sharedRenderCache_.erase(std::remove_if(sharedRenderCache_.begin(),
                                 sharedRenderCache_.end(),
                                 [&](const auto& entry) {
                                     return entry.lastUsedFrameSerial < threshold
                                         && entry.state.use_count() == 1;
                                 }),
        sharedRenderCache_.end());
    sharedLayoutCache_.erase(std::remove_if(sharedLayoutCache_.begin(),
                                 sharedLayoutCache_.end(),
                                 [&](const auto& entry) {
                                     return entry.lastUsedFrameSerial < threshold
                                         && entry.layout.use_count() == 1;
                                 }),
        sharedLayoutCache_.end());
    for (auto it = renderCache_.begin(); it != renderCache_.end();) {
        if (it->second.lastUsedFrameSerial < threshold) {
            it = renderCache_.erase(it);
        } else {
            ++it;
        }
    }
    for (auto it = computeCache_.begin(); it != computeCache_.end();) {
        if (it->second.lastUsedFrameSerial < threshold) {
            it = computeCache_.erase(it);
        } else {
            ++it;
        }
    }
    for (auto it = layoutCache_.begin(); it != layoutCache_.end();) {
        if (it->second.lastUsedFrameSerial < threshold) {
            it = layoutCache_.erase(it);
        } else {
            ++it;
        }
    }
}

std::uint32_t PipelineCache::entryCount() const noexcept
{
    return static_cast<std::uint32_t>(renderCache_.size() + computeCache_.size()
        + layoutCache_.size() + sharedRenderCache_.size() + sharedLayoutCache_.size());
}

void PipelineCache::clearForShutdown()
{
    sharedRenderCache_.clear();
    sharedLayoutCache_.clear();
    renderCache_.clear();
    computeCache_.clear();
    layoutCache_.clear();
}

void PipelineCache::resetTelemetry()
{
    renderHitCount_ = 0;
    renderMissCount_ = 0;
    computeHitCount_ = 0;
    computeMissCount_ = 0;
    layoutHitCount_ = 0;
    layoutMissCount_ = 0;
}

} // namespace arp::rhi
