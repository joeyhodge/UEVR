#pragma once
#include "LiveGpu.hpp"
#include "GpuTiming.hpp"
#include "Probe.hpp"
#include <vulkan/vk_layer.h>
#include <span>

namespace uevr::vkprobe {
// The game records only to a private device-local buffer. Only a proven
// presentation can copy the two planes to the separate export allocation.
struct GpuPublisher {
    LiveGpu link{};
    GpuTiming timing{};
    VkCommandPool pool{};
    VkDevice owner{};
    uint32_t graphics{UINT32_MAX};
    VkCommandBuffer commands[2]{};
    PFN_vkDestroyCommandPool destroy{};
    PFN_vkBeginCommandBuffer begin{};
    PFN_vkEndCommandBuffer end{};
    PFN_vkCmdCopyBuffer copy{};
    uint32_t locked_size{};

    static bool eligible(uint32_t api,const VkDeviceCreateInfo& info) noexcept {
        if (std::strcmp(timeline_request(info.pNext),"enabled")) return false;
        bool mem{}, sem{}, timeline=api>=VK_API_VERSION_1_2;
        for (uint32_t j=0;j<info.enabledExtensionCount;++j) {
            const auto* e=info.ppEnabledExtensionNames[j];
            mem |= !std::strcmp(e,VK_KHR_EXTERNAL_MEMORY_WIN32_EXTENSION_NAME);
            sem |= !std::strcmp(e,VK_KHR_EXTERNAL_SEMAPHORE_WIN32_EXTENSION_NAME);
            timeline |= !std::strcmp(e,VK_KHR_TIMELINE_SEMAPHORE_EXTENSION_NAME);
        }
        return mem && sem && timeline;
    }

    bool init(GpuOffer& offer,VkPhysicalDevice physical,VkDevice device,VkInstance instance,
              PFN_vkGetInstanceProcAddr gipa,PFN_vkGetDeviceProcAddr gdpa,uint32_t api,
              const uint8_t* driver,const VkDeviceCreateInfo& info) noexcept {
        return reserve(physical,device,instance,gipa,gdpa,api,info,commands) &&
            link.init(true,offer,physical,device,instance,gipa,gdpa,api,driver,graphics);
    }

    // The loader's callback and device-create pNext chain are valid here,
    // not when the delayed Shipping test's independent lease arrives.
    bool reserve(VkPhysicalDevice physical,VkDevice device,VkInstance instance,
                 PFN_vkGetInstanceProcAddr gipa,PFN_vkGetDeviceProcAddr gdpa,uint32_t api,
                 const VkDeviceCreateInfo& info,std::span<VkCommandBuffer> buffers) noexcept {
        if (pool || buffers.empty() || buffers.size()>32 || !eligible(api,info)) return false;
        PFN_vkSetDeviceLoaderData set_loader{};
        for (auto p=static_cast<const VkBaseInStructure*>(info.pNext);p;p=p->pNext) {
            if (p->sType!=VK_STRUCTURE_TYPE_LOADER_DEVICE_CREATE_INFO) continue;
            const auto* layer=reinterpret_cast<const VkLayerDeviceCreateInfo*>(p);
            if (layer->function==VK_LOADER_DATA_CALLBACK) set_loader=layer->u.pfnSetDeviceLoaderData;
        }
        const auto families=reinterpret_cast<PFN_vkGetPhysicalDeviceQueueFamilyProperties>(
            gipa(instance,"vkGetPhysicalDeviceQueueFamilyProperties"));
        if (!families || !set_loader) return false;
        VkQueueFamilyProperties props[64]{};
        uint32_t count=64, family=UINT32_MAX;
        families(physical,&count,props);
        for (uint32_t n=0;n<info.queueCreateInfoCount;++n) {
            const auto& q=info.pQueueCreateInfos[n];
            if (q.flags || q.queueFamilyIndex>=count) return false;
            if (!(props[q.queueFamilyIndex].queueFlags & VK_QUEUE_GRAPHICS_BIT)) continue;
            if (family!=UINT32_MAX) return false;
            family=q.queueFamilyIndex;
        }
        if (family==UINT32_MAX) return false;
        graphics=family;
        owner=device;
#define GPU_FN(x) reinterpret_cast<PFN_##x>(gdpa(device,#x))
        const auto create=GPU_FN(vkCreateCommandPool);
        const auto alloc=GPU_FN(vkAllocateCommandBuffers);
        begin=GPU_FN(vkBeginCommandBuffer);
        end=GPU_FN(vkEndCommandBuffer);
        copy=GPU_FN(vkCmdCopyBuffer);
        destroy=GPU_FN(vkDestroyCommandPool);
#undef GPU_FN
        if (!create || !alloc || !begin || !end || !copy || !destroy) return false;
        VkCommandPoolCreateInfo pc{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
        pc.queueFamilyIndex=family;
        VkCommandPool result{};
        if (create(device,&pc,nullptr,&result)!=VK_SUCCESS) return false;
        pool=result;
        VkCommandBufferAllocateInfo ac{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
        ac.commandPool=pool;
        ac.commandBufferCount=uint32_t(buffers.size());
        ac.level=VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        if (alloc(device,&ac,buffers.data())!=VK_SUCCESS) return false;
        for (auto cmd:buffers) if (set_loader(device,cmd)!=VK_SUCCESS) return false;
        return true;
    }

    bool record(VkBuffer src,uint32_t size) noexcept {
        if (!src || !size || size>LiveGpu::bytes || locked_size) return false;
        for (auto cmd:commands) {
            VkCommandBufferBeginInfo start{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
            if (begin(cmd,&start)!=VK_SUCCESS) return false;
            timing.begin(cmd);
            if (cmd==commands[1]) link.ownership(cmd,true,true);
            VkBufferCopy region{0,0,size};
            copy(cmd,src,link.buffer,1,&region);
            link.ownership(cmd,true,false);
            timing.mark(cmd,1);
            if (end(cmd)!=VK_SUCCESS) return false;
        }
        locked_size=size;
        return true;
    }
    bool publish(VkQueue queue,VkBuffer src,uint32_t size,VkFence fence,uint64_t serial) noexcept {
        if (!locked_size && !record(src,size)) return false;
        return size==locked_size && link.send(true,queue,commands[serial!=2],fence,serial);
    }
    void release() noexcept {
        if (pool) destroy(owner,pool,nullptr);
        timing.release();
        link.release();
        pool={};
    }
};
} // namespace uevr::vkprobe
