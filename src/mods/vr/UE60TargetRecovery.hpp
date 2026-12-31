#pragma once

#include <cstdint>

namespace uevr::ue60 {

enum class MissingSlate { Legacy, Retry, RecoverPublished };

enum class GlorySource : uint8_t { None, Native, Warming, Split };

struct GloryFrame {
    GlorySource source{};
    uintptr_t scene{};
    uint64_t ui_generation{};
    uintptr_t released_color{};
    bool bridge{};
};

// A receipt describes the *last submitted OpenXR projection*, not a reusable
// game resource or an authorization to consume a retired Native Fix packet.
struct GloryReceipt {
    GloryFrame frame{};
    uint64_t session_generation{}, wait{};
    int64_t predicted{};
    uintptr_t space{};

    constexpr bool permits(const GloryFrame& next, uint64_t session, uint64_t sequence,
        int64_t display, uintptr_t stage, uintptr_t color) const noexcept {
        const bool switch_on = next.source == GlorySource::Split && frame.source == GlorySource::Warming;
        const bool switch_off = next.source == GlorySource::Native && frame.source == GlorySource::Split;
        return (switch_on || switch_off) && !frame.bridge && !next.released_color &&
            frame.scene && frame.scene == next.scene && frame.ui_generation && frame.ui_generation == next.ui_generation &&
            color && frame.released_color == color && stage && space == stage &&
            session && session_generation == session && wait && sequence > wait && sequence - wait == 1 &&
            predicted > 0 && display > predicted && display - predicted <= 75'000'000;
    }
};

// During Glory's initial setup and ResizeBuffers, Slate can still be drawing
// across the packed eyes. Bound the wait even if no SDR route ever publishes.
class GlorySlateWarmup {
public:
    bool pending() const noexcept { return !finished; }
    void reset() noexcept {
        // Repeated setup attempts must not renew an outstanding wait.
        if (finished) { *this = {}; }
    }
    bool defer(bool eligible, bool ready, uint64_t now_ms) noexcept {
        if (finished) { return false; }
        if (!eligible || (ready && (!attempts || saw_ready)) ||
            attempts >= 16 || (attempts && now_ms - started_ms >= 450)) {
            finished = true;
            return false;
        }
        if (!attempts) { started_ms = now_ms; }
        ++attempts;
        // Publication precedes the first redirected draw. Let that draw
        // pass through Present before exposing the new UI to the headset.
        saw_ready = ready;
        return true;
    }
private:
    uint64_t started_ms{};
    uint8_t attempts{};
    bool saw_ready{}, finished{};
};

constexpr MissingSlate missing_slate(bool managed_openxr, uint64_t generation) noexcept {
    if (!managed_openxr) { return MissingSlate::Legacy; }
    return generation ? MissingSlate::RecoverPublished : MissingSlate::Retry;
}

// First binding has nothing to retire. A same-size replacement and a repair
// of missing views both destroy descriptor heaps, even without a resize.
constexpr bool replacing_borrowed_scene(const void* bound, const void* incoming, bool views_ready) noexcept {
    return bound && (bound != incoming || !views_ready);
}

enum class PendingTarget { None, Scene, Slate };

template<class Retired>
PendingTarget pending_target(bool replace_scene, bool replace_slate, Retired&& retired) {
    if ((!replace_scene && !replace_slate) || retired()) { return PendingTarget::None; }
    return replace_scene ? PendingTarget::Scene : PendingTarget::Slate;
}

} // namespace uevr::ue60
