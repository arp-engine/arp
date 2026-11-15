#include "3d/fog_types.h"

#include <cmath>

namespace arp::scene3d {
namespace {
bool validAlbedo(core::Vec3 v) noexcept
{
    return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z) && v.x >= 0 && v.x <= 1
        && v.y >= 0 && v.y <= 1 && v.z >= 0 && v.z <= 1;
}

} // namespace

bool validFog(const VolumetricFogDesc& d) noexcept
{
    return std::isfinite(d.density) && d.density >= 0 && std::isfinite(d.heightFalloff)
        && d.heightFalloff >= 0 && std::isfinite(d.baseHeight) && validAlbedo(d.scatteringColor)
        && std::isfinite(d.anisotropy) && d.anisotropy > -1 && d.anisotropy < 1;
}

bool validFog(const LocalFogVolumeDesc& d) noexcept
{
    return (d.shape == FogVolumeShape::Box || d.shape == FogVolumeShape::Sphere)
        && std::isfinite(d.density) && d.density >= 0 && validAlbedo(d.scatteringColor)
        && std::isfinite(d.edgeSoftness) && d.edgeSoftness >= 0 && d.edgeSoftness <= 1
        && std::isfinite(d.noiseScale) && d.noiseScale > 0 && std::isfinite(d.noiseStrength)
        && d.noiseStrength >= 0 && d.noiseStrength <= 1 && std::isfinite(d.noiseVelocity.x)
        && std::isfinite(d.noiseVelocity.y) && std::isfinite(d.noiseVelocity.z)
        && std::isfinite(d.noiseContrast) && d.noiseContrast >= 1;
}

} // namespace arp::scene3d
