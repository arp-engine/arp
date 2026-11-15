#include "source_navigation.h"

#include "core/diagnostics/diagnostic_error.h"

#include <algorithm>
#include <cmath>

namespace arp::jimao::native {
namespace {
using Contract = SourceNavigationContract;
constexpr int width = Contract::navigationWidth, height = Contract::navigationHeight;

void requireNavigationPoint(NavigationPoint p)
{
    if (!std::isfinite(p.x) || !std::isfinite(p.y) || !std::isfinite(p.z))
        throw core::DiagnosticError("JIMAO-NAVIGATION-NONFINITE");
}
} // namespace

SourceNavigation::SourceNavigation(const EnginePhysics& world)
    : world_(world), heapCells_(&core::defaultCpuMemoryResource()),
      pathCells_(&core::defaultCpuMemoryResource()), heapScores_(&core::defaultCpuMemoryResource())
{
    heapCells_.reserve(Contract::heapCapacity);
    heapScores_.reserve(Contract::heapCapacity);
    pathCells_.reserve(Contract::navigationCells);
}

void SourceNavigation::ensureBuilt() const
{
    if (!built_)
        throw core::DiagnosticError("JIMAO-NAVIGATION-NOT-PREPARED");
}

void SourceNavigation::build()
{
    blocked_.fill(0);
    built_ = true;
    for (const auto& box : world_.colliders()) {
        if (box.noNavigation || box.bulletOnly || box.maximum.y < Contract::stepHeight + 0.05
            || box.minimum.y > 1.5)
            continue;
        const auto minX = std::max(0.0,
            std::floor((box.minimum.x - Contract::navigationPadding - Contract::navigationMinX)
                / Contract::navigationCell));
        const auto maxX = std::min(static_cast<double>(width - 1),
            std::floor((box.maximum.x + Contract::navigationPadding - Contract::navigationMinX)
                / Contract::navigationCell));
        const auto minZ = std::max(0.0,
            std::floor((box.minimum.z - Contract::navigationPadding - Contract::navigationMinZ)
                / Contract::navigationCell));
        const auto maxZ = std::min(static_cast<double>(height - 1),
            std::floor((box.maximum.z + Contract::navigationPadding - Contract::navigationMinZ)
                / Contract::navigationCell));
        // Check intersection before int conversion: valid finite boxes may lie
        // outside the grid, including beyond the representable integer range.
        if (minX > maxX || minZ > maxZ)
            continue;
        for (int z = static_cast<int>(minZ); z <= static_cast<int>(maxZ); ++z)
            for (int x = static_cast<int>(minX); x <= static_cast<int>(maxX); ++x)
                blocked_[z * width + x] = 1;
    }
    for (int z = 0; z < height; ++z)
        for (int x = 0; x < width; ++x)
            if (Contract::navigationMinX + (x + 0.5) * Contract::navigationCell
                    > Contract::quayX - Contract::navigationPadding
                || x == 0 || z == 0 || x == width - 1 || z == height - 1)
                blocked_[z * width + x] = 1;
}

int SourceNavigation::index(double x, double z) const
{
    const auto column = std::floor((x - Contract::navigationMinX) / Contract::navigationCell);
    const auto row = std::floor((z - Contract::navigationMinZ) / Contract::navigationCell);
    if (column < 0 || row < 0 || column >= width || row >= height)
        return -1;
    return static_cast<int>(row) * width + static_cast<int>(column);
}

NavigationPoint SourceNavigation::center(int cell) const
{
    return {Contract::navigationMinX + ((cell % width) + 0.5) * Contract::navigationCell,
        0,
        Contract::navigationMinZ + ((cell / width) + 0.5) * Contract::navigationCell};
}

int SourceNavigation::nearest(double x, double z) const
{
    const int column = static_cast<int>(
        std::clamp(std::floor((x - Contract::navigationMinX) / Contract::navigationCell),
            0.0,
            static_cast<double>(width - 1)));
    const int row = static_cast<int>(
        std::clamp(std::floor((z - Contract::navigationMinZ) / Contract::navigationCell),
            0.0,
            static_cast<double>(height - 1)));
    if (!blocked_[row * width + column])
        return row * width + column;
    for (int ring = 1; ring <= Contract::nearestRingLimit; ++ring) {
        int result = -1, best = 1000000000;
        for (int dz = -ring; dz <= ring; ++dz)
            for (int dx = -ring; dx <= ring; ++dx) {
                if (std::max(std::abs(dx), std::abs(dz)) != ring)
                    continue;
                const auto cx = column + dx, cz = row + dz;
                if (cx < 0 || cz < 0 || cx >= width || cz >= height || blocked_[cz * width + cx])
                    continue;
                const auto distance = dx * dx + dz * dz;
                if (distance < best) {
                    best = distance;
                    result = cz * width + cx;
                }
            }
        if (result >= 0)
            return result;
    }
    return -1;
}

bool SourceNavigation::isWalkable(double x, double z) const
{
    requireNavigationPoint({x, 0, z});
    ensureBuilt();
    const auto cell = index(x, z);
    return cell >= 0 && !blocked_[cell];
}

bool SourceNavigation::clearCells(int from, int to) const
{
    int x = from % width, z = from / width;
    const auto targetX = to % width, targetZ = to / width;
    const auto dx = std::abs(targetX - x), dz = std::abs(targetZ - z);
    const auto sx = x < targetX ? 1 : -1, sz = z < targetZ ? 1 : -1;
    auto error = dx - dz;
    for (int iteration = 0; iteration < Contract::lineIterationLimit; ++iteration) {
        if (blocked_[z * width + x])
            return false;
        if (x == targetX && z == targetZ)
            return true;
        const auto twice = 2 * error;
        if (twice > -dz && twice < dx) {
            if (blocked_[z * width + x + sx] || blocked_[(z + sz) * width + x])
                return false;
            error += dx - dz;
            x += sx;
            z += sz;
        } else if (twice > -dz) {
            error -= dz;
            x += sx;
        } else {
            error += dx;
            z += sz;
        }
    }
    return false;
}

bool SourceNavigation::clearLine(NavigationPoint from, NavigationPoint to)
{
    requireNavigationPoint(from);
    requireNavigationPoint(to);
    ensureBuilt();
    const auto start = index(from.x, from.z), finish = index(to.x, to.z);
    return start >= 0 && finish >= 0 && clearCells(start, finish);
}

void SourceNavigation::push(int cell, double score)
{
    if (heapCells_.size() >= Contract::heapCapacity)
        throw core::DiagnosticError("JIMAO-NATIVE-NAVIGATION-HEAP-BUDGET");
    auto at = heapCells_.size();
    heapCells_.push_back(cell);
    heapScores_.push_back(score);
    while (at > 0) {
        const auto parent = (at - 1) >> 1;
        if (heapScores_[parent] <= score)
            break;
        heapCells_[at] = heapCells_[parent];
        heapScores_[at] = heapScores_[parent];
        at = parent;
    }
    heapCells_[at] = cell;
    heapScores_[at] = score;
}

int SourceNavigation::pop()
{
    const auto first = heapCells_[0], last = heapCells_.back();
    const auto score = heapScores_.back();
    heapCells_.pop_back();
    heapScores_.pop_back();
    if (!heapCells_.empty()) {
        std::size_t at = 0;
        for (;;) {
            auto child = 2 * at + 1;
            if (child >= heapCells_.size())
                break;
            if (child + 1 < heapCells_.size() && heapScores_[child + 1] < heapScores_[child])
                ++child;
            if (heapScores_[child] >= score)
                break;
            heapCells_[at] = heapCells_[child];
            heapScores_[at] = heapScores_[child];
            at = child;
        }
        heapCells_[at] = last;
        heapScores_[at] = score;
    }
    return first;
}

bool SourceNavigation::search(int from, int to)
{
    // JS's unbounded generation Number never aliases a Uint32 stamp before
    // 2^32 queries. Resetting stamps on wrap preserves the algorithm afterward.
    if (++generation_ == 0) {
        discovered_.fill(0);
        visited_.fill(0);
        generation_ = 1;
    }
    heapCells_.clear();
    heapScores_.clear();
    const int targetX = to % width, targetZ = to / width;
    const auto heuristic = [targetX, targetZ](int cell) {
        const auto x = std::abs(cell % width - targetX), z = std::abs(cell / width - targetZ);
        return x + z + (1.4142 - 2) * std::min(x, z);
    };
    scores_[from] = 0;
    discovered_[from] = generation_;
    parents_[from] = -1;
    push(from, heuristic(from));
    int expanded = 0;
    while (!heapCells_.empty()) {
        const auto current = pop();
        if (current == to)
            break;
        if (visited_[current] == generation_)
            continue;
        visited_[current] = generation_;
        if (++expanded > Contract::searchExpansionLimit)
            return false;
        const int x = current % width, z = current / width;
        for (int dz = -1; dz <= 1; ++dz)
            for (int dx = -1; dx <= 1; ++dx) {
                if (!dx && !dz)
                    continue;
                const auto cx = x + dx, cz = z + dz;
                if (cx < 0 || cz < 0 || cx >= width || cz >= height)
                    continue;
                const auto cell = cz * width + cx;
                if (blocked_[cell] || visited_[cell] == generation_
                    || (dx && dz && (blocked_[z * width + cx] || blocked_[cz * width + x])))
                    continue;
                const double score =
                    static_cast<double>(scores_[current]) + (dx && dz ? 1.4142 : 1);
                if (discovered_[cell] != generation_ || score < scores_[cell]) {
                    scores_[cell] = static_cast<float>(score); // Original Float32Array boundary.
                    discovered_[cell] = generation_;
                    parents_[cell] = current;
                    push(cell, score + heuristic(cell));
                }
            }
    }
    if (discovered_[to] != generation_)
        return false;
    pathCells_.clear();
    for (int cell = to; cell != -1; cell = parents_[cell])
        pathCells_.push_back(cell);
    std::reverse(pathCells_.begin(), pathCells_.end());
    return true;
}

bool SourceNavigation::findPath(
    NavigationPoint from, NavigationPoint to, core::pmr::Vector<NavigationPoint>& output)
{
    requireNavigationPoint(from);
    requireNavigationPoint(to);
    ensureBuilt();
    output.clear();
    const auto start = nearest(from.x, from.z), finish = nearest(to.x, to.z);
    if (start < 0 || finish < 0)
        return false;
    if (start == finish) {
        output.push_back({to.x, 0, to.z});
        return true;
    }
    if (!search(start, finish))
        return false;
    std::size_t at = 0;
    while (at + 1 < pathCells_.size()) {
        auto next = at + 1;
        for (auto candidate = pathCells_.size() - 1; candidate > at + 1; --candidate)
            if (clearCells(pathCells_[at], pathCells_[candidate])) {
                next = candidate;
                break;
            }
        output.push_back(center(pathCells_[next]));
        at = next;
    }
    if (index(to.x, to.z) == finish && !output.empty())
        output.back() = {to.x, 0, to.z};
    return true;
}

NavigationPoint SourceNavigation::randomPoint(
    NavigationPoint position, double radius, SourceRandom& random)
{
    requireNavigationPoint(position);
    if (!std::isfinite(radius) || radius < 0)
        throw core::DiagnosticError("JIMAO-NATIVE-NAVIGATION-RADIUS");
    ensureBuilt();
    for (int attempt = 0; attempt < Contract::randomPointAttempts; ++attempt) {
        const auto angle = random.next() * 6.2832, distance = std::sqrt(random.next()) * radius;
        const auto x = position.x + std::cos(angle) * distance;
        const auto z = position.z + std::sin(angle) * distance;
        const auto cell = index(x, z);
        if (cell >= 0 && !blocked_[cell])
            return {x, 0, z};
    }
    const auto cell = nearest(position.x, position.z);
    return cell >= 0 ? center(cell) : NavigationPoint{position.x, 0, position.z};
}

const std::array<std::uint8_t, Contract::navigationCells>& SourceNavigation::occupancy()
{
    ensureBuilt();
    return blocked_;
}

bool SourceNavigation::walkable(double x, double z) const
{
    return isWalkable(x, z);
}
} // namespace arp::jimao::native
