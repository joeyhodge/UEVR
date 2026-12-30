#pragma once

#include "ProSpiShotIdentity.hpp"
#include "ProSpiTvPitching.hpp"
#include <atomic>

namespace uevr::prospi::player_focus {

constexpr unsigned parks = tv_pitching::park_count(false);
constexpr unsigned default_dm = 55;
constexpr bool valid_dm(unsigned n) noexcept { return n >= 30 && n <= 100; }

struct Owner {
    unsigned park{parks}, role{};
};

struct Distances {
    std::atomic<unsigned> common{default_dm};
    std::array<std::atomic<unsigned>, parks> overrides{}; // zero inherits
    std::atomic<unsigned> last_park{parks};

    unsigned get(unsigned park) const noexcept {
        const auto value = park < parks ? overrides[park].load(std::memory_order_relaxed) : 0;
        if (valid_dm(value)) { return value; }
        const auto fallback = common.load(std::memory_order_relaxed);
        return valid_dm(fallback) ? fallback : default_dm;
    }
};

// Check the fielding-side selector and its nine position -> role returns
// once, independently of TV playback. A changed table cannot expand access.
template<class Read>
bool verify_roles(Read read, const trace::native::Layout& layout) noexcept {
    if (tv_pitching::match_layout(layout) != &tv_pitching::baseball) { return false; }
    constexpr native_code::Proof proofs[]{
        {0x5a30f24, "8b876c04000085c00f95c33bdd0f851c01000085c0b96007000041bfc81900008bd6410f45cf4803cfe85eebffff83f8087765488d15a2f05cfa48988b8c828410a3054803caffe1"},
        {0x5a31084, "4c10a3056c0fa305760fa305800fa3058a0fa305940fa3059e0fa305a80fa305b20fa305"},
        {0x5a3104c, "b807000000"},
        {0x5a30f6c, "b808000000e9f2000000b809000000e9e8000000b80a000000e9de000000b80b000000e9d4000000b80c000000e9ca000000b80d000000e9c0000000b80e000000e9b6000000b80f000000e9ac000000"}
    };
    for (const auto& proof : proofs) {
        if (!native_code::matches(read, layout.base, layout.image_size, proof)) { return false; }
    }
    return true;
}

// Only the eBaseball Player Focus route observed with the right fielder.
// The regular match owns a direct factory here, NOT the TV wrapper. Its TV
// packet can still describe an earlier view; never use that packet to aim.
template<class Read, class Live>
bool owns_view(Read read, const trace::native::Layout& layout, const trace::NativeSource& source,
    uintptr_t world, Live live, bool expanded = false, Owner* result = nullptr) {
    using namespace tv_pitching;
    if (result) { *result = {}; }
    if (match_layout(layout) != &baseball || !trace::valid_source(source) ||
        !trace::native::pointer(source.camera_manager)) { return false; }

    constexpr uint32_t focus_input = 0x0b312458;
    const auto base = layout.base;
    trace::native::Snapshot<Read, 40> s{read};
    uint32_t frame{}, role{}, batting{}, policy{}, cuts{}, park{};
    uint8_t active{}, phase{};
    uintptr_t match{}, input{}, bridge{}, scene{}, factory{}, controller{}, owner{}, vt{};
    std::array<uint32_t, 2> mode{}, state{};
    if (!s.value(base + layout.frame_rva, frame) || frame != source.frame ||
        !s.value(base + baseball.live, active) || active != 1 ||
        !s.ptr(base + baseball.root, match) || !s.ptr(match, vt) || vt != base + baseball.regular ||
        !s.value(match + 0x10, mode) || mode[0] != 1 || mode[1] != 3 ||
        !s.value(match + baseball.role_offset, role) || role < (expanded ? 7u : 15u) || role > 15 ||
        !s.value(match + 0x40, park) || park >= parks ||
        !s.value(match + baseball.phase_offset, phase) || phase != 0 ||
        !s.value(match + baseball.batting_offset, batting) || batting > (expanded ? 1u : 0u) ||
        !s.ptr(match + baseball.input_offset, input) || !s.ptr(input, vt) || vt != base + focus_input ||
        !s.ptr(match + baseball.bridge_offset, bridge) || !s.ptr(bridge, owner) || owner != match ||
        !s.ptr(bridge + 0x70, scene) || !s.ptr(scene, vt) || vt != base + baseball.scene ||
        !s.ptr(scene + 0x5910, factory) || !s.ptr(factory, vt) || vt != base + baseball.factory ||
        !s.ptr(factory + 0x50, owner) || owner != match ||
        !s.ptr(scene + 0x59e8, controller) || !s.ptr(controller, vt) || vt != base + baseball.controller ||
        !s.ptr(controller + 8, owner) || owner != match ||
        !s.ptr(controller + 0x288, owner) || owner != scene ||
        !s.value(controller + 0x10, policy) || policy != 4 ||
        !s.value(controller + 0x320, state) || state[0] || state[1] ||
        !s.value(source.camera_manager + camera_cut_flags, cuts) || (cuts & camera_cut_mask)) {
        return false;
    }
    if (replay_status(s, read, layout, baseball, world, live) != Replay::live || !s.verify() ||
        !read(base + layout.frame_rva, &frame, sizeof(frame)) || frame != source.frame) { return false; }
    if (result) { *result = {park, role}; }
    return true;
}

enum class Rig : uint8_t { none, orbit, introduction, long_lens };

// Cheap prefilter on the assist pose. The stereo callback must independently
// classify the current producer pose, including its own lens.
inline Rig candidate(const trace::Vector& p, float hfov) noexcept {
    if (std::abs(hfov - 30.07864f) < 0.02f && p[2] >= 95 && p[2] <= 490 &&
        std::abs(p[0]) <= 13000 && p[1] >= -14500 && p[1] <= 2400) {
        return Rig::orbit;
    }
    if (hfov >= 43 && hfov <= 53 && p[0] >= 3950 && p[0] <= 4550 &&
        p[1] >= -7200 && p[1] <= -6500 && p[2] >= 535 && p[2] <= 585) {
        return Rig::introduction;
    }
    if (hfov >= 4.5f && hfov <= 5.6f && trace::distance(p, {-1150, -11000, 480}) < 1) {
        return Rig::long_lens;
    }
    return Rig::none;
}

struct Placement {
    float dolly{}, lift{};
    Rig rig{};
};

// Resolve the owner and distance only after the inexpensive lens, geometry
// and shot checks. A rejected owner supplies zero, never a default placement.
template<class Resolve>
inline std::optional<Placement> place(const trace::Pose& previous, const trace::Pose& input,
    const shot::Identity& expected, const shot::Identity& current, const trace::NativeSource& source,
    uint64_t now, float dolly, float lift, float floor, float max_lift, Resolve resolve_dm) noexcept {
    if (!trace::valid_pose(previous) || !input.valid || !expected.view_target.valid() || !current.view_target.valid() ||
        !current.cut_known || current.cut || shot::compare(expected, current) != shot::Change::unchanged ||
        !trace::source_matches_input(source, input, current.manager.address, now) ||
        now - source.time_ns > 50'000'000 || !source.object || !source.camera_actor ||
        (expected.native_camera && (expected.native_camera != source.object || expected.camera_actor != source.camera_actor)) ||
        std::abs(std::remainder(input.rotation[2], 360.0f)) > 0.1f ||
        !std::isfinite(dolly) || !std::isfinite(lift) || !std::isfinite(floor) || !std::isfinite(max_lift)) {
        return {};
    }
    const auto& p = source.pose.location;
    const auto& aim = source.look_at;
    const auto rig = candidate(p, source.pose.fov);
    if (rig == Rig::none || rig != candidate(previous.location, previous.fov)) { return {}; }
    const auto distance = source.focus_distance;
    const float span = std::hypot(aim[0] - p[0], aim[1] - p[1]);
    if (span < 1 || std::abs(trace::distance(p, aim) - distance) > 0.1f) { return {}; }
    const auto dz = (aim[2] - p[2]) / distance;
    const auto up_z = span / distance;
    float forward{};
    if (rig == Rig::orbit) {
        const auto lens = tv_pitching::vertical_degrees(source);
        if (!lens || std::abs(*lens - 17.188734f) > 0.003f) { return {}; }

        // The free camera orbits a moving pivot 229 cm above the field, at
        // 1900 cm horizontal radius. Trigger zoom blends to the pivot and
        // replaces the target with a 100 cm direction ray (Life view).
        constexpr float radius = 1900, ray = 100, pivot_z = 229;
        // Check the observed geometric zoom steps, not elapsed frames.
        // A ball track at an arbitrary intermediate distance is not a zoom.
        float step = radius - ray;
        while (step > 0.25f && ray + step > span + 0.5f) { step *= 0.75f; }
        if (std::abs(ray + step - span) > 0.5f) { return {}; }
        const auto blend = std::clamp((span - ray) / (radius - ray), 0.0f, 1.0f);
        const auto travel = blend * radius;
        const auto pivot_x = p[0] + (aim[0] - p[0]) * travel / span;
        const auto pivot_y = p[1] + (aim[1] - p[1]) * travel / span;
        const auto pivot_height = p[2] + (aim[2] - p[2]) * travel / span;
        if (std::abs(pivot_x) > 11000 || pivot_y > 500 || pivot_y < -12500 ||
            std::abs(pivot_height - pivot_z) > (span >= radius - 0.5f ? 0.5f : 5.0f)) { return {}; }
        const auto dm = resolve_dm(rig);
        if (!valid_dm(dm)) { return {}; }
        if (span <= ray + 0.25f) { return Placement{0, 0, rig}; }
        const float horizontal = blend * (radius - 10.0f * dm);
        floor = pivot_z + (floor - pivot_z) * blend;
        // Lift is camera-local. Compensate its horizontal component so the
        // slider still measures ground distance when the safety floor wins.
        const auto vertical = floor - p[2];
        const auto up = (std::max)(0.0f, vertical * up_z - horizontal * dz);
        forward = (horizontal + up * dz) / up_z;
        if (!std::isfinite(forward) || !std::isfinite(up) || up > max_lift) { return {}; }
        return Placement{forward, up, rig};
    } else {
        // The two observed presentation cuts only qualify on a proven
        // crossing that still ends underground after the existing lift.
        if (dolly <= distance || p[2] + dolly * dz + lift * up_z >= 0 ||
            aim[2] < 95 || aim[2] > 180 || dz >= 0 ||
            (rig == Rig::introduction && (distance < 570 || distance > 850 || aim[0] <= p[0] || aim[1] >= p[1])) ||
            (rig == Rig::long_lens && (distance < 1250 || distance > 1650 || aim[0] <= p[0] || aim[1] <= p[1]))) {
            return {};
        }
        if (!valid_dm(resolve_dm(rig))) { return {}; }
        forward = distance - 550.0f; // The orbit slider never moves a presentation cut.
    }
    // UEVR applies lift along camera up, not world Z.
    const auto up = (std::max)(0.0f, floor - (p[2] + forward * dz)) / up_z;
    if (!std::isfinite(forward) || !std::isfinite(up) || up > max_lift) { return {}; }
    return Placement{forward, up, rig};
}

} // namespace uevr::prospi::player_focus
