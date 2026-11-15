#pragma once

#include "core/container/array_view.h"
#include "core/cpu_allocator.h"

#include <initializer_list>
#include <string_view>

namespace arp::jimao::native {
// SourceCanvas/1 command ABI. Standard CPU raster operations, never GPU handles.
enum class CanvasOp : unsigned {
    FillStyle,
    StrokeStyle,
    LineWidth,
    LineCap,
    Dash,
    Begin,
    Move,
    Line,
    Stroke,
    StrokeRect,
    FillRect,
    Save,
    Restore,
    Translate,
    Rotate,
    Scale,
    Font,
    TextAlign,
    TextBaseline,
    FillText,
    Composite,
    Rect,
    Clip,
    Close,
    Fill,
    Ellipse,
    Quadratic,
    Transform,
    Alpha,
    RadialFade,
    LinearGradient,
    RadialGradient,
    GradientStop,
    Arc,
    Bezier,
    RoundRect,
    LineJoin
};

struct CanvasExtent {
    unsigned width, height;
};

struct CanvasBudget {
    std::size_t maximumPixels, maximumCommands, maximumTextBytes;
};

class SourceCanvas {
public:
    SourceCanvas(unsigned resolution, CanvasBudget);
    SourceCanvas(CanvasExtent, CanvasBudget);
    virtual ~SourceCanvas() = default;

    unsigned resolution() const;

    CanvasExtent extent() const { return extent_; }

    std::size_t commandCount() const { return commands_; }

    void draw(CanvasOp, std::initializer_list<double> values = {}, std::string_view text = {});
    double measure(std::string_view);
    void blit(const SourceCanvas&, double x, double y);

protected:
    virtual void onDraw(CanvasOp, core::ArrayView<const double>, std::string_view) = 0;
    virtual double onMeasure(std::string_view) = 0;
    virtual void onBlit(const SourceCanvas&, double, double);

private:
    void admit(std::string_view);
    CanvasBudget budget_;
    CanvasExtent extent_;
    std::size_t commands_ = 0, textBytes_ = 0, saves_ = 0;
    bool gradient_ = false;
};

// Supported only on a real browser DOM. Other hosts fail explicitly.
class BrowserSourceCanvas final : public SourceCanvas {
public:
    BrowserSourceCanvas(unsigned resolution, CanvasBudget);
    BrowserSourceCanvas(CanvasExtent, CanvasBudget);
    ~BrowserSourceCanvas() override;
    BrowserSourceCanvas(const BrowserSourceCanvas&) = delete;
    BrowserSourceCanvas& operator=(const BrowserSourceCanvas&) = delete;
    core::pmr::Vector<std::uint8_t> pixels() const;

protected:
    void onDraw(CanvasOp, core::ArrayView<const double>, std::string_view) override;
    double onMeasure(std::string_view) override;
    void onBlit(const SourceCanvas&, double, double) override;

private:
    unsigned handle_ = 0;
};
} // namespace arp::jimao::native
