#pragma once
#include "QuadEngine.hpp"
#include "QuadSession.hpp"
#include <cmath>
#include <memory>

namespace sdk { class FSceneViewFamily; }
namespace uevr::quadview {

// One ULocalPlayer Draw only. Native is observation-only; a subsequent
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

struct Draw {
    const EngineAdapter* adapter{};
    std::shared_ptr<Session> session;
    uintptr_t viewport{}, player{};
    Target target{};
    Scene scene{};
    std::array<std::array<double, 6>,2> before{}, after{};
    std::array<Matrix,4> matrices{};
    std::array<uintptr_t,4> histories{};
    ExposureInputs exposure{};
    std::array<uintptr_t,4> source_views{};
    uintptr_t planar_family{};
    // Game-thread only, valid for a single CreateLinkedSceneRenderers call.
    uintptr_t wide_source{}, focus_source{};
    bool focus_seen{};
    bool renderer_verified{};
    std::array<Slot,4> readback{};
    bool trial{}, counted{}, failed{}, family_seen{}, verified{};
    uint8_t offsets{}, rects{}, projections{}, passes{};
    float near_plane{};

    bool building() const { return counted && trial; }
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
            failed = true;
            return false;
        }
        mask |= uint8_t(1u << index);
        return true;
    }
    bool complete() const {
        return building() && !failed && offsets == 15 && rects == 15 && projections == 15 && passes == 15;
    }
};

bool verify_source_views(sdk::FSceneViewFamily& family, Draw& draw);
// The renderer only gets the Draw during synchronous game-thread construction.
inline thread_local Draw* draw{};
} // namespace uevr::quadview
