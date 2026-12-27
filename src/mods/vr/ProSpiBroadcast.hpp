#pragma once

#include "ProSpiSpectatorSeats.hpp"
#include "ProSpiShotIdentity.hpp"
#include <optional>

namespace uevr::prospi::matchday::broadcast {

// Slots after the original park-card seats are local calibrations. Never
// synthesize a position underneath a stadium roof from another park.
constexpr const char* dugouts[]{
    "1B - inside", "1B - manager", "1B - top step", "1B - on deck",
    "3B - inside", "3B - manager", "3B - top step", "3B - on deck"
};
constexpr unsigned extras = std::size(dugouts), count = seats::count + extras;
constexpr unsigned steps = 9, capacity = 8;
inline const char* label(unsigned index) noexcept {
    return index < seats::count ? seats::names[index] :
        index < count ? dugouts[index-seats::count] : "Empty";
}

enum class Style : unsigned { traditional, immersive, premium, cinematic, fan };
enum class Rotation : unsigned { off, manual, pitching };
enum class Return : unsigned { pitch, live, manual };
enum class Aim : unsigned { home, mound, board, original };
enum class Phase : unsigned { unknown, pitch, action, show };
enum Option : unsigned { live_action=1, presentations=2, replays=4 };

struct Plan {
    Style style{};
    unsigned hold{};
    Return resume{};
    Rotation rotation{};
    std::array<unsigned,steps> order{}; // One-based; zero skips this step.
    bool operator==(const Plan&) const = default;
    bool valid() const noexcept {
        if (style > Style::fan || hold > 7 || resume > Return::manual || rotation > Rotation::pitching) { return false; }
        for (auto row : order) { if (row > count) { return false; } }
        return true;
    }
    void preset(Style s) noexcept {
        style = s;
        hold = s==Style::fan ? live_action|presentations|replays : s==Style::premium ? live_action : 0u;
        resume = s==Style::premium ? Return::live : Return::pitch;
    }
    unsigned start(unsigned favorite) const noexcept {
        switch (style) {
        case Style::traditional: return 4;
        case Style::immersive: return 0;
        case Style::cinematic: return 1;
        default: return favorite;
        }
    }
};

inline std::string encode_plan(const Plan& p) {
    if (!p.valid()) { return {}; }
    auto out = std::to_string(unsigned(p.style))+","+std::to_string(p.hold)+","+
        std::to_string(unsigned(p.resume))+","+std::to_string(unsigned(p.rotation));
    for (auto row:p.order) { out+=","+std::to_string(row); }
    return out;
}
inline std::optional<Plan> decode_plan(std::string_view text) noexcept {
    if (text.empty() || text.size()>64) { return {}; }
    std::array<unsigned,4+steps> values{};
    auto cur=text.data();
    const auto end=cur+text.size();
    for (unsigned i=0; i<values.size(); ++i) {
        auto result=std::from_chars(cur,end,values[i]);
        if (result.ec!=std::errc{}) { return {}; }
        cur=result.ptr;
        if (i+1<values.size() && (cur==end || *cur++!=',')) { return {}; }
    }
    Plan p{Style(values[0]),values[1],Return(values[2]),Rotation(values[3])};
    std::copy_n(values.begin()+4,steps,p.order.begin());
    return cur==end && p.valid() ? std::optional<Plan>{p} : std::nullopt;
}

struct Park {
    Plan plan{};
    std::array<Seat,extras> local{};
    Seat board{};
    Seat lookup(const seats::Library& lib, unsigned park, unsigned index, bool legacy) const noexcept {
        if (park>=tv_pitching::park_count(legacy) || index>=count) { return {}; }
        if (index<seats::count) { return lib.lookup(park,index,legacy); }
        const auto& v=local[index-seats::count];
        return seats::valid(v) ? v : Seat{};
    }
    template<class Config>
    void load(const Config& cfg, const std::string& key) {
        *this={};
        if (auto value=cfg.get(key)) { plan=decode_plan(*value).value_or(Plan{}); }
        if (auto value=cfg.get(key+"_Board")) { board=seats::decode(*value); }
        for (unsigned i=0;i<extras;++i) {
            if (auto value=cfg.get(key+"_Bench"+std::to_string(i))) { local[i]=seats::decode(*value); }
        }
    }
    template<class Config>
    void save(Config& cfg, const std::string& key) const {
        if (plan!=Plan{} && plan.valid()) { cfg.set(key,encode_plan(plan)); }
        if (seats::valid(board)) { cfg.set(key+"_Board",seats::encode(board)); }
        for (unsigned i=0;i<extras;++i) {
            if (seats::valid(local[i])) { cfg.set(key+"_Bench"+std::to_string(i),seats::encode(local[i])); }
        }
    }
};
inline std::string key(bool legacy, unsigned park) {
    return (legacy ? "VR_ProSpi2025DirectorV1_" : "VR_ProSpiEBaseballDirectorV1_")+std::to_string(park);
}

inline Seat aim(Seat pose, Aim direction, const Seat& board) noexcept {
    if (!seats::valid(pose)) { return {}; }
    if (direction==Aim::board) {
        if (!seats::valid(board)) { return {}; }
        pose.rotation=board.rotation;
    } else if (direction==Aim::home || direction==Aim::mound) {
        const auto target=direction==Aim::home ? trace::Vector{0,0,95} : trace::Vector{0,-1844,135};
        const auto x=target[0]-pose.pos[0], y=target[1]-pose.pos[1];
        const auto range=std::hypot(x,y);
        if (range<50.f) { return {}; }
        pose.rotation={std::atan2(target[2]-pose.pos[2],range)/seats::rad,std::atan2(y,x)/seats::rad,0};
    } else if (direction!=Aim::original) { return {}; }
    return seats::valid(pose) ? pose : Seat{};
}

// A running show owns a small snapshot of its playlist. Profile edits,
// imports and new favorites never switch an eye or an active seat mid-shot.
struct Show {
    Plan plan{};
    std::array<Seat,steps> poses{};
    unsigned step{};
    uint64_t absent{};
    bool started{}, latched{}, was_pitch{}, pending_next{};
    unsigned stable{};
    Phase phase{};
    bool prepare(const Park& settings, const seats::Library& lib, unsigned park, bool legacy) noexcept {
        *this={};
        plan=settings.plan;
        if (!plan.valid()) { return false; }
        if (plan.rotation==Rotation::off) {
            const auto index=plan.start(lib.favorite(park));
            poses[0]=settings.lookup(lib,park,index,legacy);
            plan.order[0]=index+1;
            return poses[0].valid;
        }
        step=steps;
        for (unsigned i=0;i<steps;++i) {
            if (!plan.order[i]) { continue; }
            poses[i]=settings.lookup(lib,park,plan.order[i]-1,legacy);
            if (!poses[i].valid) { return false; }
            if (step==steps) { step=i; }
        }
        return step<steps;
    }
    bool advance(bool forward) noexcept {
        if (plan.rotation==Rotation::off) { return false; }
        for (unsigned n=1;n<=steps;++n) {
            auto i=(step+(forward ? n : steps-n))%steps;
            if (poses[i].valid) { step=i; pending_next=false; return true; }
        }
        return false;
    }
    bool continuous() const noexcept {
        return plan.hold==7 && plan.rotation!=Rotation::pitching;
    }
    // A real absence, then three fresh pitch observations. Neither a missing
    // packet nor a single camera cut counts as an inning or a batter.
    bool pitch_edge(bool pitch, uint64_t now) noexcept {
        if (plan.rotation!=Rotation::pitching) { return false; }
        if (!pitch) {
            if (!absent) { absent=now; }
            stable=0;
            return false;
        }
        if (absent && was_pitch && now>=absent && now-absent>=1'250'000'000) { pending_next=true; }
        absent=0;
        if (stable<3 && ++stable==3) {
            was_pitch=true;
            if (pending_next) { return advance(true); }
        }
        return false;
    }
    template<class Observe>
    bool choose(Phase current, bool cut, Observe observe) noexcept {
        const bool event=cut || phase!=current;
        phase=current;
        if (current==Phase::pitch) {
            if (started && !latched && plan.resume==Return::manual) { return false; }
            // Do not flash the previous seat for two samples before a switch.
            if (pending_next && !latched) { return false; }
            started=latched=true;
        } else if (plan.hold==7) {
            started=latched=true;
        } else if (event) {
            const bool can_return=latched || (started && plan.resume==Return::live);
            latched=false;
            if (!can_return || !plan.hold) { return false; }
            const unsigned reason=current==Phase::action ? live_action : current==Phase::show ? presentations : 0u;
            if (!(plan.hold & (reason|replays))) { return false; }
            const auto replay=observe();
            if (replay==tv_pitching::Replay::replay) { latched=(plan.hold & replays)!=0; }
            else if (replay==tv_pitching::Replay::live) { latched=(plan.hold & reason)!=0; }
        }
        return latched;
    }
};

struct Entry { Seat pose{}; unsigned id{}; };
struct Recent {
    std::array<Entry,capacity> rows{};
    unsigned serial{};
    void add(const Seat& pose) noexcept {
        if (!seats::valid(pose)) { return; }
        if (!++serial) { ++serial; }
        std::move_backward(rows.begin(),rows.end()-1,rows.end());
        rows[0]={pose,serial};
    }
    Entry* find(unsigned id) noexcept {
        if (id) { for (auto& row:rows) { if (row.id==id) { return &row; } } }
        return nullptr;
    }
};

struct Cuts {
    shot::Identity previous{};
    Seat last{};
    unsigned stable{};
    bool discontinuity{};
    // Follow the underlying game camera, never the pinned or tracked pose.
    // A cut alone may close a history row but never authorizes live pitching.
    bool change(const Seat& input, bool gap, const shot::Identity* identity, shot::Change reason) noexcept {
        const bool edge=(gap && !discontinuity) ||
            shot::changed(reason) ||
            (last.valid && (trace::distance(last.pos,input.pos)>750.f ||
                trace::angle_delta(last.rotation[1],input.rotation[1])>35.f ||
                trace::angle_delta(last.rotation[0],input.rotation[0])>30.f));
        discontinuity=gap;
        previous=identity ? *identity : shot::Identity{};
        return edge;
    }
};
} // namespace uevr::prospi::matchday::broadcast
