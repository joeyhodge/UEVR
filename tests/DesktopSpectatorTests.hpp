#pragma once

#include "mods/vr/DesktopSpectator.hpp"

namespace desktop_spectator_tests {

template <typename Expect>
void run(Expect&& expect) {
    using namespace uevr::desktop_spectator;
    expect(eye_from_config(0) == Eye::automatic && eye_from_config(1) == Eye::left &&
        eye_from_config(2) == Eye::right && eye_from_config(-1) == Eye::automatic &&
        eye_from_config(3) == Eye::automatic, "spectator eye uses separate stable profile IDs");
    expect(select({.packed_native = true}) == Source::right_half &&
        select({.packed_native = true, .native_fix = true,
            .current_right_capture = true}) == Source::left_half, "Auto keeps the legacy packed and Native Fix sides");
    expect(select({.requested = Eye::left, .packed_native = true}) == Source::left_half &&
        select({.requested = Eye::right, .auto_left = true, .packed_native = true}) == Source::right_half,
        "explicit eyes select from the verified packed scene");
    expect(select({.requested = Eye::right, .auto_left = true, .packed_native = true,
            .native_fix = true, .current_right_capture = true}) == Source::native_fix_right &&
        select({.requested = Eye::right, .auto_left = true, .packed_native = true,
            .native_fix = true, .current_right_capture = false}) == Source::left_half &&
        select({.requested = Eye::left, .auto_left = true, .packed_native = true,
            .native_fix = true, .current_right_capture = true}) == Source::left_half,
        "Native Fix Right uses only a current capture, never the unproven packed right half");
    expect(select({.requested = Eye::right, .auto_left = true, .current_right_capture = true}) == Source::left_half &&
        select({.requested = Eye::left, .packed_native = false}) == Source::right_half &&
        select({.requested = Eye::right, .single_view = true, .auto_left = true}) == Source::whole,
        "unverified, sequential and single-view sources retain their existing routing");
    expect(matches_packed_extent(4944, 2416, 2472, 2416) &&
        !matches_packed_extent(2472, 2416, 2472, 2416) &&
        !matches_packed_extent(4944, 2415, 2472, 2416) &&
        !matches_packed_extent(0, 0, 0, 0), "manual selection requires the active packed extent");

    const auto left = source_rect(4608, 1080, Source::left_half);
    const auto right = source_rect(4608, 1080, Source::right_half);
    const auto capture = source_rect(2304, 1080, Source::native_fix_right);
    expect(left == Rect{0, 0, 2304, 1080} && right == Rect{2304, 0, 4608, 1080} &&
        capture == Rect{0, 0, 2304, 1080}, "a separate captured eye is not split again");
    if (left && right && capture) {
        expect(center_crop(*left, 1920, 1080) == Rect{192, 0, 2112, 1080} &&
            center_crop(*right, 1920, 1080) == Rect{2496, 0, 4416, 1080} &&
            center_crop(*capture, 1920, 1080) == Rect{192, 0, 2112, 1080},
            "horizontal crop stays in the chosen eye on a narrower desktop");
        expect(center_crop(*right, 3840, 1080) == Rect{2304, 216, 4608, 864},
            "vertical crop does not change the right eye's x origin");
        expect(center_crop(*right, 1, 10000) == Rect{3455, 0, 3456, 1080},
            "extreme output aspect preserves a non-empty in-eye crop");
    }
    expect(!source_rect(0, 1080, Source::whole) && !source_rect(1, 1080, Source::right_half) &&
        !source_rect(UINT64_MAX, 1080, Source::left_half) && !center_crop({0, 0, 8, 8}, 0, 8) &&
        !center_crop({8, 0, 8, 8}, 8, 8), "minimized and invalid extents cannot produce an out-of-range crop");
    const auto odd_right = source_rect(11, 5, Source::right_half);
    expect(odd_right == Rect{5, 0, 11, 5} && center_crop({5, 0, 11, 5}, 1, 1) == Rect{5, 0, 10, 5},
        "odd-width packed sources keep the crop inside the right half");
    expect(!capture_read_retired(0, 1) && !capture_read_retired(7, 8) &&
        capture_read_retired(8, 8) && capture_read_retired(9, 8) &&
        !capture_read_retired(UINT64_MAX, 8) && !capture_read_retired(9, 0),
        "only proven draw fence completion retires the borrowed Native Fix source");
}

} // namespace desktop_spectator_tests
