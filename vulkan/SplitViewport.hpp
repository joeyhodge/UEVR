#pragma once
#include "LiveFrame.hpp"
#include "ViewportReceipt.hpp"

namespace uevr::vkprobe {
// Two independently rendered views in the engine's *existing* viewport.
// ScreenPass::CreateViewFamilyOutput uses ELoad for bAdditionalViewFamily.
// Leave both output rectangles in place. The Vulkan recorder must still
// prove the two scissored writes, attachment loads and final Slate copy.
struct SplitViewport {
    using R=ViewportReceipt;
    using Begin=ViewportAdapter::Begin;
    struct alignas(16) Families { void** data; int count; };
    static_assert(sizeof(Families)==16);
    using Linked=void(*)(void*,void*,const Families*);
    using Copy=void*(*)(void*,const void*);
    using Destroy=void(*)(void*);

    LONG version{};
    Linked linked{};
    Copy copy{};
    Destroy destroy{};
    uintptr_t base_table{};
    unsigned interface_offset{}, interface_count{}, first_offset{};

    // Called once, after the exact game/module identities and the only
    // permitted viewport caller have been authenticated by ViewportAdapter.
    bool identify(LONG v,uintptr_t engine,const ViewportAdapter& viewport) noexcept {
        const auto renderer=viewport.module;
        if (!LiveFrame::split(v) || !engine || !renderer || !viewport.original) return false;
        const bool dev=engine==renderer;
        const auto one=uintptr_t(viewport.original);
        const auto many=renderer+(dev ? 0x7973b60 : 0x99f0a0);
        const auto ctor=engine+(dev ? 0x5e38330 : 0x1214060);
        const auto dtor=engine+(dev ? 0x5e3c9e0 : 0x1217e50);
        const auto table=engine+(dev ? 0xfdc9398 : 0x1b95008);
        const auto load=renderer+(dev ? 0x79c67ac : 0x9db634);
        const auto is=[](uintptr_t p,const char* bytes,size_t n) {
            return !std::memcmp(reinterpret_cast<const void*>(p),bytes,n);
        };
        // WITH_MGPU changes the flag after bMultiGPUForkAndJoin. Check
        // the initial "first family" byte and the renderer's independent
        // write to bIsViewFamilyInfo before picking either layout.
        if (dev) {
            if (!is(engine+0x5e38034,"\xc7\x83\xb4\0\0\0\0\0\0\x01",10) ||
                !is(renderer+0x7973f72,"\x44\x38\xa0\xb7\0\0\0",7) ||
                !is(renderer+0x79660e9,"\xc6\x86\xb8\0\0\0\x01",7)) return false;
        } else {
            if (!is(engine+0x1213f06,"\xc7\x87\xb4\0\0\0\0\0\x01\0",10) ||
                !is(renderer+0x99f94a,"\x80\xb8\xb6\0\0\0\0",7) ||
                !is(renderer+0x992e4a,"\xc6\x86\xb7\0\0\0\x01",7)) return false;
        }
        // Win64 passes the 16-byte array view indirectly. Follow the
        // wrapper's direct call, never an assumed adjacent virtual slot.
        if (!is(one+0x20,"\x4c\x8d\x44\x24\x20\x66\x0f\x7f\x44\x24\x20\xe8",12) ||
            one+0x30+R::field<int32_t>(one+0x2c)!=many ||
            !is(many,"\x48\x89\x5c\x24\x08\x55\x56\x57\x41\x54\x41\x55\x41\x56\x41\x57",16) ||
            !is(load,"\x44\x38\xb8\xb0\0\0\0\x75",8) ||
            !is(ctor,"\x48\x89\x5c\x24\x08\x48\x89\x6c\x24\x10\x48\x89\x74\x24\x18\x57",16) ||
            !is(ctor+0x22,"\x48\x8d\x05",3) || ctor+0x29+R::field<int32_t>(ctor+0x25)!=table ||
            !is(dtor,"\x40\x53\x48\x83\xec\x20\x48\x8d\x05",9) ||
            dtor+0xd+R::field<int32_t>(dtor+9)!=table ||
            !is(dtor+0x13,"\x48\x8b\x89",3) ||
            R::field<unsigned>(dtor+0x16)!=(dev ? 0x178u : 0x160u)) return false;
        version=v;
        linked=reinterpret_cast<Linked>(many);
        copy=reinterpret_cast<Copy>(ctor);
        destroy=reinterpret_cast<Destroy>(dtor);
        base_table=table;
        interface_offset=dev ? 0x178 : 0x160;
        interface_count=dev ? 5 : 4;
        first_offset=dev ? 0xb7 : 0xb6;
        return true;
    }

    struct Array { uintptr_t data; int count,capacity; };
    static_assert(sizeof(Array)==16);
    template<class T> static void put(uintptr_t address,T value) noexcept {
        std::memcpy(reinterpret_cast<void*>(address),&value,sizeof(value));
    }
    bool fresh(uintptr_t source) const noexcept {
        if (R::field<unsigned>(source+0xa0)!=UINT32_MAX || R::field<uint64_t>(source+0xa8)) return false;
        if (R::field<unsigned char>(source+0xb0) || R::field<unsigned char>(source+first_offset)!=1 ||
            R::field<unsigned char>(source+first_offset+1) ||
            R::field<uintptr_t>(source+interface_offset-8)) return false;
        // Only the screen-percentage interface may exist before the renderer.
        for (unsigned i=1;i<interface_count;++i)
            if (R::field<uintptr_t>(source+interface_offset+i*8)) return false;
        const auto all=R::field<Array>(source+0x18);
        return !all.count && all.capacity>=0 && all.capacity<=32;
    }

    struct Family {
        const SplitViewport& api;
        uintptr_t source;
        // FSceneViewFamily, NOT FSceneViewFamilyContext (which owns the views).
        alignas(16) unsigned char bytes[0x1b8]{};
        bool constructed{};
        Family(const SplitViewport& a,uintptr_t s):api(a),source(s){}
        Family(const Family&)=delete;
        uintptr_t address() const noexcept { return uintptr_t(bytes); }
        bool init(const R& proof) {
            const auto p=address();
            const auto result=api.copy(bytes,reinterpret_cast<const void*>(source));
            constructed=true;
            const auto views=R::field<Array>(p+8), all=R::field<Array>(p+0x18);
            if (result!=bytes || R::field<uintptr_t>(p)!=api.base_table || !api.fresh(p) ||
                !views.data || views.data==proof.entries || views.data==R::field<uintptr_t>(source+0x18) ||
                views.count!=2 || views.capacity<2 || views.capacity>16 || all.data || all.capacity ||
                R::field<uintptr_t>(views.data)!=proof.eyes[0].view ||
                R::field<uintptr_t>(views.data+8)!=proof.eyes[1].view ||
                R::field<uintptr_t>(p+0x30)!=proof.target || R::field<uintptr_t>(p+0x38)!=proof.depth ||
                R::field<uintptr_t>(p+0x40)!=proof.scene ||
                R::field<uintptr_t>(p+api.interface_offset)!=R::field<uintptr_t>(source+api.interface_offset))
                return false;
            bytes[0xb0]=1;
            bytes[api.first_offset]=0;
            put(views.data,proof.eyes[1].view);
            put(p+0x10,1);
            return true;
        }
        // The native copy constructor borrows screen percentage. Prevent
        // the base destructor from deleting any original/duplicate owner,
        // including on an early return from validation.
        bool disown() noexcept {
            bool ok=true;
            const auto base=address()+api.interface_offset;
            for (unsigned i=0;i<api.interface_count;++i) {
                const auto ptr=R::field<uintptr_t>(base+i*8);
                if (!ptr) continue;
                for (unsigned j=0;j<api.interface_count;++j) {
                    if (ptr==R::field<uintptr_t>(source+api.interface_offset+j*8)) {
                        put(base+i*8,uintptr_t{});
                        if (i || j) ok=false;
                    }
                    if (i<j && ptr==R::field<uintptr_t>(base+j*8)) {
                        put(base+j*8,uintptr_t{});
                        ok=false;
                    }
                }
            }
            return ok;
        }
        ~Family() {
            if (!constructed) return;
            disown();
            for (auto off:{8,0x18}) {
                const auto data=R::field<uintptr_t>(address()+off);
                if (data && (data==R::field<uintptr_t>(source+8) || data==R::field<uintptr_t>(source+0x18)))
                    put(address()+off,Array{});
            }
            api.destroy(bytes);
        }
    };

    struct Redirect {
        uintptr_t source,right,pass;
        bool active{true};
        Redirect(uintptr_t s,uintptr_t clone,uintptr_t r,unsigned offset):source(s),right(r),pass(r+offset) {
            // Constructor identity was verified before entry. Only the
            // renderer sees a second primary. Keep logical eye 1 and State.
            put(source+0x10,1);
            put(right+8,clone);
            put(pass,1u);
        }
        Redirect(const Redirect&)=delete;
        void restore() noexcept {
            put(pass,2u);
            put(right+8,source);
            put(source+0x10,2);
            active=false;
        }
        ~Redirect() { if (active) restore(); }
    };

    // Return the number of calls made, even on rejection. Never replay
    // a consumed family or submit an unverified fallback to OpenXR.
    R::Result draw(const ViewportAdapter& viewport,void* self,void* canvas,void* family,
                   const R& proof,const uint64_t* clock,uint64_t frame,unsigned& calls) const {
        calls=0;
        const auto src=uintptr_t(family);
        if (!LiveFrame::split(version) || !clock || !frame || *clock!=frame || !fresh(src))
            return R::consumed_family;
        Family other(*this,src);
        if (!other.init(proof)) return R::clone;
        const auto dst=other.address(), right=proof.eyes[1].view;
        const auto slot=R::field<uintptr_t>(dst+8);
        Redirect redirect(src,dst,right,viewport.layout.pass);
        const auto intact=[&]() {
            if (*clock!=frame || R::field<uintptr_t>(src+8)!=proof.entries ||
                R::field<uintptr_t>(dst+8)!=slot || R::field<uintptr_t>(slot)!=right ||
                R::field<uintptr_t>(proof.entries)!=proof.eyes[0].view ||
                R::field<uintptr_t>(proof.entries+8)!=right ||
                R::field<unsigned char>(dst+0xb0)!=1 || R::field<unsigned char>(dst+first_offset)!=0 ||
                R::field<unsigned char>(dst+first_offset+1)!=0) return false;
            for (unsigned eye=0;eye<2;++eye) {
                const auto owner=eye ? dst : src;
                const auto& e=proof.eyes[eye];
                if (R::field<int>(owner+0x10)!=1 || R::field<uintptr_t>(owner+0x30)!=proof.target ||
                    R::field<uintptr_t>(owner+0x38)!=proof.depth || R::field<uintptr_t>(owner+0x40)!=proof.scene ||
                    R::field<uintptr_t>(e.view+8)!=owner || R::field<uintptr_t>(e.view+16)!=e.state ||
                    R::field<unsigned>(e.view+viewport.layout.pass)!=1 ||
                    R::field<unsigned>(e.view+viewport.layout.pass+4)!=eye ||
                    R::field<unsigned>(e.view+viewport.layout.pass+8)!=0 ||
                    R::field<R::Rect>(e.view+viewport.layout.rect)!=e.rect ||
                    R::field<R::Rect>(e.view+viewport.layout.rect+16)!=e.rect) return false;
            }
            return true;
        };
        if (!intact()) return R::redirect;
        if (version==LiveFrame::linked_version) {
            void* list[]{family,other.bytes};
            const Families families{list,2};
            linked(self,canvas,&families);
            calls=1;
        } else {
            // Two actual renderer calls inside one game-thread viewport
            // draw. No extra world tick, duplicate HUD, or second Present.
            viewport.original(self,canvas,family);
            calls=1;
            if (!intact()) return R::rendered;
            viewport.original(self,canvas,other.bytes);
            calls=2;
        }
        // The renderer must have stamped both families for the same
        // game tick and scene frame. Do not confuse the two counters.
        if (!intact() || R::field<uint64_t>(src+0xa8)!=frame || R::field<uint64_t>(dst+0xa8)!=frame ||
            R::field<unsigned>(src+0xa0)==UINT32_MAX ||
            R::field<unsigned>(src+0xa0)!=R::field<unsigned>(dst+0xa0)) return R::rendered;
        redirect.restore();
        if (!other.disown()) return R::interfaces;
        return R::ok;
    }
};
} // namespace uevr::vkprobe
