#pragma once

#include "ProSpiNativeCameraLayout.hpp"
#include "ProSpiNativeCode.hpp"

namespace uevr::prospi::tv_pitching {

struct MatchLayout {
    uint32_t root, live, replay_type, replay_table;
    uint32_t direct, scene, factory, controller;
    uint32_t regular, regular_factory, wrapper, primary, input;
    uint32_t bridge_offset, role_offset, phase_offset, input_offset, batting_offset;
};

inline constexpr MatchLayout baseball{
    0x14326510, 0x1432650c, 0x13528208, 0x07b47ac8,
    0x08567898, 0x0b316fb8, 0x0b896470, 0x0b9841b8,
    0x0ab605e8, 0x0b925140, 0x0b9794e8, 0x0b9a33f8, 0x0b3123e8,
    0x9c40, 0x8694, 0x8668, 0x30a0, 0x46c
};
inline constexpr MatchLayout spirits25{
    0x10bc0318, 0x10bc0340, 0x104241f0, 0x07ac8e08,
    0x084f8ab0, 0x09e1a4c8, 0x0a3591d8, 0x0a4ba478,
    0x09ba61a8, 0x0a416598, 0x0a4afa38, 0x0a51bde8, 0x09e14c28,
    0x8350, 0x6e14, 0x6de8, 0x30b0, 0x47c
};

// Only use a layout returned by the camera producer validator.
inline const MatchLayout* match_layout(const trace::native::Layout& layout) noexcept {
    const auto* build = trace::native::layout_owner(layout);
    if (build && build->ebaseball && build->timestamp == 1794475923) { return &baseball; }
    if (build && !build->ebaseball && build->timestamp == 1773341438) { return &spirits25; }
    return nullptr;
}

// ProSpi 2024-2025 v2.9.0. A request to look up a stadium does not need
// to recognize an active controller or a live replay subsystem.
template<class Read>
bool verify_spirits25(Read& read, const trace::native::Layout& layout, bool park_only) noexcept {
    if (match_layout(layout) != &spirits25) { return false; }
    constexpr native_code::Proof park[]{
        // Published match, bridge, scene, factory and stadium selector (IDs 0..20).
        {0x056de0c0, "488b0d51224e0b4885c975088d41ff4883c428c3e8079e01008b4824"},
        {0x056ddc60, "488935b1264e0bc605d2264e0b01"},
        {0x056dde02, "48893d0f254e0b48893d10254e0b48893d11254e0b48893d12254e0b40883d1b254e0b"},
        {0x057f088d, "488d051c82d002488907"},
        {0x05c8bc8d, "488d0514a5f103488907"},
        {0x05dc5819, "488b8330040000488d7b48488907"},
        {0x05dc58dc, "488b83f80a0000488983b8000000"},
        {0x05dc5a60, "488b83300400004889b850830000"},
        {0x05dc1252, "e839b1ffff488b96400b0000488bc8488986f80a0000"},
        {0x05dbb8b5, "488d050cec0504498906"},
        {0x05dbcbc5, "488b8b10590000488983105a00004889742448488b01742fff90c0020000488b8be8590000"},
        {0x05dbcc00, "4889b3e8590000"},
        {0x067c8264, "488d052de3c403488901"},
        {0x062a8450, "488d05810d0b04488903"},
        {0x06447241, "440fb6c38bd78b4840e8d1e4ffff"},
        {0x06445768, "8b84b2985e44064803c2ffe0"},
        {0x06445e98, "74574406b1574406ee5744062b584406135a440668584406a5584406e25844061f5944065c594406fa5d440699594406d6594406"},
        {0x06445a13, "4183ff140f87a0030000428b8cbacc5e44064803caffe1"},
        {0x06445ecc, "bd5d44062a5a4406675a4406a45a4406e15a44061e5b44065b5b4406985b4406d55b4406125c44064f5c44068c5c4406c95c4406065d4406065d4406065d4406065d4406065d4406675a4406435d4406805d4406"},
    };
    constexpr native_code::Proof tv[]{
        // Direct camera, selected wrapper child and published camera packet.
        {0x067cdedc, "488b5350488bcf488b5c24304883c4205fe9ae593d00"},
        {0x06ba38e8, "4c8bc7488bd6488bcbe89a8affff488d057b6b9103488903"},
        {0x06b9c3bd, "e88e858aff"},
        {0x0644498c, "48895e08c7461004000000c7461404000000"},
        {0x06444b24, "4889be88020000"},
        {0x067c9661, "488b7b50488bcf"},
        {0x067c96b1, "80bfe86d0000007431"},
        {0x067c96fa, "e9f1553900"},
        {0x06b5ed44, "488d05ed0c950348890333c089430848894310488943184889432048897b2848897330"},
        {0x06b5f3c5, "488b5328488b4b30e86ed22f00488b5328488b4b3048894318e85da82f0048894320488b431848894310"},
        {0x06b5f1b5, "488b4b10c7430801000000488b014883c4205b48ff6060"},
        {0x06b5f2d5, "488b4b28c7430800000000e81b4f00ff83f8027518488b4b18488b432048894310488b014883c4205b48ff6058488b4318488bc848894310488b004883c4205b48ff6058"},
        {0x06b5f68c, "488b4b180f28de4c8bc7488bd6488b01ff90f8000000"},
        {0x06e5c688, "4c8bc7488bd6488bcbe8aae4ffff"},
        {0x06e5ab6c, "488bcfe8dc9d5eff90488d056c126c0348890733db899f20030000"},
        {0x06e5cac3, "33c08983200300008883b8040000"},
        {0x06e601dc, "89832003000083fd03750889ab20030000eb0b83fd04750689ab20030000"},
        {0x06445f75, "8b43104883c4205bc3"},
        {0x06446ccc, "488d4e5041b810000000488bd3e88973f200488d4e6041b810000000488bd7e87773f200488d4e20f30f117670"},
        // Live role, local fielding side and cut bit.
        {0x056f695f, "3b989c0500007507b807000000"},
        {0x056f8db5, "488bcbe8f3d8ffff8983106e0000"},
        {0x057f293a, "e86164f0ff418b86106e0000498bce418986146e0000"},
        {0x06ba35b2, "488b4f0883b9d0000000010f84f00100008b81146e000083f807740983f8010f85dc01000083bf20030000000f85cf010000"},
        {0x06ba1ee5, "8b8e146e00008d41ff83f8100f87ea00000048984c8d0500e145f9418b94808425ba064903d0ffe2"},
        {0x06ba259c, "7222ba06"},
        {0x06ba2272, "8b5e40"},
        {0x06ba22c7, "e854348aff"},
        {0x067cc333, "488b4f50e844dc5eff84c00f8438030000"},
        {0x05db9fcd, "33ff488bcb39bb7c040000400f94c733d2e87de293ff3bc7740980bbe86d0000007471"},
        {0x05dba084, "cd9fdb05"},
        {0x056f827b, "488b8bb03000008bd7488b01488b5c24304883c4205f48ff6060"},
        {0x057f20cc, "4889bbb0300000"},
        {0x05d7984d, "488d05d4b3090448890748895f08"},
        {0x05d799bc, "8b449f50488b5c24304883c4205fc3"},
        {0x04ff0885, "8189e027000000040000c3"},
        // GameInstance, subsystem collection, registered UMatchSubsystem and IsReplayMode.
        {0x04a3d4c4, "e8770d41004885c0740c488b8080010000"},
        {0x02e93e5b, "488d8ee0000000488bd3e8369bf8014885c0740440887865"},
        {0x04e1d9b5, "4c8bc24883c110488d542430e8bae58efd486344243083f8ff741a4c8d0c40488b47104a8d04c8"},
        {0x04e1d78f, "488b5e604883c61048634d204c8d4e10458b5918"},
        {0x04e1d7cd, "498b41104885c04c0f45c8"},
        {0x04e1ea71, "4883b9b000000000488991b8000000"},
        {0x02316122, "4c8d0537ef7a054889442428488d150b7fc100488d0d6480c100"},
        {0x07ac5060, "55004d006100740063006800530075006200730079007300740065006d000000"},
        {0x02f2e1a4, "488b0545604f0d4885c0751a488d15696db904488d0d32604f0de8bd743e00488b0526604f0d"},
        {0x02f306e9, "ba98000000"},
        {0x07ac4588, "49735265706c61794d6f646500"},
        {0x02f31f00, "488b42204533c94885c0410f95c14c03c84c894a200fb64165418800c3"},
    };
    const auto link = [&](uint32_t slot, uint32_t target) {
        uintptr_t fn{};
        return read(layout.base + slot, &fn, sizeof(fn)) && fn == layout.base + target;
    };
    const auto check = [&](const auto& proofs) {
        return std::all_of(std::begin(proofs), std::end(proofs), [&](auto proof) {
            return native_code::matches(read, layout.base, (uint32_t)layout.image_size, proof);
        });
    };
    if (!check(park) || !link(spirits25.scene, 0x05dbcb30) ||
        !link(spirits25.factory + 0x2c0, 0x067cdec0) ||
        !link(spirits25.regular_factory + 0x2c0, 0x067c9640)) { return false; }
    if (park_only) { return true; }
    return check(tv) && link(spirits25.controller + 0xf8, 0x06446ca0) &&
        link(spirits25.wrapper + 0x58, 0x06b5f2c0) && link(spirits25.wrapper + 0x60, 0x06b5f1a0) &&
        link(spirits25.wrapper + 0xf8, 0x06b5f660) && link(spirits25.wrapper + 0x188, 0x06b5f3b0) &&
        link(spirits25.primary + 0x50, 0x06e5ff10) && link(spirits25.primary + 0x58, 0x06e5ca50) &&
        link(spirits25.primary + 0x140, 0x06445f60) && link(spirits25.primary + 0xf8, 0x06446ca0) &&
        link(spirits25.regular + 0x10, 0x057f20b0) && link(spirits25.input + 0x60, 0x05d799a0) &&
        link(0x081da2d8, 0x04ff0870) && link(spirits25.replay_table, 0x02f306b0) &&
        link(0x07ac4f20, 0x02f2e040) && link(0x07ac4f40, 0x07ac4d00) &&
        link(0x07ac4d78, 0x07ac4588) && link(0x07ac9ca0, 0x07ac4588) && link(0x07ac9ca8, 0x02f31f00);
}

// Both routes must prove the same match -> bridge -> scene -> factory
// ownership chain. The caller also checks the frame and re-reads the snapshot.
template<class Read, size_t Capacity>
bool read_match(trace::native::Snapshot<Read, Capacity>& s, uintptr_t base, const MatchLayout& fields,
    uintptr_t& match, uintptr_t& scene, bool& regular) noexcept {
    uintptr_t bridge{}, owner{}, factory{}, vt{};
    uint8_t active{};
    if (!s.value(base + fields.live, active) || active != 1 ||
        !s.ptr(base + fields.root, match) || !s.ptr(match, vt) ||
        (vt != base + fields.direct && vt != base + fields.regular)) { return false; }
    regular = vt == base + fields.regular;
    return s.ptr(match + fields.bridge_offset, bridge) && s.ptr(bridge, owner) && owner == match &&
        s.ptr(bridge + 0x70, scene) && s.ptr(scene, vt) && vt == base + fields.scene &&
        s.ptr(scene + 0x5910, factory) && s.ptr(factory, vt) &&
        vt == base + (regular ? fields.regular_factory : fields.factory) &&
        s.ptr(factory + 0x50, owner) && owner == match;
}

} // namespace uevr::prospi::tv_pitching
