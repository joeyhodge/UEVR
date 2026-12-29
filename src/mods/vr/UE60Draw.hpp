#pragma once

#include <array>
#include <cstdint>
#include <cstring>
#include <sdk/UE6Contracts.hpp>

namespace uevr::ue60 {
// One reviewed Win64 FViewport::Draw() implementation, identified by the
// on-stack call, unwind extent and body, not a file name or 6.0 version.
// A direct client call alone cannot prove the outer frame's calling convention.
inline constexpr uint32_t direct_return_offset = 0x1879;
inline constexpr uint32_t direct_function_size = 0x1d36;
inline constexpr uintptr_t client_member = 0x48;

struct DrawEvidence {
    std::array<uint8_t, 62> entry{};
    std::array<uint8_t, 30> dispatch{};
};

inline bool owns_direct_draw(sdk::ue6::DrawLayout layout, uint32_t length, uint32_t offset,
                             const DrawEvidence& proof) noexcept {
    if (layout != sdk::ue6::DrawLayout::direct || length != direct_function_size ||
        offset != direct_return_offset) { return false; }
    // Preserve this, then load this->ViewportClient before the first call.
    // The normal (not screenshot) path passes this and its own stack canvas
    // to client slot 4 and flushes that same canvas on return.
    constexpr uint8_t save_this[]{0x49,0x89,0xcc};
    constexpr uint8_t fetch_client[]{0x4c,0x8b,0x69,client_member,0x49,0x8b,0x45,0,0x4c,0x89,0xe9,0xff,0x50,0x30};
    constexpr uint8_t normal_draw[]{
        0x49,0x8b,0x45,0,0x48,0x8d,0x9c,0x24,0xe0,0,0,0,
        0x4c,0x89,0xe9,0x4c,0x89,0xe2,0x49,0x89,0xd8,0xff,0x50,0x20,
        0x48,0x89,0xd9,0x31,0xd2,0xe8};
    static_assert(sizeof(normal_draw) == DrawEvidence{}.dispatch.size());
    return !std::memcmp(proof.entry.data() + 0x1b, save_this, sizeof(save_this)) &&
        !std::memcmp(proof.entry.data() + 0x30, fetch_client, sizeof(fetch_client)) &&
        !std::memcmp(proof.dispatch.data(), normal_draw, sizeof(normal_draw));
}
} // namespace uevr::ue60
