#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

namespace uevr::ue59_present_state {

// Stock Win64 Development UnrealGame, UE 5.9.0 CL 61469031.
// Keep this separate from the minor-version classifier: a different executable
// must prove its own RHI layout and native Present path.
inline constexpr size_t image_size = 0x16438000;
inline constexpr uintptr_t codeview_rva = 0x1372a3b8;
inline constexpr std::array<uint8_t, 24> codeview{
    0x52, 0x53, 0x44, 0x53, 0x19, 0x81, 0x3e, 0xf6, 0xf3, 0x8b, 0x72, 0x44,
    0xa0, 0x7a, 0xce, 0x48, 0xc3, 0x1a, 0xc7, 0xf4, 0x01, 0x00, 0x00, 0x00};
inline constexpr uintptr_t texture_vtable_rva = 0x11e09088;
inline constexpr uintptr_t tracked_access_setter_rva = 0x6635bd0;
inline constexpr uintptr_t native_resource_getter_rva = 0x8dc5810;
inline constexpr uintptr_t preferred_barrier_rva = 0x14b1058c;
inline constexpr uintptr_t submission_thread_present_rva = 0x150aa5b8;
inline constexpr uintptr_t submission_thread_check_rva = 0x8e04ff2;
inline constexpr uintptr_t first_present_return_rva = 0x8e2098c;
inline constexpr uintptr_t second_present_return_rva = 0x8e209cd;

struct TexturePrefix {
    uintptr_t vtable{};
    std::byte opaque[0x18]{};
    uint32_t access{};
    uint8_t pipelines{};
};

static_assert(offsetof(TexturePrefix, access) == 0x20 && offsetof(TexturePrefix, pipelines) == 0x24);

constexpr bool stock_present_caller(uintptr_t rva) noexcept {
    return rva == first_present_return_rva || rva == second_present_return_rva;
}

constexpr bool tracked_present(const TexturePrefix& texture, uintptr_t expected_vtable) noexcept {
    return expected_vtable != 0 && texture.vtable == expected_vtable &&
        texture.access == 2 && texture.pipelines == 1; // ERHIAccess::Present, ERHIPipeline::Graphics
}

inline thread_local uintptr_t present_caller{};

struct PresentCallScope {
    explicit PresentCallScope(uintptr_t caller) noexcept : previous{present_caller} { present_caller = caller; }
    ~PresentCallScope() { present_caller = previous; }
    PresentCallScope(const PresentCallScope&) = delete;
    PresentCallScope& operator=(const PresentCallScope&) = delete;

private:
    const uintptr_t previous;
};

}
