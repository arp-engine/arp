#pragma once

#include "renderer/animation/gpu_animation_clip.h"
#include "renderer/animation/gpu_animation_pipelines.h"
#include "renderer/animation/gpu_animation_surface.h"
#include "renderer/render_graph/original_frame_graph_execution.h"

#include <optional>

namespace arp::renderer {

// Cold composition into the caller's ONE canonical original source inventory.
// The producer must upload the exact admitted clip, batch and jobs, then seal
// them. This does not issue upload authority or accept replacement reflection.
// History may be a previous GPU-written locals buffer: it is never read back.
struct GpuAnimationGraphContext {
    render_graph::OriginalFrameGraphExecution& execution;
    rhi::GpuDevice& device;
    const GpuAnimationPipelines& pipelines;
    const GpuAnimationClip& clip;
    core::SharedPtr<const rhi::OriginalCommandResourceSources> sources;
    core::ArrayView<GpuAnimationJob> jobs;
    GpuAnimationBatch batch;
    GpuAnimationPoseBudget budget;
    std::uint32_t contractVersion = 0;
    bool prototypeOptIn = false;
    std::size_t historyJoints = 0;
    // Batch, joints, tracks, keys, jobs, history, locals, palettes.
    std::array<std::size_t, 8> buffers{};
    std::array<std::size_t, 2> pipelineSources{}, descriptorSources{};

    struct Surface {
        core::ArrayView<GpuAnimationSurfaceRecord> records;
        core::ArrayView<std::uint32_t> mappedJoints;
        core::ArrayView<core::Mat4> uvMatrices;
        GpuAnimationSurfaceBatch batch;
        GpuAnimationSurfaceBudget budget;
        // Batch, records, GPU palettes (same owner as buffers[7]), mapping,
        // UV matrices, output rows. Output also has UniformBuffer usage.
        std::array<std::size_t, 6> buffers{};
        std::size_t pipelineSource = SIZE_MAX, descriptorSource = SIZE_MAX;
    };

    std::optional<Surface> surface;
    render_graph::PassSubmissionObserver* observer = nullptr;
    render_graph::PassSubmissionToken token;
};

struct GpuAnimationGraphOutputs {
    render_graph::BufferHandle locals, palettes;
    std::optional<render_graph::BufferHandle> surfacePalettes;
};

// Domain-owned dependency declaration only. OriginalFrameGraphExecution owns
// recording/submission, the RHI owns native buffers/descriptors and completion.
// No new executor, native entry point or independent completion journal.
class ARP_API GpuAnimationGraph final {
public:
    static rhi::Status validate(const GpuAnimationGraphContext&);
    static rhi::Status contribute(const GpuAnimationGraphContext&, GpuAnimationGraphOutputs&);
};

} // namespace arp::renderer
