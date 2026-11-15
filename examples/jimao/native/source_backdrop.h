#pragma once

#include "source_backdrop_geometry.h"
#include "source_scene_builder.h"

namespace arp::jimao::native {
struct SourceBackdropBudget {
    std::size_t yamlBytes, nodes, parts, colliders, lamps;
    GeometryBudget geometry;
    CanvasBudget canvas;
    SourceLabelBudget labels;
};

// Native Eb owner: source construction recipes, animated groups, lamps, boat
// and distant harbor. All solid geometry is registered with EnginePhysics.
class SourceBackdrop final {
public:
    SourceBackdrop(
        std::string_view yaml, SourceBackdropBudget, SourceSceneBuilder&, EnginePhysics&);
    void update(double delta);

    const auto& bodies() const { return bodies_; }

private:
    using Y = core::YamlContract;

    struct Blink {
        unsigned instance, group;
        double period, phase, duty;
    };

    void catalog(const Y::Node&);
    void boat();
    void birds();
    void animateBirds();
    void lamp(assets::MeshAsset,
        RecipeVector3 color,
        double period = 0,
        double phase = 0,
        double duty = .5,
        core::Vec3 origin = {},
        float yaw = 0,
        unsigned parentGroup = 0);
    PropMaterialBinding binding(const Y::Node&);
    assets::MeshAsset dimensions(const Y::Node&, const Y::Node&, double aspect) const;
    SourceSceneBuilder& scene_;
    EnginePhysics& physics_;
    SourceBackdropBudget budget_;
    SourceBackdropGeometry geometry_;
    SourceGeometryFactory primitives_;
    core::pmr::Vector<physics::PhysicsBodyHandle> bodies_{&core::defaultCpuMemoryResource()};
    core::pmr::Vector<Blink> lamps_{&core::defaultCpuMemoryResource()};
    unsigned spreader_ = 0, radar_ = 0, boat_ = 0, birds_ = 0;
    core::Vec3 spreaderPosition_{}, radarPosition_{};

    struct Bird {
        RecipeVector3 center;
        double radius, speed, phase, frequency;
    };

    std::array<Bird, 12> flock_{};
    assets::MeshAsset birdMesh_;
    double time_ = 0;
};
} // namespace arp::jimao::native
