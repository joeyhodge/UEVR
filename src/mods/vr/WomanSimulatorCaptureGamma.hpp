#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>

namespace uevr::womansim_gamma {

// Only for the image accepted by is_womansim_ue561_owned_capture_image.
inline constexpr uintptr_t viewport_table = 0x8116cc8; // FSceneViewport's FRenderTarget base
inline constexpr uintptr_t viewport_gamma_getter = 0x42a87f0;
inline constexpr uintptr_t viewport_gamut_getter = 0x42a87e0;
inline constexpr uintptr_t viewport_format_getter = 0x42a8810;
inline constexpr uintptr_t engine_gamma_getter = 0x43d53e0;
inline constexpr uintptr_t engine_pointer = 0x9a16398;
inline constexpr uintptr_t owner_table = 0x8152280;
inline constexpr uintptr_t owner_gamma_getter = 0x4396270;
inline constexpr uintptr_t target_gamma_offset = 0x140;

inline constexpr std::array<uint8_t, 23> viewport_gamma_code{
    0x80, 0xb9, 0x00, 0x03, 0x00, 0x00, 0x00, 0x74, 0x09, 0xf3, 0x0f, 0x10,
    0x81, 0xfc, 0x02, 0x00, 0x00, 0xc3, 0xe9, 0xd9, 0xcb, 0x12, 0x00};
inline constexpr std::array<uint8_t, 7> viewport_gamut_code{0x8b, 0x81, 0xf4, 0x02, 0x00, 0x00, 0xc3};
inline constexpr std::array<uint8_t, 7> viewport_format_code{0x8b, 0x81, 0xf8, 0x02, 0x00, 0x00, 0xc3};
inline constexpr std::array<uint8_t, 29> engine_gamma_code{
    0x48, 0x8b, 0x05, 0xb1, 0x0f, 0x64, 0x05, 0x48, 0x85, 0xc0, 0x75, 0x09,
    0xf3, 0x0f, 0x10, 0x05, 0x5c, 0xe1, 0x21, 0x03, 0xc3,
    0xf3, 0x0f, 0x10, 0x88, 0x9c, 0x0d, 0x00, 0x00};
inline constexpr std::array<uint8_t, 50> owner_gamma_code{
    0x40, 0x53, 0x48, 0x83, 0xec, 0x20, 0xf3, 0x0f, 0x10, 0x81, 0x40, 0x01,
    0x00, 0x00, 0x48, 0x8b, 0xd9, 0x0f, 0x2f, 0x05, 0x00, 0x73, 0x58, 0x03,
    0x77, 0x2e, 0x48, 0x8b, 0x01, 0xff, 0x90, 0xd0, 0x03, 0x00, 0x00,
    0x2c, 0x09, 0x3c, 0x01, 0x76, 0x17, 0xf6, 0x83, 0x62, 0x01, 0x00, 0x00,
    0x01, 0x75, 0x0e};

template <typename Read>
std::optional<float> match_unbound_linear_capture(
    uintptr_t base, uintptr_t viewport, uintptr_t owner, const Read& read)
{
    const auto in_range = [](uintptr_t address, size_t extent) {
        return address != 0 && address % alignof(uintptr_t) == 0 &&
            address <= (std::numeric_limits<uintptr_t>::max)() - extent;
    };
    if (!in_range(base, engine_pointer + sizeof(uintptr_t)) ||
        !in_range(viewport, 0x301) || !in_range(owner, 0x169) || viewport == owner) {
        return std::nullopt;
    }
    const auto matches = [&](uintptr_t address, const auto& expected) {
        auto actual = expected;
        return read(address, actual) && actual == expected;
    };
    if (!matches(viewport, base + viewport_table) || !matches(owner, base + owner_table) ||
        !matches(base + viewport_table + 0x30, base + viewport_gamma_getter) ||
        !matches(base + viewport_table + 0x38, base + viewport_gamut_getter) ||
        !matches(base + viewport_table + 0x40, base + viewport_format_getter) ||
        !matches(base + owner_table + 0x3e0, base + owner_gamma_getter) ||
        !matches(base + viewport_gamma_getter, viewport_gamma_code) ||
        !matches(base + viewport_gamut_getter, viewport_gamut_code) ||
        !matches(base + viewport_format_getter, viewport_format_code) ||
        !matches(base + owner_gamma_getter, owner_gamma_code)) {
        return std::nullopt;
    }

    uint8_t override_gamma{}, render_flags{};
    if (!matches(viewport + 0x2f4, uint32_t{0}) || // sRGB_D65
        !matches(viewport + 0x2f8, uint32_t{0}) || // SDR_sRGB
        !read(viewport + 0x300, override_gamma) || override_gamma > 1 ||
        !matches(owner + target_gamma_offset, float{0}) ||
        !read(owner + 0x162, render_flags) || (render_flags & 1) == 0 || // bForceLinearGamma
        !matches(owner + 0x163, uint8_t{2}) || // RTF_RGBA8
        !matches(owner + 0x168, uint8_t{0})) { // PF_Unknown: no format override
        return std::nullopt;
    }

    float gamma{};
    if (override_gamma) {
        if (!read(viewport + 0x2fc, gamma)) { return std::nullopt; }
    } else {
        uintptr_t engine{};
        if (!matches(base + engine_gamma_getter, engine_gamma_code) ||
            !read(base + engine_pointer, engine) || !in_range(engine, 0xda0) ||
            !read(engine + 0xd9c, gamma)) {
            return std::nullopt;
        }
    }

    if (!(gamma > 1.001f && gamma <= 4.0f)) { return std::nullopt; }
    return gamma;
}

} // namespace uevr::womansim_gamma
