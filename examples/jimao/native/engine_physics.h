#pragma once

#include "physics/3d/kinematic_capsule_controller.h"

#include <optional>

namespace arp::jimao::native {
struct ColliderDefinition {
    core::Vec3 minimum, maximum;
    std::string_view surface, tag;
    bool noNavigation = false, bulletOnly = false, playerOnly = false;
};

struct ColliderMetadata {
    physics::PhysicsBodyHandle body;
    core::Vec3 minimum, maximum;
    core::pmr::String surface, tag;
    bool noNavigation = false, bulletOnly = false, playerOnly = false;
};

struct WorldHit {
    physics::PhysicsBodyHandle body;
    core::Vec3 position, normal;
    float distance = 0;
    std::string_view surface;
};

// Owns the engine facade and game metadata. There is no game collision solver.
class EnginePhysics final {
public:
    explicit EnginePhysics(physics::PhysicsWorldConfig, physics::KinematicCapsuleConfig);
    EnginePhysics(const EnginePhysics&) = delete;
    EnginePhysics& operator=(const EnginePhysics&) = delete;
    physics::PhysicsBodyHandle addBox(const ColliderDefinition&);
    void remove(physics::PhysicsBodyHandle);
    std::optional<WorldHit> raycast(core::Vec3 origin, core::Vec3 direction, float distance);
    bool lineOfSight(core::Vec3 origin, core::Vec3 target);
    physics::KinematicCapsuleResult move(physics::KinematicCapsuleState&, float delta, bool step);
    bool canOccupy(const physics::KinematicCapsuleState&);
    void step(float delta);
    std::string_view surface(physics::PhysicsBodyHandle) const;

    const core::pmr::Vector<ColliderMetadata>& colliders() const { return metadata_; }

private:
    class PurposeFilter final : public physics::PhysicsBodyQueryFilter {
    public:
        PurposeFilter(const EnginePhysics& owner, bool bullets) : owner_(owner), bullets_(bullets)
        {}

        bool accepts(physics::PhysicsBodyHandle) const noexcept override;

    private:
        const EnginePhysics& owner_;
        bool bullets_;
    };

    const ColliderMetadata* find(physics::PhysicsBodyHandle) const noexcept;
    void checkWorld() const;
    core::UniquePtr<physics::PhysicsWorld> world_;
    physics::KinematicCapsuleConfig capsule_;
    std::uint32_t maxBodies_;
    core::pmr::Vector<ColliderMetadata> metadata_{&core::defaultCpuMemoryResource()};
    PurposeFilter bullets_{*this, true}, movement_{*this, false};
};
} // namespace arp::jimao::native
