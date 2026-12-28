#include "zb/frame_clock.h"

#ifdef __ANDROID__
#include <sys/system_properties.h>
#endif
#include <time.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <unordered_map>

#include "zb/guest_thread.h"
#include "zb/log.h"

namespace zb {

namespace {

// Tuned by replaying recorded frames of Minecraft PE, and simulated displays of 60 to 165 Hz with
// games that keep up with them, do not, or are capped below them.
//
// How far a frame may start from its expected time, in refreshes, before it counts as shown a
// refresh or more later. The frames queued for the display absorb less than that. With an uneven
// frame rate (two refreshes for one frame, one for the next) late frames are real sooner.
constexpr double kSteadySlack = 1.5;
constexpr double kUnevenSlack = 0.75;
// The part of the distance to real time made up in each frame: too little to see.
constexpr double kFollow = 0.03;
// Farther off than this, or after a pause this long, start again at real time.
constexpr double kMaxDistance = 6.0;
constexpr std::int64_t kPauseNs = 100'000'000;

constexpr std::int64_t kMaxAdvanceNs = 1'000'000'000;

std::atomic<std::int64_t> g_refresh_period_ns{0};

struct PresentingThread {
    bool presents = false;
    std::uint64_t frame = 0;
    FrameClock clock;
};
thread_local PresentingThread t_presenting;

// What a guest timer was last given. A reading that is not the one the timer had then means it was
// reset, or is another timer at the same address.
struct TimerState {
    std::int32_t reading_ms = 0;
    std::int64_t time_ns = 0;
    std::uint64_t frame = 0;
};
std::mutex g_timers_mutex;
std::unordered_map<std::uint32_t, TimerState> g_timers;

std::int64_t monotonic_ns() {
    timespec now{};
    ::clock_gettime(CLOCK_MONOTONIC, &now);
    return static_cast<std::int64_t>(now.tv_sec) * 1'000'000'000 + now.tv_nsec;
}

// debug.zb.frame_clock 0 gives the game its own arithmetic back, for comparison.
bool enabled() {
    static const bool value = [] {
        const char* text = std::getenv("ZB_FRAME_CLOCK");
#ifdef __ANDROID__
        char property[PROP_VALUE_MAX] = {};
        if (text == nullptr && __system_property_get("debug.zb.frame_clock", property) > 0) text = property;
#endif
        return text == nullptr || std::strcmp(text, "0") != 0;
    }();
    return value;
}

}  // namespace

void FrameClock::restart(std::int64_t now_ns) {
    interval_count_ = 0;
    time_ns_ = std::max(time_ns_, now_ns);
}

void FrameClock::frame(std::int64_t now_ns) {
    const std::int64_t interval = now_ns - last_start_ns_;
    const bool first = last_start_ns_ == 0;
    last_start_ns_ = now_ns;
    const auto period = static_cast<double>(period_ns_);
    if (first || period_ns_ <= 0 || interval > kPauseNs || static_cast<double>(interval) > kMaxDistance * period) {
        restart(now_ns);
        return;
    }

    intervals_[interval_count_++ % kHistory] = interval;
    const std::size_t known = std::min(interval_count_, kHistory);
    std::int64_t sum = 0;
    for (std::size_t i = 0; i < known; ++i) sum += intervals_[i];
    const double pace = static_cast<double>(sum) / static_cast<double>(known) / period;  // refreshes per frame
    if (pace < 0.9) {
        // Faster than the display: not waiting for it, or the period is wrong.
        time_ns_ = std::max(time_ns_, now_ns);
        return;
    }

    const double usual = std::max(1.0, std::floor(pace + 0.15));
    const double slack = std::abs(pace - std::round(pace)) < 0.15 ? kSteadySlack : kUnevenSlack;
    const double behind = static_cast<double>(now_ns - time_ns_) / period - usual;
    double step = usual;
    if (std::abs(behind) > kMaxDistance) {
        restart(now_ns);
        return;
    }
    if (behind > slack) {
        step += std::round(behind);
    } else if (behind < -slack) {
        step -= 0.25;
    } else {
        step += behind * kFollow;
    }
    time_ns_ += static_cast<std::int64_t>(step * period);
}

void frame_clock_boundary() {
    if (!enabled()) return;
    PresentingThread& self = t_presenting;
    self.presents = true;
    ++self.frame;
    self.clock.set_refresh_period(g_refresh_period_ns.load(std::memory_order_relaxed));
    self.clock.frame(monotonic_ns());
}

void set_display_refresh_rate(float hz) {
    const std::int64_t period = hz >= 20.0f && hz <= 1000.0f ? static_cast<std::int64_t>(1e9 / hz) : 0;
    if (g_refresh_period_ns.exchange(period, std::memory_order_relaxed) != period) {
        log("frame clock: display refresh rate %.2f Hz", static_cast<double>(hz));
    }
}

void serve_frame_time(GuestThread& thread) {
    auto& regs = thread.regs();
    const auto reading_ms = static_cast<std::int32_t>(regs[0]);
    const auto last_reading_ms = static_cast<std::int32_t>(regs[2]);
    std::int64_t advance = (static_cast<std::int64_t>(reading_ms) - last_reading_ms) * 1'000'000;
    if (enabled()) {
        const PresentingThread& self = t_presenting;
        std::lock_guard<std::mutex> lock(g_timers_mutex);
        TimerState& timer = g_timers[regs[1]];
        // A timer advanced twice in one frame, or on a thread that shows nothing, has only real time.
        const bool in_frame = self.presents && timer.frame != self.frame;
        const std::int64_t time = in_frame ? self.clock.time() : monotonic_ns();
        if (timer.time_ns != 0 && timer.reading_ms == last_reading_ms) advance = time - timer.time_ns;
        timer.reading_ms = reading_ms;
        timer.time_ns = std::max(timer.time_ns, time);
        timer.frame = self.frame;
    }
    const float seconds = static_cast<float>(static_cast<double>(std::clamp<std::int64_t>(advance, 0, kMaxAdvanceNs)) * 1e-9);
    std::memcpy(&regs[0], &seconds, sizeof seconds);
}

}  // namespace zb
