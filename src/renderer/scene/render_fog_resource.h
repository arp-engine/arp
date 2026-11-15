#pragma once

#include "3d/fog_types.h"
#include "core/math/matrix_validation.h"
#include "renderer/scene/render_resource_registry.h"

#include <array>
#include <optional>

namespace arp::renderer {

struct alignas(16) FogGpuVolume {
    core::Mat4 worldToLocal;
    core::Vec4 scatteringDensity;
    core::Vec4 shapeEdgeScaleStrength;
    core::Vec4 velocity; // xyz flow, w FogDensityNoiseContrast/1 exponent
    std::array<std::uint32_t, 4> seed{};
};

static_assert(sizeof(FogGpuVolume) == 128u);
static_assert(
    offsetof(FogGpuVolume, scatteringDensity) == 64u && offsetof(FogGpuVolume, seed) == 112u);

// Final affine transform, solved by the publishing owner. No source object identity.
struct RenderFogVolumeInput {
    core::Mat4 localToWorld = core::Mat4::identity();
    scene3d::LocalFogVolumeDesc medium;
};

// Immutable CPU version: authored aliases are severed once, not copied each display.
class RenderFogResource final : public RenderResourceData {
public:
    RenderFogResource(const std::optional<scene3d::VolumetricFogDesc>& global,
        core::ArrayView<RenderFogVolumeInput> volumes)
        : diagnostic_(validate(global, volumes))
    {
        if (diagnostic_)
            return;
        global_ = global;
        volumes_.reserve(volumes.size());
        for (const auto& volume : volumes) {
            const auto& d = volume.medium;
            volumes_.push_back({core::inverse(volume.localToWorld),
                {d.scatteringColor.x, d.scatteringColor.y, d.scatteringColor.z, d.density},
                {float(d.shape == scene3d::FogVolumeShape::Sphere),
                    d.edgeSoftness,
                    d.noiseScale,
                    d.noiseStrength},
                {d.noiseVelocity.x, d.noiseVelocity.y, d.noiseVelocity.z, d.noiseContrast},
                {d.noiseSeed, 0, 0, 0}});
        }
    }

    RenderFogResource(const RenderFogResource&) = delete;
    RenderFogResource& operator=(const RenderFogResource&) = delete;

    RenderResourceKind kind() const noexcept override { return RenderResourceKind::Fog; }

    std::size_t ownedBytes() const noexcept override
    {
        return sizeof(*this) + volumes_.capacity() * sizeof(FogGpuVolume);
    }

    const char* diagnostic() const noexcept { return diagnostic_; }

    const std::optional<scene3d::VolumetricFogDesc>& global() const noexcept { return global_; }

    core::ArrayView<FogGpuVolume> volumes() const noexcept { return volumes_; }

    static const char* validate(const std::optional<scene3d::VolumetricFogDesc>& global,
        core::ArrayView<RenderFogVolumeInput> volumes) noexcept
    {
        if (global && !scene3d::validFog(*global))
            return "FOG-INVALID-GLOBAL";
        for (const auto& volume : volumes) {
            if (!scene3d::validFog(volume.medium))
                return "FOG-INVALID-VOLUME";
            const auto& m = volume.localToWorld;
            // FogAffineVolume/1 retains the previous 0.001 inverse residual bound.
            if (m.m[12] != 0 || m.m[13] != 0 || m.m[14] != 0 || m.m[15] != 1
                || !core::isApproximateInverse(m, core::inverse(m), 0.001f))
                return "FOG-SINGULAR-TRANSFORM";
        }
        return nullptr;
    }

private:
    const char* diagnostic_;
    std::optional<scene3d::VolumetricFogDesc> global_;
    core::pmr::Vector<FogGpuVolume> volumes_{&core::defaultCpuMemoryResource()};
};

struct FogResourceCaptureDesc {
    std::uint32_t contractVersion = 0;
    std::size_t maxLocalVolumes = 0, maxCpuBytes = 0;
    core::SharedPtr<core::CpuMemoryQuota> quota;
};

class RenderFogResourceCapture final {
public:
    static const char* capture(const std::optional<scene3d::VolumetricFogDesc>& global,
        core::ArrayView<RenderFogVolumeInput> volumes,
        const FogResourceCaptureDesc& desc,
        core::SharedPtr<const RenderFogResource>& output)
    try {
        if (desc.contractVersion != 1)
            return "FOG-RESOURCE-CAPTURE-VERSION";
        if (!desc.maxLocalVolumes || !desc.maxCpuBytes || !desc.quota
            || desc.quota->limitBytes() != desc.maxCpuBytes)
            return "FOG-RESOURCE-CAPTURE-BUDGET";
        if (volumes.size() > desc.maxLocalVolumes)
            return "FOG-VOLUME-BUDGET";
        if (sizeof(RenderFogResource) > desc.maxCpuBytes
            || volumes.size()
                > (desc.maxCpuBytes - sizeof(RenderFogResource)) / sizeof(FogGpuVolume))
            return "FOG-RESOURCE-CAPTURE-BUDGET";
        if (const auto* id = RenderFogResource::validate(global, volumes))
            return id;
        core::CpuMemoryQuotaScope scope(desc.quota);
        auto next = core::makeShared<RenderFogResource>(global, volumes);
        if (next->ownedBytes() > desc.maxCpuBytes)
            return "FOG-RESOURCE-CAPTURE-BUDGET";
        output = std::move(next);
        return nullptr;
    } catch (const std::bad_alloc&) {
        return "FOG-RESOURCE-CAPTURE-CPU-BUDGET";
    }
};
} // namespace arp::renderer
