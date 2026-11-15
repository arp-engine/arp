#pragma once

#include "source_geometry_recipe.h"
#include "source_scene_builder.h"

namespace arp::jimao::native {
struct SourceRigBudget {
    std::size_t yamlBytes, bones, parts, vertices;
    GeometryBudget geometry;
};

struct SourceRigBone {
    core::pmr::String name{&core::defaultCpuMemoryResource()};
    int parent = -1;
    core::Vec3 local, bindWorld;
};

// The original robots use exactly one bone with weight 1 per vertex. Rigid
// articulation is therefore an equivalent lowering, without a skinning VM.
class SourceRigDefinition final {
public:
    SourceRigDefinition(std::string_view yaml, std::string_view model, SourceRigBudget);

    const SourceProp& prop() const { return prop_; }

    const auto& bones() const { return bones_; }

    unsigned bone(std::string_view) const;

private:
    void append(const core::YamlContract::Node&, bool extra, SourceGeometryRecipe&);
    SourceRigBudget budget_;
    SourceProp prop_;
    core::pmr::Vector<SourceRigBone> bones_{&core::defaultCpuMemoryResource()};
    std::size_t vertices_ = 0;
};

class SourceRigInstance final {
public:
    SourceRigInstance(
        const SourceRigDefinition&, SourceSceneBuilder&, std::span<const PropLabel> labels = {});
    void reset();
    void rotation(unsigned bone, core::Quat);
    void translation(unsigned bone, core::Vec3);
    void scale(unsigned bone, float uniform);
    void color(unsigned bone, core::Vec3 linearColor);
    void place(core::Vec3, core::Quat);
    void visible(bool);
    void apply();
    core::Vec3 bonePosition(unsigned) const;

    unsigned instance() const { return instance_; }

private:
    const SourceRigDefinition& definition_;
    SourceSceneBuilder& scene_;
    unsigned instance_;
    core::Vec3 position_;
    core::Quat rotation_;
    core::pmr::Vector<core::Vec3> offsets_{&core::defaultCpuMemoryResource()},
        worldPositions_{&core::defaultCpuMemoryResource()};
    core::pmr::Vector<core::Quat> rotations_{&core::defaultCpuMemoryResource()},
        worldRotations_{&core::defaultCpuMemoryResource()};
    core::pmr::Vector<float> scales_{&core::defaultCpuMemoryResource()},
        worldScales_{&core::defaultCpuMemoryResource()};
};
} // namespace arp::jimao::native
