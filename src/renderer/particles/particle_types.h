#pragma once

#include "core/math/math.h"
#include "core/memory/cpu_allocator.h"

#include <algorithm>
#include <cstdint>

namespace arp::renderer {

struct ParticleColor {
    float r = 1.0f;
    float g = 1.0f;
    float b = 1.0f;
    float a = 1.0f;
};

enum class ParticleVisualFamily : uint32_t {
    Unknown = 0,
    SpriteAlpha,    // alpha-blended textured/untextured sprite
    SpriteAdditive, // additive-blended textured/untextured sprite
    LightningThin,  // thin procedural lightning (electricity)
    StormCloud,     // dark storm cloud with tribulation lightning (渡劫雷云)
    FallbackLegacy, // shared procedural fallback
    Trail,          // non-billboard trail / ribbon strip
    Beam,           // non-billboard beam / laser segment
    MeshParticle,   // instanced 3D mesh particle (non-sprite)
    Count,
};

struct ParticleInstance {
    core::Vec3 position;
    core::Vec3 velocity;
    ParticleColor color;
    float size = 1.0f;
    float ageSeconds = 0.0f;
    float lifetimeSeconds = 1.0f;
    uint32_t emitterIndex = 0;
    uint32_t seed = 0;
    uint32_t trailIndex = 0;
    uint32_t flipbookFrame = 0;
    uint32_t flipbookTilesX = 1;
    uint32_t flipbookTilesY = 1;
    float rotation = 0.0f;
    std::uint32_t billboardMode = 0; // 0=ViewAligned, 1=LocalAligned, 2=WorldAligned
    bool depthFadeEnabled = false;
    float depthFadeDistance = 0.5f;
    ParticleVisualFamily visualFamily = ParticleVisualFamily::SpriteAlpha;
    bool isTextured = false;
    core::pmr::String textureAssetId{&core::defaultCpuMemoryResource()};
    core::pmr::String meshAssetId{&core::defaultCpuMemoryResource()};
    core::pmr::String meshMaterialId{&core::defaultCpuMemoryResource()};
    float trailWidth = 0.1f;
    float beamLength = 1.0f;

    float normalizedAge() const
    {
        return lifetimeSeconds > 0.0f ? std::min(std::max(ageSeconds / lifetimeSeconds, 0.0f), 1.0f)
                                      : 1.0f;
    }
};

} // namespace arp::renderer
