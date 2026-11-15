#include "source_input.h"

#include <algorithm>
#include <cmath>

namespace arp::jimao::native {
namespace {
struct Binding {
    std::string_view code;
    InputAction action;
};

constexpr Binding bindings[] = {{"KeyW", InputAction::Forward},
    {"KeyS", InputAction::Back},
    {"KeyA", InputAction::Left},
    {"KeyD", InputAction::Right},
    {"Space", InputAction::Jump},
    {"ShiftLeft", InputAction::Sprint},
    {"ShiftRight", InputAction::Sprint},
    {"KeyC", InputAction::Crouch},
    {"ControlLeft", InputAction::Crouch},
    {"ControlRight", InputAction::Crouch},
    {"KeyR", InputAction::Reload},
    {"KeyE", InputAction::Interact},
    {"KeyF", InputAction::Melee},
    {"KeyV", InputAction::Melee},
    {"Escape", InputAction::Pause},
    {"KeyP", InputAction::Pause},
    {"KeyQ", InputAction::Alt},
    {"Enter", InputAction::Fire},
    {"NumpadEnter", InputAction::Fire},
    {"ArrowLeft", InputAction::TurnLeft},
    {"ArrowRight", InputAction::TurnRight},
    {"ArrowUp", InputAction::TurnUp},
    {"ArrowDown", InputAction::TurnDown},
    {"KeyJ", InputAction::TurnLeft},
    {"KeyL", InputAction::TurnRight},
    {"KeyI", InputAction::TurnUp},
    {"KeyK", InputAction::TurnDown}};

void require(bool v, const char* diagnostic)
{
    if (!v)
        throw core::DiagnosticError(diagnostic);
}
} // namespace

std::uint64_t SourceInput::held() const
{
    std::uint64_t result = 0;
    for (auto source : held_)
        result |= source;
    return result;
}

void SourceInput::action(InputDevice source, InputAction key, bool on)
{
    require(unsigned(key) < unsigned(InputAction::Count), "JIMAO-INPUT-ACTION");
    const auto mask = bit(key);
    auto& device = held_[unsigned(source)];
    if (on) {
        if (device & mask)
            return;
        const bool was = held() & mask;
        device |= mask;
        if (!was)
            pressed_ |= mask;
    } else
        device &= ~mask;
}

bool SourceInput::down(InputAction key) const
{
    return (gameplay_ || key == InputAction::Pause) && (held() & bit(key));
}

bool SourceInput::pressed(InputAction key) const
{
    return (gameplay_ || key == InputAction::Pause) && (pressed_ & bit(key));
}

void SourceInput::setGameplay(bool value)
{
    if (gameplay_ == value)
        return;
    gameplay_ = value;
    if (!value)
        clear();
}

void SourceInput::setSensitivity(double value)
{
    require(std::isfinite(value) && value >= .2 && value <= 3, "JIMAO-INPUT-SENSITIVITY");
    sensitivity_ = value;
}

void SourceInput::key(
    std::string_view code, bool on, bool repeated, bool editable, bool buttonTarget)
{
    if (on
        && (repeated || editable
            || (buttonTarget && (code == "Space" || code == "Enter" || code == "NumpadEnter"))))
        return;
    for (unsigned i = 0; i < std::size(bindings); ++i)
        if (bindings[i].code == code) {
            const auto mask = std::uint64_t(1) << i;
            if (on)
                keyboardKeys_ |= mask;
            else
                keyboardKeys_ &= ~mask;
            bool active = false;
            for (unsigned j = 0; j < std::size(bindings); ++j)
                if (bindings[j].action == bindings[i].action
                    && (keyboardKeys_ & (std::uint64_t(1) << j)))
                    active = true;
            action(InputDevice::Keyboard, bindings[i].action, active);
            return;
        }
}

void SourceInput::clear()
{
    held_.fill(0);
    keyboardKeys_ = 0;
    pressed_ = 0;
    frame_.lookX = frame_.lookY = frame_.forward = frame_.strafe = 0;
    frame_.fire = frame_.ads = frame_.sprint = frame_.crouch = false;
    pointerInside_ = false;
    adsToggle_ = false;
    moveTouch_ = lookTouch_ = fireTouch_ = -1;
    touchMoveX_ = touchMoveY_ = 0;
}

bool SourceInput::mouseButton(unsigned button, bool on, double now)
{
    require(button < 32 && std::isfinite(now), "JIMAO-INPUT-MOUSE-BUTTON");
    if (on && (!gameplay_ || (frame_.touch && now - lastTouch_ < 800)))
        return false;
    if (on && !frame_.locked && mode_ == InputMode::Lock)
        return true;
    if (button == 0)
        action(InputDevice::Mouse, InputAction::Fire, on);
    else if (button == 2)
        action(InputDevice::Mouse, InputAction::Ads, on);
    else if (button == 1)
        action(InputDevice::Mouse, InputAction::Melee, on);
    return false;
}

void SourceInput::look(double dx, double dy, double scale)
{
    frame_.lookX += dx * scale * sensitivity_;
    frame_.lookY += dy * scale * sensitivity_ * (invert_ ? -1 : 1);
}

void SourceInput::mouseMove(
    double dx, double dy, double x, double y, unsigned width, unsigned height)
{
    require(std::isfinite(dx) && std::isfinite(dy) && std::isfinite(x) && std::isfinite(y) && width
            && height,
        "JIMAO-INPUT-MOUSE-MOVE");
    if (!gameplay_)
        return;
    if (mode_ == InputMode::Drag) {
        pointerX_ = x / width;
        pointerY_ = y / height;
        pointerInside_ = true;
    }
    if ((frame_.locked || mode_ == InputMode::Drag) && std::abs(dx) <= 400 && std::abs(dy) <= 400)
        look(dx, dy, .0021);
}

void SourceInput::pointerLock(bool value)
{
    frame_.locked = value;
    if (value) {
        everLocked_ = true;
        lockRequested_ = 0;
        if (!frame_.touch)
            mode_ = InputMode::Lock;
    } else
        held_[unsigned(InputDevice::Mouse)] = 0;
}

void SourceInput::requestLock(double now)
{
    require(std::isfinite(now) && now >= 0, "JIMAO-INPUT-LOCK-TIME");
    if (!frame_.touch && !frame_.locked)
        lockRequested_ = now;
}

void SourceInput::lockFailure()
{
    lockRequested_ = 0;
    if (!frame_.locked && !frame_.touch && !everLocked_)
        mode_ = InputMode::Drag;
}

void SourceInput::useTouch(double now)
{
    require(std::isfinite(now), "JIMAO-INPUT-TOUCH-TIME");
    lastTouch_ = now;
    frame_.touch = true;
    mode_ = InputMode::Touch;
}

void SourceInput::touch(InputTouchPhase phase, int id, double x, double y, unsigned width)
{
    require(id >= 0 && std::isfinite(x) && std::isfinite(y) && width, "JIMAO-INPUT-TOUCH");
    if (phase == InputTouchPhase::End || phase == InputTouchPhase::Cancel) {
        if (id == moveTouch_) {
            moveTouch_ = -1;
            touchMoveX_ = touchMoveY_ = 0;
        } else if (id == lookTouch_)
            lookTouch_ = -1;
        return;
    }
    if (!gameplay_)
        return;
    if (phase == InputTouchPhase::Begin) {
        if (x < width * .45 && moveTouch_ < 0) {
            moveTouch_ = id;
            touchStartX_ = x;
            touchStartY_ = y;
            touchMoveX_ = touchMoveY_ = 0;
        } else if (lookTouch_ < 0) {
            lookTouch_ = id;
            lookTouchX_ = x;
            lookTouchY_ = y;
        }
    } else if (id == moveTouch_) {
        double dx = x - touchStartX_, dy = y - touchStartY_, distance = std::hypot(dx, dy);
        if (distance > 58) {
            dx *= 58 / distance;
            dy *= 58 / distance;
        }
        touchMoveX_ = dx / 58;
        touchMoveY_ = -dy / 58;
    } else if (id == lookTouch_) {
        look(x - lookTouchX_, y - lookTouchY_, .0052);
        lookTouchX_ = x;
        lookTouchY_ = y;
    }
}

void SourceInput::touchButton(
    InputAction button, InputTouchPhase phase, int id, double x, double y, double now)
{
    useTouch(now);
    if (phase == InputTouchPhase::Begin) {
        if (button == InputAction::Ads) {
            adsToggle_ = !adsToggle_;
            return;
        }
        if (button == InputAction::Fire) {
            fireTouch_ = id;
            fireX_ = x;
            fireY_ = y;
        }
        action(InputDevice::Touch, button, true);
    } else if (phase == InputTouchPhase::Move) {
        if (button == InputAction::Fire && id == fireTouch_) {
            look(x - fireX_, y - fireY_, .0052);
            fireX_ = x;
            fireY_ = y;
        }
    } else if (button != InputAction::Ads) {
        if (button == InputAction::Fire) {
            if (id != fireTouch_)
                return;
            fireTouch_ = -1;
        }
        action(InputDevice::Touch, button, false);
    }
}

double SourceInput::deadzone(double value)
{
    const double magnitude = std::abs(value);
    return magnitude < .16 ? 0 : std::copysign((magnitude - .16) / .84, value);
}

void SourceInput::gamepad(const SourceGamepadSnapshot& snapshot)
{
    for (double x : snapshot.axes)
        require(std::isfinite(x) && std::abs(x) <= 1, "JIMAO-INPUT-PAD-AXIS");
    for (double b : snapshot.buttons)
        require(std::isfinite(b) && b >= 0 && b <= 1, "JIMAO-INPUT-PAD-BUTTON");
    pad_ = snapshot;
}

const SourceInputFrame& SourceInput::update(double delta, double now)
{
    require(std::isfinite(delta) && delta >= 0 && std::isfinite(now), "JIMAO-INPUT-DELTA");
    frame_.gamepad = pad_.connected && pad_.standard;
    double padX = 0, padY = 0;
    if (frame_.gamepad) {
        padX = deadzone(pad_.axes[0]);
        padY = -deadzone(pad_.axes[1]);
        const double x = deadzone(pad_.axes[2]), y = deadzone(pad_.axes[3]);
        if (gameplay_)
            look(x * std::abs(x) * 3 * delta, y * std::abs(y) * 3 * .7 * delta, 1);
        constexpr std::array<std::pair<unsigned, InputAction>, 9> buttons = {
            {{0, InputAction::Jump},
                {1, InputAction::Crouch},
                {2, InputAction::Reload},
                {3, InputAction::Interact},
                {5, InputAction::Melee},
                {6, InputAction::Ads},
                {7, InputAction::Fire},
                {9, InputAction::Pause},
                {10, InputAction::Sprint}}};
        for (auto [index, actionId] : buttons)
            action(InputDevice::Gamepad,
                actionId,
                (pad_.buttons[index] > .4)
                    || (actionId == InputAction::Melee && pad_.buttons[11] > .4));
    } else
        held_[unsigned(InputDevice::Gamepad)] = 0;
    if (lockRequested_ && now - lockRequested_ > 1200 && !frame_.locked)
        lockFailure();
    if (mode_ == InputMode::Drag && gameplay_ && pointerInside_ && !frame_.locked) {
        const double x = pointerX_ < .12 ? -(.12 - pointerX_) / .12
            : pointerX_ > .88            ? (pointerX_ - .88) / .12
                                         : 0,
                     y = pointerY_ < .1 ? -(.1 - pointerY_) / .1
            : pointerY_ > .9            ? (pointerY_ - .9) / .1
                                        : 0;
        look(x * 2.4 * delta, y * 1.2 * delta, 1);
    }
    frame_.strafe = frame_.forward = 0;
    frame_.sprint = false;
    if (gameplay_) {
        frame_.strafe = double(down(InputAction::Right)) - double(down(InputAction::Left));
        frame_.forward = double(down(InputAction::Forward)) - double(down(InputAction::Back));
        frame_.sprint = down(InputAction::Sprint);
        if (moveTouch_ >= 0) {
            frame_.strafe += touchMoveX_;
            frame_.forward += touchMoveY_;
            if (std::hypot(touchMoveX_, touchMoveY_) > .93 && touchMoveY_ > .8)
                frame_.sprint = true;
        }
        frame_.strafe += padX;
        frame_.forward += padY;
        const double length = std::hypot(frame_.strafe, frame_.forward);
        if (length > 1) {
            frame_.strafe /= length;
            frame_.forward /= length;
        }
        frame_.lookX += (double(down(InputAction::TurnRight)) - double(down(InputAction::TurnLeft)))
            * 2.1 * delta;
        frame_.lookY += (double(down(InputAction::TurnDown)) - double(down(InputAction::TurnUp)))
            * 2.1 * .6 * delta;
    }
    frame_.fire = down(InputAction::Fire);
    frame_.ads = gameplay_ && (down(InputAction::Ads) || adsToggle_);
    frame_.crouch = down(InputAction::Crouch);
    return frame_;
}

void SourceInput::endFrame()
{
    pressed_ = 0;
    frame_.lookX = frame_.lookY = 0;
}

PlayerUpdateInput SourceInput::playerInput(double ads) const
{
    PlayerUpdateInput result;
    result.weaponAds = float(ads);
    auto& m = result.motion;
    m.strafe = float(frame_.strafe);
    m.forward = float(frame_.forward);
    m.lookX = float(frame_.lookX);
    m.lookY = float(frame_.lookY);
    m.ads = float(frame_.ads);
    m.sprint = frame_.sprint;
    m.crouch = frame_.crouch;
    m.fire = frame_.fire;
    m.jumpPressed = pressed(InputAction::Jump);
    m.enabled = gameplay_;
    return result;
}

WeaponInput SourceInput::weaponInput() const
{
    return {frame_.fire,
        frame_.ads,
        pressed(InputAction::Reload),
        frame_.lookX,
        frame_.lookY,
        frame_.strafe,
        frame_.forward};
}
} // namespace arp::jimao::native
