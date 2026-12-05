#pragma once

#include <algorithm>
#include <cstdint>
#include <limits>
#include <optional>

namespace uevr::desktop_spectator {

enum class Eye : int32_t { automatic, left, right };
enum class Source { whole, left_half, right_half, native_fix_right };

constexpr Eye eye_from_config(int32_t value) noexcept {
    switch (static_cast<Eye>(value)) {
    case Eye::left: return Eye::left;
    case Eye::right: return Eye::right;
    default: return Eye::automatic;
    }
}

struct Choice {
    Eye requested{};
    bool single_view{};
    bool auto_left{};
    bool packed_native{};
    bool native_fix{};
    bool current_right_capture{};
};

constexpr Source select(Choice choice) noexcept {
    if (choice.single_view) { return Source::whole; }
    const auto automatic = choice.auto_left || choice.native_fix ? Source::left_half : Source::right_half;
    if (!choice.packed_native || choice.requested == Eye::automatic) { return automatic; }
    if (choice.requested == Eye::left) { return Source::left_half; }
    if (choice.native_fix) {
        // A packed Native Fix color target is not proof that its right half contains an eye.
        return choice.current_right_capture ? Source::native_fix_right : Source::left_half;
    }
    return Source::right_half;
}

constexpr bool matches_packed_extent(uint64_t width, uint32_t height, uint32_t eye_width, uint32_t eye_height) noexcept {
    return eye_width != 0 && eye_height != 0 && width == uint64_t{eye_width} * 2 && height == eye_height;
}

constexpr bool capture_read_retired(uint64_t completed, uint64_t submitted) noexcept {
    return submitted != 0 && completed != (std::numeric_limits<uint64_t>::max)() && completed >= submitted;
}

struct Rect {
    uint32_t left{}, top{}, right{}, bottom{};
    constexpr bool operator==(const Rect&) const noexcept = default;
};

constexpr std::optional<Rect> source_rect(uint64_t width, uint32_t height, Source source) noexcept {
    constexpr auto max_extent = (std::numeric_limits<int32_t>::max)();
    if (!width || !height || width > max_extent || height > max_extent) { return std::nullopt; }
    const auto w = static_cast<uint32_t>(width);
    if (source == Source::whole || source == Source::native_fix_right) { return Rect{0, 0, w, height}; }
    if (w < 2) { return std::nullopt; }
    const auto middle = w / 2;
    return source == Source::left_half ? Rect{0, 0, middle, height} : Rect{middle, 0, w, height};
}

constexpr std::optional<Rect> center_crop(Rect eye, uint64_t output_width, uint32_t output_height) noexcept {
    constexpr auto max_extent = (std::numeric_limits<int32_t>::max)();
    if (eye.left >= eye.right || eye.top >= eye.bottom || eye.right > max_extent || eye.bottom > max_extent ||
        !output_width || !output_height || output_width > max_extent || output_height > max_extent) {
        return std::nullopt;
    }

    const auto width = uint64_t{eye.right - eye.left};
    const auto height = uint64_t{eye.bottom - eye.top};
    const auto x = width * output_height;
    const auto y = height * output_width;
    if (x > y) {
        const auto crop_width = static_cast<uint32_t>((std::max)(uint64_t{1}, y / output_height));
        eye.left += static_cast<uint32_t>((width - crop_width) / 2);
        eye.right = eye.left + crop_width;
    } else if (x < y) {
        const auto crop_height = static_cast<uint32_t>((std::max)(uint64_t{1}, x / output_width));
        eye.top += static_cast<uint32_t>((height - crop_height) / 2);
        eye.bottom = eye.top + crop_height;
    }
    return eye;
}

} // namespace uevr::desktop_spectator
