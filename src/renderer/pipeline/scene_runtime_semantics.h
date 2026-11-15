#pragma once

#include "renderer/scene_runtime_frame_report.h"

#include <array>
#include <cstddef>

namespace arp::renderer {

// CPU structural planning metadata only; this is not a drawing implementation.
inline constexpr const char* kSceneRuntimeWorldUiPassName = "SceneRuntimeWorldUiPass";
inline constexpr std::size_t kSceneRuntimeRenderPipelineMaxQueues = 3u;

struct SceneRuntimeRenderPipelineQueueSemantic {
    RendererSceneRuntimeQueueKind kind = RendererSceneRuntimeQueueKind::Scene3D;
    std::size_t order = 0;
    std::size_t drawItemCount = 0;
};

struct SceneRuntimeRenderPipelineSemanticRecord {
    const char* passName = nullptr;
    std::size_t physicalPassCount = 0;
    std::size_t queueCount = 0;
    std::array<SceneRuntimeRenderPipelineQueueSemantic, kSceneRuntimeRenderPipelineMaxQueues>
        queues{};
};

} // namespace arp::renderer
