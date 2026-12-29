#pragma once

#include <cstdint>
#include <functional>
#include <vector>

#include "zb/input_backend.h"

namespace zb {

class GuestThread;

// A real mouse for Minecraft PE.
//
// The game has all the code for one, shared with its Windows version, but its Android input handler
// passes a mouse on as a finger: a click is a tap, and moving, the wheel and the other buttons are
// lost. HostInput takes a mouse's events out of the input queue instead and hands them to the game's
// own Mouse::feed. That needs two things of the game, which the launcher's GamePatches put in:
//   - `svc #0x61` in AppPlatform::hideMousePointer and `svc #0x62` in showMousePointer, empty
//     functions on Android. The game calls them when it takes the mouse to look around and when it
//     gives it back. The launcher captures the pointer in between (MouseCapture).
//   - a wheel that turns both ways (MouseMapper::tick).

// What Mouse::feed(char button, char state, short x, short y, short dx, short dy) takes.
struct MouseAction {
    enum Button : std::int8_t { Move = 0, Left = 1, Right = 2, Middle = 3, Wheel = 4 };
    std::int8_t button = Move;
    std::int8_t state = 0;  // 1 and 0 for a button, +120 and -120 for a step of the wheel
    std::int16_t x = 0;
    std::int16_t y = 0;
    std::int16_t dx = 0;  // movement while the game holds the pointer; the position is then ignored
    std::int16_t dy = 0;

    bool operator==(const MouseAction&) const = default;
};

// Android's mouse events as the game's mouse actions. One per input queue thread.
class MouseTranslator {
public:
    // Appends what the event means. False for an event that is not a mouse's: nothing is appended,
    // and it goes to the guest as before. `grabbed`: the game holds the pointer.
    bool translate(InputBackend& backend, const void* event, bool grabbed, std::vector<MouseAction>& out);
    // The last mouse is gone: lets go of every button that is down, and forgets where it was.
    void release_buttons(std::vector<MouseAction>& out);

private:
    void look(float dx, float dy, std::vector<MouseAction>& out);
    void point(std::vector<MouseAction>& out);
    void turn_wheel(float steps, bool grabbed, std::vector<MouseAction>& out);
    void set_buttons(std::int32_t buttons, std::vector<MouseAction>& out);

    float x_ = 0;
    float y_ = 0;
    bool has_position_ = false;
    std::int32_t buttons_ = 0;
    bool pressed_without_button_ = false;
    float finger_y_ = 0;  // see kFlagNoFocusChange
    // What is left of movement and wheel steps smaller than the game can be told.
    float rest_x_ = 0;
    float rest_y_ = 0;
    float rest_wheel_ = 0;
};

inline constexpr std::uint32_t kHidePointerSvc = 0x61;
inline constexpr std::uint32_t kShowPointerSvc = 0x62;
// The Thumb instruction a patched hideMousePointer starts with.
inline constexpr std::uint16_t kHidePointerInstruction = 0xDF00 | kHidePointerSvc;

// Serves either svc and returns to the function's caller.
void serve_pointer_visibility(GuestThread& thread, bool hidden);
bool pointer_grabbed();
// Told of every change, on the guest thread that made it. Replaces the last listener.
void set_pointer_listener(std::function<void(bool grabbed)> listener);

// The mouse is gone, perhaps with a button down: Android 15 and later send no event for that while
// the pointer is captured. HostInput lets go of the buttons when the guest next asks for an event.
void request_button_release();
bool take_button_release_request();

}  // namespace zb
