#include "../native/source_ground.h"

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
constexpr GroundImageBudget testBudget{1024 * 1024, 16 * 1024 * 1024};
constexpr GroundInterior rooms[] = {{{-5, 0, -5}, {5, 4, 5}}, {{-25, 0, -23}, {-17, 3, -17}}};

template <class F> void rejects(std::string_view id, F&& function)
{
    bool rejected = false;
    try {
        function();
    } catch (const std::exception& e) {
        rejected = e.what() == id;
    }
    assert(rejected);
}

std::uint32_t hash(const GroundImage& image)
{
    std::uint32_t value = 2166136261u;
    for (auto byte : image.pixels)
        value = (value ^ byte) * 16777619u;
    return value;
}

void valid(const GroundImage& image)
{
    assert(image.pixels.size() == std::size_t(image.resolution) * image.resolution * 4);
    assert(image.pixels.get_allocator().resource() == &core::defaultCpuMemoryResource());
}

void unit()
{
    SourceGroundFactory factory(testBudget);
    auto mask = factory.mask(32);
    const auto detail = factory.detail(32);
    valid(mask);
    valid(detail.detail);
    valid(detail.normal);
    assert(mask.semantic == GroundImageSemantic::Mask && !mask.repeat);
    assert(detail.detail.semantic == GroundImageSemantic::Detail && detail.detail.repeat);
    assert(detail.normal.semantic == GroundImageSemantic::DetailNormal && detail.normal.repeat);
    assert(hash(mask) == hash(factory.mask(32)));
    assert(hash(detail.normal) != hash(detail.detail));
    SourceGroundSampler sample(mask, rooms, 2);
    assert(sample.puddleDepth(0, 0) == -.2 && sample.wetness(0, 0) == .12);
    assert(sample.puddleDepth(30.01, 0) == -.2 && sample.wetness(30.01, 0) == 1);
    assert(sample.puddleDepth(-44, -40) == -.2 && sample.wetness(-44, -40) == .6);
    assert(sample.sample(-1e6, -1e6, GroundMaskChannel::Puddle) == double(mask.pixels[0]) / 255);
    assert(SourceGroundFactory::seaHeight(880, 880, 0) == -1.6);
    assert(SourceGroundFactory::seaHeight(30, 0, 0) != -1.6);
    rejects("JIMAO-GROUND-RESOLUTION", [&] {
        factory.mask(1);
    });
    rejects("JIMAO-GROUND-BUDGET", [&] {
        factory.mask(0xffffffffu);
    });
    rejects("JIMAO-GROUND-BUDGET", [&] {
        SourceGroundFactory small({64 * 64, 64 * 64 * 8});
        small.detail(64);
    });
    rejects("JIMAO-GROUND-MASK-CONTRACT", [&] {
        SourceGroundSampler invalid(detail.normal, nullptr, 0);
    });
    rejects("JIMAO-GROUND-INTERIOR-CONTRACT", [&] {
        SourceGroundSampler invalid(mask, nullptr, 1);
    });
    rejects("JIMAO-GROUND-MASK-CHANNEL", [&] {
        sample.sample(0, 0, static_cast<GroundMaskChannel>(4));
    });
    rejects("JIMAO-GROUND-COORDINATE", [&] {
        sample.puddleDepth(std::numeric_limits<double>::quiet_NaN(), 0);
    });
    rejects("JIMAO-GROUND-TIME", [&] {
        SourceGroundFactory::seaHeight(0, 0, std::numeric_limits<double>::infinity());
    });
    mask.pixels.pop_back();
    rejects("JIMAO-GROUND-MASK-CONTRACT", [&] {
        SourceGroundSampler invalid(mask, nullptr, 0);
    });
    std::puts(
        "PASS native ground unit: packed channel metadata, periodic slopes, sampling, budgets, diagnostics");
}

void smoke()
{
    SourceGroundFactory factory(testBudget);
    auto mask = factory.mask(64);
    auto detail = factory.detail(64);
    SourceGroundSampler sample(mask, rooms, 2);
    double accumulated = 0;
    for (unsigned frame = 0; frame < 120; ++frame) {
        if (frame % 20 == 0) {
            const auto regenerated = factory.detail(64);
            assert(hash(regenerated.detail) == hash(detail.detail));
            assert(hash(regenerated.normal) == hash(detail.normal));
        }
        for (unsigned i = 0; i < 64; ++i) {
            const double x = -44 + i * 1.5, z = -40 + frame * .7;
            const double wet = sample.wetness(x, z);
            assert(wet >= 0 && wet <= 1);
            accumulated +=
                wet + sample.puddleDepth(x, z) + SourceGroundFactory::seaHeight(x, z, frame / 60.0);
        }
    }
    assert(std::isfinite(accumulated));
    std::puts(
        "PASS native ground hidden CPU smoke: 120 frames, 7680 wetness/puddle/sea queries, runtime regeneration");
}

void oracle()
{
    SourceGroundFactory factory(testBudget);
    std::cout << std::setprecision(17);
    for (unsigned n : {2u, 7u, 16u, 32u, 64u, 128u, 256u, 512u, 1024u}) {
        const auto mask = factory.mask(n);
        const auto detail = factory.detail(std::min(n, 512u));
        SourceGroundSampler sample(mask, rooms, 2);
        std::cout << n << ' ' << hash(mask) << ' ' << hash(detail.detail) << ' '
                  << hash(detail.normal);
        for (unsigned i = 0; i < 256; ++i) {
            const double x = -60 + (i % 29) * 3.7, z = -55 + (i % 31) * 3.1;
            for (unsigned channel = 0; channel < 4; ++channel)
                std::cout << ' ' << sample.sample(x, z, static_cast<GroundMaskChannel>(channel));
            std::cout << ' ' << sample.puddleDepth(x, z) << ' ' << sample.isPuddle(x, z) << ' '
                      << sample.wetness(x, z) << ' '
                      << SourceGroundFactory::seaHeight(x, z, i * .137);
        }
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
        std::puts("JIMAO_NATIVE_GROUND_PASS");
#if defined(__EMSCRIPTEN__)
        // clang-format off
        EM_ASM({if(typeof window!=='undefined')window.jimaoGroundResult=({success:true,originalJs:false});});
        // clang-format on
#endif
    } catch (const std::exception& e) {
        std::fprintf(stderr, "%s\n", e.what());
        return 1;
    }
}
