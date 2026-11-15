#include "source_backdrop_geometry.h"

#include "core/diagnostics/diagnostic_error.h"

#include <algorithm>
#include <array>
#include <cmath>

namespace arp::jimao::native {
namespace {
using Y = core::YamlContract;
using V = RecipeVector3;
constexpr double pi = 3.14159265358979323846;

void require(bool v, const char* d)
{
    if (!v)
        throw core::DiagnosticError(d);
}

double smooth(double a, double b, double x)
{
    const double t = std::clamp((x - a) / (b - a), 0., 1.);
    return t * t * (3 - 2 * t);
}

std::uint32_t integer(double x)
{
    double v = std::fmod(std::trunc(x), 4294967296.);
    if (v < 0)
        v += 4294967296.;
    return std::uint32_t(v);
}

unsigned count(double x)
{
    require(std::isfinite(x) && x >= 1 && x <= UINT32_MAX && x == std::floor(x),
        "JIMAO-BACKDROP-SEGMENTS");
    return unsigned(x);
}

double hash(double x, double y, double z)
{
    auto n = (integer(x) * 374761393u) ^ (integer(y) * 668265263u) ^ (integer(z) * 1274126177u);
    n = (n ^ (n >> 13)) * 1274126177u;
    return double(n ^ (n >> 16)) / 4294967295.;
}

double plateHash(int x, int y)
{
    auto n = (std::uint32_t(x + 31) * 374761393u) ^ (std::uint32_t(y + 17) * 668265263u);
    n = (n ^ (n >> 13)) * 1274126177u;
    return double(n ^ (n >> 16)) / 4294967295.;
}

double sheer(double t)
{
    return 1.7 * std::pow(std::max(0., 1 - t / 20), 2)
        + .5 * std::pow(std::max(0., (t - 51) / 12), 2);
}

assets::MeshVertex vertex(V p, V n, double u, double v)
{
    assets::MeshVertex out;
    out.position[0] = float(p.x);
    out.position[1] = float(p.y);
    out.position[2] = float(p.z);
    out.normal[0] = float(n.x);
    out.normal[1] = float(n.y);
    out.normal[2] = float(n.z);
    out.uv[0] = float(u);
    out.uv[1] = float(v);
    return out;
}

void admit(std::size_t vertices, std::size_t indices, GeometryBudget b)
{
    require(vertices <= b.vertices && indices <= b.indices, "JIMAO-BACKDROP-GEOMETRY-BUDGET");
}

void quad(BackdropMesh& out,
    const std::array<V, 4>& p,
    const std::array<V, 4>& n,
    const std::array<ProfilePoint, 4>& uv,
    const std::array<V, 4>& color,
    GeometryBudget budget)
{
    require(out.mesh.vertices.size() <= budget.vertices
            && budget.vertices - out.mesh.vertices.size() >= 6,
        "JIMAO-BACKDROP-HULL-BUDGET");
    constexpr unsigned front[] = {0, 1, 2, 0, 2, 3}, back[] = {0, 2, 1, 0, 3, 2};
    const auto* winding = (p[1] - p[0]).cross(p[3] - p[0]).dot(n[0]) >= 0 ? front : back;
    for (unsigned i = 0; i < 6; ++i) {
        const auto j = winding[i];
        out.mesh.vertices.push_back(vertex(p[j], n[j], uv[j][0], uv[j][1]));
        out.colors.push_back(color[j].f32());
    }
}
} // namespace

void SourceBackdropGeometry::appendQuad(BackdropMesh& out,
    const std::array<V, 4>& p,
    const std::array<V, 4>& n,
    const std::array<ProfilePoint, 4>& uv,
    const std::array<V, 4>& color) const
{
    quad(out, p, n, uv, color, budget_);
}

double SourceBackdropGeometry::noise(double x, double y, double z)
{
    const double ix = std::floor(x), iy = std::floor(y), iz = std::floor(z);
    x -= ix;
    y -= iy;
    z -= iz;
    x = x * x * (3 - 2 * x);
    y = y * y * (3 - 2 * y);
    z = z * z * (3 - 2 * z);
    const auto mix = [](double a, double b, double t) {
        return a + (b - a) * t;
    };
    const auto plane = [&](double k) {
        return mix(mix(hash(ix, iy, k), hash(ix + 1, iy, k), x),
            mix(hash(ix, iy + 1, k), hash(ix + 1, iy + 1, k), x),
            y);
    };
    return mix(plane(iz), plane(iz + 1), z);
}

V SourceBackdropGeometry::tint(V p, V color, double strength)
{
    const double a = noise(p.x * .31 + 11.3, p.y * .23 + 5.1, p.z * .31 + 3.7),
                 b = noise(p.x * 1.7 + 40.2, 9.5, p.z * 1.7 + 17.9),
                 gain = 1 - strength * (.3 - .36 * a);
    color = color * gain;
    if (b > .68) {
        const double h = std::min(1., (b - .68) / .3) * .6 * strength
            * (.35 + .65 * noise(p.x * .9, p.y * .45, p.z * .9));
        color.x *= 1 + .45 * h;
        color.y *= 1 - .3 * h;
        color.z *= 1 - .6 * h;
    }
    return color;
}

double SourceBackdropGeometry::skylineAttenuation(double x, double z)
{
    return 1 - .6 * smooth(38, 160, std::hypot(x + 5, z));
}

V SourceBackdropGeometry::skylineTint(V p, V c, double attenuation)
{
    const double a = noise(p.x * .23 + 1.3, p.y * .31, p.z * .23 + 7.7),
                 b = noise(p.x * 1.9 + 4.1, 2.2, p.z * 1.9 + 9.3),
                 gain = attenuation * (.56 + .52 * a) * (.62 + .38 * smooth(0, 5, p.y));
    c = c * gain;
    if (b > .62) {
        const double r = std::min(1., (b - .62) / .3) * .55;
        c = {c.x * (1 - r) + .3 * r * gain,
            c.y * (1 - r) + .15 * r * gain,
            c.z * (1 - r) + .08 * r * gain};
    }
    return c;
}

double SourceBackdropGeometry::shipDeck(double t)
{
    return 13 + sheer(t);
}

double SourceBackdropGeometry::shipRail(double t)
{
    return 1.15 * (1 - smooth(14.5, 18, t) + smooth(52.5, 55, t));
}

V SourceBackdropGeometry::shipPoint(double t, double y, int side)
{
    const double bow = shipDeck(0) + shipRail(0), n = (bow - y) * .22, s = std::max(0., 1 - t / 22),
                 z = -9 - t - n * s, r = std::clamp((y + 1.6) / 14.6, 0., 1.),
                 a = 17 - 8.5 * std::pow(r, 1.3), l = t / a,
                 c = l >= 1 ? 1 : std::pow(std::sin(l * pi / 2), .72), h = (t - 53) / 10;
    double width = .2 + 7.8 * c;
    if (h > 0)
        width *= 1 - .24 * h * h * (1 - .6 * r);
    return {41 + side * width, y, z};
}

V SourceBackdropGeometry::shipNormal(double t, double y, int side)
{
    auto n = (shipPoint(t + .05, y, side) - shipPoint(std::max(0., t - .05), y, side))
                 .cross(shipPoint(t, y + .05, side) - shipPoint(t, y - .05, side))
                 .normalized();
    if (n.x * side + n.z * .25 < 0)
        n = n * -1;
    return n;
}

BackdropMesh SourceBackdropGeometry::shipHull(unsigned band) const
{
    require(band <= 1, "JIMAO-BACKDROP-HULL-BAND");
    BackdropMesh out;
    core::pmr::Vector<double> stations{&core::defaultCpuMemoryResource()};
    stations.reserve(30);
    for (double v : {0., .35, .9, 1.8, 3., 4.5, 6., 8., 10., 12., 14.5, 17., 20.})
        stations.push_back(v);
    for (double v = 23; v < 62.5; v += 3)
        stations.push_back(v);
    stations.push_back(63);
    const std::size_t maximumHullVertices =
        (2 * (stations.size() - 1) * 10 + 20 + (stations.size() - 1)) * 6;
    admit(maximumHullVertices, 0, budget_);
    out.mesh.vertices.reserve(maximumHullVertices);
    out.colors.reserve(maximumHullVertices);
    const auto levels = [](double t) {
        std::array<double, 11> v{-4.4, -2.3, -.4, 1};
        constexpr double d[] = {0, .17, .34, .5, .66, .83, 1};
        for (unsigned j = 1; j < 7; ++j)
            v[j + 3] = 1 + (shipDeck(t) - 1) * d[j];
        v[10] = shipDeck(t) + shipRail(t);
        return v;
    };
    const auto color = [](V p, unsigned row, bool top, double gain) {
        V c = tint({p.x * .6, p.y, p.z * .6}, {1, 1, 1}, .8) * gain;
        if (row < 3) {
            if (p.y < -.2) {
                c.x *= .55;
                c.y *= .72;
                c.z *= .55;
            } else if (top) {
                c.x *= 1.12;
                c.z *= .92;
            }
        } else if (p.y < 1.1) {
            c.x *= 1.7;
            c.y *= 1.62;
            c.z *= 1.45;
        }
        return c;
    };
    for (int side : {-1, 1})
        for (std::size_t k = 0; k + 1 < stations.size(); ++k) {
            const double t = stations[k], u = stations[k + 1];
            const auto a = levels(t), b = levels(u);
            for (unsigned row = 0; row < 10; ++row) {
                if ((row < 3 ? 0u : 1u) != band)
                    continue;
                if (row == 9 && shipRail(t) < .02 && shipRail(u) < .02)
                    continue;
                const double gain = (row < 3 ? .8 : .58)
                    + .36 * plateHash(int(k) * 7 + (side > 0 ? 100 : 0), int(row));
                const std::array<V, 4> p = {shipPoint(t, a[row], side),
                    shipPoint(u, b[row], side),
                    shipPoint(u, b[row + 1], side),
                    shipPoint(t, a[row + 1], side)};
                std::array<V, 4> normals = {shipNormal(t, a[row], side),
                    shipNormal(u, b[row], side),
                    shipNormal(u, b[row + 1], side),
                    shipNormal(t, a[row + 1], side)};
                if (t > 1.5 && row >= 2 && row < 9) {
                    const auto center = (p[0] + p[1] + p[2] + p[3]) * .25;
                    for (unsigned i = 0; i < 4; ++i)
                        normals[i] =
                            (normals[i] + (center - p[i]).normalized() * .075).normalized();
                }
                quad(out,
                    p,
                    normals,
                    {{{t, a[row]}, {u, b[row]}, {u, b[row + 1]}, {t, a[row + 1]}}},
                    {{color(p[0], row, false, gain),
                        color(p[1], row, false, gain),
                        color(p[2], row, true, gain),
                        color(p[3], row, true, gain)}},
                    budget_);
            }
        }
    for (unsigned row = 0; row < 10; ++row) {
        if ((row < 3 ? 0u : 1u) != band)
            continue;
        const auto c = row < 3 ? V{.8, .8, .8} : V{.9, .9, .9};
        for (unsigned end = 0; end < 2; ++end) {
            const double t = end ? 63 : 0;
            const auto l = levels(t);
            const V n = end ? V{0, 0, -1} : V{0, .2, 1}.normalized();
            quad(out,
                {{shipPoint(t, l[row], -1),
                    shipPoint(t, l[row], 1),
                    shipPoint(t, l[row + 1], 1),
                    shipPoint(t, l[row + 1], -1)}},
                {{n, n, n, n}},
                {{{0, l[row]},
                    {end ? 14. : .4, l[row]},
                    {end ? 14. : .4, l[row + 1]},
                    {0, l[row + 1]}}},
                {{c, c, c, c}},
                budget_);
        }
    }
    if (band == 0)
        for (std::size_t i = 0; i + 1 < stations.size(); ++i) {
            const auto a = shipPoint(stations[i], shipDeck(stations[i]), -1),
                       b = shipPoint(stations[i], shipDeck(stations[i]), 1),
                       c = shipPoint(stations[i + 1], shipDeck(stations[i + 1]), 1),
                       d = shipPoint(stations[i + 1], shipDeck(stations[i + 1]), -1);
            const V up{0, 1, 0}, color{.75, .72, .7};
            quad(out,
                {{a, b, c, d}},
                {{up, up, up, up}},
                {{{a.x, a.z}, {b.x, b.z}, {c.x, c.z}, {d.x, d.z}}},
                {{color, color, color, color}},
                budget_);
        }
    SourceGeometryFactory::refreshBounds(out.mesh);
    return out;
}

assets::MeshAsset SourceBackdropGeometry::shipPatch(double a,
    double b,
    double low,
    double high,
    int side,
    double offset,
    unsigned longitudinal,
    unsigned vertical) const
{
    require(a >= 0 && b > a && b <= 63 && high > low && (side == -1 || side == 1)
            && std::isfinite(offset),
        "JIMAO-BACKDROP-SHIP-PATCH");
    admit((std::size_t(longitudinal) + 1) * (std::size_t(vertical) + 1),
        std::size_t(longitudinal) * vertical * 6,
        budget_);
    assets::MeshAsset out;
    out.vertices.reserve((std::size_t(longitudinal) + 1) * (vertical + 1));
    out.indices.reserve(std::size_t(longitudinal) * vertical * 6);
    for (unsigned j = 0; j <= vertical; ++j)
        for (unsigned i = 0; i <= longitudinal; ++i) {
            const double t = a + (b - a) * i / longitudinal, y = low + (high - low) * j / vertical;
            const auto n = shipNormal(t, y, side);
            out.vertices.push_back(vertex(shipPoint(t, y, side) + n * offset,
                n,
                side < 0 ? 1 - double(i) / longitudinal : double(i) / longitudinal,
                double(j) / vertical));
        }
    for (unsigned j = 0; j < vertical; ++j)
        for (unsigned i = 0; i < longitudinal; ++i) {
            const unsigned a = j * (longitudinal + 1) + i, b = a + 1, c = b + longitudinal + 1,
                           d = c - 1;
            if (side > 0)
                out.indices.insert(out.indices.end(), {a, b, c, a, c, d});
            else
                out.indices.insert(out.indices.end(), {a, c, b, a, d, c});
        }
    SourceGeometryFactory::refreshBounds(out);
    return out;
}

assets::MeshAsset SourceBackdropGeometry::capsule(
    double radius, double height, unsigned caps, unsigned radial, unsigned vertical) const
{
    require(radius > 0 && height >= 0 && caps >= 1 && radial >= 3 && vertical >= 1,
        "JIMAO-BACKDROP-CAPSULE");
    const std::uint64_t rows = 2ull * caps + vertical;
    admit((rows + 1) * (radial + 1), rows * radial * 6, budget_);
    assets::MeshAsset out;
    out.vertices.reserve((rows + 1) * (radial + 1));
    out.indices.reserve(rows * radial * 6);
    const double half = height / 2, arc = pi / 2 * radius, total = 2 * arc + height;
    for (unsigned row = 0; row <= rows; ++row) {
        double r, y, ny, length;
        if (row <= caps) {
            const double t = double(row) / caps, a = t * pi / 2;
            y = -half - radius * std::cos(a);
            r = radius * std::sin(a);
            ny = -radius * std::cos(a);
            length = t * arc;
        } else if (row <= caps + vertical) {
            const double t = double(row - caps) / vertical;
            y = -half + t * height;
            r = radius;
            ny = 0;
            length = arc + t * height;
        } else {
            const double t = double(row - caps - vertical) / caps, a = t * pi / 2;
            y = half + radius * std::sin(a);
            r = radius * std::cos(a);
            ny = radius * std::sin(a);
            length = arc + height + t * arc;
        }
        const double shift = row == 0 ? .5 / radial : row == rows ? -.5 / radial : 0;
        for (unsigned i = 0; i <= radial; ++i) {
            const double t = double(i) / radial, a = t * 2 * pi;
            const V p{-r * std::cos(a), y, r * std::sin(a)}, n = V{p.x, ny, p.z}.normalized();
            out.vertices.push_back(vertex(p, n, t + shift, std::clamp(length / total, 0., 1.)));
        }
        if (row)
            for (unsigned i = 0; i < radial; ++i) {
                const unsigned a = (row - 1) * (radial + 1) + i, b = a + 1,
                               c = row * (radial + 1) + i, d = c + 1;
                out.indices.insert(out.indices.end(), {a, b, c, b, d, c});
            }
    }
    SourceGeometryFactory::refreshBounds(out);
    return out;
}

assets::MeshAsset SourceBackdropGeometry::octahedron(double radius, unsigned detail) const
{
    require(
        radius > 0 && std::isfinite(radius) && detail == 0, "JIMAO-BACKDROP-OCTAHEDRON-PROFILE");
    admit(24, 0, budget_);
    constexpr V points[] = {{1, 0, 0}, {-1, 0, 0}, {0, 1, 0}, {0, -1, 0}, {0, 0, 1}, {0, 0, -1}};
    constexpr unsigned triangles[] = {
        0, 2, 4, 0, 4, 3, 0, 3, 5, 0, 5, 2, 1, 2, 5, 1, 5, 3, 1, 3, 4, 1, 4, 2};
    assets::MeshAsset out;
    out.vertices.reserve(24);
    // PolyhedronGeometry detail=0 computes flat normals. UV azimuth/inclination
    // and pole/seam corrections are retained even though lamps sample no map.
    for (unsigned i = 0; i < 24; i += 3) {
        std::array<V, 3> p = {points[triangles[i]] * radius,
            points[triangles[i + 1]] * radius,
            points[triangles[i + 2]] * radius};
        const auto n = (p[2] - p[1]).cross(p[0] - p[1]).normalized();
        const auto center = (p[0] + p[1] + p[2]) * (1. / 3);
        const double azimuth = std::atan2(center.z, -center.x);
        std::array<ProfilePoint, 3> uv;
        for (unsigned j = 0; j < 3; ++j) {
            double u = std::atan2(p[j].z, -p[j].x) / (2 * pi) + .5;
            const double v = 1 - (std::atan2(-p[j].y, std::hypot(p[j].x, p[j].z)) / pi + .5);
            if (azimuth < 0 && u == 1)
                u -= 1;
            if (p[j].x == 0 && p[j].z == 0)
                u = azimuth / (2 * pi) + .5;
            uv[j] = {u, v};
        }
        const double maximum = std::max({uv[0][0], uv[1][0], uv[2][0]}),
                     minimum = std::min({uv[0][0], uv[1][0], uv[2][0]});
        if (maximum > .9 && minimum < .1)
            for (auto& u : uv)
                if (u[0] < .2)
                    u[0] += 1;
        for (unsigned j = 0; j < 3; ++j)
            out.vertices.push_back(vertex(p[j], n, uv[j][0], uv[j][1]));
    }
    SourceGeometryFactory::refreshBounds(out);
    return out;
}

BackdropMesh SourceBackdropGeometry::build(const Y::Node& n) const
{
    Y::onlyKeys(n, {"kind", "args", "transforms"});
    const auto kind = Y::text(n, "kind");
    const auto& a = Y::sequence(n, "args");
    const auto v = [&](unsigned i) {
        require(i < a.size(), "JIMAO-BACKDROP-GEOMETRY-ARGS");
        return Y::number(a[i]);
    };
    BackdropMesh out;
    if (kind == "shipHull") {
        require(a.size() == 1 && v(0) >= 0 && v(0) <= 1 && v(0) == std::floor(v(0)),
            "JIMAO-BACKDROP-HULL-ARGS");
        out = shipHull(unsigned(v(0)));
    } else if (kind == "skylineContainers") {
        require(a.empty(), "JIMAO-BACKDROP-SKYLINE-ARGS");
        out = skylineContainers();
    } else if (kind == "shipPatch") {
        require(a.size() == 8, "JIMAO-BACKDROP-PATCH-ARGS");
        require(v(4) == -1 || v(4) == 1, "JIMAO-BACKDROP-PATCH-SIDE");
        out.mesh = shipPatch(v(0), v(1), v(2), v(3), int(v(4)), v(5), count(v(6)), count(v(7)));
    } else if (kind == "capsule") {
        require(a.size() >= 4 && a.size() <= 5, "JIMAO-BACKDROP-CAPSULE-ARGS");
        out.mesh = capsule(v(0), v(1), count(v(2)), count(v(3)), a.size() == 5 ? count(v(4)) : 1);
    } else if (kind == "octahedron") {
        require(a.size() == 2 && v(1) == 0, "JIMAO-BACKDROP-OCTAHEDRON-ARGS");
        out.mesh = octahedron(v(0), 0);
    } else if (kind == "plane") {
        require(a.size() == 2, "JIMAO-BACKDROP-PLANE-ARGS");
        out.mesh = factory_.plane(v(0), v(1));
    } else {
        out.mesh = recipes_.build(n);
        return out;
    }
    SourceGeometryRecipe::applyTransforms(out.mesh, n);
    return out;
}
} // namespace arp::jimao::native
