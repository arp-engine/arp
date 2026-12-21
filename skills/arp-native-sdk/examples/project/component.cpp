#include "input/input.h"
#include "logic.h"
#include "platform/input_bridge.h"
#include "scene/camera_temporal_component.h"
#include "scene/main_scene_registry.h"
#include "scene/scene_runtime_profile_component.h"
#include "scene/script_component_module.h"
#include "scene/script_world_bindings.h"
#include "scene/transform.h"
#include "ui/ui.h"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <optional>
#include <string_view>

namespace {
using namespace arp;

// Own one temporary scene and retire the registry's borrowed references on
// every exit, including a failed script call or cancelled switch.
class VisitOwner final {
public:
    VisitOwner(scene::MainSceneRegistry& registry, script::ScriptComponentModule& module)
        : registry_(registry)
    {
        registry_.bindFactory(
            [this, &module](const auto& name) -> scene::Scene* {
                if (visit_)
                    return nullptr;
                auto next = core::makeUnique<scene::Scene>(name, scene::SceneId::fromValue(2));
                if (!module.bind(*next))
                    return nullptr;
                visit_ = std::move(next);
                return visit_.get();
            },
            [this](scene::Scene& scene) {
                if (visit_.get() != &scene)
                    return false;
                visit_.reset();
                return true;
            });
    }

    ~VisitOwner()
    {
        registry_.clearFactory();
        if (visit_)
            registry_.unregisterScene(*visit_);
    }

private:
    scene::MainSceneRegistry& registry_;
    core::UniquePtr<scene::Scene> visit_;
};

int visitScene(scene::MainSceneRegistry& scenes,
    scene::Scene& origin,
    script::ScriptComponentModule& module,
    std::string_view mode)
{
    VisitOwner owner(scenes, module);
    if (mode == "missing")
        scenes.clearFactory();
    auto& actor = origin.createObject("Actor");
    const auto id = actor.id();
    const auto actorRef = actor.nativeReflectionObject();
    if (actor.add_component("Drift").is_undefined()) {
        std::fputs("ARP-VISIT-ATTACH\n", stderr);
        return 1;
    }
    script::Value result;
    const auto failure = [&](const char* stage) {
        std::fprintf(stderr, "ARP-COMPONENT-VISIT %s %s\n", stage, module.diagnostic().c_str());
        return 1;
    };
    const auto tick = [&](unsigned frame) {
        auto* current = scenes.active();
        if (!current)
            return false;
        const auto step = current->fixedUpdate({0.25f, frame, 2, 3});
        if (!step.ok())
            std::fprintf(stderr, "ARP-VISIT-STEP %s\n", step.diagnostic().message.c_str());
        return step.ok();
    };
    const auto start = scenes.generation();
    if (!module.session().call("request_visit", {}, result))
        return failure("request");
    auto* visit = scenes.pending();
    auto* guest = visit ? visit->findObjectByName("Actor") : nullptr;
    if (!guest || visit == &origin || scenes.active() != &origin || scenes.generation() != start)
        return failure("pending");
    const auto visitRef = visit->nativeReflectionObject();
    const auto guestRef = guest->nativeReflectionObject();
    if (!tick(0) || !actorRef.native_reference_alive() || !guestRef.native_reference_alive()
        || !visitRef.native_reference_alive() || guest->world_transform().translation.x != 0)
        return failure("initial update");
    const auto before = actor.world_transform().translation.x;
    float away = 0;
    auto middle = start;
    if (mode == "roundtrip") {
        if (!scenes.commit() || scenes.active() != visit || scenes.pending() || !tick(1)
            || !actorRef.native_reference_alive() || !guestRef.native_reference_alive()
            || !visitRef.native_reference_alive()
            || actor.world_transform().translation.x != before)
            return failure("commit");
        middle = scenes.generation();
        away = guest->world_transform().translation.x;
        if (!module.session().call("request_return", {visitRef}, result) || scenes.active() != visit
            || scenes.pending() != &origin || !scenes.commit())
            return failure("return");
    }
    if (scenes.active() != &origin || !module.session().call("release_visit", {visitRef}, result)
        || scenes.pending() || visitRef.native_reference_alive()
        || guestRef.native_reference_alive() || module.liveInstances() != 1)
        return failure("release");
    if (!scenes.commit() || scenes.active() != &origin || !tick(2)
        || !actorRef.native_reference_alive())
        return failure("resume");
    const auto home = actor.world_transform().translation.x;
    if (!origin.destroyObject(id).ok() || module.liveInstances())
        return failure("cleanup");
    std::printf("ARP-COMPONENT-VISIT generations=%llu,%llu,%llu origin=%g visit=%g live=0\n",
        static_cast<unsigned long long>(start),
        static_cast<unsigned long long>(middle),
        static_cast<unsigned long long>(scenes.generation()),
        home,
        away);
    return 0;
}

int drivePlayer(
    scene::Scene& level, std::optional<input::InputSystem>& storage, std::string_view mode)
{
    using namespace input;
    platform::WindowSystem windows;
    platform::PlatformWindow window;
    if (mode == "window") {
        if (!windows.initialize().success) {
            std::fputs("ARP-DRIVE-PLATFORM\n", stderr);
            return 1;
        }
        window = windows.createWindow({"ARP Pilot Probe", 320, 180, true, false});
        if (!window.valid() || !window.hidden()) {
            std::fputs("ARP-DRIVE-WINDOW\n", stderr);
            return 1;
        }
    }
    auto& controls = storage.emplace(InputSystemDesc{1, window.valid() ? window.id() : 0});
    const char* activeMap = mode == "wrong-map" ? "menu" : "explore";
    InputActionMap actions(activeMap);
    if (!actions.bindAxis1D("walk", InputBinding::axis1D(InputKey::A, InputKey::D)).ok()
        || !actions.bindAxis1D("climb", InputBinding::axis1D(InputKey::S, InputKey::W)).ok()
        || !actions.bindAxis1D("look", InputBinding::mouseDeltaX()).ok()
        || !actions.bindButton("mark", InputBinding::key(InputKey::Space)).ok()
        || !controls.registerActionMap(std::move(actions)).ok()
        || !controls.bindPlayerActionMap(0, activeMap).ok()) {
        std::fputs("ARP-DRIVE-MAP\n", stderr);
        return 1;
    }

    auto& player = level.createObject("Pilot");
    auto& view = level.createObject("Follow");
    auto& pin = level.createObject("Pin");
    auto& pilot = player.addComponent<PlayerInputComponent>(
        PlayerInputComponentDesc{&controls, 0, "explore"});
    constexpr float walkSpeed = 4.0f;
    player.addComponent<CharacterControllerComponent>(
        CharacterControllerComponentDesc{&level, &pilot, "walk", "climb", walkSpeed});
    CameraFollowComponentDesc follow;
    follow.scene = &level;
    follow.playerInput = &pilot;
    follow.target = player.id();
    follow.followOffset = {0, 4, -10};
    follow.lookXAction = "look";
    follow.lookSensitivity = 0.5f;
    view.addComponent<CameraFollowComponent>(follow);
    if (player.add_component("DropPin").is_undefined()) {
        std::fputs("ARP-DRIVE-ATTACH\n", stderr);
        return 1;
    }

    constexpr unsigned marksPerFrame = 1;
    level.configureEventCapacity(marksPerFrame);
    const auto advance = [&](uint64_t frameIndex) {
        const scene::SceneUpdateOptions step{0.25f, frameIndex, 8, 8};
        const auto updated = level.update(step);
        if (!updated.ok()) {
            std::fprintf(stderr, "ARP-DRIVE-UPDATE %s\n", updated.diagnostic().message.c_str());
            return false;
        }
        const auto& state = pilot.actionState();
        if (!state.ok()) {
            std::fprintf(stderr, "ARP-DRIVE-INPUT %s\n", state.diagnostic().message.c_str());
            return false;
        }
        if (state.pressed("mark") && !level.queueEvent({player.id(), "mark", {}})) {
            std::fputs("ARP-DRIVE-QUEUE\n", stderr);
            return false;
        }
        const auto dispatched = level.dispatchEvents(step);
        if (!dispatched.ok()) {
            std::fprintf(stderr, "ARP-DRIVE-SCRIPT %s\n", dispatched.diagnostic().message.c_str());
            return false;
        }
        return true;
    };

    if (window.valid()) {
        ui::CanvasDesc canvas;
        canvas.viewport = ui::UiViewport::explicitPixels(window.pixelWidth(), window.pixelHeight());
        canvas.safeArea = ui::UiSafeArea::none();
        canvas.scalePolicy = ui::UiScalePolicy::fixed(1);
        canvas.maxWidgetCount = 2;
        ui::Runtime menu("pause", canvas);
        ui::ControlDesc button;
        button.type = button.widget.controlType = ui::UiControlType::Button;
        button.widget.localRect = ui::LayoutRect::fromOriginSize(0, 0, 80, 24);
        button.widget.acceptsFocus = true;
        const auto resume = menu.createControl(std::move(button), menu.rootId());
        if (!resume.ok() || !menu.requestFocus(resume.widgetId()).ok()) {
            std::fputs("ARP-DRIVE-MENU\n", stderr);
            return 1;
        }
        platform::WindowEventBatch batch;
        windows.pumpEvents(batch);
        std::puts("{\"ready\":true}");
        std::fflush(stdout);
        uint64_t tick = 0;
        // The probe sends a newline for timing only. All keys come from the window.
        while (std::getchar() == '\n') {
            batch.clear();
            windows.pumpEvents(batch);
            InputFrame frame;
            const auto bridge = platform::applyWindowInputToInputFrame(batch, frame);
            const auto route = menu.dispatchFrame(
                frame, {window.id(), std::max<size_t>(1, frame.events().size())});
            if (!route.ok() || !controls.beginFrame(frame, route.eventConsumption).ok()) {
                std::fputs("ARP-DRIVE-ROUTE\n", stderr);
                return 1;
            }
            const auto* control = menu.findControlObject(resume.widgetId());
            if (!control
                || (menu.focusedControl().valid() && control->value().boolean
                    && !menu.setVisible(resume.widgetId(), false).ok())) {
                std::fputs("ARP-DRIVE-RESUME\n", stderr);
                return 1;
            }
            if (!advance(++tick))
                return 1;
            const auto consumed = std::count_if(route.eventConsumption.begin(),
                route.eventConsumption.end(),
                [](const InputConsumption& item) {
                    return item.keyboardConsumed();
                });
            std::printf("{\"player\":%g,\"camera\":%g,\"pin\":%g,\"consumed\":%zu,"
                        "\"mark\":%d,\"lost\":%zu,\"menu\":%d}\n",
                player.world_transform().translation.x,
                view.world_transform().translation.x,
                pin.world_transform().translation.x,
                static_cast<size_t>(consumed),
                pilot.actionState().pressed("mark"),
                static_cast<size_t>(bridge.forwardedLifecycleEvents),
                menu.focusedControl().valid());
            std::fflush(stdout);
        }
        return 0;
    }

    const InputKey direction = mode == "left" ? InputKey::A : InputKey::D;
    InputFrame frames[3];
    frames[0].add(InputEvent::keyPressed(direction));
    frames[0].add(InputEvent::keyPressed(InputKey::Space));
    frames[0].add(InputEvent::mouseMoved(2, 0));
    if (mode == "focus") {
        InputEvent lost;
        lost.kind = InputEventKind::FocusLost;
        frames[1].add(lost);
    }
    frames[2].add(InputEvent::keyReleased(direction));
    frames[2].add(InputEvent::keyReleased(InputKey::Space));
    float playerX[3]{}, viewX[3]{};
    for (unsigned i = 0; i < 3; ++i) {
        if (!controls.beginFrame(frames[i]).ok() || !advance(i + 1))
            return 1;
        playerX[i] = player.world_transform().translation.x;
        viewX[i] = view.world_transform().translation.x;
    }
    std::printf("ARP-COMPONENT-DRIVE player=%g,%g,%g camera=%g,%g,%g pin=%g\n",
        playerX[0],
        playerX[1],
        playerX[2],
        viewX[0],
        viewX[1],
        viewX[2],
        pin.world_transform().translation.x);
    return 0;
}

int runtimeProfile(scene::Scene& level, script::ScriptSession& session, std::string_view mode)
{
    if (mode != "missing") {
        auto& profile = level.addComponent<scene::SceneRuntimeProfileComponent>();
        scene::SceneRuntimeProfileState facts;
        facts.server = mode == "server" || mode == "prototype";
        facts.supportsRendering = false;
        facts.supportsPhysics = false;
        facts.worldSeed = 73;
        facts.prototypeMode = mode == "prototype";
        facts.shadowsEnabled = mode == "shadows";
        facts.minimalBaseline = mode == "baseline";
        facts.environmentZoneConfigured = mode == "zone" || mode == "direction" || mode == "energy"
            || mode == "color" || facts.minimalBaseline;
        if (mode == "direction")
            facts.lightingKeyDirection = {};
        if (mode == "energy")
            facts.lightingAmbientFactor = -1;
        if (mode == "color")
            facts.lightingColor.z = -1;
        facts.spawnPointAvailable = mode != "no-spawn";
        facts.spawnPoint = {2, 3, -4};
        profile.initializeRuntime(facts.worldSeed,
            facts.server,
            facts.supportsRendering,
            facts.supportsPhysics,
            facts.shadowsEnabled,
            facts.prototypeMode,
            facts.minimalBaseline,
            facts.environmentZoneConfigured,
            facts.spawnPointAvailable,
            facts.spawnPoint,
            facts.lightingKeyDirection,
            facts.lightingKeyIntensity,
            facts.lightingColor,
            facts.lightingAmbientFactor);
        profile.addCreatureRuntimeInfo("Guard", true);
        if (mode != "no-player")
            profile.addCreatureRuntimeInfo("Guide", false);
    }
    script::Value count;
    if (!session.call("spawn_from_profile", {mode == "physics", mode == "paused"}, count)
        || !count.is<int>()) {
        std::fprintf(stderr, "ARP-COMPONENT-PROFILE %s\n", session.diagnostic().c_str());
        return 1;
    }
    const auto* guide = level.findObjectByName("Guide");
    if (!guide || count.cast<int>() != static_cast<int>(level.objects().size())) {
        std::fputs("ARP-PROFILE-OBJECTS\n", stderr);
        return 1;
    }
    const auto point = guide->world_transform().translation;
    if (mode == "zone") {
        script::Value seed;
        if (!session.call("level_seed", {}, seed) || !seed.is<int>()) {
            std::fprintf(stderr, "ARP-PROFILE-SEED %s\n", session.diagnostic().c_str());
            return 1;
        }
        std::printf("ARP-PROFILE-ZONE seed=%d\n", seed.cast<int>());
    }
    std::printf("ARP-COMPONENT-PROFILE created=%d guard=%d spawn=%g,%g,%g\n",
        count.cast<int>(),
        level.findObjectByName("Guard") != nullptr,
        point.x,
        point.y,
        point.z);
    return 0;
}

int cameraHistory(scene::Scene& level, script::ScriptSession& session, std::string_view mode)
{
    auto& view = level.createObject("View");
    auto& focus = level.createObject("Focus");
    if (mode != "missing")
        view.addComponent<scene::CameraTemporalComponent>();
    view.set_local_xy(2, 4);
    focus.set_local_xy(2, 0);
    script::Value result;
    const auto& camera = view.nativeReflectionObject();
    if (!session.call("save_camera",
            {camera,
                focus.nativeReflectionObject(),
                script::makeFloat(0.25),
                script::makeFloat(mode == "invalid" ? 0.125 : 100.0)},
            result)) {
        std::fprintf(stderr, "ARP-COMPONENT-SAVE %s\n", session.diagnostic().c_str());
        return 1;
    }
    if (mode == "move")
        view.set_local_xy(5, 4);
    if (mode == "pan")
        focus.set_local_xy(2, 1);
    if (!session.call("read_camera",
            {camera,
                focus.nativeReflectionObject(),
                mode == "cut",
                script::makeFloat(mode == "resize" ? 2.0 : 1.5),
                mode == "paused"},
            result)
        || !result.is<core::pmr::String>()) {
        std::fprintf(stderr, "ARP-COMPONENT-READ-CAMERA %s\n", session.diagnostic().c_str());
        return 1;
    }
    const auto* history = view.getComponent<scene::CameraTemporalComponent>();
    if (!history) {
        std::fputs("ARP-CAMERA-MISSING\n", stderr);
        return 1;
    }
    std::printf("ARP-COMPONENT-HISTORY state=%s valid=%d previous=%g current=%g\n",
        result.cast<const core::pmr::String&>().c_str(),
        history->poseValid(),
        history->previousPosition().x,
        view.world_transform().translation.x);
    return 0;
}

int hierarchy(scene::Scene& level, script::ScriptComponentModule& module, std::string_view mode)
{
    auto& session = module.session();
    script::Value result;
    const auto failed = [&]() {
        std::fprintf(stderr, "ARP-COMPONENT-HIERARCHY %s\n", session.diagnostic().c_str());
        return 1;
    };
    if (!session.call("setup_sign", {}, result))
        return failed();
    auto* sign = level.findObjectByName("Sign");
    if (!sign || module.liveInstances() != 1) {
        std::fputs("ARP-HIERARCHY-SIGN\n", stderr);
        return 1;
    }
    const auto id = sign->id();
    float world[4]{}, local = 0;
    for (unsigned frame = 0; frame < 4; ++frame) {
        if (frame == 1
            && !session.call("transfer_sign", {mode == "world", mode == "cycle"}, result))
            return failed();
        if (frame >= 2 && !session.call("move_lift", {frame == 3}, result))
            return failed();
        const auto updated = level.update({0.25f, frame, 4, 5});
        sign = level.findObject(id);
        if (!updated.ok() || !sign) {
            std::fprintf(stderr, "ARP-HIERARCHY-UPDATE %s\n", updated.diagnostic().message.c_str());
            return 1;
        }
        world[frame] = sign->world_transform().translation.x;
        if (frame == 1) {
            if (sign->parent_object() != level.findObjectByName("Lift")) {
                std::fputs("ARP-HIERARCHY-PARENT\n", stderr);
                return 1;
            }
            local = sign->local_transform().translation.x;
        }
    }
    if (!session.call("history", {}, result) || !result.is<core::pmr::String>())
        return failed();
    std::printf("ARP-COMPONENT-HIERARCHY world=%g,%g,%g,%g local=%g trace=%s\n",
        world[0],
        world[1],
        world[2],
        world[3],
        local,
        result.cast<const core::pmr::String&>().c_str());
    return 0;
}

int messages(scene::Scene& level, script::ScriptComponentModule& module, int amount)
{
    level.configureEventCapacity(1);
    const auto sender = level.createObject("Sender").id();
    const auto receiver = level.createObject("Receiver").id();
    const scene::SceneUpdateOptions step{0.25f, 0, 8, 8};
    if (level.findObject(sender)->add_component("Mailbox").is_undefined()
        || level.findObject(receiver)->add_component("Mailbox").is_undefined()
        || !level.update(step).ok() || module.liveInstances() != 2) {
        std::fputs("ARP-COMPONENT-MAILBOX\n", stderr);
        return 1;
    }
    const auto dispatch = [&]() {
        const auto result = level.dispatchEvents(step);
        if (!result.ok())
            std::fprintf(
                stderr, "ARP-COMPONENT-DISPATCH %s\n", result.diagnostic().message.c_str());
        return result.ok();
    };
    const auto points = [&](scene::GameObjectId id, int& value) {
        auto* object = level.findObject(id);
        script::Value result;
        if (!object
            || !module.session().call("points_for", {object->nativeReflectionObject()}, result)
            || !result.is<int>()) {
            std::fprintf(stderr, "ARP-COMPONENT-READ %s\n", module.diagnostic().c_str());
            return false;
        }
        value = result.cast<int>();
        return true;
    };

    // The handler queues its reply into the next batch, not the one being dispatched.
    if (!level.queueEvent({sender, "forward", script::makeInt(amount)})) {
        std::fputs("ARP-COMPONENT-QUEUE\n", stderr);
        return 1;
    }
    int pending, delivered, source, replacement;
    if (!dispatch() || !points(receiver, pending) || !dispatch() || !points(receiver, delivered)
        || !points(sender, source))
        return 1;

    // A queued target is an object ID, not a lookup by name at delivery time.
    if (!level.queueEvent({receiver, "credit", script::makeInt(amount)})
        || !level.destroyObject(receiver).ok() || module.liveInstances() != 1) {
        std::fputs("ARP-COMPONENT-RETIRE\n", stderr);
        return 1;
    }
    auto& next = level.createObject("Receiver");
    const auto fresh = next.id();
    if (fresh == receiver || next.add_component("Mailbox").is_undefined()
        || !level.update({0.25f, 1, 8, 8}).ok()) {
        std::fputs("ARP-COMPONENT-REPLACE\n", stderr);
        return 1;
    }
    if (!dispatch() || !points(fresh, replacement))
        return 1;
    if (level.queueEvent({receiver, "credit", script::makeInt(amount)})
        || !level.destroyObject(fresh).ok() || !level.destroyObject(sender).ok()
        || module.liveInstances() != 0) {
        std::fputs("ARP-COMPONENT-STALE\n", stderr);
        return 1;
    }
    std::printf("ARP-COMPONENT-EVENTS first=%d second=%d sender=%d replacement=%d live=%u\n",
        pending,
        delivered,
        source,
        replacement,
        module.liveInstances());
    return 0;
}
} // namespace

int main(int argc, char** argv)
{
    using namespace arp;
    const bool events = argc == 3 && std::string_view(argv[1]) == "--events";
    const bool transfer = argc > 1 && std::string_view(argv[1]) == "--hierarchy";
    const bool motion = argc > 1 && std::string_view(argv[1]) == "--motion";
    const bool visit = argc > 1 && std::string_view(argv[1]) == "--scenes";
    const bool identity = argc > 1 && std::string_view(argv[1]) == "--identity";
    const bool pose = argc > 1 && std::string_view(argv[1]) == "--pose";
    const bool diagnose = argc > 1 && std::string_view(argv[1]) == "--diagnose";
    const bool profile = argc > 1 && std::string_view(argv[1]) == "--world";
    const bool camera = argc > 1 && std::string_view(argv[1]) == "--history";
    const bool drive = argc > 1 && std::string_view(argv[1]) == "--drive";
    const std::string_view mode = argc == 3 ? argv[2] : "";
    const bool rail =
        mode == "ride" || mode == "ride-local" || mode == "empty" || mode == "outside";
    int amount = 0;
    if (drive) {
        if (mode != "right" && mode != "left" && mode != "focus" && mode != "wrong-map"
            && mode != "window") {
            std::fputs(
                "ARP-COMPONENT-ARGS expected --drive right|left|focus|wrong-map|window\n", stderr);
            return 2;
        }
    } else if (profile) {
        if (mode != "local" && mode != "server" && mode != "missing" && mode != "no-spawn"
            && mode != "no-player" && mode != "zone" && mode != "physics" && mode != "shadows"
            && mode != "prototype" && mode != "baseline" && mode != "direction" && mode != "energy"
            && mode != "color" && mode != "paused") {
            std::fputs(
                "ARP-COMPONENT-ARGS expected --world local|server|missing|no-spawn|no-player|zone|"
                "physics|shadows|prototype|baseline|direction|energy|color|paused\n",
                stderr);
            return 2;
        }
    } else if (camera) {
        if (mode != "still" && mode != "move" && mode != "pan" && mode != "cut" && mode != "resize"
            && mode != "missing" && mode != "invalid" && mode != "paused") {
            std::fputs(
                "ARP-COMPONENT-ARGS expected --history still|move|pan|cut|resize|missing|invalid|paused\n",
                stderr);
            return 2;
        }
    } else if (diagnose) {
        if (mode != "valid" && mode != "invalid") {
            std::fputs("ARP-COMPONENT-ARGS expected --diagnose valid|invalid\n", stderr);
            return 2;
        }
    } else if (pose) {
        if (mode != "local" && mode != "world" && mode != "wrong-space" && !rail) {
            std::fputs(
                "ARP-COMPONENT-ARGS expected --pose local|world|wrong-space|ride|ride-local|empty|outside\n",
                stderr);
            return 2;
        }
    } else if (identity) {
        if (mode != "scene" && mode != "self" && mode != "stale") {
            std::fputs("ARP-COMPONENT-ARGS expected --identity scene|self|stale\n", stderr);
            return 2;
        }
    } else if (visit) {
        if (mode != "roundtrip" && mode != "cancel" && mode != "missing") {
            std::fputs("ARP-COMPONENT-ARGS expected --scenes roundtrip|cancel|missing\n", stderr);
            return 2;
        }
    } else if (motion) {
        if (mode != "replace" && mode != "transform" && mode != "behavior" && mode != "pose-only") {
            std::fputs(
                "ARP-COMPONENT-ARGS expected --motion replace|behavior|pose-only|transform\n",
                stderr);
            return 2;
        }
    } else if (transfer) {
        if (mode != "local" && mode != "world" && mode != "cycle") {
            std::fputs("ARP-COMPONENT-ARGS expected --hierarchy local|world|cycle\n", stderr);
            return 2;
        }
    } else if (argc != 1) {
        const std::string_view input = events ? argv[2] : "";
        const auto end = input.data() + input.size();
        const auto parsed = std::from_chars(input.data(), end, amount);
        if (parsed.ec != std::errc{} || parsed.ptr != end) {
            std::fputs(
                "ARP-COMPONENT-ARGS expected --events, --hierarchy, --motion, --scenes, --identity, --pose, --diagnose, --world, --history or --drive\n",
                stderr);
            return 2;
        }
    }
    // PlayerInputComponent borrows the input system until scene destruction.
    std::optional<input::InputSystem> controls;
    scene::MainSceneRegistry scenes;
    scene::Scene level("Component demo");
    script::ScriptPluginRuntimeScope scope;
    if (!scene::ScriptWorldBindings::installWithCore(scope, level, scenes)) {
        std::fputs("ARP-COMPONENT-BINDINGS\n", stderr);
        return 1;
    }

    script::AotExecutionBudgetV5 budget;
    budget.instructionLimit = 100000;
    budget.recursionLimit = 64;
    budget.maxContainerValues = 1024;
    budget.maxCallArguments = 16;
    budget.maxFrameValues = 1024;
    budget.maxMemoryBytes = 16 * 1024 * 1024;
    budget.maxContinuationFrames = 64;
    script::ScriptComponentModule module;
    if (!module.load(gameScript,
            "logic",
            "9139b0b9-305e-4c75-b236-6c3f67d1eaf3",
            1,
            scope.modules(),
            {"arp_scene", "arp_core"},
            budget,
            events || visit ? 2 : 1)
        || !module.bind(level)) {
        std::fprintf(stderr, "ARP-COMPONENT-MODULE %s\n", module.diagnostic().c_str());
        return 1;
    }
    if (drive)
        return drivePlayer(level, controls, mode);
    if (profile)
        return runtimeProfile(level, module.session(), mode);
    if (camera)
        return cameraHistory(level, module.session(), mode);
    if (visit)
        return visitScene(scenes, level, module, mode);
    if (events)
        return messages(level, module, amount);
    if (transfer)
        return hierarchy(level, module, mode);
    if (pose) {
        script::Value result;
        if (!module.session().call(
                "setup_pose", {mode != "local" && !rail, mode == "wrong-space"}, result)
            || !result.is<scene::Transform>()) {
            std::fprintf(stderr, "ARP-COMPONENT-POSE %s\n", module.session().diagnostic().c_str());
            return 1;
        }
        const auto* marker = level.findObjectByName("Marker");
        if (!marker) {
            std::fputs("ARP-POSE-MISSING\n", stderr);
            return 1;
        }
        if (rail) {
            const core::Vec3 cursor{0, mode == "outside" ? 5.f : 2.f, 1};
            const auto roll = core::Quat::fromYawPitchRoll(0, 0, 90);
            if (!module.session().call("slide_platform",
                    {script::Value(cursor),
                        script::makeFloat(1.5707963267948966),
                        script::makeFloat(mode == "empty" ? 0.0 : 4.0),
                        script::Value(roll)},
                    result)) {
                std::fprintf(stderr, "ARP-RAIL-SLIDE %s\n", module.session().diagnostic().c_str());
                return 1;
            }
            const auto* platform = level.findObjectByName("Platform");
            if (!platform || marker->parentId() != platform->id())
                return 1;
            const auto parent = platform->world_transform();
            const auto offset = marker->local_transform().translation;
            const bool local = mode == "ride-local";
            if (!module.session().call("rail_point",
                    {script::Value(core::Mat4::translation(parent.translation)),
                        script::Value(core::Mat4::rotation(parent.rotation)),
                        script::Value(offset),
                        local},
                    result)
                || !result.is<core::Vec3>()) {
                std::fprintf(stderr, "ARP-RAIL-POINT %s\n", module.session().diagnostic().c_str());
                return 1;
            }
            const auto point = result.cast<core::Vec3>();
            const auto actual = local ? offset : marker->world_transform().translation;
            if (!(core::length(point - actual) <= 1e-5f)) {
                std::fputs("ARP-RAIL-SPACE\n", stderr);
                return 1;
            }
            std::printf("{\"point\":[%.9g,%.9g,%.9g]}\n", point.x, point.y, point.z);
            return 0;
        }
        const auto& target = result.cast<const scene::Transform&>();
        const auto actual = marker->world_transform();
        constexpr float tolerance = 1e-5f;
        if (!(core::length(actual.translation - target.translation) <= tolerance
                && std::abs(1.0f - std::abs(core::dot(actual.rotation, target.rotation)))
                    <= tolerance)) {
            std::fprintf(stderr,
                "ARP-POSE-SPACE expectedX=%g actualX=%g\n",
                target.translation.x,
                actual.translation.x);
            return 1;
        }
        std::printf("ARP-COMPONENT-POSE localZ=%g worldX=%g\n",
            marker->local_transform().translation.z,
            actual.translation.x);
        return 0;
    }
    if (identity) {
        script::Value points;
        if (!module.session().call("replace_token", {mode == "self", mode == "stale"}, points)) {
            std::fprintf(
                stderr, "ARP-COMPONENT-IDENTITY %s\n", module.session().diagnostic().c_str());
            return 1;
        }
        auto* replacement = level.findObjectByName("Collected");
        if (!points.is<int>() || !replacement || level.objects().size() != 1
            || module.liveInstances() != 1 || level.component_count() != 2
            || !level.destroyObject(replacement->id()).ok()
            || !level.removeComponent(level.component_at(1)->id()) || module.liveInstances()) {
            std::fputs("ARP-IDENTITY-CLEANUP\n", stderr);
            return 1;
        }
        std::printf("ARP-COMPONENT-IDENTITY points=%d live=0\n", points.cast<int>());
        return 0;
    }
    auto& actor = level.createObject("Actor");
    if (diagnose) {
        auto* behavior = actor.create_component("RoundLimit");
        if (!behavior) {
            std::fputs("ARP-ROUND-ATTACH\n", stderr);
            return 1;
        }
        const auto receiver = behavior->nativeReflectionObject();
        script::Value state;
        auto& session = module.session();
        if (!session.call(
                "prepare_round", {receiver, script::makeInt(mode == "valid" ? 30 : 0)}, state)) {
            std::fprintf(stderr, "ARP-ROUND-SETUP %s\n", session.diagnostic().c_str());
            return 1;
        }
        const auto round = level.update({0.25f, 0, 2, 3});
        // Preserve the scene result: another script call replaces the session diagnostic.
        if (!session.call("fault_state", {receiver}, state) || !state.is<core::pmr::String>()) {
            std::fprintf(stderr, "ARP-ROUND-INSPECT %s\n", session.diagnostic().c_str());
            return 1;
        }
        const auto& hook = state.cast<const core::pmr::String&>();
        if (!round.ok()) {
            std::fprintf(stderr,
                "ARP-ROUND-FAILED hook=%s %s\n",
                hook.c_str(),
                round.diagnostic().message.c_str());
            return 1;
        }
        std::printf("ARP-COMPONENT-ROUND state=%s\n", hook.c_str());
        return 0;
    }
    const auto id = actor.id();
    if (!motion && (actor.add_component("Drift").is_undefined() || module.liveInstances() != 1)) {
        std::fprintf(stderr, "ARP-COMPONENT-ATTACH %s\n", module.diagnostic().c_str());
        return 1;
    }

    // Observe scene dispatch, not direct calls to the script's hooks.
    float positions[4]{};
    scene::ComponentId first;
    script::Value result;
    for (int frame = 0; frame < (motion ? 4 : 3); ++frame) {
        auto* object = level.findObject(id);
        if (!object)
            return 1;
        if (motion) {
            if ((frame == 1 || frame == 2) && (mode == "behavior" || mode == "pose-only")) {
                auto* behavior = object->getComponent<scene::ScriptBehaviorComponent>();
                if (!behavior
                    || !module.session().call("toggle_motion",
                        {object->nativeReflectionObject(),
                            behavior->nativeReflectionObject(),
                            mode == "pose-only",
                            frame == 2},
                        result)) {
                    std::fprintf(stderr, "ARP-COMPONENT-TOGGLE %s\n", module.diagnostic().c_str());
                    return 1;
                }
            } else if (!module.session().call("motion_frame",
                           {object->nativeReflectionObject(), frame, mode == "transform"},
                           result)) {
                std::fprintf(stderr, "ARP-COMPONENT-MOTION %s\n", module.diagnostic().c_str());
                return 1;
            }
            object = level.findObject(id);
            if (!object || !object->active() || object->component_count() != 2
                || module.liveInstances() != 1) {
                std::fputs("ARP-COMPONENT-LAYOUT\n", stderr);
                return 1;
            }
            const auto current = object->component_at(1)->id();
            if (frame == 0)
                first = current;
            // A delayed removal addressed to the old ID must not remove its replacement.
            if ((frame < 3) != (current == first)
                || (frame == 3 && object->removeComponent(first))) {
                std::fputs("ARP-COMPONENT-IDENTITY\n", stderr);
                return 1;
            }
        } else {
            object->setActive(frame != 1);
        }
        const scene::SceneUpdateOptions step{0.25f, unsigned(frame), 8, 8};
        const auto fixed = level.fixedUpdate(step);
        if (!fixed.ok()) {
            std::fprintf(stderr, "ARP-COMPONENT-FIXED %s\n", fixed.diagnostic().message.c_str());
            return 1;
        }
        const auto update = level.update(step);
        object = level.findObject(id);
        if (!update.ok() || !object) {
            std::fprintf(stderr, "ARP-COMPONENT-UPDATE %s\n", update.diagnostic().message.c_str());
            return 1;
        }
        positions[frame] = object->world_transform().translation.x;
    }
    if (!level.destroyObject(id).ok() || level.findObject(id) || module.liveInstances() != 0) {
        std::fputs("ARP-COMPONENT-DESTROY\n", stderr);
        return 1;
    }
    if (!module.session().call("history", {}, result) || !result.is<core::pmr::String>()) {
        std::fprintf(stderr, "ARP-COMPONENT-HISTORY %s\n", module.diagnostic().c_str());
        return 1;
    }
    std::printf(
        "ARP-GAME-READY component positions=%g,%g,%g", positions[0], positions[1], positions[2]);
    if (motion)
        std::printf(",%g", positions[3]);
    std::printf(
        " live=%u\n%s\n", module.liveInstances(), result.cast<const core::pmr::String&>().c_str());
    return 0;
}
