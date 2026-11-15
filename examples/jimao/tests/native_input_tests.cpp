#include "../native/source_input.h"

#include <cassert>
#include <cmath>
#include <cstring>

using namespace arp::jimao::native;

namespace {
void unit()
{
    SourceInput input;
    input.setGameplay(true);
    input.key("KeyW", true);
    input.key("KeyD", true);
    auto frame = input.update(1. / 60, 100);
    assert(std::abs(std::hypot(frame.strafe, frame.forward) - 1) < 1e-12);
    input.key("KeyR", true);
    assert(input.pressed(InputAction::Reload));
    input.endFrame();
    input.key("KeyR", true, true);
    assert(!input.pressed(InputAction::Reload));
    assert(input.mouseButton(0, true, 100));
    assert(!input.down(InputAction::Fire));
    input.pointerLock(true);
    assert(!input.mouseButton(0, true, 120));
    assert(input.down(InputAction::Fire));
    input.mouseMove(10, -5, 100, 100, 1280, 720);
    frame = input.update(1. / 60, 140);
    assert(std::abs(frame.lookX - .021) < 1e-12 && std::abs(frame.lookY + .0105) < 1e-12);
    input.endFrame();
    input.mouseMove(401, 0, 100, 100, 1280, 720);
    assert(input.update(1. / 60, 160).lookX == 0);
    input.setGameplay(false);
    assert(!input.down(InputAction::Fire));
    assert(!input.update(1. / 60, 180).forward);
    input.setGameplay(true);
    input.key("ShiftLeft", true);
    input.key("ShiftRight", true);
    input.key("ShiftLeft", false);
    assert(input.down(InputAction::Sprint));
    input.clear();
    assert(!input.pressed(InputAction::Reload) && !input.down(InputAction::Sprint));
    SourceInput drag;
    drag.setGameplay(true);
    drag.requestLock(1);
    drag.update(1. / 60, 1202);
    assert(drag.mode() == InputMode::Drag);
    assert(!drag.mouseButton(0, true, 1203));
    assert(drag.down(InputAction::Fire));
}

void smoke()
{
    SourceInput input;
    input.setGameplay(true);
    SourceGamepadSnapshot pad;
    pad.connected = pad.standard = true;
    pad.axes = {1, -1, .5, 0};
    pad.buttons[7] = 1;
    for (unsigned frame = 0; frame < 120; ++frame) {
        input.gamepad(pad);
        const auto& state = input.update(1. / 60, frame * 1000. / 60);
        assert(state.fire && state.gamepad);
        assert(std::hypot(state.strafe, state.forward) <= 1.000001);
        input.endFrame();
    }
    input.gamepad({});
    assert(!input.update(1. / 60, 2100).fire);
    input.useTouch(2200);
    input.touch(InputTouchPhase::Begin, 1, 100, 300, 1280);
    input.touch(InputTouchPhase::Move, 1, 100, 200, 1280);
    auto frame = input.update(1. / 60, 2216);
    assert(frame.touch && frame.sprint && std::abs(frame.forward - 1) < 1e-12);
    input.touchButton(InputAction::Ads, InputTouchPhase::Begin, 2, 1000, 400, 2216);
    assert(input.update(1. / 60, 2232).ads);
    input.touchButton(InputAction::Ads, InputTouchPhase::End, 2, 1000, 400, 2232);
    assert(input.update(1. / 60, 2248).ads);
    input.touch(InputTouchPhase::End, 1, 100, 200, 1280);
    assert(input.update(1. / 60, 2264).forward == 0);
}
} // namespace

int main(int argc, char** argv)
{
    if (argc > 1 && std::strcmp(argv[1], "--smoke") == 0)
        smoke();
    else
        unit();
    return 0;
}
