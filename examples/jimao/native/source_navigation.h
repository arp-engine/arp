#pragma once

#include "source_mission.h"

namespace arp::jimao::native {
struct NavigationPoint {
    double x = 0, y = 0, z = 0;
};

struct SourceNavigationContract {
    static constexpr double navigationCell = .5, navigationMinX = -40, navigationMinZ = -32,
                            navigationPadding = .5;
    static constexpr double quayX = 30, stepHeight = .42;
    static constexpr int navigationWidth = 142, navigationHeight = 124,
                         navigationCells = navigationWidth * navigationHeight;
    static constexpr int searchExpansionLimit = 9000, nearestRingLimit = 12,
                         lineIterationLimit = 600, randomPointAttempts = 24;
    static constexpr std::size_t heapCapacity = 1 + 8 * searchExpansionLimit;
};

// A game navigation grid over admitted engine collider metadata. No ray or
// capsule collision solver is implemented here; physics stays in PhysicsWorld.
class SourceNavigation final : public MissionNavigation {
public:
    explicit SourceNavigation(const EnginePhysics&);
    void build();
    bool walkable(double x, double z) const override;
    bool isWalkable(double x, double z) const;
    bool clearLine(NavigationPoint, NavigationPoint);
    bool findPath(NavigationPoint, NavigationPoint, core::pmr::Vector<NavigationPoint>&);
    NavigationPoint randomPoint(NavigationPoint, double radius, SourceRandom&);
    const std::array<std::uint8_t, SourceNavigationContract::navigationCells>& occupancy();

private:
    void ensureBuilt() const;
    int index(double x, double z) const;
    int nearest(double x, double z) const;
    NavigationPoint center(int) const;
    bool clearCells(int from, int to) const;
    bool search(int from, int to);
    void push(int, double);
    int pop();
    const EnginePhysics& world_;
    bool built_ = false;
    std::array<std::uint8_t, SourceNavigationContract::navigationCells> blocked_{};
    std::array<float, SourceNavigationContract::navigationCells> scores_{};
    std::array<std::int32_t, SourceNavigationContract::navigationCells> parents_{};
    std::array<std::uint32_t, SourceNavigationContract::navigationCells> discovered_{}, visited_{};
    std::uint32_t generation_ = 0;
    core::pmr::Vector<int> heapCells_, pathCells_;
    core::pmr::Vector<double> heapScores_;
};
} // namespace arp::jimao::native
