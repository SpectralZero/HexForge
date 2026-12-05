// timer_scale.hpp — monotonic, reversible time scaling (Phase D).
//
// The math that a QueryPerformanceCounter / GetTickCount64 hook needs is kept
// separate from the hook so it is fully unit-tested. The single hard rule: the
// scaled time published to the target must be MONOTONIC. A scaled clock that
// moves backwards makes engines see time travel (physics, audio, animation all
// break). `scale_time` therefore never returns less than `last`, even when the
// rate is small or the underlying counter briefly jitters.
#pragma once

#include <cstdint>

namespace hx {

struct TimerScaleState {
    int64_t  origin = 0;      // real counter value when scaling was enabled
    int64_t  last   = 0;      // last published scaled value (monotonic guard)
    double   rate   = 1.0;    // >1 speeds the target up, <1 slows it down
    bool     started = false;
};

// Clamp a requested rate to the supported, safe envelope [0.25, 4.0]. A rate
// outside this range desyncs audio/physics too violently to offer.
double clamp_timer_rate(double rate);

// Publish the next scaled value for a real counter reading `real`.
//   scaled = origin + (real - origin) * rate, floored at state.last.
// The first call seeds origin/last from `real`. Sets state.started.
int64_t scale_time(TimerScaleState& state, int64_t real, double rate);

} // namespace hx
