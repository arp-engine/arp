#include "source_model_geometry.h"

#include "core/diagnostics/diagnostic_error.h"

#include <algorithm>
#include <cmath>

namespace arp::jimao::native {
namespace {
void require(bool v, const char* d)
{
    if (!v)
        throw core::DiagnosticError(d);
}
} // namespace

SourceModelGeometry::SourceModelGeometry(GeometryBudget budget) : budget_(budget)
{}

void SourceModelGeometry::vertex(core::Vec3 p, core::Vec3 c, double multiplier)
{
    vertex(MappedPoint{p.x, p.y, p.z}, c, multiplier);
}

void SourceModelGeometry::vertex(MappedPoint p, core::Vec3 c, double multiplier)
{
    require(data_.mesh.vertices.size() < budget_.vertices && std::isfinite(multiplier),
        "JIMAO-MODEL-VERTEX-BUDGET");
    assets::MeshVertex v{};
    for (unsigned i = 0; i < 3; ++i) {
        v.position[i] = float(p[i]);
        require(std::isfinite(v.position[i]), "JIMAO-MODEL-POSITION");
    }
    const core::Vec3 color{
        float(c.x * multiplier), float(c.y * multiplier), float(c.z * multiplier)};
    require(std::isfinite(color.x) && std::isfinite(color.y) && std::isfinite(color.z),
        "JIMAO-MODEL-COLOR");
    data_.mesh.vertices.push_back(v);
    data_.colors.push_back(color);
}

void SourceModelGeometry::triangle(std::uint32_t a, std::uint32_t b, std::uint32_t c)
{
    require(
        data_.mesh.indices.size() + 3 <= budget_.indices && a < size() && b < size() && c < size(),
        "JIMAO-MODEL-TRIANGLE-BUDGET");
    data_.mesh.indices.insert(data_.mesh.indices.end(), {a, b, c});
}

SourceColoredGeometry SourceModelGeometry::finish()
{
    SourceGeometryFactory::recomputeNormals(data_.mesh);
    SourceGeometryFactory::refreshBounds(data_.mesh);
    return std::move(data_);
}

SourceColoredGeometry SourceModelGeometry::grid(unsigned columns, unsigned rows)
{
    require(
        columns >= 2 && rows >= 2 && std::uint64_t(columns) * rows == size(), "JIMAO-MODEL-GRID");
    for (unsigned j = 0; j + 1 < rows; ++j)
        for (unsigned i = 0; i + 1 < columns; ++i) {
            const auto a = j * columns + i, b = a + 1, c = a + columns, d = c + 1;
            triangle(a, b, c);
            triangle(b, d, c);
        }
    return finish();
}

SourceColoredGeometry SourceModelGeometry::rings(
    unsigned count, bool inward, std::span<const unsigned> collapse)
{
    require(count >= 3 && size() % count == 0 && size() / count >= 2, "JIMAO-MODEL-RINGS");
    const auto rows = size() / count;
    for (unsigned j = 0; j + 1 < rows; ++j)
        for (unsigned i = 0; i < count; ++i) {
            const auto a = j * count + i, b = j * count + (i + 1) % count, c = a + count,
                       d = b + count;
            if (inward) {
                triangle(a, b, c);
                triangle(b, d, c);
            } else {
                triangle(a, c, b);
                triangle(b, c, d);
            }
        }
    auto data = finish();
    for (const auto ring : collapse) {
        require(ring < rows, "JIMAO-MODEL-COLLAPSE-RING");
        double x = 0, y = 0, z = 0;
        for (unsigned i = 0; i < count; ++i) {
            const auto& v = data.mesh.vertices[ring * count + i];
            x += v.normal[0];
            y += v.normal[1];
            z += v.normal[2];
        }
        const double norm = std::hypot(x, y, z), divisor = norm ? norm : 1;
        for (unsigned i = 0; i < count; ++i) {
            auto& v = data.mesh.vertices[ring * count + i];
            v.normal[0] = float(x / divisor);
            v.normal[1] = float(y / divisor);
            v.normal[2] = float(z / divisor);
        }
    }
    return data;
}

void SourceModelGeometry::append(
    SourceColoredGeometry& to, const SourceColoredGeometry& from, GeometryBudget budget)
{
    const auto count =
        from.mesh.indices.empty() ? from.mesh.vertices.size() : from.mesh.indices.size();
    require(from.colors.size() == from.mesh.vertices.size() && count % 3 == 0
            && to.mesh.indices.empty() && count <= budget.vertices
            && to.mesh.vertices.size() <= budget.vertices - count,
        "JIMAO-MODEL-MERGE-BUDGET");
    to.mesh.vertices.reserve(to.mesh.vertices.size() + count);
    to.colors.reserve(to.colors.size() + count);
    for (std::size_t i = 0; i < count; ++i) {
        const auto index = from.mesh.indices.empty() ? i : from.mesh.indices[i];
        require(index < from.mesh.vertices.size(), "JIMAO-MODEL-MERGE-INDEX");
        to.mesh.vertices.push_back(from.mesh.vertices[index]);
        to.colors.push_back(from.colors[index]);
    }
    SourceGeometryFactory::refreshBounds(to.mesh);
}

void SourceModelGeometry::mirror(SourceColoredGeometry& data)
{
    for (auto& v : data.mesh.vertices) {
        v.position[0] *= -1;
        v.normal[0] *= -1;
    }
    if (data.mesh.indices.empty()) {
        for (std::size_t i = 0; i < data.mesh.vertices.size(); i += 3) {
            std::swap(data.mesh.vertices[i + 1], data.mesh.vertices[i + 2]);
            std::swap(data.colors[i + 1], data.colors[i + 2]);
        }
    } else
        for (std::size_t i = 0; i < data.mesh.indices.size(); i += 3)
            std::swap(data.mesh.indices[i + 1], data.mesh.indices[i + 2]);
    SourceGeometryFactory::refreshBounds(data.mesh);
}
} // namespace arp::jimao::native
