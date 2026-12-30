#pragma once

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <openvr.h>

namespace uevr::openvr_pose {

inline bool valid_matrix(const vr::HmdMatrix34_t& pose) noexcept {
    for (unsigned i = 0; i < 3; ++i) {
        float length{};
        for (unsigned j = 0; j < 4; ++j) {
            const auto value = pose.m[i][j];
            if (!std::isfinite(value)) { return false; }
            if (j < 3) { length += value * value; }
        }
        if (std::abs(length - 1.0f) > 0.02f || std::abs(pose.m[i][3]) > 10000.0f) { return false; }
        for (unsigned other = 0; other < i; ++other) {
            float dot{};
            for (unsigned j = 0; j < 3; ++j) { dot += pose.m[i][j] * pose.m[other][j]; }
            if (std::abs(dot) > 0.02f) { return false; }
        }
    }
    const auto& m = pose.m;
    const auto determinant = m[0][0] * (m[1][1] * m[2][2] - m[1][2] * m[2][1]) -
        m[0][1] * (m[1][0] * m[2][2] - m[1][2] * m[2][0]) +
        m[0][2] * (m[1][0] * m[2][1] - m[1][1] * m[2][0]);
    return determinant > 0.98f && determinant < 1.02f;
}

struct Stamp {
    uint32_t frame{};
    uint64_t epoch{};
    bool operator==(const Stamp&) const = default;
};

template <size_t N>
struct Tags {
    static_assert(N > 1);
    std::array<Stamp, N> slots{};
    uint64_t epoch{1};

    void reset() noexcept {
        slots = {};
        if (++epoch == 0) { epoch = 1; }
    }
    void publish(uint32_t frame, bool valid) noexcept {
        slots[frame % N] = valid && frame ? Stamp{frame, epoch} : Stamp{};
    }
    bool contains(uint32_t frame) const noexcept {
        return frame && slots[frame % N] == Stamp{frame, epoch};
    }
    void clone(uint32_t from, uint32_t to) noexcept { publish(to, contains(from)); }
};

struct Snapshot {
    vr::HmdMatrix34_t matrix{};
    uint64_t runtime{}, epoch{};
    uint32_t frame{};
    bool valid() const noexcept { return runtime && epoch && frame && valid_matrix(matrix); }
};

struct StereoSnapshot {
    Snapshot pose{};
    std::array<vr::VRTextureBounds_t, 2> bounds{};
    std::array<std::array<float, 4>, 2> lens{};
    uint32_t width{}, height{};

    bool valid() const noexcept {
        if (!pose.valid() || !width || !height) { return false; }
        for (size_t i = 0; i < 2; ++i) {
            const auto& b = bounds[i];
            if (!(b.uMin >= 0 && b.uMax <= 1 && b.uMin < b.uMax &&
                  b.vMin >= 0 && b.vMax <= 1 && b.vMin < b.vMax)) { return false; }
            for (float value : lens[i]) { if (!std::isfinite(value)) { return false; } }
            if (!(lens[i][0] > 0 && lens[i][1] > 0)) { return false; }
        }
        return true;
    }
    bool same_optics(const StereoSnapshot& other) const noexcept {
        if (width != other.width || height != other.height || lens != other.lens) { return false; }
        for (size_t i = 0; i < 2; ++i) {
            const auto& a = bounds[i]; const auto& b = other.bounds[i];
            if (a.uMin != b.uMin || a.uMax != b.uMax || a.vMin != b.vMin || a.vMax != b.vMax) { return false; }
        }
        return true;
    }
};

} // namespace uevr::openvr_pose
