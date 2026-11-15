#pragma once

#include "core/cpu_allocator.h"

#include <array>
#include <span>

namespace arp::assets {
using PolygonPoint = std::array<double, 2>;
using PolygonRing = core::pmr::Vector<PolygonPoint>;

struct PolygonTriangulationBudget {
    std::size_t points, indices;
};

// Ring 0 is the simple outer boundary; following rings are disjoint holes.
// Admission checks topology, output winding, area, indices and caller budgets.
// No contour repair or guessed triangulation is returned on invalid input.
class PolygonTriangulator final {
public:
    static core::pmr::Vector<std::uint32_t> triangulate(
        std::span<const PolygonRing>, PolygonTriangulationBudget);
};
} // namespace arp::assets
