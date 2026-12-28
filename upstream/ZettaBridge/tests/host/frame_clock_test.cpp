// FrameClock: game time against the refreshes a display shows frames at, with explicit times.
#include <cmath>
#include <cstdint>
#include <cstdlib>

#include "check.h"
#include "zb/frame_clock.h"

namespace {

constexpr std::int64_t kStart = 5'000'000'000;

std::int64_t period(double hz) { return static_cast<std::int64_t>(1e9 / hz); }

// Frame starts scattered around their refresh the way the CPU scatters them: -40%..40% of one.
double scatter(int i) { return (static_cast<double>((i * 7919) % 81) - 40.0) / 100.0; }

// Runs `frames` frames that each take `refreshes` refreshes and returns how many steps, after a
// settling time, were off by more than a tenth of a refresh.
int uneven_steps(double hz, int refreshes, int frames) {
    zb::FrameClock clock;
    const std::int64_t p = period(hz);
    clock.set_refresh_period(p);
    std::int64_t last = 0;
    int uneven = 0;
    for (int i = 0; i < frames; ++i) {
        const std::int64_t now = kStart + p * refreshes * i + static_cast<std::int64_t>(scatter(i) * static_cast<double>(p));
        clock.frame(now);
        const std::int64_t time = clock.time();
        CHECK(time >= last);
        CHECK(std::llabs(time - now) < 3 * p);  // never far from real time
        if (i > 32 && std::llabs(time - last - p * refreshes) > p / 10) ++uneven;
        last = time;
    }
    return uneven;
}

}  // namespace

int main() {
    // Every frame one refresh after the last, or a steady two: even steps, whatever the scatter.
    for (const double hz : {60.0, 90.0, 120.0, 165.0}) {
        CHECK(uneven_steps(hz, 1, 2000) == 0);
        CHECK(uneven_steps(hz, 2, 2000) == 0);
    }

    const std::int64_t p = period(60);
    {
        // One frame three refreshes late: the clock takes it in one step and goes on evenly.
        zb::FrameClock clock;
        clock.set_refresh_period(p);
        std::int64_t now = kStart;
        for (int i = 0; i < 100; ++i) clock.frame(now += p);
        const std::int64_t before = clock.time();
        clock.frame(now += 4 * p);
        CHECK(std::llabs(clock.time() - before - 4 * p) < p / 10);
        const std::int64_t after = clock.time();
        clock.frame(now += p);
        CHECK(std::llabs(clock.time() - after - p) < p / 10);
    }
    {
        // A pause (the game in the background) restarts at real time.
        zb::FrameClock clock;
        clock.set_refresh_period(p);
        std::int64_t now = kStart;
        for (int i = 0; i < 100; ++i) clock.frame(now += p);
        clock.frame(now += 5'000'000'000);
        CHECK(clock.time() == now);
    }
    {
        // A steady rate that does not divide the refresh rate keeps up with real time.
        zb::FrameClock clock;
        clock.set_refresh_period(p);
        std::int64_t now = kStart;
        std::int64_t last = 0;
        for (int i = 0; i < 3000; ++i) {
            clock.frame(now += p * 14 / 10);
            CHECK(clock.time() > last);
            CHECK(std::llabs(clock.time() - now) < 2 * p);
            last = clock.time();
        }
    }
    {
        // No refresh rate, or frames faster than the display: real time.
        zb::FrameClock unknown;
        unknown.frame(kStart);
        unknown.frame(kStart + 7'000'000);
        CHECK(unknown.time() == kStart + 7'000'000);
        zb::FrameClock fast;
        fast.set_refresh_period(p);
        std::int64_t now = kStart;
        for (int i = 0; i < 200; ++i) fast.frame(now += p / 3);
        CHECK(fast.time() == now);
    }
    {
        // The display changes from 60 to 120 Hz while the game runs.
        zb::FrameClock clock;
        clock.set_refresh_period(p);
        std::int64_t now = kStart;
        for (int i = 0; i < 100; ++i) clock.frame(now += p);
        clock.set_refresh_period(p / 2);
        for (int i = 0; i < 200; ++i) clock.frame(now += p / 2);
        const std::int64_t before = clock.time();
        clock.frame(now += p / 2);
        CHECK(std::llabs(clock.time() - before - p / 2) < p / 20);
        CHECK(std::llabs(clock.time() - now) < p);
    }
    return 0;
}
