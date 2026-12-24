#pragma once

#include "ProSpiCameraTrace.hpp"
#include <cmath>
#include <cstdint>

namespace uevr::prospi::slow_shots {

enum class Rig : uint8_t { none, backstop, center_replay };
enum class Camera : uint8_t { none, high_plate, elevated_sweep, center_follow };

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
    if ((camera != Camera::high_plate && camera != Camera::elevated_sweep) || !trace::valid_pose(p) ||
        p.location[1] < 2500 || p.location[1] > 3650 || p.location[2] > 1550 ||
        trace::angle_delta(p.rotation[2], 0) > 1 || p.fov < 35) { return Rig::none; }
    // The defensive sweep keeps its entry preset even as it reaches the backstop.
    // Qualify only the high, narrow end, not the entire moving shot.
    if (camera == Camera::elevated_sweep) {
        return std::abs(p.location[0]) <= 800 && p.location[2] >= 1450 &&
            p.rotation[0] >= -25 && p.rotation[0] <= -23.5f &&
            trace::angle_delta(p.rotation[1], -90) <= 2 && p.fov <= 40 ? Rig::backstop : Rig::none;
    }
    return std::abs(p.location[0]) <= 500 && p.location[2] >= 1250 &&
        p.rotation[0] >= -26 && p.rotation[0] <= -21 &&
        trace::angle_delta(p.rotation[1], -90) <= 4 && p.fov <= 51 ? Rig::backstop : Rig::none;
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
class ShadowBudget {
public:
    bool pending() const noexcept { return m_rig != Rig::none || m_owner != 0; }

    template <class Read, class Write>
    Status update(Rig rig, double elapsed_ms, Read read, Write write) {
        if (!std::isfinite(elapsed_ms) || elapsed_ms <= 0 || elapsed_ms > 150) { rig = Rig::none; }
        if (rig != m_rig || m_status == Status::restore_pending) {
            m_rig = rig;
            m_slow = m_sustained = 0;
            if (m_owner) {
                if (m_retry) { --m_retry; return m_status; }
                const auto live = read();
                if (!live.owner || (live.owner == m_owner && live.value == reduced &&
                    !write(m_owner, reduced, stock))) {
                    m_retry = 29;
                    return m_status = Status::restore_pending;
                }
                // An external change or replacement belongs to its new owner.
                const bool changed = live.owner != m_owner || live.value != reduced;
                m_owner = 0;
                if (changed) { return m_status = Status::released; }
            }
            return m_status = Status::idle;
        }
        if (rig == Rig::none || m_status != Status::idle) { return m_status; }
        m_slow = elapsed_ms >= 37.5 ? m_slow + 1 : 0;
        // A steady 26-28 FPS backstop pan can straddle the fast trigger for the entire cut.
        m_sustained = rig == Rig::backstop && elapsed_ms >= 35.5 ? m_sustained + 1 : 0;
        if (m_slow < 3 && m_sustained < 6) { return m_status; }
        const auto live = read();
        if (!live.owner || live.value != stock) { return m_status = Status::declined; }
        // Retain ownership even if a successful Set cannot be read back.
        m_owner = live.owner;
        if (!write(m_owner, stock, reduced)) {
            const auto after = read();
            if (!after.owner || (after.owner == m_owner && after.value == reduced)) {
                return m_status = Status::restore_pending;
            }
            m_owner = 0;
            return m_status = Status::declined;
        }
        return m_status = Status::active;
    }

private:
    uintptr_t m_owner{};
    int m_slow{}, m_sustained{}, m_retry{};
    Rig m_rig{};
    Status m_status{};
};
} // namespace uevr::prospi::slow_shots
