#pragma once
#include <cstdint>

namespace uevr::quadview::indexed {

// Source-level requirements only. A route can narrow a review or explain a
// rejection. It cannot select offsets, an ABI, or an adapter for a live game.
enum class Construction { unknown, single, after_extensions, around_extensions };
enum class Handoff { unknown, resolve, scalar_srv, tracked_srv };

struct Requirements {
    Construction builder{};
    Handoff present{};
    bool all_views{}, depth_target{};

    constexpr bool paired_exposure() const {
        return builder == Construction::single || builder == Construction::after_extensions;
    }
    constexpr bool needs_cull_pair() const {
        // Non-instanced SetupViewFrustum still requests the mono pair up to
        // 5.5. From 5.6 the calls require bIsSinglePassStereo, unsupported here.
        return builder == Construction::single || builder == Construction::after_extensions;
    }
};

constexpr Requirements requirements(unsigned minor) {
    if (minor == 0) { return {Construction::single,Handoff::resolve}; }
    if (minor <= 5) { return {Construction::after_extensions,Handoff::scalar_srv,minor >= 4,minor >= 5}; }
    if (minor <= 7) { return {Construction::around_extensions,Handoff::tracked_srv,true,true}; }
    return {};
}

constexpr const char* missing_layout(unsigned minor) {
    const auto r = requirements(minor);
    switch (r.builder) {
    case Construction::single: return "Native: UE5.0 self-resolve and D3D12 submission not verified";
    case Construction::after_extensions:
        if (r.depth_target) { return "Native: UE5.5 depth target, AllViews and handoff not verified"; }
        if (r.all_views) { return "Native: UE5.4 AllViews, stereo pairs and handoff not verified"; }
        return "Native: indexed stereo pairs, mono culling and scalar SRV handoff not verified";
    case Construction::around_extensions:
        return "Native: linked builder, explicit exposure and tracked SRV handoff not verified";
    default: return "Native: indexed stereo contract unknown";
    }
}

// UE's indexed, implicit exposure path uses two primary/secondary pairs.
// Only call with independently verified field locations and pass values.
constexpr int primary_index(int view) { return view & ~1; }
struct ViewIdentity {
    int32_t pass{}, index{}, primary{};
    constexpr bool matches(int i) const {
        return i >= 0 && i < 4 && index == i && primary == primary_index(i) && pass == 1+(i&1);
    }
};
static_assert(sizeof(ViewIdentity) == 12);

struct CullSequence {
    uint8_t queries{};

    constexpr int consume(uintptr_t caller_rva, uintptr_t offset_rva, uintptr_t projection_rva,
                          bool projection, uint8_t offsets, uint8_t rects, uint8_t projections, uint8_t passes) {
        if (!offset_rva || !projection_rva || offset_rva == projection_rva || queries >= 8 ||
            (queries & 1u) != unsigned(projection) || caller_rva != (projection ? projection_rva : offset_rva)) {
            return -1;
        }
        const unsigned view = queries / 2;
        const unsigned mask = (2u << view) - 1;
        if (offsets != mask || rects != mask || projections != mask || passes != mask) { return -1; }
        ++queries;
        return int(view & 1);
    }
    constexpr bool complete() const { return queries == 8; }
};
} // namespace uevr::quadview::indexed
