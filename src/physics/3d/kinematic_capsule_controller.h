#pragma once

#include "physics/3d/physics_world.h"

namespace arp::physics {
struct KinematicCapsuleConfig {
    float radius = 0;
    float skin = 0;
    float stepHeight = 0;
    float groundSnap = 0;
    float minimumGroundNormalY = 0;
    float minimumMoveDistance = 0;
    std::uint32_t slideIterations = 0;
};

struct KinematicCapsuleState {
    core::Vec3 feet, velocity;
    float height = 0;
    bool grounded = false;
    PhysicsBodyHandle support;
};

struct KinematicCapsuleResult {
    bool success = false;
    bool hitWall = false, hitCeiling = false, stepped = false;
    const char* diagnostic = nullptr;
};

struct CapsulePlacementResult {
    bool success = false, clear = false;
    const char* diagnostic = nullptr;
};

// A query-driven engine motor. Caller owns input integration and state; world
// owns every collider. move() publishes state only after all queries succeed.
class ARP_API KinematicCapsuleController final {
public:
    KinematicCapsuleController(PhysicsWorld&, KinematicCapsuleConfig);
    KinematicCapsuleResult move(KinematicCapsuleState&,
        float deltaSeconds,
        const PhysicsQueryFilter&,
        bool allowStep = true) const;
    CapsulePlacementResult testPlacement(
        const KinematicCapsuleState&, const PhysicsQueryFilter&) const;

private:
    struct Motion {
        KinematicCapsuleState state;
        KinematicCapsuleResult result;
    };

    bool valid(const KinematicCapsuleState&) const;
    bool sweep(const KinematicCapsuleState&,
        core::Vec3 displacement,
        const PhysicsQueryFilter&,
        CapsuleSweepHit&,
        bool& hit) const;
    bool slide(Motion&, core::Vec3 displacement, const PhysicsQueryFilter&) const;
    bool step(Motion&,
        const KinematicCapsuleState& start,
        core::Vec3 horizontal,
        const PhysicsQueryFilter&) const;
    bool snap(Motion&, float distance, const PhysicsQueryFilter&) const;
    PhysicsWorld& world_;
    KinematicCapsuleConfig config_;
};
} // namespace arp::physics
