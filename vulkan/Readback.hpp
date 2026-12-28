#pragma once

#include "Frame.hpp"
#include "Transfer.hpp"

namespace uevr::vkprobe {
// Explicit Development test only. The application owns all synchronization,
// queues and command pools. No independent submissions or waits are allowed.
struct Readback {
    VkDevice device{};
    VkPhysicalDevice physical{};
    PFN_vkGetPhysicalDeviceMemoryProperties properties{};
    PFN_vkGetDeviceProcAddr gdpa{};
    PFN_vkDestroyBuffer destroy_buffer{};
    PFN_vkFreeMemory free_memory{};
    PFN_vkUnmapMemory unmap{};
    VkBuffer buffer{};
    VkDeviceMemory memory{};
    void* mapped{};
    FrameHeader frame{};
    Transfer::Proof proof{};
    bool idle{};

    void complete(bool was_presented, VkResult result) noexcept {
        if (was_presented && proof && result == VK_SUCCESS) idle = true;
    }

    bool ready(bool device_lost) const noexcept {
        return !device_lost && mapped && frame.bytes() && proof.snapshot && proof && idle;
    }

    static bool allowed(uint32_t api, const VkDeviceCreateInfo& info) noexcept {
        if (api < VK_API_VERSION_1_1) return false;
        for (uint32_t i = 0; i < info.queueCreateInfoCount; ++i) {
            if (info.pQueueCreateInfos[i].flags) return false;
        }
        auto* item = static_cast<const VkBaseInStructure*>(info.pNext);
        for (unsigned i = 0; item && i < 64; ++i, item = item->pNext) {
            if (item->sType == VK_STRUCTURE_TYPE_DEVICE_GROUP_DEVICE_CREATE_INFO ||
                item->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROTECTED_MEMORY_FEATURES ||
                (item->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES &&
                 reinterpret_cast<const VkPhysicalDeviceVulkan11Features*>(item)->protectedMemory)) return false;
        }
        return !item;
    }

    PFN_vkCmdCopyImageToBuffer copy{};
    PFN_vkCmdPipelineBarrier barrier{};
    bool allocate(uint32_t size, bool require_cached = false, bool device_only = false) noexcept {
        if (!device || !physical || !properties || !gdpa || !size || buffer) return false;
#define UEVR_NEXT(api) reinterpret_cast<PFN_##api>(gdpa(device, #api))
        const auto create = UEVR_NEXT(vkCreateBuffer);
        const auto requirements = UEVR_NEXT(vkGetBufferMemoryRequirements);
        const auto allocate = UEVR_NEXT(vkAllocateMemory);
        const auto bind = UEVR_NEXT(vkBindBufferMemory);
        const auto map = UEVR_NEXT(vkMapMemory);
        copy = UEVR_NEXT(vkCmdCopyImageToBuffer);
        barrier = UEVR_NEXT(vkCmdPipelineBarrier);
        destroy_buffer = UEVR_NEXT(vkDestroyBuffer);
        free_memory = UEVR_NEXT(vkFreeMemory);
        unmap = UEVR_NEXT(vkUnmapMemory);
#undef UEVR_NEXT
        if (!create || !requirements || !allocate || !bind || !map || !copy || !barrier ||
            !destroy_buffer || !free_memory || !unmap) return false;

        VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
        bi.size = size;
        bi.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
        if (device_only) bi.usage |= VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
        bi.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        VkBuffer result{};
        if (create(device, &bi, nullptr, &result) != VK_SUCCESS) return false;
        buffer = result;
        VkMemoryRequirements req{};
        requirements(device, buffer, &req);
        VkPhysicalDeviceMemoryProperties props{};
        properties(physical, &props);
        // Host-coherent alone can select write-combined memory. Do not read
        // several MiB of that synchronously on every live presentation.
        const auto wanted = device_only ? VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT :
            VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT |
            (require_cached ? VK_MEMORY_PROPERTY_HOST_CACHED_BIT : 0);
        VkMemoryDedicatedAllocateInfo dedicated{VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO};
        dedicated.buffer = buffer;
        VkMemoryAllocateInfo mi{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, &dedicated};
        mi.allocationSize = req.size;
        for (; mi.memoryTypeIndex < props.memoryTypeCount; ++mi.memoryTypeIndex) {
            const auto flags = props.memoryTypes[mi.memoryTypeIndex].propertyFlags;
            if ((req.memoryTypeBits & (1u << mi.memoryTypeIndex)) && (flags & wanted) == wanted &&
                !(flags & VK_MEMORY_PROPERTY_PROTECTED_BIT)) break;
        }
        if (mi.memoryTypeIndex == props.memoryTypeCount || req.size < bi.size || req.size > 128ull * 1024 * 1024) return false;
        VkDeviceMemory allocation{};
        if (allocate(device, &mi, nullptr, &allocation) != VK_SUCCESS) return false;
        memory = allocation;
        if (bind(device, buffer, memory, 0) != VK_SUCCESS) return false;
        if (device_only) return true;
        void* data{};
        if (map(device, memory, 0, bi.size, 0, &data) != VK_SUCCESS) return false;
        mapped = data;
        std::memset(mapped, 0, size);
        return true;
    }

    bool record(VkCommandBuffer command, VkImage source, const Transfer::Proof& p) noexcept {
        frame.width = p.extent.width;
        frame.height = p.extent.height;
        frame.format = uint32_t(p.format);
        if (!p.named || p.blit || !allocate(frame.bytes())) return false;

        // The original full image copy reads this source in this layout. Append
        // a second read before Unreal restores it; only our buffer needs a barrier.
        VkBufferImageCopy region{};
        region.imageExtent = {frame.width, frame.height, 1};
        region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        copy(command, source, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, buffer, 1, &region);
        VkBufferMemoryBarrier b{VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER};
        b.buffer = buffer;
        b.size = frame.bytes();
        b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        b.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        b.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
        barrier(command, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0,
                0, nullptr, 1, &b, 0, nullptr);
        return true;
    }

    // Keep resources through command-buffer abandonment, resize and teardown.
    // Called once before forwarding the application's vkDestroyDevice.
    void release() noexcept {
        if (mapped) unmap(device, memory);
        if (buffer) destroy_buffer(device, buffer, nullptr);
        if (memory) free_memory(device, memory, nullptr);
    }
};
} // namespace uevr::vkprobe
