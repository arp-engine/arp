#pragma once

#include "core/memory/cpu_allocator.h"
#include "rhi/conformance/frame_resource_accounting.h"
#include "rhi/gpu_device.h"

#include <cstdint>
#include <string>
#include <vector>

namespace arp::test {

struct NullHiddenFrameSmokeConfig {
    std::pmr::string surfaceName = "NullHiddenFrameSmoke";
    rhi::Extent2D extent{320, 180};
    rhi::TextureFormat format = rhi::TextureFormat::Bgra8Unorm;
    std::uint32_t frameCount = 2;
    const rhi::ShaderPackageDesc* shaderPackage = nullptr;
};

struct NullHiddenFrameSmokeFrameReport {
    std::uint32_t frameSlot = 0;
    std::uint64_t frameSerial = 0;
    std::uint32_t submittedCommandCount = 0;
    bool presentSucceeded = false;
    std::pmr::string diagnostics;
    rhi::FrameResourceOperationResult releaseStats;
};

struct NullHiddenFrameSmokeReport {
    bool success = false;
    std::pmr::string diagnostics;
    rhi::Backend backend = rhi::Backend::Null;
    std::uint32_t swapchainImageCount = 0;
    std::uint32_t maxFramesInFlight = 0;
    std::uint32_t submittedFrameCount = 0;
    std::uint32_t totalSubmittedCommandCount = 0;
    bool descriptorCompletenessValidated = false;
    std::pmr::vector<NullHiddenFrameSmokeFrameReport> frames;
    rhi::FrameResourceRecyclerStats resourceStats;
    bool backendFallbacksHiddenFromUpperLayer = true;
    bool nativeHandleExposedToUpperLayer = false;
};

class NullHiddenFrameFixture final {
public:
    explicit NullHiddenFrameFixture(rhi::GpuDevice& device);

    NullHiddenFrameSmokeReport run(const NullHiddenFrameSmokeConfig& config);

    static NullHiddenFrameSmokeReport run(rhi::GpuDevice& device);

private:
    rhi::GpuDevice& device_;
};

} // namespace arp::test
