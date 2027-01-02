#pragma once
#include "QuadEngine.hpp"
#include "Quad427Optics.hpp"
#include "QuadSession.hpp"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <memory>

namespace sdk { class FSceneViewFamily; }
namespace uevr::quadview {

// AHUD may replace this vtable entry even after its option is toggled
// back off. Never follow an unknown replacement to discover the target.
constexpr bool verified_viewport_getter(uintptr_t address, uintptr_t current, uintptr_t expected,
                                        uintptr_t installed, uintptr_t hook, uintptr_t original) noexcept {
    if (!address || !current || !expected) { return false; }
    if (address != installed) { return current == expected; }
    return hook && hook != expected && current == hook && original == expected;
}

// LayoutPlayers zeroes *all* four values for a player with no viewport.
// Compare the bits, not floats: reject NaNs, tiny split rects and -0.
struct LegacyPlayerRect {
    uintptr_t client{};
    uint32_t x{}, y{}, w{}, h{};
    constexpr bool full_and_dormant(uintptr_t owner, const LegacyPlayerRect& other) const noexcept {
        return owner && client == owner && other.client == owner &&
            !x && !y && w == 0x3f800000u && h == 0x3f800000u &&
            !other.x && !other.y && !other.w && !other.h;
    }
};
static_assert(sizeof(LegacyPlayerRect) == 0x18);

// One rendering ULocalPlayer only. Native is observation-only; a subsequent
// four-view Draw must prove its own distinct histories from scratch.
struct ExposureInputs {
    uintptr_t family{};
    std::array<uintptr_t,4> views{}, states{};
    unsigned count{};

    static bool stack_options(uintptr_t address, uintptr_t caller, uintptr_t low, uintptr_t high) {
        return address && address % alignof(uintptr_t) == 0 && caller >= low &&
            address > caller && address < high && high - address >= 0x1c8;
    }

    bool accept(bool four, uint8_t passes, uintptr_t view, uintptr_t owner, uintptr_t state,
                uintptr_t override_state, int32_t pass, int32_t index) {
        if (!view || !owner || !state || override_state || count >= (four ? 4u : 2u) ||
            index != static_cast<int32_t>(count) || (count && owner != family) ||
            pass != (four || !count ? 1 : 2) ||
            (four && passes != ((2u << count) - 1))) { return false; }
        for (unsigned i = 0; i < count; ++i) {
            if (states[i] == state || views[i] == view) { return false; }
        }
        family = owner;
        views[count] = view;
        states[count++] = state;
        return true;
    }

    bool matches(uintptr_t owner, int n, int i, uintptr_t view, uintptr_t state) const {
        return owner == family && (n == 2 || n == 4) && int(count) == n &&
            i >= 0 && i < n && views[i] == view && states[i] == state;
    }
};

// UE5.2 FOpenXRHMD uses the union only for the monoscopic cull query.
// The four display projections still come from the individual XrViews.
inline XrFovf culling_fov(const Views& views) {
    XrFovf result{};
    for (const auto& v : views) {
        result.angleLeft = (std::min)(result.angleLeft,v.fov.angleLeft);
        result.angleRight = (std::max)(result.angleRight,v.fov.angleRight);
        result.angleUp = (std::max)(result.angleUp,v.fov.angleUp);
        result.angleDown = (std::min)(result.angleDown,v.fov.angleDown);
    }
    return result;
}

struct Draw {
    const EngineAdapter* adapter{};
    std::shared_ptr<Session> session;
    uintptr_t viewport{}, player{};
    Target target{};
    HistoryRotation history{};
    Scene scene{};
    std::array<std::array<double, 6>,2> before{}, after{};
    std::array<Matrix,4> matrices{};
    std::array<uintptr_t,4> histories{};
    int requested_aa{};
    uint64_t native_ticket{};
    uint32_t native_frame{};
    shipping427::Resolve resolved{};
    std::array<uintptr_t,4> legacy_owners{};
    LocalStates local_states{};
    ExposureInputs exposure{};
    std::array<uintptr_t,4> source_views{};
    uintptr_t planar_family{};
    // Game-thread only, valid for a single CreateLinkedSceneRenderers call.
    uintptr_t wide_source{}, focus_source{};
    bool focus_seen{};
    bool renderer_verified{};
    std::array<Slot,4> readback{};
    bool trial{}, counted{}, failed{}, family_seen{}, verified{};
    bool dormant_player{}, dormant_counted{};
    const char* rejection{};
    uintptr_t image_base{};
    indexed::CullSequence cull{};
    std::optional<Matrix> culling_matrix{};
    uint8_t offsets{}, rects{}, projections{}, passes{};
    float near_plane{};

    bool building() const { return counted && trial; }
    int ordinal(int argument) const {
        if (!adapter->legacy_passes()) { return argument; }
        return argument >= 1 && argument <= 4 ? argument - 1 : -1;
    }
    // On UE4 these point at three floats, not three doubles. Keep the raw
    // argument unchanged for the normal pose pipeline and mod callbacks.
    std::array<double,6> pose(const void* rotation, const void* location) const {
        std::array<double,6> result{};
        if (adapter->legacy_passes()) {
            std::array<float,6> v{};
            std::memcpy(v.data(),rotation,3*sizeof(float));
            std::memcpy(v.data()+3,location,3*sizeof(float));
            std::copy(v.begin(),v.end(),result.begin());
        } else {
            std::memcpy(result.data(),rotation,3*sizeof(double));
            std::memcpy(result.data()+3,location,3*sizeof(double));
        }
        return result;
    }
    void apply_pose(unsigned eye, void* rotation, void* location) const {
        const auto& a = after[eye];
        if (adapter->legacy_passes()) {
            std::array<float,6> v{};
            std::transform(a.begin(),a.end(),v.begin(),[](double x) { return float(x); });
            std::memcpy(rotation,v.data(),3*sizeof(float));
            std::memcpy(location,v.data()+3,3*sizeof(float));
        } else {
            std::memcpy(rotation,a.data(),3*sizeof(double));
            std::memcpy(location,a.data()+3,3*sizeof(double));
        }
    }
    void apply_projection(unsigned index, const Matrix& value, void* dst) {
        if (adapter->legacy_passes()) {
            std::array<float,16> v{};
            std::transform(value.begin(),value.end(),v.begin(),[](double x) { return float(x); });
            std::copy(v.begin(),v.end(),matrices[index].begin());
            std::memcpy(dst,v.data(),sizeof(v));
        } else {
            matrices[index] = value;
            std::memcpy(dst,value.data(),sizeof(Matrix));
        }
    }
    // Identify the physical eye from Unreal's final view origin, not the
    // ordinal we requested. Refuse ambiguous, unshifted and nonfinite views.
    uint64_t physical_eye(const std::array<double,3>& origin) const {
        uint64_t token{};
        for (unsigned eye = 0; eye < after.size(); ++eye) {
            bool matches = true;
            for (unsigned axis = 0; axis < 3; ++axis) {
                const auto delta = origin[axis] - after[eye][axis + 3];
                if (!std::isfinite(delta) || std::abs(delta) > 0.00001) { matches = false; break; }
            }
            if (!matches) { continue; }
            if (token) { return 0; }
            token = eye + 1;
        }
        return token;
    }
    bool claim(uint8_t& mask, int index) {
        if (index < 0 || index >= 4 || (mask & (1u << index))) {
            if (!failed) {
                rejection = &mask == &rects ? "Unexpected view rectangle request" :
                    &mask == &offsets ? "Unexpected eye offset request" :
                    &mask == &projections ? "Unexpected projection request" : "Unexpected stereo pass request";
            }
            failed = true;
            return false;
        }
        mask |= uint8_t(1u << index);
        return true;
    }
    // Indexed stereo builds a culling frustum for each non-instanced view. Replay
    // the corresponding wide pose, never run the pose pipeline again.
    int culling_eye(int index, uintptr_t caller, bool projection_query) {
        if (index != -1 || !building() || failed || family_seen || !image_base || !adapter ||
            !adapter->indexed_pairs() || caller <= image_base) { return -1; }
        const auto& sites = adapter->indexed_sites;
        return cull.consume(caller-image_base,sites.cull_offset_return,sites.cull_projection_return,
                            projection_query,offsets,rects,projections,passes);
    }
    bool complete() const {
        return building() && adapter && !failed && offsets == 15 && rects == 15 && projections == 15 && passes == 15 &&
            (!adapter->indexed_pairs() || cull.complete());
    }
    bool accept_dormant_count() {
        if (!dormant_player || dormant_counted || !counted || failed ||
            family_seen || (trial && !complete())) { return false; }
        dormant_counted = true;
        return true;
    }
};

bool verify_source_views(sdk::FSceneViewFamily& family, Draw& draw);
// The renderer only gets the Draw during synchronous game-thread construction.
inline thread_local Draw* draw{};
} // namespace uevr::quadview
