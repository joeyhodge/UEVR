#pragma once
#include "NativeTracking.hpp"
#include "PresentTimeline.hpp"

namespace uevr::vkprobe {
// Epic CL 588266 only. Slate enqueues a copy of GFrameCounterRenderThread
// on each side of Begin/EndDrawingViewport. Forward the markers unchanged;
// never sample a global counter on an RHI worker.
struct FactoryMarkers {
    using Marker = void(*)(uint64_t);
    inline static Marker original_end{}, original_start{};
    inline static std::atomic_bool recording{};
    inline static PresentTimeline timeline{};
    void** slots{};
    uintptr_t image{};

    static void note(PresentTimeline::Stage stage,uint64_t frame) noexcept {
        if (!recording.load(std::memory_order_acquire)) return;
        TrackedPair pair{};
        const bool exact=NativeTracking::get().resolve(frame,pair) &&
                         fresh_pose(pair.sample.tick,FrameClock::now(FrameClock::precise(pair.sample.tick)));
        timeline.record({stage,GetCurrentThreadId(),frame,exact ? pair.sample.sequence : 0,0,true});
    }
    static void start(uint64_t frame) {
        original_start(frame);
        note(PresentTimeline::Stage::start,frame);
    }
    static void end(uint64_t frame) {
        note(PresentTimeline::Stage::end,frame);
        original_end(frame);
    }

    static bool verified(uintptr_t base, uintptr_t rhi, uintptr_t engine, uintptr_t core) noexcept {
        constexpr ImageIdentity slate{663552,{0x5bfd6122,0xe018,0xcf1f,{0x13,0x22,0x53,0xda,0x22,0xe0,0x33,0x6d}}};
        constexpr ImageIdentity command{892928,{0x726b50d2,0x5928,0x0541,{0x95,0x0a,0xba,0xee,0x4f,0xdf,0x5c,0x20}}};
        if (!engine || !core || !slate.matches(base) || !command.matches(rhi)) return false;
        const auto ptr=[base](uintptr_t rva) {return *reinterpret_cast<const uintptr_t*>(base+rva);};
        const auto bytes=[base](uintptr_t rva,const char* data,size_t length) {
            return !std::memcmp(reinterpret_cast<const void*>(base+rva),data,length);
        };
        // Verify both the command vtables and direct (bypass) forms. An
        // existing redirect, different command ABI or mixed update is a veto.
        return ptr(0x643e8)==core+0x823348 && ptr(0x64a18)==rhi+0x4d350 && ptr(0x64a10)==rhi+0x56260 &&
            ptr(0x70c90)==base+0x352d0 && ptr(0x70c98)==base+0x352e0 &&
            bytes(0x352d0,"\x48\x8b\x49\x10\x48\xff\x25\x55\xf6\x02\x00",11) &&
            bytes(0x352e0,"\x48\x8b\x49\x10\x48\xff\x25\x3d\xf6\x02\x00",11) &&
            bytes(0x490d4,"\x48\x8b\x1d\x0d\xb3\x01\x00",7) &&
            bytes(0x4937c,"\x48\x8b\x1d\x65\xb0\x01\x00",7) &&
            bytes(0x49176,"\x48\x89\x59\x10",4) && bytes(0x49417,"\x48\x89\x59\x10",4) &&
            bytes(0x49192,"\xff\x15\x80\xb8\x01\x00",6) && bytes(0x49291,"\xff\x15\x79\xb7\x01\x00",6) &&
            bytes(0x4917f,"\xff\x15\xab\xb7\x01\x00",6) && bytes(0x49420,"\xff\x15\x02\xb5\x01\x00",6) &&
            ptr(0x64928)==engine+0x168dc70 && ptr(0x64930)==engine+0x168dd70 &&
            ptr(0x64928)==uintptr_t(GetProcAddress(HMODULE(engine),"?SetPresentLatencyMarkerEnd@UEngine@@SAX_K@Z")) &&
            ptr(0x64930)==uintptr_t(GetProcAddress(HMODULE(engine),"?SetPresentLatencyMarkerStart@UEngine@@SAX_K@Z"));
    }

    // Only the two adjacent Slate imports, never the shared engine exports.
    // Remove only pointers we still own, even on partial installation.
    static bool exchange(void** targets,void* a,void* b,void* x,void* y,bool enable) noexcept {
        if (enable) {
            if (InterlockedCompareExchangePointer(targets,x,a)!=a) return false;
            if (InterlockedCompareExchangePointer(targets+1,y,b)==b) return true;
            InterlockedCompareExchangePointer(targets,a,x);
            return false;
        }
        const bool second=InterlockedCompareExchangePointer(targets+1,b,y)==y;
        const bool first=InterlockedCompareExchangePointer(targets,a,x)==x;
        return first && second;
    }

    bool toggle(bool enable) noexcept {
        MEMORY_BASIC_INFORMATION m{};
        constexpr auto span=2*sizeof(void*);
        if (!slots || !VirtualQuery(slots,&m,sizeof(m)) || uintptr_t(m.AllocationBase)!=image ||
            m.Type!=MEM_IMAGE || m.State!=MEM_COMMIT || m.Protect!=PAGE_READONLY ||
            uintptr_t(slots)+span>uintptr_t(m.BaseAddress)+m.RegionSize) return false;
        DWORD old{}, unused{};
        if (!VirtualProtect(slots,span,PAGE_READWRITE,&old)) return false;
        const auto replace=[this](bool install) {
            return exchange(slots,reinterpret_cast<void*>(original_end),reinterpret_cast<void*>(original_start),
                reinterpret_cast<void*>(&end),reinterpret_cast<void*>(&start),install);
        };
        const bool ok=old==PAGE_READONLY && replace(enable);
        if (VirtualProtect(slots,span,old,&unused)) return ok;
        if (enable && ok) replace(false);
        VirtualProtect(slots,span,old,&unused);
        return false;
    }

    bool install(uintptr_t slate,uintptr_t rhi,uintptr_t engine,uintptr_t core) noexcept {
        // NativeTracking pins this backend first. Even an already-dispatched
        // callback after retirement retains valid code and original functions.
        if (!NativeTracking::get().installed.load() || original_start ||
            !verified(slate,rhi,engine,core)) return false;
        image=slate;
        slots=reinterpret_cast<void**>(image+0x64928);
        original_end=reinterpret_cast<Marker>(engine+0x168dc70);
        original_start=reinterpret_cast<Marker>(engine+0x168dd70);
        if (!toggle(true)) return false;
        recording.store(true,std::memory_order_release);
        return true;
    }
    bool retire() noexcept {
        recording.store(false,std::memory_order_release);
        return toggle(false);
    }
};
} // namespace uevr::vkprobe
