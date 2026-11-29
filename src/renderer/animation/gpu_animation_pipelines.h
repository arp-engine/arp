#pragma once

#include "rhi/frontend/model/pipeline_creation_requirements.h"
#include "rhi/frontend/pipeline/pipeline_single_entry_input.h"

namespace arp::renderer {

// Cold admission of the original sample/palette kernels. Inputs are already
// loaded immutable publications; this owner does no file IO or frame recording.
struct GpuAnimationPipelineCreateContext {
    rhi::GpuDevice& device;
    std::array<core::SharedPtr<const rhi::OriginalSingleEntryPipelineInput>, 2> inputs;
    rhi::OriginalSynchronousComputeCreationBudget creation;
    rhi::OriginalAcceptedPipelineFactoryBudget wrapper;

    struct Quotas {
        core::SharedPtr<core::CpuMemoryQuota> owner, native, wrapper;
    };

    std::array<Quotas, 2> quotas;
    std::uint64_t maxCpuPreparationBytes = 0;
    core::SharedPtr<core::CpuMemoryQuota> preparationQuota;
    // Optional fixed-UBO exporter. All requested kernels publish atomically.
    core::SharedPtr<const rhi::OriginalSingleEntryPipelineInput> surfaceInput;
    Quotas surfaceQuotas;
};

// Keeps the requested accepted kernels together: a failed creation publishes
// none. Native execution, descriptors and completion remain RHI-owned.
class ARP_API GpuAnimationPipelines final {
public:
    GpuAnimationPipelines() = default;
    GpuAnimationPipelines(const GpuAnimationPipelines&) = delete;
    GpuAnimationPipelines& operator=(const GpuAnimationPipelines&) = delete;

    static const char* validateInputs(
        const std::array<core::SharedPtr<const rhi::OriginalSingleEntryPipelineInput>,
            2>&) noexcept;
    static const char* validateSurfaceInput(
        const core::SharedPtr<const rhi::OriginalSingleEntryPipelineInput>&) noexcept;
    rhi::Status create(const GpuAnimationPipelineCreateContext&);

    void release() noexcept { pipelines_ = {}; }

    bool created() const noexcept { return bool(pipelines_[0]); }

    const auto& sample() const noexcept { return pipelines_[0]; }

    const auto& palette() const noexcept { return pipelines_[1]; }

    const auto& surface() const noexcept { return pipelines_[2]; }

private:
    std::array<core::SharedPtr<rhi::ComputePipeline>, 3> pipelines_;
};

} // namespace arp::renderer
