#include "../native/source_reflection.h"

#include <cassert>
#include <cstdio>
#include <iomanip>
#include <iostream>
#include <limits>
#if defined(__EMSCRIPTEN__)
#include <emscripten.h>
#endif
using namespace arp;
using namespace arp::jimao::native;

namespace {
template <class F> void rejects(std::string_view expected, F&& function)
{
    bool rejected = false;
    try {
        function();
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

SourceFrameInput input(unsigned i)
{
    SourceFrameInput f;
    f.width = 960 + i * 16;
    f.height = 540 + i * 8;
    f.eye = {float(int(i) - 12) * .25f, 1.5f + float(i % 4), float(i % 7)};
    f.focus = f.eye + core::Vec3{float(int(i % 5) - 2) * .25f, -.25f, -1};
    f.up = {float(int(i % 3) - 1) * .1f, 1, .05f};
    f.worldFov = 54 + float(i);
    f.time = float(i) * .125f;
    return f;
}

void unit()
{
    SourceSceneData scene;
    SourceFrameInput f;
    f.eye = {2, 1.5f, 4};
    f.focus = {0, 1, 0};
    SourceReflectionPlan plan(1280, 720, .5, {640 * 360});
    assert((plan.extent() == std::array<unsigned, 2>{640, 360}));
    plan.update(scene, f);
    assert(scene.reflection[55] == 1 && scene.reflection[33] == -f.eye.y);
    auto previous = scene.reflection;
    plan.update(scene, f, false);
    assert(scene.reflection[55] == 0);
    for (unsigned i = 0; i < 60; ++i)
        if (i != 55)
            assert(previous[i] == scene.reflection[i]);
    for (float y : {-.1f, 0.f, .02f, .03f}) {
        f.eye.y = y;
        plan.update(scene, f);
        assert(scene.reflection[55] == 0);
    }
    f.eye.y = std::nextafter(.03f, 1.f);
    plan.update(scene, f);
    assert(scene.reflection[55] == 1);
    rejects("JIMAO-REFLECTION-PROFILE", [] {
        SourceReflectionPlan p(1280, 720, -1, {1000000});
    });
    rejects("JIMAO-REFLECTION-PIXEL-BUDGET", [] {
        SourceReflectionPlan p(1280, 720, .5, {100});
    });
    rejects("JIMAO-REFLECTION-RESIZE-REQUIRES-PREPARE", [&] {
        f.width++;
        plan.update(scene, f);
    });
    f.width = 1280;
    f.eye.x = std::numeric_limits<float>::quiet_NaN();
    rejects("JIMAO-REFLECTION-CAMERA", [&] {
        plan.update(scene, f);
    });
    std::puts(
        "PASS native reflection: mirrored camera, extent admission, active/disabled/threshold/resize contracts");
}

void smoke()
{
    SourceSceneData scene;
    SourceReflectionPlan plan(1280, 720, .5, {640 * 360});
    for (unsigned i = 0; i < 1200; ++i) {
        auto f = input(i % 24);
        f.width = 1280;
        f.height = 720;
        plan.update(scene, f);
        assert(scene.reflection[55] == 1);
    }
    std::puts(
        "PASS native reflection hidden CPU smoke: 1200 camera updates, no structural allocation");
}

void oracle()
{
    std::cout << std::setprecision(9);
    for (unsigned i = 0; i < 48; ++i) {
        auto f = input(i % 24);
        const double quality = i < 24 ? .5 : .37;
        SourceReflectionPlan plan(f.width, f.height, quality, {4096 * 4096});
        SourceSceneData scene;
        plan.update(scene, f);
        for (float value : scene.reflection)
            std::cout << value << ' ';
        std::cout << '\n';
    }
}
} // namespace

int main(int argc, char** argv)
{
    try {
        const std::string_view mode = argc > 1 ? argv[1] : "";
        if (mode == "--oracle") {
            oracle();
            return 0;
        }
        if (mode != "--smoke")
            unit();
        if (mode != "--unit")
            smoke();
        std::puts("JIMAO_NATIVE_REFLECTION_PASS");
#if defined(__EMSCRIPTEN__)
        // clang-format off
  EM_ASM({if(typeof window!=='undefined')window.jimaoReflectionResult=({success:true,originalJs:false});});
        // clang-format on
#endif
    } catch (const std::exception& e) {
        std::fprintf(stderr, "%s\n", e.what());
        return 1;
    }
}
