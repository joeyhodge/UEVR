#pragma once

#include <array>
#include <cstdint>
#include <cstring>
#include <limits>
#include <span>
#include <sdk/BoundedDiscovery.hpp>

namespace uevr::ue60::glory {
inline constexpr uintptr_t image_size = 0xff8f000;
inline constexpr uintptr_t draw_window = 0x45af5b0;
inline constexpr uintptr_t lookup = 0x45ac4e2;
inline constexpr uintptr_t hash_texture = 0x1312360;
inline constexpr uintptr_t native_getter = 0x6193690;
inline constexpr uintptr_t viewport_draw = 0x377e590;
inline constexpr uintptr_t view_constructor = 0x3ec6a20;
inline constexpr uintptr_t renderer_table = 0xd5d5cb0;
inline constexpr uintptr_t renderer = 0x5318300;
inline constexpr uintptr_t renderer_return = 0x53182e4;
inline constexpr uintptr_t family_table = 0xd4fc280;
inline constexpr uintptr_t context_table = 0xd4fc288;
inline constexpr uintptr_t copy_family = 0x3ed6790;
inline constexpr uintptr_t destroy_family = 0x3ed6650;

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

inline bool linked_renderer(const sdk::discovery::Memory& memory, uintptr_t base) {
    if (!base || base > (std::numeric_limits<uintptr_t>::max)() - image_size) { return false; }
    const auto points_to = [&](uintptr_t field, uintptr_t target) {
        uintptr_t function{};
        return memory.load(base + field, function) && function == base + target;
    };
    // Draw uses the context destructor (owns views). Only call the base
    // destructor on placement storage. The singleton entry forwards an R8
    // array view, *not* the newer frame-builder ABI with shifted arguments.
    return points_to(family_table, 0x3ee7590) && points_to(context_table, 0x3ee75c0) &&
        points_to(renderer_table + 9 * 8, 0x53182b0) && points_to(renderer_table + 75 * 8, renderer) &&
        code<0x22>(memory, base, 0x377eaa3, 0x17cc0abc6bd2c069ull) &&
        code<0x30>(memory, base, 0x3780430, 0x4133d41ad5c939f4ull) &&
        code<0xb3>(memory, base, 0x53182b0, 0xc9ba12e58e9a509cull) &&
        code<0x2ca>(memory, base, 0x5318de0, 0xcd9dba5fdf4174f8ull) &&
        code<0x6b8>(memory, base, view_constructor, 0x2dff8c6537eefe6bull) &&
        code<0x96>(memory, base, 0x3ec8215, 0xc49fdc6a5dea7c39ull) &&
        code<0x34b>(memory, base, 0x3ed6300, 0xce6f91df2dd88c0full) &&
        code<0x13b>(memory, base, destroy_family, 0x96f9a401567a3e84ull) &&
        code<0x478>(memory, base, copy_family, 0xd4918ffc1a5d845full) &&
        code<0x1b>(memory, base, 0x3ee7590, 0x1d1e3a00d6227728ull) &&
        // Owned render inputs copy the family, fork its five interfaces,
        // copy each view and rebind the copies before returning to the caller.
        code<0x4c9>(memory, base, 0x52fde40, 0x57c6877e8dc6225full) &&
        code<0x6ac>(memory, base, 0x5242500, 0xb913edd6b37b210full);
}

inline bool viewport_family(const sdk::discovery::Memory& memory, uintptr_t base, uintptr_t address) {
    // Do not duplicate an auxiliary depth output or engine render requests.
    std::array<uint8_t, 0x1c0> bytes{};
    if (!base || !address || !memory.load(address, bytes)) { return false; }
    const auto word = [&](size_t offset) {
        uintptr_t value{};
        std::memcpy(&value, bytes.data() + offset, sizeof(value));
        return value;
    };
    return word(0) == base + context_table && word(0x30) && !word(0x38) && !word(0x40) && !word(0x48) &&
        word(0x60) && !bytes[0xd0] && bytes[0xd6] == 1 && !bytes[0xd7] && !word(0x178) &&
        !word(0x188) && !word(0x190) && !word(0x198) && !word(0x1a0);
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
