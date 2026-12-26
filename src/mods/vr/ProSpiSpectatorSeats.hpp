#pragma once

#include "ProSpiTvPitching.hpp"
#include <array>
#include <charconv>
#include <numbers>
#include <string>

namespace uevr::prospi::matchday {

struct Seat {
    trace::Vector pos{};
    trace::Vector rotation{}, offsets{};
    bool valid{};
};

namespace seats {
namespace tv = tv_pitching;
constexpr unsigned parks = std::size(tv::ballpark_cases);
constexpr unsigned unknown = UINT32_MAX;
constexpr const char* names[]{
    "Home plate - field level", "Home plate - premium", "First-base dugout side",
    "Third-base dugout side", "Behind the pitcher", "First-base stands",
    "Third-base stands", "Center field - ballpark camera", "Upper deck - broadcast",
    "Custom 1", "Custom 2", "Custom 3", "Custom 4"
};
constexpr unsigned presets = 9, count = std::size(names);
constexpr float rad = std::numbers::pi_v<float> / 180;

// Read only on an explicit seat command, never on a cut or while tracking.
// The caller validates the executable and TV contract first. No camera
// controller/role inference: an exhibition may currently be in a replay.
template<class Read>
unsigned park_id(Read read, const trace::native::Layout& layout) noexcept {
    const auto* fields = tv::match_layout(layout);
    if (!fields) { return unknown; }
    trace::native::Snapshot<Read, 16> s{read};
    const auto base = layout.base;
    uintptr_t match{}, scene{};
    bool regular{};
    uint32_t frame{}, park{};
    if (!s.value(base + layout.frame_rva, frame) || !tv::read_match(s,base,*fields,match,scene,regular) ||
        !s.value(match + 0x40, park) || park >= tv::park_count(fields == &tv::spirits25) ||
        !s.verify()) { return unknown; }
    return park;
}

// Persist only a bounded neutral world pose. Never restore a tracked pose,
// game pointer, mode, unbounded dolly or a pin flag from a profile.
inline bool valid(const Seat& v) noexcept {
    return v.valid && trace::finite(v.pos) && trace::finite(v.rotation) &&
        v.offsets == trace::Vector{} && std::abs(v.pos[0]) <= 10500 &&
        v.pos[1] >= -13500 && v.pos[1] <= 5000 && v.pos[2] >= 75 && v.pos[2] <= 3500 &&
        std::abs(v.rotation[0]) <= 60 && std::abs(v.rotation[1]) <= 180 && v.rotation[2] == 0;
}

inline Seat neutral(const Seat& s) noexcept {
    if (!s.valid || !trace::finite(s.pos) || !trace::finite(s.rotation) || !trace::finite(s.offsets) ||
        std::abs(s.rotation[2]) > .01f || std::abs(s.rotation[0]) > 60 || std::abs(s.rotation[1]) > 360) { return {}; }
    const auto p = s.rotation[0] * rad, y = s.rotation[1] * rad;
    const auto [forward, right, up] = s.offsets;
    const auto reach = forward * std::cos(p) - up * std::sin(p);
    Seat v{{s.pos[0] + reach * std::cos(y) - right * std::sin(y),
            s.pos[1] + reach * std::sin(y) + right * std::cos(y),
            s.pos[2] + forward * std::sin(p) + up * std::cos(p)},
        {s.rotation[0],std::remainder(s.rotation[1],360.f),0},{},true};
    return valid(v) ? v : Seat{};
}

inline Seat preset(unsigned park, unsigned index, bool legacy = false) noexcept {
    if (park >= tv::park_count(legacy) || index >= presets) { return {}; }
    // Starting points from the recorded neutral views (sim03-07), looking
    // into play. The pitcher view is backed off the mound. These are camera
    // locations, not a claim of collision-tested seating in every park.
    constexpr trace::Vector origins[presets]{
        {-1.46f,82.67f,95.57f}, {-15,1922,636}, {1678,272,172}, {-1683,280,172},
        {-239,-2180,255}, {967,1537,1174}, {-967,1539,1176}, {}, {-31,2905,1298}
    };
    const auto pos = index == 7 ? tv::ballpark_rig(park,legacy).origin : origins[index];
    const trace::Vector target = index == 4 || index == 7 ? trace::Vector{0,0,95} :
        (index == 0 ? trace::Vector{0,-1844,135} : trace::Vector{0,-850,100});
    const auto x = target[0]-pos[0], y = target[1]-pos[1];
    Seat v{pos,{std::atan2(target[2]-pos[2],std::hypot(x,y))/rad,std::atan2(y,x)/rad,0},{},true};
    return valid(v) ? v : Seat{};
}

struct Trim { int forward{}, side{}, height{}, yaw{}, pitch{}; };
inline Seat adjust(Seat v, Trim t) noexcept {
    if (!valid(v) || t.forward < -200 || t.forward > 200 || t.side < -150 || t.side > 150 ||
        t.height < -100 || t.height > 150 || t.yaw < -30 || t.yaw > 30 || t.pitch < -20 || t.pitch > 20) { return {}; }
    const auto y = v.rotation[1] * rad;
    v.pos[0] += std::cos(y) * t.forward - std::sin(y) * t.side;
    v.pos[1] += std::sin(y) * t.forward + std::cos(y) * t.side;
    v.pos[2] += t.height;
    v.rotation[0] += t.pitch;
    v.rotation[1] = std::remainder(v.rotation[1] + t.yaw,360.f);
    return valid(v) ? v : Seat{};
}

inline std::string encode(const Seat& v) {
    if (!valid(v)) { return {}; }
    std::string out;
    for (float value : {v.pos[0],v.pos[1],v.pos[2],v.rotation[0],v.rotation[1]}) {
        char text[32];
        const auto end = std::to_chars(text,text+sizeof(text),value);
        if (end.ec != std::errc{}) { return {}; }
        if (!out.empty()) { out += ','; }
        out.append(text,end.ptr);
    }
    return out;
}
inline Seat decode(std::string_view text) noexcept {
    if (text.empty() || text.size() > 128) { return {}; }
    Seat v{}; v.valid = true;
    auto cur = text.data();
    const auto end = cur + text.size();
    for (auto* field : {&v.pos[0],&v.pos[1],&v.pos[2],&v.rotation[0],&v.rotation[1]}) {
        const auto result = std::from_chars(cur,end,*field);
        if (result.ec != std::errc{}) { return {}; }
        cur = result.ptr;
        if (field != &v.rotation[1] && (cur == end || *cur++ != ',')) { return {}; }
    }
    return cur == end && valid(v) ? v : Seat{};
}

struct Book {
    std::array<std::array<Seat,count>,parks> rows{};
    static constexpr std::string_view prefix{"VR_ProSpiEBaseballSeatV1_"};
    // Keep park and slot numbers independent of future additions to names.
    static_assert(count < 100);
    template<class Config>
    void load(const Config& cfg, std::string_view key_prefix = prefix) {
        rows = {};
        for (const auto& [key,text] : cfg.get_key_values()) {
            std::string_view id{key};
            if (!id.starts_with(key_prefix)) { continue; }
            id.remove_prefix(key_prefix.size());
            if (id.empty() || (id.size() > 1 && id.front() == '0')) { continue; }
            unsigned number{};
            const auto end = id.data() + id.size();
            const auto result = std::from_chars(id.data(),end,number);
            if (result.ec == std::errc{} && result.ptr == end && number/100 < parks && number%100 < count) {
                rows[number/100][number%100] = decode(text);
            }
        }
    }
    template<class Config>
    void save(Config& cfg, std::string_view key_prefix = prefix) const {
        for (unsigned p=0; p<parks; ++p) {
            for (unsigned i=0; i<count; ++i) {
                if (valid(rows[p][i])) { cfg.set(std::string(key_prefix)+std::to_string(p*100+i),encode(rows[p][i])); }
            }
        }
    }
    Seat get(unsigned park, unsigned index, bool legacy = false) const noexcept {
        if (park >= tv::park_count(legacy) || index >= count) { return {}; }
        const auto& v = rows[park][index];
        return valid(v) ? v : preset(park,index,legacy);
    }
};
struct Library {
    Book book;
    // One-based so a zeroed or absent row never requests an automatic seat.
    std::array<unsigned,parks> favorites{};
    Seat lookup(unsigned park, unsigned index, bool legacy) const noexcept {
        return book.get(park,index,legacy);
    }
    unsigned favorite(unsigned park) const noexcept {
        return park<parks && favorites[park] && favorites[park]<=count ? favorites[park]-1 : unknown;
    }
    unsigned cycle(unsigned park, unsigned index, bool forward, bool legacy) const noexcept {
        if (park>=parks) { return unknown; }
        auto i=index<count ? index : forward ? count-1 : 0;
        for (unsigned n=0;n<count;++n) {
            i=(i+(forward?1:count-1))%count;
            if (lookup(park,i,legacy).valid) { return i; }
        }
        return unknown;
    }
};
} // namespace seats
} // namespace uevr::prospi::matchday
