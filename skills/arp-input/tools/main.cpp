#include "input/input.h"

#include <cstdio>
#include <string_view>

namespace {
namespace input = arp::input;
}

int wmain(int argc, wchar_t** argv)
{
    if (argc != 3) {
        std::fputs(
            "Usage: arp_input_preview <arrows|wasd> <press|hold|release|consumed|focus-lost>\n",
            stderr);
        return 2;
    }
    const std::wstring_view binding(argv[1]), step(argv[2]);
    const bool arrows = binding == L"arrows";
    if ((!arrows && binding != L"wasd")
        || (step != L"press" && step != L"hold" && step != L"release" && step != L"consumed"
            && step != L"focus-lost")) {
        std::fputs("ARP-INPUT-PREVIEW-ARGUMENT\n", stderr);
        return 2;
    }
    const auto left = arrows ? input::InputKey::ArrowLeft : input::InputKey::A;
    const auto right = arrows ? input::InputKey::ArrowRight : input::InputKey::D;
    input::InputActionMap map("player");
    input::InputSystem system({1u, 0u});
    if (!map.bindAxis1D("moveX", input::InputBinding::axis1D(left, right)).ok()
        || !map.bindButton("jump", input::InputBinding::key(input::InputKey::Space)).ok()
        || !system.registerActionMap(std::move(map)).ok()
        || !system.bindPlayerActionMap(0, "player").ok()) {
        std::fputs("ARP-INPUT-PREVIEW-BINDING\n", stderr);
        return 1;
    }
    input::InputFrame first;
    first.add(input::InputEvent::keyPressed(right));
    first.add(input::InputEvent::keyPressed(input::InputKey::Space));
    if (!system.beginFrame(first).ok())
        return 1;
    input::InputFrame next;
    if (step == L"release") {
        next.add(input::InputEvent::keyReleased(right));
        next.add(input::InputEvent::keyReleased(input::InputKey::Space));
    } else if (step == L"focus-lost") {
        input::InputEvent event;
        event.kind = input::InputEventKind::FocusLost;
        next.add(std::move(event));
    }
    if (step == L"consumed") {
        auto keyboard = input::InputConsumption::none();
        keyboard.consumeKeyboard();
        if (!system.applyConsumption(keyboard).ok())
            return 1;
    } else if (step != L"press" && !system.beginFrame(next).ok()) {
        return 1;
    }
    const auto state = system.actionState(0);
    if (!state.ok())
        return 1;
    std::printf("{\"moveX\":%.0f,\"pressed\":%s,\"held\":%s,\"released\":%s}\n",
        static_cast<double>(state.axis("moveX")),
        state.pressed("jump") ? "true" : "false",
        state.held("jump") ? "true" : "false",
        state.released("jump") ? "true" : "false");
    return 0;
}
