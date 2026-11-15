#include "source_canvas.h"

#include "core/diagnostics/diagnostic_error.h"
#include "core/text/utf8.h"

#include <cmath>
#include <limits>
#if defined(__EMSCRIPTEN__)
#include <emscripten.h>
#endif

namespace arp::jimao::native {
namespace {
void require(bool value, const char* diagnostic)
{
    if (!value)
        throw core::DiagnosticError(diagnostic);
}
#if defined(__EMSCRIPTEN__)
// clang-format off
EM_JS(unsigned, createRasterCanvas, (unsigned width,unsigned height), {
    if(typeof document==='undefined')return 0;
    const canvas=document.createElement('canvas');canvas.width=width;canvas.height=height;
    const context=canvas.getContext('2d',{willReadFrequently:true});
    if(!context)return 0;
    const registry=(Module.jimaoRasterCanvases||(Module.jimaoRasterCanvases=new Map()));
    const id=(Module.jimaoRasterSerial??0)+1;Module.jimaoRasterSerial=id;
    registry.set(id,{canvas,context});return id;
});
EM_JS(void, deleteRasterCanvas, (unsigned id), {Module.jimaoRasterCanvases.delete(id);});
EM_JS(int, rasterCommand, (unsigned id,unsigned op,const double* values,unsigned count,const char* text,unsigned length), {
    const entry=Module.jimaoRasterCanvases.get(id);if(!entry)return 0;
    const c=entry.context,a=HEAPF64.subarray(values/8,values/8+count),s=UTF8ToString(text,length);
    switch(op){
    case 0:c.fillStyle=count?`rgba(${a[0]},${a[1]},${a[2]},${a[3]})`:s;break;
    case 1:c.strokeStyle=count?`rgba(${a[0]},${a[1]},${a[2]},${a[3]})`:s;break;case 2:c.lineWidth=a[0];break;
    case 3:c.lineCap=s;break;case 4:c.setLineDash(Array.from(a));break;case 5:c.beginPath();break;
    case 6:c.moveTo(...a);break;case 7:c.lineTo(...a);break;case 8:c.stroke();break;
    case 9:c.strokeRect(...a);break;case 10:c.fillRect(...a);break;case 11:c.save();break;
    case 12:c.restore();break;case 13:c.translate(...a);break;case 14:c.rotate(a[0]);break;
    case 15:c.scale(...a);break;case 16:if(count){const fonts=['"PingFang SC", "PingFang SC", "PingFang SC", Impact, "PingFang SC", Arial, sans-serif','"PingFang SC", "PingFang SC", "PingFang SC", Arial, sans-serif','"PingFang SC", "PingFang SC", Menlo, Consolas, monospace','"PingFang SC", "PingFang SC", Impact, sans-serif','"PingFang SC", "PingFang SC", Arial, sans-serif','"PingFang SC", "PingFang SC", monospace'];c.font=`${a[0]} ${a[1]}px ${fonts[a[2]]}`;}else c.font=s;break;case 17:c.textAlign=s;break;
    case 18:c.textBaseline=s;break;case 19:c.fillText(s,...a);break;
    case 20:c.globalCompositeOperation=s;break;case 21:c.rect(...a);break;
    case 22:c.clip();break;case 23:c.closePath();break;case 24:c.fill();break;
    case 25:c.ellipse(...a);break;case 26:c.quadraticCurveTo(...a);break;
    case 27:c.setTransform(...a);break;case 28:c.globalAlpha=a[0];break;
    case 29:{const g=c.createRadialGradient(a[0],a[1],0,a[0],a[1],a[2]);
     g.addColorStop(0,`rgba(0,0,0,${a[3]})`);g.addColorStop(1,'rgba(0,0,0,0)');c.fillStyle=g;break;}
    case 30:entry.gradient=c.createLinearGradient(...a);c.fillStyle=entry.gradient;break;
    case 31:entry.gradient=c.createRadialGradient(...a);c.fillStyle=entry.gradient;break;
    case 32:if(!entry.gradient)return 0;entry.gradient.addColorStop(a[0],`rgba(${a[1]},${a[2]},${a[3]},${a[4]})`);break;
    case 33:c.arc(a[0],a[1],a[2],a[3],a[4],!!a[5]);break;
    case 34:c.bezierCurveTo(...a);break;case 35:if(!c.roundRect)return 0;c.roundRect(...a);break;
    case 36:c.lineJoin=s;break;
    default:return 0;
    }return 1;
});
EM_JS(double, rasterMeasure, (unsigned id,const char* text,unsigned length), {
    const entry=Module.jimaoRasterCanvases.get(id);if(!entry)return NaN;
    return entry.context.measureText(UTF8ToString(text,length)).width;
});
EM_JS(int, rasterBlit, (unsigned id,unsigned source,double x,double y), {
    const target=Module.jimaoRasterCanvases.get(id),from=Module.jimaoRasterCanvases.get(source);
    if(!target||!from)return 0;target.context.drawImage(from.canvas,x,y);return 1;
});
EM_JS(int, rasterPixels, (unsigned id,std::uint8_t* output,unsigned width,unsigned height), {
    const entry=Module.jimaoRasterCanvases.get(id);if(!entry)return 0;
    HEAPU8.set(entry.context.getImageData(0,0,width,height).data,output);return 1;
});
// clang-format on
#endif
} // namespace

SourceCanvas::SourceCanvas(unsigned n, CanvasBudget budget)
    : SourceCanvas(CanvasExtent{n, n}, budget)
{}

SourceCanvas::SourceCanvas(CanvasExtent e, CanvasBudget budget) : budget_(budget), extent_(e)
{
    require(e.width >= 2 && e.height >= 2 && std::size_t(e.width) <= budget.maximumPixels / e.height
            && std::size_t(e.width) * e.height <= std::numeric_limits<unsigned>::max() / 4,
        "JIMAO-CANVAS-PIXEL-BUDGET");
    require(budget.maximumCommands && budget.maximumTextBytes, "JIMAO-CANVAS-BUDGET");
}

unsigned SourceCanvas::resolution() const
{
    require(extent_.width == extent_.height, "JIMAO-CANVAS-SQUARE-REQUIRED");
    return extent_.width;
}

void SourceCanvas::admit(std::string_view text)
{
    require(commands_ < budget_.maximumCommands, "JIMAO-CANVAS-COMMAND-BUDGET");
    require(text.size() <= budget_.maximumTextBytes
            && textBytes_ <= budget_.maximumTextBytes - text.size(),
        "JIMAO-CANVAS-TEXT-BUDGET");
    require(!core::Utf8Decoder::validate(text), "JIMAO-CANVAS-UTF8");
    ++commands_;
    textBytes_ += text.size();
}

void SourceCanvas::draw(CanvasOp op, std::initializer_list<double> values, std::string_view text)
{
    constexpr unsigned counts[] = {0,
        0,
        1,
        0,
        ~0u,
        0,
        2,
        2,
        0,
        4,
        4,
        0,
        0,
        2,
        1,
        2,
        0,
        0,
        0,
        2,
        0,
        4,
        0,
        0,
        0,
        7,
        4,
        6,
        1,
        4,
        4,
        6,
        5,
        6,
        6,
        5,
        0};
    const auto index = unsigned(op);
    require(index < std::size(counts)
            && (counts[index] == ~0u || values.size() == counts[index]
                || (index < 2 && values.size() == 4) || (op == CanvasOp::Font && values.size() == 3)
                || (op == CanvasOp::FillText && values.size() == 3)),
        "JIMAO-CANVAS-COMMAND");
    for (double v : values)
        require(std::isfinite(v), "JIMAO-CANVAS-NONFINITE");
    if (index < 2) {
        if (values.size() == 4) {
            unsigned channel = 0;
            for (double value : values)
                require(value >= 0 && value <= (channel++ == 3 ? 1 : 255), "JIMAO-CANVAS-STYLE");
            require(text.empty(), "JIMAO-CANVAS-STYLE");
        } else
            require(text == "#000" || text == "#ff0000" || text == "#00ff00", "JIMAO-CANVAS-STYLE");
    }
    if (op == CanvasOp::LineCap)
        require(text == "butt" || text == "round", "JIMAO-CANVAS-STYLE");
    if (op == CanvasOp::Composite)
        require(text == "lighter" || text == "source-over" || text == "destination-out",
            "JIMAO-CANVAS-STYLE");
    if (op == CanvasOp::TextAlign)
        require(text == "left" || text == "center", "JIMAO-CANVAS-STYLE");
    if (op == CanvasOp::TextBaseline)
        require(text == "middle" || text == "alphabetic", "JIMAO-CANVAS-STYLE");
    if (op == CanvasOp::Font && (values.size() == 0))
        require(
            text == R"(900 100px "PingFang SC", "PingFang SC", Impact, "PingFang SC", sans-serif)"
                || text
                    == R"(600 100px "PingFang SC", "PingFang SC", "PingFang SC", Arial, sans-serif)"
                || text
                    == R"(700 100px "PingFang SC", "PingFang SC", "PingFang SC", Impact, "PingFang SC", Arial, sans-serif)",
            "JIMAO-CANVAS-STYLE");
    if (op == CanvasOp::Font && !(values.size() == 0)) {
        const auto* v = values.begin();
        require(text.empty() && v[0] >= 100 && v[0] <= 900 && std::floor(v[0] / 100) == v[0] / 100
                && v[1] > 0 && v[2] >= 0 && v[2] <= 5 && std::floor(v[2]) == v[2],
            "JIMAO-CANVAS-STYLE");
    }
    if (op == CanvasOp::FillText && values.size() == 3)
        require(values.begin()[2] > 0, "JIMAO-CANVAS-TEXT-WIDTH");
    if (op == CanvasOp::LineJoin)
        require(text == "round" || text == "miter" || text == "bevel", "JIMAO-CANVAS-STYLE");
    if (op == CanvasOp::GradientStop) {
        const auto* v = values.begin();
        require(gradient_ && v[0] >= 0 && v[0] <= 1 && v[1] >= 0 && v[1] <= 255 && v[2] >= 0
                && v[2] <= 255 && v[3] >= 0 && v[3] <= 255 && v[4] >= 0 && v[4] <= 1,
            "JIMAO-CANVAS-GRADIENT");
    }
    if (op == CanvasOp::RadialGradient)
        require(values.begin()[2] >= 0 && values.begin()[5] >= 0, "JIMAO-CANVAS-GRADIENT");
    if (op == CanvasOp::Arc)
        require(values.begin()[2] >= 0 && (values.begin()[5] == 0 || values.begin()[5] == 1),
            "JIMAO-CANVAS-ARC");
    if (op == CanvasOp::LineWidth)
        require(*values.begin() > 0, "JIMAO-CANVAS-STYLE");
    if (op == CanvasOp::Alpha)
        require(*values.begin() >= 0 && *values.begin() <= 1, "JIMAO-CANVAS-STYLE");
    if (op == CanvasOp::RadialFade) {
        const auto* v = values.begin();
        require(v[2] > 0 && v[3] >= 0 && v[3] <= 1, "JIMAO-CANVAS-STYLE");
    }
    if (op == CanvasOp::Dash)
        for (double value : values)
            require(value >= 0, "JIMAO-CANVAS-STYLE");
    if (op == CanvasOp::Restore)
        require(saves_ > 0, "JIMAO-CANVAS-RESTORE");
    admit(text);
    onDraw(op, {values.begin(), values.size()}, text);
    if (op == CanvasOp::LinearGradient || op == CanvasOp::RadialGradient)
        gradient_ = true;
    if (op == CanvasOp::Save)
        ++saves_;
    else if (op == CanvasOp::Restore)
        --saves_;
}

double SourceCanvas::measure(std::string_view text)
{
    admit(text);
    const auto width = onMeasure(text);
    require(std::isfinite(width) && width >= 0, "JIMAO-CANVAS-METRICS");
    return width;
}

void SourceCanvas::blit(const SourceCanvas& source, double x, double y)
{
    require(&source != this, "JIMAO-CANVAS-BLIT-SELF");
    require(std::isfinite(x) && std::isfinite(y), "JIMAO-CANVAS-NONFINITE");
    require(source.saves_ == 0, "JIMAO-CANVAS-BLIT-UNBALANCED");
    admit({});
    onBlit(source, x, y);
}

void SourceCanvas::onBlit(const SourceCanvas&, double, double)
{
    throw core::DiagnosticError("JIMAO-CANVAS-BLIT-UNSUPPORTED");
}

BrowserSourceCanvas::BrowserSourceCanvas(unsigned n, CanvasBudget budget)
    : BrowserSourceCanvas(CanvasExtent{n, n}, budget)
{}

BrowserSourceCanvas::BrowserSourceCanvas(CanvasExtent extent, CanvasBudget budget)
    : SourceCanvas(extent, budget)
{
#if defined(__EMSCRIPTEN__)
    handle_ = createRasterCanvas(extent.width, extent.height);
#endif
    require(handle_ != 0, "JIMAO-CANVAS-PLATFORM-UNAVAILABLE");
}

void BrowserSourceCanvas::onBlit(const SourceCanvas& source, double x, double y)
{
#if defined(__EMSCRIPTEN__)
    const auto* from = dynamic_cast<const BrowserSourceCanvas*>(&source);
    require(from && rasterBlit(handle_, from->handle_, x, y), "JIMAO-CANVAS-HOST-BLIT");
#else
    (void)source;
    (void)x;
    (void)y;
    throw core::DiagnosticError("JIMAO-CANVAS-PLATFORM-UNAVAILABLE");
#endif
}

BrowserSourceCanvas::~BrowserSourceCanvas()
{
#if defined(__EMSCRIPTEN__)
    deleteRasterCanvas(handle_);
#endif
}

void BrowserSourceCanvas::onDraw(
    CanvasOp op, core::ArrayView<const double> values, std::string_view text)
{
#if defined(__EMSCRIPTEN__)
    require(rasterCommand(
                handle_, unsigned(op), values.data(), values.size(), text.data(), text.size()),
        "JIMAO-CANVAS-HOST-COMMAND");
#else
    (void)op;
    (void)values;
    (void)text;
    throw core::DiagnosticError("JIMAO-CANVAS-PLATFORM-UNAVAILABLE");
#endif
}

double BrowserSourceCanvas::onMeasure(std::string_view text)
{
#if defined(__EMSCRIPTEN__)
    return rasterMeasure(handle_, text.data(), text.size());
#else
    (void)text;
    throw core::DiagnosticError("JIMAO-CANVAS-PLATFORM-UNAVAILABLE");
#endif
}

core::pmr::Vector<std::uint8_t> BrowserSourceCanvas::pixels() const
{
    core::pmr::Vector<std::uint8_t> result(
        std::size_t(extent().width) * extent().height * 4, &core::defaultCpuMemoryResource());
#if defined(__EMSCRIPTEN__)
    require(rasterPixels(handle_, result.data(), extent().width, extent().height),
        "JIMAO-CANVAS-HOST-PIXELS");
#else
    throw core::DiagnosticError("JIMAO-CANVAS-PLATFORM-UNAVAILABLE");
#endif
    return result;
}
} // namespace arp::jimao::native
