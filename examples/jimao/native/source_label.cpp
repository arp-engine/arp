#include "source_label.h"

#include "core/diagnostics/diagnostic_error.h"
#include "core/text/string_utils.h"
#include "core/text/utf8_cursor.h"
#include "source_random.h"
#include "source_raster.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>

namespace arp::jimao::native {
namespace {
constexpr std::array<std::string_view, 6> names{
    "white", "black", "yellow", "red", "navy", "orange"};
constexpr std::array<std::array<double, 3>, 6> palette{
    {{226, 223, 213}, {24, 24, 26}, {222, 172, 30}, {168, 36, 28}, {24, 38, 58}, {206, 100, 30}}};
constexpr std::string_view sans =
    R"(600 100px "PingFang SC", "PingFang SC", "PingFang SC", Arial, sans-serif)";
constexpr std::string_view stencil =
    R"(700 100px "PingFang SC", "PingFang SC", "PingFang SC", Impact, "PingFang SC", Arial, sans-serif)";

void require(bool valid, const char* diagnostic)
{
    if (!valid)
        throw core::DiagnosticError(diagnostic);
}

template <class F> void glyphs(std::string_view text, F&& visit)
{
    for (std::size_t offset = 0; offset < text.size();) {
        const auto scalar = core::Utf8Cursor::at(text, offset);
        require(scalar.valid, "JIMAO-CANVAS-UTF8");
        visit(text.substr(offset, scalar.byteLength), scalar.value);
        offset += scalar.byteLength;
    }
}
} // namespace

SourceLabelPlan::SourceLabelPlan(SourceCanvas& metrics,
    std::string_view text,
    SourceLabelOptions options,
    SourceLabelBudget budget)
    : options_(options)
{
    require(unsigned(options.font) <= unsigned(LabelFont::Sans)
            && unsigned(options.color) < palette.size(),
        "JIMAO-LABEL-STYLE");
    require(std::isfinite(options.distress) && options.distress >= 0 && options.distress <= 1,
        "JIMAO-LABEL-DISTRESS");
    require(text.size() <= budget.maximumTextBytes, "JIMAO-LABEL-TEXT-BUDGET");
    glyphs(text, [](std::string_view, std::uint32_t scalar) {
        require((scalar >= 32 && scalar <= 126) || scalar == 0xb7
                || (scalar >= 0x4e00 && scalar <= 0x9fff),
            "JIMAO-LABEL-TEXT-PROFILE");
    });
    text_ = core::toUpperPmr(text.empty() ? " " : text, &core::defaultCpuMemoryResource());
    key_ = "l:";
    key_ += text_;
    key_ += '|';
    key_ += names[unsigned(options.color)];
    key_ += options.font == LabelFont::Sans ? "|sans|" : "|stencil|";
    std::array<char, 64> number{};
    const auto converted = std::to_chars(number.data(),
        number.data() + number.size(),
        options.distress == 0 ? 0.0 : options.distress);
    require(converted.ec == std::errc{}, "JIMAO-LABEL-KEY");
    key_.append(number.data(), converted.ptr);
    seed_ = SourceRasterPainter::hash(key_) + 17u;
    width_ = measure(metrics);
    require(std::isfinite(width_) && width_ > 0 && width_ <= budget.maximumMetricWidth,
        "JIMAO-LABEL-METRICS");
    scale_ = std::min(1.0, 2000 / (width_ + 32));
    extent_ = {unsigned(std::max(48.0, std::ceil((width_ + 32) * scale_))),
        unsigned(std::ceil(128 * scale_))};
    glyphExtent_ = {unsigned(std::ceil(width_)) + 8, 140};
}

std::string_view SourceLabelPlan::font() const
{
    return options_.font == LabelFont::Sans ? sans : stencil;
}

double SourceLabelPlan::measure(SourceCanvas& canvas) const
{
    canvas.draw(CanvasOp::Font, {}, font());
    double width = 0;
    glyphs(text_, [&](std::string_view glyph, std::uint32_t) {
        width += canvas.measure(glyph) + 6;
    });
    return width - 6;
}

void SourceLabelPlan::paint(SourceCanvas& target, SourceCanvas& letters) const
{
    require(target.extent().width == extent_.width && target.extent().height == extent_.height
            && letters.extent().width == glyphExtent_.width
            && letters.extent().height == glyphExtent_.height,
        "JIMAO-LABEL-EXTENT");
    require(
        target.commandCount() == 0 && letters.commandCount() == 0, "JIMAO-LABEL-CANVAS-NOT-FRESH");
    const auto rgb = palette[unsigned(options_.color)];
    target.draw(CanvasOp::Transform, {1, 0, 0, 1, 0, 0});
    target.draw(CanvasOp::Alpha, {1});
    target.draw(CanvasOp::Composite, {}, "source-over");
    target.draw(CanvasOp::FillStyle, {rgb[0], rgb[1], rgb[2], .012});
    target.draw(CanvasOp::FillRect, {0, 0, double(extent_.width), double(extent_.height)});
    target.draw(CanvasOp::Save);
    target.draw(CanvasOp::Scale, {scale_, scale_});
    const double measured = measure(target), fit = width_ / measured;
    require(unsigned(std::ceil(measured * fit)) + 8 == glyphExtent_.width,
        "JIMAO-LABEL-METRICS-CHANGED");
    letters.draw(CanvasOp::Font, {}, font());
    letters.draw(CanvasOp::TextBaseline, {}, "alphabetic");
    letters.draw(CanvasOp::FillStyle, {rgb[0], rgb[1], rgb[2], 1});
    letters.draw(CanvasOp::Scale, {fit, 1});
    double left = 4 / fit;
    glyphs(text_, [&](std::string_view glyph, std::uint32_t scalar) {
        const auto width = letters.measure(glyph);
        letters.draw(CanvasOp::FillText, {left, 108}, glyph);
        if (options_.font == LabelFont::Stencil && scalar != 0xb7
            && std::string_view("I1 -./:,'!").find(glyph) == std::string_view::npos) {
            letters.draw(CanvasOp::Save);
            letters.draw(CanvasOp::Composite, {}, "destination-out");
            letters.draw(CanvasOp::FillRect, {left + width * .5 - 3.2, 0, 6.4, 140});
            letters.draw(CanvasOp::Restore);
        }
        left += width + 6;
    });
    target.blit(letters, 12, 128 * .84 - 108);
    target.draw(CanvasOp::Restore);
    distress(target);
}

void SourceLabelPlan::distress(SourceCanvas& canvas) const
{
    SourceRandom random(seed_);
    SourceRasterPainter::distress(canvas, options_.distress, random);
}

} // namespace arp::jimao::native
