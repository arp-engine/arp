#pragma once

#include "rhi/frontend/model/completion_observation.h"
#include "rhi/frontend/model/index_range_copy.h"
#include "rhi/gpu_common.h"

namespace arp::rhi::semantics {

class IndexRangeCopyContract final {
public:
    struct Lowering {
        bool available = false;
        GpuCompletionKind completion = GpuCompletionKind::Native;
        const char* diagnostic = "RHI-INDEX-COPY-BACKEND";
    };

    static constexpr Lowering lowering(Backend backend) noexcept
    {
        switch (backend) {
        case Backend::Null:
            return {true, GpuCompletionKind::Validator, nullptr};
        case Backend::Vulkan:
        case Backend::Metal:
            return {true, GpuCompletionKind::Native, nullptr};
        case Backend::WebGPU:
            return {false,
                GpuCompletionKind::Native,
                "RHI-WEBGPU-RESOURCE-OWNER-RESERVATION-UNSUPPORTED"};
        case Backend::WebGL:
            return {false, GpuCompletionKind::Native, "RHI-WEBGL1-INDEX-COPY-UNAVAILABLE"};
        }
        return {};
    }

    static const char* inspect(bool rangesPresent,
        std::uint64_t rangeCount,
        std::uint64_t maxAnalysisIndices,
        const IndexRangeCopyBudget& budget,
        std::uint64_t contentQuota,
        std::uint64_t preparationQuota) noexcept
    {
        if (budget.contractVersion != 1u)
            return "RHI-INDEX-COPY-VERSION";
        if (!budget.maxSources || budget.maxSources == UINT32_MAX || !budget.maxRanges
            || !budget.maxCopyCommands || budget.maxCopyCommands > UINT32_MAX - 3u
            || !budget.maxDestinationBytes || !budget.maxCopyBytes || !budget.maxContentCpuBytes
            || !budget.maxPreparationCpuBytes || !budget.maxRecordingCpuBytes)
            return "RHI-INDEX-COPY-BUDGET";
        if (contentQuota != budget.maxContentCpuBytes
            || preparationQuota != budget.maxPreparationCpuBytes)
            return "RHI-INDEX-COPY-QUOTA";
        if (!rangesPresent || !rangeCount)
            return "RHI-INDEX-COPY-RANGES";
        if (rangeCount > budget.maxRanges)
            return "RHI-INDEX-COPY-RANGE-CAPACITY";
        if (budget.maxCopyBytes % 4u)
            return "RHI-INDEX-COPY-ALIGNMENT";
        return maxAnalysisIndices ? nullptr : "RHI-INDEX-INPUT-ANALYSIS-CAPACITY";
    }
};

} // namespace arp::rhi::semantics
