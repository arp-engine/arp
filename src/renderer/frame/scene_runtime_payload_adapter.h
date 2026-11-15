#pragma once

#include "core/api.h"
#include "renderer/frame/render_frame_payload_adapter.h"
#include "renderer/pipeline/scene_runtime_pipeline_payload.h"

namespace arp::renderer {

class ARP_API SceneRuntimePayloadAdapter final
    : public TypedRenderFramePayloadAdapter<SceneRuntimePipelinePayload> {
protected:
    RenderFramePayloadAdapterResult adaptStorage(
        const SceneRuntimePipelinePayload& payload) const override;
};

} // namespace arp::renderer
