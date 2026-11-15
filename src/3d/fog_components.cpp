#include "3d/fog_components.h"

#include <cmath>

namespace arp::scene3d {
namespace {
void extractFog(const scene::Component& component,
    const scene::RenderExtractContext& ctx,
    scene::RenderExtractSink& sink,
    const char* typeId,
    const void* data)
{
    scene::RenderExtractPayload payload;
    payload.kind = scene::RenderExtractKind::Custom;
    payload.typeId = ctx.activeInHierarchy && component.enabled() ? typeId : "scene3d.disabled";
    payload.data = data;
    sink.accept(ctx, payload);
}
} // namespace

bool validFogTransform(const scene::Transform& t) noexcept
{
    const float values[] = {t.translation.x,
        t.translation.y,
        t.translation.z,
        t.scale.x,
        t.scale.y,
        t.scale.z,
        t.rotation.x,
        t.rotation.y,
        t.rotation.z,
        t.rotation.w};
    for (const float value : values)
        if (!std::isfinite(value))
            return false;
    return t.scale.x != 0 && t.scale.y != 0 && t.scale.z != 0
        && std::isfinite(core::dot(t.rotation, t.rotation))
        && core::dot(t.rotation, t.rotation) > 0;
}

bool VolumetricFogComponent::set_fog(const VolumetricFogDesc& d)
{
    if (!validFog(d))
        return false;
    desc_ = d;
    return true;
}

bool LocalFogVolumeComponent::set_fog(const LocalFogVolumeDesc& d)
{
    if (!validFog(d))
        return false;
    desc_ = d;
    return true;
}

bool VolumetricFogComponent::applyEditorAuthoringProperties(const reflection::object& v)
{
    return v.is<VolumetricFogDesc>() && set_fog(v.cast<const VolumetricFogDesc&>());
}

bool LocalFogVolumeComponent::applyEditorAuthoringProperties(const reflection::object& v)
{
    return v.is<LocalFogVolumeDesc>() && set_fog(v.cast<const LocalFogVolumeDesc&>());
}

void VolumetricFogComponent::extract(
    const scene::RenderExtractContext& ctx, scene::RenderExtractSink& sink) const
{
    extractFog(*this, ctx, sink, "scene3d.volumetric_fog", &desc_);
}

void LocalFogVolumeComponent::extract(
    const scene::RenderExtractContext& ctx, scene::RenderExtractSink& sink) const
{
    extractFog(*this, ctx, sink, "scene3d.local_fog", &desc_);
}

} // namespace arp::scene3d
