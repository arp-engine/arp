#pragma once

#include "rhi/gpu_capabilities.h"

namespace arp::renderer {

// Necessary substrate for the renderer's existing software BVH workload.
// It grants neither a shader ABI nor execution authority: normal reflected
// pipeline/resource validation still must accept the selected DDGI workload.
class SoftwareBvhCapability final {
public:
    static bool supportsSubstrate(const rhi::DeviceCapabilities& caps) noexcept
    {
        return rhi::isFeatureSupported(caps, rhi::EngineFeature::ComputeDispatch)
            && rhi::isFeatureSupported(caps, rhi::EngineFeature::StorageBufferBinding)
            && rhi::isFeatureSupported(caps, rhi::EngineFeature::StructuredStorageBufferPair);
    }
};

} // namespace arp::renderer
