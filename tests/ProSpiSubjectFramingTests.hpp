#pragma once

#include "mods/vr/ProSpiSubjectFraming.hpp"

#include <random>

namespace prospi_subject_framing_tests {
using namespace uevr::prospi::subject;

inline Pair pair(Edition edition = Edition::ebaseball) {
    const Frustum stock{{}, {1, 0, 0}, {0, 1, 0}, {0, 0, 1}, -0.5, 0.5, -0.5, 0.5, 8};
    Pair p{.stamp = {{edition, 1, 2, 3, 4}, 5, 0}, .time_ns = 200'000'000,
        .authored = stock, .eyes = {stock, stock}, .dolly_axis = {1, 0, 0}, .lift_axis = {0, 0, 1}, .side_axis = {0, 1, 0},
        .baseline = {830, 40, 0}, .floor_z = 0, .eligible = true, .cut_entry = true};
    p.eyes[0].origin[1] = -3.2; p.eyes[1].origin[1] = 3.2;
    return p;
}

inline Participant player(float x = 100, float y = 0, Role role = Role::batter) {
    return {.actor = 1, .model = 2, .role = role, .region = Region::whole_body,
        .full = {-2, -9, -1.5, 2, 9, 1.5}, .head_torso = {-2, 4, -1.5, 2, 9, 1.5},
        .transform = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, x, 0, y, 1}};
}

inline Binding bound(const Pair& p, const Participant& subject = player()) {
    return {.stamp = p.stamp, .time_ns = p.time_ns, .shot = Shot::walk_up, .count = 1, .players = {subject}};
}

template<class Require> void run(Require require) {
    const Approvals both{true, true, true, true};
    const auto check = [&](const Pair& p, const Result& result, size_t players) {
        require(result.status == Status::repair || result.status == Status::would_repair, "expected admissible repair");
        require(result.candidate.dolly >= 0 && result.candidate.dolly <= p.baseline.dolly &&
            result.candidate.lift >= 0 && result.candidate.lift <= p.baseline.lift, "cannot increase automatic offsets");
        for (size_t j = 0; j < players; ++j) {
            const auto authored = result.authored[j].top-result.authored[j].bottom;
            for (const auto& eye : result.proposed) {
                const auto& rect = eye[j];
                require(rect.projected && !rect.cropped && rect.left >= .029999 && rect.right <= .970001 &&
                    rect.top <= .970001 && rect.bottom >= .029999, "subject lost in one eye");
                require(std::abs(rect.top-result.authored[j].top) <= .050001 &&
                    (rect.top-rect.bottom) >= .75*authored-.000001 &&
                    (rect.top-rect.bottom) <= 1.25*authored+.000001, "authored headroom or size lost");
            }
        }
    };
    for (auto edition : {Edition::ebaseball, Edition::prospi2025}) {
        auto p = pair(edition);
        auto b = bound(p);
        const auto once = [&](Mode mode, const Approvals& allow) {
            SideLatch latch{};
            return evaluate(mode, p, &b, nullptr, allow, p.time_ns, latch);
        };
        require(once(Mode::off, both).status == Status::off, "default off");
        const auto repaired = once(Mode::correct, both);
        check(p, repaired, 1);
        require(repaired.status == Status::repair && repaired.output.dolly < p.baseline.dolly &&
            repaired.output.lift < p.baseline.lift && repaired.output.side == 0, "close walk-up repairs dolly/lift first");
        const auto observe = once(Mode::observe, both);
        require(observe.status == Status::would_repair && observe.output.dolly == p.baseline.dolly &&
            observe.output.lift == p.baseline.lift, "Observe never applies a projection fit");
        require(once(Mode::correct, {true, false, true, true}).status == Status::would_repair &&
            once(Mode::correct, {false, true, true, true}).output.dolly == p.baseline.dolly,
            "neither edition can authorize the other");

        p.baseline = {995, 40, 0};
        require(once(Mode::correct, both).current[0][0].near_clipped, "do not project through the near plane");
        check(p, once(Mode::correct, both), 1);
        p.baseline = {350, 20, 0};
        require(once(Mode::correct, both).status == Status::already_visible, "size/headroom alone never move a good shot");
        p.eligible = false;
        require(once(Mode::correct, both).status == Status::unsupported, "leave protected gameplay/cut families alone");
        p = pair(edition);
        b.stamp.frame = 1;
        require(once(Mode::correct, both).status == Status::no_binding, "no previous native frame");
        b = bound(p);
        b.time_ns -= 101'000'000;
        require(once(Mode::correct, both).status == Status::no_binding, "expired binding");
        b = bound(p);
        b.stamp.family = 6;
        require(once(Mode::correct, both).status == Status::no_binding, "no unrelated capture/view family");
        b = bound(p);
        b.players[0].role = Role::unknown;
        require(once(Mode::correct, both).status == Status::no_binding, "no nearest-subject guessing");
        b = bound(p);
        p.floor_z = 100;
        require(once(Mode::correct, both).status != Status::repair, "never violate floor");
        p = pair(edition);
        p.eyes[1] = p.eyes[0];
        require(once(Mode::correct, both).status == Status::no_pair, "require two distinct valid eyes");
        p = pair(edition);
        p.eyes[1].right_edge = std::numeric_limits<double>::quiet_NaN();
        require(once(Mode::correct, both).status == Status::no_pair, "reject corrupt projection");
        p = pair(edition);
        b.players[0].transform[15] = 0;
        require(once(Mode::correct, both).status == Status::no_binding, "reject invalid bounds transform");
    }
    {
        auto p = pair();
        auto b = bound(p, player(100, -10, Role::interviewee));
        b.shot = Shot::interview; b.count = 2;
        b.players[1] = player(104, 10, Role::interviewer);
        b.players[1].actor = 7; b.players[1].model = 8;
        SideLatch latch{};
        check(p, evaluate(Mode::correct, p, &b, nullptr, both, p.time_ns, latch), 2);
        auto missing = b; missing.players[1].actor = 0;
        require(evaluate(Mode::correct, p, &missing, nullptr, both, p.time_ns, latch).status == Status::no_binding,
            "interview is all participants or none");
        missing = b; missing.players[1].model = b.players[0].model;
        require(evaluate(Mode::correct, p, &missing, nullptr, both, p.time_ns, latch).status == Status::no_binding,
            "cannot reuse one model for both roles");
        b.players[1].transform[14] = 100;
        require(evaluate(Mode::correct, p, &b, nullptr, both, p.time_ns, latch).status == Status::authored_crop,
            "cannot silently drop a second interview participant");
    }
    {
        auto p = pair();
        p.baseline = {400, 0, 0};
        p.authored.origin[2] = 75; p.authored.top = .15; p.authored.bottom = -.15;
        for (auto& eye : p.eyes) { eye.origin[2] = 75; eye.top = .15; eye.bottom = -.15; }
        auto b = bound(p, player(50));
        SideLatch latch{};
        require(evaluate(Mode::correct, p, &b, nullptr, both, p.time_ns, latch).status == Status::authored_crop,
            "do not frame the whole model in an authored close-up");
        b.players[0].region = Region::head_torso;
        check(p, evaluate(Mode::correct, p, &b, nullptr, both, p.time_ns, latch), 1);
        b.players[0].head_torso[4] = 20;
        require(evaluate(Mode::correct, p, &b, nullptr, both, p.time_ns, latch).status == Status::no_binding,
            "require a verified upper-body subset");
    }
    for (const auto sign : {-1, 1}) {
        auto p = pair();
        p.baseline = {};
        for (auto& eye : p.eyes) {
            eye.left = sign > 0 ? -0.45 : -0.1; eye.right_edge = sign > 0 ? 0.1 : 0.45;
        }
        auto b = bound(p, player(50, sign*3.6f));
        Corridor corridor{p.stamp, p.time_ns, {-100, -100, -100}, {100, 100, 100}, 8, true};
        const auto once = [&](const Corridor* c, const Approvals& a) {
            SideLatch latch{};
            return evaluate(Mode::correct, p, &b, c, a, p.time_ns, latch);
        };
        require(once(nullptr, both).status == Status::no_clearance, "lateral requires static and moving geometry proof");
        auto wrong = corridor; wrong.stamp.cut.stadium++;
        require(once(&wrong, both).status == Status::no_clearance, "no clearance learned in another stadium");
        wrong = corridor; wrong.movers_excluded = false;
        require(once(&wrong, both).status == Status::no_clearance, "unknown movers block repair");
        wrong = corridor; wrong.min[1] = -10; wrong.max[1] = 10;
        require(once(&wrong, both).status == Status::no_clearance, "both eye paths need margin in the swept corridor");
        wrong = corridor; wrong.clearance_cm = 490; wrong.min = {-600, -600, -600}; wrong.max = {600, 600, 600};
        require(once(&wrong, both).status == Status::no_clearance, "swept envelope must exclude participants");
        require(once(&corridor, {true, true, true, false}).status == Status::would_repair &&
            once(&corridor, {true, true, false, true}).output.side == 0, "separately gate live lateral for both editions");
        p.cut_entry = false;
        require(once(&corridor, both).output.side == 0, "no first lateral move mid-cut");
        p.cut_entry = true;
        SideLatch latch{};
        const auto next = [&](const Corridor* c) { return evaluate(Mode::correct, p, &b, c, both, p.time_ns, latch); };
        require(next(&corridor).output.side == sign*15, "smallest valid signed side step");
        p.stamp.frame++; p.time_ns += 33'000'000; p.cut_entry = false;
        b.stamp = corridor.stamp = p.stamp; b.time_ns = corridor.time_ns = p.time_ns;
        b.players[0].transform[14] = sign*3.5f;
        require(next(&corridor).output.side == sign*15, "keep same side across frames");
        require(next(nullptr).output.side == 0 && next(&corridor).output.side == 0, "lost proof retires side for the cut");
        p.stamp.cut.cut++; p.time_ns += 33'000'000; p.cut_entry = true;
        b.stamp = corridor.stamp = p.stamp; b.time_ns = corridor.time_ns = p.time_ns;
        require(next(&corridor).output.side == sign*15, "new cut may re-arm with fresh proof");
        b.players[0].transform[14] = 0;
        require(next(&corridor).status == Status::already_visible, "baseline recovery releases held side");
        b.players[0].transform[14] = sign*3.6f;
        require(next(&corridor).output.side == 0, "not even repeated cut-entry can re-arm a released side");
        p.stamp.cut.cut--; p.time_ns += 33'000'000;
        b.stamp = corridor.stamp = p.stamp; b.time_ns = corridor.time_ns = p.time_ns;
        require(next(&corridor).status == Status::no_pair, "late old cut cannot re-arm");
    }
    {
        auto p = pair();
        p.baseline = {};
        p.eyes[1].left = -0.45; p.eyes[1].right_edge = 0.1;
        auto b = bound(p, player(50, 3.8f));
        const Corridor c{p.stamp, p.time_ns, {-100, -100, -100}, {100, 100, 100}, 8, true};
        SideLatch latch{};
        const auto result = evaluate(Mode::observe, p, &b, &c, both, p.time_ns, latch);
        require(!result.current[0][0].cropped && result.current[1][0].horizontal,
            "one cropped eye is enough to invalidate the pair's framing");
        check(p, result, 1);
        require(result.candidate.side == 10 && result.output.side == 0, "asymmetric eye needs its own optical margin");
        require(evaluate(Mode::correct, p, &b, &c, both, p.time_ns, latch).output.side == 0,
            "switching mode mid-cut cannot activate a previewed lateral shift");
    }
    {
        std::mt19937 gen{20261129};
        std::uniform_real_distribution<float> pos{65, 140}, pan{-22, 22}, dolly{0, 1500}, lift{0, 240};
        size_t changed{};
        for (int i = 0; i < 1'200; ++i) {
            auto p = pair();
            p.baseline = {dolly(gen), lift(gen), 0};
            auto b = bound(p, player(pos(gen), pan(gen)));
            SideLatch latch{};
            const auto r = evaluate(Mode::correct, p, &b, nullptr, both, p.time_ns, latch);
            if (r.status == Status::repair) {
                require(r.current[0][0].cropped || r.current[1][0].cropped, "repair only a verified crop");
                check(p, r, 1); ++changed;
            } else {
                require(r.output.dolly == p.baseline.dolly && r.output.lift == p.baseline.lift && r.output.side == 0,
                    "rejecting a shot must keep existing offsets");
            }
        }
        require(changed > 100 && changed < 1'100, "replay exercises repairs and preserved shots");
    }
}
}
