#pragma once

#include "core/memory/cpu_allocator.h"
#include "renderer/render_graph/frame_graph_resource_pool.h"
#include "renderer/render_graph/render_graph.h"
#include "rhi/gpu_device.h"
#include "rhi/gpu_swapchain.h"

#include <cstdint>

namespace arp::render_graph {

struct RenderGraphResourceManagementSmokeConfig {
    std::uint32_t logicalFrameSlots = 2;
    rhi::Extent3D extent{64, 64, 1};
    rhi::TextureFormat format = rhi::TextureFormat::Rgba8Unorm;
    std::uint32_t browserCompletionTimeoutMilliseconds = 5000;
};

struct RenderGraphResourceManagementSmokeReport {
    bool success = false;
    std::pmr::string diagnostics;
    rhi::Backend backend = rhi::Backend::Null;
    std::uint32_t requestedFrameCount = 0;
    std::uint32_t completedFrameCount = 0;
    std::uint64_t aliasHandoffCount = 0;
    std::uint64_t prematureReuseCount = 0;
    std::uint64_t barrierFailureCount = 0;
    std::uint64_t fallbackCount = 0;
    bool transientAliasingAdvertised = false;
    bool externalFinalStateCorrect = false;
    bool budgetWithinBounds = false;
    bool graphRebuildExercised = false;
    FrameGraphResourcePoolReport pool;
};

/// Cross-frame executable smoke for the RenderGraph resource-management
/// contract. Test-only owner of the acquired L2 frame and accepted completion;
/// observes compiled handoffs, stable diagnostics and pool telemetry.
class RenderGraphResourceManagementSmokeRunner final : private PassSubmissionObserver {
public:
    explicit RenderGraphResourceManagementSmokeRunner(
        rhi::GpuDevice& device, rhi::Swapchain* swapchain = nullptr);

    RenderGraphResourceManagementSmokeReport run(
        const RenderGraphResourceManagementSmokeConfig& config);

private:
    void onSubmitted(PassSubmissionToken,
        const core::SharedPtr<const rhi::GpuCompletion>& completion) noexcept override
    {
        completion_ = completion;
    }

    rhi::GpuDevice& device_;
    rhi::Swapchain* swapchain_ = nullptr;
    core::UniquePtr<rhi::Swapchain> ownedSwapchain_;
    rhi::AcquiredFrame outstandingFrame_;
    core::SharedPtr<const rhi::GpuCompletion> completion_;
};

} // namespace arp::render_graph
