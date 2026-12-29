#pragma once
#include "LiveFrame.hpp"
#include "TransferPlan.hpp"
#include <vulkan/vulkan_win32.h>

namespace uevr::vkprobe {
// A separate, unnamed-to-the-game allocation. Only UEVR data is shared.
// The producer never imports consumer pointers, waits for the consumer or
// exports the application's image, device memory, semaphores or swapchain.
struct LiveGpu {
    static constexpr auto usage = TransferPlan::usage | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
    static constexpr VkDeviceSize bytes=2ull*LiveFrame::capacity;
    static constexpr VkPipelineStageFlags all=VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
    VkDevice device{};
    VkBuffer buffer{};
    VkDeviceMemory memory{};
    VkSemaphore timeline{};
    PFN_vkGetSemaphoreCounterValue counter{};
    PFN_vkDestroySemaphore destroy_sem{};
    PFN_vkDestroyBuffer destroy_buffer{};
    PFN_vkFreeMemory free_memory{};
    PFN_vkCmdPipelineBarrier barrier{};
    PFN_vkQueueSubmit submit{};
    uint32_t family{};
    uint64_t last_signal{};

    static bool requested() noexcept {
        wchar_t flag[2]{};
        return GetEnvironmentVariableW(L"UEVR_VULKAN_GPU",flag,2)==1 && flag[0]==L'1';
    }
    static bool accepts(const GpuOffer& o,const VkMemoryRequirements& req,uint32_t type_count,
                        const uint8_t* driver) noexcept {
        return req.size>=bytes && req.size<=2*bytes && o.size==req.size &&
            req.alignment && o.alignment==req.alignment && o.type<type_count && o.type<32 &&
            (req.memoryTypeBits & (1u<<o.type)) && !std::memcmp(driver,o.driver,VK_UUID_SIZE);
    }
    static constexpr bool expected(uint64_t serial,uint64_t signaled,uint64_t current,bool writer) noexcept {
        const auto ready=GpuOffer::ready(serial);
        return ready && current==(writer ? ready-1 : ready) &&
            signaled==(serial==2 ? 0 : writer ? ready-2 : ready-1);
    }

    bool init(bool writer,GpuOffer& offer,VkPhysicalDevice physical,VkDevice dev,VkInstance instance,
              PFN_vkGetInstanceProcAddr gipa,PFN_vkGetDeviceProcAddr gdpa,uint32_t api,
              const uint8_t* driver,uint32_t queue_family,const wchar_t* token=nullptr) noexcept {
        wchar_t env_token[33]{}, buffer_name[88]{}, timeline_name[88]{};
        if (!token) {
            if (GetEnvironmentVariableW(L"UEVR_VULKAN_LIVE",env_token,33)!=32) return false;
            token=env_token;
        }
        if (device || api<VK_API_VERSION_1_1 || std::wcslen(token)!=32 ||
            std::wcsspn(token,L"0123456789abcdef")!=32) return false;
        swprintf_s(buffer_name,L"Local\\UEVR_VK_%ls_pixels",token);
        swprintf_s(timeline_name,L"Local\\UEVR_VK_%ls_fence",token);
        device=dev;
        family=queue_family;
#define LIVE_INSTANCE(fn) reinterpret_cast<PFN_##fn>(gipa(instance,#fn))
        auto query_buffer=LIVE_INSTANCE(vkGetPhysicalDeviceExternalBufferProperties);
        auto query_sem=LIVE_INSTANCE(vkGetPhysicalDeviceExternalSemaphoreProperties);
        auto properties=LIVE_INSTANCE(vkGetPhysicalDeviceMemoryProperties);
#undef LIVE_INSTANCE
#define LIVE_DEVICE(fn) reinterpret_cast<PFN_##fn>(gdpa(dev,#fn))
        auto create=LIVE_DEVICE(vkCreateBuffer);
        auto requirements=LIVE_DEVICE(vkGetBufferMemoryRequirements);
        auto allocate=LIVE_DEVICE(vkAllocateMemory);
        auto bind=LIVE_DEVICE(vkBindBufferMemory);
        auto semaphore=LIVE_DEVICE(vkCreateSemaphore);
        auto attach=LIVE_DEVICE(vkImportSemaphoreWin32HandleKHR);
        counter=api>=VK_API_VERSION_1_2 ? LIVE_DEVICE(vkGetSemaphoreCounterValue) :
                                         LIVE_DEVICE(vkGetSemaphoreCounterValueKHR);
        destroy_sem=LIVE_DEVICE(vkDestroySemaphore);
        destroy_buffer=LIVE_DEVICE(vkDestroyBuffer);
        free_memory=LIVE_DEVICE(vkFreeMemory);
        barrier=LIVE_DEVICE(vkCmdPipelineBarrier);
        submit=LIVE_DEVICE(vkQueueSubmit);
#undef LIVE_DEVICE
        if (!query_buffer || !query_sem || !properties || !create || !requirements || !allocate || !bind ||
            !semaphore || !attach || !counter || !destroy_sem || !destroy_buffer || !free_memory || !barrier || !submit)
            return false;

        VkPhysicalDeviceExternalBufferInfo bi{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_BUFFER_INFO};
        bi.usage=usage;
        bi.handleType=TransferPlan::memory_handle;
        VkExternalBufferProperties bp{VK_STRUCTURE_TYPE_EXTERNAL_BUFFER_PROPERTIES};
        query_buffer(physical,&bi,&bp);
        VkSemaphoreTypeCreateInfo type{VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO};
        type.semaphoreType=VK_SEMAPHORE_TYPE_TIMELINE;
        VkPhysicalDeviceExternalSemaphoreInfo si{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_SEMAPHORE_INFO,&type};
        si.handleType=TransferPlan::semaphore_handle;
        VkExternalSemaphoreProperties sp{VK_STRUCTURE_TYPE_EXTERNAL_SEMAPHORE_PROPERTIES};
        query_sem(physical,&si,&sp);
        if (!TransferPlan::supported(bp.externalMemoryProperties,sp)) return false;

        VkExternalMemoryBufferCreateInfo shared{VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_BUFFER_CREATE_INFO};
        shared.handleTypes=bi.handleType;
        VkBufferCreateInfo ci{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,&shared};
        ci.size=bytes;
        ci.usage=bi.usage;
        ci.sharingMode=VK_SHARING_MODE_EXCLUSIVE;
        VkBuffer created{};
        if (create(dev,&ci,nullptr,&created)!=VK_SUCCESS) return false;
        buffer=created;
        VkMemoryRequirements req{};
        requirements(dev,buffer,&req);
        VkPhysicalDeviceMemoryProperties props{};
        properties(physical,&props);
        const auto local=[&](unsigned t) {
            const auto flags=props.memoryTypes[t].propertyFlags;
            return (flags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) &&
                !(flags & (VK_MEMORY_PROPERTY_LAZILY_ALLOCATED_BIT|VK_MEMORY_PROPERTY_PROTECTED_BIT));
        };
        if (writer) {
            offer.size=req.size;
            offer.alignment=req.alignment;
            std::memcpy(offer.driver,driver,VK_UUID_SIZE);
            for (offer.type=0;offer.type<props.memoryTypeCount;++offer.type)
                if ((req.memoryTypeBits & (1u<<offer.type)) && local(offer.type)) break;
        }
        if (!accepts(offer,req,props.memoryTypeCount,driver) || !local(offer.type)) return false;

        VkMemoryDedicatedAllocateInfo dedicated{VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO};
        dedicated.buffer=buffer;
        VkExportMemoryWin32HandleInfoKHR name{VK_STRUCTURE_TYPE_EXPORT_MEMORY_WIN32_HANDLE_INFO_KHR,&dedicated};
        name.dwAccess=GENERIC_ALL;
        name.name=buffer_name;
        VkExportMemoryAllocateInfo out{VK_STRUCTURE_TYPE_EXPORT_MEMORY_ALLOCATE_INFO,&name};
        out.handleTypes=bi.handleType;
        VkImportMemoryWin32HandleInfoKHR in{VK_STRUCTURE_TYPE_IMPORT_MEMORY_WIN32_HANDLE_INFO_KHR,&dedicated};
        in.name=buffer_name;
        in.handleType=bi.handleType;
        VkMemoryAllocateInfo mi{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
        mi.pNext=writer ? static_cast<const void*>(&out) : static_cast<const void*>(&in);
        mi.allocationSize=req.size;
        mi.memoryTypeIndex=offer.type;
        VkDeviceMemory mem{};
        if (allocate(dev,&mi,nullptr,&mem)!=VK_SUCCESS) return false;
        memory=mem;
        if (bind(dev,buffer,memory,0)!=VK_SUCCESS) return false;

        VkExportSemaphoreWin32HandleInfoKHR win{VK_STRUCTURE_TYPE_EXPORT_SEMAPHORE_WIN32_HANDLE_INFO_KHR};
        win.dwAccess=GENERIC_ALL;
        win.name=timeline_name;
        VkExportSemaphoreCreateInfo ex{VK_STRUCTURE_TYPE_EXPORT_SEMAPHORE_CREATE_INFO,&win};
        ex.handleTypes=si.handleType;
        if (writer) type.pNext=&ex;
        VkSemaphoreCreateInfo create_sem{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO,&type};
        VkSemaphore sem{};
        if (semaphore(dev,&create_sem,nullptr,&sem)!=VK_SUCCESS) return false;
        timeline=sem;
        if (!writer) {
            VkImportSemaphoreWin32HandleInfoKHR import{VK_STRUCTURE_TYPE_IMPORT_SEMAPHORE_WIN32_HANDLE_INFO_KHR};
            import.semaphore=sem;
            import.handleType=si.handleType;
            import.name=timeline_name;
            if (attach(dev,&import)!=VK_SUCCESS) return false;
        }
        uint64_t value{};
        return counter(dev,sem,&value)==VK_SUCCESS && value==0;
    }

    void ownership(VkCommandBuffer cmd,bool writer,bool acquire) const noexcept {
        VkBufferMemoryBarrier b{VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER};
        const auto access=writer ? VK_ACCESS_TRANSFER_WRITE_BIT : VK_ACCESS_TRANSFER_READ_BIT|VK_ACCESS_SHADER_READ_BIT;
        b.srcAccessMask=acquire ? 0 : access;
        b.dstAccessMask=acquire ? access : 0;
        b.srcQueueFamilyIndex=acquire ? VK_QUEUE_FAMILY_EXTERNAL : family;
        b.dstQueueFamilyIndex=acquire ? family : VK_QUEUE_FAMILY_EXTERNAL;
        b.buffer=buffer;
        b.size=bytes;
        barrier(cmd,all,all,0,0,nullptr,1,&b,0,nullptr);
    }

    // Never place a wait for an as-yet-unsignaled value onto either queue.
    // One outstanding offer: odd = readable, even = returned. The semaphore
    // wait still establishes the actual device-side memory dependency.
    bool send(bool writer,VkQueue queue,VkCommandBuffer cmd,VkFence fence,uint64_t serial) noexcept {
        uint64_t observed{};
        if (counter(device,timeline,&observed)!=VK_SUCCESS || !expected(serial,last_signal,observed,writer)) return false;
        const auto signal=observed+1;
        VkTimelineSemaphoreSubmitInfo values{VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO};
        VkSubmitInfo info{VK_STRUCTURE_TYPE_SUBMIT_INFO,&values};
        if (observed) {
            info.waitSemaphoreCount=values.waitSemaphoreValueCount=1;
            values.pWaitSemaphoreValues=&observed;
            info.pWaitSemaphores=&timeline;
            info.pWaitDstStageMask=&all;
        }
        info.commandBufferCount=1;
        info.pCommandBuffers=&cmd;
        info.signalSemaphoreCount=values.signalSemaphoreValueCount=1;
        info.pSignalSemaphores=&timeline;
        values.pSignalSemaphoreValues=&signal;
        if (submit(queue,1,&info,fence)!=VK_SUCCESS) return false;
        last_signal=signal;
        return true;
    }
    void release() noexcept {
        if (timeline) destroy_sem(device,timeline,nullptr);
        if (buffer) destroy_buffer(device,buffer,nullptr);
        if (memory) free_memory(device,memory,nullptr);
        *this={};
    }
};
} // namespace uevr::vkprobe
