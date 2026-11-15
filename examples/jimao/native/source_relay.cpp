#include "source_relay.h"

#include "core/diagnostics/diagnostic_error.h"

#include <algorithm>
#include <cmath>

namespace arp::jimao::native {
SourceRelayAnimation::SourceRelayAnimation(std::int32_t seed, RelayState initial)
    : time_((seed % 7) * .9)
{
    setState(initial);
    if (initial == RelayState::Cut)
        for (unsigned i = 0; i < 80; ++i)
            update(.05);
    else {
        update(0);
        if (initial == RelayState::Live)
            visual_.intensity = 6;
    }
}

void SourceRelayAnimation::setState(RelayState state)
{
    if (state == state_)
        return;
    switch (state) {
    case RelayState::Live:
        doorTarget_ = 0;
        break;
    case RelayState::Cutting:
        break;
    case RelayState::Cut:
        cutTime_ = 0;
        doorTarget_ = 1.32;
        doorVelocity_ = 2.5;
        break;
    default:
        throw core::DiagnosticError("JIMAO-RELAY-STATE");
    }
    state_ = state;
}

void SourceRelayAnimation::update(double delta)
{
    if (!std::isfinite(delta) || delta < 0)
        throw core::DiagnosticError("JIMAO-RELAY-DELTA");
    delta = std::min(delta, .1);
    time_ += delta;
    double speed = .7;
    visual_.color = 16752680;
    if (state_ == RelayState::Live)
        visual_.intensity = 5.5 + 3 * std::sin(time_ * 2.2);
    else if (state_ == RelayState::Cutting) {
        const bool flash = std::sin(time_ * 2 * 3.14159265358979323846 * 5.5) > 0;
        visual_.intensity = flash ? 9 : .5;
        visual_.color = flash ? 16767392 : 16752680;
        speed = 2.6 + std::sin(time_ * 9) * 1.5;
    } else {
        cutTime_ += delta;
        visual_.color = 16721940;
        speed = 0;
        if (cutTime_ < .3)
            visual_.intensity = 9;
        else if (cutTime_ < 2.6) {
            const double remaining = 1 - (cutTime_ - .3) / 2.3;
            visual_.intensity = 7 * remaining * remaining
                * (std::sin(cutTime_ * 37) * std::sin(cutTime_ * 13.3) > -.2 ? 1 : .08);
        } else
            visual_.intensity = 0;
    }
    fanSpeed_ += (speed - fanSpeed_) * std::min(1., delta * (state_ == RelayState::Cut ? 1.6 : 3));
    if (std::abs(fanSpeed_) > .001)
        visual_.fanAngle += fanSpeed_ * delta;
    if (std::abs(doorTarget_ - visual_.doorAngle) > .0001 || std::abs(doorVelocity_) > .001) {
        doorVelocity_ += (-(visual_.doorAngle - doorTarget_) * 30 - doorVelocity_ * 3.2) * delta;
        double next = visual_.doorAngle + doorVelocity_ * delta;
        if (next < 0) {
            next = 0;
            doorVelocity_ = std::abs(doorVelocity_) * .3;
        }
        if (next > 1.9) {
            next = 1.9;
            doorVelocity_ = -std::abs(doorVelocity_) * .4;
        }
        visual_.doorAngle = next;
    }
}
} // namespace arp::jimao::native
