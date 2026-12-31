#pragma once

#include <array>
#include <cstdint>
#include <optional>

namespace uevr::quadview::shipping427 {
inline constexpr uintptr_t aa_offset = 0x15f0;
inline constexpr uintptr_t exposure_owner = 0x1668;

// TAA at native resolution only. A custom upscaler can override the CVar,
// so the family interfaces and resolved methods are checked separately.
constexpr bool allow_aa(std::optional<int> method, bool reviewed, std::optional<int> upsample) {
    return method == 0 || method == 1 || (reviewed && method == 2 && upsample == 0);
}

struct Resolve {
    int32_t aa{}, screen_method{};
    constexpr bool accepts(int requested) const {
        // bRealtimeUpdate, the show flags and quality can downgrade TAA.
        return screen_method == 0 && aa >= 0 && aa <= requested && requested <= 2;
    }
    bool operator==(const Resolve&) const = default;
};
static_assert(sizeof(Resolve) == 8);

enum class Exposure { reject, unchanged, pair_focus };

// UE4.27 FFakeStereo: passes 1/3 run adaptation. Secondary passes
// normally select Views[0], even pass 4. Never point both writers at
// the same history. Only the focus reader can need a different owner.
constexpr Exposure exposure_plan(int count, const std::array<uintptr_t,4>& states,
                                 const std::array<uintptr_t,4>& owners) {
    if (count != 2 && count != 4) { return Exposure::reject; }
    for (int i=0; i<count; ++i) {
        if (!states[i]) { return Exposure::reject; }
        for (int j=0; j<i; ++j) {
            if (states[i] == states[j]) { return Exposure::reject; }
        }
        if (i == 3 && owners[i] == states[0]) { return Exposure::pair_focus; }
        if (owners[i] != states[i & ~1]) { return Exposure::reject; }
    }
    return Exposure::unchanged;
}
} // namespace uevr::quadview::shipping427
