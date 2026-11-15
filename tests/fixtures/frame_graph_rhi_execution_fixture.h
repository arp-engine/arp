#pragma once

#include "renderer/render_graph/rhi_frame_plan.h"
#include "rhi/semantics/gpu_timing_lowering.h"

namespace arp::render_graph {
class FrameGraphUniformRingBuffer;

// Test-owned driver for recording/admission scenarios. Production graphs use
// FrameGraph::execute and its normal command/submission owners.
struct FrameGraphRhiCommandExecutorDesc {
    std::uint32_t logicalFrameSlots = 2;
    std::uint32_t maxFeatureRequirements = 0;
    std::uint32_t maxBarriers = 0;
    std::uint32_t maxPasses = 0;
    const rhi::semantics::GpuTimingLoweringPlan* gpuTimingPlan = nullptr;
    const FrameGraphRhiShaderPackageCatalog* shaderPackages = nullptr;
};

struct FrameGraphRhiRecordedPassReport {
    std::pmr::string name;
    PassKind kind = PassKind::Graphics;
    QueueRole queue = QueueRole::Graphics;
    std::uint32_t drawCommandCount = 0;
    std::uint32_t dispatchCommandCount = 0;
    std::uint32_t transferCommandCount = 0;
    std::uint32_t pushConstantCommandCount = 0;
    bool recordedThroughCommandEncoder = false;
};

struct FrameGraphRhiCommandExecutionReport {
    bool success = false;
    std::pmr::string diagnostics;
    bool recordedThroughRhiCommandEncoder = false;
    bool passRecordsConsumed = false;
    bool backendOwnedPassResources = false;
    bool backendConsumableBarrierPlan = false;
    bool backendFallbacksHiddenFromUpperLayer = true;
    bool nativeHandleExposedToUpperLayer = false;
    std::uint32_t frameSlot = 0;
    std::uint32_t executedPassCount = 0;
    std::uint32_t renderPassCount = 0;
    std::uint32_t computePassCount = 0;
    std::uint32_t transferPassCount = 0;
    std::uint32_t drawCommandCount = 0;
    std::uint32_t dispatchCommandCount = 0;
    std::uint32_t transferCommandCount = 0;
    std::uint32_t pushConstantCommandCount = 0;
    std::uint32_t barrierCount = 0;
    std::uint32_t barrierEmissionCount = 0;
    std::uint32_t loadStorePlanCount = 0;
    std::uint32_t externalProtectedResourceCount = 0;
    std::uint32_t pipelineCacheHitCount = 0;
    std::uint32_t pipelineCacheMissCount = 0;
    std::uint32_t pipelineCacheEntryCount = 0;
    std::uint32_t uniformRingBufferAllocationCount = 0;
    std::uint32_t uniformRingBufferCreationCount = 0;
    std::uint32_t gpuTimingScopeCount = 0;
    std::uint32_t gpuTimingWriteCount = 0;
    bool asyncComputeSplitExecuted = false;
    bool multiQueueExecuted = false;
    /// Timeline semaphore submit observability for the async-compute
    /// multi-queue path. Records the wait/signal values actually handed to
    /// GpuQueue::submit so contract tests can assert the compute-signal →
    /// graphics-wait ordering without a native (deadlock-capable) backend.
    /// computeSignalValue: value the compute submission signalled (0 = none).
    /// graphicsWaitValue: value the graphics submission waited on (0 = none).
    bool asyncComputeTimelineUsed = false;
    std::uint64_t asyncComputeSignalValue = 0;
    std::uint64_t asyncComputeWaitValue = 0;
    std::uint32_t asyncComputeDegradationCount = 0;
    std::uint32_t asyncComputePassCount = 0;
    /// Phase 7 [P1-B]: submit segment observability. The multi-queue path
    /// splits execution into contiguous same-queue segments. submitSegmentCount
    /// is the number of segments; submitSegmentQueueRoles is one char per
    /// segment ('G' = graphics, 'C' = compute) so contract tests can assert
    /// the exact queue interleaving (e.g. "GCG" for g→c→g).
    std::uint32_t submitSegmentCount = 0;
    std::pmr::string submitSegmentQueueRoles;
    std::uint32_t commandBufferCount = 0;
    bool mobileTileHintsLowered = false;
    bool memorylessAttachmentIntentLowered = false;
    std::uint32_t submittedCommandCount = 0;
    std::pmr::vector<rhi::EngineFeatureExecutionStatus> executionStatuses;
    std::pmr::vector<rhi::QueryExecutionStatus> queryExecutionStatuses;
    rhi::ExecutionStatusTelemetrySummary statusTelemetry;
    FrameGraphRhiDiagnosticsReport diagnosticsReport;
    std::pmr::vector<FrameGraphRhiRecordedPassReport> recordedPasses;
};

class FrameGraphRhiCommandExecutor final {
public:
    explicit FrameGraphRhiCommandExecutor(const FrameGraphRhiCommandExecutorDesc& desc);

    FrameGraphRhiCommandExecutionReport execute(
        const CompiledFrameGraph& compiled, std::uint32_t frameSlot, rhi::GpuDevice& device) const;

    /// Legacy ring overload: fails before recording/submission until a genuine
    /// completion/ordered-reuse issuer and command custody can be supplied.
    FrameGraphRhiCommandExecutionReport execute(const CompiledFrameGraph& compiled,
        std::uint32_t frameSlot,
        rhi::GpuDevice& device,
        FrameGraphUniformRingBuffer& uniformRingBuffer) const;

private:
    FrameGraphRhiCommandExecutorDesc desc_;
};

} // namespace arp::render_graph
