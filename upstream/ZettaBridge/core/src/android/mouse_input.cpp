#include "zb/mouse_input.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <mutex>
#include <utility>

#include "zb/guest_thread.h"

namespace zb {

namespace {

// android/input.h, which the host build does not have.
constexpr std::int32_t kTypeMotion = 2;
constexpr std::int32_t kSourceMouse = 0x2002;
constexpr std::int32_t kSourceMouseRelative = 0x20004;  // a captured pointer: x and y are movement
constexpr std::int32_t kActionMask = 0xFF;
constexpr std::int32_t kActionDown = 0;
constexpr std::int32_t kActionUp = 1;
constexpr std::int32_t kActionMove = 2;
constexpr std::int32_t kActionCancel = 3;
constexpr std::int32_t kActionPointerUp = 6;
constexpr std::int32_t kActionHoverMove = 7;
constexpr std::int32_t kActionScroll = 8;
constexpr std::int32_t kAxisVScroll = 9;
constexpr std::int32_t kAxisRelativeX = 27;
constexpr std::int32_t kAxisRelativeY = 28;
constexpr std::int32_t kAxisGestureScrollY = 51;
constexpr std::int32_t kClassificationTwoFingerSwipe = 3;  // from here on: a touchpad's gestures
// All that Android 12 and 13 say of such a gesture; older ones say nothing. A touchpad's hovering and
// the end of a tap have it too.
constexpr std::int32_t kFlagNoFocusChange = 0x40;
constexpr std::int32_t kButtonPrimary = 1;
constexpr std::int32_t kButtonSecondary = 2;
constexpr std::int32_t kButtonTertiary = 4;

constexpr std::uint32_t kCpsrThumb = 0x20;

constexpr std::int8_t kWheelStep = 120;  // Windows' WHEEL_DELTA
constexpr int kMaxWheelSteps = 10;       // of one event
constexpr float kScrollPixelsPerStep = 100;

std::int16_t to_short(float value) {
    return static_cast<std::int16_t>(std::clamp(value, -32768.0f, 32767.0f));
}

// The whole part, leaving the rest for the next event.
float take_whole(float& rest) {
    const float whole = std::trunc(rest);
    rest -= whole;
    return whole;
}

// One axis over an event and the samples batched with it.
float sum_of_axis(InputBackend& backend, const void* event, std::int32_t axis) {
    float sum = backend.AMotionEvent_getAxisValue(event, axis, 0);
    const std::size_t history = backend.AMotionEvent_getHistorySize(event);
    for (std::size_t i = 0; i < history; ++i) sum += backend.AMotionEvent_getHistoricalAxisValue(event, axis, 0, i);
    return sum;
}

std::atomic<bool> g_grabbed{false};
std::atomic<bool> g_release_buttons{false};
std::mutex g_listener_mutex;
std::function<void(bool)> g_listener;

}  // namespace

bool MouseTranslator::translate(InputBackend& backend, const void* event, bool grabbed,
                                std::vector<MouseAction>& out) {
    if (backend.AInputEvent_getType(event) != kTypeMotion) return false;
    const std::int32_t source = backend.AInputEvent_getSource(event);
    const bool captured = (source & kSourceMouseRelative) == kSourceMouseRelative;
    if (!captured && (source & kSourceMouse) != kSourceMouse) return false;

    // A touchpad's gestures come as the drag of a made-up finger, with a press and no button.
    const std::int32_t gesture = captured ? 0 : backend.AMotionEvent_getClassification(event);
    if (gesture >= kClassificationTwoFingerSwipe) {
        if (gesture == kClassificationTwoFingerSwipe) {
            turn_wheel(-sum_of_axis(backend, event, kAxisGestureScrollY) / kScrollPixelsPerStep, grabbed, out);
        }
        return true;
    }

    const std::int32_t action = backend.AMotionEvent_getAction(event) & kActionMask;
    if (!captured && !pressed_without_button_ && action <= kActionPointerUp && backend.AMotionEvent_getButtonState(event) == 0 &&
        (backend.AMotionEvent_getFlags(event) & kFlagNoFocusChange) != 0) {
        const float y = backend.AMotionEvent_getY(event, 0);
        if (action == kActionMove) turn_wheel((y - finger_y_) / kScrollPixelsPerStep, grabbed, out);
        finger_y_ = y;
        return true;
    }

    // The other actions repeat the movement of one of these.
    const bool moves = action == kActionDown || action == kActionMove || action == kActionHoverMove;

    if (captured) {
        // Still captured for a moment after the game let go: then it is not movement of anything.
        if ((moves || action == kActionUp) && grabbed) {
            const std::size_t history = backend.AMotionEvent_getHistorySize(event);
            float dx = backend.AMotionEvent_getX(event, 0);
            float dy = backend.AMotionEvent_getY(event, 0);
            for (std::size_t i = 0; i < history; ++i) {
                dx += backend.AMotionEvent_getHistoricalX(event, 0, i);
                dy += backend.AMotionEvent_getHistoricalY(event, 0, i);
            }
            look(dx, dy, out);
        }
    } else {
        const float x = backend.AMotionEvent_getX(event, 0);
        const float y = backend.AMotionEvent_getY(event, 0);
        if (grabbed) {
            // Not captured yet, or a device that is never captured (a touchpad). At the screen's edge
            // the position stays the same; the movement Android reports beside it goes on. Only there,
            // as Android may add a sample of its own that repeats it.
            if (moves) {
                const float dx = has_position_ ? x - x_ : 0;
                const float dy = has_position_ ? y - y_ : 0;
                look(dx != 0 ? dx : sum_of_axis(backend, event, kAxisRelativeX),
                     dy != 0 ? dy : sum_of_axis(backend, event, kAxisRelativeY), out);
            }
        }
        const bool moved = !has_position_ || x != x_ || y != y_;
        x_ = x;
        y_ = y;
        has_position_ = true;
        // The game clicks where it was last told the pointer is, not where the button says. It may
        // have been told something else since: movement while it held the pointer, or a touch.
        if (!grabbed && (moved || action == kActionDown)) point(out);
    }

    // Some injected clicks name no button.
    std::int32_t buttons = action == kActionCancel ? 0 : backend.AMotionEvent_getButtonState(event);
    if (action == kActionDown) pressed_without_button_ = buttons == 0;
    if (action == kActionUp || action == kActionCancel) pressed_without_button_ = false;
    if (pressed_without_button_) buttons |= kButtonPrimary;
    set_buttons(buttons, out);

    if (action == kActionScroll) turn_wheel(backend.AMotionEvent_getAxisValue(event, kAxisVScroll, 0), grabbed, out);
    return true;
}

void MouseTranslator::release_buttons(std::vector<MouseAction>& out) {
    pressed_without_button_ = false;
    set_buttons(0, out);
    has_position_ = false;  // the next pointer starts somewhere else, which is no movement
}

void MouseTranslator::point(std::vector<MouseAction>& out) {
    out.push_back({MouseAction::Move, 0, to_short(x_), to_short(y_), 0, 0});
}

void MouseTranslator::turn_wheel(float steps, bool grabbed, std::vector<MouseAction>& out) {
    if (steps * rest_wheel_ < 0) rest_wheel_ = 0;  // the other way now
    rest_wheel_ += steps;
    const float whole = take_whole(rest_wheel_);
    if (whole == 0) return;
    // With each step the game goes back to the position before the last one it was told. Telling it
    // the same one again makes the two equal.
    if (!grabbed && has_position_) point(out);
    const std::int8_t state = whole > 0 ? kWheelStep : -kWheelStep;
    for (int i = std::min(static_cast<int>(std::abs(whole)), kMaxWheelSteps); i > 0; --i) {
        out.push_back({MouseAction::Wheel, state, to_short(x_), to_short(y_), 0, 0});
    }
}

void MouseTranslator::look(float dx, float dy, std::vector<MouseAction>& out) {
    rest_x_ += dx;
    rest_y_ += dy;
    const std::int16_t whole_x = to_short(take_whole(rest_x_));
    const std::int16_t whole_y = to_short(take_whole(rest_y_));
    // Without movement the game would take it for a position.
    if (whole_x == 0 && whole_y == 0) return;
    out.push_back({MouseAction::Move, 0, to_short(x_), to_short(y_), whole_x, whole_y});
}

void MouseTranslator::set_buttons(std::int32_t buttons, std::vector<MouseAction>& out) {
    constexpr std::pair<std::int32_t, std::int8_t> kButtons[] = {
        {kButtonPrimary, MouseAction::Left}, {kButtonSecondary, MouseAction::Right}, {kButtonTertiary, MouseAction::Middle}};
    for (const auto& [mask, button] : kButtons) {
        if (((buttons ^ buttons_) & mask) == 0) continue;
        out.push_back({button, static_cast<std::int8_t>((buttons & mask) != 0), to_short(x_), to_short(y_), 0, 0});
    }
    buttons_ = buttons;
}

void serve_pointer_visibility(GuestThread& thread, bool hidden) {
    // The svc is all there is of the function: in place of its `bx lr`.
    const std::uint32_t caller = thread.regs()[14];
    thread.regs()[15] = caller & ~1u;
    thread.set_cpsr((caller & 1) != 0 ? thread.cpsr() | kCpsrThumb : thread.cpsr() & ~kCpsrThumb);

    if (g_grabbed.exchange(hidden) == hidden) return;
    std::function<void(bool)> listener;
    {
        std::lock_guard<std::mutex> lock(g_listener_mutex);
        listener = g_listener;
    }
    if (listener) listener(hidden);
}

bool pointer_grabbed() {
    return g_grabbed.load(std::memory_order_relaxed);
}

void request_button_release() {
    g_release_buttons = true;
}

bool take_button_release_request() {
    return g_release_buttons.load(std::memory_order_relaxed) && g_release_buttons.exchange(false);
}

void set_pointer_listener(std::function<void(bool grabbed)> listener) {
    std::lock_guard<std::mutex> lock(g_listener_mutex);
    g_listener = std::move(listener);
}

}  // namespace zb
