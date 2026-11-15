#pragma once

#include "source_raster.h"

namespace arp::jimao::native {
struct SourceImpactAtlas {
    CanvasExtent extent;
    core::pmr::Vector<std::uint8_t> map{&core::defaultCpuMemoryResource()},
        orm{&core::defaultCpuMemoryResource()}, normal{&core::defaultCpuMemoryResource()};
};

// Hb/1: eight Canvas impact cells plus height-derived normals. Row zero is the
// Canvas top in all three images; the upload contract explicitly flips it.
class SourceImpactAtlasFactory final {
public:
    explicit SourceImpactAtlasFactory(CanvasBudget budget) : budget_(budget) {}

    SourceImpactAtlas build(unsigned tileSize = 256) const;
    void paint(
        SourceCanvas& albedo, SourceCanvas& orm, SourceCanvas& height, unsigned tileSize) const;

private:
    CanvasBudget budget_;
};
} // namespace arp::jimao::native
