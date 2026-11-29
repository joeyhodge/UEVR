#pragma once

#include <algorithm>
#include <bit>
#include <cstdint>
#include <optional>

namespace uevr::prospi::bookkeeping {

inline constexpr bool same_value(float a, float b) noexcept {
    return std::bit_cast<uint32_t>(a) == std::bit_cast<uint32_t>(b);
}

struct CutValues {
    float raw_fov{}, actual_min_fov{}, projection_multiplier{1.f}, dolly_distance{};

    bool operator==(const CutValues& o) const noexcept {
        return same_value(raw_fov, o.raw_fov) && same_value(actual_min_fov, o.actual_min_fov) &&
            same_value(projection_multiplier, o.projection_multiplier) && same_value(dolly_distance, o.dolly_distance);
    }
};

enum class HistoryWrite { none, refresh_front, record_cut };

inline HistoryWrite history_write(bool record_cut, const CutValues& previous, const CutValues& current) noexcept {
    if (record_cut) { return HistoryWrite::record_cut; }
    return current == previous ? HistoryWrite::none : HistoryWrite::refresh_front;
}

struct WorldCullValues {
    float horizontal_scale{0.125f}, vertical_scale{0.125f};
    float horizontal_cap{0.5f}, vertical_cap{0.5f};
    float lod_slope_scale{1.f}, lod_bias_offset{};
    bool horizontal_cap_enabled{true}, vertical_cap_enabled{true}, expand_depth{}, lod_override{};

    bool operator==(const WorldCullValues& o) const noexcept {
        return horizontal_cap_enabled == o.horizontal_cap_enabled && vertical_cap_enabled == o.vertical_cap_enabled &&
            expand_depth == o.expand_depth && lod_override == o.lod_override &&
            same_value(horizontal_scale, o.horizontal_scale) && same_value(vertical_scale, o.vertical_scale) &&
            same_value(horizontal_cap, o.horizontal_cap) && same_value(vertical_cap, o.vertical_cap) &&
            same_value(lod_slope_scale, o.lod_slope_scale) && same_value(lod_bias_offset, o.lod_bias_offset);
    }
};

// Producer-thread cache only. Publish still owns the render-thread handoff.
class WorldCullChanges {
public:
    template <class Read, class Publish>
    bool update(bool enabled, Read read, Publish publish) {
        if (!enabled) {
            if (!m_published) { return false; }
            publish(std::nullopt);
            m_published.reset();
            m_input.reset();
            return true;
        }
        const auto input = read();
        if (m_input && *m_input == input) { return false; }
        const WorldCullValues clamped{
            std::clamp(input.horizontal_scale, 0.001f, 128.f),
            std::clamp(input.vertical_scale, 0.001f, 128.f),
            std::clamp(input.horizontal_cap, 0.01f, 64.f),
            std::clamp(input.vertical_cap, 0.01f, 64.f),
            std::clamp(input.lod_slope_scale, 0.0625f, 4.f),
            std::clamp(input.lod_bias_offset, -8.f, 8.f),
            input.horizontal_cap_enabled, input.vertical_cap_enabled, input.expand_depth, input.lod_override,
        };
        if (m_published && *m_published == clamped) { m_input = input; return false; }
        publish(clamped);
        m_published = clamped;
        m_input = input;
        return true;
    }

private:
    std::optional<WorldCullValues> m_input, m_published;
};

} // namespace uevr::prospi::bookkeeping
