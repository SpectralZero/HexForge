/*
 * test_timer_scale.cpp — monotonic reversible time scaling (Phase D core).
 *
 * The hook that publishes a scaled clock must never move time backwards. These
 * checks fuzz the pure math: any rate, any jittery real counter, the published
 * value is monotonic non-decreasing and rate clamps to the safe envelope.
 */
#include "test_trainer.hpp"
#include "../tool/timer_scale.hpp"

#include <cstdint>
#include <string>

void test_timer_scale(const std::function<void(bool, const std::string&)>& check) {
    // Rate clamp.
    check(hx::clamp_timer_rate(1.0) == 1.0, "timer scale: rate 1.0 is allowed");
    check(hx::clamp_timer_rate(0.0) == 1.0, "timer scale: rate 0 is rejected to 1.0");
    check(hx::clamp_timer_rate(-2.0) == 1.0, "timer scale: negative rate is rejected to 1.0");
    check(hx::clamp_timer_rate(100.0) == 4.0, "timer scale: an extreme fast rate clamps to 4.0");
    check(hx::clamp_timer_rate(0.01) == 0.25, "timer scale: an extreme slow rate clamps to 0.25");

    // 1.0 is identity.
    {
        hx::TimerScaleState s;
        check(hx::scale_time(s, 1000, 1.0) == 1000, "timer scale: first sample seeds the origin");
        check(hx::scale_time(s, 1100, 1.0) == 1100, "timer scale: rate 1.0 is identity");
        check(hx::scale_time(s, 1200, 1.0) == 1200, "timer scale: rate 1.0 stays identity");
    }

    // Fast: 2.0 advances twice as fast from the origin.
    {
        hx::TimerScaleState s;
        hx::scale_time(s, 0, 2.0);
        check(hx::scale_time(s, 100, 2.0) == 200, "timer scale: rate 2.0 doubles the delta");
        check(hx::scale_time(s, 200, 2.0) == 400, "timer scale: rate 2.0 keeps doubling");
    }

    // Slow: 0.5 advances half as fast, still monotonic non-decreasing.
    {
        hx::TimerScaleState s;
        hx::scale_time(s, 0, 0.5);
        const int64_t a = hx::scale_time(s, 100, 0.5);
        const int64_t b = hx::scale_time(s, 200, 0.5);
        check(a == 50 && b == 100, "timer scale: rate 0.5 halves the delta");
    }

    // Monotonicity fuzz: a jittery real counter must never push the published
    // value backwards, for any rate in the envelope.
    {
        const double rates[] = {0.25, 0.5, 1.0, 1.7, 4.0};
        bool allMono = true;
        for (double rate : rates) {
            hx::TimerScaleState s;
            int64_t real = 5000;
            int64_t prev = hx::scale_time(s, real, rate);
            for (int i = 0; i < 5000; ++i) {
                // Mostly advancing, occasionally jittering/stalling.
                int step = (i % 97 == 0) ? -3 : (i % 13 == 0 ? 0 : 1 + (i % 5));
                real += step;
                int64_t v = hx::scale_time(s, real, rate);
                if (v < prev) { allMono = false; break; }
                prev = v;
            }
        }
        check(allMono, "timer scale: the published clock is monotonic under jitter for every rate");
    }

    // A stalled real counter holds (never regresses) the published value.
    {
        hx::TimerScaleState s;
        hx::scale_time(s, 1000, 0.25);
        int64_t v1 = hx::scale_time(s, 1000, 0.25);
        int64_t v2 = hx::scale_time(s, 1000, 0.25);
        check(v1 == v2 && v2 >= 1000, "timer scale: a stalled real counter holds the clock");
    }
}
