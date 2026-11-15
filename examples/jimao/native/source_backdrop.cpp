#include "source_backdrop.h"

#include "core/diagnostics/diagnostic_error.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace arp::jimao::native {
namespace {
using Y = core::YamlContract;
using V = RecipeVector3;

void require(bool v, const char* d)
{
    if (!v)
        throw core::DiagnosticError(d);
}

// Borrow from the catalog, which remains alive until catalog() has assembled
// every label. Y::text returns an owned temporary and cannot back a label view.
std::string_view catalogText(const Y::Node& n, const char* key)
{
    const auto& field = Y::required(n, key);
    require(field.is_string(), "JIMAO-BACKDROP-TEXT");
    const auto& value = field.get_value_ref<const Y::Node::string_type&>();
    return {value.data(), value.size()};
}

core::Vec3 vec(const Y::Node& n)
{
    require(n.is_sequence() && n.size() == 3, "JIMAO-BACKDROP-VECTOR");
    return {float(Y::number(n[0])), float(Y::number(n[1])), float(Y::number(n[2]))};
}

core::Vec3 vec(const Y::Node& n, const char* k)
{
    return vec(Y::required(n, k));
}

V precise(const Y::Node& n)
{
    require(n.is_sequence() && n.size() == 3, "JIMAO-BACKDROP-VECTOR");
    return {Y::number(n[0]), Y::number(n[1]), Y::number(n[2])};
}

double smooth(double a, double b, double x)
{
    const double t = std::clamp((x - a) / (b - a), 0., 1.);
    return t * t * (3 - 2 * t);
}
} // namespace

SourceBackdrop::SourceBackdrop(std::string_view yaml,
    SourceBackdropBudget budget,
    SourceSceneBuilder& scene,
    EnginePhysics& physics)
    : scene_(scene), physics_(physics), budget_(budget), geometry_(budget.geometry),
      primitives_(budget.geometry)
{
    require(yaml.size() <= budget.yamlBytes, "JIMAO-BACKDROP-YAML-BUDGET");
    bodies_.reserve(budget.colliders);
    lamps_.reserve(budget.lamps);
    try {
        const auto document = Y::parseSingleDocument(yaml);
        Y::onlyKeys(document,
            {"type",
                "contractVersion",
                "sourceSha256",
                "runtimeGeneration",
                "containsGeneratedVertices",
                "containsGeneratedPixels",
                "nodes",
                "colliders"});
        require(Y::text(document, "type") == "JimaoBackdropRecipes"
                && Y::uint32(document, "contractVersion") == 1
                && Y::text(document, "sourceSha256")
                    == "9e55b5200b088adaf8e1152da04efc0d3b25e236e6baf2dee96f81e23e084966"
                && Y::text(document, "runtimeGeneration") == "C++/Slang"
                && !Y::boolean(document, "containsGeneratedVertices")
                && !Y::boolean(document, "containsGeneratedPixels"),
            "JIMAO-BACKDROP-CONTRACT");
        catalog(document);
    } catch (const core::YamlContractError&) {
        throw core::DiagnosticError("JIMAO-BACKDROP-YAML");
    }
    boat();
    birds();
    update(0);
}

PropMaterialBinding SourceBackdrop::binding(const Y::Node& n)
{
    Y::onlyKeys(n, {"name", "vertexColors", "emission", "decal", "label", "options"});
    PropMaterialBinding b;
    if (n.contains("label") || n.contains("decal")) {
        PropLabel l;
        if (n.contains("decal"))
            l.decal = catalogText(n, "decal");
        else {
            l.text = catalogText(n, "label");
            const auto& o = Y::required(n, "options");
            Y::onlyKeys(o, {"color", "font", "distress"});
            const auto color = Y::text(o, "color"), font = Y::text(o, "font");
            require(color == "white" || color == "black", "JIMAO-BACKDROP-LABEL-COLOR");
            require(font == "stencil" || font == "sans", "JIMAO-BACKDROP-LABEL-FONT");
            l.options.color = color == "white" ? LabelColor::White : LabelColor::Black;
            l.options.font = font == "sans" ? LabelFont::Sans : LabelFont::Stencil;
            l.options.distress = Y::number(o, "distress");
        }
        b.sceneMaterial = scene_.labelMaterial(l).material;
    } else if (n.contains("emission")) {
        const auto& e = n["emission"];
        Y::onlyKeys(e, {"color", "gain"});
        b.emission = PropEmission{Y::uint32(e, "color"), Y::number(e, "gain")};
    } else
        b.name = SourceMaterialFactory::definition(Y::text(n, "name")).name;
    b.vertexColors = n.contains("vertexColors") && Y::boolean(n, "vertexColors");
    return b;
}

assets::MeshAsset SourceBackdrop::dimensions(
    const Y::Node& part, const Y::Node& material, double aspect) const
{
    auto recipe = Y::required(part, "geometry");
    auto& a = recipe["args"];
    const auto rule = Y::text(part, "dimensionRule");
    if (rule == "CraneBoom" || rule == "CraneLeg") {
        require(Y::text(material, "label") == "几猫04号" && Y::text(recipe, "kind") == "plane",
            "JIMAO-BACKDROP-DIMENSION-BINDING");
        const double limit = rule == "CraneBoom" ? 8.6 : 9.4,
                     height = rule == "CraneBoom" ? 1.15 : .86,
                     h = std::min(height, limit / std::max(1., aspect));
        a[0] = h * std::max(1., aspect);
        a[1] = h;
    } else if (rule == "ShipName") {
        require(
            Y::text(material, "label") == "几猫撤离艇" && Y::text(recipe, "kind") == "shipPatch",
            "JIMAO-BACKDROP-DIMENSION-BINDING");
        a[1] = 7.6 + std::min(12., 1.7 * std::max(2., aspect));
    } else if (rule == "CraneLogo") {
        require(Y::text(material, "decal") == "logo_a" && Y::text(recipe, "kind") == "plane",
            "JIMAO-BACKDROP-DIMENSION-BINDING");
        a[0] = 1.1 * std::min(3., aspect);
    } else if (rule == "ShipLogo") {
        require(Y::text(material, "decal") == "logo_b" && Y::text(recipe, "kind") == "plane",
            "JIMAO-BACKDROP-DIMENSION-BINDING");
        a[1] = 2.6 / std::max(1., aspect);
    } else
        throw core::DiagnosticError("JIMAO-BACKDROP-DIMENSION-RULE");
    return geometry_.build(recipe).mesh;
}

void SourceBackdrop::catalog(const Y::Node& document)
{
    std::size_t nodeIndex = 0, partIndex = 0;
    const char* stage = "nodes";
    try {
        const auto& nodes = Y::sequence(document, "nodes");
        require(nodes.size() == 6 && nodes.size() <= budget_.nodes, "JIMAO-BACKDROP-NODE-CONTRACT");
        std::size_t parts = 0;
        // Authoring root order and dynamic-parent names form a checked binding;
        // unknown names fail instead of silently freezing an animated sub-tree.
        for (std::size_t i = 0; i < nodes.size(); ++i) {
            nodeIndex = i;
            stage = "node";
            partIndex = 0;
            const auto& n = nodes[i];
            Y::onlyKeys(n, {"parent", "name", "position", "rotation", "scale", "parts", "lamps"});
            const auto name = Y::text(n, "name");
            const auto p = vec(n, "position"), angles = vec(n, "rotation"), scale = vec(n, "scale");
            require(scale.x == 1 && scale.y == 1 && scale.z == 1 && angles.x == 0 && angles.y == 0
                    && angles.z == 0,
                "JIMAO-BACKDROP-NODE-TRANSFORM");
            const int parent = Y::int32(n, "parent");
            const bool dynamic = name == "crane-spreader"
                || (parent >= 0 && Y::text(nodes[parent], "name") == "ship");
            require((name == "crane" && parent == -1) || (name == "ship" && parent == -1)
                    || (name == "skyline" && parent == -1)
                    || (name == "crane-spreader" && parent == 0) || (name.empty() && parent == 2)
                    || (name.empty() && parent == -1),
                "JIMAO-BACKDROP-NODE-BINDING");
            SourceProp prop;
            if (dynamic)
                prop.articulations.push_back({1, {}, {}});
            for (const auto& input : Y::sequence(n, "parts")) {
                stage = "part";
                require(parts++ < budget_.parts, "JIMAO-BACKDROP-PART-BUDGET");
                Y::onlyKeys(input,
                    {"material",
                        "geometry",
                        "tint",
                        "cast",
                        "receive",
                        "dimensionRule",
                        "minimumDimension",
                        "tintMode"});
                const auto& m = Y::required(input, "material");
                PropPart part;
                part.material = binding(m);
                part.castShadow = Y::boolean(input, "cast");
                part.receiveShadow = Y::boolean(input, "receive");
                part.group = dynamic ? 1 : 0;
                const bool noShadow = part.material.emission.has_value()
                    || part.material.unlit.has_value()
                    || (part.material.sceneMaterial
                        && scene_.data().materials[*part.material.sceneMaterial].transparent)
                    || (!part.material.name.empty()
                        && SourceMaterialFactory::definition(part.material.name).transparent);
                if (noShadow)
                    part.castShadow = part.receiveShadow = false;
                BackdropMesh built;
                if (input.contains("dimensionRule")) {
                    require(
                        part.material.sceneMaterial.has_value(), "JIMAO-BACKDROP-ASPECT-MATERIAL");
                    PropLabel label;
                    if (m.contains("label")) {
                        label.text = catalogText(m, "label");
                        const auto& o = m["options"];
                        label.options.color =
                            Y::text(o, "color") == "white" ? LabelColor::White : LabelColor::Black;
                        label.options.font =
                            Y::text(o, "font") == "sans" ? LabelFont::Sans : LabelFont::Stencil;
                        label.options.distress = Y::number(o, "distress");
                    } else
                        label.decal = catalogText(m, "decal");
                    built.mesh = dimensions(input, m, scene_.labelMaterial(label).aspect);
                } else
                    built = geometry_.build(Y::required(input, "geometry"));
                part.mesh = std::move(built.mesh);
                part.colors = std::move(built.colors);
                const auto& bounds = part.mesh.bounds;
                if (input.contains("minimumDimension")) {
                    const double threshold = Y::number(input, "minimumDimension");
                    require(threshold == 2.6, "JIMAO-BACKDROP-CRANE-SIMPLIFICATION");
                    if (std::max({bounds.max[0] - bounds.min[0],
                            bounds.max[1] - bounds.min[1],
                            bounds.max[2] - bounds.min[2]})
                        < threshold)
                        continue;
                }
                const bool skyline = input.contains("tintMode");
                if (skyline)
                    require(Y::text(input, "tintMode") == "Skyline", "JIMAO-BACKDROP-TINT-MODE");
                if (part.colors.empty()) {
                    const auto color =
                        input["tint"].is_null() ? V{1, 1, 1} : precise(input["tint"]);
                    const double centerX = (double(bounds.min[0]) + bounds.max[0]) / 2,
                                 centerZ = (double(bounds.min[2]) + bounds.max[2]) / 2,
                                 attenuation =
                                     SourceBackdropGeometry::skylineAttenuation(centerX, centerZ);
                    part.colors.reserve(part.mesh.vertices.size());
                    for (const auto& v : part.mesh.vertices) {
                        const V p{v.position[0], v.position[1], v.position[2]};
                        part.colors.push_back((skyline && centerX < 31
                                ? SourceBackdropGeometry::skylineTint(p, color, attenuation)
                                : part.material.vertexColors
                                ? SourceBackdropGeometry::tint(p, color)
                                : V{1, 1, 1})
                                .f32());
                    }
                }
                prop.parts.push_back(std::move(part));
                ++partIndex;
            }
            if (!prop.parts.empty()) {
                const auto instance = scene_.add(prop, p);
                if (dynamic) {
                    if (name == "crane-spreader") {
                        spreader_ = instance;
                        spreaderPosition_ = p;
                    } else {
                        radar_ = instance;
                        radarPosition_ = p;
                    }
                }
            }
            for (const auto& b : Y::sequence(n, "lamps")) {
                stage = "lamp";
                Y::onlyKeys(b, {"geometry", "color", "period", "phase", "duty"});
                lamp(geometry_.build(b["geometry"]).mesh,
                    precise(b["color"]),
                    Y::number(b, "period"),
                    Y::number(b, "phase"),
                    Y::number(b, "duty"),
                    p);
            }
        }
        for (const auto& c : Y::sequence(document, "colliders")) {
            stage = "collider";
            Y::onlyKeys(c, {"min", "max", "noNav", "surface", "bulletOnly", "playerOnly"});
            require(bodies_.size() < budget_.colliders, "JIMAO-BACKDROP-COLLIDER-BUDGET");
            require(Y::text(c, "surface") == "metal", "JIMAO-BACKDROP-COLLIDER-SURFACE");
            bodies_.push_back(physics_.addBox({vec(c, "min"),
                vec(c, "max"),
                "metal",
                "backdrop",
                c.contains("noNav") && Y::boolean(c, "noNav"),
                c.contains("bulletOnly") && Y::boolean(c, "bulletOnly"),
                c.contains("playerOnly") && Y::boolean(c, "playerOnly")}));
        }
    } catch (const core::YamlContractError& error) {
        char message[192];
        std::snprintf(message,
            sizeof(message),
            "JIMAO-BACKDROP-YAML:%s[%zu,%zu]:%s",
            stage,
            nodeIndex,
            partIndex,
            error.diagnostic);
        throw core::DiagnosticError(message);
    }
}

void SourceBackdrop::lamp(assets::MeshAsset mesh,
    V color,
    double period,
    double phase,
    double duty,
    core::Vec3 origin,
    float yaw,
    unsigned parentGroup)
{
    require(lamps_.size() < budget_.lamps && period >= 0 && std::isfinite(phase) && duty >= 0
            && duty <= 1 && parentGroup == 0,
        "JIMAO-BACKDROP-LAMP-CONTRACT");
    SourceProp prop;
    prop.articulations.push_back({1, {}, {}});
    PropPart part;
    part.group = 1;
    part.mesh = std::move(mesh);
    part.material.emission = PropEmission{0xffffff, 1};
    part.material.dynamicEmission = true;
    part.material.vertexColors = true;
    part.castShadow = part.receiveShadow = false;
    part.colors.assign(part.mesh.vertices.size(), color.f32());
    prop.parts.push_back(std::move(part));
    lamps_.push_back({scene_.add(prop, origin, yaw), 1, period, phase, duty});
}

void SourceBackdrop::update(double dt)
{
    require(std::isfinite(dt) && dt >= 0, "JIMAO-BACKDROP-DELTA");
    time_ += dt;
    scene_.pose(spreader_,
        1,
        SourceGeometryRecipe::rotation(
            {float(.012 * std::sin(time_ * .52) + .004 * std::sin(time_ * 1.31 + 1)),
                0,
                float(.009 * std::sin(time_ * .41 + 1.1))}));
    scene_.pose(radar_, 1, core::Quat::fromAxisAngle({0, 1, 0}, float(time_ * 1.9)));
    scene_.relocate(boat_,
        {31.5f,
            float(-1.6 + .05 * std::sin(time_ * 1.15) + .025 * std::sin(time_ * 2.3 + 1.3)),
            21},
        core::Quat::fromAxisAngle({0, 1, 0}, float(-3.14159265358979323846 / 2)));
    scene_.pose(boat_,
        1,
        SourceGeometryRecipe::rotation(
            {float(.05 * std::sin(time_ * .9 + .4) + .016 * std::sin(time_ * 2.1)),
                0,
                float(.02 * std::sin(time_ * 1.3 + 2))}));
    for (unsigned group : {2u, 3u})
        scene_.pose(boat_,
            group,
            SourceGeometryRecipe::rotation(
                {float(.05 * std::sin(time_ * .9 + .4) + .016 * std::sin(time_ * 2.1)),
                    0,
                    float(.02 * std::sin(time_ * 1.3 + 2))}));
    for (const auto& b : lamps_) {
        double brightness = 1;
        if (b.period > 0) {
            const double v = time_ / std::max(b.period, .001) + b.phase, phase = v - std::floor(v);
            brightness =
                .02 + .98 * smooth(0, .06, phase) * (1 - smooth(b.duty, b.duty + .12, phase));
        }
        scene_.color(
            b.instance, b.group, {float(brightness), float(brightness), float(brightness)});
    }
    animateBirds();
}
} // namespace arp::jimao::native
