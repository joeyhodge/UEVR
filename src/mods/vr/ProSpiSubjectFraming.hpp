#pragma once

#include "ProSpiPlayerVisibility.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <optional>

namespace uevr::prospi::subject {

enum class Edition : uint8_t { unknown, ebaseball, prospi2025 };
enum class Mode : uint8_t { off, observe, correct };
enum class Shot : uint8_t { unknown, walk_up, interview };
enum class Role : uint8_t { unknown, batter, interviewer, interviewee };
enum class Region : uint8_t { unknown, whole_body, head_torso };
enum class Status : uint8_t {
    off, unsupported, no_pair, no_binding, authored_crop, already_visible,
    no_fit, no_clearance, would_repair, repair,
};

using Vec = std::array<double, 3>;
using Bounds = std::array<float, 6>;
using Corners = std::array<Vec, 8>;

struct Cut {
    Edition edition{};
    // Scene and cut are producer generations, not a reusable script/table index.
    uint64_t scene{}, stadium{}, sequence{}, cut{};
    bool operator==(const Cut&) const = default;
    bool valid() const noexcept {
        return (edition == Edition::ebaseball || edition == Edition::prospi2025) &&
            scene && stadium && sequence && cut;
    }
};

// The producer must bind the exact native frame to a single main stereo family.
// The native DWORD counter can wrap through zero.
struct Stamp {
    Cut cut{};
    uint64_t family{};
    uint32_t frame{};
    bool operator==(const Stamp&) const = default;
};

struct Frustum {
    Vec origin{}, forward{}, right{}, up{};
    double left{}, right_edge{}, bottom{}, top{}, near_cm{};
};

struct Offsets {
    double dolly{}, lift{}, side{};
};

struct Pair {
    Stamp stamp{};
    uint64_t time_ns{};
    Frustum authored{}; // Stock authored lens and pose without UEVR translations.
    std::array<Frustum, 2> eyes{}; // Neutral views including manual offsets, before automatic offsets.
    Vec dolly_axis{}, lift_axis{}, side_axis{};
    Offsets baseline{}; // Only positive automatic dolly/lift can be reduced.
    double floor_z{};
    bool eligible{}, cut_entry{}; // No ball follow, overrides, replay, celebration or guessed cut.
};

struct Participant {
    uintptr_t actor{}, model{};
    Role role{};
    Region region{};
    Bounds full{}, head_torso{}; // A close-up requires independently verified local bounds.
    players::Matrix transform{};
};

struct Binding {
    Stamp stamp{};
    uint64_t time_ns{};
    Shot shot{};
    uint8_t count{}; // Expected count from the native script, not just the number we could read.
    std::array<Participant, 2> players{};
};

struct Corridor {
    Stamp stamp{};
    uint64_t time_ns{};
    Vec min{}, max{}; // Conservative convex cell certified by the stadium geometry provider.
    double clearance_cm{};
    bool movers_excluded{};
};

struct Approvals {
    bool ebaseball_pair_and_binding{}, prospi2025_pair_and_binding{};
    bool ebaseball_clearance{}, prospi2025_clearance{};

    bool authorizes(const Offsets& candidate) const noexcept {
        return ebaseball_pair_and_binding && prospi2025_pair_and_binding &&
            (candidate.side == 0.0 || (ebaseball_clearance && prospi2025_clearance));
    }
};

struct Rect {
    double left{1.0}, right{}, bottom{1.0}, top{};
    bool projected{}, cropped{}, horizontal{}, near_clipped{};
    uint8_t bottom_corner{}, top_corner{};
};
using StereoRects = std::array<std::array<Rect, 2>, 2>; // [eye][subject]

struct Result {
    Status status{};
    Offsets output{}, candidate{};
    std::array<Rect, 2> authored{};
    StereoRects current{}, proposed{};
};

struct SideLatch {
    Cut cut{};
    uint64_t last_time_ns{};
    double side{};
    Mode mode{};
    bool applied{};
};

namespace detail {

inline bool bounded(const Vec& v, double limit = 1e7) noexcept {
    return std::all_of(v.begin(), v.end(), [limit](double n) { return std::abs(n) <= limit; });
}
inline Vec sub(const Vec& a, const Vec& b) noexcept { return {a[0]-b[0], a[1]-b[1], a[2]-b[2]}; }
inline double dot(const Vec& a, const Vec& b) noexcept { return a[0]*b[0]+a[1]*b[1]+a[2]*b[2]; }
inline Vec cross(const Vec& a, const Vec& b) noexcept {
    return {a[1]*b[2]-a[2]*b[1], a[2]*b[0]-a[0]*b[2], a[0]*b[1]-a[1]*b[0]};
}
inline bool unit(const Vec& v) noexcept { return bounded(v, 1.001) && std::abs(dot(v, v)-1.0) <= 0.002; }
inline bool orthogonal(const Vec& a, const Vec& b) noexcept { return std::abs(dot(a, b)) <= 0.002; }

inline bool fresh(uint64_t time, uint64_t now) noexcept {
    return time && now >= time && now-time <= 100'000'000;
}

inline bool valid(const Frustum& f) noexcept {
    return bounded(f.origin) && unit(f.forward) && unit(f.right) && unit(f.up) &&
        orthogonal(f.forward, f.right) && orthogonal(f.forward, f.up) && orthogonal(f.right, f.up) &&
        dot(f.forward, cross(f.right, f.up)) > 0.99 &&
        f.left >= -20 && f.right_edge <= 20 && f.right_edge-f.left >= 0.001 &&
        f.bottom >= -20 && f.top <= 20 && f.top-f.bottom >= 0.001 &&
        f.near_cm > 0 && f.near_cm <= 1000;
}

inline bool valid(const Pair& p, uint64_t now) noexcept {
    const auto separation = sub(p.eyes[0].origin, p.eyes[1].origin);
    const auto separation2 = dot(separation, separation);
    return p.stamp.cut.valid() && p.stamp.family && fresh(p.time_ns, now) &&
        valid(p.authored) && valid(p.eyes[0]) && valid(p.eyes[1]) &&
        separation2 >= 0.0001 && separation2 <= 10'000 &&
        unit(p.dolly_axis) && unit(p.lift_axis) && unit(p.side_axis) &&
        orthogonal(p.dolly_axis, p.lift_axis) && orthogonal(p.dolly_axis, p.side_axis) &&
        orthogonal(p.lift_axis, p.side_axis) && std::abs(p.floor_z) <= 1e7 &&
        p.baseline.dolly >= 0 && p.baseline.dolly <= 100'000 &&
        p.baseline.lift >= 0 && p.baseline.lift <= 100'000 && p.baseline.side == 0;
}

inline bool roles_match(const Binding& b) noexcept {
    if (b.count == 0 || b.count > b.players.size()) { return false; }
    for (size_t i = 0; i < b.count; ++i) {
        const auto& p = b.players[i];
        if (!p.actor || !p.model || (p.region != Region::whole_body && p.region != Region::head_torso)) { return false; }
    }
    if (b.shot == Shot::walk_up) { return b.count == 1 && b.players[0].role == Role::batter; }
    if (b.shot != Shot::interview) { return false; }
    const auto interview_role = [](Role r) { return r == Role::interviewer || r == Role::interviewee; };
    return interview_role(b.players[0].role) && (b.count == 1 ||
        (interview_role(b.players[1].role) && b.players[0].role != b.players[1].role &&
            b.players[0].actor != b.players[1].actor && b.players[0].model != b.players[1].model));
}

inline std::optional<Corners> corners(const Bounds& b, const players::Matrix& m) noexcept {
    if (!players::player_bounds(b, m)) { return {}; }
    const Vec a{m[0], m[1], m[2]}, y{m[4], m[5], m[6]}, z{m[8], m[9], m[10]};
    if (std::abs(dot(a, cross(y, z))) < 0.01*std::sqrt(dot(a,a)*dot(y,y)*dot(z,z))) { return {}; }
    Corners out{};
    for (size_t i = 0; i < out.size(); ++i) {
        const Vec v{b[(i & 1) ? 3 : 0], b[(i & 2) ? 4 : 1], b[(i & 4) ? 5 : 2]};
        Vec world{};
        for (size_t j = 0; j < 3; ++j) {
            world[j] = 10.0*(m[12+j]+v[0]*m[j]+v[1]*m[4+j]+v[2]*m[8+j]);
        }
        out[i] = {world[0], world[2], world[1]};
        if (!bounded(out[i], 1.01e7)) { return {}; }
    }
    return out;
}

inline std::optional<Corners> required(const Participant& p, const Corners& full) noexcept {
    if (p.region == Region::whole_body) { return full; }
    for (size_t i = 0; i < 3; ++i) {
        if (!(p.head_torso[i] >= p.full[i] && p.head_torso[i+3] <= p.full[i+3])) { return {}; }
    }
    return corners(p.head_torso, p.transform);
}

inline Vec origin(const Pair& p, const Vec& base, const Offsets& o) noexcept {
    Vec out{};
    for (size_t i = 0; i < 3; ++i) {
        out[i] = base[i]+p.dolly_axis[i]*o.dolly+p.lift_axis[i]*o.lift+p.side_axis[i]*o.side;
    }
    return out;
}

inline Rect project(const Frustum& f, const Vec& eye, const Corners& points) noexcept {
    Rect r{.left = std::numeric_limits<double>::infinity(), .right = -std::numeric_limits<double>::infinity(),
        .bottom = std::numeric_limits<double>::infinity(), .top = -std::numeric_limits<double>::infinity()};
    for (uint8_t i = 0; i < points.size(); ++i) {
        const auto v = sub(points[i], eye);
        const auto depth = dot(v, f.forward);
        if (depth <= f.near_cm) { return {.cropped = true, .near_clipped = true}; }
        const auto x = (dot(v, f.right)/depth-f.left)/(f.right_edge-f.left);
        const auto y = (dot(v, f.up)/depth-f.bottom)/(f.top-f.bottom);
        r.left = (std::min)(r.left, x); r.right = (std::max)(r.right, x);
        if (y < r.bottom) { r.bottom = y; r.bottom_corner = i; }
        if (y > r.top) { r.top = y; r.top_corner = i; }
    }
    constexpr double epsilon = 1e-6;
    r.projected = true;
    r.horizontal = r.left < -epsilon || r.right > 1+epsilon;
    r.cropped = r.horizontal || r.bottom < -epsilon || r.top > 1+epsilon;
    return r;
}

struct Point { double d{}, l{}; };

// At fixed heading/lens each projected edge and the near plane is linear in
// dolly/lift. Intersect the feasible half-planes, then find the nearest point.
class Window {
public:
    Window(double d, double l) noexcept : m_points{{{0, 0}, {d, 0}, {d, l}, {0, l}}} {}

    bool clip(double a, double b, double c) noexcept {
        size_t n{};
        const auto add = [&](Point p) {
            if (n == m_next.size()) { return false; }
            m_next[n++] = p;
            return true;
        };
        for (size_t i = 0; i < m_count; ++i) {
            const auto p = m_points[i], q = m_points[(i+1)%m_count];
            const auto v = a*p.d+b*p.l+c, w = a*q.d+b*q.l+c;
            if (v >= 0 && !add(p)) { m_count = 0; return false; }
            if ((v < 0) != (w < 0) && v != 0 && w != 0) {
                const auto t = v/(v-w);
                if (!add({p.d+t*(q.d-p.d), p.l+t*(q.l-p.l)})) { m_count = 0; return false; }
            }
        }
        if (n) { std::copy_n(m_next.begin(), n, m_points.begin()); }
        m_count = n;
        return n != 0;
    }

    Point nearest(double d, double l) const noexcept {
        auto min = std::numeric_limits<double>::infinity();
        Point result{};
        for (size_t i = 0; i < m_count; ++i) {
            const auto p = m_points[i], q = m_points[(i+1)%m_count];
            const auto dx = q.d-p.d, dy = q.l-p.l, length2 = dx*dx+dy*dy;
            const auto t = length2 > 0 ? std::clamp(((d-p.d)*dx+(l-p.l)*dy)/length2, 0.0, 1.0) : 0.0;
            const Point nearest{p.d+t*dx, p.l+t*dy};
            const auto dd = d-nearest.d, dl = l-nearest.l, distance2 = dd*dd+dl*dl;
            if (distance2 < min) { min = distance2; result = nearest; }
        }
        return result;
    }

private:
    // 2 eyes * (floor + 2 participants * (8 corners * 5 planes + 2 witnesses)) + 4 vertices.
    std::array<Point, 174> m_points, m_next;
    size_t m_count{4};
};

inline std::optional<Offsets> fit_window(const Pair& p, const std::array<Corners, 2>& pts,
    const std::array<Rect, 2>& authored, size_t count, double side, bool size_band, StereoRects& projected) noexcept {
    constexpr double margin = 0.03, headroom = 0.05, epsilon = 1e-6;
    Window window{p.baseline.dolly, p.baseline.lift};
    for (const auto& eye : p.eyes) {
        const auto base = origin(p, eye.origin, {0, 0, side});
        if (!window.clip(p.dolly_axis[2], p.lift_axis[2], base[2]-p.floor_z)) { return {}; }
        for (size_t i = 0; i < count; ++i) {
            const auto h = eye.right_edge-eye.left, v = eye.top-eye.bottom;
            const auto l = eye.left+h*margin, r = eye.right_edge-h*margin;
            const auto height = authored[i].top-authored[i].bottom, center = authored[i].bottom+height*0.5;
            auto lo = margin, hi = (std::min)(1.0-margin, authored[i].top+headroom);
            if (size_band) {
                lo = (std::max)(lo, center-height*0.625);
                hi = (std::min)(hi, center+height*0.625);
            }
            const auto clip = [&](const Vec& point, const Vec& n, double bias = 0.0) {
                return window.clip(-dot(n, p.dolly_axis), -dot(n, p.lift_axis), dot(n, sub(point, base))-bias);
            };
            const auto inward = [&](const Vec& axis, double slope, double sign) {
                Vec n{};
                for (size_t j = 0; j < 3; ++j) { n[j] = sign*(axis[j]-slope*eye.forward[j]); }
                return n;
            };
            const auto left = inward(eye.right, l, 1), right = inward(eye.right, r, -1);
            const auto bottom = inward(eye.up, eye.bottom+v*lo, 1), top = inward(eye.up, eye.bottom+v*hi, -1);
            for (const auto& point : pts[i]) {
                if (!clip(point, eye.forward, eye.near_cm+0.001) ||
                    !clip(point, left) || !clip(point, right) ||
                    !clip(point, bottom) || !clip(point, top)) { return {}; }
            }
            if (size_band) {
                const auto top_min = eye.bottom+v*(std::max)(center+height*0.375, authored[i].top-headroom);
                const auto bottom_max = eye.bottom+v*(center-height*0.375);
                if (!clip(pts[i][authored[i].top_corner], inward(eye.up, top_min, 1)) ||
                    !clip(pts[i][authored[i].bottom_corner], inward(eye.up, bottom_max, -1))) { return {}; }
            }
        }
    }
    const auto best = window.nearest(p.baseline.dolly, p.baseline.lift);
    const Offsets out{std::clamp(best.d, 0.0, p.baseline.dolly), std::clamp(best.l, 0.0, p.baseline.lift), side};
    StereoRects trial{};
    for (size_t eye = 0; eye < p.eyes.size(); ++eye) {
        const auto at = origin(p, p.eyes[eye].origin, out);
        if (at[2] < p.floor_z-epsilon) { return {}; }
        for (size_t i = 0; i < count; ++i) {
            const auto r = project(p.eyes[eye], at, pts[i]);
            const auto size = r.top-r.bottom, reference = authored[i].top-authored[i].bottom;
            if (!r.projected || r.left < margin-epsilon || r.right > 1-margin+epsilon ||
                r.bottom < margin-epsilon || r.top > 1-margin+epsilon ||
                std::abs(r.top-authored[i].top) > headroom+epsilon ||
                size < 0.75*reference-epsilon || size > 1.25*reference+epsilon) { return {}; }
            trial[eye][i] = r;
        }
    }
    projected = trial;
    return out;
}

inline std::optional<Offsets> fit(const Pair& p, const std::array<Corners, 2>& pts,
    const std::array<Rect, 2>& authored, size_t count, double side, StereoRects& projected) noexcept {
    if (const auto closest = fit_window(p, pts, authored, count, side, false, projected)) { return closest; }
    // If the nearest edge/floor solution violates authored size or headroom, try
    // a stricter convex band rather than searching arbitrary camera positions.
    return fit_window(p, pts, authored, count, side, true, projected);
}

inline bool clear(const Pair& p, const Corridor* c, uint64_t now, const Offsets& out,
    const std::array<Corners, 2>& full, size_t count) noexcept {
    if (!c || c->stamp != p.stamp || !fresh(c->time_ns, now) || !c->movers_excluded ||
        !bounded(c->min) || !bounded(c->max) || !(c->clearance_cm >= 5 && c->clearance_cm <= 1000)) { return false; }
    for (const auto& eye : p.eyes) {
        const auto from = origin(p, eye.origin, p.baseline);
        const auto unshifted = origin(p, eye.origin, {out.dolly, out.lift, 0});
        const auto to = origin(p, eye.origin, out);
        for (size_t j = 0; j < 3; ++j) {
            if ((std::min)({from[j], unshifted[j], to[j]})-c->clearance_cm < c->min[j] ||
                (std::max)({from[j], unshifted[j], to[j]})+c->clearance_cm > c->max[j]) { return false; }
        }
        // Reject even a conservative swept-box overlap with any participant.
        for (size_t i = 0; i < count; ++i) {
            bool separated{};
            for (size_t j = 0; j < 3; ++j) {
                auto min = full[i][0][j], max = min;
                for (const auto& point : full[i]) {
                    min = (std::min)(min, point[j]); max = (std::max)(max, point[j]);
                }
                separated |= (std::max)({from[j], unshifted[j], to[j]})+c->clearance_cm < min ||
                    (std::min)({from[j], unshifted[j], to[j]})-c->clearance_cm > max;
            }
            if (!separated) { return false; }
        }
    }
    return true;
}

} // namespace detail

inline Result evaluate(Mode mode, const Pair& pair, const Binding* binding,
    const Corridor* clearance, const Approvals& approvals, uint64_t now, SideLatch& latch) noexcept {
    using namespace detail;
    Result r{.output = pair.baseline, .candidate = pair.baseline};
    const auto& cut = pair.stamp.cut;
    const bool same_cut = latch.cut == cut;
    const bool advances = !latch.cut.valid() || (cut.edition == latch.cut.edition &&
        (cut.scene > latch.cut.scene || (cut.scene == latch.cut.scene && cut.stadium == latch.cut.stadium &&
            cut.cut > latch.cut.cut)));
    const bool ordered = (same_cut && pair.time_ns >= latch.last_time_ns) ||
        (advances && pair.time_ns > latch.last_time_ns);
    const bool valid_pair = ordered && valid(pair, now);
    const bool new_cut = valid_pair && !same_cut;
    const bool lateral_enabled = mode == Mode::correct && approvals.authorizes({0, 0, 5});
    const double previous_side = valid_pair && same_cut && latch.mode == mode &&
        latch.applied == lateral_enabled ? latch.side : 0;
    if (valid_pair) { latch.cut = cut; latch.last_time_ns = pair.time_ns; }
    latch.mode = mode;
    latch.side = 0;
    latch.applied = false;
    if (mode != Mode::observe && mode != Mode::correct) { return r; }
    if (!pair.eligible) { r.status = Status::unsupported; return r; }
    if (!valid_pair) { r.status = Status::no_pair; return r; }
    if (!binding || binding->stamp != pair.stamp || !fresh(binding->time_ns, now) || !roles_match(*binding)) {
        r.status = Status::no_binding; return r;
    }
    const auto count = binding->count;
    std::array<Corners, 2> full{}, pts{};
    bool cropped{}, horizontal{}, near{};
    for (size_t i = 0; i < count; ++i) {
        const auto& player = binding->players[i];
        const auto body = corners(player.full, player.transform);
        const auto region = body ? required(player, *body) : std::nullopt;
        if (!region) { r.status = Status::no_binding; return r; }
        full[i] = *body;
        pts[i] = *region;
        r.authored[i] = project(pair.authored, pair.authored.origin, pts[i]);
        if (r.authored[i].cropped || !(r.authored[i].top-r.authored[i].bottom >= 0.01)) {
            r.status = Status::authored_crop; return r;
        }
        for (size_t eye = 0; eye < pair.eyes.size(); ++eye) {
            const auto& f = pair.eyes[eye];
            const auto rect = project(f, origin(pair, f.origin, pair.baseline), pts[i]);
            cropped |= rect.cropped; horizontal |= rect.horizontal; near |= rect.near_clipped;
            r.current[eye][i] = rect;
        }
    }
    if (!cropped) { r.status = Status::already_visible; return r; }
    auto candidate = fit(pair, pts, r.authored, count, 0, r.proposed);
    if (!candidate && horizontal && !near) {
        const auto try_side = [&](double side) {
            auto fit_side = fit(pair, pts, r.authored, count, side, r.proposed);
            return fit_side && clear(pair, clearance, now, *fit_side, full, count) ? fit_side : std::nullopt;
        };
        if (previous_side != 0) {
            candidate = try_side(previous_side);
        } else if (new_cut && pair.cut_entry) {
            if (clearance && clearance->stamp == pair.stamp && fresh(clearance->time_ns, now) && clearance->movers_excluded) {
                for (double size = 5; size <= 20 && !candidate; size += 5) {
                    candidate = try_side(size);
                    if (!candidate) { candidate = try_side(-size); }
                }
            }
        }
        if (!candidate) { r.status = Status::no_clearance; r.proposed = {}; return r; }
    }
    if (!candidate) { r.status = Status::no_fit; return r; }
    r.candidate = *candidate;
    const bool authorized = mode == Mode::correct && approvals.authorizes(*candidate);
    latch.side = candidate->side;
    latch.applied = authorized && candidate->side != 0;
    if (authorized) { r.output = *candidate; }
    r.status = authorized ? Status::repair : Status::would_repair;
    return r;
}

} // namespace uevr::prospi::subject
