#pragma once
#include "LiveFrame.hpp"
#include "Readback.hpp"
#include "SlateTrace.hpp"
#include "NativeTracking.hpp"
#include "GpuPublisher.hpp"
#include <atomic>
#include <cstdio>
#include <thread>

namespace uevr::vkprobe {
#ifdef UEVR_ENABLE_VULKAN
bool backend_layer_requested() noexcept;
bool start_backend_tracking(LiveFrame&) noexcept;
#endif
// Simulator transport only. One device, one graphics queue, two GPU slots.
// When occupied skip capture, never delay a game command for the consumer.
struct VulkanHook {
    enum class State { idle, capturing, recorded, pending, stopped };
    std::atomic<State> state{State::idle};
    LiveChannel channel;
    Readback storage;
    GpuPublisher gpu;
    bool gpu_mode{};
    struct Slot {
        VkFence fence{};
        uint64_t timestamp{}, serial{};
        bool in_flight{}, publish{};
        TrackedPair rendered{};
        uint64_t submit_tick{};
    } slots[2];
    std::atomic_uint occupied{};
    unsigned active{};
    static constexpr uint32_t stride = 2 * LiveFrame::capacity;
    PFN_vkDestroyFence destroy_fence{};
    PFN_vkGetFenceStatus status{};
    PFN_vkResetFences reset{};
    PFN_vkWaitForFences wait{};
    PFN_vkQueueSubmit submit{};
    VkQueue owner{};
    VkQueue candidate{};
    unsigned stable{};
    uint64_t generation{}, source{}, view{}, ticket{}, pairs{}, discarded{};
    std::atomic_uint64_t published{}, failed{};
    HANDLE wake{};
    std::thread worker;
    std::atomic<VkCommandBuffer> recording{};
    VkImage image{};
    FrameHeader header{};
    uint64_t last_start{}, earliest{}, delivered{};
    bool claimed{}, submitted{}, display{};
    bool tracking{};
    LONG worker_retired{};
    bool continuous{};
    TrackedPair rendered{};
    uint64_t labels{}, matched{}, last_frame{}, late_poses{};
    uint64_t measured{}, min_age{UINT64_MAX}, max_age{}, recording_ms{}, present_ms{};

    bool init(VkDevice device, VkPhysicalDevice physical, PFN_vkGetDeviceProcAddr gdpa,
              PFN_vkGetInstanceProcAddr gipa, VkInstance instance, uint32_t api,
              const VkDeviceCreateInfo& device_info) noexcept {
        if (!channel.open()) return false;
        auto& out = *channel.frame;
        auto identity = reinterpret_cast<PFN_vkGetPhysicalDeviceProperties2>(gipa(instance, "vkGetPhysicalDeviceProperties2"));
        if (!identity) return false;
        VkPhysicalDeviceIDProperties id{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES};
        VkPhysicalDeviceProperties2 props{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &id};
        identity(physical, &props);
        if (!id.deviceLUIDValid || VK_API_VERSION_MAJOR(api) != 1 || VK_API_VERSION_MINOR(api) < 1 ||
            props.properties.apiVersion < VK_API_VERSION_1_1) return false;
        storage.device = device;
        storage.physical = physical;
        storage.gdpa = gdpa;
        storage.properties = reinterpret_cast<PFN_vkGetPhysicalDeviceMemoryProperties>(gipa(instance, "vkGetPhysicalDeviceMemoryProperties"));
#define LIVE_FN(fn) reinterpret_cast<PFN_##fn>(gdpa(device, #fn))
        auto create = LIVE_FN(vkCreateFence);
        destroy_fence = LIVE_FN(vkDestroyFence);
        status = LIVE_FN(vkGetFenceStatus);
        reset = LIVE_FN(vkResetFences);
        wait = LIVE_FN(vkWaitForFences);
        submit = LIVE_FN(vkQueueSubmit);
#undef LIVE_FN
        if (!create || !destroy_fence || !status || !reset || !wait || !submit || out.stopped() ||
            InterlockedCompareExchange(&out.owner, LONG(GetCurrentProcessId()), 0)) return false;
        claimed = true;
        VkFenceCreateInfo info{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
        for (auto& slot : slots) {
            VkFence result{};
            if (create(device, &info, nullptr, &result) != VK_SUCCESS) return false;
            slot.fence = result;
        }
        gpu_mode=LiveGpu::requested();
        continuous=LiveFrame::host_requested();
#ifdef UEVR_ENABLE_VULKAN
        if (!out.negotiate(continuous,gpu_mode && StereoStartup::requested() && backend_layer_requested()))
            return false;
#else
        if (continuous || !out.negotiate(false,false)) return false;
#endif
        wchar_t track[2]{};
        const bool requested_tracking=GetEnvironmentVariableW(L"UEVR_VULKAN_TRACK",track,2)==1 && track[0]==L'1';
        if (gpu_mode) {
            GpuOffer local{};
            if (!requested_tracking || out.camera_test || out.gpu_ready || out.offer.size ||
                !StereoLayout::development(uintptr_t(GetModuleHandleW(nullptr))).ready() ||
                !gpu.init(local,physical,device,instance,gipa,gdpa,api,id.driverUUID,device_info)) return false;
            if (continuous && out.timing==1)
                gpu.timing.init(instance,physical,device,gpu.graphics,gipa,gdpa,2);
            out.offer=local;
        }
        if (!storage.allocate(gpu_mode ? stride : 2 * stride, !gpu_mode, gpu_mode)) return false;
        for (size_t i = 0; i < VK_UUID_SIZE; ++i)
            sprintf_s(out.uuid + i * 2, 3, "%02x", unsigned(id.deviceUUID[i]));
        out.api = api;
        if (requested_tracking) {
#ifdef UEVR_ENABLE_VULKAN
            tracking = gpu_mode && start_backend_tracking(out);
#else
            const auto exe = uintptr_t(GetModuleHandleW(nullptr));
            tracking = NativeTracking::get().start(out,exe,StereoLayout::development(exe));
#endif
            if (!tracking || !start_worker()) return false;
        }
        wchar_t delay[3]{};
        auto n = GetEnvironmentVariableW(L"UEVR_VULKAN_DELAY", delay, 3);
        if (n && n < 3) earliest = GetTickCount64() + 1000ull * std::wcstoul(delay, nullptr, 10);
        return true;
    }

    // Called under the layer observation lock. Earlier evidence only arms
    // recording; publication requires the same ticket on the current submit.
    bool arm(SlateTrace& slate, VkCommandBuffer cmd) noexcept {
        auto& r = slate.slot(cmd);
        if (!owner || r.command != cmd || r.marker != SlateTrace::Kind::slate || !r.elements_depth ||
            r.pass.kind != SlateTrace::Kind::slate || r.pass.ticket || !view ||
            r.pass.view.lifetime != view || r.pass.view.source != source ||
            r.extent.width != header.width || r.extent.height != header.height ||
            state.load() != State::idle || channel.frame->stopped() ||
            InterlockedCompareExchange(&channel.frame->state, 0, 0) != LiveFrame::available) return false;
        auto now = FrameClock::now(continuous);
        const auto busy = occupied.load();
        if (gpu_mode && published) {
            if (InterlockedCompareExchange(&channel.frame->gpu_ready,0,0)!=1) return false;
            // The first packet only negotiates the device. After that,
            // stop allocating tickets or copying pixels without new poses,
            // even if the simulator was terminated without closing the map.
            if (!fresh_pose(NativeTracking::get().last_pair_tick.load(std::memory_order_acquire),now)) return false;
        }
        // Recheck mailbox ownership after the worker releases the last slot.
        // Never recycle the export while the consumer is still reading it.
        if (busy == 3 || (!continuous && now - last_start < 15) || ticket == UINT64_MAX ||
            (gpu_mode && (busy || InterlockedCompareExchange(&channel.frame->state,0,0)!=LiveFrame::available))) return false;
        active = busy & 1;
        last_start = now;
        recording = cmd;
        image = reinterpret_cast<VkImage>(r.pass.view.image);
        r.pass.ticket = ++ticket;
        state.store(State::capturing);
        return true;
    }

    // Only outside dynamic rendering. Preserve the original pixels and layout
    // on both sides of the Slate pass. No modifications to the game's submits.
    void capture(VkCommandBuffer cmd, bool after) noexcept {
        VkImageMemoryBarrier b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
        b.image = image;
        b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT,0,1,0,1};
        b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        b.oldLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        b.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
        b.srcAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
        b.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
        storage.barrier(cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                        0, 0, nullptr, 0, nullptr, 1, &b);
        VkBufferImageCopy copy{};
        copy.bufferOffset = active * stride + (after ? header.bytes() : 0);
        copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        copy.imageExtent = {header.width, header.height, 1};
        storage.copy(cmd, image, b.newLayout, storage.buffer, 1, &copy);
        b.oldLayout = b.newLayout;
        b.newLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        b.srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
        b.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
        VkBufferMemoryBarrier host{VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER};
        host.buffer = storage.buffer;
        host.offset = active * stride;
        host.size = 2ull * header.bytes();
        host.srcQueueFamilyIndex = host.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        host.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        host.dstAccessMask = gpu_mode ? VK_ACCESS_TRANSFER_READ_BIT : VK_ACCESS_HOST_READ_BIT;
        storage.barrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT | VK_PIPELINE_STAGE_HOST_BIT,
                        0, 0, nullptr, after ? 1 : 0, after ? &host : nullptr, 1, &b);
        if (after) state.store(State::recorded);
    }

    // Track the single one-shot capture command independently of the lossy
    // marker table. This proves retirement only, never permission to display.
    void submitted_to(VkQueue queue, uint32_t count, const VkSubmitInfo* submits, VkResult result) noexcept {
        if (state.load() != State::recorded || submitted || count > 64) return;
        const auto cmd = recording.load();
        for (uint32_t i = 0; i < count; ++i) {
            const auto& s = submits[i];
            if (s.commandBufferCount > 1024) return;
            for (uint32_t j = 0; j < s.commandBufferCount; ++j) {
                if (s.pCommandBuffers[j] != cmd) continue;
                if (queue != owner || result != VK_SUCCESS) { stop(); return; }
                submitted = true;
                return;
            }
        }
    }

    // Serialized by the observation lock. A live channel never spans a resize.
    bool accept(VkQueue queue, const Transfer::Proof& p, uint64_t lifetime, uint64_t submitted_ticket,
                uint32_t family=UINT32_MAX) noexcept {
        if (gpu_mode && family!=gpu.link.family) { stop(); return false; }
        const FrameHeader h{0x31464b56, p.extent.width, p.extent.height, uint32_t(p.format)};
        if (!queue || !p || !p.generation || !p.named || p.blit || !lifetime || !LiveFrame::supports(h) ||
            channel.frame->stopped() || GetTickCount64() < earliest) return false;
        if (!owner) {
            // UE can replace the startup window immediately. Do not pin that
            // transient generation or reuse its buffers across the resize.
            if (candidate != queue || p.generation != generation || p.source != source || lifetime != view ||
                h.width != header.width || h.height != header.height) {
                candidate = queue;
                generation = p.generation;
                source = p.source;
                view = lifetime;
                header = h;
                stable = 0;
            }
            if (++stable < 4) return false;
            owner = queue;
        }
        if (owner != queue || p.generation != generation || p.source != source || lifetime != view ||
            h.width != header.width || h.height != header.height) {
            stop();
            return false;
        }
        ++pairs;
        return state.load() == State::recorded && submitted && submitted_ticket && submitted_ticket == ticket;
    }

    bool retire(bool authorized, uint64_t frame = 0) noexcept {
        if (!submitted || state.load() != State::recorded) return false;
        submitted = false;
        rendered = {};
        if (tracking && authorized) {
            labels += frame != 0;
            if (frame > last_frame && NativeTracking::get().resolve(frame, rendered, &header)) {
                last_frame = frame;
                ++matched;
            } else if (published) {
                // Only one untracked startup sample is allowed, for device
                // negotiation. It is never submitted as a tracked projection.
                authorized = false;
            }
        }
        display = authorized;
        state.store(State::pending);
        return true;
    }

    void stop() noexcept { channel.frame->close(); }
    void fail() noexcept { ++failed; state.store(State::stopped); stop(); }

    // Only the presenting queue submits. A tracked run must not wait for
    // another Present to discover the previous GPU copy already completed.
    void presented(VkQueue queue, bool enqueue) noexcept {
        if (channel.frame->stopped()) return;
        if (enqueue) {
            auto& slot = slots[active];
            if (slot.in_flight) { fail(); return; }
            const auto serial=published.load()+1;
            // Once exported this image must be acquired and released by the
            // peer before reuse. Retire stale pairs locally *before* export.
            if (gpu_mode && display && serial > 1) {
                const auto now=FrameClock::now(continuous);
                slot.submit_tick=now;
                const auto sampled=rendered.sample.tick;
                if (FrameClock::ordered(sampled,last_start) && last_start<=now) {
                    const auto age=FrameClock::ms(sampled,now);
                    min_age=(std::min)(min_age,age);
                    max_age=(std::max)(max_age,age);
                    recording_ms+=FrameClock::ms(sampled,last_start);
                    present_ms+=FrameClock::ms(last_start,now);
                    ++measured;
                }
                if (!fresh_pose(sampled,now)) {
                    display = false;
                    ++late_poses;
                }
            }
            // The negotiation frame has no pixels and cannot be presented.
            // Do not expose any rejected game frame to the peer.
            if (gpu_mode && display && serial>1) {
                if (!gpu.publish(queue,storage.buffer,2*header.bytes(),slot.fence,serial)) { fail(); return; }
            } else if (submit(queue,0,nullptr,slot.fence)!=VK_SUCCESS) { fail(); return; }
            slot.in_flight = true;
            slot.timestamp = last_start;
            slot.serial = ticket;
            slot.publish = display;
            slot.rendered = rendered;
            occupied.fetch_or(1u << active);
            state.store(State::idle);
            if (wake && !SetEvent(wake)) fail();
        }
        if (!wake) complete_slots(occupied.load());
    }

    // Only this consumer reads, resets and releases occupied fences. A slot
    // is published to it after vkQueueSubmit returns and cannot be written
    // again by the producer until its bit clears.
    bool start_worker() noexcept {
        if (wake || !(wake = CreateEventW(nullptr, FALSE, FALSE, nullptr))) return false;
        try {
            worker = std::thread([this] {
                while (!channel.frame->stopped()) {
                    if (continuous && !channel.frame->alive(GetTickCount64())) { stop(); break; }
                    const unsigned busy = occupied.load();
                    if (!busy) {
                        const auto w=WaitForSingleObject(wake, continuous ? 200 : INFINITE);
                        if (w==WAIT_TIMEOUT && continuous) continue;
                        if (w!=WAIT_OBJECT_0) { fail(); break; }
                        continue;
                    }
                    VkFence pending[2]{};
                    unsigned n{};
                    for (unsigned i = 0; i < 2; ++i)
                        if (busy & (1u << i)) pending[n++] = slots[i].fence;
                    const auto result = wait(storage.device, n, pending, VK_FALSE, 4000000ull);
                    if (result == VK_TIMEOUT) continue;
                    if (result != VK_SUCCESS) { fail(); break; }
                    complete_slots(busy);
                }
                // A disconnected headset must not keep camera overrides
                // installed until game exit. Only the owner worker writes
                // the retirement result; the teardown path joins it first.
                if (continuous && tracking) worker_retired=restore_camera() ? 2 : -2;
            });
        } catch (...) {
            CloseHandle(wake);
            wake = nullptr;
            return false;
        }
        return true;
    }

    void finish_worker() noexcept {
        if (!worker.joinable()) return;
        stop();
        SetEvent(wake);
        worker.join();
        CloseHandle(wake);
        wake = nullptr;
    }

    void complete_slots(unsigned busy) noexcept {
        // Presentation may finish a frame later. Do not stall recording or
        // publish out of order if both fences complete on the same poll.
        unsigned complete{}, newest = 2;
        for (unsigned i = 0; i < 2; ++i) {
            auto& slot = slots[i];
            if (!(busy & (1u << i))) continue;
            const auto done = status(storage.device, slot.fence);
            if (done == VK_NOT_READY) continue;
            if (done != VK_SUCCESS) { fail(); return; }
            slot.in_flight = false;
            if (reset(storage.device, 1, &slot.fence) != VK_SUCCESS) { fail(); return; }
            complete |= 1u << i;
            ++discarded;
            if (slot.publish && slot.serial > delivered && (newest == 2 || slot.serial > slots[newest].serial))
                newest = i;
        }
        if (!complete) return;
        auto& dst = *channel.frame;
        if (newest != 2 && !dst.stopped() && dst.take(LiveFrame::available, LiveFrame::writing)) {
            dst.header = header;
            dst.generation = generation;
            dst.source = source;
            dst.serial = ++published;
            dst.timestamp = slots[newest].timestamp;
            dst.rendered = slots[newest].rendered;
            if (continuous && dst.timing==1 && dst.serial>1) {
                const auto transfer=gpu.timing.completed();
                const auto sent=slots[newest].submit_tick;
                dst.times={sent,sent,FrameClock::now(),transfer.ns[0]};
            }
            delivered = slots[newest].serial;
            --discarded;
            if (!gpu_mode)
                std::memcpy(dst.pixels, static_cast<unsigned char*>(storage.mapped) + newest * stride, 2ull * header.bytes());
            InterlockedExchange(&dst.state, LiveFrame::ready);
        } else if (gpu_mode && newest!=2 && !dst.stopped()) { fail(); return; }
        occupied.fetch_and(~complete);
    }

    bool restore_camera() noexcept {
        const bool restored = NativeTracking::get().retire();
        InterlockedExchange(&channel.frame->tracking, restored ? 2 : -2);
        return restored;
    }

    bool retire_tracking() noexcept {
        if (!tracking) return false;
        tracking = false;
        return worker_retired ? worker_retired==2 : restore_camera();
    }

    ~VulkanHook() {
        finish_worker();
        if (claimed) stop();
        if (tracking) retire_tracking();
        // A driver-side empty submission can outlive the application's last
        // game fence. Wait only during teardown, never on a game frame.
        for (auto& slot : slots) {
            if (slot.in_flight) {
                auto result = wait(storage.device, 1, &slot.fence, VK_TRUE, UINT64_MAX);
                if (result != VK_SUCCESS && result != VK_ERROR_DEVICE_LOST) return;
            }
            if (slot.fence) destroy_fence(storage.device, slot.fence, nullptr);
        }
        gpu.release();
        storage.release();
    }
};
} // namespace uevr::vkprobe
