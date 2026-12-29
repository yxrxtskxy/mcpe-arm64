// A mouse's events leave the guest's input queue and arrive as the game's own mouse actions:
// positions in menus, movement while the game holds the pointer, every button and the wheel. And the
// keys of a keyboard that counts as a gamepad too are a keyboard's.
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>

#include <dynarmic/interface/exclusive_monitor.h>
#include <sys/mman.h>

#include "check.h"
#include "mock_input.h"
#include "zb/host_input.h"
#include "zb/input_hostcalls.h"
#include "zb/library_runtime.h"
#include "zb/mouse_input.h"

namespace {

using zb::MouseAction;
using Event = MockInput::Event;
using Actions = std::vector<MouseAction>;

constexpr std::int32_t kMouse = 0x2002, kCaptured = 0x20004, kTouch = 0x1002, kKeyboard = 0x101;
constexpr std::int32_t kDown = 0, kUp = 1, kMove = 2, kCancel = 3, kHover = 7, kScroll = 8, kPress = 11, kRelease = 12;
constexpr std::int32_t kWheelAxis = 9, kRelativeX = 27, kRelativeY = 28, kGestureScrollY = 51;

Event motion(std::int32_t source, std::int32_t action, float x, float y, std::int32_t buttons = 0) {
    Event event;
    event.type = 2;
    event.source = source;
    event.action = action;
    event.x = x;
    event.y = y;
    event.buttons = buttons;
    return event;
}

struct Translator {
    Actions operator()(const Event& event, bool grabbed = false) {
        Actions out;
        CHECK(mouse.translate(backend, &event, grabbed, out));
        return out;
    }
    MockInput backend;
    zb::MouseTranslator mouse;
};

void test_menus() {
    Translator translate;
    CHECK(translate(motion(kMouse, kHover, 100, 50)) == Actions({{0, 0, 100, 50, 0, 0}}));
    CHECK(translate(motion(kMouse, kHover, 100, 50)).empty());
    // A press comes as two events that both name the button, and counts once. It says where, too.
    CHECK(translate(motion(kMouse, kDown, 100, 50, 1)) == Actions({{0, 0, 100, 50, 0, 0}, {1, 1, 100, 50, 0, 0}}));
    CHECK(translate(motion(kMouse, kPress, 100, 50, 1)).empty());
    CHECK(translate(motion(kMouse, kMove, 110, 50, 1)) == Actions({{0, 0, 110, 50, 0, 0}}));
    // A second button while the first is down.
    CHECK(translate(motion(kMouse, kPress, 110, 50, 3)) == Actions({{2, 1, 110, 50, 0, 0}}));
    CHECK(translate(motion(kMouse, kRelease, 110, 50, 2)) == Actions({{1, 0, 110, 50, 0, 0}}));
    CHECK(translate(motion(kMouse, kUp, 110, 50, 0)) == Actions({{2, 0, 110, 50, 0, 0}}));
    CHECK(translate(motion(kMouse, kDown, 110, 50, 4)) == Actions({{0, 0, 110, 50, 0, 0}, {3, 1, 110, 50, 0, 0}}));
    CHECK(translate(motion(kMouse, kCancel, 110, 50, 4)) == Actions({{3, 0, 110, 50, 0, 0}}));
    // A click somewhere else moves the pointer there first. This one names no button.
    CHECK(translate(motion(kMouse, kDown, 7, 8)) == Actions({{0, 0, 7, 8, 0, 0}, {1, 1, 7, 8, 0, 0}}));
    CHECK(translate(motion(kMouse, kMove, 7, 8)).empty());
    CHECK(translate(motion(kMouse, kUp, 7, 8)) == Actions({{1, 0, 7, 8, 0, 0}}));

    // The mouse is unplugged with two buttons down.
    translate(motion(kMouse, kDown, 7, 8, 3));
    Actions released;
    translate.mouse.release_buttons(released);
    CHECK(released == Actions({{1, 0, 7, 8, 0, 0}, {2, 0, 7, 8, 0, 0}}));
    released.clear();
    translate.mouse.release_buttons(released);
    CHECK(released.empty());
    // Another one, whose first event in a world is a click far away: no movement.
    CHECK(translate(motion(kMouse, kDown, 900, 500, 1), true) == Actions({{1, 1, 900, 500, 0, 0}}));
}

void test_looking() {
    Translator translate;
    translate(motion(kMouse, kHover, 400, 300));
    // Captured: the coordinates are movement, and so are those of the samples batched with it.
    Event moved = motion(kCaptured, kMove, 3, -2);
    moved.history = {motion(kCaptured, kMove, 1, -1), motion(kCaptured, kMove, 2, 0)};
    CHECK(translate(moved, true) == Actions({{0, 0, 400, 300, 6, -3}}));
    // Less than the game can be told adds up.
    CHECK(translate(motion(kCaptured, kMove, 0.5f, 0), true).empty());
    CHECK(translate(motion(kCaptured, kMove, 0.5f, 0), true) == Actions({{0, 0, 400, 300, 1, 0}}));
    // A click repeats the movement in its other event.
    CHECK(translate(motion(kCaptured, kDown, 4, 0, 1), true) == Actions({{0, 0, 400, 300, 4, 0}, {1, 1, 400, 300, 0, 0}}));
    CHECK(translate(motion(kCaptured, kPress, 4, 0, 1), true).empty());
    // The game let go, the capture has not ended yet.
    CHECK(translate(motion(kCaptured, kUp, 9, 9, 0), false) == Actions({{1, 0, 400, 300, 0, 0}}));

    // Held but not captured: the movement beside the position, which stays put at the edge.
    Event edge = motion(kMouse, kHover, 400, 300);
    edge.axes = {{kRelativeX, 5}, {kRelativeY, 1}};
    CHECK(translate(edge, true) == Actions({{0, 0, 400, 300, 5, 1}}));
    // A device that does not report it.
    CHECK(translate(motion(kMouse, kHover, 390, 304), true) == Actions({{0, 0, 400, 300, -10, 4}}));
    // One that does, in a sample and in the copy of it that Android puts in front of a frame.
    Event copied = motion(kMouse, kMove, 400, 304, 1);
    copied.axes = {{kRelativeX, 10}};
    copied.history = {copied};
    CHECK(translate(copied, true) == Actions({{0, 0, 390, 304, 10, 0}, {1, 1, 400, 304, 0, 0}}));
    Event lifted = motion(kMouse, kUp, 400, 304);
    lifted.axes = {{kRelativeX, 10}};
    CHECK(translate(lifted, true) == Actions({{1, 0, 400, 304, 0, 0}}));
    // The game knows none of these positions: a menu's first click has to tell it.
    CHECK(translate(motion(kMouse, kDown, 400, 304, 1)) == Actions({{0, 0, 400, 304, 0, 0}, {1, 1, 400, 304, 0, 0}}));
}

void test_wheel() {
    Translator translate;
    translate(motion(kMouse, kHover, 10, 20));
    const auto turn = [&](float steps, bool grabbed = false) {
        Event event = motion(kMouse, kScroll, 10, 20);
        event.axes = {{kWheelAxis, steps}};
        return translate(event, grabbed);
    };
    const MouseAction here{0, 0, 10, 20, 0, 0}, up{4, 120, 10, 20, 0, 0}, down{4, -120, 10, 20, 0, 0};
    CHECK(turn(1) == Actions({here, up}));
    CHECK(turn(-1) == Actions({here, down}));
    CHECK(turn(-2, true) == Actions({down, down}));
    // A fine wheel, and one that turns back halfway.
    CHECK(turn(0.5f).empty());
    CHECK(turn(0.5f, true) == Actions({up}));
    CHECK(turn(0.75f).empty());
    CHECK(turn(-0.5f).empty());
    CHECK(turn(-0.5f, true) == Actions({down}));

    // Two fingers on a touchpad: a drag by its events, a wheel by its meaning. Fingers moving down
    // report a negative distance and turn it up.
    const auto swipe = [&](std::int32_t action, float y, float distance, std::int32_t fingers) {
        Event event = motion(kMouse, action, 10, y);
        event.classification = fingers;
        event.axes = {{kGestureScrollY, distance}};
        return translate(event);
    };
    CHECK(swipe(kDown, 20, 0, 3).empty());
    CHECK(swipe(kMove, 80, -60, 3).empty());
    CHECK(swipe(kMove, 140, -60, 3) == Actions({here, up}));
    CHECK(swipe(kUp, 140, 0, 3).empty());
    CHECK(swipe(kDown, 20, 0, 4).empty());
    CHECK(swipe(kMove, 200, 0, 4).empty());

    // The same before Android 14, told only by a flag, which hovering and nothing else has as well.
    const auto drag = [&](std::int32_t action, float y) {
        Event event = motion(kMouse, action, 10, y);
        event.flags = 0x40;
        return translate(event);
    };
    CHECK(drag(kDown, 20).empty());
    CHECK(drag(kMove, 130) == Actions({here, up}));
    CHECK(drag(kMove, 10) == Actions({here, down}));
    CHECK(drag(kUp, 10).empty());
    CHECK(drag(kHover, 30) == Actions({{0, 0, 10, 30, 0, 0}}));

    // A tap: its end has the flag, its start does not. Twice, as the button must be up again after it.
    for (int i = 0; i < 2; ++i) {
        CHECK(translate(motion(kMouse, kDown, 10, 20)) == Actions({here, {1, 1, 10, 20, 0, 0}}));
        CHECK(drag(kUp, 20) == Actions({{1, 0, 10, 20, 0, 0}}));
    }
}

void test_queue() {
    constexpr std::uint32_t kData = 0x20000;
    zb::LibraryRuntime runtime;
    CHECK(runtime.memory().map_anon(kData, 0x1000, PROT_READ | PROT_WRITE));
    MockInput backend;
    zb::HostInput input(runtime, backend);
    Dynarmic::ExclusiveMonitor monitor(1);
    zb::GuestThread thread(runtime.memory(), &monitor, 0, false, zb::kCarrierCodeCacheSize);
    const std::uint32_t queue = input.add_queue(backend.queue());
    const auto next_source = [&]() -> std::int32_t {
        auto& regs = thread.regs();
        regs[0] = queue;
        regs[1] = kData;
        CHECK(input.handle_host_call(zb::ZB_INPUT_HC_AInputQueue_getEvent, thread));
        if (static_cast<std::int32_t>(regs[0]) < 0) return -1;
        std::memcpy(&regs[0], runtime.memory().base() + kData, 4);
        CHECK(input.handle_host_call(zb::ZB_INPUT_HC_AInputEvent_getSource, thread));
        return static_cast<std::int32_t>(regs[0]);
    };

    // Without a game that takes them, a mouse's events are the guest's.
    backend.queue_event(motion(kMouse, kHover, 1, 2));
    CHECK(next_source() == kMouse);

    Actions fed;
    input.set_mouse_sink([&](const MouseAction& action) { fed.push_back(action); });
    Event key;
    key.source = kKeyboard;
    backend.queue_event(motion(kMouse, kHover, 1, 2));
    backend.queue_event(motion(kMouse, kDown, 1, 2, 1));
    backend.queue_event(motion(kTouch, kDown, 5, 6));
    backend.queue_event(key);
    backend.queue_event(motion(kMouse, kUp, 1, 2));
    // The guest sees the touch and the key; the framework gets the mouse's events back as handled.
    CHECK(next_source() == kTouch);
    CHECK(backend.finished.size() == 2 && backend.last_handled == 1);
    CHECK(fed == Actions({{0, 0, 1, 2, 0, 0}, {0, 0, 1, 2, 0, 0}, {1, 1, 1, 2, 0, 0}}));
    CHECK(next_source() == kKeyboard);
    CHECK(next_source() == -1);
    CHECK(fed.size() == 4 && fed.back() == (MouseAction{1, 0, 1, 2, 0, 0}) && backend.finished.size() == 3);

    // Unplugged with the button down: it goes up when the guest next asks for an event.
    backend.queue_event(motion(kMouse, kDown, 1, 2, 1));
    CHECK(next_source() == -1);
    fed.clear();
    zb::request_button_release();
    CHECK(next_source() == -1);
    CHECK(fed == Actions({{1, 0, 1, 2, 0, 0}}));
    CHECK(next_source() == -1);
    CHECK(fed.size() == 1);

    // A keyboard with a gamepad's buttons: its letters are a keyboard's, its buttons a gamepad's.
    constexpr std::int32_t kGamepad = 0x401, kKeyW = 51, kKeyUp = 19, kButtonA = 96;
    const auto source_of_key = [&](std::int32_t source, std::int32_t key_code) {
        Event event;
        event.source = source;
        event.key_code = key_code;
        backend.queue_event(event);
        return next_source();
    };
    CHECK(source_of_key(kKeyboard | kGamepad, kKeyW) == kKeyboard);
    CHECK(source_of_key(kKeyboard | kGamepad | 0x201, kKeyW) == (kKeyboard | 0x201));
    CHECK(source_of_key(kKeyboard | kGamepad, kKeyUp) == (kKeyboard | kGamepad));
    CHECK(source_of_key(kKeyboard | kGamepad, kButtonA) == (kKeyboard | kGamepad));
    CHECK(source_of_key(kKeyboard, kKeyW) == kKeyboard);
    CHECK(source_of_key(0x1000010, kKeyW) == 0x1000010);
}

void test_pointer() {
    zb::LibraryRuntime runtime;
    Dynarmic::ExclusiveMonitor monitor(1);
    zb::GuestThread thread(runtime.memory(), &monitor, 0, false, zb::kCarrierCodeCacheSize);
    std::vector<bool> told;
    zb::set_pointer_listener([&](bool grabbed) { told.push_back(grabbed); });
    // Returns as the `bx lr` it replaces: to Thumb code, then to ARM code.
    thread.regs()[14] = 0x1001;
    zb::serve_pointer_visibility(thread, true);
    CHECK(thread.regs()[15] == 0x1000 && (thread.cpsr() & 0x20) != 0 && zb::pointer_grabbed());
    zb::serve_pointer_visibility(thread, true);
    thread.regs()[14] = 0x2000;
    zb::serve_pointer_visibility(thread, false);
    CHECK(thread.regs()[15] == 0x2000 && (thread.cpsr() & 0x20) == 0 && !zb::pointer_grabbed());
    CHECK(told == std::vector<bool>({true, false}));
    zb::set_pointer_listener({});
}

}  // namespace

int main() {
    test_menus();
    test_looking();
    test_wheel();
    test_queue();
    test_pointer();
    std::puts("mouse_input_test: OK");
    return 0;
}
