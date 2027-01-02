#pragma once
#include "QuadIndexedLive.hpp"
#include "QuadPolicy.hpp"
#include <array>

namespace uevr::quadview::temporal {
// Zero never requests a camera cut. AA choice is immutable for
// this pilot session. A plugin may override the CVar later in the frame.
constexpr int mode(int aa) { return aa == 2 || aa == 4 ? aa : 0; }

struct Config {
    const EngineAdapter* adapter{};
    int aa{};
    uintptr_t image{};
    bool enabled() const { return aa != 0; }
    bool requires_echo() const { return enabled() || (adapter && adapter->indexed_all_views()); }
    bool supported() const {
        return adapter && adapter->temporal_capable() && (aa == 2 || (aa == 4 && adapter->indexed_pairs()));
    }
    bool can_check_views() const {
        return enabled() ? supported() : adapter && adapter->indexed_all_views() && adapter->temporal_cut;
    }
};

// Only identities, never retained engine references. The game thread owns
// this record; renderer copies are validated separately on the render thread.
struct Layout {
    uint64_t epoch{}, generation{};
    uintptr_t viewport{}, scene{}, resource{};
    std::array<uintptr_t,4> states{};
    std::array<Rect,4> tiles{};
    uint32_t owned_width{}, owned_height{};
    bool operator==(const Layout&) const = default;
    bool needs_cut(const Layout& next) const { return (epoch || next.epoch) && *this != next; }
    // A skipped Quad draw can still run the stock two-view renderer.
    // Retain the old epoch so returning to Native also requests the cut.
    void interrupted() { if (epoch) { resource = 0; } }
};

struct Echo {
    std::array<uintptr_t,4> states{};
    unsigned count{};
    std::array<Rect,4> tiles{};
    unsigned cuts{};

    bool matches(const Packet& packet, bool linked, bool focus) const {
        if (count != (linked ? 2u : 4u) || (focus && !linked)) { return false; }
        for (unsigned i=0;i<count;++i) {
            const auto& slot = packet.expected[i+(focus ? 2 : 0)];
            if (!states[i] || states[i] != slot.history || tiles[i] != slot.rect) { return false; }
        }
        return true;
    }
};

// A matching two-view render is required before admitting temporal Quad
// or a layout requiring independent renderer-family proof.
// The render callback can run either before or after viewport Draw returns.
struct Probe {
    uint64_t ticket{};
    uint32_t frame{};
    uintptr_t viewport{}, scene{}, left{}, right{};
    uint64_t generation{};
    uint32_t eye_width{}, height{};
    bool reset{};
    bool drawn{}, rendered{}, rejected{};

    bool observe(uintptr_t target, uintptr_t world, uint64_t gen, const Echo& echo) {
        if (target != viewport || world != scene) { return false; }
        rejected |= rendered || generation != gen || echo.count != 2 || !left || !right || left == right ||
                    echo.states[0] != left || echo.states[1] != right || !eye_width || !height ||
                    echo.tiles[0] != Rect{0,0,eye_width,height} ||
                    echo.tiles[1] != Rect{eye_width,0,eye_width,height} || (reset && echo.cuts != 2);
        rendered = true;
        return !rejected && drawn;
    }
};

bool prepare_views(const Config&, Layout& previous, const Layout& next,
                   const std::array<uintptr_t,4>& views, int count);
Echo renderer(const Config&, uintptr_t family);
} // namespace uevr::quadview::temporal
