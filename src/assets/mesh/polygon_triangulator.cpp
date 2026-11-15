#include "polygon_triangulator.h"

#include "core/diagnostics/diagnostic_error.h"
#include "core/math/polygon_validation.h"
#include "earcut.hpp"

#include <cmath>
#include <limits>

namespace arp::assets {
namespace {
template <class T> class CpuAllocator {
public:
    using value_type = T;
    CpuAllocator() = default;

    template <class U> CpuAllocator(const CpuAllocator<U>&) {}

    T* allocate(std::size_t n)
    {
        if (n > std::numeric_limits<std::size_t>::max() / sizeof(T))
            throw core::DiagnosticError("ASSET-POLYGON-ALLOCATION-RANGE");
        return static_cast<T*>(
            core::defaultCpuMemoryResource().allocate(n * sizeof(T), alignof(T)));
    }

    void deallocate(T* p, std::size_t n)
    {
        core::defaultCpuMemoryResource().deallocate(p, n * sizeof(T), alignof(T));
    }

    template <class U> bool operator==(const CpuAllocator<U>&) const { return true; }

    template <class U> bool operator!=(const CpuAllocator<U>&) const { return false; }
};

void require(bool v, const char* d)
{
    if (!v)
        throw core::DiagnosticError(d);
}

double turn(PolygonPoint a, PolygonPoint b, PolygonPoint c)
{
    return (b[0] - a[0]) * (c[1] - a[1]) - (b[1] - a[1]) * (c[0] - a[0]);
}

bool touches(PolygonPoint a, PolygonPoint b, PolygonPoint c, PolygonPoint d)
{
    const auto on = [](PolygonPoint a, PolygonPoint b, PolygonPoint p) {
        return turn(a, b, p) == 0 && p[0] >= std::min(a[0], b[0]) && p[0] <= std::max(a[0], b[0])
            && p[1] >= std::min(a[1], b[1]) && p[1] <= std::max(a[1], b[1]);
    };
    return (turn(a, b, c) * turn(a, b, d) < 0 && turn(c, d, a) * turn(c, d, b) < 0) || on(a, b, c)
        || on(a, b, d) || on(c, d, a) || on(c, d, b);
}

bool inside(PolygonPoint p, const PolygonRing& ring)
{
    bool odd = false;
    for (std::size_t i = 0, j = ring.size() - 1; i < ring.size(); j = i++) {
        const auto a = ring[i], b = ring[j];
        if ((a[1] > p[1]) != (b[1] > p[1])
            && p[0] < (b[0] - a[0]) * (p[1] - a[1]) / (b[1] - a[1]) + a[0])
            odd = !odd;
    }
    return odd;
}
} // namespace

core::pmr::Vector<std::uint32_t> PolygonTriangulator::triangulate(
    std::span<const PolygonRing> rings, PolygonTriangulationBudget budget)
{
    require(!rings.empty(), "ASSET-POLYGON-EMPTY");
    std::size_t count = 0;
    double expectedArea = 0, areaMagnitude = 0;
    core::pmr::Vector<PolygonPoint> flat{&core::defaultCpuMemoryResource()};
    for (std::size_t r = 0; r < rings.size(); ++r) {
        const auto& ring = rings[r];
        require(ring.size() >= 3 && ring.size() <= budget.points
                && count <= budget.points - ring.size(),
            "ASSET-POLYGON-POINT-BUDGET");
        count += ring.size();
        double area = 0;
        for (std::size_t i = 0; i < ring.size(); ++i) {
            const auto a = ring[i], b = ring[(i + 1) % ring.size()];
            require(std::isfinite(a[0]) && std::isfinite(a[1]) && a != b, "ASSET-POLYGON-POINT");
            area += a[0] * b[1] - a[1] * b[0];
            for (std::size_t j = i + 1; j < ring.size(); ++j)
                if (j != i + 1 && !(i == 0 && j + 1 == ring.size()))
                    require(!touches(a, b, ring[j], ring[(j + 1) % ring.size()]),
                        "ASSET-POLYGON-SELF-INTERSECTION");
        }
        require(area != 0 && std::isfinite(area), "ASSET-POLYGON-AREA");
        expectedArea += (r ? -1 : 1) * std::abs(area);
        areaMagnitude += std::abs(area);
        if (r) {
            require(inside(ring[0], rings[0]), "ASSET-POLYGON-HOLE-OUTSIDE");
            for (std::size_t prior = 0; prior < r; ++prior) {
                const auto& other = rings[prior];
                if (prior)
                    require(!inside(ring[0], other) && !inside(other[0], ring),
                        "ASSET-POLYGON-HOLES-NESTED");
                for (std::size_t i = 0; i < ring.size(); ++i)
                    for (std::size_t j = 0; j < other.size(); ++j)
                        require(!touches(ring[i],
                                    ring[(i + 1) % ring.size()],
                                    other[j],
                                    other[(j + 1) % other.size()]),
                            "ASSET-POLYGON-BOUNDARIES-TOUCH");
            }
        }
        flat.insert(flat.end(), ring.begin(), ring.end());
    }
    require(count <= UINT32_MAX && expectedArea > 0, "ASSET-POLYGON-ADMISSION");
    const auto triangles = count + 2 * (rings.size() - 1) - 2;
    require(triangles <= budget.indices / 3, "ASSET-POLYGON-INDEX-BUDGET");
    mapbox::detail::Earcut<std::uint32_t, CpuAllocator> cutter;
    cutter(rings);
    require(cutter.indices.size() % 3 == 0 && cutter.indices.size() <= budget.indices
            && !cutter.indices.empty(),
        "ASSET-POLYGON-TRIANGULATION");
    double area = 0;
    for (std::size_t i = 0; i < cutter.indices.size(); i += 3) {
        const auto a = cutter.indices[i], b = cutter.indices[i + 1], c = cutter.indices[i + 2];
        require(a < count && b < count && c < count, "ASSET-POLYGON-OUTPUT-INDEX");
        const double value = turn(flat[a], flat[b], flat[c]);
        require(value > 0, "ASSET-POLYGON-OUTPUT-WINDING");
        area += value;
    }
    // Error allowance is derived from floating point summation length and input
    // area, rather than a geometry-scale-dependent repair or tolerance guess.
    const double error = std::numeric_limits<double>::epsilon()
        * double(count + cutter.indices.size()) * areaMagnitude;
    require(std::abs(area - expectedArea) <= error, "ASSET-POLYGON-OUTPUT-AREA");
    return core::pmr::Vector<std::uint32_t>(
        cutter.indices.begin(), cutter.indices.end(), &core::defaultCpuMemoryResource());
}
} // namespace arp::assets
