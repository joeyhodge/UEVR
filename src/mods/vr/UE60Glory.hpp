#pragma once

#include <array>
#include <cstdint>
#include <cstring>
#include <limits>
#include <span>
#include <sdk/BoundedDiscovery.hpp>
#include <sdk/ObjectIdentity.hpp>

namespace uevr::ue60::glory {
// These offsets belong to independently reviewed images. In particular, the
// renderer, resource constructor, Slate and RHI do not share a relocation delta.
struct Slate {
    uintptr_t resource{}, getter{}, window{}, registration{}, texture_hash{};
    constexpr uintptr_t lookup() const noexcept { return registration + 0x252; }
};

struct Renderer {
    uintptr_t viewport_draw{}, view_constructor{}, renderer_table{}, renderer{}, renderer_return{};
    uintptr_t family_table{}, context_table{}, copy_family{}, destroy_family{}, base_destructor{};
    uintptr_t owned_inputs{}, copy_views{};
    std::array<uint64_t, 12> digests{};
};

struct Build {
    uint32_t stamp{};
    uintptr_t size{};
    Slate slate{};
    std::array<uint64_t, 3> slate_digests{};
    Renderer renderer{};
};

inline constexpr Build original{
    0xf7748022, 0xff8f000,
    {0x415badc, 0x6193690, 0x45af5b0, 0x45ac290, 0x1312360},
    {0xda5acc26f2296fe9ull, 0x1f482cf9191dd13full, 0x13462b3ad15d05c6ull},
    {0x377e590, 0x3ec6a20, 0xd5d5cb0, 0x5318300, 0x53182e4,
     0xd4fc280, 0xd4fc288, 0x3ed6790, 0x3ed6650, 0x3ee7590, 0x52fde40, 0x5242500,
     {0x17cc0abc6bd2c069ull, 0x4133d41ad5c939f4ull, 0xc9ba12e58e9a509cull, 0xcd9dba5fdf4174f8ull,
      0x2dff8c6537eefe6bull, 0xc49fdc6a5dea7c39ull, 0xce6f91df2dd88c0full, 0x96f9a401567a3e84ull,
      0xd4918ffc1a5d845full, 0x1d1e3a00d6227728ull, 0x57c6877e8dc6225full, 0xb913edd6b37b210full}}
};
inline constexpr Build december_update{
    0x3471855b, 0x10045000,
    {0x415bc7c, 0x6193e50, 0x45af7f0, 0x45ac4d0, 0x1312360},
    {0x9f431e630d82e35dull, 0x7023ea6cdab44850ull, 0x30eb3243e3136e91ull},
    {0x377e730, 0x3ec6bc0, 0xd66ace0, 0x5318970, 0x5318954,
     0xd591280, 0xd591288, 0x3ed6930, 0x3ed67f0, 0x3ee7730, 0x52fe4b0, 0x5242af0,
     {0x38dc88f8a3437d4cull, 0x189db9aefdde30d7ull, 0x7e6199ea78113c7eull, 0xc4317d90a0da8887ull,
      0x5dcb259b8731167dull, 0xc49fdc6a5dea7c39ull, 0xb8093418025e1161ull, 0xca34e0ea6ac23759ull,
      0xe68ff8ecff238ee2ull, 0x1d1e3a00d6227728ull, 0x691dad121d6edaaaull, 0xe915cb34ec9d1915ull}}
};

constexpr const Build* reviewed(uint32_t stamp) noexcept {
    if (stamp == original.stamp) { return &original; }
    if (stamp == december_update.stamp) { return &december_update; }
    return nullptr;
}

struct Runtime {
    uintptr_t base{}, size{};
    Slate slate{};
    const Build* build{}; // Relocated UI alone must never authorize private renderer calls.
    const Renderer& renderer() const noexcept {
        static constexpr Renderer empty{};
        return build ? build->renderer : empty;
    }
};

constexpr bool valid_range(uintptr_t base, uintptr_t size, uintptr_t offset, size_t length) noexcept {
    return base && length && size >= length && offset <= size - length &&
        base <= (std::numeric_limits<uintptr_t>::max)() - size;
}

constexpr uint64_t fingerprint(std::span<const uint8_t> bytes) noexcept {
    uint64_t value = 14695981039346656037ull;
    for (auto byte : bytes) { value = (value ^ byte) * 1099511628211ull; }
    return value;
}
template<size_t Size>
inline bool read_code(const sdk::discovery::Memory& memory, const Runtime& r, uintptr_t offset,
                      std::array<uint8_t, Size>& bytes) {
    static_assert(Size > 0 && Size <= 4096);
    return valid_range(r.base, r.size, offset, Size) && memory.executable &&
        memory.executable(memory.context, r.base + offset, Size) && memory.load(r.base + offset, bytes);
}

template<size_t Size>
inline bool code(const sdk::discovery::Memory& memory, const Runtime& r, uintptr_t offset, uint64_t expected) {
    std::array<uint8_t, Size> bytes{};
    return read_code(memory, r, offset, bytes) && fingerprint(bytes) == expected;
}

// For unknown 6.0.0 builds accept *only* unchanged instruction streams with
// relocated external operands. These are reviewed disp32 fields, not wildcards
// for opcodes, registers, object offsets, immediates or local control flow.
template<size_t Size, size_t Count>
inline bool relocated(const sdk::discovery::Memory& memory, const Runtime& r, uintptr_t offset,
                      const std::array<uint8_t, Size>& bytes, const uint16_t (&fields)[Count],
                      std::array<uintptr_t, Count>& targets, uint64_t expected) {
    static_assert(Size >= 5);
    if (!valid_range(r.base, r.size, offset, Size)) { return false; }
    auto normalized = bytes;
    for (size_t i = 0; i < Count; ++i) {
        const auto pos = fields[i];
        if (!pos || pos > Size - 4 || (i && pos < fields[i - 1] + 4)) { return false; }
        int32_t displacement{};
        std::memcpy(&displacement, bytes.data() + pos, 4);
        const auto target = sdk::discovery::relative_address(offset + pos + 4, displacement);
        if (!target || *target < 0x1000 || *target >= r.size) { return false; }
        if (bytes[pos - 1] == 0xe8 && (!memory.executable ||
            !memory.executable(memory.context, r.base + *target, 1))) { return false; }
        targets[i] = *target;
        std::memset(normalized.data() + pos, 0, 4);
    }
    return fingerprint(normalized) == expected;
}

template<size_t N>
inline bool literal(const sdk::discovery::Memory& memory, const Runtime& r,
                    uintptr_t offset, const char16_t (&expected)[N]) {
    char16_t actual[N]{};
    return valid_range(r.base, r.size, offset, sizeof(actual)) && memory.load(r.base + offset, actual) &&
        !std::memcmp(actual, expected, sizeof(actual));
}

inline bool resource_constructor(const sdk::discovery::Memory& memory, const Runtime& r, uintptr_t offset) {
    std::array<uint8_t, 0xf2> bytes{};
    std::array<uintptr_t, 4> targets{};
    if (!read_code(memory, r, offset, bytes) ||
        !relocated(memory, r, offset, bytes, {0x6, 0x6a, 0x74, 0x7f}, targets, 0xec5523474a1ae501ull) ||
        targets[2] != targets[1] + 0xd0 || targets[3] != targets[1] + 0x178) { return false; }
    for (size_t i = 1; i < targets.size(); ++i) {
        uintptr_t first{};
        if ((targets[i] & 7) || !valid_range(r.base, r.size, targets[i], sizeof(first)) ||
            !memory.load(r.base + targets[i], first) || first < r.base || first - r.base >= r.size ||
            !memory.executable(memory.context, first, 1)) { return false; }
    }
    return true;
}

// Check both calls, the entire R13 lookup/equality/pooled-miss path, and
// the called pointer hash. Never overwrite a scene or viewport field.
inline bool window_route(const sdk::discovery::Memory& memory, const Runtime& r, uintptr_t window, Slate& out) {
    std::array<uint8_t, 0x196> calls{};
    std::array<uint8_t, 0x366> registration{};
    std::array<uintptr_t, 5> c{};
    std::array<uintptr_t, 13> t{};
    uint8_t prefix{};
    if (!valid_range(r.base, r.size, window, 0x3a6) || !memory.load(r.base + window + 0x20f, prefix) ||
        prefix != 0x4c || !read_code(memory, r, window + 0x210, calls) ||
        !relocated(memory, r, window + 0x210, calls, {0x34, 0x8c, 0xbf, 0x101, 0x192}, c, 0x93d8e7b121e081f3ull) ||
        c[0] != c[4] || c[2] != c[3] || !read_code(memory, r, c[0], registration) ||
        !relocated(memory, r, c[0], registration, {0x88, 0x105, 0x159, 0x169, 0x19a, 0x1b4, 0x20e,
            0x231, 0x24b, 0x256, 0x30c, 0x327, 0x339}, t, 0xb6e7eec992114b56ull) ||
        !literal(memory, r, t[2], u"SlateOutputTexture-%d") || !literal(memory, r, t[11], u"External") ||
        !code<0x3a>(memory, r, t[9], 0x30e663042e4228a6ull) ||
        // The two pooled-miss callees must still bind the reviewed arguments.
        !code<28>(memory, r, t[10], 0xb05805c39bdebcf2ull) ||
        !code<31>(memory, r, t[12], 0x9c6659bb3a151199ull)) { return false; }
    if (r.build && (fingerprint(calls) != r.build->slate_digests[1] ||
                    fingerprint(registration) != r.build->slate_digests[2])) { return false; }
    out.window = window;
    out.registration = c[0];
    out.texture_hash = t[9];
    return true;
}

// A bounded startup-only search around each independent code region. No
// partial result on an ambiguous match, a missing page or a changed contract.
template<class Verify>
inline uintptr_t find_unique(const sdk::discovery::Memory& memory, const Runtime& r,
                             uintptr_t center, uint64_t anchor, Verify verify) {
    constexpr size_t radius = 0x40000;
    constexpr size_t chunk = 4096;
    if (center < radius || !valid_range(r.base, r.size, center - radius, 2 * radius + 7) ||
        !memory.read) { return 0; }
    std::array<uint8_t, chunk + 7> bytes{};
    uintptr_t result{};
    for (auto start = center - radius; start < center + radius; start += chunk) {
        if (!memory.read(memory.context, r.base + start, bytes.data(), bytes.size())) { return 0; }
        const auto* p = bytes.data();
        const auto* end = p + chunk;
        while (p < end) {
            p = static_cast<const uint8_t*>(std::memchr(p, static_cast<uint8_t>(anchor), end - p));
            if (!p) { break; }
            uint64_t value{};
            std::memcpy(&value, p, sizeof(value));
            const auto candidate = start + (p - bytes.data());
            if (value == anchor && verify(candidate)) {
                if (result) { return 0; }
                result = candidate;
            }
            ++p;
        }
    }
    return result;
}

inline bool layered_window(const sdk::discovery::Memory& memory, const Runtime& r, uintptr_t owner) {
    Slate found{};
    return r.base && owner == r.base + r.slate.window && window_route(memory, r, r.slate.window, found) &&
        found.registration == r.slate.registration && found.texture_hash == r.slate.texture_hash;
}

inline Runtime identify(const sdk::discovery::Memory& memory, uintptr_t base, uintptr_t size,
                        uint32_t major_minor, uint32_t build, uint32_t stamp) {
    if (major_minor != 0x60000 || build != 0 || stamp == 0 || (size & 0xfff) ||
        size < 0xf000000 || size > 0x11000000 || !valid_range(base, size, 0, size)) { return {}; }
    Runtime r{base, size, {}, reviewed(stamp)};
    constexpr uint64_t getter = 0xe15a380be49b9d20ull;
    if (r.build) {
        r.slate = r.build->slate;
        if (size != r.build->size ||
            !code<0xf2>(memory, r, r.slate.resource, r.build->slate_digests[0]) ||
            !code<0x4a>(memory, r, r.slate.getter, getter)) { return {}; }
        return r;
    }
    constexpr auto& anchor = december_update.slate;
    const auto resource_key = find_unique(memory, r, anchor.resource + 10, 0xffffffb848c78948ull,
        [&](uintptr_t at) { return resource_constructor(memory, r, at - 10); });
    if (!resource_key) { return {}; }
    r.slate.resource = resource_key - 10;
    r.slate.getter = find_unique(memory, r, anchor.getter, 0xd0818b4828ec8348ull,
        [&](uintptr_t at) { return code<0x4a>(memory, r, at, getter); });
    if (!r.slate.getter || !find_unique(memory, r, anchor.window + 0x210, 0x248c8d4830246489ull,
        [&](uintptr_t at) { return window_route(memory, r, at - 0x210, r.slate); })) { return {}; }
    return r;
}

// The UI-only fallback cannot reach this path. Keep all private renderer
// calls pinned to the exact image, vtables and pre-hook instruction digests.
inline bool linked_renderer(const sdk::discovery::Memory& memory, const Runtime& r) {
    if (!r.build || r.size != r.build->size || !valid_range(r.base, r.size, 0, r.size)) { return false; }
    const auto& p = r.renderer();
    const auto& h = p.digests;
    const auto points_to = [&](uintptr_t field, uintptr_t target) {
        uintptr_t function{};
        return valid_range(r.base, r.size, field, sizeof(function)) &&
            memory.load(r.base + field, function) && function == r.base + target;
    };
    // Draw owns views via the context destructor. Placement copies use the
    // base destructor. The singleton entry forwards an R8 array view.
    return points_to(p.family_table, p.base_destructor) && points_to(p.context_table, p.base_destructor + 0x30) &&
        points_to(p.renderer_table + 9 * 8, p.renderer - 0x50) &&
        points_to(p.renderer_table + 75 * 8, p.renderer) &&
        code<0x22>(memory, r, p.viewport_draw + 0x513, h[0]) &&
        code<0x30>(memory, r, p.viewport_draw + 0x1ea0, h[1]) &&
        code<0xb3>(memory, r, p.renderer - 0x50, h[2]) &&
        code<0x2ca>(memory, r, p.renderer + 0xae0, h[3]) &&
        code<0x6b8>(memory, r, p.view_constructor, h[4]) &&
        code<0x96>(memory, r, p.view_constructor + 0x17f5, h[5]) &&
        code<0x34b>(memory, r, p.destroy_family - 0x350, h[6]) &&
        code<0x13b>(memory, r, p.destroy_family, h[7]) &&
        code<0x478>(memory, r, p.copy_family, h[8]) &&
        code<0x1b>(memory, r, p.base_destructor, h[9]) &&
        code<0x4c9>(memory, r, p.owned_inputs, h[10]) &&
        code<0x6ac>(memory, r, p.copy_views, h[11]);
}

// FUObjectItem::Set/ClearRootFlags also notify the collector when membership
// changes. A raw flag write bypasses this even if the bit reads back correctly.
struct UIRootOps {
    uintptr_t objects{}, set{}, clear{};
};

inline UIRootOps reviewed_ui_roots(const sdk::discovery::Memory& memory, const Runtime& r) {
    const bool old = r.build == &original;
    if ((!old && r.build != &december_update) || r.size != r.build->size ||
        !valid_range(r.base, r.size, 0, r.size)) { return {}; }
    const uintptr_t set = old ? 0x173fb30 : 0x173fb00;
    const uintptr_t objects = old ? 0xf55b7c0 : 0xf6058c0;
    // Both complete bodies include their relative calls to the same dirty-root
    // routine. Its two GUObjectArray references differ between the builds.
    if (!code<0x7b>(memory, r, set, 0x6c5d5c93e78df173ull) ||
        !code<0x82>(memory, r, set + 0x80, 0x6972ada309bbfc5eull) ||
        !code<0x1b7>(memory, r, set - 0x1c0, old ? 0x3102c52b8650bc45ull : 0xc437dfc2df364e38ull)) {
        return {};
    }
    return {r.base + objects, r.base + set, r.base + set + 0x80};
}

inline constexpr uint32_t ui_root_flag = 1u << 30;

constexpr bool keep_warming_pair(bool verified_renderer, bool bootstrap_failed) noexcept {
    return verified_renderer && !bootstrap_failed;
}

inline bool can_change_ui_root(const sdk::object_liveness::Identity& owner,
    const sdk::object_liveness::Observation& current, int32_t native_index, bool acquire) {
    using namespace sdk::object_liveness;
    // The native routines read the index at UObject+0xc without masking it.
    return native_index >= 0 && native_index == owner.index && matches(owner, current.identity) &&
        owner.layout && owner.layout->packed_object && owner.layout->stride == 0x18 && owner.layout->valid() &&
        !rejected(Policy::ue60_garbage_unreachable, current.flags) && !(current.flags & (1u << 31)) &&
        bool(current.flags & ui_root_flag) != acquire;
}

inline bool viewport_family(const sdk::discovery::Memory& memory, const Runtime& r, uintptr_t address) {
    // Do not duplicate an auxiliary depth output or engine render requests.
    std::array<uint8_t, 0x1c0> bytes{};
    if (!r.base || !r.build || !address || !memory.load(address, bytes)) { return false; }
    const auto word = [&](size_t offset) {
        uintptr_t value{};
        std::memcpy(&value, bytes.data() + offset, sizeof(value));
        return value;
    };
    return word(0) == r.base + r.renderer().context_table && word(0x30) && !word(0x38) && !word(0x40) && !word(0x48) &&
        word(0x60) && !bytes[0xd0] && bytes[0xd6] == 1 && !bytes[0xd7] && !word(0x178) &&
        !word(0x188) && !word(0x190) && !word(0x198) && !word(0x1a0);
}

struct Window {
    uintptr_t graph{}, inputs{};
    bool accepts(uintptr_t candidate_graph, uintptr_t candidate_inputs, uintptr_t texture,
                 uintptr_t scene, uintptr_t output) const noexcept {
        return graph && graph == candidate_graph && inputs && inputs == candidate_inputs &&
            texture && texture == scene && texture == output;
    }
};
}
