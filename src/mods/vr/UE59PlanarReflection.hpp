#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>

namespace uevr::ue59_planar {

struct SetupShape {
    std::string_view entry;
    uint16_t family_count;
    uint16_t stereo_store;
    uint16_t projection_0;
    uint16_t projection_1;
    uint16_t uv_stores;
    uint16_t texture_store;
    uint16_t sampler_store;
    uint16_t return_byte;
    uint8_t output_register;
};

// Win64 5.9.0 SetupPlanarReflectionUniformParameters. Both code shapes
// agree on the uniform ABI; neither relies on an image fingerprint or RVA.
inline constexpr std::array setup_shapes{
    SetupShape{
        "48 8B C4 48 89 58 20 55 56 57 41 54 41 55 41 56 41 57 48 8D 68 A8 "
        "48 81 EC 20 01 00 00 45 33 E4 0F 29 70 B8 4D 89 20 49 8B F0 4D 89 60 08 48 8B DA",
        0x21c, 0x4d4, 0x626, 0x663, 0x687, 0x7d3, 0x7de, 0x7f7, 6},
    SetupShape{
        "48 8B C4 55 53 56 57 41 56 41 57 48 8D 68 A1 48 81 EC E8 00 00 00 "
        "33 F6 0F 29 70 B8 49 89 30 49 8B F8 49 89 70 08 48 8B DA",
        0x1c8, 0x49b, 0x677, 0x6f7, 0x71b, 0x740, 0x74b, 0x761, 7},
};

template<size_t N>
constexpr bool matches(std::span<const uint8_t> code, size_t offset, const std::array<uint8_t, N>& bytes) {
    return offset <= code.size() && N <= code.size() - offset &&
        std::equal(bytes.begin(), bytes.end(), code.begin() + offset);
}

struct Uniforms {
    std::array<float, 4> plane{};
    std::byte other_parameters[0x80]{};
    std::array<std::array<float, 16>, 2> projection{};
    std::array<std::array<float, 4>, 2> uv{};
    std::array<float, 2> bounds{};
    uint32_t stereo{};
    uintptr_t texture{};
    uintptr_t sampler{};
};

static_assert(sizeof(Uniforms) == 0x150 && offsetof(Uniforms, projection) == 0x90 &&
    offsetof(Uniforms, uv) == 0x110 && offsetof(Uniforms, stereo) == 0x138 &&
    offsetof(Uniforms, texture) == 0x140 && offsetof(Uniforms, sampler) == 0x148);

constexpr bool setup_body_matches(std::span<const uint8_t> code, const SetupShape& shape) {
    const auto out = shape.output_register;
    if (out != 6 && out != 7) { return false; }
    const auto store = uint8_t(0x80 | out);
    const auto family = out == 6
        ? matches(code, shape.family_count, std::array<uint8_t, 10>{
            0x49, 0x8b, 0x4d, 0x08, 0x8b, 0x51, 0x10, 0x83, 0xfa, 0x01})
        : matches(code, shape.family_count, std::array<uint8_t, 27>{
            0x49, 0x8b, 0x4e, 0x08, 0x44, 0x0f, 0x28, 0xca, 0xf3, 0x0f, 0xe6, 0xc0, 0x8b, 0x51, 0x10,
            0xf2, 0x0f, 0x5e, 0xc8, 0xf2, 0x44, 0x0f, 0x5c, 0xc9, 0x83, 0xfa, 0x01});
    return family &&
        matches(code, shape.stereo_store, std::array<uint8_t, 6>{0x89, store, 0x38, 0x01, 0, 0}) &&
        matches(code, shape.projection_0, std::array<uint8_t, 7>{0x0f, 0x11, uint8_t(0x98 | out), 0x90, 0, 0, 0}) &&
        matches(code, shape.projection_1, std::array<uint8_t, 7>{0x0f, 0x11, uint8_t(0x98 | out), 0xd0, 0, 0, 0}) &&
        matches(code, shape.uv_stores, std::array<uint8_t, 16>{
            0xf3, 0x0f, 0x7f, store, 0x10, 0x01, 0, 0,
            0xf3, 0x0f, 0x7f, uint8_t(0x88 | out), 0x20, 0x01, 0, 0}) &&
        matches(code, shape.texture_store, std::array<uint8_t, 7>{0x48, 0x89, store, 0x40, 0x01, 0, 0}) &&
        matches(code, shape.sampler_store, std::array<uint8_t, 7>{0x48, 0x89, store, 0x48, 0x01, 0, 0}) &&
        matches(code, shape.return_byte, std::array<uint8_t, 1>{0xc3});
}

struct ViewPrefix {
    uintptr_t vtable{}, family{}, state{};
};

struct FamilyPrefix {
    uintptr_t vtable{}, views{};
    int32_t count{}, capacity{};
    std::byte other_fields[0x18]{};
    uintptr_t target{};
    uintptr_t reserved{};
    uintptr_t scene{};
};

static_assert(offsetof(ViewPrefix, family) == 8 && offsetof(ViewPrefix, state) == 0x10 &&
    offsetof(FamilyPrefix, count) == 0x10 && offsetof(FamilyPrefix, target) == 0x30 &&
    offsetof(FamilyPrefix, scene) == 0x40);

struct EyeFields {
    uint32_t pass{};
    int32_t logical_eye{}, primary_index{};
};

struct Owner {
    uintptr_t target{}, scene{}, right_state{};
    uint64_t generation{};
};

constexpr bool owns_split_right(const Owner& owner, uint64_t current_generation, uintptr_t view,
    const ViewPrefix& prefix, const FamilyPrefix& family, uintptr_t first_view, EyeFields eye) {
    return owner.generation != 0 && owner.generation == current_generation &&
        owner.target != 0 && family.target == owner.target && owner.scene != 0 && family.scene == owner.scene &&
        owner.right_state != 0 && prefix.state == owner.right_state &&
        view != 0 && prefix.family != 0 && family.views != 0 && family.count == 1 && family.capacity >= 1 &&
        first_view == view && eye.pass == 1 && eye.logical_eye == 1 && eye.primary_index == 0;
}

inline bool fill_missing_right_slot(Uniforms& out) {
    const auto finite = [](float value) { return std::isfinite(value); };
    const auto& uv = out.uv[0];
    if (out.stereo != 1 || !out.texture || !out.sampler ||
        !std::ranges::all_of(out.plane, finite) || (out.plane[0] == 0 && out.plane[1] == 0 && out.plane[2] == 0) ||
        !std::ranges::all_of(out.projection[0], finite) || out.projection[0][0] == 0 || out.projection[0][5] == 0 ||
        !std::ranges::all_of(uv, finite) || uv[0] <= 0 || uv[0] > 0.5f || uv[1] == 0 || std::abs(uv[1]) > 0.5f ||
        uv[2] <= 0 || uv[2] >= 1 || uv[3] <= 0 || uv[3] >= 1 ||
        !std::ranges::all_of(out.uv[1], [](float value) { return value == 0; })) { return false; }
    out.projection[1] = out.projection[0];
    out.uv[1] = uv;
    return true;
}

} // namespace uevr::ue59_planar
