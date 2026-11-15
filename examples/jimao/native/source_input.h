#pragma once

#include "source_weapon.h"

#include <array>
#include <cstdint>
#include <string_view>

namespace arp::jimao::native {
enum class InputAction : unsigned {
    Forward,
    Back,
    Left,
    Right,
    Jump,
    Sprint,
    Crouch,
    Reload,
    Interact,
    Melee,
    Pause,
    Alt,
    Fire,
    Ads,
    TurnLeft,
    TurnRight,
    TurnUp,
    TurnDown,
    Count
};
enum class InputDevice : unsigned { Keyboard, Mouse, Touch, Gamepad };
enum class InputMode { Lock, Drag, Touch };
enum class InputTouchPhase { Begin, Move, End, Cancel };

struct SourceGamepadSnapshot {
    bool connected = false, standard = false;
    std::array<double, 4> axes{};
    std::array<double, 16> buttons{};
};

struct SourceInputFrame {
    double strafe = 0, forward = 0, lookX = 0, lookY = 0;
    bool fire = false, ads = false, sprint = false, crouch = false, locked = false, touch = false,
         gamepad = false;
};

// v_/1 source aggregation and smoothing. Browser callbacks only forward raw
// events; all action mappings and gameplay gates belong to this native owner.
class SourceInput final {
public:
    void setGameplay(bool);
    void setSensitivity(double);

    void setInvertY(bool value) { invert_ = value; }

    void key(std::string_view code,
        bool down,
        bool repeated = false,
        bool editable = false,
        bool buttonTarget = false);
    bool mouseButton(unsigned, bool down, double nowMilliseconds);
    void mouseMove(
        double dx, double dy, double clientX, double clientY, unsigned width, unsigned height);

    void mouseLeave() { pointerInside_ = false; }

    void pointerLock(bool);
    void requestLock(double nowMilliseconds);
    void lockFailure();
    void touch(InputTouchPhase, int identifier, double x, double y, unsigned width);
    void touchButton(
        InputAction, InputTouchPhase, int identifier, double x, double y, double nowMilliseconds);
    void useTouch(double nowMilliseconds);
    void gamepad(const SourceGamepadSnapshot&);
    const SourceInputFrame& update(double delta, double nowMilliseconds);
    void endFrame();
    void clear();
    bool down(InputAction) const;
    bool pressed(InputAction) const;

    InputMode mode() const { return mode_; }

    const SourceInputFrame& state() const { return frame_; }

    bool gameplay() const { return gameplay_; }

    double sensitivity() const { return sensitivity_; }

    bool inverted() const { return invert_; }

    PlayerUpdateInput playerInput(double weaponAds) const;
    WeaponInput weaponInput() const;

private:
    static std::uint64_t bit(InputAction a) { return std::uint64_t(1) << unsigned(a); }

    static double deadzone(double);
    void action(InputDevice, InputAction, bool);
    void look(double dx, double dy, double scale);
    std::uint64_t held() const;
    std::array<std::uint64_t, 4> held_{};
    std::uint64_t pressed_ = 0, keyboardKeys_ = 0;
    SourceInputFrame frame_;
    SourceGamepadSnapshot pad_;
    bool gameplay_ = false, invert_ = false, everLocked_ = false, pointerInside_ = false,
         adsToggle_ = false;
    InputMode mode_ = InputMode::Lock;
    double sensitivity_ = 1, lockRequested_ = 0, lastTouch_ = -1e9, pointerX_ = .5, pointerY_ = .5;
    double touchStartX_ = 0, touchStartY_ = 0, touchMoveX_ = 0, touchMoveY_ = 0, lookTouchX_ = 0,
           lookTouchY_ = 0, fireX_ = 0, fireY_ = 0;
    int moveTouch_ = -1, lookTouch_ = -1, fireTouch_ = -1;
};
} // namespace arp::jimao::native
