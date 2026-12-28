#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

namespace zb {

class GuestThread;

// When the frames a game makes will be seen, as evenly as the display shows them.
//
// A game moves its camera by the time that passed since its last frame, and reads the clock when
// the CPU gets round to it: some milliseconds early or late, though the display shows the frames
// exactly one refresh apart. Every frame is then drawn a little too far or not far enough, and
// movement jitters even at a full frame rate. This clock advances by whole refreshes instead and
// follows real time slowly, unless a frame really took longer.
class FrameClock {
public:
    // The display's refresh period; 0 when it is not known, and time() is then the frame's start.
    void set_refresh_period(std::int64_t ns) { period_ns_ = ns; }

    // A frame starts now (monotonic nanoseconds).
    void frame(std::int64_t now_ns);

    // The current frame's time, on the same scale. Never goes back.
    std::int64_t time() const { return time_ns_; }

private:
    void restart(std::int64_t now_ns);

    static constexpr std::size_t kHistory = 16;
    std::array<std::int64_t, kHistory> intervals_{};
    std::size_t interval_count_ = 0;
    std::int64_t period_ns_ = 0;
    std::int64_t last_start_ns_ = 0;
    std::int64_t time_ns_ = 0;
};

// `svc #0x60`, written into a game's own frame timer in place of its clock arithmetic (the
// launcher's GamePatches). The timer has just read its millisecond clock:
//   r0 = that reading, r1 = the timer's address, r2 = its reading at the last advance
// and gets back in r0, as a float, the seconds to advance by. Like the spin-wait hint
// (elf_fixups.h), an immediate that nothing else uses.
inline constexpr std::uint32_t kFrameTimeSvc = 0x60;
void serve_frame_time(GuestThread& thread);

// The thread that presents frames, at the start of each eglSwapBuffers.
void frame_clock_boundary();

// The display's refresh rate in Hz, whenever it changes. Any thread.
void set_display_refresh_rate(float hz);

}  // namespace zb
