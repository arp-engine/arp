#include "../native/source_environment.h"

#include <cassert>
#include <cmath>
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
constexpr EnvironmentBudget budget{11 * sizeof(EnvironmentLod), 20};

template <class F> void rejects(F&& f)
{
    bool failed = false;
    try {
        f();
    } catch (const std::exception& e) {
        failed = std::string_view(e.what()).find("JIMAO-ENVIRONMENT-") == 0;
    }
    assert(failed);
}

void validate(const SourceEnvironmentPlan& plan)
{
    assert(plan.passes().size() == 2 * (plan.geometries().size() - 1));
    assert(plan.geometries().get_allocator().resource() == &core::defaultCpuMemoryResource());
    for (const auto& pass : plan.passes()) {
        assert(pass.target < 2 && pass.geometry < plan.geometries().size());
        assert(pass.viewport[0] + pass.viewport[2] <= plan.width());
        assert(pass.viewport[1] + pass.viewport[3] <= plan.height());
        for (auto c : pass.constants)
            assert(std::isfinite(c));
        double weight = pass.constants[8];
        for (unsigned i = 1; i < 20 && i < unsigned(pass.constants[0]); ++i)
            weight += 2 * pass.constants[8 + i];
        assert(std::abs(weight - 1) < 1e-6);
    }
}

void unit()
{
    const SourceEnvironmentPlan exterior(256, budget),
        interior(128, budget, core::Vec3{-2, 2.4f, 3});
    validate(exterior);
    validate(interior);
    assert(exterior.passes().size() == 20 && exterior.cameras().empty());
    assert(interior.passes().size() == 18 && interior.cameras().size() == 6);
    assert(exterior.passes()[0].target == 1 && exterior.passes()[1].target == 0);
    rejects([] {
        SourceEnvironmentPlan p(64, budget);
    });
    rejects([] {
        SourceEnvironmentPlan p(128, {1, 20});
    });
    rejects([] {
        SourceEnvironmentPlan p(128, {budget.geometryBytes, 1});
    });
    rejects([] {
        SourceEnvironmentPlan p(
            128, budget, core::Vec3{0, std::numeric_limits<float>::infinity(), 0});
    });
    std::puts(
        "PASS native environment unit: CubeUV geometry, blur weights, capture cameras, budgets");
}

void smoke()
{
    for (unsigned frame = 0; frame < 120; ++frame) {
        SourceEnvironmentPlan plan(
            frame % 2 ? 128 : 256, budget, core::Vec3{float(frame) * .125f, 2.4f, 3});
        validate(plan);
    }
    std::puts("PASS native environment hidden CPU smoke: 120 complete plans");
}

void oracle()
{
    std::cout << std::setprecision(9);
    for (unsigned size : {128u, 256u})
        for (unsigned capture : {0u, 1u}) {
            SourceEnvironmentPlan p(
                size, budget, capture ? std::optional<core::Vec3>{{-2, 2.4f, 3}} : std::nullopt);
            std::cout << p.size() << ' ' << p.lodMax() << ' ' << p.width() << ' ' << p.height()
                      << ' ' << p.geometries().size();
            for (const auto& geometry : p.geometries())
                for (float v : geometry.vertices)
                    std::cout << ' ' << v;
            std::cout << ' ' << p.passes().size();
            for (const auto& pass : p.passes()) {
                std::cout << ' ' << pass.geometry << ' ' << pass.target;
                for (auto v : pass.viewport)
                    std::cout << ' ' << v;
                for (float v : pass.constants)
                    std::cout << ' ' << v;
            }
            std::cout << ' ' << p.cameras().size();
            for (const auto& camera : p.cameras()) {
                for (float v : camera.constants)
                    std::cout << ' ' << v;
                for (auto v : camera.viewport)
                    std::cout << ' ' << v;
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
        std::puts("JIMAO_NATIVE_ENVIRONMENT_PASS");
#if defined(__EMSCRIPTEN__)
        // clang-format off
        EM_ASM({if(typeof window!=='undefined')window.jimaoEnvironmentResult=({success:true,originalJs:false});});
        // clang-format on
#endif
    } catch (const std::exception& e) {
        std::fprintf(stderr, "%s\n", e.what());
        return 1;
    }
}
