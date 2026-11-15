#pragma once

#include "source_input.h"

#include <emscripten/html5.h>

namespace arp::jimao::native {
class SourceInputGestureSink {
public:
    virtual ~SourceInputGestureSink() = default;
    virtual void inputGesture() = 0;
    virtual void pointerLockChanged(bool) = 0;
};

class SourceBrowserInput final {
public:
    SourceBrowserInput(SourceInput&, SourceInputGestureSink&);
    ~SourceBrowserInput();
    void update(double delta);
    void pointerLock(bool);
    static std::array<unsigned, 2> viewport();

private:
    struct TouchBinding {
        SourceBrowserInput* owner;
        InputAction action;
    };

    static EM_BOOL key(int, const EmscriptenKeyboardEvent*, void*);
    static EM_BOOL mouse(int, const EmscriptenMouseEvent*, void*);
    static EM_BOOL locked(int, const EmscriptenPointerlockChangeEvent*, void*);
    static EM_BOOL lockError(int, const void*, void*);
    static EM_BOOL blur(int, const EmscriptenFocusEvent*, void*);
    static EM_BOOL touch(int, const EmscriptenTouchEvent*, void*);
    static EM_BOOL touchButton(int, const EmscriptenTouchEvent*, void*);
    SourceInput& input_;
    SourceInputGestureSink& sink_;
    std::array<TouchBinding, 6> buttons_;
};
} // namespace arp::jimao::native
