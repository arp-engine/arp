#pragma once

#include "source_enemy_types.h"
#include "source_player.h"

namespace arp::jimao::native {
enum class CombatOrigin { Player, Enemy };

struct CombatImpact {
    core::Vec3 point, normal, direction;
    double distance = 0;
    std::string_view surface, part;
    EnemyActor* enemy = nullptr;
    CombatOrigin origin = CombatOrigin::Player;
    bool killed = false;
};

struct CombatStats {
    unsigned shots = 0, hits = 0, kills = 0;
};

class CombatEventSink {
public:
    virtual ~CombatEventSink() = default;
    virtual void impact(const CombatImpact&) = 0;
    virtual void playerHitEnemy(EnemyActor&, std::string_view part, bool killed, bool weak) = 0;
};

class SourceCombat final {
public:
    SourceCombat(
        EnginePhysics& physics, SourcePlayer& player, EnemyRoster& enemies, CombatEventSink& events)
        : physics_(physics), player_(player), enemies_(enemies), events_(events)
    {}

    void reset() { stats_ = {}; }

    void enemyKilled();
    std::optional<CombatImpact> playerShot(
        core::Vec3 origin, core::Vec3 direction, double damage = 28, double range = 300);
    bool enemyShot(core::Vec3 origin, core::Vec3 direction, double damage = 6, double range = 200);
    void explode(core::Vec3 origin, double radius = 5, double damage = 80);

    const CombatStats& stats() const { return stats_; }

private:
    static void validateShot(core::Vec3, core::Vec3, double damage, double range);
    EnginePhysics& physics_;
    SourcePlayer& player_;
    EnemyRoster& enemies_;
    CombatEventSink& events_;
    CombatStats stats_;
};
} // namespace arp::jimao::native
