#pragma once
#include <array>
#include <cstdint>
#include <optional>

namespace uevr::quadview::planar {
// Never export indices 2/3 to two-entry shader arrays. Logical views stay
// independent on the CPU, including their FSceneViewState and camera.
struct Family {
    uintptr_t renderer{};
    std::array<uintptr_t,4> views{};
    bool pair{};
    uint8_t uniform_mask{}, visibility_mask{};

    bool valid() const {
        if (!renderer) { return false; }
        if (pair && (views[2] || views[3])) { return false; }
        for (unsigned i=0; i<(pair ? 2 : 4); ++i) {
            if (!views[i]) { return false; }
            for (unsigned j=0; j<i; ++j) { if (views[i] == views[j]) { return false; } }
        }
        return true;
    }
};

// A render thread can lag the game thread and even a session switch. Never
// authorize against just the latest draw, or evict a live renderer by age.
// The caller serializes access; the table holds identity only, not ownership.
struct Owners {
    std::array<Family,8> live{};
    bool conflict{};

    bool add(const Family& family) {
        if (!family.valid() || family.uniform_mask || family.visibility_mask) { return false; }
        Family* free{};
        for (auto& f : live) {
            if (!f.renderer) { free = &f; continue; }
            if (f.renderer == family.renderer) { return false; }
            for (auto a : f.views) {
                for (auto b : family.views) { if (a && a == b) { return false; } }
            }
        }
        if (!free) { return false; }
        *free = family;
        return true;
    }

    Family retire(uintptr_t renderer) {
        for (auto& f : live) {
            if (renderer && f.renderer == renderer) { const auto done = f; f = {}; return done; }
        }
        return {};
    }

    uintptr_t visibility_view(uintptr_t renderer, uintptr_t view) {
        for (auto& f : live) {
            if (!renderer || !view || f.renderer != renderer) { continue; }
            for (unsigned i=0; i<4; ++i) {
                if (f.views[i] != view) { continue; }
                f.visibility_mask |= uint8_t(1u<<i);
                return f.views[i&1];
            }
        }
        return view;
    }

    // Even while a registered renderer is alive, most callbacks can be
    // unrelated (shadows, captures, etc.). Do not inspect their output.
    template<class Read>
    std::optional<uint32_t> physical_slot(uintptr_t view, Read read) {
        if (!view) { return {}; }
        for (auto& f : live) {
            if (!f.renderer) { continue; }
            for (unsigned i=0; i<4; ++i) {
                if (f.views[i] != view) { continue; }
                if (read() != i) { conflict = true; return {}; }
                f.uniform_mask |= uint8_t(1u<<i);
                if (i >= 2) { return i - 2; }
                return {};
            }
        }
        return {};
    }
};
} // namespace uevr::quadview::planar
