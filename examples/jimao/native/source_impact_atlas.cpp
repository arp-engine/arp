#include "source_impact_atlas.h"

#include "core/diagnostics/diagnostic_error.h"

#include <algorithm>
#include <cmath>

namespace arp::jimao::native {
namespace {
using C = SourceCanvas;
using O = CanvasOp;
constexpr double tau = 6.2831853071795864769;

struct Stop {
    double t;
    RasterColor color;
};

void color(C& c, RasterColor v)
{
    SourceRasterPainter::color(c, v);
}

void stroke(C& c, RasterColor v, double width)
{
    SourceRasterPainter::color(c, v, true);
    c.draw(O::LineWidth, {width});
}

void rect(C& c, double x, double y, double w, double h)
{
    c.draw(O::FillRect, {x, y, w, h});
}

void disk(C& c, double x, double y, double r)
{
    c.draw(O::Begin);
    c.draw(O::Arc, {x, y, r, 0, tau, 0});
    c.draw(O::Fill);
}

void gradient(
    C& c, double x, double y, double inner, double outer, std::initializer_list<Stop> stops)
{
    c.draw(O::RadialGradient, {x, y, inner, x, y, outer});
    for (const auto& stop : stops)
        c.draw(
            O::GradientStop, {stop.t, stop.color[0], stop.color[1], stop.color[2], stop.color[3]});
}

class ImpactPainter final {
public:
    ImpactPainter(C& a, C& b, C& h, unsigned size)
        : r(a), orm(b), height(h), size(size), random(77123)
    {
        for (unsigned i = 0; i < 4096; ++i)
            random.next();
    }

    void paint()
    {
        color(height, {128, 128, 128, 1});
        rect(height, 0, 0, size * 4, size * 2);
        color(orm, {0, 235, 0, 1});
        rect(orm, 0, 0, size * 4, size * 2);
        for (unsigned tile = 0; tile < 8; ++tile) {
            for (auto* c : {&r, &orm, &height}) {
                c->draw(O::Save);
                c->draw(O::Begin);
                c->draw(O::Rect,
                    {double((tile % 4) * size),
                        double((tile / 4) * size),
                        double(size),
                        double(size)});
                c->draw(O::Clip);
                c->draw(O::Translate, {(tile % 4 + .5) * size, (tile / 4 + .5) * size});
            }
            const double radius = size / 2.;
            if (tile < 2)
                metal(radius);
            else if (tile < 4)
                concrete(radius);
            else if (tile == 4)
                wood(radius);
            else if (tile == 5)
                scorch(radius);
            else if (tile == 6)
                soot(radius);
            else
                glass(radius);
            for (auto* c : {&r, &orm, &height})
                c->draw(O::Restore);
        }
    }

private:
    double rnd() { return random.next(); }

    void polygon(C& c, double radius, double irregularity, unsigned count = 22, double aspect = 1)
    {
        c.draw(O::Begin);
        for (unsigned i = 0; i < count; ++i) {
            const double angle = double(i) / count * tau,
                         rad = radius * (1 + (rnd() - .5) * irregularity);
            c.draw(i ? O::Line : O::Move, {std::cos(angle) * rad, std::sin(angle) * rad * aspect});
        }
        c.draw(O::Close);
    }

    void crack(C& c,
        double angle,
        double start,
        double end,
        double irregularity,
        double width,
        RasterColor ink)
    {
        c.draw(O::Begin);
        double a = angle;
        c.draw(O::Move, {std::cos(a) * start, std::sin(a) * start});
        const unsigned steps = 5 + unsigned(std::floor(rnd() * 4));
        for (unsigned i = 1; i <= steps; ++i) {
            const double radius = start + (end - start) * i / steps;
            a += (rnd() - .5) * irregularity;
            c.draw(O::Line, {std::cos(a) * radius, std::sin(a) * radius});
        }
        stroke(c, ink, width);
        c.draw(O::LineCap, {}, "round");
        c.draw(O::LineJoin, {}, "round");
        c.draw(O::Stroke);
    }

    void heightGradient(double radius, std::initializer_list<std::array<double, 2>> stops)
    {
        height.draw(O::RadialGradient, {0, 0, 0, 0, 0, radius});
        for (const auto& stop : stops)
            height.draw(O::GradientStop, {stop[0], stop[1], stop[1], stop[1], 1});
        disk(height, 0, 0, radius);
    }

    void metal(double radius)
    {
        gradient(r,
            0,
            0,
            radius * .1,
            radius * .6,
            {{0, {14, 13, 12, .4}}, {.5, {18, 17, 16, .14}}, {1, {20, 20, 20, 0}}});
        rect(r, -radius, -radius, 2 * radius, 2 * radius);
        const unsigned cracks = 6 + unsigned(std::floor(rnd() * 5));
        for (unsigned i = 0; i < cracks; ++i) {
            const double a = rnd() * tau, end = radius * (.38 + rnd() * .45), width = .8 + rnd();
            crack(r, a, radius * .2, end, .3, width, {8, 8, 8, .55});
        }
        const double crater = radius * (.24 + rnd() * .08), aspect = .7 + rnd() * .5,
                     angle = rnd() * tau;
        const auto chip = [&](double x,
                              double y,
                              double radius,
                              double rotation,
                              double irregularity,
                              unsigned count) {
            for (auto* c : {&r, &orm}) {
                c->draw(O::Save);
                c->draw(O::Translate, {x, y});
                c->draw(O::Rotate, {rotation});
            }
            std::array<double, 11> radii{};
            for (unsigned i = 0; i < count; ++i)
                radii[i] = 1 + (rnd() - .5) * irregularity;
            const auto path = [&](C& c) {
                c.draw(O::Begin);
                for (unsigned i = 0; i < count; ++i) {
                    const double a = double(i) / count * tau, rad = radius * radii[i];
                    c.draw(i ? O::Line : O::Move, {std::cos(a) * rad, std::sin(a) * rad * aspect});
                }
                c.draw(O::Close);
            };
            path(r);
            r.draw(O::LineJoin, {}, "miter");
            stroke(r, {92, 54, 36, .95}, std::max(1.5, radius * .14));
            r.draw(O::Stroke);
            const double gray = 150 + std::floor(rnd() * 50);
            path(r);
            gradient(r,
                0,
                0,
                0,
                radius * 1.2,
                {{0, {gray - 30, gray - 26, gray - 20, 1}},
                    {.7, {gray + 30, gray + 33, gray + 36, 1}},
                    {1, {gray, gray + 3, gray + 6, 1}}});
            r.draw(O::Fill);
            path(orm);
            color(orm, {0, 85, 255, 1});
            orm.draw(O::Fill);
            r.draw(O::Restore);
            orm.draw(O::Restore);
        };
        chip(0, 0, crater, angle, .75, 11);
        const unsigned chips = 2 + unsigned(std::floor(rnd() * 4));
        for (unsigned i = 0; i < chips; ++i) {
            const double a = rnd() * tau, d = crater * (1 + rnd() * .7),
                         rad = crater * (.15 + rnd() * .3), rotation = rnd() * tau;
            chip(std::cos(a) * d, std::sin(a) * d, rad, rotation, .8, 7);
        }
        for (unsigned i = 0; i < 9; ++i) {
            const double a = rnd() * tau, inner = crater * .3, outer = crater * (.6 + rnd() * .3);
            r.draw(O::Begin);
            r.draw(O::Move, {std::cos(a) * inner, std::sin(a) * inner});
            r.draw(O::Line, {std::cos(a + .1) * outer, std::sin(a + .1) * outer});
            const bool light = rnd() < .5;
            stroke(r, light ? RasterColor{245, 246, 248, .7} : RasterColor{70, 72, 76, .5}, .8);
            r.draw(O::Stroke);
        }
        const double hole = radius * (.1 + rnd() * .025);
        const unsigned teeth = 8 + unsigned(std::floor(rnd() * 5));
        for (unsigned i = 0; i < teeth; ++i) {
            if (rnd() < .15)
                continue;
            const double a = (i + (rnd() - .5) * .6) / teeth * tau,
                         outer = hole * (1.25 + rnd() * .9), w = .16 + rnd() * .16,
                         gray = 205 + std::floor(rnd() * 50);
            r.draw(O::Begin);
            r.draw(O::Move, {std::cos(a - w) * hole * .9, std::sin(a - w) * hole * .9});
            r.draw(O::Line, {std::cos(a) * outer, std::sin(a) * outer});
            r.draw(O::Line, {std::cos(a + w) * hole * .9, std::sin(a + w) * hole * .9});
            r.draw(O::Close);
            color(r, {gray, gray, std::min(255., gray + 4), 1});
            r.draw(O::Fill);
            stroke(r, {40, 40, 42, .6}, .7);
            r.draw(O::Stroke);
        }
        color(orm, {0, 60, 255, 1});
        disk(orm, 0, 0, hole * 1.8);
        polygon(r, hole, .3, 11);
        gradient(r, 0, 0, 0, hole, {{0, {0, 0, 0, 1}}, {.8, {4, 4, 4, 1}}, {1, {20, 20, 20, 1}}});
        r.draw(O::Fill);
        heightGradient(
            hole * 3.4, {{0, 0}, {.26, 10}, {.36, 240}, {.5, 200}, {.62, 100}, {1, 128}});
        polygon(orm, hole, .1, 11);
        color(orm, {0, 250, 0, 1});
        orm.draw(O::Fill);
    }

    void concrete(double radius)
    {
        gradient(r,
            0,
            0,
            radius * .2,
            radius * .9,
            {{0, {186, 180, 168, .22}}, {.6, {180, 175, 165, .07}}, {1, {170, 165, 155, 0}}});
        rect(r, -radius, -radius, 2 * radius, 2 * radius);
        const unsigned count = 4 + unsigned(std::floor(rnd() * 4));
        for (unsigned i = 0; i < count; ++i) {
            const double angle = rnd() * tau, end = radius * (.5 + rnd() * .42),
                         width = 1.3 + rnd() * 1.3;
            crack(r, angle, radius * .25, end, .35, width, {20, 19, 18, .75});
            if (rnd() < .5) {
                const double a = angle + (rnd() - .5) * .6;
                crack(r, a, end * .7, end * 1.05, .6, .9, {20, 19, 18, .5});
            }
        }
        const double crater = radius * (.33 + rnd() * .09);
        std::array<double, 12> radii{};
        for (auto& x : radii)
            x = 1 + (rnd() - .5) * .6;
        const auto path = [&](C& c, double scale, double x, double y) {
            c.draw(O::Begin);
            for (unsigned i = 0; i < 12; ++i) {
                const double a = double(i) / 12 * tau, rad = crater * radii[i] * scale;
                c.draw(i ? O::Line : O::Move, {std::cos(a) * rad + x, std::sin(a) * rad + y});
            }
            c.draw(O::Close);
        };
        path(r, 1.05, 1.5, 1.5);
        color(r, {22, 21, 20, .8});
        r.draw(O::Fill);
        path(r, 1, 0, 0);
        gradient(r,
            0,
            0,
            crater * .1,
            crater * 1.1,
            {{0, {53, 51, 47, 1}},
                {.4, {111, 107, 99, 1}},
                {.8, {143, 139, 130, 1}},
                {1, {154, 150, 140, 1}}});
        r.draw(O::Fill);
        path(r, .97, -1, -1);
        stroke(r, {206, 201, 190, .55}, 1.2);
        r.draw(O::Stroke);
        for (unsigned i = 0; i < 6; ++i) {
            const double angle = rnd() * tau;
            crack(r, angle, crater * .2, crater * .9, .5, 1, {28, 27, 25, .5});
        }
        for (unsigned i = 0; i < 60; ++i) {
            const double a = rnd() * tau, d = std::sqrt(rnd()) * crater * .85;
            const bool dark = rnd() < .55;
            color(r, dark ? RasterColor{36, 34, 32, .6} : RasterColor{196, 191, 180, .6});
            const double rad = .7 + rnd() * 2;
            disk(r, std::cos(a) * d, std::sin(a) * d, rad);
        }
        polygon(r, crater * .3, .45, 9);
        gradient(r,
            0,
            0,
            0,
            crater * .33,
            {{0, {6, 6, 6, 1}}, {.7, {22, 21, 20, 1}}, {1, {44, 42, 39, 1}}});
        r.draw(O::Fill);
        heightGradient(
            crater * 1.15, {{0, 0}, {.24, 20}, {.3, 70}, {.8, 112}, {.88, 150}, {1, 128}});
        for (unsigned i = 0; i < 22; ++i) {
            const double a = rnd() * tau, d = crater * (1.15 + rnd() * 1.3);
            const bool light = rnd() < .5;
            color(r, light ? RasterColor{190, 185, 175, .45} : RasterColor{30, 29, 27, .45});
            const double rad = .6 + rnd() * 1.6;
            disk(r, std::cos(a) * d, std::sin(a) * d, rad);
        }
    }

    void wood(double radius)
    {
        polygon(r, radius * .27, .7, 11, 1.45);
        color(r, {206, 182, 140, .85});
        r.draw(O::Fill);
        for (unsigned i = 0; i < 46; ++i) {
            const double x = (rnd() - .5) * radius * .62,
                         length = radius * (.25 + rnd() * .6) * (1 - std::abs(x) / (radius * .4)),
                         y = (rnd() - .5) * radius * .2;
            r.draw(O::Begin);
            r.draw(O::Move, {x, y - length});
            const double end = x + (rnd() - .5) * 5;
            r.draw(O::Line, {end, y + length});
            const bool light = rnd() < .5;
            const double width = .8 + rnd() * 2.2;
            stroke(r, light ? RasterColor{236, 216, 172, .85} : RasterColor{88, 62, 38, .7}, width);
            r.draw(O::Stroke);
        }
        polygon(r, radius * .1, .5, 9, 1.1);
        gradient(r,
            0,
            0,
            0,
            radius * .12,
            {{0, {5, 4, 3, 1}}, {.8, {20, 15, 10, 1}}, {1, {58, 42, 26, 1}}});
        r.draw(O::Fill);
        heightGradient(radius * .17, {{0, 0}, {.5, 30}, {.8, 140}, {1, 128}});
    }

    void scorch(double radius)
    {
        gradient(r,
            0,
            0,
            0,
            radius * .98,
            {{0, {6, 5, 5, .92}},
                {.3, {10, 9, 8, .85}},
                {.55, {22, 18, 15, .5}},
                {.8, {30, 24, 20, .16}},
                {1, {30, 24, 20, 0}}});
        rect(r, -radius, -radius, radius * 2, radius * 2);
        for (unsigned i = 0; i < 90; ++i) {
            const double a = rnd() * tau, inner = radius * (.1 + rnd() * .3),
                         outer = radius * (.5 + rnd() * .46);
            r.draw(O::Begin);
            r.draw(O::Move, {std::cos(a - .03) * inner, std::sin(a - .03) * inner});
            r.draw(O::Line, {std::cos(a) * outer, std::sin(a) * outer});
            r.draw(O::Line, {std::cos(a + .03) * inner, std::sin(a + .03) * inner});
            r.draw(O::Close);
            color(r, {8, 7, 6, .12 + rnd() * .3});
            r.draw(O::Fill);
        }
        for (unsigned i = 0; i < 60; ++i) {
            const double a = rnd() * tau, d = radius * (.15 + rnd() * .6);
            const bool light = rnd() < .3;
            color(r, light ? RasterColor{150, 140, 128, .25} : RasterColor{0, 0, 0, .4});
            const double rad = 1 + rnd() * 4;
            disk(r, std::cos(a) * d, std::sin(a) * d, rad);
        }
    }

    void soot(double radius)
    {
        for (unsigned i = 0; i < 14; ++i) {
            const double a = rnd() * tau, d = rnd() * radius * .3,
                         rad = radius * (.15 + rnd() * .3), x = std::cos(a) * d,
                         y = std::sin(a) * d;
            gradient(r, x, y, 0, rad, {{0, {8, 8, 8, .4}}, {1, {8, 8, 8, 0}}});
            rect(r, -radius, -radius, radius * 2, radius * 2);
        }
        polygon(r, radius * .1, .4, 12);
        color(r, {0, 0, 0, .9});
        r.draw(O::Fill);
    }

    void glass(double radius)
    {
        gradient(r, 0, 0, 0, radius * .5, {{0, {235, 240, 242, .55}}, {1, {235, 240, 242, 0}}});
        rect(r, -radius, -radius, radius * 2, radius * 2);
        for (unsigned i = 0; i < 13; ++i) {
            const double a = (i + rnd() * .6) / 13 * tau, end = radius * (.5 + rnd() * .45),
                         width = .9 + rnd();
            crack(r, a, radius * .07, end, .12, width, {240, 246, 248, .85});
        }
        for (unsigned i = 0; i < 3; ++i) {
            const double rad = radius * (.2 + i * .17 + rnd() * .05);
            for (unsigned j = 0; j < 9; ++j) {
                if (rnd() < .45)
                    continue;
                const double a = double(j) / 9 * tau;
                r.draw(O::Begin);
                r.draw(O::Arc, {0, 0, rad, a, a + .5, 0});
                stroke(r, {240, 246, 248, .6}, 1);
                r.draw(O::Stroke);
            }
        }
        polygon(r, radius * .07, .3, 10);
        color(r, {6, 6, 6, 1});
        r.draw(O::Fill);
    }

    C& r;
    C& orm;
    C& height;
    unsigned size;
    SourceRandom random;
};

std::uint8_t clampedByte(double x)
{
    x = std::clamp(x, 0., 255.);
    const double f = std::floor(x), d = x - f;
    return std::uint8_t(f + (d > .5 || (d == .5 && std::fmod(f, 2.) != 0) ? 1 : 0));
}
} // namespace

void SourceImpactAtlasFactory::paint(
    SourceCanvas& a, SourceCanvas& o, SourceCanvas& h, unsigned n) const
{
    if (n < 4 || n > UINT32_MAX / 4 || a.extent().width != n * 4 || a.extent().height != n * 2
        || o.extent().width != n * 4 || o.extent().height != n * 2 || h.extent().width != n * 4
        || h.extent().height != n * 2)
        throw core::DiagnosticError("JIMAO-IMPACT-ATLAS-EXTENT");
    ImpactPainter(a, o, h, n).paint();
}

SourceImpactAtlas SourceImpactAtlasFactory::build(unsigned n) const
{
    if (n < 4 || n > UINT32_MAX / 4 || std::uint64_t(n) * n * 8 > budget_.maximumPixels)
        throw core::DiagnosticError("JIMAO-IMPACT-ATLAS-BUDGET");
    SourceImpactAtlas out;
    out.extent = {n * 4, n * 2};
    BrowserSourceCanvas a(out.extent, budget_), o(out.extent, budget_), h(out.extent, budget_);
    paint(a, o, h, n);
    out.map = a.pixels();
    out.orm = o.pixels();
    const auto height = h.pixels();
    out.normal.resize(height.size());
    const auto width = out.extent.width, rows = out.extent.height;
    for (unsigned y = 0; y < rows; ++y)
        for (unsigned x = 0; x < width; ++x) {
            const unsigned xl = x ? x - 1 : 0, xr = std::min(width - 1, x + 1), yl = y ? y - 1 : 0,
                           yr = std::min(rows - 1, y + 1);
            const double dx = (double(height[(std::size_t(y) * width + xr) * 4])
                                  - height[(std::size_t(y) * width + xl) * 4])
                * (5. / 255),
                         dy = (double(height[(std::size_t(yr) * width + x) * 4])
                                  - height[(std::size_t(yl) * width + x) * 4])
                * (5. / 255),
                         inv = 1 / std::sqrt(dx * dx + dy * dy + 1);
            const auto i = (std::size_t(y) * width + x) * 4;
            out.normal[i] = clampedByte((-dx * inv * .5 + .5) * 255);
            out.normal[i + 1] = clampedByte((dy * inv * .5 + .5) * 255);
            out.normal[i + 2] = clampedByte((inv * .5 + .5) * 255);
            out.normal[i + 3] = 255;
        }
    return out;
}
} // namespace arp::jimao::native
