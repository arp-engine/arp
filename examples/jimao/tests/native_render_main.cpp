#include "../source_renderer.h"
#include "core/diagnostics/diagnostic_error.h"
#include "fixtures/native_scene_fixture.h"

#include <cstdio>
#include <emscripten.h>

namespace arp::jimao::test {
class NativeRenderFixture final {
public:
    void run()
    {
        const auto initialized = windows_.initialize();
        if (!initialized.success)
            throw core::DiagnosticError(initialized.diagnostics);
        platform::WindowDesc d;
        d.title = "ARP native procedural renderer contract fixture";
        d.width = 1280;
        d.height = 720;
        d.highPixelDensity = false;
        window_ = windows_.createWindow(d);
        system_ = core::makeUnique<platform::RenderSystem>(
            platform::createDefaultRenderSystem(windows_, window_, "JimaoNativeSceneFixture/1"));
        if (!system_->valid())
            throw core::DiagnosticError(system_->diagnostics());
        renderer_ = core::makeUnique<SourceRenderer>(*system_, scene_);
        renderer_->prepare();
        const auto& data = scene_.data();
        // clang-format off
        EM_ASM({Module.jimaoReady=true;Module.jimaoNativeFixture=({contract:'JimaoNativeSceneFixture/1',buckets:$0,materials:$1,recipes:$2,originalJs:false});},data.buckets.size(),data.materials.size(),data.recipes.size());
        // clang-format on
        while (true) {
            platform::WindowEventBatch events;
            windows_.pumpEvents(events);
            renderer_->draw();
            emscripten_sleep(0);
        }
    }

private:
    platform::WindowSystem windows_;
    platform::PlatformWindow window_;
    NativeSceneFixture scene_;
    core::UniquePtr<platform::RenderSystem> system_;
    core::UniquePtr<SourceRenderer> renderer_;
};
} // namespace arp::jimao::test

int main()
{
    try {
        static arp::jimao::test::NativeRenderFixture fixture;
        fixture.run();
    } catch (const std::exception& e) {
        std::fprintf(stderr, "%s\n", e.what());
        // clang-format off
        EM_ASM({window.__fatal=UTF8ToString($0);document.getElementById('diagnostic').textContent=window.__fatal;},e.what());
        // clang-format on
        return 1;
    }
}
