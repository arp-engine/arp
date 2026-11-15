#pragma once

#include "rhi/gpu_common.h"
#include "rhi/gpu_resource_types.h"

namespace arp::rhi::semantics {

// Inclusive, device-published group ceilings. This checks dispatch arguments,
// not immutable shader local size, pipeline authority or an execution profile.
inline constexpr const char* computeDispatchGroupCountDiagnostic(
    Extent3D groups, Extent3D limits) noexcept
{
    if (!groups.width || !groups.height || !groups.depth)
        return "RHI-COMPUTE-DISPATCH-GROUPS";
    if (!limits.width || !limits.height || !limits.depth)
        return "RHI-COMPUTE-DISPATCH-LIMIT-UNAVAILABLE";
    return groups.width <= limits.width && groups.height <= limits.height
            && groups.depth <= limits.depth
        ? nullptr
        : "RHI-COMPUTE-DISPATCH-LIMIT";
}

// A raw public args-buffer range supplies no immutable argument content or
// approved versioned GPU-producer proof. It cannot establish queried dispatch
// ceilings. Independently admitted typed executors retain their own contract.
inline constexpr const char* kIndirectDispatchContentUnproven =
    "RHI-INDIRECT-DISPATCH-CONTENT-UNPROVEN";

// Finite device-issued coverage is an independent Recording3 subdomain.
// Eligibility to inspect the proof grants no recording or submit payload.
class ComputeDispatchRecordingContract final {
public:
    struct Decision {
        bool validatorOnly = false, inspectionAvailable = false, executionAvailable = false;
        const char* diagnostic = "RHI-DISPATCH-RECORDING-BACKEND";
    };

    static constexpr const char* validateIntent(std::uint32_t version, bool optIn) noexcept
    {
        if (!version && !optIn)
            return nullptr;
        if (version != 1u)
            return "RHI-DISPATCH-RECORDING-VERSION";
        return optIn ? nullptr : "RHI-DISPATCH-RECORDING-OPT-IN";
    }

    static constexpr Decision lowering(Backend backend) noexcept
    {
        switch (backend) {
        case Backend::Null:
            return {true, false, false, "RHI-DISPATCH-RECORDING-VALIDATOR-ONLY"};
        case Backend::Vulkan:
        case Backend::WebGPU:
            return {false, false, false, "RHI-DISPATCH-RECORDING-QUERIED-LIMITS"};
        case Backend::Metal:
            return {false, true, false, nullptr};
        case Backend::WebGL:
            return {false, false, false, "RHI-DISPATCH-RECORDING-UNSUPPORTED"};
        }
        return {};
    }
};

} // namespace arp::rhi::semantics
