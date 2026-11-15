#pragma once

#include "core/math/math.h"

namespace arp::renderer {

// Final display-owned TRS value. This is not a scene node, hierarchy or mutable
// logical transform; render-side players and draw adapters share this value.
struct RenderTransform {
    core::Vec3 translation{0, 0, 0};
    core::Vec3 scale{1, 1, 1};
    core::Quat rotation{};

    static RenderTransform identity() noexcept { return {}; }
};

} // namespace arp::renderer
