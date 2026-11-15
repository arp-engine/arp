#pragma once

#include "source_model_geometry.h"

namespace arp::jimao::native {
enum class SourceWeaponMesh : unsigned {
    Anodised,
    Phosphate,
    Polymer,
    Matte,
    Bolt,
    Magazine,
    Round,
    Count
};

struct SourceWeaponGeometryBudget {
    std::size_t yamlBytes, parts, vertices;
    GeometryBudget geometry;
};

class SourceWeaponGeometry final {
public:
    SourceWeaponGeometry(std::string_view yaml, SourceWeaponGeometryBudget);
    const SourceColoredGeometry& mesh(SourceWeaponMesh) const;

private:
    SourceColoredGeometry construct(const core::YamlContract::Node&) const;
    SourceColoredGeometry radial(const core::YamlContract::Node&) const;
    SourceColoredGeometry radial(std::span<const ProfilePoint>,
        unsigned,
        core::Vec3,
        double wear,
        double x,
        double y,
        std::optional<std::pair<double, core::Vec3>> tint = {}) const;
    void paint(SourceColoredGeometry&, core::Vec3, double wear, unsigned normalPredicate) const;
    SourceWeaponGeometryBudget budget_;
    SourceGeometryFactory geometry_;
    std::array<SourceColoredGeometry, unsigned(SourceWeaponMesh::Count)> meshes_;
};
} // namespace arp::jimao::native
