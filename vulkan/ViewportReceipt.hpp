#pragma once
#include "StereoLayout.hpp"
#include "Tracking.hpp"

namespace uevr::vkprobe {
// Game-thread evidence only. Never retain a family, target, view or state
// beyond the enclosing BeginRenderingViewFamily call.
struct ViewportReceipt {
    struct Rect {
        int left,top,right,bottom;
        bool operator==(const Rect&) const noexcept = default;
    };
    struct Eye {
        uintptr_t view{}, state{};
        Rect rect{};
        bool operator==(const Eye&) const noexcept = default;
    };
    uintptr_t target{}, depth{}, scene{}, entries{};
    Eye eyes[2]{};
    bool operator==(const ViewportReceipt&) const noexcept = default;

    struct Layout {
        uintptr_t family_table{};
        unsigned rect{},pass{};
    };
    template<typename T> static T field(uintptr_t address) noexcept {
        T value{};
        std::memcpy(&value,reinterpret_cast<const void*>(address),sizeof(value));
        return value;
    }
    enum Result : unsigned { ok, family, owner, identity, bounds, origin, changed, fault,
                            consumed_family, clone, redirect, rendered, interfaces, restoration };

    // The low bits record left offset/projection then right offset/projection.
    // A nested main draw must veto the outer receipt, never publish twice.
    static constexpr unsigned pair_ready=15, in_renderer=31, consumed=63;
    static bool enter(unsigned& mask) noexcept {
        if (mask==in_renderer) mask=consumed;
        if (mask!=pair_ready) return false;
        mask=in_renderer;
        return true;
    }
    static bool leave(unsigned& mask,uint64_t entered,uint64_t current,uint64_t counter) noexcept {
        if (mask!=in_renderer || entered!=current) return false;
        mask=consumed;
        return entered==counter;
    }

    // The frame, main viewport caller, thread and exact image identities are
    // checked by the caller. Check the view origins too: another camera can
    // use the same viewport and frame counter as the tracked local player.
    Result read(Layout layout,uintptr_t context,const TrackedPair& pair) noexcept {
        __try {
            if (!context || !layout.family_table || field<uintptr_t>(context)!=layout.family_table ||
                field<int>(context+0x10)!=2 || field<int>(context+0x14)<2 ||
                field<int>(context+0x14)>16) return family;
            entries=field<uintptr_t>(context+8);
            target=field<uintptr_t>(context+0x30);
            // Both verified families have an optional depth target before Scene.
            depth=field<uintptr_t>(context+0x38);
            scene=field<uintptr_t>(context+0x40);
            if (!target || !scene || !entries) return owner;
            for (unsigned i=0;i<2;++i) {
                auto& eye=eyes[i];
                const auto v=eye.view=field<uintptr_t>(entries+i*sizeof(uintptr_t));
                if (!v || field<uintptr_t>(v+8)!=context ||
                    !(eye.state=field<uintptr_t>(v+0x10))) return owner;
                // Constructor pair: primary/secondary, both owned by view 0.
                if (field<unsigned>(v+layout.pass)!=i+1 || field<unsigned>(v+layout.pass+4)!=i ||
                    field<int>(v+layout.pass+8)!=0) return identity;
                eye.rect=field<Rect>(v+layout.rect);
                const auto full=field<Rect>(v+layout.rect+sizeof(Rect));
                if (eye.rect!=full) return bounds;
                const auto p=field<Location>(v+0x50);
                const auto* expected=pair.game_origin[i];
                if (p.x!=expected[0] || p.y!=expected[1] || p.z!=expected[2]) return origin;
            }
            if (eyes[0].view==eyes[1].view || eyes[0].state==eyes[1].state) return identity;
            const auto& l=eyes[0].rect;
            const auto& r=eyes[1].rect;
            if (l.left || l.top || l.right<=0 || l.right>1024 || l.bottom<=0 || l.bottom>1152 ||
                r.left!=l.right || r.top || r.right!=2*l.right || r.bottom!=l.bottom) return bounds;
            return ok;
        } __except (GetExceptionCode()==EXCEPTION_ACCESS_VIOLATION ? EXCEPTION_EXECUTE_HANDLER : EXCEPTION_CONTINUE_SEARCH) {
            return fault;
        }
    }
};

// Simulator-only. Only the viewport virtual call, never renderer internals,
// captures or an independently discovered game with the same UE version.
struct ViewportAdapter {
    using Begin=void(*)(void*,void*,void*);
    Begin original{};
    uintptr_t module{},table{},caller{};
    ViewportReceipt::Layout layout{};
    bool identify(uintptr_t engine,uintptr_t renderer,const StereoLayout& camera) noexcept {
        if (!engine || !renderer || !camera.ready()) return false;
        if (engine==renderer) {
            if (StereoLayout::development(engine).vtable!=camera.vtable ||
                std::memcmp(reinterpret_cast<const void*>(engine+0x54d2bcf),"\x4c\x8b\x49\x40",4) ||
                std::memcmp(reinterpret_cast<const void*>(engine+0x54d2be4),"\x41\xff\xd1",3)) return false;
            table=renderer+0x1020ced8;
            caller=engine+0x54d2be7;
            original=reinterpret_cast<Begin>(renderer+0x7974ca0);
            layout={engine+0xfdc9448,0x390,0xe70};
        } else {
            constexpr ImageIdentity epic{0x1101000,{0x67202637,0xfb28,0xe9c3,{0xd3,0x3c,0xac,0xd9,0x69,0x6b,0x78,0x39}}};
            if (!epic.matches(renderer) || camera.vtable!=engine+0x1c70388 ||
                std::memcmp(reinterpret_cast<const void*>(engine+0xb1bb8d),"\x41\xff\x51\x40",4)) return false;
            table=renderer+0xe58a48;
            caller=engine+0xb1bb91;
            original=reinterpret_cast<Begin>(renderer+0x9a0310);
            layout={engine+0x1b95098,0x380,0xdd0};
        }
        module=renderer;
        return ViewportReceipt::field<uintptr_t>(table+0x40)==uintptr_t(original) &&
            !std::memcmp(reinterpret_cast<const void*>(original),"\x48\x83\xec\x38\xc7\x44\x24\x28\x01\x00\x00\x00",12);
    }

    bool toggle(Begin hook,bool install) const noexcept {
        if (!hook || !original || !table || !module) return false;
        auto** slot=reinterpret_cast<void**>(table+0x40);
        MEMORY_BASIC_INFORMATION page{};
        if (VirtualQuery(slot,&page,sizeof(page))!=sizeof(page) || page.State!=MEM_COMMIT ||
            page.Type!=MEM_IMAGE || page.Protect!=PAGE_READONLY || uintptr_t(page.AllocationBase)!=module ||
            uintptr_t(slot+1)>uintptr_t(page.BaseAddress)+page.RegionSize) return false;
        auto* from=reinterpret_cast<void*>(install ? original : hook);
        auto* to=reinterpret_cast<void*>(install ? hook : original);
        DWORD old{},ignored{};
        if (!VirtualProtect(slot,sizeof(*slot),PAGE_READWRITE,&old)) return false;
        const bool swapped=old==PAGE_READONLY && InterlockedCompareExchangePointer(slot,to,from)==from;
        if (VirtualProtect(slot,sizeof(*slot),old,&ignored)) return swapped;
        if (install && swapped) InterlockedCompareExchangePointer(slot,from,to);
        VirtualProtect(slot,sizeof(*slot),old,&ignored);
        return false;
    }
};
} // namespace uevr::vkprobe
