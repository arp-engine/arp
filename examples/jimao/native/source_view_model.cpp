#include "source_view_model.h"

#include "assets/mesh/polygon_triangulator.h"
#include "core/diagnostics/diagnostic_error.h"
#include "source_frame.h"

#include <algorithm>
#include <cmath>

namespace arp::jimao::native {
namespace {
constexpr double pi = 3.14159265358979323846;

struct Mark {
    std::string_view name, text;
    std::array<double, 3> font;
    std::array<double, 4> color;
    std::array<double, 4> rect;
    bool center = false;
};

constexpr std::array<double, 4> ink = {196, 198, 194, .92};
constexpr Mark marks[] = {{"model", "PAC-9", {700, 78, 3}, ink, {8, 8, 330, 84}},
    {"maker", "几猫兵工厂 · 港区装备", {600, 30, 4}, ink, {8, 100, 560, 40}},
    {"cal", "CAL 5.8×40   SN PA-004217", {500, 27, 5}, ink, {8, 146, 560, 40}},
    {"prop", "港务局装备 · 四号泊位武器库", {600, 28, 4}, ink, {8, 192, 700, 40}},
    {"safe", "S", {700, 30, 4}, ink, {8, 240, 90, 34}, true},
    {"semi", "1", {700, 30, 4}, ink, {110, 240, 90, 34}, true},
    {"auto", "A", {700, 30, 4}, {205, 60, 40, .95}, {212, 240, 90, 34}, true},
    {"rack", "B4-07", {800, 104, 3}, {214, 206, 170, .9}, {8, 290, 300, 110}, true},
    {"warn", "", {0, 0, 0}, ink, {330, 290, 420, 110}},
    {"optic", "HX-2 反射瞄具", {700, 44, 4}, ink, {580, 8, 300, 60}, true},
    {"light", "900 LM  IPX8", {600, 40, 4}, ink, {580, 76, 300, 60}, true},
    {"dots", "", {0, 0, 0}, ink, {320, 240, 60, 34}},
    {"r2", "T2", {600, 30, 5}, {190, 192, 188, .85}, {8, 420, 56, 40}, true},
    {"r4", "T4", {600, 30, 5}, {190, 192, 188, .85}, {72, 420, 56, 40}, true},
    {"r6", "T6", {600, 30, 5}, {190, 192, 188, .85}, {136, 420, 56, 40}, true},
    {"r8", "T8", {600, 30, 5}, {190, 192, 188, .85}, {200, 420, 56, 40}, true},
    {"r10", "T10", {600, 30, 5}, {190, 192, 188, .85}, {264, 420, 56, 40}, true},
    {"r12", "T12", {600, 30, 5}, {190, 192, 188, .85}, {328, 420, 56, 40}, true}};

unsigned atlas(SourceSceneBuilder& scene, CanvasBudget budget)
{
    BrowserSourceCanvas canvas(CanvasExtent{1024, 512}, budget);
    canvas.draw(CanvasOp::TextBaseline, {}, "middle");
    for (const auto& m : marks)
        if (!m.text.empty()) {
            canvas.draw(CanvasOp::Font, {m.font[0], m.font[1], m.font[2]});
            canvas.draw(CanvasOp::FillStyle, {m.color[0], m.color[1], m.color[2], m.color[3]});
            canvas.draw(CanvasOp::TextAlign, {}, m.center ? "center" : "left");
            canvas.draw(CanvasOp::FillText,
                {m.center ? m.rect[0] + m.rect[2] / 2 : m.rect[0] + 2,
                    m.rect[1] + m.rect[3] / 2 + 1,
                    m.rect[2] - 4},
                m.text);
        }
    canvas.draw(CanvasOp::FillStyle, {ink[0], ink[1], ink[2], ink[3]});
    canvas.draw(CanvasOp::TextAlign, {}, "left");
    canvas.draw(CanvasOp::Font, {600, 24, 4});
    constexpr std::string_view warnings[] = {
        "警告：存放前必须清空弹膛", "仅限授权突击队员使用", "港务安全规程 44/7"};
    for (unsigned i = 0; i < 3; ++i)
        canvas.draw(CanvasOp::FillText, {332, 310. + i * 34}, warnings[i]);
    canvas.draw(CanvasOp::Begin);
    canvas.draw(CanvasOp::Arc, {332, 257, 7, 0, 7, 0});
    canvas.draw(CanvasOp::Fill);
    canvas.draw(CanvasOp::FillStyle, {205, 60, 40, .95});
    canvas.draw(CanvasOp::Begin);
    canvas.draw(CanvasOp::Arc, {360, 257, 7, 0, 7, 0});
    canvas.draw(CanvasOp::Fill);
    canvas.draw(CanvasOp::Composite, {}, "destination-out");
    std::uint32_t seed = 7;
    const auto random = [&]() {
        seed = std::uint32_t(std::uint64_t(seed) * 16807 % 2147483647);
        return seed / 2147483647.;
    };
    for (unsigned i = 0; i < 2600; ++i) {
        const double alpha = .25 + random() * .6;
        canvas.draw(CanvasOp::FillStyle, {0, 0, 0, alpha});
        const double size = random() < .9 ? 1 + random() * 1.5 : 2 + random() * 5;
        const double x = random() * 1024, y = random() * 512, height = size * (.4 + random());
        canvas.draw(CanvasOp::FillRect, {x, y, size, height});
    }
    auto material = SourceMaterialFactory::decal(.62);
    material.pipelineState |= 2u | (1u << 22);
    return scene.imageMaterial({1024, 512}, canvas.pixels(), material);
}

SourceColoredGeometry markings(GeometryBudget budget)
{
    struct Placement {
        std::string_view name;
        double x, y, z, h;
        char face;
    };

    constexpr Placement placements[] = {{"model", -.0168, -.0315, .064, .0095, 'L'},
        {"maker", -.0168, -.042, .064, .003, 'L'},
        {"cal", -.0168, -.0465, .064, .0028, 'L'},
        {"prop", -.0168, -.071, .066, .0026, 'L'},
        {"auto", -.0168, -.027, -.0335, .0036, 'L'},
        {"semi", -.0168, -.0262, -.049, .0036, 'L'},
        {"safe", -.0168, -.0362, -.062, .0036, 'L'},
        {"rack", -.0168, -.004, -.205, .02, 'L'},
        {"warn", -.0181, -.01, .03, .0062, 'L'},
        {"optic", -.0195, .0735, .021, .0024, 'L'},
        {"model", .0168, -.0315, .068, .0095, 'R'},
        {"warn", .0168, -.066, .066, .0075, 'R'},
        {"rack", .0168, -.004, -.205, .02, 'R'},
        {"auto", .0168, -.027, -.0335, .0036, 'R'},
        {"safe", .0168, -.0362, -.062, .0036, 'R'},
        {"optic", .0195, .0735, .021, .0024, 'R'},
        {"cal", .0181, .0245, -.055, .0026, 'R'},
        {"r2", 0, .04365, -.0816, .003, 'T'},
        {"r4", 0, .04365, -.0616, .003, 'T'},
        {"r6", 0, .04365, .0584, .003, 'T'},
        {"r8", 0, .04365, .0784, .003, 'T'},
        {"r10", 0, .04365, .0984, .003, 'T'},
        {"r12", 0, .04365, .1184, .003, 'T'}};
    SourceColoredGeometry result;
    for (const auto& p : placements) {
        const auto found = std::find_if(std::begin(marks), std::end(marks), [&](const auto& m) {
            return m.name == p.name;
        });
        if (found == std::end(marks))
            throw core::DiagnosticError("JIMAO-WEAPON-MARKING-BINDING");
        const auto& r = found->rect;
        const double width = p.h * r[2] / r[3];
        MappedPoint positions[4];
        const auto x = p.x, y = p.y, z = p.z, h = p.h;
        if (p.face == 'L') {
            positions[0] = {x, y - h / 2, -(z + width / 2)};
            positions[1] = {x, y - h / 2, -(z - width / 2)};
            positions[2] = {x, y + h / 2, -(z - width / 2)};
            positions[3] = {x, y + h / 2, -(z + width / 2)};
        } else if (p.face == 'R') {
            positions[0] = {x, y - h / 2, -(z - width / 2)};
            positions[1] = {x, y - h / 2, -(z + width / 2)};
            positions[2] = {x, y + h / 2, -(z + width / 2)};
            positions[3] = {x, y + h / 2, -(z - width / 2)};
        } else {
            positions[0] = {x - width / 2, y, -(z - h / 2)};
            positions[1] = {x + width / 2, y, -(z - h / 2)};
            positions[2] = {x + width / 2, y, -(z + h / 2)};
            positions[3] = {x - width / 2, y, -(z + h / 2)};
        }
        const ProfilePoint uv[] = {{r[0] / 1024, 1 - (r[1] + r[3]) / 512},
            {(r[0] + r[2]) / 1024, 1 - (r[1] + r[3]) / 512},
            {(r[0] + r[2]) / 1024, 1 - r[1] / 512},
            {r[0] / 1024, 1 - r[1] / 512}};
        const std::uint32_t indices[] = {0, 1, 2, 0, 2, 3};
        SourceColoredGeometry part;
        part.mesh = SourceGeometryFactory(budget).indexedSurface(positions, uv, indices);
        for (auto& v : part.mesh.vertices) {
            v.normal[0] = p.face == 'L' ? -1.f : p.face == 'R' ? 1.f : 0.f;
            v.normal[1] = p.face == 'T' ? 1.f : 0.f;
            v.normal[2] = 0;
        }
        part.colors.resize(part.mesh.vertices.size(), {1, 1, 1});
        SourceModelGeometry::append(result, part, budget);
    }
    return result;
}

SourceColoredGeometry sight(GeometryBudget budget)
{
    constexpr ProfilePoint window[] = {
        {-.016, .057}, {.016, .057}, {.016, .0772}, {.0122, .081}, {-.0122, .081}, {-.016, .0772}};
    assets::PolygonRing ring{&core::defaultCpuMemoryResource()};
    core::pmr::Vector<MappedPoint> positions{&core::defaultCpuMemoryResource()};
    core::pmr::Vector<ProfilePoint> uv{&core::defaultCpuMemoryResource()};
    for (const auto& p : window) {
        const double x = p[0] * 1.01, y = (p[1] - .069) * 1.01 + .069;
        ring.push_back({x, y});
        positions.push_back({x, y, -.031});
        uv.push_back(
            {(x + .016 * 1.01) / (.032 * 1.01), (y - (.057 - .069) * 1.01 - .069) / (.024 * 1.01)});
    }
    const auto indices = assets::PolygonTriangulator::triangulate(
        std::span<const assets::PolygonRing>(&ring, 1), {budget.vertices, budget.indices});
    SourceColoredGeometry result;
    result.mesh = SourceGeometryFactory(budget).indexedSurface(positions, uv, indices);
    const auto normal = core::normalize(core::Vec3{0, -.1f, 1});
    for (auto& v : result.mesh.vertices) {
        v.normal[0] = normal.x;
        v.normal[1] = normal.y;
        v.normal[2] = normal.z;
    }
    result.colors.resize(result.mesh.vertices.size(), {1, 1, 1});
    return result;
}

PropPart flashGeometry(GeometryBudget budget)
{
    PropPart part;
    part.view = true;
    part.castShadow = part.receiveShadow = false;
    const auto quad = [&](MappedPoint a, MappedPoint b, MappedPoint c, MappedPoint d, float type) {
        const MappedPoint p[] = {a, b, c, d};
        constexpr ProfilePoint uv[] = {{0, 0}, {1, 0}, {1, 1}, {0, 1}};
        constexpr std::uint32_t indices[] = {0, 1, 2, 0, 2, 3};
        const auto mesh = SourceGeometryFactory(budget).indexedSurface(p, uv, indices);
        const auto begin = unsigned(part.mesh.vertices.size());
        for (const auto& v : mesh.vertices) {
            part.mesh.vertices.push_back(v);
            part.colors.push_back({1, 1, 1});
            part.effectTypes.push_back(type);
        }
        for (auto i : mesh.indices)
            part.mesh.indices.push_back(begin + i);
    };
    quad({-.13, -.13, -.03}, {.13, -.13, -.03}, {.13, .13, -.03}, {-.13, .13, -.03}, 0);
    quad({-.13 * .7, -.13 * .7, -.09},
        {.13 * .7, -.13 * .7, -.09},
        {.13 * .7, .13 * .7, -.09},
        {-.13 * .7, .13 * .7, -.09},
        0);
    quad({-.065, 0, .01}, {.065, 0, .01}, {.065, 0, -.34}, {-.065, 0, -.34}, 1);
    quad({0, -.065, .01}, {0, .065, .01}, {0, .065, -.34}, {0, -.065, -.34}, 1);
    quad({-.17, -.05, .035}, {.17, -.05, .035}, {.17, .05, .035}, {-.17, .05, .035}, 2);
    quad({-.17, 0, .085}, {.17, 0, .085}, {.17, 0, -.015}, {-.17, 0, -.015}, 2);
    quad({-.05, -.05, -.01}, {.05, -.05, -.01}, {.05, .05, -.01}, {-.05, .05, -.01}, 3);
    quad({-.03, -.03, .02}, {.03, -.03, .02}, {.03, .03, .02}, {-.03, .03, .02}, 4);
    SourceGeometryFactory::refreshBounds(part.mesh);
    return part;
}

core::Quat xyz(double x, double y, double z)
{
    return SourceGeometryRecipe::rotation({float(x), float(y), float(z)});
}

core::Vec3 direction(core::Quat q, core::Vec3 p, bool mirror = false)
{
    p = core::rotate(core::conjugate(q), core::normalize(p));
    if (mirror)
        p.x = -p.x;
    return p;
}
} // namespace

SourceViewModel::SourceViewModel(SourceSceneBuilder& scene,
    const SourceWeaponGeometry& weapon,
    GeometryBudget budget,
    CanvasBudget canvas)
    : scene_(scene)
{
    SourceProp prop;
    prop.name = "viewmodel-pac9";
    for (unsigned group = Receiver; group <= Markings; ++group)
        prop.articulations.push_back({group, {}, {}});
    const auto add =
        [&](const SourceColoredGeometry& geometry, PropMaterialBinding material, unsigned group) {
            PropPart part;
            part.material = std::move(material);
            part.mesh = geometry.mesh;
            part.colors = geometry.colors;
            part.group = group;
            part.view = true;
            part.castShadow = false;
            prop.parts.push_back(std::move(part));
        };
    const auto surface = [](SourceModelSurface s) {
        PropMaterialBinding b;
        b.vertexColors = true;
        b.modelSurface = s;
        return b;
    };
    const auto fabric = []() {
        PropMaterialBinding b;
        b.name = "glove_fabric";
        b.vertexColors = b.triplanar = true;
        b.textureScale = 3;
        return b;
    };
    const auto metal = surface({{.016, .016, .0165}, .5, .7, 1});
    add(weapon.mesh(SourceWeaponMesh::Anodised),
        surface({{.0085, .009, .0105}, .4, .45, 0}),
        Receiver);
    add(weapon.mesh(SourceWeaponMesh::Phosphate), metal, Receiver);
    add(weapon.mesh(SourceWeaponMesh::Polymer),
        surface({{.0125, .0128, .0135}, .62, 0, 2}),
        Receiver);
    add(weapon.mesh(SourceWeaponMesh::Matte), surface({{1, 1, 1}, .92, 0, -1}), Receiver);
    add(weapon.mesh(SourceWeaponMesh::Bolt), metal, Bolt);
    add(weapon.mesh(SourceWeaponMesh::Magazine), surface({{.105, .08, .05}, .62, 0, 2}), Magazine);
    PropMaterialBinding brass;
    brass.name = "brass";
    brass.vertexColors = brass.triplanar = true;
    brass.textureScale = 4;
    add(weapon.mesh(SourceWeaponMesh::Round), brass, Round);
    const auto rightRotation = xyz(-.24, 0, 0) * xyz(0, 0, -pi / 2);
    right_ = {{0, -.1f, .073f}, rightRotation};
    right_.position = right_.position - core::rotate(rightRotation, {.006f, -.031f, -.085f});
    SourceGlovePose r;
    r.fingers = {{{0, 0, 0, 0}, {.62, 1.72, .8, 0}, {.68, 1.7, .8, -.03}, {.74, 1.66, .8, -.09}}};
    r.indexPoses = std::array<std::array<double, 4>, 2>{{{.1, .16, .1, .05}, {.46, 1.15, .5, 0}}};
    r.thumb = {direction(rightRotation, {-.85f, .05f, -.5f}),
        direction(rightRotation, {-.6f, -.05f, -.8f}),
        direction(rightRotation, {-.05f, -.2f, -.97f})};
    r.forearm = direction(rightRotation, {.27f, -.44f, .86f});
    r.sleeve = .34;
    auto glove = SourceGloveFactory(budget).build(r);
    if (!glove.index)
        throw core::DiagnosticError("JIMAO-VIEW-INDEX-CONTRACT");
    add(glove.fabric, fabric(), RightHand);
    add((*glove.index)[0], fabric(), Index);
    SourceGlovePose l;
    l.mirror = true;
    l.sleeve = .34;
    l.fingers = {{{1.27, 1.42, .75, .02},
        {1.3, 1.45, .75, 0},
        {1.3, 1.45, .75, -.02},
        {1.33, 1.45, .75, -.05}}};
    const auto leftRotation = xyz(0, 0, pi / 2) * xyz(.06, 0, 0);
    l.thumb = {direction(leftRotation, {0, .25f, -.97f}, true),
        direction(leftRotation, {.05f, .1f, -.99f}, true),
        direction(leftRotation, {0, 0, -1}, true)};
    l.forearm = direction(leftRotation, {-.5f, -.35f, .79f}, true);
    add(SourceGloveFactory(budget).build(l).fabric, fabric(), LeftHand);
    PropMaterialBinding lettering;
    lettering.sceneMaterial = atlas(scene, canvas);
    add(markings(budget), lettering, Markings);
    PropEffect lens;
    lens.profile = SourceEffectProfile::Sight;
    lens.premultiplied = true;
    const auto sun = SourceFrameBuilder::sunDirection();
    lens.uniforms[16] = sun.x;
    lens.uniforms[17] = sun.y;
    lens.uniforms[18] = sun.z;
    lens.uniforms[20] = 1;
    lens.uniforms[21] = .72f;
    lens.uniforms[22] = .42f;
    lens.uniforms[28] = 7;
    lens.uniforms[32] = .055f;
    lens.uniforms[33] = .085f;
    lens.uniforms[34] = .13f;
    lens.uniforms[36] = .16f;
    lens.uniforms[37] = .22f;
    lens.uniforms[38] = .3f;
    PropMaterialBinding glass;
    glass.effect = lens;
    add(sight(budget), glass, Sight);
    flash_.profile = SourceEffectProfile::Muzzle;
    flash_.additive = true;
    flash_.uniforms[31] = 1;
    auto flash = flashGeometry(budget);
    flash.group = Flash;
    flash.material.effect = flash_;
    prop.parts.push_back(std::move(flash));
    instance_ = scene.add(prop);
    scene.morphTarget(instance_, Index, (*glove.index)[1].mesh);
    scene.visible(instance_, Flash, false);
}

void SourceViewModel::update(
    const WeaponAnimation& animation, const PlayerCameraState& camera, bool visible)
{
    const auto root = camera.rotation * animation.root.rotation;
    scene_.relocate(
        instance_, camera.eye + core::rotate(camera.rotation, animation.root.position), root);
    scene_.visible(instance_, visible);
    scene_.pose(instance_, Receiver, {});
    scene_.pose(instance_, Markings, {});
    scene_.pose(instance_, Sight, {});
    scene_.pose(instance_, Bolt, {}, {0, 0, float(animation.bolt)});
    scene_.pose(instance_, Magazine, animation.magazine.rotation, animation.magazine.position);
    scene_.pose(instance_, Round, animation.magazine.rotation, animation.magazine.position);
    scene_.visible(instance_, Magazine, animation.magazineVisible);
    scene_.visible(instance_, Round, animation.magazineVisible && animation.roundVisible);
    scene_.pose(instance_, RightHand, right_.rotation, right_.position);
    scene_.pose(instance_, Index, right_.rotation, right_.position);
    if (std::abs(animation.finger - lastFinger_) >= .004) {
        scene_.morph(instance_, Index, animation.finger);
        lastFinger_ = animation.finger;
    }
    scene_.pose(instance_, LeftHand, animation.leftHand.rotation, animation.leftHand.position);
    scene_.visible(instance_, Flash, animation.flashVisible);
    if (animation.flashVisible) {
        scene_.pose(
            instance_, Flash, xyz(0, 0, animation.flashRoll), {0, 0, -.531f}, animation.flashScale);
        flash_.uniforms[28] = float(animation.flashSeed);
        flash_.uniforms[29] = float(animation.flashIntensity);
        flash_.uniforms[30] = float(animation.flashHeat);
        flash_.uniforms[31] = float(animation.flashJet);
        scene_.effect(instance_, Flash, flash_);
    }
}
} // namespace arp::jimao::native
