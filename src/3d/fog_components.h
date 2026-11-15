#pragma once

#include "3d/fog_types.h"
#include "core/api.h"
#include "scene/component.h"
#include "scene/render_extract.h"

namespace arp::scene3d {

bool validFogTransform(const scene::Transform& transform) noexcept;

ACLASS(Ownership = Engine, Lifecycle = Explicit)

class ARP_API VolumetricFogComponent final : public scene::Component {
public:
    const char* scriptTypeName() const override { return "VolumetricFogComponent"; }

    VolumetricFogComponent() = default;

    explicit VolumetricFogComponent(VolumetricFogDesc desc) : desc_(desc) {}

    const VolumetricFogDesc& desc() const { return desc_; }
    AFUNC()

    VolumetricFogDesc fog() const { return desc_; }
    AFUNC()
    bool set_fog(const VolumetricFogDesc& desc);
    AFUNC()

    void set_enabled(bool value) { setEnabled(value); }

    reflection::object editorAuthoringProperties() const override
    {
        return reflection::object(desc_);
    }

    bool applyEditorAuthoringProperties(const reflection::object& value) override;
    void extract(
        const scene::RenderExtractContext& ctx, scene::RenderExtractSink& sink) const override;

private:
    VolumetricFogDesc desc_;
};

ACLASS(Ownership = Engine, Lifecycle = Explicit)

class ARP_API LocalFogVolumeComponent final : public scene::Component {
public:
    const char* scriptTypeName() const override { return "LocalFogVolumeComponent"; }

    LocalFogVolumeComponent() = default;

    explicit LocalFogVolumeComponent(LocalFogVolumeDesc desc) : desc_(desc) {}

    const LocalFogVolumeDesc& desc() const { return desc_; }
    AFUNC()

    LocalFogVolumeDesc fog() const { return desc_; }
    AFUNC()
    bool set_fog(const LocalFogVolumeDesc& desc);
    AFUNC()

    void set_enabled(bool value) { setEnabled(value); }

    reflection::object editorAuthoringProperties() const override
    {
        return reflection::object(desc_);
    }

    bool applyEditorAuthoringProperties(const reflection::object& value) override;
    void extract(
        const scene::RenderExtractContext& ctx, scene::RenderExtractSink& sink) const override;

private:
    LocalFogVolumeDesc desc_;
};

} // namespace arp::scene3d
