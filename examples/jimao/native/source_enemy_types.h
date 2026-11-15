#pragma once

#include "engine_physics.h"

namespace arp::jimao::native {
enum class EnemyKind { Gull, Hound };
enum class EnemySpawnState { Patrol, Alert };

class EnemyActor {
public:
    virtual ~EnemyActor() = default;
    virtual bool alive() const = 0;
    virtual core::Vec3 position() const = 0;
    virtual EnemyKind kind() const = 0;
    virtual bool damage(
        double amount, core::Vec3 point, core::Vec3 direction, std::string_view part) = 0;
};

struct EnemyRayHit {
    EnemyActor* actor = nullptr;
    core::Vec3 point;
    std::optional<core::Vec3> normal;
    double distance = 0;
    std::string_view part;
};

class EnemyRoster {
public:
    virtual ~EnemyRoster() = default;
    virtual std::size_t size() const = 0;
    virtual EnemyActor& actor(std::size_t) = 0;
    virtual const EnemyActor& actor(std::size_t) const = 0;
    virtual unsigned aliveCount() const = 0;
    virtual std::optional<EnemyRayHit> raycast(
        core::Vec3 origin, core::Vec3 direction, double maximumDistance) = 0;
    virtual bool spawn(
        EnemyKind, core::Vec3, EnemySpawnState, std::optional<core::Vec3> target = {}) = 0;
    virtual void alert(core::Vec3 position, double radius) = 0;
    virtual void clear() = 0;
};
} // namespace arp::jimao::native
