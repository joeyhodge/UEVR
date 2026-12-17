#pragma once

#include "DuneWorldOffMenu.hpp"

namespace uevr::dune_menu {

struct Frame {
    Observation owner{};
    uint64_t session_generation{};
    int64_t display_time{};
    uint64_t serial{};
    uint64_t wait_sequence{};
    bool should_render{};
};

constexpr bool same_frame(const Frame& frame, uint64_t session_generation, uint64_t wait_sequence) {
    return frame.serial && frame.session_generation && frame.session_generation == session_generation &&
        frame.display_time > 0 && frame.wait_sequence && frame.wait_sequence == wait_sequence;
}

constexpr bool same_lease(const Frame& expected, const Frame& value) {
    return expected.serial && expected.serial == value.serial &&
        same_frame(value, expected.session_generation, expected.wait_sequence) &&
        expected.display_time == value.display_time && expected.should_render == value.should_render &&
        same_owner(expected.owner, value.owner);
}

// UI-only waits cannot authorize a retained 3D scene. Keep this floor after
// closing the menu; the next real family must have consumed a newer XR pose.
struct SceneCutoff {
    int64_t display_time{};
    void observe(int64_t value) { if (value > display_time) { display_time = value; } }
    bool allows(int64_t value) const { return display_time == 0 || value > display_time; }
    void reset() { display_time = 0; }
};

constexpr bool ui_extent(uint64_t width, uint32_t height, uint16_t array_size, uint16_t mips,
    uint32_t samples, uint64_t destination_width, uint32_t destination_height) {
    return width > 0 && width <= 16384 && height > 0 && height <= 16384 &&
        width == destination_width && height == destination_height && array_size == 1 && mips == 1 && samples == 1;
}

} // namespace uevr::dune_menu
