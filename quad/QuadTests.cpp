#define NOMINMAX
#include <Windows.h>
#include "QuadLayer.hpp"
#include "QuadDraw.hpp"
#include "QuadImage.hpp"
#include "Quad52.hpp"
#include "QuadIndexedLive.hpp"
#include "Quad532.hpp"
#include "Quad54.hpp"
#include "QuadLink52.hpp"
#include "QuadShadow52.hpp"
#include "Quad57.hpp"
#include "Quad427.hpp"
#include "Quad427Texture.hpp"
#include "Quad427Storage.hpp"
#include "QuadMedia.hpp"
#include "QuadLink57.hpp"
#include "QuadPlanar.hpp"
#if defined(UEVR_QV_CLIENT_PREVIEW)
#include "QuadClient.hpp"
#include <quad_views_client.h>
#endif
#include "../src/mods/vr/DesktopSpectator.hpp"
#include <cmath>
#include <cstring>
#include <limits>
#include <cstdio>
#include <cstdlib>
#include <type_traits>

using namespace uevr::quadview;

namespace {
int checks = 0;
#define REQUIRE(expr) do { ++checks; if (!(expr)) { std::fprintf(stderr, "line %d: %s\n", __LINE__, #expr); std::exit(1); } } while (false)

constexpr auto good_start = Start{
    .opt_in=true, .raw_method=0, .fresh_start=true, .openxr=true, .d3d12=true,
    .conflict=false, .known_adapter=true, .verified_layer=true, .quad_extension=true,
    .quad_config=true, .view_count=4, .instancing=Instancing::disabled,
    .verified_count_pass_history_path=true
};

void legacy_optics_contracts() {
    using namespace shipping427;
    REQUIRE(allow_aa(0,false,{}) && allow_aa(1,false,1));
    REQUIRE(allow_aa(2,true,0));
    REQUIRE(!allow_aa(2,false,0) && !allow_aa(2,true,{}) && !allow_aa(2,true,1));
    REQUIRE(!allow_aa({},true,0) && !allow_aa(-1,true,0) && !allow_aa(3,true,0));
    constexpr Resolve temporal{2,0}, downgraded{1,0}, upscale{2,1}, msaa{3,0};
    REQUIRE(temporal.accepts(2) && downgraded.accepts(2) && !temporal.accepts(1));
    REQUIRE(!upscale.accepts(2) && !msaa.accepts(2) && temporal != downgraded);
    constexpr std::array<uintptr_t,4> states{10,20,30,40};
    REQUIRE(exposure_plan(2, states, {10,10}) == Exposure::unchanged);
    REQUIRE(exposure_plan(4, states, {10,10,30,10}) == Exposure::pair_focus);
    REQUIRE(exposure_plan(4, states, {10,10,30,30}) == Exposure::unchanged);
    REQUIRE(exposure_plan(3, states, {10,10,30,10}) == Exposure::reject);
    REQUIRE(exposure_plan(4, states, {10,10,10,10}) == Exposure::reject);
    REQUIRE(exposure_plan(4, states, {10,20,30,10}) == Exposure::reject);
    REQUIRE(exposure_plan(4, states, {10,10,30,40}) == Exposure::reject);
    REQUIRE(exposure_plan(4, {10,20,30,10}, {10,10,30,10}) == Exposure::reject);
    REQUIRE(exposure_plan(4, {10,20,0,40}, {10,10,0,10}) == Exposure::reject);
}

void legacy_contracts() {
    legacy_optics_contracts();
    constexpr LegacyPlayerRect full{1,0,0,0x3f800000u,0x3f800000u}, hidden{1};
    REQUIRE(full.full_and_dormant(1, hidden));
    REQUIRE(!full.full_and_dormant(2, hidden));
    REQUIRE(!full.full_and_dormant(1, {2}));
    REQUIRE(!full.full_and_dormant(1, full));
    REQUIRE(!hidden.full_and_dormant(1, full));
    REQUIRE(!full.full_and_dormant(1, {1,0,1}));
    REQUIRE(!full.full_and_dormant(1, {1,0,0,0,0x7fc00000u}));
    auto split = full;
    split.w = 0x3f000000u;
    REQUIRE(!split.full_and_dormant(1, hidden));
    const EngineAdapter legacy{.image=Image::shipping427};
    Draw iter{.adapter=&legacy};
    iter.counted = true;
    REQUIRE(!iter.accept_dormant_count());
    iter.dormant_player = true;
    iter.counted = false;
    REQUIRE(!iter.accept_dormant_count());
    iter.counted = true;
    auto native = iter;
    REQUIRE(native.accept_dormant_count() && !native.accept_dormant_count());
    iter.trial = true;
    REQUIRE(!iter.accept_dormant_count());
    iter.passes = iter.projections = iter.rects = iter.offsets = 15;
    iter.family_seen = true;
    REQUIRE(!iter.accept_dormant_count());
    iter.family_seen = false;
    REQUIRE(iter.accept_dormant_count() && iter.complete() && !iter.accept_dormant_count());

    using Entry = std::array<uintptr_t,2>;
    std::array<Entry,32> storage{};
    storage[0][0] = 123;
    Entry* data{};
    int32_t capacity{};
    int calls{};
    const auto reserve = [&](int32_t count) {
        return shipping427::reserve_extension(data,count,capacity,[&](size_t bytes) -> void* {
            REQUIRE(bytes == sizeof(storage));
            return ++calls == 1 ? nullptr : storage.data();
        });
    };
    REQUIRE(!reserve(1) && !calls);
    REQUIRE(!reserve(0) && !data && !capacity && calls == 1);
    REQUIRE(reserve(0) && data == storage.data() && capacity == 32 && !data[0][0]);
    data[0][0] = 123;
    REQUIRE(reserve(1) && data[0][0] == 123 && calls == 2);
    REQUIRE(!reserve(-1) && !reserve(32) && !reserve(33) && calls == 2);

    EngineAdapter engine{.image=Image::shipping427};
    REQUIRE(!engine.owns_legacy_device(0));
    engine.legacy_device_offset = 0xaf8;
    REQUIRE(engine.owns_legacy_device(0xaf8) && !engine.owns_legacy_device(0xb28));
    engine.legacy_device_offset = 0xb28;
    REQUIRE(engine.owns_legacy_device(0xb28) && !engine.owns_legacy_device(0xaf8));
    Draw draw{.adapter=&engine};
    REQUIRE(engine.viewport_slot() == 1);
    REQUIRE(verified_viewport_getter(8,100,100,0,200,0));
    REQUIRE(verified_viewport_getter(8,200,100,8,200,100));
    REQUIRE(!verified_viewport_getter(8,200,100,16,200,100));
    REQUIRE(!verified_viewport_getter(8,200,100,8,200,0));
    REQUIRE(!verified_viewport_getter(8,200,100,8,200,300));
    REQUIRE(!verified_viewport_getter(8,300,100,8,200,100));
    REQUIRE(!verified_viewport_getter(8,100,100,8,200,100));
    REQUIRE(!verified_viewport_getter(8,0,100,8,200,100));
    REQUIRE(!verified_viewport_getter(0,100,100,0,200,0));
    REQUIRE(draw.ordinal(INT_MIN) < 0 && draw.ordinal(-1) < 0 && draw.ordinal(0) < 0 && draw.ordinal(5) < 0);
    for (int p=1;p<=4;++p) { REQUIRE(draw.ordinal(p) == p-1); }
    std::array<float,6> r{1,2,3,999}, t{4,5,6,777};
    draw.after[1] = draw.pose(r.data(), t.data());
    draw.after[1][2] = -50;
    draw.after[1][3] = 50;
    draw.apply_pose(1,r.data(),t.data());
    REQUIRE((r == std::array<float,6>{1,2,-50,999}));
    REQUIRE((t == std::array<float,6>{50,5,6,777}));
    Matrix projection{};
    projection[0] = 1./3;
    projection[15] = -2;
    std::array<float,32> dst{};
    dst[16] = 111;
    draw.apply_projection(3,projection,dst.data());
    REQUIRE(dst[15] == -2 && dst[16] == 111 && draw.matrices[3][0] == double(float(1./3)));
    engine.image = Image::shipping57;
    REQUIRE(draw.ordinal(0) == 0 && draw.ordinal(3) == 3 && engine.viewport_slot() == 2);
    Matrix wide{};
    draw.apply_projection(0,projection,wide.data());
    REQUIRE(wide == projection && draw.matrices[0] == projection);

    DirectPresent path{0x100,0,0x200,0x300,true};
    std::array<void*,4> forwarding{reinterpret_cast<void*>(0x8181),reinterpret_cast<void*>(0x7777),
        reinterpret_cast<void*>(0x1100),reinterpret_cast<void*>(0x1200)};
    REQUIRE(path.stack_matches(0x1000,0x1100,0x7777,forwarding));
    REQUIRE(path.stack_matches(0x1000,0x1100,0,std::span{forwarding}.last(2)));
    REQUIRE(!path.stack_matches(0x1000,0x1100,0x7777,std::span{forwarding}.last(2)));
    REQUIRE(!path.stack_matches(0x1000,0x1100,0x7777,std::span{forwarding}.first(3)));
    REQUIRE(!path.stack_matches(0x1000,0x1100,0x1200,forwarding));
    REQUIRE(!path.stack_matches(0x1000,0x7777,0x8181,forwarding));
    REQUIRE(path.matches(0x1000,0x1100,0x1200,0));
    REQUIRE(!path.matches(0x1000,0x1100,0,0x1200));
    REQUIRE(!path.matches(0x1000,0x1100,0x1201,0));
    path.checked_return = 1;
    REQUIRE(!path.matches(0x1000,0x1100,0x1200,0));

    for (uint8_t disp : {0x52,0x53}) {
        shipping427::GetterBody getter{};
        std::copy_n(shipping427::texture_getter.begin(),36,getter.begin());
        getter[28] = disp;
        std::array<uint8_t,9> ret{0x48,0x8b,0xc3,0x48,0x83,0xc4,0x20,0x5b,0xc3};
        std::copy(ret.begin(),ret.end(),getter.begin()+29+disp);
        REQUIRE(shipping427::direct_getter(getter));
        getter[29+disp] = 0;
        REQUIRE(!shipping427::direct_getter(getter));
        getter[28] = 0xff;
        REQUIRE(!shipping427::direct_getter(getter));
    }
    shipping427::TrackedTarget target{};
    target.native = 0x20000;
    target.desc = {D3D12_RESOURCE_DIMENSION_TEXTURE2D,0,2560,1400,1,1,DXGI_FORMAT_B8G8R8A8_TYPELESS,
        {1,0},D3D12_TEXTURE_LAYOUT_UNKNOWN,D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET};
    const auto desc = target.desc;
    target.planes = target.subresources = target.count = target.heap = 1;
    target.capacity = target.writable = 4;
    target.flags = 5;
    target.readable = 0xc0;
    target.uniform_state = 0x80000004u;
    REQUIRE(target.matches(target.native, desc));
    REQUIRE(!target.matches(target.native+8, desc));
    const auto rejects = [&](auto change) {
        auto copy = target;
        change(copy);
        REQUIRE(!copy.matches(target.native, desc));
    };
    rejects([](auto& t) { t.desc.Width /= 2; });
    rejects([](auto& t) { t.planes = 2; });
    rejects([](auto& t) { t.count = 0; });
    rejects([](auto& t) { t.flags &= ~1u; });
    rejects([](auto& t) { t.flags |= 8; });
    rejects([](auto& t) { t.uniform_state = 4; });
    rejects([](auto& t) { t.uniform_state = 0x800000c0u; });
    rejects([](auto& t) { t.uniform_state = 0x80000000u; });
}

void legacy_product_contracts() {
    REQUIRE(shipping427::product_metadata(1) && shipping427::product_metadata(2));
    REQUIRE(!shipping427::product_metadata(0) && !shipping427::product_metadata(4));
    REQUIRE(!shipping427::product_metadata(5) && !shipping427::product_metadata(6));
    // The OpenXR startup gate must reach image discovery for a product
    // version, but that version is never proof of any UE layout.
    REQUIRE(!version_blocker(1,0,0) && !version_blocker(2,4,0));
    REQUIRE(version_blocker(0,0,0) && version_blocker(4,27,1));
    REQUIRE(!version_matches(Image::shipping427,1,0,0));
    REQUIRE(!version_matches(Image::shipping427,2,4,0));
    constexpr uintptr_t base = 0x180000000;
    std::array<uint8_t,0x6000> file{};
    const auto put = [&](uint32_t offset, const auto& value) {
        REQUIRE(offset+sizeof(value) <= file.size());
        std::memcpy(file.data()+offset,&value,sizeof(value));
    };
    uint32_t auxiliary_reads{};
    const auto read = [&](uintptr_t address, void* out, size_t n) {
        REQUIRE(address >= base && n <= file.size() && address-base <= file.size()-n);
        if (address-base >= 0x4000 && address-base < 0x5000) { ++auxiliary_reads; return false; }
        std::memcpy(out,file.data()+address-base,n);
        return true;
    };
    IMAGE_DOS_HEADER dos{};
    dos.e_magic=IMAGE_DOS_SIGNATURE;
    dos.e_lfanew=0x80;
    put(0,dos);
    IMAGE_NT_HEADERS64 nt{};
    nt.Signature=IMAGE_NT_SIGNATURE;
    nt.FileHeader.Machine=IMAGE_FILE_MACHINE_AMD64;
    nt.FileHeader.NumberOfSections=5;
    nt.FileHeader.SizeOfOptionalHeader=sizeof(nt.OptionalHeader);
    nt.OptionalHeader.Magic=IMAGE_NT_OPTIONAL_HDR64_MAGIC;
    nt.OptionalHeader.SizeOfImage=uint32_t(file.size());
    nt.OptionalHeader.SizeOfHeaders=0x400;
    nt.OptionalHeader.NumberOfRvaAndSizes=IMAGE_NUMBEROF_DIRECTORY_ENTRIES;
    nt.OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXCEPTION]={0x5000,2*sizeof(RUNTIME_FUNCTION)};
    put(0x80,nt);
    constexpr uint32_t table=0x80+sizeof(nt);
    for (unsigned i=0;i<5;++i) {
        IMAGE_SECTION_HEADER h{};
        h.VirtualAddress=(i+1)*4096;
        h.Misc.VirtualSize=i==4 ? 2*sizeof(RUNTIME_FUNCTION) : 4096;
        h.Characteristics=IMAGE_SCN_MEM_READ | (i==0 ? IMAGE_SCN_MEM_EXECUTE|IMAGE_SCN_CNT_CODE :
            IMAGE_SCN_CNT_INITIALIZED_DATA | (i==2 ? IMAGE_SCN_MEM_WRITE : 0));
        put(uint32_t(table+i*sizeof(h)),h);
    }
    const auto primary = unwind::Sections::primary_image;
    const auto layout = [&]{return unwind::layout(base,file.size(),read,primary);};
    const auto image = layout();
    REQUIRE(image && !unwind::layout(base,file.size(),read));
    for (unsigned i : {0,1,2,4}) {
        auto& high=file[table+i*sizeof(IMAGE_SECTION_HEADER)+offsetof(IMAGE_SECTION_HEADER,Characteristics)+3];
        high ^= 0x80;
        REQUIRE(!layout());
        high ^= 0x80;
    }
    put(0x5000,RUNTIME_FUNCTION{0x1000,0x1010,0x2100});
    put(0x500c,RUNTIME_FUNCTION{0x4000,0x4010,0x4300});
    unsigned count{};
    const auto visit = [&]{return unwind::visit(base,*image,read,[&](auto,auto){++count;return true;});};
    REQUIRE(visit() && count==1 && !auxiliary_reads);
    put(0x500c,RUNTIME_FUNCTION{0x3fff,0x4010,0x4300});
    REQUIRE(!visit());
    put(0x500c,RUNTIME_FUNCTION{0x4000,0x4010,0x3010});
    REQUIRE(!visit());
    // Three 16-byte leaf functions return read-only branch, date and build strings.
    constexpr char16_t strings[]=u"++UE4+Release-4.27\0\0Dec 22 2024\0++UE4+Release-4.27-CL-0";
    static_assert(sizeof(strings)==112);
    put(0x2200,strings);
    uint32_t leaf=0x1010;
    for (uint32_t text : {0x2200,0x2228,0x2240}) {
        uint8_t bytes[]{0x48,0x8d,0x05,0,0,0,0,0xc3,0xcc,0xcc,0xcc,0xcc,0xcc,0xcc,0xcc,0xcc};
        put(leaf,bytes);
        put(leaf+3,text-leaf-7);
        leaf+=16;
    }
    const auto settings=[&]{return shipping427::settings(base,*image,0x1010,read);};
    REQUIRE(settings() && !shipping427::discover(base,file.size(),read,primary));
    for (uint32_t i : {0x1010,0x1023,0x1037,0x2200,0x2240,0x226c}) {
        file[i]^=1;
        REQUIRE(!settings());
        file[i]^=1;
    }
    REQUIRE(!shipping427::settings(base,*image,0x4000,read) && !auxiliary_reads);
}

void unwind_contracts() {
    constexpr uintptr_t base = 0x180000000;
    std::array<uint8_t,0x6000> file{};
    const auto put = [&](uint32_t offset, const auto& value) {
        REQUIRE(offset+sizeof(value) <= file.size());
        std::memcpy(file.data()+offset,&value,sizeof(value));
    };
    const auto read = [&](uintptr_t address, void* out, size_t n) {
        REQUIRE(address >= base && n <= file.size() && address-base <= file.size()-n);
        std::memcpy(out,file.data()+address-base,n);
        return true;
    };
    IMAGE_DOS_HEADER dos{};
    dos.e_magic = IMAGE_DOS_SIGNATURE;
    dos.e_lfanew = 0x100;
    put(0,dos);
    IMAGE_NT_HEADERS64 nt{};
    nt.Signature = IMAGE_NT_SIGNATURE;
    nt.FileHeader.Machine = IMAGE_FILE_MACHINE_AMD64;
    nt.FileHeader.NumberOfSections = 4;
    nt.FileHeader.SizeOfOptionalHeader = sizeof(nt.OptionalHeader);
    nt.OptionalHeader.SizeOfImage = uint32_t(file.size());
    nt.OptionalHeader.SizeOfHeaders = 0x400;
    nt.OptionalHeader.Magic = IMAGE_NT_OPTIONAL_HDR64_MAGIC;
    nt.OptionalHeader.NumberOfRvaAndSizes = IMAGE_NUMBEROF_DIRECTORY_ENTRIES;
    nt.OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXCEPTION] = {0x4000,513*sizeof(RUNTIME_FUNCTION)};
    put(0x100,nt);
    constexpr const char* names[]{".text",".rdata",".data",".pdata"};
    for (unsigned i = 0; i < 4; ++i) {
        IMAGE_SECTION_HEADER section{};
        std::memcpy(section.Name,names[i],std::strlen(names[i]));
        section.VirtualAddress = (i+1)*0x1000;
        section.Misc.VirtualSize = i == 3 ? 0x2000 : 0x1000;
        section.Characteristics = IMAGE_SCN_MEM_READ |
            (i == 0 ? IMAGE_SCN_MEM_EXECUTE : i == 2 ? IMAGE_SCN_MEM_WRITE : 0);
        put(uint32_t(0x100+sizeof(nt)+i*sizeof(section)),section);
    }
    const auto image = unwind::layout(base,file.size(),read);
    REQUIRE(image && !image->code.covers(0x1fff,2) && !image->data.covers(UINTPTR_MAX,8));
    REQUIRE(!unwind::layout(base,file.size()-1,read));
    REQUIRE(!unwind::layout(UINTPTR_MAX,file.size(),read));
    RUNTIME_FUNCTION entry{};
    for (unsigned i = 0; i < 513; ++i) {
        entry.BeginAddress = 0x1000+4*i;
        entry.EndAddress = entry.BeginAddress+4;
        entry.UnwindData = 0x2010;
        put(uint32_t(0x4000+i*sizeof(entry)),entry);
    }
    unsigned visited = 0;
    const auto visit = [&](uint32_t, uint32_t n) { ++visited; return n == 4; };
    REQUIRE(unwind::visit(base,*image,read,visit) && visited == 513);
    REQUIRE(!shipping57::discover(base,file.size(),read)); // Valid .pdata alone is not evidence.
    REQUIRE(!shipping52::discover(base,file.size(),read));
    REQUIRE(!shipping532::discover(base,file.size(),read));
    REQUIRE(!shipping54::discover<Image::shipping542>(base,file.size(),read));
    REQUIRE(!shipping54::discover<Image::shipping544>(base,file.size(),read));
    const EngineAdapter unproved52{.image=Image::shipping52,.count_return_rva=0xf00,.screen_percentage=0xf0,
        .family_offset=0x10,.state_offset=0x18,.eye_offset=0x13a4,.pass_offset=0x13a0,
        .exposure_offset=0x2450,.indexed_sites={.percentage_table=0x2000}};
    REQUIRE(!linked52::discover(unproved52,base,file.size(),read));
    --entry.BeginAddress;
    put(0x4000+512*sizeof(entry),entry);
    REQUIRE(!unwind::visit(base,*image,read,visit)); // Overlap across a batch boundary.
    nt.OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXCEPTION].Size++;
    put(0x100,nt);
    REQUIRE(!unwind::layout(base,file.size(),read));
    shipping57::Candidates c;
    const auto same = [](uintptr_t, auto& out) {
        constexpr uint8_t origin[]{0x44,0x0f,0x11,0x8b,0x18,8,0,0};
        if (sizeof(out) != sizeof(origin)) { return false; }
        std::memcpy(out.data(),origin,sizeof(origin));
        return true;
    };
    REQUIRE(c.collect(0x1000,0xdad,same) && c.build.origin == 0x17a4);
    REQUIRE(!c.collect(0x2000,0xdad,same)); // Two indistinguishable functions.
    for (int n = -1; n <= 5; ++n) {
        for (int capacity = -1; capacity <= 33; ++capacity) {
            const LocalStates slots{0x10000,n,capacity};
            REQUIRE(slots.room_for_four() == (n >= 2 && n <= 4 && capacity >= 4 && capacity <= 32));
        }
    }
    REQUIRE(!(LocalStates{0,2,4}.room_for_four()));
    REQUIRE(!(LocalStates{0x10001,2,4}.room_for_four()));
}

void chained57_contracts() {
    shipping57::Candidates c{};
    c.extended_draw = 0x1000;
    c.ctor_body = 0x201f;
    REQUIRE(!c.select_shape()); // Missing origin.
    c.chained_origin = 0x4800;
    c.build.origin = 0x4700;
    REQUIRE(!c.select_shape()); // Never mix the two origin stores.
    c.build.origin = 0;
    c.build.present = 0x5000;
    c.build.draw = 0x1100;
    REQUIRE(!c.select_shape()); // Two different Draw candidates.
    auto classic = c;
    classic.extended_draw = 0;
    REQUIRE(classic.select_shape() && classic.build.shape == Shape57::chained_classic_draw);
    REQUIRE(classic.build.adapter().direct.end_return == 0x600d);
    c.build.draw = 0;
    REQUIRE(c.select_shape() && c.build.ctor == 0x2000 && c.build.adapter().shape57 == Shape57::chained_extended_draw);
    const auto a = c.build.adapter();
    REQUIRE(a.count_return_rva == 0x18b0 && a.direct.end_return == 0x607d);
    REQUIRE(a.direct.dxgi_return == 0x52e6 && a.direct.checked_return == 0x50d7);
    REQUIRE(!a.direct.matches(0x10000,0x152e6,0x150d7,0x1600d));

    constexpr uintptr_t base = 0x100000;
    constexpr unwind::Layout pe{.code={0x2000,0x2000},.constants={0x4000,0x200},.functions={0x5000,13*12}};
    constexpr uint16_t offsets[]{0,0x1f,0x193,0xe9f,0xf2b,0xfef,0x10b0,0x111b,0x12cc,0x146c,0x14ce,0x151d,0x1626,0x1697};
    std::array<RUNTIME_FUNCTION,13> parts{};
    std::array<uint8_t,0x200> unwind_data{};
    for (DWORD i=0;i<parts.size();++i) {
        const DWORD u = i*32;
        parts[i] = {0x2000u+offsets[i],0x2000u+offsets[i+1],0x4000u+u};
        unwind_data[u] = i ? 0x21 : 0x19;
        unwind_data[u+1] = i ? 0 : 0x1f;
        unwind_data[u+2] = 3; // Odd code count; parent begins after the padding.
        const auto parent = i==2 ? 1 : ((i==7 || i==8) ? 6 : 0);
        if (i) { std::memcpy(&unwind_data[u+12],&parts[parent],12); }
    }
    auto read = [&](uintptr_t p,void* out,size_t n) {
        if (p == base+0x5000 && n == sizeof(parts)) { std::memcpy(out,parts.data(),n); return true; }
        if (!pe.constants.covers(p-base,n)) { return false; }
        std::memcpy(out,unwind_data.data()+(p-base-pe.constants.start),n);
        return true;
    };
    const auto valid = [&] { return shipping57::chained_constructor(base,pe,c.build,1,read); };
    REQUIRE(valid());
    REQUIRE(!shipping57::chained_constructor(base,pe,c.build,0,read));
    REQUIRE(!shipping57::chained_constructor(base,pe,c.build,2,read));
    REQUIRE(!shipping57::chained_constructor(base,pe,classic.build,1,read));
    for (int i=1;i<13;++i) {
        auto& u = unwind_data[32*i+12+8];
        u ^= 4;
        REQUIRE(!valid()); // Parent has correct range but different unwind owner.
        u ^= 4;
    }
    std::memcpy(&unwind_data[32+12],&parts[1],12);
    REQUIRE(!valid()); // Cycle.
    for (int i=6;i<=11;++i) {
        parts[i-1].EndAddress += 5;
        parts[i].BeginAddress += 5;
    }
    std::memcpy(&unwind_data[32+12],&parts[0],12);
    for (int i : {7,8}) { std::memcpy(&unwind_data[i*32+12],&parts[6],12); }
    REQUIRE(!valid());
    REQUIRE(shipping57::chained_constructor(base,pe,classic.build,1,read));
}

void planar542_contracts() {
    using shipping542::FamilyHeader;
    struct View {
        uintptr_t pad[2], family, state;
        uint8_t head[0x14c0];
        indexed::ViewIdentity id;
        uint8_t body[0x60d];
        uint8_t info;
        uintptr_t custom;
        uint8_t capture, unused[2], reflection, planar;
    };
    static_assert(offsetof(View,id)==0x14e0 && offsetof(View,info)==0x1af9 &&
        offsetof(View,custom)==0x1b00 && offsetof(View,planar)==0x1b0c);
    struct Renderer { uintptr_t vt,scene,other[18]; FamilyHeader family; } r{};
    static_assert(offsetof(Renderer,family)==shipping542::family_offset);
    std::array<uintptr_t,4> sources{10,20,30,40}, histories{101,102,103,104}, copies{};
    std::array<uintptr_t,5> all{};
    std::array<View,4> views{};
    FamilyHeader gt{};
    gt.views={uintptr_t(sources.data()),4,4};
    gt.viewport=42;
    gt.scene=r.scene=99;
    r.family=gt;
    r.family.views.data=uintptr_t(copies.data());
    r.family.all={uintptr_t(all.data()),5,5};
    all[4]=1; // Never follow a trailing custom pass.
    for (int i=0;i<4;++i) {
        views[i].family=uintptr_t(&r.family);
        views[i].state=histories[i];
        views[i].id={1+(i&1),i,i&~1};
        views[i].info=1;
        copies[i]=all[i]=uintptr_t(&views[i]);
    }
    const auto valid=[&](bool pair=false) {
        planar::Family f{.renderer=uintptr_t(&r),.pair=pair};
        return shipping542::identify(f,uintptr_t(&gt),42,99,sources,histories,[](uintptr_t p,auto value) {
            std::memcpy(&value,reinterpret_cast<const void*>(p),sizeof(value));
            return value;
        });
    };
    REQUIRE(valid() && !valid(true));
    const auto reject=[&](auto& field,auto bad) {
        const auto old=field;
        field=static_cast<std::remove_reference_t<decltype(field)>>(bad);
        REQUIRE(!valid());
        field=old;
    };
    reject(gt.all.count,1);
    reject(gt.scene,100);
    reject(r.scene,0);
    reject(r.family.viewport,43);
    reject(r.family.views.capacity,3);
    reject(r.family.all.count,3);
    reject(r.family.all.data,r.family.views.data);
    reject(gt.views.data,r.family.views.data);
    reject(views[2].family,uintptr_t(&gt));
    reject(views[2].state,histories[0]);
    reject(views[2].id.index,0);
    reject(views[3].id.primary,0);
    reject(views[3].id.pass,1);
    reject(views[2].info,0);
    reject(views[2].custom,42);
    reject(views[2].capture,1);
    reject(views[2].reflection,1);
    reject(views[2].planar,1);
    reject(all[2],copies[0]);
    reject(copies[2],copies[0]);
    REQUIRE(valid());
    r.family.views.count=gt.views.count=r.family.all.count=2;
    REQUIRE(valid(true) && !valid());
    shipping542::PlanarProbe optional{};
    const auto reader=[](uintptr_t,auto&) { return false; };
    REQUIRE(!shipping542::PlanarProbe::matches(optional.sites,reader));
}

void renderer_contracts() {
    planar542_contracts();
    // A Native -> Quad transition can replace the viewport texture first.
    // Neither an empty target nor the previous RHI reference is a match.
    ViewportHead57 viewport{0x1000,0x2000};
    REQUIRE(viewport.ready(0x2000));
    viewport.texture = 0x3000;
    REQUIRE(!viewport.ready(0x2000));
    REQUIRE(!viewport.ready(0));
    REQUIRE(viewport.ready(0x3000));
    viewport.texture = 0;
    REQUIRE(!viewport.ready(0));
    REQUIRE(!viewport.ready(0x3000));
    REQUIRE(!(ViewportHead57{0,0x3000}.ready(0x3000)));
    for (int32_t i=0; i<4; ++i) {
        const auto original = linked57::independent(i);
        const auto local = linked57::stereo(i);
        REQUIRE(original.pass == 1 && original.index == i && original.primary == i);
        REQUIRE(local.pass == (i%2 ? 2 : 1) && local.index == i%2 && local.primary == 0);
        REQUIRE(linked57::independent(i) == original);
    }
    unwind_contracts();
    legacy_contracts();
    constexpr uintptr_t base = 0x140000000;
    IMAGE_DOS_HEADER dos{};
    dos.e_magic = IMAGE_DOS_SIGNATURE;
    dos.e_lfanew = 0x200;
    IMAGE_NT_HEADERS64 nt{};
    nt.Signature = IMAGE_NT_SIGNATURE;
    nt.FileHeader.Machine = IMAGE_FILE_MACHINE_AMD64;
    nt.OptionalHeader.Magic = IMAGE_NT_OPTIONAL_HDR64_MAGIC;
    nt.OptionalHeader.SizeOfImage = 373522432;
    nt.OptionalHeader.NumberOfRvaAndSizes = IMAGE_NUMBEROF_DIRECTORY_ENTRIES;
    nt.OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_DEBUG] = {0x1200, sizeof(IMAGE_DEBUG_DIRECTORY)};
    IMAGE_DEBUG_DIRECTORY record{};
    record.Type = IMAGE_DEBUG_TYPE_CODEVIEW;
    record.AddressOfRawData = 0x1372a3b8;
    record.SizeOfData = 64;
    auto cv = image_contract::codeview59;
    const auto read = [&](uintptr_t address, auto& out) {
        const auto copy = [&](uintptr_t rva, const auto& data) {
            if (address != base+rva || sizeof(out) != sizeof(data)) { return false; }
            std::memcpy(&out,&data,sizeof(data));
            return true;
        };
        return copy(0,dos) || copy(0x200,nt) || copy(0x1200,record) ||
            copy(0x1372a3b8,cv) || copy(0xa051038,cv);
    };
    REQUIRE(image_contract::matches59(base,read));
    REQUIRE(!uevr::ue584_development::matches_development_image(base,read));
    for (auto& b : cv) {
        b ^= 1;
        REQUIRE(!image_contract::matches59(base,read));
        b ^= 1;
    }
    record.SizeOfData = 23;
    REQUIRE(!image_contract::matches59(base,read));
    record.SizeOfData = 64;
    record.AddressOfRawData += 8;
    REQUIRE(!image_contract::matches59(base,read));
    REQUIRE(!image_contract::constructor59(base,read));
    nt.OptionalHeader.SizeOfImage = 191098880;
    record.AddressOfRawData = 0xa051038;
    REQUIRE(!image_contract::matches_shipping59(base,read));
    cv = image_contract::shipping_codeview59;
    REQUIRE(image_contract::matches_shipping59(base,read));
    REQUIRE(!image_contract::matches59(base,read));
    REQUIRE(!image_contract::shipping_draw59(base,read));

    {
        const shipping57::Review build{.draw=0x1000,.ctor=0x8000,.present=0xb000,.gpu_count=0xd000,.local_view_return=0x2000};
        REQUIRE(!shipping57::matches(base,build,read));
        REQUIRE(!shipping57::constructor(base + build.ctor,read));
        const auto a = build.adapter();
        REQUIRE(a.image == Image::shipping57);
        const auto& path = a.direct;
        REQUIRE(a.shape57 == Shape57::contiguous && path.end_return == 0xc00d);
        const auto dxgi = base + path.dxgi_return;
        const auto checked = base + path.checked_return;
        const auto end = base + path.end_return;
        REQUIRE(path.matches(base,dxgi,checked,end));
        REQUIRE(!path.matches(base,dxgi,checked,end+1));
        REQUIRE(!path.matches(base,dxgi,checked+1,end));
        REQUIRE(!path.matches(base,dxgi+1,checked,end));
        REQUIRE(!path.matches(base,dxgi,end,checked));
        REQUIRE(!DirectPresent{}.matches(base,dxgi,checked,end));
        REQUIRE(a.exposure_offset && a.local_view_return_rva && a.screen_percentage == 0x160 && a.eye_offset == 0xdd4);
    }
    REQUIRE(exposure_matches(true,10,10) && exposure_matches(false,10,0));
    REQUIRE(!exposure_matches(true,0,0) && !exposure_matches(true,10,0));
    REQUIRE(!exposure_matches(true,10,11) && !exposure_matches(false,10,10));
    REQUIRE(shader_read_handoff(0x70,1));
    for (unsigned bit = 0; bit < 32; ++bit) {
        REQUIRE(!shader_read_handoff(0x70 ^ (1u << bit),1));
    }
    REQUIRE(!shader_read_handoff(2,1) && !shader_read_handoff(0x70,0) &&
        !shader_read_handoff(0x70,2) && !shader_read_handoff(0x70,3));

    REQUIRE(!planar_blocker(1,true) && planar_blocker(1,false));
    REQUIRE(planar_blocker(-1,true) && planar_blocker(2,true) && planar_blocker({},true));
    {
        // UE4.27.2 renderer copies: each view keeps its one-based pass,
        // history and family. Only the returned shader index is zero-based.
        using shipping427::FamilyHeader;
        std::array<uintptr_t,4> sources{10,20,30,40}, histories{101,102,103,104};
        struct Copy {
            uintptr_t family, history;
            std::array<uint8_t,0xae0> padding{};
            int32_t pass;
            std::array<uint8_t,0x2ac> tail{};
            uint16_t capture{};
        };
        static_assert(offsetof(Copy,pass)==0xaf0 && offsetof(Copy,capture)==0xda0);
        std::array<Copy,4> views{};
        std::array<uintptr_t,4> copies{};
        FamilyHeader source{uintptr_t(sources.data()),4,4,0,42,99};
        struct { uintptr_t vt, scene; FamilyHeader family; } renderer{1,99,source};
        renderer.family.data=uintptr_t(copies.data());
        for (int i=0;i<4;++i) {
            views[i].family=uintptr_t(&renderer.family);
            views[i].history=histories[i];
            views[i].pass=i+1;
            copies[i]=uintptr_t(&views[i]);
        }
        auto valid=[&](bool pair=false) {
            planar::Family f{.renderer=uintptr_t(&renderer),.pair=pair};
            return shipping427::identify(f,uintptr_t(&source),42,99,sources,histories,[](uintptr_t p,auto value) {
                std::memcpy(&value,reinterpret_cast<const void*>(p),sizeof(value));
                return value;
            });
        };
        REQUIRE(valid() && !valid(true));
        auto reject=[&](auto& field, auto wrong) {
            auto original=field;
            field=static_cast<decltype(original)>(wrong);
            REQUIRE(!valid());
            field=original;
        };
        reject(views[2].family,uintptr_t(&source));
        reject(views[2].history,histories[0]);
        reject(views[3].pass,2);
        reject(views[0].capture,1);
        reject(views[1].capture,0x100);
        reject(copies[1],copies[0]);
        reject(renderer.scene,100);
        reject(source.scene,100);
        reject(renderer.family.viewport,0);
        reject(renderer.family.capacity,2);
        reject(source.data,renderer.family.data);
        REQUIRE(valid());
        renderer.family.count=source.count=2;
        REQUIRE(valid(true) && !valid());
    }
    planar::Owners pending;
    unsigned reads{};
    const auto slot = [&](uintptr_t view, uint32_t logical) {
        return pending.physical_slot(view,[&]{ ++reads; return logical; });
    };
    REQUIRE(!pending.add({0,{1,2,3,4}}));
    REQUIRE(!pending.add({10,{1,2,3,3}}));
    REQUIRE(!pending.add({10,{1,2,3,4},true}));
    REQUIRE(!pending.add({10,{1,2},true,3,3}));
    REQUIRE(pending.add({10,{1,2},true}));
    REQUIRE(!slot(0,2) && !slot(3,2) && !reads);
    REQUIRE(!slot(1,0) && !slot(2,1) && reads==2 && !pending.conflict);
    REQUIRE(pending.visibility_view(10,1)==1 && pending.visibility_view(10,2)==2);
    const auto pair = pending.retire(10);
    REQUIRE(pair.pair && pair.visibility_mask==3 && pair.uniform_mask==3);
    REQUIRE(pending.add({10,{1,2,3,4}}));
    REQUIRE(!pending.add({10,{5,6,7,8}}));
    REQUIRE(!pending.add({20,{5,6,4,8}}));
    REQUIRE(pending.add({20,{5,6,7,8}}));
    REQUIRE(pending.visibility_view(20,3)==3 && pending.visibility_view(10,7)==7);
    REQUIRE(pending.visibility_view(10,3)==1 && pending.visibility_view(10,4)==2);
    REQUIRE(slot(3,2)==0 && slot(4,3)==1 && !pending.conflict);
    REQUIRE(pending.retire(20).uniform_mask==0 && !pending.retire(20).renderer);
    REQUIRE(!slot(7,2) && pending.visibility_view(20,7)==7 && reads==4);
    REQUIRE(slot(3,2)==0 && pending.retire(10).uniform_mask==12 && !pending.conflict);
    for (uintptr_t i=1; i<=pending.live.size(); ++i) {
        REQUIRE(pending.add({i,{8*i,8*i+1,8*i+2,8*i+3}}));
    }
    REQUIRE(!pending.add({99,{1,2,3,4}}));
    REQUIRE(pending.visibility_view(1,10)==8 && slot(11,3)==1);
    REQUIRE(!slot(10,3) && pending.conflict);
    REQUIRE(!slot(8,2) && !slot(11,UINT32_MAX));
    REQUIRE(pending.retire(1).uniform_mask==8 && pending.conflict);
    REQUIRE(slot(18,2)==0); // existing renderer still completes safely
}

void submission52_contracts() {
    // Offline anchor counts must not promote a partial or reordered Present.
    const unwind::Layout image{.code={0x100,0x900},.data={0xb00,0x100}};
    const shipping52::Sites sites{.end=0x100,.checked=0x600,.flush=0x833};
    std::array<uint8_t,0xa00> bytes{};
    const auto code = [&](uintptr_t r, auto& dst) {
        if (!image.code.covers(r,sizeof(dst))) { return false; }
        std::memcpy(&dst,bytes.data()+r,sizeof(dst));
        return true;
    };
    const auto put = [&](unsigned r, std::initializer_list<uint8_t> seq) {
        std::copy(seq.begin(),seq.end(),bytes.begin()+r);
    };
    const auto rel = [&](int r, int to) {
        const int32_t d = to-r-4;
        std::memcpy(bytes.data()+r,&d,sizeof(d));
    };
    rel(0x15a,0x300);
    put(0x330,{0x8b,0xd}); rel(0x332,0xb00);
    put(0x484,{0x8b,0xd}); rel(0x486,0xb00);
    put(0x48a,{0xbd,1,0,0,0,0xd3,0xe5});
    put(0x4aa,{0xba,1,0,0,0,0x48,0x8b,0x89,0x40,0xa,0,0,0xe8}); rel(0x4b7,0x800);
    put(0x837,{0x44,0x8b,0xe2});
    put(0x4f2,{0x8b,0xd7,0x48,0x8b,0xcb,0xe8}); rel(0x4f8,0x600);
    put(0x70b,{0x48,0x8b,0x4f,0x30,0x48,0x85,0xc9,0x74,0x43,0x48,0x8b,1,0x44,0x8b,0xc3,0x8b,0xd5,0xff,0x50,0x40});
    const auto direct = shipping52::submission(sites,image,code);
    REQUIRE(direct && direct->dxgi_return==0x71f && direct->checked_return==0x4fc &&
        direct->end_return==0x15e && direct->gpu_count==0xb00);
    constexpr auto newer = shipping52::Submission::ue532;
    REQUIRE(!shipping52::submission<newer>(sites,image,code));
    bytes[0x4b2]=0xc0;
    REQUIRE(!shipping52::submission(sites,image,code) && shipping52::submission<newer>(sites,image,code));
    bytes[0x4b2]=0x40;
    for (const auto r : {0x15a,0x332,0x486,0x4ab,0x4b7,0x837,0x4f8,0x71e}) {
        bytes[r]^=1;
        REQUIRE(!shipping52::submission(sites,image,code));
        bytes[r]^=1;
    }
    // Both reviewed 5.4 patches flush through the same command context.
    // PresentChecked and its swapchain offset must still agree as a pair.
    constexpr auto shf = shipping52::Submission::ue542;
    constexpr auto later = shipping52::Submission::ue544;
    rel(0x153,0x300);
    bytes[0x4b3]=0xb;
    const auto v544 = shipping52::submission<later>(sites,image,code);
    REQUIRE(v544 && v544->dxgi_return==0x71f && v544->end_return==0x157);
    REQUIRE(!shipping52::submission<shf>(sites,image,code));
    bytes[0x70e]=0x40;
    REQUIRE(!shipping52::submission<shf>(sites,image,code) && !shipping52::submission<later>(sites,image,code));
    std::memmove(bytes.data()+0x70e,bytes.data()+0x70b,20);
    const auto v542 = shipping52::submission<shf>(sites,image,code);
    REQUIRE(v542 && v542->dxgi_return==0x722 && v542->end_return==0x157 && v542->checked_return==0x4fc);
    REQUIRE(!shipping52::submission<later>(sites,image,code));
    for (const auto r : {0x153,0x4b3,0x711,0x721}) {
        bytes[r]^=1;
        REQUIRE(!shipping52::submission<shf>(sites,image,code));
        bytes[r]^=1;
    }
    std::memmove(bytes.data()+0x70b,bytes.data()+0x70e,20);
    bytes[0x70e]=0x30;
    bytes[0x4b3]=0xa;
    REQUIRE(shipping52::submission(sites,image,code));
    rel(0x332,0x400); rel(0x486,0x400);
    REQUIRE(!shipping52::submission(sites,image,code));
}

void shipping532_contracts() {
    using namespace shipping532;
    REQUIRE(applicable(5,3,2) && !applicable(5,2,1) && !applicable(5,3,1) &&
        !applicable(5,3,3) && !applicable(5,4,2) && !applicable(4,3,2));
    constexpr uintptr_t base = 0x140000000;
    constexpr unwind::Layout image{.code={0x100,0xf00},.constants={0x1000,0x100}};
    const DirectPresent path{0x410,0x510,0x610,0x800};
    const auto call = base+path.dxgi_return;
    const auto proxy = base+0xf00000;
    std::array<void*,5> stack{reinterpret_cast<void*>(proxy),reinterpret_cast<void*>(proxy+16),
        reinterpret_cast<void*>(call),reinterpret_cast<void*>(base+path.checked_return),
        reinterpret_cast<void*>(base+path.end_return)};
    REQUIRE(direct_start(path,base,call,stack,1));
    REQUIRE(!direct_start(path,base,proxy,stack,1)); // Engine behind two proxy frames.
    REQUIRE(!direct_start(path,base,0,stack,1));
    REQUIRE(!direct_start(path,base,call,std::span{stack}.first(4),1));
    REQUIRE(!direct_start(path,base,call,stack,0) && !direct_start(path,base,call,stack,2));
    std::swap(stack[3],stack[4]);
    REQUIRE(!direct_start(path,base,call,stack,1));
    std::array<uint8_t,0x1100> bytes{};
    const auto read = [&](uintptr_t p,void* dst,size_t n) {
        if (p < base || n > bytes.size() || p-base > bytes.size()-n) { return false; }
        std::memcpy(dst,bytes.data()+(p-base),n);
        return true;
    };
    const auto put = [&](unsigned r,std::initializer_list<uint8_t> value) {
        std::copy(value.begin(),value.end(),bytes.begin()+r);
    };
    const auto rel = [&](int field,int target) {
        const int32_t d = target-field-4;
        std::memcpy(bytes.data()+field,&d,4);
    };
    Sites s{};
    const Review<decltype(read)> check{base,image,read,s};
    REQUIRE(!check.dispatch() && !check.player() && !check.geometry() && !check.exposure() &&
        !check.driver() && !check.viewport() && !check.texture());
    const auto code = [&](uintptr_t p,auto& dst) { return check.code(p,dst); };
    put(0x400+0x2e,{0x48,0x89,0x7c,0x24,0x30,0x48,0x8b,0xc8,0xe8});
    put(0x600+0x61,{0x48,0x39,0x9f,0xb8,0,0,0,0x74,0x62,0x48,0x8b,0x4f,0x20});
    put(0x900+0xa,{0x8b,0x42,0x38,0x48,0x8b,0xf9,0x33,0xc9,0x48,0x8b,0xda,0x80,0x4f,0xd,3,0x89,0x47,0x18});
    REQUIRE(s.collect(0x42e,0x132,code) && s.create==0x400);
    auto duplicate = s;
    REQUIRE(!duplicate.collect(0x42e,0x132,code));
    REQUIRE(s.collect(0x600,0x219,code) && s.texture==0x600);
    REQUIRE(s.collect(0x900,0x73,code) && s.rhi==0x900);
    s.common.native = 0xb00;
    put(0x40f,{0xb9,0x48,2,0,0,0x49,0x8b,0xe8,0x48,0x8b,0xda,0xe8});
    rel(0x437,0x900);
    put(0x43b,{0x48,0x8d,0x7e,0x60});
    put(0x470,{0x48,0x8d,0xd});
    rel(0x473,0x1000);
    put(0x510,{0x48,0x89,0xe,0x48,0x8d,0xd});
    put(0x622,{0x48,0x8d,5});
    rel(0x625,0x1000);
    put(0x629,{0x48,0x89,1,0x48,0x8d,5});
    put(0x92a,{0x48,0x8d,0x4f,0x20,0x48,0x89,7,0xc6,0x47,0xc,0x16});
    put(0xb8f,{0x48,0x8b,0xc7,0x48,0x83,0xc4,0x20,0x5f,0xc3});
    put(0xc00,{0x48,0x8d,0x41,0x20,0xc3});
    for (const unsigned dtor : {0xd00u,0xe00u}) {
        put(dtor+0xf,{0xe8});
        rel(dtor+0x10,0x600);
        put(dtor+0x19,{0xba,0x48,2,0,0,0x48,0x8b,0xcf,0xe8});
        const uintptr_t slots[]{base+dtor,base+0xc00,base+0xc10,base+0xc20,base+0xb00};
        std::memcpy(bytes.data()+(dtor==0xd00 ? 0x1000 : 0x1040),slots,sizeof(slots));
    }
    bytes[0xe1a]=0x58;
    REQUIRE(check.texture()==0x1000);
    rel(0x473,0x1040);
    REQUIRE(!check.texture()); // Different tables, same native getter.
    rel(0x625,0x1040);
    REQUIRE(!check.texture()); // Both point at the back-buffer wrapper.
    rel(0x473,0x1000);
    rel(0x625,0x1000);
    for (unsigned r : {0x410,0x437,0x510,0x92d,0xb91,0xc03,0xd10,0xd1a,0x1020}) {
        bytes[r]^=1;
        REQUIRE(!check.texture());
        bytes[r]^=1;
    }
    std::array<uintptr_t,2> slots{};
    REQUIRE(!check.methods(0x1001,0,slots) && !check.methods(0xff0,0,slots) &&
        !check.methods(0x10f8,0,slots) && !check.methods(0x1000,1,slots));
    REQUIRE(check.texture()==0x1000);
}

void spotlight52_contracts() {
    using namespace shadow52;
    const Value original{0x20000,0x30000,0x40000,0x160,-1};
    Value current = original;
    Lease lease;
    unsigned reads{},writes{};
    bool accessible = true;
    auto read = [&]() -> std::optional<Value> {
        ++reads;
        return accessible ? std::optional{current} : std::nullopt;
    };
    auto set = [&](const Value& expected,int value) {
        REQUIRE(expected == current && expected.flags == original.flags);
        ++writes;
        current.value = value;
        return true;
    };
    REQUIRE(lease.tick(false,read,set)==Status::idle && !reads);
    REQUIRE(lease.tick(true,read,set)==Status::limited && current.value==0);
    const auto once = reads;
    for (int i=0;i<500;++i) { lease.tick(true,read,set); }
    REQUIRE(reads==once && writes==1);
    REQUIRE(lease.tick(false,read,set)==Status::restored && current==original && writes==2);
    for (const auto flags : {0u,0x64u,0x68u,0x01000160u,0x0a000160u}) {
        current.flags = flags;
        REQUIRE(lease.tick(true,read,set)==Status::declined);
        REQUIRE(lease.tick(false,read,set)==Status::idle);
    }
    current = original;
    for (const int n : {0,1,2}) {
        current.value = n;
        REQUIRE(lease.tick(true,read,set)==Status::declined);
        REQUIRE(lease.tick(false,read,set)==Status::idle);
    }
    REQUIRE(writes==2);
    for (int field=0;field<5;++field) {
        current = original;
        REQUIRE(lease.tick(true,read,set)==Status::limited);
        switch(field) {
        case 0: current.object += 8; break;
        case 1: current.table += 8; break;
        case 2: current.backing += 8; break;
        case 3: current.flags |= 0x09000000; break;
        case 4: current.value = 2; break;
        }
        const auto before = writes;
        REQUIRE(lease.tick(false,read,set)==Status::external && writes==before);
    }
    current = original;
    REQUIRE(lease.tick(true,read,set)==Status::limited);
    accessible = false;
    REQUIRE(lease.tick(false,read,set)==Status::pending);
    accessible = true;
    REQUIRE(lease.tick(false,read,set)==Status::restored && current==original);
    REQUIRE(lease.tick(true,read,set)==Status::limited);
    accessible = false;
    const auto before = reads;
    for (int i=0;i<100;++i) { lease.tick(false,read,set); }
    REQUIRE(reads-before==3 && lease.owned && lease.status==Status::pending);
}

void indexed52_contracts() {
    using namespace indexed;
    using linked_detail::field;
    using linked_detail::assign;
    for (unsigned minor=0;minor<=8;++minor) {
        const auto r = indexed::requirements(minor);
        REQUIRE(r.needs_cull_pair() == (minor <= 5));
        REQUIRE(r.paired_exposure() == (minor <= 5));
        REQUIRE(r.all_views == (minor >= 4 && minor <= 7));
        REQUIRE(r.depth_target == (minor >= 5 && minor <= 7));
        REQUIRE((r.builder == indexed::Construction::after_extensions) == (minor >= 1 && minor <= 5));
        REQUIRE((r.builder == indexed::Construction::around_extensions) == (minor == 6 || minor == 7));
        REQUIRE((r.present == indexed::Handoff::scalar_srv) == (minor >= 1 && minor <= 5));
        REQUIRE((r.present == indexed::Handoff::resolve) == (minor == 0));
        REQUIRE((r.present == indexed::Handoff::tracked_srv) == (minor == 6 || minor == 7));
        if (minor <= 6 && minor != 2) {
            REQUIRE(version_blocker(5,minor,1) == std::string_view(indexed::missing_layout(minor)));
        }
    }
    indexed::CullSequence sequence{};
    REQUIRE(sequence.consume(1,1,1,false,1,1,1,1)==-1);
    REQUIRE(sequence.consume(1,1,0,false,1,1,1,1)==-1);
    REQUIRE(sequence.consume(1,1,2,false,1,1,1,0)==-1);
    REQUIRE(sequence.queries==0);
    {
        // Exercise exactly the field edits made between the two GT callbacks.
        // Even a rejected builder result must leave the owning Context intact.
        alignas(16) std::array<std::byte,0x128> wide{}, focus{};
        alignas(16) std::array<std::array<std::byte,0x13b0>,4> bytes{};
        const auto source = reinterpret_cast<uintptr_t>(wide.data());
        const auto second = reinterpret_cast<uintptr_t>(focus.data());
        std::array<uintptr_t,4> original{}, pointers{};
        const linked52::Flags flags{0,1,0,1,0,0,0,1,0,0};
        REQUIRE(flags.accepts(false,false,false) && !flags.accepts(false,true,false));
        for (int i=0;i<10;++i) {
            auto invalid = flags;
            reinterpret_cast<std::byte*>(&invalid)[i] ^= std::byte{1};
            REQUIRE(!invalid.accepts(false,false,false));
        }
        assign(source+16,int32_t{4});
        assign(source+0x88,flags);
        focus = wide;
        for (int i=0;i<4;++i) {
            original[i] = reinterpret_cast<uintptr_t>(bytes[i].data());
            assign(original[i]+0x10,source);
            assign(original[i]+0x18,uintptr_t(100+i));
            assign(original[i]+0x13a0,ViewIdentity{1+(i&1),i,i&~1});
        }
        const auto before = bytes;
        const auto saved = wide;
        {
            linked52::PairScope scope{source,second,reinterpret_cast<uintptr_t>(pointers.data()),original};
            REQUIRE(field<int>(source+16)==2 && field<int>(second+16)==2);
            REQUIRE(field<linked52::Flags>(source+0x88).accepts(true,false,false));
            REQUIRE(field<linked52::Flags>(second+0x88).accepts(true,true,false));
            REQUIRE(!field<linked52::Flags>(second+0x88).accepts(true,true,true));
            for (int i=0;i<4;++i) {
                if (i>=2) { REQUIRE(pointers[i-2]==original[i]); }
                REQUIRE(field<uintptr_t>(original[i]+0x10)==(i<2 ? source : second));
                REQUIRE(field<uintptr_t>(original[i]+0x18)==uintptr_t(100+i));
                REQUIRE(field<ViewIdentity>(original[i]+0x13a0).matches(i&1));
            }
        }
        REQUIRE(wide==saved && bytes==before);
    }
    constexpr uintptr_t base = 0x10000;
    constexpr EngineAdapter::IndexedSites sites{0x80,0xc0,0x100,0x140,0x180,0x1a0,0x1c0};
    EngineAdapter layout{.image=Image::shipping52,.indexed_sites=sites};
    REQUIRE(layout.allocation_slate() && !layout.legacy_passes());
    Views cull{};
    cull[0].fov = {-1.f,0.5f,0.7f,-0.9f};
    cull[1].fov = {-0.5f,1.f,0.8f,-0.7f};
    cull[2].fov = cull[3].fov = {-0.4f,0.4f,0.4f,-0.4f};
    const auto combined = culling_fov(cull);
    REQUIRE(combined.angleLeft == -1.f && combined.angleRight == 1.f &&
            combined.angleUp == 0.8f && combined.angleDown == -0.9f);
    for (int i = 0; i < 4; ++i) {
        auto identity = ViewIdentity{1+(i&1),i,i & ~1};
        REQUIRE(identity.matches(i) && !identity.matches(i^1));
        identity.primary ^= 2;
        REQUIRE(!identity.matches(i));
        identity.primary ^= 2;
        identity.pass = 3-identity.pass;
        REQUIRE(!identity.matches(i));
    }
    for (unsigned aa = 0; aa <= 4; ++aa) {
        for (unsigned method = 0; method <= 2; ++method) {
            const Resolve test{aa,method};
            REQUIRE(test.spatial() == (aa <= 1 && method == 0));
            REQUIRE(test.matches(0) == test.spatial());
            REQUIRE(test.matches(2) == (aa == 2 && method == 0));
            REQUIRE(test.matches(4) == (aa == 4 && method == 1));
            REQUIRE(!test.matches(3));
        }
    }
    Draw draw{.adapter=&layout};
    draw.trial = draw.counted = true;
    draw.image_base = base;
    const auto offset = base+sites.cull_offset_return, projection_site = base+sites.cull_projection_return;
    REQUIRE(draw.culling_eye(-1,offset,false) == -1);
    for (int view = 0; view < 4; ++view) {
        REQUIRE(draw.claim(draw.rects,view) && draw.claim(draw.offsets,view) &&
                draw.claim(draw.projections,view) && draw.claim(draw.passes,view));
        REQUIRE(draw.culling_eye(-1,offset+1,false) == -1);
        REQUIRE(draw.culling_eye(-1,projection_site,true) == -1);
        REQUIRE(draw.culling_eye(view,offset,false) == -1);
        REQUIRE(draw.culling_eye(-1,offset,false) == view%2);
        REQUIRE(draw.culling_eye(-1,offset,false) == -1 && !draw.complete());
        REQUIRE(draw.culling_eye(-1,projection_site,true) == view%2);
    }
    REQUIRE(draw.complete() && draw.culling_eye(-1,offset,false) == -1);
    REQUIRE(!draw.claim(draw.offsets,0) && !draw.complete());
    Draw other{.adapter=&layout};
    other.trial = other.counted = true;
    other.image_base = base;
    other.rects = other.passes = other.offsets = other.projections = 1;
    layout.image = Image::shipping57;
    REQUIRE(!layout.allocation_slate() && layout.loading_slate());
    REQUIRE(other.culling_eye(-1,offset,false) == -1);
    REQUIRE(!layout.indexed_pairs() && !layout.pair_layout().resolve);
    layout.image = Image::shipping52;
    REQUIRE(layout.indexed_pairs() && layout.pair_layout().resolve == 0x23e0);
    auto next = layout;
    next.image = Image::shipping532;
    REQUIRE(next.indexed_pairs() && next.allocation_slate() && !next.legacy_passes());
    REQUIRE(!next.loading_slate() && !layout.loading_slate());
    for (auto image : {Image::shipping542, Image::shipping544}) {
        auto allocation_load = next;
        allocation_load.image = image;
        const auto pair = allocation_load.pair_layout();
        REQUIRE(pair.init_slot == 0x2e0 && pair.secondary_fraction == 0xf0 && pair.resolve == 0x2530);
        REQUIRE(allocation_load.loading_slate() && allocation_load.allocation_slate() &&
            allocation_load.direct_bootstrap() && allocation_load.deferred_settings() && allocation_load.indexed_all_views());
    }
    REQUIRE(next.pair_layout().resolve == 0x24f0 && !next.local_view_return_rva);
    other.adapter = &next;
    REQUIRE(other.culling_eye(-1,offset,false) == 0 && !other.complete());
    REQUIRE(other.culling_eye(-1,projection_site,true) == 0);
    for (int i = 1; i < 4; ++i) {
        REQUIRE(other.claim(other.rects,i) && other.claim(other.offsets,i) &&
                other.claim(other.projections,i) && other.claim(other.passes,i));
        REQUIRE(other.culling_eye(-1,offset,false) == (i & 1) && !other.complete());
        REQUIRE(other.culling_eye(-1,projection_site,true) == (i & 1));
    }
    REQUIRE(other.complete() && other.culling_eye(-1,projection_site,true) == -1);
    std::array<uint8_t,0x1000> data{};
    const auto put = [&](uintptr_t p, auto value) { std::memcpy(data.data()+p,&value,sizeof(value)); };
    const auto read = [&](uintptr_t p, auto& dst) {
        if (p < base || p-base > data.size()-sizeof(dst)) { return false; }
        std::memcpy(&dst,data.data()+p-base,sizeof(dst));
        return true;
    };
    REQUIRE(preview_setting_blocker(PreviewSetting::screen_percentage,70) != nullptr);
    const auto spatial = [&] { return fixed_output(layout,base,base+0x200,base+0x400,read); };
    put(0x2c8,1.f);
    FixedDriver driver{base+sites.percentage_table,base+0x200,1.f,1.f};
    put(0x400,driver);
    REQUIRE(spatial());
    const auto next_spatial = [&] { return fixed_output(next,base,base+0x200,base+0x400,read); };
    REQUIRE(!next_spatial());
    put(0x2e0,1.f);
    REQUIRE(next_spatial());
    put(0x2c8,0.9f);
    REQUIRE(!spatial() && next_spatial());
    put(0x2e0,0.9f);
    REQUIRE(!next_spatial());
    put(0x2c8,1.f);
    put(0x414,0.7f);
    REQUIRE(!spatial());
    put(0x414,1.f);
    put(0x410,0.7f);
    REQUIRE(!spatial());
    put(0x410,1.f);
    REQUIRE(spatial());
    put(0x408,base+0x208);
    REQUIRE(!spatial());
    for (float invalid : {0.f,0.69f,0.7f,0.875f,0.999f,1.01f,NAN}) {
        driver.upper = driver.fraction = invalid;
        put(0x400,driver);
        REQUIRE(!spatial());
    }
    driver.upper = driver.fraction = 1.f;
    driver.table += 8;
    put(0x400,driver);
    REQUIRE(!spatial());
    put(0x200,base+0x300);
    put(0x300+0x2d8,base+sites.init);
    put(0x300+0x2e0,base+sites.calc);
    REQUIRE(player(layout,base,base+0x200,read));
    put(0x300+0x2e0,base+sites.calc+1);
    REQUIRE(!player(layout,base,base+0x200,read));
    put(0x300+0x2e0,base+sites.calc);
    put(0x300+0x2d8,base+sites.init-1);
    REQUIRE(!player(layout,base,base+0x200,read));
    REQUIRE(!player(next,base,base+0x200,read));
    put(0x300+0x2e0,base+sites.init);
    put(0x300+0x2e8,base+sites.calc);
    REQUIRE(player(next,base,base+0x200,read) && !player(layout,base,base+0x200,read));
    put(0x300+0x2e8,base+sites.calc+8);
    REQUIRE(!player(next,base,base+0x200,read));
    put(0x300+0x2e8,base+sites.calc);
    put(0x300+0x2e0,base+sites.init+8);
    REQUIRE(!player(next,base,base+0x200,read));
    const LocalStates prior{base+0x600,2,4};
    for (unsigned i = 0; i < 4; ++i) {
        const auto expected = base+0xa00+8*i;
        put(0x600+0x38*i+8,expected);
        REQUIRE(history(prior,i,expected,read));
        REQUIRE(!history(prior,i,expected+8,read));
    }
    REQUIRE(!history(prior,4,base,read));
    REQUIRE(!history({UINTPTR_MAX-7,2,4},0,base,read));

    put(0x120,base+sites.texture_getter);
    put(0x7b8,base+0x800);
    put(0x820,base+0x900);
    const auto active = [&] { return scene(layout,base,base+0x700,base+0x100,base+0x900,read); };
    for (uint32_t access : {0u,0x10u,0x20u,0x30u,0x31u,0x70u,0xffffffffu}) {
        put(0x718,access);
        REQUIRE(active() == (access == 0x30));
        REQUIRE(scene(next,base,base+0x700,base+0x100,base+0x900,read) == (access == 0x30));
    }
    put(0x718,0x30u);
    REQUIRE(!scene(layout,base,base+0x700,base+0x108,base+0x900,read));
    REQUIRE(!scene(layout,base,base+0x700,base+0x100,base+0x908,read));
    put(0x120,base+sites.texture_getter+8);
    REQUIRE(!active());
    put(0x120,base+sites.texture_getter);
    put(0x7b8,UINTPTR_MAX-7);
    REQUIRE(!active());
    put(0x7b8,base+0x1000);
    REQUIRE(!active());
    shipping52::Sites found{};
    constexpr uint8_t origin[]{0x44,0x0f,0x11,0x9b,0x18,7,0,0};
    std::memcpy(data.data()+0x93d,origin,sizeof(origin));
    REQUIRE(found.collect(base,0x1229,read) && found.origin == base);
    REQUIRE(!found.collect(base,0x1229,read)); // ambiguous unwind anchors must not select either
    REQUIRE(!shipping52::constructor(base,read) && !shipping532::constructor(base,read));
    REQUIRE(!shipping532::constructor(UINTPTR_MAX,read));
}

void startup() {
    indexed52_contracts();
    spotlight52_contracts();
    submission52_contracts();
    shipping532_contracts();
    renderer_contracts();
    for (unsigned major = 4; major <= 6; ++major) {
        for (unsigned minor = major == 4 ? 8 : 0; minor <= (major == 4 ? 27 : major == 5 ? 9 : 0); ++minor) {
            for (unsigned patch = 0; patch <= 5; ++patch) {
                const auto* blocked = version_blocker(major, minor, patch);
                const bool legacy = major == 4 && minor == 27 && patch == 2;
                for (const auto image : {Image::unknown, Image::shipping427, Image::shipping52, Image::shipping532, Image::shipping542, Image::shipping544, Image::shipping57, Image::development58,
                                         Image::development59, Image::shipping59}) {
                    const bool exact = (legacy && image == Image::shipping427) || (major == 5 &&
                        ((minor == 2 && patch <= 1 && image == Image::shipping52) ||
                         (minor == 3 && patch == 2 && image == Image::shipping532) ||
                         (minor == 4 && patch == 2 && image == Image::shipping542) ||
                         (minor == 4 && patch == 4 && image == Image::shipping544) ||
                         (minor == 7 && patch <= 4 && image == Image::shipping57) ||
                         (minor == 8 && patch == 4 && image == Image::development58) ||
                        (minor == 9 && patch == 0 && (image == Image::development59 || image == Image::shipping59))));
                    REQUIRE(version_matches(image, major, minor, patch) == exact);
                }
                REQUIRE((!blocked) == (legacy || major == 5 && ((minor == 2 && patch <= 1) || (minor == 3 && patch == 2) ||
                    (minor == 4 && (patch == 2 || patch == 4)) || (minor == 7 && patch <= 4) ||
                    (minor == 8 && patch == 4) || (minor == 9 && patch == 0))));
                auto request = good_start;
                request.known_adapter = false; // Even a matching semver cannot authorize a custom image.
                REQUIRE(preflight(request) == Route::existing_renderer);
            }
        }
    }
    REQUIRE(version_blocker(0,0,0) && version_blocker(4,7,0) && version_blocker(5,10,0));
    REQUIRE(version_blocker(4,26,1) != std::string_view(version_blocker(4,26,2)));
    REQUIRE(preflight({}) == Route::existing_renderer);
    REQUIRE(preflight(good_start) == Route::quad_trial);
    for (auto id : {-1,0,1,2,3,4,5,6,7,8,9,99,INT32_MAX}) {
        auto s=good_start;
        s.raw_method=id;
        s.opt_in=false;
        REQUIRE(preflight(s)==Route::existing_renderer);
        s.opt_in=true;
        REQUIRE((preflight(s)==Route::quad_trial)==(id==0));
    }
    for (auto field : {&Start::opt_in, &Start::fresh_start, &Start::openxr, &Start::d3d12,
                       &Start::conflict, &Start::known_adapter, &Start::verified_layer,
                       &Start::quad_extension, &Start::quad_config, &Start::verified_count_pass_history_path}) {
        auto s=good_start;
        s.*field=!(s.*field);
        REQUIRE(preflight(s)==Route::existing_renderer);
    }
    for (unsigned n=0;n<=8;n++) {
        auto s=good_start;
        s.view_count=n;
        REQUIRE((preflight(s)==Route::quad_trial)==(n==4));
    }
    for (auto value : {Instancing::enabled, Instancing::unknown}) {
        auto s=good_start;
        s.instancing=value;
        REQUIRE(preflight(s)==Route::existing_renderer);
    }
}

constexpr Packet expected{
    {1,2,3,4,5,6,11,12345678}, 7680,3552,
    {{ {11,101,201,{0,0,768,710}}, {12,102,202,{768,0,768,710}},
       {13,101,203,{0,710,1344,1244}}, {14,102,204,{1344,710,1344,1244}} }}
};
constexpr Receipt receipt_ok{
    .key=expected.key, .width=expected.width, .height=expected.height,
    .quad_begun=true, .should_render=true, .located_four=true,
    .flags_valid=true, .exposure_valid=true, .stable_generation=true,
    .recorded=true, .queue_ordered=true, .storage_retained=true, .released=true
};
static_assert(std::is_trivially_copyable_v<Packet>);

constexpr Observed observe(const Packet& p, int skip=-1) {
    Observed obs{};
    for (int i : {2,3,0,1}) {
        if (i!=skip) obs.observe(p,p.key,i,p.expected[static_cast<unsigned>(i)]);
    }
    return obs;
}

bool take(const Packet& p, const Observed& v, const Receipt& r) {
    bool consumed=false;
    const bool ok=take_projection(p,v,r,consumed);
    REQUIRE(consumed);
    REQUIRE(!take_projection(expected,observe(expected),receipt_ok,consumed));
    return ok;
}

void frames() {
    const auto complete=observe(expected);
    REQUIRE(take(expected,complete,receipt_ok));
    for (auto field : {&Key::session,&Key::mode,&Key::owner,&Key::family,&Key::resource,
                       &Key::image_ticket,&Key::sequence}) {
        auto r=receipt_ok;
        ++(r.key.*field);
        REQUIRE(!take(expected,complete,r));
        auto p=expected;
        p.key.*field=0;
        r.key=p.key;
        REQUIRE(!take(p,observe(p),r));
    }
    auto r=receipt_ok;
    r.key.display_time+=1;
    REQUIRE(!take(expected,complete,r));
    r=receipt_ok;
    --r.width;
    REQUIRE(!take(expected,complete,r));
    r=receipt_ok;
    ++r.height;
    REQUIRE(!take(expected,complete,r));
    for (auto field : {&Receipt::quad_begun, &Receipt::should_render, &Receipt::located_four,
                       &Receipt::flags_valid, &Receipt::exposure_valid, &Receipt::stable_generation,
                       &Receipt::recorded, &Receipt::queue_ordered, &Receipt::storage_retained, &Receipt::released}) {
        auto missing=receipt_ok;
        missing.*field=false;
        REQUIRE(!take(expected,complete,missing));
    }
    for (int i=0;i<4;++i) {
        REQUIRE(!take(expected,observe(expected,i),receipt_ok));
        const auto index=static_cast<unsigned>(i);
        auto duplicate=complete;
        duplicate.observe(expected,expected.key,i,expected.expected[index]);
        REQUIRE(!take(expected,duplicate,receipt_ok));
        auto mismatch=observe(expected,i);
        auto slot=expected.expected[index];
        slot.rect={0,0,3840,3552};
        mismatch.observe(expected,expected.key,i,slot);
        REQUIRE(!take(expected,mismatch,receipt_ok));
        for (auto field : {&Slot::history,&Slot::projection,&Slot::pose}) {
            mismatch=observe(expected,i);
            slot=expected.expected[index];
            ++(slot.*field);
            mismatch.observe(expected,expected.key,i,slot);
            REQUIRE(!take(expected,mismatch,receipt_ok));
        }
    }
    for(int i : {-1,4,5,8,INT32_MAX}) {
        auto extra=complete;
        extra.observe(expected,expected.key,i,expected.expected[0]);
        REQUIRE(!take(expected,extra,receipt_ok));
    }
    auto stale=expected.key;
    --stale.sequence;
    auto wrong=observe(expected,0);
    wrong.observe(expected,stale,0,expected.expected[0]);
    REQUIRE(!take(expected,wrong,receipt_ok));

    auto p=expected;
    p.expected[2].history=p.expected[0].history;
    REQUIRE(!take(p,observe(p),receipt_ok));
    p=expected;
    p.expected[2].pose=p.expected[1].pose;
    REQUIRE(!take(p,observe(p),receipt_ok));
    p=expected;
    p.expected[1].history=0;
    REQUIRE(!take(p,observe(p),receipt_ok));
    for (auto rect : {Rect{0,0,0,1},Rect{0,0,1,0},Rect{1,0,768,710},Rect{7300,4,768,710},
                      Rect{0,3552,2,1},Rect{0,0,UINT32_MAX,2},Rect{UINT32_MAX,0,2,2}}) {
        p=expected;
        p.expected[0].rect=rect;
        REQUIRE(!take(p,observe(p),receipt_ok));
    }
}
}

namespace {
template<typename T> T handle(uintptr_t value) { return reinterpret_cast<T>(value); }

void media_layers() {
    REQUIRE(media_session(1,1,true,true,false));
    REQUIRE(!media_session(0,0,true,true,false));
    REQUIRE(!media_session(1,2,true,true,false));
    REQUIRE(!media_session(1,1,false,true,false));
    REQUIRE(!media_session(1,1,true,false,false));
    REQUIRE(!media_session(1,1,true,true,true));
    const auto base = [](auto& layer) { return reinterpret_cast<XrCompositionLayerBaseHeader*>(&layer); };
    XrCompositionLayerProjection scene{XR_TYPE_COMPOSITION_LAYER_PROJECTION};
    XrCompositionLayerQuad film{XR_TYPE_COMPOSITION_LAYER_QUAD}, framework{XR_TYPE_COMPOSITION_LAYER_QUAD};
    XrCompositionLayerCylinderKHR ui{XR_TYPE_COMPOSITION_LAYER_CYLINDER_KHR};
    const auto reserved = film.subImage.swapchain = handle<XrSwapchain>(3);
    framework.subImage.swapchain = handle<XrSwapchain>(4);
    ui.subImage.swapchain = handle<XrSwapchain>(5);
    auto duplicate = ui;
    duplicate.subImage.swapchain = reserved;
    std::array extras{base(film),base(scene),base(duplicate),base(ui),base(framework)};
    std::vector<XrCompositionLayerBaseHeader*> layers;
    compose(layers,extras,&scene,reserved,&film);
    REQUIRE(layers.size()==3 && layers[0]==base(film) && layers[1]==base(ui) && layers[2]==base(framework));
    compose(layers,extras,nullptr,reserved,&film);
    REQUIRE(layers.size()==3 && layers[0]==base(film));
    compose(layers,extras,&scene,reserved,nullptr);
    REQUIRE(layers.size()==3 && layers[0]==base(scene) && layers[1]==base(ui) && layers[2]==base(framework));
    compose(layers,extras,nullptr,reserved,&framework);
    REQUIRE(layers.empty());
    compose(layers,extras,nullptr,reserved,nullptr);
    REQUIRE(layers.empty());
    // A rejected movie cannot displace a valid scene. UI and ImGui keep
    // their original order even when an extra is null or duplicates the film.
    std::array<XrCompositionLayerBaseHeader*,4> pause{nullptr,base(ui),base(film),base(framework)};
    compose(layers,pause,&scene,reserved,&framework);
    REQUIRE(layers.size()==3 && layers[0]==base(scene) && layers[1]==base(ui) && layers[2]==base(framework));
    compose(layers,pause,nullptr,reserved,&film);
    REQUIRE(layers.size()==3 && layers[0]==base(film) && layers[1]==base(ui) && layers[2]==base(framework));
    compose(layers,{},&scene,XR_NULL_HANDLE,&film);
    REQUIRE(layers.size()==1 && layers[0]==base(scene));
}
struct Fake {
    unsigned count{4}, returned{4}, begins{}, locates{};
    bool supported{true}, bad_dimensions{}, bad_flags{}, fail_stage{};
    XrResult first{XR_SUCCESS};
    XrViewConfigurationType last{};
    unsigned dimension_calls{}, shrink{};
} mock;

XrResult XRAPI_CALL configs(XrInstance, XrSystemId, uint32_t capacity, uint32_t* count, XrViewConfigurationType* types) {
    *count = 1;
    if (capacity) { types[0] = mock.supported ? configuration : XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO; }
    return XR_SUCCESS;
}
XrResult XRAPI_CALL sizes(XrInstance, XrSystemId, XrViewConfigurationType type, uint32_t capacity,
                          uint32_t* count, XrViewConfigurationView* data) {
    REQUIRE(type == configuration);
    ++mock.dimension_calls;
    *count = capacity ? mock.returned : mock.count;
    for (uint32_t i=0; i<capacity; ++i) {
        REQUIRE(data[i].type == XR_TYPE_VIEW_CONFIGURATION_VIEW);
        data[i].recommendedImageRectWidth = 1024+i*8-mock.shrink;
        data[i].recommendedImageRectHeight = 992+i*16;
        data[i].maxImageRectWidth = data[i].maxImageRectHeight = mock.bad_dimensions ? 256 : 2048;
        data[i].recommendedSwapchainSampleCount = data[i].maxSwapchainSampleCount = 1;
    }
    return XR_SUCCESS;
}
XrResult XRAPI_CALL begin_mock(XrSession, const XrSessionBeginInfo* info) {
    mock.last = info->primaryViewConfigurationType;
    return ++mock.begins == 1 ? mock.first : XR_SUCCESS;
}
XrResult XRAPI_CALL locate_mock(XrSession, const XrViewLocateInfo* info, XrViewState* state,
                               uint32_t capacity, uint32_t* count, XrView* views) {
    REQUIRE(capacity == 4 && info->viewConfigurationType == configuration);
    REQUIRE(info->displayTime == expected.key.display_time && state->type == XR_TYPE_VIEW_STATE);
    REQUIRE(info->space == handle<XrSpace>(1+mock.locates++%2));
    if (mock.fail_stage && info->space == handle<XrSpace>(2)) { return XR_ERROR_TIME_INVALID; }
    *count = mock.returned;
    state->viewStateFlags = XR_VIEW_STATE_ORIENTATION_VALID_BIT |
        (mock.bad_flags ? 0 : XR_VIEW_STATE_POSITION_VALID_BIT);
    for (uint32_t i=0; i<4; ++i) {
        REQUIRE(views[i].type == XR_TYPE_VIEW);
        views[i].pose.orientation.w = 1;
        views[i].pose.position.x = (i&1) ? 0.032f : -0.032f;
        views[i].fov = i < 2 ? XrFovf{-.9f,.8f,.7f,-.8f} : XrFovf{-.2f,.3f,.2f,-.3f};
    }
    return XR_SUCCESS;
}

void baseball_alignment() {
    mock = {};
    const Runtime api{configs, sizes, begin_mock, locate_mock};
    auto cfg = query(api,handle<XrInstance>(1),1);
    REQUIRE(cfg);
    Sample sample{};
    XrViewState a{}, b{};
    REQUIRE(locate(api,handle<XrSession>(1),handle<XrSpace>(1),handle<XrSpace>(2),
                   expected.key.display_time,sample,a,b));
    sample.epoch = expected.key.session;
    sample.frame = 91;
    // Asymmetric simulator wide pair, with offset focus windows.
    constexpr uint32_t w=2560, h=1400;
    for (unsigned i=0; i<4; ++i) {
        auto& c=(*cfg)[i];
        c.recommendedImageRectWidth = i<2 ? 512 : 704;
        c.recommendedImageRectHeight = i<2 ? 560 : 768;
        const float l = i&1 ? -.69813168f : -.94247776f;
        const float r = i&1 ? .94247776f : .69813168f;
        sample.relative[i].fov = sample.stage[i].fov = i<2 ? XrFovf{l,r,.76759577f,-.94719017f}
            : XrFovf{-.48f,.50f,.41f,-.58f};
    }
    const auto raw = pack(*cfg,w,h);
    REQUIRE(raw);
    const auto plan = baseball::make_plan(sample.stage,*raw,*raw,w,h);
    REQUIRE(plan && plan->matches(sample.stage));
    const auto& frame = plan->windows;
    REQUIRE(frame.common.angleRight == sample.stage[1].fov.angleRight);
    REQUIRE(frame.common.angleLeft == sample.stage[0].fov.angleLeft);
    REQUIRE(frame.visible[0].x == 0 && frame.visible[1].x > plan->raster[1].x);
    REQUIRE(frame.visible[1].x+frame.visible[1].w == plan->raster[1].x+plan->raster[1].w);
    REQUIRE(frame.visible[0].w >= 1020 && frame.visible[1].w == frame.visible[0].w);
    // The old 640x560/1280x840 layout placed a second edge at 2x, 1.5y.
    // A normalized marker and an integer texel must have the same local
    // center in *every* view, not just between the two wide views.
    const auto pixel_grid = [](const baseball::Plan& test) {
        const auto base = test.raster[0];
        for (const auto& r : test.raster) {
            REQUIRE(r.w == base.w && r.h == base.h);
            REQUIRE((r.w % 8) == 0 && (r.h % 8) == 0);
            for (auto uv : {.18,.425,.63,.91}) {
                REQUIRE(int(uv*r.w) == int(uv*base.w));
                REQUIRE(int(uv*r.h) == int(uv*base.h));
            }
        }
    };
    pixel_grid(*plan);
    REQUIRE(plan->raster[0].w == w/2 && plan->raster[0].h == 696);
    auto reduced = *raw;
    reduced[2].w /= 2;
    reduced[3].h /= 2;
    auto half = baseball::make_plan(sample.stage,*raw,reduced,w,h);
    REQUIRE(half && half->raster[0].w == 640 && half->raster[0].h == 344);
    pixel_grid(*half);
    const auto odd = baseball::make_plan(sample.stage,*raw,*raw,w+7,h+5);
    REQUIRE(odd && odd->raster[3].inside(w+7,h+5));
    pixel_grid(*odd);
    auto moved = sample.stage;
    moved[2].fov.angleLeft += .1f;
    const auto shifted = baseball::make_plan(moved,*raw,*raw,w,h);
    REQUIRE(shifted && shifted->raster == plan->raster &&
        shifted->windows.visible[2] != frame.visible[2] && !plan->matches(moved));
    // A shared marker at a given ray has to land on that ray through
    // *both* crops. Check corners, the focus seam, and the optical axis.
    const auto& f = frame.common;
    const auto u = [&](double t) { return (t-std::tan(double(f.angleLeft))) /
        (std::tan(double(f.angleRight))-std::tan(double(f.angleLeft))); };
    const auto v = [&](double t) { return (std::tan(double(f.angleUp))-t) /
        (std::tan(double(f.angleUp))-std::tan(double(f.angleDown))); };
    for (unsigned i=0;i<4;++i) {
        const auto r = plan->raster[i], c = frame.visible[i];
        REQUIRE(r.inside(w,h) && c.x>=r.x && c.y>=r.y && c.x+c.w<=r.x+r.w && c.y+c.h<=r.y+r.h);
        for (unsigned j=0;j<i;++j) { REQUIRE(!r.overlaps(plan->raster[j])); }
        const auto& q = sample.stage[i].fov;
        const auto& focus = sample.stage[2+(i&1)].fov;
        const double x0=std::tan(double(q.angleLeft)), x1=std::tan(double(q.angleRight));
        const double y0=std::tan(double(q.angleUp)), y1=std::tan(double(q.angleDown));
        for (auto angle : {q.angleLeft,0.f,q.angleRight,focus.angleLeft,focus.angleRight}) {
            const double t = std::tan(double(angle));
            REQUIRE(std::abs(c.x+c.w*(t-x0)/(x1-x0)-(r.x+r.w*u(t))) <= .501);
        }
        for (auto angle : {q.angleUp,0.f,q.angleDown,focus.angleUp,focus.angleDown}) {
            const double t = std::tan(double(angle));
            REQUIRE(std::abs(c.y+c.h*(t-y0)/(y1-y0)-(r.y+r.h*v(t))) <= .501);
        }
    }
    auto bad = sample.stage;
    bad[1].pose.orientation = bad[3].pose.orientation = {.01f,0,0,.99995f};
    REQUIRE(!baseball::make_plan(bad,*raw,*raw,w,h));
    bad = sample.stage;
    bad[2].fov.angleRight = std::numeric_limits<float>::quiet_NaN();
    REQUIRE(!baseball::make_plan(bad,*raw,*raw,w,h));
    bad = sample.stage;
    bad[3].fov.angleRight = bad[3].fov.angleLeft+.002f;
    REQUIRE(!baseball::make_plan(bad,*raw,*raw,w,h));
    REQUIRE(!baseball::make_plan(sample.stage,*raw,*raw,0,h));

    Journal j;
    j.configure(*cfg);
    j.update(sample);
    Scene s{};
    REQUIRE(j.prepare(sample.epoch,w,h,s) && !s.baseball_windows && s.layout == *raw);
    REQUIRE(baseball::equal(s.render_fov(1),sample.stage[1].fov));
    REQUIRE(j.prepare(sample.epoch,w,h,s,true) && s.baseball_windows && s.layout == plan->raster);
    REQUIRE(j.layout() == frame.visible);
    s.render_scene=99;
    s.target={400,expected.key.resource,0,w,h};
    s.packet=expected;
    s.packet.key.sequence=s.sample.serial;
    s.packet.key.image_ticket=0;
    s.packet.width=w; s.packet.height=h;
    for (unsigned i=0; i<4; ++i) {
        REQUIRE(baseball::equal(s.render_fov(i),frame.common));
        s.packet.expected[i].rect=s.layout[i];
    }
    s.observed=observe(s.packet);
    auto mixed=s;
    mixed.baseball_windows->visible[0]=frame.visible[1];
    REQUIRE(!j.publish(mixed));
    mixed=s;
    mixed.baseball_windows.reset();
    REQUIRE(!j.publish(mixed));
    mixed=s;
    mixed.packet.expected[2].rect=frame.visible[2];
    REQUIRE(!j.publish(mixed));
    mixed=s;
    mixed.sample.stage[2].fov.angleRight+=.01f;
    REQUIRE(!j.publish(mixed));
    REQUIRE(j.publish(s) && j.render(sample.epoch,sample.frame,400,0,99));

    // An old, already rendered frame must not adopt a newer crop.
    auto later=sample;
    ++later.frame; ++later.time;
    REQUIRE(j.resize(w,h,nullptr,{90,85}) == ViewUpdate::applied);
    j.update(later);
    Scene next{};
    REQUIRE(j.prepare(later.epoch,w,h,next,true));
    REQUIRE(next.display_rect(0).w<frame.visible[0].w && next.display_rect(2).h<frame.visible[2].h);
    for (const auto& r : next.layout) { REQUIRE(r.w == next.layout[0].w && r.h == next.layout[0].h); }
    const auto chain=handle<XrSwapchain>(5);
    const auto claim=j.claim(sample.epoch,sample.frame,s.target,sample.time);
    REQUIRE(claim);
    const auto token=j.bind(*claim,chain,1);
    REQUIRE(token);
    auto proof=receipt_ok;
    proof.key=*token; proof.width=w; proof.height=h;
    REQUIRE(j.release(proof,chain,1));
    Projection p;
    DesktopMirror desktop{};
    REQUIRE(j.consume(p,sample.epoch,sample.frame,sample.time,sample.space,chain,true,&desktop));
    for (unsigned i=0;i<4;++i) {
        const auto& rect=p.views[i].subImage.imageRect;
        const auto& c=frame.visible[i];
        REQUIRE(rect.offset.x==int32_t(c.x) && rect.offset.y==int32_t(c.y) &&
                rect.extent.width==int32_t(c.w) && rect.extent.height==int32_t(c.h));
        REQUIRE(baseball::equal(p.views[i].fov,sample.stage[i].fov));
        REQUIRE(p.views[i].pose.position.x==sample.stage[i].pose.position.x);
        if (i<2) {
            const auto eye=desktop.eye(sample.epoch,s.target,i);
            REQUIRE(c==desktop.wide[i] && eye && eye->w+2 == c.w && eye->h+2 == c.h);
            REQUIRE(desktop.focus[i] == Rect{} && !desktop.blend(i,*eye));
        }
    }
    REQUIRE(!j.consume(p,sample.epoch,sample.frame,sample.time,sample.space,chain,true));
    REQUIRE(j.prepare(later.epoch,w,h,next) && !next.baseball_windows);
    REQUIRE(baseball::equal(next.render_fov(2),later.stage[2].fov));
    j.reset();
    REQUIRE(!j.prepare(later.epoch,w,h,next,true));
}

void protocol() {
    const Runtime api{configs, sizes, begin_mock, locate_mock};
    const auto session = handle<XrSession>(1);
    for (auto method : {"", "-1", "3", "4", "5", "8", "00", "0junk", " 0"}) {
        REQUIRE(!selected(method, "true"));
    }
    REQUIRE(!selected("0","false") && selected("0","true"));
    REQUIRE(!planar_blocker(0) && planar_blocker(1) && planar_blocker(-1) && planar_blocker(std::nullopt));
    for (auto s : {PreviewSetting::anti_aliasing, PreviewSetting::instanced_stereo, PreviewSetting::mobile_multiview,
                   PreviewSetting::dynamic_resolution, PreviewSetting::eye_adaptation, PreviewSetting::screen_percentage}) {
        REQUIRE(preview_setting_blocker(s, std::nullopt));
        REQUIRE(preview_setting_blocker(s, 3));
        REQUIRE(!preview_setting_blocker(s, s == PreviewSetting::screen_percentage ? 100 : 0));
    }
    const auto config = [&]() { return query(api, handle<XrInstance>(1), 1); };
    mock.supported = false;
    REQUIRE(!config());
    mock = {};
    for (unsigned n : {0u,2u,3u,5u,UINT32_MAX}) {
        mock.count = n;
        REQUIRE(!config());
        mock.count = 4;
        mock.returned = n;
        REQUIRE(!config());
        mock.returned = 4;
    }
    mock.bad_dimensions = true;
    REQUIRE(!config());
    mock = {};
    const auto cfg = config();
    REQUIRE(cfg && !pack(*cfg,0,64) && !pack(*cfg,UINT32_MAX,1024));
    {
        Journal journal;
        Scene scene;
        Sample located;
        located.epoch = 11;
        journal.configure(*cfg);
        REQUIRE(!journal.prepare(11, 3200, 2400, scene));
        journal.update(located);
        REQUIRE(!journal.prepare(12, 3200, 2400, scene));
        REQUIRE(journal.prepare(11, 3200, 2400, scene));
        const auto first = scene.layout;
        REQUIRE(journal.prepare(11, 3200, 2400, scene) && first == scene.layout);
        REQUIRE(!journal.prepare(11, 0, 0, scene));
        REQUIRE(journal.prepare(11, 1600, 1200, scene) && first != scene.layout);
        auto adjusted = *cfg;
        adjusted[2].recommendedImageRectWidth = 768;
        journal.configure(adjusted);
        REQUIRE(!journal.prepare(11, 3200, 2400, scene));
        journal.update(located);
        REQUIRE(journal.prepare(11, 3200, 2400, scene));
        REQUIRE(scene.layout[2].w == 768 && scene.layout[3].x == 768 && scene.layout[0] == first[0]);
    }
    for (uint32_t w : {1921u,3200u,7680u}) {
        const auto rects = pack(*cfg,w,1711);
        REQUIRE(rects);
        for (unsigned i=0; i<4; ++i) {
            REQUIRE((*rects)[i].inside(w,1711));
            for (unsigned j=0;j<i;++j) { REQUIRE(!(*rects)[i].overlaps((*rects)[j])); }
        }
    }
    XrSessionBeginInfo info{XR_TYPE_SESSION_BEGIN_INFO};
    info.primaryViewConfigurationType = XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;
    Lifecycle lifecycle;
    mock.first = XR_ERROR_VIEW_CONFIGURATION_TYPE_UNSUPPORTED;
    REQUIRE(lifecycle.begin(api,session,info,true) == XR_SUCCESS && !lifecycle.active());
    REQUIRE(mock.begins==2 && mock.last==XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO);
    lifecycle.stop();
    mock = {};
    mock.first = XR_ERROR_SESSION_LOST;
    REQUIRE(lifecycle.begin(api,session,info,true) == XR_ERROR_SESSION_LOST && mock.begins==1);
    mock = {};
    REQUIRE(lifecycle.begin(api,session,info,true) == XR_SUCCESS && lifecycle.active());
    REQUIRE(mock.last==configuration && info.primaryViewConfigurationType == XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO);
    REQUIRE(lifecycle.begin(api,session,info,true) == XR_ERROR_SESSION_RUNNING);
    const auto epoch = lifecycle.epoch();
    lifecycle.stop();
    REQUIRE(!lifecycle.active());
    REQUIRE(lifecycle.begin(api,session,info,true) == XR_SUCCESS && lifecycle.epoch()!=epoch);
    {
        Session q;
        const auto native = [&]() {
            REQUIRE(q.verified_pair.confirm(q.verified_pair.ticket()));
            REQUIRE(q.verified_pair.presented(q.verified_pair.pending()));
        };
        REQUIRE(!q.request_quad(true));
        native();
        const auto old = q.verified_pair.ticket();
        REQUIRE(q.request_quad(true) && q.awaiting_native_check());
        REQUIRE(!q.verified_pair.ready() && !q.verified_pair.confirm(old));
        REQUIRE(!q.verified_pair.presented(old-2));
        q.drain_attempts = 16; // changed CVar; never leave Native
        REQUIRE(q.awaiting_native_check() && q.change.phase() == Change::idle);
        native();
        REQUIRE(!q.awaiting_native_check() && q.change.phase() == Change::idle);
        q.temporal_config.aa = 2;
        REQUIRE(q.request_quad(false) && q.awaiting_native_check());
        REQUIRE(!q.verified_pair.ready());
        REQUIRE(q.verified_pair.confirm(q.verified_pair.ticket()) && q.awaiting_native_check());
        REQUIRE(q.verified_pair.presented(q.verified_pair.pending()) && !q.awaiting_native_check());
        REQUIRE(q.change.leaving(true));
    }
    {
        Session q;
        Input lease{&q.change};
        const auto old_target = q.verified_pair.ticket();
        REQUIRE(q.verified_pair.confirm(old_target) && q.native_controls_available());
        REQUIRE(q.begin_native_resize() && !q.verified_pair.load() && !q.verified_pair.confirm(old_target));
        REQUIRE(q.verified_pair.confirm(q.verified_pair.ticket()));
        REQUIRE(lease && q.lifecycle.begin(api,session,info,true) == XR_SUCCESS);
        REQUIRE(!q.using_linked52());
        q.linked52 = true;
        REQUIRE(q.using_linked52());
        q.suspended.store(true);
        REQUIRE(!q.using_linked52());
        q.suspended.store(false);
        REQUIRE(!q.begin_native_resize() && q.verified_pair.load());
        REQUIRE(!q.lend_native_handle() && !q.borrowed.load());
        q.stop();
        REQUIRE(!q.using_linked52());
        REQUIRE(q.change.request(true) && !q.lend_native_handle() && !q.borrowed.load());
        REQUIRE(!q.begin_native_resize());
        REQUIRE(!q.change.leaving(false));
        q.native_return.arm();
        REQUIRE(!q.begin_native_resize() && !q.lend_native_handle() && !q.borrowed.load());
        q.native_return.rendered(q.native_return.ticket(), 10, 42, 9, true);
        REQUIRE(q.native_return.accept(10, 42, 9));
        REQUIRE(q.begin_native_resize());
        REQUIRE(q.lend_native_handle() && q.borrowed.load());
        q.suspended.store(true);
        REQUIRE(!q.native_controls_available());
        q.suspended.store(false);
        q.change.fail();
        REQUIRE(!q.native_controls_available());
    }

    Sample sample{};
    XrViewState a{}, b{};
    const auto read = [&] {
        mock.locates = 0;
        return locate(api, session, handle<XrSpace>(1), handle<XrSpace>(2), expected.key.display_time,sample,a,b);
    };
    mock.returned = 2;
    REQUIRE(!read());
    mock = {};
    mock.bad_flags = true;
    REQUIRE(!read());
    mock = {};
    mock.fail_stage = true;
    REQUIRE(!read() && !sample.space);
    mock = {};
    REQUIRE(read());
    sample.epoch = expected.key.session;
    sample.serial = expected.key.sequence;
    auto bad = sample.stage;
    bad[2].pose.position.x += 0.002f;
    REQUIRE(!uevr::quadview::valid(bad,b.viewStateFlags));
    bad = sample.stage;
    bad[3].pose.orientation.w = std::numeric_limits<float>::quiet_NaN();
    REQUIRE(!uevr::quadview::valid(bad,b.viewStateFlags));
    const auto& f = sample.stage[3].fov;
    const auto m = projection(f, 0.1);
    REQUIRE(m && std::abs(std::tan(f.angleLeft)*(*m)[0]+(*m)[8]+1) < 0.00001);
    REQUIRE(std::abs(std::tan(f.angleUp)*(*m)[5]+(*m)[9]-1) < 0.00001);
    REQUIRE(!projection({},0.1) && !projection(f,-1));
    Projection out{};
    bool used{};
    const auto emit = [&] { return assemble(out,sample,expected,observe(expected),receipt_ok,handle<XrSwapchain>(1),used); };
    REQUIRE(emit() && out.layer.views == out.views.data() && out.layer.viewCount == 4);
    REQUIRE(out.views[3].subImage.imageRect.offset.x==1344 && out.views[2].fov.angleLeft==-.2f);
    REQUIRE(!emit() && !out.layer.views);
    used = false;
    ++sample.serial;
    REQUIRE(!emit() && used);
    REQUIRE(read() && mock.locates==2 && !sample.serial);
}

void view_changes() {
    using enum ViewUpdate;
    const auto property = [](const char* name) {
        XrExtensionProperties p{XR_TYPE_EXTENSION_PROPERTIES};
        std::snprintf(p.extensionName, sizeof(p.extensionName), "%s", name);
        p.extensionVersion = 1;
        return p;
    };
    const auto quad = property(XR_VARJO_QUAD_VIEWS_EXTENSION_NAME);
    const auto notification = property(view_change_name);
    REQUIRE(!support(std::array{notification}).quad);
    REQUIRE(support(std::array{quad}).quad && !support(std::array{quad}).view_changes);
    REQUIRE(support(std::array{quad,notification}).view_changes);
    REQUIRE(!support(std::array{quad,quad,notification}).quad);
    REQUIRE(!support(std::array{quad,notification,notification}).view_changes);
    auto broken = notification;
    broken.extensionVersion = 2;
    REQUIRE(!support(std::array{quad,broken}).view_changes);
    std::memset(broken.extensionName, 'x', sizeof(broken.extensionName));
    REQUIRE(!support(std::array{quad,broken}).quad);

    const Runtime api{configs, sizes, begin_mock, locate_mock};
    const auto instance = handle<XrInstance>(1);
    const auto event = [](XrSystemId system, XrViewConfigurationType type) {
        const ViewChangeEvent view{view_change_type,nullptr,system,type};
        XrEventDataBuffer buffer{};
        std::memcpy(&buffer, &view, sizeof(view));
        return buffer;
    };
    mock = {};
    const auto cfg = query(api, instance, 9);
    REQUIRE(cfg);
    constexpr uint32_t w = 2048, h = 1600;
    const auto baseline = pack(*cfg, w, h);
    REQUIRE(baseline);
    Journal journal;
    journal.configure(*cfg);
    Sample sample{};
    sample.epoch = 5;
    Scene scene;
    journal.update(sample);
    REQUIRE(journal.prepare(5, w, h, scene) && scene.layout == *baseline);
#if defined(UEVR_QV_CLIENT_PREVIEW)
    REQUIRE(journal.fits(640, 480, 640, 480));
    REQUIRE(!journal.fits(0, 480, 640, 480));
    REQUIRE(!journal.fits(8192, 8192, 8192, 8192));
    REQUIRE(journal.layout() == baseline);
#endif
    REQUIRE(journal.layout() == baseline);
    ViewChanges changes;
    const auto apply = [&] { return changes.apply(journal, api, instance, 9, w, h); };
    const auto notice = event(9,configuration);
    const auto initial_calls = mock.dimension_calls;
    changes.observe(notice, 9);
    REQUIRE(!changes.due() && apply() == none);
    REQUIRE(!changes.request({49,100}) && !changes.request({100,101}));
    REQUIRE(changes.request({75,100}) && !changes.request({90,90}));
    REQUIRE(changes.due() && apply() == applied && !changes.due());
    REQUIRE(journal.layout() == baseline && journal.current(5));
    journal.update(sample);
    const auto reduced = journal.layout();
    REQUIRE(reduced && journal.current(5));
    for (size_t i=0; i<4; ++i) {
        const auto& r = (*reduced)[i];
        REQUIRE(r.inside(w,h) && r.w % 8 == 0 && r.h % 8 == 0);
        REQUIRE(i < 2 ? r.w < (*baseline)[i].w : r.w == (*baseline)[i].w);
        for (size_t j=0; j<i; ++j) { REQUIRE(!r.overlaps((*reduced)[j])); }
    }
    journal.update(sample);
    REQUIRE(changes.request({75,100}) && apply() == unchanged && journal.current(5));
    REQUIRE(changes.request({100,50}) && apply() == applied);
    journal.update(sample);
    const auto focus = journal.layout();
    REQUIRE(focus && (*focus)[0] == (*baseline)[0] && (*focus)[3].w < (*baseline)[3].w);
    REQUIRE(changes.request({}) && apply() == applied);
    journal.update(sample);
    REQUIRE(journal.layout() == baseline);
    REQUIRE(mock.dimension_calls == initial_calls);
    REQUIRE(changes.request({50,50}));
    changes.reset();
    REQUIRE(!changes.due() && changes.applied.load() == ViewScale{});

    // Events must be from the prepared system, for primary quad, and
    // negotiated at instance creation. Coalesce them outside xrPollEvent.
    changes.enabled = true;
    REQUIRE(!changes.request({50,90}));
    changes.observe({}, 9);
    changes.observe(event(9,XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO), 9);
    changes.observe(event(0,configuration), 0);
    changes.observe(notice, 8);
    REQUIRE(!changes.due() && apply() == none);
    changes.observe(notice,9);
    changes.observe(notice,9);
    REQUIRE(changes.due() && mock.dimension_calls == initial_calls);
    mock.shrink = 256;
    REQUIRE(apply() == applied && mock.dimension_calls == initial_calls+2);
    journal.update(sample);
    const auto latest = journal.layout();
    REQUIRE(latest && (*latest)[1].w < (*baseline)[1].w && (*latest)[2].w < (*baseline)[2].w);
    changes.observe(notice,9);
    REQUIRE(!changes.due() && changes.pending.load());
    changes.next_poll = {};
    mock.returned = 3;
    REQUIRE(changes.due() && apply() == invalid && !changes.pending.load() && journal.layout() == latest);
    mock = {};
    auto bad = *cfg;
    ++bad[0].maxImageRectWidth;
    REQUIRE(journal.resize(w,h,&bad) == invalid);
    bad = *cfg;
    bad[3].recommendedSwapchainSampleCount = 0;
    REQUIRE(journal.resize(w,h,&bad) == invalid);
    bad = *cfg;
    bad[1].recommendedImageRectHeight = 2000;
    REQUIRE(journal.resize(w,h,&bad) == no_space && journal.layout() == latest);
    REQUIRE(journal.resize(w+8,h,&*cfg) == invalid && journal.layout() == latest);
    REQUIRE(journal.resize(w,h,&*cfg) == applied);
    journal.update(sample);
    REQUIRE(journal.layout() == baseline);
}

void forecast_cadence() {
    Forecast pacing{};
    XrFrameState wait{XR_TYPE_FRAME_STATE};
    constexpr XrDuration period = 11'111'111;
    wait.shouldRender = XR_TRUE;
    wait.predictedDisplayPeriod = period;
    wait.predictedDisplayTime = 1'000'000'000;
    pacing.waited(1, 763, wait);
    // Full-resolution simulator trace: formerly reset on every interval.
    wait.predictedDisplayTime += 60'666'500;
    pacing.waited(1, 764, wait);
    const PoseStamp pose{1, 765, pacing.predict(1, 765)};
    REQUIRE(pacing.predict(1, 764) == wait.predictedDisplayTime);
    REQUIRE(pacing.predict(1, 767) == wait.predictedDisplayTime);
    wait.predictedDisplayTime += 59'250'200;
    REQUIRE(pose.eligible(1, 765, wait));
    pacing.waited(1, 765, wait);
    REQUIRE(pacing.predict(1, 767) == wait.predictedDisplayTime + 8 * period);
    const PoseStamp stalled{1, 766, pacing.predict(1, 766)};
    const auto step = stalled.time - wait.predictedDisplayTime;
    wait.predictedDisplayTime += 160'495'300;
    REQUIRE(!stalled.eligible(1, 766, wait));
    pacing.waited(1, 766, wait);
    REQUIRE(pacing.predict(1, 767) == wait.predictedDisplayTime + step);
    wait.predictedDisplayTime += 10 * period;
    pacing.waited(1, 767, wait);
    REQUIRE(pacing.predict(1, 768) == wait.predictedDisplayTime + period);

    // Do not import a slow estimate through a pause or a discontinuity.
    for (uint32_t i = 768; i < 787; ++i) {
        wait.predictedDisplayTime += 5 * period;
        pacing.waited(1, i, wait);
        REQUIRE(pacing.predict(1, i + 1) > wait.predictedDisplayTime + 3 * period);
        REQUIRE(pacing.predict(1, i + 2) <= wait.predictedDisplayTime + 8 * period);
    }
    for (uint32_t i = 787; i < 792; ++i) {
        wait.predictedDisplayTime += period;
        pacing.waited(1, i, wait);
    }
    REQUIRE(pacing.predict(1, 792) <= wait.predictedDisplayTime + period + period / 4);
    auto nominal = [&](uint64_t epoch, uint32_t next) {
        wait.predictedDisplayTime += 5 * wait.predictedDisplayPeriod;
        pacing.waited(epoch, next, wait);
        REQUIRE(pacing.predict(epoch, next + 1) == wait.predictedDisplayTime + wait.predictedDisplayPeriod);
    };
    nominal(1, 791); // repeated echo
    nominal(1, 794); // skipped echo
    nominal(2, 795);
    REQUIRE(!pacing.predict(1, 796));
    wait.predictedDisplayPeriod /= 2;
    nominal(2, 796);
    wait.shouldRender = XR_FALSE;
    nominal(2, 797);
    wait.shouldRender = XR_TRUE;
    nominal(2, 798);

    // Actual startup waits: a single 91 ms stall was causing a reset
    // to 11 ms, then rejecting the next valid two-frame lead at ~44 ms.
    wait.predictedDisplayPeriod = period;
    pacing.waited(3, 777, wait);
    wait.predictedDisplayTime += 44'447'200;
    pacing.waited(3, 778, wait);
    wait.predictedDisplayTime += 44'506'200;
    pacing.waited(3, 779, wait);
    wait.predictedDisplayTime += 90'766'700;
    pacing.waited(3, 780, wait);
    const PoseStamp after_stall{3, 782, pacing.predict(3, 782)};
    wait.predictedDisplayTime += 45'445'000 + 43'203'000;
    REQUIRE(after_stall.eligible(3, 782, wait));
    REQUIRE(!after_stall.eligible(3, 781, wait));
}

void temporal_views(Image image, int aa) {
    using namespace uevr::quadview::temporal;
    const bool legacy = image == Image::shipping427;
    const bool newer = image == Image::shipping532;
    const bool all_views = image == Image::shipping542 || image == Image::shipping544;
    EngineAdapter a{};
    a.image=image;
    a.screen_percentage=newer ? 0x110 : 0xf0;
    a.family_offset=0x10;
    a.state_offset=0x18;
    a.pass_offset=newer ? 0x14a0 : 0x13a0;
    a.unconstrained_offset=0x338;
    a.constrained_offset=0x328;
    a.temporal_cut=newer ? 0x1aac : 0x19ac;
    a.temporal_jitter=newer ? 0x1610 : 0x1510;
    a.indexed_sites.percentage_table=0x200;
    if (all_views) {
        a.screen_percentage=0x120;
        a.pass_offset=0x14e0;
        a.unconstrained_offset=shipping54::unconstrained;
        a.constrained_offset=shipping54::unscaled;
        a.temporal_cut=0x1aec;
        a.temporal_jitter=0x1650;
        REQUIRE(a.indexed_all_views() && a.direct_bootstrap() && a.indexed_pairs());
        REQUIRE(a.pair_layout().resolve==0x2530 && a.pair_layout().secondary_fraction==0xf0);
    }
    if (legacy) {
        a.screen_percentage=0xb0;
        a.family_offset=0;
        a.state_offset=8;
        a.pass_offset=0xaf0;
        a.unconstrained_offset=0x268;
        a.constrained_offset=0x258;
        a.temporal_cut=0xd90;
        a.temporal_jitter=0xc18;
        a.indexed_sites={};
        a.legacy_optics=true;
        REQUIRE(!a.temporal_capable());
        a.legacy_percentage_table=0x200;
        REQUIRE(a.temporal_capable());
        REQUIRE(!(temporal::Config{&a,4,0x100000}.supported())); // No TSR on UE4.
    }
    const temporal::Config config{&a,aa,0x100000};
    REQUIRE(a.deferred_settings()==all_views);
    if (all_views) {
        Session q;
        q.settings_pending.store(true);
        REQUIRE(!q.settings_ready() && !q.publish_deferred({},true));
        REQUIRE(!q.publish_deferred({&a,aa,0},false));
        REQUIRE(!q.publish_deferred({&a,3,config.image},true));
        REQUIRE(q.verified_pair.confirm(q.verified_pair.ticket()));
        REQUIRE(q.verified_pair.presented(q.verified_pair.pending()));
        REQUIRE(!q.request_quad(false));
        q.verified_pair.retire();
        REQUIRE(q.publish_deferred(config,true));
        REQUIRE(q.settings_ready() && q.temporal_config.requires_echo());
        REQUIRE(!q.publish_deferred(config,false) && q.shared_exposure);
        REQUIRE(q.temporal_config.aa==aa && !q.request_quad(false));
    }
    alignas(8) std::array<uint8_t,0x140> owner{};
    alignas(8) std::array<std::array<uint8_t,0x2600>,4> views{};
    std::array<uintptr_t,4> ptrs{};
    const uintptr_t family = reinterpret_cast<uintptr_t>(owner.data());
    struct TestDriver {
        indexed::FixedDriver base;
        uint8_t post;
    } saved{{config.image+0x200,family,1.f,1.f},uint8_t(legacy)};
    auto& driver = saved.base;
    const auto set = [](auto& bytes, size_t offset, auto value) {
        REQUIRE(offset+sizeof(value)<=bytes.size());
        std::memcpy(bytes.data()+offset,&value,sizeof(value));
    };
    const size_t list = legacy ? 0 : 8;
    const size_t resolve = legacy ? shipping427::aa_offset : a.pair_layout().resolve;
    const size_t secondary = legacy ? 0xa4 : a.pair_layout().secondary_fraction;
    set(owner,list,ptrs.data());
    set(owner,list+8,4);
    set(owner,list+12,4);
    set(owner,a.screen_percentage,&saved);
    set(owner,secondary,1.f);
    Layout previous{}, layout{1,22,33,44,55,{11,12,13,14}};
    for (int i=0;i<4;++i) {
        auto& v=views[i];
        ptrs[i]=reinterpret_cast<uintptr_t>(v.data());
        set(v,a.family_offset,family);
        set(v,a.state_offset,layout.states[i]);
        if (legacy) {
            set(v,a.pass_offset,i+1);
            set(v,0x13b8,100.f);
        } else { set(v,a.pass_offset,indexed::ViewIdentity{1+(i&1),i,i&~1}); }
        set(v,resolve,indexed::Resolve{uint32_t(aa),aa==4 ? 1u : 0u});
        const std::array<int,4> tile{i*64,0,(i+1)*64,64};
        // Independent of the adapter: +340 is Drawer, +350 is a maximum.
        set(v,all_views ? 0x358 : a.unconstrained_offset,tile);
        set(v,all_views ? 0x348 : a.constrained_offset,tile);
        v[a.temporal_jitter]=1;
    }
    views[3][a.temporal_jitter]=0;
    REQUIRE(!prepare_views(config,previous,layout,ptrs,4) && !previous.epoch);
    for (auto& v:views) { REQUIRE(v[a.temporal_cut]==0); }
    views[3][a.temporal_jitter]=1;
    const auto untouched=views;
    std::array<uintptr_t,5> prefix{ptrs[0],ptrs[1],ptrs[2],ptrs[3],1}; // trailing capture must never be dereferenced
    const auto all = [&](uintptr_t data,int count,int capacity) {
        set(owner,0x18,linked_detail::Array{data,count,capacity});
    };
    const auto storage=reinterpret_cast<uintptr_t>(prefix.data());
    if (all_views) {
        all(storage,4,5); // Renderer list is invalid during source qualification.
        REQUIRE(!prepare_views(config,previous,layout,ptrs,4) && views==untouched);
        all(storage,0,5);
        views[3][a.temporal_cut+28]=1;
        REQUIRE(!prepare_views(config,previous,layout,ptrs,4));
        views=untouched;
        set(views[3],a.temporal_cut+20,uintptr_t{0x10000});
        REQUIRE(!prepare_views(config,previous,layout,ptrs,4) && !previous.epoch);
        views=untouched;
        const temporal::Config spatial{&a,0,config.image};
        REQUIRE(!spatial.enabled() && spatial.requires_echo());
        for (auto& v:views) {
            v[a.temporal_jitter]=0;
            set(v,0x21c8,0.35f);
            set(v,0x21d8,0.7f);
        }
        const auto with_lens = views;
        for (const auto invalid : {-0.01f,1.01f,std::numeric_limits<float>::quiet_NaN()}) {
            set(views[3],0x21c8,invalid);
            const auto bad = views;
            REQUIRE(!prepare_views(spatial,previous,layout,ptrs,4) && views==bad);
        }
        views=with_lens;
        views[3][a.temporal_cut+28]=1;
        const auto captured = views;
        REQUIRE(!prepare_views(spatial,previous,layout,ptrs,4) && views==captured);
        views=with_lens;
        REQUIRE(prepare_views(spatial,previous,layout,ptrs,4) && !previous.epoch);
        auto expected = with_lens;
        for (auto& v:expected) { set(v,0x21c8,0.f); }
        REQUIRE(views==expected); // Including unmodified grain and cut.
        views=untouched;
    }
    layout.states[2]=layout.states[0];
    set(views[2],a.state_offset,layout.states[2]);
    REQUIRE(!prepare_views(config,previous,layout,ptrs,4) && !previous.epoch);
    layout.states[2]=13;
    views=untouched;
    if (all_views) { for (auto& v:views) { set(v,0x21c8,0.6f); } }
    REQUIRE(prepare_views(config,previous,layout,ptrs,4));
    for (auto& v:views) {
        REQUIRE(v[a.temporal_cut]==1);
        v[a.temporal_cut]=0;
    }
    REQUIRE(views==untouched);
    REQUIRE(prepare_views(config,previous,layout,ptrs,4) && views==untouched);
    if (image == Image::shipping542) {
        // Run the actual cut writer for both TAA and TSR. Only the first
        // verified pair and the change to the stable key need a reset.
        HistoryRotation history;
        Target input{layout.viewport,layout.resource,layout.generation,256,64};
        constexpr uintptr_t destination = 400;
        for (unsigned i=0;i<16;++i) {
            ++input.resource;
            auto next = layout;
            next.resource = input.resource;
            history.apply(next,input);
            views = untouched;
            if (i==8) { views[1][a.temporal_cut]=1; } // Engine-requested cut.
            const auto reset = previous.needs_cut(next);
            REQUIRE(reset == (i<3));
            REQUIRE(prepare_views(config,previous,next,ptrs,4) && previous==next);
            for (int j=0;j<4;++j) {
                REQUIRE(views[j][a.temporal_cut] == (reset || (i==8 && j==1)));
            }
            history.observe(next.epoch,input,{input,destination,31,true});
        }
        REQUIRE(views==untouched);
    }
    REQUIRE(!renderer(config,family).count); // Not a renderer-owned copy.
    for (auto& v:views) { v[a.temporal_cut+13]=1; }
    if (all_views) {
        REQUIRE(!renderer(config,family).count);
        all(storage,3,5);
        REQUIRE(!renderer(config,family).count);
        all(storage,5,4);
        REQUIRE(!renderer(config,family).count);
        all(reinterpret_cast<uintptr_t>(ptrs.data()),4,4);
        REQUIRE(!renderer(config,family).count);
        all(storage,5,5);
        std::swap(prefix[2],prefix[3]);
        REQUIRE(!renderer(config,family).count);
        std::swap(prefix[2],prefix[3]);
        const auto good=views;
        set(views[1],a.family_offset,family+8); // Custom pass inherited AllViews.
        REQUIRE(!renderer(config,family).count);
        views=good;
        set(views[1],a.temporal_cut+20,uintptr_t{0x10000});
        REQUIRE(!renderer(config,family).count);
        views=good;
        for (auto& v:views) {
            v[a.temporal_jitter]=0;
            v[a.temporal_cut+14]=0xff; // Padding, NOT bIsSceneCapture.
            set(v,resolve,indexed::Resolve{1,0});
        }
        const temporal::Config spatial{&a,0,config.image};
        REQUIRE(renderer(spatial,family).count==4);
        views[1][a.temporal_cut+28]=1;
        REQUIRE(!renderer(spatial,family).count);
        views=good;
    }
    const auto copy=renderer(config,family);
    REQUIRE(copy.count==4 && copy.states==layout.states && copy.tiles[3].x==192 && copy.cuts==0);
    for (auto& v:views) { v[a.temporal_cut]=1; }
    REQUIRE(renderer(config,family).cuts==4);
    views[3][a.temporal_cut]=2;
    REQUIRE(!renderer(config,family).count);
    for (auto& v:views) { v[a.temporal_cut]=0; }
    REQUIRE(!prepare_views(config,previous,layout,ptrs,4));
    set(owner,a.screen_percentage+8,uintptr_t{1}); // Late upscaler override.
    REQUIRE(!renderer(config,family).count);
    set(owner,a.screen_percentage+8,uintptr_t{});
    driver.fraction=0.7f;
    REQUIRE(!renderer(config,family).count);
    driver.fraction=1.f;
    views[3][a.temporal_cut+(all_views ? 28 : 14)]=1;
    REQUIRE(!renderer(config,family).count);
    views[3][a.temporal_cut+(all_views ? 28 : 14)]=0;
    if (legacy) {
        set(views[2],a.pass_offset,1);
        REQUIRE(!renderer(config,family).count);
        set(views[2],a.pass_offset,3);
        set(views[3],0x13b8,66.67f);
        REQUIRE(!renderer(config,family).count);
        saved.post=0;
        REQUIRE(renderer(config,family).count==4);
        saved.post=2;
        REQUIRE(!renderer(config,family).count);
        saved.post=1;
        set(views[3],0x13b8,100.f);
        // 100% with a vendor interface still isn't built-in TAA.
        set(owner,a.screen_percentage+8,uintptr_t{1});
        set(views[3],resolve,indexed::Resolve{2,1});
        REQUIRE(!renderer(config,family).count);
        driver.fraction=driver.upper=0.667f;
        REQUIRE(!renderer(config,family).count);
        set(owner,a.screen_percentage+8,uintptr_t{});
        set(views[3],resolve,indexed::Resolve{2,0});
        REQUIRE(!renderer(config,family).count);
        driver.fraction=driver.upper=1.f;
        ++driver.table;
        REQUIRE(!renderer(config,family).count);
        --driver.table;
        ++driver.family;
        REQUIRE(!renderer(config,family).count);
        --driver.family;
        set(owner,secondary,0.8f);
        REQUIRE(!renderer(config,family).count);
        set(owner,secondary,1.f);
        REQUIRE(renderer(config,family).count==4);
    }
    set(views[3],resolve,indexed::Resolve{2,1});
    REQUIRE(!renderer(config,family).count);
    set(owner,list+8,2);
    REQUIRE(renderer(config,family).count==2);
    if (all_views) { all(0,0,0); }
    views=untouched;
    layout.epoch=0;
    if (all_views) { set(views[1],0x21c8,0.35f); }
    REQUIRE(prepare_views(config,previous,layout,ptrs,2));
    if (all_views) { REQUIRE(linked_detail::field<float>(ptrs[1]+0x21c8)==0.35f); }
    for (int i=0;i<4;++i) { REQUIRE(views[i][a.temporal_cut]==(i<2)); }
}

void temporal_contracts() {
    using namespace uevr::quadview::temporal;
    temporal_views(Image::shipping427,2);
    for (const auto image : {Image::shipping52,Image::shipping532,Image::shipping542,Image::shipping544}) {
        temporal_views(image,2);
        temporal_views(image,4);
    }
    REQUIRE(mode(2)==2 && mode(4)==4 && !mode(0) && !mode(1) && !mode(3) && !mode(-1));
    EngineAdapter adapter{.image=Image::shipping532};
    REQUIRE(!adapter.temporal_capable());
    adapter.temporal_cut = 1;
    REQUIRE(!adapter.temporal_capable());
    adapter.temporal_jitter = 2;
    REQUIRE(adapter.temporal_capable());
    adapter.image = Image::shipping57;
    REQUIRE(!adapter.temporal_capable());
    Layout n{};
    Layout q{1,4,5,6,7,{11,12,13,14}};
    REQUIRE(!n.needs_cut(n) && n.needs_cut(q) && q.needs_cut(n) && !q.needs_cut(q));
    auto resize=q;
    resize.tiles[3].w=640;
    REQUIRE(q.needs_cut(resize));
    resize=q;
    resize.states[2]++;
    REQUIRE(q.needs_cut(resize));
    resize=q;
    resize.generation++;
    REQUIRE(q.needs_cut(resize));
    resize=q;
    resize.interrupted();
    REQUIRE(resize.needs_cut(q) && resize.needs_cut(n));
    n.interrupted();
    REQUIRE(!n.needs_cut(n));
    Journal j;
    Probe p{8,21,5,6,11,12,4,640,720};
    Echo pair{{11,12},2};
    pair.tiles[0]={0,0,640,720};
    pair.tiles[1]={640,0,640,720};
    auto wrong = pair;
    wrong.states={12,11};
    j.probe(p);
    REQUIRE(!j.confirm_probe(12,21) && !j.confirm_probe(8,25));
    REQUIRE(!j.confirm_probe(8,21,&pair,5,6,4) && j.confirm_probe(8,21));
    j.probe(p);
    REQUIRE(!j.confirm_probe(8,21) && !j.confirm_probe(8,21,&pair,88,6,4));
    REQUIRE(j.confirm_probe(8,21,&pair,5,6,4));
    j.probe(p);
    REQUIRE(!j.confirm_probe(8,21,&wrong,5,6,4) && !j.confirm_probe(8,21));
    j.probe(p);
    REQUIRE(!j.confirm_probe(8,21) && !j.confirm_probe(8,21,&pair,5,6,5));
    j.probe(p);
    auto overlap=pair;
    --overlap.tiles[1].x;
    REQUIRE(!j.confirm_probe(8,21) && !j.confirm_probe(8,21,&overlap,5,6,4));
    p.reset=true;
    j.probe(p);
    REQUIRE(!j.confirm_probe(8,21) && !j.confirm_probe(8,21,&pair,5,6,4));
    j.probe(p);
    pair.cuts=2;
    REQUIRE(!j.confirm_probe(8,21) && j.confirm_probe(8,21,&pair,5,6,4));
    j.reset();
    REQUIRE(!j.confirm_probe(8,21,&pair,5,6,4));
    pair.tiles=wrong.tiles={};
    Packet packet{};
    for (unsigned i=0;i<4;++i) { packet.expected[i].history=11+i; }
    Echo four{{11,12,13,14},4}, focus{{13,14},2};
    REQUIRE(four.matches(packet,false,false) && !four.matches(packet,true,false));
    REQUIRE(pair.matches(packet,true,false) && !pair.matches(packet,true,true));
    REQUIRE(focus.matches(packet,true,true) && !focus.matches(packet,true,false));
    focus.tiles[1] = {10,10,80,80};
    REQUIRE(!focus.matches(packet,true,true));
    packet.expected[3].rect=focus.tiles[1];
    REQUIRE(focus.matches(packet,true,true));
    packet.expected[3].rect={};
    REQUIRE(!pair.matches(packet,false,false) && !wrong.matches(packet,true,false));
    four.states[3]=12;
    REQUIRE(!four.matches(packet,false,false));
}

void slate_load_contracts() {
    using namespace std::chrono_literals;
    const auto tick = LoadGap::Time{} + 1s;
    LoadGap gap{};
    REQUIRE(!LoadGap::eligible(tick,tick+16ms) && LoadGap::eligible(tick,tick+50ms));
    REQUIRE(!LoadGap::eligible(tick,tick+90s) && !LoadGap::eligible(tick-2s,tick));
    // A tick between recording a UI-only copy and submission must be checked again.
    REQUIRE(LoadGap::eligible(tick,tick+60ms) && !gap.hold(tick+59ms,tick+61ms));
    REQUIRE(!gap.hold({},tick) && !gap.hold(tick,tick-1ms) && !gap.hold(tick,tick+49ms));
    REQUIRE(gap.hold(tick,tick+50ms) && gap.hold(tick,tick+89s));
    REQUIRE(!gap.hold(tick+1s,tick+89s) && !gap.hold(tick,tick+90s));

    Recovery r{};
    REQUIRE(!r.pause_slate(tick,tick+60ms)); // never delay initial validation
    for (unsigned i=0; i<Recovery::limit; ++i) { REQUIRE(!r.failed(true,true,1+i)); }
    REQUIRE(!r.failed(true,false,100));
    auto expired = r;
    // SubwaySim 2: Present runs at ~60 Hz during a 40-second synchronous LoadMap.
    bool held = true;
    for (int i=0; i<2400; ++i) {
        const bool pause = r.pause_slate(tick,tick+60ms+i*17ms);
        held &= pause && !r.failed(true,false,200+i*17'000'000LL,false,false,nullptr,pause);
    }
    REQUIRE(held && !r.consecutive && !r.warm_frames && !r.first_miss);
    REQUIRE(!r.pause_slate(tick+41s,tick+42s)); // no sliding grace period
    REQUIRE(!r.failed(true,false,43'000'000'000LL));
    REQUIRE(!r.pause_slate(tick+41s,tick+43s));
    REQUIRE(r.failed(true,false,43'000'000'000LL+Recovery::budget));
    REQUIRE(expired.pause_slate(tick,tick+50ms));
    REQUIRE(!expired.failed(true,false,200,false,false,nullptr,true));
    REQUIRE(!expired.pause_slate(tick,tick+90s));
    REQUIRE(!expired.failed(true,true,300) && !expired.pause_slate(tick,tick+1s));

    // 5.4.2 and 5.4.4: LoadMap, a successful scene, then a short burst of late views.
    // The original 350 ms deadline and every journal receipt still matter.
    Recovery resume{};
    constexpr XrTime load = 1'000'000'000, now = load + 2'000'000'000;
    for (unsigned i=0;i<Recovery::limit;++i) { REQUIRE(!resume.failed(true,true,i+1)); }
    REQUIRE(!resume.post_load_candidate(now));
    auto unproved=resume;
    REQUIRE(!unproved.failed(true,false,load,false,false,nullptr,true,true) && !unproved.last_loading_ui);
    REQUIRE(resume.pause_slate(tick,tick+70ms));
    auto other=resume;
    REQUIRE(!other.failed(true,false,load,false,false,nullptr,true) && !other.last_loading_ui);
    REQUIRE(!resume.failed(true,false,load,false,false,nullptr,true,true));
    for (unsigned i=0;i<Recovery::limit;++i) {
        REQUIRE(!resume.post_load_candidate(now));
        REQUIRE(!resume.failed(true,true,load+i+1));
    }
    REQUIRE(resume.post_load_candidate(now) && !resume.post_load_candidate(load));
    REQUIRE(!resume.post_load_candidate(load+5'000'000'001));
    auto hidden=resume;
    REQUIRE(!hidden.failed(false,false,now) && !hidden.last_loading_ui);
    const LateRender a{7,2,1,59,100}, b{7,2,2,60,200}, c{7,2,3,61,300};
    const auto deadline=now+Recovery::budget;
    for (unsigned i=0;i<6;++i) {
        auto fail=resume;
        auto second=b;
        if (i==0) { ++second.epoch; }
        if (i==1) { ++second.storage; }
        if (i==2) { ++second.frame; }
        REQUIRE(!fail.failed(true,false,now,false,false,i==3 ? nullptr : &a));
        REQUIRE(!fail.failed(true,false,now+1,false,false,&second));
        REQUIRE(fail.failed(true,false,deadline+(i==5 ? Recovery::budget+1 : 0),false,false,i==4 ? nullptr : &c));
    }
    REQUIRE(!resume.failed(true,false,now,false,false,&a));
    REQUIRE(!resume.failed(true,false,now+1,false,false,&b));
    REQUIRE(!resume.failed(true,false,deadline,false,false,&c));
    REQUIRE(resume.final_attempt && !resume.last_loading_ui && resume.first_miss==now);
    auto spent=resume;
    REQUIRE(spent.failed(true,false,deadline+1));
    REQUIRE(!resume.failed(true,true,deadline+1) && !resume.final_attempt);
    REQUIRE(!resume.post_load_candidate(deadline+2));

    Session s{};
    s.native_return.arm();
    const auto ticket = s.native_return.ticket();
    s.drain_attempts = 600;
    REQUIRE(s.native_return_expired(tick,tick+1s)); // unverified / other engines
    s.slate_load = true;
    s.drain_attempts = 600;
    REQUIRE(!s.native_return_expired(tick,tick+40s) && s.drain_attempts == 600);
    REQUIRE(!s.native_return.accept(10,42,9) && !s.native_controls_available());
    REQUIRE(s.native_return_expired(tick,tick+90s));
    s.native_return.rendered(ticket,10,42,9,true);
    REQUIRE(!s.native_return.accept(10,42,10) && !s.native_return.accept(11,42,9));
    REQUIRE(s.native_return.accept(10,42,9) && s.native_controls_available());
}

void cinematic_pair_contracts() {
    const auto owner = handle<XrSession>(1);
    const auto stage = handle<XrSpace>(2), view = handle<XrSpace>(3);
    struct Chain { XrSwapchain handle; int32_t width, height; };
    Chain a{handle<XrSwapchain>(4),1920,1080}, b{handle<XrSwapchain>(5),1920,1080};
    const Chain menu{handle<XrSwapchain>(6),640,480};
    const auto layer = [&](Chain chain, XrEyeVisibility eye) {
        XrCompositionLayerQuad l{XR_TYPE_COMPOSITION_LAYER_QUAD};
        l.space = stage;
        l.eyeVisibility = eye;
        l.subImage = {chain.handle,{{0,0},{chain.width,chain.height}},0};
        return l;
    };
    auto l = layer(a,XR_EYE_VISIBILITY_LEFT), r = layer(b,XR_EYE_VISIBILITY_RIGHT);
    auto ui = layer(menu,XR_EYE_VISIBILITY_BOTH);
    ui.space = view;
    const auto base = [](auto& value) { return reinterpret_cast<XrCompositionLayerBaseHeader*>(&value); };
    std::array list{base(l),base(r),base(ui)};
    CinematicPair pair{owner,7,0,a.handle,b.handle};
    REQUIRE(pair.expanded_movie(3840,1080,1920,1080));
    REQUIRE(pair.expanded_movie(2560,720,1280,720));
    REQUIRE(!pair.expanded_movie(1920,1080,1920,1080));
    REQUIRE(!pair.expanded_movie(3840,1080,1920,720));
    REQUIRE(!pair.expanded_movie(5120,1080,2560,1080));
    REQUIRE(!pair.expanded_movie(0,0,0,0));
    REQUIRE(!pair.expanded_movie(32768,9216,16384,9216));
    auto movie = pair;
    movie.returning = 2;
    REQUIRE(!movie.expanded_movie(3840,1080,1920,1080));
    movie.epoch = 0;
    REQUIRE(movie.expanded_movie(3840,1080,1920,1080));
    movie.owner = XR_NULL_HANDLE;
    REQUIRE(!movie.expanded_movie(3840,1080,1920,1080));
    const auto present = [&](size_t n = 2, uint64_t epoch = 7, uint64_t ticket = 0) {
        return pair.matches(owner,epoch,ticket,stage,view,a,b,menu,std::span{list}.first(n));
    };
    REQUIRE(present() && present(3));
    REQUIRE(!present(1) && !present(2,8) && !present(2,0,7));
    pair.owner = handle<XrSession>(42);
    REQUIRE(!present());
    pair.owner = owner;
    pair.right = XR_NULL_HANDLE;
    REQUIRE(!present());
    pair.right = a.handle;
    REQUIRE(!present());
    pair.right = b.handle;
    std::swap(list[0],list[1]);
    REQUIRE(!present());
    std::swap(list[0],list[1]);
    r.eyeVisibility = XR_EYE_VISIBILITY_BOTH;
    REQUIRE(!present());
    r.eyeVisibility = XR_EYE_VISIBILITY_RIGHT;
    r.subImage.imageArrayIndex = 1;
    REQUIRE(!present());
    r.subImage.imageArrayIndex = 0;
    --r.subImage.imageRect.extent.width;
    REQUIRE(!present());
    ++r.subImage.imageRect.extent.width;
    r.space = view;
    REQUIRE(!present());
    r.space = stage;
    b.handle = menu.handle;
    REQUIRE(!present());
    b.handle = pair.right;
    list[2] = base(r);
    REQUIRE(present() && !present(3));
    list[1] = nullptr;
    REQUIRE(!present());
    XrCompositionLayerCylinderKHR cyl{XR_TYPE_COMPOSITION_LAYER_CYLINDER_KHR};
    cyl.space = stage;
    cyl.eyeVisibility = l.eyeVisibility;
    cyl.subImage = l.subImage;
    auto other = cyl;
    other.eyeVisibility = r.eyeVisibility;
    other.subImage = r.subImage;
    list[1] = base(other);
    REQUIRE(!present());
    list[0] = base(cyl);
    REQUIRE(present());
    pair.epoch = 0;
    REQUIRE(!present(2,0));
    pair.returning = 9;
    REQUIRE(present(2,0,9) && !present(2,0,10));
    pair.epoch = 7;
    REQUIRE(!present(2,7,9));

    Recovery recovery{};
    REQUIRE(!recovery.failed(true,true,1));
    for (int i = 1; i <= 4200; ++i) {
        if (recovery.failed(false,false,i*25'000'000LL)) { REQUIRE(false); }
    }
    REQUIRE(recovery.startup_complete && !recovery.consecutive && !recovery.warm_frames);
    REQUIRE(!recovery.failed(true,false,106'000'000'000LL));
    auto stale = recovery;
    REQUIRE(stale.failed(true,false,107'000'000'000LL));
    REQUIRE(!recovery.failed(true,true,106'025'000'000LL) && !recovery.consecutive);
}

void rotating_output_history() {
    const Target a{400,11,0,2560,1400}, b{400,12,0,2560,1400};
    const StableSceneCopy first{a,21,31,true}, second{b,21,31,true};
    HistoryRotation rotation;
    const auto key = [&](Target t, uint64_t epoch = 1) {
        temporal::Layout layout{epoch,t.generation,t.viewport,123,t.resource,{1,2,3,4}};
        rotation.apply(layout,t);
        return layout;
    };
    const auto raw = key(a);
    REQUIRE(raw.needs_cut(key(b)));
    rotation.observe(1,a,first);
    rotation.observe(1,a,first);
    REQUIRE(key(a) == raw && key(a).needs_cut(key(b)));
    rotation.observe(1,b,second);
    const auto stable = key(a);
    REQUIRE(stable.resource == first.destination && stable.owned_width == a.width);
    REQUIRE(!stable.needs_cut(key(b)) && stable.needs_cut(raw));
    REQUIRE(stable.needs_cut(key(b,2)) && stable.needs_cut(key(b,0)));
    for (int i=0;i<5;++i) {
        auto other = b;
        if (i==0) { ++other.viewport; }
        if (i==1) { ++other.generation; }
        if (i==2) { ++other.width; }
        if (i==3) { ++other.height; }
        if (i==4) { other.resource = first.destination; }
        REQUIRE(stable.needs_cut(key(other)) && !key(other).owned_width);
    }
    auto changed = key(b);
    ++changed.scene;
    REQUIRE(stable.needs_cut(changed));
    changed = key(b);
    ++changed.states[2];
    REQUIRE(stable.needs_cut(changed));
    changed = key(b);
    ++changed.tiles[1].x;
    REQUIRE(stable.needs_cut(changed));
    changed = key(b);
    changed.interrupted();
    REQUIRE(stable.needs_cut(changed));
    for (int i=0;i<5;++i) {
        rotation.observe(1,a,first);
        auto different = second;
        if (i==0) { different.ordered = false; }
        if (i==1) { ++different.queue; }
        if (i==2) { ++different.destination; }
        if (i==3) { different.destination = b.resource; }
        if (i==4) { ++different.input.resource; }
        rotation.observe(1,b,different);
        REQUIRE(stable.needs_cut(key(a)));
    }
    // This is not a small reusable swapchain. New input addresses must
    // not interrupt a proven output with the same four view histories.
    rotation.observe(1,a,first);
    rotation.observe(1,b,second);
    for (unsigned i=0;i<128;++i) {
        auto next = a;
        next.resource = 100+i;
        REQUIRE(!stable.needs_cut(key(next)));
        rotation.observe(1,next,{next,21,31,true});
    }
    auto resized = b;
    ++resized.width;
    rotation.observe(1,resized,{resized,21,31,true});
    REQUIRE(!key(a).owned_width && !key(resized).owned_width);
}

void frame_journal() {
    Forecast pacing{};
    XrFrameState wait{XR_TYPE_FRAME_STATE};
    wait.shouldRender = XR_TRUE;
    wait.predictedDisplayPeriod = 100;
    wait.predictedDisplayTime = 1000;
    REQUIRE(!pacing.predict(1,5));
    pacing.waited(1,5,wait);
    REQUIRE(pacing.predict(1,5)==1000 && pacing.predict(1,6)==1100 && pacing.predict(1,7)==1200);
    wait.predictedDisplayTime += 200;
    pacing.waited(1,6,wait);
    REQUIRE(pacing.predict(1,7)==1366 && pacing.predict(1,8)==1532 && !pacing.predict(2,7));
    wait.predictedDisplayTime += 1200;
    pacing.waited(1,7,wait);
    REQUIRE(pacing.predict(1,8)==2500);
    wait.predictedDisplayTime = INT64_MAX-5;
    pacing.waited(1,UINT32_MAX,wait);
    REQUIRE(!pacing.predict(1,0));
    wait.predictedDisplayPeriod = 0;
    pacing.waited(1,9,wait);
    REQUIRE(!pacing.predict(1,9));
    Draw camera{};
    REQUIRE(!camera.physical_eye({0,0,0}));
    camera.after[0][4] = -3.2;
    camera.after[1][4] = 3.2;
    REQUIRE(camera.physical_eye({0,-3.2,0}) == 1);
    REQUIRE(camera.physical_eye({0,3.2,0}) == 2);
    REQUIRE(!camera.physical_eye({0,0,0}));
    REQUIRE(!camera.physical_eye({0,NAN,0}));
    const PoseStamp stamp{7, 54, 1000};
    XrFrameState clock{XR_TYPE_FRAME_STATE};
    clock.predictedDisplayTime = 1010;
    clock.predictedDisplayPeriod = 10;
    clock.shouldRender = XR_TRUE;
    REQUIRE(stamp.eligible(7,54,clock));
    REQUIRE(!stamp.eligible(8,54,clock) && !stamp.eligible(7,53,clock));
    clock.predictedDisplayTime = 1021;
    REQUIRE(!stamp.eligible(7,54,clock));
    using Route = PoseStamp::Route;
    REQUIRE(stamp.route(7,54,clock) == Route::locate_again);
    REQUIRE(stamp.route(8,54,clock) == Route::reject && stamp.route(7,53,clock) == Route::reject);
    clock.predictedDisplayTime = 989;
    REQUIRE(!stamp.eligible(7,54,clock));
    REQUIRE(stamp.route(7,54,clock) == Route::locate_again);
    clock.predictedDisplayTime = 1121;
    REQUIRE(stamp.route(7,54,clock) == Route::reject);
    clock.predictedDisplayTime = 125'001'001;
    clock.predictedDisplayPeriod = 11'111'111;
    REQUIRE(stamp.route(7,54,clock) == Route::reject);
    clock.predictedDisplayPeriod = 10;
    clock.predictedDisplayTime = 1000;
    clock.shouldRender = XR_FALSE;
    REQUIRE(!stamp.eligible(7,54,clock));
    REQUIRE(stamp.route(7,54,clock) == Route::reject);
    Recovery recovery{};
    {
        Recovery timing{};
        for (int i=0;i<64;++i) { REQUIRE(!timing.repeated_lateness(true,false,true)); }
        REQUIRE(!timing.repeated_lateness(true,true,false));
        const auto window = [&](unsigned misses) {
            bool tripped{};
            for (unsigned i=0;i<16;++i) {
                const bool late = i%4==0 && i/4<misses;
                tripped |= timing.repeated_lateness(true,!late,late);
            }
            return tripped;
        };
        REQUIRE(!window(4) && !window(2) && !window(3));
        REQUIRE(!timing.repeated_lateness(false,false,true));
        REQUIRE(!timing.repeated_lateness(true,true,false));
        for (int i=0;i<50;++i) { REQUIRE(!timing.repeated_lateness(true,false,false)); }
        REQUIRE(!window(3) && window(3));
    }
    for (auto i=0u; i<Recovery::limit-1; ++i) { REQUIRE(!recovery.failed(true,false,0)); }
    REQUIRE(!recovery.failed(false,false,0) && !recovery.consecutive);
    REQUIRE(!recovery.failed(true,false,1) && !recovery.failed(true,true,2) && !recovery.consecutive);
    for (auto i=0u; i<Recovery::limit-1; ++i) { REQUIRE(!recovery.failed(true,false,100+i)); }
    REQUIRE(recovery.failed(true,false,200));
    REQUIRE(!recovery.failed(false,false,201));
    REQUIRE(!recovery.failed(true,false,500));
    REQUIRE(!recovery.failed(true,false,499+Recovery::budget));
    REQUIRE(recovery.failed(true,false,500+Recovery::budget));
    REQUIRE(!recovery.failed(true,true,600+Recovery::budget) && !recovery.first_miss);
    {
        // A long stall between two otherwise complete renders, not a
        // startup exception or a rolling timeout for missing images.
        const LateRender first{7,3,80,2476,100}, second{7,3,81,2477,200};
        constexpr XrTime a = 1'500'000'000, b = 2'218'000'000;
        Recovery load{};
        for (unsigned i=0;i<Recovery::limit;++i) {
            REQUIRE(!load.load_candidate() && !load.failed(true,true,i+1));
        }
        REQUIRE(load.load_candidate());
        REQUIRE(!load.failed(true,false,a,false,false,&first));
        for (unsigned i=0;i<7;++i) {
            auto fail = load;
            auto other = second;
            switch (i) {
            case 0: ++other.epoch; break;
            case 1: ++other.storage; break;
            case 2: --other.serial; break;
            case 3: ++other.frame; break;
            case 4: other.time=first.time; break;
            case 5: other={}; break;
            default: break;
            }
            REQUIRE(fail.failed(true,false,i==6 ? a+2'000'000'001 : b,false,false,&other));
        }
        REQUIRE(!load.failed(true,false,b,false,false,&second));
        REQUIRE(load.final_attempt && !load.load_candidate() && load.first_miss==a);
        auto exhausted=load;
        REQUIRE(exhausted.failed(true,false,b+1));
        REQUIRE(exhausted.failed(true,false,a-1));
        REQUIRE(!load.failed(true,true,b+1) && !load.final_attempt);
        REQUIRE(!load.failed(true,false,b+2,false,false,&first));
        REQUIRE(load.failed(true,false,b+2+Recovery::budget,false,false,&second));
    }
    REQUIRE(!recovery.failed(true,false,INT64_MAX));
    REQUIRE(!recovery.failed(true,false,INT64_MIN));
    REQUIRE(!recovery.failed(false,false,INT64_MAX) && !recovery.first_miss);
    Recovery startup{};
    constexpr auto budget = Recovery::budget;
    REQUIRE(!startup.failed(true,false,1));
    REQUIRE(!startup.failed(true,false,budget,true));
    REQUIRE(startup.startup_complete && startup.consecutive == 2 && startup.first_miss == budget);
    REQUIRE(!startup.failed(true,false,2 * budget - 1,true));
    REQUIRE(startup.failed(true,false,2 * budget,true)); // no second extension
    startup = {};
    REQUIRE(!startup.failed(true,false,1));
    REQUIRE(startup.failed(true,false,budget + 1,true)); // late proof cannot rescue timeout
    startup = {};
    REQUIRE(!startup.failed(true,true,1));
    REQUIRE(!startup.failed(false,false,2) && startup.startup_complete);
    REQUIRE(!startup.failed(true,false,3));
    REQUIRE(!startup.failed(true,false,4,true));
    REQUIRE(startup.failed(true,false,budget + 3,true));
    startup = {};
    for (auto i=0u; i<Recovery::limit-1; ++i) { REQUIRE(!startup.failed(true,false,1+i,i==8)); }
    REQUIRE(startup.failed(true,false,Recovery::limit,true));
    startup = {};
    REQUIRE(!startup.failed(true,false,1));
    REQUIRE(startup.failed(true,false,budget+1,false,true)); // no matching render
    startup = {};
    REQUIRE(!startup.failed(true,false,1));
    REQUIRE(startup.failed(true,false,2*budget+1,true,true)); // first echo too late
    startup = {};
    REQUIRE(!startup.failed(true,false,1));
    REQUIRE(!startup.failed(true,false,490000001,true,true));
    REQUIRE(startup.first_miss==1 && startup.consecutive==2);
    REQUIRE(!startup.failed(true,false,2*budget,true,true));
    REQUIRE(startup.failed(true,false,2*budget+1,true,true));
    startup = {};
    REQUIRE(!startup.failed(true,false,1,true,true));
    REQUIRE(!startup.failed(true,true,2));
    REQUIRE(!startup.failed(true,false,3,true,true));
    REQUIRE(startup.failed(true,false,budget+3,true,true));
    startup = {};
    for (auto i=0u; i<Recovery::limit-1; ++i) { REQUIRE(!startup.failed(true,false,1+i,true,true)); }
    REQUIRE(startup.failed(true,false,Recovery::limit,true,true));
    Journal journal;
    Scene source{};
    auto& s = source.sample;
    mock = {};
    XrViewState a{}, b{};
    const Runtime api{configs, sizes, begin_mock, locate_mock};
    REQUIRE(locate(api, handle<XrSession>(1),handle<XrSpace>(1),handle<XrSpace>(2),
        expected.key.display_time,s,a,b));
    s.frame = 15;
    s.epoch = expected.key.session;
    const Target target{400,expected.key.resource,0,expected.width,expected.height};
    source.target = target;
    source.render_scene = 0x123;
    const auto chain = handle<XrSwapchain>(7);
    Projection out;
    const auto publish = [&]() {
        journal.update(s);
        s = *journal.current(s.epoch);
        source.packet = expected;
        auto& key = source.packet.key;
        key.sequence = s.serial;
        key.display_time = s.time;
        key.image_ticket = 0;
        source.observed = observe(source.packet);
        return journal.publish(source);
    };
    const auto claim = [&] { return journal.claim(s.epoch,s.frame,target,s.time); };
    const auto echo = [&] { return journal.render(s.epoch,s.frame,target.viewport,0,source.render_scene); };
    const auto release = [&](bool good, const Sample* confirmation = nullptr) {
        const auto pending = journal.claim(s.epoch,s.frame,target,s.time,nullptr,confirmation);
        REQUIRE(pending);
        auto token = journal.bind(*pending,chain,2);
        REQUIRE(token && !journal.bind(*pending,chain,2));
        auto proof = receipt_ok;
        proof.key = *token;
        proof.queue_ordered = good;
        REQUIRE(journal.release(proof,chain,2));
    };
    DesktopMirror mirror{};
    const auto consume = [&] {
        return journal.consume(out,s.epoch,s.frame,s.time,s.space,chain,true,&mirror);
    };
    {
        auto owned = target;
        owned.resource += 1;
        StableSceneCopy copy{target,owned.resource,0x345,false};
        REQUIRE(!copy.origin(owned,copy.queue).eligible());
        copy.ordered = true;
        REQUIRE(!copy.origin(owned,0).eligible() && !copy.origin(owned,copy.queue+1).eligible());
        for (int i=0;i<5;++i) {
            auto wrong = owned;
            if (i==0) { ++wrong.viewport; }
            if (i==1) { ++wrong.generation; }
            if (i==2) { ++wrong.width; }
            if (i==3) { ++wrong.height; }
            if (i==4) { ++wrong.resource; }
            REQUIRE(!copy.origin(wrong,copy.queue).eligible());
        }
        auto alias = copy;
        alias.destination = target.resource;
        REQUIRE(!alias.origin(target,alias.queue).eligible());
        REQUIRE(publish() && echo() && !journal.claim(s.epoch,s.frame,owned,s.time));
        journal.reset();
        REQUIRE(publish() && echo());
        const auto engine = copy.origin(owned,copy.queue);
        const auto pending = journal.claim(s.epoch,s.frame,engine,s.time,nullptr,nullptr,&copy);
        REQUIRE(engine == target && pending && pending->target == engine &&
            pending->packet.key.resource == engine.resource && !claim());
        journal.reset();
        REQUIRE(publish() && echo());
        auto screen = journal.desktop_only(s.epoch,s.frame,s.time,s.space);
        REQUIRE(!screen.eye(s.epoch,owned,0) && screen.eye(s.epoch,engine,0));
        copy.input.resource += 2;
        REQUIRE(!screen.eye(s.epoch,copy.origin(owned,copy.queue),0));
        journal.reset();
    }
    source.requires_echo = true;
    REQUIRE(publish() && !echo() && !claim());
    journal.reset();
    temporal::Echo copy{};
    copy.count=4;
    for (unsigned i=0;i<4;++i) {
        copy.states[i]=expected.expected[i].history;
        copy.tiles[i]=expected.expected[i].rect;
    }
    REQUIRE(publish() && journal.render(s.epoch,s.frame,target.viewport,0,source.render_scene,0,nullptr,&copy));
    journal.reset();
    source.history_reset = true;
    copy.cuts=3;
    REQUIRE(publish() && !journal.render(s.epoch,s.frame,target.viewport,0,source.render_scene,0,nullptr,&copy) && !claim());
    journal.reset();
    copy.cuts=4;
    REQUIRE(publish() && journal.render(s.epoch,s.frame,target.viewport,0,source.render_scene,0,nullptr,&copy));
    journal.reset();
    source.history_reset = false;
    copy.states[2]=copy.states[0];
    REQUIRE(publish() && !journal.render(s.epoch,s.frame,target.viewport,0,source.render_scene,0,nullptr,&copy) && !claim());
    journal.reset();
    source.requires_echo = false;
    REQUIRE(!claim() && !consume());
    {
        // Late prediction before acquiring an XR image. Only the display
        // can use this exact render echo, and only once.
        const auto desktop = [&] { return journal.desktop_only(s.epoch,s.frame,s.time,s.space); };
        LateRender late{};
        const auto missed = [&] {
            REQUIRE(!journal.consume(out,s.epoch,s.frame,s.time,s.space,chain,false,&mirror,nullptr,nullptr,0,&late));
            REQUIRE(!mirror.epoch);
            return late.epoch != 0;
        };
        REQUIRE(publish() && !desktop().epoch && !missed() && echo());
        REQUIRE(missed() && late.frame == s.frame && late.time == s.time && late.serial == s.serial);
        REQUIRE(!journal.desktop_only(s.epoch+1,s.frame,s.time,s.space).epoch);
        REQUIRE(!journal.desktop_only(s.epoch,s.frame+1,s.time,s.space).epoch);
        REQUIRE(!journal.desktop_only(s.epoch,s.frame,s.time+1,s.space).epoch);
        REQUIRE(!journal.desktop_only(s.epoch,s.frame,s.time,XR_NULL_HANDLE).epoch);
        auto screen = desktop();
        REQUIRE(!missed()); // The desktop consumed the ticket already.
        REQUIRE(screen.epoch == s.epoch && screen.frame == s.frame && screen.eye(s.epoch,target,0));
        screen.movie_revision = 2;
        REQUIRE(!screen.eye(s.epoch,target,0) && !screen.blend(1,screen.wide[1]));
        REQUIRE(!desktop().epoch && !claim() && !consume());
        journal.reset();
        REQUIRE(publish() && echo() && !echo() && !desktop().epoch);
        journal.reset();
        REQUIRE(publish() && echo());
        release(false);
        REQUIRE(!consume() && !desktop().epoch);
        journal.reset();
        REQUIRE(publish() && echo());
        journal.reset();
        REQUIRE(!desktop().epoch);
    }
    journal.update(s);
    s = *journal.current(s.epoch);
    for (int i=0; i<7; ++i) {
        auto bad = source;
        bad.packet = expected;
        auto& key = bad.packet.key;
        key.sequence = s.serial;
        key.image_ticket = 0;
        switch (i) {
        case 0: ++bad.target.resource; break;
        case 1: ++bad.target.width; break;
        case 2: ++bad.target.height; break;
        case 3: ++key.session; break;
        case 4: ++key.sequence; break;
        case 5: ++key.display_time; break;
        default: ++key.image_ticket; break;
        }
        bad.observed = observe(bad.packet);
        REQUIRE(!journal.publish(bad) && !claim() && !consume());
    }
    REQUIRE(publish() && !claim());
    bool progress = true;
    bool planar_progress = true;
    const auto progress_only = [&](uint64_t session) {
        REQUIRE(!journal.consume(out,session,s.frame,s.time,s.space,chain,false,&mirror,&progress,&planar_progress));
        REQUIRE(!mirror.epoch);
        return progress;
    };
    REQUIRE(!progress_only(s.epoch));
    REQUIRE(!journal.render(s.epoch,s.frame,target.viewport+1,0,source.render_scene) && !claim());
    REQUIRE(echo() && !echo() && !claim());
    REQUIRE(!progress_only(s.epoch));
    ++s.frame;
    REQUIRE(publish());
    REQUIRE(!journal.render(0,s.frame,target.viewport,0,source.render_scene));
    REQUIRE(!journal.render(s.epoch+1,s.frame,target.viewport,0,source.render_scene));
    REQUIRE(!progress_only(s.epoch) && echo());
    REQUIRE(!progress_only(s.epoch+1) && !planar_progress);
    REQUIRE(progress_only(s.epoch) && !planar_progress);
    release(true);
    REQUIRE(consume() && mirror.frame == s.frame && mirror.epoch == s.epoch);
    REQUIRE(!journal.desktop_only(s.epoch,s.frame,s.time,s.space).epoch);
    REQUIRE((mirror.eye(s.epoch,target,0) == Rect{1,1,766,708}));
    REQUIRE((mirror.eye(s.epoch,target,1) == Rect{769,1,766,708}));
    REQUIRE(!mirror.eye(s.epoch,target,2) && !mirror.eye(s.epoch,target,3));
    REQUIRE(!mirror.eye(s.epoch+1,target,0));
    // The wide crop is in atlas pixels. Project asymmetric signed tangents
    // independently of the production matrix calculation, for both eyes.
    for (unsigned i=0;i<2;++i) {
        const auto w = mirror.wide[i], f = mirror.focus[i];
        const Rect crop{w.x+64,w.y+175,640,360};
        const auto b = mirror.blend(i,crop);
        REQUIRE(b && f == expected.expected[i+2].rect);
        REQUIRE(std::abs(b->focus[0]*target.width-f.x)<.001 && std::abs(b->focus[1]*target.height-f.y)<.001);
        REQUIRE(std::abs(b->wide[0]*target.width-crop.x)<.001 && std::abs(b->wide[1]*target.height-crop.y)<.001);
        REQUIRE(b->guard[0]*f.w>1 && b->guard[1]*f.h>1 && (1-b->guard[2])*f.w>1 && (1-b->guard[3])*f.h>1);
        for (double uv : {0.,.2,.5,.8,1.}) {
            const auto x = std::lerp(std::tan(-.9),std::tan(.8),(64+uv*crop.w)/w.w);
            const auto y = std::lerp(std::tan(.7),std::tan(-.8),(175+uv*crop.h)/w.h);
            const auto tx = (x-std::tan(-.2))/(std::tan(.3)-std::tan(-.2));
            const auto ty = (std::tan(.2)-y)/(std::tan(.2)-std::tan(-.3));
            REQUIRE(std::abs(tx-(b->transform[0]+uv*b->transform[2]))<1e-5);
            REQUIRE(std::abs(ty-(b->transform[1]+uv*b->transform[3]))<1e-5);
        }
        auto changed = mirror;
        changed.fovs[i+2] = {.01f,.5f,.4f,-.1f};
        REQUIRE(changed.blend(i,crop) && changed.blend(i,crop)->transform != b->transform);
        changed.fovs[i+2].angleRight = std::numeric_limits<float>::quiet_NaN();
        REQUIRE(!changed.blend(i,crop));
        changed = mirror;
        changed.focus[i] = {f.x,f.y,64,64};
        REQUIRE(!changed.blend(i,crop)); // Lower pixel density than the wide view.
        changed.focus[i] = mirror.wide[1-i];
        REQUIRE(!changed.blend(i,crop) && changed.eye(s.epoch,target,i));
        changed.focus[i] = mirror.focus[1-i];
        REQUIRE(!changed.blend(i,crop));
        changed.focus[i] = {UINT32_MAX,0,100,100};
        REQUIRE(!changed.blend(i,crop));
        REQUIRE(!mirror.blend(2,crop) && !mirror.blend(i,w) && !mirror.blend(1-i,crop));
    }
    {
        XrCompositionLayerQuad ui{XR_TYPE_COMPOSITION_LAYER_QUAD};
        ui.eyeVisibility = XR_EYE_VISIBILITY_BOTH;
        ui.subImage = {chain, {{0, 0}, {1280, 720}}, 0};
        const auto& layer = reinterpret_cast<const XrCompositionLayerBaseHeader&>(ui);
        DesktopSlate slate{s.epoch, s.frame, 123, XR_NULL_HANDLE, 1280, 720};
        auto* game_ui = reinterpret_cast<XrCompositionLayerBaseHeader*>(&ui);
        auto other = ui;
        other.subImage.swapchain = reinterpret_cast<XrSwapchain>(0x42);
        auto* overlay = reinterpret_cast<XrCompositionLayerBaseHeader*>(&other);
        std::array<XrCompositionLayerBaseHeader*,2> layers{overlay, game_ui};
        REQUIRE(chain != other.subImage.swapchain);
        REQUIRE(!slate.covers(layer));
        slate.released = chain;
        REQUIRE(slate.covers(layer) && !slate.matches(mirror,123));
        REQUIRE(!slate.loading_layer(s.epoch,chain,layers));
        slate.included = true;
        REQUIRE(slate.loading_layer(s.epoch,chain,layers) == game_ui);
        REQUIRE(!slate.loading_layer(s.epoch+1,chain,layers));
        REQUIRE(!slate.loading_layer(s.epoch,other.subImage.swapchain,layers));
        auto lost = slate;
        lost.dedicated = 0;
        REQUIRE(!lost.loading_layer(s.epoch,chain,layers));
        layers[0] = game_ui;
        REQUIRE(!slate.loading_layer(s.epoch,chain,layers));
        layers = {overlay,nullptr};
        REQUIRE(!slate.loading_layer(s.epoch,chain,layers));
        REQUIRE(slate.matches(mirror,123) && !slate.matches(mirror,124) && !slate.matches({},123));
        DesktopMirror film{};
        film.epoch = mirror.epoch;
        film.frame = mirror.frame;
        film.movie_revision = 1;
        REQUIRE(slate.matches(film,123) && !slate.matches(film,124));
        REQUIRE(!film.eye(s.epoch,target,0) && !film.blend(0,mirror.wide[0]));
        ++film.frame;
        REQUIRE(!slate.matches(film,123));
        auto stale = mirror;
        ++stale.frame;
        REQUIRE(!slate.matches(stale,123));
        stale = mirror;
        ++stale.epoch;
        REQUIRE(!slate.matches(stale,123));
        XrCompositionLayerCylinderKHR cylinder{XR_TYPE_COMPOSITION_LAYER_CYLINDER_KHR};
        cylinder.subImage = ui.subImage;
        cylinder.eyeVisibility = XR_EYE_VISIBILITY_BOTH;
        REQUIRE(slate.covers(reinterpret_cast<const XrCompositionLayerBaseHeader&>(cylinder)));
        for (unsigned i=0; i<6; ++i) {
            auto invalid = ui;
            switch (i) {
            case 0: invalid.subImage.imageArrayIndex = 1; break;
            case 1: invalid.subImage.swapchain = XR_NULL_HANDLE; break;
            case 2: invalid.eyeVisibility = XR_EYE_VISIBILITY_LEFT; break;
            case 3: ++invalid.subImage.imageRect.offset.y; break;
            case 4: --invalid.subImage.imageRect.extent.width; break;
            default: invalid.type = XR_TYPE_COMPOSITION_LAYER_PROJECTION; break;
            }
            REQUIRE(!slate.covers(reinterpret_cast<const XrCompositionLayerBaseHeader&>(invalid)));
            layers[1] = reinterpret_cast<XrCompositionLayerBaseHeader*>(&invalid);
            REQUIRE(!slate.loading_layer(s.epoch,chain,layers));
        }
    }
    for (unsigned i=0; i<5; ++i) {
        auto other = target;
        switch (i) {
        case 0: ++other.viewport; break;
        case 1: ++other.resource; break;
        case 2: ++other.generation; break;
        case 3: ++other.width; break;
        default: ++other.height; break;
        }
        REQUIRE(!mirror.eye(s.epoch,other,1));
    }
    auto displaced = mirror;
    displaced.wide[1] = {1780,101,1850,502};
    const auto wide = displaced.eye(s.epoch,target,1);
    REQUIRE((wide == Rect{1781,102,1848,500}));
    for (auto width : {1u,640u,3840u}) {
        const auto crop = uevr::desktop_spectator::center_crop(
            {wide->x,wide->y,wide->x+wide->w,wide->y+wide->h},width,720);
        REQUIRE(crop && crop->left >= wide->x && crop->right <= wide->x+wide->w &&
            crop->top >= wide->y && crop->bottom <= wide->y+wide->h);
    }
    for (auto bad : {Rect{}, Rect{0,0,768,710}, Rect{768,0,1,700}, Rect{UINT32_MAX,0,512,512}}) {
        displaced.wide[1] = bad;
        REQUIRE(!displaced.eye(s.epoch,target,0) && !displaced.eye(s.epoch,target,1));
    }
    REQUIRE(!consume() && !mirror.epoch && !claim());
    ++s.frame;
    REQUIRE(publish() && echo());
    release(true);
    REQUIRE(!consume()); // repeated display time
    const auto consume_at = [&](XrTime t) {
        return journal.consume(out,s.epoch,s.frame,s.time,s.space,chain,true,&mirror,nullptr,nullptr,t);
    };
    for (int i=0; i<7; ++i) {
        ++s.frame; ++s.time;
        REQUIRE(publish() && echo());
        auto moved = s;
        ++moved.time;
        switch (i) {
        case 0: moved.stage[0].pose.position.y += 1e-6f; break;
        case 1: moved.relative[1].pose.orientation.z += 1e-6f; break;
        case 2: moved.stage[2].fov.angleUp += 1e-6f; break;
        case 3: moved.relative[3].fov.angleRight += 1e-6f; break;
        case 4: moved.view_space = {}; break;
        case 5: ++moved.frame; break;
        default: ++moved.epoch; break;
        }
        REQUIRE(!journal.claim(s.epoch,s.frame,target,s.time,nullptr,&moved) && !claim());
        REQUIRE(!consume_at(moved.time));
    }
    for (int i=0; i<6; ++i) {
        ++s.frame; s.time += 4;
        REQUIRE(publish() && echo());
        auto fresh = s;
        fresh.time += i == 5 ? -1 : 1;
        release(i != 1, i == 0 ? nullptr : &fresh);
        const auto time = i == 2 ? 0 : i == 3 ? fresh.time + 1 : fresh.time;
        REQUIRE(consume_at(time) == (i >= 4));
        REQUIRE(!consume_at(time) && !claim());
    }
    ++s.frame; ++s.time;
    REQUIRE(publish() && echo());
    release(false);
    REQUIRE(!consume() && !mirror.epoch);
    ++s.frame; ++s.time;
    REQUIRE(publish() && echo());
    release(true);
    REQUIRE(!journal.consume(out,s.epoch,s.frame+1,s.time,s.space,chain,true,&mirror) && !mirror.epoch);
    ++s.frame; ++s.time;
    REQUIRE(publish() && echo());
    release(true);
    REQUIRE(!journal.consume(out,s.epoch,s.frame,s.time,s.space,chain,false,&mirror) && !mirror.epoch);
    ++s.frame; ++s.time;
    REQUIRE(publish() && echo());
    release(true);
    REQUIRE(!journal.consume(out,s.epoch,s.frame,s.time,s.space,handle<XrSwapchain>(8),true));
    REQUIRE(!consume());
    ++s.frame; ++s.time;
    REQUIRE(publish() && echo());
    release(true);
    journal.reset();
    REQUIRE(!consume() && !claim() && !journal.current(s.epoch));
    ++s.frame; ++s.time;
    REQUIRE(publish() && echo());
    auto late = claim();
    REQUIRE(late);
    journal.reset();
    REQUIRE(!journal.bind(*late,chain,2));
    ++s.frame; ++s.time;
    REQUIRE(publish() && echo());
    const auto first = s;
    s.frame += 4;
    ++s.time;
    REQUIRE(publish());
    REQUIRE(!journal.claim(first.epoch, first.frame, target, first.time));
    REQUIRE(!journal.render(s.epoch,s.frame,target.viewport,1,source.render_scene) && !claim());
    ++s.frame; ++s.time;
    REQUIRE(publish() && !journal.render(s.epoch,s.frame,target.viewport,0,0x456) && !echo() && !claim());
    ++s.frame; ++s.time;
    source.planar_copies = true;
    REQUIRE(publish() && echo());
    source.planar_copies = false;
    REQUIRE(progress_only(s.epoch) && planar_progress);
    REQUIRE(!progress_only(s.epoch+1) && !planar_progress);
    release(true);
    REQUIRE(!echo() && !consume());
    // Linked UE5.7: a single target / frame does not make two identical
    // echoes a stereo pair. Only the two actual renderer copies qualify.
    {
        constexpr uintptr_t wide = 0x12340, focus = 0x45670;
        bool extra{};
        const auto paired = [&](uintptr_t family, uint64_t generation=0) {
            return journal.render(s.epoch,s.frame,target.viewport,generation,source.render_scene,family,&extra);
        };
        const auto fresh = [&] {
            ++s.frame; ++s.time;
            source.linked = {{wide,focus},false,s.frame};
            source.planar_copies = true;
            REQUIRE(publish());
        };
        ++s.frame; ++s.time;
        source.linked = {{wide,focus},false,s.frame};
        REQUIRE(!publish());
        source.planar_copies = true;
        source.linked = {{wide,wide},false,s.frame};
        REQUIRE(!publish());
        source.linked = {{0,focus},false,s.frame};
        REQUIRE(!publish());
        source.linked = {{wide,focus},true,s.frame};
        REQUIRE(!publish());
        // A world restart can have two valid copies for frame 1 and only
        // an old pose. Reject the entire packet, then require a fresh pair.
        source.linked = {{wide,focus},false,1};
        REQUIRE(source.linked.valid() && !source.linked.matches(s.frame));
        REQUIRE(!publish() && !paired(wide) && !paired(focus) && !claim());
        journal.reset();
        fresh();
        REQUIRE(!paired(wide) && !extra && !claim());
        fresh();
        REQUIRE(!paired(focus) && extra && !paired(wide) && !claim());
        fresh();
        REQUIRE(!paired(wide) && !paired(wide) && !paired(focus) && !claim());
        fresh();
        REQUIRE(!paired(wide) && !paired(focus,1) && !claim());
        fresh();
        REQUIRE(!paired(wide) && !paired(wide+1) && !paired(focus) && !claim());
        fresh();
        REQUIRE(!paired(wide) && !extra && paired(focus) && extra);
        release(true);
        REQUIRE(!paired(focus) && !consume());
        fresh();
        REQUIRE(!paired(wide) && !progress_only(s.epoch) && paired(focus) && progress_only(s.epoch));
        release(true);
        REQUIRE(consume() && mirror.frame == s.frame);
        source.requires_echo = source.history_reset = true;
        temporal::Echo wide_echo{}, focus_echo{};
        wide_echo.count=focus_echo.count=2;
        wide_echo.cuts=focus_echo.cuts=2;
        for (unsigned i=0;i<4;++i) {
            auto& part = i < 2 ? wide_echo : focus_echo;
            part.tiles[i%2]=expected.expected[i].rect;
            part.states[i%2]=expected.expected[i].history;
        }
        const auto linked_echo = [&](uintptr_t family, const temporal::Echo& part) {
            return journal.render(s.epoch,s.frame,target.viewport,0,source.render_scene,family,&extra,&part);
        };
        fresh();
        REQUIRE(!linked_echo(wide,wide_echo) && !linked_echo(focus,wide_echo) && !claim());
        fresh();
        focus_echo.cuts=1;
        REQUIRE(!linked_echo(wide,wide_echo) && !linked_echo(focus,focus_echo) && !claim());
        fresh();
        focus_echo.cuts=2;
        REQUIRE(!linked_echo(wide,wide_echo) && linked_echo(focus,focus_echo) && extra);
        release(true);
        REQUIRE(consume() && mirror.frame == s.frame);
        source.requires_echo = source.history_reset = false;
        source.linked = {};
        source.planar_copies = false;
    }
    ++s.frame; ++s.time;
    REQUIRE(publish() && !publish() && !claim());
    // A recommendation change can reuse the same image dimensions and
    // handle. Never consume an old layout or reuse its mirror receipt.
    ++s.frame; ++s.time;
    REQUIRE(publish() && echo());
    release(true);
    auto smaller = query(api, handle<XrInstance>(1), 1);
    REQUIRE(smaller);
    (*smaller)[0].recommendedImageRectWidth = 832;
    (*smaller)[2].recommendedImageRectWidth = 704;
    auto old_scene = source;
    journal.configure(*smaller);
    REQUIRE(!consume() && !mirror.epoch && !echo() && !journal.current(s.epoch));
    REQUIRE(!journal.publish(old_scene));
    ++s.frame; ++s.time;
    journal.update(s);
    REQUIRE(journal.prepare(s.epoch, target.width, target.height, source));
    source.packet = expected;
    source.packet.key.sequence = s.serial;
    source.packet.key.display_time = s.time;
    source.packet.key.image_ticket = 0;
    for (size_t i = 0; i < 4; ++i) { source.packet.expected[i].rect = source.layout[i]; }
    source.observed = observe(source.packet);
    REQUIRE(journal.publish(source) && echo());
    release(true);
    REQUIRE(consume() && mirror.wide[0].w == 832 && mirror.wide[1].x == 832);
    for (size_t i = 0; i < 4; ++i) {
        const auto& sub = out.views[i].subImage;
        const auto& rect = source.layout[i];
        REQUIRE(sub.swapchain == chain && sub.imageArrayIndex == 0);
        REQUIRE(sub.imageRect.offset.x == int32_t(rect.x) && sub.imageRect.offset.y == int32_t(rect.y));
        REQUIRE(sub.imageRect.extent.width == int32_t(rect.w) && sub.imageRect.extent.height == int32_t(rect.h));
    }
    ++s.frame; ++s.time;
    journal.update(s);
    REQUIRE(journal.prepare(s.epoch, target.width, target.height, source));
    source.packet.key.sequence = s.serial;
    source.packet.key.display_time = s.time;
    source.observed = observe(source.packet);
    REQUIRE(journal.publish(source) && echo());
    release(true);
    REQUIRE(journal.resize(target.width, target.height, nullptr, {80,100}) == ViewUpdate::applied);
    REQUIRE(!consume() && !mirror.epoch && !echo() && !journal.publish(source) && !claim());

    const auto start_draw = [&] {
        ++s.frame; ++s.time;
        journal.update(s);
        REQUIRE(journal.prepare(s.epoch, target.width, target.height, source));
        source.packet.key.sequence = s.serial;
        source.packet.key.display_time = s.time;
        for (size_t i = 0; i < 4; ++i) { source.packet.expected[i].rect = source.layout[i]; }
        source.observed = observe(source.packet);
    };
    {
        start_draw();
        const StableSceneCopy snapshot{target,target.resource+1,73,true};
        REQUIRE(journal.publish(source) && echo());
        REQUIRE(journal.claim(s.epoch,s.frame,target,s.time,nullptr,nullptr,&snapshot));
        const auto history_key = [&] {
            HistoryRotation saved;
            Scene prepared{};
            REQUIRE(journal.prepare(s.epoch,target.width,target.height,prepared,false,&saved));
            temporal::Layout key{s.epoch,target.generation,target.viewport,source.render_scene,target.resource};
            saved.apply(key,target);
            return key.resource;
        };
        const auto rotate = [&] {
            start_draw();
            REQUIRE(history_key() == target.resource);
            auto rotated = snapshot;
            rotated.input.resource += 2;
            source.target = rotated.input;
            source.packet.key.resource = rotated.input.resource;
            source.observed = observe(source.packet);
            REQUIRE(journal.publish(source) && echo());
            REQUIRE(journal.claim(s.epoch,s.frame,rotated.input,s.time,nullptr,nullptr,&rotated));
            source.target = target;
            source.packet.key.resource = target.resource;
            start_draw();
            REQUIRE(history_key() == snapshot.destination);
        };
        rotate();
        REQUIRE(journal.publish(source) && echo());
        auto wrong = target;
        wrong.resource = snapshot.destination;
        REQUIRE(!journal.claim(s.epoch,s.frame,wrong,s.time,nullptr,nullptr,&snapshot));
        REQUIRE(history_key() == target.resource);
        start_draw();
        REQUIRE(journal.publish(source) && echo());
        REQUIRE(journal.claim(s.epoch,s.frame,target,s.time,nullptr,nullptr,&snapshot));
        rotate();
        journal.reset();
        start_draw();
        REQUIRE(history_key() == target.resource);
    }
    // A resize arriving between Draw and render confirmation does not
    // blank a frame, mix old and new rectangles, or make a receipt reusable.
    start_draw();
    const auto queued = source;
    REQUIRE(journal.publish(source));
    REQUIRE(journal.resize(target.width, target.height, nullptr, {100,65}) == ViewUpdate::applied);
    start_draw();
    auto mixed = source;
    mixed.packet.expected[3].rect = queued.layout[3];
    mixed.observed = observe(mixed.packet);
    REQUIRE(!journal.publish(mixed) && journal.publish(source));
    const auto next = source;
    source = queued;
    REQUIRE(echo());
    release(true);
    REQUIRE(consume() && mirror.wide[0] == queued.layout[0] && !claim());
    REQUIRE(out.views[2].subImage.imageRect.extent.width == int32_t(queued.layout[2].w));
    source = next;
    REQUIRE(queued.layout[0].w < source.layout[0].w && queued.layout[2].w > source.layout[2].w);
    REQUIRE(echo());
    release(true);
    REQUIRE(consume() && mirror.wide[0] == next.layout[0] && !consume());
    REQUIRE(!journal.claim(queued.sample.epoch, queued.sample.frame, target, queued.sample.time));
    start_draw();
    REQUIRE(journal.publish(source));
    const auto previous_layout = source.sample;
    REQUIRE(echo());
    REQUIRE(journal.resize(target.width, target.height, nullptr) == ViewUpdate::applied);
    start_draw();
    REQUIRE(journal.publish(source) && echo());
    release(true);
    REQUIRE(consume());
    REQUIRE(!journal.claim(previous_layout.epoch, previous_layout.frame, target, previous_layout.time));
    const EngineAdapter adapter{.image=Image::development58};
    Draw draw{.adapter=&adapter};
    draw.counted = draw.trial = true;
    for (int i=0; i<4; ++i) {
        REQUIRE(draw.claim(draw.rects,i) && draw.claim(draw.offsets,i) &&
                draw.claim(draw.projections,i) && draw.claim(draw.passes,i));
    }
    REQUIRE(draw.complete());
    REQUIRE(!draw.claim(draw.rects,1) && !draw.complete());
    REQUIRE(!draw.claim(draw.offsets,-1) && !draw.claim(draw.passes,4));
}

void native_scene_before_switch() {
    Session startup{};
    NativeCopy early{&startup.verified_pair};
    REQUIRE(!startup.defer_initial_scene(early));
    startup.cold_native_target = true;
    REQUIRE(!startup.defer_initial_scene({}));
    REQUIRE(startup.defer_initial_scene(early));
    REQUIRE(!startup.defer_initial_scene(early) && !startup.verified_pair.ready());
    startup.verified_pair.retire();
    REQUIRE(!startup.defer_initial_scene(early));
    startup.cold_native_target = true;
    REQUIRE(startup.verified_pair.confirm(startup.verified_pair.ticket()));
    REQUIRE(!startup.defer_initial_scene({&startup.verified_pair, startup.verified_pair.pending()}));
    REQUIRE(!startup.defer_initial_scene(early) && !startup.verified_pair.ready());

    PairProof pair, other;
    REQUIRE(!pair.ready() && !pair.pending() && !pair.presented(pair.ticket()));
    REQUIRE(pair.confirm(pair.ticket()) && pair.load() && !pair.ready());
    const auto chain = reinterpret_cast<XrSwapchain>(uintptr_t{11});
    NativeCopy copy{&pair, pair.pending(), chain, 2048, 768};
    XrCompositionLayerProjectionView views[2]{};
    for (int i = 0; i < 2; ++i) {
        views[i].type = XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW;
        views[i].subImage = {chain, {{i * 1024 + 1, 1}, {1022,766}}, 0};
    }
    XrCompositionLayerProjection scene{XR_TYPE_COMPOSITION_LAYER_PROJECTION};
    scene.viewCount = 2;
    scene.views = views;
    auto dummy = scene;
    std::array<XrCompositionLayerBaseHeader*,2> layers{
        reinterpret_cast<XrCompositionLayerBaseHeader*>(&dummy),
        reinterpret_cast<XrCompositionLayerBaseHeader*>(&scene)};
    const auto accept = [&] { return copy.confirm(pair, XR_SUCCESS, scene, layers); };
    REQUIRE(!copy.confirm(pair, XR_SUCCESS, scene, {}));
    REQUIRE(!copy.confirm(pair, XR_SUCCESS, scene, std::span{layers}.first(1)));
    REQUIRE(!copy.confirm(pair, XR_ERROR_LAYER_INVALID, scene, layers));
    REQUIRE(!copy.confirm(pair, XR_SESSION_LOSS_PENDING, scene, layers));
    REQUIRE(other.confirm(other.ticket()) && !copy.confirm(other, XR_SUCCESS, scene, layers));
    scene.viewCount = 1;
    REQUIRE(!accept());
    scene.viewCount = 2;
    auto& right = views[1].subImage;
    right.swapchain = reinterpret_cast<XrSwapchain>(uintptr_t{12});
    REQUIRE(!accept());
    right.swapchain = chain;
    right.imageArrayIndex = 1;
    REQUIRE(!accept());
    right.imageArrayIndex = 0;
    for (const int x : {0, 1023, 1027, INT32_MAX}) {
        right.imageRect.offset.x = x;
        REQUIRE(!accept());
    }
    right.imageRect.offset.x = 1025;
    right.imageRect.extent.height = 0;
    REQUIRE(!accept());
    right.imageRect.extent.height = 766;
    copy.width = 2047;
    REQUIRE(!accept());
    copy.width = 2048;
    copy.color = XR_NULL_HANDLE;
    REQUIRE(!accept() && !pair.ready());
    copy.color = chain;
    pair.retire(); // Resize or session loss after the copy but before xrEndFrame.
    REQUIRE(pair.confirm(pair.ticket()) && !accept() && !pair.ready());
    copy.ticket = pair.pending();
    REQUIRE(accept() && pair.ready() && !pair.pending() && !accept());
    pair.retire();
    REQUIRE(!pair.ready() && !pair.load() && !accept());
}

void live_switch() {
    native_scene_before_switch();
    PairProof proof;
    const auto previous = proof.ticket();
    REQUIRE(!proof.load() && !proof.confirm(0));
    proof.retire();
    REQUIRE(!proof.confirm(previous) && !proof.load());
    REQUIRE(proof.confirm(proof.ticket()) && proof.load());
    const auto confirmed = proof.ticket();
    proof.retire();
    REQUIRE(!proof.confirm(confirmed) && !proof.load());
    REQUIRE(proof.confirm(proof.ticket()) && !proof.confirm(previous) && proof.load());

    NativeReturn gate;
    gate.arm();
    const auto first = gate.ticket();
    REQUIRE(first && !gate.accept(7, 1, 0));
    gate.rendered(first, 7, 1, 0, false);
    REQUIRE(!gate.accept(7, 1, 0));
    gate.rendered(first, 8, 1, 0, true);
    REQUIRE(!gate.accept(8, 1, 1) && !gate.accept(8, 2, 0) && !gate.accept(9, 1, 0));
    gate.rendered(first, 8, 1, 0, true);
    REQUIRE(!gate.accept(8, 1, 0));
    gate.arm();
    gate.rendered(first, 9, 1, 0, true);
    REQUIRE(!gate.accept(9, 1, 0));
    gate.rendered(gate.ticket(), 9, 1, 0, true);
    REQUIRE(gate.accept(9, 1, 0) && !gate.ticket() && !gate.accept(9, 1, 0));
    Switch c;
    REQUIRE(!c.stopped(true) && !c.exited() && !c.starting());
    REQUIRE(c.request(true) && !c.request(false) && !c.leaving(false));
    REQUIRE(c.phase() == Change::idle && Input{&c});
    for (bool direction : {true, false, true, false}) {
        REQUIRE(c.request(direction) && c.requested() && c.leaving(true));
        REQUIRE(!Input{&c} && !c.starting() && !c.request(!direction));
        REQUIRE(c.stopped(true) && !c.stopped(true) && !c.starting());
        REQUIRE(c.exited() && !c.exited() && !Input{&c});
        REQUIRE(c.starting() && !c.starting() && c.destination() == direction);
        REQUIRE(!Input{&c} && !c.request(direction));
        c.began(true);
        REQUIRE(c.phase() == Change::idle && Input{&c});
    }
    REQUIRE(c.request(true) && c.leaving(true) && !c.exited());
    REQUIRE(c.phase() == Change::failed && !c.starting() && !c.request(false));
    Switch stop_failed;
    REQUIRE(stop_failed.request(false) && stop_failed.leaving(true) && !stop_failed.stopped(false));
    REQUIRE(!stop_failed.exited() && !stop_failed.starting());
    Switch begin_failed;
    REQUIRE(begin_failed.request(true) && begin_failed.leaving(true) && begin_failed.stopped(true));
    REQUIRE(begin_failed.exited() && begin_failed.starting());
    begin_failed.began(false);
    REQUIRE(begin_failed.phase() == Change::failed && !Input{&begin_failed});
}

#if defined(UEVR_QV_CLIENT_PREVIEW)
void layer_client() {
    using namespace quad_views_foveated;
    struct Mock {
        Settings current{.4f,1.1f,.5f,.45f,.33f,.31f,0.f,-.04f,.3f,false};
        bool online{true}, can_set{true}, details{true};
        unsigned requests{}, writes{};
        bool getSettings(Settings& out) { out = current; return online; }
        bool setSettings(const Settings& in) {
            ++requests;
            if (!can_set) { return false; }
            current = in;
            ++writes;
            return true;
        }
        bool getDetails(const Settings&, Details&) const { return details; }
    } client;
    LayerPanel panel;
    bool fits = false;
    const auto edit = [&](bool write, bool extension = true) {
        return transact<Settings, Details>(client, panel, write, extension, [&](const Details&) { return fits; });
    };
    using enum LayerResult;
    REQUIRE(edit(true) == stale);
    REQUIRE(edit(false) == idle && panel.prior && panel.edit == *panel.prior);
    REQUIRE(edit(true) == idle && !client.requests);
    panel.edit.offset = -.15f;
    panel.edit.sharpening = .7f;
    panel.edit.tint = true;
    REQUIRE(edit(true,false) == sent && client.writes == 1);
    REQUIRE(client.current.debugFocusView && client.current.sharpenFocusView == .7f &&
            client.current.verticalFixedOffset == -.15f && client.current.verticalFocusOffset == -.04f);
    panel.edit.wide = .35f;
    REQUIRE(edit(true,false) == unsupported);
    REQUIRE(edit(true) == no_space && panel.prior->wide == .4f);
    client.details = false;
    REQUIRE(edit(true) == unavailable);
    client.details = fits = true;
    client.online = false;
    REQUIRE(edit(true) == unavailable);
    client.online = true;
    client.current.focusMultiplier = 1.2f;
    REQUIRE(edit(true) == stale && client.requests == 1);
    REQUIRE(edit(false) == idle);
    panel.edit.horizontal = std::numeric_limits<float>::quiet_NaN();
    REQUIRE(edit(true) == unsupported);
    panel.edit.horizontal = .4f;
    client.can_set = false;
    REQUIRE(edit(true) == unavailable && panel.prior->horizontal == .5f);
    client.can_set = true;
    client.current.verticalFocusSection = .36f;
    REQUIRE(edit(true) == requested && client.writes == 2 && client.current.horizontalFixedSection == .4f &&
            client.current.verticalFocusSection == .36f);
    client.current.verticalFocusSection = std::numeric_limits<float>::infinity();
    REQUIRE(edit(false) == unavailable && client.requests == 3);
}
#endif

void exposure_handoff() {
    REQUIRE(ExposureInputs::stack_options(0x1100,0x10a0,0x1000,0x1300));
    REQUIRE(!ExposureInputs::stack_options(0x1101,0x10a0,0x1000,0x1300));
    REQUIRE(!ExposureInputs::stack_options(0x1040,0x10a0,0x1000,0x1300));
    REQUIRE(!ExposureInputs::stack_options(0x1280,0x10a0,0x1000,0x1300));
    ExposureInputs pair;
    REQUIRE(pair.accept(false,0,10,20,30,0,1,0));
    REQUIRE(!pair.accept(false,0,11,20,31,0,1,1));
    REQUIRE(pair.accept(false,0,11,20,31,0,2,1));
    REQUIRE(pair.matches(20,2,1,11,31) && !pair.matches(20,4,1,11,31));
    ExposureInputs trial;
    REQUIRE(!trial.accept(true,1,10,20,30,91,1,0)); // game supplied its own exposure
    REQUIRE(!trial.accept(true,1,10,20,30,0,1,1));
    REQUIRE(trial.accept(true,1,10,20,30,0,1,0));
    REQUIRE(!trial.accept(true,1,11,20,31,0,1,1)); // missing pass
    REQUIRE(!trial.accept(true,3,11,20,30,0,1,1)); // duplicate temporal history
    REQUIRE(!trial.accept(true,3,11,21,31,0,1,1)); // family changed
    REQUIRE(!trial.accept(true,3,11,20,31,0,2,1)); // secondary instead of independent primary
    for (int i=1; i<4; ++i) {
        REQUIRE(trial.accept(true,uint8_t((2u<<i)-1),10+i,20,30+i,0,1,i));
    }
    REQUIRE(!trial.accept(true,15,14,20,34,0,1,4));
    REQUIRE(!trial.matches(21,4,1,11,31) && !trial.matches(20,4,1,11,30));
    for (int i=0; i<4; ++i) {
        REQUIRE(trial.matches(20,4,i,10+i,30+i));
        REQUIRE(exposure_matches(true,trial.states[0],30));
    }
}

void layer_files(const std::filesystem::path& directory) {
    constexpr auto key = L"XR_API_LAYER_PATH";
    constexpr auto mask = L"DISABLE_XR_APILAYER_MBUCCHIA_quad_views_foveated";
    constexpr auto other = L"DISABLE_XR_APILAYER_TEST_unrelated";
    // Test process only. No call to xrCreateInstance or access to a headset.
    SetEnvironmentVariableW(mask, nullptr);
    SetEnvironmentVariableW(other, L"kept");
    SetEnvironmentVariableW(key,L"existing");
    LayerScope scope;
    REQUIRE(!scope.prepare(directory));
    SetEnvironmentVariableW(key,nullptr);
    SetEnvironmentVariableW(L"XR_ENABLE_API_LAYERS",L"external");
    REQUIRE(!scope.prepare(directory));
    REQUIRE(!GetEnvironmentVariableW(mask,nullptr,0));
    SetEnvironmentVariableW(L"XR_ENABLE_API_LAYERS",nullptr);
    REQUIRE(!scope.prepare(directory/"absent"));
    if (!scope.prepare(directory)) {
        HANDLE token{};
        TOKEN_ELEVATION elevation{};
        DWORD size{};
        REQUIRE(OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token));
        REQUIRE(GetTokenInformation(token, TokenElevation, &elevation, sizeof(elevation), &size));
        CloseHandle(token);
        REQUIRE(elevation.TokenIsElevated);
        return;
    }
    REQUIRE(scope.owns_path());
    wchar_t value[16]{};
    REQUIRE(GetEnvironmentVariableW(mask,value,16)==1 && value[0]==L'1');
    REQUIRE(GetEnvironmentVariableW(other,value,16)==4 && std::wstring_view(value)==L"kept");
    SetEnvironmentVariableW(key,L"another-owner");
    scope.reset();
    REQUIRE(!GetEnvironmentVariableW(mask,nullptr,0));
    REQUIRE(GetEnvironmentVariableW(key,nullptr,0)==14);
    SetEnvironmentVariableW(key,nullptr);
    REQUIRE(scope.prepare(directory));
    SetEnvironmentVariableW(mask,L"someone-else");
    REQUIRE(!scope.owns_path());
    scope.reset();
    REQUIRE(!GetEnvironmentVariableW(key,nullptr,0));
    REQUIRE(GetEnvironmentVariableW(mask,value,16)==12 && std::wstring_view(value)==L"someone-else");
    REQUIRE(scope.prepare(directory) && scope.owns_path());
    scope.reset();
    REQUIRE(GetEnvironmentVariableW(mask,value,16)==12 && std::wstring_view(value)==L"someone-else");
    SetEnvironmentVariableW(mask,L"");
    REQUIRE(scope.prepare(directory) && scope.owns_path());
    scope.reset();
    REQUIRE(GetEnvironmentVariableW(mask,nullptr,0)==1);
    SetEnvironmentVariableW(mask,nullptr);
    REQUIRE(scope.prepare(directory));
    REQUIRE(!create_candidate(scope, XrInstanceCreateInfo{XR_TYPE_INSTANCE_CREATE_INFO}));
    REQUIRE(!scope.owns_path() && !GetEnvironmentVariableW(key,nullptr,0));
    REQUIRE(!GetEnvironmentVariableW(mask,nullptr,0));
    { LayerScope rollback; REQUIRE(rollback.prepare(directory)); }
    REQUIRE(!GetEnvironmentVariableW(mask,nullptr,0) && !GetEnvironmentVariableW(key,nullptr,0));
    REQUIRE(GetEnvironmentVariableW(other,value,16)==4 && std::wstring_view(value)==L"kept");
}
}

int main(int argc, char** argv) {
    chained57_contracts();
    slate_load_contracts();
    cinematic_pair_contracts();
    rotating_output_history();
    temporal_contracts();
    legacy_product_contracts();
    media_layers();
    startup();
    frames();
    protocol();
    baseball_alignment();
    view_changes();
    forecast_cadence();
    frame_journal();
    live_switch();
    exposure_handoff();
#if defined(UEVR_QV_CLIENT_PREVIEW)
    layer_client();
#endif
    if (argc==2) { layer_files(argv[1]); }
    std::printf("PASS: %d Quad contract and OpenXR dispatch checks\n",checks);
}
