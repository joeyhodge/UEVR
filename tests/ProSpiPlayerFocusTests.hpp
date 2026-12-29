#pragma once

#include "mods/vr/ProSpiCameraCutGuard.hpp"
#include "mods/vr/ProSpiPlayerFocus.hpp"

namespace prospi_player_focus_tests {

template<class Require>
void run(Require require) {
    using namespace uevr::prospi;
    constexpr shot::Identity owner{{0x10000, 1, 1, 2}, {0x20000, 2, 3, 4}, {0x30000, 3, 5, 6},
        0x40000, 0x50000, true, true, false};
    const auto camera = [&](trace::Vector position, trace::Vector target, float fov = 30.07864f) {
        trace::NativeSource s{};
        const auto x = target[0] - position[0], y = target[1] - position[1];
        constexpr float deg = 57.29577951f;
        s.pose = {position, {deg * std::atan2(target[2] - position[2], std::hypot(x,y)), deg * std::atan2(y,x), 0},
            fov, 16.0f/9, 0, true, true};
        s.look_at = target;
        s.focus_distance = trace::distance(position, target);
        s.time_ns = 1;
        s.camera_manager = owner.manager.address;
        s.object = owner.native_camera;
        s.camera_actor = owner.camera_actor;
        s.status = trace::SourceStatus::accepted;
        return s;
    };
    const auto place = [&](const trace::NativeSource& s, float dolly = 4023.78f, float lift = 400) {
        auto input = s.pose;
        input.fov = 0; // CalculateStereoViewOffset does not provide the lens.
        return player_focus::place(s.pose, input, owner, owner, s, 2, dolly, lift, 175, 400);
    };
    // Includes a moving target in shallow right and the run toward center.
    for (const auto& aim : {trace::Vector{3500,-7000,229}, trace::Vector{3650,-2848,229}, trace::Vector{833,-6268,229}}) {
        for (const float height : {100.f, 260.f, 485.9375f}) {
            for (int yaw = 0; yaw < 360; yaw += 5) {
                const float angle = yaw * 0.017453293f;
                const auto s = camera({aim[0] + 1900 * std::cos(angle), aim[1] + 1900 * std::sin(angle), height}, aim);
                for (const auto dolly : {0.f, 4023.78f}) {
                    const auto p = place(s, dolly);
                    require(p && p->rig == player_focus::Rig::orbit && p->lift == 0 &&
                        std::abs(1900 * (1 - p->dolly / s.focus_distance) - 550) < 0.01f,
                        "right-field orbit changed distance during rotation");
                }
            }
        }
    }
    const auto life = camera({3900,-7500,229}, {3850,-7413.4f,212});
    const auto out = camera({3900,-9400,260}, {3900,-7500,229});
    const auto eye = place(life);
    require(eye && !eye->dolly && !eye->lift, "Life direction ray used as a player target");
    const auto released = player_focus::place(life.pose, out.pose, owner, owner, out, 2, 0, 0, 175, 400);
    require(released && released->dolly > 1349 && released->dolly < 1351, "trigger release retained Life position");
    for (float w = 1; w > 0.0001f; w *= 0.75f) {
        const auto s = camera({3900,-7500-1900*w,229}, {3900,-7500+100*(1-w),229});
        const auto p = place(s);
        require(p && std::abs(1900*w - p->dolly - 550*w) < 0.25f && !p->lift,
            "trigger zoom drifted past the player");
    }
    const auto intro = camera({4093,-6712,558}, {4519,-6863,112}, 51.324f);
    const auto pan = camera({-1150,-11000,480}, {-253,-9987,155}, 5.186f);
    for (const auto& s : {intro, pan}) {
        const auto p = place(s, s.pose.fov > 10 ? 2290.f : 7256.f);
        require(p && !p->lift && std::abs(s.focus_distance - p->dolly - 550) < 0.01f &&
            s.pose.location[2] + (s.look_at[2] - s.pose.location[2]) * p->dolly / s.focus_distance >= 175,
            "below-field presentation was not recovered");
        require(!place(s, s.focus_distance + 1, 0) && !place(s, 0, 0), "ordinary presentation moved");
    }
    require(!place(camera({-1150,-11000,480}, {58,2,138}, 0.94f)) &&
        !place(camera({3900,-9400,260}, {3900,-7500,750})) &&
        !place(camera({3900,-9400,260}, {3900,-7500,229}, 31)) &&
        !place(camera({3900,-9400,229}, {3900,-7670,229})) &&
        !place(camera({3900,-9400,260}, {0,0,120})), "ball track or unrelated lens retargeted");
    auto changed = owner;
    changed.view_target.serial++;
    require(!player_focus::place(out.pose, out.pose, owner, changed, out, 2, 4024, 0, 175, 400) &&
        !player_focus::place(out.pose, out.pose, owner, owner, out, 50'000'002, 4024, 0, 175, 400) &&
        !player_focus::place(out.pose, life.pose, owner, owner, out, 2, 4024, 0, 175, 400),
        "stale, mismatched or retired camera authorized Player Focus");
    cut_guard::ViewCache cache{};
    cache.publish(2, 3, out.pose, 2, {cut_guard::Status::authored_window, 1350, 0, out}, true, 0, false, true);
    require(cache.read(2, 3, out.pose, 3, true, 0, false, true).has_value() &&
        !cache.read(2, 3, out.pose, 3, true) && !cache.read(2, 4, out.pose, 3, true, 0, false, true) &&
        !cache.read(2, 3, life.pose, 3, true, 0, false, true), "focus placement leaked to another eye pose or frame");
}

} // namespace prospi_player_focus_tests
