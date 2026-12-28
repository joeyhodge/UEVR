#pragma once

#include <cstdint>
#include <vulkan/vulkan.h>

namespace uevr::vkprobe {
// A private, local snapshot of a single packed desktop image, never a stereo pair.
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
} // namespace uevr::vkprobe
