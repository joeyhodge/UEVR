#pragma once
#include "Frame.hpp"

namespace uevr::vkprobe {
// Private transfer storage, not a swapchain image. The packed scene and
// premultiplied RGBA8 layer occupy disjoint ranges of the same allocation.
struct TransferPlan {
    FrameHeader scene{};
    static constexpr auto memory_handle = VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_BIT;
    static constexpr auto semaphore_handle = VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_OPAQUE_WIN32_BIT;
    static constexpr auto usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;

    constexpr bool valid() const noexcept {
        return scene.bytes() && !(scene.width & 1) &&
            scene.format == VK_FORMAT_A2B10G10R10_UNORM_PACK32;
    }
    constexpr VkDeviceSize bytes() const noexcept { return valid() ? 2ull*scene.bytes() : 0; }
    constexpr VkBufferImageCopy region(unsigned plane) const noexcept {
        VkBufferImageCopy copy{};
        if (plane>2 || !valid()) return copy;
        copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT,0,0,1};
        copy.bufferOffset = plane==2 ? scene.bytes() : plane*scene.width*2u;
        copy.bufferRowLength = scene.width;
        copy.imageExtent = {plane==2 ? scene.width : scene.width/2,scene.height,1};
        return copy;
    }
    static constexpr bool supported(const VkExternalMemoryProperties& memory,
                                    const VkExternalSemaphoreProperties& semaphore) noexcept {
        constexpr auto mf = VK_EXTERNAL_MEMORY_FEATURE_EXPORTABLE_BIT | VK_EXTERNAL_MEMORY_FEATURE_IMPORTABLE_BIT;
        constexpr auto sf = VK_EXTERNAL_SEMAPHORE_FEATURE_EXPORTABLE_BIT | VK_EXTERNAL_SEMAPHORE_FEATURE_IMPORTABLE_BIT;
        return (memory.compatibleHandleTypes & memory_handle) && (memory.externalMemoryFeatures & mf)==mf &&
               (semaphore.compatibleHandleTypes & semaphore_handle) && (semaphore.externalSemaphoreFeatures & sf)==sf;
    }
    // Queue ownership must go through EXTERNAL even if the two logical
    // devices use the same physical device and queue family index.
    constexpr VkBufferMemoryBarrier ownership(VkBuffer buffer, uint32_t family,
                                              bool producer, bool acquire) const noexcept {
        VkBufferMemoryBarrier b{VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER};
        const auto access = producer ? VK_ACCESS_TRANSFER_WRITE_BIT : VK_ACCESS_TRANSFER_READ_BIT;
        b.srcAccessMask = acquire ? 0 : access;
        b.dstAccessMask = acquire ? access : 0;
        b.srcQueueFamilyIndex = acquire ? VK_QUEUE_FAMILY_EXTERNAL : family;
        b.dstQueueFamilyIndex = acquire ? family : VK_QUEUE_FAMILY_EXTERNAL;
        b.buffer = buffer;
        b.size = bytes();
        return b;
    }
};
} // namespace uevr::vkprobe
