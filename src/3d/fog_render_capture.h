#pragma once

#include "3d/scene_3d_render_queue.h"
#include "renderer/scene/render_fog_resource.h"

namespace arp::scene3d {

// Cold scene-owner adapter. No queue, component or logical identity escapes.
class FogRenderCapture final {
public:
    static const char* capture(const Scene3DRenderQueue& queue,
        const renderer::FogResourceCaptureDesc& desc,
        core::SharedPtr<const renderer::RenderFogResource>& output)
    try {
        if (!desc.quota || desc.quota->limitBytes() != desc.maxCpuBytes)
            return "FOG-RESOURCE-CAPTURE-BUDGET";
        if (queue.fogVolumes().size() > desc.maxLocalVolumes)
            return "FOG-VOLUME-BUDGET";
        core::CpuMemoryQuotaScope scope(desc.quota);
        core::pmr::Vector<renderer::RenderFogVolumeInput> volumes;
        volumes.reserve(queue.fogVolumes().size());
        for (const auto& volume : queue.fogVolumes()) {
            const auto& t = volume.worldTransform;
            core::Quat rotation;
            if (!validFogTransform(t) || !core::tryNormalize(t.rotation, rotation))
                return "FOG-SINGULAR-TRANSFORM";
            volumes.push_back({core::multiply(core::multiply(core::Mat4::translation(t.translation),
                                                  core::Mat4::rotation(rotation)),
                                   core::Mat4::scale(t.scale)),
                volume.desc});
        }
        return renderer::RenderFogResourceCapture::capture(
            queue.hasFog() ? std::optional<VolumetricFogDesc>(queue.fog()) : std::nullopt,
            volumes,
            desc,
            output);
    } catch (const std::bad_alloc&) {
        return "FOG-RESOURCE-CAPTURE-CPU-BUDGET";
    }
};
} // namespace arp::scene3d
