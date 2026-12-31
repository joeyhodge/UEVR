#pragma once

#include <array>
#include <cstdint>

namespace uevr::quadview {

enum class Instancing { unknown, enabled, disabled };
enum class Route { existing_renderer, quad_trial };

// A separate preference leaves older builds reading Native (0). Never
// switch a running XrSession in place or transfer from another renderer.
struct Start {
    bool opt_in{};
    int raw_method{-1};
    bool fresh_start{};
    bool openxr{};
    bool d3d12{};
    bool conflict{};
    bool known_adapter{};
    bool verified_layer{};
    bool quad_extension{};
    bool quad_config{};
    unsigned view_count{};
    Instancing instancing{};
    bool verified_count_pass_history_path{};
};

constexpr Route preflight(const Start& s) noexcept {
    if (!s.opt_in || s.raw_method != 0 || !s.fresh_start || !s.openxr ||
        !s.d3d12 || s.conflict || !s.known_adapter || !s.verified_layer ||
        !s.quad_extension || !s.quad_config || s.view_count != 4 ||
        s.instancing != Instancing::disabled || !s.verified_count_pass_history_path) {
        return Route::existing_renderer;
    }
    return Route::quad_trial;
}

struct Key {
    uint64_t session{}, mode{}, owner{}, family{}, resource{}, image_ticket{}, sequence{};
    int64_t display_time{};
    bool operator==(const Key&) const = default;
    constexpr bool valid() const noexcept {
        return session && mode && owner && family && resource && image_ticket && sequence && display_time;
    }
};

struct Rect {
    uint32_t x{}, y{}, w{}, h{};
    bool operator==(const Rect&) const = default;
    constexpr bool inside(uint32_t width, uint32_t height) const noexcept {
        return w && h && x < width && y < height && w <= width-x && h <= height-y &&
               width <= INT32_MAX && height <= INT32_MAX;
    }
    constexpr bool overlaps(const Rect& b) const noexcept {
        return x < uint64_t{b.x}+b.w && b.x < uint64_t{x}+w &&
               y < uint64_t{b.y}+b.h && b.y < uint64_t{y}+h;
    }
};

// This first pass targets one packed, single-slice, unscaled atlas.
// History identities represent validated engine-owned state plus lifetime,
// never a raw pointer or a count. A pose token identifies one optical eye.
struct Slot {
    uint64_t history{}, pose{}, projection{};
    Rect rect{};
};

struct Packet {
    Key key{};
    uint32_t width{}, height{};
    std::array<Slot,4> expected{};
};

struct Receipt {
    Key key{};
    uint32_t width{}, height{};
    bool quad_begun{}, should_render{}, located_four{}, flags_valid{}, exposure_valid{}, stable_generation{};
    bool recorded{}, queue_ordered{}, storage_retained{}, released{};
};

struct Observed {
    unsigned mask{};
    bool bad{};
    constexpr void observe(const Packet& packet, const Key& source, int index, const Slot& got) noexcept {
        if (source != packet.key || index < 0 || index >= 4) {
            bad = true;
            return;
        }
        const auto& want = packet.expected[static_cast<unsigned>(index)];
        const auto bit = 1u << static_cast<unsigned>(index);
        if ((mask & bit) || got.history != want.history || got.pose != want.pose ||
            got.projection != want.projection || got.rect != want.rect) {
            bad = true;
            return;
        }
        mask |= bit;
    }
};

// Call only for a frame already in a quad session. Rejection means end
// the begun frame WITHOUT a scene projection. Never reinterpret the atlas.
// The consumed flag assumes a single serialized submit owner, not an atomic
// publication scheme. Keys come from the specific released image, not "latest".
constexpr bool take_projection(const Packet& packet, const Observed& views,
                               const Receipt& r, bool& consumed) noexcept {
    if (consumed) return false;
    consumed = true;
    if (!packet.key.valid() || packet.key != r.key || views.bad || views.mask != 15 ||
        packet.width != r.width || packet.height != r.height ||
        !r.quad_begun || !r.should_render || !r.located_four || !r.flags_valid || !r.exposure_valid ||
        !r.stable_generation || !r.recorded || !r.queue_ordered || !r.storage_retained || !r.released) {
        return false;
    }
    const auto& s = packet.expected;
    for (unsigned i=0; i<4; ++i) {
        if (!s[i].history || !s[i].projection || !s[i].pose || !s[i].rect.inside(r.width,r.height)) {
            return false;
        }
        for (unsigned j=0; j<i; ++j) {
            if (s[i].history == s[j].history || s[i].rect.overlaps(s[j].rect)) {
                return false;
            }
        }
    }
    if (s[0].pose != s[2].pose || s[1].pose != s[3].pose || s[0].pose == s[1].pose) {
        return false;
    }
    return true;
}

} // namespace uevr::quadview
