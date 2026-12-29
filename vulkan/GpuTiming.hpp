#pragma once
#include <vulkan/vulkan.h>
#include <cmath>
#include <cstdint>

namespace uevr::vkprobe {
// One outstanding UEVR-owned command per endpoint. Only the existing fence
// owner reads results, after completion and before reuse. Never issue these
// queries in an application's command buffer or inside a render pass.
struct GpuTiming {
    struct Point { uint64_t ticks, available; };
    struct Result { uint64_t ns[3]{}; };
    VkDevice device{};
    VkQueryPool pool{};
    unsigned count{}, bits{};
    float period{};
    PFN_vkCmdResetQueryPool reset{};
    PFN_vkCmdWriteTimestamp stamp{};
    PFN_vkGetQueryPoolResults read{};
    PFN_vkDestroyQueryPool destroy{};

    static constexpr bool supported(unsigned n,unsigned width,float ns) noexcept {
        return (n==2 || n==4) && width>=36 && width<=64 && ns>0 && std::isfinite(ns);
    }
    static uint64_t delta(Point a,Point b,unsigned width,float ns) noexcept {
        if (!a.available || !b.available || !supported(2,width,ns)) return 0;
        const auto mask=UINT64_MAX>>(64-width);
        const double elapsed=double((b.ticks-a.ticks)&mask)*double(ns);
        // One short command, not an absolute GPU time. Omit implausible
        // intervals rather than mistaking an invalid pair for a long stall.
        return elapsed<2e9 ? uint64_t(elapsed+.5) : 0;
    }
    void init(VkInstance instance,VkPhysicalDevice physical,VkDevice d,uint32_t family,
              PFN_vkGetInstanceProcAddr gipa,PFN_vkGetDeviceProcAddr gdpa,unsigned n) noexcept {
        if (pool || !instance || !physical || !d || !gipa || !gdpa) return;
        const auto families=reinterpret_cast<PFN_vkGetPhysicalDeviceQueueFamilyProperties>(
            gipa(instance,"vkGetPhysicalDeviceQueueFamilyProperties"));
        const auto properties=reinterpret_cast<PFN_vkGetPhysicalDeviceProperties>(
            gipa(instance,"vkGetPhysicalDeviceProperties"));
        if (!families || !properties) return;
        VkQueueFamilyProperties queues[64]{};
        uint32_t size=64;
        families(physical,&size,queues);
        if (family>=size || !(queues[family].queueFlags&VK_QUEUE_GRAPHICS_BIT)) return;
        VkPhysicalDeviceProperties props{};
        properties(physical,&props);
        bits=queues[family].timestampValidBits;
        period=props.limits.timestampPeriod;
        if (!supported(n,bits,period)) return;
        const auto create=reinterpret_cast<PFN_vkCreateQueryPool>(gdpa(d,"vkCreateQueryPool"));
        reset=reinterpret_cast<PFN_vkCmdResetQueryPool>(gdpa(d,"vkCmdResetQueryPool"));
        stamp=reinterpret_cast<PFN_vkCmdWriteTimestamp>(gdpa(d,"vkCmdWriteTimestamp"));
        read=reinterpret_cast<PFN_vkGetQueryPoolResults>(gdpa(d,"vkGetQueryPoolResults"));
        destroy=reinterpret_cast<PFN_vkDestroyQueryPool>(gdpa(d,"vkDestroyQueryPool"));
        if (!create || !reset || !stamp || !read || !destroy) return;
        VkQueryPoolCreateInfo info{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
        info.queryType=VK_QUERY_TYPE_TIMESTAMP;
        info.queryCount=n;
        VkQueryPool handle{};
        if (create(d,&info,nullptr,&handle)!=VK_SUCCESS) return;
        device=d;
        count=n;
        pool=handle;
    }
    void begin(VkCommandBuffer cmd) const noexcept {
        if (!pool) return;
        reset(cmd,pool,0,count);
        stamp(cmd,VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,pool,0);
    }
    void mark(VkCommandBuffer cmd,unsigned index) const noexcept {
        if (pool && index && index<count) stamp(cmd,VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,pool,index);
    }
    Result completed() const noexcept {
        Result out{};
        if (!pool) return out;
        Point values[4]{};
        const auto flags=VK_QUERY_RESULT_64_BIT|VK_QUERY_RESULT_WITH_AVAILABILITY_BIT;
        if (read(device,pool,0,count,sizeof(values),values,sizeof(Point),flags)!=VK_SUCCESS) return out;
        for (unsigned i=1;i<count;++i) out.ns[i-1]=delta(values[i-1],values[i],bits,period);
        return out;
    }
    void release() noexcept {
        if (pool) destroy(device,pool,nullptr);
        pool={};
    }
};
} // namespace uevr::vkprobe
