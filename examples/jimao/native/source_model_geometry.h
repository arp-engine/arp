#pragma once

#include "source_geometry_recipe.h"

namespace arp::jimao::native {
struct SourceColoredGeometry {
    assets::MeshAsset mesh;
    core::pmr::Vector<core::Vec3> colors{&core::defaultCpuMemoryResource()};
};

// Source yl/Ii construction semantics for model-domain colored surfaces.
// Inputs are generated at runtime, with Float32 writes before normal building.
class SourceModelGeometry final {
public:
    explicit SourceModelGeometry(GeometryBudget);
    void vertex(core::Vec3 position, core::Vec3 color, double multiplier = 1);
    void vertex(MappedPoint position, core::Vec3 color, double multiplier = 1);
    void triangle(std::uint32_t, std::uint32_t, std::uint32_t);

    std::size_t size() const { return data_.mesh.vertices.size(); }

    SourceColoredGeometry grid(unsigned columns, unsigned rows);
    SourceColoredGeometry rings(
        unsigned count, bool inward = false, std::span<const unsigned> collapse = {});
    static void append(SourceColoredGeometry&, const SourceColoredGeometry&, GeometryBudget);
    static void mirror(SourceColoredGeometry&);

private:
    SourceColoredGeometry finish();
    GeometryBudget budget_;
    SourceColoredGeometry data_;
};
} // namespace arp::jimao::native
