#pragma once
#include "FactorySlate.hpp"
#include "FactoryMarkers.hpp"
#include "Readback.hpp"
#include "FactoryGpu.hpp"

namespace uevr::vkprobe {
// Separate, explicitly armed test. The application owns the image, layouts
// and submit order. Each read is recorded in the original primary command
// while we know the exact layout, never against an acquired WSI image.
struct FactoryFrames {
    using Layout=FactorySlate::Layout;
    static constexpr uint32_t slots=FactoryGpu::slots;
    FrameHeader header{};
    uint32_t bytes{};
    struct Window {
        VkSwapchainKHR handle{};
        uint64_t generation{};
        FrameHeader frame{};
        bool matches(const Chain* c) const noexcept {
            return handle && generation && c && c->handle==handle && c->images.generation()==generation &&
                !c->images.retired() && !c->suboptimal && !c->warned &&
                c->transfer_extent.width==frame.width && c->transfer_extent.height==frame.height &&
                c->transfer_format==frame.format && c->color_space==VK_COLOR_SPACE_SRGB_NONLINEAR_KHR;
        }
    } window{};
    // The camera worker joins before the device's observation storage is released.
    SRWLOCK* observations{};
    const DeviceProbe* device{};
    struct Plane {
        std::atomic_bool busy{};
        VkCommandBuffer cmd{};
        uint64_t token{}, tick{};
        VkImage image{};
        Transfer::Proof proof{};
    } planes[slots*2];
    struct Job {
        VkFence fence{};
        std::atomic_bool pending{};
        uint64_t present{}, generation{}, source{};
        uint64_t stamp{};
        unsigned post{};
        bool retirement_only{};
    } jobs[slots*2];
    struct Submit {
        uint64_t present{}, source{}, before{}, after{};
        Layout layout{};
    };
    struct Copy {
        VkCommandBuffer cmd{};
        VkImage image{};
        uint32_t plane{};
    };
    Readback gpu{};
    FactoryGpu output{};
    VkFence export_fence{};
    TrackedPair staged{};
    uint64_t staged_at{}, pose_to_record{}, record_to_stage{}, stage_to_publish{};
    unsigned early_exports{}, timed{}, after_submit{}, before_present{};
    struct Receipt { uint64_t present,frame,request,generation; };
    Receipt receipts[128]{};
    bool continuous{}, split{};
    // Sample failed layouts only. Present already holds the observation
    // lock; publish each immutable slot for the retiring control thread.
    struct Rejection {
        uint64_t present{}, frame{};
        unsigned indexed{}, scene{}, mixed{}, incomplete{}, invalid{};
        char order[25]{}, commands[25]{}, passes[25]{}, pipelines[25]{}, vertices[25]{},
             counts[25]{}, loads[25]{}, streams[25]{}, views[25]{}, shapes[25]{},
             compositing[25]{}, slate[25]{}, slices[25]{}, areas[25]{};
    } rejected[8]{};
    std::atomic_uint samples{};
    void remember(const ClassicTrace::Sequence& s,uint64_t present) noexcept {
        const auto n=samples.load(std::memory_order_relaxed);
        if (n>=std::size(rejected)) return;
        auto& r=rejected[n];
        r.present=present;
        r.frame=s.owner_frame;
        r.indexed=s.indexed_after;
        r.scene=s.scene_position;
        r.mixed=s.mixed_frames;
        r.incomplete=s.incomplete;
        r.invalid=s.invalid;
        const auto save=[](auto& dst,const auto& src) {
            static_assert(sizeof(src)==sizeof(dst));
            std::memcpy(dst,src,sizeof(dst)-1);
        };
        save(r.order,s.order); save(r.commands,s.commands); save(r.passes,s.passes);
        save(r.pipelines,s.pipelines); save(r.vertices,s.vertices); save(r.counts,s.counts);
        save(r.loads,s.loads); save(r.streams,s.streams); save(r.views,s.views);
        save(r.shapes,s.shapes); save(r.compositing,s.compositing); save(r.slate,s.slate);
        save(r.slices,s.slices); save(r.areas,s.areas);
        samples.store(n+1,std::memory_order_release);
    }
    unsigned aged{}, unpaired{}, out_of_order{}, stale_pose{}, occupied{}, late_export{};
    PFN_vkQueueSubmit submit{};
    PFN_vkGetFenceStatus status{};
    PFN_vkResetFences reset{};
    PFN_vkDestroyFence destroy{};
    char uuid[VK_UUID_SIZE*2+1]{};
    std::atomic_bool armed{}, failed{};
    std::atomic_uint recorded{}, composites{}, fenced{}, unsuitable{}, exhausted{}, expired{}, published{};
    std::atomic_uint scene_collisions{}, scene_unproven{};
    std::atomic_uint combined_eyes{}, recycled_eye{}, recycled_hud{};
    uint64_t bound{}, serial{}, delivered{}, last_frame{};
    VkQueue queue{};
    unsigned warm{};
    Layout layout{};

    void cancel() noexcept {
        // A job may be between the two fences when its swapchain retires.
        // Keep all resources until device teardown, but revoke publication.
        failed.store(true);
        armed.store(false);
    }

    static Window current(const DeviceProbe& probe) noexcept {
        Window w{};
        if (!probe.serial || probe.lost) return {};
        for (const auto& c:probe.chains) {
            if (!c.handle) continue;
            if (w.handle || c.matched<3 || c.matched!=c.observed || c.images.retired() ||
                c.suboptimal || c.warned || c.images.generation()!=probe.serial ||
                c.color_space!=VK_COLOR_SPACE_SRGB_NONLINEAR_KHR) return {};
            w={c.handle,probe.serial,{0x31464b56,c.transfer_extent.width,c.transfer_extent.height,
                                      uint32_t(c.transfer_format)}};
            if (!LiveFrame::factory_extent(w.frame)) return {};
        }
        return w;
    }
    Window snapshot() const noexcept {
        AcquireSRWLockShared(observations);
        const auto result=current(*device);
        ReleaseSRWLockShared(observations);
        return result;
    }
    bool prepare(LiveFrame& frame,const wchar_t* lease=nullptr) noexcept {
        if (!device || !observations || frame.factory_gpu!=unsigned(output.enabled())) return false;
        window=snapshot();
        if (!window.handle || !init(window.frame)) return false;
        if (output.enabled() && !output.prepare(frame.offer,gpu.physical,gpu.gdpa,gpu.buffer,bytes,lease,
                                               continuous && frame.timing==1))
            return false;
        // No observation lock across driver calls. Reject a resize while allocating.
        const auto check=snapshot();
        if (window.handle!=check.handle || window.generation!=check.generation ||
            header.width!=check.frame.width || header.height!=check.frame.height) return false;
        // NativeTracking publishes tracking=1 only after this immutable handshake.
        frame.header=header;
        frame.generation=window.generation;
        return true;
    }
    bool init(FrameHeader size) noexcept {
        if (!gpu.device || !gpu.gdpa || !gpu.properties || !submit || !uuid[0] || gpu.buffer ||
            !LiveFrame::factory_extent(size)) return false;
        header=size;
        bytes=header.bytes();
        const auto proc=[&](const char* name){return gpu.gdpa(gpu.device,name);};
        const auto create=reinterpret_cast<PFN_vkCreateFence>(proc("vkCreateFence"));
        status=reinterpret_cast<PFN_vkGetFenceStatus>(proc("vkGetFenceStatus"));
        reset=reinterpret_cast<PFN_vkResetFences>(proc("vkResetFences"));
        destroy=reinterpret_cast<PFN_vkDestroyFence>(proc("vkDestroyFence"));
        if (!create || !status || !reset || !destroy || !gpu.allocate(bytes*slots*2,!output.enabled(),output.enabled()))
            return false;
        VkFenceCreateInfo info{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
        for (auto& j:jobs)
            if (create(gpu.device,&info,nullptr,&j.fence)!=VK_SUCCESS) return false;
        if (continuous && output.enabled() &&
            create(gpu.device,&info,nullptr,&export_fence)!=VK_SUCCESS) return false;
        return true;
    }
    // Called only at vkDestroyDevice, after joining the control worker.
    // A dropped command or unpaired copy cannot release its allocation early.
    ~FactoryFrames() {
        if (export_fence) destroy(gpu.device,export_fence,nullptr);
        for (auto& j:jobs) if (j.fence) destroy(gpu.device,j.fence,nullptr);
        gpu.release();
    }

    // Caller holds the per-device observation lock. Ticket identity travels
    // with the recorded event, not an assumption about worker recording order.
    Copy plan(ClassicTrace& trace, ImageNames& names, Transfer& transfer, DeviceProbe& probe,
              VkCommandBuffer cmd, const ClassicTrace::Pass* pass) noexcept {
        if (!armed.load() || failed.load() || warm<3 || probe.lost || probe.serial!=window.generation ||
            !fresh_pose(NativeTracking::get().last_pair_tick.load(),FrameClock::now(continuous)))
            return {};
        auto* d=trace.dynamic.find(cmd);
        if (!d || !d->used || d->overflow) return {};
        const bool direct=transfer.slot(cmd)==cmd;
        if (pass && split) {
            // Require the exact successful one-time Begin for THIS event.
            // Transfer's direct-mapped slot can be evicted by another worker.
            if (!d->same_recording(cmd)) { ++scene_unproven; return {}; }
        } else if (!direct) return {};
        auto& e=d->events[d->used-1];
        if (e.source!=bound || e.ticket || e.copy!=(!pass) || !window.matches(probe.find(window.handle))) return {};
        const auto& proof=transfer.flight.proof;
        VkImage image{};
        if (pass) {
            if (!FactorySlate::scene_end(*d,*pass,layout,split)) return {};
            image=pass->fb.target.image;
        } else {
            if (!proof || proof.blit || proof.source!=bound || transfer.flight.command!=cmd ||
                proof.chain!=window.handle || proof.generation!=window.generation || proof.format!=header.format ||
                proof.extent.width!=header.width || proof.extent.height!=header.height) return {};
            image=reinterpret_cast<VkImage>(proof.handle);
        }
        if (!image || !FactorySlate::source(names.slot(uint64_t(image),false),bound,header)) return {};
        for (auto wsi:trace.images) if (wsi==image) return {};
        for (unsigned i=pass ? 0 : slots;i<(pass ? slots : slots*2);++i) {
            auto& p=planes[i];
            if (p.busy.exchange(true)) continue;
            e.ticket=p.token=(++serial)*slots*2+i;
            p.cmd=cmd;
            p.image=image;
            p.tick=FrameClock::now(continuous);
            if (pass) {
                if (!direct) ++scene_collisions;
                ++recorded;
            }
            else { p.proof=proof; ++composites; }
            return {cmd,image,i};
        }
        ++exhausted;
        return {};
    }
    void record(Copy c) noexcept {
        if (!c.cmd) return;
        // Before: the single stored attachment has just left its render
        // pass. After: Unreal is already reading the same image for its
        // own transfer. Do not transition the WSI destination or modify waits.
        const bool before=c.plane<slots;
        VkImageMemoryBarrier image{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
        image.srcQueueFamilyIndex=image.dstQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED;
        image.image=c.image;
        image.subresourceRange={VK_IMAGE_ASPECT_COLOR_BIT,0,1,0,1};
        image.oldLayout=VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        image.newLayout=VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
        image.srcAccessMask=VK_ACCESS_MEMORY_READ_BIT|VK_ACCESS_MEMORY_WRITE_BIT;
        image.dstAccessMask=VK_ACCESS_TRANSFER_READ_BIT;
        if (before) gpu.barrier(c.cmd,VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,VK_PIPELINE_STAGE_TRANSFER_BIT,
                                0,0,nullptr,0,nullptr,1,&image);
        VkBufferImageCopy region{};
        region.bufferOffset=VkDeviceSize(c.plane)*bytes;
        region.imageSubresource={VK_IMAGE_ASPECT_COLOR_BIT,0,0,1};
        region.imageExtent={header.width,header.height,1};
        gpu.copy(c.cmd,c.image,VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,gpu.buffer,1,&region);
        VkBufferMemoryBarrier buffer{VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER};
        buffer.buffer=gpu.buffer;
        buffer.offset=region.bufferOffset;
        buffer.size=bytes;
        buffer.srcQueueFamilyIndex=buffer.dstQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED;
        buffer.srcAccessMask=VK_ACCESS_TRANSFER_WRITE_BIT;
        buffer.dstAccessMask=output.enabled() ? VK_ACCESS_TRANSFER_READ_BIT : VK_ACCESS_HOST_READ_BIT;
        std::swap(image.oldLayout,image.newLayout);
        std::swap(image.srcAccessMask,image.dstAccessMask);
        const VkPipelineStageFlags dst=output.enabled() ? 0 : VK_PIPELINE_STAGE_HOST_BIT;
        gpu.barrier(c.cmd,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_ALL_COMMANDS_BIT|dst,
                    0,0,nullptr,1,&buffer,before ? 1 : 0,before ? &image : nullptr);
    }
    static Submit inspect(const ClassicTrace::Sequence& s,uint64_t present,bool split=false) noexcept {
        return {present,s.source,s.scene_ticket,s.final_ticket,FactorySlate::classify(s,split)};
    }
    Submit observe(const ClassicTrace::Sequence& s,uint64_t present) noexcept {
        const auto result=inspect(s,present,split);
        if (continuous && armed.load()) {
            if (result.layout==Layout::unknown) remember(s,present);
            else if (split && result.layout==Layout::hud) {
                if (s.commands[1]=='A') {
                    if (s.first_recording==s.second_recording) ++combined_eyes;
                    else ++recycled_eye;
                } else if (s.commands[2]=='A') ++recycled_hud;
            }
        }
        return result;
    }
    // A HUD transition can yield only one of the two copies. We have
    // exact submitted tickets on this queue, but no display authority.
    // Reclaim only those slots, and only after the presentation fence.
    Job* discard(const Submit& s) noexcept {
        if (!continuous || (!s.before && !s.after)) return nullptr;
        const unsigned a=unsigned(s.before%(2*slots)), b=unsigned(s.after%(2*slots));
        const auto i=s.before ? a : b;
        if ((s.before && (a>=slots || !planes[a].busy.load() || planes[a].token!=s.before)) ||
            (s.after && (b<slots || !planes[b].busy.load() || planes[b].token!=s.after)) ||
            jobs[i].pending.load()) {
            failed.store(true);
            return nullptr;
        }
        auto& job=jobs[i];
        job.post=s.after ? b : i;
        job.retirement_only=true;
        return &job;
    }
    // Only successful, single-chain application presentations on the
    // original graphics queue. A change in identity ends this session.
    // Protected by the same observation lock as plan(). Do not call the
    // downstream driver while holding it.
    Job* presented(Submit s,const Pending& item,uint64_t stamp,bool valid) noexcept {
        if (!armed.load() || failed.load()) return nullptr;
        if (!valid || !window.handle || item.handle!=window.handle || item.generation!=window.generation ||
            !item.queue.handle || item.queue.flags ||
            (output.enabled() && item.queue.family!=output.publisher.graphics) ||
            (bound && (queue!=item.queue.handle || bound!=s.source))) {
            failed.store(true);
            return nullptr;
        }
        if (s.layout==Layout::unknown) { ++unsuitable; warm=0; return discard(s); }
        if (s.layout!=layout) { warm=0; layout=s.layout; }
        if (!bound) { queue=item.queue.handle; bound=s.source; }
        if (warm<3) { ++warm; return discard(s); }
        if (!s.before || !s.after) return discard(s);
        const auto pre=unsigned(s.before%(2*slots)), post=unsigned(s.after%(2*slots));
        auto& a=planes[pre];
        auto& b=planes[post];
        if (pre>=slots || post<slots || stamp>=PresentTimeline::invalid-2 ||
            !a.busy.load() || !b.busy.load() || a.token!=s.before || b.token!=s.after ||
            a.image!=b.image || a.cmd==b.cmd || b.proof.chain!=item.handle ||
            b.proof.index!=item.image.index || b.proof.generation!=item.generation ||
            b.proof.source!=s.source || jobs[pre].pending.load()) { failed.store(true); return nullptr; }
        auto& j=jobs[pre];
        j.retirement_only=false;
        j.present=s.present;
        j.generation=item.generation;
        j.source=s.source;
        j.post=post;
        j.stamp=stamp;
        return &j;
    }
    void signal(VkQueue q,Job& j) noexcept {
        // Fence prior work on this queue without touching the game's fence.
        if ((!j.retirement_only && q!=queue) || submit(q,0,nullptr,j.fence)!=VK_SUCCESS) {
            failed.store(true);
            return;
        }
        ++fenced;
        j.pending.store(true);
    }
    void release_planes(unsigned i) noexcept {
        const auto post=jobs[i].post;
        jobs[i].pending.store(false);
        if (post!=i) planes[post].busy.store(false);
        planes[i].busy.store(false);
    }
    void publish(LiveFrame& frame,unsigned i,const TrackedPair& pair) noexcept {
        const auto& j=jobs[i];
        const auto index=published.load();
        if ((index>=std::size(receipts) && !continuous) || !armed.load() || failed.load() || frame.stopped() ||
            !window.generation || window.generation!=j.generation || !bound || bound!=j.source) {
            frame.close();
            return;
        }
        frame.api=VK_API_VERSION_1_3;
        std::memcpy(frame.uuid,uuid,sizeof(uuid));
        frame.source=j.source;
        frame.serial=delivered=j.present;
        frame.rendered=pair;
        last_frame=pair.frame;
        frame.timestamp=planes[i].tick;
        if (continuous && frame.timing==1) {
            const auto transfer=output.publisher.timing.completed();
            frame.times={staged_at,output.submit_tick,FrameClock::now(),transfer.ns[0]};
        }
        if (output.enabled()) frame.transfer_serial=output.serial;
        else {
            const auto* data=static_cast<const unsigned char*>(gpu.mapped);
            std::memcpy(frame.pixels,data+bytes*i,bytes);
            std::memcpy(frame.pixels+bytes,data+bytes*j.post,bytes);
        }
        if (!armed.load() || failed.load() || frame.stopped() ||
            !frame.take(LiveFrame::writing,LiveFrame::ready)) {
            frame.close();
            return;
        }
        if (!continuous && index<std::size(receipts)) receipts[index]={j.present,pair.frame,pair.sample.sequence,j.generation};
        if (continuous) {
            after_submit+=output.at==FactoryGpu::Boundary::submitted;
            before_present+=output.at==FactoryGpu::Boundary::present;
            const auto now=FrameClock::now();
            const auto recorded=planes[i].tick;
            if (pair.sample.tick<=recorded && recorded<=staged_at && staged_at<=now) {
                ++timed;
                pose_to_record+=recorded-pair.sample.tick;
                record_to_stage+=staged_at-recorded;
                stage_to_publish+=now-staged_at;
            }
        }
        ++published;
    }
    void retire_export(LiveFrame& frame) noexcept {
        using Phase=FactoryGpu::Phase;
        const auto state=output.phase.load(std::memory_order_acquire);
        if (state==Phase::idle || state==Phase::queued) return;
        if (state==Phase::failed) { failed.store(true); return; }
        // Streaming has a separate fence for the one outstanding export.
        // Retain the private planes until BOTH submissions retire. If the
        // export expired before submit only the original fence is in use.
        if (export_fence) {
            auto& original=jobs[output.plane].fence;
            const auto r=status(gpu.device,original);
            if (r==VK_NOT_READY) return;
            if (r!=VK_SUCCESS) { failed.store(true); return; }
        }
        if (state==Phase::stale) {
            if (export_fence && reset(gpu.device,1,&jobs[output.plane].fence)!=VK_SUCCESS) {
                failed.store(true);
                return;
            }
            // Nothing was submitted. The same timeline value is still available.
            ++expired;
            ++late_export;
            InterlockedExchange(&frame.state,LiveFrame::available);
        } else {
            const auto result=status(gpu.device,output.fence);
            if (result==VK_NOT_READY) return;
            // A late, completed streaming export still needs a return
            // acquire. The host retires it without displaying either plane.
            const VkFence done[]{output.fence,jobs[output.plane].fence};
            if (result!=VK_SUCCESS || reset(gpu.device,export_fence ? 2u : 1u,done)!=VK_SUCCESS ||
                (!continuous && !fresh_pose(staged.sample.tick,GetTickCount64()))) {
                failed.store(true);
                return;
            }
            publish(frame,output.plane,staged);
        }
        release_planes(output.plane);
        output.phase.store(Phase::idle);
    }
    // Only this worker clears pending. Snapshot each slot once: producers
    // may add another job, but cannot replace one in this batch. In a burst
    // prefer the newest complete marker bracket, not the lowest slot index.
    unsigned pending_order(unsigned (&order)[slots*2]) const noexcept {
        unsigned count{};
        for (unsigned i=0;i<slots*2;++i) {
            const auto& j=jobs[i];
            if (!j.pending.load(std::memory_order_acquire)) continue;
            unsigned at=count++;
            if (continuous && !j.retirement_only) {
                while (at && (jobs[order[at-1]].retirement_only ||
                              jobs[order[at-1]].present<j.present)) {
                    order[at]=order[at-1];
                    --at;
                }
            }
            order[at]=i;
        }
        return count;
    }
    // Sole reader/retirer: the PID-bound camera worker. In GPU mode a
    // verified pair retains BOTH private planes through its export fence.
    void poll(LiveFrame& frame) noexcept {
        if (!armed.load() || failed.load()) { frame.close(); return; }
        if (output.enabled()) retire_export(frame);
        if (failed.load()) { frame.close(); return; }
        unsigned order[slots*2];
        const auto count=pending_order(order);
        for (unsigned n=0;n<count;++n) {
            const auto i=order[n];
            auto& j=jobs[i];
            if (output.phase.load()!=FactoryGpu::Phase::idle && output.plane==i) continue;
            const auto result=status(gpu.device,j.fence);
            const bool early=result==VK_NOT_READY;
            if (!early && result!=VK_SUCCESS) { failed.store(true); return; }
            if (early && (!export_fence || j.retirement_only ||
                output.phase.load()!=FactoryGpu::Phase::idle ||
                InterlockedCompareExchange(&frame.state,0,0)!=LiveFrame::available)) continue;
            if (j.retirement_only) {
                if (reset(gpu.device,1,&j.fence)!=VK_SUCCESS) { failed.store(true); return; }
                release_planes(i);
                continue;
            }
            const auto now=FrameClock::now(continuous);
            const auto tick=planes[i].tick;
            auto& journal=FactoryMarkers::timeline;
            PresentTimeline::Stamp tail{};
            if (!journal.read(j.stamp+2,tail) && fresh_pose(tick,now)) continue;
            PresentTimeline::Match m{};
            TrackedPair pair{};
            unsigned* skip=nullptr;
            if (!fresh_pose(tick,now)) skip=&aged;
            else if (!journal.bracket(j.stamp,j.present,j.generation,m)) skip=&unpaired;
            else if (j.present<=delivered || m.frame<=last_frame) skip=&out_of_order;
            else if (!NativeTracking::get().resolve(m.frame,pair,&header) || pair.sample.sequence!=m.request ||
                     !fresh_pose(pair.sample.tick,now)) skip=&stale_pose;
            else if ((output.enabled() && InterlockedCompareExchange(&frame.gpu_ready,0,0)!=1) ||
                     !frame.take(LiveFrame::available,LiveFrame::writing)) skip=&occupied;
            // The camera worker never submits. After the complete marker
            // bracket, pump() may enqueue reads on the original queue:
            // record() already orders each plane's transfer write -> read.
            if (skip && early) continue;
            if ((skip || !export_fence) && reset(gpu.device,1,&j.fence)!=VK_SUCCESS) {
                failed.store(true);
                frame.close();
                return;
            }
            if (!skip) {
                if (output.enabled()) {
                    staged=pair;
                    staged_at=now;
                    early_exports+=unsigned(early);
                    if (!output.stage(queue,i,j.post,uint64_t(published.load())+2,pair.sample.tick,
                                      export_fence ? export_fence : j.fence))
                        failed.store(true);
                } else {
                    publish(frame,i,pair);
                    release_planes(i);
                }
                continue;
            }
            ++*skip;
            ++expired;
            release_planes(i);
        }
    }
};
} // namespace uevr::vkprobe
