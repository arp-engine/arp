#include "input/input.h"
#include "physics/2d/physics_world_2d.h"
#include "platform/input_bridge.h"
#include "scene/scene.h"
#include "ui/ui.h"

#include <cmath>
#include <cstdio>
#include <limits>
#include <string_view>

namespace {
using namespace arp;
using namespace input;

// Each line from the verification process advances one frame. All input comes
// from the window queue, not from the synchronization pipe.
const char* windowProbe()
{
    platform::WindowSystem windows;
    if (!windows.initialize().success)
        return "ARP-INPUT-PLATFORM";
    auto window = windows.createWindow({"ARP Controls Probe", 320, 180, true, false});
    if (!window.valid() || !window.hidden())
        return "ARP-INPUT-WINDOW";
    InputSystem input({1, window.id()});
    InputActionMap map("pilot");
    if (!map.bindButton("right", InputBinding::key(InputKey::D)).ok()
        || !input.registerActionMap(std::move(map)).ok()
        || !input.bindPlayerActionMap(0, "pilot").ok()
        || !input.rebindAction("pilot", "right", InputBinding::key(InputKey::ArrowRight)).ok())
        return "ARP-INPUT-MAP";
    platform::WindowEventBatch batch;
    windows.pumpEvents(batch);
    std::puts("{\"ready\":true}");
    std::fflush(stdout);
    while (std::getchar() == '\n') {
        batch.clear();
        windows.pumpEvents(batch);
        InputFrame frame;
        const auto stats = platform::applyWindowInputToInputFrame(batch, frame);
        if (!input.beginFrame(frame).ok())
            return "ARP-INPUT-WINDOW-FRAME";
        const auto state = input.actionState(0);
        bool gained = false;
        for (const auto& event : batch.windowEvents)
            if (event.windowId == window.id()
                && event.type == platform::WindowEventType::FocusGained)
                gained = true;
        std::printf(
            "{\"pressed\":%d,\"held\":%d,\"released\":%d,\"cancelled\":%zu,\"focusGained\":%d}\n",
            state.pressed("right"),
            state.held("right"),
            state.released("right"),
            static_cast<std::size_t>(stats.forwardedLifecycleEvents),
            gained);
        std::fflush(stdout);
    }
    return nullptr;
}

const char* devices()
{
    platform::WindowSystem windows;
    if (!windows.initialize().success)
        return "ARP-INPUT-PLATFORM";
    auto window = windows.createWindow({"ARP Input Probe", 320, 180, true, false});
    if (!window.valid() || !window.hidden())
        return "ARP-INPUT-WINDOW";
    const auto capacity = window.enableTouchInput();
    platform::WindowEventBatch batch;
    windows.pumpEvents(batch);
    InputFrame frame;
    platform::applyWindowInputToInputFrame(batch, frame);
    constexpr uint32_t slots = 4;
    InputSystem input({1, window.id(), slots, capacity});
    unsigned connected = 0;
    for (uint32_t slot = 0; slot < slots; ++slot) {
        GamepadSample sample;
        if (!platform::readGamepad(slot, sample).ok())
            return "INPUT-XINPUT-READ";
        auto event = InputEvent::gamepad(slot, sample);
        event.windowId = window.id();
        frame.add(event);
        connected += sample.connected;
    }
    GamepadSample outside;
    if (platform::readGamepad(slots, outside).ok() || !input.beginFrame(frame).ok())
        return "ARP-INPUT-DEVICE-CONTRACT";
    std::printf("{\"window\":true,\"slots\":%u,\"connected\":%u,\"touchCapacity\":%u}\n",
        slots,
        connected,
        capacity);
    return nullptr;
}

// The receiver knows scene events, not UI focus, device keys or action bindings.
class RoundInput final : public scene::Component {
public:
    void onEvent(const scene::SceneEvent& event) override
    {
        if (event.name == "Begin")
            ++starts;
    }

    unsigned starts = 0;
};

const char* routeClick(InputSystem& input, std::string_view mode)
{
    ui::CanvasDesc canvas;
    canvas.viewport = ui::UiViewport::explicitPixels(320, 180);
    canvas.safeArea = ui::UiSafeArea::none();
    canvas.scalePolicy = ui::UiScalePolicy::fixed(1);
    canvas.maxWidgetCount = 2;
    ui::Runtime uiRuntime("controls", canvas);
    ui::ControlDesc button;
    button.type = button.widget.controlType = ui::UiControlType::Button;
    button.widget.localRect = ui::LayoutRect::fromOriginSize(0, 0, 80, 24);
    button.widget.acceptsFocus = true;
    if (!uiRuntime.createControl(std::move(button), uiRuntime.rootId()).ok())
        return "ARP-INPUT-CONTROL";
    scene::Scene level("Controls");
    level.configureEventCapacity(1);
    auto& round = level.createObject("Round");
    if (!level.reparent(round.id(), level.rootId()).ok())
        return "ARP-INPUT-SCENE-PARENT";
    auto& receiver = round.addComponent<RoundInput>();
    // Root and Round each have a transform, plus the event receiver.
    scene::SceneUpdateOptions tick{0, 0, 2, 3, 0};
    if (!level.update(tick).ok())
        return "ARP-INPUT-SCENE-UPDATE";
    InputFrame click;
    click.add(InputEvent::pointerMoved(10, 10));
    click.add(InputEvent::mouseButtonPressed(InputMouseButton::Left));
    click.add(InputEvent::mouseButtonReleased(InputMouseButton::Left));
    const auto route = uiRuntime.dispatchFrame(click, {0, 3});
    if (!route.ok() || route.eventConsumption.size() != 3
        || !route.eventConsumption[1].pointerConsumed()
        || !input.beginFrame(click, route.eventConsumption).ok() || input.pointer().primaryPressed
        || input.pointer().primaryReleased || input.pointer().primaryHeld)
        return "ARP-INPUT-LEAK";
    const auto routeKeys = [&](const InputFrame& frame, bool focused) -> const char* {
        const auto keys = uiRuntime.dispatchFrame(frame, {0, 2});
        if (!keys.ok() || keys.eventConsumption.size() != frame.events().size()
            || (!keys.eventConsumption.empty()
                && keys.eventConsumption.front().keyboardConsumed() != focused)
            || !input.beginFrame(frame, keys.eventConsumption).ok())
            return "ARP-INPUT-KEY-ROUTE";
        if (input.actionState(0).pressed("start") && !level.queueEvent({round.id(), "Begin", {}}))
            return "ARP-INPUT-SCENE-QUEUE";
        ++tick.frameIndex;
        return level.dispatchEvents(tick).ok() ? nullptr : "ARP-INPUT-SCENE-DISPATCH";
    };

    InputFrame confirm;
    confirm.add(InputEvent::keyPressed(InputKey::Enter));
    confirm.add(InputEvent::keyReleased(InputKey::Enter));
    if (const auto* error = routeKeys(confirm, true))
        return error;
    const auto menuStarts = receiver.starts;
    if (menuStarts || input.actionState(0).pressed("start") || input.actionState(0).held("start"))
        return "ARP-INPUT-KEY-LEAK";
    if (!uiRuntime.cancelInput().ok())
        return "ARP-INPUT-CANCEL";
    if (mode == "--route-full" && !level.queueEvent({round.id(), "Ready", {}}))
        return "ARP-INPUT-SCENE-SETUP";
    InputFrame down;
    down.add(InputEvent::keyPressed(InputKey::Enter));
    if (const auto* error = routeKeys(down, false))
        return error;
    const auto downStarts = receiver.starts;
    if (downStarts != 1 || !input.actionState(0).pressed("start"))
        return "ARP-INPUT-KEY-RESUME";
    if (const auto* error = routeKeys({}, false))
        return error;
    const auto heldStarts = receiver.starts;
    if (heldStarts != downStarts || !input.actionState(0).held("start"))
        return "ARP-INPUT-KEY-REPEAT";
    InputFrame up;
    up.add(InputEvent::keyReleased(InputKey::Enter));
    if (const auto* error = routeKeys(up, false))
        return error;
    if (receiver.starts != heldStarts || !input.actionState(0).released("start"))
        return "ARP-INPUT-KEY-RELEASE";
    if (mode == "--route" || mode == "--route-full")
        std::printf("{\"menu\":%u,\"down\":%u,\"held\":%u,\"up\":%u}\n",
            menuStarts,
            downStarts,
            heldStarts,
            receiver.starts);
    return nullptr;
}

const char* replay(std::string_view mode)
{
    InputSystem input({1, 0, 1, 2});
    InputActionMap map("pilot");
    if (!map.bindAxis1D("walk", InputBinding::axis1D(InputKey::A, InputKey::D)).ok()
        || !map.bindButton("start", InputBinding::key(InputKey::Enter)).ok()
        || !map.bindButton("confirm", InputBinding::gamepadButton(0, GamepadButton::South)).ok()
        || !map.bindAxis1D("stick", InputBinding::gamepadAxis(0, GamepadAxis::LeftX)).ok()
        || !input.registerActionMap(std::move(map)).ok()
        || !input.bindPlayerActionMap(0, "pilot").ok())
        return "ARP-INPUT-MAP";
    if (mode == "--route" || mode == "--route-full")
        return routeClick(input, mode);
    InputFrame original;
    original.add(InputEvent::keyPressed(InputKey::D));
    if (!input.beginFrame(original).ok() || input.actionState(0).axis("walk") != 1)
        return "ARP-INPUT-KEY";
    const auto wrong = input.rebindAction("pilot", "walk", InputBinding::key(InputKey::Space));
    if (wrong.ok() || wrong.diagnostic().message != "INPUT-BINDING-KIND"
        || !input.beginFrame({}).ok() || input.actionState(0).axis("walk") != 1)
        return "ARP-INPUT-REBIND-ROLLBACK";
    if (mode == "--bad-binding")
        return "INPUT-BINDING-KIND";
    if (!input
            .rebindAction(
                "pilot", "walk", InputBinding::axis1D(InputKey::ArrowLeft, InputKey::ArrowRight))
            .ok()
        || !input.beginFrame({}).ok() || input.actionState(0).axis("walk") != 0)
        return "ARP-INPUT-REBIND";
    if (const auto* error = routeClick(input, mode))
        return error;
    InputFrame frame;
    frame.add(InputEvent::keyPressed(InputKey::ArrowRight));
    GamepadSample sample;
    sample.connected = true;
    sample.buttons[static_cast<size_t>(GamepadButton::South)] = true;
    sample.axes[static_cast<size_t>(GamepadAxis::LeftX)] = -0.5f;
    frame.add(InputEvent::gamepad(0, sample));
    platform::WindowEventBatch batch;
    for (uint32_t id : {17u, 23u}) {
        platform::WindowInputEvent event;
        event.kind = platform::WindowInputEvent::Kind::TouchBegin;
        event.contactId = id;
        event.hasPosition = true;
        event.x = static_cast<float>(id);
        event.y = 20;
        batch.inputEvents.push_back(event);
    }
    if (platform::applyWindowInputToInputFrame(batch, frame).forwardedEvents != 2)
        return "ARP-INPUT-BRIDGE";
    core::pmr::Vector<InputConsumption> consumed(frame.events().size());
    consumed.back().consumePointer();
    if (mode == "--bad-routing")
        consumed.pop_back();
    const auto accepted = input.beginFrame(frame, consumed);
    if (!accepted.ok())
        return accepted.diagnostic().code == InputDiagnosticCode::InvalidEventConsumption
            ? "INPUT-CONSUMPTION-COUNT-MISMATCH"
            : "ARP-INPUT-FRAME";
    const auto actions = input.actionState(0);
    if (!input.gamepadConnected(0) || !actions.pressed("confirm") || !actions.held("confirm")
        || actions.axis("stick") != -0.5f || actions.axis("walk") != 1
        || input.touches().size() != 1 || input.touches()[0].id != 17)
        return "ARP-INPUT-STATE";

    physics2d::WorldConfig config{{0, 0}, 32, 32, 8, 32, 64, 32, 16, 4, 1.f / 60};
    physics2d::PhysicsWorld2D world(config);
    physics2d::BodyDesc actor;
    actor.type = physics2d::BodyType::Dynamic;
    const auto body = world.createBody(actor);
    physics2d::ShapeDesc shape;
    shape.radius = 0.25f;
    physics2d::BodyState state;
    constexpr float speed = 6;
    if (!body || !world.createCollider(body, shape)
        || !world.setVelocity(body, {speed * actions.axis("walk"), speed * actions.axis("stick")})
        || !world.step() || !world.state(body, state) || state.position.x <= 0
        || state.position.y >= 0)
        return "ARP-INPUT-PHYSICS";

    InputFrame invalid;
    invalid.add(InputEvent::touch(17, TouchPhase::End, 0, 0));
    auto bad = sample;
    bad.axes[0] = std::numeric_limits<float>::quiet_NaN();
    invalid.add(InputEvent::gamepad(0, bad));
    auto rejection = input.beginFrame(invalid);
    if (rejection.ok() || rejection.diagnostic().message != "INPUT-GAMEPAD-AXIS"
        || input.touches().size() != 1 || !input.actionState(0).pressed("confirm"))
        return "ARP-INPUT-ROLLBACK";
    if (mode == "--bad-axis")
        return "INPUT-GAMEPAD-AXIS";
    InputFrame overflow;
    overflow.add(InputEvent::touch(31, TouchPhase::Begin, 0, 0));
    rejection = input.beginFrame(overflow);
    if (rejection.ok() || rejection.diagnostic().message != "INPUT-TOUCH-CAPACITY")
        return "ARP-INPUT-CAPACITY";
    if (mode == "--bad-touch")
        return "INPUT-TOUCH-CAPACITY";

    InputFrame move;
    move.add(InputEvent::touch(17, TouchPhase::Move, 32, 20));
    move.add(InputEvent::touch(23, TouchPhase::Move, 42, 20));
    move.add(InputEvent::gamepad(0, sample));
    if (!input.beginFrame(move).ok() || input.touches().size() != 1 || input.touches()[0].x != 32
        || input.actionState(0).pressed("confirm") || !input.actionState(0).held("confirm"))
        return "ARP-INPUT-HOLD";
    InputFrame released;
    released.add(InputEvent::gamepad(0, {}));
    released.add(InputEvent::touch(17, TouchPhase::Cancel, 32, 20));
    released.add(InputEvent::touch(23, TouchPhase::End, 42, 20));
    if (!input.beginFrame(released).ok() || input.gamepadConnected(0) || !input.touches().empty()
        || !input.actionState(0).released("confirm") || input.actionState(0).axis("stick") != 0)
        return "ARP-INPUT-DISCONNECT";
    InputFrame duplicate;
    duplicate.add(InputEvent::touch(17, TouchPhase::Begin, 0, 0));
    duplicate.add(InputEvent::touch(17, TouchPhase::Begin, 0, 0));
    rejection = input.beginFrame(duplicate);
    if (rejection.ok() || rejection.diagnostic().message != "INPUT-TOUCH-SEQUENCE"
        || !input.touches().empty())
        return "ARP-INPUT-DUPLICATE";
    InputFrame captured;
    captured.add(InputEvent::gamepad(0, sample));
    InputConsumption menu;
    menu.consumeGamepad();
    if (!input.beginFrame(captured, {menu}).ok() || input.actionState(0).pressed("confirm")
        || input.actionState(0).axis("stick") != 0 || !input.beginFrame(captured).ok()
        || input.actionState(0).held("confirm") || !input.beginFrame({}).ok())
        return "ARP-INPUT-CAPTURE";
    InputFrame neutral;
    neutral.add(InputEvent::gamepad(0, {}));
    if (!input.beginFrame(neutral).ok())
        return "ARP-INPUT-NEUTRAL";
    InputFrame reset;
    reset.add(InputEvent::gamepad(0, sample));
    reset.add(InputEvent::touch(17, TouchPhase::Begin, 0, 0));
    InputEvent lost;
    lost.kind = InputEventKind::FocusLost;
    reset.add(lost);
    if (!input.beginFrame(reset).ok() || !input.touches().empty() || input.gamepadConnected(0)
        || input.actionState(0).axis("walk") != 0 || input.actionState(0).held("confirm"))
        return "ARP-INPUT-FOCUS";
    std::printf("{\"walk\":%g,\"stick\":%g,\"x\":%g,\"y\":%g,\"uiConsumed\":true,"
                "\"contactsAfterCancel\":%zu,\"disconnected\":true}\n",
        actions.axis("walk"),
        actions.axis("stick"),
        state.position.x,
        state.position.y,
        input.touches().size());
    return nullptr;
}
} // namespace

int main(int argc, char** argv)
{
    const auto mode = argc == 2 ? std::string_view(argv[1]) : std::string_view{};
    if (mode != "--window-probe" && mode != "--devices" && mode != "--check"
        && mode != "--bad-binding" && mode != "--bad-axis" && mode != "--bad-touch"
        && mode != "--bad-routing" && mode != "--route" && mode != "--route-full") {
        std::fputs("ARP-INPUT-ARGS\n", stderr);
        return 2;
    }
    const auto* error = mode == "--window-probe" ? windowProbe()
        : mode == "--devices"                    ? devices()
                                                 : replay(mode);
    if (error) {
        std::fprintf(stderr, "%s\n", error);
        return 1;
    }
    return 0;
}
