#pragma once

#include <array>
#include <cstdint>
#include <cstring>
#include <limits>
#include <optional>
#include <span>
#include <string_view>
#include <bddisasm.h>

namespace uevr::subnautica2_beta {
inline bool executable_name(std::wstring_view path, std::wstring_view expected) noexcept {
    const auto slash = path.find_last_of(L"\\/");
    path = path.substr(slash == path.npos ? 0 : slash + 1);
    if (path.size() != expected.size()) { return false; }
    for (size_t i = 0; i != path.size(); ++i) {
        const auto ch = path[i] >= L'A' && path[i] <= L'Z' ? path[i] + (L'a' - L'A') : path[i];
        if (ch != expected[i]) { return false; }
    }
    return true;
}

inline bool target(std::wstring_view path, uint32_t version_ms) noexcept {
    return version_ms == 0x50007 && executable_name(path, L"subnautica2-win64-test.exe");
}

struct ShippingRendererLayout {
    uint32_t changelist;
    uint32_t image_size;
    uint32_t image_stamp;
    uintptr_t view_constructor_rva;
    uintptr_t secondary_predicate_rva;
};

// Both images share the Finalize output and linked-view ABI, not the Test Slate layout.
inline constexpr std::array shipping_layouts{
    ShippingRendererLayout{137997, 0xd52c000, 0xf7339778, 0x4211bd0, 0x4363230},
    ShippingRendererLayout{141370, 0xd559000, 0xf73574dc, 0x421cea0, 0x436e8b0},
};

constexpr bool shipping_image_size_candidate(size_t image_size) noexcept {
    for (const auto& layout : shipping_layouts) {
        if (layout.image_size == image_size) { return true; }
    }
    return false;
}

inline const ShippingRendererLayout* shipping_layout_for(std::wstring_view path, uint32_t version_ms, uint32_t version_ls,
    uint32_t image_size, uint32_t image_stamp) noexcept
{
    if (version_ms != 0x50007 || version_ls != 0x40000 || !executable_name(path, L"subnautica2-win64-shipping.exe")) {
        return nullptr;
    }
    for (const auto& layout : shipping_layouts) {
        if (layout.image_size == image_size && layout.image_stamp == image_stamp) { return &layout; }
    }
    return nullptr;
}

// The constructor moved between builds, but these internal offsets and stores did not.
// Check the body because the entry may already carry an inline hook.
inline constexpr uintptr_t shipping_constrained_rect = 0x380;
inline constexpr uintptr_t shipping_unconstrained_rect = 0x390;
inline constexpr uintptr_t shipping_rect_store_offset = 0x3b0;
inline constexpr uintptr_t shipping_pass_store_offset = 0x539;
inline constexpr uintptr_t shipping_primary_store_offset = 0x1525;
inline constexpr std::array<uint8_t, 56> shipping_rect_store{
    0x49,0x8b,0x86,0x48,0x01,0x00,0x00, 0x48,0x89,0x83,0x80,0x03,0x00,0x00,
    0x49,0x8b,0x86,0x50,0x01,0x00,0x00, 0x48,0x89,0x83,0x88,0x03,0x00,0x00,
    0x49,0x8b,0x86,0x20,0x01,0x00,0x00, 0x48,0x89,0x83,0x90,0x03,0x00,0x00,
    0x49,0x8b,0x86,0x28,0x01,0x00,0x00, 0x48,0x89,0x83,0x98,0x03,0x00,0x00,
};
inline constexpr std::array<uint8_t, 13> shipping_pass_store{
    0x41,0x8b,0x86,0xc0,0x01,0x00,0x00, 0x89,0x83,0xd0,0x0d,0x00,0x00,
};
inline constexpr std::array<uint8_t, 12> shipping_primary_store{
    0x8b,0x40,0x10, 0x48,0x8b,0xcb, 0x89,0x83,0xd8,0x0d,0x00,0x00,
};
inline constexpr std::array<uint8_t, 11> shipping_secondary_predicate{
    0x83,0xb9,0xd0,0x0d,0x00,0x00,0x02,0x0f,0x94,0xc0,0xc3,
};

template <typename Read>
bool shipping_linked_view_layout(const ShippingRendererLayout& layout, uintptr_t base, uintptr_t constructor, const Read& read) {
    const auto ctor_rva = layout.view_constructor_rva;
    if (!base || base > (std::numeric_limits<uintptr_t>::max)() - layout.image_size ||
        ctor_rva >= layout.image_size || constructor != base + ctor_rva) { return false; }
    const auto matches = [&](uintptr_t rva, const auto& expected) {
        if (rva >= layout.image_size || expected.size() > layout.image_size - rva) { return false; }
        auto actual = expected;
        return read(base + rva, actual) && actual == expected;
    };
    return matches(ctor_rva + shipping_rect_store_offset, shipping_rect_store) &&
        matches(ctor_rva + shipping_pass_store_offset, shipping_pass_store) &&
        matches(ctor_rva + shipping_primary_store_offset, shipping_primary_store) &&
        matches(layout.secondary_predicate_rva, shipping_secondary_predicate);
}

struct StackCell {
    uint32_t base{};
    int64_t displacement{};
    bool operator==(const StackCell&) const = default;
};
inline std::optional<uintptr_t> add_displacement(uintptr_t base, int64_t displacement) noexcept {
    if (displacement >= 0) {
        const auto distance = static_cast<uintptr_t>(displacement);
        if (distance > (std::numeric_limits<uintptr_t>::max)() - base) { return {}; }
        return base + distance;
    }
    const auto distance = static_cast<uintptr_t>(-(displacement + 1)) + 1;
    if (distance > base) { return {}; }
    return base - distance;
}
inline bool reg(const ND_OPERAND& operand, uint32_t number) noexcept {
    return operand.Type == ND_OP_REG && operand.Size == 8 &&
        operand.Info.Register.Type == ND_REG_GPR && operand.Info.Register.Reg == number;
}
inline std::optional<StackCell> stack_cell(const ND_OPERAND& operand) noexcept {
    if (operand.Type != ND_OP_MEM) { return {}; }
    const auto& memory = operand.Info.Memory;
    if (!memory.HasBase || memory.BaseSize != 8 || memory.HasIndex || memory.IsRipRel ||
        (memory.Base != NDR_RSP && memory.Base != NDR_RBP)) { return {}; }
    const auto displacement = memory.HasDisp ? static_cast<int64_t>(memory.Disp) : 0;
    if (displacement < -0x2000 || displacement > 0x2000) { return {}; }
    return StackCell{memory.Base, displacement};
}

struct FinalizeOutput {
    StackCell initializer, output;
    std::optional<uintptr_t> address(uintptr_t rsp, uintptr_t rbp) const noexcept {
        const auto resolve = [&](StackCell cell) -> std::optional<uintptr_t> {
            if (cell.base != NDR_RSP && cell.base != NDR_RBP) { return {}; }
            if (cell.displacement < -0x2000 || cell.displacement > 0x2000) { return {}; }
            const auto base = cell.base == NDR_RSP ? rsp : rbp;
            const auto value = add_displacement(base, cell.displacement);
            if (!base || !value || *value < 0x10000 || *value > 0x00007ffffffff000ull || *value % alignof(void*)) { return {}; }
            return value;
        };
        const auto init = resolve(initializer), out = resolve(output);
        if (!init || !out || (*out >= *init && *out < *init + 0x90)) { return {}; }
        return out;
    }
};

// Finalize's hidden result is distinct from the earlier initializer result.
// Accept only the bounded two-LEA stack setup; never infer ownership from RAX.
inline std::optional<FinalizeOutput> finalize_output(std::span<const uint8_t> code) {
    if (code.empty() || code.size() > 0x30) { return {}; }
    std::optional<StackCell> initializer, output;
    size_t offset{};
    while (offset < code.size()) {
        INSTRUX ix{};
        if (!ND_SUCCESS(NdDecodeEx(&ix, code.data() + offset, code.size() - offset, ND_CODE_64, ND_DATA_64)) ||
            !ix.Length || ix.Length > code.size() - offset) { return {}; }
        offset += ix.Length;
        if (ix.Instruction == ND_INS_NOP) { continue; }
        if (ix.Instruction != ND_INS_LEA || ix.OperandsCount < 2) { return {}; }
        const auto cell = stack_cell(ix.Operands[1]);
        if (!cell) { return {}; }
        if (reg(ix.Operands[0], NDR_RCX) && !initializer) { initializer = cell; }
        else if (reg(ix.Operands[0], NDR_RDX) && !output) { output = cell; }
        else { return {}; }
    }
    if (!initializer || !output || initializer == output) { return {}; }
    return FinalizeOutput{*initializer, *output};
}

inline bool scene_extent(uint64_t width, uint32_t height, uint32_t eye_width, uint32_t eye_height) noexcept {
    return eye_width && eye_width <= 16384 && eye_height && eye_height <= 16384 && height == eye_height &&
        (width == eye_width || width == uint64_t(eye_width) * 2);
}

inline bool rhi_shape(std::span<const uint8_t> bytes, uint32_t eye_width, uint32_t eye_height) noexcept {
    // PDB/source-matched UE5.7 FRHITexture::TextureDesc, before any virtual call.
    if (bytes.size() < 0x54) { return false; }
    uint64_t flags{};
    uint32_t width{}, height{};
    std::memcpy(&flags, bytes.data() + 0x20, sizeof(flags));
    std::memcpy(&width, bytes.data() + 0x44, sizeof(width));
    std::memcpy(&height, bytes.data() + 0x48, sizeof(height));
    constexpr uint64_t render_target = 1ull << 0;
    constexpr uint64_t depth_stencil = (1ull << 2) | (1ull << 27);
    return (flags & render_target) != 0 && (flags & depth_stencil) == 0 && bytes[0x50] == 1 && bytes[0x51] == 1 &&
        scene_extent(width, height, eye_width, eye_height);
}
}
