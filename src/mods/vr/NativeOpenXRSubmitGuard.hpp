#pragma once

#include "NativeFrameDiagnostics.hpp"

namespace uevr::openxr_submit_guard {

constexpr bool recent_consumed_stale_packet(int64_t render_delta, uint32_t engine_delta, bool same_engine,
    uint64_t serial, uint64_t consumed_serial) {
    // Isolate short cadence misses, not a long loss of renderer packets or a reset.
    return serial != 0 && serial == consumed_serial && render_delta > 0 && engine_delta > 0 && engine_delta <= 2 &&
        !native_frame::frame_window(render_delta, engine_delta, same_engine).accepted();
}

struct StaleCapture {
    uint64_t generation{}, serial{};

    constexpr bool may_withhold(uint64_t cached_generation, bool cached_capture_is_current,
        uint64_t last_guarded_serial) const {
        // Don't keep dropping the scene if a pause or loss of the producer stalls both clocks.
        return serial > last_guarded_serial && generation != 0 && generation == cached_generation && cached_capture_is_current;
    }
};

}
