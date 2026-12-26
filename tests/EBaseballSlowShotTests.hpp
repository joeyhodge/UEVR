#pragma once

#include "EBaseballFramingRepairTests.hpp"
#include "mods/vr/EBaseballSlowShots.hpp"
#include "mods/vr/ProSpiTvPitching.hpp"
#include "ProSpiMatchDayTests.hpp"

namespace ebaseball_slow_shot_tests {
namespace ss = uevr::prospi::slow_shots;
namespace tr = uevr::prospi::trace;
namespace rp = uevr::prospi::repair;
namespace cg = uevr::prospi::cut_guard;
namespace tv = uevr::prospi::tv_pitching;
namespace helpers = ebaseball_framing_tests;

template<class Expect> void check_corner_pans(Expect expect) {
    using Scope = uevr::prospi::focus_guard::AuthoredScope;
    struct Sample {
        Scope scope;
        float pitch, yaw, fov, dolly, lift, focus;
        tr::Vector point;
    };
    // One sample between two good dugout solutions, then the full pitcher pan.
    constexpr Sample shots[]{
        {Scope::corner_dugout,4.57336f,118.47099f,24.83382f,889.50f,38.73641f,515.987f,{1738.815f,1288.389f,103.602f}},
        {Scope::corner_pitcher,1.50355f,47.12975f,17.00654f,5529.058f,270.063f,5726.903f,{-105.098f,-1804.219f,200.268f}},
        {Scope::corner_pitcher,1.50917f,46.60518f,16.93743f,5532.876f,270.803f,5770.000f,{-37.259f,-1808.761f,201.964f}},
        {Scope::corner_pitcher,1.52892f,46.17855f,16.84282f,5538.703f,272.686f,5787.443f,{5.876f,-1825.840f,204.418f}},
        {Scope::corner_pitcher,1.53979f,46.19683f,16.83974f,5538.688f,273.849f,5788.587f,{5.315f,-1823.758f,205.547f}},
        {Scope::corner_pitcher,1.51845f,46.54732f,16.72965f,5544.986f,272.037f,5842.957f,{17.114f,-1759.838f,204.831f}},
    };
    constexpr float margin = 3.2f;
    const auto owner = helpers::identity();
    for (const auto& a : shots) {
        const bool dugout = a.scope == Scope::corner_dugout;
        auto r = helpers::request();
        r.camera.camera = {dugout ? tr::Vector{1984.009f,836.251f,62.459f} : tr::Vector{-4000,-6000,50},
            {a.pitch,a.yaw,0},a.fov,0,0,true};
        r.camera.zone = dugout ? 1 : 4;
        r.camera.dolly = a.dolly; r.camera.lift = a.lift;
        r.legacy_floor = r.camera.floor = dugout ? 170 : 175;
        r.ball_follow = true; r.corner_pan = a.scope; r.stereo_window = {.90f,1.01f,.00051f};
        auto source = helpers::source(r,a.focus); source.look_at = a.point;
        const auto pose = r.camera.camera;
        const auto now = r.camera.now_ns;
        cg::Snapshot snap{.camera=pose,.dolly=a.dolly,.lift=a.lift,.time_ns=now,.automatic=true,
            .identity=owner,.framing_repair=r,.framing_identity_only=true};
        const auto base = cg::evaluate(snap,pose,now);
        rp::Continuity continuity;
        const auto d = cg::repair_current(snap,pose,now,owner,source,margin,base,continuity,r.stereo_window);
        expect(d.repair_reason == (dugout ? rp::Reason::corner_dugout_focus : rp::Reason::corner_pitcher_focus) &&
            rp::window_contains(r,source,d.dolly,d.lift,margin), "corner pan must fit both eyes and keep floor clearance");
        expect(dugout ? (d.dolly >= 155 && d.dolly <= 225) : (d.lift < 10 && d.dolly < a.dolly),
            "dugout stays between adjacent safe endpoints; pitcher loses the excess lift");
        helpers::verify_projection(r,source,{d.repair_reason,d.dolly,d.lift,true},margin,expect);
        if (dugout) {
            // Sweep the lens through both handoffs without carrying a previous eye's offsets.
            for (int direction : {-1,1}) {
                auto test = r;
                test.camera.close_camera = test.camera.baseline_camera = true;
                float last = 0;
                for (int i = 0; i <= 24; ++i) {
                    test.camera.camera.fov = 24.5f + direction * (i - 12) * 0.05f;
                    const auto n = helpers::source(test,a.focus);
                    const auto close = uevr::prospi::focus_guard::evaluate(test.camera,n);
                    const auto pan = rp::evaluate(test,n,margin);
                    const auto dolly = close.applied() ? close.dolly : pan.dolly;
                    expect(close.applied() || (pan.applied && rp::window_contains(test,n,dolly,pan.lift,margin)),
                        "dugout lens handoff lost the focus");
                    expect(!i || std::abs(dolly-last) < 6, "dugout lens handoff jumped");
                    last = dolly;
                }
            }
        }

        auto next = r;
        next.camera.camera.location[0] += 25;
        const auto moved = helpers::source(next,a.focus);
        const auto skip = cg::repair_current(snap,next.camera.camera,now,owner,moved,margin,base,continuity,r.stereo_window);
        expect(skip.dolly == base.dolly && skip.lift == base.lift, "a changed mount must not inherit a corner fix");
        for (int i = 0; i < 13; ++i) {
            auto test = r; auto n = source;
            switch (i) {
            case 0: test.ebaseball = false; break;
            case 1: test.camera.mode = 2; break;
            case 2: test.manual_controls = true; break;
            case 3: test.camera.zone = 2; break;
            case 4: test.stereo_window = {}; break;
            case 5: test.camera.right_offset = 1; break;
            case 6: test.corner_pan = Scope::presentation; break;
            case 7: n.time_ns -= 50'000'001; break;
            case 8: ++n.camera_manager; break;
            case 9: test.camera.safety_enabled = false; break;
            case 10: n = helpers::source(r,dugout ? 690.f : 7182.f); break;
            case 11: test.protected_camera = true; break;
            case 12: if (dugout) { test.camera.dolly = 168.64f; } else { test.camera.lift = 0; } break;
            }
            expect(!rp::evaluate(test,n,margin).applied,"corner correction touched a healthy or unsupported shot");
        }
    }
}

template<class Expect> void run(Expect expect) {
    prospi_matchday_tests::run(expect);
    check_corner_pans(expect);
    using ss::Camera;
    using ss::Rig;
    using ss::Status;
    const tr::Pose foul{{-85.66f,3489.1f,1300},{-22.2f,-90,0},48.62f,0,0,true};
    const tr::Pose wide{{92.97f,3052.41f,1500},{-24.44f,-90,0},36.804f,0,0,true};
    auto near = wide; near.location = {996.91f,1593.56f,1500};
    expect(ss::classify(foul,Camera::high_plate) == Rig::backstop && ss::classify(wide,Camera::high_plate) == Rig::backstop &&
        ss::classify(near,Camera::high_plate) == Rig::none && ss::classify(wide,Camera::center_follow) == Rig::none,
        "only the slow end of the captured backstop pan qualifies");
    const tr::Pose entry{{1912.7f,1305.4f,1360},{-22.7f,-90,0},43.1f,0,0,true};
    const tr::Pose sweep{{688.6f,2574.4f,1476},{-24.1f,-90,0},38.76f,0,0,true};
    const tr::Pose end{{39.8f,3264.1f,1500},{-24.44f,-90,0},37.6f,0,0,true};
    expect(ss::classify(entry,Camera::elevated_sweep) == Rig::none &&
        ss::classify(sweep,Camera::elevated_sweep) == Rig::backstop &&
        ss::classify(end,Camera::elevated_sweep) == Rig::backstop &&
        ss::classify(sweep,Camera::high_plate) == Rig::none && ss::classify(foul,Camera::elevated_sweep) == Rig::none &&
        ss::classify(end,Camera::none) == Rig::none, "defensive sweep must be narrow, high and near the backstop");
    auto other = sweep; other.rotation[1] += 5;
    expect(ss::classify(other,Camera::elevated_sweep) == Rig::none, "unrelated heading matched sweep");
    other = sweep; other.fov = 44;
    expect(ss::classify(other,Camera::elevated_sweep) == Rig::none, "wide sweep entry received relief");
    const tr::Pose deck_l{{-4120,3770,2080},{-10.5f,-59.9f,0},13.3f,0,0,true};
    const tr::Pose deck_r{{4120,3770,2080},{-7.31f,-134.04f,0},6.01f,0,0,true};
    const tr::Pose pan{{-6680,-7450,1750},{-10.83f,47.11f,0},21.92f,0,0,true};
    const tr::Pose lateral{{931,2748,1492},{-24.33f,-90,0},36.93f,0,0,true};
    expect(ss::classify(deck_l,Camera::upper_left) == Rig::upper_left &&
        ss::classify(deck_r,Camera::upper_right) == Rig::upper_right &&
        ss::classify(pan,Camera::deep_follow) == Rig::outfield_pan &&
        ss::classify(lateral,Camera::elevated_sweep) == Rig::side_sweep, "missed recorded slow cameras");
    expect(ss::classify(deck_l,Camera::upper_right) == Rig::none &&
        ss::classify(deck_r,Camera::upper_left) == Rig::none &&
        ss::classify(pan,Camera::center_follow) == Rig::none &&
        ss::classify(lateral,Camera::high_plate) == Rig::none, "wrong preset received shadow relief");
    other = pan; other.fov = 4.17f; other.rotation = {-9.36f,48.12f,0};
    expect(ss::classify(other,Camera::deep_follow) == Rig::none, "healthy outfield entry matched");
    other.fov = 46.25f; other.rotation = {-20.92f,46.15f,0};
    expect(ss::classify(other,Camera::deep_follow) == Rig::none, "healthy outfield exit matched");
    other = deck_l; other.location[1] += 3;
    expect(ss::classify(other,Camera::upper_left) == Rig::none, "different deck mount matched");
    other = deck_r; other.rotation[1] = -90;
    expect(ss::classify(other,Camera::upper_right) == Rig::none, "different deck heading matched");
    other = lateral; other.location[0] = -931;
    expect(ss::classify(other,Camera::elevated_sweep) == Rig::none, "unverified side sweep matched");
    for (const auto& rig : tv::ballpark_variants) {
        const tr::Pose p{rig.origin,{-3,83,0},1.2f,0,0,true};
        for (auto camera : {Camera::center_follow,Camera::upper_left,Camera::upper_right,
                 Camera::deep_follow,Camera::elevated_sweep}) {
            expect(ss::classify(p,camera) == Rig::none, "TV ballpark origin leaked into replay relief");
        }
    }
    auto invalid = foul; invalid.rotation[1] = std::numeric_limits<float>::quiet_NaN();
    expect(ss::classify(invalid,Camera::high_plate) == Rig::none, "invalid camera rejected");

    ss::ShadowBudget budget;
    ss::Binding live{7,ss::stock};
    int reads{}, writes{};
    bool reject{};
    const auto update = [&](Rig rig, double ms) {
        return budget.update(rig, ms, [&] { ++reads; return live; }, [&](uintptr_t id, float from, float to) {
            if (reject || live.owner != id || live.value != from) { return false; }
            ++writes; live.value = to; return true;
        });
    };
    const auto slow = [&] {
        for (int i = 0; i < 3; ++i) { update(Rig::backstop,42); }
        return update(Rig::backstop,42);
    };
    update(Rig::backstop,50);
    update(Rig::backstop,50);
    update(Rig::backstop,33);
    update(Rig::backstop,50);
    update(Rig::backstop,50);
    expect(!reads && !writes, "cut-entry spike or interrupted slowdown changed shadows");
    expect(slow() == Status::active && live.value == ss::reduced, "sustained slowdown should reduce per-object cost");
    for (int i = 0; i < 500; ++i) { update(Rig::backstop,33); }
    expect(reads == 1 && writes == 1, "shadow relief oscillated or polled the console on stable frames");
    update(Rig::none,33);
    expect(!budget.pending() && live.value == ss::stock && writes == 2, "exit must restore the original value");
    live.value = .9f;
    expect(slow() == Status::declined && writes == 2, "respect custom settings");
    update(Rig::none,33);
    live.value = ss::stock; reject = true;
    expect(slow() == Status::declined && writes == 2, "priority refusal should not be retried each frame");
    update(Rig::none,33);
    reject = false; slow(); live.value = .8f;
    expect(update(Rig::none,33) == Status::released && live.value == .8f, "exit clobbered another writer");
    live.value = ss::stock; slow(); ++live.owner;
    expect(update(Rig::none,33) == Status::released && live.value == ss::reduced, "replacement owner received stale restore");
    live.value = ss::stock; slow(); reject = true;
    expect(update(Rig::center_replay,33) == Status::restore_pending, "failed restore was forgotten");
    reject = false;
    for (int i = 0; i < 30; ++i) { update(Rig::none,33); }
    expect(live.value == ss::stock && !budget.pending(), "pending restore did not recover");
    slow(); update(Rig::backstop,250);
    expect(live.value == ss::stock && !budget.pending(), "stale tick carried relief over a pause");
    const auto before = reads;
    for (int i = 0; i < 12; ++i) { update(Rig::center_replay,36); }
    for (int i = 0; i < 6; ++i) { update(Rig::backstop,36); }
    update(Rig::none,36);
    for (const double ms : {39.9,33.4,37.2,41.8,35.5,36.3,37.3}) { update(Rig::backstop,ms); }
    expect(reads == before, "moderate slowdown carried across cuts or applied to a different rig");
    expect(update(Rig::backstop,35.9) == Status::active && live.value == ss::reduced,
        "sustained 26-28 FPS backstop missed the pressure trigger");
    update(Rig::none,33);
    expect(live.value == ss::stock && !budget.pending(), "sweep did not restore on exit");
    const auto previous_reads = reads;
    for (auto rig : {Rig::upper_left,Rig::upper_right,Rig::outfield_pan,Rig::side_sweep}) {
        for (int i=0; i<90; ++i) { update(rig,33.33); }
        update(rig,49); update(rig,40);
    }
    expect(reads == previous_reads && live.value == ss::stock, "healthy cut or short spike queried console");
    update(Rig::upper_left,44);
    for (int i=0; i<6; ++i) { update(Rig::upper_left,36); }
    expect(live.value == ss::reduced, "sustained upper-deck pan did not qualify");
    expect(update(Rig::upper_right,46) == Status::idle && live.value == ss::stock,
        "opposite deck inherited pressure or shadow change");
    for (int i=0; i<3; ++i) { update(Rig::upper_right,42); }
    expect(live.value == ss::reduced, "opposite deck cannot qualify independently");
    update(Rig::none,33);
    expect(!budget.pending() && live.value == ss::stock, "upper-deck relief outlived cut");

    // Session 08: the input changed while the observer stayed in seats 5 and 9.
    const tr::Pose plate{{-100,3800,1500},{-12,-96,0},13.2f,0,0,true};
    const tr::Pose side_l{{-2446.2f,1997.8f,1305},{-15,-40,0},23.3f,0,0,true};
    const tr::Pose side_r{{2446.2f,1997.8f,1305},{-11,-142,0},24,0,0,true};
    const tr::Pose reverse{{6680,-7450,1750},{-10,132,0},15,0,0,true};
    expect(ss::expanded(plate,Camera::high_plate)==Rig::plate_pan &&
        ss::expanded(side_l,Camera::upper_left)==Rig::side_left &&
        ss::expanded(side_r,Camera::upper_right)==Rig::side_right &&
        ss::expanded(reverse,Camera::deep_follow)==Rig::reverse_outfield,"new replay origins");
    for (auto p : {plate,side_l,side_r,reverse}) {
        for (auto cam : {Camera::high_plate,Camera::upper_left,Camera::upper_right,Camera::deep_follow}) {
            expect(ss::classify(p,cam)==Rig::none && ss::expanded(p,Camera::none)==Rig::none,
                "opt-in leaked into stock policy");
            auto bad=p; bad.location[0]+=5;
            expect(ss::expanded(bad,cam)==Rig::none,"unverified mount");
            bad=p; bad.rotation[1]+=90;
            expect(ss::expanded(bad,cam)==Rig::none,"unrelated pan");
            bad=p; bad.fov=69.7f;
            expect(ss::expanded(bad,cam)==Rig::none,"transition lens");
            bad=p; bad.valid=false;
            expect(ss::expanded(bad,cam)==Rig::none,"invalid pose");
        }
    }
    ss::Scope scope{11,22,true};
    auto gated = [&](double ms) {
        return budget.update(Rig::plate_pan,ms,[&]{++reads; return live;},
            [&](uintptr_t id,float from,float to) {
                if (id!=live.owner || from!=live.value) { return false; }
                live.value=to; ++writes; return true;
            },scope);
    };
    const auto no_poll = reads;
    for (int i=0;i<1000;++i) { gated(33); }
    for (int i=0;i<4;++i) { gated(44); }
    expect(no_poll==reads && gated(43)==Status::active && budget.owns(live),"extended pressure gate");
    scope.manager++;
    expect(gated(41)==Status::idle && live.value==ss::stock,"manager change retained quality override");
    for (int i=0;i<6;++i) { gated(36); }
    scope.pinned=false;
    expect(live.value==ss::reduced && gated(38)==Status::idle && live.value==ss::stock,"pin release");
    update(Rig::none,0);

    ss::PreshadowBudget pre;
    ss::Binding minimum{88,8};
    const auto pre_tick = [&](Rig rig,double ms) {
        return pre.update(rig,ms,[&]{ ++reads; return minimum; },
            [&](uintptr_t id,float from,float to) {
                if (id!=minimum.owner || minimum.value!=from) { return false; }
                ++writes; minimum.value=to; return true;
            },scope);
    };
    const auto stage2 = reads;
    for (int i=0;i<40;++i) { pre_tick(Rig::plate_pan,36); }
    for (int i=0;i<9;++i) { pre_tick(Rig::plate_pan,48); }
    expect(reads==stage2 && pre_tick(Rig::plate_pan,46)==Status::active && minimum.value==12,"preshadow timing");
    for (int i=0;i<60;++i) { pre_tick(Rig::plate_pan,33); }
    expect(reads==stage2+1 && minimum.value==12,"preshadow polling or oscillation");
    pre_tick(Rig::none,0);
    expect(minimum.value==8 && !pre.pending(),"preshadow not restored on disable");
    minimum.value=10;
    for (int i=0;i<20;++i) { pre_tick(Rig::side_left,50); }
    expect(minimum.value==10 && !pre.owns(minimum),"custom preshadow overwritten");
    minimum.value=8;
    for (int i=0;i<20;++i) { pre_tick(Rig::side_right,50); }
    minimum.value=6; pre_tick(Rig::none,38);
    expect(minimum.value==6 && !pre.pending(),"preshadow restore clobbered another writer");

    // Captured center-field pan. All samples have the same camera owner.
    struct Sample { float pitch,yaw,fov,dolly,lift,focus; tr::Vector point; bool missed; };
    constexpr Sample shots[]{
        {-2.951834f,83.31698f,.930843f,9194.966f,22.8401f,9233.287f,{23.1121f,-1841.619f,144.5186f},true},
        {-2.914042f,83.317924f,.951513f,9194.957f,22.4533f,9233.027f,{22.9656f,-1841.548f,150.6141f},true},
        {-2.923616f,83.36098f,.936793f,9195.172f,25.3455f,9382.430f,{33.3244f,-1692.617f,141.4531f},false},
        {-2.951834f,83.31698f,.930843f,9194.966f,20.f,9233.287f,{23.1121f,-1841.619f,144.5186f},false},
        {-2.951834f,83.31698f,.930843f,9174.966f,33.f,9233.287f,{23.1121f,-1841.619f,144.5186f},false},
        {-3.0685f,83.248f,1.2065f,9194.62f,44.45f,9241.61f,{34.99f,-1835.64f,125.29f},true},
        {-3.0496f,83.2506f,1.2055f,9194.63f,44.17f,9241.50f,{34.58f,-1835.55f,128.34f},true},
        {-3.0778f,83.2723f,1.1306f,9194.72f,47.99f,9239.92f,{30.91f,-1836.94f,123.89f},true},
        {-3.171f,83.3996f,1.0112f,9195.23f,63.77f,9256.81f,{12.38f,-1818.63f,107.95f},true},
        {-2.9093f,83.538f,1.4044f,9195.60f,22.92f,10120.19f,{87.50f,-957.07f,106.35f},false},
        {-3.1543f,79.1332f,7.1858f,8995.28f,49.21f,7471.60f,{356.45f,-3673.50f,208.88f},true},
        {-3.2953f,80.1492f,7.9692f,8932.96f,67.78f,7235.17f,{185.77f,-3883.29f,204.11f},true}
    };
    for (const auto& a : shots) {
        auto r = helpers::request();
        r.camera.camera = {{-1050,-11000,620},{a.pitch,a.yaw,0},a.fov,0,0,true};
        r.camera.zone = 4; r.camera.dolly = a.dolly; r.camera.lift = a.lift;
        r.legacy_floor = r.camera.floor = 175;
        r.ball_follow = true; r.center_replay_ceiling = 6500 * (1 - std::tan((std::max)(5.0f,a.fov)*0.00872664626f));
        r.stereo_window = {.85f,.87f,.01f};
        auto source = helpers::source(r,a.focus); source.look_at = a.point;
        const auto owner = helpers::identity();
        const auto input = r.camera.camera;
        expect(ss::classify(input,Camera::center_follow) == Rig::center_replay && !tv::candidate(input.location),
            "verified replay mixed with TV tuning");
        const auto now = r.camera.now_ns;
        const cg::Snapshot snap{.camera=input,.dolly=a.dolly,.lift=a.lift,.time_ns=now,.automatic=true,
            .identity=owner,.framing_repair=r,.framing_identity_only=true};
        const auto base = cg::evaluate(snap,input,now);
        rp::Continuity continuity;
        const auto d = cg::repair_current(snap,input,now,owner,source,3.3f,base,continuity,r.stereo_window);
        if (!a.missed) {
            expect(d.dolly == a.dolly && d.lift == a.lift,"healthy replay pan changed");
            continue;
        }
        expect(d.repair_reason == rp::Reason::center_replay_focus && d.dolly < a.dolly && d.lift <= a.lift &&
            rp::window_contains(r,source,d.dolly,d.lift,3.3f), "missed replay must fit both eyes without adding lift");
        if (a.fov >= 6) { expect(d.dolly == r.center_replay_ceiling && d.lift == 0,"deep pan jumped across the lens boundary"); }
        for (int i = 0; i < 11; ++i) {
            auto test = r; auto n = source;
            switch (i) {
            case 0: test.ebaseball = false; break;
            case 1: test.camera.mode = 2; break;
            case 2: test.manual_controls = true; break;
            case 3: test.camera.zone = 1; break;
            case 4: test.stereo_window = {}; break;
            case 5: test.camera.forward_offset = 1; break;
            case 6: test.center_replay_ceiling = 0; break;
            case 7: n.time_ns -= 50'000'001; break;
            case 8: ++n.camera_manager; break;
            case 9: test.camera.safety_enabled = false; break;
            case 10: test.camera.camera.location[0] += 20; break;
            }
            expect(!rp::evaluate(test,n,3.3f).applied, "unauthorized replay correction");
        }
    }
}
} // namespace ebaseball_slow_shot_tests
