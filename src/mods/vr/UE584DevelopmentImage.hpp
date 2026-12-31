#pragma once

#include <Windows.h>
#include <array>
#include <cstdint>

namespace uevr::ue584_development {

// UnrealGame Win64 Development, CL 58902052. The CodeView record identifies
// an image, not its current RHI access or whether four views are safe.
inline constexpr std::array<uint8_t, 24> reviewed_codeview{
    0x52, 0x53, 0x44, 0x53, 0xcd, 0x1c, 0xf5, 0xd9, 0xa2, 0x64, 0x6d, 0x40,
    0xa1, 0x2e, 0x02, 0x19, 0x67, 0x2e, 0xdc, 0x4f, 0x01, 0x00, 0x00, 0x00};

template<class Read>
bool matches_codeview(uintptr_t image, uint32_t size, uint32_t record,
                     const std::array<uint8_t, 24>& expected, Read&& read) {
    IMAGE_DOS_HEADER dos{};
    IMAGE_NT_HEADERS64 nt{};
    if (!image || size < 0x1000 + sizeof(nt) || image > UINTPTR_MAX - size ||
        !read(image, dos) || dos.e_magic != IMAGE_DOS_SIGNATURE ||
        dos.e_lfanew <= 0 || dos.e_lfanew > 0x1000 || !read(image + dos.e_lfanew, nt) ||
        nt.Signature != IMAGE_NT_SIGNATURE || nt.FileHeader.Machine != IMAGE_FILE_MACHINE_AMD64 ||
        nt.OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC || nt.OptionalHeader.SizeOfImage != size ||
        nt.OptionalHeader.NumberOfRvaAndSizes <= IMAGE_DIRECTORY_ENTRY_DEBUG) { return false; }

    const auto dir = nt.OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_DEBUG];
    IMAGE_DEBUG_DIRECTORY debug{};
    std::array<uint8_t, reviewed_codeview.size()> actual{};
    return dir.VirtualAddress >= 0x1000 && dir.VirtualAddress < size &&
        dir.Size >= sizeof(debug) && dir.Size <= size - dir.VirtualAddress &&
        read(image + dir.VirtualAddress, debug) && debug.Type == IMAGE_DEBUG_TYPE_CODEVIEW &&
        record >= 0x1000 && record < size && debug.AddressOfRawData == record && debug.SizeOfData >= actual.size() &&
        debug.SizeOfData <= size - debug.AddressOfRawData &&
        read(image + debug.AddressOfRawData, actual) && actual == expected;
}

template<class Read>
bool matches_development_image(uintptr_t image, Read&& read) {
    return matches_codeview(image, 337604608, 0x11948520, reviewed_codeview, read);
}

} // namespace uevr::ue584_development
