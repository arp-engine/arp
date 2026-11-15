#include "source_impact_decals.h"

#include "core/diagnostics/diagnostic_error.h"
#include "source_recipe_vector.h"

#include <algorithm>
#include <cmath>

namespace arp::jimao::native {
SourceImpactDecals::SourceImpactDecals(
    SourceSceneBuilder& scene, CanvasBudget budget, unsigned capacity, unsigned tileSize)
    : scene_(scene), capacity_(capacity), tileSize_(tileSize)
{
    if (capacity < 14 || std::uint64_t(capacity) * 6 > UINT32_MAX)
        throw core::DiagnosticError("JIMAO-IMPACT-DECAL-CAPACITY");
    auto atlas = SourceImpactAtlasFactory(budget).build(tileSize);
    std::array<unsigned, 4> textures{};
    textures[0] = scene.imageTexture(
        atlas.extent, std::move(atlas.map), false, true, true, SourcePixelOrigin::CanvasTop);
    textures[1] = scene.imageTexture(
        atlas.extent, std::move(atlas.orm), false, true, false, SourcePixelOrigin::CanvasTop);
    textures[2] = scene.imageTexture(
        atlas.extent, std::move(atlas.normal), false, true, false, SourcePixelOrigin::CanvasTop);
    textures[3] = scene.data().whiteTexture;
    auto material = SourceMaterialFactory::decal(1, 1);
    material.payload[6] = 1;
    material.pipelineState |= 1u << 23;
    const auto id = scene.surfaceMaterial(material, textures);
    vertices_.resize(std::size_t(capacity) * 6);
    colors_.resize(vertices_.size(), {1, 1, 1});
    opacity_.resize(vertices_.size());
    baseAlpha_.resize(capacity);
    for (auto& v : vertices_)
        std::copy_n(std::array<float, 3>{0, 1, 0}.data(), 3, v.normal);
    SourceProp prop;
    prop.articulations.push_back({1, {}, {}});
    PropPart part;
    part.mesh.vertices = vertices_;
    part.colors = colors_;
    part.material.sceneMaterial = id;
    part.material.vertexColors = true;
    part.group = 1;
    part.renderOrder = -5;
    part.castShadow = false;
    prop.parts.push_back(std::move(part));
    instance_ = scene.add(prop);
    scene.visible(instance_, false);
}

void SourceImpactDecals::clear()
{
    for (auto& v : vertices_)
        std::fill_n(v.position, 3, 0.f);
    std::fill(opacity_.begin(), opacity_.end(), 0);
    next_ = count_ = 0;
    publish();
}

void SourceImpactDecals::publish()
{
    scene_.deform(instance_, 1, vertices_, colors_, opacity_);
    scene_.visible(instance_, count_ > 0);
}

void SourceImpactDecals::add(core::Vec3 point,
    core::Vec3 normal,
    SourceImpactDecal kind,
    SourceRandom& rng,
    std::optional<double> size,
    double brightness,
    double alpha)
{
    using V = RecipeVector3;
    const V p{point.x, point.y, point.z}, sourceNormal{normal.x, normal.y, normal.z};
    const double length = sourceNormal.length();
    if (!std::isfinite(p.x) || !std::isfinite(p.y) || !std::isfinite(p.z) || !std::isfinite(length)
        || length == 0 || unsigned(kind) > unsigned(SourceImpactDecal::Glass)
        || !std::isfinite(brightness) || brightness < 0 || !std::isfinite(alpha) || alpha < 0
        || alpha > 1 || (size && (!std::isfinite(*size) || *size <= 0)))
        throw core::DiagnosticError("JIMAO-IMPACT-DECAL-EMIT");
    constexpr double sizes[] = {.25, .34, .24, 2.4, .3, .3};
    unsigned tile = 0;
    const double selection = rng.next();
    switch (kind) {
    case SourceImpactDecal::Metal:
        tile = unsigned(selection * 2);
        break;
    case SourceImpactDecal::Concrete:
        tile = 2 + unsigned(selection * 2);
        break;
    case SourceImpactDecal::Wood:
        tile = 4;
        break;
    case SourceImpactDecal::Scorch:
        tile = 5;
        break;
    case SourceImpactDecal::Soot:
        tile = 6;
        break;
    case SourceImpactDecal::Glass:
        tile = 7;
        break;
    }
    const double half = size.value_or(sizes[unsigned(kind)]) * (.85 + rng.next() * .3) * .5;
    const auto index = next_;
    next_ = (next_ + 1) % capacity_;
    count_ = std::min(count_ + 1, capacity_);
    const V n = sourceNormal * (1 / length);
    V tangent = std::abs(n.y) > .9 ? V{1, 0, 0} : V{-n.z, 0, n.x};
    tangent = tangent - n * tangent.dot(n);
    tangent = tangent * (1 / tangent.length());
    const auto bitangent = n.cross(tangent);
    const double angle =
                     kind == SourceImpactDecal::Wood ? (rng.next() - .5) * .3 : rng.next() * 6.283,
                 c = std::cos(angle), s = std::sin(angle);
    const V x = (tangent * c + bitangent * s) * half, y = (bitangent * c - tangent * s) * half,
            center = p + n * (.004 + (index % 7) * .0003);
    const std::array<V, 4> corners = {
        center - x - y, center + x - y, center + x + y, center - x + y};
    const double inset = 2. / tileSize_, u0 = (tile % 4 + inset) / 4,
                 v0 = 1 - (tile / 4 + 1 - inset) / 2, u1 = (tile % 4 + 1 - inset) / 4,
                 v1 = 1 - (tile / 4 + inset) / 2;
    const std::array<std::array<float, 2>, 4> uv{{{float(u0), float(v0)},
        {float(u1), float(v0)},
        {float(u1), float(v1)},
        {float(u0), float(v1)}}};
    constexpr unsigned indices[] = {0, 1, 2, 0, 2, 3};
    baseAlpha_[index] = float(alpha);
    for (unsigned i = 0; i < 6; ++i) {
        const auto dst = std::size_t(index) * 6 + i;
        const auto corner = indices[i];
        vertices_[dst] = assets::MeshVertex{
            {float(corners[corner].x), float(corners[corner].y), float(corners[corner].z)},
            {float(n.x), float(n.y), float(n.z)},
            {uv[corner][0], uv[corner][1]}};
        colors_[dst] = {float(brightness), float(brightness), float(brightness)};
        opacity_[dst] = float(alpha);
    }
    if (count_ == capacity_)
        for (unsigned i = 0; i < 14; ++i) {
            const unsigned old = (next_ + i) % capacity_;
            const float fade = float(double(baseAlpha_[old]) * (i + 1) / 15);
            for (unsigned j = 0; j < 6; ++j)
                opacity_[std::size_t(old) * 6 + j] = fade;
        }
    publish();
}
} // namespace arp::jimao::native
