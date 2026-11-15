#pragma once

#include "core/encoding/yaml_contract.h"
#include "source_mission.h"
#include "source_scene_builder.h"

namespace arp::jimao::native {
struct SourceLevelBudget {
    std::size_t yamlBytes, nodes, colliders, parts;
    GeometryBudget geometry;
};

struct SourceLevelLight {
    core::Vec3 position;
    std::uint32_t color;
    double intensity, distance, decay;
};

struct SourceLevelSkyLight {
    double x, y, z, width, depth;
};

struct SourceLevelZone {
    core::pmr::String name{&core::defaultCpuMemoryResource()};
    core::Vec2 minimum, maximum;
};

// SourceLevelRecipes/1 contains authoring parameters, not generated geometry.
// Parsing, mesh generation and binding run once, before renderer preparation.
class SourceLevelCatalog final : public PlayerSurfaceResolver {
public:
    SourceLevelCatalog(std::string_view yaml, SourceLevelBudget);
    void assemble(SourceSceneBuilder&, EnginePhysics&, SourceRandom);
    void update(SourceSceneBuilder&, double delta);
    void relayState(std::size_t, RelayState);
    void resetRelays(SourceSceneBuilder&);
    void prepareNavigation(const MissionNavigation&);

    const MissionLevel& mission() const { return mission_; }

    const auto& lights() const { return lights_; }

    const auto& skylights() const { return skylights_; }

    const auto& coverPoints() const { return cover_; }

    const auto& bodies() const { return bodies_; }

    const auto& interiors() const { return interiors_; }

    const auto& zones() const { return zones_; }

    std::size_t nodeCount() const;
    std::string_view surfaceAt(core::Vec3, physics::PhysicsBodyHandle) const override;

private:
    using Y = core::YamlContract;

    struct Transform {
        core::Mat4 world, normal;
    };

    struct Relay {
        unsigned instance;
        SourceRelayAnimation animation;
    };

    Transform transform(std::size_t) const;
    assets::MeshAsset geometry(const Y::Node&) const;
    SourcePropOptions options(const Y::Node&) const;
    PropMaterialBinding material(const Y::Node&) const;
    void metadata();
    void place(SourceSceneBuilder&,
        EnginePhysics&,
        std::string_view,
        SourcePropOptions,
        core::Vec3,
        float yaw,
        const Y::Node* flags = nullptr);
    void stack(SourceSceneBuilder&, EnginePhysics&, const Y::Node&, SourceRandom&);
    void addBody(EnginePhysics&, const ColliderDefinition&);
    void metalRectangle(core::Vec3, double yaw, double width, double depth);
    void physics(EnginePhysics&, const SourceProp&, core::Vec3, float yaw, const Y::Node* flags);
    void applyRelay(SourceSceneBuilder&, Relay&);
    Y::Node document_;
    SourceLevelBudget budget_;
    SourceGeometryFactory geometry_;
    SourcePropFactory props_;
    MissionLevel mission_;
    core::pmr::Vector<Transform> transforms_{&core::defaultCpuMemoryResource()};
    core::pmr::Vector<std::array<double, 4>> metal_{&core::defaultCpuMemoryResource()};
    core::pmr::Vector<SourceLevelLight> lights_{&core::defaultCpuMemoryResource()};
    core::pmr::Vector<SourceLevelSkyLight> skylights_{&core::defaultCpuMemoryResource()};
    core::pmr::Vector<GroundInterior> interiors_{&core::defaultCpuMemoryResource()};
    core::pmr::Vector<SourceLevelZone> zones_{&core::defaultCpuMemoryResource()};
    core::pmr::Vector<core::Vec3> cover_{&core::defaultCpuMemoryResource()};
    core::pmr::Vector<physics::PhysicsBodyHandle> bodies_{&core::defaultCpuMemoryResource()};
    core::pmr::Vector<Relay> relays_{&core::defaultCpuMemoryResource()};
    core::pmr::Vector<unsigned> fanInstances_{&core::defaultCpuMemoryResource()};
    double fanAngle_ = 0;
    bool assembled_ = false;
    bool navigationPrepared_ = false;
};
} // namespace arp::jimao::native
