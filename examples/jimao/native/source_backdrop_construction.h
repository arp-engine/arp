#pragma once

#include "core/diagnostics/diagnostic_error.h"
#include "source_backdrop_geometry.h"
#include "source_props.h"

namespace arp::jimao::native {
// The backdrop's Ee/Ke/jt construction semantics differ from cargo's bevel,
// UV and paint rules; this builder owns those source-specific distinctions.
class SourceBackdropConstruction final {
public:
    using V = RecipeVector3;

    SourceBackdropConstruction(
        SourceProp& prop, const SourceGeometryFactory& geometry, std::size_t parts)
        : prop_(prop), geometry_(geometry), maximum_(parts)
    {}

    void add(PropMaterialBinding material, assets::MeshAsset mesh, V color = {1, 1, 1})
    {
        if (prop_.parts.size() >= maximum_)
            throw core::DiagnosticError("JIMAO-BACKDROP-PART-BUDGET");
        PropPart part;
        part.material = material;
        part.mesh = std::move(mesh);
        part.colors.reserve(part.mesh.vertices.size());
        for (const auto& v : part.mesh.vertices) {
            const auto c = material.vertexColors
                ? SourceBackdropGeometry::tint({v.position[0], v.position[1], v.position[2]}, color)
                : color;
            part.colors.push_back(c.f32());
        }
        prop_.parts.push_back(std::move(part));
    }

    assets::MeshAsset slab(V a, V b, double bevel = 0) const
    {
        auto m = bevel > 0
            ? geometry_.roundedBox(
                  std::abs(b.x - a.x), std::abs(b.y - a.y), std::abs(b.z - a.z), bevel)
            : geometry_.box(std::abs(b.x - a.x), std::abs(b.y - a.y), std::abs(b.z - a.z));
        SourceGeometryRecipe::transform(
            m, core::Mat4::translation(((a + b) * .5).f32()), core::Mat4::identity());
        return m;
    }

    assets::MeshAsset cylinder(double top,
        double bottom,
        double height,
        char axis,
        V p,
        unsigned segments = 12,
        bool open = false) const
    {
        auto m = geometry_.cylinder(top, bottom, height, segments, open);
        const auto q = axis == 'x' ? core::Quat::fromAxisAngle({0, 0, 1}, float(pi / 2))
            : axis == 'z'          ? core::Quat::fromAxisAngle({1, 0, 0}, float(pi / 2))
                                   : core::Quat{};
        const auto r = core::Mat4::rotation(q);
        SourceGeometryRecipe::transform(m, core::multiply(core::Mat4::translation(p.f32()), r), r);
        return m;
    }

    assets::MeshAsset rod(
        V a, V b, double radius = .03, unsigned segments = 5, bool caps = false) const
    {
        const auto d = b - a;
        const double length = d.length();
        if (length < 1e-5)
            throw core::DiagnosticError("JIMAO-BACKDROP-DEGENERATE-ROD");
        auto m = geometry_.cylinder(radius, radius, length, segments, !caps);
        const auto r =
            core::Mat4::rotation(core::quatFromToRotation({0, 1, 0}, d.normalized().f32()));
        SourceGeometryRecipe::transform(
            m, core::multiply(core::Mat4::translation(((a + b) * .5).f32()), r), r);
        return m;
    }

    assets::MeshAsset beam(V a, V b, double width = .3, double depth = .3, double bevel = 0) const
    {
        const auto d = b - a;
        const double length = d.length();
        if (length == 0)
            throw core::DiagnosticError("JIMAO-BACKDROP-DEGENERATE-BEAM");
        const auto y = d.normalized();
        auto x = y.cross({0, 1, 0});
        x = x.dot(x) < 1e-6 ? V{1, 0, 0} : x.normalized();
        const auto z = x.cross(y);
        auto m = bevel > 0 ? geometry_.roundedBox(width, length, depth, bevel)
                           : geometry_.box(width, length, depth);
        auto r = core::Mat4::identity();
        r.m[0] = float(x.x);
        r.m[4] = float(x.y);
        r.m[8] = float(x.z);
        r.m[1] = float(y.x);
        r.m[5] = float(y.y);
        r.m[9] = float(y.z);
        r.m[2] = float(z.x);
        r.m[6] = float(z.y);
        r.m[10] = float(z.z);
        SourceGeometryRecipe::transform(
            m, core::multiply(core::Mat4::translation(((a + b) * .5).f32()), r), r);
        return m;
    }

    void rope(PropMaterialBinding material,
        V a,
        V b,
        double sag,
        double radius,
        unsigned subdivisions = 10,
        unsigned radial = 5,
        V color = {1, 1, 1})
    {
        if (subdivisions == 0 || subdivisions > maximum_)
            throw core::DiagnosticError("JIMAO-BACKDROP-ROPE-BUDGET");
        V previous = a;
        for (unsigned i = 1; i <= subdivisions; ++i) {
            const double t = double(i) / subdivisions;
            auto p = a + (b - a) * t;
            p.y -= sag * 4 * t * (1 - t);
            add(material, rod(previous, p, radius, radial), color);
            previous = p;
        }
    }

private:
    static constexpr double pi = 3.14159265358979323846;
    SourceProp& prop_;
    const SourceGeometryFactory& geometry_;
    std::size_t maximum_;
};
} // namespace arp::jimao::native
