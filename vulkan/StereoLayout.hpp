#pragma once
#include <cstdint>
#include <windows.h>
#include <cstring>

namespace uevr::vkprobe {
// Source-level signatures, not a binary allowlist. UE4.17 and earlier
// supply the extra projection FOV and a const view rotation.
enum class StereoABI { unknown, pass_fov_float, pass_float, index_double };
constexpr StereoABI stereo_abi(unsigned major, unsigned minor) noexcept {
    if (major == 4 && minor >= 8 && minor <= 27)
        return minor < 18 ? StereoABI::pass_fov_float : StereoABI::pass_float;
    if (major == 5 && minor <= 9) return StereoABI::index_double;
    return StereoABI::unknown;
}

struct ImageIdentity {
    DWORD size;
    GUID guid;
    bool matches(uintptr_t base) const noexcept {
        if (!base) return false;
        const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
        if (dos->e_magic != IMAGE_DOS_SIGNATURE || dos->e_lfanew < 0 || dos->e_lfanew > 4096) return false;
        const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(base + dos->e_lfanew);
        if (nt->Signature != IMAGE_NT_SIGNATURE || nt->FileHeader.Machine != IMAGE_FILE_MACHINE_AMD64 ||
            nt->OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC || nt->OptionalHeader.SizeOfImage != size ||
            nt->OptionalHeader.NumberOfRvaAndSizes <= IMAGE_DIRECTORY_ENTRY_DEBUG) return false;
        const auto& dir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_DEBUG];
        if (!dir.VirtualAddress || uint64_t(dir.VirtualAddress)+dir.Size > size) return false;
        const auto* entries = reinterpret_cast<const IMAGE_DEBUG_DIRECTORY*>(base + dir.VirtualAddress);
        for (unsigned i = 0; i < dir.Size / sizeof(*entries); ++i) {
            const auto& d = entries[i];
            if (d.Type != IMAGE_DEBUG_TYPE_CODEVIEW || d.SizeOfData < 24 || !d.AddressOfRawData ||
                uint64_t(d.AddressOfRawData)+d.SizeOfData > size) continue;
            const auto* cv = reinterpret_cast<const char*>(base + d.AddressOfRawData);
            constexpr DWORD age = 1;
            return !std::memcmp(cv,"RSDS",4) && !std::memcmp(cv+4,&guid,sizeof(guid)) &&
                   !std::memcmp(cv+20,&age,sizeof(age));
        }
        return false;
    }
};

struct StereoLayout {
    uintptr_t vtable{}, offset{}, projection{}, offset_return{}, projection_return{};
    const uint64_t* counter{};
    const DWORD* thread{};
    bool ready() const noexcept {
        return vtable && offset && projection && offset_return && projection_return && counter && thread;
    }
    static StereoLayout development(uintptr_t exe) noexcept {
        constexpr ImageIdentity robot{337604608, {0xd9f51ccd,0x64a2,0x406d,{0xa1,0x2e,0x02,0x19,0x67,0x2e,0xdc,0x4f}}};
        if (!robot.matches(exe) ||
            std::memcmp(reinterpret_cast<const void*>(exe + 0x57988f8), "\xff\xd3", 2) ||
            std::memcmp(reinterpret_cast<const void*>(exe + 0x5798ac5), "\x41\xff\xd1", 3)) return {};
        return {exe+0xff2c228,exe+0x64fa5f0,exe+0x6514d20,exe+0x57988fa,exe+0x5798ac8,
                reinterpret_cast<const uint64_t*>(exe+0x12cfd740), reinterpret_cast<const DWORD*>(exe+0x12cfd760)};
    }

    // Modular Epic CL 588266. The globals belong to Core, not Engine or
    // the small launcher EXE. Do not mix identities across a game update.
    static StereoLayout factory(uintptr_t exe, uintptr_t engine, uintptr_t core, uintptr_t rhi) noexcept {
        constexpr ImageIdentity game{286720,{0x497a92a2,0xe7fd,0xdc28,{0xe3,0x2c,0x46,0xf7,0x15,0x01,0x77,0xa9}}};
        constexpr ImageIdentity eng{37199872,{0x2d499561,0xbf78,0x37bf,{0xc6,0xde,0x08,0xa0,0x68,0x31,0x39,0x15}}};
        constexpr ImageIdentity crt{9994240,{0xabb788aa,0x1d99,0x731c,{0x7e,0x99,0x1a,0x1d,0xaf,0x1e,0x44,0xef}}};
        constexpr ImageIdentity vulkan{1396736,{0x63b3824b,0x63ba,0x2a4e,{0xd0,0x7d,0x1e,0xf7,0x7f,0x0a,0x34,0x97}}};
        if (!game.matches(exe) || !eng.matches(engine) || !crt.matches(core) || !vulkan.matches(rhi) ||
            std::memcmp(reinterpret_cast<const void*>(engine+0xd48f64), "\x48\x8b\x58\x58", 4) ||
            std::memcmp(reinterpret_cast<const void*>(engine+0xd48f9d), "\xff\xd3", 2) ||
            std::memcmp(reinterpret_cast<const void*>(engine+0xd493cc), "\xff\x50\x60", 3)) return {};
        return {engine+0x1c70388,engine+0x166ba70,engine+0x1678ac0,engine+0xd48f9f,engine+0xd493cf,
                reinterpret_cast<const uint64_t*>(core+0x823340),reinterpret_cast<const DWORD*>(core+0x823360)};
    }
};
} // namespace uevr::vkprobe
