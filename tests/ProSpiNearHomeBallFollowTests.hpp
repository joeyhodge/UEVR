#pragma once

#include "EBaseballFramingRepairTests.hpp"
#include <nlohmann/json.hpp>

namespace prospi_near_home_ball_follow_tests {

inline void run(const nlohmann::json& fixture, auto require, auto endpoint) {
    namespace cg = uevr::prospi::cut_guard;
    namespace fg = uevr::prospi::focus_guard;
    namespace rp = uevr::prospi::repair;
    namespace trace = uevr::prospi::trace;
    namespace helpers = ebaseball_framing_tests;
    const auto stereo = fg::common_openxr_window(fixture.at("stereo_tangents").get<std::array<std::array<float, 4>, 2>>(), .004f);
    const auto owner = helpers::identity();
    const auto origin = fixture.at("origin").get<trace::Vector>();
    const auto [forward, right, up] = fixture.at("base_offsets").get<trace::Vector>();
    const auto floor = fixture.at("floor").get<float>();
    constexpr float margin = 3.4f;
    size_t crossed{}, controls{};
    for (const auto& row : fixture.at("samples")) {
        const bool should_apply = row.at("expected") == "crossed";
        const auto prefix = "Low home pan " + row.at("time").get<std::string>() + ": ";
        const auto expect = [&](bool passed, const char* message) { require(passed, prefix + message); };
        auto r = helpers::request();
        const auto fov = row.at("fov").get<float>(), aspect = row.at("aspect").get<float>();
        r.camera.camera = {origin, row.at("angles").get<trace::Vector>(), fov, aspect, 0, true, true};
        r.camera.zone = should_apply ? 1 : 2;
        r.camera.dolly = row.at("dolly"); r.camera.max_lift = fixture.at("max_lift");
        r.camera.forward_offset = forward; r.camera.right_offset = right; r.camera.up_offset = up;
        r.camera.floor = r.field_floor = r.legacy_floor = floor;
        const auto recorded = row.at("neutral_origin").get<trace::Vector>();
        // The normal log has a rounded neutral position, not the lift scalar.
        constexpr auto radians = std::numbers::pi_v<double> / 180;
        const auto pitch = r.camera.camera.rotation[0] * radians, roll = r.camera.camera.rotation[2] * radians;
        r.camera.lift = float((recorded[2] - origin[2] - std::sin(pitch) * (r.camera.dolly + forward) +
            std::cos(pitch) * std::sin(roll) * right) / (std::cos(pitch) * std::cos(roll)) - up);
        r.ball_follow = r.allow_near_home_ball_follow = should_apply;
        r.stereo_window = stereo;
        auto native = helpers::source(r, row.at("focus").get<float>());
        native.look_at = row.at("look_at").get<trace::Vector>(); native.frame = row.at("native_frame");
        native.pose.aspect = aspect;
        const auto now = r.camera.now_ns;
        const auto input = r.camera.camera;
        const cg::Snapshot s{.camera = input, .dolly = r.camera.dolly, .lift = r.camera.lift,
            .time_ns = now, .automatic = true, .identity = owner, .framing_repair = r, .framing_identity_only = true};
        const auto baseline = cg::evaluate(s, input, now);
        const auto original = endpoint(r.camera, {.dolly = baseline.dolly, .lift = baseline.lift}, aspect);
        expect(trace::distance(original.location, recorded) < .65f, "rounded input did not reproduce the recorded neutral view");
        const auto before = trace::target_framing(original, native.look_at);
        expect(before.valid && before.behind == should_apply, "recorded shot did not reproduce the logged focus crossing/control");
        rp::Continuity continuity;
        const auto d = cg::repair_current(s, input, now, owner, native, margin, baseline, continuity, stereo);
        if (!should_apply) {
            expect(d.status == baseline.status && d.dolly == baseline.dolly && d.lift == baseline.lift,
                "a good pan from the same rig changed");
            ++controls;
            continue;
        }

        expect(rp::select(r) == fg::AuthoredScope::near_home_ball_follow &&
            d.status == cg::Status::authored_window && d.repair_reason == rp::Reason::near_home_ball_follow_focus &&
            d.dolly < baseline.dolly && d.lift < baseline.lift && rp::window_contains(r, native, d.dolly, d.lift, margin),
            "the proved crossing must shorten the dolly and discard excess unsigned lift");
        const auto corrected = endpoint(r.camera, {.dolly = d.dolly, .lift = d.lift}, aspect);
        expect(corrected.location[2] >= floor && std::abs(corrected.location[2] - (floor + 2)) < .1f,
            "the signed endpoint must keep the existing floor and its clearance margin");
        helpers::verify_projection(r, native, {d.repair_reason, d.dolly, d.lift, true}, margin, expect);

        auto in_front = r; in_front.camera.dolly = 2000;
        expect(rp::select(in_front) == fg::AuthoredScope::near_home_ball_follow && !rp::evaluate(in_front, native, margin).applied,
            "an admitted low home rig with its focus in front must not change");
        auto barely_behind = r; barely_behind.camera.dolly = native.focus_distance - forward + 20;
        expect(rp::select(barely_behind) == fg::AuthoredScope::near_home_ball_follow && !rp::evaluate(barely_behind, native, margin).applied,
            "a marginal crossing is not sufficient proof");
        auto different_floor = r; different_floor.legacy_floor += 30;
        expect(!rp::select(different_floor), "do not replace another floor policy");
        auto high_foul = r; high_foul.camera.zone = 3; high_foul.camera.camera.location[2] = 1400;
        expect(!rp::select(high_foul), "high foul-ball shots are not eligible");
        auto manual = r; manual.manual_controls = true;
        expect(!rp::select(manual), "a manual camera override stays unchanged");
        auto other_game = r; other_game.ebaseball = false;
        expect(!rp::select(other_game), "ProSpi 2025 and other games are excluded");
        auto synthetic_target = helpers::source(r, 2720);
        expect(!rp::evaluate(r, synthetic_target, margin).applied, "another target from this rig is not the recorded home-plate target");

        auto expired = native; expired.time_ns = now - 50'000'001;
        auto next_owner = owner; ++next_owner.view_target.serial;
        const auto unavailable = [&](const auto& source, const auto& identity, fg::StereoWindow optics) {
            const auto no = cg::repair_current(s, input, now, identity, source, margin, baseline, continuity, optics);
            expect(no.status == baseline.status && no.dolly == baseline.dolly && no.lift == baseline.lift,
                "no repair on stale focus, changed owner, or unverified optics");
        };
        unavailable(expired, owner, stereo); unavailable(native, next_owner, stereo); unavailable(native, owner, {});
        ++crossed;
    }
    require(crossed == 12 && controls == 30, "Missing low-home samples or unchanged controls");

    // Same tripod, different lens: the assisted start of cut 63 passed the
    // focus before handing off to an unassisted pan at ~819 cm.
    auto intro = helpers::request();
    intro.ball_follow = intro.allow_near_home_ball_follow = intro.ease_recovery = true;
    intro.camera.camera = {{1450,-1950,50},{2.07248f,124.5051f,0},23.90523f,1.777778f,0,true,true};
    intro.camera.dolly = 3200;
    intro.camera.lift = 235.724f;
    intro.camera.home_intro_dolly = 818.5f;
    intro.stereo_window = stereo;
    auto native = helpers::source(intro, 2401.136f);
    native.look_at = {90.69824f,27.42565f,136.83278f};
    const auto input = intro.camera.camera;
    const auto now = intro.camera.now_ns;
    const cg::Snapshot s{.camera = input, .dolly = intro.camera.dolly, .lift = intro.camera.lift,
        .time_ns = now, .automatic = true, .identity = owner, .framing_repair = intro, .framing_identity_only = true};
    const auto baseline = cg::evaluate(s, input, now);
    const auto before = endpoint(intro.camera, {.dolly = baseline.dolly, .lift = baseline.lift}, input.aspect);
    require(trace::target_framing(before, native.look_at).behind, "reproduce the low intro crossing");
    rp::Continuity continuity;
    const auto d = cg::repair_current(s, input, now, owner, native, margin, baseline, continuity, stereo);
    const auto after = endpoint(intro.camera, {.dolly = d.dolly, .lift = d.lift}, input.aspect);
    require(d.status == cg::Status::authored_window && d.repair_reason == rp::Reason::near_home_ball_follow_focus &&
        std::abs(d.dolly - intro.camera.home_intro_dolly) < .01f && std::abs(after.location[2] - 172) < .1f &&
        rp::window_contains(intro, native, d.dolly, d.lift, margin),
        "low intro returns to the unassisted pan with stereo clearance");
    helpers::verify_projection(intro, native, {d.repair_reason,d.dolly,d.lift,true}, margin, require);
    auto disabled = intro; disabled.ease_recovery = false;
    auto normal = intro; normal.camera.home_intro_dolly = 0;
    auto nearby = intro; nearby.camera.camera.fov = 20;
    auto mirrored = intro; mirrored.camera.camera.location[1] *= -1;
    auto wrong_end = intro; wrong_end.camera.home_intro_dolly = 951;
    auto uncapped = intro; uncapped.camera.dolly = 3000;
    auto manual = intro; manual.manual_controls = true;
    auto other = intro; other.ebaseball = false;
    for (const auto& control : {disabled,normal,nearby,mirrored,wrong_end,uncapped,manual,other}) {
        require(!rp::select(control), "low intro must not affect other pans, profiles, or overrides");
    }
    auto expired = native; expired.time_ns = now - 50'000'001;
    auto different = owner; ++different.view_target.serial;
    require(!rp::evaluate(intro, helpers::source(intro,2200), margin).applied &&
        cg::repair_current(s,input,now,owner,expired,margin,baseline,continuity,stereo).dolly == baseline.dolly &&
        cg::repair_current(s,input,now,different,native,margin,baseline,continuity,stereo).dolly == baseline.dolly &&
        cg::repair_current(s,input,now,owner,native,margin,baseline,continuity,{}).dolly == baseline.dolly,
        "low intro still needs the current target, owner and eye geometry");
}

} // namespace prospi_near_home_ball_follow_tests
