#pragma once
#include "QuadEngine.hpp"

namespace uevr::quadview::indexed {
constexpr bool aligned(uintptr_t address, uintptr_t last) {
    return address >= 0x10000 && address % alignof(uintptr_t) == 0 &&
        address <= UINTPTR_MAX - last - sizeof(uintptr_t);
}

// ULocalPlayer subclasses may replace either virtual. Check the actual player
// before allowing Draw to ask it for more than two views.
template<class Read>
bool player(const EngineAdapter& adapter, uintptr_t base, uintptr_t object, Read&& read) {
    const auto& sites = adapter.indexed_sites;
    const auto slot = adapter.pair_layout().init_slot;
    struct Slots { uintptr_t init{}, calc{}; } slots{};
    uintptr_t table{};
    return slot && base && sites.init && sites.calc && aligned(object,0xdc) && read(object,table) &&
        aligned(table,slot+sizeof(uintptr_t)) && read(table+slot,slots) &&
        slots.init == base+sites.init && slots.calc == base+sites.calc;
}

template<class Read>
bool history(const LocalStates& states, unsigned index, uintptr_t expected, Read&& read) {
    uintptr_t actual{};
    return index < 4 && expected && aligned(states.data,3*0x38+8) &&
        read(states.data+index*0x38+8,actual) && actual == expected;
}

// The two indexed builds expose the same resolved AA and method fields,
// at different locations in FSceneView.
struct Resolve {
    uint32_t aa{}, method{};
    constexpr bool spatial() const { return aa <= 1 && method == 0; }
    constexpr bool matches(int temporal) const {
        // Standard TAA at 1:1, not TAAU. UE selects TemporalUpscale for
        // TSR even with both resolution fractions exactly 1.0.
        return temporal == 0 ? spatial() : temporal == 2 ? aa == 2 && method == 0 :
               temporal == 4 && aa == 4 && method == 1;
    }
};
static_assert(sizeof(Resolve) == 8);

// An unscaled output rect alone does not prove that every intermediate
// screen pass sampled the same tile. Check the real driver as well as the CVar.
struct FixedDriver {
    uintptr_t table{}, family{};
    float fraction{}, upper{};
};
static_assert(sizeof(FixedDriver) == 24);

template<class Read>
bool fixed_output(const EngineAdapter& adapter, uintptr_t base, uintptr_t family,
                  uintptr_t driver, Read&& read) {
    const auto& sites = adapter.indexed_sites;
    const auto offset = adapter.pair_layout().secondary_fraction;
    FixedDriver data{};
    float secondary{};
    return offset && base && sites.percentage_table && aligned(family,offset) && aligned(driver,16) &&
        read(driver,data) && data.table > base && data.table-base == sites.percentage_table &&
        data.family == family && data.fraction == 1.f && data.upper == 1.f &&
        read(family+offset,secondary) && secondary == 1.f;
}

// In these builds TrackedAccess is a scalar ERHIAccess, not an access/pipelines pair.
// Require both SRV bits alone, and the direct FD3D12Resource owner, not a
// texture reference, fallback image, or the DXGI back buffer.
template<class Read>
bool scene(const EngineAdapter& adapter, uintptr_t base, uintptr_t texture, uintptr_t table,
           uintptr_t resource, Read&& read) {
    const auto& sites = adapter.indexed_sites;
    uint32_t access{};
    uintptr_t getter{}, owner{}, native{};
    return adapter.indexed_pairs() && base && sites.texture_table && sites.texture_getter && table == base+sites.texture_table &&
        aligned(table,0x20) && aligned(texture,0xb8) && aligned(resource,0) &&
        read(table+0x20,getter) && getter == base+sites.texture_getter &&
        read(texture+0x18,access) && access == 0x30 &&
        read(texture+0xb8,owner) && aligned(owner,0x20) && read(owner+0x20,native) && native == resource;
}
} // namespace uevr::quadview::indexed
