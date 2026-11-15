#pragma once

#include "source_enemy_types.h"
#include "source_geometry_recipe.h"

#include <cmath>

namespace arp::jimao::native::enemy_detail {
constexpr double pi = 3.14159265358979323846;

inline double angle(double target, double current)
{
    double d = std::fmod(target - current, 2 * pi);
    if (d > pi)
        d -= 2 * pi;
    else if (d < -pi)
        d += 2 * pi;
    return d;
}

inline double sourceDistance(core::Vec3 a, core::Vec3 b)
{
    return std::hypot(double(a.x) - b.x, double(a.y) - b.y, double(a.z) - b.z);
}

inline double horizontal(core::Vec3 a, core::Vec3 b)
{
    return std::hypot(double(a.x) - b.x, double(a.z) - b.z);
}

inline core::Vec3 scaled(core::Vec3 p, double s)
{
    return core::scale(p, float(s));
}

inline core::Vec3 added(core::Vec3 p, core::Vec3 d, double s)
{
    return {float(p.x + d.x * s), float(p.y + d.y * s), float(p.z + d.z * s)};
}

inline core::Vec3 vector(double x, double y, double z)
{
    return {float(x), float(y), float(z)};
}

inline core::Quat xyz(double x, double y, double z)
{
    return SourceGeometryRecipe::rotation(vector(x, y, z));
}

inline core::Quat yxz(double x, double y, double z)
{
    return xyz(0, y, 0) * xyz(x, 0, 0) * xyz(0, 0, z);
}

inline core::Vec3 yaw(core::Vec3 p, double angle)
{
    return core::rotate(xyz(0, angle, 0), p);
}

// Source sM/nM hit convention: normalized rays, first sphere entry, and
// a sphere at the closest axis point. This is an authored robot hit proxy,
// independently of PhysicsWorld's solid collision shapes.
inline bool sphere(core::Vec3 origin,
    core::Vec3 direction,
    core::Vec3 center,
    double radius,
    double range,
    EnemyRayHit& hit)
{
    const double x = double(origin.x) - center.x, y = double(origin.y) - center.y,
                 z = double(origin.z) - center.z;
    const double projection = x * direction.x + y * direction.y + z * direction.z,
                 disc = projection * projection - (x * x + y * y + z * z - radius * radius);
    if (disc < 0)
        return false;
    const double t = -projection - std::sqrt(disc);
    if (t < 0 || t > range || t >= hit.distance)
        return false;
    hit.distance = t;
    hit.point = added(origin, direction, t);
    hit.normal = core::normalize(hit.point - center);
    return true;
}

inline bool capsuleProxy(core::Vec3 origin,
    core::Vec3 direction,
    core::Vec3 a,
    core::Vec3 b,
    double radius,
    double range,
    EnemyRayHit& hit)
{
    const auto u = b - a, v = origin - a;
    const double uu = double(u.x) * u.x + double(u.y) * u.y + double(u.z) * u.z,
                 ud = double(u.x) * direction.x + double(u.y) * direction.y
        + double(u.z) * direction.z,
                 uv = double(u.x) * v.x + double(u.y) * v.y + double(u.z) * v.z,
                 dv = double(direction.x) * v.x + double(direction.y) * v.y
        + double(direction.z) * v.z,
                 h = uu - ud * ud, t = std::clamp(h > 1e-8 ? (uv - ud * dv) / h : 0., 0., 1.);
    return sphere(origin, direction, added(a, u, t), radius, range, hit);
}
} // namespace arp::jimao::native::enemy_detail
