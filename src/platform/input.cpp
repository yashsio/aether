#include "platform/input.hpp"

#include "platform/connection.hpp"
#include "platform/cursors.hpp"
#include "platform/window.hpp"
#include "pointer-gestures-unstable-v1-client-protocol.h"

#include <xkbcommon/xkbcommon.h>

#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <limits>
#include <string>

#include <linux/input-event-codes.h>

namespace aether {

namespace {

// Wayland axis values are in motion coordinates (positive = down/right).
// Qt convention for wheel deltas: positive = away from the user.
// One line to flip if a touchpad pan direction ever feels wrong.
constexpr double kScrollSign = -1.0;
constexpr uint32_t kMaxKeymapBytes = 1u << 20;

int32_t negate_axis(int32_t v) {
    const int64_t n = -static_cast<int64_t>(v);
    return static_cast<int32_t>(std::clamp<int64_t>(
        n, std::numeric_limits<int32_t>::min(), std::numeric_limits<int32_t>::max()));
}

void saturating_add(int32_t* acc, int32_t v) {
    const int64_t sum = static_cast<int64_t>(*acc) + static_cast<int64_t>(v);
    *acc = static_cast<int32_t>(std::clamp<int64_t>(
        sum, std::numeric_limits<int32_t>::min(), std::numeric_limits<int32_t>::max()));
}

int64_t mono_ms() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

bool is_repeatable_key(Key key) {
    switch (key) {
    case Key::Left:
    case Key::Right:
    case Key::Up:
    case Key::Down:
    case Key::Space:
    case Key::PageUp:
    case Key::PageDown:
    case Key::ZoomIn:
    case Key::ZoomOut:
        return true;
    default:
        return false;
    }
}

bool is_ctrl_down(xkb_state* state) {
    return state && xkb_state_mod_name_is_active(state, XKB_MOD_NAME_CTRL,
                                                 XKB_STATE_MODS_EFFECTIVE) > 0;
}

} // namespace

Input::Input(Connection& conn, Events& events, Window& window)
    : mConn(conn), mEvents(events), mWindow(window) {
    if (!conn.seat())
        return;
    static const wl_seat_listener listener = {handle_capabilities, handle_name};
    wl_seat_add_listener(conn.seat(), &listener, this);

    mXkbContext = xkb_context_new(XKB_CONTEXT_NO_FLAGS);
    mCursors = std::make_unique<Cursors>(conn, window.buffer_scale());

    // Globals are bound; capabilities may already be pending - a roundtrip
    // makes sure the seat events have been dispatched.
    conn.roundtrip(nullptr);
}

Input::~Input() {
    if (mPinch)
        zwp_pointer_gesture_pinch_v1_destroy(mPinch);
    if (mPointer)
        wl_pointer_destroy(mPointer);
    if (mKeyboard)
        wl_keyboard_destroy(mKeyboard);
    if (mXkbState)
        xkb_state_unref(mXkbState);
    if (mXkbKeymap)
        xkb_keymap_unref(mXkbKeymap);
    if (mXkbContext)
        xkb_context_unref(mXkbContext);
}

void Input::handle_capabilities(void* data, wl_seat*, uint32_t capabilities) {
    auto* self = static_cast<Input*>(data);
    const bool has_pointer = (capabilities & WL_SEAT_CAPABILITY_POINTER) != 0;
    const bool has_keyboard = (capabilities & WL_SEAT_CAPABILITY_KEYBOARD) != 0;
    if (has_pointer && !self->mPointer)
        self->setup_pointer();
    else if (!has_pointer && self->mPointer) {
        if (self->mPinch) {
            zwp_pointer_gesture_pinch_v1_destroy(self->mPinch);
            self->mPinch = nullptr;
        }
        wl_pointer_destroy(self->mPointer);
        self->mPointer = nullptr;
    }
    if (has_keyboard && !self->mKeyboard)
        self->setup_keyboard();
    else if (!has_keyboard && self->mKeyboard) {
        wl_keyboard_destroy(self->mKeyboard);
        self->mKeyboard = nullptr;
    }
}

void Input::handle_name(void*, wl_seat*, const char*) {}

void Input::setup_pointer() {
    mPointer = wl_seat_get_pointer(mConn.seat());
    mPointerVersion = mConn.seat_version();
    static const wl_pointer_listener listener = {
        handle_pointer_enter,
        handle_pointer_leave,
        handle_pointer_motion,
        handle_pointer_button,
        handle_pointer_axis,
        handle_pointer_frame,
        handle_pointer_axis_source,
        handle_pointer_axis_stop,
        handle_pointer_axis_discrete,
        handle_pointer_axis_value120,
        handle_pointer_axis_relative_direction,
        handle_pointer_warp,
    };
    wl_pointer_add_listener(mPointer, &listener, this);
    mHasPointer = true;

    if (mConn.pointer_gestures()) {
        mPinch = zwp_pointer_gestures_v1_get_pinch_gesture(mConn.pointer_gestures(), mPointer);
        static const zwp_pointer_gesture_pinch_v1_listener pinch_listener = {
            handle_pinch_begin, handle_pinch_update, handle_pinch_end,
        };
        zwp_pointer_gesture_pinch_v1_add_listener(mPinch, &pinch_listener, this);
    }
}

void Input::setup_keyboard() {
    mKeyboard = wl_seat_get_keyboard(mConn.seat());
    static const wl_keyboard_listener listener = {
        handle_keymap,
        handle_keyboard_enter,
        handle_keyboard_leave,
        handle_key,
        handle_keyboard_modifiers,
        handle_repeat_info,
    };
    wl_keyboard_add_listener(mKeyboard, &listener, this);
    mHasKeyboard = true;
}

// --- pointer ---------------------------------------------------------------

void Input::handle_pointer_enter(void* data, wl_pointer* pointer, uint32_t serial,
                                 wl_surface* surface, wl_fixed_t, wl_fixed_t) {
    auto* self = static_cast<Input*>(data);
    if (surface != self->mWindow.surface())
        return;
    self->mPointerOver = true;
    self->mCursors->show(pointer, serial, false, self->mWindow.buffer_scale());
}

void Input::handle_pointer_leave(void* data, wl_pointer*, uint32_t, wl_surface* surface) {
    auto* self = static_cast<Input*>(data);
    if (surface == self->mWindow.surface())
        self->mPointerOver = false;
}

void Input::handle_pointer_motion(void* data, wl_pointer*, uint32_t time, wl_fixed_t sx,
                                  wl_fixed_t sy) {
    auto* self = static_cast<Input*>(data);
    const double x = wl_fixed_to_double(sx);
    const double y = wl_fixed_to_double(sy);
    self->mLastX = x;
    self->mLastY = y;
    self->mEvents.on_pointer_motion(x, y, time);
}

void Input::handle_pointer_button(void* data, wl_pointer* pointer, uint32_t serial,
                                  uint32_t time, uint32_t button, uint32_t state) {
    auto* self = static_cast<Input*>(data);
    if (button != BTN_LEFT)
        return;
    if (state == WL_POINTER_BUTTON_STATE_PRESSED) {
        self->mEvents.on_pointer_press(time, self->mLastX, self->mLastY);
        if (self->mPointerOver)
            self->mCursors->show(pointer, serial, true, self->mWindow.buffer_scale());
    } else {
        self->mEvents.on_pointer_release(time);
        if (self->mPointerOver)
            self->mCursors->show(pointer, serial, false, self->mWindow.buffer_scale());
    }
}

void Input::handle_pointer_axis(void* data, wl_pointer*, uint32_t, uint32_t axis,
                                wl_fixed_t value) {
    auto* self = static_cast<Input*>(data);
    const double v = wl_fixed_to_double(value) * kScrollSign;
    if (axis == WL_POINTER_AXIS_VERTICAL_SCROLL)
        self->mAccY += v;
    else if (axis == WL_POINTER_AXIS_HORIZONTAL_SCROLL)
        self->mAccX += v;
    self->mScrollPending = true;
    if (self->mPointerVersion < 5)
        self->deliver_scroll_immediate();
}

void Input::handle_pointer_frame(void* data, wl_pointer*) {
    static_cast<Input*>(data)->flush_scroll();
}

void Input::handle_pointer_axis_source(void*, wl_pointer*, uint32_t) {}
void Input::handle_pointer_axis_stop(void*, wl_pointer*, uint32_t, uint32_t) {}

void Input::handle_pointer_axis_discrete(void* data, wl_pointer*, uint32_t axis,
                                         int32_t discrete) {
    auto* self = static_cast<Input*>(data);
    const int32_t v = negate_axis(discrete);
    if (axis == WL_POINTER_AXIS_VERTICAL_SCROLL)
        saturating_add(&self->mDiscreteY, v);
    else
        saturating_add(&self->mDiscreteX, v);
    self->mHasDiscrete = true;
    self->mScrollPending = true;
}

void Input::handle_pointer_axis_value120(void* data, wl_pointer*, uint32_t axis,
                                         int32_t value120) {
    auto* self = static_cast<Input*>(data);
    const int32_t v = negate_axis(value120);
    if (axis == WL_POINTER_AXIS_VERTICAL_SCROLL)
        saturating_add(&self->mWheelY, v);
    else
        saturating_add(&self->mWheelX, v);
    self->mHasWheel = true;
    self->mScrollPending = true;
}

void Input::handle_pointer_axis_relative_direction(void*, wl_pointer*, uint32_t, uint32_t) {}

void Input::handle_pointer_warp(void*, wl_pointer*, wl_fixed_t, wl_fixed_t) {}

void Input::handle_pinch_begin(void* data, zwp_pointer_gesture_pinch_v1*, uint32_t, uint32_t,
                               wl_surface* surface, uint32_t) {
    auto* self = static_cast<Input*>(data);
    if (surface != self->mWindow.surface())
        return;
    // Remember the pointer position at gesture start. Hyprland (and some
    // other compositors) send pinch updates' dx/dy as offsets relative to
    // this starting center, not as absolute surface coordinates.
    self->mPinchStartX = self->mLastX;
    self->mPinchStartY = self->mLastY;
    self->mEvents.on_pinch_begin(self->mLastX, self->mLastY);
}

void Input::handle_pinch_update(void* data, zwp_pointer_gesture_pinch_v1*, uint32_t,
                                wl_fixed_t dx, wl_fixed_t dy, wl_fixed_t scale,
                                wl_fixed_t) {
    auto* self = static_cast<Input*>(data);
    // dx/dy are the gesture center relative to the position at begin;
    // reconstruct the absolute surface-local focal point.
    const double fx = self->mPinchStartX + wl_fixed_to_double(dx);
    const double fy = self->mPinchStartY + wl_fixed_to_double(dy);
    const double fs = wl_fixed_to_double(scale);
    self->mEvents.on_pinch_update(fx, fy, fs);
}

void Input::handle_pinch_end(void* data, zwp_pointer_gesture_pinch_v1*, uint32_t, uint32_t,
                             int32_t) {
    static_cast<Input*>(data)->mEvents.on_pinch_end();
}

void Input::flush_scroll() {
    if (!mScrollPending)
        return;
    const bool wheel = mHasWheel || mHasDiscrete;
    double dx = mAccX, dy = mAccY;
    if (mHasWheel) {
        dx = mWheelX;
        dy = mWheelY;
    } else if (mHasDiscrete) {
        dx = mDiscreteX * 120.0;
        dy = mDiscreteY * 120.0;
    }
    mAccX = mAccY = 0;
    mWheelX = mWheelY = 0;
    mDiscreteX = mDiscreteY = 0;
    mHasWheel = mHasDiscrete = mScrollPending = false;
    if (dx != 0.0 || dy != 0.0)
        mEvents.on_scroll(is_ctrl_down(mXkbState), !wheel, dx, dy);
}

void Input::deliver_scroll_immediate() {
    // wl_pointer < 5: no frame events and no value120; raw pixel deltas only.
    const bool has_delta = mAccX != 0.0 || mAccY != 0.0;
    const double dx = mAccX, dy = mAccY;
    mAccX = mAccY = 0;
    mScrollPending = false;
    if (has_delta)
        mEvents.on_scroll(is_ctrl_down(mXkbState), true, dx, dy);
}

// --- keyboard --------------------------------------------------------------

void Input::handle_keymap(void* data, wl_keyboard*, uint32_t format, int32_t fd,
                          uint32_t size) {
    auto* self = static_cast<Input*>(data);
    if (format != XKB_KEYMAP_FORMAT_TEXT_V1 || size == 0 || size > kMaxKeymapBytes ||
        !self->mXkbContext) {
        close(fd);
        return;
    }
    struct stat fd_stat {};
    if (::fstat(fd, &fd_stat) != 0 || !S_ISREG(fd_stat.st_mode) ||
        fd_stat.st_size < static_cast<off_t>(size)) {
        close(fd);
        return;
    }
    void* map = mmap(nullptr, static_cast<size_t>(size), PROT_READ, MAP_PRIVATE, fd, 0);
    close(fd);
    if (map == MAP_FAILED)
        return;
    std::string text;
    try {
        text.assign(static_cast<const char*>(map), static_cast<size_t>(size));
    } catch (...) {
        munmap(map, static_cast<size_t>(size));
        return;
    }
    munmap(map, static_cast<size_t>(size));
    while (!text.empty() && text.back() == '\0')
        text.pop_back();
    if (text.empty())
        return;

    xkb_keymap* keymap = xkb_keymap_new_from_string(
        self->mXkbContext, text.c_str(), XKB_KEYMAP_FORMAT_TEXT_V1, XKB_KEYMAP_COMPILE_NO_FLAGS);
    if (!keymap)
        return;
    xkb_state* state = xkb_state_new(keymap);
    if (!state) {
        xkb_keymap_unref(keymap);
        return;
    }
    if (self->mXkbState)
        xkb_state_unref(self->mXkbState);
    if (self->mXkbKeymap)
        xkb_keymap_unref(self->mXkbKeymap);
    self->mXkbKeymap = keymap;
    self->mXkbState = state;
}

void Input::handle_keyboard_enter(void*, wl_keyboard*, uint32_t, wl_surface*, wl_array*) {}
void Input::handle_keyboard_leave(void* data, wl_keyboard*, uint32_t, wl_surface*) {
    static_cast<Input*>(data)->stop_repeat();
}

void Input::stop_repeat() {
    mRepeatActive = false;
    mRepeatDeadlineMs = -1;
}

void Input::handle_key(void* data, wl_keyboard*, uint32_t, uint32_t, uint32_t key,
                       uint32_t state) {
    auto* self = static_cast<Input*>(data);
    if (state == WL_KEYBOARD_KEY_STATE_RELEASED) {
        if (self->mRepeatActive && key == self->mRepeatKey)
            self->stop_repeat();
        return;
    }
    if (state != WL_KEYBOARD_KEY_STATE_PRESSED || !self->mXkbState)
        return;
    const xkb_keysym_t sym =
        xkb_state_key_get_one_sym(self->mXkbState, static_cast<xkb_keycode_t>(key + 8));
    const Key mapped = self->translate_key(sym);
    if (mapped == Key::Unknown)
        return;
    self->mEvents.on_key(mapped, self->current_mods());
    if (self->mRepeatRate > 0 && self->repeatable(mapped)) {
        self->mRepeatActive = true;
        self->mRepeatKey = key;
        self->mRepeatMapped = mapped;
        self->mRepeatDeadlineMs = mono_ms() + std::max(0, self->mRepeatDelayMs);
    } else {
        self->stop_repeat();
    }
}

int64_t Input::timer_ms() const {
    if (!mRepeatActive || mRepeatRate <= 0)
        return -1;
    return std::max<int64_t>(0, mRepeatDeadlineMs - mono_ms());
}

void Input::on_timer() {
    if (!mRepeatActive || mRepeatRate <= 0)
        return;
    const int64_t now = mono_ms();
    if (now < mRepeatDeadlineMs)
        return;
    mEvents.on_key(mRepeatMapped, current_mods());
    const int64_t period = std::max<int64_t>(1, 1000 / mRepeatRate);
    mRepeatDeadlineMs = now + period;
}

void Input::handle_keyboard_modifiers(void* data, wl_keyboard*, uint32_t, uint32_t depressed,
                                      uint32_t latched, uint32_t locked, uint32_t group) {
    auto* self = static_cast<Input*>(data);
    if (self->mXkbState)
        xkb_state_update_mask(self->mXkbState, depressed, latched, locked, 0, 0, group);
}

void Input::handle_repeat_info(void* data, wl_keyboard*, int32_t rate, int32_t delay) {
    auto* self = static_cast<Input*>(data);
    self->mRepeatRate = std::max(0, rate);
    self->mRepeatDelayMs = std::max(0, delay);
    if (self->mRepeatRate == 0) {
        self->mRepeatActive = false;
        self->mRepeatDeadlineMs = -1;
    }
}

unsigned Input::current_mods() const {
    unsigned mods = 0;
    if (!mXkbState)
        return mods;
    if (xkb_state_mod_name_is_active(mXkbState, XKB_MOD_NAME_CTRL, XKB_STATE_MODS_EFFECTIVE) > 0)
        mods |= MOD_CTRL;
    if (xkb_state_mod_name_is_active(mXkbState, XKB_MOD_NAME_SHIFT, XKB_STATE_MODS_EFFECTIVE) > 0)
        mods |= MOD_SHIFT;
    if (xkb_state_mod_name_is_active(mXkbState, XKB_MOD_NAME_ALT, XKB_STATE_MODS_EFFECTIVE) > 0)
        mods |= MOD_ALT;
    if (xkb_state_mod_name_is_active(mXkbState, XKB_MOD_NAME_LOGO, XKB_STATE_MODS_EFFECTIVE) > 0)
        mods |= MOD_LOGO;
    return mods;
}

bool Input::repeatable(Key key) {
    return is_repeatable_key(key);
}

Key Input::translate_key(uint32_t keysym) {
    switch (keysym) {
    case XKB_KEY_m:
    case XKB_KEY_M:
        return Key::M;
    case XKB_KEY_r:
    case XKB_KEY_R:
        return Key::R;
    case XKB_KEY_l:
    case XKB_KEY_L:
        return Key::L;
    case XKB_KEY_s:
    case XKB_KEY_S:
        return Key::S;
    case XKB_KEY_f:
    case XKB_KEY_F:
        return Key::F;
    case XKB_KEY_0:
    case XKB_KEY_KP_0:
        return Key::Zero;
    case XKB_KEY_1:
    case XKB_KEY_KP_1:
        return Key::One;
    case XKB_KEY_plus:
    case XKB_KEY_equal:
    case XKB_KEY_KP_Add:
        return Key::ZoomIn;
    case XKB_KEY_minus:
    case XKB_KEY_KP_Subtract:
        return Key::ZoomOut;
    case XKB_KEY_question:
    case XKB_KEY_slash:
        return Key::HelpToggle;
    case XKB_KEY_Left:
        return Key::Left;
    case XKB_KEY_Right:
        return Key::Right;
    case XKB_KEY_Up:
        return Key::Up;
    case XKB_KEY_Down:
        return Key::Down;
    case XKB_KEY_Delete:
        return Key::Delete;
    case XKB_KEY_BackSpace:
        return Key::Backspace;
    case XKB_KEY_Escape:
        return Key::Escape;
    case XKB_KEY_q:
    case XKB_KEY_Q:
        return Key::Q;
    case XKB_KEY_space:
        return Key::Space;
    case XKB_KEY_Page_Up:
    case XKB_KEY_KP_Prior:
        return Key::PageUp;
    case XKB_KEY_Page_Down:
    case XKB_KEY_KP_Next:
        return Key::PageDown;
    case XKB_KEY_F11:
        return Key::F11;
    default:
        return Key::Unknown;
    }
}

} // namespace aether
