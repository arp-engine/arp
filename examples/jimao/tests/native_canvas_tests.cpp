#include "../native/source_road_marks.h"
#include "core/text/utf8.h"

#include <cassert>
#include <cmath>
#include <cstdio>
#include <iomanip>
#include <iostream>
#if defined(__EMSCRIPTEN__)
#include <emscripten.h>
#endif

using namespace arp;
using namespace arp::jimao::native;

namespace {
constexpr CanvasBudget budget{2048 * 2048, 20000, 100000};

class RecordingCanvas final : public SourceCanvas {
public:
    RecordingCanvas(unsigned n, CanvasBudget b = budget, bool output = false)
        : SourceCanvas(n, b), output_(output)
    {}

    unsigned drawCount = 0, measureCount = 0;

protected:
    void onDraw(CanvasOp op, core::ArrayView<const double> values, std::string_view text) override
    {
        ++drawCount;
        if (!output_)
            return;
        std::cout << unsigned(op) << ' ' << values.size();
        for (auto v : values)
            std::cout << ' ' << v;
        std::cout << ' ';
        for (unsigned char b : text)
            std::cout << std::hex << std::setw(2) << std::setfill('0') << unsigned(b);
        std::cout << std::dec << std::setfill(' ') << '\n';
    }

    double onMeasure(std::string_view text) override
    {
        ++measureCount;
        if (output_) {
            std::cout << "28 0 ";
            for (unsigned char b : text)
                std::cout << std::hex << std::setw(2) << std::setfill('0') << unsigned(b);
            std::cout << std::dec << std::setfill(' ') << '\n';
        }
        double width = 0;
        assert(!core::Utf8Decoder::visit(text, [&](std::uint32_t scalar) {
            width += scalar < 128 ? 53.25 : 100.5;
        }));
        return width;
    }

private:
    bool output_;
};

template <class F> void rejects(std::string_view expected, F&& f)
{
    bool rejected = false;
    try {
        f();
    } catch (const std::exception& e) {
        rejected = e.what() == expected;
        if (!rejected)
            std::fprintf(stderr,
                "expected %.*s received %s\n",
                int(expected.size()),
                expected.data(),
                e.what());
    }
    assert(rejected);
}

void unit()
{
    RecordingCanvas canvas(512);
    SourceRoadMarks::paint(canvas);
    assert(canvas.drawCount > 2500 && canvas.measureCount > 50);
    rejects("JIMAO-CANVAS-PIXEL-BUDGET", [] {
        RecordingCanvas invalid(2049);
    });
    rejects("JIMAO-CANVAS-RESTORE", [&] {
        canvas.draw(CanvasOp::Restore);
    });
    rejects("JIMAO-CANVAS-COMMAND", [&] {
        canvas.draw(CanvasOp::Move, {1});
    });
    rejects("JIMAO-CANVAS-STYLE", [&] {
        canvas.draw(CanvasOp::Composite, {}, "unknown");
    });
    rejects("JIMAO-CANVAS-STYLE", [&] {
        canvas.draw(CanvasOp::StrokeStyle, {0, 0, 255, 2});
    });
    rejects("JIMAO-CANVAS-COMMAND-BUDGET", [] {
        RecordingCanvas limited(32, {1024, 1, 100});
        limited.draw(CanvasOp::Begin);
        limited.draw(CanvasOp::Begin);
    });
    rejects("JIMAO-CANVAS-TEXT-BUDGET", [] {
        RecordingCanvas limited(32, {1024, 10, 1});
        limited.measure("abc");
    });
    rejects("JIMAO-CANVAS-UTF8", [&] {
        canvas.measure(std::string_view("\xff", 1));
    });
#if !defined(__EMSCRIPTEN__)
    rejects("JIMAO-CANVAS-PLATFORM-UNAVAILABLE", [] {
        BrowserSourceCanvas browser(32, budget);
    });
#endif
    std::printf(
        "PASS native canvas: %u draws / %u metrics, bounded command/UTF8/host diagnostics\n",
        canvas.drawCount,
        canvas.measureCount);
}

void smoke()
{
    std::size_t count = 0;
    for (unsigned frame = 0; frame < 120; ++frame) {
        RecordingCanvas canvas(128 + (frame % 3) * 128);
        SourceRoadMarks::paint(canvas);
        count += canvas.commandCount();
    }
    std::printf("PASS native canvas hidden CPU smoke: 120 frames, %zu commands\n", count);
#if defined(__EMSCRIPTEN__)
    // clang-format off
    const bool browserAvailable = EM_ASM_INT({return typeof document!=='undefined';});
    // clang-format on
    if (browserAvailable) {
        for (unsigned n : {128u, 256u, 512u, 1024u}) {
            BrowserSourceCanvas canvas(n, budget);
            SourceRoadMarks::paint(canvas);
            const auto pixels = canvas.pixels();
            std::size_t colored = 0;
            for (std::size_t i = 0; i < pixels.size(); i += 4) {
                assert(pixels[i + 3] == 255);
                colored += pixels[i] || pixels[i + 1] || pixels[i + 2];
            }
            assert(colored > 0);
            // clang-format off
            EM_ASM({if(!Module.jimaoRoadRaster)Module.jimaoRoadRaster=[];Module.jimaoRoadRaster.push({resolution:$0,pixels:Array.from(HEAPU8.subarray($1,$1+$2))});},n,pixels.data(),pixels.size());
            // clang-format on
        }
        // clang-format off
        const auto liveCanvases = EM_ASM_INT({return Module.jimaoRasterCanvases.size;});
        // clang-format on
        assert(liveCanvases == 0);
        std::puts(
            "PASS browser Canvas2D: real fonts, four runtime raster sizes, all contexts retired");
    }
#endif
}
} // namespace

int main(int argc, char** argv)
{
    try {
        const std::string_view mode = argc > 1 ? argv[1] : "";
        if (mode == "--oracle") {
            const unsigned n = argc > 2 ? unsigned(std::stoul(argv[2])) : 512;
            std::cout << std::setprecision(17);
            RecordingCanvas canvas(n, budget, true);
            SourceRoadMarks::paint(canvas);
            return 0;
        }
        if (mode != "--smoke")
            unit();
        if (mode != "--unit")
            smoke();
        std::puts("JIMAO_NATIVE_CANVAS_PASS");
#if defined(__EMSCRIPTEN__)
        // clang-format off
        EM_ASM({if(typeof window!=='undefined')window.jimaoCanvasResult=({success:true,originalJs:false});});
        // clang-format on
#endif
    } catch (const std::exception& e) {
        std::fprintf(stderr, "%s\n", e.what());
        return 1;
    }
}
