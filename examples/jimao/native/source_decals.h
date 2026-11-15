#pragma once
#include "source_raster.h"

namespace arp::jimao::native {
struct SourceDecalImage {
    CanvasExtent extent;
    double roughness = .7, metalness = 0;
    core::pmr::Vector<std::uint8_t> pixels{&core::defaultCpuMemoryResource()};
};

// l3 named decals, generated on demand from native paint recipes.
class SourceDecalFactory final {
public:
    explicit SourceDecalFactory(CanvasBudget budget) : budget_(budget) {}

    SourceDecalImage build(std::string_view name) const;

private:
    CanvasBudget budget_;
};
} // namespace arp::jimao::native
