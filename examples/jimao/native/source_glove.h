#pragma once

#include "source_model_geometry.h"

namespace arp::jimao::native {
struct SourceGlovePose {
    std::array<std::array<double, 4>, 4> fingers{};
    std::optional<std::array<std::array<double, 4>, 2>> indexPoses;
    std::array<core::Vec3, 3> thumb;
    core::Vec3 forearm;
    double sleeve = .36;
    bool mirror = false;
};

struct SourceGlove {
    SourceColoredGeometry fabric;
    std::optional<std::array<SourceColoredGeometry, 2>> index;
    core::Vec3 knuckle;
};

// Vv procedural glove, wrist and sleeve. No static mesh or texture input.
class SourceGloveFactory final {
public:
    explicit SourceGloveFactory(GeometryBudget budget) : budget_(budget) {}

    SourceGlove build(const SourceGlovePose&) const;

private:
    struct Finger;
    SourceColoredGeometry finger(const Finger&) const;
    SourceColoredGeometry finger(unsigned, const std::array<double, 4>&) const;
    SourceColoredGeometry thumb(const std::array<core::Vec3, 3>&) const;
    SourceColoredGeometry palm() const;
    SourceColoredGeometry web(core::Vec3) const;
    GeometryBudget budget_;
};
} // namespace arp::jimao::native
