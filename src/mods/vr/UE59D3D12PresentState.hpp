#pragma once

#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>

namespace uevr::ue59_present_state {

struct TextureLayout {
    size_t setter_slot;
    size_t getter_slot;
    uint8_t tracked_offset;
    uint32_t resource_offset;
    uint8_t texture_cast_slot_bytes;
};

// UE 5.9.0 emits different FRHI/FD3D12Texture prefixes with and without
// RHI validation. Neither the build name nor the engine version proves them.
inline constexpr std::array texture_layouts{
    TextureLayout{3, 7, 0x20, 0x190, 0x48},
    TextureLayout{1, 5, 0x18, 0xd0, 0x38},
};
inline constexpr size_t texture_slot_count = 8;
inline constexpr size_t native_resource_offset = 0x20; // FD3D12Resource -> ID3D12Resource
inline constexpr size_t getter_code_size = 0x47;
inline constexpr size_t end_rendering_code_limit = 0x800;

template<size_t N>
constexpr bool equals(std::span<const uint8_t> code, size_t at, const std::array<uint8_t, N>& bytes) noexcept {
    if (at > code.size() || N > code.size() - at) { return false; }
    for (size_t i = 0; i < N; ++i) {
        if (code[at + i] != bytes[i]) { return false; }
    }
    return true;
}

constexpr std::array<uint8_t, 4> u32_bytes(uint32_t value) noexcept {
    return {uint8_t(value), uint8_t(value >> 8), uint8_t(value >> 16), uint8_t(value >> 24)};
}

constexpr bool matches_texture_layout(const TextureLayout& layout, std::span<const uint8_t> setter,
    std::span<const uint8_t> getter) noexcept {
    // SetTrackedAccessFromContext stores the entire value. GetNativeResource
    // must read this texture's resource, with a separate null/reference arm.
    return equals(setter, 0, std::array<uint8_t, 5>{0x48, 0x89, 0x51, layout.tracked_offset, 0xc3}) &&
        equals(getter, 0, std::array<uint8_t, 9>{0x40, 0x53, 0x48, 0x83, 0xec, 0x20, 0x48, 0x8b, 0x81}) &&
        equals(getter, 9, u32_bytes(layout.resource_offset)) &&
        equals(getter, 13, std::array<uint8_t, 27>{
            0x33, 0xdb, 0x48, 0x85, 0xc0, 0x74, 0x09, 0x48, 0x8b, 0x58, native_resource_offset,
            0x48, 0x85, 0xdb, 0x75, 0x21, 0x48, 0x8b, 0x01, 0xff, 0x50, layout.texture_cast_slot_bytes,
            0x48, 0x85, 0xc0, 0x74, 0x16}) &&
        equals(getter, 40, std::array<uint8_t, 3>{0x48, 0x8b, 0x80}) &&
        equals(getter, 43, u32_bytes(layout.resource_offset)) &&
        equals(getter, 47, std::array<uint8_t, 24>{
            0x48, 0x85, 0xc0, 0x74, 0x0a, 0x48, 0x8b, 0x40, native_resource_offset,
            0x48, 0x83, 0xc4, 0x20, 0x5b, 0xc3, 0x48, 0x8b, 0xc3, 0x48, 0x83, 0xc4, 0x20, 0x5b, 0xc3});
}

struct TrackedAccess {
    uint32_t access{};
    uint8_t pipelines{};
};

static_assert(sizeof(TrackedAccess) == 8 && offsetof(TrackedAccess, pipelines) == 4);

constexpr bool tracked_present(TrackedAccess tracked) noexcept {
    return tracked.access == 2 && tracked.pipelines == 1; // ERHIAccess::Present, ERHIPipeline::Graphics
}

constexpr std::optional<uintptr_t> rip_target(uintptr_t next, std::span<const uint8_t, 4> rel) noexcept {
    uint32_t bits{};
    for (size_t i = 0; i < 4; ++i) { bits |= uint32_t{rel[i]} << (8 * i); }
    const auto displacement = int64_t{std::bit_cast<int32_t>(bits)};
    if (displacement < 0) {
        return uint64_t(-displacement) < next ? std::optional{next - uintptr_t(-displacement)} : std::nullopt;
    }
    return uintptr_t(displacement) <= UINTPTR_MAX - next ? std::optional{next + uintptr_t(displacement)} : std::nullopt;
}

constexpr bool matches_dxgi_present(std::span<const uint8_t> code) noexcept {
    // PresentInternal: load the owned swapchain, pass sync interval and flags,
    // invoke IDXGISwapChain::Present, then consume the HRESULT.
    return equals(code, 0, std::array<uint8_t, 20>{
        0x48, 0x8b, 0x8b, 0xb0, 0, 0, 0, 0x44, 0x8b, 0xc7, 0x8b, 0xd6, 0x48, 0x8b, 0x01, 0xff, 0x50, 0x40, 0x8b, 0xf8}) ||
        equals(code, 0, std::array<uint8_t, 20>{
        0x48, 0x8b, 0x8f, 0xa0, 0, 0, 0, 0x44, 0x8b, 0xc3, 0x8b, 0xd6, 0x48, 0x8b, 0x01, 0xff, 0x50, 0x40, 0x48, 0x8b});
}

constexpr std::optional<uintptr_t> present_checked_target(std::span<const uint8_t, 16> code, uintptr_t return_pc) noexcept {
    const bool passes_interval = equals(code, 0, std::array<uint8_t, 6>{0x8b, 0xd6, 0x48, 0x8b, 0xcf, 0xe8}) ||
        equals(code, 0, std::array<uint8_t, 6>{0x8b, 0xd6, 0x48, 0x8b, 0xcb, 0xe8});
    const bool checks_hresult = equals(code, 10, std::array<uint8_t, 5>{0x8b, 0xd8, 0x85, 0xc0, 0x78}) ||
        equals(code, 10, std::array<uint8_t, 5>{0x8b, 0xf8, 0x85, 0xc0, 0x78});
    return passes_interval && checks_hresult ? rip_target(return_pc, code.subspan<6, 4>()) : std::nullopt;
}

constexpr std::optional<uintptr_t> end_rendering_target(std::span<const uint8_t, 16> code, uintptr_t return_pc) noexcept {
    const bool development = equals(code, 0, std::array<uint8_t, 6>{0x8b, 0xd0, 0x48, 0x8b, 0xce, 0xe8}) &&
        equals(code, 10, std::array<uint8_t, 6>{0x41, 0xb5, 0x01, 0x48, 0x85, 0xdb});
    const bool shipping = equals(code, 0, std::array<uint8_t, 6>{0x8b, 0xd6, 0x48, 0x8b, 0xcf, 0xe8}) &&
        equals(code, 10, std::array<uint8_t, 6>{0x41, 0xb7, 0x01, 0x4d, 0x85, 0xed});
    return development || shipping ? rip_target(return_pc, code.subspan<6, 4>()) : std::nullopt;
}

struct SyncGate {
    uintptr_t submission_thread_flag{};
    uintptr_t schedule_present{};
    uintptr_t skip_sync{};
};

struct UnwindRecord {
    uint32_t begin{}, end{}, unwind{};
    bool operator==(const UnwindRecord&) const = default;
};

static_assert(sizeof(UnwindRecord) == 12);

template<class Lookup, class Read>
std::optional<uint32_t> function_root(uint32_t pc, Lookup lookup, Read read) {
    auto part = lookup(pc);
    if (!part || pc < part->begin || pc >= part->end) { return {}; }
    for (unsigned depth = 0; depth < 4; ++depth) {
        if (part->begin >= part->end || part->unwind == 0 || pc - part->begin >= end_rendering_code_limit) { return {}; }
        std::array<uint8_t, 4> header{};
        if (!read(part->unwind, header) || (header[0] & 7) != 1) { return {}; }
        if (((header[0] >> 3) & 4) == 0) { return part->begin; }

        // A branch can enter a sibling unwind range, not just the next one.
        // Require the chained parent to match its own image function record.
        const auto codes = (uint32_t{header[2]} + 1) & ~uint32_t{1};
        const auto offset = 4 + codes * 2;
        UnwindRecord parent{};
        if (part->unwind > UINT32_MAX - offset || !read(part->unwind + offset, parent) ||
            parent.end > part->begin || parent.begin >= parent.end || lookup(parent.begin) != parent) { return {}; }
        part = parent;
    }
    return {};
}

constexpr std::optional<SyncGate> sync_gate(std::span<const uint8_t> prefix, uintptr_t begin) noexcept {
    if (begin == 0 || prefix.size() > end_rendering_code_limit || prefix.size() > UINTPTR_MAX - begin ||
        begin > UINTPTR_MAX - end_rendering_code_limit) { return {}; }
    std::optional<SyncGate> found;
    for (size_t i = 0; i + 36 < prefix.size(); ++i) {
        // CMP against the submission flag; JE over SchedulePresent and the
        // unconditional skip of the synchronous arm. Here the prefix ends
        // at the actual return from PresentChecked on the current stack.
        const bool development = equals(prefix, i, std::array<uint8_t, 3>{0x44, 0x38, 0x2d}) &&
            equals(prefix, i + 9, std::array<uint8_t, 10>{0x4d, 0x8b, 0xc4, 0x49, 0x8b, 0xd7, 0x48, 0x8b, 0xce, 0xe8});
        const bool shipping = equals(prefix, i, std::array<uint8_t, 3>{0x40, 0x38, 0x35}) &&
            equals(prefix, i + 9, std::array<uint8_t, 10>{0x4c, 0x8b, 0xc3, 0x49, 0x8b, 0xd4, 0x48, 0x8b, 0xcf, 0xe8});
        if ((!development && !shipping) || prefix[i + 7] != 0x74 || prefix[i + 8] != 0x13 ||
            prefix[i + 23] != 0xe9 ||
            !equals(prefix, i + 28, std::array<uint8_t, 2>{0x8b, 0x0d}) ||
            !equals(prefix, i + 34, std::array<uint8_t, 2>{0x48, 0x89})) { continue; }
        const auto flag = rip_target(begin + i + 7, prefix.subspan(i + 3, 4).first<4>());
        const auto schedule = rip_target(begin + i + 23, prefix.subspan(i + 19, 4).first<4>());
        const auto skip = rip_target(begin + i + 28, prefix.subspan(i + 24, 4).first<4>());
        if (!flag || !schedule || !skip || *skip <= begin + prefix.size() ||
            *skip >= begin + end_rendering_code_limit ||
            (*schedule >= begin && *schedule < begin + end_rendering_code_limit)) { continue; }
        if (found) { return {}; }
        found = SyncGate{*flag, *schedule, *skip};
    }
    return found;
}

inline thread_local uintptr_t present_caller{};

struct PresentCallScope {
    explicit PresentCallScope(uintptr_t caller) noexcept : previous{present_caller} { present_caller = caller; }
    ~PresentCallScope() { present_caller = previous; }
    PresentCallScope(const PresentCallScope&) = delete;
    PresentCallScope& operator=(const PresentCallScope&) = delete;

private:
    const uintptr_t previous;
};

}
