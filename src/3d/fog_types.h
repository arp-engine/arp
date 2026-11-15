#pragma once

#include "core/api.h"
#include "core/math/math.h"

namespace arp::scene3d {

ASTRUCT(Construct = Default, Ownership = Value, Lifecycle = Value)

struct VolumetricFogDesc {
    APROP(Serialize, Editor)
    float density = 0.01f;
    APROP(Serialize, Editor)
    float heightFalloff = 0.1f;
    APROP(Serialize, Editor)
    float baseHeight = 0.0f;
    APROP(Serialize, Editor)
    core::Vec3 scatteringColor{0.9f, 0.95f, 1.0f};
    APROP(Serialize, Editor)
    float anisotropy = 0.2f;
};

AENUM()
enum class FogVolumeShape : std::uint32_t {
    Box,
    Sphere,
};

ASTRUCT(Construct = Default, Ownership = Value, Lifecycle = Value)

struct LocalFogVolumeDesc {
    APROP(Serialize, Editor)
    FogVolumeShape shape = FogVolumeShape::Box;
    APROP(Serialize, Editor)
    float density = 0.05f;
    APROP(Serialize, Editor)
    core::Vec3 scatteringColor{0.9f, 0.95f, 1.0f};
    APROP(Serialize, Editor)
    float edgeSoftness = 0.2f;
    APROP(Serialize, Editor)
    std::uint32_t noiseSeed = 1u;
    APROP(Serialize, Editor)
    float noiseScale = 0.2f;
    APROP(Serialize, Editor)
    float noiseStrength = 0.5f;
    APROP(Serialize, Editor)
    core::Vec3 noiseVelocity{0.1f, 0.0f, 0.0f};
    // FogDensityNoiseContrast/1: pow(value noise, contrast), 1 preserves Noise3/1.
    APROP(Serialize, Editor)
    float noiseContrast = 1.0f;
};

bool validFog(const VolumetricFogDesc& desc) noexcept;
bool validFog(const LocalFogVolumeDesc& desc) noexcept;
} // namespace arp::scene3d
