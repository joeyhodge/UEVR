#pragma once

#include <cstddef>

#include "QuadEngine.hpp"
#include "QuadImage.hpp"
#include "QuadPlanar.hpp"
#include "QuadUnwind.hpp"

namespace uevr::quadview::shipping427 {

// Read only at the constructor boundary. Neither the game-thread view
// array nor the source family's lifetime extends into the uniform hook.
struct FamilyHeader {
    uintptr_t data{};
    int32_t count{}, capacity{};
    uintptr_t mode{}, viewport{}, scene{};

    constexpr bool matches(const FamilyHeader& source, bool pair, uintptr_t target, uintptr_t world) const {
        return target && world && viewport == target && scene == world &&
            source.viewport == target && source.scene == world && data && source.data && data != source.data &&
            count == (pair ? 2 : 4) && source.count == count && capacity >= count && source.capacity >= count;
    }
};
static_assert(offsetof(FamilyHeader,viewport)==0x18 && offsetof(FamilyHeader,scene)==0x20);

template<class Load>
bool identify(planar::Family& f, uintptr_t owner, uintptr_t target, uintptr_t scene,
              const std::array<uintptr_t,4>& sources, const std::array<uintptr_t,4>& histories, Load load) {
    if (!f.renderer || !owner || f.renderer+0x10 == owner) { return false; }
    const auto copy = f.renderer+0x10;
    const auto source = load(owner,FamilyHeader{});
    const auto family = load(copy,FamilyHeader{});
    if (!family.matches(source,f.pair,target,scene) || load(f.renderer+8,uintptr_t{}) != scene) { return false; }
    for (int i=0; i<family.count; ++i) {
        const auto view = load(family.data+i*8,uintptr_t{});
        if (!sources[i] || !histories[i] || load(source.data+i*8,uintptr_t{}) != sources[i] ||
            !view || load(view,uintptr_t{}) != copy || load(view+8,uintptr_t{}) != histories[i] ||
            load(view+0xaf0,int32_t{}) != i+1 || load(view+0xda0,uint16_t{}) != 0) { return false; }
        for (auto original : sources) { if (view == original) { return false; } }
        f.views[i]=view;
    }
    return f.valid();
}

// Optional evidence gathered in the existing cold unwind walk. Missing or
// ambiguous planar sites must not disqualify projects without clip planes.
struct PlanarProbe {
    PlanarSites sites{};
    uint32_t constructor_size{}, destructor_size{}, check_size{};
    bool duplicate{};

    template<class Read>
    void collect(uint32_t fn, uint32_t length, Read& read) {
        const auto take = [&]<size_t N>(uintptr_t& slot, uint32_t offset, const uint8_t (&bytes)[N]) {
            if (offset > length || N > length-offset || !image_contract::witness(read,fn+offset,bytes)) { return false; }
            if (slot) { duplicate=true; }
            slot=fn;
            return true;
        };
        switch (length) {
        case 0x58a: case 0x5ba:
            if (take(sites.construct,0x25,{0x48,0x8b,0xf9,0x48,0x89,1,0x45,0x33,0xe4,0x48,0x8b,0x4a,0x20})) {
                constructor_size=length;
            }
            break;
        case 0x184: case 0x187:
            if (take(sites.destroy,0x1a,{0x48,0x8b,0x51,8,0x48,0x8d,5})) { destructor_size=length; }
            break;
        case 0x5c:
            take(sites.visible,0x4e,{0x41,0x83,0xf8,2,0x0f,0x8d});
            break;
        case 0x2540: case 0x255f: {
            const auto offset = length == 0x2540 ? 0x2023u : 0x205au;
            if (take(sites.uniform,offset,{0x89,0x86,0x5c,0xc,0,0,0x41,0x8b,0x86,0xf4,0xa,0,0})) {
                sites.store=fn+offset;
            }
            break;
        }
        case 0xbba: case 0xbc7: case 0xbc2: {
            const auto offset = length == 0xbba ? 0xa5u : length == 0xbc7 ? 0xd4u : 0xcdu;
            const auto reg = uint8_t(length == 0xbba ? 0xcf : 0xce);
            if (take(sites.check,offset-6,{0x48,0x8b,0xd6,0x49,0x8b,reg,0xe8})) {
                sites.check+=offset;
                check_size=length;
            }
            break;
        }
        }
    }

    template<class Read, class Relative>
    PlanarSites resolve(bool folded, bool compact, bool padded, uint32_t engine,
                        const unwind::Layout& image, Read& read, Relative relative) const {
        const auto& s=sites;
        if (duplicate || !s.construct || !s.destroy || !s.visible || !s.uniform || !s.check ||
            constructor_size != (compact && !padded ? 0x5bau : 0x58au) ||
            destructor_size != (folded ? 0x187u : 0x184u) ||
            check_size != (!folded ? 0xbbau : padded ? 0xbc2u : 0xbc7u) ||
            s.store != s.uniform+(folded ? 0x205au : 0x2023u)) { return {}; }
        const auto table = relative(uint32_t(s.construct)+0x21);
        const auto call = relative(uint32_t(s.check)+1);
        const auto slot = relative(uint32_t(s.uniform)+(folded ? 0x2039u : 0x2001u));
        if (!table || table%8 || !image.constants.covers(table,8) || table != relative(uint32_t(s.destroy)+0x21) ||
            call != s.visible || !engine || engine%8 || !image.data.covers(engine,8) || slot != engine ||
            !matches(s,folded,padded,constructor_size,destructor_size,read)) { return {}; }
        return s;
    }

    template<class Read>
    static bool matches(const PlanarSites& s, bool folded, bool padded, uint32_t ctor, uint32_t dtor, Read& read) {
        using image_contract::witness;
        // FSceneRenderer: Scene at +8, the non-polymorphic family at +0x10.
        // Verify the view-copy loop rebases each FViewInfo::Family to that copy.
        const auto copy = s.construct+ctor-0x1ff;
        const auto save = uint8_t(folded ? 0x10 : 0x20);
        if (!witness(read,s.construct,{0x48,0x89,0x5c,0x24,save,0x4c,0x89,0x44,0x24,0x18,0x48,0x89,0x4c,0x24,8,
                0x55,0x56,0x57,0x41,0x54,0x41,0x55,0x41,0x56,0x41,0x57,0x48,0x83,0xec,0x50,0x48,0x8d,5}) ||
            !witness(read,s.construct+0x25,{0x48,0x8b,0xf9,0x48,0x89,1,0x45,0x33,0xe4,0x48,0x8b,0x4a,0x20}) ||
            !witness(read,s.construct+0x48,{0x48,0x8d,0x5f,0x10,0x48,0x89,0x47,8,0x4c,0x89,0x23,0x48,0x63,0x6e,8}) ||
            !witness(read,copy,{0x48,0x69,0xcd,uint8_t(padded ? 0xa0 : 0x60),uint8_t(padded ? 0x5b : 0x5a),
                0,0,0x49,3,0xe,0x74,0x11,0x48,0x8b,0x16,0x49,0x8b,0x14,0x17,0xe8}) ||
            !witness(read,copy+0x1f,{0x48,0x8b,3,0x49,0x89,0x14,7,0x44,0xa,0xaa,0xa5,0xd,0,0,
                0x48,0x8b,0x8a,0x50,2,0,0,0x48,0x89,0x1a}) ||
            !witness(read,s.destroy,{0x48,0x89,0x5c,0x24,8,0x48,0x89,0x6c,0x24,0x10,0x48,0x89,0x74,0x24,0x18,
                0x48,0x89,0x7c,0x24,0x20,0x41,0x56,0x48,0x83,0xec,0x50,0x48,0x8b,0x51,8,0x48,0x8d,5}) ||
            !witness(read,s.destroy+dtor-35,{0x49,0x8d,0x4e,0x10,0x48,0x8b,0x5c,0x24,0x60})) { return false; }

        // HasDeferredPlanarReflections: reject captures, look up the view in
        // this renderer's family, then reject ordinals >= 2. Shipping has one caller.
        if (!witness(read,s.visible,{0x40,0x56,0x48,0x83,0xec,0x70,0x80,0xba,0xa1,0xd,0,0,0,0x48,0x8b,0xf1,0xf,0x85}) ||
            !witness(read,s.visible+0x16,{0x80,0xba,0xa0,0xd,0,0,0,0xf,0x85}) ||
            !witness(read,s.visible+0x23,{0x4c,0x8b,uint8_t(folded ? 0x51 : 0x49),0x10,0x48,0x63,0x41,0x18}) ||
            !witness(read,s.visible+0x37,{0x49,0x39,0x10,0x74,0xb,0x49,0x83,0xc0,8}) ||
            !witness(read,s.visible+0x47,{0x4d,0x2b,uint8_t(folded ? 0xc2 : 0xc1),0x49,0xc1,0xf8,3,0x41,0x83,0xf8,2,0xf,0x8d}) ||
            !witness(read,s.check-6,{0x48,0x8b,0xd6,0x49,0x8b,uint8_t(folded ? 0xce : 0xcf),0xe8}) ||
            !witness(read,s.check+5,{0xf,0xb6,0x4d,uint8_t(folded ? 0x88 : 0xb0)})) { return false; }

        // UE4 has a seventh argument (FSceneRenderTargets& comes before
        // the matrices). Follow that output and the physical-index store.
        const auto index = s.uniform+(folded ? 0x204fu : 0x2017u);
        return witness(read,s.uniform,{0x48,0x8b,0xc4,0x55,0x53,0x56,0x57,0x41,0x54,0x41,0x55,0x41,0x56,0x41,0x57,
                0x48,0x8d,0xa8,uint8_t(folded ? 0xb8 : 0xd8),uint8_t(folded ? 0xfb : 0xfc),0xff,0xff,
                0x48,0x81,0xec,uint8_t(folded ? 8 : 0xe8),uint8_t(folded ? 5 : 3),0,0}) &&
            witness(read,s.uniform+0x58,{0x48,0x8b,0xb5,uint8_t(folded ? 0x80 : 0x60),uint8_t(folded ? 4 : 3),0,0,0x4c,0x8b,0xf1}) &&
            witness(read,index-25,{0x48,0x8b,5}) &&
            witness(read,index-18,{0x48,0x8b,0x88,uint8_t(padded ? 0x28 : 0xf8),uint8_t(padded ? 0xb : 0xa),0,0,
                0x48,0x85,0xc9,0x74,0xf,0x48,0x8b,1,0x41,0x8b,0x96,0xf0,0xa,0,0,0xff,0x50,0x30,0xeb}) &&
            (folded ? witness(read,index+8,{2,0x8b,0xc7}) : witness(read,index+8,{3,0x41,0x8b,0xc5})) &&
            witness(read,s.store,{0x89,0x86,0x5c,0xc,0,0,0x41,0x8b,0x86,0xf4,0xa,0,0,0x89,0x86,0x6c,0xd,0,0});
    }
};
} // namespace uevr::quadview::shipping427
