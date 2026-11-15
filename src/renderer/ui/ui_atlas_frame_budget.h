#pragma once

#include <cstddef>
#include <cstdint>

namespace arp::renderer::ui {

// Work limits for one owned CPU atlas/draw candidate. Pixel patches contain
// only newly rasterized cells, never a copy of the base atlas.
struct UnifiedUiAtlasFrameBudget {
    std::size_t maxInputCommands = 0;
    std::size_t maxResolvedCommands = 0;
    std::size_t maxTextBytes = 0;
    std::uint32_t maxNewGlyphs = 0;
    std::size_t maxPatchBytes = 0;
};

} // namespace arp::renderer::ui
