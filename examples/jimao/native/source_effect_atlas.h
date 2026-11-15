#pragma once

#include "source_canvas.h"

namespace arp::jimao::native {
struct SourceEffectAtlas {
    CanvasExtent extent;
    unsigned columns = 4, rows = 2;
    core::pmr::Vector<std::uint8_t> pixels{&core::defaultCpuMemoryResource()};
};

// Bb/Ob data atlases. All pixels are generated from the original formulas at
// startup; RG encodes lit normals, B thickness, A coverage. No sRGB conversion.
class SourceEffectAtlasFactory final {
public:
    explicit SourceEffectAtlasFactory(std::size_t maximumPixels) : maximumPixels_(maximumPixels) {}

    SourceEffectAtlas lit(unsigned tileSize = 128) const;
    SourceEffectAtlas additive(unsigned tileSize = 128) const;

private:
    SourceEffectAtlas allocate(unsigned) const;
    std::size_t maximumPixels_;
};
} // namespace arp::jimao::native
