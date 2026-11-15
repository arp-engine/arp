#pragma once

#include <cstdint>

namespace arp::renderer {

struct RenderWorldObjectId {
    std::uint32_t slot = 0, generation = 0;

    bool valid() const noexcept { return generation != 0; }

    friend bool operator==(RenderWorldObjectId a, RenderWorldObjectId b)
    {
        return a.slot == b.slot && a.generation == b.generation;
    }

    friend bool operator!=(RenderWorldObjectId a, RenderWorldObjectId b) { return !(a == b); }
};

} // namespace arp::renderer
