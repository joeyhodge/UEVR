#pragma once
#include "GpuPublisher.hpp"
#include <atomic>

namespace uevr::vkprobe {
// The Shipping renderer records its pre- and post-Slate planes in different
// commands. Keep them private until the CPU has proved both commands, the
// completed Present bracket, and the exact pose. The control worker never
// submits to an Unreal queue.
struct FactoryGpu {
    static constexpr unsigned slots=4;
    GpuPublisher publisher{};
    VkCommandBuffer commands[2*slots*slots]{};
    VkInstance instance{};
    PFN_vkGetInstanceProcAddr gipa{};
    enum class Phase { idle, queued, submitted, stale, failed };
    enum class Boundary { submit, submitted, present };
    Boundary at{};
    std::atomic<Phase> phase{};
    std::atomic<VkQueue> owner{};
    VkCommandBuffer command{};
    VkFence fence{};
    uint64_t serial{}, sampled{}, submit_tick{};
    unsigned plane{};
    bool enabled() const noexcept { return instance!=nullptr; }

    static constexpr unsigned index(unsigned pre,unsigned post,bool reuse) noexcept {
        return pre<slots && post>=slots && post<2*slots
            ? (unsigned(reuse)*slots+pre)*slots+(post-slots) : 2*slots*slots;
    }
    bool reserve(VkPhysicalDevice physical,VkDevice device,VkInstance parent,
                 PFN_vkGetInstanceProcAddr proc,PFN_vkGetDeviceProcAddr dev,
                 const VkDeviceCreateInfo& info) noexcept {
        if (!publisher.reserve(physical,device,parent,proc,dev,VK_API_VERSION_1_3,info,commands)) return false;
        instance=parent;
        gipa=proc;
        return true;
    }
    bool prepare(GpuOffer& offer,VkPhysicalDevice physical,PFN_vkGetDeviceProcAddr gdpa,
                 VkBuffer source,uint32_t bytes,const wchar_t* lease,bool timing=false) noexcept {
        if (!enabled() || !source || !bytes || bytes>LiveFrame::capacity || !lease) return false;
        const auto identity=reinterpret_cast<PFN_vkGetPhysicalDeviceProperties2>(
            gipa(instance,"vkGetPhysicalDeviceProperties2"));
        if (!identity) return false;
        VkPhysicalDeviceIDProperties id{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES};
        VkPhysicalDeviceProperties2 props{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2,&id};
        identity(physical,&props);
        auto& p=publisher;
        if (!id.deviceLUIDValid || props.properties.apiVersion<VK_API_VERSION_1_3 ||
            !p.link.init(true,offer,physical,p.owner,instance,gipa,gdpa,VK_API_VERSION_1_3,
                         id.driverUUID,p.graphics,lease)) return false;
        // Pre-record all slot combinations once. The first transfer has
        // never been externally owned, every later one needs an acquire.
        if (timing) p.timing.init(instance,physical,p.owner,p.graphics,gipa,gdpa,2);
        for (unsigned i=0;i<2*slots*slots;++i) {
            const auto cmd=commands[i];
            VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
            if (p.begin(cmd,&begin)!=VK_SUCCESS) return false;
            p.timing.begin(cmd);
            if (i>=slots*slots) p.link.ownership(cmd,true,true);
            const VkBufferCopy regions[]{
                {VkDeviceSize((i/slots)%slots)*bytes,0,bytes},
                {VkDeviceSize(slots+i%slots)*bytes,bytes,bytes}
            };
            p.copy(cmd,source,p.link.buffer,2,regions);
            p.link.ownership(cmd,true,false);
            p.timing.mark(cmd,1);
            if (p.end(cmd)!=VK_SUCCESS) return false;
        }
        return true;
    }
    bool stage(VkQueue q,unsigned pre,unsigned post,uint64_t next,uint64_t tick,VkFence done) noexcept {
        const auto i=index(pre,post,next!=2);
        if (!q || !done || i>=2*slots*slots || !commands[i] || !GpuOffer::ready(next) ||
            phase.load()!=Phase::idle || (owner.load() && owner.load()!=q)) return false;
        owner.store(q);
        command=commands[i];
        plane=pre;
        serial=next;
        sampled=tick;
        fence=done;
        phase.store(Phase::queued,std::memory_order_release);
        return true;
    }
    // Called only from the same externally synchronized queue as the
    // successful Present. Its application submission is always forwarded.
    void pump(VkQueue q,Boundary boundary=Boundary::submit) noexcept {
        if (phase.load(std::memory_order_acquire)!=Phase::queued || q!=owner.load()) return;
        submit_tick=FrameClock::now(FrameClock::precise(sampled));
        if (!fresh_pose(sampled,submit_tick)) { phase.store(Phase::stale); return; }
        at=boundary;
        phase.store(publisher.link.send(true,q,command,fence,serial) ? Phase::submitted : Phase::failed,
                    std::memory_order_release);
    }
    ~FactoryGpu() { publisher.release(); }
};
} // namespace uevr::vkprobe
