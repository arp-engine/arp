#include "source_decals.h"

#include "core/diagnostics/diagnostic_error.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>

namespace arp::jimao::native {
namespace {
constexpr double pi = 3.14159265358979323846;
constexpr RasterColor white{226, 223, 213, 1}, black{24, 24, 26, 1}, yellow{222, 172, 30, 1},
    red{168, 36, 28, 1}, navy{24, 38, 58, 1}, orange{206, 100, 30, 1};

struct Point {
    double x, y;
};

struct Stop {
    double offset;
    RasterColor color;
};

struct Definition {
    std::string_view name;
    CanvasExtent extent;
    RasterColor bleed;
    bool hasBleed = true;
    double roughness = .7, metalness = 0;
};

constexpr Definition definitions[] = {{"hazard_flammable", {256, 256}, red},
    {"hazard_voltage", {256, 256}, yellow},
    {"hazard_general", {256, 256}, yellow},
    {"arrow", {384, 192}, white},
    {"no_entry", {256, 256}, red},
    {"logo_a", {640, 192}, white},
    {"logo_b", {640, 192}, white},
    {"logo_c", {640, 192}, navy},
    {"logo_d", {640, 192}, white},
    {"berth4", {640, 224}, yellow},
    {"caution_stripes", {512, 128}, black},
    {"grime_streak", {128, 256}, {26, 23, 19, 1}, true, .85},
    {"rust_run", {128, 256}, {118, 52, 18, 1}, true, .9},
    {"oil_stain", {256, 256}, {10, 10, 11, 1}, true, .12},
    {"leak_stain", {192, 256}, {160, 154, 132, 1}, true, .8},
    {"bullet_metal", {128, 128}, {96, 52, 40, 1}, true, .4, .8},
    {"bullet_concrete", {128, 128}, {168, 164, 154, 1}, true, .95},
    {"scorch", {256, 256}, {8, 7, 6, 1}, true, .95},
    {"crack", {256, 256}, {20, 19, 18, 1}, true, .95},
    {"graffiti_tag", {384, 256}, {206, 214, 208, 1}, true, .6},
    {"csc_plate", {288, 200}, {}, false, .45, .75},
    {"numbers_0_9", {640, 128}, white}};

class DecalPainter final {
public:
    DecalPainter(SourceCanvas& canvas, CanvasBudget budget, std::string_view name)
        : c(canvas), budget(budget), random(SourceRasterPainter::hash(name) + 17),
          w(canvas.extent().width), h(canvas.extent().height)
    {}

    void paint(std::string_view);

private:
    void ink(RasterColor value) { SourceRasterPainter::color(c, value); }

    void stroke(RasterColor value, double width)
    {
        SourceRasterPainter::color(c, value, true);
        c.draw(CanvasOp::LineWidth, {width});
    }

    void fill(double x, double y, double width, double height)
    {
        c.draw(CanvasOp::FillRect, {x, y, width, height});
    }

    void path(std::initializer_list<Point> points, bool close = true)
    {
        c.draw(CanvasOp::Begin);
        bool first = true;
        for (const auto p : points) {
            c.draw(first ? CanvasOp::Move : CanvasOp::Line, {p.x, p.y});
            first = false;
        }
        if (close)
            c.draw(CanvasOp::Close);
    }

    void disk(double x, double y, double radius, double begin = 0, double end = 7)
    {
        c.draw(CanvasOp::Begin);
        c.draw(CanvasOp::Arc, {x, y, radius, begin, end, 0});
        c.draw(CanvasOp::Fill);
    }

    void radial(double x, double y, double inner, double outer, std::initializer_list<Stop> stops)
    {
        c.draw(CanvasOp::RadialGradient, {x, y, inner, x, y, outer});
        gradientStops(stops);
    }

    void linear(double x, double y, double ex, double ey, std::initializer_list<Stop> stops)
    {
        c.draw(CanvasOp::LinearGradient, {x, y, ex, ey});
        gradientStops(stops);
    }

    void gradientStops(std::initializer_list<Stop> stops)
    {
        for (const auto& s : stops)
            c.draw(
                CanvasOp::GradientStop, {s.offset, s.color[0], s.color[1], s.color[2], s.color[3]});
    }

    void polygon(
        double x, double y, double radius, double irregularity = .35, unsigned vertices = 9)
    {
        SourceRasterPainter::polygon(c, x, y, radius, random, irregularity, vertices);
    }

    void distress(double amount) { SourceRasterPainter::distress(c, amount, random); }

    void text(std::string_view value,
        double x,
        double y,
        double size,
        RasterColor color,
        RasterTextOptions options = {})
    {
        SourceRasterPainter::text(c, value, x, y, size, color, options, budget);
    }

    void warningTriangle();
    void logo(std::string_view);
    void crack(double x, double y, double angle, double length, double width, unsigned branches);
    void graffitiStroke(const Point*, std::size_t, double, RasterColor);
    SourceCanvas& c;
    CanvasBudget budget;
    SourceRandom random;
    double w, h;
};

void DecalPainter::warningTriangle()
{
    c.draw(CanvasOp::LineJoin, {}, "round");
    path({{w / 2, h * .12}, {w * .9, h * .84}, {w * .1, h * .84}});
    stroke(black, w * .11);
    c.draw(CanvasOp::Stroke);
    ink(yellow);
    c.draw(CanvasOp::Fill);
    stroke(black, w * .035);
    c.draw(CanvasOp::Stroke);
}

void DecalPainter::logo(std::string_view name)
{
    const auto primary = name == "logo_c" ? navy : white;
    const auto accent = name == "logo_b" ? orange : name == "logo_d" ? yellow : primary;
    ink(primary);
    SourceRasterPainter::color(c, primary, true);
    c.draw(CanvasOp::Save);
    c.draw(CanvasOp::Translate, {h * .5, h * .5});
    const double m = h * .38;
    if (name == "logo_a") {
        c.draw(CanvasOp::LineWidth, {m * .13});
        c.draw(CanvasOp::Begin);
        c.draw(CanvasOp::Arc, {0, 0, m * .92, .25 * pi, 1.75 * pi, 0});
        c.draw(CanvasOp::Stroke);
        path({{0, -m * 1.08}, {m * .26, 0}, {0, m * .62}, {-m * .26, 0}});
        c.draw(CanvasOp::Fill);
        path({{m * .5, 0}, {m * 1.12, -m * .1}, {m * 1.12, m * .1}});
        c.draw(CanvasOp::Fill);
    } else if (name == "logo_b") {
        ink(accent);
        for (unsigned i = 0; i < 2; ++i) {
            const double y = -m * .35 + i * m * .55, e = m * (.3 - i * .06);
            c.draw(CanvasOp::Begin);
            c.draw(CanvasOp::Move, {-m * 1.05, y - m * .25});
            c.draw(CanvasOp::Quadratic, {-m * .3, y - m * .2, 0, y + m * .35});
            c.draw(CanvasOp::Quadratic, {m * .3, y - m * .2, m * 1.05, y - m * .25});
            c.draw(CanvasOp::Quadratic, {m * .35, y + e * .2, 0, y + m * .35 + e});
            c.draw(CanvasOp::Quadratic, {-m * .35, y + e * .2, -m * 1.05, y - m * .25});
            c.draw(CanvasOp::Fill);
        }
    } else if (name == "logo_c") {
        c.draw(CanvasOp::Begin);
        c.draw(CanvasOp::Arc, {0, m * .25, m * .55, pi, 0, 0});
        c.draw(CanvasOp::Close);
        c.draw(CanvasOp::Fill);
        c.draw(CanvasOp::LineWidth, {m * .1});
        c.draw(CanvasOp::LineCap, {}, "butt");
        for (unsigned i = 0; i < 7; ++i) {
            const double angle = pi + (i + .5) / 7 * pi;
            path({{std::cos(angle) * m * .7, m * .25 + std::sin(angle) * m * .7},
                     {std::cos(angle) * m * 1.05, m * .25 + std::sin(angle) * m * 1.05}},
                false);
            c.draw(CanvasOp::Stroke);
        }
        fill(-m * 1.05, m * .42, m * 2.1, m * .13);
        fill(-m * .8, m * .68, m * 1.6, m * .1);
    } else {
        fill(-m, -m, m * .5, m * 2);
        fill(m * .5, -m, m * .5, m * 2);
        fill(-m, -m * .2, m * 2, m * .4);
        ink(accent);
        fill(-m * .32, -m, m * .64, m * .5);
        fill(-m * .32, m * .5, m * .64, m * .5);
    }
    c.draw(CanvasOp::Restore);
    const auto title = name == "logo_a" ? "几猫北航"
        : name == "logo_b"              ? "几猫远洋"
        : name == "logo_c"              ? "几猫太平洋"
                                        : "几猫联运";
    const auto sub = name == "logo_a" ? "北极 · 大西洋 · 支线运输"
        : name == "logo_b"            ? "集装箱运输"
        : name == "logo_c"            ? "远洋 · 冷链 · 散货"
                                      : "多式联运";
    RasterTextOptions headline;
    headline.weight = 900;
    headline.bridges = false;
    headline.maximumWidth = w - h * 1.05;
    headline.spacing = h * .012;
    text(title, h, h * .6, h * .42, primary, headline);
    ink(accent);
    fill(h, h * .67, w - h * 1.12, h * .022);
    RasterTextOptions subtitle;
    subtitle.font = RasterFont::Sans;
    subtitle.weight = 600;
    subtitle.spacing = h * .035;
    subtitle.maximumWidth = w - h * 1.1;
    text(sub, h, h * .84, h * .115, primary, subtitle);
    distress(.35);
}

void DecalPainter::crack(
    double x, double y, double angle, double length, double width, unsigned branches)
{
    const RasterColor color{20, 19, 18, .6 + .35 * std::min(1., width / 2.5)};
    stroke(color, width);
    c.draw(CanvasOp::Begin);
    c.draw(CanvasOp::Move, {x, y});
    const auto segments = unsigned(std::floor(length / 9));
    for (unsigned i = 0; i < segments; ++i) {
        angle += (random.next() - .5) * .8;
        x += std::cos(angle) * 9;
        y += std::sin(angle) * 9;
        c.draw(CanvasOp::Line, {x, y});
        if (branches > 0 && random.next() < .22) {
            c.draw(CanvasOp::Stroke);
            const double sign = random.next() < .5 ? 1 : -1;
            const double next = angle + sign * (.5 + random.next() * .7);
            const double size = length * (.3 + random.next() * .3);
            crack(x, y, next, size, width * .6, branches - 1);
            stroke(color, width);
            c.draw(CanvasOp::Begin);
            c.draw(CanvasOp::Move, {x, y});
        }
    }
    c.draw(CanvasOp::Stroke);
}

void DecalPainter::graffitiStroke(
    const Point* points, std::size_t count, double width, RasterColor color)
{
    stroke(color, width);
    c.draw(CanvasOp::Begin);
    c.draw(CanvasOp::Move, {points[0].x, points[0].y});
    for (std::size_t i = 1; i < count - 1; i += 2)
        c.draw(CanvasOp::Quadratic, {points[i].x, points[i].y, points[i + 1].x, points[i + 1].y});
    c.draw(CanvasOp::Stroke);
}

void DecalPainter::paint(std::string_view name)
{
    if (name.substr(0, 5) == "logo_") {
        logo(name);
        return;
    }
    if (name == "hazard_flammable") {
        c.draw(CanvasOp::Save);
        c.draw(CanvasOp::Translate, {w / 2, h / 2});
        c.draw(CanvasOp::Rotate, {pi / 4});
        ink(red);
        fill(-86, -86, 172, 172);
        stroke(white, 5);
        c.draw(CanvasOp::StrokeRect, {-76, -76, 152, 152});
        c.draw(CanvasOp::Restore);
        c.draw(CanvasOp::Save);
        c.draw(CanvasOp::Translate, {w / 2, h / 2 - 8});
        ink(white);
        c.draw(CanvasOp::Begin);
        c.draw(CanvasOp::Move, {2, -64});
        c.draw(CanvasOp::Bezier, {34, -28, 40, 6, 24, 28});
        c.draw(CanvasOp::Bezier, {12, 44, -12, 44, -24, 28});
        c.draw(CanvasOp::Bezier, {-40, 6, -20, -12, -15, -34});
        c.draw(CanvasOp::Bezier, {-6, -28, 0, -44, 2, -64});
        c.draw(CanvasOp::Fill);
        ink(red);
        c.draw(CanvasOp::Begin);
        c.draw(CanvasOp::Move, {1, -10});
        c.draw(CanvasOp::Bezier, {15, 6, 15, 24, 0, 31});
        c.draw(CanvasOp::Bezier, {-15, 24, -13, 8, 1, -10});
        c.draw(CanvasOp::Fill);
        ink(white);
        fill(-34, 50, 68, 6);
        c.draw(CanvasOp::Restore);
        RasterTextOptions o;
        o.align = RasterAlign::Center;
        o.weight = 900;
        o.bridges = false;
        text("3", w / 2, h * .9, 34, white, o);
        distress(.3);
    } else if (name == "hazard_voltage") {
        warningTriangle();
        ink(black);
        c.draw(CanvasOp::Save);
        c.draw(CanvasOp::Translate, {w / 2, h * .56});
        path({{12, -58}, {-24, 4}, {-3, 4}, {-16, 50}, {26, -14}, {5, -14}, {22, -58}});
        c.draw(CanvasOp::Fill);
        c.draw(CanvasOp::Restore);
        distress(.3);
    } else if (name == "hazard_general") {
        warningTriangle();
        ink(black);
        path({{w / 2 - 13, h * .34},
            {w / 2 + 13, h * .34},
            {w / 2 + 7, h * .62},
            {w / 2 - 7, h * .62}});
        c.draw(CanvasOp::Fill);
        disk(w / 2, h * .715, 11);
        distress(.3);
    } else if (name == "arrow") {
        ink(white);
        path({{20, 68}, {226, 68}, {226, 22}, {364, 96}, {226, 170}, {226, 124}, {20, 124}});
        c.draw(CanvasOp::Fill);
        c.draw(CanvasOp::Composite, {}, "destination-out");
        fill(118, 0, 9, h);
        fill(232, 0, 7, h);
        c.draw(CanvasOp::Composite, {}, "source-over");
        distress(.5);
    } else if (name == "no_entry") {
        ink(white);
        disk(128, 128, 112);
        ink(red);
        disk(128, 128, 102);
        ink(white);
        fill(52, 106, 152, 44);
        distress(.3);
    } else if (name == "berth4") {
        stroke(yellow, 12);
        c.draw(CanvasOp::StrokeRect, {14, 14, w - 28, h - 28});
        c.draw(CanvasOp::Composite, {}, "destination-out");
        for (double x : {w * .25, w * .75})
            fill(x - 6, 0, 12, h);
        c.draw(CanvasOp::Composite, {}, "source-over");
        RasterTextOptions o;
        o.align = RasterAlign::Center;
        o.weight = 900;
        o.maximumWidth = w - 80;
        text("四号泊位", w / 2, h * .76, h * .66, yellow, o);
        distress(.55);
    } else if (name == "caution_stripes") {
        ink(black);
        fill(0, 8, w, h - 16);
        c.draw(CanvasOp::Save);
        c.draw(CanvasOp::Begin);
        c.draw(CanvasOp::Rect, {0, 8, w, h - 16});
        c.draw(CanvasOp::Clip);
        ink(yellow);
        for (double x = -h; x < w + h; x += 64) {
            path({{x, h}, {x + 32, h}, {x + 32 + h, 0}, {x + h, 0}});
            c.draw(CanvasOp::Fill);
        }
        c.draw(CanvasOp::Restore);
        distress(.5);
    } else if (name == "grime_streak" || name == "rust_run") {
        const bool rust = name == "rust_run";
        for (unsigned i = 0; i < (rust ? 40u : 46u); ++i) {
            const double a = random.next(), b = random.next(),
                         x = w * ((rust ? .2 : .12) + (rust ? .6 : .76) * (a * .5 + b * .5));
            const double length = h * ((rust ? .2 : .25) + random.next() * (rust ? .75 : .7));
            const double c1 = random.next(), c2 = random.next(),
                         width = (rust ? 1.2 : 1.5) + c1 * c2 * (rust ? 9 : 12);
            const double alpha = (rust ? .08 : .05) + random.next() * (rust ? .22 : .16);
            if (rust) {
                const bool dark = random.next() < .5;
                const double r = dark ? 118 : 150, g = dark ? 52 : 78, b = dark ? 18 : 26;
                linear(0,
                    8,
                    0,
                    length,
                    {{0, {r, g, b, alpha * 1.4}}, {.3, {r, g, b, alpha}}, {1, {r, g, b, 0}}});
                fill(x - width / 2, 8, width, length);
            } else {
                linear(0,
                    0,
                    0,
                    length,
                    {{0, {26, 23, 19, alpha}},
                        {.15, {26, 23, 19, alpha * 1.3}},
                        {1, {26, 23, 19, 0}}});
                const double offset = (random.next() - .5) * 2;
                fill(x - width / 2 + offset, 0, width, length);
            }
        }
        if (rust)
            for (unsigned i = 0; i < 9; ++i) {
                const bool dark = random.next() < .5;
                const double alpha = .5 + random.next() * .4;
                ink(dark ? RasterColor{70, 30, 14, alpha} : RasterColor{104, 44, 16, alpha});
                const double x = w * (.3 + random.next() * .4), y = 6 + random.next() * 12,
                             r = 3 + random.next() * 8;
                polygon(x, y, r, .5, 7);
                c.draw(CanvasOp::Fill);
            }
    } else if (name == "oil_stain") {
        for (unsigned i = 0; i < 26; ++i) {
            const double angle = random.next() * 7, radius = std::pow(random.next(), 1.5) * w * .26;
            const double x = w / 2 + std::cos(angle) * radius,
                         y = h / 2 + std::sin(angle) * radius * .8,
                         r = w * (.06 + random.next() * .16), alpha = .35 + random.next() * .3;
            radial(x,
                y,
                r * .2,
                r,
                {{0, {10, 10, 11, alpha}}, {.75, {12, 11, 10, .22}}, {1, {12, 11, 10, 0}}});
            fill(x - r, y - r, r * 2, r * 2);
        }
        for (unsigned i = 0; i < 30; ++i) {
            ink({10, 10, 11, .3 + random.next() * .4});
            const double a = random.next() * 7, r = w * (.25 + random.next() * .2);
            const double size = 1 + random.next() * 4;
            disk(w / 2 + std::cos(a) * r, h / 2 + std::sin(a) * r, size);
        }
    } else if (name == "leak_stain") {
        for (unsigned i = 0; i < 18; ++i) {
            const double x = w * (.3 + random.next() * .4), y = h * (.12 + random.next() * .2),
                         r = w * (.1 + random.next() * .2), alpha = .18 + random.next() * .2;
            radial(x,
                y,
                r * .5,
                r,
                {{0, {150, 146, 130, 0}}, {.8, {168, 162, 140, alpha}}, {1, {168, 162, 140, 0}}});
            fill(x - r, y - r, r * 2, r * 2);
        }
        for (unsigned i = 0; i < 22; ++i) {
            const double x = w * (.25 + .5 * random.next()), length = h * (.3 + random.next() * .6),
                         width = 2 + random.next() * 9, alpha = .08 + random.next() * .16;
            const bool pale = random.next() < .6;
            const double r = pale ? 160 : 60, g = pale ? 154 : 66, b = pale ? 132 : 52;
            linear(0, h * .2, 0, h * .2 + length, {{0, {r, g, b, alpha}}, {1, {r, g, b, 0}}});
            fill(x, h * .2, width, length);
        }
    } else if (name == "bullet_metal") {
        ink({96, 52, 40, .9});
        polygon(64, 64, 30, .4, 11);
        c.draw(CanvasOp::Fill);
        ink({150, 152, 156, .95});
        polygon(64, 64, 22, .3, 12);
        c.draw(CanvasOp::Fill);
        stroke({205, 207, 210, .9}, 1);
        for (unsigned i = 0; i < 14; ++i) {
            const double a = random.next() * 7, x = 64 + std::cos(a) * 9, y = 64 + std::sin(a) * 9;
            const double ex = 64 + std::cos(a) * (16 + random.next() * 10),
                         ey = 64 + std::sin(a) * (16 + random.next() * 10);
            path({{x, y}, {ex, ey}}, false);
            c.draw(CanvasOp::Stroke);
        }
        radial(64, 64, 2, 12, {{0, {4, 4, 5, 1}}, {.75, {10, 10, 12, 1}}, {1, {70, 72, 76, .9}}});
        polygon(64, 64, 12, .15, 12);
        c.draw(CanvasOp::Fill);
        stroke({230, 232, 235, .85}, 1.5);
        c.draw(CanvasOp::Begin);
        c.draw(CanvasOp::Arc, {64, 64, 12.5, 3.6, 5.6, 0});
        c.draw(CanvasOp::Stroke);
    } else if (name == "bullet_concrete") {
        radial(64, 64, 20, 60, {{0, {176, 172, 162, .5}}, {1, {176, 172, 162, 0}}});
        fill(0, 0, w, h);
        ink({168, 164, 154, .95});
        polygon(64, 64, 32, .35, 13);
        c.draw(CanvasOp::Fill);
        ink({120, 116, 108, .95});
        polygon(65, 66, 20, .35, 11);
        c.draw(CanvasOp::Fill);
        stroke({40, 38, 36, .8}, 1);
        for (unsigned i = 0; i < 6; ++i) {
            double a = random.next() * 7, x = 64 + std::cos(a) * 14, y = 64 + std::sin(a) * 14;
            c.draw(CanvasOp::Begin);
            c.draw(CanvasOp::Move, {x, y});
            for (unsigned j = 0; j < 5; ++j) {
                a += (random.next() - .5) * .9;
                x += std::cos(a) * 8;
                y += std::sin(a) * 8;
                c.draw(CanvasOp::Line, {x, y});
            }
            c.draw(CanvasOp::Stroke);
        }
        radial(64, 64, 1, 11, {{0, {18, 17, 16, 1}}, {1, {60, 58, 54, .95}}});
        polygon(64, 64, 10, .3, 9);
        c.draw(CanvasOp::Fill);
        for (unsigned i = 0; i < 40; ++i) {
            ink(random.next() < .5 ? RasterColor{90, 86, 80, .8} : RasterColor{190, 186, 176, .8});
            const double a = random.next() * 7, r = 10 + random.next() * 24;
            const double width = 1 + random.next() * 2, height = 1 + random.next() * 2;
            fill(64 + std::cos(a) * r, 64 + std::sin(a) * r, width, height);
        }
    } else if (name == "scorch") {
        for (unsigned i = 0; i < 40; ++i) {
            const double a = random.next() * 7, r = std::pow(random.next(), 1.2) * w * .3,
                         x = w / 2 + std::cos(a) * r, y = h / 2 + std::sin(a) * r;
            const double size = w * (.07 + random.next() * .15) * (1.2 - r / (w * .4)),
                         alpha = .3 + random.next() * .3;
            radial(x, y, 0, std::max(4., size), {{0, {8, 7, 6, alpha}}, {1, {8, 7, 6, 0}}});
            fill(0, 0, w, h);
        }
        SourceRasterPainter::color(c, {8, 7, 6, .25}, true);
        for (unsigned i = 0; i < 50; ++i) {
            const double a = random.next() * 7, begin = w * .1,
                         end = w * (.25 + random.next() * .22);
            c.draw(CanvasOp::LineWidth, {1 + random.next() * 3});
            path({{w / 2 + std::cos(a) * begin, h / 2 + std::sin(a) * begin},
                     {w / 2 + std::cos(a) * end, h / 2 + std::sin(a) * end}},
                false);
            c.draw(CanvasOp::Stroke);
        }
    } else if (name == "crack") {
        c.draw(CanvasOp::LineCap, {}, "round");
        c.draw(CanvasOp::LineJoin, {}, "round");
        double a = random.next() * 7;
        crack(w * .5, h * .5, a, w * .42, 2.6, 3);
        a = random.next() * 7 + 2;
        crack(w * .5, h * .5, a, w * .4, 2.2, 3);
        a = random.next() * 7 + 4;
        crack(w * .5, h * .5, a, w * .36, 1.8, 2);
    } else if (name == "graffiti_tag") {
        c.draw(CanvasOp::LineCap, {}, "round");
        c.draw(CanvasOp::LineJoin, {}, "round");
        constexpr Point paths[4][7] = {
            {{40, 60}, {36, 130}, {48, 200}, {70, 150}, {44, 128}, {80, 110}, {104, 70}},
            {{104, 70}, {76, 140}, {108, 190}, {150, 200}, {150, 110}, {140, 60}, {112, 84}},
            {{168, 196}, {172, 120}, {186, 62}, {200, 110}, {226, 92}, {214, 150}, {236, 196}},
            {{250, 76}, {300, 60}, {318, 66}, {282, 110}, {262, 178}, {300, 200}, {334, 176}}};
        constexpr RasterColor color{206, 214, 208, .92};
        for (const auto& points : paths) {
            graffitiStroke(points, 7, 12, {206, 214, 208, .25});
            graffitiStroke(points, 7, 7, color);
        }
        constexpr Point underline[] = {{30, 222}, {180, 236}, {352, 206}},
                        accent[] = {{330, 40}, {344, 30}, {356, 44}};
        graffitiStroke(underline, 3, 5, color);
        graffitiStroke(accent, 3, 5, color);
        for (unsigned i = 0; i < 7; ++i) {
            const double x = 50 + random.next() * 290, y = 150 + random.next() * 50,
                         height = 12 + random.next() * 46;
            linear(0, y, 0, y + height, {{0, color}, {1, {206, 214, 208, 0}}});
            const double width = 2 + random.next() * 2;
            fill(x, y, width, height);
        }
        for (unsigned i = 0; i < 260; ++i) {
            ink({206, 214, 208, random.next() * .5});
            const double x = 30 + random.next() * 330, y = 40 + random.next() * 190;
            fill(x, y, 1.2, 1.2);
        }
        distress(.25);
    } else if (name == "csc_plate") {
        linear(0,
            0,
            w,
            h,
            {{0, {150, 152, 150, 1}}, {.5, {176, 178, 176, 1}}, {1, {138, 140, 138, 1}}});
        c.draw(CanvasOp::Begin);
        c.draw(CanvasOp::RoundRect, {3, 3, w - 6, h - 6, 8});
        c.draw(CanvasOp::Fill);
        stroke({40, 42, 44, .8}, 2);
        c.draw(CanvasOp::StrokeRect, {11, 11, w - 22, h - 22});
        for (const Point p :
            {Point{20, 20}, Point{w - 20, 20}, Point{20, h - 20}, Point{w - 20, h - 20}}) {
            ink({96, 98, 98, 1});
            disk(p.x, p.y, 5);
            ink({230, 232, 232, .7});
            disk(p.x - 1.2, p.y - 1.2, 2);
        }
        RasterTextOptions title;
        title.font = RasterFont::Sans;
        title.weight = 600;
        title.align = RasterAlign::Center;
        title.spacing = 1.5;
        title.maximumWidth = w - 60;
        text("安全检验铭牌", w / 2, 46, 19, {28, 30, 32, .92}, title);
        constexpr std::string_view rows[] = {"检验编号 SL/PA-4207/19",
            "制造日期 2019年03月",
            "设备编号 SLTU 402719 6",
            "最大总重 30 480 千克",
            "堆码载荷 192 000 千克",
            "横向试验 150 千牛",
            "下次检验 2027年09月"};
        RasterTextOptions row;
        row.font = RasterFont::Mono;
        row.weight = 500;
        row.spacing = 0;
        row.maximumWidth = w - 60;
        for (unsigned i = 0; i < std::size(rows); ++i) {
            text(rows[i], 30, 70 + i * 16.5, 11, {28, 30, 32, .92}, row);
            ink({28, 30, 32, .35});
            fill(30, 73 + i * 16.5, w - 60, 1);
        }
        ink({60, 40, 24, .25});
        for (unsigned i = 0; i < 30; ++i) {
            const double x = random.next() * w, y = random.next() * h, r = 2 + random.next() * 9;
            polygon(x, y, r, .5, 7);
            c.draw(CanvasOp::Fill);
        }
    } else if (name == "numbers_0_9") {
        RasterTextOptions o;
        o.align = RasterAlign::Center;
        o.weight = 900;
        o.maximumWidth = 54;
        for (unsigned i = 0; i < 10; ++i) {
            const char value = char('0' + i);
            text(std::string_view(&value, 1), i * 64 + 32, h * .86, h * .92, white, o);
        }
        distress(.3);
    } else
        throw core::DiagnosticError("JIMAO-DECAL-RECIPE");
}
} // namespace

SourceDecalImage SourceDecalFactory::build(std::string_view name) const
{
    const auto it =
        std::find_if(std::begin(definitions), std::end(definitions), [&](const auto& d) {
            return d.name == name;
        });
    if (it == std::end(definitions))
        throw core::DiagnosticError("JIMAO-DECAL-RECIPE");
    BrowserSourceCanvas canvas(it->extent, budget_);
    canvas.draw(CanvasOp::Transform, {1, 0, 0, 1, 0, 0});
    canvas.draw(CanvasOp::Alpha, {1});
    canvas.draw(CanvasOp::Composite, {}, "source-over");
    if (it->hasBleed) {
        auto color = it->bleed;
        color[3] = .012;
        SourceRasterPainter::color(canvas, color);
        canvas.draw(
            CanvasOp::FillRect, {0, 0, double(it->extent.width), double(it->extent.height)});
    }
    DecalPainter painter(canvas, budget_, name);
    painter.paint(name);
    return {it->extent, it->roughness, it->metalness, canvas.pixels()};
}
} // namespace arp::jimao::native
