#pragma once

#include <cstddef>
#include "QuadEngine.hpp"
#include "QuadImage.hpp"
#include "QuadPlanar.hpp"

namespace uevr::quadview::shipping542 {

// FSceneRenderer embeds the family at +0xa0. UE5.4 adds AllViews before
// ViewMode, but not the separate depth target found in newer renderers.
struct FamilyHeader {
    uintptr_t table{};
    struct Views {
        uintptr_t data{};
        int32_t count{}, capacity{};

        bool holds(int n) const {
            return data && data%alignof(uintptr_t)==0 && count==n && capacity>=n &&
                data+sizeof(uintptr_t)*capacity>data;
        }
        bool separate(const Views& other) const {
            return data+sizeof(uintptr_t)*capacity<=other.data || other.data+sizeof(uintptr_t)*other.capacity<=data;
        }
    } views, all;
    uintptr_t mode{}, viewport{}, scene{};
};
static_assert(offsetof(FamilyHeader,views)==8 && offsetof(FamilyHeader,all)==0x18 &&
    offsetof(FamilyHeader,viewport)==0x30 && offsetof(FamilyHeader,scene)==0x38);

inline constexpr uintptr_t family_offset = 0xa0;
inline constexpr uintptr_t uniform_slot = 0xcec;

// Called only on a fresh, synchronously constructed renderer. Do not
// authorize scene captures or keep a borrowed pointer to the GT family.
template<class Read>
bool identify(planar::Family& f, uintptr_t owner, uintptr_t viewport, uintptr_t scene,
              const std::array<uintptr_t,4>& sources, const std::array<uintptr_t,4>& histories, Read load) {
    const auto copy = f.renderer+family_offset;
    if (!f.renderer || copy<=f.renderer || !owner || copy==owner || !viewport || !scene) { return false; }
    const auto gt=load(owner,FamilyHeader{}), rt=load(copy,FamilyHeader{});
    const int count=f.pair ? 2 : 4;
    if (!gt.views.holds(count) || gt.all.count || !rt.views.holds(count) ||
        rt.all.count<count || rt.all.count>16 || !rt.all.holds(rt.all.count) ||
        !gt.views.separate(rt.views) || !gt.views.separate(rt.all) || !rt.views.separate(rt.all) ||
        gt.viewport!=viewport || rt.viewport!=viewport || gt.scene!=scene || rt.scene!=scene ||
        load(f.renderer+8,uintptr_t{})!=scene) { return false; }
    for (int i=0;i<count;++i) {
        const auto v=load(rt.views.data+i*8,uintptr_t{});
        if (!sources[i] || !histories[i] || !v || v%8 || v+0x1b0c<v ||
            load(gt.views.data+i*8,uintptr_t{})!=sources[i] || load(rt.all.data+i*8,uintptr_t{})!=v ||
            load(v+0x10,uintptr_t{})!=copy || load(v+0x18,uintptr_t{})!=histories[i] ||
            !load(v+0x14e0,indexed::ViewIdentity{}).matches(i) || load(v+0x1af9,uint8_t{})!=1 ||
            load(v+0x1b00,uintptr_t{}) || load(v+0x1b08,uint8_t{}) || load(v+0x1b0b,uint16_t{})) { return false; }
        for (auto original:sources) { if (original==v) { return false; } }
        for (int j=0;j<i;++j) { if (histories[j]==histories[i]) { return false; } }
        f.views[i]=v;
    }
    return f.valid();
}

// Optional group from the same unwind walk. A partial/ambiguous group
// cannot authorize planar support or veto an unrelated non-planar build.
struct PlanarProbe {
    PlanarSites sites{};
    uintptr_t capture{};
    bool ambiguous{};

    template<class Read>
    void collect(uintptr_t r, uint32_t n, Read& read) {
        const auto take = [&]<size_t N>(uintptr_t& slot, unsigned off, const uint8_t (&bytes)[N]) {
            if (off>n || N>n-off || !image_contract::witness(read,r+off,bytes)) { return; }
            if (slot) { ambiguous=true; }
            slot=r;
        };
        switch (n) {
        case 0x3b7: take(sites.construct,0x82,{0x49,0x8d,0x9e,0xa0,0,0,0,0x49,0x89,6}); break;
        case 0x247: take(sites.destroy,0x1dc,{0x48,0x8d,0x8f,0xa0,0,0,0,0x48,0x8d,5}); break;
        case 0x65:  take(sites.visible,9,{0x80,0xba,0xc,0x1b,0,0,0,0x48,0x8b,0xf1,0xf,0x85}); break;
        case 0x54d: take(sites.store,0x39a,{0x41,0x8b,0x85,0xe4,0x14,0,0,0x83,0xf8,0xff,0x41,0xf,0x44,0xc7}); break;
        case 0x212: take(sites.check,0x1ae,{0x49,0xc7,0x46,0x18,0x14,0,0,0,0xe8}); break;
        case 0x966: take(sites.second,0x250,{0x49,0xc1,0xe7,5,0x4c,3,0xf9,0x49,0x8b,0xcc,0xe8}); break;
        case 0x1b71: take(capture,0x9a1,{0x48,0x81,0xfb,0xa0,0x94,1,0,0xf,0x8d}); break;
        }
    }

    template<class Read>
    static bool matches(const PlanarSites& s, Read& read) {
        using image_contract::witness;
        if (!s.construct || !s.destroy || !s.visible || !s.uniform || s.store!=s.uniform+0x26fe ||
            s.check<8 || s.second<10 || s.check==s.second) { return false; }
        const auto calls_visibility = [&](uintptr_t r) {
            int32_t d{};
            return witness(read,r,{0xe8}) && read(r+1,d) && int64_t(r)+5+d==int64_t(s.visible);
        };
        return witness(read,s.construct,{0x48,0x89,0x5c,0x24,0x18,0x55,0x56,0x57,0x41,0x54,0x41,0x55,0x41,0x56,0x41,0x57,
                0x48,0x8d,0xac,0x24,0x90,0xd7,0xff,0xff,0xb8,0x70,0x29,0,0}) &&
            witness(read,s.construct+0x82,{0x49,0x8d,0x9e,0xa0,0,0,0,0x49,0x89,6}) &&
            witness(read,s.destroy,{0x48,0x89,0x5c,0x24,8,0x48,0x89,0x6c,0x24,0x10,0x48,0x89,0x74,0x24,0x18,
                0x48,0x89,0x7c,0x24,0x20,0x41,0x56,0x48,0x83,0xec,0x20,0x48,0x8d,5}) &&
            witness(read,s.destroy+0x1dc,{0x48,0x8d,0x8f,0xa0,0,0,0,0x48,0x8d,5}) &&
            // HasDeferredPlanarReflections excludes both capture types and family indices >= 2.
            witness(read,s.visible,{0x40,0x56,0x48,0x81,0xec,0x80,0,0,0,0x80,0xba,0xc,0x1b,0,0,0,0x48,0x8b,0xf1,0xf,0x85}) &&
            witness(read,s.visible+0x19,{0x80,0xba,0xb,0x1b,0,0,0,0xf,0x85}) &&
            witness(read,s.visible+0x26,{0x4c,0x8b,0x89,0xa8,0,0,0,0x48,0x63,0x81,0xb0,0,0,0}) &&
            witness(read,s.visible+0x50,{0x4d,0x2b,0xc1,0x49,0xc1,0xf8,3,0x41,0x83,0xf8,2,0xf,0x8d}) &&
            witness(read,s.check-8,{0x49,0xc7,0x46,0x18,0x14,0,0,0}) && calls_visibility(s.check) &&
            witness(read,s.check+5,{0x44,0x8b,0x44,0x24,0x60,0x49,0x83,0xc4,8,0x41,0xff,0xc0,0x41,0x88,0x46,0x14}) &&
            witness(read,s.second-10,{0x49,0xc1,0xe7,5,0x4c,3,0xf9,0x49,0x8b,0xcc}) && calls_visibility(s.second) &&
            witness(read,s.second+5,{0x33,0xd2,0xc7,0x45,0xd8,8,0,0,0}) &&
            // RCX -> r13 (view), sixth argument -> r14 (CPU output), then StereoPassIndex.
            witness(read,s.uniform,{0x4c,0x8b,0xdc,0x55,0x41,0x55,0x41,0x56,0x49,0x8d,0xab,0x98,0xfb,0xff,0xff,
                0x48,0x81,0xec,0x50,5,0,0}) &&
            witness(read,s.uniform+0x27,{0x48,0x8b,0x41,0x10,0x4c,0x8b,0xd2,0x4c,0x8b,0xb5,0x98,4,0,0,0x4c,0x8b,0xe9}) &&
            witness(read,s.store,{0x41,0x8b,0x85,0xe4,0x14,0,0,0x83,0xf8,0xff,0x41,0xf,0x44,0xc7,
                0x41,0x89,0x86,0xec,0xc,0,0});
    }

    template<class Review>
    PlanarSites resolve(const Review& review, uintptr_t from_view) const {
        if (ambiguous || !from_view || !capture || !sites.construct || !sites.destroy ||
            sites.store<=0x2364 || !sites.check || !sites.second) { return {}; }
        auto s=sites;
        s.uniform=s.store-0x2364;
        s.store+=0x39a;
        s.check+=0x1b6;
        s.second+=0x25a;
        const auto read=[&](uintptr_t p,auto& out){ return review.code(p,out); };
        if (!matches(s,read)) { return {}; }
        const auto c=s.construct, table=review.relative(c+0x7a), copy=review.relative(c+0xc2);
        std::array<uintptr_t,1> dtor{};
        // Same renderer vtable and deleting destructor. Follow the family
        // copy and FViewInfo constructor, not just the compiler prologues.
        if (!review.has(c+0x77,{0x48,0x8d,5}) || !table || table!=review.relative(s.destroy+0x1d) ||
            !review.methods(table,0,dtor) || !review.has(dtor[0]+0xf,{0xe8}) ||
            review.relative(dtor[0]+0x10)!=s.destroy || !review.has(c+0xc1,{0xe8}) || !copy ||
            !review.has(copy+0xad,{0x48,0x8b,0x43,0x30,0x48,0x89,0x47,0x30,0x48,0x8b,0x43,0x38,0x48,0x89,0x47,0x38}) ||
            !review.has(c+0x466,{0x48,0x69,0xfb,0x50,0xca,0,0,0x49,3,0x3c,0x24,0x48,0x8b,0xcf,0xe8}) ||
            review.relative(c+0x475)!=from_view || !review.has(c+0x479,{0x49,0x8b,0x86,0xa8,0,0,0}) ||
            !review.has(c+0x497,{0x4a,0x89,0x3c,0x28,0x49,0x8d,0x86,0xa0,0,0,0}) ||
            !review.has(c+0x4a9,{0x48,0x89,0x47,0x10}) || !review.has(c+0x1452,{0x49,0x8b,0x86,0xb8,0,0,0}) ||
            !review.has(c+0x15b4,{0x49,0x8b,0xc6}) ||
            // UpdatePlanarReflectionContents checks two FViewInfo strides
            // (2*0xca50), and copies the two original pass/eye indices.
            !review.has(capture+0x9a1,{0x48,0x81,0xfb,0xa0,0x94,1,0,0xf,0x8d}) ||
            !review.has(capture+0xe7f,{0x8b,0x84,0x3b,0xe0,0x14,0,0}) ||
            !review.has(capture+0xea4,{0x8b,0x84,0x3b,0xe4,0x14,0,0}) ||
            !review.has(capture+0xfc9,{0x48,0x81,0xc3,0x50,0xca,0,0,0x44,0x3b,0xb6,0xa0,5,0,0,0xf,0x8c})) { return {}; }
        return s;
    }
};

} // namespace uevr::quadview::shipping542
