#pragma once

#include "source_canvas.h"

namespace arp::jimao::native {
enum class LabelFont { Stencil, Sans };
enum class LabelColor { White, Black, Yellow, Red, Navy, Orange };

struct SourceLabelOptions {
    LabelFont font = LabelFont::Stencil;
    LabelColor color = LabelColor::White;
    double distress = .35;
};

struct SourceLabelBudget {
    std::size_t maximumTextBytes;
    double maximumMetricWidth;
};

// l3.label / qa / Ks. The plan owns source text and sizing; the platform only
// supplies standard CPU raster primitives and the original font metrics.
class SourceLabelPlan final {
public:
    SourceLabelPlan(SourceCanvas& metrics, std::string_view, SourceLabelOptions, SourceLabelBudget);

    CanvasExtent extent() const { return extent_; }

    CanvasExtent glyphExtent() const { return glyphExtent_; }

    std::string_view text() const { return text_; }

    std::string_view key() const { return key_; }

    std::uint32_t seed() const { return seed_; }

    double aspect() const { return double(extent_.width) / extent_.height; }

    void paint(SourceCanvas& target, SourceCanvas& glyphs) const;

private:
    double measure(SourceCanvas&) const;
    void distress(SourceCanvas&) const;
    std::string_view font() const;
    SourceLabelOptions options_;
    core::pmr::String text_{&core::defaultCpuMemoryResource()};
    core::pmr::String key_{&core::defaultCpuMemoryResource()};
    CanvasExtent extent_{}, glyphExtent_{};
    double width_ = 0, scale_ = 1;
    std::uint32_t seed_ = 0;
};
} // namespace arp::jimao::native
