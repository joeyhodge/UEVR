#pragma once

#include <utility>

#include "UE58NativeFix.hpp"
#include "UE59NativeContracts.hpp"

namespace uevr::ue59_native {

namespace contract {
inline constexpr size_t development_renderer_offset = 0x30;

// CL-61469031 keeps the same renderer body apart from these diagnostic line numbers.
inline constexpr auto final_development_renderer_code = [] {
    auto code = development_renderer_code;
    constexpr std::array<std::pair<size_t, uint16_t>, 8> line_numbers{{
        {0x5b, 0x150c}, {0x97, 0x150d}, {0xe1, 0x1510}, {0x118, 0x18d},
        {0x15e, 0x1511}, {0x1b6, 0x18d}, {0x20b, 0x18d}, {0x3e7, 0x18d},
    }};
    for (const auto& [offset, line] : line_numbers) {
        code[offset - development_renderer_offset] = static_cast<uint8_t>(line);
        code[offset - development_renderer_offset + 1] = static_cast<uint8_t>(line >> 8);
    }
    return code;
}();

inline constexpr size_t development_destroy_tail_jump = 0x113;
inline constexpr std::array<size_t, 6> development_destroy_free_calls{0x9f, 0xb0, 0xc1, 0xe4, 0xf2, 0x100};
static_assert(development_destroy_tail_jump + 5 <= development_family_destroy_code.size() &&
    development_family_destroy_code[development_destroy_tail_jump] == 0xe9 &&
    development_family_destroy_mask[development_destroy_tail_jump] == 0xff);
static_assert([] {
    for (const auto call : development_destroy_free_calls) {
        if (call + 5 > development_family_destroy_code.size() || development_family_destroy_code[call] != 0xe8 ||
            development_family_destroy_mask[call] != 0xff) { return false; }
    }
    return true;
}());
} // namespace contract

// The family prefix/span ABI is unchanged. FSceneInterface's added virtuals
// move this call from 0x4d8 to 0x510; do not relax the UE5.8 contract.
inline constexpr std::array<uint8_t,24> renderer_frame_code{
    0x49,0x8b,0x07,0x44,0x38,0xa0,0xb7,0,0,0,0x74,0x0c,
    0x48,0x8b,0x06,0x48,0x8b,0xce,0xff,0x90,0x10,0x05,0,0
};
inline bool renderer_layout(const sdk::discovery::Memory& memory, uintptr_t renderer) {
    using namespace ue58_native::contract;
    const bool shipping = sdk::discovery::relative_address(renderer,0x1b4) &&
        ue58_native::matches(memory,renderer+0x2a,renderer_span_code,renderer_span_mask) &&
        ue58_native::matches(memory,renderer+0x19c,renderer_frame_code,renderer_frame_mask);
    if (shipping) { return true; }
    using namespace contract;
    if (!sdk::discovery::relative_address(renderer, development_renderer_offset + development_renderer_code.size())) {
        return false;
    }
    const auto body = renderer + development_renderer_offset;
    return ue58_native::matches(memory, body, development_renderer_code, development_renderer_mask) ||
        ue58_native::matches(memory, body, final_development_renderer_code, development_renderer_mask);
}

inline constexpr const char* development_copy_signature =
    "48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 57 41 56 41 57 48 83 EC 40 48 8D 71 08 45 33 FF 4C 89 3E";

inline bool development_destroy_matches(const sdk::discovery::Memory& memory, uintptr_t destroy,
    uintptr_t base, size_t image_size) {
    using namespace contract;
    std::array<uint8_t, development_family_destroy_code.size()> code{};
    if (!memory.executable || !memory.executable(memory.context, destroy, code.size()) ||
        !memory.load(destroy, code)) { return false; }

    bool relocated_tail{};
    for (size_t i = 0; i < code.size(); ++i) {
        if (((code[i] ^ development_family_destroy_code[i]) & development_family_destroy_mask[i]) == 0) { continue; }
        if (i <= development_destroy_tail_jump || i > development_destroy_tail_jump + sizeof(int32_t)) { return false; }
        relocated_tail = true;
    }
    if (!relocated_tail) { return true; }

    // The final build relocates the tail jump to FMemory::Free. Require it to
    // reach the same executable target as all six earlier Free calls.
    const auto target_of = [&](size_t offset) -> std::optional<uintptr_t> {
        int32_t displacement{};
        std::memcpy(&displacement, code.data() + offset + 1, sizeof(displacement));
        const auto next = sdk::discovery::relative_address(destroy, offset + 1 + sizeof(displacement));
        return next ? sdk::discovery::relative_address(*next, displacement) : std::nullopt;
    };
    const auto target = target_of(development_destroy_tail_jump);
    if (!target || *target < base || *target - base >= image_size ||
        (*target >= destroy && *target - destroy < code.size()) ||
        !memory.executable(memory.context, *target, 1)) { return false; }
    return std::all_of(development_destroy_free_calls.begin(), development_destroy_free_calls.end(),
        [&](auto offset) { return target_of(offset) == target; });
}

template<class FunctionSize>
std::optional<ue58_native::FamilyFunctions> family_functions(const sdk::discovery::Memory& memory,
    uintptr_t copy, uintptr_t base, size_t image_size, FunctionSize&& function_size) {
    if (const auto stock=ue58_native::family_functions(memory,copy,base,image_size,function_size)) { return stock; }
    using namespace contract;
    const auto contains=[&](uintptr_t p,size_t n) { return base>=0x10000 && p>=base && p-base<image_size && n<=image_size-(p-base); };
    if (!contains(copy,development_family_copy_code.size()) || function_size(copy)!=development_family_copy_code.size() ||
        !ue58_native::matches(memory,copy,development_family_copy_code,development_family_copy_mask)) { return {}; }
    int32_t displacement{};
    if (!memory.load(copy+0x25,displacement)) { return {}; }
    const auto table=sdk::discovery::relative_address(copy+0x29,displacement);
    uintptr_t deleting{};
    if (!table || !contains(*table,sizeof(deleting)) || !memory.load(*table,deleting) ||
        !contains(deleting,development_family_delete_code.size()) || function_size(deleting)!=development_family_delete_code.size() ||
        !ue58_native::matches(memory,deleting,development_family_delete_code,development_family_delete_mask) ||
        !memory.load(deleting+0x10,displacement)) { return {}; }
    const auto destroy=sdk::discovery::relative_address(deleting+0x14,displacement);
    if (!destroy || !contains(*destroy,development_family_destroy_code.size()) || function_size(*destroy)!=development_family_destroy_code.size() ||
        !development_destroy_matches(memory, *destroy, base, image_size) ||
        !memory.load(*destroy+9,displacement) || sdk::discovery::relative_address(*destroy+0xd,displacement)!=table) { return {}; }
    return ue58_native::FamilyFunctions{copy,*destroy,*table,true};
}

class FamilyClone {
public:
    bool initialize(const sdk::discovery::Memory& memory,uintptr_t source,uintptr_t vtable,
        const ue58_native::FamilyFunctions& functions,const char*& reason) {
        if (m_stock || m_wide || m_glory) { reason="family transaction was already initialized"; return false; }
        if (functions.glory_layout) {
            if (functions.development_layout) { reason="ambiguous family layout"; return false; }
            return m_glory.emplace().initialize(memory,source,vtable,functions,reason);
        }
        if (functions.development_layout) {
            return m_wide.emplace().initialize(memory,source,vtable,functions,reason);
        }
        return m_stock.emplace().initialize(memory,source,vtable,functions,reason);
    }
    uintptr_t address() { return m_stock ? m_stock->address() : m_wide ? m_wide->address() : m_glory ? m_glory->address() : 0; }
    bool original_render_safe() const {
        if (m_glory) { return m_glory->original_render_safe(); }
        return m_stock ? m_stock->original_render_safe() : !m_wide || m_wide->original_render_safe();
    }
    bool finish(const sdk::discovery::Memory& memory,uintptr_t source) {
        if (m_glory) { return m_glory->finish(memory,source); }
        return m_stock ? m_stock->finish(memory,source) : m_wide && m_wide->finish(memory,source);
    }
private:
    std::optional<ue58_native::FamilyClone> m_stock;
    std::optional<ue58_native::FamilyCloneStorage<0x1b8,0x178>> m_wide;
    std::optional<ue58_native::FamilyCloneStorage<0x1c0,0x180,0xd0,0xd6>> m_glory;
};
} // namespace uevr::ue59_native
