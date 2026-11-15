#include "source_combat.h"

#include "core/diagnostics/diagnostic_error.h"

#include <cmath>
#include <limits>

namespace arp::jimao::native {
namespace {
void increment(unsigned& value)
{
    if (value == std::numeric_limits<unsigned>::max())
        throw core::DiagnosticError("JIMAO-COMBAT-STATS-OVERFLOW");
    ++value;
}

double sourceDistance(core::Vec3 a, core::Vec3 b)
{
    return std::hypot(double(a.x) - b.x, double(a.y) - b.y, double(a.z) - b.z);
}
} // namespace

void SourceCombat::validateShot(
    core::Vec3 origin, core::Vec3 direction, double damage, double range)
{
    for (double v : {double(origin.x),
             double(origin.y),
             double(origin.z),
             double(direction.x),
             double(direction.y),
             double(direction.z),
             damage,
             range})
        if (!std::isfinite(v))
            throw core::DiagnosticError("JIMAO-COMBAT-NONFINITE");
    // Source directions are normalized. Admit only Float32 rounding error,
    // never silently reinterpret a scaled direction as a unit-distance ray.
    if (damage <= 0 || range <= 0 || range > std::numeric_limits<float>::max()
        || std::abs(std::hypot(double(direction.x), double(direction.y), double(direction.z)) - 1)
            > 32 * std::numeric_limits<float>::epsilon())
        throw core::DiagnosticError("JIMAO-COMBAT-SHOT-CONTRACT");
}

void SourceCombat::enemyKilled()
{
    increment(stats_.kills);
}

std::optional<CombatImpact> SourceCombat::playerShot(
    core::Vec3 origin, core::Vec3 direction, double damage, double range)
{
    validateShot(origin, direction, damage, range);
    increment(stats_.shots);
    const auto world = physics_.raycast(origin, direction, float(range));
    const auto enemy = enemies_.raycast(origin, direction, world ? world->distance : range);
    if (enemy) {
        if (!enemy->actor || !enemy->actor->alive() || enemy->part.empty()
            || !std::isfinite(enemy->distance) || enemy->distance < 0
            || enemy->distance > (world ? world->distance : range))
            throw core::DiagnosticError("JIMAO-COMBAT-ENEMY-RAY-CONTRACT");
        increment(stats_.hits);
        const bool weak = enemy->part == "weak";
        const bool killed =
            enemy->actor->damage(damage * (weak ? 2.2 : 1), enemy->point, direction, enemy->part);
        CombatImpact impact{enemy->point,
            enemy->normal ? *enemy->normal : core::scale(direction, -1),
            direction,
            enemy->distance,
            "enemy",
            enemy->part,
            enemy->actor,
            CombatOrigin::Player,
            killed};
        events_.impact(impact);
        events_.playerHitEnemy(*enemy->actor, enemy->part, killed, weak);
        return impact;
    }
    if (world) {
        CombatImpact impact{world->position,
            world->normal,
            direction,
            world->distance,
            world->surface,
            {},
            nullptr,
            CombatOrigin::Player,
            false};
        events_.impact(impact);
        return impact;
    }
    return {};
}

bool SourceCombat::enemyShot(core::Vec3 origin, core::Vec3 direction, double damage, double range)
{
    validateShot(origin, direction, damage, range);
    const auto world = physics_.raycast(origin, direction, float(range));
    const double maximum = world ? world->distance : range;
    if (player_.alive()) {
        const auto feet = player_.motion().capsule.feet;
        const double projection = (feet.x - origin.x) * direction.x
            + (feet.y + 1 - origin.y) * direction.y + (feet.z - origin.z) * direction.z;
        if (projection > 0 && projection < maximum) {
            const double x = origin.x + direction.x * projection,
                         y = origin.y + direction.y * projection,
                         z = origin.z + direction.z * projection;
            if (std::hypot(x - feet.x, z - feet.z) < .38 && std::abs(y - (feet.y + .95)) < .95) {
                player_.damage(damage, origin);
                return true;
            }
        }
    }
    if (world)
        events_.impact({world->position,
            world->normal,
            direction,
            world->distance,
            world->surface,
            {},
            nullptr,
            CombatOrigin::Enemy,
            false});
    return false;
}

void SourceCombat::explode(core::Vec3 origin, double radius, double damage)
{
    for (double v : {double(origin.x), double(origin.y), double(origin.z), radius, damage})
        if (!std::isfinite(v))
            throw core::DiagnosticError("JIMAO-COMBAT-EXPLOSION-NONFINITE");
    if (radius <= 0 || damage <= 0)
        throw core::DiagnosticError("JIMAO-COMBAT-EXPLOSION-CONTRACT");
    for (std::size_t i = 0; i < enemies_.size(); ++i) {
        auto& enemy = enemies_.actor(i);
        if (!enemy.alive())
            continue;
        const auto position = enemy.position();
        const double d = sourceDistance(position, origin);
        if (d < radius && physics_.lineOfSight(origin, position + core::Vec3{0, .5f, 0})) {
            // Three normalize leaves an exact zero vector at a coincident blast.
            const auto delta = position - origin;
            const double length = sourceDistance(position, origin);
            const auto direction =
                length == 0 ? core::Vec3{} : core::scale(delta, float(1 / length));
            enemy.damage(damage * (1 - d / radius), position, direction, "body");
        }
    }
    if (player_.alive()) {
        const auto target = player_.motion().capsule.feet + core::Vec3{0, 1, 0};
        const double d = sourceDistance(target, origin);
        if (d < radius && physics_.lineOfSight(origin, target))
            player_.damage(damage * .5 * (1 - d / radius), origin);
    }
}
} // namespace arp::jimao::native
