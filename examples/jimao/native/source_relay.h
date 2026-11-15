#pragma once

#include "core/math.h"

#include <cstdint>

namespace arp::jimao::native {
enum class RelayState { Live, Cutting, Cut };

struct RelayVisual {
    std::uint32_t color = 16752680;
    double intensity = 6, doorAngle = 0, fanAngle = 0;
};

// B3's stateful relay presentation. Angles are source local Y rotations.
class SourceRelayAnimation final {
public:
    explicit SourceRelayAnimation(std::int32_t seed = 0, RelayState initial = RelayState::Live);
    void setState(RelayState);
    void update(double delta);

    RelayState state() const { return state_; }

    const RelayVisual& visual() const { return visual_; }

private:
    RelayState state_ = RelayState::Live;
    RelayVisual visual_;
    double time_ = 0, cutTime_ = 0, fanSpeed_ = .7, doorTarget_ = 0, doorVelocity_ = 0;
};
} // namespace arp::jimao::native
