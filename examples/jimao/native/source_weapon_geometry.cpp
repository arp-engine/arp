#include "source_weapon_geometry.h"

#include "core/diagnostics/diagnostic_error.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace arp::jimao::native {
namespace {
using Y = core::YamlContract;
constexpr double pi = 3.14159265358979323846;

void require(bool v, const char* d)
{
    if (!v)
        throw core::DiagnosticError(d);
}

double hash(double x, double y, double z)
{
    const double f = std::sin(x * 12.9898 + y * 78.233 + z * 37.719) * 43758.5453;
    return f - std::floor(f);
}

core::Vec3 color(const Y::Node& n)
{
    require(n.is_sequence() && n.size() == 3, "JIMAO-WEAPON-GEOMETRY-COLOR");
    return {float(Y::number(n[0])), float(Y::number(n[1])), float(Y::number(n[2]))};
}

unsigned integer(const Y::Node& n)
{
    const auto v = Y::uint64(n);
    require(v > 0 && v <= UINT32_MAX, "JIMAO-WEAPON-GEOMETRY-INTEGER");
    return unsigned(v);
}

ProfilePoint point(const Y::Node& n)
{
    require(n.is_sequence() && n.size() == 2, "JIMAO-WEAPON-GEOMETRY-PROFILE");
    return {Y::number(n[0]), Y::number(n[1])};
}

void transform(SourceColoredGeometry& data, core::Vec3 position, core::Quat rotation)
{
    const auto r = core::Mat4::rotation(rotation);
    SourceGeometryRecipe::transform(
        data.mesh, core::multiply(core::Mat4::translation(position), r), r);
}
} // namespace

SourceWeaponGeometry::SourceWeaponGeometry(std::string_view yaml, SourceWeaponGeometryBudget budget)
    : budget_(budget), geometry_(budget.geometry)
{
    require(yaml.size() <= budget.yamlBytes, "JIMAO-WEAPON-GEOMETRY-YAML-BUDGET");
    try {
        const auto doc = Y::parseSingleDocument(yaml);
        Y::onlyKeys(doc,
            {"type",
                "contractVersion",
                "sourceSha256",
                "runtimeGeneration",
                "containsGeneratedVertices",
                "containsGeneratedPixels",
                "models"});
        require(Y::text(doc, "type") == "JimaoWeaponRecipes"
                && Y::uint32(doc, "contractVersion") == 1
                && Y::text(doc, "sourceSha256")
                    == "9e55b5200b088adaf8e1152da04efc0d3b25e236e6baf2dee96f81e23e084966"
                && Y::text(doc, "runtimeGeneration") == "C++/Slang"
                && !Y::boolean(doc, "containsGeneratedVertices")
                && !Y::boolean(doc, "containsGeneratedPixels"),
            "JIMAO-WEAPON-GEOMETRY-CONTRACT");
        const auto& models = Y::required(doc, "models");
        Y::onlyKeys(models, {"ano", "gun", "poly", "plain", "bolt", "mag", "round"});
        constexpr const char* keys[] = {"ano", "gun", "poly", "plain", "bolt", "mag", "round"};
        std::size_t total = 0;
        for (unsigned i = 0; i < std::size(keys); ++i) {
            const auto& n = Y::required(models, keys[i]);
            Y::onlyKeys(n, {"parts", "deformations"});
            const auto& parts = Y::sequence(n, "parts");
            require(parts.size() <= budget.parts, "JIMAO-WEAPON-GEOMETRY-PART-BUDGET");
            for (std::size_t part = 0; part < parts.size(); ++part) {
                try {
                    SourceModelGeometry::append(meshes_[i], construct(parts[part]),
                        {budget.vertices, budget.geometry.indices});
                } catch (const core::DiagnosticError& error) {
                    char message[256];
                    std::snprintf(message, sizeof(message), "JIMAO-WEAPON-RECIPE:%s[%zu]:%s",
                        keys[i], part, error.what());
                    throw core::DiagnosticError(message);
                }
            }
            require(meshes_[i].mesh.vertices.size() <= budget.vertices
                    && total <= budget.vertices - meshes_[i].mesh.vertices.size(),
                "JIMAO-WEAPON-GEOMETRY-TOTAL-BUDGET");
            total += meshes_[i].mesh.vertices.size();
            for (const auto& d : Y::sequence(n, "deformations")) {
                Y::onlyKeys(d, {"type", "zGreater", "yLess", "xScale"});
                require(
                    Y::text(d, "type") == "receiverSqueeze", "JIMAO-WEAPON-GEOMETRY-DEFORMATION");
                const double z = Y::number(d, "zGreater"), y = Y::number(d, "yLess"),
                             scale = Y::number(d, "xScale");
                require(scale > 0 && scale <= 1, "JIMAO-WEAPON-GEOMETRY-SQUEEZE");
                for (auto& v : meshes_[i].mesh.vertices)
                    if (v.position[2] > z && v.position[1] < y)
                        v.position[0] = float(v.position[0] * scale);
            }
            SourceGeometryFactory::refreshBounds(meshes_[i].mesh);
        }
    } catch (const core::YamlContractError&) {
        throw core::DiagnosticError("JIMAO-WEAPON-GEOMETRY-YAML");
    }
}

const SourceColoredGeometry& SourceWeaponGeometry::mesh(SourceWeaponMesh kind) const
{
    require(unsigned(kind) < meshes_.size(), "JIMAO-WEAPON-GEOMETRY-MESH");
    return meshes_[unsigned(kind)];
}

void SourceWeaponGeometry::paint(
    SourceColoredGeometry& data, core::Vec3 base, double wear, unsigned predicate) const
{
    require(std::isfinite(wear) && wear >= 0, "JIMAO-WEAPON-GEOMETRY-WEAR");
    data.colors.clear();
    data.colors.reserve(data.mesh.vertices.size());
    for (const auto& v : data.mesh.vertices) {
        const auto& p = v.position;
        const auto& n = v.normal;
        double amount = .9
            + .2
                * hash(std::floor(p[0] * 70 + .5),
                    std::floor(p[1] * 70 + .5),
                    std::floor(p[2] * 70 + .5));
        const bool bevel = predicate == 1
            ? std::max({std::abs(n[0]), std::abs(n[1]), std::abs(n[2])}) < .95f
            : predicate == 2 ? std::abs(n[2]) > .15f && std::abs(n[2]) < .95f
                             : false;
        if (wear > 0 && bevel) {
            const double h = hash(std::floor(p[0] * 300 + .5),
                             std::floor(p[1] * 300 + .5),
                             std::floor(p[2] * 300 + .5)),
                         t = std::max(0., h - .84) / .16;
            amount *= 1 + wear * 1.6 * t * t;
        }
        data.colors.push_back(
            {float(base.x * amount), float(base.y * amount), float(base.z * amount)});
    }
}

SourceColoredGeometry SourceWeaponGeometry::radial(const Y::Node& a) const
{
    require(a.is_sequence() && a.size() == 7 && a[0].is_sequence(),
        "JIMAO-WEAPON-GEOMETRY-RADIAL-ARGS");
    const auto& profile = a[0];
    const unsigned segments = integer(a[1]);
    const auto base = color(a[2]);
    const double wear = Y::number(a[3]), x = Y::number(a[4]), y = Y::number(a[5]);
    require(profile.size() >= 2 && profile.size() <= budget_.geometry.vertices
            && segments <= budget_.geometry.vertices / (2 * profile.size()),
        "JIMAO-WEAPON-GEOMETRY-RADIAL-BUDGET");
    const auto& tint = a[6];
    const bool hasTint = !tint.is_null();
    double threshold = 0;
    core::Vec3 tinted{};
    if (hasTint) {
        Y::onlyKeys(tint, {"radiusBelow", "color"});
        threshold = Y::number(tint, "radiusBelow");
        tinted = color(Y::required(tint, "color"));
    }
    core::pmr::Vector<ProfilePoint> points{&core::defaultCpuMemoryResource()};
    points.reserve(profile.size());
    for (const auto& p : profile)
        points.push_back(point(p));
    return radial(points,
        segments,
        base,
        wear,
        x,
        y,
        hasTint ? std::optional(std::pair{threshold, tinted}) : std::nullopt);
}

SourceColoredGeometry SourceWeaponGeometry::radial(std::span<const ProfilePoint> profile,
    unsigned segments,
    core::Vec3 base,
    double wear,
    double x,
    double y,
    std::optional<std::pair<double, core::Vec3>> tint) const
{
    require(profile.size() >= 2 && segments >= 3 && profile.size() <= budget_.geometry.vertices / 2
            && segments <= budget_.geometry.vertices / (2 * profile.size()),
        "JIMAO-WEAPON-GEOMETRY-RADIAL-BUDGET");
    const bool hasTint = tint.has_value();
    const double threshold = hasTint ? tint->first : 0;
    const auto tinted = hasTint ? tint->second : core::Vec3{};
    SourceColoredGeometry result;
    auto& mesh = result.mesh;
    for (std::size_t j = 0; j + 1 < profile.size(); ++j) {
        const auto A = profile[j], B = profile[j + 1];
        const double dx = B[0] - A[0], dy = B[1] - A[1], norm = std::hypot(dx, dy);
        if (norm < 1e-7)
            continue;
        const double nx = dy / norm, ny = -dx / norm;
        const bool bevel = std::abs(nx) > .25 && std::abs(ny) > .25;
        const auto offset = unsigned(mesh.vertices.size());
        for (unsigned k = 0; k <= segments; ++k) {
            const double angle = double(k) / segments * 2 * pi, c = std::cos(angle),
                         s = std::sin(angle);
            for (unsigned end = 0; end < 2; ++end) {
                const auto p = end ? B : A;
                assets::MeshVertex v{};
                v.position[0] = float(x + p[0] * c);
                v.position[1] = float(y + p[0] * s);
                v.position[2] = float(-p[1]);
                v.normal[0] = float(nx * c);
                v.normal[1] = float(nx * s);
                v.normal[2] = float(-ny);
                mesh.vertices.push_back(v);
                double gain = .9
                    + .2 * hash(std::floor(p[1] * 150 + .5), std::floor(angle * 3 + .5), double(j));
                if (bevel && wear > 0) {
                    const double t = std::max(0., hash(k * 7.1, j * 3.3, p[1] * 100) - .84) / .16;
                    gain *= 1 + wear * 1.6 * t * t;
                }
                const auto col = hasTint && p[0] < threshold ? tinted : base;
                result.colors.push_back(
                    {float(col.x * gain), float(col.y * gain), float(col.z * gain)});
            }
        }
        require(mesh.vertices.size() <= budget_.geometry.vertices
                && mesh.indices.size() + std::size_t(segments) * 6 <= budget_.geometry.indices,
            "JIMAO-WEAPON-GEOMETRY-RADIAL-BUDGET");
        for (unsigned k = 0; k < segments; ++k) {
            const auto a = offset + k * 2, b = a + 2, c = a + 1, d = a + 3;
            mesh.indices.insert(mesh.indices.end(), {a, c, b, b, c, d});
        }
    }
    SourceGeometryFactory::refreshBounds(mesh);
    return result;
}

SourceColoredGeometry SourceWeaponGeometry::construct(const Y::Node& n) const
{
    Y::onlyKeys(n, {"kind", "args", "transforms", "paint"});
    const auto kind = Y::text(n, "kind");
    const auto& a = Y::sequence(n, "args");
    const auto number = [&](std::size_t i) {
        require(i < a.size(), "JIMAO-WEAPON-GEOMETRY-ARGS");
        return Y::number(a[i]);
    };
    SourceColoredGeometry data;
    if (kind == "weaponBox") {
        require(a.size() == 10, "JIMAO-WEAPON-GEOMETRY-BOX-ARGS");
        data.mesh = geometry_.roundedBox(number(0), number(1), number(2), number(3));
        paint(data, color(a[7]), number(8), 1);
        core::Quat q;
        if (!a[9].is_null())
            q = SourceGeometryRecipe::rotation(color(a[9]));
        transform(data, {float(number(4)), float(number(5)), float(-number(6))}, q);
    } else if (kind == "weaponExtrusion") {
        require(a.size() == 8 && a[0].is_sequence() && a[7].is_boolean(),
            "JIMAO-WEAPON-GEOMETRY-EXTRUSION-ARGS");
        const double from = number(1), to = number(2), bevel = number(3);
        require(to > from && bevel >= 0, "JIMAO-WEAPON-GEOMETRY-EXTRUSION-DEPTH");
        core::pmr::Vector<core::pmr::Vector<ProfilePoint>> contours{
            &core::defaultCpuMemoryResource()};
        const auto ring = [&](const Y::Node& p) {
            require(p.is_sequence() && p.size() <= budget_.geometry.vertices,
                "JIMAO-WEAPON-GEOMETRY-CONTOUR");
            contours.emplace_back();
            for (const auto& v : p)
                contours.back().push_back(point(v));
        };
        ring(a[0]);
        if (!a[6].is_null()) {
            require(a[6].is_sequence(), "JIMAO-WEAPON-GEOMETRY-HOLES");
            for (const auto& p : a[6])
                ring(p);
        }
        data.mesh = geometry_.beveledShape(contours, std::max(1e-4, to - from - 2 * bevel), bevel);
        paint(data, color(a[4]), number(5), 2);
        double lo = INFINITY, hi = -INFINITY;
        for (const auto& v : data.mesh.vertices) {
            lo = std::min(lo, double(v.position[2]));
            hi = std::max(hi, double(v.position[2]));
        }
        for (auto& v : data.mesh.vertices) {
            const double z = v.normal[2], absolute = std::abs(z);
            if (absolute < .15 || absolute > .95)
                continue;
            if (std::abs(v.position[2] - lo) < 1e-6 || std::abs(v.position[2] - hi) < 1e-6) {
                v.normal[0] = v.normal[1] = 0;
                v.normal[2] = z < 0 ? -1 : 1;
            } else {
                const double norm = std::hypot(v.normal[0], v.normal[1]), divisor = norm ? norm : 1;
                v.normal[0] = float(v.normal[0] / divisor);
                v.normal[1] = float(v.normal[1] / divisor);
                v.normal[2] = 0;
            }
        }
        if (a[7].get_value<bool>()) {
            transform(data, {0, 0, float(from + bevel)}, {});
            transform(data, {}, core::Quat::fromAxisAngle({0, 1, 0}, float(pi / 2)));
        } else
            transform(data, {0, 0, float(-to + bevel)}, {});
    } else if (kind == "weaponLathe")
        data = radial(a);
    else if (kind == "weaponPin") {
        require(a.size() >= 6 && a.size() <= 8, "JIMAO-WEAPON-GEOMETRY-PIN-ARGS");
        const double radius = number(0), height = number(1),
                     bevel = std::min(radius * .25, height * .25), half = height / 2;
        const ProfilePoint profile[] = {{0, -half},
            {radius - bevel, -half},
            {radius, -half + bevel},
            {radius, half - bevel},
            {radius - bevel, half},
            {0, half}};
        data = radial(profile,
            a.size() > 6 ? integer(a[6]) : 12,
            color(a[5]),
            a.size() > 7 ? number(7) : 0,
            0,
            0);
        transform(data, {}, core::Quat::fromAxisAngle({0, 1, 0}, float(pi / 2)));
        transform(data, {float(number(2)), float(number(3)), float(-number(4))}, {});
    } else {
        require(kind == "tube", "JIMAO-WEAPON-GEOMETRY-KIND");
        require(a.size() == 5 && a[0].is_sequence(), "JIMAO-WEAPON-GEOMETRY-TUBE-ARGS");
        core::pmr::Vector<MappedPoint> points{&core::defaultCpuMemoryResource()};
        require(a[0].size() <= budget_.geometry.vertices, "JIMAO-WEAPON-GEOMETRY-TUBE-BUDGET");
        for (const auto& p : a[0]) {
            const auto v = color(p);
            points.push_back({v.x, v.y, v.z});
        }
        require(a[3].is_boolean(), "JIMAO-WEAPON-GEOMETRY-TUBE-CLOSED");
        data.mesh = geometry_.tube(points.data(),
            points.size(),
            number(1),
            integer(a[2]),
            a[3].get_value<bool>(),
            number(4));
        data.colors.assign(data.mesh.vertices.size(), {1, 1, 1});
    }
    if (n.contains("paint")) {
        const auto& p = Y::required(n, "paint");
        Y::onlyKeys(p, {"color", "wear"});
        paint(data, color(Y::required(p, "color")), Y::number(p, "wear"), 0);
    }
    for (const auto& t : Y::sequence(n, "transforms")) {
        require(t.is_sequence() && t.size() >= 2, "JIMAO-WEAPON-GEOMETRY-TRANSFORM");
        const auto operation = Y::text(t[0]);
        if (operation == "t") {
            require(t.size() == 4, "JIMAO-WEAPON-GEOMETRY-TRANSLATE");
            transform(
                data, {float(Y::number(t[1])), float(Y::number(t[2])), float(Y::number(t[3]))}, {});
        } else {
            require(t.size() == 2 && (operation == "rx" || operation == "ry" || operation == "rz"),
                "JIMAO-WEAPON-GEOMETRY-ROTATE");
            transform(data,
                {},
                core::Quat::fromAxisAngle(operation == "rx" ? core::Vec3{1, 0, 0}
                        : operation == "ry"                 ? core::Vec3{0, 1, 0}
                                                            : core::Vec3{0, 0, 1},
                    float(Y::number(t[1]))));
        }
    }
    return data;
}
} // namespace arp::jimao::native
