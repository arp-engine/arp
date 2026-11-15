#include "renderer/frame/scene_runtime_payload_adapter.h"

#include "renderer/pipeline/scene_runtime_pipeline_payload.h"

#include <utility>

namespace arp::renderer {

namespace {

RenderFrameQueueKind mapQueueKind(RendererSceneRuntimeQueueKind kind)
{
    switch (kind) {
    case RendererSceneRuntimeQueueKind::Scene3D:
        return RenderFrameQueueKind::Scene3D;
    case RendererSceneRuntimeQueueKind::Scene2D:
        return RenderFrameQueueKind::Scene2D;
    case RendererSceneRuntimeQueueKind::UI:
        return RenderFrameQueueKind::UI;
    }
    return RenderFrameQueueKind::Scene3D;
}

RenderFrameQueueRequirement makeQueueRequirement(const RendererSceneRuntimeQueueRecord& record)
{
    RenderFrameQueueRequirement requirement;
    requirement.kind = mapQueueKind(record.kind);
    requirement.order = record.order;
    requirement.drawItemCount = record.drawItemCount;
    requirement.materialResourceCount = record.materialResourceCount;
    requirement.textureResourceCount = record.textureResourceCount;
    requirement.compatibleWithOnePass = record.compatibleWithOnePass;
    return requirement;
}

} // namespace

RenderFramePayloadAdapterResult SceneRuntimePayloadAdapter::adaptStorage(
    const SceneRuntimePipelinePayload& payload) const
{
    const auto& rendererFrame = *payload.rendererFrame;

    RenderFrameIntent intent;
    intent.contractName = kSceneRuntimePipelinePayloadContract;
    intent.contractVersion = kSceneRuntimePipelinePayloadVersion;
    intent.requiresMultiplePhysicalPasses = payload.requiresMultiplePhysicalPasses;
    intent.hasExplicitAttachmentContract = payload.hasExplicitAttachmentContract;
    intent.hasExplicitPostprocessContract = payload.hasExplicitPostprocessContract;
    intent.hasExplicitOffscreenContract = payload.hasExplicitOffscreenContract;

    RenderFrameSceneRequirement sceneRequirement;
    sceneRequirement.id = "SceneRuntime";
    sceneRequirement.resolvedCameraCount = rendererFrame.resolvedCameraCount();
    sceneRequirement.drawItemCount = rendererFrame.drawItemCount();
    sceneRequirement.materialResourceCount = rendererFrame.materialResourceCount();
    sceneRequirement.textureResourceCount = rendererFrame.textureResourceCount();
    sceneRequirement.rendererFrame = rendererFrame;
    sceneRequirement.compatibleOnePassIntent = rendererFrame.compatibleOnePassIntent();
    intent.sceneRequirements.push_back(std::move(sceneRequirement));

    intent.queueRequirements.reserve(rendererFrame.queueRecords().size());
    for (const auto& record : rendererFrame.queueRecords()) {
        intent.queueRequirements.push_back(makeQueueRequirement(record));
    }

    RenderFramePayloadAdapterResult result;
    result.success = true;
    result.intent = std::move(intent);
    return result;
}

} // namespace arp::renderer
