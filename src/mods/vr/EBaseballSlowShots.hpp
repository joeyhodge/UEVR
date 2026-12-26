#pragma once

#include "ProSpiCameraTrace.hpp"
#include <cmath>
#include <cstdint>

namespace uevr::prospi::slow_shots {

enum class Rig : uint8_t { none, backstop, center_replay, upper_left, upper_right, outfield_pan, side_sweep,
    plate_pan, side_left, side_right, reverse_outfield };
enum class Camera : uint8_t { none, high_plate, elevated_sweep, center_follow, upper_left, upper_right, deep_follow };

// Only compare the game-thread identities. Never keep callable engine pointers.
struct Scope {
    uintptr_t world{}, manager{};
    bool pinned{};
    bool operator==(const Scope&) const = default;
};

struct Shot {
    Rig rig{};
    Scope scope{};
};

inline constexpr bool crowd_eligible(Rig rig) noexcept {
    return rig == Rig::backstop || rig == Rig::center_replay;
}

inline bool center_replay(const trace::Pose& p) noexcept {
    // Fixed replay mount, not one of the stadium-specific TV pitching rigs.
    return trace::valid_pose(p) && std::abs(p.location[0] + 1050) <= 2 &&
        std::abs(p.location[1] + 11000) <= 2 && std::abs(p.location[2] - 620) <= 2 &&
        p.rotation[0] >= -3.6f && p.rotation[0] <= -2.5f &&
        trace::angle_delta(p.rotation[1], 78) <= 6 && trace::angle_delta(p.rotation[2], 0) <= 1 &&
        p.fov >= 0.8f && p.fov <= 17;
}

inline Rig classify(const trace::Pose& p, Camera camera) noexcept {
    if (camera == Camera::center_follow) { return center_replay(p) ? Rig::center_replay : Rig::none; }
    // Fixed mounts seen in the slow replay. Keep opposite decks distinct so a
    // cut cannot inherit the preceding camera's pressure or shadow setting.
    if (camera == Camera::upper_left || camera == Camera::upper_right) {
        const bool left = camera == Camera::upper_left;
        if (!trace::valid_pose(p) || std::abs(p.location[0] - (left ? -4120 : 4120)) > 2 ||
            std::abs(p.location[1] - 3770) > 2 || std::abs(p.location[2] - 2080) > 2 ||
            p.rotation[0] < -20 || p.rotation[0] > -6 || trace::angle_delta(p.rotation[2], 0) > 1 ||
            trace::angle_delta(p.rotation[1], left ? -56.5f : -125.f) > (left ? 16.f : 11.f) ||
            p.fov < 4 || p.fov > 24) { return Rig::none; }
        return left ? Rig::upper_left : Rig::upper_right;
    }
    if (camera == Camera::deep_follow) {
        // The same camera runs at full speed both before and after the pan.
        return trace::valid_pose(p) && std::abs(p.location[0] + 6680) <= 2 &&
            std::abs(p.location[1] + 7450) <= 2 && std::abs(p.location[2] - 1750) <= 2 &&
            p.rotation[0] >= -15 && p.rotation[0] <= -9.5f &&
            trace::angle_delta(p.rotation[1], 47) <= 1.5f && trace::angle_delta(p.rotation[2], 0) <= 1 &&
            p.fov >= 10 && p.fov <= 35 ? Rig::outfield_pan : Rig::none;
    }
    if ((camera != Camera::high_plate && camera != Camera::elevated_sweep) || !trace::valid_pose(p) ||
        p.location[1] < 2500 || p.location[1] > 3650 || p.location[2] > 1550 ||
        trace::angle_delta(p.rotation[2], 0) > 1 || p.fov < 35) { return Rig::none; }
    // The defensive sweep keeps its entry preset even as it reaches the backstop.
    // Qualify only the high, narrow end, not the entire moving shot.
    if (camera == Camera::elevated_sweep) {
        if (p.location[0] > 800 && p.location[0] <= 1020 &&
            p.location[1] >= 2650 && p.location[1] <= 2800 && p.location[2] >= 1440 && p.location[2] <= 1505 &&
            p.rotation[0] >= -25 && p.rotation[0] <= -23.5f &&
            trace::angle_delta(p.rotation[1], -90) <= 1 && p.fov <= 38) { return Rig::side_sweep; }
        return std::abs(p.location[0]) <= 800 && p.location[2] >= 1450 &&
            p.rotation[0] >= -25 && p.rotation[0] <= -23.5f &&
            trace::angle_delta(p.rotation[1], -90) <= 2 && p.fov <= 40 ? Rig::backstop : Rig::none;
    }
    return std::abs(p.location[0]) <= 500 && p.location[2] >= 1250 &&
        p.rotation[0] >= -26 && p.rotation[0] <= -21 &&
        trace::angle_delta(p.rotation[1], -90) <= 4 && p.fov <= 51 ? Rig::backstop : Rig::none;
}

// These are the original game poses, NOT the offset spectator camera. A
// matching pose is only a candidate: the budget still has to observe pressure.
inline Rig expanded(const trace::Pose& p, Camera camera) noexcept {
    if (!trace::valid_pose(p) || trace::angle_delta(p.rotation[2],0) > 1) { return Rig::none; }
    const auto& v = p.location;
    const float pitch = p.rotation[0], yaw = p.rotation[1];
    if (camera == Camera::high_plate && std::abs(v[0]+100) <= 2 && std::abs(v[1]-3800) <= 2 &&
        std::abs(v[2]-1500) <= 2 && pitch >= -20 && pitch <= -2 &&
        trace::angle_delta(yaw,-90) <= 21 && p.fov >= 6 && p.fov <= 28) {
        return Rig::plate_pan;
    }
    if (camera == Camera::upper_left || camera == Camera::upper_right) {
        const bool left = camera == Camera::upper_left;
        if (std::abs(v[0]-(left ? -2446.2f : 2446.2f)) <= 2 && std::abs(v[1]-1997.8f) <= 2 &&
            std::abs(v[2]-1305) <= 2 && pitch >= -19 && pitch <= -5 &&
            trace::angle_delta(yaw,left ? -40.f : -140.f) <= 9 && p.fov >= 12 && p.fov <= 28) {
            return left ? Rig::side_left : Rig::side_right;
        }
    }
    if (camera == Camera::deep_follow && std::abs(v[0]-6680) <= 2 && std::abs(v[1]+7450) <= 2 &&
        std::abs(v[2]-1750) <= 2 && pitch >= -14 && pitch <= -9 &&
        trace::angle_delta(yaw,141) <= 12 && p.fov >= 10 && p.fov <= 21) {
        return Rig::reverse_outfield;
    }
    return Rig::none;
}

// UE4.27's per-object texel density feeds its existing screen-size fade.
// Never turn shadows off or write a global quality/LOD setting.
inline constexpr float stock = 1.27324f;
inline constexpr float reduced = 0.64f;
enum class Status : uint8_t { idle, active, declined, restore_pending, released };

struct Binding {
    uintptr_t owner{};
    float value{};
};

// Game thread only. No console lookups on steady frames. A recovered frame
// rate must not immediately undo the reduction and cause a feedback loop.
template<bool Preshadow>
class Budget {
    static constexpr float baseline = Preshadow ? 8.f : stock;
    static constexpr float target = Preshadow ? 12.f : reduced;
public:
    bool pending() const noexcept { return m_rig != Rig::none || m_owner != 0; }
    bool owns(Binding live) const noexcept {
        return m_owner && live.owner == m_owner && live.value == target && m_status == Status::active;
    }

    template <class Read, class Write>
    Status update(Rig rig, double elapsed_ms, Read read, Write write, Scope scope = {}) {
        if (!std::isfinite(elapsed_ms) || elapsed_ms <= 0 || elapsed_ms > 150) { rig = Rig::none; }
        if (rig == Rig::none) { scope = {}; }
        if (rig != m_rig || scope != m_scope || m_status == Status::restore_pending) {
            m_scope = scope;
            m_rig = rig;
            m_slow = m_sustained = 0;
            if (m_owner) {
                if (m_retry) { --m_retry; return m_status; }
                const auto live = read();
                if (!live.owner || (live.owner == m_owner && live.value == target &&
                    !write(m_owner, target, baseline))) {
                    m_retry = 29;
                    return m_status = Status::restore_pending;
                }
                // An external change or replacement belongs to its new owner.
                const bool changed = live.owner != m_owner || live.value != target;
                m_owner = 0;
                if (changed) { return m_status = Status::released; }
            }
            return m_status = Status::idle;
        }
        if (rig == Rig::none || m_status != Status::idle) { return m_status; }
        m_slow = elapsed_ms >= 37.5 ? (std::min)(m_slow + 1, 12) : 0;
        // A steady 26-28 FPS pan can straddle the fast trigger for the entire cut.
        const bool extended = scope.pinned || rig >= Rig::plate_pan;
        const bool sustained_rig = extended || rig == Rig::backstop || rig == Rig::upper_left || rig == Rig::upper_right;
        m_sustained = sustained_rig && elapsed_ms >= 35.5 ? (std::min)(m_sustained + 1, 12) : 0;
        if constexpr (Preshadow) {
            // Only after the first intervention has had time to settle.
            if (m_slow < 10) { return m_status; }
        } else if (m_slow < (extended ? 5 : 3) && m_sustained < 6) { return m_status; }
        const auto live = read();
        if (!live.owner || live.value != baseline) { return m_status = Status::declined; }
        // Retain ownership even if a successful Set cannot be read back.
        m_owner = live.owner;
        if (!write(m_owner, baseline, target)) {
            const auto after = read();
            if (!after.owner || (after.owner == m_owner && after.value == target)) {
                return m_status = Status::restore_pending;
            }
            m_owner = 0;
            return m_status = Status::declined;
        }
        return m_status = Status::active;
    }

private:
    Scope m_scope{};
    uintptr_t m_owner{};
    int m_slow{}, m_sustained{}, m_retry{};
    Rig m_rig{};
    Status m_status{};
};
using ShadowBudget = Budget<false>;
using PreshadowBudget = Budget<true>;
} // namespace uevr::prospi::slow_shots
