#pragma once

#include "core/api.h"
#include "core/memory/cpu_allocator.h"
#include "renderer/pipeline/custom_render_frame_workload.h"
#include "renderer/scene_runtime_frame_report.h"

#include <cstdint>
#include <optional>

namespace arp::renderer {

inline constexpr const char* kSceneRuntimePipelinePayloadContract =
    "renderer/SceneRuntimePipelinePayload";
inline constexpr std::uint32_t kSceneRuntimePipelinePayloadVersion = 2u;

struct SceneRuntimePipelinePayload {
    // CPU planning input only. Actual drawing requires owned draw inputs and
    // admitted executable feature/submit contracts. V1 borrows are rejected.
    std::optional<RendererSceneRuntimeFrame> rendererFrame;
    bool requiresMultiplePhysicalPasses = false;
    bool hasExplicitAttachmentContract = false;
    bool hasExplicitPostprocessContract = false;
    bool hasExplicitOffscreenContract = false;
};

template <> struct RenderPayloadTraits<SceneRuntimePipelinePayload> {
    static constexpr bool registered = true;
    static constexpr auto kind = CustomWorkloadPayloadKind::SceneDrawPlan;
    static constexpr auto name = kSceneRuntimePipelinePayloadContract;
    static constexpr auto version = kSceneRuntimePipelinePayloadVersion;
    static ARP_API const char* validate(const SceneRuntimePipelinePayload& value) noexcept;
};

struct SceneRuntimePipelinePayloadValidationResult {
    bool success = false;
    arp::core::pmr::String diagnostics;
};

ARP_API SceneRuntimePipelinePayloadValidationResult validateSceneRuntimePipelinePayload(
    const OwnedRenderPayload& payload);

ARP_API SceneRuntimePipelinePayloadValidationResult validateSceneRuntimePipelinePayload(
    const SceneRuntimePipelinePayload& payload);

ARP_API const SceneRuntimePipelinePayload* sceneRuntimePipelinePayloadFrom(
    const CustomWorkloadSection& section);

} // namespace arp::renderer
