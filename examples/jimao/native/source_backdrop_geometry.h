#pragma once

#include "source_geometry_recipe.h"
#include "source_recipe_vector.h"

namespace arp::jimao::native {
struct BackdropMesh {
    assets::MeshAsset mesh;
    core::pmr::Vector<core::Vec3> colors{&core::defaultCpuMemoryResource()};
};

// Eb's custom ship surfaces and the primitive recipes used by its factories.
// No generated vertices are loaded from the authoring catalog.
class SourceBackdropGeometry final {
public:
    explicit SourceBackdropGeometry(GeometryBudget budget)
        : budget_(budget), factory_(budget), recipes_(budget)
    {}

    BackdropMesh build(const core::YamlContract::Node&) const;
    BackdropMesh shipHull(unsigned band) const;
    BackdropMesh skylineContainers() const;
    assets::MeshAsset octahedron(double radius, unsigned detail) const;
    assets::MeshAsset shipPatch(double begin,
        double end,
        double low,
        double high,
        int side,
        double offset,
        unsigned longitudinal,
        unsigned vertical) const;
    static RecipeVector3 shipPoint(double longitudinal, double height, int side);
    static RecipeVector3 shipNormal(double longitudinal, double height, int side);
    static double shipDeck(double longitudinal);
    static double shipRail(double longitudinal);
    static double noise(double, double, double);
    static RecipeVector3 tint(
        RecipeVector3 position, RecipeVector3 color = {1, 1, 1}, double strength = 1);
    static RecipeVector3 skylineTint(
        RecipeVector3 position, RecipeVector3 color, double attenuation = 1);
    static double skylineAttenuation(double x, double z);

private:
    void appendQuad(BackdropMesh&,
        const std::array<RecipeVector3, 4>&,
        const std::array<RecipeVector3, 4>&,
        const std::array<ProfilePoint, 4>&,
        const std::array<RecipeVector3, 4>&) const;
    assets::MeshAsset capsule(
        double radius, double height, unsigned caps, unsigned radial, unsigned vertical) const;
    GeometryBudget budget_;
    SourceGeometryFactory factory_;
    SourceGeometryRecipe recipes_;
};
} // namespace arp::jimao::native
