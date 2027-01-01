#pragma once

#include "QuadEngine.hpp"
#include "QuadImage.hpp"
#include "QuadUnwind.hpp"
#include "Quad427Planar.hpp"
#include <string_view>

namespace uevr::quadview::shipping427 {

// FFakeStereoRenderingDevice overrides both mappings. IStereoRendering's
// default implementation aliases the side passes and must NOT be used.
struct Mapping {
    uintptr_t forward{}, inverse{}, eye{}, eye_view{}, primary{};
    bool operator==(const Mapping&) const = default;
};

template<class Read>
bool mapping(const Mapping& m, Read&& code) {
    using image_contract::witness;
    return m.forward && m.inverse && m.eye && m.eye_view && m.primary &&
        (witness(code,m.forward,{0x33,0xc9,0x41,0x8d,0x40,1,0x84,0xd2,0x0f,0x44,0xc1,0xc3}) ||
         witness(code,m.forward,{0x84,0xd2,0x75,3,0x33,0xc0,0xc3,0x41,0x8d,0x40,1,0xc3})) &&
        witness(code,m.inverse,{0x8b,0xca,0x85,0xd2,0x74,0x14,0x83,0xe9,1,0x74,0x0f,0x83,0xf9,1,0x74,4,
            0x8d,0x42,0xff,0xc3,0xb8,1,0,0,0,0xc3,0x33,0xc0,0xc3}) &&
        witness(code,m.eye,{0x85,0xd2,0x0f,0x95,0xc0,0xc3}) &&
        witness(code,m.eye_view,{0x83,0xba,0xf0,0xa,0,0,0,0x0f,0x95,0xc0,0xc3}) &&
        witness(code,m.primary,{0x48,0x83,0xec,0x28,0x85,0xd2,0x74,0x11,0x48,0x8b,1,0xff,0x50,0x30,0xa8,1,0x74,7});
}

// GetBranchName / GetBuildDate / GetBuildVersion are adjacent leaf
// functions between two unwind records. Require all three RIP references
// into one read-only set of strings. This proves the 4.27 branch only;
// the complete compiler-specific contract below is still mandatory.
template<class Read>
bool settings(uintptr_t base, const unwind::Layout& image, uint32_t rva, Read& read) {
    std::array<uint8_t,48> leaves{};
    if (!image.code.covers(rva,leaves.size()) || !read(base+rva,leaves.data(),leaves.size())) { return false; }
    constexpr uint32_t offsets[]{0,40,64};
    std::array<char16_t,56> strings{};
    uint32_t branch{};
    for (uint32_t i=0;i<3;++i) {
        const auto* p=leaves.data()+16*i;
        if (p[0]!=0x48 || p[1]!=0x8d || p[2]!=5 || p[7]!=0xc3) { return false; }
        for (unsigned j=8;j<16;++j) { if (p[j]!=0xcc) { return false; } }
        int32_t disp{};
        std::memcpy(&disp,p+3,sizeof(disp));
        const auto ref=int64_t(rva)+16*i+7+disp;
        if (!i) {
            if (ref < 0 || ref > UINT32_MAX || ref%2 || !image.constants.covers(ref,sizeof(strings))) { return false; }
            branch=uint32_t(ref);
        } else if (ref != branch+offsets[i]) { return false; }
    }
    if (!read(base+branch,strings.data(),sizeof(strings))) { return false; }
    const std::u16string_view text{strings.data(),strings.size()};
    return text.substr(0,18)==u"++UE4+Release-4.27" && !text[18] && !text[19] &&
        text[23]==u' ' && text[26]==u' ' && !text[31] &&
        text.substr(32,23)==u"++UE4+Release-4.27-CL-0" && !text[55];
}

// Compiler shapes of the same Win64 Shipping layout. Keep the evidence
// for a shape together: do not splice a different Draw and renderer together.
struct Sites {
    uint32_t draw{}, states{}, ctor{}, viewport{}, destroy{}, getter{}, end{}, internal{};
    bool inlined{};
    bool ambiguous{};
    uint32_t ctor_length{};

    template<class Read>
    void collect(uint32_t fn, uint32_t length, Read& code) {
        const auto expect = [&]<size_t N>(uint32_t& slot, uint32_t offset, const uint8_t (&bytes)[N]) {
            if (offset > length || N > length-offset || !image_contract::witness(code,fn+offset,bytes)) { return; }
            if (slot) { ambiguous = true; }
            slot = fn;
        };
        switch (length) {
        case 0x1b4: if (!inlined) expect(draw,0x191,{0x48,0x8b,0x46,0xd8,0x48,0x8d,0x4e,0xd8,0xff,0x90,0x60,1,0,0}); break;
        case 0x1b3:
            if (inlined) expect(draw,0x18d,{0x48,0x8b,0x47,0xd8,0x48,0x8d,0x4f,0xd8,0x48,0x89,0x4d,0x58,0xff,0x90,0x60,1,0,0});
            else expect(end,0x9c,{0x40,0x0f,0xb6,0xd5,0x48,0x8b,0xcb,0xe8});
            break;
        case 0x1b0: if (inlined) expect(end,0x9c,{0x40,0x0f,0xb6,0xd5,0x48,0x8b,0xcb,0xe8}); break;
        case 0x1ce: if (!inlined) expect(states,0xd2,{0x48,0x8b,1,0x41,0x8b,0xd7,0xff,0x50,0x30,0x8b,0xe8,0x85,0xc0}); break;
        case 0x1e5: if (inlined) expect(states,0xe9,{0x48,0x8b,1,0x41,0x8b,0xd4,0xff,0x50,0x30,0x8b,0xe8,0x85,0xc0}); break;
        case 0x1138: if (!inlined) expect(ctor,0x38,{0x48,0x8b,0x82,0xb0,0,0,0,0x33,0xff,0x48,0x89,1}); break;
        case 0x111f: case 0x112f: case 0x1143:
            if (inlined) {
                expect(ctor,0x30,{0x48,0x8b,0x82,0xb0,0,0,0,0x4c,0x8d,0xb1,0x80,2,0,0,0x48,0x89,1});
                if (ctor == fn) { ctor_length=length; }
            }
            break;
        case 0x687: if (!inlined) expect(viewport,0x4b,{0x45,0x33,0xed,0x48,0x89,7,0x48,0x8d,5}); break;
        case 0x1ff: if (inlined) expect(viewport,0x41,{0x45,0x33,0xed,0x48,0x89,7,0x48,0x8d,5}); break;
        case 0x190: expect(destroy,5,{0x48,0x89,1,0x33,0xed,0x48,0x8d,5}); break;
        case 0x28: if (!inlined) expect(getter,14,{0x84,0xc0,0x48,0x8d,0x93,0xe0,2,0,0,0x48,0x8d,0x4b,8,0x48,0x0f,0x45,0xca,0x48,0x8b,0xc1}); break;
        case 0x23: if (inlined) expect(getter,14,{0x84,0xc0,0x48,0x8d,0x83,0xe0,2,0,0,0x75,4,0x48,0x8d,0x43,8}); break;
        case 0x6d: expect(internal,0xf,{0x33,0xdb,0x8b,0xf2,0x48,0x8b,0xf9,0x85,0xd2,0x75,0x10,0x38,0x59,0x54}); break;
        }
    }

    bool complete() const {
        return !ambiguous && draw && states && ctor && viewport && destroy && getter && end && internal;
    }
};

// Optional 1:1 temporal path. Match both the driver created in Draw and
// its renderer-side Fork. Neither the AA CVar nor the output rect proves
// which fraction or per-view postprocess multiplier UE will actually use.
template<class Read, class Code, class Relative>
uint32_t temporal_driver(uintptr_t base, const unwind::Layout& image, const Sites& s,
                         Read& read, Code& code, Relative& relative) {
    using image_contract::witness;
    const bool padded = s.ctor_length == 0x112f;
    const bool folded = s.inlined;
    if (folded && !padded && s.ctor_length != 0x1143) { return 0; }
    const auto reg = uint8_t(folded ? 0x85 : 0x87);
    const auto cut = s.ctor + (padded ? 0x448 : folded ? 0x43e : 0x443);
    const auto jitter = s.ctor + (padded ? 0xd3d : folded ? 0xd3f : 0xd46);
    if (!witness(code,cut,{0x41,0xf,0xb6,reg,0xdc,1,0,0,0x88,0x83,0x90,0xd,0,0,
            0x49,0x8b,reg,0xc0,1,0,0,0x48,0x89,0x83,0x94,0xd,0,0,0x48,0x89,0xbb,0x9c,0xd,0,0}) ||
        !witness(code,jitter,{0xc6,0x83,0x18,0xc,0,0,1})) { return 0; }

    const auto site = s.draw + (padded ? 0x763 : folded ? 0x75e : 0x741);
    const auto scale = s.draw + (padded ? 0x5fd : folded ? 0x5f8 : 0x5de);
    const uint16_t family = folded ? 0x270 : 0x1c0;
    const uint16_t secondary = family + 0xa4, slot = family + 0xb0;
    if (!witness(code,scale,{0xf3,0xf,0x11,0x85,uint8_t(secondary),uint8_t(secondary>>8),0,0}) ||
        !witness(code,site-15,{0x48,0x8d,0x95,uint8_t(family),uint8_t(family>>8),0,0,0x48,0x8b,0xc8,0xe8}) ||
        !witness(code,site,{0x48,0x8d,5}) || !witness(code,site+7,{0x48,0x89,3}) ||
        !witness(code,site+(folded ? 15 : 14),{0x48,0x89,0x9d,uint8_t(slot),uint8_t(slot>>8),0,0})) { return 0; }
    const auto table = relative(site+3);
    const auto ctor = relative(site-4);
    std::array<uintptr_t,4> methods{};
    if (!table || table%8 || !image.constants.covers(table,sizeof(methods)) ||
        !read(base+table,methods.data(),sizeof(methods)) || !ctor ||
        !witness(code,ctor+19,{0xf3,0xf,0x11,0x51,0x10,0xf3,0xf,0x11,0x41,0x14,
                                0x48,0x89,0x51,8,0x44,0x88,0x49,0x18,0xc3})) { return 0; }
    for (auto& p : methods) {
        if (p <= base || !image.code.covers(p-base,1)) { return 0; }
        p -= base;
    }
    const auto fork = uint32_t(methods[2]), compute = uint32_t(methods[3]);
    if (!witness(code,fork+31,{0xf3,0xf,0x10,0x4b,0x14,0x48,0x8d,0xd}) || relative(fork+39)!=table ||
        !witness(code,fork+43,{0x44,0xf,0xb6,0x43,0x18,0xf3,0xf,0x10,0x43,0x10,0xf3,0xf,0x11,0x40,0x10,
            0xf3,0xf,0x11,0x48,0x14,0x48,0x89,8,0x44,0x88,0x40,0x18,0x48,0x89,0x78,8}) ||
        !witness(code,compute,{0x48,0x8b,0x41,8,0x4c,0x8b,0xda,0x4c,0x8b,0xc1,0xf7,0x40,0x28,0,0,8,0,0x74,0x6f}) ||
        !witness(code,compute+0x32,{0x41,0x80,0x78,0x18,0,0xf3,0x41,0xf,0x10,0x48,0x10,0x74,0x17,0x48,
            0x8b,0,0x48,0x8b,0xc,uint8_t(folded ? 0x10 : 2),0xf3,0xf,0x10,0x81,0xb8,0x13,0,0,
            0xf3,0xf,0x59,0xc2,0xf3,0xf,0x59,0xc8})) { return 0; }
    return table;
}

template<class Read>
std::optional<EngineAdapter> discover(uintptr_t base, size_t size, Read&& read,
                                      unwind::Sections sections = unwind::Sections::standard) {
    using image_contract::witness;
    const bool product = sections == unwind::Sections::primary_image;
    const auto image = unwind::layout(base,size,read,sections);
    if (!image) { return {}; }
    bool readable = true;
    const auto code = [&](uintptr_t rva, auto& value) {
        if (!image->code.covers(rva,sizeof(value)) || !read(base+rva,&value,sizeof(value))) {
            readable = false;
            return false;
        }
        return true;
    };
    Sites separate{}, folded{.inlined=true};
    PlanarProbe planar{};
    uint32_t previous_end{};
    bool found_settings{};
    if (!unwind::visit(base,*image,read,[&](uint32_t rva, uint32_t length) {
        if (product) {
            const auto start = (previous_end + 15u) & ~15u;
            if (previous_end && rva == start+48 && settings(base,*image,start,read)) {
                if (found_settings) { return false; }
                found_settings=true;
            }
            previous_end = rva+length;
        }
        separate.collect(rva,length,code);
        folded.collect(rva,length,code);
        planar.collect(rva,length,code);
        return readable;
    }) || separate.complete() == folded.complete()) { return {}; }
    const auto& s = folded.complete() ? folded : separate;
    const bool f = s.inlined;
    const bool padded = s.ctor_length == 0x112f;
    const bool compact = padded || s.ctor_length == 0x111f;
    if (product != compact || (product && !found_settings)) { return {}; }
    const auto relative = [&](uint32_t field) -> uint32_t {
        int32_t displacement{};
        if (!code(field,displacement)) { return 0; }
        const int64_t target = int64_t(field)+4+displacement;
        return target > 0 && target < int64_t(size) ? uint32_t(target) : 0;
    };
    const auto call = [&](uint32_t site) -> uint32_t {
        return witness(code,site,{0xe8}) ? relative(site+1) : 0;
    };
    // Draw calls slots 4 and 5 on the same device selected by LocalPlayer.
    // The four screen-percentage/upscaler pointers start at family + 0xb0.
    const auto count = s.draw + (compact ? 0x87e : f ? 0x874 : 0x879);
    const auto pass = count + (compact ? 0x35 : f ? 0x3c : 0x39);
    const auto inv = s.states + (f ? 0xef : 0xd8);
    const auto device = [&](uint32_t p) {
        return padded ? witness(code,p,{0x48,0x8b,0x88,0x28,0xb,0,0}) :
                        witness(code,p,{0x48,0x8b,0x88,0xf8,0xa,0,0});
    };
    if (compact) {
        const auto engine = relative(count-21);
        if (!image->data.covers(engine,8) || engine%8 ||
            !witness(code,count-24,{0x48,0x8b,5}) || !witness(code,pass-27,{0x48,0x8b,5}) ||
            !witness(code,inv-27,{0x48,0x8b,5}) || relative(pass-24)!=engine || relative(inv-24)!=engine) { return {}; }
    }
    if (!device(count-13) || !device(pass-13) || !device(inv-18) ||
        !witness(code,count-6,{0x48,0x8b,1,0xff,0x50,0x20}) ||
        !witness(code,pass-6,{0x48,0x8b,1,0xff,0x50,0x28}) ||
        !(f ? witness(code,s.draw+0x2fc,{0x48,0x8d,0x8d,0x70,2,0,0}) &&
              witness(code,s.draw+(compact ? 0x6b9 : 0x6b4),{0x48,0x89,0x85,0x20,3,0,0}) :
              witness(code,s.draw+0x30a,{0x48,0x8d,0x8d,0xc0,1,0,0}) &&
              witness(code,s.draw+0x696,{0x48,0x89,0x85,0x70,2,0,0}))) { return {}; }

    // Ordered EmplaceAt(index), never AddDefaulted across a gap. Each
    // FSceneViewStateReference is 40 bytes with the live interface at +8.
    if (!(f ? witness(code,inv+9,{0x3b,0xae,0xb0,0,0,0,0x7c,0x50,0x41,0xb8,1,0,0,0,0x48,0x8d,0x8e,0xa8,0,0,0,0x8b,0xd5,0xe8}) &&
              witness(code,inv+0x64,{0x48,0x8b,0x86,0xa8,0,0,0,0x4b,0x8d,0xc,0xbf,0x48,0x8b,0x4c,0xc8,8,0x48,0x89,0x8f,0xb8,0,0,0}) &&
              witness(code,inv+0xc0,{0x44,0x89,0xa7,8,1,0,0}) :
              witness(code,inv+9,{0x3b,0xaf,0xb0,0,0,0,0x7d,9,0x4c,0x8d,0xb7,0xa8,0,0,0}) &&
              witness(code,inv+0x1a,{0x4c,0x8d,0xb7,0xa8,0,0,0,0x41,0xb8,1,0,0,0,0x49,0x8b,0xce,0x8b,0xd5,0xe8}) &&
              witness(code,inv+0x6d,{0x48,0x63,0xc5,0x48,0x8d,0xc,0x80,0x49,0x8b,6,0x48,0x8b,0x4c,0xc8,8,0x48,0x89,0x8b,0xb8,0,0,0}) &&
              witness(code,inv+0xc8,{0x44,0x89,0xbb,8,1,0,0}))) { return {}; }

    const auto ctor = s.ctor;
    const auto vm = call(ctor+(padded ? 0x1ec : f ? 0x1e2 : 0x1e7));
    const auto init = vm ? call(vm+0xc9) : 0;
    if (!init || !witness(code,init+(f ? 0x921 : 0x8b0),{0xf2,0x0f,0x11,0x83,0x8c,3,0,0,0x89,0xb3,0x94,3,0,0}) ||
        !witness(code,ctor+(f ? 0x1b9 : 0x1ba),{0x0f,0x10,0x82,0xa0,0,0,0,0x0f,0x11,0x81,0x58,2,0,0,
            0x0f,0x10,0x82,0x90,0,0,0,0xc7,0x81,0x78,2,0,0,0xa,0,0,0}) ||
        (padded && !witness(code,ctor+0x1d8,{0xc7,0x81,0x7c,2,0,0,0xff,0xff,0xff,0xff})) ||
        !witness(code,ctor+(padded ? 0x1e2 : f ? 0x1d8 : 0x1d9),{0x0f,0x11,0x81,0x68,2,0,0}) ||
        !(f ? witness(code,ctor+0x43,{0x48,0x8b,0x82,0xb8,0,0,0,0x48,0x8b,0xd9,0x48,0x89,0x41,8}) &&
              (padded ? witness(code,ctor+0x24b,{0x41,0x0f,0x10,0x45,0x50,0x48,0x8d,0x8b,0x70,0xb,0,0,
                           0x49,0x8d,0x95,0x18,1,0,0,0x0f,0x11,0x83,0x80,0xa,0,0}) :
                        witness(code,ctor+0x241,{0x41,0x0f,0x10,0x45,0x50,0x0f,0x11,0x83,0x80,0xa,0,0})) &&
              witness(code,ctor+(padded ? 0x2b9 : 0x2af),{0x41,0x8b,0x85,8,1,0,0,0x89,0x83,0xf0,0xa,0,0}) :
              witness(code,ctor+0x47,{0x48,0x8b,0x82,0xb8,0,0,0,0x4c,0x8b,0xfa,0x48,0x89,0x41,8}) &&
              witness(code,ctor+0x246,{0x41,0x0f,0x10,0x47,0x50,0x0f,0x11,0x83,0x80,0xa,0,0}) &&
              witness(code,ctor+0x2b4,{0x41,0x8b,0x87,8,1,0,0,0x89,0x83,0xf0,0xa,0,0}))) { return {}; }

    const auto table = relative(s.viewport+(f ? 0x4a : 0x54));
    uintptr_t getter{};
    if (table % 8 || !image->constants.covers(table,16) || table != relative(s.destroy+13) ||
        !read(base+table+8,&getter,sizeof(getter)) || getter != base+s.getter) { return {}; }

    // RHIEndDrawingViewport -> Present -> [PresentChecked] -> PresentInternal
    // (tail jump to IDXGISwapChain::Present). GNumExplicitGPUsForRendering
    // and GNumAlternateFrameRenderingGroups are adjacent in these images.
    const auto present = call(s.end+0xa3);
    const auto gpu_op = present+(padded ? 0x28 : f ? 0x1e : 0x2a);
    const auto groups_op = present+(padded ? 0x20a : f ? 0x217 : 0x1f8);
    const auto gpu = relative(gpu_op+2);
    const auto dispatch = present+(padded ? 0x360 : f ? 0x370 : 0x27d);
    const auto checked = f ? 0 : call(dispatch);
    const auto dxgi = f ? dispatch : checked+0xdc;
    const auto flush = call(present+(padded ? 0x17d : f ? 0x18c : 0x173));
    if (!present || !flush || (!f && !checked) || !image->data.covers(gpu,8) || gpu%4 ||
        !witness(code,gpu_op,{0x8b,0x0d}) || !witness(code,groups_op,{0x83,0x3d}) ||
        relative(groups_op+2)+1 != gpu+4 || !witness(code,groups_op+6,{1}) ||
        !(f ? (padded ? witness(code,present+0x16f,{0x45,0x33,0xc9,0x48,0x8d,0x54,0x24,0x40,0x45,0x33,0xc0,0x49,0x8b,0xce,0xe8}) :
                       witness(code,present+0x17e,{0x45,0x33,0xc9,0x48,0x8d,0x54,0x24,0x40,0x45,0x33,0xc0,0x48,0x8b,0xcd,0xe8})) &&
              witness(code,flush,{0x40,0x56,0x41,0x55,0x48,0x83,0xec,0x38}) :
              witness(code,present+0x165,{0x45,0x33,0xc9,0x48,0x8d,0x54,0x24,0x30,0x45,0x33,0xc0,0x49,0x8b,0xce,0xe8}) &&
              witness(code,flush,{0x40,0x56,0x41,0x54,0x48,0x83,0xec,0x28})) ||
        !witness(code,dxgi-3,{0x48,0x8b,0xcf,0xe8}) || call(dxgi) != s.internal ||
        !witness(code,s.internal+0x57,{0x48,0xff,0x60,0x40}) || !readable) { return {}; }

    // Optional: Draw still asks the device for a view count for a dormant
    // local player. Prove its CalcSceneView slot, direct call and both
    // non-positive Size exits before allowing this second iteration.
    const auto calc_view = [&]() -> uint32_t {
        constexpr uint32_t slot = 0x280;
        const auto prefix = f ? 0xb6u : 0xb9u;
        const auto distance = f ? 0x690u : 0x590u;
        if (s.states < prefix+distance) { return 0; }
        const auto init = s.states-prefix;
        const auto calc = init-distance;
        const auto site = calc+(f ? 0x13d : 0x122);
        const auto check = init+(f ? 0x29 : 0x2f);
        const auto reject = init+(f ? 0x30c : 0x2eb);
        const auto invoke = count+(compact ? 0x67 : f ? 0x6e : 0x6b);
        if (!witness(code,invoke,{0xff,0x90,uint8_t(slot),uint8_t(slot>>8),0,0}) ||
            call(site)!=init || !witness(code,site+5,{0x84,0xc0,0x75,8,0x41,0x8b,0xdd,0xe9}) ||
            !witness(code,check,{0x0f,0x57,0xf6,0x0f,0x2f,0xb1,0x80,0,0,0,0x0f,0x83}) ||
            !witness(code,check+16,{0x0f,0x2f,0xb1,0x84,0,0,0,0x0f,0x83}) ||
            relative(check+12)!=reject || relative(check+25)!=reject ||
            !(f ? witness(code,reject,{0x0f,0x28,0x74,0x24,0x30,0x32,0xc0}) :
                  witness(code,reject,{0x32,0xc0,0x48,0x8b,0x5c,0x24,0x60}))) { return 0; }
        return calc;
    }();
    // Optional: prove the resolved AA, temporal upsampling and both
    // EyeAdaptationViewState assignments separately from the basic ABI.
    const auto aa = ctor + (padded ? 0xf17u : compact ? 0xf07u : f ? 0xf2bu : 0xf13u);
    const bool optics =
        witness(code,aa,{0x83,0xbb,0xf0,0x15,0,0,2}) &&
        witness(code,aa+0x41,{0xc7,0x83,0xf4,0x15,0,0,1,0,0,0}) &&
        witness(code,aa+0x5f,{0x48,0x8b,0x43,8,0x48,0x8b,0xcb,0x48,0x89,0x83,0x68,0x16,0,0}) &&
        (f ? witness(code,aa+0x8b,{0x48,0x8b,0x47,8,0x48,0x89,0x83,0x68,0x16,0,0})
           : witness(code,aa+0x8e,{0x48,0x8b,0x4f,8,0x48,0x89,0x8b,0x68,0x16,0,0}));
    const auto driver = optics ? temporal_driver(base,*image,s,read,code,relative) : 0u;
    return EngineAdapter{
        .image=Image::shipping427, .count_return_rva=count, .view_constructor_rva=ctor,
        .viewport_subobject=0x28, .screen_percentage=0xb0,
        .family_offset=0, .state_offset=8, .pass_offset=0xaf0,
        .unconstrained_offset=0x268, .constrained_offset=0x258,
        .projection_offset=0xa80, .origin_offset=0x280+0x38c,
        .primary_pass=1, .secondary_pass=2,
        .direct={dxgi+5, f ? 0u : dispatch+5, s.end+0xa8, gpu, f},
        .viewport_vtable=table, .viewport_getter=s.getter,
        .planar=planar.resolve(f,compact,padded,relative(count-(f ? 21 : 20)),*image,code,relative),
        .legacy_device_offset=padded ? 0xb28u : 0xaf8u, .legacy_calc_view_rva=calc_view,
        .legacy_optics=optics, .legacy_percentage_table=driver,
        .temporal_cut=driver ? 0xd90u : 0u, .temporal_jitter=driver ? 0xc18u : 0u
    };
}

} // namespace uevr::quadview::shipping427
