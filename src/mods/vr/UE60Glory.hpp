#pragma once

#include <array>
#include <cstdint>
#include <limits>
#include <span>
#include <sdk/BoundedDiscovery.hpp>

namespace uevr::ue60::glory {
inline constexpr uintptr_t image_size = 0xff8f000;
inline constexpr uintptr_t draw_window = 0x45af5b0;
inline constexpr uintptr_t lookup = 0x45ac4e2;
inline constexpr uintptr_t hash_texture = 0x1312360;
inline constexpr uintptr_t native_getter = 0x6193690;

constexpr bool matches_image(uint32_t major_minor, uint32_t build, uint32_t stamp, size_t size) {
    return major_minor == 0x60000 && build == 0 && stamp == 0xf7748022 && size == image_size;
}

// Fingerprint only reviewed, relocation-free instruction ranges, once before
// installation. Do not infer a private ABI from the 6.0.0 version resource.
constexpr uint64_t fingerprint(std::span<const uint8_t> bytes) noexcept {
    uint64_t value = 14695981039346656037ull;
    for (auto byte : bytes) { value = (value ^ byte) * 1099511628211ull; }
    return value;
}
template<size_t Size>
inline bool code(const sdk::discovery::Memory& memory, uintptr_t base, uintptr_t offset, uint64_t expected) {
    static_assert(Size > 0 && Size <= 4096);
    if (!base || base > (std::numeric_limits<uintptr_t>::max)() - image_size ||
        offset > image_size - Size || !memory.executable ||
        !memory.executable(memory.context, base + offset, Size)) { return false; }
    std::array<uint8_t, Size> bytes{};
    return memory.load(base + offset, bytes) && fingerprint(bytes) == expected;
}

inline bool owned_texture(const sdk::discovery::Memory& memory, uintptr_t base) {
    // Resource constructor: two vtables, owner and extent. D3D12 getter:
    // resource at +d0, native at +20. Never execute its linked-GPU fallback.
    return code<0xf2>(memory, base, 0x415badc, 0xda5acc26f2296fe9ull) &&
        code<0x4a>(memory, base, native_getter, 0xe15a380be49b9d20ull);
}

inline bool layered_window(const sdk::discovery::Memory& memory, uintptr_t base, uintptr_t owner) {
    // Both viewport calls belong to this window. In the inlined registration
    // the lookup, equality test and pooled wrapper all consume the same R13.
    return base && owner == base + draw_window &&
        code<0x196>(memory, base, 0x45af7c0, 0x1f482cf9191dd13full) &&
        code<0x366>(memory, base, 0x45ac290, 0x13462b3ad15d05c6ull);
}

struct Window {
    uintptr_t graph{}, inputs{};
    bool accepts(uintptr_t candidate_graph, uintptr_t candidate_inputs, uintptr_t texture,
                 uintptr_t scene, uintptr_t output) const noexcept {
        return graph && graph == candidate_graph && inputs && inputs == candidate_inputs &&
            texture && texture == scene && texture == output;
    }
};
}
