#include "source_browser_input.h"

#include <algorithm>
#include <cstring>
#include <emscripten.h>

namespace arp::jimao::native {
namespace {
// clang-format off
EM_JS(int, editableTarget, (), {
 const e=document.activeElement;return e&&(['INPUT','SELECT','TEXTAREA'].includes(e.tagName)||e.isContentEditable)?1:e&&e.tagName==='BUTTON'?2:0;
});
EM_JS(void, touchDisplay, (int touch,int gameplay,int ads), {
 document.documentElement.classList.toggle('is-touch',!!touch);
 const e=document.querySelector('.touch');if(e)e.classList.toggle('on',!!touch&&!!gameplay);
 const b=document.querySelector('.t-ads');if(b)b.classList.toggle('active',!!ads);
});
// clang-format on
constexpr const char* buttonSelectors[] = {
    ".t-fire", ".t-ads", ".t-reload", ".t-jump", ".t-interact", ".t-pause"};

InputTouchPhase phase(int type)
{
    switch (type) {
    case EMSCRIPTEN_EVENT_TOUCHSTART:
        return InputTouchPhase::Begin;
    case EMSCRIPTEN_EVENT_TOUCHMOVE:
        return InputTouchPhase::Move;
    case EMSCRIPTEN_EVENT_TOUCHEND:
        return InputTouchPhase::End;
    default:
        return InputTouchPhase::Cancel;
    }
}

void touchCallbacks(const char* target, void* context, em_touch_callback_func callback)
{
    emscripten_set_touchstart_callback(target, context, false, callback);
    emscripten_set_touchmove_callback(target, context, false, callback);
    emscripten_set_touchend_callback(target, context, false, callback);
    emscripten_set_touchcancel_callback(target, context, false, callback);
}
} // namespace

SourceBrowserInput::SourceBrowserInput(SourceInput& input, SourceInputGestureSink& sink)
    : input_(input), sink_(sink), buttons_{{{this, InputAction::Fire},
                                      {this, InputAction::Ads},
                                      {this, InputAction::Reload},
                                      {this, InputAction::Jump},
                                      {this, InputAction::Interact},
                                      {this, InputAction::Pause}}}
{
    emscripten_set_keydown_callback(EMSCRIPTEN_EVENT_TARGET_WINDOW, this, false, key);
    emscripten_set_keyup_callback(EMSCRIPTEN_EVENT_TARGET_WINDOW, this, false, key);
    emscripten_set_mousedown_callback("#canvas", this, false, mouse);
    emscripten_set_mouseup_callback(EMSCRIPTEN_EVENT_TARGET_WINDOW, this, false, mouse);
    emscripten_set_mousemove_callback(EMSCRIPTEN_EVENT_TARGET_WINDOW, this, false, mouse);
    emscripten_set_mouseleave_callback(EMSCRIPTEN_EVENT_TARGET_DOCUMENT, this, false, mouse);
    emscripten_set_contextmenu_callback(EMSCRIPTEN_EVENT_TARGET_WINDOW, this, false, mouse);
    emscripten_set_pointerlockchange_callback(
        EMSCRIPTEN_EVENT_TARGET_DOCUMENT, this, false, locked);
    emscripten_set_pointerlockerror_callback(
        EMSCRIPTEN_EVENT_TARGET_DOCUMENT, this, false, lockError);
    emscripten_set_blur_callback(EMSCRIPTEN_EVENT_TARGET_WINDOW, this, false, blur);
    touchCallbacks("#canvas", this, touch);
    for (unsigned i = 0; i < buttons_.size(); ++i)
        touchCallbacks(buttonSelectors[i], &buttons_[i], touchButton);
}

SourceBrowserInput::~SourceBrowserInput()
{
    emscripten_set_keydown_callback(EMSCRIPTEN_EVENT_TARGET_WINDOW, nullptr, false, nullptr);
    emscripten_set_keyup_callback(EMSCRIPTEN_EVENT_TARGET_WINDOW, nullptr, false, nullptr);
    emscripten_set_mousedown_callback("#canvas", nullptr, false, nullptr);
    emscripten_set_mouseup_callback(EMSCRIPTEN_EVENT_TARGET_WINDOW, nullptr, false, nullptr);
    emscripten_set_mousemove_callback(EMSCRIPTEN_EVENT_TARGET_WINDOW, nullptr, false, nullptr);
    emscripten_set_mouseleave_callback(EMSCRIPTEN_EVENT_TARGET_DOCUMENT, nullptr, false, nullptr);
    emscripten_set_contextmenu_callback(EMSCRIPTEN_EVENT_TARGET_WINDOW, nullptr, false, nullptr);
    emscripten_set_pointerlockchange_callback(
        EMSCRIPTEN_EVENT_TARGET_DOCUMENT, nullptr, false, nullptr);
    emscripten_set_pointerlockerror_callback(
        EMSCRIPTEN_EVENT_TARGET_DOCUMENT, nullptr, false, nullptr);
    emscripten_set_blur_callback(EMSCRIPTEN_EVENT_TARGET_WINDOW, nullptr, false, nullptr);
    touchCallbacks("#canvas", nullptr, nullptr);
    for (auto selector : buttonSelectors)
        touchCallbacks(selector, nullptr, nullptr);
}

std::array<unsigned, 2> SourceBrowserInput::viewport()
{
    double width = 0, height = 0;
    emscripten_get_element_css_size("#canvas", &width, &height);
    return {unsigned(std::max(1., width)), unsigned(std::max(1., height))};
}

EM_BOOL SourceBrowserInput::key(int type, const EmscriptenKeyboardEvent* event, void* context)
{
    auto& self = *static_cast<SourceBrowserInput*>(context);
    const bool down = type == EMSCRIPTEN_EVENT_KEYDOWN;
    const auto editable = editableTarget();
    self.input_.key(event->code, down, event->repeat, editable == 1, editable == 2);
    if (down && !event->repeat)
        self.sink_.inputGesture();
    return self.input_.gameplay()
        && (std::strcmp(event->code, "Space") == 0 || std::strncmp(event->code, "Arrow", 5) == 0
            || std::strcmp(event->code, "ControlLeft") == 0);
}

EM_BOOL SourceBrowserInput::mouse(int type, const EmscriptenMouseEvent* event, void* context)
{
    auto& self = *static_cast<SourceBrowserInput*>(context);
    if (type == EMSCRIPTEN_EVENT_MOUSEDOWN) {
        self.sink_.inputGesture();
        if (self.input_.mouseButton(event->button, true, emscripten_get_now()))
            self.pointerLock(true);
        return self.input_.gameplay();
    }
    if (type == EMSCRIPTEN_EVENT_MOUSEUP)
        self.input_.mouseButton(event->button, false, emscripten_get_now());
    else if (type == EMSCRIPTEN_EVENT_MOUSEMOVE) {
        const auto size = viewport();
        self.input_.mouseMove(
            event->movementX, event->movementY, event->clientX, event->clientY, size[0], size[1]);
    } else if (type == EMSCRIPTEN_EVENT_MOUSELEAVE)
        self.input_.mouseLeave();
    return type == EMSCRIPTEN_EVENT_CONTEXTMENU && self.input_.gameplay();
}

EM_BOOL SourceBrowserInput::locked(int, const EmscriptenPointerlockChangeEvent* e, void* context)
{
    auto& self = *static_cast<SourceBrowserInput*>(context);
    const bool value = e->isActive && std::strcmp(e->id, "canvas") == 0;
    self.input_.pointerLock(value);
    self.sink_.pointerLockChanged(value);
    return false;
}

EM_BOOL SourceBrowserInput::lockError(int, const void*, void* context)
{
    static_cast<SourceBrowserInput*>(context)->input_.lockFailure();
    return false;
}

EM_BOOL SourceBrowserInput::blur(int, const EmscriptenFocusEvent*, void* context)
{
    static_cast<SourceBrowserInput*>(context)->input_.clear();
    return false;
}

EM_BOOL SourceBrowserInput::touch(int type, const EmscriptenTouchEvent* e, void* context)
{
    auto& self = *static_cast<SourceBrowserInput*>(context);
    if (type == EMSCRIPTEN_EVENT_TOUCHSTART) {
        self.input_.useTouch(emscripten_get_now());
        self.pointerLock(false);
        self.sink_.inputGesture();
    }
    const auto size = viewport();
    for (int i = 0; i < e->numTouches; ++i)
        if (e->touches[i].isChanged) {
            const auto& t = e->touches[i];
            self.input_.touch(phase(type), t.identifier, t.clientX, t.clientY, size[0]);
        }
    return true;
}

EM_BOOL SourceBrowserInput::touchButton(int type, const EmscriptenTouchEvent* e, void* context)
{
    auto& binding = *static_cast<TouchBinding*>(context);
    auto& self = *binding.owner;
    if (type == EMSCRIPTEN_EVENT_TOUCHSTART) {
        self.sink_.inputGesture();
        self.pointerLock(false);
    }
    for (int i = 0; i < e->numTouches; ++i)
        if (e->touches[i].isChanged) {
            const auto& t = e->touches[i];
            self.input_.touchButton(binding.action,
                phase(type),
                t.identifier,
                t.clientX,
                t.clientY,
                emscripten_get_now());
            if (type == EMSCRIPTEN_EVENT_TOUCHSTART)
                break;
        }
    return true;
}

void SourceBrowserInput::pointerLock(bool value)
{
    if (!value) {
        emscripten_exit_pointerlock();
        return;
    }
    if (input_.state().touch || input_.state().locked)
        return;
    input_.requestLock(emscripten_get_now());
    if (emscripten_request_pointerlock("#canvas", false) != EMSCRIPTEN_RESULT_SUCCESS)
        input_.lockFailure();
}

void SourceBrowserInput::update(double delta)
{
    SourceGamepadSnapshot snapshot;
    if (emscripten_sample_gamepad_data() == EMSCRIPTEN_RESULT_SUCCESS) {
        const auto count = emscripten_get_num_gamepads();
        for (int i = 0; i < count; ++i) {
            EmscriptenGamepadEvent e{};
            if (emscripten_get_gamepad_status(i, &e) != EMSCRIPTEN_RESULT_SUCCESS || !e.connected
                || std::strcmp(e.mapping, "standard"))
                continue;
            snapshot.connected = snapshot.standard = true;
            for (unsigned a = 0; a < snapshot.axes.size(); ++a)
                if (a < unsigned(e.numAxes))
                    snapshot.axes[a] = e.axis[a];
            for (unsigned b = 0; b < snapshot.buttons.size(); ++b)
                if (b < unsigned(e.numButtons))
                    snapshot.buttons[b] = e.digitalButton[b] ? 1 : e.analogButton[b];
            break;
        }
    }
    input_.gamepad(snapshot);
    input_.update(delta, emscripten_get_now());
    touchDisplay(input_.state().touch, input_.gameplay(), input_.state().ads);
}
} // namespace arp::jimao::native
