#pragma once

#include "core/encoding/yaml_contract.h"
#include "core/math.h"
#include "source_geometry.h"

namespace arp::jimao::native {
// Parameter-only construction language shared by the level and rigid rigs.
// Unknown operators and non-integral segment counts fail during preparation.
class SourceGeometryRecipe final {
public:
    explicit SourceGeometryRecipe(GeometryBudget budget) : budget_(budget), factory_(budget) {}

    assets::MeshAsset build(const core::YamlContract::Node&) const;
    static void applyTransforms(assets::MeshAsset&, const core::YamlContract::Node&);
    static void transform(assets::MeshAsset&, const core::Mat4&, const core::Mat4& normal);
    static core::Quat rotation(core::Vec3 xyz);

private:
    assets::MeshAsset ring(double inner, double outer, unsigned theta, unsigned radial) const;
    GeometryBudget budget_;
    SourceGeometryFactory factory_;
};
} // namespace arp::jimao::native
