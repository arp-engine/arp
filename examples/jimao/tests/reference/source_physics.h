#pragma once

#include "../../native/source_random.h"
#include "core/cpu_allocator.h"

#include <array>
#include <cstdint>
#include <optional>

namespace arp::jimao::test_reference {
using native::SourceRandom;

// Test-only reference of the original d3() algorithm. This is deliberately
// outside production sources; runtime collision must use physics::PhysicsWorld.
// Gameplay coordinates retain JS Number precision. Float conversion belongs to
// the render-payload boundary; this is not a second matrix/math implementation.
struct Point {
    double x = 0, y = 0, z = 0;
};

struct BoxDefinition {
    Point minimum, maximum;
    std::string_view surface = "concrete", tag;
    bool noNavigation = false, bulletOnly = false, playerOnly = false;
};

struct CollisionBox {
    std::uint32_t id;
    Point minimum, maximum;
    core::pmr::String surface, tag;
    bool noNavigation, bulletOnly, playerOnly;
};

struct RayHit {
    double distance;
    Point point, normal;
    std::string_view surface;
    std::optional<std::uint32_t> box;
};

struct CapsuleContact {
    bool onGround = false, hitWall = false, hitCeiling = false;
    std::string_view surface = "concrete";
};

// All constants below are the oi/u1/Ls/Ya/EA/ol/SA/yf source contract.
struct PhysicsContract {
    static constexpr Point minimum{-40, 0, -30}, maximum{40, 30, 30};
    static constexpr double groundY = 0, seaY = -1.6, quayX = 30;
    static constexpr double stepHeight = 0.42, navigationCell = 0.5;
    static constexpr double navigationMinX = -40, navigationMinZ = -32;
    static constexpr double navigationPadding = 0.5;
    static constexpr int navigationWidth = 142, navigationHeight = 124;
    static constexpr int navigationCells = navigationWidth * navigationHeight;
    static constexpr int searchExpansionLimit = 9000, nearestRingLimit = 12;
    static constexpr int lineIterationLimit = 600, randomPointAttempts = 24;
    // One initial entry plus at most eight relaxations per expanded node.
    static constexpr std::size_t heapCapacity = 1 + 8 * searchExpansionLimit;
};

class CollisionWorld;

class NavigationGrid final {
public:
    explicit NavigationGrid(const CollisionWorld&);

    void invalidate() { dirty_ = true; }

    void build();
    bool isWalkable(double x, double z);
    bool clearLine(Point from, Point to);
    bool findPath(Point from, Point to, core::pmr::Vector<Point>& output);
    Point randomPoint(Point center, double radius, SourceRandom&);
    const std::array<std::uint8_t, PhysicsContract::navigationCells>& occupancy();

private:
    void ensureBuilt();
    int index(double x, double z) const;
    int nearest(double x, double z) const;
    Point center(int cell) const;
    bool clearCells(int from, int to) const;
    bool search(int from, int to);
    void push(int cell, double score);
    int pop();
    const CollisionWorld& world_;
    bool dirty_ = true;
    std::array<std::uint8_t, PhysicsContract::navigationCells> blocked_{};
    std::array<float, PhysicsContract::navigationCells> scores_{};
    std::array<std::int32_t, PhysicsContract::navigationCells> parents_{};
    std::array<std::uint32_t, PhysicsContract::navigationCells> discovered_{}, visited_{};
    std::uint32_t generation_ = 0;
    core::pmr::Vector<int> heapCells_, pathCells_;
    core::pmr::Vector<double> heapScores_;
};

class CollisionWorld final {
public:
    using GroundSurfaceQuery = std::string_view (*)(const void*, double, double);
    explicit CollisionWorld(std::size_t maximumBoxes,
        GroundSurfaceQuery = nullptr,
        const void* groundContext = nullptr);
    CollisionWorld(const CollisionWorld&) = delete;
    CollisionWorld& operator=(const CollisionWorld&) = delete;
    std::uint32_t addBox(const BoxDefinition&);
    void removeBox(std::uint32_t id);
    std::optional<RayHit> raycast(Point origin, Point direction, double maximum = 500) const;
    bool lineOfSight(Point from, Point to) const;
    double groundHeight(double x, double z, double ceiling = 50) const;
    CapsuleContact moveCapsule(Point& position,
        Point& velocity,
        double delta,
        double radius = 0.32,
        double height = 1.8,
        bool allowStep = true) const;

    NavigationGrid& navigation() { return navigation_; }

    const core::pmr::Vector<CollisionBox>& boxes() const { return boxes_; }

private:
    std::string_view groundSurface(double x, double z) const;
    std::size_t maximumBoxes_;
    std::uint32_t nextId_ = 0;
    core::pmr::Vector<CollisionBox> boxes_;
    GroundSurfaceQuery groundQuery_;
    const void* groundContext_;
    NavigationGrid navigation_;
};
} // namespace arp::jimao::test_reference
