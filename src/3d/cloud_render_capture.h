#pragma once

#include "3d/scene_3d_render_queue.h"
#include "renderer/volumetric_cloud/cloud_scene_binding.h"

namespace arp::scene3d {

// Scene-owner extraction only. No component, queue or source pointer escapes.
class CloudRenderCapture final {
public:
    static renderer::cloud::CloudResult captureRequest(const Scene3DRenderQueue& queue,
        std::size_t maxReferenceBytes,
        renderer::cloud::CloudResourceRequest& output)
    try {
        renderer::cloud::CloudResourceRequest next;
        if (queue.hasCloud()) {
            const auto& cloud = queue.cloud();
            if (cloud.densityResource.empty() || cloud.densityResource.size() > maxReferenceBytes)
                return renderer::cloud::CloudResult::failure("CLOUD-SCENE-REFERENCE-BUDGET");
            if (const auto* id = CloudLayerValidator::diagnostic(cloud.layer))
                return renderer::cloud::CloudResult::failure(id);
            next.enabled = true;
            next.layer = cloud.layer;
            next.densityResource = cloud.densityResource;
        }
        output = std::move(next);
        return {};
    } catch (const std::bad_alloc&) {
        return renderer::cloud::CloudResult::failure("CLOUD-SCENE-BINDING-BUDGET");
    }
};
} // namespace arp::scene3d
