#include "assets/mesh/polygon_triangulator.h"
#include "core/diagnostics/diagnostic_error.h"
#include "source_geometry.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace arp::jimao::native {
namespace {
constexpr double pi = 3.14159265358979323846;

void require(bool v, const char* d)
{
    if (!v)
        throw core::DiagnosticError(d);
}

ProfilePoint bevelVector(ProfilePoint p, ProfilePoint before, ProfilePoint after)
{
    const double x = p[0] - before[0], y = p[1] - before[1], X = after[0] - p[0],
                 Y = after[1] - p[1], length = x * x + y * y, cross = x * Y - y * X;
    double a, b, divisor;
    if (std::abs(cross) > std::numeric_limits<double>::epsilon()) {
        const double l = std::sqrt(length), L = std::hypot(X, Y), u = before[0] - y / l,
                     v = before[1] + x / l, U = after[0] - Y / L, V = after[1] + X / L,
                     t = ((U - u) * Y - (V - v) * X) / cross;
        a = u + x * t - p[0];
        b = v + y * t - p[1];
        const double norm = a * a + b * b;
        if (norm <= 2)
            return {a, b};
        divisor = std::sqrt(norm / 2);
    } else {
        const auto epsilon = std::numeric_limits<double>::epsilon();
        const bool same = x > epsilon ? X > epsilon
            : x < -epsilon            ? X < -epsilon
                                      : std::copysign(1., y) == std::copysign(1., Y);
        if (same) {
            a = -y;
            b = x;
            divisor = std::sqrt(length);
        } else {
            a = x;
            b = y;
            divisor = std::sqrt(length / 2);
        }
    }
    require(divisor > 0 && std::isfinite(divisor), "JIMAO-GEOMETRY-BEVEL-VECTOR");
    return {a / divisor, b / divisor};
}
} // namespace

assets::MeshAsset SourceGeometryFactory::shapeExtrusion(std::span<const ProfilePoint> outer,
    double depth,
    std::optional<MappedPoint> circle,
    unsigned curveSegments) const
{
    core::pmr::Vector<core::pmr::Vector<ProfilePoint>> contours{&core::defaultCpuMemoryResource()};
    contours.emplace_back(outer.begin(), outer.end());
    if (circle) {
        const auto [x, y, r] = *circle;
        require(std::isfinite(x) && std::isfinite(y) && std::isfinite(r) && r > 0
                && curveSegments >= 2 && curveSegments <= budget_.vertices / 2,
            "JIMAO-GEOMETRY-SHAPE-APERTURE");
        contours.emplace_back();
        auto& hole = contours.back();
        hole.reserve(curveSegments * 2);
        for (unsigned i = 0; i < curveSegments * 2; ++i) {
            const double a = -pi * i / curveSegments;
            hole.push_back({x + r * std::cos(a), y + r * std::sin(a)});
        }
    }
    return beveledShape(contours, depth, 0);
}

assets::MeshAsset SourceGeometryFactory::beveledShape(
    std::span<const core::pmr::Vector<ProfilePoint>> input, double depth, double bevel) const
{
    require(
        !input.empty() && std::isfinite(depth) && depth > 0 && std::isfinite(bevel) && bevel >= 0,
        "JIMAO-GEOMETRY-EXTRUSION");
    core::pmr::Vector<assets::PolygonRing> contours{&core::defaultCpuMemoryResource()},
        caps{&core::defaultCpuMemoryResource()}, movements{&core::defaultCpuMemoryResource()};
    std::size_t points = 0;
    for (std::size_t r = 0; r < input.size(); ++r) {
        contours.emplace_back(input[r].begin(), input[r].end());
        auto& ring = contours.back();
        if (ring.size() > 1 && ring.front() == ring.back())
            ring.pop_back();
        require(ring.size() >= 3 && ring.size() <= budget_.vertices
                && points <= budget_.vertices - ring.size(),
            "JIMAO-GEOMETRY-CONTOUR-BUDGET");
        points += ring.size();
        double area = 0;
        for (std::size_t i = 0; i < ring.size(); ++i) {
            const auto a = ring[i], b = ring[(i + 1) % ring.size()];
            area += a[0] * b[1] - a[1] * b[0];
        }
        if ((r == 0 && area > 0) || (r != 0 && area < 0))
            std::reverse(ring.begin(), ring.end());
        movements.emplace_back();
        caps.emplace_back();
        for (std::size_t i = 0; i < ring.size(); ++i) {
            const auto movement = bevelVector(
                ring[i], ring[(i + ring.size() - 1) % ring.size()], ring[(i + 1) % ring.size()]);
            movements.back().push_back(movement);
            caps.back().push_back(
                {ring[i][0] - movement[0] * bevel, ring[i][1] - movement[1] * bevel});
        }
    }
    // ExtrudeGeometry triangulates the original Shape contours once. Its bevel
    // layers reuse those indices even when offset rings overlap at narrow ribs.
    const auto indices =
        assets::PolygonTriangulator::triangulate(contours, {budget_.vertices, budget_.indices});
    const std::size_t layers = bevel > 0 ? 4 : 2, sideVertices = points * (layers - 1) * 6,
                      capVertices = indices.size() * 2;
    require(sideVertices <= budget_.vertices && capVertices <= budget_.vertices - sideVertices,
        "JIMAO-GEOMETRY-EXTRUSION-BUDGET");
    core::pmr::Vector<MappedPoint> positions{&core::defaultCpuMemoryResource()};
    positions.reserve(points * layers);
    for (std::size_t layer = 0; layer < layers; ++layer) {
        const bool cap = bevel > 0 && (layer == 0 || layer == 3);
        const double z = bevel > 0 ? (layer == 0          ? -bevel
                                             : layer == 1 ? 0
                                             : layer == 2 ? depth
                                                          : depth + bevel)
                                   : (layer ? depth : 0);
        for (std::size_t r = 0; r < contours.size(); ++r)
            for (std::size_t i = 0; i < contours[r].size(); ++i) {
                const auto p = cap ? caps[r][i] : contours[r][i];
                positions.push_back({p[0], p[1], z});
            }
    }
    assets::MeshAsset mesh;
    mesh.vertices.reserve(sideVertices + capVertices);
    const auto emit = [&](std::size_t a, ProfilePoint uv) {
        const auto p = positions[a];
        assets::MeshVertex v{};
        for (unsigned j = 0; j < 3; ++j)
            v.position[j] = float(p[j]);
        v.uv[0] = float(uv[0]);
        v.uv[1] = float(uv[1]);
        mesh.vertices.push_back(v);
    };
    for (std::size_t i = 0; i < indices.size(); i += 3)
        for (unsigned j : {2u, 1u, 0u}) {
            const auto k = indices[i + j];
            emit(k, {positions[k][0], positions[k][1]});
        }
    for (std::size_t i = 0; i < indices.size(); i += 3)
        for (unsigned j = 0; j < 3; ++j) {
            const auto k = indices[i + j] + points * (layers - 1);
            emit(k, {positions[k][0], positions[k][1]});
        }
    std::size_t offset = 0;
    for (const auto& ring : contours) {
        for (std::size_t k = ring.size(); k-- > 0;) {
            const auto previous = k ? k - 1 : ring.size() - 1;
            for (std::size_t layer = 0; layer + 1 < layers; ++layer) {
                const auto a = offset + k + points * layer, b = offset + previous + points * layer,
                           c = b + points, d = a + points;
                const bool horizontal = std::abs(positions[a][1] - positions[b][1]) < .01;
                const auto uv = [&](std::size_t i) {
                    return ProfilePoint{positions[i][horizontal ? 0 : 1], 1 - positions[i][2]};
                };
                emit(a, uv(a));
                emit(b, uv(b));
                emit(d, uv(d));
                emit(b, uv(b));
                emit(c, uv(c));
                emit(d, uv(d));
            }
        }
        offset += ring.size();
    }
    recomputeNormals(mesh);
    refreshBounds(mesh);
    return mesh;
}
} // namespace arp::jimao::native
