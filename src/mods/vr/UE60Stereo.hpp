#pragma once

#include <array>
#include <cstdint>
#include <cstring>
#include <optional>
#include <sdk/BoundedDiscovery.hpp>

namespace uevr::ue60 {
struct StockStereo {
    uintptr_t primary{}, manager{};
    uintptr_t initializer{};
    uint32_t member{}; // Zero for a standalone constructor, which has no GEngine assignment.
};

// A Win64 compiler can inline the complete constructor into InitializeHMDDevice.
// Require both vptr stores and publication of the same object's shared owner in
// one unwind range. Neither this match nor an interior address authorizes a call.
inline std::optional<StockStereo> inlined_stereo(const sdk::discovery::Memory& memory,
    uintptr_t begin, size_t length) noexcept {
    constexpr size_t tables = 0x148, publish = 0xb09;
    std::array<uint8_t, 21> setup{};
    std::array<uint8_t, 29> assign{};
    if (length < publish + assign.size() || begin < 0x10000 || begin > UINTPTR_MAX - length ||
        !memory.load(begin + tables, setup) || !memory.load(begin + publish, assign)) { return {}; }
    constexpr uint8_t lea[]{0x48,0x8d,0x05};
    constexpr uint8_t primary[]{0x48,0x89,0x07,0x48,0x8d,0x05};
    constexpr uint8_t secondary[]{0x48,0x89,0x47,0x08};
    constexpr uint8_t object[]{0x48,0x89,0xbe};
    constexpr uint8_t previous[]{0x48,0x8b,0xbe};
    constexpr uint8_t control[]{0x48,0x89,0xd9,0x48,0x39,0xfb,0x74,0x4f,0x48,0x89,0x9e};
    if (std::memcmp(setup.data(), lea, sizeof(lea)) ||
        std::memcmp(setup.data()+7, primary, sizeof(primary)) ||
        std::memcmp(setup.data()+17, secondary, sizeof(secondary)) ||
        std::memcmp(assign.data(), object, sizeof(object)) ||
        std::memcmp(assign.data()+7, previous, sizeof(previous)) ||
        std::memcmp(assign.data()+14, control, sizeof(control))) { return {}; }

    int32_t a{}, b{};
    uint32_t offset{}, old_control{}, new_control{};
    std::memcpy(&a, setup.data()+3, 4);
    std::memcpy(&b, setup.data()+13, 4);
    std::memcpy(&offset, assign.data()+3, 4);
    std::memcpy(&old_control, assign.data()+10, 4);
    std::memcpy(&new_control, assign.data()+25, 4);
    const auto first = sdk::discovery::relative_address(begin + tables + 7, a);
    const auto second = sdk::discovery::relative_address(begin + tables + 17, b);
    if (!first || !second || !*first || !*second || *first == *second || (*first | *second) % 8 ||
        offset < 0x100 || offset > 0x1ff0 || offset % 8 ||
        old_control != offset + 8 || new_control != old_control) { return {}; }
    return StockStereo{*first, *second, begin, offset};
}

inline std::optional<uintptr_t> live_stereo(const sdk::discovery::Memory& memory, uintptr_t engine,
    uintptr_t member, const StockStereo& expected) noexcept {
    if (engine < 0x10000 || engine > UINTPTR_MAX - 0x2000 || member < 0x100 || member > 0x1ff0 ||
        member % 8 || (expected.member && member != expected.member) ||
        !expected.primary || !expected.manager || expected.primary == expected.manager) { return {}; }
    using Pair = std::array<uintptr_t, 2>;
    Pair pair{}, tables{}, current{};
    uintptr_t owner{};
    if (!memory.load(engine + member, pair) || pair[0] < 0x10000 || pair[1] < 0x10000 ||
        (pair[0] | pair[1]) % 8 || pair[1] > UINTPTR_MAX - 16 ||
        !memory.load(pair[0], tables) || tables[0] != expected.primary || tables[1] != expected.manager ||
        !memory.load(pair[1] + 16, owner) || owner != pair[0] ||
        !memory.load(engine + member, current) || current != pair) { return {}; }
    return pair[0];
}

// Decode only the reviewed InitializeHMDDevice virtual, not a generic
// "emulatestereo" string reference (also present in the viewport client).
struct StereoRequest {
    uintptr_t entry{}, registration{}, variable{}, table{}, setter{}, data{};
    uint32_t flags{};
};

template<size_t N>
inline bool matches_stereo_bytes(const sdk::discovery::Memory& mem, uintptr_t p, const uint8_t (&expected)[N]) {
    std::array<uint8_t,N> bytes{};
    return mem.load(p, bytes) && !std::memcmp(bytes.data(), expected, N);
}

inline bool stereo_request_value(const sdk::discovery::Memory& mem, const StereoRequest& r, int32_t expected) {
    std::array<uintptr_t,2> current{};
    std::array<int32_t,2> values{};
    uintptr_t table{}, setter{};
    uint32_t flags{};
    return mem.load(r.registration + 8, current) && current[0] == r.variable && current[1] == r.data &&
        mem.load(r.variable, table) && table == r.table && mem.load(table + 22*8, setter) && setter == r.setter &&
        mem.load(r.variable + 0x18, flags) && flags == r.flags &&
        mem.load(r.data, values) && values[0] == expected && values[1] == expected;
}

inline std::optional<StereoRequest> stereo_request(const sdk::discovery::Memory& mem, uintptr_t entry,
    size_t length, const StockStereo& proof, uint32_t thread_id) {
    if (entry != proof.initializer) { return {}; }
    const auto bound = inlined_stereo(mem, entry, length);
    if (!bound || length < 0xef6 || !thread_id || !proof.member || bound->member != proof.member ||
        bound->primary != proof.primary || bound->manager != proof.manager) { return {}; }
    const auto rip = [&](size_t displacement, size_t next) -> uintptr_t {
        int32_t rel{};
        if (!mem.load(entry + displacement, rel)) { return 0; }
        return sdk::discovery::relative_address(entry + next, rel).value_or(0);
    };
    const auto at = [&](size_t offset, const auto& bytes) {
        return matches_stereo_bytes(mem, entry + offset, bytes);
    };
    // Both enabled branches reach the same stock allocation. The cold
    // registration, cached int reference and fallback getter must agree.
    constexpr uint8_t save_engine[]{0x48,0x89,0xce};
    constexpr uint8_t commandlet[]{0x80,0x3d};
    constexpr uint8_t param[]{0x48,0x8d,0x15};
    constexpr uint8_t option[]{0x84,0xc0,0x0f,0x85,0x8e,0,0,0,0x48,0x8b,0x3d};
    constexpr uint8_t tid[]{0x8b,0x1d};
    constexpr uint8_t branch[]{0x31,0xc9,0x8b,0x04,0x8f,0x85,0xc0,0x0f,0x84,0xd1,0,0,0,0xb9,0x30,0,0,0,0xe8};
    constexpr uint8_t load_variable[]{0x48,0x8b,0x0d};
    constexpr uint8_t getter[]{0x48,0x8b,0x01,0xff,0x90,0xc8,0,0,0,0x85,0xc0,0x0f,0x85,0x2f,0xff,0xff,0xff,0x48,0x83,0xbe};
    constexpr uint8_t check_result[]{0x48,0x83,0xbe};
    constexpr uint8_t result[]{0,0x0f,0x95,0xc0};
    constexpr uint8_t load_registration[]{0x48,0x8d,0x0d};
    constexpr uint8_t load_name[]{0x4c,0x8d,0x05};
    constexpr uint8_t read_only[]{0xba,4,0,0,0,0xe8};
    uint8_t is_commandlet{};
    uint32_t game_tid{}, device{}, xr{};
    if (!at(0x1b, save_engine) || !at(0x30, commandlet) || !mem.load(rip(0x32,0x37),is_commandlet) || is_commandlet ||
        !at(0x85,param) || !at(0x91,option) || !at(0x105,tid) || !mem.load(rip(0x107,0x10b),game_tid) ||
        game_tid != thread_id || !at(0x11a,branch) || !at(0x1e0,load_variable) || !at(0x1e7,getter) ||
        !mem.load(entry+0x1fb,xr) || xr != proof.member + 16 ||
        !at(0xb7b,check_result) || !mem.load(entry+0xb7e,device) || device != proof.member || !at(0xb82,result) ||
        !at(0xed6,load_registration) || !at(0xedd,load_name) || !at(0xeec,read_only)) { return {}; }

    constexpr char16_t name[] = u"r.EnableStereoEmulation";
    constexpr char16_t option_name[] = u"emulatestereo";
    char16_t actual[std::size(name)]{}, actual_option[std::size(option_name)]{};
    const auto registration = rip(0xed9,0xedd);
    if (!registration || registration % 8 || registration > UINTPTR_MAX-32 ||
        registration + 8 != rip(0x1e3,0x1e7) || registration + 16 != rip(0x9c,0xa0) ||
        !mem.load(rip(0xee0,0xee4),actual) || std::memcmp(name,actual,sizeof(name)) ||
        !mem.load(rip(0x88,0x8c),actual_option) || std::memcmp(option_name,actual_option,sizeof(option_name))) { return {}; }

    // Only the ordinary int variable is eligible. Reject proxy/alias objects,
    // delegated setters, non-default priorities and alternate name layouts.
    StereoRequest r{entry,registration};
    if (!mem.load(registration+8,r.variable) || !mem.load(registration+16,r.data) ||
        r.variable < 0x10000 || r.variable > UINTPTR_MAX-0x50 || r.variable%8 ||
        r.data != r.variable + 0x48 || !mem.load(r.variable,r.table) ||
        r.table < 0x10000 || r.table > UINTPTR_MAX-0x100 || r.table%8) { return {}; }
    uintptr_t flags{}, integer{}, ref{}, resolve{}, get{};
    if (!sdk::discovery::read_slot(mem,r.table,4,flags) || !sdk::discovery::read_slot(mem,r.table,9,integer) ||
        !sdk::discovery::read_slot(mem,r.table,13,ref) || !sdk::discovery::read_slot(mem,r.table,21,resolve) ||
        !sdk::discovery::read_slot(mem,r.table,22,r.setter) || !sdk::discovery::read_slot(mem,r.table,25,get)) { return {}; }
    constexpr uint8_t get_flags[]{0x8b,0x41,0x18,0xc3};
    constexpr uint8_t is_int[]{0xb0,1,0xc3};
    constexpr uint8_t data_ref[]{0x48,0x8d,0x41,0x48,0xc3};
    constexpr uint8_t context[]{0x48,0xc7,0x42,0x0c,0,0,0,0,0x41,0x8b,0,0x89,2,0x49,0x8b,0x40,8,0x48,0x89,0x42,4};
    constexpr uint8_t set_context[]{0x49,0x8b,0x40,0x0c,0x4d,0x8b,0x48,4,0x45,0x8b,0,0x48,0x89,0x44,0x24,0x20,0xe8};
    constexpr uint8_t store[]{0x89,0x46,0x48,0x8b,0x17,0x48,0x8b,6,0x48,0x8b,0x80,0x10,1,0,0};
    constexpr uint8_t read[]{0x8b,0x44,0x91,0x48,0x48,0x83,0xc4,0x28};
    if (!matches_stereo_bytes(mem,flags,get_flags) || !matches_stereo_bytes(mem,integer,is_int) ||
        !matches_stereo_bytes(mem,ref,data_ref) || !matches_stereo_bytes(mem,resolve+0x27,context) ||
        !matches_stereo_bytes(mem,r.setter+0x10,set_context) || !matches_stereo_bytes(mem,r.setter+0x40,store) ||
        !matches_stereo_bytes(mem,get+0x77,read)) { return {}; }
    r.flags = 4; // ECVF_ReadOnly, default priority only
    if (!stereo_request_value(mem,r,0)) { return {}; }
    return r;
}

// Windows game thread only. A read-only setting can still be set by the
// engine's typed C++ interface. Never modify the cached raw data, command
// line, executable instructions or XR ownership. Restore through the same
// setter on success, refusal and failed creation.
enum class BootResult { unavailable, rejected, restore_failed, created };

template<class Read, class Set, class Initialize>
BootResult create_stock_device(Read&& matches, Set&& request, Initialize&& initialize) {
    if (!matches(0)) { return BootResult::unavailable; }
    const bool requested = request(true);
    if (matches(0)) { return BootResult::rejected; }
    if (!matches(1)) { return BootResult::restore_failed; }
    const bool created = requested && initialize();
    if (!matches(1) || !request(false) || !matches(0)) { return BootResult::restore_failed; }
    return created ? BootResult::created : BootResult::rejected;
}
} // namespace uevr::ue60
