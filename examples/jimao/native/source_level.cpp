#include "source_level.h"

#include "core/diagnostics/diagnostic_error.h"
#include "source_geometry_recipe.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <limits>

namespace arp::jimao::native {
namespace {
using Y = core::YamlContract;
constexpr double pi = 3.14159265358979323846;

void require(bool value, const char* diagnostic)
{
    if (!value)
        throw core::DiagnosticError(diagnostic);
}

std::string_view text(const Y::Node& n)
{
    require(n.is_string(), "JIMAO-LEVEL-STRING");
    const auto& v = n.get_value_ref<const Y::Node::string_type&>();
    return {v.data(), v.size()};
}

std::string_view text(const Y::Node& n, const char* key)
{
    return text(Y::required(n, key));
}

double number(const Y::Node& n, const char* key, double value)
{
    return n.contains(key) ? Y::number(n, key) : value;
}

bool flag(const Y::Node& n, const char* key, bool value = false)
{
    return n.contains(key) ? Y::boolean(n, key) : value;
}

core::Vec3 vector(const Y::Node& n)
{
    require(n.is_sequence() && n.size() == 3, "JIMAO-LEVEL-VECTOR");
    return {float(Y::number(n[0])), float(Y::number(n[1])), float(Y::number(n[2]))};
}

core::Vec3 vector(const Y::Node& n, const char* key)
{
    return vector(Y::required(n, key));
}

core::Quat rotation(core::Vec3 r)
{
    return core::Quat::fromAxisAngle({1, 0, 0}, r.x) * core::Quat::fromAxisAngle({0, 1, 0}, r.y)
        * core::Quat::fromAxisAngle({0, 0, 1}, r.z);
}

PropSides sides(std::string_view value)
{
    if (value == "both")
        return PropSides::Both;
    if (value == "left")
        return PropSides::Left;
    if (value == "right")
        return PropSides::Right;
    if (value == "none")
        return PropSides::None;
    throw core::DiagnosticError("JIMAO-LEVEL-PROP-SIDES");
}

void bake(assets::MeshAsset& mesh, const core::Mat4& matrix, const core::Mat4& normals)
{
    for (auto& v : mesh.vertices) {
        const auto p = core::transformPoint(matrix, {v.position[0], v.position[1], v.position[2]}),
                   n = core::normalize(
                       core::transformVector(normals, {v.normal[0], v.normal[1], v.normal[2]}));
        v.position[0] = p.x;
        v.position[1] = p.y;
        v.position[2] = p.z;
        v.normal[0] = n.x;
        v.normal[1] = n.y;
        v.normal[2] = n.z;
    }
    SourceGeometryFactory::refreshBounds(mesh);
}
} // namespace

SourceLevelCatalog::SourceLevelCatalog(std::string_view yaml, SourceLevelBudget budget)
    : budget_(budget), geometry_(budget.geometry), props_(budget.geometry, budget.parts)
{
    require(yaml.size() <= budget.yamlBytes, "JIMAO-LEVEL-YAML-BUDGET");
    try {
        document_ = Y::parseSingleDocument(yaml);
        Y::onlyKeys(document_,
            {"type",
                "contractVersion",
                "sourceSha256",
                "sourceProgramSha256",
                "runtimeGeneration",
                "containsGeneratedVertices",
                "containsGeneratedPixels",
                "nodes",
                "colliders",
                "metalRects",
                "stacks",
                "lights",
                "skylights",
                "metadata",
                "physicsPolicy"});
        require(text(document_, "type") == "JimaoLevelRecipes"
                && Y::uint32(document_, "contractVersion") == 1
                && text(document_, "sourceSha256")
                    == "9e55b5200b088adaf8e1152da04efc0d3b25e236e6baf2dee96f81e23e084966"
                && text(document_, "runtimeGeneration") == "C++/Slang"
                && !Y::boolean(document_, "containsGeneratedVertices")
                && !Y::boolean(document_, "containsGeneratedPixels"),
            "JIMAO-LEVEL-RECIPE-CONTRACT");
        const auto& nodes = Y::sequence(document_, "nodes");
        require(!nodes.empty() && nodes.size() <= budget.nodes, "JIMAO-LEVEL-NODE-BUDGET");
        transforms_.reserve(nodes.size());
        for (std::size_t i = 0; i < nodes.size(); ++i) {
            const auto& n = nodes[i];
            Y::onlyKeys(n,
                {"parent",
                    "position",
                    "rotation",
                    "scale",
                    "articulated",
                    "geometry",
                    "material",
                    "prop",
                    "label",
                    "cast",
                    "receive",
                    "direction"});
            const int parent = Y::int32(n, "parent");
            require(
                parent >= -1 && (parent < 0 || std::size_t(parent) < i), "JIMAO-LEVEL-HIERARCHY");
            const auto scale = vector(n, "scale");
            require(scale.x > 0 && scale.y > 0 && scale.z > 0, "JIMAO-LEVEL-SCALE");
            const auto q = n.contains("direction")
                ? core::quatFromToRotation({0, 1, 0}, vector(n, "direction"))
                : rotation(vector(n, "rotation"));
            const auto r = core::Mat4::rotation(q),
                       local = core::multiply(core::Mat4::translation(vector(n, "position")),
                           core::multiply(r, core::Mat4::scale(scale))),
                       normal = core::multiply(
                           r, core::Mat4::scale({1 / scale.x, 1 / scale.y, 1 / scale.z}));
            transforms_.push_back(
                {parent < 0 ? local : core::multiply(transforms_[parent].world, local),
                    parent < 0 ? normal : core::multiply(transforms_[parent].normal, normal)});
        }
        metadata();
    } catch (const core::YamlContractError&) {
        throw core::DiagnosticError("JIMAO-LEVEL-RECIPE-YAML");
    }
}

std::size_t SourceLevelCatalog::nodeCount() const
{
    return transforms_.size();
}

SourceLevelCatalog::Transform SourceLevelCatalog::transform(std::size_t i) const
{
    return transforms_[i];
}

void SourceLevelCatalog::metadata()
{
    const auto& m = Y::required(document_, "metadata");
    Y::onlyKeys(m,
        {"start",
            "objectives",
            "spawns",
            "zones",
            "interiors",
            "cinematic",
            "cover",
            "extraction"});
    const auto& start = Y::required(m, "start");
    mission_.playerStart = vector(start, "pos");
    mission_.playerYaw = float(Y::number(start, "yaw"));
    const auto& extraction = Y::required(m, "extraction");
    mission_.extraction = vector(extraction, "position");
    mission_.extractionRadius = float(Y::number(extraction, "radius"));
    const auto& objectives = Y::sequence(m, "objectives");
    require(objectives.size() == 3, "JIMAO-LEVEL-OBJECTIVES");
    for (const auto& n : objectives) {
        MissionObjective o;
        o.id = text(n, "id");
        o.label = text(n, "label");
        o.position = vector(n, "pos");
        o.shortName = o.id == "relay_a" ? "甲号中继"
            : o.id == "relay_b"         ? "乙号中继"
            : o.id == "relay_c"         ? "丙号中继"
                                        : "";
        require(!o.shortName.empty(), "JIMAO-LEVEL-OBJECTIVE-ID");
        mission_.objectives.push_back(std::move(o));
    }
    for (const auto& n : Y::sequence(m, "spawns")) {
        const auto type = text(n, "type");
        require(type == "ground" || type == "air", "JIMAO-LEVEL-SPAWN-KIND");
        mission_.spawns.push_back(
            {type == "air" ? EnemyKind::Gull : EnemyKind::Hound, vector(n, "pos")});
    }
    for (const auto& n : Y::sequence(m, "cinematic"))
        mission_.cinematic.push_back({vector(n, "pos"), vector(n, "look")});
    for (const auto& n : Y::sequence(m, "cover"))
        cover_.push_back(vector(n));
    for (const auto& n : Y::sequence(document_, "metalRects")) {
        require(n.size() == 4, "JIMAO-LEVEL-METAL-RECT");
        metal_.push_back({Y::number(n[0]), Y::number(n[1]), Y::number(n[2]), Y::number(n[3])});
    }
    for (const auto& n : Y::sequence(document_, "lights"))
        lights_.push_back({vector(n, "position"),
            Y::uint32(n, "color"),
            Y::number(n, "intensity"),
            Y::number(n, "distance"),
            Y::number(n, "decay")});
    for (const auto& n : Y::sequence(document_, "skylights"))
        skylights_.push_back({Y::number(n, "x"),
            Y::number(n, "y"),
            Y::number(n, "z"),
            Y::number(n, "w"),
            Y::number(n, "d")});
    for (const auto& n : Y::sequence(m, "interiors")) {
        Y::onlyKeys(n, {"min", "max"});
        const auto lo = vector(n, "min"), hi = vector(n, "max");
        require(lo.x < hi.x && lo.y < hi.y && lo.z < hi.z, "JIMAO-LEVEL-INTERIOR-BOUNDS");
        interiors_.push_back({lo, hi});
    }
    for (const auto& n : Y::sequence(m, "zones")) {
        Y::onlyKeys(n, {"name", "min", "max"});
        const auto a = Y::floatArray<2>(n, "min"), b = Y::floatArray<2>(n, "max");
        require(a[0] < b[0] && a[1] < b[1], "JIMAO-LEVEL-ZONE-BOUNDS");
        SourceLevelZone zone;
        zone.name = Y::text(n, "name");
        zone.minimum = {a[0], a[1]};
        zone.maximum = {b[0], b[1]};
        zones_.push_back(std::move(zone));
    }
    bodies_.reserve(budget_.colliders);
    relays_.reserve(3);
}

SourcePropOptions SourceLevelCatalog::options(const Y::Node& n) const
{
    Y::onlyKeys(n,
        {"seed",
            "stripe",
            "rails",
            "posts",
            "lean",
            "count",
            "lying",
            "courses",
            "broken",
            "label",
            "code",
            "color",
            "open",
            "doors",
            "wear",
            "sign",
            "text",
            "on",
            "openness",
            "flip",
            "forksUp",
            "number",
            "id"});
    SourcePropOptions o;
    o.seedSpecified = n.contains("seed");
    if (o.seedSpecified)
        o.seed = Y::int32(n, "seed");
    o.stripe = flag(n, "stripe");
    if (n.contains("rails"))
        o.rails = sides(text(n, "rails"));
    if (n.contains("posts"))
        o.posts = sides(text(n, "posts"));
    o.forwardLean = n.contains("lean")
        && (n["lean"].is_boolean() ? Y::boolean(n, "lean") : Y::number(n, "lean") != 0);
    o.count = n.contains("count") ? Y::int32(n, "count") : 0;
    o.lying = flag(n, "lying");
    o.courses = n.contains("courses") ? Y::int32(n, "courses") : 0;
    o.broken = flag(n, "broken");
    if (n.contains("label"))
        o.label = text(n, "label");
    if (n.contains("code"))
        o.code = text(n, "code");
    if (n.contains("color"))
        o.color = text(n, "color");
    o.open = flag(n, "open");
    o.doors = number(n, "doors", 0);
    o.wear = number(n, "wear", .5);
    if (n.contains("sign"))
        o.sign = text(n, "sign");
    if (n.contains("text"))
        o.text = text(n, "text");
    o.on = flag(n, "on", true);
    o.openness = number(n, "openness", 0);
    o.flip = flag(n, "flip");
    o.forksUp = number(n, "forksUp", 0);
    if (n.contains("number"))
        o.number = text(n, "number");
    if (n.contains("id"))
        o.id = text(n, "id");
    return o;
}

PropMaterialBinding SourceLevelCatalog::material(const Y::Node& n) const
{
    Y::onlyKeys(n,
        {"name",
            "interior",
            "vertexColors",
            "doubleSide",
            "color",
            "triplanar",
            "scale",
            "emission"});
    PropMaterialBinding result;
    if (n.contains("emission")) {
        const auto& e = Y::required(n, "emission");
        result.emission = PropEmission{Y::uint32(e, "color"), Y::number(e, "gain")};
    } else
        result.name = SourceMaterialFactory::definition(text(n, "name")).name;
    result.vertexColors = flag(n, "vertexColors");
    result.doubleSide = flag(n, "doubleSide");
    result.interior = flag(n, "interior");
    result.triplanar = flag(n, "triplanar");
    result.textureScale = number(n, "scale", 1);
    if (n.contains("color"))
        result.color = Y::uint32(n, "color");
    return result;
}

assets::MeshAsset SourceLevelCatalog::geometry(const Y::Node& n) const
{
    return SourceGeometryRecipe(budget_.geometry).build(n);
}

void SourceLevelCatalog::addBody(EnginePhysics& world, const ColliderDefinition& collider)
{
    require(bodies_.size() < budget_.colliders, "JIMAO-LEVEL-COLLIDER-BUDGET");
    bodies_.push_back(world.addBox(collider));
}

void SourceLevelCatalog::physics(
    EnginePhysics& world, const SourceProp& prop, core::Vec3 p, float yaw, const Y::Node* flags)
{
    const bool diagonal = std::abs(std::sin(2 * double(yaw))) > .2;
    const auto matrix = core::multiply(core::Mat4::translation(p),
        core::Mat4::rotation(core::Quat::fromAxisAngle({0, 1, 0}, yaw)));
    for (const auto& input : prop.colliders) {
        const auto extent = input.maximum - input.minimum;
        const unsigned axis = extent.x >= extent.z ? 0 : 2;
        const double length = std::max(extent.x, extent.z),
                     narrow = std::max(.25f, std::min(extent.x, extent.z));
        const unsigned slices =
            diagonal ? unsigned(std::clamp(std::floor(length / narrow + .5), 1., 10.)) : 1;
        for (unsigned slice = 0; slice < slices; ++slice) {
            auto c = input;
            auto lo = input.minimum, hi = input.maximum;
            if (slices > 1) {
                if (axis == 0) {
                    lo.x = input.minimum.x + float(length * slice / slices);
                    hi.x = input.minimum.x + float(length * (slice + 1) / slices);
                } else {
                    lo.z = input.minimum.z + float(length * slice / slices);
                    hi.z = input.minimum.z + float(length * (slice + 1) / slices);
                }
            }
            c.minimum = {std::numeric_limits<float>::max(),
                std::numeric_limits<float>::max(),
                std::numeric_limits<float>::max()};
            c.maximum = core::scale(c.minimum, -1);
            for (unsigned corner = 0; corner < 8; ++corner) {
                const auto v = core::transformPoint(matrix,
                    {corner & 1 ? hi.x : lo.x, corner & 2 ? hi.y : lo.y, corner & 4 ? hi.z : lo.z});
                c.minimum = {std::min(c.minimum.x, v.x),
                    std::min(c.minimum.y, v.y),
                    std::min(c.minimum.z, v.z)};
                c.maximum = {std::max(c.maximum.x, v.x),
                    std::max(c.maximum.y, v.y),
                    std::max(c.maximum.z, v.z)};
            }
            if (c.maximum.y - c.minimum.y < .2f && c.maximum.y < .3f)
                continue;
            if (diagonal) {
                const float x = (c.maximum.x - c.minimum.x) * .07f,
                            z = (c.maximum.z - c.minimum.z) * .07f;
                c.minimum.x += x;
                c.maximum.x -= x;
                c.minimum.z += z;
                c.maximum.z -= z;
            }
            if (flags && flags->contains("colOpts")) {
                const auto& o = (*flags)["colOpts"];
                Y::onlyKeys(o, {"surface", "tag", "noNav", "bulletOnly", "playerOnly"});
                if (o.contains("surface"))
                    c.surface = text(o, "surface");
                if (o.contains("tag"))
                    c.tag = text(o, "tag");
                c.noNavigation = flag(o, "noNav", c.noNavigation);
                c.bulletOnly = flag(o, "bulletOnly", c.bulletOnly);
                c.playerOnly = flag(o, "playerOnly", c.playerOnly);
            }
            addBody(world, c);
        }
    }
}

void SourceLevelCatalog::place(SourceSceneBuilder& scene,
    EnginePhysics& world,
    std::string_view name,
    SourcePropOptions o,
    core::Vec3 p,
    float yaw,
    const Y::Node* flags)
{
    auto prop = props_.build(name, o);
    if (name != "traffic_cone" && name != "jerry_can" && !(flags && flag(*flags, "noCol")))
        physics(world, prop, p, yaw, flags);
    if (name == "relay_node") {
        require(relays_.size() < 3, "JIMAO-LEVEL-RELAY-BUDGET");
        relays_.push_back({scene.add(prop, p, yaw), SourceRelayAnimation(o.seed)});
        return;
    }
    const auto r = core::Mat4::rotation(core::Quat::fromAxisAngle({0, 1, 0}, yaw)),
               m = core::multiply(core::Mat4::translation(p), r);
    for (auto& part : prop.parts)
        bake(part.mesh, m, r);
    for (auto& label : prop.labels) {
        label.transform = core::multiply(m, label.transform);
        label.normalTransform = core::multiply(r, label.normalTransform);
    }
    require(prop.articulations.empty(), "JIMAO-LEVEL-UNBOUND-ARTICULATION");
    scene.add(prop);
}

void SourceLevelCatalog::metalRectangle(core::Vec3 p, double yaw, double width, double depth)
{
    const bool x = std::abs(std::cos(yaw)) > .5;
    const double a = (x ? width : depth) / 2, b = (x ? depth : width) / 2;
    metal_.push_back({p.x - a, p.z - b, p.x + a, p.z + b});
}

void SourceLevelCatalog::stack(
    SourceSceneBuilder& scene, EnginePhysics& world, const Y::Node& n, SourceRandom& random)
{
    Y::onlyKeys(n, {"x", "z", "layers", "yaw", "jitter"});
    double y = 0;
    const double yaw = Y::number(n, "yaw"), jitter = Y::number(n, "jitter");
    const auto& layers = Y::sequence(n, "layers");
    for (std::size_t i = 0; i < layers.size(); ++i) {
        const auto& layer = layers[i];
        require(layer.is_sequence() && (layer.size() == 2 || layer.size() == 3),
            "JIMAO-LEVEL-STACK-LAYER");
        const auto key = layer[0].is_string() ? text(layer[0])
            : Y::number(layer[0]) == 20       ? std::string_view("20")
            : Y::number(layer[0]) == 40       ? std::string_view("40")
                                              : std::string_view{};
        require(key == "20" || key == "40" || key == "hc", "JIMAO-LEVEL-STACK-KIND");
        const bool hc = key == "hc";
        const double length = key == "20" ? 6.06 : 12.19, height = hc ? 2.9 : 2.59;
        const Y::Node* options = layer.size() == 3 ? &layer[2] : nullptr;
        if (options)
            Y::onlyKeys(*options, {"dx", "dz", "flip", "reefer", "wear", "doors"});
        const double x = Y::number(n, "x") + (options ? number(*options, "dx", 0) : 0)
            + (i ? random.range(-.05, .05) * jitter : 0),
                     z = Y::number(n, "z") + (options ? number(*options, "dz", 0) : 0)
            + (i ? random.range(-.04, .04) * jitter : 0),
                     angle = yaw + random.range(-1, 1) * .022 * jitter * (i ? .6 : 1)
            + (options && flag(*options, "flip") ? pi : 0);
        SourcePropOptions o;
        o.color = text(layer[1]);
        o.seed = int(std::floor(random.range(1, 99999)));
        o.wear = options && options->contains("wear") ? Y::number(*options, "wear")
                                                      : random.range(.2, .85);
        o.doors = options ? number(*options, "doors", 0) : 0;
        place(scene,
            world,
            key == "20" ? "container20"
                : hc    ? "container40hc"
                        : "container40",
            o,
            {float(x), float(y), float(z)},
            float(angle));
        metalRectangle({float(x), float(y), float(z)}, yaw, length, 2.44);
        if (options && flag(*options, "reefer")) {
            SourcePropOptions reefer;
            reefer.seed = int(i) + 3;
            const double d = -(length / 2 + .2);
            place(scene,
                world,
                "reefer_unit",
                reefer,
                {float(x + d * std::cos(angle)), float(y + .14), float(z - d * std::sin(angle))},
                float(angle));
        }
        y += height;
    }
}

void SourceLevelCatalog::assemble(
    SourceSceneBuilder& scene, EnginePhysics& world, SourceRandom random)
{
    require(!assembled_, "JIMAO-LEVEL-ALREADY-ASSEMBLED");
    const char* stage = "physicsPolicy";
    std::size_t recipeIndex = 0;
    try {
        const auto& floor = Y::required(document_, "physicsPolicy");
        Y::onlyKeys(floor,
            {"type",
                "contractVersion",
                "status",
                "sourceSemantics",
                "minimum",
                "maximum",
                "diagnostic"});
        require(Y::text(floor, "type") == "BoundedEngineApron"
                && Y::uint32(floor, "contractVersion") == 1
                && Y::text(floor, "status") == "Prototype"
                && Y::text(floor, "sourceSemantics") == "x<=30,y=0"
                && Y::text(floor, "diagnostic") == "JIMAO-PHYSICS-BOUNDED-APRON-PROTOTYPE",
            "JIMAO-LEVEL-FLOOR-LOWERING");
        const auto lo = vector(floor, "minimum"), hi = vector(floor, "maximum");
        require(
            lo.x == -40 && lo.y == -3.8f && lo.z == -30 && hi.x == 30 && hi.y == 0 && hi.z == 30,
            "JIMAO-LEVEL-FLOOR-DOMAIN");
        addBody(world, {lo, hi, "concrete", "bounded-apron-prototype", true, false, false});
        const auto& nodes = Y::sequence(document_, "nodes");
        // Geometry and prop objects are emitted from typed recipes, not source
        // meshes. This traversal follows the declared parent-before-child ABI.
        for (std::size_t i = 0; i < nodes.size(); ++i) {
            stage = "nodes";
            recipeIndex = i;
            const auto& n = nodes[i];
            const auto t = transform(i);
            if (n.contains("prop")) {
                const auto& prop = n["prop"];
                Y::onlyKeys(prop, {"name", "options", "flags"});
                const auto& f = Y::required(prop, "flags");
                Y::onlyKeys(f, {"noCol", "dynamic", "colOpts"});
                require(vector(n, "scale").x == 1 && vector(n, "scale").y == 1
                            && vector(n, "scale").z == 1
                        || text(prop, "name") == "fence_panel",
                    "JIMAO-LEVEL-PROP-SCALE-PROFILE");
                auto o = options(prop["options"]);
                const auto name = text(prop, "name");
                if (name == "fence_panel" && vector(n, "scale").x != 1) {
                    auto p = props_.build(name, o);
                    for (auto& part : p.parts)
                        bake(part.mesh, t.world, t.normal);
                    scene.add(p);
                    require(p.labels.empty() && flag(f, "noCol"), "JIMAO-LEVEL-FENCE-PROFILE");
                } else
                    place(
                        scene, world, name, o, vector(n, "position"), vector(n, "rotation").y, &f);
            }
            if (n.contains("geometry")) {
                SourceProp p;
                PropPart part;
                part.material = material(n["material"]);
                part.mesh = geometry(n["geometry"]);
                part.castShadow = Y::boolean(n, "cast");
                part.receiveShadow = Y::boolean(n, "receive");
                const int parent = Y::int32(n, "parent");
                const bool animated = parent >= 0 && Y::boolean(nodes[parent], "articulated");
                if (animated) {
                    const auto pivot = vector(nodes[parent], "position");
                    // Every fan component keeps the source's common pivot.
                    p.articulations.push_back({1, pivot, {}});
                    part.group = 1;
                    const auto local =
                        core::multiply(core::Mat4::translation(core::scale(pivot, -1)), t.world);
                    bake(part.mesh, local, t.normal);
                    part.colors.assign(part.mesh.vertices.size(), {1, 1, 1});
                    p.parts.push_back(std::move(part));
                    const auto instance = scene.add(p);
                    fanInstances_.push_back(instance);
                } else {
                    bake(part.mesh, t.world, t.normal);
                    part.colors.assign(part.mesh.vertices.size(), {1, 1, 1});
                    p.parts.push_back(std::move(part));
                    scene.add(p);
                }
            }
            if (n.contains("label")) {
                const auto& l = n["label"];
                Y::onlyKeys(l, {"decal", "width", "text", "height", "options"});
                SourceProp p;
                PropLabel label;
                label.transform = t.world;
                label.normalTransform = t.normal;
                if (l.contains("decal")) {
                    label.decal = text(l, "decal");
                    label.width = Y::number(l, "width");
                } else {
                    label.text = text(l, "text");
                    label.height = Y::number(l, "height");
                    label.heightSized = true;
                    const auto& o = Y::required(l, "options");
                    Y::onlyKeys(o, {"font", "color", "distress"});
                    if (o.contains("font")) {
                        const auto font = text(o, "font");
                        require(font == "sans" || font == "stencil", "JIMAO-LEVEL-LABEL-FONT");
                        label.options.font = font == "sans" ? LabelFont::Sans : LabelFont::Stencil;
                    }
                    if (o.contains("color")) {
                        const auto color = text(o, "color");
                        constexpr std::string_view colors[] = {
                            "white", "black", "yellow", "red", "navy", "orange"};
                        const auto it = std::find(std::begin(colors), std::end(colors), color);
                        require(it != std::end(colors), "JIMAO-LEVEL-LABEL-COLOR");
                        label.options.color = LabelColor(it - std::begin(colors));
                    }
                    label.options.distress = number(o, "distress", .35);
                }
                p.labels.push_back(std::move(label));
                scene.add(p);
            }
        }
        auto stackRandom = random.fork();
        stage = "stacks";
        recipeIndex = 0;
        for (const auto& n : Y::sequence(document_, "stacks")) {
            stack(scene, world, n, stackRandom);
            ++recipeIndex;
        }
        stage = "colliders";
        recipeIndex = 0;
        for (const auto& n : Y::sequence(document_, "colliders")) {
            Y::onlyKeys(
                n, {"minimum", "maximum", "surface", "tag", "noNav", "bulletOnly", "playerOnly"});
            addBody(world,
                {vector(n, "minimum"),
                    vector(n, "maximum"),
                    text(n, "surface"),
                    n.contains("tag") ? text(n, "tag") : std::string_view{},
                    flag(n, "noNav"),
                    flag(n, "bulletOnly"),
                    flag(n, "playerOnly")});
            ++recipeIndex;
        }
        require(relays_.size() == 3, "JIMAO-LEVEL-RELAY-BINDINGS");
        assembled_ = true;
    } catch (const core::YamlContractError& error) {
        for (auto body : bodies_)
            world.remove(body);
        bodies_.clear();
        char message[192];
        std::snprintf(message,
            sizeof(message),
            "JIMAO-LEVEL-RECIPE-YAML:%s[%zu]:%s",
            stage,
            recipeIndex,
            error.diagnostic);
        throw core::DiagnosticError(message);
    } catch (...) {
        for (auto body : bodies_)
            world.remove(body);
        bodies_.clear();
        throw;
    }
}

void SourceLevelCatalog::prepareNavigation(const MissionNavigation& nav)
{
    require(assembled_ && !navigationPrepared_, "JIMAO-LEVEL-NAVIGATION-STATE");
    const auto adjust = [&](core::Vec3& p) {
        if (p.y > .2f || nav.walkable(p.x, p.z))
            return;
        for (double radius : {.5, 1., 1.5, 2.})
            for (unsigned i = 0; i < 8; ++i) {
                const double x = p.x + std::cos(i * .7854) * radius,
                             z = p.z + std::sin(i * .7854) * radius;
                if (nav.walkable(x, z)) {
                    p.x = float(x);
                    p.z = float(z);
                    return;
                }
            }
    };
    for (auto& p : cover_)
        adjust(p);
    for (auto& spawn : mission_.spawns)
        if (spawn.kind == EnemyKind::Hound)
            adjust(spawn.position);
    navigationPrepared_ = true;
}

void SourceLevelCatalog::applyRelay(SourceSceneBuilder& scene, Relay& relay)
{
    const auto& v = relay.animation.visual();
    scene.pose(relay.instance, 1, core::Quat::fromAxisAngle({0, 1, 0}, float(-v.doorAngle)));
    scene.pose(relay.instance, 2, core::Quat::fromAxisAngle({0, 1, 0}, float(v.fanAngle)));
    scene.emission(relay.instance, {v.color, v.intensity});
}

void SourceLevelCatalog::update(SourceSceneBuilder& scene, double delta)
{
    require(assembled_ && std::isfinite(delta) && delta >= 0 && delta <= .1, "JIMAO-LEVEL-UPDATE");
    fanAngle_ += delta * 1.7;
    for (const auto instance : fanInstances_)
        scene.pose(instance, 1, core::Quat::fromAxisAngle({1, 0, 0}, float(fanAngle_)));
    for (auto& relay : relays_) {
        relay.animation.update(delta);
        applyRelay(scene, relay);
    }
}

void SourceLevelCatalog::relayState(std::size_t i, RelayState state)
{
    require(i < relays_.size(), "JIMAO-LEVEL-RELAY-INDEX");
    relays_[i].animation.setState(state);
}

void SourceLevelCatalog::resetRelays(SourceSceneBuilder& scene)
{
    for (unsigned i = 0; i < relays_.size(); ++i) {
        relays_[i].animation = SourceRelayAnimation(int(i) + 1);
        applyRelay(scene, relays_[i]);
    }
}

std::string_view SourceLevelCatalog::surfaceAt(core::Vec3 p, physics::PhysicsBodyHandle) const
{
    for (const auto& r : metal_)
        if (p.x >= r[0] && p.x <= r[2] && p.z >= r[1] && p.z <= r[3])
            return "metal";
    return "concrete";
}
} // namespace arp::jimao::native
