#include "core/diagnostics/diagnostic_error.h"
#include "native/source_game.h"
#include "source_renderer.h"

#include <algorithm>
#include <cstdio>
#include <emscripten.h>

namespace arp::jimao {
namespace {
// clang-format off
EM_JS(unsigned, viewportWidth, (), {return Math.max(1,innerWidth);});
EM_JS(unsigned, viewportHeight, (), {return Math.max(1,innerHeight);});
EM_JS(int, pageVisible, (), {return document.hidden?0:1;});
EM_JS(void, nativeReady, (unsigned buckets,unsigned materials,unsigned textures), {Module.jimaoReady=true;window.__ready=true;window.__frames=0;Module.jimaoImplementation='ARP C++/Wasm';Module.jimaoScene={buckets,materials,textures,originalJs:false};});
EM_JS(void, nativeFrame, (unsigned phase,unsigned ammo,double health,unsigned cuts,int reload,double x,double y,double z), {++window.__frames;Module.jimaoState={phase,ammo,health,cuts,reload:!!reload,x,y,z};});
// clang-format on

void check(const platform::RenderSystemResult& result)
{
    if (!result.success)
        throw core::DiagnosticError(result.diagnostics);
}
} // namespace
#ifdef ARP_JIMAO_TEST_HOOKS
native::SourceGame* smokeGame = nullptr;

extern "C" EMSCRIPTEN_KEEPALIVE void jimao_smoke(unsigned action, double x, double y, double z)
{
    try {
        if (!smokeGame)
            throw core::DiagnosticError("JIMAO-SMOKE-NOT-READY");
        smokeGame->smoke(action, x, y, z);
    } catch (const std::exception& e) {
        native::SourceBrowserUI::fatal(e.what());
    }
}
#endif
class SourceApplication final {
public:
    void run()
    {
        const auto initialized = windows_.initialize();
        if (!initialized.success)
            throw core::DiagnosticError(initialized.diagnostics);
        platform::WindowDesc descriptor;
        descriptor.title = "几猫 · ARP 原生 WebGPU";
        descriptor.width = viewportWidth();
        descriptor.height = viewportHeight();
        descriptor.highPixelDensity = false;
        window_ = windows_.createWindow(descriptor);
        system_ = core::makeUnique<platform::RenderSystem>(
            platform::createDefaultRenderSystem(windows_, window_, "JimaoNativeRuntime/1"));
        if (!system_->valid())
            throw core::DiagnosticError(system_->diagnostics());
        auto extent = system_->extent();
        game_ = core::makeUnique<native::SourceGame>(extent.width, extent.height);
        while (!game_->preloadAudio())
            emscripten_sleep(0);
        native::SourceBrowserUI::boot("正在准备首帧画面", .92);
        renderer_ = core::makeUnique<SourceRenderer>(*system_, *game_);
        renderer_->prepare();
        auto revision = game_->renderRevision();
        game_->ready();
        nativeReady(unsigned(game_->data().buckets.size()),
            unsigned(game_->data().materials.size()),
            unsigned(game_->data().textures.size()));
#ifdef ARP_JIMAO_TEST_HOOKS
        smokeGame = game_.get();
#endif
        double previous = emscripten_get_now();
        while (true) {
            platform::WindowEventBatch events;
            windows_.pumpEvents(events);
            const auto now = emscripten_get_now();
            const double dt = (now - previous) / 1000;
            previous = now;
            if (!pageVisible()) {
                emscripten_sleep(50);
                continue;
            }
            const unsigned width = viewportWidth(), height = viewportHeight();
            const bool resized = width != extent.width || height != extent.height;
            if (resized || revision != game_->renderRevision()) {
                // Explicit cold recreation boundary, after completed submissions.
                system_->waitGpuIdle();
                renderer_.reset();
                if (resized) {
                    check(system_->resize({width, height}));
                    extent = system_->extent();
                    game_->resize(extent.width, extent.height);
                }
                renderer_ = core::makeUnique<SourceRenderer>(*system_, *game_);
                renderer_->prepare();
                revision = game_->renderRevision();
                previous = emscripten_get_now();
            }
            game_->delta(std::max(dt, .001));
            renderer_->draw();
            nativeFrame(unsigned(game_->phase()),
                unsigned(game_->weapon().ammo()),
                game_->player().health(),
                game_->mission().cutCount(),
                game_->weapon().reloading(),
                game_->player().motion().capsule.feet.x,
                game_->player().motion().capsule.feet.y,
                game_->player().motion().capsule.feet.z);
            emscripten_sleep(0);
        }
    }

private:
    platform::WindowSystem windows_;
    platform::PlatformWindow window_;
    core::UniquePtr<platform::RenderSystem> system_;
    core::UniquePtr<native::SourceGame> game_;
    core::UniquePtr<SourceRenderer> renderer_;
};
} // namespace arp::jimao

int main()
{
    try {
        static arp::jimao::SourceApplication app;
        app.run();
    } catch (const std::exception& error) {
        std::fprintf(stderr, "%s\n", error.what());
        arp::jimao::native::SourceBrowserUI::fatal(error.what());
        return 1;
    }
    return 0;
}
