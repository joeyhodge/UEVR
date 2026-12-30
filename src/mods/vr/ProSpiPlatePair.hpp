#pragma once
#include "ProSpiPlayerVisibility.hpp"
#include "ProSpiSpectatorSeats.hpp"

namespace uevr::prospi::plate {

// Additional proof, never required for normal player preservation. The
// actor role is not the match's Player Focus defensive-position index.
template<class Read>
bool verify_roles(Read read, const players::Layout& layout) noexcept {
    if (layout.image_size != 0x3365b000 || layout.handoff != 0x5905d08 ||
        layout.r15 || layout.enabled != 0x6e0) { return false; }
    constexpr native_code::Proof proofs[]{
        {0x590560a, "80bfe006000000740984db740541b401eb034532e48b87a804000085c0741183c0"},
        {0x58ff418, "83bfa804000003751680bf1401000000750d"}, // catcher
        {0x58ffd85, "8b85a804000083e80783f8010f863a020000"}, // umpire group (7/8)
        {0x5906e1a, "488b8b880300000f2849100f294c2440f20f1051208b4128894424380f285930"}
    };
    for (const auto& proof : proofs) {
        if (!native_code::matches(read, layout.base, layout.image_size, proof)) { return false; }
    }
    return true;
}

// Both handedness variants of the stationary stock plate mount. A wide
// plate pan, pop-up or normal TV pitch is not sufficient evidence.
inline bool behind_plate(const trace::Pose& previous, const trace::Pose& eye) noexcept {
    if (!trace::valid_pose(previous) || std::abs(previous.fov - 69.703f) > 0.1f ||
        !eye.valid || !trace::finite(eye.location) || !trace::finite(eye.rotation)) { return false; }
    const float side = previous.location[0] > 0 ? 1.0f : -1.0f;
    const auto matches = [side](const trace::Pose& p) {
        return std::abs(p.location[0] - side*15.58f) < 1 && std::abs(p.location[1] - 309.5f) < 1 &&
            std::abs(p.location[2] - 99.4f) < 1 && std::abs(p.rotation[0] + 2.18f) < 0.25f &&
            std::abs(std::remainder(p.rotation[1] + 90 + side*2.79f, 360.f)) < 0.25f &&
            std::abs(p.rotation[2]) < 0.1f;
    };
    return matches(previous) && matches(eye);
}

inline bool clear_of_plate(const players::Vector& p) noexcept {
    const float y = p[1] - 220;
    return players::finite(p) && p[0]*p[0] + y*y >= 500.f*500;
}

struct Scope {
    uintptr_t world{}, manager{};
    uint64_t players{}, generation{};
    unsigned park{};
    bool operator==(const Scope&) const = default;
};

// One completed pinned eye pair may cover the following tick's player
// update (the game updates players before producing the new eye pair).
// Only the game thread touches this state. IDs are comparison tokens only.
class Window {
public:
    void close() noexcept { if (m_epoch) { *this = {}; } }

    void eye(bool first, const Scope& scope, uint32_t tick, uint64_t epoch, uint64_t frame,
        int64_t now, const matchday::Seat& seat) noexcept {
        if (!scope.world || !scope.manager || !scope.players || !scope.generation || scope.park >= tv_pitching::park_count(false) ||
            !epoch || now <= 0 || !matchday::seats::valid(seat) || !clear_of_plate(seat.pos)) {
            close(); return;
        }
        if (first) {
            if (scope != m_scope || seat.pos != m_seat || !recent(tick, now)) { close(); }
            m_scope = scope; m_seat = seat.pos; m_tick = tick; m_time = now;
            m_epoch = epoch; m_frame = frame; m_pending = true;
            return;
        }
        if (scope != m_scope || seat.pos != m_seat || epoch != m_epoch ||
            frame != m_frame || tick != m_tick || !recent(tick, now)) {
            close(); return;
        }
        m_pending = false;
    }

    bool ready(uint32_t tick, int64_t now, uint64_t scope, uint64_t generation, unsigned park) const noexcept {
        return m_epoch && !m_pending && recent(tick, now) && scope == m_scope.players &&
            generation == m_scope.generation && park == m_scope.park;
    }

    bool in_view(const std::array<players::View,2>& eyes, const players::Sphere& bounds, int64_t now) const noexcept {
        bool seen{};
        for (const auto& view : eyes) {
            if (!players::packet_current(view.time_ms, view.generation, now, m_scope.generation) ||
                !clear_of_plate(view.origin) || trace::distance(view.origin, m_seat) > 250) { return false; }
            seen |= players::intersects(view, bounds);
        }
        return seen;
    }

    // Do not grant a visible bit on first sight. Require one whole preceding
    // tick containing both distinct hidden actors, plus this actor again now.
    bool observe(uint32_t tick, unsigned role, const players::Identity& id) noexcept {
        if ((role != 3 && role != 7) || !id.valid()) { return false; }
        if (tick != m_roster_tick) {
            m_previous = (tick - m_roster_tick == 1 && m_current.complete()) ? m_current : Roster{};
            m_current = {};
            m_roster_tick = tick;
        }
        const auto index = role == 3 ? 0 : 1;
        auto& seen = m_current.ids[index];
        if (seen.state && seen != id) { m_current.ambiguous = true; }
        seen = id;
        return !m_current.ambiguous && m_previous.ids[index] == id;
    }

private:
    struct Roster {
        std::array<players::Identity,2> ids{};
        bool ambiguous{};
        bool complete() const noexcept {
            const auto& a = ids[0];
            const auto& b = ids[1];
            return !ambiguous && a.valid() && b.valid() && a.vtable == b.vtable &&
                a.state != b.state && a.transform != b.transform && a.model != b.model;
        }
    };
    bool recent(uint32_t tick, int64_t now) const noexcept {
        return tick - m_tick <= 1 && now >= m_time && now - m_time <= 100;
    }
    Scope m_scope{};
    players::Vector m_seat{};
    uint64_t m_epoch{}, m_frame{};
    int64_t m_time{};
    uint32_t m_tick{}, m_roster_tick{};
    bool m_pending{};
    Roster m_previous{}, m_current{};
};

struct Candidate {
    unsigned role{};
    players::Sphere bounds{};
};

template<class Read>
std::optional<Candidate> identify(Read read, const players::Layout& layout, const players::State& state) noexcept {
    const auto& id = state.identity;
    uint32_t role{}, after{};
    if (state.enabled || !id.valid() || (id.transform & 15) || !read(id.state + 0x4a8, &role, sizeof(role)) ||
        (role != 3 && role != 7)) { return {}; }
    std::array<float,6> box{};
    players::Matrix m{}, again{};
    // The game's visible branch loads aligned transform lanes from +10,
    // +20 and +30, not just the culling matrix validated by Balanced.
    std::array<uintptr_t,8> prefix{};
    if (!read(id.transform, prefix.data(), sizeof(prefix)) || !players::pointer(prefix[0]) ||
        prefix[0] < layout.base || prefix[0] - layout.base >= layout.image_size ||
        !read(id.state + layout.bounds, box.data(), sizeof(box)) ||
        box != std::array<float,6>{-20,-1,-20,20,25,20} ||
        !read(id.transform + 0x110, m.data(), sizeof(m))) { return {}; }
    // Native axes X/Z/Y, decimetres. A crouched receiver and plate umpire
    // face the mound, on the ground, in separate bands behind home.
    const auto sphere = players::player_bounds(box, m);
    if (!sphere || std::abs(m[13]) > 0.5f || m[5] < 0.85f || m[5] > 1.15f ||
        m[10] > -0.75f || m[0] > -0.75f ||
        (role == 3 ? (std::abs(m[12]) > 8 || m[14] < 5 || m[14] > 19)
                   : (std::abs(m[12]) > 13 || m[14] < 20 || m[14] > 43)) ||
        !read(id.transform + 0x110, again.data(), sizeof(again)) || again != m ||
        !read(id.state + 0x4a8, &after, sizeof(after)) || after != role) { return {}; }
    return Candidate{role, *sphere};
}

} // namespace uevr::prospi::plate
