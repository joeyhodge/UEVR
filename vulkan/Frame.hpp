#pragma once

#include <cstdint>
#include <cstring>
#include <span>
#include <vulkan/vulkan.h>

namespace uevr::vkprobe {
// A private snapshot of the desktop composite. The header makes no stereo claim.
struct FrameHeader {
    uint32_t magic{0x31464b56}; // VKF1
    uint32_t width{}, height{}, format{};

    static constexpr bool supported(VkFormat f) noexcept {
        return f == VK_FORMAT_A2B10G10R10_UNORM_PACK32 || f == VK_FORMAT_B8G8R8A8_UNORM ||
            f == VK_FORMAT_R8G8B8A8_UNORM || f == VK_FORMAT_B8G8R8A8_SRGB || f == VK_FORMAT_R8G8B8A8_SRGB;
    }
    constexpr uint32_t bytes() const noexcept {
        return magic == 0x31464b56 && width && height && width <= 4096 && height <= 4096 &&
            supported(static_cast<VkFormat>(format)) ? width * height * 4 : 0;
    }
};
static_assert(sizeof(FrameHeader) == 16);

// The caller must independently identify a side-by-side emulation capture.
// Validate the tightly packed GPU readbacks against the original desktop rows.
inline bool matches_emulated_eyes(const FrameHeader& h, std::span<const unsigned char> original,
        std::span<const unsigned char> left, std::span<const unsigned char> right, bool require_difference = true) noexcept {
    if (!h.bytes() || (h.width & 1) || original.size() != h.bytes() ||
        left.size() != h.bytes() / 2 || right.size() != h.bytes() / 2) return false;
    const auto row = h.width * 2u;
    for (uint32_t y = 0; y < h.height; ++y) {
        const auto* src = original.data() + y * row * 2;
        if (std::memcmp(left.data() + y * row, src, row) ||
            std::memcmp(right.data() + y * row, src + row, row)) return false;
    }
    return !require_difference || std::memcmp(left.data(), right.data(), left.size()) != 0;
}
} // namespace uevr::vkprobe
