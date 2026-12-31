#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include "ProSpiNativeCode.hpp"

namespace uevr::prospi::crowd {
// eBaseball 2.4.0, Win64 only. In this proxy, GetDynamicMeshElements
// allocates a new mesh per section but always passes index 0 to AddMesh.
inline constexpr uint32_t proxy_table = 0x7b651a8;
inline constexpr uint32_t gather = 0x32eacd0;
inline constexpr uint32_t bind_index = 0x32eb111;
inline constexpr native_code::Proof contract[]{
    {gather, "4c8bdc554881ece000000080b98c01000000488be90f849904000041f6402c08488b02488b0848894c24780f8483040000"},
    {0x32eaf02, "e8b95672ff488bf0488b4424788b887c02000085c97923"}, // allocate, shadow index
    {0x32eaf3c, "3b8de00300000f8ddc010000"}, // same cascade count as world cull
    {0x32eb0b0, "4c8bc6480f45c8498d460833d2836154fa83"}, // mesh and index arguments
    {bind_index, "488b8c2410010000e8f222d4018b5c2458eb05"}, // collector, AddMesh
    {0x32eb184, "4881c4e00000005dc3"},
    {0x502d410, "895424104c8bdc5357415441554883ec48458b90b4000000498bf849896b084c8be9498973184863f2410fbae21073434c8d4970"},
    {0x3d877b8, "488d59704d8bf9486373184d8bf0488bea488bf98d"}, // collector.Views inline storage
    {0x3d877e1, "488b43104885c0480f45d848892cf3"},
    {0x32e7eac, "4c8d855006000041be01000000488d55e8488b01448974242889742420"}, // stop before optional cull hook
};

template<class Read>
bool verified(Read read, uintptr_t base, uint32_t size, uint32_t stamp) {
    if (size != 0x3365b000 || stamp != 1794475923u) { return false; }
    for (auto proof : contract) {
        if (!native_code::matches(read,base,size,proof)) { return false; }
    }
    uintptr_t slot{};
    return read(base+proxy_table+0x58,&slot,sizeof(slot)) && slot == base+gather;
}

struct Family {
    uintptr_t data{};
    int32_t count{}, capacity{};
    uintptr_t mode{}, target{}, scene{};
};
struct CollectorViews {
    uintptr_t first[2]{}, external{};
    int32_t count{}, capacity{};
};
static_assert(offsetof(Family,target)==0x18 && offsetof(CollectorViews,count)==0x18);

struct View {
    uintptr_t owner{}, state{};
    int32_t shadow{}, pass{};
    uint16_t capture{};
};

// All identities are borrowed only during this proxy's synchronous call.
// Retain Unreal's visibility decisions and never add shadow/capture views.
template<class Read>
uint32_t destinations(Read read, uintptr_t viewport, uintptr_t family, uintptr_t views,
                      uintptr_t collector, uint32_t mask, bool four) {
    if (!viewport || family != views || !family || !collector || !(mask & ~1u)) { return 0; }
    Family f{};
    CollectorViews c{};
    if (!read(family,&f,sizeof(f)) || !f.data || !f.scene || f.target != viewport ||
        (f.count != 2 && !(four && f.count == 4)) || f.capacity < f.count ||
        mask >> f.count || !read(collector+0x70,&c,sizeof(c)) || c.count != f.count ||
        c.capacity < c.count || (c.count > 2 && !c.external)) { return 0; }
    std::array<uintptr_t,4> src{}, copy{}, histories{};
    const auto bytes = sizeof(uintptr_t)*f.count;
    if (!read(f.data,src.data(),bytes)) { return 0; }
    if (c.external) {
        if (!read(c.external,copy.data(),bytes)) { return 0; }
    } else {
        copy[0]=c.first[0]; copy[1]=c.first[1];
    }
    for (int i=0;i<f.count;++i) {
        const auto p=src[i];
        View v{};
        if (!p || p != copy[i] || !read(p,&v.owner,sizeof(v.owner)) || v.owner != family ||
            !read(p+8,&v.state,sizeof(v.state)) || !v.state ||
            !read(p+0x27c,&v.shadow,sizeof(v.shadow)) || v.shadow != -1 ||
            !read(p+0xaf0,&v.pass,sizeof(v.pass)) || v.pass != i+1 ||
            !read(p+0xda0,&v.capture,sizeof(v.capture)) || v.capture) { return 0; }
        for (int j=0;j<i;++j) { if (histories[j] == v.state) { return 0; } }
        histories[i]=v.state;
    }
    return mask & ~1u;
}

struct Binding {
    uintptr_t proxy{}, collector{};
    unsigned index{}, batches{};
    bool accepts(uintptr_t current_proxy, uintptr_t current_collector, uintptr_t original_index,
                 uintptr_t mesh, uintptr_t allocated_mesh) const {
        return proxy && current_proxy == proxy && collector && current_collector == collector &&
            index < 4 && !original_index && mesh && mesh == allocated_mesh;
    }
};
} // namespace uevr::prospi::crowd
