#pragma once

#include "Subnautica2BetaRenderTarget.hpp"

namespace uevr::trollheim {
inline constexpr uint32_t image_size = 0xf496000;
inline constexpr uint32_t image_stamp = 0x6b12d3ca;

inline bool demo_image(std::wstring_view path, uint32_t version_ms, uint32_t version_ls,
    uint32_t size, uint32_t stamp) noexcept {
    return version_ms == 0x50007 && version_ls == 0x40000 && size == image_size &&
        stamp == image_stamp && subnautica2_beta::executable_name(path, L"trollheimgnomes-win64-test.exe");
}

inline constexpr uintptr_t finalize_call_rva = 0x5347af9;
inline constexpr uintptr_t finalize_rva = 0x3e70510;
inline constexpr auto finalize_setup = std::to_array<uint8_t>({
    0x48,0x8d,0x54,0x24,0x78, 0x48,0x8d,0x4d,0x40});
inline constexpr auto finalize_out_arg = std::to_array<uint8_t>({
    0x4c,0x8b,0xe2, 0x44,0x89,0x6c,0x24,0x34, 0x41,0x8b,0xfd, 0x4c,0x89,0x2a});
inline constexpr auto finalize_store = std::to_array<uint8_t>({
    0x49,0x8b,0x0c,0x24, 0x48,0x8b,0x44,0x24,0x38, 0x49,0x89,0x04,0x24});
inline constexpr auto scene_transfer = std::to_array<uint8_t>({
    0x48,0x8b,0x4c,0x24,0x70, 0x48,0x8b,0x44,0x24,0x78, 0x48,0x89,0x44,0x24,0x70,
    0x48,0xc7,0x44,0x24,0x78,0,0,0,0});
inline constexpr auto viewport_owner = std::to_array<uint8_t>({
    0x48,0x8b,0x87,0xb8,0x02,0,0, 0x48,0x8b,0x4c,0x24,0x70, 0x48,0x8b,0x14,0xd8,
    0x48,0x3b,0xd1, 0x74,0x2c, 0x48,0x89,0x0c,0xd8});

inline std::optional<subnautica2_beta::FinalizeOutput> scene_output(
    const subnautica2_beta::ShippingCodeImage& image, const sdk::discovery::Memory& memory,
    uintptr_t call, uintptr_t callee) {
    if (image.size != image_size || !image.contains(image.base, image.size) ||
        call != image.base + finalize_call_rva || callee != image.base + finalize_rva ||
        image.direct_call(memory, call) != callee ||
        !image.matches(memory, call - finalize_setup.size(), 0, finalize_setup) ||
        !image.matches(memory, callee, 0x2d, finalize_out_arg) ||
        !image.matches(memory, callee, 0x2c0, finalize_store) ||
        !image.matches(memory, call, 0x60, scene_transfer) ||
        !image.matches(memory, call, 0x13d, viewport_owner)) { return {}; }
    return subnautica2_beta::finalize_output(finalize_setup);
}

inline bool slate_texture_member(const subnautica2_beta::ShippingCodeImage& image,
    const sdk::discovery::Memory& memory) {
    // DrawWindow reads the resource returned by the viewport getter at +0x10.
    constexpr auto draw = std::to_array<uint8_t>({
        0x48,0x8b,0x06, 0x48,0x8b,0xce, 0xff,0x50,0x18, 0x48,0x8b,0x78,0x10});
    return image.matches(memory, image.base, 0x3fff347, draw);
}

inline constexpr uintptr_t copy_rva = 0x524e460;
inline constexpr uintptr_t complete_destructor_rva = 0x524f2d0;
inline constexpr uintptr_t scalar_destructor_rva = 0x52522d0;
inline constexpr uintptr_t family_vtable_rva = 0xbddd7e0;
inline constexpr size_t copy_size = 0x45b, complete_destructor_size = 0x108, scalar_destructor_size = 0x34;

template<size_t N>
bool matches_body(const subnautica2_beta::ShippingCodeImage& image, const sdk::discovery::Memory& memory,
    uintptr_t entry, uint64_t expected) {
    std::array<uint8_t, N> body{};
    if (!image.contains(entry, N) || !memory.executable || !memory.executable(memory.context, entry, N) ||
        !memory.load(entry, body)) { return false; }
    uint64_t hash = 0xcbf29ce484222325ull;
    for (const auto byte : body) { hash = (hash ^ byte) * 0x100000001b3ull; }
    return hash == expected;
}

// The matched Test constructor owns independent Views/AllViews and extension
// arrays. Its destructor uses the existing 0x198-byte, four-interface contract.
inline bool family_copy_contract(const subnautica2_beta::ShippingCodeImage& image, const sdk::discovery::Memory& memory) {
    if (image.size != image_size || !image.contains(image.base, image_size)) { return false; }
    const auto copy = image.base + copy_rva, complete = image.base + complete_destructor_rva;
    const auto scalar = image.base + scalar_destructor_rva, table = image.base + family_vtable_rva;
    uintptr_t slot{};
    return memory.load(table, slot) && slot == scalar && image.direct_call(memory, scalar + 0x0f) == complete &&
        matches_body<copy_size>(image, memory, copy, 0x8685bfb5b740e1b8ull) &&
        matches_body<complete_destructor_size>(image, memory, complete, 0xb7e3ee894deaf64bull) &&
        matches_body<scalar_destructor_size>(image, memory, scalar, 0xb61e0a4719ca3693ull);
}
}
