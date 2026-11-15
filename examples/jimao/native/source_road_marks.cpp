#include "source_road_marks.h"

#include "core/text/utf8_cursor.h"
#include "source_random.h"

#include <algorithm>
#include <charconv>
#include <cmath>

namespace arp::jimao::native {
namespace {
constexpr double pi = 3.14159265358979323846;
constexpr std::string_view red = "#ff0000", green = "#00ff00";

class RoadPainter final {
public:
    explicit RoadPainter(SourceCanvas& canvas) : c(canvas) {}

    void paint();

private:
    void line(double x,
        double y,
        double ex,
        double ey,
        double width,
        std::string_view color,
        std::initializer_list<double> dash = {})
    {
        c.draw(CanvasOp::StrokeStyle, {}, color);
        c.draw(CanvasOp::LineWidth, {width});
        c.draw(CanvasOp::LineCap, {}, "butt");
        c.draw(CanvasOp::Dash, dash);
        c.draw(CanvasOp::Begin);
        c.draw(CanvasOp::Move, {x, y});
        c.draw(CanvasOp::Line, {ex, ey});
        c.draw(CanvasOp::Stroke);
        c.draw(CanvasOp::Dash);
    }

    void frame(double x, double y, double ex, double ey, double width, std::string_view color)
    {
        c.draw(CanvasOp::StrokeStyle, {}, color);
        c.draw(CanvasOp::LineWidth, {width});
        c.draw(CanvasOp::Dash);
        c.draw(CanvasOp::StrokeRect, {x, y, ex - x, ey - y});
    }

    void fill(double x, double y, double ex, double ey, std::string_view color)
    {
        c.draw(CanvasOp::FillStyle, {}, color);
        c.draw(CanvasOp::FillRect, {x, y, ex - x, ey - y});
    }

    void text(std::string_view value,
        double x,
        double y,
        double scale,
        double angle,
        std::string_view color)
    {
        c.draw(CanvasOp::Save);
        c.draw(CanvasOp::Translate, {x, y});
        c.draw(CanvasOp::Rotate, {angle});
        c.draw(CanvasOp::Scale, {scale / 100, scale / 100});
        c.draw(CanvasOp::Font,
            {},
            R"(900 100px "PingFang SC", "PingFang SC", Impact, "PingFang SC", sans-serif)");
        c.draw(CanvasOp::TextAlign, {}, "left");
        c.draw(CanvasOp::TextBaseline, {}, "middle");
        c.draw(CanvasOp::FillStyle, {}, color);
        double left = -c.measure(value) / 2;
        c.draw(CanvasOp::FillText, {left, 0}, value);
        c.draw(CanvasOp::Composite, {}, "source-over");
        c.draw(CanvasOp::FillStyle, {}, "#000");
        for (std::size_t offset = 0; offset < value.size();) {
            const auto scalar = core::Utf8Cursor::at(value, offset);
            const auto glyph = value.substr(offset, scalar.byteLength);
            const double width = c.measure(glyph);
            if (glyph != " " && glyph != "I" && glyph != "1")
                c.draw(CanvasOp::FillRect, {left + width * .36, -60, 4.5, 120});
            left += width;
            offset += scalar.byteLength;
        }
        c.draw(CanvasOp::Composite, {}, "lighter");
        c.draw(CanvasOp::Restore);
    }

    void hatch(double x,
        double y,
        double ex,
        double ey,
        std::string_view color,
        double spacing = 1.1,
        double width = .14)
    {
        c.draw(CanvasOp::Save);
        c.draw(CanvasOp::Begin);
        c.draw(CanvasOp::Rect, {x, y, ex - x, ey - y});
        c.draw(CanvasOp::Clip);
        const double length = ex - x + (ey - y);
        for (double p = 0; p < length; p += spacing)
            line(x + p, y, x + p - (ey - y), ey, width, color);
        c.draw(CanvasOp::Restore);
        frame(x, y, ex, ey, .15, color);
    }

    void arrow(double x, double y, double scale, std::string_view color)
    {
        c.draw(CanvasOp::Save);
        c.draw(CanvasOp::Translate, {x, y});
        c.draw(CanvasOp::Scale, {scale, 1});
        c.draw(CanvasOp::FillStyle, {}, color);
        c.draw(CanvasOp::Begin);
        c.draw(CanvasOp::Move, {-1.6, -.14});
        c.draw(CanvasOp::Line, {.5, -.14});
        c.draw(CanvasOp::Line, {.5, -.5});
        c.draw(CanvasOp::Line, {1.7, 0});
        c.draw(CanvasOp::Line, {.5, .5});
        c.draw(CanvasOp::Line, {.5, .14});
        c.draw(CanvasOp::Line, {-1.6, .14});
        c.draw(CanvasOp::Close);
        c.draw(CanvasOp::Fill);
        c.draw(CanvasOp::Restore);
    }

    void parking(
        double from, double to, std::string_view prefix, double labelY, double angle, bool skip)
    {
        constexpr double slots[][2] = {{-22.5, -10.3}, {-5.3, 6.9}, {10.5, 16.6}};
        for (unsigned h = 0; h < 3; ++h) {
            if (skip && h == 1)
                continue;
            const auto& slot = slots[h];
            const unsigned columns = h == 2 ? 1 : 2, rows = to - from > 4 ? 2 : 1;
            for (unsigned u = 0; u < columns; ++u)
                for (unsigned t = 0; t < rows; ++t) {
                    const double x = slot[0] + ((slot[1] - slot[0]) * u) / columns,
                                 ex = slot[0] + ((slot[1] - slot[0]) * (u + 1)) / columns,
                                 y = from + ((to - from) * t) / rows,
                                 ey = from + ((to - from) * (t + 1)) / rows;
                    frame(x - .12, y - .12, ex + .12, ey + .12, .1, green);
                }
            core::pmr::String label(prefix, &core::defaultCpuMemoryResource());
            label += char('1' + h);
            text(label, (slot[0] + slot[1]) / 2, labelY, .85, angle, red);
        }
    }

    void tire(double x, double y, double ex, double ey, double bend, double alpha)
    {
        for (double z : {-.95, .95})
            for (double h : {-.16, .16}) {
                c.draw(CanvasOp::StrokeStyle, {0, 0, 255, alpha});
                c.draw(CanvasOp::LineWidth, {.26});
                c.draw(CanvasOp::Begin);
                c.draw(CanvasOp::Move, {x, y + z + h});
                c.draw(CanvasOp::Quadratic,
                    {(x + ex) / 2, (y + ey) / 2 + bend + z + h, ex, ey + z + h});
                c.draw(CanvasOp::Stroke);
            }
    }

    SourceCanvas& c;
};

void RoadPainter::paint()
{
    const double n = c.resolution(), sx = n / 70, sy = n / 60;
    c.draw(CanvasOp::FillStyle, {}, "#000");
    c.draw(CanvasOp::FillRect, {0, 0, n, n});
    c.draw(CanvasOp::Transform, {sx, 0, 0, sy, 40 * sx, 30 * sy});
    c.draw(CanvasOp::Composite, {}, "lighter");
    line(-25.6, 3.6, 16.2, 3.6, .15, red);
    line(-25.6, 8.4, -5.6, 8.4, .15, red);
    line(10.4, 8.4, 16.2, 8.4, .15, red);
    line(-24, 6, -3, 6, .12, green, {3, 4.5});
    line(6, 6, 15.5, 6, .12, green, {3, 4.5});
    line(-23, 14, 16.2, 14, .15, red);
    line(-23, 18.6, 16.2, 18.6, .15, red);
    line(-23, 16.3, 15.5, 16.3, .1, green, {2, 6});
    line(-23, -3.6, 16.2, -3.6, .12, red);
    line(-23, .56, 16.2, .56, .12, red);
    line(-23, 24.2, 16.2, 24.2, .12, red);
    line(-37.5, 2.6, -26.4, 2.6, .15, green);
    line(-37.5, 9.2, -26.4, 9.2, .15, green);
    arrow(-14, 4.7, 1, green);
    arrow(13, 7.3, -1, green);
    arrow(-16, 15.2, 1, green);
    arrow(2, 17.5, -1, green);
    fill(-26.2, 3.6, -25.75, 8.4, green);
    for (double a = 2.75; a < 9; a += 1)
        fill(-31.2, a, -28.2, a + .5, green);
    text(u8"减速慢行", -21.4, 6, 1.7, pi / 2, green);
    text("10", -19, 6, 1.8, pi / 2, green);
    c.draw(CanvasOp::StrokeStyle, {}, green);
    c.draw(CanvasOp::LineWidth, {.14});
    c.draw(CanvasOp::Begin);
    c.draw(CanvasOp::Ellipse, {-19, 6, 1.35, 1.8, 0, 0, pi * 2});
    c.draw(CanvasOp::Stroke);
    line(-30.4, 2.6, -30.4, -10.2, .12, green);
    line(-29, 2.6, -29, -8.8, .12, green);
    line(-30.4, -10.2, -7, -10.2, .12, green);
    line(-29, -8.8, -7, -8.8, .12, green);
    for (double a = -28; a < -7.5; a += 2.2)
        line(a, -10.2, a + .9, -8.8, .1, green);
    for (double a = -7.5; a < 2; a += 2.2)
        line(-30.4, a, -29, a + .9, .1, green);
    parking(-6.34, -3.9, "D0", -2.9, pi, false);
    parking(.86, 3.3, "C0", -.15, 0, false);
    parking(8.7, 13.64, "B0", 14.75, pi, true);
    parking(18.9, 23.84, "A0", 17.85, 0, false);
    for (double a : {-10.3, -5.3, 6.9, 10.5})
        line(a + (a == -10.3 || a == 6.9 ? .35 : -.35),
            -6.3,
            a + (a == -10.3 || a == 6.9 ? .35 : -.35),
            23.8,
            .1,
            red,
            {1.5, 1.5});
    hatch(-6.6, -10.9, -.4, -8.9, red, .9, .12);
    hatch(12.2, -22.6, 16.2, -16.4, red);
    hatch(-.9, 5.4, 3.9, 9.9, red, .95, .13);
    text(u8"请勿靠近", 1.5, 10.6, .62, 0, red);
    hatch(19.8, -4.2, 27.2, 4.2, red, 1.2, .16);
    text(u8"请勿靠近", 17.4, -19.5, .8, pi / 2, red);
    line(16.9, -29.5, 16.9, 27.5, .15, red);
    line(17.7, -29.5, 17.7, 27.5, .1, red, {1, 1});
    line(19.3, -29.5, 19.3, 27.5, .1, red, {1, 1});
    line(27.7, -29.5, 27.7, 27.5, .1, red, {1, 1});
    text(u8"四号泊位", 23.5, 21.6, 1.9, 0, green);
    text(u8"四号泊位", 23.5, -7.7, 1.7, pi, green);
    for (double a = -27; a < 27; a += 9) {
        char label[16];
        const auto end = std::to_chars(
            label, label + sizeof(label), 400 + int(std::floor((a + 27) / 9 + .5)) * 5)
                             .ptr;
        text({label, std::size_t(end - label)}, 26.9, a + 2, .5, pi / 2, green);
    }
    c.draw(CanvasOp::LineCap, {}, "round");
    SourceRandom random(90210);
    for (unsigned a = 0; a < 46; ++a) {
        const double lane = random.next() < .68 ? 6 : 16.3, y = lane + (random.next() - .5) * 2.6,
                     x = -36 + random.next() * 40, length = 8 + random.next() * 26;
        const double ey = y + (random.next() - .5) * 1.6, bend = (random.next() - .5) * 1.4,
                     alpha = .1 + random.next() * .22;
        tire(x, y, std::min(x + length, 28.0), ey, bend, alpha);
    }
    for (unsigned a = 0; a < 12; ++a) {
        const double lane = random.next() < .5 ? 6 : 16.3, direction = random.next() < .5 ? -1 : 1,
                     alpha = .12 + random.next() * .2;
        c.draw(CanvasOp::StrokeStyle, {0, 0, 255, alpha});
        c.draw(CanvasOp::LineWidth, {.3});
        c.draw(CanvasOp::Begin);
        const double x = 10 + random.next() * 4, y = lane + (random.next() - .5) * 2;
        c.draw(CanvasOp::Move, {x, y});
        const double cx = 21 + random.next() * 3, ex = 22 + random.next() * 4,
                     ey = lane + direction * (8 + random.next() * 10);
        c.draw(CanvasOp::Quadratic, {cx, lane, ex, ey});
        c.draw(CanvasOp::Stroke);
    }
    for (unsigned a = 0; a < 60; ++a) {
        const double x = -34 + random.next() * 62, y = -8 + random.next() * 34,
                     length = .6 + random.next() * 2.5, angle = (random.next() - .5) * .5,
                     alpha = .15 + random.next() * .3, width = .12 + random.next() * .2;
        c.draw(CanvasOp::StrokeStyle, {0, 0, 255, alpha});
        c.draw(CanvasOp::LineWidth, {width});
        c.draw(CanvasOp::Begin);
        c.draw(CanvasOp::Move, {x, y});
        c.draw(CanvasOp::Line, {x + std::cos(angle) * length, y + std::sin(angle) * length});
        c.draw(CanvasOp::Stroke);
    }
}
} // namespace

void SourceRoadMarks::paint(SourceCanvas& canvas)
{
    RoadPainter(canvas).paint();
}
} // namespace arp::jimao::native
