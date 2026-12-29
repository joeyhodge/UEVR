#pragma once
#include "FrameClock.hpp"
#include <algorithm>
#include <cstdint>
#include <cmath>
#include <cstring>
#include <type_traits>
#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

namespace uevr::vkprobe {
// The simulator can be several refresh intervals ahead of the game's
// translation thread. Only predict on a real intervening refresh boundary;
// never re-timestamp an old pose or extend the acceptance window.
constexpr uint64_t pair_wait_ms(bool starting) noexcept { return starting ? 250 : 150; }
constexpr bool fresh_pose(uint64_t tick, uint64_t now) noexcept {
    return FrameClock::within(tick,now,pair_wait_ms(false));
}

constexpr int64_t refresh_prediction(int64_t base, int64_t period, uint64_t elapsed_ms, bool starting = false) noexcept {
    if (base <= 0 || period <= 0 || elapsed_ms >= pair_wait_ms(starting)) return 0;
    const int64_t elapsed = int64_t(elapsed_ms) * 1000000;
    const auto offset = elapsed - elapsed % period;
    return offset && base <= INT64_MAX - offset ? base + offset : 0;
}

struct EyeSample {
    float x{}, y{}, z{};
    float qx{}, qy{}, qz{}, qw{};
    float left{}, right{}, up{}, down{};
};
struct TrackingSample {
    uint64_t sequence{}, tick{};
    int64_t predicted{};
    EyeSample eyes[2]{};
    float origin[3]{};

    bool valid() const noexcept {
        if (!sequence || !tick || predicted <= 0) return false;
        for (float v : origin) if (!(std::abs(v) <= 100)) return false;
        for (const auto& e : eyes) {
            const auto norm = e.qx*e.qx + e.qy*e.qy + e.qz*e.qz + e.qw*e.qw;
            if (!(std::abs(norm - 1.f) < .001f &&
                  std::abs(e.x - origin[0]) < 5 && std::abs(e.y - origin[1]) < 5 && std::abs(e.z - origin[2]) < 5 &&
                  e.left < -.01f && e.left > -1.55f && e.right > .01f && e.right < 1.55f &&
                  e.down < -.01f && e.down > -1.55f && e.up > .01f && e.up < 1.55f)) return false;
        }
        const auto dx = eyes[1].x - eyes[0].x, dy = eyes[1].y - eyes[0].y, dz = eyes[1].z - eyes[0].z;
        const auto distance = dx*dx + dy*dy + dz*dz;
        return distance >= .0009f && distance <= .0144f;
    }
};
struct TrackedPair {
    TrackingSample sample{};
    uint64_t frame{};
    double game_origin[2][3]{};
    double yaw{};
};
static_assert(std::is_trivially_copyable_v<TrackedPair>);

// Keep a bounded set of the exact XR views issued by this consumer. Render
// and game threads can be ahead or behind the current XR prediction.
struct PoseHistory {
    // A rejected image must not block fresh predictions. Cover a full
    // 150 ms validity window even when the consumer runs at 180 Hz.
    static constexpr unsigned capacity = 32;
    TrackingSample issued[capacity]{};
    uint64_t sequence{};
    TrackedPair last{};
    const TrackingSample& latest() const noexcept { return issued[sequence % capacity]; }
    void remember(const TrackingSample& s) noexcept {
        sequence = s.sequence;
        issued[sequence % capacity] = s;
    }
    bool accept(const TrackedPair& p, uint64_t now) noexcept {
        const auto& s = p.sample;
        const auto& sent = issued[s.sequence % capacity];
        if (p.frame <= last.frame || s.sequence < last.sample.sequence ||
            !s.valid() || !fresh_pose(s.tick, now) || s.sequence != sent.sequence ||
            s.tick != sent.tick || s.predicted != sent.predicted ||
            std::memcmp(s.eyes, sent.eyes, sizeof(s.eyes)) ||
            std::memcmp(s.origin, sent.origin, sizeof(s.origin)) || !std::isfinite(p.yaw)) return false;
        for (const auto& camera : p.game_origin)
            for (double v : camera) if (!std::isfinite(v)) return false;
        last = p;
        return true;
    }
};

struct Rotation { double pitch, yaw, roll; };
struct Location { double x, y, z; };
struct Projection { double m[4][4]; };

// Convert OpenXR right/up/back to Unreal forward/right/up exactly once.
// Input positions are already eye positions: never add fake stereo IPD.
inline bool transform_view(const TrackingSample& sample, unsigned i, double scale,
                           Rotation& r, Location& p) noexcept {
    if (i >= 2 || !sample.valid() || !(scale > 0 && scale <= 10000) ||
        !std::isfinite(r.yaw) || !std::isfinite(r.pitch) || !std::isfinite(r.roll) ||
        !std::isfinite(p.x) || !std::isfinite(p.y) || !std::isfinite(p.z)) return false;
    const auto& e = sample.eyes[i];
    const auto base = glm::angleAxis(glm::radians(r.yaw), glm::dvec3(0,0,1)) *
                      glm::angleAxis(glm::radians(-r.pitch), glm::dvec3(0,1,0)) *
                      glm::angleAxis(glm::radians(-r.roll), glm::dvec3(1,0,0));
    const auto q = glm::normalize(base * glm::dquat(e.qw, e.qz, -e.qx, -e.qy));
    const auto f = q * glm::dvec3(1,0,0);
    const auto right = q * glm::dvec3(0,1,0);
    const auto up = q * glm::dvec3(0,0,1);
    const auto flat = std::hypot(f.x, f.y);
    const auto delta = base * glm::dvec3(sample.origin[2]-e.z, e.x-sample.origin[0], e.y-sample.origin[1]);
    r.pitch = glm::degrees(std::atan2(f.z, flat));
    r.yaw = glm::degrees(flat > 1e-8 ? std::atan2(f.y, f.x) : std::atan2(-right.x, right.y));
    r.roll = flat > 1e-8 ? glm::degrees(std::atan2(-right.z, up.z)) : 0;
    p.x += delta.x * scale;
    p.y += delta.y * scale;
    p.z += delta.z * scale;
    return true;
}

// UE reversed-Z infinite projection. Keep UE's own near plane/depth terms.
inline bool project_view(const TrackingSample& sample, unsigned i, Projection& p) noexcept {
    if (i >= 2 || !sample.valid() || p.m[2][3] != 1 || p.m[3][3] != 0 ||
        p.m[2][2] != 0 || !(p.m[3][2] > 0 && p.m[3][2] < 100000)) return false;
    const auto& e = sample.eyes[i];
    const double l = std::tan(double(e.left)), r = std::tan(double(e.right));
    const double u = std::tan(double(e.up)), d = std::tan(double(e.down));
    p.m[0][0] = 2 / (r-l);
    p.m[1][1] = 2 / (u-d);
    p.m[2][0] = -(r+l) / (r-l);
    p.m[2][1] = -(u+d) / (u-d);
    return true;
}
} // namespace uevr::vkprobe
