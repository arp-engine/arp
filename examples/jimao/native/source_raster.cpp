#include "source_raster.h"

#include "core/diagnostics/diagnostic_error.h"
#include "core/text/utf8_cursor.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace arp::jimao::native {
namespace {
template <class F> void eachGlyph(std::string_view text, F&& f)
{
    for (std::size_t offset = 0; offset < text.size();) {
        const auto scalar = core::Utf8Cursor::at(text, offset);
        if (!scalar.valid)
            throw core::DiagnosticError("JIMAO-CANVAS-UTF8");
        f(text.substr(offset, scalar.byteLength), scalar.value);
        offset += scalar.byteLength;
    }
}
} // namespace

std::uint32_t SourceRasterPainter::hash(std::string_view text)
{
    std::uint32_t hash = 2166136261u;
    eachGlyph(text, [&](std::string_view, std::uint32_t scalar) {
        if (scalar <= 0xffff)
            hash = (hash ^ scalar) * 16777619u;
        else {
            scalar -= 0x10000;
            hash = (hash ^ (0xd800 + (scalar >> 10))) * 16777619u;
            hash = (hash ^ (0xdc00 + (scalar & 1023))) * 16777619u;
        }
    });
    return hash;
}

void SourceRasterPainter::color(SourceCanvas& c, RasterColor color, bool stroke)
{
    c.draw(stroke ? CanvasOp::StrokeStyle : CanvasOp::FillStyle,
        {color[0], color[1], color[2], color[3]});
}

void SourceRasterPainter::polygon(SourceCanvas& c,
    double x,
    double y,
    double radius,
    SourceRandom& random,
    double irregularity,
    unsigned vertices)
{
    if (vertices < 3 || !std::isfinite(radius) || radius < 0 || !std::isfinite(irregularity)
        || irregularity < 0 || irregularity > 1)
        throw core::DiagnosticError("JIMAO-RASTER-POLYGON");
    c.draw(CanvasOp::Begin);
    for (unsigned i = 0; i < vertices; ++i) {
        const double angle = double(i) / vertices * 3.14159265358979323846 * 2;
        const double r = radius * (1 - irregularity + random.next() * irregularity * 2);
        c.draw(i ? CanvasOp::Line : CanvasOp::Move,
            {x + std::cos(angle) * r, y + std::sin(angle) * r});
    }
    c.draw(CanvasOp::Close);
}

double SourceRasterPainter::text(SourceCanvas& c,
    std::string_view text,
    double x,
    double y,
    double size,
    RasterColor ink,
    const RasterTextOptions& options,
    CanvasBudget budget)
{
    if (!std::isfinite(size) || size <= 0 || unsigned(options.font) > 2
        || unsigned(options.align) > 2 || !std::isfinite(options.spacing)
        || !std::isfinite(options.maximumWidth) || !std::isfinite(options.fitWidth)
        || options.maximumWidth < 0 || options.fitWidth < 0)
        throw core::DiagnosticError("JIMAO-RASTER-TEXT");
    const double spacing = options.spacing < 0 ? size * .06 : options.spacing;
    c.draw(CanvasOp::Font, {options.weight, size, double(options.font)});
    double width = 0;
    eachGlyph(text, [&](std::string_view glyph, std::uint32_t) {
        width += c.measure(glyph) + spacing;
    });
    width -= spacing;
    if (width <= 0)
        throw core::DiagnosticError("JIMAO-RASTER-TEXT-WIDTH");
    const double fit = options.maximumWidth && width > options.maximumWidth
        ? options.maximumWidth / width
        : options.fitWidth ? options.fitWidth / width
                           : 1;
    const double w = std::ceil(width * fit) + 8, h = std::ceil(size * 1.4);
    if (w < 2 || h < 2 || w > std::numeric_limits<unsigned>::max()
        || h > std::numeric_limits<unsigned>::max())
        throw core::DiagnosticError("JIMAO-RASTER-TEXT-EXTENT");
    BrowserSourceCanvas glyphs(CanvasExtent{unsigned(w), unsigned(h)}, budget);
    glyphs.draw(CanvasOp::Font, {options.weight, size, double(options.font)});
    glyphs.draw(CanvasOp::TextBaseline, {}, "alphabetic");
    color(glyphs, ink);
    glyphs.draw(CanvasOp::Scale, {fit, 1});
    double left = 4 / fit;
    const double baseline = size * 1.08;
    eachGlyph(text, [&](std::string_view glyph, std::uint32_t scalar) {
        const auto width = glyphs.measure(glyph);
        glyphs.draw(CanvasOp::FillText, {left, baseline}, glyph);
        if (options.font == RasterFont::Stencil && options.bridges && scalar != 0xb7
            && std::string_view("I1 -./:,'!").find(glyph) == std::string_view::npos) {
            glyphs.draw(CanvasOp::Save);
            glyphs.draw(CanvasOp::Composite, {}, "destination-out");
            glyphs.draw(
                CanvasOp::FillRect, {left + width * .5 - size * .032, 0, size * .064, size * 1.4});
            glyphs.draw(CanvasOp::Restore);
        }
        left += width + spacing;
    });
    const double origin = options.align == RasterAlign::Center ? x - width * fit / 2
        : options.align == RasterAlign::Right                  ? x - width * fit
                                                               : x;
    c.blit(glyphs, origin - 4, y - baseline);
    return width * fit;
}

void SourceRasterPainter::distress(SourceCanvas& canvas, double amount, SourceRandom& random)
{
    const double width = canvas.extent().width, height = canvas.extent().height;
    if (!std::isfinite(amount) || amount < 0 || amount > 1)
        throw core::DiagnosticError("JIMAO-RASTER-DISTRESS");
    if (amount <= 0)
        return;
    canvas.draw(CanvasOp::Save);
    canvas.draw(CanvasOp::Composite, {}, "destination-out");
    const auto chips = unsigned(std::floor(amount * width * height / 700));
    for (unsigned i = 0; i < chips; ++i) {
        const double radius = std::pow(random.next(), 3) * height * .09 + .6;
        canvas.draw(CanvasOp::Alpha, {.45 + random.next() * .55});
        const double x = random.next() * width, y = random.next() * height;
        canvas.draw(CanvasOp::Begin);
        for (unsigned vertex = 0; vertex < 7; ++vertex) {
            const double angle = double(vertex) / 7 * 3.14159265358979323846 * 2;
            const double r = radius * (1 - .5 + random.next() * .5 * 2);
            canvas.draw(vertex ? CanvasOp::Line : CanvasOp::Move,
                {x + std::cos(angle) * r, y + std::sin(angle) * r});
        }
        canvas.draw(CanvasOp::Close);
        canvas.draw(CanvasOp::Fill);
    }
    canvas.draw(CanvasOp::LineCap, {}, "round");
    for (unsigned i = 0; i < amount * 16; ++i) {
        const double x = random.next() * width, y = random.next() * height;
        const double angle = (random.next() - .5) * .7, length = (.1 + random.next() * .5) * width;
        canvas.draw(CanvasOp::Alpha, {.5 + random.next() * .5});
        const double a = random.next(), b = random.next();
        canvas.draw(CanvasOp::LineWidth, {.5 + a * b * 3});
        canvas.draw(CanvasOp::Begin);
        canvas.draw(CanvasOp::Move, {x, y});
        canvas.draw(CanvasOp::Line, {x + std::cos(angle) * length, y + std::sin(angle) * length});
        canvas.draw(CanvasOp::Stroke);
    }
    canvas.draw(CanvasOp::Alpha, {.8});
    for (unsigned i = 0; i < amount * width * height / 60; ++i) {
        const double x = random.next() * width, y = random.next() * height;
        const double w = 1 + random.next(), h = 1 + random.next();
        canvas.draw(CanvasOp::FillRect, {x, y, w, h});
    }
    for (unsigned i = 0; i < amount * 6; ++i) {
        const double x = random.next() * width, y = random.next() * height;
        const double radius = (.1 + random.next() * .25) * height;
        const double alpha = .25 + random.next() * .4;
        canvas.draw(CanvasOp::Alpha, {1});
        canvas.draw(CanvasOp::RadialFade, {x, y, radius, alpha});
        canvas.draw(CanvasOp::FillRect, {x - radius, y - radius, radius * 2, radius * 2});
    }
    canvas.draw(CanvasOp::Restore);
}
} // namespace arp::jimao::native
