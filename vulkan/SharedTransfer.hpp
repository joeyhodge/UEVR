#pragma once
#include "TransferPlan.hpp"
#include <windows.h>
#include <vulkan/vulkan_win32.h>

namespace uevr::vkprobe {
// Opt-in same-adapter, two-device control. No game allocations, cross-process
// handles, exported swapchains or changes to the application's wait masks.
struct SharedTransfer {
    struct End {
        VkDevice device{};
        VkBuffer buffer{};
        VkDeviceMemory memory{};
        VkSemaphore ready{}, returned{};
        void destroy() noexcept {
            if (returned) vkDestroySemaphore(device,returned,nullptr);
            if (ready) vkDestroySemaphore(device,ready,nullptr);
            if (buffer) vkDestroyBuffer(device,buffer,nullptr);
            if (memory) vkFreeMemory(device,memory,nullptr);
            *this={};
        }
    } producer, consumer;
    TransferPlan plan{};
    uint32_t family{};
    static constexpr VkPipelineStageFlags wait_stage=VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;

    static bool connect_semaphore(End& a, End& b, VkSemaphore End::*member) noexcept {
        const auto get=reinterpret_cast<PFN_vkGetSemaphoreWin32HandleKHR>(
            vkGetDeviceProcAddr(a.device,"vkGetSemaphoreWin32HandleKHR"));
        const auto attach=reinterpret_cast<PFN_vkImportSemaphoreWin32HandleKHR>(
            vkGetDeviceProcAddr(b.device,"vkImportSemaphoreWin32HandleKHR"));
        if (!get || !attach) return false;
        VkExportSemaphoreCreateInfo sharing{VK_STRUCTURE_TYPE_EXPORT_SEMAPHORE_CREATE_INFO};
        sharing.handleTypes=TransferPlan::semaphore_handle;
        VkSemaphoreCreateInfo ci{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO,&sharing};
        if (vkCreateSemaphore(a.device,&ci,nullptr,&(a.*member))!=VK_SUCCESS) return false;
        ci.pNext=nullptr;
        if (vkCreateSemaphore(b.device,&ci,nullptr,&(b.*member))!=VK_SUCCESS) return false;
        VkSemaphoreGetWin32HandleInfoKHR out{VK_STRUCTURE_TYPE_SEMAPHORE_GET_WIN32_HANDLE_INFO_KHR};
        out.semaphore=a.*member;
        out.handleType=TransferPlan::semaphore_handle;
        VkImportSemaphoreWin32HandleInfoKHR in{VK_STRUCTURE_TYPE_IMPORT_SEMAPHORE_WIN32_HANDLE_INFO_KHR};
        in.semaphore=b.*member;
        in.handleType=out.handleType;
        if (get(a.device,&out,&in.handle)!=VK_SUCCESS) return false;
        const auto result=attach(b.device,&in);
        CloseHandle(in.handle);
        return result==VK_SUCCESS;
    }

    bool init(VkPhysicalDevice gpu, VkDevice writer, VkDevice reader, uint32_t family_index,
              TransferPlan layout) noexcept {
        if (!layout.valid() || !writer || !reader || writer==reader || producer.device) return false;
        plan=layout;
        family=family_index;
        producer.device=writer;
        consumer.device=reader;
        const auto get=reinterpret_cast<PFN_vkGetMemoryWin32HandleKHR>(
            vkGetDeviceProcAddr(writer,"vkGetMemoryWin32HandleKHR"));
        if (!get) return false;
        VkExternalMemoryBufferCreateInfo shared{VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_BUFFER_CREATE_INFO};
        shared.handleTypes=TransferPlan::memory_handle;
        VkBufferCreateInfo buffer{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,&shared};
        buffer.size=plan.bytes();
        buffer.usage=TransferPlan::usage;
        buffer.sharingMode=VK_SHARING_MODE_EXCLUSIVE;
        if (vkCreateBuffer(writer,&buffer,nullptr,&producer.buffer)!=VK_SUCCESS ||
            vkCreateBuffer(reader,&buffer,nullptr,&consumer.buffer)!=VK_SUCCESS) return false;
        VkMemoryRequirements a{},b{};
        vkGetBufferMemoryRequirements(writer,producer.buffer,&a);
        vkGetBufferMemoryRequirements(reader,consumer.buffer,&b);
        if (a.size!=b.size || a.alignment!=b.alignment) return false;
        VkPhysicalDeviceMemoryProperties props{};
        vkGetPhysicalDeviceMemoryProperties(gpu,&props);
        VkMemoryDedicatedAllocateInfo dedicated{VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO};
        dedicated.buffer=producer.buffer;
        VkExportMemoryAllocateInfo share{VK_STRUCTURE_TYPE_EXPORT_MEMORY_ALLOCATE_INFO,&dedicated};
        share.handleTypes=TransferPlan::memory_handle;
        VkMemoryAllocateInfo allocation{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,&share};
        allocation.allocationSize=a.size;
        auto& type=allocation.memoryTypeIndex;
        for (;type<props.memoryTypeCount;++type) {
            const auto flags=props.memoryTypes[type].propertyFlags;
            if ((a.memoryTypeBits & b.memoryTypeBits & (1u<<type)) &&
                (flags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) &&
                !(flags & (VK_MEMORY_PROPERTY_PROTECTED_BIT | VK_MEMORY_PROPERTY_LAZILY_ALLOCATED_BIT))) break;
        }
        if (type==props.memoryTypeCount || vkAllocateMemory(writer,&allocation,nullptr,&producer.memory)!=VK_SUCCESS ||
            vkBindBufferMemory(writer,producer.buffer,producer.memory,0)!=VK_SUCCESS) return false;
        VkMemoryGetWin32HandleInfoKHR out{VK_STRUCTURE_TYPE_MEMORY_GET_WIN32_HANDLE_INFO_KHR};
        out.memory=producer.memory;
        out.handleType=TransferPlan::memory_handle;
        VkImportMemoryWin32HandleInfoKHR in{VK_STRUCTURE_TYPE_IMPORT_MEMORY_WIN32_HANDLE_INFO_KHR,&dedicated};
        in.handleType=out.handleType;
        if (get(writer,&out,&in.handle)!=VK_SUCCESS) return false;
        // Opaque Win32 imports preserve the exporter's size and type index.
        // A successful Vulkan import does not consume the NT handle.
        dedicated.buffer=consumer.buffer;
        allocation.pNext=&in;
        const auto result=vkAllocateMemory(reader,&allocation,nullptr,&consumer.memory);
        CloseHandle(in.handle);
        return result==VK_SUCCESS && vkBindBufferMemory(reader,consumer.buffer,consumer.memory,0)==VK_SUCCESS &&
               connect_semaphore(producer,consumer,&End::ready) &&
               connect_semaphore(consumer,producer,&End::returned);
    }

    void barrier(VkCommandBuffer cmd, bool writing, bool acquire) const noexcept {
        const auto b=plan.ownership(writing ? producer.buffer : consumer.buffer,family,writing,acquire);
        vkCmdPipelineBarrier(cmd,VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                             0,0,nullptr,1,&b,0,nullptr);
    }
    void synchronize(VkSubmitInfo& s, bool writing, bool first=false) const noexcept {
        const auto& end=writing ? producer : consumer;
        if (!(writing && first)) {
            s.waitSemaphoreCount=1;
            s.pWaitSemaphores=writing ? &end.returned : &end.ready;
            s.pWaitDstStageMask=&wait_stage;
        }
        s.signalSemaphoreCount=1;
        s.pSignalSemaphores=writing ? &end.ready : &end.returned;
    }
    // Both queues must be retired before either endpoint is destroyed.
    void destroy() noexcept {
        consumer.destroy();
        producer.destroy();
    }
};
} // namespace uevr::vkprobe
