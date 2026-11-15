#include "source_geometry_recipe.h"

#include "core/diagnostics/diagnostic_error.h"

#include <cmath>
#include <limits>

namespace arp::jimao::native {
namespace {
using Y = core::YamlContract;
constexpr double pi = 3.14159265358979323846;

void require(bool v, const char* d)
{
    if (!v)
        throw core::DiagnosticError(d);
}

std::string_view text(const Y::Node& n)
{
    require(n.is_string(), "JIMAO-RECIPE-STRING");
    const auto& s = n.get_value_ref<const Y::Node::string_type&>();
    return {s.data(), s.size()};
}

std::string_view text(const Y::Node& n, const char* k)
{
    return text(Y::required(n, k));
}

bool boolean(const Y::Node& n)
{
    require(n.is_boolean(), "JIMAO-RECIPE-BOOLEAN");
    return n.get_value<bool>();
}

double number(const Y::Node& n, const char* k, double d)
{
    return n.contains(k) ? Y::number(n, k) : d;
}

unsigned integer(double v)
{
    require(std::isfinite(v) && v >= 1 && v <= UINT32_MAX && std::floor(v) == v,
        "JIMAO-RECIPE-SEGMENTS");
    return unsigned(v);
}

core::Vec3 vector(const Y::Node& n)
{
    require(n.is_sequence() && n.size() == 3, "JIMAO-RECIPE-VECTOR");
    const auto x = Y::number(n[0]), y = Y::number(n[1]), z = Y::number(n[2]);
    require(std::abs(x) <= std::numeric_limits<float>::max()
            && std::abs(y) <= std::numeric_limits<float>::max()
            && std::abs(z) <= std::numeric_limits<float>::max(),
        "JIMAO-RECIPE-VECTOR-RANGE");
    return {float(x), float(y), float(z)};
}
} // namespace

core::Quat SourceGeometryRecipe::rotation(core::Vec3 r)
{
    return core::Quat::fromAxisAngle({1, 0, 0}, r.x) * core::Quat::fromAxisAngle({0, 1, 0}, r.y)
        * core::Quat::fromAxisAngle({0, 0, 1}, r.z);
}

void SourceGeometryRecipe::transform(
    assets::MeshAsset& mesh, const core::Mat4& matrix, const core::Mat4& normals)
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

assets::MeshAsset SourceGeometryRecipe::ring(
    double inner, double outer, unsigned theta, unsigned radial) const
{
    require(std::isfinite(inner) && std::isfinite(outer) && inner >= 0 && outer > inner
            && theta >= 3 && radial >= 1,
        "JIMAO-RECIPE-RING");
    const auto count = (std::uint64_t(theta) + 1) * (std::uint64_t(radial) + 1),
               indices = std::uint64_t(theta) * radial * 6;
    require(count <= budget_.vertices && indices <= budget_.indices && count <= UINT32_MAX,
        "JIMAO-RECIPE-RING-BUDGET");
    core::pmr::Vector<MappedPoint> positions{&core::defaultCpuMemoryResource()};
    core::pmr::Vector<ProfilePoint> uv{&core::defaultCpuMemoryResource()};
    core::pmr::Vector<std::uint32_t> triangles{&core::defaultCpuMemoryResource()};
    positions.reserve(count);
    uv.reserve(count);
    triangles.reserve(indices);
    for (unsigned j = 0; j <= radial; ++j) {
        const double r = inner + (outer - inner) * j / radial;
        for (unsigned i = 0; i <= theta; ++i) {
            const double a = double(i) / theta * 2 * pi, x = r * std::cos(a), y = r * std::sin(a);
            positions.push_back({x, y, 0});
            uv.push_back({(x / outer + 1) / 2, (y / outer + 1) / 2});
        }
    }
    for (unsigned j = 0; j < radial; ++j)
        for (unsigned i = 0; i < theta; ++i) {
            const auto a = j * (theta + 1) + i, b = a + theta + 1, c = b + 1, d = a + 1;
            triangles.insert(triangles.end(), {a, b, d, b, c, d});
        }
    return factory_.indexedSurface(positions, uv, triangles);
}

assets::MeshAsset SourceGeometryRecipe::build(const Y::Node& n) const
{
    Y::onlyKeys(n, {"kind", "args", "transforms"});
    const auto kind = text(n, "kind");
    const auto& a = Y::sequence(n, "args");
    const auto value = [&](std::size_t i) {
        require(i < a.size(), "JIMAO-LEVEL-GEOMETRY-ARGS");
        return Y::number(a[i]);
    };
    const auto segments = [&](std::size_t i) {
        return integer(value(i));
    };
    auto mesh = [&]() {
        if (kind == "box") {
            require(a.size() == 3, "JIMAO-LEVEL-BOX-ARGS");
            return factory_.box(value(0), value(1), value(2));
        }
        if (kind == "roundedBox") {
            require(a.size() == 4, "JIMAO-LEVEL-ROUNDED-ARGS");
            return factory_.roundedBox(value(0), value(1), value(2), value(3));
        }
        if (kind == "cylinder") {
            require(a.size() >= 4 && a.size() <= 5, "JIMAO-LEVEL-CYLINDER-ARGS");
            return factory_.cylinder(
                value(0), value(1), value(2), segments(3), a.size() == 5 ? boolean(a[4]) : false);
        }
        if (kind == "torus") {
            require(a.size() == 4, "JIMAO-LEVEL-TORUS-ARGS");
            return factory_.torus(value(0), value(1), segments(2), segments(3));
        }
        if (kind == "tube") {
            require(a.size() == 5 && a[0].is_sequence(), "JIMAO-LEVEL-TUBE-ARGS");
            core::pmr::Vector<MappedPoint> points{&core::defaultCpuMemoryResource()};
            require(a[0].size() <= budget_.vertices, "JIMAO-LEVEL-TUBE-BUDGET");
            for (const auto& p : a[0]) {
                require(p.size() == 3, "JIMAO-LEVEL-TUBE-POINT");
                points.push_back({Y::number(p[0]), Y::number(p[1]), Y::number(p[2])});
            }
            return factory_.tube(
                points.data(), points.size(), value(1), segments(2), boolean(a[3]), value(4));
        }
        if (kind == "extrusion") {
            require(a.size() == 2, "JIMAO-LEVEL-EXTRUSION-ARGS");
            const auto& shape = a[0];
            const auto& o = a[1];
            Y::onlyKeys(shape, {"points", "holes"});
            Y::onlyKeys(o, {"depth", "bevelEnabled", "curveSegments"});
            require(!Y::boolean(o, "bevelEnabled"), "JIMAO-LEVEL-EXTRUSION-BEVEL");
            core::pmr::Vector<ProfilePoint> points{&core::defaultCpuMemoryResource()};
            for (const auto& p : Y::sequence(shape, "points")) {
                require(p.size() == 2, "JIMAO-LEVEL-SHAPE-POINT");
                points.push_back({Y::number(p[0]), Y::number(p[1])});
            }
            const auto& holes = Y::sequence(shape, "holes");
            require(holes.size() <= 1, "JIMAO-LEVEL-SHAPE-HOLES");
            std::optional<MappedPoint> hole;
            if (!holes.empty()) {
                const auto& arc = Y::required(holes[0], "arc");
                Y::onlyKeys(holes[0], {"points", "holes", "arc"});
                Y::onlyKeys(arc, {"x", "y", "r", "start", "end", "clockwise"});
                require(Y::number(arc, "start") == 0 && Y::number(arc, "end") == 2 * pi
                        && Y::boolean(arc, "clockwise"),
                    "JIMAO-LEVEL-SHAPE-ARC");
                hole = MappedPoint{Y::number(arc, "x"), Y::number(arc, "y"), Y::number(arc, "r")};
            }
            return factory_.shapeExtrusion(
                points, Y::number(o, "depth"), hole, integer(number(o, "curveSegments", 12)));
        }
        if (kind == "sphere") {
            require(a.size() >= 1 && a.size() <= 3, "JIMAO-RECIPE-SPHERE-ARGS");
            return factory_.sphere(
                value(0), a.size() > 1 ? segments(1) : 32, a.size() > 2 ? segments(2) : 16);
        }
        if (kind == "lathe") {
            require(a.size() == 2 && a[0].is_sequence(), "JIMAO-RECIPE-LATHE-ARGS");
            core::pmr::Vector<ProfilePoint> points{&core::defaultCpuMemoryResource()};
            require(a[0].size() <= budget_.vertices, "JIMAO-RECIPE-PROFILE-BUDGET");
            for (const auto& p : a[0]) {
                require(p.is_sequence() && p.size() == 2, "JIMAO-RECIPE-PROFILE");
                points.push_back({Y::number(p[0]), Y::number(p[1])});
            }
            return factory_.lathe(points.data(), points.size(), segments(1));
        }
        if (kind == "ring") {
            require(a.size() == 4, "JIMAO-RECIPE-RING-ARGS");
            return ring(value(0), value(1), segments(2), segments(3));
        }
        if (kind == "cone") {
            require(a.size() == 5, "JIMAO-RECIPE-CONE-ARGS");
            return factory_.cylinder(0,
                value(0),
                value(1),
                segments(2),
                boolean(a[4]),
                GeometryAnchor::Center,
                segments(3));
        }
        if (kind == "rod") {
            require(a.size() == 5, "JIMAO-RECIPE-ROD-ARGS");
            const auto A = vector(a[0]), B = vector(a[1]);
            auto m = factory_.cylinder(value(3), value(2), core::length(B - A), segments(4));
            const auto r =
                core::Mat4::rotation(core::quatFromToRotation({0, 1, 0}, core::normalize(B - A)));
            transform(m, core::multiply(core::Mat4::translation(core::scale(A + B, .5f)), r), r);
            return m;
        }
        throw core::DiagnosticError("JIMAO-RECIPE-GEOMETRY-KIND");
    }();
    applyTransforms(mesh, n);
    return mesh;
}

void SourceGeometryRecipe::applyTransforms(assets::MeshAsset& mesh, const Y::Node& n)
{
    for (const auto& t : Y::sequence(n, "transforms")) {
        require(t.is_sequence() && t.size() >= 2, "JIMAO-LEVEL-GEOMETRY-TRANSFORM");
        const auto operation = text(t[0]);
        if (operation == "t") {
            require(t.size() == 4, "JIMAO-LEVEL-GEOMETRY-TRANSLATE");
            transform(mesh,
                core::Mat4::translation(
                    {float(Y::number(t[1])), float(Y::number(t[2])), float(Y::number(t[3]))}),
                core::Mat4::identity());
        } else if (operation == "basis") {
            require(t.size() == 5, "JIMAO-RECIPE-BASIS-ARGS");
            const auto x = vector(t[1]), y = vector(t[2]), z = vector(t[3]), p = vector(t[4]);
            require(std::abs(core::length(x) - 1) < 1e-5f && std::abs(core::length(y) - 1) < 1e-5f
                    && std::abs(core::length(z) - 1) < 1e-5f && std::abs(core::dot(x, y)) < 1e-5f
                    && std::abs(core::dot(y, z)) < 1e-5f && std::abs(core::dot(z, x)) < 1e-5f,
                "JIMAO-RECIPE-ORTHONORMAL-BASIS");
            auto m = core::Mat4::identity();
            m.m[0] = x.x;
            m.m[4] = x.y;
            m.m[8] = x.z;
            m.m[1] = y.x;
            m.m[5] = y.y;
            m.m[9] = y.z;
            m.m[2] = z.x;
            m.m[6] = z.y;
            m.m[10] = z.z;
            auto world = m;
            world.m[3] = p.x;
            world.m[7] = p.y;
            world.m[11] = p.z;
            transform(mesh, world, m);
        } else if (operation == "s" || operation == "trs" || operation == "trq") {
            core::Vec3 p{}, angles{}, s;
            if (operation == "s") {
                require(t.size() == 4, "JIMAO-RECIPE-SCALE-ARGS");
                s = {float(Y::number(t[1])), float(Y::number(t[2])), float(Y::number(t[3]))};
            } else {
                require(t.size() == 4, "JIMAO-RECIPE-TRS-ARGS");
                p = vector(t[1]);
                if (operation == "trs")
                    angles = vector(t[2]);
                s = vector(t[3]);
            }
            core::Quat q = rotation(angles);
            if (operation == "trq") {
                require(t[2].is_sequence() && t[2].size() == 4, "JIMAO-RECIPE-QUATERNION");
                q = {float(Y::number(t[2][0])),
                    float(Y::number(t[2][1])),
                    float(Y::number(t[2][2])),
                    float(Y::number(t[2][3]))};
                require(std::abs(double(q.x) * q.x + double(q.y) * q.y + double(q.z) * q.z
                            + double(q.w) * q.w - 1)
                        < 1e-5,
                    "JIMAO-RECIPE-UNIT-QUATERNION");
            }
            require(s.x > 0 && s.y > 0 && s.z > 0, "JIMAO-RECIPE-SCALE");
            const auto r = core::Mat4::rotation(q);
            transform(mesh,
                core::multiply(core::Mat4::translation(p), core::multiply(r, core::Mat4::scale(s))),
                core::multiply(r, core::Mat4::scale({1 / s.x, 1 / s.y, 1 / s.z})));
        } else {
            require(t.size() == 2 && (operation == "rx" || operation == "ry" || operation == "rz"),
                "JIMAO-LEVEL-GEOMETRY-ROTATE");
            const auto r = core::Mat4::rotation(
                core::Quat::fromAxisAngle(operation == "rx" ? core::Vec3{1, 0, 0}
                        : operation == "ry"                 ? core::Vec3{0, 1, 0}
                                                            : core::Vec3{0, 0, 1},
                    float(Y::number(t[1]))));
            transform(mesh, r, r);
        }
    }
}
} // namespace arp::jimao::native
