#pragma once

#include "ProSpiNativeCameraLayout.hpp"
#include "ProSpiNativeCode.hpp"
#include <bit>

namespace uevr::prospi::tv_pitching {

using trace::Vector;
enum class Preset : uint8_t { unknown, ballpark = 4, close, normal, overhead, side };
enum class Status : uint8_t {
    off, unsupported, no_owner, not_ready, camera_cut, replay_unknown, replay, different_view,
    unchanged, clearance_needed, applied, limited,
};
enum class Replay : uint8_t { unknown, live, replay };

inline const char* status_text(Status status) noexcept {
    switch (status) {
    case Status::unsupported: return "No verified eBaseball layout";
    case Status::no_owner: return "Current TV camera owner not verified";
    case Status::not_ready: return "Not in verified live pitching standby";
    case Status::camera_cut: return "Camera cut left unchanged";
    case Status::replay_unknown: return "Replay state not verified";
    case Status::replay: return "Replay left unchanged";
    case Status::different_view: return "Current view left unchanged";
    case Status::unchanged: return "Mode 3 placement unchanged";
    case Status::clearance_needed: return "Placement held at the existing safe view";
    case Status::applied: return "Placement active for this TV view";
    case Status::limited: return "Placement limited by the safe dolly range";
    default: return "Waiting for By Ballpark or Overhead TV pitching";
    }
}

inline constexpr uint32_t match_root = 0x14326510, match_live = 0x1432650c;
inline constexpr uint32_t replay_class = 0x13528208, replay_vtable = 0x07b47ac8;
inline constexpr uint32_t match_vtable = 0x08567898, scene_vtable = 0x0b316fb8;
inline constexpr uint32_t factory_vtable = 0x0b896470, controller_vtable = 0x0b9841b8;
inline constexpr uint32_t regular_match_vtable = 0x0ab605e8, regular_factory_vtable = 0x0b925140;
inline constexpr uint32_t regular_wrapper_vtable = 0x0b9794e8, regular_camera_vtable = 0x0b9a33f8;
inline constexpr uint32_t regular_input_vtable = 0x0b3123e8;
inline constexpr uint32_t world_game_instance = 0x180, instance_subsystems = 0xe0;
inline constexpr uint32_t camera_cut_flags = 0x27e0, camera_cut_mask = 0x400;

inline bool supported(const trace::native::Layout& layout) noexcept {
    const auto* build = trace::native::layout_owner(layout);
    return build && build->ebaseball && build->timestamp == 1794475923;
}

template <class Read>
bool verify_contract(Read read, const trace::native::Layout& layout) noexcept {
    if (!supported(layout)) { return false; }
    constexpr native_code::Proof proofs[]{
        {0x05a17710, "488b0df9ed900e4885c975088d41ff4883c428c3e897ae01008b4824"},
        {0x05a172a0, "48893569f2900ec6055ef2900e01"},
        {0x05a1744d, "48893dbcf0900e48893dbdf0900e48893dbef0900e48893dbff0900e40883d9cf0900e"},
        {0x0621c1c9, "488b8330040000488d7b48488907488bcb488b83f80900"},
        {0x0621c28c, "488b83f80a0000488983b8000000"},
        {0x0621c413, "488b83300400004889b8409c0000"},
        {0x06217be5, "e826b1ffff488b96400b0000488bc8488986f80a"},
        {0x06213542, "488bd3488b8b10590000488983105a00004889742448488b01742fff90c002"},
        {0x062135ab, "4889b3e8590000"},
        {0x06cc775c, "488b5350488bcf488b5c24304883c4205fe94e951d00"},
        {0x0698decc, "48895e08c7461004000000c7461404000000c6"},
        {0x0698e064, "4889be88020000"},
        {0x06ea09d2, "488b4f0883b9d0000000010f84f00100008b819486000083f807740983f8010f85dc01000083bf20030000000f"},
        {0x05a3103d, "8b80f0080000413986f00800007507b807000000"},
        {0x05a33495, "488bcbe8e3d8ffff898390860000"},
        {0x05b81b8d, "e8ee18ebff8b8390860000488bcb898394860000"},
        {0x06e9f305, "8b8e948600008d41ff83f8100f87ea00000048984c8d05e00c16f9418b9480a4f9e9064903d0ffe2"},
        {0x06e9f6b8, "488bcee8002fb9fe8b4824e838150000"},
        {0x0699021c, "488d4e5041b810000000488bd3e869eda800488d4e6041b810000000488bd7e857eda8"},
        {0x06990244, "f30f117670"},
        {0x05307e35, "8189e027000000040000c3"},
        {0x04d54a84, "e8670d41004885c0740c488b8080010000"},
        {0x031a599b, "488d8ee0000000488bd3e8b6f5f8014885c0740440887865"},
        {0x05134f75, "4c8bc24883c110488d542430e84a6d8efd486344243083f8ff741a4c8d0c40488b47104a8d04c8"},
        {0x05134d4f, "488b5e604883c61048634d204c8d4e10458b5918"},
        {0x05134d8d, "498b41104885c04c0f45c8"},
        {0x05136031, "4883b9b000000000488991b8000000"},
        {0x03246c40, "488b42204533c94885c0410f95c14c03c84c894a200fb64165418800c3"},
        {0x032447d6, "488d05eb329004488903"},
        // Regular matches publish a wrapper, not the direct role-7 camera.
        {0x060c1d2d, "488d05b4e8a904488907"},
        {0x06e5be7c, "488d0565d6b10448895e28488b5c243048890633c0894608488946104889461848894620488bc648897e30"},
        {0x06e5c6a5, "488b5328488b4b30e82e4b1100488b5328488b4b3048894318e83d20110048894320488b431848894310"},
        {0x06e5c495, "488b4b10c7430801000000488b014883c4205b48ff6060"},
        {0x06e5c5b5, "488b4b28c7430800000000e8db7813ff83f8027518488b4b18488b432048894310488b014883c4205b48ff6058488b4318488bc848894310488b004883c4205b48ff6058"},
        {0x06e5c96c, "488b4b180f28de4c8bc7488bd6488b01ff90f8000000488b4b10"},
        {0x06f6f62c, "488bcfe85ce8a1ff90488d05bc3da30448890733db899f20030000899f28030000"},
        {0x06f71663, "33c08983200300008883b8040000"},
        {0x06f74f20, "89832003000083fd03750889ab20030000eb0b83fd04750689ab20030000"},
        {0x0698f4c5, "8b43104883c4205bc3"},
        // The game compares local side with the half-inning's batting side.
        {0x06cc5a03, "488b4f50e8e4ae54ff84c00f8438030000"},
        {0x0621093d, "33ff488bcb39bb6c040000400f94c733d2e8ed1f82ff3bc7740980bb68860000007471"},
        {0x062109f4, "3d092106"},
        {0x05a3295b, "488b8ba03000008bd7488b01488b5c24304883c4205f48ff60"},
        {0x061cf2bc, "8b449f50488b5c24304883c4205fc3"},
    };
    const auto link = [&](uint32_t slot, uint32_t target) {
        uintptr_t fn{};
        return read(layout.base + slot, &fn, sizeof(fn)) && fn == layout.base + target;
    };
    return std::all_of(std::begin(proofs), std::end(proofs), [&](auto proof) {
        return native_code::matches(read, layout.base, (uint32_t)layout.image_size, proof);
    }) && link(factory_vtable + 0x2c0, 0x06cc7740) && link(controller_vtable + 0xf8, 0x069901f0) &&
        link(0x08259488, 0x05307e20) && link(0x07b48968, 0x03246c40) &&
        link(regular_factory_vtable + 0x2c0, 0x06cc5290) &&
        link(regular_wrapper_vtable + 0x58, 0x06e5c5a0) && link(regular_wrapper_vtable + 0x60, 0x06e5c480) &&
        link(regular_wrapper_vtable + 0xf8, 0x06e5c940) && link(regular_wrapper_vtable + 0x188, 0x06e5c690) &&
        link(regular_camera_vtable + 0x50, 0x06f74c50) && link(regular_camera_vtable + 0x58, 0x06f715f0) &&
        link(regular_camera_vtable + 0x140, 0x0698f4b0) && link(regular_camera_vtable + 0xf8, 0x069901f0) &&
        link(regular_input_vtable + 0x60, 0x061cf2a0);
}

struct Rig {
    Preset preset{};
    Vector origin{}, target{};
    float vertical_degrees{};
};

// Exact native table entries matched to the five recorded views. They are not
// generic stadium guesses, nor proof of the active mode.
inline constexpr Rig rigs[]{
    {Preset::ballpark, {-1032.2000f, -11003.9087f, 492.1078f}, {187.7802f, 1137.4231f, 43.0023f}, std::bit_cast<float>(0x3fff9d5eu)},
    {Preset::close, {-565.5950f, -10762.9260f, 500.0f}, {137.3160f, 2287.8080f, -27.5630f}, std::bit_cast<float>(0x3fcccbb8u)},
    {Preset::normal, {-1042.9890f, -10992.5650f, 524.0f}, {105.8930f, 271.0f, 54.0f}, std::bit_cast<float>(0x3fd33333u)},
    {Preset::overhead, {0.0f, -11000.8997f, 2097.1001f}, {0.0f, -1000.0f, 100.0f}, std::bit_cast<float>(0x405f1aa0u)},
    {Preset::side, {-1043.0500f, -10993.1494f, 538.6000f}, {38.6300f, 273.1500f, 63.0500f}, std::bit_cast<float>(0x4007be77u)},
};

inline constexpr bool tunable(Preset preset) noexcept {
    return preset == Preset::ballpark || preset == Preset::overhead;
}

inline bool candidate(const Vector& origin) noexcept {
    return std::any_of(std::begin(rigs), std::end(rigs), [&](const Rig& rig) {
        return tunable(rig.preset) && trace::distance(origin, rig.origin) < 2.0f;
    });
}

inline Preset preset(const trace::NativeSource& native) noexcept {
    if (!trace::valid_source(native) || !native.pose.aspect_valid ||
        !std::isfinite(native.pose.aspect) || native.pose.aspect <= 0.1f || native.pose.aspect >= 10) {
        return Preset::unknown;
    }
    constexpr float rad = 0.017453292519943295f;
    const float degrees = 2 * std::atan(std::tan(native.pose.fov * rad * 0.5f) / native.pose.aspect) / rad;
    for (const auto& rig : rigs) {
        if (trace::distance(native.pose.location, rig.origin) > 0.1f ||
            std::abs(degrees - rig.vertical_degrees) > 0.003f) { continue; }
        if (trace::distance(native.look_at, rig.target) < 0.1f ||
            (rig.preset == Preset::side && trace::distance(native.look_at, {68.63f, 273.15f, 63.05f}) < 0.1f)) {
            return rig.preset;
        }
    }
    return Preset::unknown;
}

struct Evidence {
    Status status{Status::off};
    Preset view{};
    uint32_t frame{};
    uint32_t role{UINT32_MAX};
};

struct SubsystemMap {
    uintptr_t rows{};
    int32_t count{}, capacity{};
    std::array<uint32_t, 4> inline_bits{};
    uintptr_t extra_bits{};
    int32_t bit_count{}, bit_capacity{}, first_free{}, free_count{};
};
static_assert(sizeof(SubsystemMap) == 0x38);

template <class Read, size_t Capacity, class Live>
Replay replay_status(trace::native::Snapshot<Read, Capacity>& s, Read& read, const trace::native::Layout& layout,
    uintptr_t world, Live& live) {
    if (!trace::native::pointer(world)) { return Replay::unknown; }
    uintptr_t instance{}, owner{}, klass{};
    if (!s.ptr(world + world_game_instance, instance) || !s.ptr(layout.base + replay_class, klass)) {
        return Replay::unknown;
    }
    const auto collection = instance + instance_subsystems;
    uint8_t populating{};
    SubsystemMap map{};
    constexpr int max_rows = 64;
    if (!s.ptr(collection + 0xb8, owner) || owner != instance || !s.value(collection + 0xc0, populating) || populating ||
        !s.value(collection + 0x10, map) || !trace::native::pointer(map.rows) || map.count < 1 || map.count > max_rows ||
        map.capacity < map.count || map.bit_count != map.count || map.bit_capacity < map.count ||
        map.free_count < 0 || map.free_count >= map.count) { return Replay::unknown; }
    std::array<uint32_t, 2> bits{map.inline_bits[0], map.inline_bits[1]};
    if (map.extra_bits && (!trace::native::pointer(map.extra_bits) || !s.value(map.extra_bits, bits))) {
        return Replay::unknown;
    }
    // Read the owning GameInstance's small, typed subsystem map, not the UObject array.
    using Row = std::array<uintptr_t, 3>;
    std::array<Row, max_rows> rows{};
    if (!read(map.rows, rows.data(), map.count * sizeof(Row))) { return Replay::unknown; }
    int32_t found = -1, occupied = 0;
    for (int32_t i = 0; i < map.count; ++i) {
        if (!(bits[i / 32] & (1u << (i % 32)))) { continue; }
        ++occupied;
        if (rows[i][0] != klass) { continue; }
        if (found >= 0) { return Replay::unknown; }
        found = i;
    }
    if (occupied != map.count - map.free_count || found < 0) { return Replay::unknown; }
    Row slot{};
    std::array<uintptr_t, 5> header{};
    uint8_t replay{};
    const auto subsystem = rows[found][1];
    if (!trace::native::pointer(subsystem) || !s.value(map.rows + found * sizeof(Row), slot) || slot != rows[found] ||
        !s.value(subsystem, header) || header[0] != layout.base + replay_vtable || header[2] != klass || header[4] != instance ||
        !live(instance) || !live(subsystem) || !s.value(subsystem + 0x65, replay) || replay > 1) { return Replay::unknown; }
    return replay ? Replay::replay : Replay::live;
}

template <class Read, class Live>
Evidence observe(Read read, const trace::native::Layout& layout, const trace::NativeSource& source,
    uintptr_t world, Live live) {
    if (!supported(layout)) { return {Status::unsupported}; }
    const auto view = preset(source);
    if (view == Preset::unknown) { return {Status::different_view}; }

    trace::native::Snapshot<Read, 40> s{read};
    const auto base = layout.base;
    uintptr_t match{}, bridge{}, owner{}, scene{}, factory{}, controller{}, vt{};
    uint8_t active{};
    uint32_t frame{}, role{UINT32_MAX}, state{}, mode{}, cuts{};
    if (!s.value(base + layout.frame_rva, frame) || frame != source.frame ||
        !s.value(base + match_live, active) || active != 1 ||
        !s.ptr(base + match_root, match) || !s.ptr(match, vt) ||
        (vt != base + match_vtable && vt != base + regular_match_vtable)) {
        return {Status::no_owner, view};
    }
    const bool regular = vt == base + regular_match_vtable;
    if (!s.ptr(match + 0x9c40, bridge) || !s.ptr(bridge, owner) || owner != match ||
        !s.ptr(bridge + 0x70, scene) || !s.ptr(scene, vt) || vt != base + scene_vtable ||
        !s.ptr(scene + 0x5910, factory) || !s.ptr(factory, vt) ||
        vt != base + (regular ? regular_factory_vtable : factory_vtable) ||
        !s.ptr(factory + 0x50, owner) || owner != match ||
        !s.ptr(scene + 0x59e8, controller) || !s.ptr(controller, vt)) {
        return {Status::no_owner, view};
    }
    if (regular) {
        std::array<uintptr_t, 5> wrapped{}; // Selected, primary, alternate, match, scene.
        if (vt != base + regular_wrapper_vtable || !s.value(controller + 0x10, wrapped) ||
            wrapped[3] != match || wrapped[4] != scene || !trace::native::pointer(wrapped[1]) ||
            !s.ptr(wrapped[1], vt) || vt != base + regular_camera_vtable) {
            return {Status::no_owner, view};
        }
        if (!s.value(controller + 8, mode) || mode != 0 || wrapped[0] != wrapped[1]) {
            return {Status::not_ready, view, frame};
        }
        controller = wrapped[1];
    } else if (vt != base + controller_vtable) {
        return {Status::no_owner, view};
    }
    if (!s.ptr(controller + 8, owner) || owner != match ||
        !s.ptr(controller + 0x288, owner) || owner != scene) {
        return {Status::no_owner, view};
    }
    if (!s.value(match + 0x8694, role) ||
        !s.value(controller + 0x320, state) || state != 0) {
        return {Status::not_ready, view, frame, role};
    }
    if (regular) {
        std::array<uint32_t, 2> match_mode{};
        std::array<uintptr_t, 2> input_header{};
        uintptr_t input{};
        uint32_t local_side{}, batting_flag{}, authored_id{};
        uint8_t phase_flag{};
        // Wrapper state alone is not a role: it can own a non-pitch view too.
        if (role != 0 || !s.value(match + 0x10, match_mode) || match_mode != std::array<uint32_t, 2>{2, 0} ||
            !s.value(match + 0x8668, phase_flag) || phase_flag != 0 ||
            !s.ptr(match + 0x30a0, input) || !s.value(input, input_header) ||
            input_header[0] != base + regular_input_vtable || input_header[1] != match ||
            !s.value(input + 0x50, local_side) || local_side > 1 ||
            !s.value(match + 0x46c, batting_flag) || batting_flag > 1 || local_side == uint32_t(batting_flag == 0) ||
            !s.value(controller + 0x10, authored_id) || authored_id != uint32_t(view)) {
            return {Status::not_ready, view, frame, role};
        }
    } else if (role != 7 || !s.value(match + 0xd0, mode) || mode == 1) {
        return {Status::not_ready, view, frame, role};
    }
    if (!trace::native::pointer(source.camera_manager) || !s.value(source.camera_manager + camera_cut_flags, cuts) ||
        (cuts & camera_cut_mask)) { return {Status::camera_cut, view, frame, role}; }
    std::array<float, 9> packet{};
    if (!s.value(controller + 0x50, packet)) { return {Status::no_owner, view}; }
    const Vector origin{10*packet[0], 10*packet[2], 10*packet[1]};
    const Vector aim{10*packet[4], 10*packet[6], 10*packet[5]};
    constexpr float degrees = 57.29577951308232f;
    const auto hfov = 2 * std::atan(std::tan(packet[8] * 0.5f) * source.pose.aspect) * degrees;
    if (!trace::finite(origin) || !trace::finite(aim) || !std::isfinite(hfov) ||
        trace::distance(origin, source.pose.location) >= 0.25f ||
        trace::distance(aim, source.look_at) >= 0.25f || std::abs(hfov - source.pose.fov) >= 0.01f) {
        return {Status::different_view, view};
    }
    const auto replay = replay_status(s, read, layout, world, live);
    if (replay != Replay::live) {
        return {replay == Replay::replay ? Status::replay : Status::replay_unknown, view, frame, role};
    }
    if (!s.verify() || !read(base + layout.frame_rva, &frame, sizeof(frame)) || frame != source.frame) {
        return {Status::different_view, view};
    }
    return {Status::unchanged, view, frame, role};
}

inline constexpr int32_t dolly_min_cm = -1200, dolly_max_cm = 1600;
inline constexpr int32_t fov_min_percent = 70, fov_max_percent = 130;

struct Tuning {
    int32_t dolly_cm{}, fov_percent{100};

    bool operator==(const Tuning&) const = default;
};

inline constexpr Tuning ballpark_default{-60, 100}, overhead_default{400, 100};

struct Tunings {
    Tuning ballpark{ballpark_default}, overhead{overhead_default};
};

inline constexpr Tuning clamp_tuning(Tuning t) noexcept {
    return {std::clamp(t.dolly_cm, dolly_min_cm, dolly_max_cm),
        std::clamp(t.fov_percent, fov_min_percent, fov_max_percent)};
}

struct Adjustment {
    float dolly_delta{};
    Status status{};

    bool applied() const noexcept { return dolly_delta != 0 && (status == Status::applied || status == Status::limited); }
};

inline Adjustment adjust(const Evidence& proof, const trace::NativeSource& source, float dolly, float lift,
    const Tunings& tunings = {}) noexcept {
    if (proof.status != Status::unchanged) { return {0, proof.status}; }
    if (!tunable(proof.view)) { return {0, Status::unchanged}; }
    if (proof.frame != source.frame || !trace::valid_source(source) || !std::isfinite(dolly) || !std::isfinite(lift)) {
        return {0, Status::different_view};
    }
    const bool ballpark = proof.view == Preset::ballpark;
    const auto tuning = clamp_tuning(ballpark ? tunings.ballpark : tunings.overhead);
    const bool expected = ballpark ? dolly >= 9100 && dolly <= 9250 : dolly >= 7100 && dolly <= 7275;
    if (!expected || lift < 0 || lift > 80) {
        return {0, Status::different_view};
    }
    if (!tuning.dolly_cm && tuning.fov_percent == 100) { return {0, Status::unchanged}; }
    auto requested = dolly + float(tuning.dolly_cm);
    if (tuning.fov_percent != 100) {
        // Match the angular change at the authored focus, without scaling either eye's projection.
        constexpr float radians_per_half_degree = 0.008726646259971648f;
        const auto half = source.pose.fov * radians_per_half_degree;
        const auto ratio = std::tan(half * (float(tuning.fov_percent) / 100.0f)) / std::tan(half);
        if (!std::isfinite(ratio) || ratio <= 0 || requested >= source.focus_distance) {
            return {0, Status::different_view};
        }
        requested = source.focus_distance - (source.focus_distance - requested) * ratio;
    }
    const auto drop = (source.pose.location[2] - source.look_at[2]) / source.focus_distance;
    if (!std::isfinite(requested) || !std::isfinite(drop) || drop <= 0) { return {0, Status::clearance_needed}; }
    const auto back = (std::max)(0.0f, dolly + float(dolly_min_cm));
    const auto front = (std::min)({dolly + float(dolly_max_cm), source.focus_distance - 1400.0f,
        (source.pose.location[2] + lift - 120.0f) / drop});
    if (!std::isfinite(front) || front < dolly) { return {0, Status::clearance_needed}; }
    const auto target = std::clamp(requested, back, front);
    return {target - dolly, target != requested ? Status::limited :
        (target != dolly ? Status::applied : Status::unchanged)};
}

} // namespace uevr::prospi::tv_pitching
