#include "renderer/pipeline/scene_runtime_pipeline_payload.h"

#include <cstring>

namespace arp::renderer {

namespace {

SceneRuntimePipelinePayloadValidationResult fail(const char* diagnostic)
{
    return {false, diagnostic};
}

} // namespace

SceneRuntimePipelinePayloadValidationResult validateSceneRuntimePipelinePayload(
    const OwnedRenderPayload& payload)
{
    if (!payload.valid()) {
        return fail("SceneRuntimePipelinePayload requires a payload object.");
    }
    if (payload.kind() != CustomWorkloadPayloadKind::SceneDrawPlan) {
        return fail("SceneRuntimePipelinePayload requires a scene payload kind.");
    }
    if (std::strcmp(payload.contractName(), kSceneRuntimePipelinePayloadContract) != 0) {
        return fail("SceneRuntimePipelinePayload contract name mismatch.");
    }
    if (payload.contractVersion() != kSceneRuntimePipelinePayloadVersion) {
        return fail("SceneRuntimePipelinePayload contract version mismatch.");
    }

    const auto* scenePayload = payload.as<SceneRuntimePipelinePayload>();
    if (scenePayload == nullptr) {
        return fail("SceneRuntimePipelinePayload contract payload type mismatch.");
    }

    // Capture validated this immutable value before publication. Live device,
    // resource and profile checks belong to execution, not this CPU identity view.
    return {true, {}};
}

const char* RenderPayloadTraits<SceneRuntimePipelinePayload>::validate(
    const SceneRuntimePipelinePayload& payload) noexcept
{
    if (!payload.rendererFrame) {
        return "SceneRuntimePipelinePayload requires a RendererSceneRuntimeFrame.";
    }
    if (payload.rendererFrame->statusLabel() != RendererSceneRuntimeStatusLabel::ContractComplete) {
        return "SceneRuntimePipelinePayload requires a Contract Complete RendererSceneRuntimeFrame status.";
    }

    if (payload.rendererFrame->exposesBackendHandles()
        || payload.rendererFrame->backendHandleExposureCount() != 0u)
        return "SceneRuntimePipelinePayload rejects backend handle exposure.";
    if (payload.rendererFrame->copiesStaticGeometryPayloadInHotPath()
        || payload.rendererFrame->staticGeometryPayloadCopyCount() != 0u)
        return "SceneRuntimePipelinePayload rejects static geometry payload copies.";

    return nullptr;
}

SceneRuntimePipelinePayloadValidationResult validateSceneRuntimePipelinePayload(
    const SceneRuntimePipelinePayload& payload)
{
    if (const auto* diagnostic =
            RenderPayloadTraits<SceneRuntimePipelinePayload>::validate(payload))
        return fail(diagnostic);
    return {true, {}};
}

const SceneRuntimePipelinePayload* sceneRuntimePipelinePayloadFrom(
    const CustomWorkloadSection& section)
{
    if (!section.enabled()) {
        return nullptr;
    }
    return section.payload().as<SceneRuntimePipelinePayload>();
}

} // namespace arp::renderer
