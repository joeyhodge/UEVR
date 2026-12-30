#pragma once
#include "QuadEngine.hpp"
#include "QuadSession.hpp"
#include <cmath>
#include <memory>

namespace uevr::quadview {

struct Draw {
    const EngineAdapter* adapter{};
    std::shared_ptr<Session> session;
    uintptr_t viewport{}, player{};
    Target target{};
    Scene scene{};
    std::array<std::array<double, 6>,2> before{}, after{};
    std::array<Matrix,4> matrices{};
    std::array<uintptr_t,4> histories{};
    std::array<uintptr_t,4> source_views{};
    uintptr_t planar_family{};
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

// Targets are not cast back into objects. This only proves that a late
// callback still refers to the same draw. No view arrays are ever rewritten.
inline thread_local Draw* draw{};
} // namespace uevr::quadview
