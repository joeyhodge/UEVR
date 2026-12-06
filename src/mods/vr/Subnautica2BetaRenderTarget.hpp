#pragma once

#include <array>
#include <cstdint>
#include <cstring>
#include <limits>
#include <optional>
#include <span>
#include <string_view>
#include <sdk/BoundedDiscovery.hpp>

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

inline bool shipping_target(std::wstring_view path, uint32_t version_ms, uint32_t version_ls) noexcept {
    return version_ms == 0x50007 && version_ls == 0x40000 && executable_name(path, L"subnautica2-win64-shipping.exe");
}

inline const ShippingRendererLayout* shipping_layout_for(std::wstring_view path, uint32_t version_ms, uint32_t version_ls,
    uint32_t image_size, uint32_t image_stamp) noexcept
{
    if (!shipping_target(path, version_ms, version_ls)) { return nullptr; }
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

struct ShippingCodeImage {
    uintptr_t base{};
    size_t size{};

    bool contains(uintptr_t address, size_t extent) const noexcept {
        return base >= 0x10000 && size <= (std::numeric_limits<uintptr_t>::max)() - base &&
            address >= base && address - base < size && extent != 0 && extent <= size - (address - base);
    }

    template<size_t N>
    bool matches(const sdk::discovery::Memory& memory, uintptr_t entry, size_t offset,
        const std::array<uint8_t, N>& bytes) const {
        if (offset > (std::numeric_limits<size_t>::max)() - N || !contains(entry, offset + N)) { return false; }
        const auto address = entry + offset;
        std::array<uint8_t, N> actual{};
        return memory.executable && memory.executable(memory.context, address, N) &&
            memory.load(address, actual) && actual == bytes;
    }

    std::optional<uintptr_t> direct_call(const sdk::discovery::Memory& memory, uintptr_t call) const {
        std::array<uint8_t, 5> bytes{};
        if (!contains(call, bytes.size()) || !memory.executable || !memory.executable(memory.context, call, bytes.size()) ||
            !memory.load(call, bytes) || bytes[0] != 0xe8) { return {}; }
        int32_t displacement{};
        std::memcpy(&displacement, bytes.data() + 1, sizeof(displacement));
        const auto target = sdk::discovery::relative_address(call + bytes.size(), displacement);
        return target && contains(*target, 1) ? target : std::nullopt;
    }
};

// Function-relative witnesses shared by CL-137997 and CL-141370. Use only
// addresses selected by the existing hooks, never search for another match.
inline constexpr std::array<uint8_t, 21> shipping_primary_index_use{
    0x84,0xc0,0x74,0x3c, 0x8b,0x83,0xd8,0x0d,0x00,0x00, 0x83,0xe8,0x01,
    0x89,0x83,0xd8,0x0d,0x00,0x00, 0x78,0x2b,
};
inline constexpr size_t shipping_renderer_array_offset = 0x2a;
inline constexpr std::array<uint8_t, 46> shipping_renderer_array_access{
    0x4d,0x8b,0x38, 0x45,0x33,0xed, 0x49,0x63,0x40,0x08, 0x49,0x8b,0xf8, 0x4c,0x89,0x45,0x80,
    0x48,0x8b,0xda, 0x48,0x89,0x54,0x24,0x60, 0x4c,0x89,0x6c,0x24,0x50, 0x4d,0x8d,0x34,0xc7,
    0x49,0x8b,0x07, 0x4c,0x89,0x74,0x24,0x70, 0x48,0x8b,0x48,0x40,
};

inline bool shipping_relocated_linked_view_layout(const ShippingCodeImage& image, const sdk::discovery::Memory& memory,
    uintptr_t constructor, uintptr_t renderer, size_t renderer_stolen_size) {
    constexpr auto secondary_call_offset = shipping_primary_store_offset + shipping_primary_store.size();
    if (renderer_stolen_size == 0 || renderer_stolen_size > shipping_renderer_array_offset ||
        !image.matches(memory, renderer, shipping_renderer_array_offset, shipping_renderer_array_access) ||
        !image.matches(memory, constructor, shipping_rect_store_offset, shipping_rect_store) ||
        !image.matches(memory, constructor, shipping_pass_store_offset, shipping_pass_store) ||
        !image.matches(memory, constructor, shipping_primary_store_offset, shipping_primary_store) ||
        !image.matches(memory, constructor, secondary_call_offset + 5, shipping_primary_index_use)) { return false; }
    const auto secondary = image.direct_call(memory, constructor + secondary_call_offset);
    return secondary && image.matches(memory, *secondary, 0, shipping_secondary_predicate);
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

inline constexpr std::array<uint8_t, 31> shipping_finalize_entry{
    0x48,0x8b,0xc4, 0x55, 0x56, 0x41,0x55, 0x41,0x56, 0x48,0x8b,0xec, 0x48,0x83,0xec,0x78,
    0x45,0x33,0xed, 0x4c,0x8b,0xf2, 0x4c,0x89,0x2a, 0x48,0x8b,0xf1, 0x4c,0x39,0x29,
};
inline constexpr std::array<uint8_t, 10> shipping_finalize_store{
    0x49,0x8b,0x0e, 0x48,0x8b,0x45,0xa8, 0x49,0x89,0x06,
};
inline constexpr std::array<uint8_t, 24> shipping_finalize_transfer{
    0x48,0x8b,0x4c,0x24,0x78, 0x48,0x8b,0x44,0x24,0x70, 0x48,0x89,0x44,0x24,0x78,
    0x48,0xc7,0x44,0x24,0x70,0x00,0x00,0x00,0x00,
};

inline bool shipping_relocated_finalize_layout(const ShippingCodeImage& image, const sdk::discovery::Memory& memory,
    uintptr_t call, uintptr_t finalize, const FinalizeOutput& output) {
    // Require both the callee's result write and the caller's ownership transfer.
    return output.initializer == StackCell{NDR_RBP, -0x40} && output.output == StackCell{NDR_RSP, 0x70} &&
        image.direct_call(memory, call) == finalize &&
        image.matches(memory, finalize, 0, shipping_finalize_entry) &&
        image.matches(memory, finalize, 0x8d, shipping_finalize_store) &&
        image.matches(memory, call, 0x54, shipping_finalize_transfer);
}

inline constexpr size_t shipping_native_getter_slot = 5;
inline constexpr std::array<uint8_t, 29> shipping_native_getter_direct{
    0x40,0x53, 0x48,0x83,0xec,0x20, 0x48,0x8b,0x81,0xd0,0x00,0x00,0x00, 0x33,0xdb,
    0x48,0x85,0xc0, 0x74,0x09, 0x48,0x8b,0x58,0x20, 0x48,0x85,0xdb, 0x75,0x21,
};
inline constexpr std::array<uint8_t, 9> shipping_native_getter_return{
    0x48,0x8b,0xc3, 0x48,0x83,0xc4,0x20, 0x5b,0xc3,
};

inline std::optional<uintptr_t> shipping_relocated_native_resource(const ShippingCodeImage& image,
    const sdk::discovery::Memory& memory, uintptr_t texture) {
    // Inspect the initialized FD3D12Texture getter path without calling an engine virtual.
    constexpr auto slot_offset = shipping_native_getter_slot * sizeof(uintptr_t);
    constexpr uintptr_t max = (std::numeric_limits<uintptr_t>::max)();
    uintptr_t table{}, getter{}, wrapper{}, resource{};
    if (texture < 0x10000 || texture > max - 0xd0 || texture % alignof(void*) ||
        !memory.load(texture, table) || table % alignof(void*) || !image.contains(table, slot_offset + sizeof(uintptr_t)) ||
        !memory.load(table + slot_offset, getter) ||
        !image.matches(memory, getter, 0, shipping_native_getter_direct) ||
        !image.matches(memory, getter, 0x3e, shipping_native_getter_return) ||
        !memory.load(texture + 0xd0, wrapper) || wrapper < 0x10000 || wrapper > max - 0x20 || wrapper % alignof(void*) ||
        !memory.load(wrapper + 0x20, resource) || resource < 0x10000 || resource % alignof(void*)) {
        return {};
    }
    return resource;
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
