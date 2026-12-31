#pragma once
#include <chrono>
#include <cmath>
#include <optional>

namespace uevr::prospi {
// Sample the delta actually passed to UGameEngine::Tick, after any Synced
// redraw. It is not the number of XR images or a measurement of ball speed.
struct TickTiming {
    using Clock = std::chrono::steady_clock;
    struct Window {
        int mode{}, ticks{};
        double real{}, engine{};
    };
    Clock::time_point last{};
    Window current{};
    bool primed{};

    std::optional<Window> sample(Clock::time_point now, int mode, double delta) {
        const double elapsed = std::chrono::duration<double>(now-last).count();
        last = now;
        if (!primed || current.mode != mode || !(delta > 0 && delta <= 0.25) ||
            !(elapsed > 0 && elapsed <= 0.25)) {
            primed = true;
            current = {mode};
            return {};
        }
        ++current.ticks;
        current.real += elapsed;
        current.engine += delta;
        if (current.real < 3.0) { return {}; }
        const auto result = current;
        current = {mode};
        return result;
    }
};
}
