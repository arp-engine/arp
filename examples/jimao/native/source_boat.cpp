#include "source_backdrop.h"
#include "source_backdrop_construction.h"
#include "source_random.h"

#include <algorithm>
#include <cmath>

namespace arp::jimao::native {
namespace {
using V = RecipeVector3;
constexpr double pi = 3.14159265358979323846;

V point(const MappedPoint& p)
{
    return {p[0], p[1], p[2]};
}

void transform(assets::MeshAsset& m, core::Vec3 p, core::Vec3 angles = {})
{
    const auto r = core::Mat4::rotation(SourceGeometryRecipe::rotation(angles));
    SourceGeometryRecipe::transform(m, core::multiply(core::Mat4::translation(p), r), r);
}
} // namespace

void SourceBackdrop::boat()
{
    SourceProp prop;
    SourceBackdropConstruction b(prop, primitives_, budget_.parts);
    const PropMaterialBinding plastic{"plastic_grey", true}, orange{"paint_orange", true},
        black{"polymer_black"}, steel{"steel_galv"}, glass{"glass"}, rope{"rope"};
    const V bright{2, 2.02, 2.08}, grey{.5, .5, .52}, cream{1.9, 1.7, 1.2};
    constexpr MappedPoint profile[] = {{-3.35, .5, 1.03},
        {-1.6, .5, 1.06},
        {.5, .52, 1.05},
        {1.8, .58, .93},
        {2.75, .68, .6},
        {3.3, .78, .22}};
    std::array<MappedPoint, 13> curve;
    for (unsigned i = 0; i < 6; ++i)
        curve[i] = profile[i];
    curve[6] = {3.43, .8, 0};
    for (unsigned i = 0; i < 6; ++i)
        curve[7 + i] = {profile[5 - i][0], profile[5 - i][1], -profile[5 - i][2]};
    const double length = primitives_.sampleCentripetal(curve, 0).length;
    b.add(plastic, primitives_.centripetalTube(curve, .27, 60, 12, {length, 1.7}), bright);
    for (int s : {-1, 1})
        b.add(plastic, b.cylinder(.07, .27, .42, 'x', {-3.56, .5, s * 1.03}), bright);
    std::array<V, 11> lash;
    for (unsigned i = 0; i < 11; ++i) {
        const auto sample = primitives_.sampleCentripetal(curve, .04 + .92 * i / 10);
        const auto p = point(sample.point), t = point(sample.tangent);
        auto ring = primitives_.torus(.276, .016, 5, 14);
        const auto r = core::Mat4::rotation(core::quatFromToRotation({0, 0, 1}, t.f32()));
        SourceGeometryRecipe::transform(
            ring, core::multiply(core::Mat4::translation(p.f32()), r), r);
        b.add(plastic, std::move(ring), grey);
        const auto n = V{p.x - std::min(p.x, 2.2), 0, p.z}.normalized();
        lash[i] = p + n * .2 + V{0, .2, 0};
    }
    for (unsigned i = 0; i + 1 < lash.size(); ++i)
        b.rope(plastic, lash[i], lash[i + 1], .1, .012, 4, 4, cream);
    constexpr double station[] = {-3.4, -2, -.5, 1, 2, 2.8, 3.3},
                     width[] = {.9, .93, .93, .85, .62, .34, .08},
                     sideHeight[] = {.22, .22, .24, .3, .42, .56, .7},
                     keel[] = {-.3, -.32, -.33, -.3, -.15, .15, .62};
    assets::MeshAsset hull;
    hull.vertices.reserve((2 * 6 * 4 + 4) * 3);
    const auto triangle = [&](V a, V c, V d) {
        const auto n = (c - a).cross(d - a), center = (a + c + d) * (1. / 3);
        auto outward = V{0, center.y - .45, center.z};
        if (std::abs(center.x) > 3.39)
            outward = {center.x, 0, 0};
        if (n.dot(outward) < 0)
            std::swap(c, d);
        for (const auto p : {a, c, d}) {
            assets::MeshVertex v;
            v.position[0] = float(p.x);
            v.position[1] = float(p.y);
            v.position[2] = float(p.z);
            hull.vertices.push_back(v);
        }
    };
    for (int side : {-1, 1}) {
        for (unsigned i = 0; i < 6; ++i) {
            const V a{station[i], keel[i], 0}, c{station[i + 1], keel[i + 1], 0},
                d{station[i], sideHeight[i], side * width[i]},
                e{station[i + 1], sideHeight[i + 1], side * width[i + 1]},
                f{station[i], .5 + std::max(0., sideHeight[i] - .22) * .6, side * (width[i] + .1)},
                g{station[i + 1],
                    .5 + std::max(0., sideHeight[i + 1] - .22) * .6,
                    side * (width[i + 1] + .1)};
            triangle(a, c, e);
            triangle(a, e, d);
            triangle(d, e, g);
            triangle(d, g, f);
        }
        triangle({-3.4, keel[0], 0},
            {-3.4, sideHeight[0], side * width[0]},
            {-3.4, .78, side * (width[0] + .1)});
        triangle({-3.4, keel[0], 0}, {-3.4, .78, side * (width[0] + .1)}, {-3.4, .78, 0});
    }
    SourceGeometryFactory::recomputeNormals(hull);
    SourceGeometryFactory::refreshBounds(hull);
    b.add(black, std::move(hull));
    b.add(plastic, b.slab({-3.38, .2, -.86}, {2.1, .26, .86}), grey);
    b.add(plastic, b.slab({2, .26, -.62}, {2.85, .56, .62}, .05), grey);
    b.add(black, b.slab({-3.46, .1, -.92}, {-3.34, .8, .92}, .02));
    b.add(steel, b.rod({3.2, .95, -.12}, {3.2, .95, .12}, .02));
    b.add(steel, b.rod({3.2, .8, 0}, {3.2, .95, 0}, .018));
    b.add(orange, b.slab({.3, .26, -.4}, {1, 1.12, .4}, .05), {1, .9, .85});
    b.add(black, b.beam({.28, 1.14, 0}, {.86, 1.3, 0}, .76, .05));
    auto windscreen = b.slab({-.012, 0, -.42}, {.012, .5, .42});
    transform(windscreen, {.95f, 1.2f, 0}, {0, 0, .42f});
    b.add(glass, std::move(windscreen));
    for (double s : {-.43, .43})
        b.add(steel,
            b.rod({.95, 1.2, s}, {.95 - std::sin(.42) * .52, 1.2 + std::cos(.42) * .52, s}, .016));
    b.add(steel,
        b.rod({.95 - std::sin(.42) * .52, 1.2 + std::cos(.42) * .52, -.43},
            {.95 - std::sin(.42) * .52, 1.2 + std::cos(.42) * .52, .43},
            .016));
    auto wheel = primitives_.torus(.18, .017, 6, 18);
    const auto ry = core::Mat4::rotation(core::Quat::fromAxisAngle({0, 1, 0}, float(pi / 2))),
               rz = core::Mat4::rotation(core::Quat::fromAxisAngle({0, 0, 1}, -.5f));
    SourceGeometryRecipe::transform(wheel, ry, ry);
    SourceGeometryRecipe::transform(wheel, rz, rz);
    transform(wheel, {.2f, 1.12f, -.12f});
    b.add(black, std::move(wheel));
    b.add(steel, b.rod({.2, 1.12, -.12}, {.36, 1.03, -.12}, .02));
    for (double a : {0., 2.1, 4.2})
        b.add(steel,
            b.rod({.2, 1.12, -.12},
                {.2 + std::sin(-.5) * std::cos(a) * -.17,
                    1.12 + std::cos(-.5) * std::cos(a) * .17,
                    -.12 + std::sin(a) * .17},
                .01,
                4));
    b.add(black, b.slab({.34, 1.16, .16}, {.5, 1.34, .3}, .02));
    b.add(steel, b.rod({.42, 1.34, .23}, {.36, 1.48, .23}, .012, 4));
    for (double s : {-.46, .46}) {
        b.add(steel, b.rod({.35, .3, s}, {.35, 1, s}, .02));
        b.add(steel, b.rod({.35, 1, s}, {.95, 1, s}, .02));
    }
    for (double x : {-.75, -1.75}) {
        b.add(orange, b.slab({x - .28, .26, -.2}, {x + .28, .82, .2}, .05), {1, .9, .85});
        b.add(black, b.slab({x - .3, .82, -.22}, {x + .3, .93, .22}, .04));
        b.add(black, b.slab({x - .34, .93, -.2}, {x - .26, 1.2, .2}, .03));
        for (double s : {-.22, .22})
            b.add(steel, b.rod({x + .3, .6, s}, {x + .3, 1.02, 0}, .014, 4));
    }
    b.add(orange, b.slab({-2.9, .26, -.3}, {-2.45, .58, .3}, .04), {1.1, .5, .4});
    for (int s : {-1, 1}) {
        b.add(steel, b.rod({-2.95, .55, s * .9}, {-2.75, 2, s * .55}, .03, 6));
        b.add(steel, b.rod({-2.3, .55, s * .9}, {-2.75, 1.3, s * .7}, .022));
    }
    b.add(steel, b.rod({-2.75, 2, -.55}, {-2.75, 2, .55}, .03, 6));
    b.add(steel, b.slab({-2.88, 2, -.2}, {-2.62, 2.04, .2}));
    b.add(black, b.cylinder(.05, .06, .1, 'y', {-2.75, 2.09, 0}, 8));
    b.add(black, b.rod({-2.75, 2, .42}, {-2.9, 3.7, .46}, .011));
    b.add(black, b.cylinder(.16, .16, .07, 'y', {-2.75, 2.1, -.36}, 10));
    for (double s : {-.36, .36}) {
        b.add(steel, b.slab({-3.6, .42, s - .16}, {-3.44, .78, s + .16}, .02));
        b.add(black, b.slab({-4.1, .78, s - .23}, {-3.48, 1.4, s + .23}, .09));
        b.add(plastic, b.slab({-4.11, 1, s - .235}, {-3.47, 1.05, s + .235}), {1.4, 1.4, 1.4});
        b.add(black, b.slab({-3.92, -.05, s - .085}, {-3.62, .8, s + .085}, .03));
        b.add(black, b.slab({-4.02, -.52, s - .04}, {-3.6, -.05, s + .04}, .015));
        b.add(black, b.cylinder(.07, .03, .42, 'x', {-3.9, -.3, s}, 8));
    }
    for (double x : {-1.8, .4, 1.7}) {
        b.add(orange, b.cylinder(.11, .11, .42, 'y', {x, .42, 1.36}, 10), {1.2, .8, .7});
        b.add(plastic, b.rod({x, .63, 1.36}, {x, .78, 1.12}, .01, 4), cream);
    }
    auto lifering = primitives_.torus(.26, .07, 6, 16);
    transform(lifering, {1.02f, .72f, 0}, {0, float(pi / 2), 0});
    b.add(orange, std::move(lifering), {1.3, .6, .45});
    for (auto& p : prop.parts)
        p.group = 1;
    for (unsigned group : {1u, 2u, 3u, 4u})
        prop.articulations.push_back({group, {}, {}});
    // The two boat strobes are children of hullGrp, sharing its roll/pitch but
    // retaining independent blink phases and independently bound materials.
    for (unsigned i = 0; i < 2; ++i) {
        auto mesh = geometry_.octahedron(i == 0 ? .075 : .074, 0);
        transform(mesh, {-2.75f, 2.2f, 0});
        PropPart p;
        p.group = i + 2;
        p.mesh = std::move(mesh);
        p.material.emission = PropEmission{0xffffff, 1};
        p.material.dynamicEmission = true;
        p.material.vertexColors = true;
        p.castShadow = p.receiveShadow = false;
        p.colors.assign(p.mesh.vertices.size(), {1.2f, 11, 3.2f});
        prop.parts.push_back(std::move(p));
    }
    const auto ropeStart = prop.parts.size();
    b.rope(rope, {3.2, .95, .05}, {4.6, 2.12, 2.3}, .22, .016, 7);
    b.rope(rope, {-3.25, .82, .95}, {-4.6, 2.12, 2.3}, .2, .016, 7);
    for (std::size_t i = ropeStart; i < prop.parts.size(); ++i) {
        prop.parts[i].group = 4;
        prop.parts[i].castShadow = prop.parts[i].receiveShadow = false;
    }
    boat_ = scene_.add(prop, {31.5f, -1.6f, 21}, float(-pi / 2));
    if (lamps_.size() > budget_.lamps || budget_.lamps - lamps_.size() < 2)
        throw core::DiagnosticError("JIMAO-BACKDROP-LAMP-BUDGET");
    lamps_.push_back({boat_, 2, 1.5, 0, .1});
    lamps_.push_back({boat_, 3, 1.5, .2, .08});
    if (bodies_.size() >= budget_.colliders)
        throw core::DiagnosticError("JIMAO-BACKDROP-COLLIDER-BUDGET");
    bodies_.push_back(physics_.addBox(
        {{30.25f, -1.7f, 17.4f}, {32.8f, -.7f, 24.6f}, "rubber", "backdrop", false, false, false}));
}

void SourceBackdrop::birds()
{
    SourceLinearRandom rng(5521);
    for (unsigned i = 0; i < flock_.size(); ++i) {
        auto& b = flock_[i];
        b.center = i % 3 == 0
            ? V{54 + rng.next() * 30, 9 + rng.next() * 14, -4 + rng.next() * 56}
            : V{16 + rng.next() * 26, 33 + rng.next() * 12, -14 + rng.next() * 28};
        b.radius = 9 + rng.next() * 16;
        const double speed = .16 + rng.next() * .16;
        b.speed = speed * (rng.next() > .5 ? 1 : -1);
        b.phase = rng.next() * 6.283;
        b.frequency = 5 + rng.next() * 3;
    }
    birdMesh_.vertices.resize(flock_.size() * 6);
    for (auto& v : birdMesh_.vertices)
        v.normal[1] = 1;
    SourceProp prop;
    prop.articulations.push_back({1, {}, {}});
    PropPart p;
    p.group = 1;
    p.mesh = birdMesh_;
    p.material.unlit = PropUnlit{0xffffff, 1, 1, true, false, false};
    p.material.vertexColors = true;
    p.colors.assign(p.mesh.vertices.size(), {.2f, .21f, .23f});
    p.castShadow = p.receiveShadow = false;
    prop.parts.push_back(std::move(p));
    birds_ = scene_.add(prop);
}

void SourceBackdrop::animateBirds()
{
    constexpr std::array<std::array<double, 4>, 6> local = {{{.15, 0, 0, 0},
        {-.13, 0, 0, 0},
        {-.24, 0, .8, 1},
        {.15, 0, 0, 0},
        {-.24, 0, -.8, 1},
        {-.13, 0, 0, 0}}};
    for (unsigned i = 0; i < flock_.size(); ++i) {
        const auto& b = flock_[i];
        const double a = b.phase + time_ * b.speed, direction = b.speed >= 0 ? 1 : -1;
        const V forward{-std::sin(a) * direction, 0, std::cos(a) * direction},
            right{forward.z, 0, -forward.x};
        const double t = std::clamp((std::sin(time_ * .31 + b.phase * 3) + .2) / .7, 0., 1.),
                     glide = t * t * (3 - 2 * t),
                     flap =
                         std::sin(time_ * b.frequency + b.phase * 7) * (.12 + (.55 - .12) * glide)
            + .18;
        const V center = b.center
            + V{std::cos(a) * b.radius,
                std::sin(a * .7 + b.phase) * 2.2 + std::sin(time_ * .23 + b.phase) * 1.5,
                std::sin(a) * b.radius};
        for (unsigned j = 0; j < 6; ++j) {
            const auto& p = local[j];
            const double y = p[1] + p[3] * flap * std::abs(p[2]),
                         z = p[2] * (1 + (.86 - 1) * p[3] * std::abs(flap));
            const auto world =
                center + forward * p[0] + right * z + V{0, y - .3 * direction * z, 0};
            auto& v = birdMesh_.vertices[i * 6 + j];
            v.position[0] = float(world.x);
            v.position[1] = float(world.y);
            v.position[2] = float(world.z);
        }
    }
    scene_.deform(birds_, 1, birdMesh_.vertices);
}
} // namespace arp::jimao::native
