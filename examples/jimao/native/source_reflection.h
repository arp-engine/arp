#pragma once
#include "source_frame.h"

namespace arp::jimao::native {
struct ReflectionBudget {
    std::size_t maximumPixels;
};

// Source zb reflected camera + oblique clip data. Renderer resources stay RHI-owned.
class SourceReflectionPlan final {
public:
    SourceReflectionPlan(unsigned width, unsigned height, double quality, ReflectionBudget);
    void update(SourceSceneData&, const SourceFrameInput&, bool enabled = true) const;

    std::array<unsigned, 2> extent() const { return extent_; }

private:
    unsigned width_, height_;
    double quality_;
    std::array<unsigned, 2> extent_;
};
} // namespace arp::jimao::native
