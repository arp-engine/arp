#include "core/diagnostics/diagnostic_error.h"
#include "game.h"
#include "renderer.h"

#include <algorithm>
#include <cstdio>
#include <emscripten.h>
#include <emscripten/html5.h>

namespace arp::jimao {
class Application final {
public:
#ifdef ARP_JIMAO_TEST_HOOKS
    static inline Application* fixtureApplication = nullptr;

    void fixture(int command, int index)
    {
        if (command == 0)
            game_->enemies = {};
        else if (command == 1 && index >= 0 && index < 3)
            game_->position = game_->relays[index].position;
        else if (command == 2)
            game_->position = level_.extraction;
        else if (command == 3)
            game_->damage(100);
        else if (command == 5) {
            for (int i = 0; i < Game::maxEnemies; ++i) {
                auto& e = game_->enemies[i];
                e = {};
                e.kind = i % 2 ? EnemyKind::Gull : EnemyKind::Hound;
                e.health = 100;
                e.position = game_->position
                    + core::Vec3{float(4 + i % 3 * 3), i % 2 ? 4.f : 0.f, float((i / 3) * 4 - 5)};
            }
        } else if (command == 4) {
            game_->enemies = {};
            game_->yaw = game_->pitch = 0;
            game_->enemies[0] = {
                game_->eye() + core::scale(game_->forward(), 8), EnemyKind::Gull, 56};
        }
    }
#endif
    void run()
    {
#ifdef ARP_JIMAO_TEST_HOOKS
        fixtureApplication = this;
#endif
        check(windows_.initialize());
        platform::WindowDesc desc;
        desc.title = "几猫 · 港区断讯";
        desc.width = 1280;
        desc.height = 720;
        desc.highPixelDensity = false;
        window_ = windows_.createWindow(desc);
        system_ = core::makeUnique<platform::RenderSystem>(
            platform::createDefaultRenderSystem(windows_, window_, "Jimao WebGPU Prototype"));
        if (!system_->valid())
            throw core::DiagnosticError(system_->diagnostics());
        level_.load("/assets/level.yaml");
        game_ = core::makeUnique<Game>(level_);
        renderer_ = core::makeUnique<Renderer>(*system_, level_);
        emscripten_set_keydown_callback(EMSCRIPTEN_EVENT_TARGET_WINDOW, this, true, key);
        emscripten_set_keyup_callback(EMSCRIPTEN_EVENT_TARGET_WINDOW, this, true, key);
        emscripten_set_mousemove_callback("#canvas", this, true, mouse);
        emscripten_set_mousedown_callback("#canvas", this, true, mouse);
        emscripten_set_mouseup_callback(EMSCRIPTEN_EVENT_TARGET_WINDOW, this, true, mouse);
        emscripten_set_blur_callback(EMSCRIPTEN_EVENT_TARGET_WINDOW, this, true, blur);
        EM_ASM({
            // clang-format off

            Module.jimaoReady = true;
            document.body.dataset.ready = 'true';

            // clang-format on
        });
        double previous = emscripten_get_now();
        while (true) {
            auto now = emscripten_get_now();
            float dt = std::clamp(float((now - previous) / 1000), 0.f, .05f);
            previous = now;
            input_.forward = float(keys_[0]) - float(keys_[1]);
            input_.strafe = float(keys_[3]) - float(keys_[2]);
            input_.sprint = keys_[4] || keys_[13];
            input_.crouch = keys_[5] || keys_[14] || keys_[15];
            input_.interact = keys_[6];
            input_.ads = mouseAds_ || keys_[7];
            input_.fire = mouseFire_ || keys_[12] || keys_[20];
            input_.lookX +=
                (float(keys_[9] || keys_[18]) - float(keys_[8] || keys_[17])) * dt * 2.1f;
            input_.lookY +=
                (float(keys_[11] || keys_[19]) - float(keys_[10] || keys_[16])) * dt * 2.1f;
            std::array<float, 7> axes{};
            EM_ASM(
                {
                    // clang-format off
                const a=Module.jimaoAxes;for(let i=0;i<7;i++)HEAPF32[($0>>2)+i]=a[i];
                    // clang-format on
                },
                axes.data());
            input_.strafe = std::clamp(input_.strafe + axes[0], -1.f, 1.f);
            input_.forward = std::clamp(input_.forward + axes[1], -1.f, 1.f);
            input_.lookX += axes[2] * dt * 2.1f;
            input_.lookY += axes[3] * dt * 2.1f;
            input_.fire = input_.fire || axes[4] > .5f;
            input_.ads = input_.ads || axes[5] > .5f;
            input_.sprint = input_.sprint || axes[6] > .5f;
            platform::WindowEventBatch events;
            windows_.pumpEvents(events);
            game_->update(input_, dt);
            input_.lookX = input_.lookY = 0;
            input_.start = input_.pause = input_.jump = input_.reload = input_.melee = false;
            renderer_->draw(*game_);
            publish();
            emscripten_sleep(0);
        }
    }

private:
    template <class T> static void check(const T& r)
    {
        if (!r.success)
            throw core::DiagnosticError(r.diagnostics);
    }

    static EM_BOOL key(int type, const EmscriptenKeyboardEvent* e, void* data)
    {
        auto& a = *static_cast<Application*>(data);
        bool down = type == EMSCRIPTEN_EVENT_KEYDOWN;
        const core::StringView c = e->code;
        const char* held[] = {"KeyW",
            "KeyS",
            "KeyA",
            "KeyD",
            "ShiftLeft",
            "ControlLeft",
            "KeyE",
            "KeyQ",
            "ArrowLeft",
            "ArrowRight",
            "ArrowUp",
            "ArrowDown",
            "Enter",
            "ShiftRight",
            "ControlRight",
            "KeyC",
            "KeyI",
            "KeyJ",
            "KeyL",
            "KeyK",
            "NumpadEnter"};
        bool handled = false;
        for (unsigned i = 0; i < 21; ++i)
            if (c == held[i]) {
                a.keys_[i] = down;
                handled = true;
            }
        if (down && !e->repeat) {
            if (c == "Enter" || c == "NumpadEnter")
                a.input_.start = true;
            else if (c == "Escape" || c == "KeyP")
                a.input_.pause = true;
            else if (c == "Space")
                a.input_.jump = true;
            else if (c == "KeyR")
                a.input_.reload = true;
            else if (c == "KeyF" || c == "KeyV")
                a.input_.melee = true;
            else
                return handled;
            handled = true;
        }
        return handled;
    }

    static EM_BOOL mouse(int type, const EmscriptenMouseEvent* e, void* data)
    {
        auto& a = *static_cast<Application*>(data);
        if (type == EMSCRIPTEN_EVENT_MOUSEMOVE) {
            if (EM_ASM_INT({
                    // clang-format off
                    return document.pointerLockElement === Module.canvas || Module.dragMode ? 1 : 0;
                    // clang-format on
                })) {
                const float sensitivity = float(EM_ASM_DOUBLE({
                    // clang-format off
 return Module.sensitivity;
                    // clang-format on
                }));
                const float invert = EM_ASM_INT({
                    // clang-format off
 return Module.invertY ? 1 : 0;
                    // clang-format on
                })
                    ? -1.f
                    : 1.f;
                if (!EM_ASM_INT({
                        // clang-format off
 return Module.dragMode ? 1 : 0;
                        // clang-format on
                    })
                    || a.mouseFire_ || a.mouseAds_) {
                    a.input_.lookX += e->movementX * .0021f * sensitivity;
                    a.input_.lookY += e->movementY * .0021f * sensitivity * invert;
                }
            }
        } else {
            bool down = type == EMSCRIPTEN_EVENT_MOUSEDOWN;
            if (e->button == 0) {
                if (down && a.game_->phase != Phase::Playing)
                    a.input_.start = true;
                else
                    a.mouseFire_ = down;
            }
            if (e->button == 2)
                a.mouseAds_ = down;
            if (down && !EM_ASM_INT({
                    // clang-format off
 return Module.dragMode ? 1 : 0;
                    // clang-format on
                }))
                emscripten_request_pointerlock("#canvas", false);
        }
        return true;
    }

    static EM_BOOL blur(int, const EmscriptenFocusEvent*, void* data)
    {
        auto& a = *static_cast<Application*>(data);
        a.keys_.fill(false);
        a.input_ = {};
        a.mouseFire_ = a.mouseAds_ = false;
        if (a.game_->phase == Phase::Playing)
            a.input_.pause = true;
        return false;
    }

    void publish()
    {
        const auto& g = *game_;
        const std::array<float, 21> state{{float(g.phase),
            g.health,
            float(g.ammo),
            float(g.reserve),
            float(g.kills),
            float(g.cutCount()),
            float(g.aliveCount()),
            float(renderer_->frames),
            g.position.x,
            g.position.z,
            g.nearestRelay() < 0 ? 0 : g.relays[g.nearestRelay()].progress,
            g.reloadTimer,
            g.hitMarker,
            g.hurt,
            g.yaw,
            g.ads,
            float(g.shots),
            float(g.nearestRelay()),
            g.speed,
            g.sprint,
            g.elapsed}};
        EM_ASM(
            {
                // clang-format off
            const p=$0>>2;const v=i=>HEAPF32[p+i];
            const s=Module.jimaoState=({phase:v(0),health:v(1),ammo:v(2),reserve:v(3),kills:v(4),relays:v(5),enemies:v(6),frames:v(7),x:v(8),z:v(9),progress:v(10),reload:v(11),hit:v(12),hurt:v(13),yaw:v(14),ads:v(15),shots:v(16),near:v(17),speed:v(18),sprint:v(19),time:v(20)});
            if(window.jimaoHud)window.jimaoHud(s);
                // clang-format on
            },
            state.data());
        for (int i = 0; i < 4; ++i) {
            const auto point = i < 3 ? g.relays[i].position : level_.extraction;
            const auto screen = renderer_->marker(point + core::Vec3{0, 2.6f, 0});
            const float distance = core::length(point - g.position);
            EM_ASM(
                {
                    // clang-format off
                if(window.jimaoMarker)window.jimaoMarker($0,$1,$2,$3,$4,$5,$6,$7,$8);
                    // clang-format on
                },
                i,
                screen.x,
                screen.y,
                screen.z,
                distance,
                i < 3 ? g.relays[i].cut : g.cutCount() != 3,
                point.x,
                point.z,
                int(g.phase));
        }
    }

    platform::WindowSystem windows_;
    platform::PlatformWindow window_;
    core::UniquePtr<platform::RenderSystem> system_;
    Level level_;
    core::UniquePtr<Game> game_;
    core::UniquePtr<Renderer> renderer_;
    Input input_;
    std::array<bool, 21> keys_{};
    bool mouseFire_ = false, mouseAds_ = false;
};
} // namespace arp::jimao

int main()
{
    try {
        arp::jimao::Application app;
        app.run();
    } catch (const std::exception& e) {
        std::fprintf(stderr, "JIMAO-STARTUP: %s\n", e.what());
        EM_ASM(
            {
                // clang-format off
            const message=UTF8ToString($0);document.getElementById('error').textContent=message;document.body.dataset.failed='true';
                // clang-format on
            },
            e.what());
        return 1;
    }
}
#ifdef ARP_JIMAO_TEST_HOOKS
extern "C" EMSCRIPTEN_KEEPALIVE void jimao_fixture(int command, int index)
{
    arp::jimao::Application::fixtureApplication->fixture(command, index);
}
#endif
