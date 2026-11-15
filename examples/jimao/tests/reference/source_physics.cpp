#include "source_physics.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <stdexcept>

namespace arp::jimao::test_reference {
namespace {
using Contract = PhysicsContract;
constexpr int width = Contract::navigationWidth, height = Contract::navigationHeight;
constexpr double infinity = std::numeric_limits<double>::infinity();

void requirePoint(Point p)
{
    if (!std::isfinite(p.x) || !std::isfinite(p.y) || !std::isfinite(p.z))
        throw std::invalid_argument("JIMAO-NATIVE-PHYSICS-NONFINITE");
}
} // namespace

CollisionWorld::CollisionWorld(
    std::size_t maximumBoxes, GroundSurfaceQuery query, const void* context)
    : maximumBoxes_(maximumBoxes), boxes_(&core::defaultCpuMemoryResource()), groundQuery_(query),
      groundContext_(context), navigation_(*this)
{
    if (maximumBoxes == 0)
        throw std::invalid_argument("JIMAO-NATIVE-PHYSICS-BOX-BUDGET");
    boxes_.reserve(maximumBoxes);
}

std::uint32_t CollisionWorld::addBox(const BoxDefinition& definition)
{
    requirePoint(definition.minimum);
    requirePoint(definition.maximum);
    if (boxes_.size() >= maximumBoxes_ || nextId_ == std::numeric_limits<std::uint32_t>::max())
        throw std::length_error("JIMAO-NATIVE-PHYSICS-BOX-BUDGET");
    // Source addBox normalizes endpoints. Empty surface/tag have the source defaults.
    const auto& a = definition.minimum;
    const auto& b = definition.maximum;
    const auto id = nextId_++;
    auto* resource = &core::defaultCpuMemoryResource();
    boxes_.push_back({id,
        {std::min(a.x, b.x), std::min(a.y, b.y), std::min(a.z, b.z)},
        {std::max(a.x, b.x), std::max(a.y, b.y), std::max(a.z, b.z)},
        core::pmr::String(definition.surface.empty() ? "concrete" : definition.surface, resource),
        core::pmr::String(definition.tag, resource),
        definition.noNavigation,
        definition.bulletOnly,
        definition.playerOnly});
    navigation_.invalidate();
    return id;
}

void CollisionWorld::removeBox(std::uint32_t id)
{
    const auto found = std::find_if(boxes_.begin(), boxes_.end(), [id](const CollisionBox& box) {
        return box.id == id;
    });
    if (found != boxes_.end()) {
        boxes_.erase(found);
        navigation_.invalidate();
    }
}

std::string_view CollisionWorld::groundSurface(double x, double z) const
{
    if (!groundQuery_)
        return "concrete"; // Explicit unbound source groundSurfaceAt contract.
    const auto surface = groundQuery_(groundContext_, x, z);
    if (surface.empty())
        throw std::invalid_argument("JIMAO-NATIVE-PHYSICS-GROUND-SURFACE");
    return surface;
}

std::optional<RayHit> CollisionWorld::raycast(Point origin, Point direction, double maximum) const
{
    requirePoint(origin);
    requirePoint(direction);
    if (!std::isfinite(maximum) || maximum < 0)
        throw std::invalid_argument("JIMAO-NATIVE-PHYSICS-RAY-DISTANCE");
    double distance = maximum, normalSign = 0;
    const CollisionBox* nearestBox = nullptr;
    int normalAxis = -1, ground = 0;
    if (direction.y < -1e-6) {
        const auto groundDistance = (Contract::groundY - origin.y) / direction.y;
        if (groundDistance > 0 && groundDistance < distance) {
            if (origin.x + direction.x * groundDistance <= Contract::quayX) {
                distance = groundDistance;
                ground = 1;
            } else {
                const auto seaDistance = (Contract::seaY - origin.y) / direction.y;
                if (seaDistance > 0 && seaDistance < distance) {
                    distance = seaDistance;
                    ground = 2;
                }
            }
        }
    }
    const std::array<double, 3> o{origin.x, origin.y, origin.z};
    const std::array<double, 3> d{direction.x, direction.y, direction.z};
    for (const auto& box : boxes_) {
        if (box.playerOnly)
            continue;
        double entry = 0, exit = distance, sign = 0;
        int axis = -1;
        bool rejected = false;
        const std::array<double, 3> minimum{box.minimum.x, box.minimum.y, box.minimum.z};
        const std::array<double, 3> maximumPoint{box.maximum.x, box.maximum.y, box.maximum.z};
        for (int component = 0; component < 3; ++component) {
            if (d[component] == 0) {
                if (o[component] < minimum[component] || o[component] > maximumPoint[component]) {
                    rejected = true;
                    break;
                }
                continue;
            }
            const double reciprocal = 1 / d[component];
            auto nearValue = (minimum[component] - o[component]) * reciprocal;
            auto farValue = (maximumPoint[component] - o[component]) * reciprocal;
            double face = -1;
            if (nearValue > farValue) {
                std::swap(nearValue, farValue);
                face = 1;
            }
            if (nearValue > entry) {
                entry = nearValue;
                axis = component;
                sign = face;
            }
            if (farValue < exit)
                exit = farValue;
            if (entry > exit) {
                rejected = true;
                break;
            }
        }
        if (rejected || axis < 0)
            continue;
        distance = entry;
        nearestBox = &box;
        normalAxis = axis;
        normalSign = sign;
        ground = 0;
    }
    if (!nearestBox && !ground)
        return std::nullopt;
    RayHit result{distance,
        {origin.x + direction.x * distance,
            origin.y + direction.y * distance,
            origin.z + direction.z * distance},
        {},
        {},
        std::nullopt};
    if (ground) {
        result.normal.y = 1;
        result.surface = ground == 2 ? "water" : groundSurface(result.point.x, result.point.z);
    } else {
        result.normal = {normalAxis == 0 ? normalSign : 0,
            normalAxis == 1 ? normalSign : 0,
            normalAxis == 2 ? normalSign : 0};
        result.surface = nearestBox->surface;
        result.box = nearestBox->id;
    }
    return result;
}

bool CollisionWorld::lineOfSight(Point from, Point to) const
{
    requirePoint(from);
    requirePoint(to);
    Point direction{to.x - from.x, to.y - from.y, to.z - from.z};
    const auto distance = std::sqrt(
        direction.x * direction.x + direction.y * direction.y + direction.z * direction.z);
    if (distance < 1e-4)
        return true;
    direction.x *= 1 / distance;
    direction.y *= 1 / distance;
    direction.z *= 1 / distance;
    // Original maximum can be negative for a segment shorter than .05m. Such
    // segments cannot hit anything; don't pass a negative public ray length.
    return distance < 0.05 || !raycast(from, direction, distance - 0.05);
}

double CollisionWorld::groundHeight(double x, double z, double ceiling) const
{
    requirePoint({x, ceiling, z});
    auto ground = x <= Contract::quayX ? Contract::groundY : Contract::seaY;
    for (const auto& box : boxes_)
        if (!box.bulletOnly && x >= box.minimum.x && x <= box.maximum.x && z >= box.minimum.z
            && z <= box.maximum.z && box.maximum.y <= ceiling && box.maximum.y > ground)
            ground = box.maximum.y;
    return ground;
}

CapsuleContact CollisionWorld::moveCapsule(Point& position,
    Point& velocity,
    double delta,
    double radius,
    double height,
    bool allowStep) const
{
    requirePoint(position);
    requirePoint(velocity);
    if (!std::isfinite(delta) || delta < 0 || !std::isfinite(radius) || radius <= 0
        || !std::isfinite(height) || height <= 0)
        throw std::invalid_argument("JIMAO-NATIVE-PHYSICS-CAPSULE");
    CapsuleContact result;
    const auto dx = velocity.x * delta, dz = velocity.z * delta;
    const auto stepsValue = std::max(1.0, std::ceil(std::hypot(dx, dz) / (radius * 0.6)));
    if (!std::isfinite(stepsValue) || stepsValue > std::numeric_limits<int>::max())
        throw std::invalid_argument("JIMAO-NATIVE-PHYSICS-CAPSULE-DISPLACEMENT");
    const int steps = static_cast<int>(stepsValue);
    const double previousY = position.y;
    for (int step = 0; step < steps; ++step) {
        position.x += dx / steps;
        position.z += dz / steps;
        for (int iteration = 0; iteration < 3; ++iteration) {
            bool collided = false;
            for (const auto& box : boxes_) {
                if (box.bulletOnly
                    || box.maximum.y <= position.y + (allowStep ? Contract::stepHeight : 0.08)
                    || box.minimum.y >= position.y + height)
                    continue;
                const auto nearestX = std::clamp(position.x, box.minimum.x, box.maximum.x);
                const auto nearestZ = std::clamp(position.z, box.minimum.z, box.maximum.z);
                auto nx = position.x - nearestX, nz = position.z - nearestZ;
                const auto lengthSquared = nx * nx + nz * nz;
                if (lengthSquared >= radius * radius)
                    continue;
                if (lengthSquared > 1e-10) {
                    const auto length = std::sqrt(lengthSquared), penetration = radius - length;
                    nx /= length;
                    nz /= length;
                    position.x += nx * penetration;
                    position.z += nz * penetration;
                    const auto towardWall = velocity.x * nx + velocity.z * nz;
                    if (towardWall < 0) {
                        velocity.x -= nx * towardWall;
                        velocity.z -= nz * towardWall;
                    }
                } else {
                    const auto left = position.x - box.minimum.x;
                    const auto right = box.maximum.x - position.x;
                    const auto front = position.z - box.minimum.z;
                    const auto back = box.maximum.z - position.z;
                    const auto nearestFace = std::min({left, right, front, back});
                    if (nearestFace == left) {
                        position.x = box.minimum.x - radius;
                        if (velocity.x > 0)
                            velocity.x = 0;
                    } else if (nearestFace == right) {
                        position.x = box.maximum.x + radius;
                        if (velocity.x < 0)
                            velocity.x = 0;
                    } else if (nearestFace == front) {
                        position.z = box.minimum.z - radius;
                        if (velocity.z > 0)
                            velocity.z = 0;
                    } else {
                        position.z = box.maximum.z + radius;
                        if (velocity.z < 0)
                            velocity.z = 0;
                    }
                }
                collided = true;
                result.hitWall = true;
            }
            if (!collided)
                break;
        }
    }
    const auto nextY = position.y + velocity.y * delta, verticalRadius = radius * 0.7;
    auto ground = position.x <= Contract::quayX + verticalRadius ? Contract::groundY : -50;
    std::string_view surface;
    double ceiling = infinity;
    const auto stepCeiling = previousY + (allowStep ? Contract::stepHeight : 0.08) + 1e-4;
    for (const auto& box : boxes_) {
        if (box.bulletOnly || position.x + verticalRadius < box.minimum.x
            || position.x - verticalRadius > box.maximum.x
            || position.z + verticalRadius < box.minimum.z
            || position.z - verticalRadius > box.maximum.z)
            continue;
        if (box.maximum.y <= stepCeiling && box.maximum.y > ground) {
            ground = box.maximum.y;
            surface = box.surface;
        }
        if (box.minimum.y >= previousY + height - 0.05 && box.minimum.y < ceiling)
            ceiling = box.minimum.y;
    }
    if (velocity.y > 0 && nextY + height > ceiling) {
        position.y = ceiling - height;
        velocity.y = 0;
        result.hitCeiling = true;
    } else if (nextY <= ground) {
        position.y = ground;
        if (velocity.y < 0)
            velocity.y = 0;
        result.onGround = true;
    } else if (allowStep && velocity.y <= 0 && nextY - ground < Contract::stepHeight) {
        position.y = ground;
        velocity.y = 0;
        result.onGround = true;
    } else {
        position.y = nextY;
    }
    if (result.onGround)
        result.surface = surface.empty() ? groundSurface(position.x, position.z) : surface;
    return result;
}

NavigationGrid::NavigationGrid(const CollisionWorld& world)
    : world_(world), heapCells_(&core::defaultCpuMemoryResource()),
      pathCells_(&core::defaultCpuMemoryResource()), heapScores_(&core::defaultCpuMemoryResource())
{
    heapCells_.reserve(Contract::heapCapacity);
    heapScores_.reserve(Contract::heapCapacity);
    pathCells_.reserve(Contract::navigationCells);
}

void NavigationGrid::ensureBuilt()
{
    if (dirty_)
        build();
}

void NavigationGrid::build()
{
    blocked_.fill(0);
    dirty_ = false;
    for (const auto& box : world_.boxes()) {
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

int NavigationGrid::index(double x, double z) const
{
    const auto column = std::floor((x - Contract::navigationMinX) / Contract::navigationCell);
    const auto row = std::floor((z - Contract::navigationMinZ) / Contract::navigationCell);
    if (column < 0 || row < 0 || column >= width || row >= height)
        return -1;
    return static_cast<int>(row) * width + static_cast<int>(column);
}

Point NavigationGrid::center(int cell) const
{
    return {Contract::navigationMinX + ((cell % width) + 0.5) * Contract::navigationCell,
        0,
        Contract::navigationMinZ + ((cell / width) + 0.5) * Contract::navigationCell};
}

int NavigationGrid::nearest(double x, double z) const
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

bool NavigationGrid::isWalkable(double x, double z)
{
    requirePoint({x, 0, z});
    ensureBuilt();
    const auto cell = index(x, z);
    return cell >= 0 && !blocked_[cell];
}

bool NavigationGrid::clearCells(int from, int to) const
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

bool NavigationGrid::clearLine(Point from, Point to)
{
    requirePoint(from);
    requirePoint(to);
    ensureBuilt();
    const auto start = index(from.x, from.z), finish = index(to.x, to.z);
    return start >= 0 && finish >= 0 && clearCells(start, finish);
}

void NavigationGrid::push(int cell, double score)
{
    if (heapCells_.size() >= Contract::heapCapacity)
        throw std::length_error("JIMAO-NATIVE-NAVIGATION-HEAP-BUDGET");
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

int NavigationGrid::pop()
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

bool NavigationGrid::search(int from, int to)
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

bool NavigationGrid::findPath(Point from, Point to, core::pmr::Vector<Point>& output)
{
    requirePoint(from);
    requirePoint(to);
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

Point NavigationGrid::randomPoint(Point position, double radius, SourceRandom& random)
{
    requirePoint(position);
    if (!std::isfinite(radius) || radius < 0)
        throw std::invalid_argument("JIMAO-NATIVE-NAVIGATION-RADIUS");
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
    return cell >= 0 ? center(cell) : Point{position.x, 0, position.z};
}

const std::array<std::uint8_t, Contract::navigationCells>& NavigationGrid::occupancy()
{
    ensureBuilt();
    return blocked_;
}
} // namespace arp::jimao::test_reference
