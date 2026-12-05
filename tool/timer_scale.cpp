#include "timer_scale.hpp"

#include <cmath>

namespace hx {

double clamp_timer_rate(double rate) {
    if (!(rate > 0.0) || std::isnan(rate)) return 1.0;   // reject 0, negative, NaN
    if (rate < 0.25) return 0.25;
    if (rate > 4.0) return 4.0;
    return rate;
}

int64_t scale_time(TimerScaleState& state, int64_t real, double rate) {
    state.rate = clamp_timer_rate(rate);
    if (!state.started) {
        state.origin = real;
        state.last = real;
        state.started = true;
        return real;
    }

    // scaled = origin + (real - origin) * rate, computed in double then rounded.
    const double delta = (double)(real - state.origin);
    double scaledD = (double)state.origin + delta * state.rate;
    int64_t scaled = (int64_t)std::llround(scaledD);

    // Monotonic guard: never move the clock backwards. This is what keeps a
    // rate < 1 (slow motion) valid: the delta shrinks but the counter still only
    // ever increases (or holds), so no engine sees time go in reverse.
    if (scaled < state.last) scaled = state.last;
    state.last = scaled;
    return scaled;
}

} // namespace hx
