#pragma once

#include "source_impact_atlas.h"
#include "source_scene_builder.h"

namespace arp::jimao::native {
enum class SourceImpactDecal { Metal, Concrete, Wood, Scorch, Soot, Glass };

// j1/1: ring replacement, tile inset and fourteen-entry retirement fade.
class SourceImpactDecals final {
public:
    SourceImpactDecals(
        SourceSceneBuilder&, CanvasBudget, unsigned capacity = 160, unsigned tileSize = 256);
    void clear();
    void add(core::Vec3 point,
        core::Vec3 normal,
        SourceImpactDecal,
        SourceRandom&,
        std::optional<double> size = {},
        double brightness = 1,
        double opacity = 1);

private:
    void publish();
    SourceSceneBuilder& scene_;
    core::pmr::Vector<assets::MeshVertex> vertices_{&core::defaultCpuMemoryResource()};
    core::pmr::Vector<core::Vec3> colors_{&core::defaultCpuMemoryResource()};
    core::pmr::Vector<float> opacity_{&core::defaultCpuMemoryResource()},
        baseAlpha_{&core::defaultCpuMemoryResource()};
    unsigned instance_, capacity_, next_ = 0, count_ = 0, tileSize_;
};
} // namespace arp::jimao::native
