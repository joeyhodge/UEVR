#pragma once

#include <array>
#include <cstdint>
#include <cstring>
#include <optional>
#include <sdk/BoundedDiscovery.hpp>

namespace uevr::ue60 {
struct StockStereo {
    uintptr_t primary{}, manager{};
    uint32_t member{}; // Zero for a standalone constructor, which has no GEngine assignment.
};

// A Win64 compiler can inline the complete constructor into InitializeHMDDevice.
// Require both vptr stores and publication of the same object's shared owner in
// one unwind range. Do not call the enclosing function or any interior address.
inline std::optional<StockStereo> inlined_stereo(const sdk::discovery::Memory& memory,
    uintptr_t begin, size_t length) noexcept {
    constexpr size_t tables = 0x148, publish = 0xb09;
    std::array<uint8_t, 21> setup{};
    std::array<uint8_t, 29> assign{};
    if (length < publish + assign.size() || begin < 0x10000 || begin > UINTPTR_MAX - length ||
        !memory.load(begin + tables, setup) || !memory.load(begin + publish, assign)) { return {}; }
    constexpr uint8_t lea[]{0x48,0x8d,0x05};
    constexpr uint8_t primary[]{0x48,0x89,0x07,0x48,0x8d,0x05};
    constexpr uint8_t secondary[]{0x48,0x89,0x47,0x08};
    constexpr uint8_t object[]{0x48,0x89,0xbe};
    constexpr uint8_t previous[]{0x48,0x8b,0xbe};
    constexpr uint8_t control[]{0x48,0x89,0xd9,0x48,0x39,0xfb,0x74,0x4f,0x48,0x89,0x9e};
    if (std::memcmp(setup.data(), lea, sizeof(lea)) ||
        std::memcmp(setup.data()+7, primary, sizeof(primary)) ||
        std::memcmp(setup.data()+17, secondary, sizeof(secondary)) ||
        std::memcmp(assign.data(), object, sizeof(object)) ||
        std::memcmp(assign.data()+7, previous, sizeof(previous)) ||
        std::memcmp(assign.data()+14, control, sizeof(control))) { return {}; }

    int32_t a{}, b{};
    uint32_t offset{}, old_control{}, new_control{};
    std::memcpy(&a, setup.data()+3, 4);
    std::memcpy(&b, setup.data()+13, 4);
    std::memcpy(&offset, assign.data()+3, 4);
    std::memcpy(&old_control, assign.data()+10, 4);
    std::memcpy(&new_control, assign.data()+25, 4);
    const auto first = sdk::discovery::relative_address(begin + tables + 7, a);
    const auto second = sdk::discovery::relative_address(begin + tables + 17, b);
    if (!first || !second || !*first || !*second || *first == *second || (*first | *second) % 8 ||
        offset < 0x100 || offset > 0x1ff0 || offset % 8 ||
        old_control != offset + 8 || new_control != old_control) { return {}; }
    return StockStereo{*first, *second, offset};
}

inline std::optional<uintptr_t> live_stereo(const sdk::discovery::Memory& memory, uintptr_t engine,
    uintptr_t member, const StockStereo& expected) noexcept {
    if (engine < 0x10000 || engine > UINTPTR_MAX - 0x2000 || member < 0x100 || member > 0x1ff0 ||
        member % 8 || (expected.member && member != expected.member) ||
        !expected.primary || !expected.manager || expected.primary == expected.manager) { return {}; }
    using Pair = std::array<uintptr_t, 2>;
    Pair pair{}, tables{}, current{};
    uintptr_t owner{};
    if (!memory.load(engine + member, pair) || pair[0] < 0x10000 || pair[1] < 0x10000 ||
        (pair[0] | pair[1]) % 8 || pair[1] > UINTPTR_MAX - 16 ||
        !memory.load(pair[0], tables) || tables[0] != expected.primary || tables[1] != expected.manager ||
        !memory.load(pair[1] + 16, owner) || owner != pair[0] ||
        !memory.load(engine + member, current) || current != pair) { return {}; }
    return pair[0];
}
} // namespace uevr::ue60
