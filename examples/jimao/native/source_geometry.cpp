#include "source_geometry.h"

#include "core/diagnostics/diagnostic_error.h"
#include "core/math/polygon_validation.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace arp::jimao::native {
namespace {
constexpr double pi = 3.14159265358979323846;
using Vertex = assets::MeshVertex;

void require(bool condition, const char* diagnostic)
{
    if (!condition)
        throw core::DiagnosticError(diagnostic);
}

bool finite(double value)
{
    return std::isfinite(value);
}

void dimensions(double x, double y, double z = 1)
{
    require(finite(x) && finite(y) && finite(z) && x > 0 && y > 0 && z > 0,
        "JIMAO-GEOMETRY-DIMENSIONS");
}

MappedPoint normalized(MappedPoint value)
{
    const auto length = std::sqrt(value[0] * value[0] + value[1] * value[1] + value[2] * value[2]);
    if (length != 0)
        for (auto& component : value)
            component /= length;
    return value;
}

// Private double recipe arithmetic: core's runtime Vec3 is Float32. Keeping
// these operations here preserves the source curve's Float64/Float32 boundary.
double recipeDot(const MappedPoint& a, const MappedPoint& b)
{
    return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
}

MappedPoint recipeCross(const MappedPoint& a, const MappedPoint& b)
{
    return {a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]};
}

MappedPoint recipeRotate(MappedPoint v, MappedPoint axis, double angle)
{
    // Rodrigues rotation of a vector; no second CPU matrix representation.
    const double c = std::cos(angle), s = std::sin(angle), t = 1 - c;
    const double x = axis[0], y = axis[1], z = axis[2], tx = t * x, ty = t * y;
    return {(tx * x + c) * v[0] + (tx * y - s * z) * v[1] + (tx * z + s * y) * v[2],
        (tx * y + s * z) * v[0] + (ty * y + c) * v[1] + (ty * z - s * x) * v[2],
        (tx * z - s * y) * v[0] + (ty * z + s * x) * v[1] + (t * z * z + c) * v[2]};
}

// These sampling constants are the original Curve and Fn recipe, not quality
// guesses. The cache and Frenet work are bounded before mesh allocation.
class SourceTubeCurve final {
public:
    static constexpr unsigned arcDivisions = 200, maximumSegments = 400;

    SourceTubeCurve(const MappedPoint* points,
        std::size_t count,
        bool closed,
        double tension,
        bool centripetal = false)
        : points_(points), count_(count), closed_(closed), tension_(tension),
          centripetal_(centripetal)
    {
        auto previous = point(0);
        for (unsigned i = 1; i <= arcDivisions; ++i) {
            const auto p = point(double(i) / arcDivisions);
            const MappedPoint delta{p[0] - previous[0], p[1] - previous[1], p[2] - previous[2]};
            lengths_[i] = lengths_[i - 1] + std::sqrt(recipeDot(delta, delta));
            previous = p;
        }
        require(finite(length()) && length() > 0, "JIMAO-GEOMETRY-TUBE-DEGENERATE");
    }

    double length() const { return lengths_.back(); }

    MappedPoint pointAt(double u) const { return point(parameter(u)); }

    MappedPoint tangentAt(double u) const
    {
        const double t = parameter(u);
        const auto a = point(std::max(0.0, t - 1e-4)), b = point(std::min(1.0, t + 1e-4));
        MappedPoint delta{b[0] - a[0], b[1] - a[1], b[2] - a[2]};
        require(recipeDot(delta, delta) > 0, "JIMAO-GEOMETRY-TUBE-DEGENERATE");
        return normalized(delta);
    }

private:
    double parameter(double u) const
    {
        const double target = u * length();
        auto upper = std::lower_bound(lengths_.begin(), lengths_.end(), target);
        require(upper != lengths_.end(), "JIMAO-GEOMETRY-TUBE-ARCLENGTH");
        const auto index = std::size_t(upper - lengths_.begin());
        if (*upper == target)
            return double(index) / arcDivisions;
        require(index > 0, "JIMAO-GEOMETRY-TUBE-ARCLENGTH");
        const double lower = lengths_[index - 1], fraction = (target - lower) / (*upper - lower);
        return (double(index - 1) + fraction) / arcDivisions;
    }

    MappedPoint point(double t) const
    {
        const double segment = double(count_ - (closed_ ? 0 : 1)) * t;
        auto index = static_cast<std::size_t>(std::floor(segment));
        double weight = segment - double(index);
        if (closed_) {
            if (index == 0)
                index += count_;
        } else if (weight == 0 && index == count_ - 1) {
            index = count_ - 2;
            weight = 1;
        }
        MappedPoint scratch{};
        const MappedPoint* before;
        if (closed_ || index > 0)
            before = &points_[(index - 1) % count_];
        else {
            for (unsigned axis = 0; axis < 3; ++axis)
                scratch[axis] = points_[0][axis] - points_[1][axis] + points_[0][axis];
            before = &scratch;
        }
        const auto& a = points_[index % count_];
        const auto& b = points_[(index + 1) % count_];
        const MappedPoint* after;
        if (closed_ || index + 2 < count_)
            after = &points_[(index + 2) % count_];
        else {
            // The source shares its scratch endpoint, including count==2.
            for (unsigned axis = 0; axis < 3; ++axis)
                scratch[axis] = points_[count_ - 1][axis] - points_[count_ - 2][axis]
                    + points_[count_ - 1][axis];
            after = &scratch;
        }
        MappedPoint result{};
        const double squared = weight * weight, cubed = squared * weight;
        const auto interval = [](const MappedPoint& p, const MappedPoint& q) {
            double squared = 0;
            for (unsigned i = 0; i < 3; ++i)
                squared += (p[i] - q[i]) * (p[i] - q[i]);
            return std::pow(squared, .25);
        };
        double dt0 = 1, dt1 = 1, dt2 = 1;
        if (centripetal_) {
            dt0 = interval(*before, a);
            dt1 = interval(a, b);
            dt2 = interval(b, *after);
            // Original CatmullRomCurve3's repeated-point interval contract.
            if (dt1 < 1e-4)
                dt1 = 1;
            if (dt0 < 1e-4)
                dt0 = dt1;
            if (dt2 < 1e-4)
                dt2 = dt1;
        }
        for (unsigned axis = 0; axis < 3; ++axis) {
            const double v0 = centripetal_
                ? ((a[axis] - (*before)[axis]) / dt0 - (b[axis] - (*before)[axis]) / (dt0 + dt1)
                      + (b[axis] - a[axis]) / dt1)
                    * dt1
                : tension_ * (b[axis] - (*before)[axis]),
                         v1 = centripetal_
                ? ((b[axis] - a[axis]) / dt1 - ((*after)[axis] - a[axis]) / (dt1 + dt2)
                      + ((*after)[axis] - b[axis]) / dt2)
                    * dt1
                : tension_ * ((*after)[axis] - a[axis]);
            const double c2 = -3 * a[axis] + 3 * b[axis] - 2 * v0 - v1,
                         c3 = 2 * a[axis] - 2 * b[axis] + v0 + v1;
            result[axis] = a[axis] + v0 * weight + c2 * squared + c3 * cubed;
        }
        return result;
    }

    const MappedPoint* points_;
    std::size_t count_;
    bool closed_;
    double tension_;
    bool centripetal_;
    std::array<double, arcDivisions + 1> lengths_{};
};

Vertex vertex(MappedPoint position, MappedPoint normal, ProfilePoint uv)
{
    Vertex result;
    for (unsigned axis = 0; axis < 3; ++axis) {
        require(finite(position[axis]) && finite(normal[axis]), "JIMAO-GEOMETRY-NONFINITE");
        result.position[axis] = static_cast<float>(position[axis]);
        result.normal[axis] = static_cast<float>(normal[axis]);
        require(std::isfinite(result.position[axis]) && std::isfinite(result.normal[axis]),
            "JIMAO-GEOMETRY-FLOAT32-RANGE");
    }
    for (unsigned axis = 0; axis < 2; ++axis) {
        result.uv[axis] = static_cast<float>(uv[axis]);
        require(std::isfinite(result.uv[axis]), "JIMAO-GEOMETRY-UV-RANGE");
    }
    return result;
}

void triangle(assets::MeshAsset& mesh, std::uint32_t a, std::uint32_t b, std::uint32_t c)
{
    mesh.indices.insert(mesh.indices.end(), {a, b, c});
}

void worldUv(Vertex& v)
{
    if (std::abs(v.normal[0]) > .5f) {
        v.uv[0] = v.position[2];
        v.uv[1] = v.position[1];
    } else if (std::abs(v.normal[1]) > .5f) {
        v.uv[0] = v.position[0];
        v.uv[1] = v.position[2];
    } else {
        v.uv[0] = v.position[0];
        v.uv[1] = v.position[1];
    }
}

void anchor(assets::MeshAsset& mesh, double height, GeometryAnchor origin)
{
    require(origin == GeometryAnchor::Center || origin == GeometryAnchor::Bottom,
        "JIMAO-GEOMETRY-ANCHOR");
    if (origin == GeometryAnchor::Bottom)
        for (auto& v : mesh.vertices)
            v.position[1] = static_cast<float>(double(v.position[1]) + height / 2);
}

MappedPoint faceNormal(const Vertex& a, const Vertex& b, const Vertex& c)
{
    const double ux = double(c.position[0]) - b.position[0];
    const double uy = double(c.position[1]) - b.position[1];
    const double uz = double(c.position[2]) - b.position[2];
    const double vx = double(a.position[0]) - b.position[0];
    const double vy = double(a.position[1]) - b.position[1];
    const double vz = double(a.position[2]) - b.position[2];
    return {uy * vz - uz * vy, uz * vx - ux * vz, ux * vy - uy * vx};
}

void flatNormals(assets::MeshAsset& mesh)
{
    for (std::size_t i = 0; i < mesh.vertices.size(); i += 3) {
        auto normal = faceNormal(mesh.vertices[i], mesh.vertices[i + 1], mesh.vertices[i + 2]);
        // computeVertexNormals writes unnormalized Float32 before normalizing.
        for (auto& component : normal)
            component = static_cast<float>(component);
        normal = normalized(normal);
        for (unsigned corner = 0; corner < 3; ++corner)
            for (unsigned axis = 0; axis < 3; ++axis)
                mesh.vertices[i + corner].normal[axis] = static_cast<float>(normal[axis]);
    }
}

void finish(assets::MeshAsset& mesh)
{
    for (const auto& vertex : mesh.vertices) {
        for (auto value : vertex.position)
            require(std::isfinite(value), "JIMAO-GEOMETRY-NONFINITE");
        for (auto value : vertex.normal)
            require(std::isfinite(value), "JIMAO-GEOMETRY-NONFINITE");
        for (auto value : vertex.uv)
            require(std::isfinite(value), "JIMAO-GEOMETRY-NONFINITE");
    }
    // Rendering adapters choose draw vs drawIndexed from the index container;
    // non-indexed streams have no indexed submesh records.
    mesh.submeshes.clear();
    if (!mesh.indices.empty()) {
        mesh.submeshes.push_back({0, static_cast<std::uint32_t>(mesh.indices.size()), 0});
        require(mesh.recomputeBounds(), "JIMAO-GEOMETRY-BOUNDS");
    } else {
        mesh.bounds.valid = !mesh.vertices.empty();
        for (unsigned axis = 0; axis < 3; ++axis) {
            mesh.bounds.min[axis] = std::numeric_limits<float>::max();
            mesh.bounds.max[axis] = std::numeric_limits<float>::lowest();
            for (const auto& v : mesh.vertices) {
                mesh.bounds.min[axis] = std::min(mesh.bounds.min[axis], v.position[axis]);
                mesh.bounds.max[axis] = std::max(mesh.bounds.max[axis], v.position[axis]);
            }
        }
    }
}
} // namespace

SourceGeometryFactory::SourceGeometryFactory(GeometryBudget budget) : budget_(budget)
{
    require(budget.vertices > 0 && budget.indices > 0
            && budget.vertices <= std::numeric_limits<std::uint32_t>::max()
            && budget.indices <= std::numeric_limits<std::uint32_t>::max(),
        "JIMAO-GEOMETRY-BUDGET");
}

void SourceGeometryFactory::refreshBounds(assets::MeshAsset& mesh)
{
    finish(mesh);
}

assets::MeshAsset SourceGeometryFactory::flatShaded(assets::MeshAsset source) const
{
    const auto count = source.indices.empty() ? source.vertices.size() : source.indices.size();
    require(count % 3 == 0, "JIMAO-GEOMETRY-TRIANGLE-STREAM");
    auto mesh = allocate(count, 0);
    if (source.indices.empty())
        mesh.vertices = std::move(source.vertices);
    else
        for (auto index : source.indices) {
            require(index < source.vertices.size(), "JIMAO-GEOMETRY-INDEX");
            mesh.vertices.push_back(source.vertices[index]);
        }
    flatNormals(mesh);
    finish(mesh);
    return mesh;
}

assets::MeshAsset SourceGeometryFactory::allocate(std::size_t vertices, std::size_t indices) const
{
    require(vertices <= budget_.vertices && indices <= budget_.indices, "JIMAO-GEOMETRY-BUDGET");
    auto* resource = &core::defaultCpuMemoryResource();
    assets::MeshAsset mesh{core::pmr::Vector<Vertex>{resource},
        core::pmr::Vector<std::uint32_t>{resource},
        core::pmr::Vector<assets::Submesh>{resource}};
    mesh.vertices.reserve(vertices);
    mesh.indices.reserve(indices);
    mesh.submeshes.reserve(1);
    return mesh;
}

assets::MeshAsset SourceGeometryFactory::boxGrid(
    double width, double height, double depth, unsigned sx, unsigned sy, unsigned sz) const
{
    dimensions(width, height, depth);
    require(sx && sy && sz, "JIMAO-GEOMETRY-BOX-SEGMENTS");
    std::size_t vertices = 0, indices = 0;
    for (const auto pair : {std::array<std::size_t, 2>{sx, sy}, {sx, sz}, {sy, sz}}) {
        require(pair[0] < budget_.vertices && pair[1] < budget_.vertices
                && pair[0] + 1 <= budget_.vertices / (pair[1] + 1)
                && pair[0] <= budget_.indices / 6 / pair[1],
            "JIMAO-GEOMETRY-BUDGET");
        vertices += 2 * (pair[0] + 1) * (pair[1] + 1);
        indices += 12 * pair[0] * pair[1];
    }
    auto mesh = allocate(vertices, indices);
    const auto plane = [&](unsigned u,
                           unsigned v,
                           unsigned w,
                           double udir,
                           double vdir,
                           double sizeU,
                           double sizeV,
                           double sizeW,
                           unsigned segmentsU,
                           unsigned segmentsV) {
        const auto base = static_cast<std::uint32_t>(mesh.vertices.size());
        for (unsigned y = 0; y <= segmentsV; ++y)
            for (unsigned x = 0; x <= segmentsU; ++x) {
                MappedPoint p{}, n{};
                p[u] = (x * (sizeU / segmentsU) - sizeU / 2) * udir;
                p[v] = (y * (sizeV / segmentsV) - sizeV / 2) * vdir;
                p[w] = sizeW / 2;
                n[w] = sizeW > 0 ? 1 : -1;
                auto result = vertex(p, n, {});
                worldUv(result);
                mesh.vertices.push_back(result);
            }
        for (unsigned y = 0; y < segmentsV; ++y)
            for (unsigned x = 0; x < segmentsU; ++x) {
                const auto a = base + x + (segmentsU + 1) * y;
                const auto b = a + segmentsU + 1;
                triangle(mesh, a, b, a + 1);
                triangle(mesh, b, b + 1, a + 1);
            }
    };
    plane(2, 1, 0, -1, -1, depth, height, width, sz, sy);
    plane(2, 1, 0, 1, -1, depth, height, -width, sz, sy);
    plane(0, 2, 1, 1, 1, width, depth, height, sx, sz);
    plane(0, 2, 1, 1, -1, width, depth, -height, sx, sz);
    plane(0, 1, 2, 1, -1, width, height, depth, sx, sy);
    plane(0, 1, 2, -1, -1, width, height, -depth, sx, sy);
    return mesh;
}

assets::MeshAsset SourceGeometryFactory::box(double w, double h, double d, GeometryAnchor a) const
{
    auto mesh = boxGrid(w, h, d, 1, 1, 1);
    anchor(mesh, h, a);
    finish(mesh);
    return mesh;
}

assets::MeshAsset SourceGeometryFactory::roundedBox(
    double w, double h, double d, double radius, GeometryAnchor origin) const
{
    require(finite(radius) && radius >= 0, "JIMAO-GEOMETRY-RADIUS");
    auto mesh = boxGrid(w, h, d, 3, 3, 3);
    radius = std::min({radius, w / 2 - 1e-4, h / 2 - 1e-4, d / 2 - 1e-4});
    const MappedPoint half{w / 2, h / 2, d / 2};
    for (auto& v : mesh.vertices) {
        MappedPoint p{}, inner{}, normal{};
        unsigned outerAxes = 0;
        for (unsigned axis = 0; axis < 3; ++axis) {
            const double sign = (v.position[axis] > 0) - (v.position[axis] < 0);
            p[axis] = sign
                * (std::abs(v.position[axis]) > half[axis] - 1e-5 ? half[axis]
                                                                  : half[axis] - radius);
            inner[axis] = std::max(-(half[axis] - radius), std::min(half[axis] - radius, p[axis]));
            normal[axis] = p[axis] - inner[axis];
            outerAxes += std::abs(p[axis]) > half[axis] - 1e-5;
        }
        const double lengthSq =
            normal[0] * normal[0] + normal[1] * normal[1] + normal[2] * normal[2];
        if (lengthSq > 1e-10 && outerAxes >= 2) {
            normal = normalized(normal);
            for (unsigned axis = 0; axis < 3; ++axis) {
                p[axis] = inner[axis] + normal[axis] * radius;
                v.normal[axis] = static_cast<float>(normal[axis]);
            }
        }
        for (unsigned axis = 0; axis < 3; ++axis)
            v.position[axis] = static_cast<float>(p[axis]);
        const auto x = std::abs(v.normal[0]), y = std::abs(v.normal[1]), z = std::abs(v.normal[2]);
        // Original UV uses the double local position, after normal Float32 write.
        const unsigned axis = x >= y && x >= z ? 0 : y >= x && y >= z ? 1 : 2;
        v.uv[0] = static_cast<float>(axis == 0 ? p[2] : p[0]);
        v.uv[1] = static_cast<float>(axis == 1 ? p[2] : p[1]);
    }
    anchor(mesh, h, origin);
    finish(mesh);
    return mesh;
}

assets::MeshAsset SourceGeometryFactory::segmentedRoundedBox(double w,
    double h,
    double d,
    double radius,
    unsigned sx,
    unsigned sy,
    unsigned sz,
    GeometryAnchor origin,
    std::optional<BoxFace> removedFace) const
{
    require(finite(radius) && radius >= 0, "JIMAO-GEOMETRY-RADIUS");
    require(!removedFace || unsigned(*removedFace) < 6, "JIMAO-GEOMETRY-BOX-FACE");
    auto mesh = boxGrid(w, h, d, sx, sy, sz);
    radius = std::min({radius, w / 2 * .95, h / 2 * .95, d / 2 * .95});
    const MappedPoint half{w / 2, h / 2, d / 2};
    const std::array<unsigned, 3> segments{sx, sy, sz};
    for (auto& v : mesh.vertices) {
        MappedPoint p{}, inner{}, normal{};
        unsigned outerAxes = 0;
        for (unsigned axis = 0; axis < 3; ++axis) {
            const double x = v.position[axis], extent = half[axis];
            p[axis] = std::abs(x) > extent - 1e-6 || segments[axis] < 3
                ? x
                : (x * (extent - radius)) / (extent - (2 * extent) / segments[axis]);
            inner[axis] = std::clamp(p[axis], -(extent - radius), extent - radius);
            normal[axis] = p[axis] - inner[axis];
            outerAxes += std::abs(p[axis]) > extent - 1e-5;
        }
        if (outerAxes >= 2 && recipeDot(normal, normal) > 1e-12) {
            normal = normalized(normal);
            for (unsigned axis = 0; axis < 3; ++axis) {
                p[axis] = inner[axis] + normal[axis] * radius;
                v.normal[axis] = static_cast<float>(normal[axis]);
            }
        }
        for (unsigned axis = 0; axis < 3; ++axis)
            v.position[axis] = static_cast<float>(p[axis]);
        const auto x = std::abs(v.normal[0]), y = std::abs(v.normal[1]), z = std::abs(v.normal[2]);
        const unsigned axis = x >= y && x >= z ? 0 : y >= x && y >= z ? 1 : 2;
        v.uv[0] = static_cast<float>(axis == 0 ? p[2] : p[0]);
        v.uv[1] = static_cast<float>(axis == 1 ? p[2] : p[1]);
    }
    if (removedFace) {
        const std::array<std::size_t, 6> counts{6 * std::size_t(sz) * sy,
            6 * std::size_t(sz) * sy,
            6 * std::size_t(sx) * sz,
            6 * std::size_t(sx) * sz,
            6 * std::size_t(sx) * sy,
            6 * std::size_t(sx) * sy};
        std::size_t start = 0;
        for (unsigned face = 0; face < unsigned(*removedFace); ++face)
            start += counts[face];
        mesh.indices.erase(mesh.indices.begin() + start,
            mesh.indices.begin() + start + counts[unsigned(*removedFace)]);
    }
    anchor(mesh, h, origin);
    finish(mesh);
    return mesh;
}

assets::MeshAsset SourceGeometryFactory::ribbon(
    const MappedPoint* points, std::size_t count, MappedPoint halfWidth, bool doubleSurface) const
{
    require(points && count >= 2, "JIMAO-GEOMETRY-RIBBON");
    for (double x : halfWidth)
        require(finite(x), "JIMAO-GEOMETRY-RIBBON");
    const std::size_t surfaces = doubleSurface ? 2 : 1;
    require(count <= budget_.vertices / 2 / surfaces && count - 1 <= budget_.indices / 6 / surfaces,
        "JIMAO-GEOMETRY-BUDGET");
    const double width = std::hypot(halfWidth[0], halfWidth[1], halfWidth[2]) * 2;
    require(finite(width) && width > 0, "JIMAO-GEOMETRY-RIBBON");
    auto mesh = allocate(count * 2 * surfaces, (count - 1) * 6 * surfaces);
    double distance = 0;
    for (std::size_t i = 0; i < count; ++i) {
        if (i)
            distance += std::hypot(points[i][0] - points[i - 1][0],
                points[i][1] - points[i - 1][1],
                points[i][2] - points[i - 1][2]);
        for (int sign : {-1, 1}) {
            MappedPoint p{};
            for (unsigned axis = 0; axis < 3; ++axis)
                p[axis] = points[i][axis] + sign * halfWidth[axis];
            mesh.vertices.push_back(vertex(p, {}, {distance, sign == -1 ? 0 : width}));
        }
    }
    for (std::uint32_t i = 0; i < count - 1; ++i) {
        const auto base = i * 2;
        triangle(mesh, base, base + 1, base + 3);
        triangle(mesh, base, base + 3, base + 2);
    }
    recomputeNormals(mesh);
    if (doubleSurface) {
        const auto vertexCount = mesh.vertices.size(), indexCount = mesh.indices.size();
        for (std::size_t i = 0; i < vertexCount; ++i) {
            auto v = mesh.vertices[i];
            for (auto& x : v.normal)
                x = -x;
            mesh.vertices.push_back(v);
        }
        for (std::size_t i = 0; i < indexCount; i += 3)
            triangle(mesh,
                std::uint32_t(vertexCount + mesh.indices[i]),
                std::uint32_t(vertexCount + mesh.indices[i + 2]),
                std::uint32_t(vertexCount + mesh.indices[i + 1]));
    }
    finish(mesh);
    return mesh;
}

assets::MeshAsset SourceGeometryFactory::seaSurface() const
{
    // kb/gv: the near quay grid grows geometrically into the horizon. Far quads
    // cover the remaining sea; this is not a uniform approximation.
    const auto grid = [&](double start, double end, double step, double growth, double maximum) {
        core::pmr::Vector<double> values{&core::defaultCpuMemoryResource()};
        const auto upperBound = std::size_t(std::ceil((end - start) / step)) + 2;
        require(upperBound <= budget_.vertices, "JIMAO-GEOMETRY-BUDGET");
        values.reserve(upperBound);
        values.push_back(start);
        while (start < end - .001) {
            start = std::min(end, start + step);
            values.push_back(start);
            step = std::min(maximum, step * growth);
        }
        return values;
    };
    const auto columns = grid(27.5, 880, .75, 1.075, 120);
    const auto outer = grid(48, 880, .9, 1.085, 120);
    const auto middle = grid(-48 + .9, 48 - .9, .9, 1, .9);
    core::pmr::Vector<double> rows{&core::defaultCpuMemoryResource()};
    rows.reserve(2 * outer.size() + middle.size());
    for (auto it = outer.rbegin(); it != outer.rend(); ++it)
        rows.push_back(-*it);
    rows.insert(rows.end(), middle.begin(), middle.end());
    rows.insert(rows.end(), outer.begin(), outer.end());
    auto mesh = allocate(
        columns.size() * rows.size() + 12, (columns.size() - 1) * (rows.size() - 1) * 6 + 18);
    for (double z : rows)
        for (double x : columns)
            mesh.vertices.push_back(vertex({x, -1.6, z}, {0, 1, 0}, {}));
    for (std::size_t row = 0; row < rows.size() - 1; ++row)
        for (std::size_t col = 0; col < columns.size() - 1; ++col) {
            const auto a = std::uint32_t(row * columns.size() + col), b = a + 1,
                       c = a + std::uint32_t(columns.size()), d = c + 1;
            triangle(mesh, a, c, b);
            triangle(mesh, b, c, d);
        }
    const auto quad = [&](double minX, double minZ, double maxX, double maxZ) {
        const auto base = std::uint32_t(mesh.vertices.size());
        for (const auto p : {ProfilePoint{minX, minZ}, {maxX, minZ}, {minX, maxZ}, {maxX, maxZ}})
            mesh.vertices.push_back(vertex({p[0], -1.6, p[1]}, {0, 1, 0}, {}));
        triangle(mesh, base, base + 2, base + 1);
        triangle(mesh, base + 1, base + 2, base + 3);
    };
    quad(-880, -880, 27.5, -158);
    quad(-880, 158, 27.5, 880);
    quad(-880, -158, -158, 158);
    finish(mesh);
    return mesh;
}

assets::MeshAsset SourceGeometryFactory::chamferBox(
    double w, double h, double d, double bevel, GeometryAnchor origin, ChamferProfile profile) const
{
    dimensions(w, h, d);
    require(finite(bevel), "JIMAO-GEOMETRY-BEVEL");
    require(profile == ChamferProfile::Structural || profile == ChamferProfile::Cargo,
        "JIMAO-GEOMETRY-CHAMFER-PROFILE");
    if (profile == ChamferProfile::Cargo) {
        require(bevel >= 0, "JIMAO-GEOMETRY-BEVEL");
        bevel = std::min({bevel, w * .45, h * .45, d * .45});
    } else
        bevel = std::max(.0005, std::min({bevel, w / 2 - .0001, h / 2 - .0001, d / 2 - .0001}));
    auto mesh = allocate(24, 132);
    mesh.vertices.resize(24);
    std::array<MappedPoint, 24> positions{};
    const auto corner = [](int x, int y, int z, unsigned axis) -> std::uint32_t {
        return ((x > 0 ? 1 : 0) + (y > 0 ? 2 : 0) + (z > 0 ? 4 : 0)) * 3 + axis;
    };
    for (int x : {-1, 1})
        for (int y : {-1, 1})
            for (int z : {-1, 1})
                for (unsigned axis = 0; axis < 3; ++axis) {
                    MappedPoint p{x * (w / 2 - bevel), y * (h / 2 - bevel), z * (d / 2 - bevel)};
                    MappedPoint n{};
                    n[axis] = axis == 0 ? x : axis == 1 ? y : z;
                    p[axis] = n[axis] * (axis == 0 ? w : axis == 1 ? h : d) / 2;
                    const ProfilePoint uv{axis == 0 ? p[2] : p[0], axis == 1 ? p[2] : p[1]};
                    mesh.vertices[corner(x, y, z, axis)] = vertex(p, n, uv);
                    positions[corner(x, y, z, axis)] = p;
                }
    if (profile == ChamferProfile::Cargo) {
        const auto oriented = [&](unsigned a, unsigned b, unsigned c, MappedPoint outward) {
            MappedPoint u{}, v{};
            for (unsigned axis = 0; axis < 3; ++axis) {
                u[axis] = positions[b][axis] - positions[a][axis];
                v[axis] = positions[c][axis] - positions[a][axis];
            }
            const double dot = (u[1] * v[2] - u[2] * v[1]) * outward[0]
                + (u[2] * v[0] - u[0] * v[2]) * outward[1]
                + (u[0] * v[1] - u[1] * v[0]) * outward[2];
            if (dot >= 0)
                triangle(mesh, a, b, c);
            else
                triangle(mesh, a, c, b);
        };
        const auto id = [](unsigned corner, unsigned axis) {
            return corner * 3 + axis;
        };
        for (unsigned axis = 0; axis < 3; ++axis) {
            const unsigned next = (axis + 1) % 3, last = (axis + 2) % 3;
            for (unsigned sign = 0; sign < 2; ++sign) {
                const unsigned corners[] = {sign << axis,
                    (sign << axis) | (1u << next),
                    (sign << axis) | (1u << next) | (1u << last),
                    (sign << axis) | (1u << last)};
                MappedPoint outward{};
                outward[axis] = sign ? 1 : -1;
                oriented(id(corners[0], axis), id(corners[1], axis), id(corners[2], axis), outward);
                oriented(id(corners[0], axis), id(corners[2], axis), id(corners[3], axis), outward);
            }
            for (unsigned sign = 0; sign < 2; ++sign)
                for (unsigned other = 0; other < 2; ++other) {
                    const unsigned a = (sign << next) | (other << last), b = a | (1u << axis);
                    MappedPoint outward{};
                    outward[next] = sign ? 1 : -1;
                    outward[last] = other ? 1 : -1;
                    oriented(id(a, next), id(b, next), id(b, last), outward);
                    oriented(id(a, next), id(b, last), id(a, last), outward);
                }
        }
        for (unsigned corner = 0; corner < 8; ++corner)
            oriented(id(corner, 0),
                id(corner, 1),
                id(corner, 2),
                {corner & 1 ? 1.0 : -1.0, corner & 2 ? 1.0 : -1.0, corner & 4 ? 1.0 : -1.0});
        anchor(mesh, h, origin);
        finish(mesh);
        return mesh;
    }
    const auto tri = [&](std::uint32_t a, std::uint32_t b, std::uint32_t c) {
        const auto n = faceNormal(mesh.vertices[a], mesh.vertices[b], mesh.vertices[c]);
        double dot = 0;
        for (unsigned axis = 0; axis < 3; ++axis)
            dot += n[axis]
                * (double(mesh.vertices[a].position[axis])
                    + (double(mesh.vertices[b].position[axis]) - mesh.vertices[a].position[axis]
                          + double(mesh.vertices[c].position[axis])
                          - mesh.vertices[a].position[axis])
                        / 3);
        if (dot >= 0)
            triangle(mesh, a, b, c);
        else
            triangle(mesh, a, c, b);
    };
    const auto quad = [&](std::uint32_t a, std::uint32_t b, std::uint32_t c, std::uint32_t e) {
        tri(a, b, c);
        tri(a, c, e);
    };
    constexpr std::array<std::array<int, 2>, 4> pairs{{{-1, -1}, {1, -1}, {1, 1}, {-1, 1}}};
    for (int x : {-1, 1}) {
        std::array<std::uint32_t, 4> a{}, b{}, c{};
        for (unsigned k = 0; k < 4; ++k) {
            const auto y = pairs[k][0], z = pairs[k][1];
            a[k] = corner(x, y, z, 0);
            b[k] = corner(y, x, z, 1);
            c[k] = corner(y, z, x, 2);
        }
        quad(a[0], a[1], a[2], a[3]);
        quad(b[0], b[1], b[2], b[3]);
        quad(c[0], c[1], c[2], c[3]);
    }
    for (int x : {-1, 1})
        for (int y : {-1, 1}) {
            quad(corner(-1, x, y, 1), corner(1, x, y, 1), corner(1, x, y, 2), corner(-1, x, y, 2));
            quad(corner(x, -1, y, 0), corner(x, 1, y, 0), corner(x, 1, y, 2), corner(x, -1, y, 2));
            quad(corner(x, y, -1, 0), corner(x, y, 1, 0), corner(x, y, 1, 1), corner(x, y, -1, 1));
        }
    for (int x : {-1, 1})
        for (int y : {-1, 1})
            for (int z : {-1, 1})
                tri(corner(x, y, z, 0), corner(x, y, z, 1), corner(x, y, z, 2));
    anchor(mesh, h, origin);
    finish(mesh);
    return mesh;
}

assets::MeshAsset SourceGeometryFactory::cylinder(double top,
    double bottom,
    double height,
    unsigned segments,
    bool open,
    GeometryAnchor origin,
    unsigned heightSegments) const
{
    require(finite(top) && finite(bottom) && top >= 0 && bottom >= 0 && top + bottom > 0
            && finite(height) && height > 0 && segments >= 3 && heightSegments >= 1,
        "JIMAO-GEOMETRY-CYLINDER");
    const std::size_t caps = open ? 0 : unsigned(top > 0) + unsigned(bottom > 0);
    require(std::size_t(heightSegments) < budget_.vertices / (std::size_t(segments) + 1),
        "JIMAO-GEOMETRY-CYLINDER-BUDGET");
    auto mesh = allocate((std::size_t(heightSegments) + 1) * (std::size_t(segments) + 1)
            + caps * (2 * std::size_t(segments) + 1),
        3 * std::size_t(segments)
            * (2 * std::size_t(heightSegments) - unsigned(top == 0) - unsigned(bottom == 0)
                + caps));
    for (unsigned y = 0; y <= heightSegments; ++y)
        for (unsigned x = 0; x <= segments; ++x) {
            const double u = double(x) / segments, theta = u * pi * 2,
                         v = double(y) / heightSegments;
            const double radius = v * (bottom - top) + top;
            const MappedPoint p{
                radius * std::sin(theta), -v * height + height / 2, radius * std::cos(theta)};
            const auto n = normalized({std::sin(theta), (bottom - top) / height, std::cos(theta)});
            // ot branches on the Float32 normal, including very steep cones.
            auto value = vertex(p, n, {u, 1.0 - v});
            if (std::abs(double(value.normal[1])) > .9) {
                value.uv[0] = value.position[0];
                value.uv[1] = value.position[2];
            } else {
                value.uv[0] = static_cast<float>(double(value.uv[0]) * pi * (top + bottom));
                value.uv[1] = value.position[1];
            }
            mesh.vertices.push_back(value);
        }
    for (unsigned x = 0; x < segments; ++x)
        for (unsigned y = 0; y < heightSegments; ++y) {
            const auto a = y * (segments + 1) + x;
            if (top > 0 || y != 0)
                triangle(mesh, a, a + segments + 1, a + 1);
            if (bottom > 0 || y != heightSegments - 1)
                triangle(mesh, a + segments + 1, a + segments + 2, a + 1);
        }
    if (!open)
        for (int sign : {1, -1}) {
            const auto radius = sign == 1 ? top : bottom;
            if (radius == 0)
                continue;
            const auto base = static_cast<std::uint32_t>(mesh.vertices.size());
            for (unsigned x = 0; x < segments; ++x)
                mesh.vertices.push_back(
                    vertex({0, height / 2 * sign, 0}, {0, double(sign), 0}, {}));
            for (unsigned x = 0; x <= segments; ++x) {
                const double theta = (double(x) / segments) * pi * 2;
                auto v =
                    vertex({radius * std::sin(theta), height / 2 * sign, radius * std::cos(theta)},
                        {0, double(sign), 0},
                        {});
                v.uv[0] = v.position[0];
                v.uv[1] = v.position[2];
                mesh.vertices.push_back(v);
            }
            for (unsigned x = 0; x < segments; ++x) {
                const auto rim = base + segments + x;
                if (sign == 1)
                    triangle(mesh, rim, rim + 1, base + x);
                else
                    triangle(mesh, rim + 1, rim, base + x);
            }
        }
    anchor(mesh, height, origin);
    finish(mesh);
    return mesh;
}

assets::MeshAsset SourceGeometryFactory::curvedDecal(
    double radius, double width, double height, unsigned segments) const
{
    dimensions(radius, width, height);
    require(segments && segments <= budget_.vertices / 2 - 1 && segments <= budget_.indices / 6,
        "JIMAO-GEOMETRY-DECAL-SEGMENTS");
    auto mesh = allocate((std::size_t(segments) + 1) * 2, std::size_t(segments) * 6);
    for (unsigned i = 0; i <= segments; ++i) {
        const double angle = (double(i) / segments - .5) * width / radius, s = std::sin(angle),
                     c = std::cos(angle);
        mesh.vertices.push_back(
            vertex({radius * s, -height / 2, radius * c}, {s, 0, c}, {double(i) / segments, 0}));
        mesh.vertices.push_back(
            vertex({radius * s, height / 2, radius * c}, {s, 0, c}, {double(i) / segments, 1}));
    }
    for (unsigned i = 0; i < segments; ++i) {
        const auto base = i * 2;
        triangle(mesh, base, base + 2, base + 3);
        triangle(mesh, base, base + 3, base + 1);
    }
    finish(mesh);
    return mesh;
}

assets::MeshAsset SourceGeometryFactory::openPolygonExtrusion(
    const ProfilePoint* points, std::size_t count, double depth, double softness) const
{
    dimensions(depth, 1);
    require(points && count >= 3 && count <= budget_.vertices / 4 && count <= budget_.indices / 6,
        "JIMAO-GEOMETRY-POLYGON");
    require(finite(softness) && softness >= 0 && softness <= pi, "JIMAO-GEOMETRY-POLYGON-SOFTNESS");
    core::pmr::Vector<ProfilePoint> normals{&core::defaultCpuMemoryResource()};
    core::pmr::Vector<double> distance{&core::defaultCpuMemoryResource()};
    normals.reserve(count);
    distance.reserve(count + 1);
    distance.push_back(0);
    for (std::size_t i = 0; i < count; ++i) {
        const auto& a = points[i];
        const auto& b = points[(i + 1) % count];
        require(finite(a[0]) && finite(a[1]), "JIMAO-GEOMETRY-POLYGON");
        const double x = b[0] - a[0], y = b[1] - a[1], length = std::hypot(x, y);
        require(length > 0, "JIMAO-GEOMETRY-POLYGON-EDGE");
        normals.push_back({y / length, -x / length});
        distance.push_back(distance.back() + length);
    }
    auto mesh = allocate(count * 4, count * 6);
    const auto normal = [&](std::size_t i, std::size_t adjacent) {
        auto value = normals[i];
        const auto other = normals[adjacent];
        if (value[0] * other[0] + value[1] * other[1] > std::cos(softness)) {
            value[0] += other[0];
            value[1] += other[1];
            const double length = std::hypot(value[0], value[1]);
            value[0] /= length;
            value[1] /= length;
        }
        return MappedPoint{value[0], value[1], 0};
    };
    for (std::size_t i = 0; i < count; ++i) {
        const auto& a = points[i];
        const auto& b = points[(i + 1) % count];
        const auto n = normal(i, (i + count - 1) % count), m = normal(i, (i + 1) % count);
        const auto base = unsigned(mesh.vertices.size());
        mesh.vertices.push_back(vertex({a[0], a[1], depth / 2}, n, {distance[i], depth / 2}));
        mesh.vertices.push_back(vertex({a[0], a[1], -depth / 2}, n, {distance[i], -depth / 2}));
        mesh.vertices.push_back(vertex({b[0], b[1], -depth / 2}, m, {distance[i + 1], -depth / 2}));
        mesh.vertices.push_back(vertex({b[0], b[1], depth / 2}, m, {distance[i + 1], depth / 2}));
        triangle(mesh, base, base + 1, base + 2);
        triangle(mesh, base, base + 2, base + 3);
    }
    finish(mesh);
    return mesh;
}

assets::MeshAsset SourceGeometryFactory::convexPolygonExtrusion(
    const ProfilePoint* points, std::size_t count, double depth, double softness) const
{
    require(points && count >= 3 && count <= budget_.vertices / 6 && count <= budget_.indices / 12,
        "JIMAO-GEOMETRY-POLYGON-BUDGET");
    core::pmr::Vector<core::Vec2> contour{&core::defaultCpuMemoryResource()};
    contour.reserve(count);
    for (std::size_t i = 0; i < count; ++i)
        contour.push_back({float(points[i][0]), float(points[i][1])});
    require(core::strictlyConvexCcw(contour), "JIMAO-GEOMETRY-POLYGON-CONVEX-CCW");
    return polygonExtrusion(points, count, depth, softness);
}

assets::MeshAsset SourceGeometryFactory::polygonExtrusion(
    const ProfilePoint* points, std::size_t count, double depth, double softness) const
{
    require(points && count >= 3 && count <= budget_.vertices / 6 && count <= budget_.indices / 12,
        "JIMAO-GEOMETRY-POLYGON-BUDGET");
    core::pmr::Vector<core::Vec2> contour{&core::defaultCpuMemoryResource()};
    contour.reserve(count);
    double area = 0;
    for (std::size_t i = 0; i < count; ++i) {
        const auto& a = points[i];
        const auto& b = points[(i + 1) % count];
        require(finite(a[0]) && finite(a[1]), "JIMAO-GEOMETRY-POLYGON");
        contour.push_back({float(a[0]), float(a[1])});
        area += a[0] * b[1] - b[0] * a[1];
    }
    require(
        area > 0 && core::simplePolyline(contour, true, 0), "JIMAO-GEOMETRY-POLYGON-SIMPLE-CCW");
    auto mesh = openPolygonExtrusion(points, count, depth, softness);
    mesh.vertices.reserve(count * 6);
    mesh.indices.reserve(count * 6 + (count - 2) * 6);
    core::pmr::Vector<std::uint32_t> ring{&core::defaultCpuMemoryResource()};
    ring.reserve(count);
    for (int sign : {1, -1}) {
        const auto base = std::uint32_t(mesh.vertices.size());
        for (std::size_t i = 0; i < count; ++i)
            mesh.vertices.push_back(vertex(
                {points[i][0], points[i][1], sign * depth / 2}, {0, 0, double(sign)}, points[i]));
        ring.clear();
        for (std::size_t i = 0; i < count; ++i)
            ring.push_back(unsigned(i));
        const auto turn = [&](std::size_t a, std::size_t b, std::size_t c) {
            const auto& p = points[ring[a]];
            const auto& q = points[ring[b]];
            const auto& r = points[ring[c]];
            return (q[0] - p[0]) * (r[1] - q[1]) - (q[1] - p[1]) * (r[0] - q[0]);
        };
        // The source Earcut linked list starts at the last contour vertex and
        // skips the next vertex after each ear. Invalid contours fail closed;
        // there is no intersection curing or guessed topology.
        std::size_t cursor = count - 1;
        std::size_t visited = 0;
        while (ring.size() > 2) {
            const auto before = (cursor + ring.size() - 1) % ring.size(),
                       after = (cursor + 1) % ring.size();
            bool ear = turn(before, cursor, after) > 0;
            const auto& a = points[ring[before]];
            const auto& b = points[ring[cursor]];
            const auto& c = points[ring[after]];
            for (std::size_t i = (after + 1) % ring.size(); ear && i != before;
                i = (i + 1) % ring.size()) {
                const auto& p = points[ring[i]];
                const bool inside =
                    (c[0] - p[0]) * (a[1] - p[1]) - (a[0] - p[0]) * (c[1] - p[1]) >= 0
                    && (a[0] - p[0]) * (b[1] - p[1]) - (b[0] - p[0]) * (a[1] - p[1]) >= 0
                    && (b[0] - p[0]) * (c[1] - p[1]) - (c[0] - p[0]) * (b[1] - p[1]) >= 0;
                if (inside
                    && turn((i + ring.size() - 1) % ring.size(), i, (i + 1) % ring.size()) <= 0)
                    ear = false;
            }
            if (!ear) {
                cursor = after;
                require(++visited < ring.size(), "JIMAO-GEOMETRY-POLYGON-EAR");
                continue;
            }
            if (sign > 0)
                triangle(mesh, base + ring[before], base + ring[cursor], base + ring[after]);
            else
                triangle(mesh, base + ring[before], base + ring[after], base + ring[cursor]);
            ring.erase(ring.begin() + cursor);
            cursor = (cursor + 1) % ring.size();
            visited = 0;
        }
    }
    finish(mesh);
    return mesh;
}

assets::MeshAsset SourceGeometryFactory::indexedSurface(std::span<const MappedPoint> positions,
    std::span<const ProfilePoint> uv,
    std::span<const std::uint32_t> indices) const
{
    require(!positions.empty() && positions.size() == uv.size() && !indices.empty()
            && indices.size() % 3 == 0,
        "JIMAO-GEOMETRY-SURFACE-ATTRIBUTES");
    auto mesh = allocate(positions.size(), indices.size());
    for (std::size_t i = 0; i < positions.size(); ++i) {
        for (const auto value : positions[i])
            require(finite(value), "JIMAO-GEOMETRY-SURFACE-POSITION");
        for (const auto value : uv[i])
            require(finite(value), "JIMAO-GEOMETRY-SURFACE-UV");
        mesh.vertices.push_back(vertex(positions[i], {}, uv[i]));
    }
    for (const auto index : indices) {
        require(index < positions.size(), "JIMAO-GEOMETRY-SURFACE-INDEX");
        mesh.indices.push_back(index);
    }
    recomputeNormals(mesh);
    finish(mesh);
    return mesh;
}

assets::MeshAsset SourceGeometryFactory::tire(
    double outer, double height, double inner, unsigned segments) const
{
    require(finite(outer) && finite(height) && finite(inner) && outer > inner && inner > 0
            && height > 0,
        "JIMAO-GEOMETRY-TIRE");
    const double section = outer - inner, groove = std::min(.011, section * .08);
    const ProfilePoint profile[] = {{inner, height * .18},
        {inner + section * .45, height * .035},
        {outer - section * .2, height * .02},
        {outer - section * .06, height * .07},
        {outer, height * .17},
        {outer, height * .17},
        {outer, height * .355},
        {outer - groove, height * .385},
        {outer, height * .415},
        {outer, height * .585},
        {outer - groove, height * .615},
        {outer, height * .645},
        {outer, height * .83},
        {outer, height * .83},
        {outer - section * .06, height * .93},
        {outer - section * .2, height * .98},
        {inner + section * .45, height * .965},
        {inner, height * .82},
        {inner, height * .82},
        {inner, height * .18}};
    std::array<double, std::size(profile)> distance{};
    for (unsigned i = 1; i < std::size(profile); ++i)
        distance[i] = distance[i - 1]
            + std::hypot(profile[i][0] - profile[i - 1][0], profile[i][1] - profile[i - 1][1]);
    const double middle = (distance[8] + distance[9]) * .5, tread = middle - distance[4],
                 side = distance[4] - distance[0];
    const double circumference = std::max(1.0, std::floor((2 * pi * outer) / .5 + .5)) * .5;
    auto mesh = revolvedProfile(profile, std::size(profile), segments);
    for (unsigned station = 0; station < std::size(profile); ++station) {
        const double d =
            station >= std::size(profile) - 2 ? -(tread + side) : distance[station] - middle;
        const double absolute = std::abs(d);
        const double uv = (d < 0          ? -1
                                  : d > 0 ? 1
                                          : 0)
            * (absolute <= tread + 1e-6 ? absolute / tread * .126
                                        : .126 + std::min(1.0, (absolute - tread) / side) * .022);
        for (unsigned ring = 0; ring <= segments; ++ring) {
            auto& vertex = mesh.vertices[station * (segments + 1) + ring];
            vertex.uv[0] = static_cast<float>(double(ring) / segments * circumference);
            vertex.uv[1] = static_cast<float>(uv);
        }
    }
    return mesh;
}

assets::MeshAsset SourceGeometryFactory::circularBoard(
    double radius, unsigned boards, unsigned board, double offsetU, double offsetV) const
{
    dimensions(radius, 1);
    require(boards > 0 && board < boards && finite(offsetU) && finite(offsetV),
        "JIMAO-GEOMETRY-BOARD-PROFILE");
    const double step = 2 * radius / boards, a = -radius + board * step + .003,
                 b = -radius + (board + 1) * step - .003;
    require(a < b && a >= -radius && b <= radius, "JIMAO-GEOMETRY-BOARD-SPACING");
    auto mesh = allocate(6, 12);
    for (double x : {a, (a + b) / 2, b}) {
        const double y = std::sqrt(std::max(0., radius * radius - x * x));
        mesh.vertices.push_back(vertex({x, -y, 0}, {0, 0, 1}, {-y + offsetU, x + offsetV}));
        mesh.vertices.push_back(vertex({x, y, 0}, {0, 0, 1}, {y + offsetU, x + offsetV}));
    }
    for (const auto i : {0u, 2u, 3u, 0u, 3u, 1u, 2u, 4u, 5u, 2u, 5u, 3u})
        mesh.indices.push_back(i);
    finish(mesh);
    return mesh;
}

assets::MeshAsset SourceGeometryFactory::torus(
    double radius, double tube, unsigned radial, unsigned tubular, double arc) const
{
    dimensions(radius, tube, arc);
    require(radial >= 3 && tubular >= 3
            && std::size_t(radial) < budget_.vertices / (std::size_t(tubular) + 1)
            && std::size_t(radial) <= budget_.indices / 6 / tubular,
        "JIMAO-GEOMETRY-TORUS-BUDGET");
    auto mesh =
        allocate((std::size_t(radial) + 1) * (tubular + 1), std::size_t(radial) * tubular * 6);
    for (unsigned j = 0; j <= radial; ++j)
        for (unsigned i = 0; i <= tubular; ++i) {
            const double u = double(i) / tubular * arc, v = double(j) / radial * pi * 2;
            const MappedPoint p{(radius + tube * std::cos(v)) * std::cos(u),
                (radius + tube * std::cos(v)) * std::sin(u),
                tube * std::sin(v)};
            auto value = vertex(p,
                normalized({p[0] - radius * std::cos(u), p[1] - radius * std::sin(u), p[2]}),
                {double(i) / tubular, double(j) / radial});
            value.uv[0] = float(double(value.uv[0]) * arc * radius);
            value.uv[1] = float(double(value.uv[1]) * 2 * pi * tube);
            mesh.vertices.push_back(value);
        }
    for (unsigned j = 1; j <= radial; ++j)
        for (unsigned i = 1; i <= tubular; ++i) {
            const auto a = (tubular + 1) * j + i - 1, b = (tubular + 1) * (j - 1) + i - 1;
            triangle(mesh, a, b, a + 1);
            triangle(mesh, b, b + 1, a + 1);
        }
    finish(mesh);
    return mesh;
}

assets::MeshAsset SourceGeometryFactory::apron() const
{
    auto mesh = plane(190, 320);
    for (auto& vertex : mesh.vertices) {
        const auto p = recipeRotate(
            {vertex.position[0], vertex.position[1], vertex.position[2]}, {1, 0, 0}, -pi / 2);
        const auto n = normalized(recipeRotate(
            {vertex.normal[0], vertex.normal[1], vertex.normal[2]}, {1, 0, 0}, -pi / 2));
        for (unsigned axis = 0; axis < 3; ++axis) {
            vertex.position[axis] = static_cast<float>(p[axis]);
            vertex.normal[axis] = static_cast<float>(n[axis]);
        }
        vertex.position[0] = static_cast<float>(double(vertex.position[0]) - 65);
    }
    refreshBounds(mesh);
    return mesh;
}

assets::MeshAsset SourceGeometryFactory::quaySkirt() const
{
    auto mesh = plane(320, 4.4);
    for (auto& vertex : mesh.vertices) {
        const auto p = recipeRotate(
            {vertex.position[0], vertex.position[1], vertex.position[2]}, {0, 1, 0}, pi / 2);
        const auto n = normalized(recipeRotate(
            {vertex.normal[0], vertex.normal[1], vertex.normal[2]}, {0, 1, 0}, pi / 2));
        const double translation[] = {29.88, -2.18, 0};
        for (unsigned axis = 0; axis < 3; ++axis) {
            vertex.position[axis] =
                static_cast<float>(double(static_cast<float>(p[axis])) + translation[axis]);
            vertex.normal[axis] = static_cast<float>(n[axis]);
        }
    }
    refreshBounds(mesh);
    return mesh;
}

assets::MeshAsset SourceGeometryFactory::plane(
    double w, double h, bool world, unsigned widthSegments, unsigned heightSegments) const
{
    dimensions(w, h);
    require(widthSegments > 0 && heightSegments > 0, "JIMAO-GEOMETRY-PLANE-SEGMENTS");
    require(widthSegments < budget_.vertices && heightSegments < budget_.vertices
            && widthSegments <= budget_.indices / 6 / heightSegments,
        "JIMAO-GEOMETRY-BUDGET");
    auto mesh = allocate((std::size_t(widthSegments) + 1) * (std::size_t(heightSegments) + 1),
        6 * std::size_t(widthSegments) * heightSegments);
    for (unsigned y = 0; y <= heightSegments; ++y)
        for (unsigned x = 0; x <= widthSegments; ++x) {
            auto v =
                vertex({x * (w / widthSegments) - w / 2, -(y * (h / heightSegments) - h / 2), 0},
                    {0, 0, 1},
                    {double(x) / widthSegments, 1.0 - double(y) / heightSegments});
            if (world) {
                v.uv[0] = static_cast<float>(double(v.uv[0]) * w);
                v.uv[1] = static_cast<float>(double(v.uv[1]) * h);
            }
            mesh.vertices.push_back(v);
        }
    for (unsigned y = 0; y < heightSegments; ++y)
        for (unsigned x = 0; x < widthSegments; ++x) {
            const unsigned a = x + (widthSegments + 1) * y, b = a + widthSegments + 1;
            triangle(mesh, a, b, a + 1);
            triangle(mesh, b, b + 1, a + 1);
        }
    finish(mesh);
    return mesh;
}

void SourceGeometryFactory::weldCargoNormals(assets::MeshAsset& mesh)
{
    // gr/1 weld keys are JS Math.round(position * 2000), not an epsilon
    // comparison. Double sums preserve the source's area-weighted seam normals.
    using Key = std::array<double, 3>;
    auto* allocator = &core::defaultCpuMemoryResource();
    core::pmr::Vector<Key> keys{allocator};
    keys.reserve(mesh.vertices.size());
    for (const auto& v : mesh.vertices) {
        Key key{};
        for (unsigned axis = 0; axis < 3; ++axis) {
            require(std::isfinite(v.position[axis]), "JIMAO-GEOMETRY-NONFINITE");
            key[axis] = std::floor(double(v.position[axis]) * 2000 + .5);
        }
        keys.push_back(key);
    }
    const auto count = mesh.indices.empty() ? mesh.vertices.size() : mesh.indices.size();
    require(count % 3 == 0, "JIMAO-GEOMETRY-NORMAL-TOPOLOGY");
    for (auto index : mesh.indices)
        require(index < mesh.vertices.size(), "JIMAO-GEOMETRY-NORMAL-INDEX");
    core::pmr::Map<Key, MappedPoint> sums{allocator};
    for (std::size_t i = 0; i < count; i += 3) {
        std::array<std::size_t, 3> triangleIndices{};
        for (unsigned corner = 0; corner < 3; ++corner)
            triangleIndices[corner] = mesh.indices.empty() ? i + corner : mesh.indices[i + corner];
        const auto& a = mesh.vertices[triangleIndices[0]];
        const auto& b = mesh.vertices[triangleIndices[1]];
        const auto& c = mesh.vertices[triangleIndices[2]];
        MappedPoint ab{}, ac{};
        for (unsigned axis = 0; axis < 3; ++axis) {
            ab[axis] = double(b.position[axis]) - a.position[axis];
            ac[axis] = double(c.position[axis]) - a.position[axis];
        }
        const auto normal = recipeCross(ab, ac);
        for (auto index : triangleIndices) {
            auto& sum = sums[keys[index]];
            for (unsigned axis = 0; axis < 3; ++axis)
                sum[axis] += normal[axis];
        }
    }
    for (std::size_t i = 0; i < mesh.vertices.size(); ++i) {
        const auto found = sums.find(keys[i]);
        // The gr contract explicitly supplies +Y only for unreferenced vertices
        // (for example the interior of a removed box face).
        const auto sum = found == sums.end() ? MappedPoint{0, 1, 0} : found->second;
        const double length = std::hypot(sum[0], sum[1], sum[2]);
        for (unsigned axis = 0; axis < 3; ++axis)
            mesh.vertices[i].normal[axis] = static_cast<float>(sum[axis] / (length ? length : 1));
    }
    finish(mesh);
}

void SourceGeometryFactory::recomputeNormals(assets::MeshAsset& mesh)
{
    if (mesh.indices.empty()) {
        require(mesh.vertices.size() % 3 == 0, "JIMAO-GEOMETRY-NORMAL-TOPOLOGY");
        flatNormals(mesh);
        return;
    }
    require(mesh.indices.size() % 3 == 0, "JIMAO-GEOMETRY-NORMAL-TOPOLOGY");
    for (auto index : mesh.indices)
        require(index < mesh.vertices.size(), "JIMAO-GEOMETRY-NORMAL-INDEX");
    for (auto& v : mesh.vertices)
        std::fill(std::begin(v.normal), std::end(v.normal), 0.f);
    for (std::size_t i = 0; i < mesh.indices.size(); i += 3) {
        const auto normal = faceNormal(mesh.vertices[mesh.indices[i]],
            mesh.vertices[mesh.indices[i + 1]],
            mesh.vertices[mesh.indices[i + 2]]);
        for (unsigned corner = 0; corner < 3; ++corner)
            for (unsigned axis = 0; axis < 3; ++axis) {
                auto& value = mesh.vertices[mesh.indices[i + corner]].normal[axis];
                value = static_cast<float>(double(value) + normal[axis]);
            }
    }
    for (auto& v : mesh.vertices) {
        const auto n = normalized({v.normal[0], v.normal[1], v.normal[2]});
        for (unsigned axis = 0; axis < 3; ++axis)
            v.normal[axis] = static_cast<float>(n[axis]);
    }
    finish(mesh);
}

assets::MeshAsset SourceGeometryFactory::sphere(double radius,
    unsigned width,
    unsigned height,
    double phiLength,
    double thetaStart,
    double thetaLength) const
{
    dimensions(radius, 1);
    require(
        finite(phiLength) && finite(thetaStart) && finite(thetaLength), "JIMAO-GEOMETRY-SPHERE");
    width = std::max(3u, width);
    height = std::max(2u, height);
    require(width < budget_.vertices && height < budget_.vertices, "JIMAO-GEOMETRY-BUDGET");
    require(width <= budget_.indices / 6 / height, "JIMAO-GEOMETRY-BUDGET");
    auto mesh = allocate((std::size_t(width) + 1) * (height + 1), 6 * std::size_t(width) * height);
    const auto thetaEnd = std::min(thetaStart + thetaLength, pi);
    for (unsigned y = 0; y <= height; ++y) {
        const double v = double(y) / height;
        const double offset = y == 0 && thetaStart == 0 ? .5 / width
            : y == height && thetaEnd == pi             ? -.5 / width
                                                        : 0;
        for (unsigned x = 0; x <= width; ++x) {
            const double u = double(x) / width;
            const MappedPoint p{
                -radius * std::cos(u * phiLength) * std::sin(thetaStart + v * thetaLength),
                radius * std::cos(thetaStart + v * thetaLength),
                radius * std::sin(u * phiLength) * std::sin(thetaStart + v * thetaLength)};
            mesh.vertices.push_back(vertex(p, normalized(p), {u + offset, 1 - v}));
        }
    }
    for (unsigned y = 0; y < height; ++y)
        for (unsigned x = 0; x < width; ++x) {
            const auto b = y * (width + 1) + x, a = b + 1, c = b + width + 1, d = c + 1;
            if (y != 0 || thetaStart > 0)
                triangle(mesh, a, b, d);
            if (y != height - 1 || thetaEnd < pi)
                triangle(mesh, b, c, d);
        }
    finish(mesh);
    return mesh;
}

assets::MeshAsset SourceGeometryFactory::lathe(
    const ProfilePoint* points, std::size_t count, unsigned segments) const
{
    require(points && count >= 2 && segments > 0, "JIMAO-GEOMETRY-LATHE");
    require(count <= budget_.vertices && segments < budget_.vertices, "JIMAO-GEOMETRY-BUDGET");
    require(segments <= budget_.indices / 6 / (count - 1), "JIMAO-GEOMETRY-BUDGET");
    auto mesh =
        allocate((std::size_t(segments) + 1) * count, 6 * std::size_t(segments) * (count - 1));
    core::pmr::Vector<MappedPoint> normals{&core::defaultCpuMemoryResource()};
    normals.reserve(count);
    MappedPoint previous{};
    for (std::size_t i = 0; i < count; ++i) {
        require(finite(points[i][0]) && finite(points[i][1]), "JIMAO-GEOMETRY-PROFILE");
        if (i == count - 1) {
            normals.push_back(previous);
            continue;
        }
        const MappedPoint n{points[i + 1][1] - points[i][1], -(points[i + 1][0] - points[i][0]), 0};
        normals.push_back(normalized({n[0] + previous[0], n[1] + previous[1], 0}));
        previous = n;
    }
    for (unsigned ring = 0; ring <= segments; ++ring) {
        const double angle = ring * (1.0 / segments) * (pi * 2), s = std::sin(angle),
                     c = std::cos(angle);
        for (std::size_t i = 0; i < count; ++i)
            mesh.vertices.push_back(vertex({points[i][0] * s, points[i][1], points[i][0] * c},
                {normals[i][0] * s, normals[i][1], normals[i][0] * c},
                {double(ring) / segments, double(i) / (count - 1)}));
    }
    for (unsigned ring = 0; ring < segments; ++ring)
        for (std::size_t i = 0; i < count - 1; ++i) {
            const auto a = static_cast<std::uint32_t>(i + ring * count);
            const auto b = a + static_cast<std::uint32_t>(count);
            triangle(mesh, a, b, a + 1);
            triangle(mesh, b + 1, a + 1, b);
        }
    finish(mesh);
    return mesh;
}

assets::MeshAsset SourceGeometryFactory::revolvedProfile(
    const ProfilePoint* points, std::size_t count, unsigned segments) const
{
    require(points && count >= 2 && segments >= 3, "JIMAO-GEOMETRY-REVOLVED-PROFILE");
    require(count <= budget_.vertices && segments < budget_.vertices, "JIMAO-GEOMETRY-BUDGET");
    require(segments <= budget_.indices / 6 / (count - 1), "JIMAO-GEOMETRY-BUDGET");
    for (std::size_t i = 0; i < count; ++i)
        require(finite(points[i][0]) && finite(points[i][1]) && points[i][0] >= 0,
            "JIMAO-GEOMETRY-PROFILE");
    auto mesh =
        allocate((std::size_t(segments) + 1) * count, 6 * std::size_t(segments) * (count - 1));
    core::pmr::Vector<MappedPoint> profile{&core::defaultCpuMemoryResource()};
    profile.reserve(count);
    double maximumRadius = 0, arc = 0;
    for (std::size_t i = 0; i < count; ++i) {
        double dr = 0, dy = 0;
        const auto edge = [&](std::size_t a, std::size_t b, bool accumulate) {
            const double x = points[b][0] - points[a][0], y = points[b][1] - points[a][1],
                         length = std::hypot(x, y);
            if (length > 1e-6) {
                dr += x / length;
                dy += y / length;
                if (accumulate)
                    arc += length;
            }
        };
        if (i)
            edge(i - 1, i, true);
        if (i + 1 < count)
            edge(i, i + 1, false);
        const double length = std::hypot(dr, dy), divisor = length == 0 ? 1 : length;
        profile.push_back({dy / divisor, -dr / divisor, arc});
        maximumRadius = std::max(maximumRadius, points[i][0]);
    }
    for (std::size_t i = 0; i < count; ++i)
        for (unsigned ring = 0; ring <= segments; ++ring) {
            const double angle = (double(ring) / segments) * pi * 2, c = std::cos(angle),
                         s = std::sin(angle);
            mesh.vertices.push_back(vertex({points[i][0] * c, points[i][1], points[i][0] * s},
                {profile[i][0] * c, profile[i][1], profile[i][0] * s},
                {(double(ring) / segments) * pi * 2 * maximumRadius, profile[i][2]}));
        }
    for (std::size_t i = 0; i + 1 < count; ++i) {
        if (std::hypot(points[i + 1][0] - points[i][0], points[i + 1][1] - points[i][1]) < 1e-6)
            continue;
        for (unsigned ring = 0; ring < segments; ++ring) {
            const auto a = static_cast<std::uint32_t>(i * (segments + 1) + ring),
                       b = a + segments + 1;
            if (points[i][0] > 1e-6)
                triangle(mesh, a, b, a + 1);
            if (points[i + 1][0] > 1e-6)
                triangle(mesh, b, b + 1, a + 1);
        }
    }
    finish(mesh);
    return mesh;
}

assets::MeshAsset SourceGeometryFactory::tube(const MappedPoint* points,
    std::size_t count,
    double radius,
    unsigned radial,
    bool closed,
    double tension) const
{
    return buildTube(points, count, radius, radial, closed, tension, false, {}, {});
}

SourceCurveSample SourceGeometryFactory::sampleCentripetal(
    std::span<const MappedPoint> points, double u) const
{
    require(
        points.size() >= 2 && points.size() <= budget_.vertices && finite(u) && u >= 0 && u <= 1,
        "JIMAO-GEOMETRY-CURVE-SAMPLE");
    for (const auto& point : points)
        for (double x : point)
            require(finite(x), "JIMAO-GEOMETRY-PROFILE");
    SourceTubeCurve curve(points.data(), points.size(), false, .5, true);
    return {curve.pointAt(u), curve.tangentAt(u), curve.length()};
}

assets::MeshAsset SourceGeometryFactory::centripetalTube(std::span<const MappedPoint> points,
    double radius,
    unsigned tubular,
    unsigned radial,
    ProfilePoint uvScale) const
{
    require(tubular >= 1 && tubular <= SourceTubeCurve::maximumSegments && finite(uvScale[0])
            && finite(uvScale[1]),
        "JIMAO-GEOMETRY-TUBE-PROFILE");
    return buildTube(
        points.data(), points.size(), radius, radial, false, .5, true, tubular, uvScale);
}

assets::MeshAsset SourceGeometryFactory::buildTube(const MappedPoint* points,
    std::size_t count,
    double radius,
    unsigned radial,
    bool closed,
    double tension,
    bool centripetal,
    std::optional<unsigned> tubular,
    std::optional<ProfilePoint> uvScale) const
{
    require(points && count >= 2 && finite(radius) && radius > 0 && radial >= 3 && finite(tension),
        "JIMAO-GEOMETRY-TUBE");
    require(count <= budget_.vertices, "JIMAO-GEOMETRY-BUDGET");
    for (std::size_t i = 0; i < count; ++i)
        for (auto component : points[i])
            require(finite(component), "JIMAO-GEOMETRY-PROFILE");
    SourceTubeCurve curve(points, count, closed, tension, centripetal);
    const double desired = std::max(2.0, std::ceil(curve.length() / std::max(.08, radius * 3)));
    const auto segments = tubular.value_or(
        static_cast<unsigned>(std::min(desired, double(SourceTubeCurve::maximumSegments))));
    auto mesh = allocate((std::size_t(segments) + 1) * (std::size_t(radial) + 1),
        6 * std::size_t(segments) * radial);

    struct Frame {
        MappedPoint tangent, normal, binormal;
    };

    std::array<Frame, SourceTubeCurve::maximumSegments + 1> frames{};
    for (unsigned i = 0; i <= segments; ++i)
        frames[i].tangent = curve.tangentAt(double(i) / segments);
    const auto& tangent = frames[0].tangent;
    MappedPoint initial{};
    double smallest = std::numeric_limits<double>::max();
    for (unsigned axis = 0; axis < 3; ++axis)
        if (std::abs(tangent[axis]) <= smallest) {
            smallest = std::abs(tangent[axis]);
            initial = {};
            initial[axis] = 1;
        }
    const auto perpendicular = normalized(recipeCross(tangent, initial));
    frames[0].normal = recipeCross(tangent, perpendicular);
    frames[0].binormal = recipeCross(tangent, frames[0].normal);
    for (unsigned i = 1; i <= segments; ++i) {
        auto& frame = frames[i];
        const auto& previous = frames[i - 1];
        frame.normal = previous.normal;
        auto axis = recipeCross(previous.tangent, frame.tangent);
        if (std::sqrt(recipeDot(axis, axis)) > std::numeric_limits<double>::epsilon()) {
            axis = normalized(axis);
            const double angle =
                std::acos(std::clamp(recipeDot(previous.tangent, frame.tangent), -1.0, 1.0));
            frame.normal = recipeRotate(frame.normal, axis, angle);
        }
        frame.binormal = recipeCross(frame.tangent, frame.normal);
    }
    if (closed) {
        double angle =
            std::acos(std::clamp(recipeDot(frames[0].normal, frames[segments].normal), -1.0, 1.0))
            / segments;
        if (recipeDot(frames[0].tangent, recipeCross(frames[0].normal, frames[segments].normal))
            > 0)
            angle = -angle;
        for (unsigned i = 1; i <= segments; ++i) {
            frames[i].normal = recipeRotate(frames[i].normal, frames[i].tangent, angle * i);
            frames[i].binormal = recipeCross(frames[i].tangent, frames[i].normal);
        }
    }
    for (unsigned i = 0; i <= segments; ++i) {
        const unsigned sourceRing = closed && i == segments ? 0 : i;
        const auto center = curve.pointAt(double(sourceRing) / segments);
        const auto& frame = frames[sourceRing];
        for (unsigned j = 0; j <= radial; ++j) {
            const double angle = (double(j) / radial) * pi * 2, s = std::sin(angle),
                         c = -std::cos(angle);
            MappedPoint n{}, p{};
            for (unsigned axis = 0; axis < 3; ++axis)
                n[axis] = c * frame.normal[axis] + s * frame.binormal[axis];
            n = normalized(n);
            for (unsigned axis = 0; axis < 3; ++axis)
                p[axis] = center[axis] + radius * n[axis];
            auto v = vertex(p, n, {double(i) / segments, double(j) / radial});
            // Fn scales the Float32 TubeGeometry UV after construction.
            v.uv[0] =
                static_cast<float>(double(v.uv[0]) * (uvScale ? (*uvScale)[0] : curve.length()));
            v.uv[1] =
                static_cast<float>(double(v.uv[1]) * (uvScale ? (*uvScale)[1] : pi * 2 * radius));
            mesh.vertices.push_back(v);
        }
    }
    for (unsigned i = 1; i <= segments; ++i)
        for (unsigned j = 1; j <= radial; ++j) {
            const auto a = (radial + 1) * (i - 1) + (j - 1), b = (radial + 1) * i + (j - 1);
            triangle(mesh, a, b, a + 1);
            triangle(mesh, b, b + 1, a + 1);
        }
    finish(mesh);
    return mesh;
}

assets::MeshAsset SourceGeometryFactory::roundedPanel(double w, double h, unsigned segments) const
{
    dimensions(w, h);
    require(segments > 0 && segments < budget_.vertices, "JIMAO-GEOMETRY-PANEL");
    const auto count = 4 * (std::size_t(segments) + 1);
    auto mesh = allocate(3 * count, 0);
    core::pmr::Vector<ProfilePoint> outline{&core::defaultCpuMemoryResource()};
    outline.reserve(count);
    const auto radius = std::min(w, h) / 2, x = w / 2 - radius, y = h / 2 - radius;
    for (unsigned corner = 0; corner < 4; ++corner)
        for (unsigned i = 0; i <= segments; ++i) {
            const auto angle = (corner + double(i) / segments) * pi / 2;
            outline.push_back({std::cos(angle) * radius + (corner == 0 || corner == 3 ? x : -x),
                std::sin(angle) * radius + (corner < 2 ? y : -y)});
        }
    for (std::size_t i = 0; i < count; ++i) {
        mesh.vertices.push_back(vertex({}, {}, {.5, .5}));
        for (auto j : {i, (i + 1) % count})
            mesh.vertices.push_back(vertex({outline[j][0], outline[j][1], 0},
                {},
                {outline[j][0] / w + .5, outline[j][1] / h + .5}));
    }
    flatNormals(mesh);
    finish(mesh);
    return mesh;
}

assets::MeshAsset SourceGeometryFactory::loft(const ProfilePoint* profile,
    std::size_t count,
    const double* stations,
    std::size_t stationCount,
    const LoftMapper& mapper,
    LoftOptions options) const
{
    require(profile && stations && count >= 2 && stationCount >= 2, "JIMAO-GEOMETRY-LOFT");
    require(count <= budget_.vertices && stationCount <= budget_.vertices, "JIMAO-GEOMETRY-BUDGET");
    const auto edges = options.closed ? count : count - 1;
    require(stationCount - 1 <= budget_.vertices / 6 / edges, "JIMAO-GEOMETRY-BUDGET");
    const auto sideVertices = (stationCount - 1) * edges * 6;
    const auto capVertices = options.closed && options.caps ? count * 6 : 0;
    require(capVertices <= budget_.vertices - sideVertices, "JIMAO-GEOMETRY-BUDGET");
    auto mesh = allocate(sideVertices + capVertices, 0);
    // Winding is evaluated before Float32 attribute construction in the source.
    core::pmr::Vector<MappedPoint> positions{&core::defaultCpuMemoryResource()};
    core::pmr::Vector<ProfilePoint> uvs{&core::defaultCpuMemoryResource()};
    core::pmr::Vector<double> distances{&core::defaultCpuMemoryResource()};
    positions.reserve(sideVertices + capVertices);
    uvs.reserve(sideVertices + capVertices);
    distances.reserve(edges + 1);
    distances.push_back(0);
    for (std::size_t i = 0; i < count; ++i)
        require(finite(profile[i][0]) && finite(profile[i][1]), "JIMAO-GEOMETRY-PROFILE");
    for (std::size_t i = 0; i < stationCount; ++i)
        require(finite(stations[i]), "JIMAO-GEOMETRY-STATION");
    for (std::size_t i = 0; i < edges; ++i) {
        const auto& a = profile[i];
        const auto& b = profile[(i + 1) % count];
        distances.push_back(distances.back() + std::hypot(b[0] - a[0], b[1] - a[1]));
    }
    const auto append = [&](MappedPoint p, ProfilePoint uv) {
        positions.push_back(p);
        uvs.push_back(uv);
    };
    for (std::size_t level = 0; level < stationCount - 1; ++level)
        for (std::size_t edge = 0; edge < edges; ++edge) {
            const auto& a = profile[edge];
            const auto& b = profile[(edge + 1) % count];
            const auto x = stations[level], y = stations[level + 1];
            const auto p = mapper.map(a[0], a[1], x, level), q = mapper.map(b[0], b[1], x, level);
            const auto r = mapper.map(b[0], b[1], y, level + 1),
                       s = mapper.map(a[0], a[1], y, level + 1);
            append(p, {distances[edge], x});
            append(q, {distances[edge + 1], x});
            append(r, {distances[edge + 1], y});
            append(p, {distances[edge], x});
            append(r, {distances[edge + 1], y});
            append(s, {distances[edge], y});
        }
    MappedPoint center = options.hasCenter ? options.center : MappedPoint{};
    if (!options.hasCenter) {
        for (const auto& p : positions)
            for (unsigned axis = 0; axis < 3; ++axis)
                center[axis] += p[axis];
        for (auto& component : center)
            component *= 1.0 / sideVertices;
    }
    const auto winding = [&](std::size_t first) {
        double sum = 0;
        for (std::size_t i = first; i < positions.size(); i += 3) {
            const auto& a = positions[i];
            const auto& b = positions[i + 1];
            const auto& c = positions[i + 2];
            const double ux = b[0] - a[0], uy = b[1] - a[1], uz = b[2] - a[2], vx = c[0] - a[0],
                         vy = c[1] - a[1], vz = c[2] - a[2];
            sum += (uy * vz - uz * vy) * ((a[0] + b[0] + c[0]) / 3 - center[0])
                + (uz * vx - ux * vz) * ((a[1] + b[1] + c[1]) / 3 - center[1])
                + (ux * vy - uy * vx) * ((a[2] + b[2] + c[2]) / 3 - center[2]);
        }
        if ((sum < 0) != options.inward)
            for (std::size_t i = first; i < positions.size(); i += 3) {
                std::swap(positions[i + 1], positions[i + 2]);
                std::swap(uvs[i + 1], uvs[i + 2]);
            }
    };
    winding(0);
    if (capVertices) {
        ProfilePoint average{};
        for (std::size_t i = 0; i < count; ++i) {
            average[0] += profile[i][0];
            average[1] += profile[i][1];
        }
        average[0] /= count;
        average[1] /= count;
        for (auto level : {std::size_t(0), stationCount - 1}) {
            const auto first = positions.size();
            const auto station = stations[level];
            const auto p = mapper.map(average[0], average[1], station, level);
            for (std::size_t i = 0; i < count; ++i) {
                const auto& a = profile[i];
                const auto& b = profile[(i + 1) % count];
                append(p, average);
                append(mapper.map(a[0], a[1], station, level), a);
                append(mapper.map(b[0], b[1], station, level), b);
            }
            winding(first);
        }
    }
    for (std::size_t i = 0; i < positions.size(); ++i)
        mesh.vertices.push_back(vertex(positions[i], {}, uvs[i]));
    flatNormals(mesh);
    finish(mesh);
    return mesh;
}

core::pmr::Vector<ProfilePoint> SourceGeometryFactory::corrugatedProfile(
    double start, double end, double pitch, double depth, double flat, double ramp, double origin)
    const
{
    require(finite(start) && finite(end) && finite(pitch) && finite(depth) && finite(flat)
            && finite(ramp) && finite(origin) && end > start && pitch > 0 && ramp > 0 && flat >= 0
            && pitch >= flat + 2 * ramp,
        "JIMAO-GEOMETRY-CORRUGATION");
    const double first = std::floor((start - origin) / pitch) - 1,
                 last = std::ceil((end - origin) / pitch) + 1;
    require(finite(first) && finite(last) && last - first + 1 <= double(budget_.vertices) / 4,
        "JIMAO-GEOMETRY-BUDGET");
    core::pmr::Vector<ProfilePoint> result{&core::defaultCpuMemoryResource()};
    const auto maximum = std::size_t(last - first + 1) * 4 + 2;
    require(maximum <= budget_.vertices, "JIMAO-GEOMETRY-BUDGET");
    result.reserve(maximum);
    const auto sample = [&](double coordinate) {
        double x = std::fmod(coordinate - origin, pitch);
        if (x < 0)
            x += pitch;
        const double middle = pitch - flat - 2 * ramp;
        return x <= flat                ? 0
            : x < flat + ramp           ? -depth * (x - flat) / ramp
            : x <= flat + ramp + middle ? -depth
                                        : -depth * (1 - (x - flat - ramp - middle) / ramp);
    };
    result.push_back({start, sample(start)});
    for (std::size_t i = 0; i < std::size_t(last - first + 1); ++i)
        for (double offset : {0.0, flat, flat + ramp, pitch - ramp}) {
            const double x = origin + (first + double(i)) * pitch + offset;
            if (x > start + 1e-4 && x < end - 1e-4)
                result.push_back({x, sample(x)});
        }
    result.push_back({end, sample(end)});
    return result;
}
} // namespace arp::jimao::native
