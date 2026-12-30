#include "mods/vr/ProSpiCameraFraming.hpp"
#include "mods/vr/ProSpiNativeFocusGuard.hpp"
#include "mods/vr/ProSpiAuthoredTargetGuard.hpp"
#include "ProSpiAuthoredFramingTests.hpp"
#include "EBaseballFramingRepairTests.hpp"
#include "EBaseballSlowShotTests.hpp"
#include "EBaseballHomePanFramingTests.hpp"
#include "ProSpiBookkeepingTests.hpp"
#include "ProSpiSubjectFramingTests.hpp"
#include "ProSpiTvPitchingTests.hpp"
#include "ProSpiPlayerFocusTests.hpp"
#include "ProSpiPlatePairTests.hpp"
#include "mods/vr/ProSpiCameraCutGuard.hpp"

#include <nlohmann/json.hpp>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <map>
#include "ProSpiNearHomeBallFollowTests.hpp"
#include <random>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

using namespace uevr::prospi::framing;
using Json = nlohmann::json;
void run_prospi_camera_matching_tests();
namespace {
void require(bool ok, const std::string& message) {
    if (!ok) { throw std::runtime_error(message); }
}
Json read_json(const std::filesystem::path& path) {
    std::ifstream input(path);
    require(input.good(), "Could not open " + path.string());
    return Json::parse(input);
}
Pose read_pose(const Json& p) {
    return {p.at("location").get<Vector>(), p.at("rotation").get<Vector>(), p.at("fov").get<float>()};
}
Request read_request(const Json& r) {
    return {
        .camera = read_pose(r.at("camera")), .mode = r.at("mode"),
        .prospi = r.at("prospi"), .dolly_enabled = r.at("dolly_enabled"),
        .sequencer_enabled = r.at("sequencer_enabled"), .safety_enabled = r.at("safety_enabled"),
        .exact_override = r.at("exact_override"), .learned = r.at("learned"),
        .eligible_family = r.at("eligible_family"), .protected_risk = r.at("protected_risk"),
        .focus = r.at("focus"), .legacy_ceiling = r.at("legacy_ceiling"),
        .effective_fov = r.at("effective_fov"), .base_fov = r.at("base_fov"),
        .forward_offset = r.at("forward_offset"), .right_offset = r.at("right_offset"),
        .up_offset = r.at("up_offset"), .max_safety_up = r.at("max_safety_up"),
        .required_floor = r.at("required_floor"),
    };
}
Calibration read_calibration(const Json& c) {
    return {read_pose(c.at("pose")), c.at("focus"), c.at("min_fov"), c.at("multiplier"),
        c.at("confidence"), c.at("center_field_family")};
}
std::vector<Calibration> read_matches(const Json& list) {
    std::vector<Calibration> out;
    for (const auto& c : list) { out.push_back(read_calibration(c)); }
    return out;
}
void captured_fixtures(const Json& fixtures) {
    size_t accepted{};
    for (const auto& f : fixtures.at("fixtures")) {
        auto r = read_request(f.at("request"));
        const auto matches = read_matches(f.at("matches"));
        const auto d = evaluate(r, matches);
        const auto name = f.at("name").get<std::string>();
        require(d.accepted() == f.at("expected_accepted").get<bool>(), name + ": " + status_name(d.status));
        if (d.accepted()) {
            ++accepted;
            require(d.learned_focus > f.at("recorded_focus").get<float>(), name + ": no framing improvement proposed");
            require(d.proposed_dolly > 0 && d.proposed_dolly < d.learned_focus, name + ": dolly overshot focus");
        }
        // The helper must have no effect on every historical mode, including overlapping good cuts.
        for (int mode = 0; mode <= 2; ++mode) {
            r.mode = mode;
            const auto legacy = evaluate(r, matches);
            require(legacy.status == Status::not_selected && legacy.learned_focus == 0 && legacy.proposed_dolly == 0,
                name + ": old mode changed");
        }
    }
    require(accepted != 0 && accepted != fixtures.at("fixtures").size(), "Fixtures need accepted and fallback cameras");
    std::cout << "Captured Tokyo Dome fixtures: " << fixtures.at("fixtures").size() << ", accepted=" << accepted << '\n';
}
void guards(const Json& fixtures) {
    const auto found = std::find_if(fixtures.at("fixtures").begin(), fixtures.at("fixtures").end(), [](const Json& sample) {
        return sample.at("name").get<std::string>() == "bad_behind_pitcher_0";
    });
    require(found != fixtures.at("fixtures").end(), "Missing guard fixture");
    const auto& f = *found;
    const auto base = read_request(f.at("request"));
    const auto matches = read_matches(f.at("matches"));
    require(evaluate(base, matches).accepted(), "Invalid guard fixture");
    auto reject = [&](Request r, const char* name) { require(!evaluate(r, matches).accepted(), name); };
    for (auto field : {&Request::prospi, &Request::dolly_enabled, &Request::sequencer_enabled,
                      &Request::safety_enabled, &Request::learned, &Request::eligible_family}) {
        auto r = base; r.*field = false; reject(r, "Capability gate bypassed");
    }
    auto r = base; r.exact_override = true;
    require(evaluate(r, matches).status == Status::exact_override, "Exact override changed");
    r = base; r.protected_risk = true; reject(r, "Protected risk changed");
    r = base; r.camera.location[0] = 6710; reject(r, "Stand rig accepted");
    r = base; r.camera.location[1] = 500; reject(r, "Behind-plate rig accepted");
    r = base; r.camera.location[2] = 0; reject(r, "Under-ground rig accepted");
    r = base; r.camera.rotation[1] = -90; reject(r, "Backward rig accepted");
    r = base; r.camera.rotation[0] = -50; reject(r, "Steep rig accepted");
    r = base; r.camera.fov = 90; reject(r, "Wide shot accepted");
    r = base; r.mode = 4; reject(r, "Unknown mode accepted");
    r = base; r.focus += 20; reject(r, "Post-match override bypassed");
    r = base; r.base_fov = r.effective_fov; reject(r, "Non-forward dolly accepted");
    r = base; r.forward_offset = 10000; reject(r, "Home-plate overshoot accepted");
    r = base; r.right_offset = 3000; reject(r, "Unbounded lateral offset accepted");
    r = base; r.max_safety_up = 4000; reject(r, "Unbounded lifted framing accepted");
    r = base; r.max_safety_up = 0; reject(r, "Insufficient floor clearance accepted");
    require(!evaluate(base, {}).accepted(), "Absent support accepted");
    require(!evaluate(base, {matches.data(), 1}).accepted(), "Single automatic match accepted");
    auto candidates = matches; candidates.push_back(matches.front());
    require(!evaluate(base, candidates).accepted(), "Oversized support accepted");
    candidates = matches; candidates[0].focus = 20000;
    require(evaluate(base, candidates).status == Status::conflicting_focus, "Conflicting matches accepted");
    candidates = matches; candidates[0].confidence = .79f;
    require(evaluate(base, candidates).status == Status::weak_match, "Weak match accepted");
    candidates = matches; candidates[0].pose.location[0] = 2000;
    require(evaluate(base, candidates).status == Status::weak_match, "Distant match accepted");
    candidates = matches; candidates[0].center_field_family = false;
    require(!evaluate(base, candidates).accepted(), "Different preset family accepted");
    for (const float bad : {std::numeric_limits<float>::quiet_NaN(), std::numeric_limits<float>::infinity(), -std::numeric_limits<float>::infinity()}) {
        for (auto field : {&Request::focus, &Request::legacy_ceiling, &Request::effective_fov, &Request::base_fov,
                          &Request::forward_offset, &Request::right_offset, &Request::up_offset, &Request::max_safety_up,
                          &Request::required_floor}) {
            r = base; r.*field = bad; reject(r, "Non-finite input accepted");
        }
        for (auto field : {&Calibration::focus, &Calibration::min_fov, &Calibration::multiplier, &Calibration::confidence}) {
            candidates = matches; candidates[0].*field = bad;
            require(!evaluate(base, candidates).accepted(), "Non-finite calibration accepted");
        }
        for (size_t axis = 0; axis < 3; ++axis) {
            r = base; r.camera.location[axis] = bad; reject(r, "Non-finite position accepted");
            r = base; r.camera.rotation[axis] = bad; reject(r, "Non-finite rotation accepted");
            candidates = matches; candidates[0].pose.location[axis] = bad;
            require(!evaluate(base, candidates).accepted(), "Non-finite saved position accepted");
        }
    }
    r = base; r.camera.rotation[1] += 360;
    require(evaluate(r, matches).accepted(), "Wrapped yaw rejected");
    candidates = matches; std::reverse(candidates.begin(), candidates.end());
    require(std::abs(evaluate(base, candidates).learned_focus - evaluate(base, matches).learned_focus) < .01f,
        "Support order changed the blend");
}

namespace fg = uevr::prospi::focus_guard;
namespace trace = uevr::prospi::trace;

fg::Request focus_request() {
    return {.camera = {{350, -3300, 50}, {1.87921035f, 47.73176193f, 0}, 3.07712674f, 0, 0, true},
        .camera_manager = 0x100000, .now_ns = 1'000'000'000, .mode = 3, .zone = 1,
        .enabled = true, .prospi = true, .dolly_enabled = true, .sequencer_enabled = true,
        .safety_enabled = true, .automatic_source = true, .dolly = 2800,
        .lift = 211.617249f, .predicted_z = -41.617249f, .floor = 170, .max_lift = 400, .base_fov = 90};
}
trace::NativeSource focus_source(const fg::Request& r, float focus = 2789.7473f) {
    trace::NativeSource s{};
    s.pose = r.camera; s.pose.aspect = 16.0f / 9.0f; s.pose.aspect_valid = true;
    s.camera_manager = r.camera_manager; s.object = 0x200000; s.camera_actor = 0x300000;
    s.time_ns = r.now_ns; s.focus_distance = focus; s.status = trace::SourceStatus::accepted;
    const auto forward = trace::forward(s.pose);
    for (size_t i = 0; i < 3; ++i) { s.look_at[i] = s.pose.location[i] + forward[i] * focus; }
    return s;
}
trace::Pose focus_endpoint(const fg::Request& r, const fg::Decision& d, float aspect) {
    auto p = r.camera; p.fov = r.base_fov; p.aspect = aspect; p.aspect_valid = true;
    constexpr float radians = 0.017453292519943295f;
    const auto pitch = p.rotation[0] * radians, yaw = p.rotation[1] * radians, roll = p.rotation[2] * radians;
    const auto forward = trace::forward(p);
    const trace::Vector right0{-std::sin(yaw), std::cos(yaw), 0};
    const trace::Vector up0{-std::sin(pitch) * std::cos(yaw), -std::sin(pitch) * std::sin(yaw), std::cos(pitch)};
    for (size_t i = 0; i < 3; ++i) {
        const auto right = std::cos(roll) * right0[i] - std::sin(roll) * up0[i];
        const auto up = std::cos(roll) * up0[i] + std::sin(roll) * right0[i];
        p.location[i] += forward[i] * (d.dolly + r.forward_offset) + right * r.right_offset + up * (d.lift + r.up_offset);
    }
    return p;
}
void check_focus_endpoint(const fg::Request& r, const trace::NativeSource& s, const fg::Decision& d) {
    const auto p = focus_endpoint(r, d, s.pose.aspect);
    const auto f = trace::target_framing(p, s.look_at);
    require(d.dolly <= r.dolly && d.dolly >= 0 && (fg::close_rig(r) || d.lift <= r.lift) && d.lift <= r.max_lift,
        "Focus guard increased travel/lift or exceeded budget");
    require(p.location[2] >= r.floor + 1.999f && std::abs(p.location[2] - d.end_z) < .01f,
        "Focus guard dropped the configured floor");
    require(f.valid && !f.behind && f.clip_estimate_valid && std::abs(f.ndc_x) <= .951f && std::abs(f.ndc_y) <= .951f,
        "Focus guard endpoint lost authored point");
    require(std::abs(f.depth - d.target_depth) < .01f, "Reported focus depth disagrees with geometry");
}
void current_near_home_height_guards() {
    // Recorded Oct 9 rig/telephoto range; focus is a synthetic validated source,
    // not a claim that the old unsupported-layout recording captured its target.
    for (const auto fov : {7.0f, 8.0f, 8.01f, 10.5f, 12.0f}) {
        for (const auto pitch : {3.0f, 3.5f, 4.0f}) {
            auto r = focus_request(); r.camera.rotation = {pitch, 102.5f, 0}; r.camera.fov = fov;
            const auto s = std::sin(pitch * .017453292519943295f);
            r.predicted_z = r.camera.location[2] - s * r.dolly;
            r.lift = r.floor - r.predicted_z;
            const auto source = focus_source(r, 5500);
            const auto d = fg::evaluate(r, source);
            require(fg::eligible(r) && d.status == fg::Status::signed_height && d.dolly == r.dolly && d.lift == 0 &&
                d.end_z >= r.floor + 2, "Marked upward telephoto rig retained unsigned safety lift");
            check_focus_endpoint(r, source, d);
            auto unavailable = source; unavailable.status = trace::SourceStatus::unsupported_layout;
            const auto original = fg::evaluate(r, unavailable);
            require(!original.applied() && original.dolly == r.dolly && original.lift == r.lift,
                "Telephoto envelope correction bypassed source validation");
            r.protected_camera = true;
            require(!fg::eligible(r) && !fg::evaluate(r, source).applied(), "Protected telephoto shot changed");
        }
    }
    auto r = focus_request(); r.camera.fov = 10.5f; r.camera.rotation = {3.5f, 102.5f, 0};
    const auto fallback = [](const fg::Request& other) {
        const auto d = fg::evaluate(other, focus_source(other, 5500));
        require(!fg::eligible(other) && !d.applied() && d.dolly == other.dolly && d.lift == other.lift,
            "Near-home extension affected an unrelated camera");
    };
    auto outside = r; outside.zone = 4; outside.camera.location = {-4000, -6000, 50};
    outside.camera.rotation[1] = 56; fallback(outside);
    for (auto yaw : {74.99f, 125.01f}) { outside = r; outside.camera.rotation[1] = yaw; fallback(outside); }
    outside = r; outside.camera.fov = 12.01f; fallback(outside);
    outside = r; outside.camera.location[2] = 151; fallback(outside);
    outside = r; outside.camera.rotation[0] = -.1f; fallback(outside);
    outside = r; outside.camera.location[1] = -2700; fallback(outside);
}
void current_marked_height_fixtures(const Json& fixtures) {
    require(fixtures.at("samples").size() == 12, "Marked-cut fixture coverage changed");
    float highest_before{}, highest_after{};
    for (const auto& sample : fixtures.at("samples")) {
        auto r = focus_request(); const auto p = read_pose(sample.at("input"));
        r.camera = {p.location, p.rotation, p.fov, 0, 0, true};
        r.dolly = sample.at("dolly_after"); r.lift = sample.at("safety_up");
        r.predicted_z = sample.at("safety_predicted_z"); r.floor = sample.at("safety_min_z");
        r.max_lift = sample.at("safety_max_up"); r.base_fov = sample.at("base_fov");
        const auto source = focus_source(r, 5500); // Synthetic target; old trace has no valid native source.
        const auto d = fg::evaluate(r, source);
        require(fg::eligible(r) && d.status == fg::Status::signed_height && d.dolly == r.dolly && d.lift == 0,
            "Actual marked-positive-pitch cut retained the erroneous safety lift");
        check_focus_endpoint(r, source, d);
        const auto before = focus_endpoint(r, {.dolly = r.dolly, .lift = r.lift}, source.pose.aspect);
        highest_before = (std::max)(highest_before, before.location[2]);
        highest_after = (std::max)(highest_after, d.end_z);
        auto protected_shot = r; protected_shot.protected_camera = true;
        const auto old = fg::evaluate(protected_shot, source);
        require(!old.applied() && old.dolly == r.dolly && old.lift == r.lift, "Protected marked shot changed");
    }
    require(highest_before > 500 && highest_after < 250, "Marked-cut signed-height regression not exercised");
    std::cout << "Actual marked-cut inputs: 12, synthetic-source max height=" << highest_before << " -> " << highest_after << " cm\n";
}
void native_focus_guards() {
    const auto base = focus_request();
    const auto source = focus_source(base);
    const auto decision = fg::evaluate(base, source);
    require(fg::eligible(base), "Valid recorded rig is ineligible");
    require(decision.status == fg::Status::target_capped && decision.dolly < 2789.7473f && decision.lift < 40,
        "Captured near-home overshoot not corrected");
    check_focus_endpoint(base, source, decision);
    auto expect_fallback = [&](fg::Request r, trace::NativeSource s, const char* name) {
        const auto d = fg::evaluate(r, s);
        require(!d.applied() && d.dolly == r.dolly && d.lift == r.lift && d.predicted_z == r.predicted_z, name);
    };
    for (auto field : {&fg::Request::enabled, &fg::Request::prospi, &fg::Request::dolly_enabled,
                      &fg::Request::sequencer_enabled, &fg::Request::safety_enabled, &fg::Request::automatic_source}) {
        auto r = base; r.*field = false; expect_fallback(r, source, "Disabled capability changed legacy offsets");
    }
    auto r = base; auto s = source;
    r.protected_camera = true; expect_fallback(r, source, "Explicit/protected camera changed");
    for (int mode : {0, 1, 2, 4}) { r = base; r.mode = mode; expect_fallback(r, source, "Other mode changed"); }
    for (int zone : {0, 2, 3}) { r = base; r.zone = zone; expect_fallback(r, source, "Stand/dugout/unsupported zone changed"); }
    r = base; r.camera.location[2] = 538; expect_fallback(r, focus_source(r), "Good behind-pitcher camera changed");
    r = base; r.camera = {{200, 2350, 800}, {-17.5703f, -109.5995f, 0}, 18.2955f, 0, 0, true};
    r.dolly = 2214.476f; r.lift = 0; expect_fallback(r, focus_source(r, 2253.628f), "Good high negative-pitch cut changed");
    r = base; r.camera.rotation[0] = -1; expect_fallback(r, focus_source(r), "Negative pitch changed");
    r = base; r.camera.location = {3650, -1900, 30};
    expect_fallback(r, focus_source(r), "First-base celebration-like rig changed");
    r = base; r.camera.rotation[2] = 1; expect_fallback(r, focus_source(r), "Rolled camera accepted");
    r = base; r.floor = 350; r.max_lift = r.lift = 1;
    expect_fallback(r, focus_source(r), "Insufficient lift budget accepted");
    for (auto field : {&fg::Request::forward_offset, &fg::Request::right_offset, &fg::Request::up_offset}) {
        r = base; r.*field = 1; expect_fallback(r, source, "Manual camera offset changed");
        require(!fg::eligible(r), "Unsupported manual offset would enter the native reader");
    }
    for (const float x : {-4000.0f, 4000.0f}) {
        r = base; r.zone = 4; r.camera.location = {x, -6000, 50};
        r.camera.rotation = {.69394f, x < 0 ? 56.1f : 124.0f, 0}; r.camera.fov = 3;
        r.dolly = 6500; r.lift = 203.831f; r.floor = 175; r.predicted_z = -28.831f;
        s = focus_source(r, 7214.891f);
        const auto outfield = fg::evaluate(r, s);
        require(outfield.status == fg::Status::signed_height && outfield.dolly == 6500 && outfield.lift < 70,
            "Recorded low-outfield family changed focus or retained excess lift");
        check_focus_endpoint(r, s, outfield);
        r.camera.rotation[1] = -90;
        expect_fallback(r, focus_source(r, 7214.891f), "Other outfield-facing camera accepted");
    }
    r = base;
    s = source; s.status = trace::SourceStatus::unsupported_layout;
    expect_fallback(r, s, "Unsupported native build changed offsets");
    s = source; s.status = trace::SourceStatus::changed_during_read;
    expect_fallback(r, s, "Torn native source accepted");
    s = source; s.time_ns = r.now_ns - 50'000'001; expect_fallback(r, s, "Stale source accepted");
    s = source; s.time_ns = r.now_ns + 1; expect_fallback(r, s, "Future source accepted");
    s = source; ++s.camera_manager; expect_fallback(r, s, "Old world/manager source accepted");
    s = source; s.pose.location[0] += 2; expect_fallback(r, s, "Cut-mismatched source accepted");
    s = source; s.pose.rotation[1] += .2f; expect_fallback(r, s, "Aim-mismatched source accepted");
    s = source; s.look_at[0] += 20; expect_fallback(r, s, "Off-axis/stale target accepted");
    s = source; s.focus_distance += 10; expect_fallback(r, s, "Focus/point disagreement accepted");
    s = source; s.pose.aspect_valid = false; expect_fallback(r, s, "Unavailable aspect accepted");
    for (const float bad : {std::numeric_limits<float>::quiet_NaN(), std::numeric_limits<float>::infinity(),
                          -std::numeric_limits<float>::infinity()}) {
        for (auto field : {&fg::Request::floor, &fg::Request::max_lift, &fg::Request::base_fov,
                          &fg::Request::forward_offset, &fg::Request::right_offset, &fg::Request::up_offset}) {
            r = base; r.*field = bad; expect_fallback(r, source, "Non-finite guard input accepted");
        }
        s = source; s.focus_distance = bad; expect_fallback(base, s, "Non-finite native focus accepted");
        s = source; s.pose.aspect = bad; expect_fallback(base, s, "Non-finite aspect accepted");
        s = source; s.look_at[2] = bad; expect_fallback(base, s, "Non-finite target accepted");
        r = base; r.dolly = bad; require(!fg::evaluate(r, source).applied(), "Non-finite travel accepted");
        r = base; r.lift = bad; require(!fg::evaluate(r, source).applied(), "Non-finite lift accepted");
        r = base; r.predicted_z = bad; require(!fg::evaluate(r, source).applied(), "Non-finite estimate accepted");
        r = base; r.camera.location[0] = bad; require(!fg::evaluate(r, source).applied(), "Non-finite camera accepted");
    }
    // Rejection after success never carries forward a previous target or correction.
    require(fg::evaluate(base, source).applied(), "Valid source failed after rejection");
    expect_fallback(base, {}, "Previous target reused after source rejection");
    r = base; r.enabled = false; expect_fallback(r, source, "Disable retained a previous correction");
    r = base; r.camera.rotation[1] += 360; const auto wrapped = fg::evaluate(r, source);
    require(wrapped.applied() && std::abs(wrapped.dolly - decision.dolly) < .01f, "Wrapped yaw changed geometry");

    std::mt19937 rng{44150};
    const auto uniform = [&](float lo, float hi) { return std::uniform_real_distribution<float>{lo, hi}(rng); };
    size_t applied{}, height_only{}, capped{};
    for (int i = 0; i < 10000; ++i) {
        r = base; r.camera.location = {350, -3300, uniform(-100, 150)};
        r.camera.rotation = {uniform(.25f, 8), uniform(-180, 180), uniform(-.009f, .009f)};
        r.camera.fov = uniform(.1f, 8); r.dolly = uniform(0, 8000); r.floor = uniform(-50, 350); r.max_lift = 600;
        r.predicted_z = r.camera.location[2] - r.dolly * std::sin(r.camera.rotation[0] * .017453292519943295f);
        r.lift = std::clamp(r.floor - r.predicted_z, .01f, 600.0f);
        s = focus_source(r, uniform(500, 20000)); s.pose.aspect = uniform(.5f, 3);
        const auto d = fg::evaluate(r, s);
        if (d.applied()) {
            ++applied; height_only += d.status == fg::Status::signed_height; capped += d.status == fg::Status::target_capped;
            check_focus_endpoint(r, s, d);
            auto perturbed = r; perturbed.camera.location[2] -= 1;
            perturbed.camera.rotation[0] -= .1f;
            perturbed.camera.rotation[2] += std::copysign(.01f, r.camera.rotation[2]);
            require(focus_endpoint(perturbed, d, s.pose.aspect).location[2] >= r.floor + 1.998f,
                "Accepted source-pose tolerance lost floor clearance");
        }
        r.enabled = false; expect_fallback(r, s, "Randomized default-off behavior changed");
    }
    require(applied > 1000 && height_only > 100 && capped > 100, "Insufficient geometry coverage");
    std::cout << "Native focus guards: randomized applied=" << applied << " height-only=" << height_only << " capped=" << capped << '\n';
}

void close_focus_guards() {
    auto r = focus_request();
    r.camera = {{0, -370, 40}, {7.9294457f, 61.478813f, 0}, 17.80147f, 0, 0, true};
    r.close_camera = true; r.dolly = 875.70575f; r.lift = 250.00043f; r.predicted_z = -80.00042f;
    auto s = focus_source(r, 562.4411f);
    auto d = fg::evaluate(r, s);
    require(fg::eligible(r) && d.status == fg::Status::target_capped && d.dolly < s.focus_distance && d.lift < 150,
        "Recorded walk-up retained old subject overshoot/excess lift");
    check_focus_endpoint(r, s, d);
    auto legacy = r; legacy.close_camera = false;
    require(!fg::evaluate(legacy, s).applied(), "Close-shot opt-in changed a historical rig");
    for (int mode : {0, 1, 2, 4}) {
        auto other = r; other.mode = mode;
        const auto unchanged = fg::evaluate(other, s);
        require(!unchanged.applied() && unchanged.dolly == r.dolly && unchanged.lift == r.lift,
            "Close guard changed another sequencer mode");
    }
    auto other_game = r; other_game.prospi = false;
    require(!fg::eligible(other_game) && !fg::evaluate(other_game, s).applied(), "Close guard changed another game");
    for (float x : {-3000.0f, 3000.0f}) {
        r.camera = {{x, -500, 200}, {-8, x > 0 ? 160.0f : 20.0f, 0}, 8, 0, 0, true};
        r.dolly = 1100; r.lift = 150; r.predicted_z = 46.9f;
        s = focus_source(r, 900);
        d = fg::evaluate(r, s);
        require(d.applied(), "Validated downward baseline overshoot not bounded");
        check_focus_endpoint(r, s, d);
        r.dolly = 300; r.lift = 20;
        d = fg::evaluate(r, s);
        require(d.status == fg::Status::unchanged && d.dolly == r.dolly && d.lift == r.lift,
            "Already-safe close action zoom changed");
    }
    r.camera = {{3000, -500, 200}, {-8, 160, 0}, 3.1f, 0, 0, true};
    r.dolly = 1100; r.lift = 150; s = focus_source(r, 900);
    d = fg::evaluate(r, s);
    require(d.applied(), "Authored telephoto dugout cut incorrectly excluded by VR projection minimum");
    check_focus_endpoint(r, s, d);
    auto unsupported = r; unsupported.camera.fov = .49f;
    require(!fg::eligible(unsupported), "Unsupported extreme telephoto close rig accepted");
    r = focus_request(); r.close_camera = true;
    r.camera = {{3000, -500, 500}, {0.1f, 160, 0}, 10, 0, 0, true};
    r.dolly = 1100; r.lift = 0; r.predicted_z = 500;
    s = focus_source(r, 900); d = fg::evaluate(r, s);
    require(d.applied() && d.lift == 0, "Zero-lift close overshoot not bounded");
    check_focus_endpoint(r, s, d);
    for (float pitch : {-0.001f, 0.0f, 0.001f}) {
        auto level = r; level.camera.rotation[0] = pitch;
        const auto source = focus_source(level, 900);
        const auto bounded = fg::evaluate(level, source);
        require(bounded.applied() && bounded.lift == 0, "Level close shot lost a bounded zero-lift endpoint");
        check_focus_endpoint(level, source, bounded);
    }
    r.protected_camera = true;
    require(!fg::evaluate(r, s).applied(), "Close guard replaced explicit/protected camera");
    r.protected_camera = false; r.zone = 3;
    require(!fg::eligible(r) && !fg::evaluate(r, s).applied(), "Stand floor treated as field floor");
    require(fg::keep_dugout_field_floor(true, 3, true, true), "Dugout classification lost to stand band");
    for (int mode : {0, 1, 2, 4}) {
        require(!fg::keep_dugout_field_floor(true, mode, true, true), "Other mode changed floor precedence");
    }
    require(!fg::keep_dugout_field_floor(false, 3, true, true) &&
        !fg::keep_dugout_field_floor(true, 3, false, true) && !fg::keep_dugout_field_floor(true, 3, true, false),
        "Unsupported/off floor precedence changed");

    r.camera = {{3000, -500, 200}, {-8, 160, 0}, 8, 0, 0, true};
    r.zone = 1; r.dolly = 300; r.lift = 10; r.max_lift = 400;
    s = focus_source(r, 900); d = fg::evaluate(r, s);
    require(d.status == fg::Status::signed_height && d.dolly == r.dolly && d.lift > r.lift,
        "Necessary bounded floor-only lift was not applied");
    check_focus_endpoint(r, s, d);
    s.pose.rotation[1] += .26f;
    require(!fg::evaluate(r, s).applied(), "Close guard exceeded its yaw agreement bound");
    s = focus_source(r, 900); s.pose.fov += .11f;
    require(!fg::evaluate(r, s).applied(), "Close guard accepted a different authored FOV");

    std::mt19937 rng{492331};
    const auto random = [&](float lo, float hi) { return std::uniform_real_distribution<float>{lo, hi}(rng); };
    size_t applied{}, negative{}, increases{};
    for (int i = 0; i < 10000; ++i) {
        r.camera.location[2] = random(-100, 600); r.camera.rotation[0] = random(-18, 16);
        r.camera.fov = random(5, 24); r.dolly = random(0, 2000); r.lift = random(0, 600); r.max_lift = 600;
        s = focus_source(r, random(100, 5000)); d = fg::evaluate(r, s);
        if (d.applied()) {
            ++applied; negative += r.camera.rotation[0] < 0; increases += d.lift > r.lift;
            check_focus_endpoint(r, s, d);
        } else if (d.status == fg::Status::unchanged) {
            require(d.dolly == r.dolly && d.lift == r.lift, "Unchanged close result altered offsets");
        }
    }
    require(applied > 1000 && negative > 100 && increases > 100, "Insufficient signed close-camera coverage");
}

void baseline_focus_guards() {
    auto r = focus_request();
    r.camera = {{3500, -1500, 0}, {-5, 110, 0}, 10, 0, 0, true};
    r.close_camera = true; r.baseline_camera = true; r.dolly = 881.2f; r.lift = 400; r.predicted_z = -76.8f;
    auto s = focus_source(r, 1000);
    auto d = fg::evaluate(r, s);
    require(fg::eligible(r) && d.applied() && d.dolly < r.dolly && d.lift < r.lift,
        "First-base yaw gap lost the validated authored focus");
    check_focus_endpoint(r, s, d);
    auto historical = r; historical.baseline_camera = false;
    require(!fg::eligible(historical) && !fg::evaluate(historical, s).applied(),
        "Historical close-rig recognition changed without baseline capability");

    r.camera.location[0] = -3500; r.camera.rotation[1] = -100;
    s = focus_source(r, 1000); d = fg::evaluate(r, s);
    require(d.applied(), "Third-base yaw gap lost authored focus");
    check_focus_endpoint(r, s, d);
    for (float x : {-3500.0f, 3500.0f}) {
        for (float yaw : {-170.0f, -100.0f, -45.1f, -45.0f, 0.0f, 110.0f, 124.9f, 125.0f, 170.0f}) {
            r.camera = {{x, -1500, 200}, {-8, yaw, 0}, 10, 0, 0, true};
            r.dolly = 300; r.lift = 20; r.predicted_z = 200 + std::sin(-8 * .01745329252f) * r.dolly;
            s = focus_source(r, 900); d = fg::evaluate(r, s);
            require(d.status == fg::Status::unchanged && d.dolly == r.dolly && d.lift == r.lift,
                "Already-good low action zoom changed across a baseline pan");
        }
    }

    r.camera = {{3500, -1500, 0}, {5, 110, 0}, 10, 0, 0, true};
    r.dolly = 1400; r.lift = 300; r.predicted_z = -122;
    s = focus_source(r, 3000); d = fg::evaluate(r, s);
    require(d.applied() && d.dolly == r.dolly && d.lift < 55,
        "Unsigned estimate retained an unnecessary lift on an otherwise on-screen baseline shot");
    check_focus_endpoint(r, s, d);
    auto correct = r; correct.lift = d.lift; correct.predicted_z = d.predicted_z;
    const auto good = fg::evaluate(correct, s);
    require(good.status == fg::Status::unchanged && good.dolly == correct.dolly && good.lift == correct.lift,
        "Corrected baseline changed again instead of retaining its safe action zoom");

    for (int change = 0; change < 12; ++change) {
        auto v = r; auto source = s;
        switch (change) {
        case 0: v.enabled = false; break;
        case 1: v.prospi = false; break;
        case 2: v.mode = 2; break;
        case 3: v.protected_camera = true; break;
        case 4: v.automatic_source = false; break;
        case 5: v.safety_enabled = false; break;
        case 6: v.forward_offset = 1; break;
        case 7: v.camera.location[2] = 1500; break;
        case 8: source.time_ns -= 50'000'001; break;
        case 9: source.pose.rotation[1] += .26f; break;
        case 10: source.pose.fov += .11f; break;
        case 11: source.status = trace::SourceStatus::unavailable; break;
        }
        const auto fallback = fg::evaluate(v, source);
        require(!fallback.applied() && fallback.dolly == v.dolly && fallback.lift == v.lift,
            "Invalid/off/protected baseline path changed the existing offsets");
    }

    std::mt19937 rng{245674};
    const auto random = [&](float lo, float hi) { return std::uniform_real_distribution<float>{lo, hi}(rng); };
    size_t applied{};
    for (int i = 0; i < 10000; ++i) {
        r.camera.location[0] = i % 2 ? -3500.0f : 3500.0f;
        r.camera.location[2] = random(-100, 600); r.camera.rotation = {random(-18, 16), random(-540, 540), 0};
        r.camera.fov = random(.5f, 24); r.dolly = random(0, 2000); r.lift = random(0, 400);
        r.predicted_z = r.camera.location[2] - std::abs(std::sin(r.camera.rotation[0] * .01745329252f)) * r.dolly;
        s = focus_source(r, random(100, 5000)); d = fg::evaluate(r, s);
        if (d.applied()) { ++applied; check_focus_endpoint(r, s, d); }
        else { require(d.dolly == r.dolly && d.lift == r.lift, "Baseline fallback altered offsets"); }
    }
    require(applied > 1000, "Insufficient baseline yaw/height/focus coverage");
}

void cut_guards() {
    namespace cg = uevr::prospi::cut_guard;
    const cg::Snapshot s{.camera = {{-1147.5913f, -10999.653f, 484.303f}, {-2.1151114f, 83.521179f, 0},
        3.3752854f, 0, 0, true}, .dolly = 9195.959f, .lift = 30.094757f, .time_ns = 1'000'000'000, .automatic = true};
    const trace::Pose cut{{758.6665f, 2590.9854f, 1000}, {-16.858395f, -109.99998f, 0}, 0, 0, 0, true};
    const auto d = cg::evaluate(s, cut, s.time_ns + 5'000'000);
    require(d.status == cg::Status::discontinuity && d.dolly == 0 && d.lift == 0,
        "Recorded cut reused previous 9200 cm dolly below field");
    auto pan = s.camera; pan.location[0] += 50; pan.rotation[1] += 2;
    const auto good = cg::evaluate(s, pan, s.time_ns + 5'000'000);
    require(good.status == cg::Status::unchanged && good.dolly == s.dolly && good.lift == s.lift,
        "Normal authored pan/ball follow changed");
    pan = s.camera; pan.rotation[1] += 360;
    require(cg::evaluate(s, pan, s.time_ns).dolly == s.dolly, "Wrapped yaw treated as a cut");
    auto explicit_camera = s; explicit_camera.automatic = false;
    require(cg::evaluate(explicit_camera, cut, s.time_ns).dolly == s.dolly, "Saved override rejected");
    require(cg::evaluate(s, pan, s.time_ns - 1).status == cg::Status::stale &&
        cg::evaluate(s, pan, s.time_ns + 250'000'001).status == cg::Status::stale, "Invalid snapshot time accepted");
    pan.location[0] = std::numeric_limits<float>::quiet_NaN();
    require(cg::evaluate(s, pan, s.time_ns).status == cg::Status::unavailable, "Invalid stereo input accepted");
    cg::Publication publication;
    require(!publication.read(), "Publication supplied an uninitialized snapshot");
    auto epoch = publication.invalidate();
    require(publication.publish(s, epoch) && publication.read()->dolly == s.dolly, "Valid snapshot not published");
    publication.invalidate(); require(!publication.read(), "Invalidation retained previous shot offsets");
    require(!publication.publish(s, epoch) && !publication.read(), "Retired update republished stale shot offsets");
    std::atomic<bool> done{}, failed{};
    std::thread writer{[&] {
        for (int i = 1; i <= 10000; ++i) {
            const auto current_epoch = publication.invalidate(); auto next = s; next.dolly = (float)i; next.lift = (float)-i;
            publication.publish(next, current_epoch);
        }
        done.store(true);
    }};
    do {
        if (const auto current = publication.read()) { if (current->dolly != -current->lift) { failed.store(true); } }
    } while (!done.load());
    writer.join(); require(!failed.load(), "Publication mixed dolly/lift from different updates");
    epoch = publication.invalidate();
    require(publication.publish(s, epoch) && publication.read()->dolly == s.dolly, "Publication did not recover");
}

// Offline shadow review consumes the trace's saved evidence, never a live object or profile setting.
int shadow(const std::filesystem::path& root, const std::filesystem::path& output) {
    const auto meta = read_json(root / "metadata.json");
    const auto& saved = meta.at("calibration_snapshot").at("cameras");
    const auto& options = meta.at("options");
    const auto option_bool = [&](const char* key) { return options.at(key).get<std::string>() == "true"; };
    const auto option_float = [&](const char* key) { return std::stof(options.at(key).get<std::string>()); };
    const auto sequencer = option_bool("VR_MatchGameFOVProSpiAutoCameraSequencer");
    const auto safety = option_bool("VR_MatchGameFOVProSpiCameraSafetyGuard");
    const auto outfield_rule = option_bool("VR_MatchGameFOVProSpiCameraSafetyOutfieldRule");
    const auto outfield_y = option_float("VR_MatchGameFOVProSpiCameraSafetyOutfieldYMax");
    const auto outfield_floor = option_float("VR_MatchGameFOVProSpiCameraSafetyOutfieldMinZ");
    const auto cinematic = option_bool("VR_MatchGameFOVProSpiCinematicCameraAssist");
    std::ifstream stream(root / "events.jsonl");
    require(stream.good(), "Cannot open recorded events");
    struct Shot { size_t cameras{}, accepted{}, good{}, bad{}; float min_focus{50000}, max_focus{}; };
    std::map<std::string, Shot> shots;
    std::map<std::string, size_t> reasons;
    size_t count{}, accepted{}, malformed{};
    std::string line;
    while (std::getline(stream, line)) {
        const auto e = Json::parse(line, nullptr, false);
        if (e.is_discarded()) { ++malformed; continue; }
        const auto key = std::to_string(e.at("epoch").get<uint64_t>()) + "/" + std::to_string(e.at("cut_sequence").get<uint64_t>());
        if (e.at("kind") == "marker") {
            if (e.at("marker") == 1) { ++shots[key].bad; }
            if (e.at("marker") == 2) { ++shots[key].good; }
        }
        if (e.at("kind") != "camera") { continue; }
        const auto& a = e.at("assist");
        auto& shot = shots[key]; ++shot.cameras; ++count;
        std::vector<Calibration> candidates;
        for (const auto& m : a.at("matches")) {
            const auto it = saved.find(m.at("id").get<std::string>());
            if (it == saved.end()) { candidates.clear(); break; }
            const auto& c = *it;
            candidates.push_back({{c.at("location").get<Vector>(), c.at("rotation").get<Vector>(), c.at("raw_fov")},
                m.at("focus"), m.at("min_fov"), m.at("multiplier"), m.at("confidence"), c.at("preset") == 10 || c.at("preset") == 11});
        }
        float total{}, focus{};
        for (const auto& c : candidates) { const auto w = c.confidence * c.confidence; total += w; focus += w * c.focus; }
        const auto fov = a.at("input").at("fov").get<float>();
        const auto pose = read_pose(a.at("input"));
        const auto offsets = a.at("base_offsets").get<Vector>();
        const Request r{
            .camera = pose, .mode = calibrated_mode, .prospi = true,
            .dolly_enabled = a.at("dolly_enabled"), .sequencer_enabled = sequencer,
            .safety_enabled = safety && outfield_rule && pose.location[1] <= outfield_y,
            .exact_override = a.at("calibration_applied"), .learned = a.at("source") == 3,
            .eligible_family = (a.at("preset") == 10 || a.at("preset") == 11) && a.at("dolly_source") == "OutfieldHomeFovCeiling",
            .protected_risk = cinematic || a.at("segment_latch").get<bool>(),
            .focus = total > 0 ? focus / total : a.at("focus_after").get<float>(),
            .legacy_ceiling = fov > 35 ? 4400.0f : fov > 20 ? 5500.0f : fov > 8 ? 6500.0f : 7600.0f,
            .effective_fov = a.at("effective_fov"), .base_fov = a.at("base_fov"),
            .forward_offset = offsets[0], .right_offset = offsets[1], .up_offset = offsets[2],
            .max_safety_up = a.at("safety_max_up"),
            .required_floor = std::clamp(outfield_floor, -500.0f, 3000.0f),
        };
        const auto d = evaluate(r, candidates); ++reasons[status_name(d.status)];
        if (d.accepted()) {
            ++accepted; ++shot.accepted;
            shot.min_focus = (std::min)(shot.min_focus, d.learned_focus);
            shot.max_focus = (std::max)(shot.max_focus, d.learned_focus);
        }
    }
    Json changed = Json::array();
    for (const auto& [key, s] : shots) {
        if (s.accepted) { changed.push_back({{"shot", key}, {"cameras", s.cameras}, {"accepted", s.accepted},
            {"good_marks", s.good}, {"bad_marks", s.bad}, {"candidate_focus_cm", {s.min_focus, s.max_focus}}}); }
    }
    Json report{{"schema", 1}, {"auto_apply", false}, {"camera_samples", count}, {"accepted_samples", accepted},
        {"malformed_lines", malformed}, {"reasons", reasons}, {"changed_shots", changed},
        {"limits", {"Shadow uses recorded selected matches; no runtime reclassification or new candidate search.",
            "Startup settings are from metadata; settings changes require a fresh recording.",
            "Soft-good overlapping cuts can change. No phase/ball/geometry correctness is inferred."}}};
    std::ofstream file(output);
    require(file.good(), "Cannot create shadow review"); file << report.dump(2) << '\n';
    require(file.good(), "Could not write shadow review");
    std::cout << "Shadow cameras=" << count << " accepted=" << accepted << " changed shots=" << changed.size() << '\n';
    return 0;
}

trace::Pose read_trace_pose(const Json& p) {
    trace::Pose out{};
    out.location = p.at("location").get<trace::Vector>(); out.rotation = p.at("rotation").get<trace::Vector>();
    out.fov = p.at("fov"); out.valid = p.at("valid");
    if (!p.at("aspect").is_null()) { out.aspect = p.at("aspect"); out.aspect_valid = true; }
    return out;
}
trace::NativeSource read_native_source(const Json& value) {
    trace::NativeSource out{};
    if (value.at("status") != "accepted" || !value.at("valid").get<bool>()) { return out; }
    out.pose = read_trace_pose(value.at("pose")); out.look_at = value.at("look_at").get<trace::Vector>();
    out.camera_manager = value.at("pcm"); out.camera_actor = value.at("camera_actor"); out.object = value.at("object");
    out.time_ns = value.at("time_ns"); out.frame = value.at("native_frame"); out.focus_distance = value.at("focus_cm");
    out.status = trace::SourceStatus::accepted;
    return out;
}

void captured_interview_crossings(const Json& fixture) {
    namespace cg = uevr::prospi::cut_guard;
    namespace shot = uevr::prospi::shot;
    size_t corrected{}, unchanged{}, marked_good{}, mirrored{};
    require(fixture.at("samples").size()==68, "Recorded interview/control coverage changed");
    for(const auto& sample : fixture.at("samples")) {
        const auto offsets=sample.at("base_offsets").get<trace::Vector>();
        fg::Request r{
            .camera=read_trace_pose(sample.at("camera")),.camera_manager=sample.at("camera_manager"),
            .now_ns=sample.at("time_ns"),.mode=3,.zone=1,
            .enabled=true,.prospi=true,.dolly_enabled=true,.sequencer_enabled=true,.safety_enabled=true,
            .automatic_source=sample.at("automatic"),.dolly=sample.at("dolly"),.lift=sample.at("lift"),
            .floor=sample.at("floor"),.max_lift=sample.at("max_lift"),.base_fov=sample.at("base_fov"),
            .forward_offset=offsets[0],.right_offset=offsets[1],.up_offset=offsets[2],
        };
        const auto native=read_native_source(sample.at("native_source"));
        const auto input=read_trace_pose(sample.at("view"));
        const auto now=sample.at("time_ns").get<uint64_t>();
        const auto play=sample.at("play_mode").get<int>();
        const bool admitted=fg::crossing_candidate(r,play==0 || play==1 || play==2 || play==5,
            fg::AuthoredScope::near_home_crossing);
        const shot::Identity identity{{0x40000,0x100,1,7},{r.camera_manager,0x200,2,8},
            {0x60000,0x300,3,9},native.object,native.camera_actor,true,true,false};
        const cg::Snapshot packet{.camera=r.camera,.dolly=r.dolly,.lift=r.lift,.time_ns=now,.automatic=true,
            .identity=identity,.presentation_request=r,.presentation=admitted,.scope=fg::AuthoredScope::near_home_crossing};
        const auto before=cg::evaluate(packet,input,now);
        const auto after=admitted ? cg::evaluate_current(packet,input,now,identity,native,4) : before;
        const auto name="Recorded cut "+std::to_string(sample.at("cut").get<int>())+
            " sequence "+std::to_string(sample.at("sequence").get<int>());
        auto final_packet=packet;
        final_packet.framing_repair={.camera=r,.field_floor=r.floor,.legacy_floor=r.floor,
            .ebaseball=true,.protected_camera=play==4 || play==6};
        uevr::prospi::repair::Continuity repair_state;
        const auto final=cg::repair_current(final_packet,input,now,identity,native,4,after,repair_state);
        require(final.dolly==after.dolly && final.lift==after.lift && final.status==after.status,
            name+": final eBaseball check altered an already-covered interview/control");
        if(!sample.at("marked_bad").get<bool>()) {
            require(after.dolly==before.dolly && after.lift==before.lift && after.status==before.status,
                name+": unrelated/good recorded framing changed");
            ++unchanged;
            if(sample.at("marked_good").get<bool>()){++marked_good;}
            continue;
        }
        require(sample.at("soft_protected").get<bool>() && sample.at("recorded_source_matches").get<bool>(),
            name+": marked failure lost its protected/matching-source evidence");
        const auto original=trace::target_framing(read_trace_pose(sample.at("recorded_neutral")),native.look_at);
        require(original.valid && original.behind && after.status==cg::Status::authored_window &&
            after.dolly<before.dolly && after.current_source.object==native.object,
            name+": a recorded crossed target was not repaired using the current native source");
        auto actual=r; actual.camera=input; actual.camera.fov=native.pose.fov;
        const auto endpoint=focus_endpoint(actual,{.dolly=after.dolly,.lift=after.lift},native.pose.aspect);
        const auto framed=trace::target_framing(endpoint,native.look_at);
        require(framed.valid && !framed.behind && framed.clip_estimate_valid && !framed.offscreen_estimate &&
            endpoint.location[2]>=r.floor-.003f && after.lift>=0 && after.lift<=r.max_lift,
            name+": recovered target lost framing, floor or lift limits");
        auto reflected=actual; reflected.camera.location[0]*=-1;
        reflected.camera.rotation[1]=std::remainder(180.0f-reflected.camera.rotation[1],360.0f);
        reflected.camera.rotation[2]*=-1;
        auto reflected_source=native; reflected_source.pose=reflected.camera;
        reflected_source.pose.aspect=native.pose.aspect; reflected_source.pose.aspect_valid=true;
        reflected_source.look_at[0]*=-1;
        const auto mirror=fg::bound_authored_window(reflected,reflected_source,true,4,fg::AuthoredScope::near_home_crossing);
        require(mirror.applied() && std::abs(mirror.dolly-after.dolly)<.01f && std::abs(mirror.lift-after.lift)<.01f,
            name+": mirrored baseline changed the authored-geometry solution");
        ++corrected; ++mirrored;
    }
    require(corrected==18 && unchanged==50 && marked_good==11 && mirrored==18,
        "Recorded bad/good/control interview cases were not all exercised");
    std::cout<<"Captured interview: repaired="<<corrected<<" unchanged="<<unchanged<<
        " marked-good="<<marked_good<<" mirrored="<<mirrored<<'\n';
}

void recorded_pan_repairs(const Json& fixture, const std::array<size_t, 8>& expected_counts) {
    namespace cg = uevr::prospi::cut_guard;
    namespace rp = uevr::prospi::repair;
    namespace helpers = ebaseball_framing_tests;
    constexpr float eye_margin = 3.3f;
    std::array<size_t, 8> counts{};
    for (const auto& sample : fixture.at("samples")) {
        const auto name = sample.at("trace").get<std::string>() + " cut " + sample.at("cut").dump() +
            " sequence " + sample.at("sequence").dump();
        const auto label = sample.at("expected").get<std::string>();
        const auto [forward, right, up] = sample.at("base_offsets").get<trace::Vector>();
        const auto source = read_native_source(sample.at("native_source"));
        const auto input = read_trace_pose(sample.at("view"));
        const auto play = sample.at("play_mode").get<int>(), preset = sample.at("preset").get<int>();
        auto r = helpers::request();
        r.camera.camera = read_trace_pose(sample.at("camera"));
        r.camera.zone = sample.at("zone"); r.camera.dolly = sample.at("dolly"); r.camera.lift = sample.at("lift");
        r.camera.base_fov = sample.at("base_fov"); r.camera.floor = r.legacy_floor = sample.at("legacy_floor");
        r.camera.forward_offset = forward; r.camera.right_offset = right; r.camera.up_offset = up;
        r.protected_camera = play == 4 || play == 6;
        r.recorded_pan = rp::admit_recorded_pan(r.camera.camera, {
            .dugout_entry = r.camera.zone == 3 && play == 3 && preset == 0,
            .upward_home = r.camera.zone == 1 && play == 5 && preset == 28,
            .podium_closeup = r.camera.zone == 1 && play == 1 && preset == 24,
            .first_base_corner = r.camera.zone == 1 && (play == 2 || play == 3) && preset == 26,
            .first_base_dugout = (r.camera.zone == 1 || r.camera.zone == 3) &&
                (((play == 2 || play == 3) && preset == 0) || (play == 5 && preset == 23)),
        });
        const auto owner = helpers::identity();
        const cg::Snapshot packet{
            .camera = r.camera.camera, .dolly = r.camera.dolly, .lift = r.camera.lift, .time_ns = r.camera.now_ns,
            .automatic = true, .identity = owner, .framing_repair = r};
        const auto before = cg::evaluate_current(packet, input, r.camera.now_ns, owner, source, eye_margin);
        rp::Continuity continuity;
        const auto after = cg::repair_current(packet, input, r.camera.now_ns, owner, source, eye_margin, before, continuity);
        if (label == "control") {
            require(after.status == before.status && after.dolly == before.dolly && after.lift == before.lift,
                name + ": a good/untargeted angle changed");
            ++counts[0];
            continue;
        }
        const size_t family = label == "dugout" ? 1 : label == "home" ? 2 : label == "podium" ? 3 :
            label == "infield-below" ? 4 : label == "infield-crossed" ? 5 :
            label == "first-base-corner" ? 6 : label == "first-base-dugout" ? 7 : 0;
        const bool first_base = family >= 6;
        require(family != 0, name + ": unknown regression case");
        const auto reason = family == 1 ? rp::Reason::dugout_entry : family == 2 ? rp::Reason::upward_home :
            family == 3 ? rp::Reason::podium_closeup : family < 6 ? rp::Reason::low_infield_closeup :
            family == 6 ? rp::Reason::first_base_corner : rp::Reason::first_base_dugout;
        const auto recorded = trace::target_framing(read_trace_pose(sample.at("recorded_neutral")), source.look_at);
        require(recorded.valid && (family == 4 ? !recorded.behind && recorded.clip_estimate_valid &&
            recorded.offscreen_estimate && recorded.ndc_y < -1.05f : recorded.behind),
            name + ": expected a recorded focus crossing or downward clip");
        require(after.status == cg::Status::authored_window && after.repair_reason == reason &&
            after.dolly < before.dolly && after.current_source.object == source.object,
            name + ": owned current focal window was not recovered (" + rp::reason_name(after.repair_reason) + ")");
        ++counts[family];

        auto actual = r;
        actual.camera.camera = input; actual.camera.camera.fov = source.pose.fov;
        const auto original = focus_endpoint(actual.camera, {.dolly = before.dolly, .lift = before.lift}, source.pose.aspect);
        const auto endpoint = focus_endpoint(actual.camera, {.dolly = after.dolly, .lift = after.lift}, source.pose.aspect);
        require(trace::distance(original.location, read_trace_pose(sample.at("recorded_neutral")).location) < .02f,
            name + ": independent offset composition disagrees with recorded HMD-neutral pose");
        const float reference_floor = first_base ? std::clamp(original.location[2], r.field_floor, r.field_floor + 2) : r.field_floor + 2;
        const bool height_ok = first_base ? endpoint.location[2] <= (std::max)(original.location[2], r.field_floor) + .002f :
            endpoint.location[2] < original.location[2];
        require(endpoint.location[2] >= reference_floor - .001f && height_ok &&
            rp::window_contains(actual, source, after.dolly, after.lift, eye_margin),
            name + ": corrected shot lost the authored window or signed floor clearance");
        helpers::verify_projection(actual, source, {reason, after.dolly, after.lift, true}, eye_margin,
            [&](bool passed, const char* message) { require(passed, name + ": " + message); });
        require(rp::matches_offsets(r, forward, right, up) && !rp::matches_offsets(r, forward + .01f, right, up) &&
            !rp::matches_offsets(r, forward, right + .01f, up) && !rp::matches_offsets(r, forward, right, up + .01f),
            name + ": the proof must apply to the same saved offsets consumed by the view");

        if (family >= 4) {
            if (!first_base || r.camera.zone == 3) {
                require(after.lift < before.lift, name + ": the close-up retained its excessive lift");
            }
            const auto safe = cg::repair_current(packet, input, r.camera.now_ns, owner, source, eye_margin, after, continuity);
            require(safe.repair_reason == rp::Reason::unchanged && safe.dolly == after.dolly && safe.lift == after.lift,
                name + ": the same rig, when already framed, must keep its exact offsets");
        }

        for (int failure = 0; failure < (family >= 4 ? 19 : 16); ++failure) {
            auto changed = packet; auto current = owner; auto witness = source; auto view = input;
            const auto now = r.camera.now_ns;
            auto legacy = before;
            switch (failure) {
            case 0: changed.framing_repair.ebaseball = false; break;
            case 1: changed.framing_repair.manual_controls = true; break;
            case 2: changed.framing_repair.protected_camera = true; break;
            case 3: changed.framing_repair.camera.automatic_source = false; break;
            case 4: changed.framing_repair.camera.forward_offset = 31; break;
            case 5: changed.framing_repair.camera.right_offset = std::numeric_limits<float>::quiet_NaN(); break;
            case 6: changed.framing_repair.camera.zone = 4; break;
            case 7: ++current.view_target.serial; break;
            case 8: ++current.manager.serial; break;
            case 9: witness.status = trace::SourceStatus::changed_during_read; break;
            case 10: witness.time_ns = now - 50'000'001; break;
            case 11: witness.pose.rotation[2] += .03f; break;
            case 12: witness.look_at[2] += 100; break;
            case 13: view.location[0] += 3; break;
            case 14: legacy.dolly = 20; break;
            case 15: changed.time_ns = now - 250'000'001; break;
            case 16: changed.framing_repair.legacy_floor = r.camera.zone == 3 ? r.field_floor : r.legacy_floor + 50; break;
            case 17: changed.framing_repair.camera.mode = 2; break;
            case 18: changed.framing_repair.camera.safety_enabled = false; break;
            }
            const auto held = cg::repair_current(changed, view, now, current, witness, eye_margin, legacy, continuity);
            require(held.status == legacy.status && held.dolly == legacy.dolly && held.lift == legacy.lift,
                name + ": unapproved input, changed ownership or an in-front focus altered the endpoint");
        }
    }
    require(counts == expected_counts, "Recorded pan failure/control coverage changed");
    std::cout << "Recorded pans repaired: dugout=" << counts[1] << " near-home=" << counts[2] <<
        " podium=" << counts[3] << " low-infield clipped=" << counts[4] << " crossed=" << counts[5] <<
        " first-base corner=" << counts[6] << " dugout=" << counts[7] << "; controls unchanged=" << counts[0] << '\n';
}

void automatic_window_repairs(const Json& fixture) {
    namespace cg = uevr::prospi::cut_guard;
    namespace rp = uevr::prospi::repair;
    namespace helpers = ebaseball_framing_tests;
    const auto eyes = fixture.at("eyes").get<std::array<std::array<float, 4>, 2>>();
    const auto stereo = fg::common_openxr_window(eyes, .004f);
    constexpr float margin = 3.4f;
    require(stereo.valid() && stereo.half_width < -eyes[1][0] && stereo.half_height < -eyes[1][3],
        "The automatic window must fit both eyes, including canted eye orientations");
    auto invalid_eyes = eyes;
    invalid_eyes[1][3] = -invalid_eyes[1][3];
    require(!fg::common_openxr_window(invalid_eyes).valid(), "Nonperspective or invalid optics must not authorize a pullback");
    fg::OpenVREyeWindow eye{{-1, 1, -1, 1}, {0, 1, 0, 1}, 1, 1, 0, 0};
    const auto full = fg::common_openvr_window({eye, eye});
    require(full.valid() && full.half_width == 1 && full.half_height == 1, "OpenVR raw Y-down lens normalized");
    auto cropped = eye;
    cropped.bounds = {.2f, .8f, .1f, .9f};
    const auto common = fg::common_openvr_window({eye, cropped});
    require(common.valid() && std::abs(common.half_width - .6f) < .001f &&
        std::abs(common.half_height - .8f) < .001f, "OpenVR framing stays within both submitted texture bounds");
    cropped.bounds = {.6f, 1, 0, 1};
    require(!fg::common_openvr_window({eye, cropped}).valid(), "Unproven center overlap cannot move a game camera");
    require(fg::common_openvr_window({eye, eye}, .01f).half_width < full.half_width,
        "Canted OpenVR eye rotation narrows the conservative common window");

    size_t crossed{}, below{}, controls{};
    for (const auto& row : fixture.at("samples")) {
        const auto label = row.at("expected").get<std::string>();
        const auto name = "Automatic framing sequence " + row.at("sequence").dump() + ": ";
        const auto [forward, right, up] = row.at("base_offsets").get<trace::Vector>();
        auto r = helpers::request();
        r.camera.camera = read_trace_pose(row.at("camera"));
        r.camera.dolly = row.at("dolly"); r.camera.lift = row.at("lift");
        r.camera.zone = row.at("zone"); r.camera.base_fov = row.at("base_fov"); r.camera.max_lift = row.at("max_lift");
        r.camera.floor = r.field_floor = r.legacy_floor = row.at("field_floor");
        r.camera.forward_offset = forward; r.camera.right_offset = right; r.camera.up_offset = up;
        r.allow_automatic_window = true;
        const auto owner = helpers::identity();
        const auto input = read_trace_pose(row.at("view"));
        const auto source = read_native_source(row.at("native_source"));
        const auto now = r.camera.now_ns;
        const cg::Snapshot packet{.camera = r.camera.camera, .dolly = r.camera.dolly, .lift = r.camera.lift,
            .time_ns = now, .automatic = true, .identity = owner, .framing_repair = r, .framing_identity_only = true};
        const auto before = cg::evaluate(packet, input, now);
        rp::Continuity continuity;
        const auto after = cg::repair_current(packet, input, now, owner, source, margin, before, continuity, stereo);
        auto actual = r;
        actual.camera.camera = input; actual.camera.camera.fov = source.pose.fov; actual.stereo_window = stereo;
        // The optional recovery filter cannot change first-frame behavior,
        // delay urgent withdrawal or carry an endpoint across an owner change.
        auto eased = packet;
        eased.framing_repair.ease_recovery = true;
        rp::Continuity filter;
        const auto initial = cg::repair_current(eased,input,now,owner,source,margin,before,filter,stereo);
        require(initial.dolly == after.dolly && initial.lift == after.lift, name + "easing changed entry");
        auto next = source;
        next.time_ns += 33'000'000;
        eased.time_ns += 33'000'000;
        auto cut = owner;
        cut.cut = true;
        const auto reset = cg::repair_current(eased,input,now+33'000'000,cut,next,margin,before,filter,stereo);
        rp::Continuity empty;
        const auto fresh = cg::repair_current(eased,input,now+33'000'000,cut,next,margin,before,empty,stereo);
        require(reset.dolly == fresh.dolly && reset.lift == fresh.lift, name + "easing crossed a cut");
        const auto original = focus_endpoint(actual.camera, {.dolly = before.dolly, .lift = before.lift}, source.pose.aspect);
        require(trace::distance(original.location, read_trace_pose(row.at("recorded_neutral")).location) < .025f,
            name + "The composed original endpoint differs from the recorded view");
        if (label == "control") {
            require(after.status == before.status && after.dolly == before.dolly && after.lift == before.lift,
                name + "Still-framed control moved");
            ++controls;
            continue;
        }
        require(rp::scope(r) == fg::AuthoredScope::automatic_window, name + "Not testing the generic fallback");
        const auto failure = trace::target_framing(original, source.look_at);
        require(failure.valid && (label == "crossed" ? failure.behind : !failure.behind && failure.pitch_error < -30),
            name + "Missing measured look-at loss");
        require(after.status == cg::Status::authored_window && after.repair_reason == rp::Reason::automatic_focus && after.dolly < before.dolly,
            name + "Did not recover the current lookup (" + rp::reason_name(after.repair_reason) + ")");
        require(rp::window_contains(actual, source, after.dolly, after.lift, margin), name + "Recovered stereo window/floor not safe");
        helpers::verify_projection(actual, source, {after.repair_reason, after.dolly, after.lift, true}, margin,
            [&](bool passed, const char* message) { require(passed, name + message); });
        crossed += label == "crossed"; below += label == "below";

        auto replaced = owner; ++replaced.view_target.serial;
        const auto original_on_change = cg::evaluate_current(packet, input, now, replaced, source, margin);
        require(original_on_change.dolly == before.dolly && original_on_change.lift == before.lift && original_on_change.status == before.status,
            name + "Observation opted a previously unobserved camera into the legacy cut reset");
        auto stale = source; stale.time_ns = now - 50'000'001;
        const auto rejected = [&](const cg::Snapshot& s, const auto& identity, const auto& native, fg::StereoWindow optics) {
            const auto d = cg::repair_current(s, input, now, identity, native, margin, before, continuity, optics);
            return d.status == before.status && d.dolly == before.dolly && d.lift == before.lift;
        };
        require(rejected(packet, replaced, source, stereo) && rejected(packet, owner, stale, stereo) &&
            rejected(packet, owner, source, {}), name + "Stale identity, source or optics changed framing");
        auto blocked = packet; blocked.framing_repair.protected_camera = true;
        require(rejected(blocked, owner, source, stereo), name + "Protected camera moved");
        blocked = packet; blocked.framing_repair.camera.zone = 3;
        require(rejected(blocked, owner, source, stereo), name + "An unproven stand floor was relaxed");
        blocked = packet; blocked.framing_repair.manual_controls = true;
        require(rejected(blocked, owner, source, stereo), name + "Manual controls were overridden");
    }
    require(crossed == 10 && below == 2 && controls == 6, "Missing captured automatic-window coverage");

    auto r = helpers::request();
    r.camera.camera = {{-2350, 70, 240}, {0, -60, 0}, 19, 0, 0, true};
    r.camera.forward_offset = -13;
    r.camera.dolly = 0; r.camera.lift = 240;
    r.allow_automatic_window = true; r.stereo_window = stereo;
    const auto native = helpers::source(r, 250);
    const auto lower = rp::evaluate(r, native, margin);
    require(lower.applied && lower.dolly == 0 && lower.lift < r.camera.lift &&
        rp::window_contains(r, native, lower.dolly, lower.lift, margin),
        "Lift-only recovery must keep the authored origin and work without a dolly");
    r.legacy_floor = 350; r.camera.camera.location[2] = -100;
    require(!rp::evaluate(r, helpers::source(r, 250), margin).applied, "An impossible legacy floor must stay unchanged");
    auto old = helpers::request(true);
    old.allow_automatic_window = true; old.stereo_window = stereo;
    require(rp::evaluate(old, helpers::source(old, 267), margin).reason == rp::Reason::interview_focus,
        "Existing measured framing corrections must retain priority");
    std::cout << "Automatic window: crossed=" << crossed << " below=" << below << " controls unchanged=" << controls << '\n';
}

void outward_outfield_repairs(const Json& fixture) {
    namespace cg = uevr::prospi::cut_guard;
    namespace rp = uevr::prospi::repair;
    namespace helpers = ebaseball_framing_tests;
    const auto stereo = fg::common_openxr_window({{
        {-1.1572031f, .993744f, 1.0542353f, -1.0564262f}, {-.99332553f, 1.1648751f, 1.0618129f, -1.0478526f}}}, .004f);
    constexpr float margin = 3.4f;
    const auto owner = helpers::identity();
    size_t crossed{}, inward{};
    for (const auto& row : fixture.at("samples")) {
        const auto name = "Outfield sequence " + row.at("sequence").dump() + ": ";
        const auto [forward, right, up] = row.at("base_offsets").get<trace::Vector>();
        auto r = helpers::request();
        r.camera.camera = read_trace_pose(row.at("camera"));
        r.camera.zone = 4; r.camera.dolly = row.at("dolly"); r.camera.lift = row.at("lift");
        r.camera.base_fov = row.at("base_fov"); r.camera.max_lift = row.at("max_lift");
        r.camera.floor = r.legacy_floor = row.at("floor");
        r.camera.forward_offset = forward; r.camera.right_offset = right; r.camera.up_offset = up;
        r.ball_follow = r.allow_outward_outfield = true;
        const auto input = read_trace_pose(row.at("view"));
        const auto source = read_native_source(row.at("native_source"));
        const auto now = r.camera.now_ns;
        const cg::Snapshot packet{.camera = r.camera.camera, .dolly = r.camera.dolly, .lift = r.camera.lift,
            .time_ns = now, .automatic = true, .identity = owner, .framing_repair = r, .framing_identity_only = true};
        const auto before = cg::evaluate(packet, input, now);
        rp::Continuity continuity;
        const auto after = cg::repair_current(packet, input, now, owner, source, margin, before, continuity, stereo);
        auto actual = r;
        actual.camera.camera = input; actual.camera.camera.fov = source.pose.fov; actual.stereo_window = stereo;
        const auto original = focus_endpoint(actual.camera, {.dolly = before.dolly, .lift = before.lift}, source.pose.aspect);
        require(trace::distance(original.location, read_trace_pose(row.at("recorded_neutral")).location) < .025f,
            name + "The proposed endpoint does not reproduce the recorded view");
        if (row.at("expected") == "inward") {
            require(!rp::candidate(r) && after.status == before.status && after.dolly == before.dolly && after.lift == before.lift,
                name + "Normal inward ball tracking changed");
            ++inward;
            continue;
        }
        const auto failure = trace::target_framing(original, source.look_at);
        require(failure.valid && failure.behind && rp::select(r) == fg::AuthoredScope::outward_outfield,
            name + "Expected a recorded outfield crossing");
        require(after.status == cg::Status::authored_window && after.repair_reason == rp::Reason::outward_outfield_focus &&
            after.dolly < before.dolly && after.lift <= before.lift &&
            rp::window_contains(actual, source, after.dolly, after.lift, margin),
            name + "The recovered view did not keep the focus, stereo window and outfield floor");
        helpers::verify_projection(actual, source, {after.repair_reason, after.dolly, after.lift, true}, margin,
            [&](bool passed, const char* message) { require(passed, name + message); });
        for (int invalid = 0; invalid < 5; ++invalid) {
            auto s = packet; auto live = owner; auto native = source; auto optics = stereo;
            switch (invalid) {
            case 0: ++live.view_target.serial; break;
            case 1: native.time_ns = now - 50'000'001; break;
            case 2: optics = {}; break;
            case 3: s.framing_repair.manual_controls = true; break;
            case 4: s.framing_repair.allow_outward_outfield = false; break;
            }
            const auto d = cg::repair_current(s, input, now, live, native, margin, before, continuity, optics);
            require(d.status == before.status && d.dolly == before.dolly && d.lift == before.lift,
                name + "An unverified, disabled or overridden view was moved");
        }
        ++crossed;
    }
    require(crossed == 18 && inward == 4, "Skipped a recorded stereo view or control");

    // The newer 72 m report has only a normal log, not a recorded native target.
    // Check admission on its rounded pose, then exercise witness cases synthetically.
    auto r = helpers::request();
    r.camera.camera = {{-1500,-6500,1500},{-5,-55,0},5.75f,0,0,true};
    r.camera.zone = 4; r.camera.dolly = 7218.6f; r.camera.floor = r.legacy_floor = 175;
    r.camera.forward_offset = -13.264f; r.camera.up_offset = 5.569f;
    r.ball_follow = r.allow_outward_outfield = true; r.stereo_window = stereo;
    require(rp::select(r) == fg::AuthoredScope::outward_outfield && !rp::evaluate(r, {}, margin).applied,
        "A large outfield dolly may request proof, not authorize its own correction");
    rp::Continuity continuity;
    const auto corrected = continuity.update(r, helpers::source(r, 1500), owner, margin);
    require(corrected.applied && corrected.dolly < 1500 && corrected.lift == 0,
        "A long outward dolly with a verified crossing was not capped");
    r.camera.now_ns += 33'333'333;
    r.camera.lift = 400;
    const auto in_front = continuity.update(r, helpers::source(r, 7300), owner, margin);
    require(in_front.reason == rp::Reason::unchanged && in_front.dolly == r.camera.dolly && in_front.lift == r.camera.lift,
        "A focus still in front must keep normal framing, even if low in the view after a repaired frame");
    r.camera.lift = 0;
    for (float yaw : {95.0f, 175.0f, 0.0f}) {
        auto other = r; other.camera.camera.rotation[1] = yaw;
        require(!rp::candidate(other) && !rp::evaluate(other, helpers::source(other, 1500), margin).applied,
            "An inward or sideline view was allowed to use the outward repair");
    }
    auto blocked = r;
    blocked.camera.zone = 1; blocked.allow_automatic_window = true;
    require(!rp::candidate(blocked), "Ball follow fell through to the ordinary ground guard");
    blocked = r; blocked.camera.mode = 2;
    require(!rp::candidate(blocked), "The outfield repair escaped Mode 3");
    blocked = r; blocked.camera.camera.location[2] = 170;
    require(!rp::evaluate(blocked, helpers::source(blocked, 1500), margin).applied,
        "An unreachable outfield floor must not authorize a move or new lift");
    std::cout << "Outfield: crossed=" << crossed << " inward controls unchanged=" << inward << '\n';
}

void crossing_focus_guards() {
    namespace cg = uevr::prospi::cut_guard;
    // Synthetic validated targets exercise the missing presentation envelopes;
    // the Oct 27 normal log did not record an interview player's exact target.
    for (const float side : {-1.0f, 1.0f}) {
        auto r = focus_request();
        r.camera = {{side * 2000, 1000, 200}, {0, -90, 0}, 15, 0, 0, true};
        r.dolly = 800; r.lift = 0; r.predicted_z = 200;
        auto source = focus_source(r, 500);
        require(!fg::eligible(r) && fg::crossing_candidate(r, true),
            "Presentation backstop changed admission to the existing calibrated guards");
        const auto result = fg::bound_crossing(r, source, true);
        require(result.status == fg::Status::target_capped && result.dolly >= 0 && result.dolly < 500 &&
            result.lift == r.lift && result.end_z == 200 && std::abs(result.ndc_y) < .001f,
            "Mirrored presentation target was passed, lifted, or reframed vertically");
        const auto endpoint = focus_endpoint(r, result, source.pose.aspect);
        const auto framing = trace::target_framing(endpoint, source.look_at);
        require(framing.valid && !framing.behind && framing.clip_estimate_valid &&
            std::abs(framing.ndc_x) <= .5f && std::abs(framing.ndc_y) <= .5f,
            "Crossing cap did not keep the authored point in front and framed");
        cg::Snapshot snapshot{.camera = r.camera, .dolly = r.dolly, .lift = r.lift, .time_ns = r.now_ns,
            .automatic = true, .view_focus = {source.pose, result.dolly, result.lift, true}};
        auto input = r.camera; input.fov = 0;
        const auto left = cg::evaluate(snapshot, input, r.now_ns + 1'000'000);
        const auto right = cg::evaluate(snapshot, input, r.now_ns + 2'000'000);
        require(left.status == cg::Status::authored_focus && left.dolly == result.dolly &&
            right.dolly == left.dolly && right.lift == left.lift && snapshot.dolly == 800,
            "Crossing backstop changed global dolly or published a different cap to each eye");
        input.location[0] += 1.01f;
        require(cg::evaluate(snapshot, input, r.now_ns).dolly == r.dolly,
            "Unmatched view consumed a presentation correction");
        snapshot.automatic = false;
        require(cg::evaluate(snapshot, r.camera, r.now_ns).dolly == r.dolly,
            "Presentation cap replaced a saved/manual override");
        auto good = r; good.dolly = 350;
        const auto unchanged = fg::bound_crossing(good, source, true);
        require(unchanged.status == fg::Status::unchanged && unchanged.dolly == good.dolly && unchanged.lift == good.lift,
            "Already-good close framing was retuned by the crossing backstop");
        auto translated = r; translated.camera.location[0] += 18000; translated.camera.location[1] -= 12000;
        const auto moved = fg::bound_crossing(translated, focus_source(translated, 500), true);
        require(moved.dolly == result.dolly && moved.lift == result.lift,
            "Presentation backstop depends on a guessed stadium/podium world coordinate");
        for (int change = 0; change < 14; ++change) {
            auto bad = r; auto s = source;
            switch (change) {
            case 0: bad.enabled = false; break;
            case 1: bad.mode = 2; break;
            case 2: bad.prospi = false; break;
            case 3: bad.protected_camera = true; break;
            case 4: bad.automatic_source = false; break;
            case 5: bad.forward_offset = 1; break;
            case 6: bad.safety_enabled = false; break;
            case 7: s.time_ns -= 50'000'001; break;
            case 8: s.time_ns += 1; break;
            case 9: s.camera_manager += 0x100; break;
            case 10: s.pose.rotation[1] += .11f; break;
            case 11: s.pose.fov += .11f; break;
            case 12: s.look_at[0] += 100; break;
            case 13: s.status = trace::SourceStatus::bridge_mismatch; break;
            }
            const auto rejected = fg::bound_crossing(bad, s, true);
            require(!rejected.applied() && rejected.dolly == bad.dolly && rejected.lift == bad.lift,
                "Unproven/protected presentation evidence changed its endpoint");
        }
        require(!fg::crossing_candidate(r, false) && !fg::bound_crossing(r, source, false).applied(),
            "Pitching, ball-follow, aerial or crowd-camera exclusions were ignored");
        for (const auto zone : {0, 3, 4}) {
            auto protected_zone = r; protected_zone.zone = zone;
            require(!fg::bound_crossing(protected_zone, source, true).applied(),
                "An outfield/crowd/unclassified safety zone admitted a new presentation correction");
        }
        auto below = r; below.camera.location[2] = 100;
        require(!fg::bound_crossing(below, focus_source(below, 500), true).applied(),
            "Crossing backstop lowered the existing field-height requirement");
        auto boundary = r; boundary.camera.location[2] = 99.986f; boundary.lift = 70.014f;
        const auto at_floor = fg::bound_crossing(boundary, focus_source(boundary, 500), true);
        require(at_floor.applied() && at_floor.end_z >= boundary.floor - .001f && at_floor.lift == boundary.lift,
            "Float-rounded field-floor lift could not retain its height during a target-crossing repair");
        auto upward = r; upward.camera.rotation[0] = 10; upward.camera.location[2] = 90;
        require(!fg::bound_crossing(upward, focus_source(upward, 500), true).applied(),
            "Shortening an upward dolly dropped its endpoint below the floor");
    }
    std::mt19937 random{0x28cafe};
    const auto draw = [&](float lo, float hi) { return std::uniform_real_distribution<float>{lo, hi}(random); };
    size_t applied{};
    for (size_t i = 0; i < 5000; ++i) {
        auto r = focus_request();
        r.camera = {{draw(-4000, 4000), draw(-4000, 4000), draw(150, 600)},
            {draw(-15, 15), draw(-179, 179), 0}, draw(5, 35), 0, 0, true};
        const auto distance = draw(200, 6000);
        r.dolly = distance + draw(1, 1200);
        r.predicted_z = r.camera.location[2] + trace::forward(r.camera)[2] * r.dolly;
        r.lift = std::clamp(r.floor - r.predicted_z, 0.0f, r.max_lift);
        const auto source = focus_source(r, distance);
        const auto result = fg::bound_crossing(r, source, true);
        if (result.applied()) {
            ++applied;
            const auto after = trace::target_framing(focus_endpoint(r, result, source.pose.aspect), source.look_at);
            require(result.dolly < r.dolly && result.lift == r.lift && result.end_z >= r.floor - .001f &&
                after.valid && !after.behind && after.clip_estimate_valid &&
                std::abs(after.ndc_x) <= .5001f && std::abs(after.ndc_y) <= .5001f,
                "Randomized crossing repair lost target, floor or unchanged lift");
        } else {
            require(result.dolly == r.dolly && result.lift == r.lift,
                "Rejected presentation repair changed its endpoint");
        }
        r.dolly = distance * .5f;
        const auto good = fg::bound_crossing(r, source, true);
        require(good.status == fg::Status::unchanged && good.dolly == r.dolly && good.lift == r.lift,
            "Randomized already-in-front shot changed under the crossing backstop");
    }
    require(applied > 1000, "Randomized presentation suite did not exercise enough accepted repairs");
}

void view_focus_guards() {
    namespace cg = uevr::prospi::cut_guard;
    auto r = focus_request();
    r.camera = {{-3200, -1700, 145}, {1, 110, 0}, 15, 0, 0, true};
    r.close_camera = true; r.baseline_camera = true; r.dolly = 900; r.lift = 12; r.predicted_z = 160;
    auto current = r; current.camera.location[0] -= 7; current.camera.rotation[1] -= .4f;
    auto source = focus_source(current, 403);
    const auto correction = fg::prepare_view(r, source);
    require(fg::evaluate(r, source).status == fg::Status::source_mismatch && correction.valid,
        "Cached baseline pose mismatch did not produce a view-only candidate");
    const cg::Snapshot snapshot{.camera = r.camera, .dolly = r.dolly, .lift = r.lift, .time_ns = r.now_ns,
        .automatic = true, .view_focus = correction};
    auto input = current.camera; input.fov = 0; // Stereo callback has no FOV argument.
    const auto left = cg::evaluate(snapshot, input, r.now_ns + 49'000'000);
    const auto right = cg::evaluate(snapshot, input, r.now_ns + 51'000'000);
    require(left.status == cg::Status::authored_focus && left.dolly < 403 &&
        right.status == left.status && right.dolly == left.dolly && right.lift == left.lift,
        "Eye callbacks re-evaluated publisher freshness or used different prepared offsets");
    for (int change = 0; change < 4; ++change) {
        auto other = input;
        if (change == 0) { other.location[0] -= 1.01f; }
        if (change == 1) { other.rotation[0] += .11f; }
        if (change == 2) { other.rotation[1] += .11f; }
        if (change == 3) { other.rotation[2] += .011f; }
        const auto d = cg::evaluate(snapshot, other, r.now_ns);
        require(d.status == cg::Status::unchanged && d.dolly == r.dolly && d.lift == r.lift,
            "Unmatched view consumed an authored-focus candidate");
    }
    require(cg::evaluate(snapshot, input, r.now_ns + 250'000'001).status == cg::Status::stale,
        "Prepared focus outlived the existing cut transaction");
    auto explicit_camera = snapshot; explicit_camera.automatic = false;
    require(cg::evaluate(explicit_camera, input, r.now_ns).dolly == r.dolly,
        "Prepared focus replaced an explicit override");
    for (int change = 0; change < 16; ++change) {
        auto other = r; auto s = source;
        switch (change) {
        case 0: other.enabled = false; break;
        case 1: other.prospi = false; break;
        case 2: other.mode = 2; break;
        case 3: other.protected_camera = true; break;
        case 4: other.automatic_source = false; break;
        case 5: other.baseline_camera = false; break;
        case 6: other.safety_enabled = false; break;
        case 7: other.forward_offset = 1; break;
        case 8: s.status = trace::SourceStatus::unsupported_layout; break;
        case 9: s.time_ns -= 50'000'001; break;
        case 10: ++s.time_ns; break;
        case 11: ++s.camera_manager; break;
        case 12: s.object = 0; break;
        case 13: s.camera_actor = 0; break;
        case 14: s.look_at[2] += 100; break;
        case 15: s.pose.location[2] = 1500; break;
        }
        require(!fg::prepare_view(other, s).valid, "Off/protected/unproven source prepared a correction");
    }
    for (const auto value : {std::numeric_limits<float>::quiet_NaN(), std::numeric_limits<float>::infinity(), -1.0f}) {
        auto invalid = snapshot; invalid.view_focus.dolly = value;
        require(cg::evaluate(invalid, input, r.now_ns).dolly == r.dolly, "Invalid candidate dolly used");
        invalid = snapshot; invalid.view_focus.lift = value;
        require(cg::evaluate(invalid, input, r.now_ns).dolly == r.dolly, "Invalid candidate lift used");
    }
    auto invalid = snapshot; invalid.view_focus.dolly = r.dolly + 1;
    require(cg::evaluate(invalid, input, r.now_ns).dolly == r.dolly, "Candidate increased travel");
    input.valid = false;
    require(!fg::matches_view(correction, input), "Invalid view flag accepted");
    cg::Publication publication;
    const auto epoch = publication.invalidate();
    require(publication.publish(snapshot, epoch) && publication.read()->view_focus.valid,
        "Prepared focus lost during publication");
    publication.invalidate();
    require(!publication.read() && !publication.publish(snapshot, epoch), "Retired shot retained prepared focus");

    auto unsigned_height = r;
    unsigned_height.camera.location[2] = 50; unsigned_height.camera.rotation[0] = 5;
    unsigned_height.dolly = 1400; unsigned_height.lift = 300;
    unsigned_height.predicted_z = 50 - 1400 * std::sin(5 * .017453292519943295f);
    auto shifted = unsigned_height; shifted.camera.location[0] -= 7; shifted.camera.rotation[1] -= .4f;
    const auto height = fg::prepare_view(unsigned_height, focus_source(shifted, 3000));
    require(height.valid && height.dolly == unsigned_height.dolly && height.lift < 5,
        "Phase alignment erased the excess unsigned-height detector");
    for (const auto p : {trace::Pose{{0, 100, 0}, {0, -90, 0}, 71, 0, 0, true},
                        trace::Pose{{0, -3500, 538}, {-4, 90, 0}, 14, 0, 0, true},
                        trace::Pose{{0, 4000, 800}, {-10, -90, 0}, 12, 0, 0, true},
                        trace::Pose{{-4000, 2500, 1500}, {-16, -50, 0}, 10, 0, 0, true},
                        trace::Pose{{0, -370, 40}, {8, 61, 0}, 18, 0, 0, true}}) {
        auto other = r; other.camera = p;
        require(!fg::prepare_view(other, focus_source(other, 403)).valid,
            "Baseline phase repair affected gameplay, ball-follow, stand or walk-up rigs");
    }
}

void baseline_pan_fixtures(const Json& fixture) {
    namespace cg = uevr::prospi::cut_guard;
    size_t overshoots{}, corrected{}, unchanged{}, cuts{}, mirrored{};
    require(fixture.at("samples").size() == 64, "Captured baseline-pan coverage changed");
    for (const auto& sample : fixture.at("samples")) {
        const auto& a = sample.at("request");
        const auto offsets = a.at("base_offsets").get<trace::Vector>();
        const fg::Request r{
            .camera = read_trace_pose(a.at("camera")), .camera_manager = a.at("camera_manager"), .now_ns = a.at("time_ns"),
            .mode = a.at("mode"), .zone = a.at("zone"), .enabled = a.at("enabled"), .prospi = a.at("prospi"),
            .dolly_enabled = a.at("dolly_enabled"), .sequencer_enabled = a.at("sequencer_enabled"),
            .safety_enabled = a.at("safety_enabled"), .protected_camera = a.at("protected_camera"),
            .automatic_source = a.at("automatic_source"), .close_camera = a.at("close_camera"), .baseline_camera = a.at("baseline_camera"),
            .dolly = a.at("dolly"), .lift = a.at("lift"), .predicted_z = a.at("predicted_z"),
            .floor = a.at("floor"), .max_lift = a.at("max_lift"), .base_fov = a.at("base_fov"),
            .forward_offset = offsets[0], .right_offset = offsets[1], .up_offset = offsets[2],
        };
        const auto source = read_native_source(sample.at("native_source"));
        const auto input = read_trace_pose(sample.at("view").at("input"));
        const auto now = sample.at("view").at("time_ns").get<uint64_t>();
        const cg::Snapshot old{.camera = r.camera, .dolly = r.dolly, .lift = r.lift, .time_ns = r.now_ns, .automatic = true};
        auto proposed = old; proposed.view_focus = fg::prepare_view(r, source);
        const auto before = cg::evaluate(old, input, now), after = cg::evaluate(proposed, input, now);
        uevr::prospi::shot::Identity identity{{0x40000,0x100,1,7},
            {r.camera_manager,0x200,2,8},{0x60000,0x300,3,9},source.object,source.camera_actor,true,true,false};
        auto extended = proposed;
        extended.identity = identity; extended.presentation_request = r;
        extended.presentation = !proposed.view_focus.valid;
        const auto current = cg::evaluate_current(extended, input, now, identity, source, 3.3f);
        require(current.dolly == after.dolly && current.lift == after.lift && current.status == after.status,
            "Current-source framing changed an already-covered baseline shot: " + sample.at("label").get<std::string>());
        extended.framing_repair={.camera=r,.field_floor=r.floor,.legacy_floor=r.floor,.ebaseball=true};
        uevr::prospi::repair::Continuity repair_state;
        const auto final=cg::repair_current(extended,input,now,identity,source,3.3f,current,repair_state);
        require(final.dolly==after.dolly && final.lift==after.lift && final.status==after.status,
            "Final eBaseball check changed an already-covered baseline shot: " + sample.at("label").get<std::string>());
        if (sample.at("expected_before") == "cut") {
            require(before.status == cg::Status::discontinuity && after.status == before.status && after.dolly == 0 && after.lift == 0,
                "Publisher candidate bypassed the previous-shot rejection");
            ++cuts; continue;
        }
        if (after.status != cg::Status::authored_focus) {
            require(after.status == before.status && after.dolly == before.dolly && after.lift == before.lift &&
                sample.at("expected_before") != "overshoot", "Recorded overshoot retained or unrelated shot changed");
            ++unchanged; continue;
        }
        auto actual = r; actual.camera = input; actual.camera.fov = source.pose.fov;
        const auto endpoint = focus_endpoint(actual, {.dolly = after.dolly, .lift = after.lift}, source.pose.aspect);
        const auto framing = trace::target_framing(endpoint, source.look_at);
        require(after.dolly <= r.dolly && after.dolly >= 0 && after.lift <= r.max_lift &&
            endpoint.location[2] >= r.floor + 1.9f && framing.valid && !framing.behind &&
            framing.clip_estimate_valid && std::abs(framing.ndc_x) <= .52f && std::abs(framing.ndc_y) <= .52f,
            "Actual view endpoint lost the floor, authored focus, or framing margin: " + sample.at("label").get<std::string>());
        ++corrected;
        if (sample.at("expected_before") != "overshoot") { continue; }
        ++overshoots;
        // Reflection is synthetic first-base coverage, not a claim of a captured first-base celebration.
        const auto reflect = [](trace::Pose p) { p.location[0] = -p.location[0]; p.rotation[1] = 180 - p.rotation[1]; p.rotation[2] = -p.rotation[2]; return p; };
        auto mirror_r = r; mirror_r.camera = reflect(r.camera);
        auto mirror_s = source; mirror_s.pose = reflect(source.pose); mirror_s.look_at[0] = -source.look_at[0];
        auto mirror = old; mirror.camera = mirror_r.camera; mirror.view_focus = fg::prepare_view(mirror_r, mirror_s);
        const auto reflected = cg::evaluate(mirror, reflect(input), now);
        require(reflected.status == after.status && std::abs(reflected.dolly - after.dolly) < .01f &&
            std::abs(reflected.lift - after.lift) < .01f, "Mirrored 1B pan changed the validated solution");
        ++mirrored;
    }
    require(overshoots == 10 && cuts == 2 && unchanged >= 40 && mirrored == overshoots,
        "Insufficient overshoot/unchanged/cut/mirrored coverage");
    std::cout << "Captured baseline pans: corrected=" << corrected << " overshoots=" << overshoots <<
        " unchanged=" << unchanged << " cut rejects=" << cuts << " synthetic mirrors=" << mirrored << '\n';
}

void hokkaido_fixtures(const Json& fixture) {
    namespace cg = uevr::prospi::cut_guard;
    size_t corrected{}, rejected{};
    for (const auto& f : fixture.at("samples")) {
        fg::Request r{
            .camera = read_trace_pose(f.at("camera")), .camera_manager = f.at("camera_manager"), .now_ns = f.at("time_ns"),
            .mode = 3, .zone = f.at("zone"), .enabled = true, .prospi = true, .dolly_enabled = true,
            .sequencer_enabled = true, .safety_enabled = true,
            .protected_camera = f.at("framing_status") == 1, .automatic_source = f.at("automatic"),
            .close_camera = f.at("close_correction"), .dolly = f.at("dolly"), .lift = f.at("lift"),
            .predicted_z = f.at("predicted_z"), .floor = f.at("floor"), .max_lift = f.at("max_lift"), .base_fov = f.at("base_fov"),
        };
        const auto s = read_native_source(f.at("native_source"));
        const auto d = fg::evaluate(r, s);
        const auto name = "Hokkaido sequence " + std::to_string(f.at("sequence").get<uint64_t>());
        if (f.at("close_correction").get<bool>()) {
            require(d.applied(), name + ": " + fg::status_name(d.status));
            auto actual = r; actual.camera = read_trace_pose(f.at("view"));
            const auto end = focus_endpoint(actual, d, s.pose.aspect);
            const auto target = trace::target_framing(end, s.look_at);
            require(end.location[2] >= r.floor + 1.95f && end.location[2] < f.at("recorded_neutral").at("location")[2] &&
                target.valid && !target.behind && !target.offscreen_estimate && std::abs(target.ndc_y) < .52f,
                name + ": failed floor/framing correction");
            ++corrected;
        } else {
            require(!d.applied() && d.dolly == r.dolly && d.lift == r.lift, name + ": known-good focus changed");
        }
        auto disabled = r; disabled.enabled = false;
        require(fg::evaluate(disabled, s).dolly == r.dolly && fg::evaluate(disabled, s).lift == r.lift,
            name + ": opt-out changed offsets");
        const cg::Snapshot snapshot{.camera = r.camera, .dolly = r.dolly, .lift = r.lift,
            .time_ns = r.now_ns, .automatic = r.automatic_source};
        const auto view = read_trace_pose(f.at("view"));
        const auto cut = cg::evaluate(snapshot, view, r.now_ns);
        const bool reject = cut.status == cg::Status::discontinuity;
        require(reject == f.at("cut_rejection").get<bool>(), name + ": unexpected cut classification");
        if (reject) {
            require(cut.dolly == 0 && cut.lift == 0 && view.location[2] >= 170 &&
                f.at("recorded_neutral").at("location")[2].get<float>() < -1000, name + ": stale cut not cleared");
            ++rejected;
        } else {
            require(cut.dolly == r.dolly && cut.lift == r.lift, name + ": steady authored motion changed");
        }
    }
    require(corrected == 6 && rejected == 1, "Missing recorded walk-up/cut regression coverage");
    std::cout << "Hokkaido captured fixtures: " << fixture.at("samples").size() << ", corrected=" << corrected
        << ", stale cut rejected=" << rejected << '\n';
}

int cut_shadow(const std::filesystem::path& root, const std::filesystem::path& output) {
    namespace cg = uevr::prospi::cut_guard;
    size_t views{}, rejected{}; Json examples = Json::array();
    std::ifstream stream(root / "events.jsonl"); require(stream.good(), "Cannot open cut replay");
    std::string line;
    while (std::getline(stream, line)) {
        const auto e = Json::parse(line); if (e.at("kind") != "view") { continue; }
        const auto& a = e.at("assist"); const auto& v = e.at("view");
        if (!v.at("neutral_valid").get<bool>()) { continue; }
        const auto now = e.at("time_ns").get<uint64_t>();
        const auto age = v.at("snapshot_age_ms").get<double>() * 1'000'000.0;
        require(age >= 0 && age < now, "Invalid cut replay age");
        const cg::Snapshot s{.camera = read_trace_pose(a.at("input")), .dolly = a.at("dolly_after"), .lift = a.at("safety_up"),
            .time_ns = now - (uint64_t)age, .automatic = !a.at("calibration_applied").get<bool>() &&
                (a.at("source") == 2 || a.at("source") == 3)};
        const auto p = read_trace_pose(v.at("input")); const auto d = cg::evaluate(s, p, now); ++views;
        if (d.status != cg::Status::unchanged) {
            require(d.dolly == 0 && d.lift == 0, "Rejected cut kept previous offsets"); ++rejected;
            if (examples.size() < 24) {
                examples.push_back({{"sequence", e.at("sequence")}, {"cut", e.at("cut_sequence")},
                    {"status", (int)d.status}, {"old_dolly", s.dolly}, {"old_neutral", v.at("neutral").at("location")},
                    {"safe_authored_location", p.location}});
            }
        } else { require(d.dolly == s.dolly && d.lift == s.lift, "Steady camera changed"); }
    }
    std::ofstream file(output); require(file.good(), "Cannot create cut replay report");
    file << Json{{"views", views}, {"rejected", rejected}, {"unchanged", views - rejected}, {"examples", examples},
        {"limits", "Offline pose-sized cut test, not a collision/subject or live thread-order guarantee."}}.dump(2) << '\n';
    std::cout << "Cut replay views=" << views << " rejected=" << rejected << " unchanged=" << views - rejected << '\n';
    return 0;
}

int native_shadow(const std::filesystem::path& root, const std::filesystem::path& output) {
    const auto meta = read_json(root / "metadata.json");
    require(meta.at("variant").get<std::string>().find("eBaseball") != std::string::npos, "Replay requires ProSpi trace");
    const auto& options = meta.at("options");
    const auto option = [&](const char* name) { return options.at(name).get<std::string>() == "true"; };
    const bool protected_settings = option("VR_MatchGameFOVProSpiActualClamp") || option("VR_MatchGameFOVCameraCutStabilizer") ||
        option("VR_MatchGameFOVGenericCameraPresetsAutoApply") || option("VR_MatchGameFOVProSpiCinematicCameraAssist") ||
        option("VR_DecoupledPitch") || std::stof(options.at("VR_MatchGameFOVProSpiCameraSafetyDollyCapStrength").get<std::string>()) != 1;
    struct Shot {
        size_t matched{}, applied{}, capped{}, height{}, before_behind{}, before_offscreen{}, after_behind{}, after_offscreen{};
        float min_dolly{50000}, max_dolly{}, min_lift{50000}, max_lift{}, min_clearance{50000};
        Json examples = Json::array();
    };
    std::map<std::string, Shot> shots;
    std::map<std::string, size_t> reasons;
    size_t malformed{}, cameras{}, matched{}, applied{}, tolerance_mismatch{};
    std::ifstream stream(root / "events.jsonl"); require(stream.good(), "Cannot open recorded events");
    std::string line;
    while (std::getline(stream, line)) {
        const auto e = Json::parse(line, nullptr, false);
        if (e.is_discarded()) { ++malformed; continue; }
        if (e.at("kind") != "camera" && e.at("kind") != "view") { continue; }
        const auto& a = e.at("assist");
        const auto offsets = a.at("base_offsets").get<trace::Vector>();
        const auto source = read_native_source(a.at("native_source"));
        fg::Request r{
            .camera = read_trace_pose(a.at("input")), .camera_manager = a.at("pcm"), .now_ns = e.at("time_ns"),
            .mode = a.at("mode"), .zone = a.at("zone"), .enabled = true, .prospi = true,
            .dolly_enabled = a.at("dolly_enabled"),
            .sequencer_enabled = option("VR_MatchGameFOVProSpiAutoCameraSequencer") && a.at("sequencer_active").get<bool>(),
            .safety_enabled = option("VR_MatchGameFOVProSpiCameraSafetyGuard"),
            .protected_camera = protected_settings || a.at("calibration_applied").get<bool>() || a.at("segment_latch").get<bool>() ||
                a.at("framing_status") == 1 || a.at("framing_status") == 9 || a.at("stabilizer").get<bool>(),
            .automatic_source = a.at("source") == 2 || a.at("source") == 3,
            .dolly = a.at("dolly_after"), .lift = a.at("safety_up"), .predicted_z = a.at("safety_predicted_z"),
            .floor = a.at("safety_min_z"), .max_lift = a.at("safety_max_up"), .base_fov = a.at("base_fov"),
            .forward_offset = offsets[0], .right_offset = offsets[1], .up_offset = offsets[2],
        };
        auto close_request = r; close_request.close_camera = true;
        r.close_camera = fg::close_rig(close_request);
        if (r.close_camera) {
            r.sequencer_enabled = option("VR_MatchGameFOVProSpiAutoCameraSequencer");
            r.safety_enabled = r.safety_enabled && option("VR_MatchGameFOVProSpiCameraSafetyFieldRule");
            r.protected_camera = protected_settings || a.at("calibration_applied").get<bool>() ||
                a.at("segment_latch").get<bool>() || a.at("framing_status") == 1 || a.at("stabilizer").get<bool>();
        } else {
            // Older source-validated recordings predate these optional diagnostics.
            if (const auto diagnostics = a.find("native_focus_guard"); diagnostics != a.end()) {
                r.protected_camera = r.protected_camera || diagnostics->at("protected").get<bool>();
            }
        }
        auto disabled = r; disabled.enabled = false;
        const auto old = fg::evaluate(disabled, source);
        require(!old.applied() && old.dolly == r.dolly && old.lift == r.lift && old.predicted_z == r.predicted_z,
            "Default-off replay changed recorded camera offsets");
        if (e.at("kind") == "camera") { ++cameras; continue; }
        const auto& v = e.at("view");
        if (!v.at("source_matches_input").get<bool>() || !v.at("input_matches_assist").get<bool>() ||
            !v.at("neutral_valid").get<bool>() || v.at("decoupled_pitch").get<bool>()) { continue; }
        const auto key = std::to_string(e.at("epoch").get<uint64_t>()) + "/" + std::to_string(e.at("cut_sequence").get<uint64_t>());
        auto& shot = shots[key]; ++matched; ++shot.matched;
        const auto d = fg::evaluate(r, source); ++reasons[fg::status_name(d.status)];
        if (!d.applied()) { continue; }
        auto actual = r; actual.camera = read_trace_pose(v.at("input"));
        if (trace::distance(actual.camera.location, r.camera.location) > 1 ||
            trace::angle_delta(actual.camera.rotation[0], r.camera.rotation[0]) > .1f ||
            trace::angle_delta(actual.camera.rotation[2], r.camera.rotation[2]) > .01f) { ++tolerance_mismatch; }
        const auto before_pose = read_trace_pose(v.at("neutral"));
        const auto before = trace::target_framing(before_pose, source.look_at);
        const auto after_pose = focus_endpoint(actual, d, source.pose.aspect);
        const auto after = trace::target_framing(after_pose, source.look_at);
        ++applied; ++shot.applied;
        shot.capped += d.status == fg::Status::target_capped; shot.height += d.status == fg::Status::signed_height;
        shot.before_behind += before.behind; shot.before_offscreen += before.offscreen_estimate;
        shot.after_behind += after.behind; shot.after_offscreen += after.offscreen_estimate;
        shot.min_dolly = (std::min)(shot.min_dolly, d.dolly); shot.max_dolly = (std::max)(shot.max_dolly, d.dolly);
        shot.min_lift = (std::min)(shot.min_lift, d.lift); shot.max_lift = (std::max)(shot.max_lift, d.lift);
        shot.min_clearance = (std::min)(shot.min_clearance, after_pose.location[2] - r.floor);
        require(d.dolly <= r.dolly && (r.close_camera || d.lift <= r.lift) && d.lift <= r.max_lift &&
            after_pose.location[2] >= r.floor + 1.95f && after.valid && !after.behind && !after.offscreen_estimate,
            "Replay violated floor/target/travel constraints at sequence " + std::to_string(e.at("sequence").get<uint64_t>()));
        if (shot.examples.size() < 2 || ((before.behind || before.offscreen_estimate) && shot.examples.size() == 2)) {
            shot.examples.push_back({{"sequence", e.at("sequence")}, {"camera_id", a.at("id")},
                {"dolly_cm", {r.dolly, d.dolly}}, {"lift_cm", {r.lift, d.lift}}, {"floor_cm", r.floor},
                {"neutral_z_cm", {before_pose.location[2], after_pose.location[2]}},
                {"target_depth_cm", {before.depth, after.depth}}, {"neutral_ndc", {after.ndc_x, after.ndc_y}}});
        }
    }
    Json changed = Json::array();
    for (const auto& [key, s] : shots) {
        if (!s.applied) { continue; }
        changed.push_back({{"shot", key}, {"matched_views", s.matched}, {"applied", s.applied},
            {"capped", s.capped}, {"signed_height_only", s.height}, {"before_behind", s.before_behind},
            {"before_offscreen", s.before_offscreen}, {"after_behind", s.after_behind}, {"after_offscreen", s.after_offscreen},
            {"dolly_range_cm", {s.min_dolly, s.max_dolly}}, {"lift_range_cm", {s.min_lift, s.max_lift}},
            {"min_floor_clearance_cm", s.min_clearance}, {"examples", s.examples}});
    }
    Json report{{"schema", 1}, {"auto_apply", false}, {"camera_samples", cameras}, {"matched_views", matched},
        {"applied_views", applied}, {"malformed_lines", malformed}, {"tolerance_mismatch", tolerance_mismatch},
        {"default_off_unchanged", true}, {"statuses", reasons}, {"changed_shots", changed},
        {"limits", {"Replays the same C++ focus guard; preserves original game aim/FOV and configured floors.",
            "Frustum is a neutral-camera estimate, not asymmetric HMD or collision proof.",
            "Authored focus is not verified player/ball ownership. Neutral clipping is not HMD or collision proof.",
            "Runtime-only setting/override gates still need A/B validation; no profile or calibration is modified."}}};
    std::ofstream file(output); require(file.good(), "Cannot create native-focus replay report");
    file << report.dump(2) << '\n'; require(file.good(), "Could not write replay report");
    require(malformed == 0 && tolerance_mismatch == 0, "Invalid evidence or pose-tolerance mismatches in replay");
    std::cout << "Native-focus replay cameras=" << cameras << " matched views=" << matched << " applied=" << applied
        << " changed shots=" << changed.size() << '\n';
    return 0;
}
} // namespace

int main(int argc, char** argv) {
    try {
        if (argc == 4 && std::string(argv[1]) == "--shadow") { return shadow(argv[2], argv[3]); }
        if (argc == 4 && std::string(argv[1]) == "--native-shadow") { return native_shadow(argv[2], argv[3]); }
        if (argc == 4 && std::string(argv[1]) == "--cut-shadow") { return cut_shadow(argv[2], argv[3]); }
        require(argc == 2, "Usage: tests fixture.json OR --shadow/--native-shadow session-path output.json");
        const auto fixtures = read_json(argv[1]);
        run_prospi_camera_matching_tests();
        prospi_bookkeeping_tests::run([](bool passed, const char* message) { require(passed, message); });
        prospi_subject_framing_tests::run([](bool passed, const char* message) { require(passed, message); });
        prospi_tv_pitching_tests::run([](bool passed, const char* message) { require(passed, message); });
        prospi_player_focus_tests::run([](bool passed, const char* message) { require(passed, message); });
        prospi_plate_pair_tests::run([](bool passed, const char* message) { require(passed, message); });
        captured_fixtures(fixtures); guards(fixtures); native_focus_guards(); current_near_home_height_guards(); close_focus_guards(); baseline_focus_guards(); cut_guards();
        current_marked_height_fixtures(read_json(std::filesystem::path{argv[1]}.parent_path() / "prospi-20261009-marked-height.json"));
        hokkaido_fixtures(read_json(std::filesystem::path{argv[1]}.parent_path() / "prospi-hokkaido-cut-framing.json"));
        view_focus_guards(); crossing_focus_guards();
        prospi_authored_framing_tests::run([](bool passed, const char* message) { require(passed, message); });
        ebaseball_framing_tests::run([](bool passed, const char* message) { require(passed, message); });
        ebaseball_slow_shot_tests::run([](bool passed, const char* message) { require(passed, message); });
        ebaseball_home_pan_tests::run([](bool passed, const char* message) { require(passed, message); });
        std::cout << "eBaseball final framing: automatic-calibration, rolled stereo windows, ownership/cache and 4000 geometry trials passed\n";
        captured_interview_crossings(read_json(std::filesystem::path{argv[1]}.parent_path() / "prospi-20261101-interview-crossing.json"));
        recorded_pan_repairs(read_json(std::filesystem::path{argv[1]}.parent_path() / "prospi-20261118-recorded-pans.json"),
            {11, 3, 6, 4, 0, 0});
        recorded_pan_repairs(read_json(std::filesystem::path{argv[1]}.parent_path() / "prospi-20261121-low-infield-closeup.json"),
            {36, 0, 0, 0, 4, 18});
        recorded_pan_repairs(read_json(std::filesystem::path{argv[1]}.parent_path() / "prospi-20261123-first-base-pans.json"),
            {22, 0, 0, 0, 0, 0, 8, 24});
        automatic_window_repairs(read_json(std::filesystem::path{argv[1]}.parent_path() / "prospi-20261123-automatic-framing.json"));
        outward_outfield_repairs(read_json(std::filesystem::path{argv[1]}.parent_path() / "prospi-outward-outfield-crossing.json"));
        std::cout << "Authored framing: 5000 geometry trials, per-eye margin and shot-identity preservation passed\n";
        baseline_pan_fixtures(read_json(std::filesystem::path{argv[1]}.parent_path() / "prospi-20261010-baseline-pan.json"));
        prospi_near_home_ball_follow_tests::run(
            read_json(std::filesystem::path{argv[1]}.parent_path() / "prospi-20261128-low-home-ball-follow.json"),
            require, focus_endpoint);
        std::cout << "Low home-plate ball follow: 12 logged crossings repaired; 30 same-rig controls unchanged\n";
        std::cout << "ProSpi calibrated-framing guards passed\n";
        return 0;
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n'; return 1;
    }
}
