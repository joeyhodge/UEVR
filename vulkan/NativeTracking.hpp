#pragma once
#include "LiveFrame.hpp"
#include "StereoLayout.hpp"
#ifdef UEVR_ENABLE_VULKAN
#include "StereoStartup.hpp"
#include "SplitViewport.hpp"
#endif
#include <atomic>
#include <intrin.h>

namespace uevr::vkprobe {
// Common Win64 int-index / double-precision callback implementation only.
struct NativeTracking {
    using Offset = void(*)(void*, int32_t, void*, float, void*);
    using Matrix = void*(*)(void*, void*, int32_t);
    uintptr_t base{};
    StereoLayout layout{};
    Offset original_offset{};
    Matrix original_matrix{};
    SRWLOCK access = SRWLOCK_INIT;
    LiveFrame* channel{};
    std::atomic_bool installed{};
#ifdef UEVR_ENABLE_VULKAN
    ViewportAdapter renderer{};
    SplitViewport split{};
    std::atomic_bool rejected{};
#endif
    struct Entry {
        std::atomic_flag busy{};
        TrackedPair pair{};
        uint32_t width{}, height{};
    } catalog[16];
    // Only the verified game thread touches the in-progress transaction.
    TrackedPair current{};
    void* stereo{};
    unsigned mask{};
    std::atomic<uint64_t> offsets{}, projections{}, completed{};
    std::atomic<uint64_t> last_pair_tick{};

    static NativeTracking& get() {
        static NativeTracking bridge;
        return bridge;
    }

    bool eligible(void* device, int32_t eye, void* caller, uintptr_t site) const noexcept {
        return installed.load() && unsigned(eye) < 2 && uintptr_t(caller) == site &&
#ifdef UEVR_ENABLE_VULKAN
               StereoStartup::get().accepts(device) &&
#endif
               GetCurrentThreadId() == *layout.thread &&
               device && *static_cast<void**>(device) == reinterpret_cast<void*>(layout.vtable);
    }

    static __declspec(noinline) void offset(void* self, int32_t eye, void* rot, float scale, void* pos) noexcept {
        auto& t = get();
        if (t.eligible(self, eye, _ReturnAddress(), t.layout.offset_return) && rot && pos && TryAcquireSRWLockShared(&t.access)) {
            const auto ok = t.channel && t.apply(self, eye, rot, scale, pos);
            ReleaseSRWLockShared(&t.access);
            if (ok) return;
        }
        t.original_offset(self, eye, rot, scale, pos);
    }

    bool apply(void* self, unsigned eye, void* rot, float scale, void* pos) noexcept {
        const auto frame = *layout.counter;
        if (!frame) return false;
        if (current.frame != frame) {
            current = {};
            current.frame = frame;
            stereo = self;
            mask = 0;
            if (eye || channel->stopped() || !channel->exchange_pose(current.sample, false) ||
                !FrameClock::within(current.sample.tick,FrameClock::now(channel->streaming_version()),250) ||
                !current.sample.valid()) {
                current.sample = {};
                return false;
            }
        }
        if (self != stereo || !current.sample.sequence || mask != (eye ? 3u : 0u)) return false;
        Rotation rotation{};
        Location origin{};
        std::memcpy(&rotation, rot, sizeof(rotation));
        std::memcpy(&origin, pos, sizeof(origin));
        if (!transform_view(current.sample, eye, scale, rotation, origin)) return false;
        std::memcpy(rot, &rotation, sizeof(rotation));
        std::memcpy(pos, &origin, sizeof(origin));
        std::memcpy(current.game_origin[eye], &origin, sizeof(origin));
        if (!eye) current.yaw = rotation.yaw;
        mask |= 1u << (2 * eye);
        ++offsets;
        return true;
    }

    static __declspec(noinline) void* matrix(void* self, void* out, int32_t eye) noexcept {
        auto& t = get();
        auto* result = t.original_matrix(self, out, eye);
        if (!out || result != out || !t.eligible(self, eye, _ReturnAddress(), t.layout.projection_return) ||
            !TryAcquireSRWLockShared(&t.access)) return result;
        if (t.channel && self == t.stereo && t.mask == (eye ? 7u : 1u) &&
            *t.layout.counter == t.current.frame) {
            Projection p{};
            std::memcpy(&p, out, sizeof(p));
            if (project_view(t.current.sample, eye, p)) {
                std::memcpy(out, &p, sizeof(p));
                ++t.projections;
                t.mask |= 2u << (2 * eye);
                if (t.mask == 15) {
                    if (t.channel->camera_test == 1 || t.channel->camera_test == 2)
                        t.channel->camera_pair(t.current,true);
#ifdef UEVR_ENABLE_VULKAN
                    if (!t.renderer.original)
#endif
                        t.publish(0,0);
                }
            }
        }
        ReleaseSRWLockShared(&t.access);
        return result;
    }

    void publish(uint32_t width,uint32_t height) noexcept {
        auto& slot=catalog[current.frame % 16];
        if (slot.busy.test_and_set()) return;
        slot.pair=current;
        slot.width=width;
        slot.height=height;
        slot.busy.clear();
        last_pair_tick.store(current.sample.tick,std::memory_order_release);
        ++completed;
    }

#ifdef UEVR_ENABLE_VULKAN
    static __declspec(noinline) void render(void* self,void* canvas,void* family) {
        auto& t=get();
        const auto& adapter=t.renderer;
        if (!t.installed.load() || uintptr_t(_ReturnAddress())!=adapter.caller ||
            GetCurrentThreadId()!=*t.layout.thread || !self || !canvas ||
            ViewportReceipt::field<uintptr_t>(uintptr_t(self))!=adapter.table ||
            t.current.frame!=*t.layout.counter || !ViewportReceipt::enter(t.mask)) {
            adapter.original(self,canvas,family);
            return;
        }
        // Only the game thread touches current/mask. Do not hold access
        // across the renderer, or touch the channel after it has retired.
        const auto frame=t.current.frame;
        ViewportReceipt before{},after{};
        auto result=before.read(adapter.layout,uintptr_t(family),t.current);
        unsigned calls{};
        if (result==ViewportReceipt::ok && t.split.version) {
            bool authorized=false;
            if (!t.rejected.load() && TryAcquireSRWLockShared(&t.access)) {
                authorized=t.installed.load() && t.channel && t.channel->permits_split(t.split.version);
                ReleaseSRWLockShared(&t.access);
            }
            // Stop before Draw must not start another split. Once started,
            // finish restoring even if the client exits.
            if (authorized) result=t.split.draw(adapter,self,canvas,family,before,t.layout.counter,frame,calls);
            else result=ViewportReceipt::changed;
        }
        if (!calls) adapter.original(self,canvas,family);
        if (!t.installed.load() || !TryAcquireSRWLockShared(&t.access)) return;
        if (t.channel && !t.channel->stopped()) {
            if (!ViewportReceipt::leave(t.mask,frame,t.current.frame,*t.layout.counter))
                result=ViewportReceipt::changed;
            if (result==ViewportReceipt::ok && t.split.version &&
                (calls!=(t.split.version==LiveFrame::linked_version ? 1u : 2u) ||
                 !t.channel->permits_split(t.split.version)))
                result=ViewportReceipt::rendered;
            if (result==ViewportReceipt::ok) {
                result=after.read(adapter.layout,uintptr_t(family),t.current);
                if (result==ViewportReceipt::ok && before!=after) result=ViewportReceipt::restoration;
            }
            if (result==ViewportReceipt::ok) {
                const auto& rect=before.eyes[1].rect;
                if (calls) {
                    InterlockedExchangeAdd(&t.channel->renderer_calls,LONG(calls));
                    InterlockedIncrement(&t.channel->split_draws);
                }
                t.publish(rect.right,rect.bottom);
                InterlockedIncrement(&t.channel->verified_draws);
            } else {
                t.rejected.store(true);
                InterlockedExchange(&t.channel->last_refusal,LONG(result));
                InterlockedIncrement(&t.channel->refused_draws);
                if (t.split.version) t.channel->close();
            }
        }
        ReleaseSRWLockShared(&t.access);
    }
#endif

    bool resolve(uint64_t frame, TrackedPair& out,const FrameHeader* extent=nullptr) noexcept {
        auto& slot = catalog[frame % 16];
        if (!frame || slot.busy.test_and_set()) return false;
        const bool match = slot.pair.frame == frame && slot.pair.sample.sequence &&
                           (!extent || !slot.width || (extent->width==slot.width && extent->height==slot.height)) &&
                           FrameClock::within(slot.pair.sample.tick,FrameClock::now(FrameClock::precise(slot.pair.sample.tick)),250);
        if (match) out = slot.pair;
        slot.busy.clear();
        return match;
    }

    bool set_slots(bool enable) noexcept {
        auto** slots = reinterpret_cast<void**>(layout.vtable) + 11;
        MEMORY_BASIC_INFORMATION m{};
        if (!VirtualQuery(slots, &m, sizeof(m)) || uintptr_t(m.AllocationBase) != base ||
            m.Type != MEM_IMAGE || m.Protect != PAGE_READONLY ||
            uintptr_t(slots + 2) > uintptr_t(m.BaseAddress) + m.RegionSize) return false;
        auto* a = reinterpret_cast<void*>(original_offset);
        auto* b = reinterpret_cast<void*>(original_matrix);
        auto* x = reinterpret_cast<void*>(&offset);
        auto* y = reinterpret_cast<void*>(&matrix);
        if (enable && (slots[0] != a || slots[1] != b)) return false;
        DWORD previous{}, unused{};
        if (!VirtualProtect(slots, 2 * sizeof(void*), PAGE_READWRITE, &previous)) return false;
        bool ok = true;
        if (enable) {
            ok = InterlockedCompareExchangePointer(slots, x, a) == a &&
                 InterlockedCompareExchangePointer(slots + 1, y, b) == b;
        }
        if (!enable || !ok) {
            const auto old_matrix = InterlockedCompareExchangePointer(slots + 1, b, y);
            const auto old_offset = InterlockedCompareExchangePointer(slots, a, x);
            ok = ok && old_matrix == y && old_offset == x;
        }
        if (VirtualProtect(slots, 2 * sizeof(void*), previous, &unused)) return ok;
        if (enable && ok) {
            InterlockedCompareExchangePointer(slots + 1, b, y);
            InterlockedCompareExchangePointer(slots, a, x);
        }
        VirtualProtect(slots, 2 * sizeof(void*), previous, &unused);
        return false;
    }

    bool start(LiveFrame& f, uintptr_t module, StereoLayout verified,uintptr_t renderer_module=0) noexcept {
        if (base || !module || !verified.ready() || f.stopped()) return false;
        base = module;
        layout = verified;
        original_offset = reinterpret_cast<Offset>(layout.offset);
        original_matrix = reinterpret_cast<Matrix>(layout.projection);
        // Late calls through already-loaded virtuals must retain valid code
        // even after the Vulkan loader releases its last instance.
        HMODULE keep{};
#ifdef UEVR_ENABLE_VULKAN
        if (LiveFrame::receipts(f.backend_version) &&
            (!f.streaming_version() || !renderer.identify(module,renderer_module,layout))) return false;
        if (LiveFrame::split(f.backend_version) && !split.identify(f.backend_version,module,renderer)) return false;
#else
        if (LiveFrame::receipts(f.backend_version)) return false;
#endif
        if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
                reinterpret_cast<LPCWSTR>(&offset), &keep) || !set_slots(true)) return false;
#ifdef UEVR_ENABLE_VULKAN
        if (renderer.original && !renderer.toggle(&render,true)) {
            set_slots(false);
            return false;
        }
#endif
        channel = &f;
        installed.store(true);
        InterlockedExchange(&f.tracking, 1);
        return true;
    }

    bool retire() noexcept {
        if (!installed.exchange(false)) return false;
        AcquireSRWLockExclusive(&access);
        channel = nullptr;
        ReleaseSRWLockExclusive(&access);
        const bool restored=set_slots(false);
#ifdef UEVR_ENABLE_VULKAN
        if (renderer.original) return renderer.toggle(&render,false) && restored;
#endif
        return restored;
    }
};
} // namespace uevr::vkprobe
