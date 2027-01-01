#pragma once

#include "QuadEngine.hpp"
#include "QuadImage.hpp"
#include "QuadUnwind.hpp"

namespace uevr::quadview::shipping57 {

// One Shipping ABI, three MSVC code shapes. No module-relative addresses, game
// names or PDB identities from the reference binaries are used for routing.
struct Review {
    uint32_t draw{}, allocate{}, ctor{}, origin{}, uniform{}, present{}, gpu_count{}, local_view_return{};
    uint32_t flush{}, viewport_vtable{}, viewport_getter{};
    PlanarSites planar{};
    Shape57 shape{};

    constexpr bool extended() const { return shape == Shape57::chained_extended_draw; }
    constexpr uint32_t end_viewport() const { return present + (extended() ? 0x1060 : 0xff0); }

    constexpr EngineAdapter adapter() const {
        return {
            .image = Image::shipping57,
            .count_return_rva = draw + 0x8b0,
            .view_constructor_rva = ctor,
            .viewport_subobject = 0x28,
            .screen_percentage = 0x160,
            .family_offset = 8, .state_offset = 0x10,
            .eye_offset = 0xdd4, .pass_offset = 0xdd0,
            .unconstrained_offset = 0x390, .constrained_offset = 0x380,
            .projection_offset = 0xd20, .origin_offset = 0x3b0 + 0x818,
            .primary_pass = 1, .secondary_pass = 2,
            .exposure_offset = 0x1be8,
            .local_view_return_rva = local_view_return,
            .direct = {present + 0x2e6, present + 0xd7, end_viewport() + 0x1d, gpu_count},
            .viewport_vtable = viewport_vtable, .viewport_getter = viewport_getter,
            .planar = planar, .shape57 = shape
        };
    }
};

template<class Read>
bool constructor(uintptr_t ctor, Read&& read, Shape57 shape = Shape57::contiguous) {
    using image_contract::witness;
    const bool chained = shape != Shape57::contiguous;
    const auto family = ctor + (chained ? 0x2d : 0x40);
    const auto rect = ctor + (chained ? 0x3b5 : 0x3ab);
    const auto exposure = ctor + (chained ? 0x1589 : 0x1369);
    return witness(read,family,{0x48,0x8b,0xea}) && witness(read,family+3,{
        0x48,0x8b,0x82,0x58,1,0,0,0x48,0x8b,0xd9,0x48,0x89,0x41,8,
        0x48,0x8b,0x82,0x60,1,0,0,0x48,0x89,0x41,0x10}) &&
        witness(read,rect,{
        0x48,0x8b,0x82,0x48,1,0,0,0x48,0x89,0x81,0x80,3,0,0,
        0x48,0x8b,0x82,0x50,1,0,0,0x48,0x89,0x81,0x88,3,0,0,
        0x48,0x8b,0x82,0x20,1,0,0,0x48,0x89,0x81,0x90,3,0,0,
        0x48,0x8b,0x82,0x28,1,0,0,0x48,0x89,0x81,0x98,3,0,0}) &&
        witness(read,rect+0x42,{0x48,0x81,0xc1,0xb0,3,0,0}) &&
        (chained ? witness(read,ctor+0x49b,{
            0x0f,0x10,0x85,0xa0,0,0,0,0x0f,0x11,0x83,0x20,0xd,0,0,
            0x0f,0x10,0x8d,0xb0,0,0,0,0x0f,0x11,0x8b,0x30,0xd,0,0}) :
            witness(read,ctor+0x48a,{0x0f,0x10,0x85,0xa0,0,0,0,0x48,0x8d,0x95,0,2,0,0,0x0f,0x11,0x83,0x20,0xd,0,0})) &&
        witness(read,rect+0x180,{0x8b,0x85,0xc0,1,0,0,0x89,0x83,0xd0,0xd,0,0,0x8b,0x85,0xc4,1,0,0}) &&
        witness(read,rect+0x1fe,{0x89,0x83,0xd4,0xd,0,0}) &&
        // Default exposure and the explicit InitOptions override.
        witness(read,exposure,{0x48,0x8b,0x43,0x10,0x48,0x8b,0xcb,0x48,0x89,0x83,0xe8,0x1b,0,0}) &&
        witness(read,exposure+0x6c,{0x48,0x8b,0x85,0x68,1,0,0,0x48,0x85,0xc0,0x74,7,0x48,0x89,0x83,0xe8,0x1b,0,0});
}

template<class Read>
bool matches(uintptr_t base, const Review& build, Read&& read) {
    using image_contract::witness;
    if (!build.draw || !build.allocate || !build.ctor || !build.origin || !build.uniform ||
        !build.present || !build.gpu_count || !build.local_view_return || !build.flush ||
        !build.viewport_vtable || !build.viewport_getter) { return false; }
    const auto draw = base + build.draw;
    const auto early_draw = draw + (build.extended() ? 2 : 0);
    const auto origin_source = uint8_t(build.shape == Shape57::contiguous ? 0x8b : 0x9b);
    const auto present = base + build.present;
    // ULocalPlayer::CalcSceneView directly constructs a view from its local
    // (non-const) stack InitOptions. No renderer clones or capture callers.
    const auto after = base + build.local_view_return;
    int32_t displacement{};
    if (!witness(read,after-12,{0x48,0x8d,0x55,0x80,0x48,0x8b,0xc8,0xe8}) ||
        !read(after-4,displacement) || int64_t(build.local_view_return)+displacement != build.ctor ||
        !witness(read,after,{0x48,0x8b,0xd8,0xeb,3,0x49,0x8b,0xdd})) { return false; }
    int32_t flush{};
    int32_t gpu_disp{};
    // Verify viewport ownership, screen-percentage driver, count and pass calls,
    // index+1-Num growth, ViewOrigin and the shader's actual stereo index load.
    return witness(read,base+build.viewport_getter+0xe,{
            0x84,0xc0,0x48,0x8d,0x93,0xd8,2,0,0,0x48,0x8d,0x4b,8,0x48,0x0f,0x45,0xca,0x48,0x8b,0xc1}) &&
        witness(read,early_draw+0x1e8,{0x48,0x8b,0x47,0xd8,0x48,0x8d,0x4f,0xd8,0xff,0x90,0x80,1,0,0}) &&
        witness(read,early_draw+0x2c8,{0x48,0x8d,0x8d,0x30,2,0,0}) &&
        witness(read,draw+0x776,{0x48,0x89,0x85,0x90,3,0,0}) &&
        witness(read,draw+0x89f,{0x41,0x0f,0xb6,0xd7,0x48,0x8b,0x88,0x30,0x10,0,0,0x48,0x8b,1,0xff,0x50,0x20}) &&
        witness(read,base+build.allocate+0x31a,{
            0x48,0x8b,0x88,0x30,0x10,0,0,0x48,0x8b,1,0xff,0x50,0x28,0x89,0x86,0xc0,1,0,0,
            0x83,0xfb,0xff,0x48,0x8d,0x8f,0xd8,0,0,0,0x4c,0x8d,0xb7,0xd0,0,0,0,
            0x0f,0x45,0xeb,0x44,0x8b,0xe5,0x44,0x2b,0x21,0x41,0xff,0xc4,0x45,0x85,0xe4}) &&
        witness(read,base+build.allocate+0x363,{0xba,8,0,0,0,0xb9,0x38,0,0,0,0xe8}) &&
        witness(read,base+build.allocate+0x372,{0x48,0x63,0xc8,0x41,0x8b,0xd4,0x48,0x6b,0xc9,0x38,0x49,3,0x0e,0xe8}) &&
        witness(read,base+build.allocate+0x384,{0x48,0x63,0xc5,0x4c,0x6b,0xe0,0x38,0x49,0x8b,6,0x49,0x83,0x7c,4,8,0}) &&
        witness(read,base+build.origin,{0x44,0x0f,0x11,origin_source,0x18,8,0,0,0xf2,0x0f,0x11,0x83,0x28,8,0,0}) &&
        witness(read,base+build.uniform,{0x41,0x8b,0x85,0xd4,0xd,0,0,0x83,0xf8,0xff,0x4c,0x8b,0xa4,
            0x24,0x80,3,0,0,0x41,0x0f,0x44,0xc7,0x41,0x89,0x86,0xdc,0xd,0,0}) &&
        // RHIEndDrawingViewport -> Present -> WaitForSubmission -> PresentChecked -> DXGI.
        witness(read,base+build.end_viewport()+0xe,{0x48,0x8b,0xd1,0x45,0x0f,0xb6,0xc1,0x48,0x8b,0xcb,0xe8}) &&
        read(base+build.end_viewport()+0x19,displacement) &&
        int64_t(build.end_viewport())+0x1d+displacement == build.present &&
        witness(read,present+0x34,{0x8b,0x0d}) && read(present+0x36,gpu_disp) &&
        int64_t(build.present)+0x3a+gpu_disp == build.gpu_count &&
        witness(read,present+0x89,{0xba,1,0,0,0,0x48,0x8b,0xcb,0xe8}) &&
        read(present+0x92,flush) && int64_t(build.present)+0x96+flush == build.flush &&
        witness(read,present+0xc9,{0x45,0x8b,0xc7,0x49,0x8b,0xd6,0x48,0x8b,0xcf,0xe8,0x89,0,0,0}) &&
        witness(read,present+0x2d6,{0x48,0x8b,0x4f,0x38,0x44,0x8b,0xc3,0x41,0x8b,0xd6,0x48,0x8b,1,0xff,0x50,0x40});
}

struct Candidates {
    Review build{};
    uint32_t viewport_create{}, viewport_destroy{};
    uint32_t checked{}, end{}, store{};
    uint32_t extended_draw{}, ctor_body{}, chained_origin{};

    bool select_shape() {
        if (!extended_draw && !ctor_body && !chained_origin) { return true; }
        if (build.ctor || build.origin || bool(build.draw) == bool(extended_draw) ||
            ctor_body <= 0x1f || !chained_origin) { return false; }
        build.shape = extended_draw ? Shape57::chained_extended_draw : Shape57::chained_classic_draw;
        if (extended_draw) { build.draw = extended_draw; }
        build.ctor = ctor_body - 0x1f;
        build.origin = chained_origin;
        return true;
    }

    // The length selects a candidate unwind fragment, never a callable
    // address. A second match is ambiguous even if one happens to run first.
    template<class Read>
    bool collect(uint32_t fn, uint32_t length, Read& code) {
        auto& b = build;
        auto& p = b.planar;
        const auto expect = [&]<size_t N>(auto& slot, uint32_t offset, const uint8_t (&bytes)[N], uint32_t add = 0) {
            if (offset > length || N > length-offset || add >= length) { return false; }
            if (!image_contract::witness(code,fn+offset,bytes)) { return true; }
            if (slot) { return false; }
            slot = fn+add;
            return true;
        };
        switch (length) {
        case 0x20f: return expect(b.draw,0x1e8,{0x48,0x8b,0x47,0xd8,0x48,0x8d,0x4f,0xd8,0xff,0x90,0x80,1,0,0});
        case 0x228: return expect(b.allocate,0,{0x48,0x89,0x5c,0x24,0x10,0x48,0x89,0x6c,0x24,0x18,0x56,0x57,0x41,0x55,0x41,0x56,0x41,0x57});
        case 0x1491: return expect(b.ctor,0x43,{0x48,0x8b,0x82,0x58,1,0,0,0x48,0x8b,0xd9,0x48,0x89,0x41,8});
        case 0x174: return expect(ctor_body,0x11,{0x48,0x8b,0x82,0x58,1,0,0,0x48,0x8b,0xd9,0x48,0x89,0x41,8});
        case 0x48d: return expect(b.local_view_return,0x15b,{0x48,0x8d,0x55,0x80,0x48,0x8b,0xc8,0xe8},0x167);
        case 0xdad: return expect(b.origin,0x7a4,{0x44,0x0f,0x11,0x8b,0x18,8,0,0},0x7a4);
        case 0xeba: return expect(chained_origin,0x8b1,{0x44,0x0f,0x11,0x9b,0x18,8,0,0},0x8b1);
        case 0x31f: return expect(store,0x2eb,{0x41,0x8b,0x85,0xd4,0xd,0,0,0x83,0xf8,0xff},0x2eb);
        case 0x38: return expect(p.uniform,0,{0x4c,0x8b,0xdc,0x55,0x41,0x55,0x41,0x56,0x49,0x8d,0xab,0x48,0xfd,0xff,0xff,0x48,0x81,0xec,0xa0,3,0,0});
        case 0x36a: return expect(viewport_create,0x3b,{0x8d,0x8f,0xd0,0,0,0,0x48,0x8d,5},0x41);
        case 0x233: return expect(viewport_destroy,0x21,{0x48,0x89,1,0x48,0x8b,0xd9,0x48,0x8d,5},0x27);
        case 0x28: return expect(b.viewport_getter,0xe,{0x84,0xc0,0x48,0x8d,0x93,0xd8,2,0,0,0x48,0x8d,0x4b,8});
        case 0x3a: return expect(b.present,0,{0x40,0x57,0x41,0x54,0x41,0x56,0x48,0x83,0xec,0x30,0x48,0x8b,0xf9,0x45,0x0f,0xb6,0xe0});
        case 0xfa: return expect(checked,0,{0x44,0x89,0x44,0x24,0x18,0x55,0x53,0x57,0x48,0x8b,0xec,0x48,0x83,0xec,0x60,0x80,0x79,0x2b});
        case 0x116: return expect(end,0,{0x40,0x53,0x48,0x83,0xec,0x20,0x48,0x8b,0xda,0x45,0x84,0xc0,0x74,0x13,0x48,0x8b,0xd1});
        case 0x1f3: return expect(b.flush,0x18,{0x48,0x83,0xb9,0x88,1,0,0,0,0x44,0x8b,0xf2,0x48,0x8b,0xf1,0x75,0x11});
        case 0x2a0: return expect(p.construct,0x10,{0x48,0x8d,0xac,0x24,0x20,0xe0,0xff,0xff,0xb8,0xe0,0x20,0,0});
        case 0x217: return expect(p.destroy,0x1b,{0x48,0x8b,0xf9,0x48,0x89,1,0x48,0x81,0xc1,0xb8,4,0,0});
        case 0x6c: return expect(p.visible,0xd,{0x80,0xba,0xed,0x11,0,0,0,0x48,0x8b});
        case 0x211:
            return expect(extended_draw,0x1ea,{0x48,0x8b,0x47,0xd8,0x48,0x8d,0x4f,0xd8,0xff,0x90,0x80,1,0,0}) &&
                expect(p.check,0x18d,{0xb8,1,0,0,0,0x0f,0x45,0xf0,0x48,0x8b,0xd3,0x49,0x8b,0xce,0xe8},0x19b);
        case 0x839: return expect(p.second,0x18e,{0x89,0x55,0xac,0x48,0x8b,0xd3,0x48,0x0f,0x45,0xf0,0x49,0xc1,0xe6,5,0xe8},0x19c);
        default: return true;
        }
    }
};

// The family store starts in the second unwind fragment. Prove that it,
// the matrix writes and the later exposure override all belong to the
// same entry point called by CalcSceneView. This runs only at discovery.
template<class Read>
bool chained_constructor(uintptr_t base, const unwind::Layout& pe, const Review& b, size_t body_index, Read& read) {
    auto ctor = b.ctor;
    // The extra five bytes preceding PrimaryViewIndex in the classic Draw
    // build are compensated in the fragment containing the exposure stores.
    const unsigned lengths[]{0x1f,0x174,0xd0c,0x8c,0xc4,b.extended()?0xc1u:0xc6u,
        0x6b,0x1b1,0x1a0,0x62,0x4f,b.extended()?0x109u:0x104u,0x71};
    constexpr unsigned parents[]{0,0,1,0,0,0,0,6,6,0,0,0,0};
    std::array<RUNTIME_FUNCTION,std::size(lengths)> parts{};
    static_assert(std::size(parents) == std::tuple_size_v<decltype(parts)>);
    if (b.shape == Shape57::contiguous || !body_index || body_index >= pe.functions.size/sizeof(RUNTIME_FUNCTION)) { return false; }
    const auto start = pe.functions.start + (body_index-1)*sizeof(RUNTIME_FUNCTION);
    if (!pe.functions.covers(start,sizeof(parts)) || !read(base+start,parts.data(),sizeof(parts))) { return false; }
    for (size_t i=0;i<parts.size();++i) {
        const auto& f = parts[i];
        std::array<uint8_t,4> header{};
        if (f.BeginAddress != ctor || !pe.code.covers(ctor,lengths[i]) || f.EndAddress != ctor+lengths[i] ||
            f.UnwindData%4 || !pe.constants.covers(f.UnwindData,4) || !read(base+f.UnwindData,header.data(),4)) { return false; }
        ctor = f.EndAddress;
        if (!i) {
            if (header[0] != 0x19 || header[1] != lengths[0]) { return false; }
            continue;
        }
        const auto parent = uintptr_t(f.UnwindData) + 4 + 2*((header[2]+1)&~1);
        RUNTIME_FUNCTION link{};
        if (header[0] != 0x21 || !pe.constants.covers(parent,sizeof(link)) ||
            !read(base+parent,&link,sizeof(link))) { return false; }
        const auto& expected = parts[parents[i]];
        if (expected.BeginAddress != link.BeginAddress || expected.EndAddress != link.EndAddress ||
            expected.UnwindData != link.UnwindData) { return false; }
    }
    return true;
}

template<class Read>
std::optional<EngineAdapter> discover(uintptr_t base, size_t size, Read&& read) {
    using image_contract::witness;
    const auto image = unwind::layout(base,size,read);
    if (!image) { return {}; }
    bool readable = true;
    const auto code = [&](uintptr_t rva, auto& value) {
        if (!image->code.covers(rva,sizeof(value)) || !read(base+rva,&value,sizeof(value))) {
            readable = false;
            return false;
        }
        return true;
    };
    Candidates found;
    size_t index{}, body_index{};
    if (!unwind::visit(base,*image,read,[&](uint32_t rva, uint32_t length) {
        if (length == 0x174 && !found.ctor_body) { body_index = index; }
        ++index;
        return found.collect(rva,length,code) && readable;
    }) || !found.select_shape()) { return {}; }
    auto& b = found.build;
    auto& p = b.planar;
    if (!b.present || !b.flush || !found.viewport_create || !found.viewport_destroy || !b.viewport_getter ||
        !p.uniform || !p.construct || !p.destroy || !p.visible || !p.check || !p.second ||
        found.checked != b.present+0x160 || found.end != b.end_viewport() ||
        found.store != p.uniform+0x2919) { return {}; }
    b.uniform = found.store;
    p.store = found.store;
    // Two independent vptr assignments must select the same read-only table.
    // Check the slot again on the actual viewport at Draw time.
    const auto relative = [&](uintptr_t field) -> uint32_t {
        int32_t displacement{};
        if (!code(field,displacement)) { return 0; }
        const int64_t target = int64_t(field)+4+displacement;
        return target > 0 && target < int64_t(size) ? uint32_t(target) : 0;
    };
    if (b.shape != Shape57::contiguous) {
        if (!chained_constructor(base,*image,b,body_index,read) ||
            !witness(code,b.ctor+0x3fe,{0xe8})) { return {}; }
        const auto matrices = relative(b.ctor+0x3ff);
        if (!matrices || !witness(code,matrices,{0x48,0x89,0x5c,0x24,0x18,0x48,0x89,0x7c,0x24,0x20,0x55}) ||
            !witness(code,matrices+0x13a,{0xe8}) || b.origin <= 0x8b1 ||
            relative(matrices+0x13b) != b.origin-0x8b1) { return {}; }
    }
    b.viewport_vtable = relative(found.viewport_create+3);
    b.gpu_count = relative(b.present+0x36);
    const auto renderer_table = relative(p.construct+0x83);
    uintptr_t getter{};
    if (!image->constants.covers(b.viewport_vtable,3*sizeof(uintptr_t)) || b.viewport_vtable % 8 ||
        b.viewport_vtable != relative(found.viewport_destroy+3) ||
        !witness(code,found.viewport_create+7,{0x48,0x89,0x47,8,0x48,0x8d,5}) ||
        !witness(code,found.viewport_destroy+7,{0x48,0xc7,0x41,0x38,0,0,0,0,0x48,0x89,0x41,8}) ||
        !read(base+b.viewport_vtable+16,&getter,sizeof(getter)) || getter != base+b.viewport_getter ||
        !image->data.covers(b.gpu_count,sizeof(uint32_t)) || b.gpu_count % 4 ||
        !witness(code,b.flush+0xf4,{0x48,0x8b,1,0xba,1,0,0,0,0xff,0x10,0xba,3,0,0,0,0x48,0x8b,0xce,0xe8}) ||
        !image->constants.covers(renderer_table,8) || renderer_table != relative(p.destroy+0x17) ||
        !witness(code,p.construct+0x80,{0x48,0x8d,5}) || !witness(code,p.destroy+0x14,{0x48,0x8d,5}) ||
        relative(p.check+1) != p.visible || relative(p.second+1) != p.visible || !readable ||
        !matches(0,b,code) || !constructor(b.ctor,code,b.shape)) { return {}; }
    return b.adapter();
}
} // namespace uevr::quadview::shipping57
