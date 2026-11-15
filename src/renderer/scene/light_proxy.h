#pragma once

#include "core/math/math.h"
#include "renderer/runtime_handles.h"

#include <cmath>

namespace arp::renderer {

inline constexpr std::uint32_t kLightProxyContractVersion = 1;

struct LightProxy {
    core::Vec3 color{1, 1, 1}, direction{0, -1, 0};
    float intensity = 1, range = 0;
    LightKind kind = LightKind::Directional;
    float decay = 2, spotConeAngle = .785398f, spotPenumbra = .2f;
};

// Shared with the scene producer. Preserve the authored light domain; GPU
// lighting adapters must separately admit their supported attenuation model.
inline const char* validateLightProxy(const LightProxy& light) noexcept
{
    if (light.kind != LightKind::Directional && light.kind != LightKind::Point
        && light.kind != LightKind::Spot)
        return "LIGHT-PROXY-KIND";
    const auto color = light.color, direction = light.direction;
    if (!std::isfinite(color.x) || !std::isfinite(color.y) || !std::isfinite(color.z) || color.x < 0
        || color.y < 0 || color.z < 0)
        return "LIGHT-PROXY-COLOR";
    const auto lengthSquared = core::dot(direction, direction);
    if (!std::isfinite(direction.x) || !std::isfinite(direction.y) || !std::isfinite(direction.z)
        || !std::isfinite(lengthSquared) || lengthSquared <= 0)
        return "LIGHT-PROXY-DIRECTION";
    if (!std::isfinite(light.intensity) || light.intensity < 0 || !std::isfinite(light.range)
        || light.range < 0 || !std::isfinite(light.decay) || light.decay < 0)
        return "LIGHT-PROXY-ATTENUATION";
    if (!std::isfinite(light.spotConeAngle) || light.spotConeAngle <= 0
        || light.spotConeAngle >= std::acos(-1.f) || !std::isfinite(light.spotPenumbra)
        || light.spotPenumbra < 0 || light.spotPenumbra > 1)
        return "LIGHT-PROXY-CONE";
    return nullptr;
}
} // namespace arp::renderer
