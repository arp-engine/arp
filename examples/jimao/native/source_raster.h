#pragma once
#include "source_canvas.h"
#include "source_random.h"

#include <array>

namespace arp::jimao::native {
using RasterColor = std::array<double, 4>;
enum class RasterFont { Stencil, Sans, Mono };
enum class RasterAlign { Left, Center, Right };

struct RasterTextOptions {
    RasterFont font = RasterFont::Stencil;
    double weight = 700;
    double spacing = -1;
    bool bridges = true;
    double maximumWidth = 0, fitWidth = 0;
    RasterAlign align = RasterAlign::Left;
};

// Shared qa, Ks and ra recipes. Ownership stays in the game raster domain.
class SourceRasterPainter final {
public:
    static std::uint32_t hash(std::string_view);
    static void polygon(SourceCanvas&,
        double x,
        double y,
        double radius,
        SourceRandom&,
        double irregularity = .35,
        unsigned vertices = 9);
    static void distress(SourceCanvas&, double amount, SourceRandom&);
    static double text(SourceCanvas&,
        std::string_view,
        double x,
        double y,
        double size,
        RasterColor,
        const RasterTextOptions&,
        CanvasBudget);
    static void color(SourceCanvas&, RasterColor, bool stroke = false);
};
} // namespace arp::jimao::native
