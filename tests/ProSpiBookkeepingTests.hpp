#pragma once

#include "mods/vr/ProSpiBookkeeping.hpp"

namespace prospi_bookkeeping_tests {

template <class Require> void run(Require require) {
    using namespace uevr::prospi::bookkeeping;
    const CutValues values{35.f, 12.f, 0.9f, 1050.f};
    require(history_write(true, values, values) == HistoryWrite::record_cut,
        "new camera cuts are recorded even with identical displayed values");
    for (int i = 0; i < 1200; ++i) {
        require(history_write(false, values, values) == HistoryWrite::none,
            "a stable view does not acquire the history writer lock");
    }
    for (auto member : {&CutValues::raw_fov, &CutValues::actual_min_fov,
                        &CutValues::projection_multiplier, &CutValues::dolly_distance}) {
        auto changed = values;
        changed.*member += 1.f;
        require(history_write(false, values, changed) == HistoryWrite::refresh_front,
            "same camera keeps current displayed and calibration values");
    }
    auto unusual = values;
    unusual.raw_fov = std::bit_cast<float>(0x7fc00001u);
    require(history_write(false, unusual, unusual) == HistoryWrite::none,
        "unchanged bit pattern cannot refresh the history forever");

    WorldCullChanges cull;
    size_t reads{}, publications{};
    WorldCullValues input{};
    std::optional<WorldCullValues> settings{};
    const auto update = [&](bool enabled) {
        return cull.update(enabled, [&] { ++reads; return input; },
            [&](const std::optional<WorldCullValues>& value) { ++publications; settings = value; });
    };
    for (int i = 0; i < 600; ++i) {
        require(!update(false), "disabled cull stays unpublished");
    }
    require(reads == 0 && publications == 0, "disabled cull does not read or publish knobs");
    require(update(true) && settings == input, "enable sends a complete cull packet");
    for (int i = 0; i < 1200; ++i) {
        require(!update(true), "an unchanged enabled cull packet is not published again");
    }
    require(publications == 1, "only the first enabled tick publishes");
    input.horizontal_scale = 0;
    input.vertical_scale = 500.f;
    input.horizontal_cap = 0;
    input.vertical_cap = 100.f;
    input.lod_slope_scale = 0;
    input.lod_bias_offset = 50.f;
    input.horizontal_cap_enabled = false; input.vertical_cap_enabled = false;
    input.expand_depth = true; input.lod_override = true;
    require(update(true) && publications == 2 &&
        settings == WorldCullValues{0.001f, 128.f, 0.01f, 64.f, 0.0625f, 8.f, false, false, true, true},
        "the original clamp limits and all flags are preserved");
    input.vertical_scale = 1000.f;
    require(!update(true) && publications == 2, "equivalent clamped values are not republished");
    input.horizontal_cap_enabled = true;
    require(update(true) && publications == 3 && settings->horizontal_cap_enabled, "flag-only change publishes");
    require(update(false) && publications == 4 && !settings, "disable clears once");
    const auto reads_before = reads;
    input = WorldCullValues{0.25f, 0.125f, 0.5f, 0.5f, 0.25f, 0.35f, true, true, false, true};
    require(!update(false) && reads == reads_before, "edits while disabled are not published");
    require(update(true) && publications == 5 && settings == input, "re-enable picks up current values");
}

} // namespace prospi_bookkeeping_tests
