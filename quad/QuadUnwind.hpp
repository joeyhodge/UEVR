#pragma once
#include <Windows.h>
#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <limits>
#include <optional>

namespace uevr::quadview::unwind {
struct Range {
    uint32_t start{}, size{};
    constexpr bool covers(uintptr_t rva, size_t n) const {
        return n && n <= size && rva >= start && rva - start <= size - n;
    }
};

struct Layout {
    Range code{}, constants{}, data{}, functions{};
};

// Inspect only the loaded monolithic Win64 image, not DLLs or arbitrary
// process memory. MSVC may split a single method into several unwind entries.
template<class Read>
std::optional<Layout> layout(uintptr_t base, size_t size, Read& read) {
    if (!base || size < sizeof(IMAGE_DOS_HEADER) || size > 0x7fffffff ||
        base > (std::numeric_limits<uintptr_t>::max)() - size) { return {}; }
    Range image{0, uint32_t(size)};
    IMAGE_DOS_HEADER dos{};
    IMAGE_NT_HEADERS64 nt{};
    if (!read(base,&dos,sizeof(dos)) || dos.e_magic != IMAGE_DOS_SIGNATURE ||
        dos.e_lfanew < int(sizeof(dos)) || !image.covers(dos.e_lfanew,sizeof(nt)) ||
        !read(base+dos.e_lfanew,&nt,sizeof(nt)) || nt.Signature != IMAGE_NT_SIGNATURE ||
        nt.FileHeader.Machine != IMAGE_FILE_MACHINE_AMD64 || (nt.FileHeader.Characteristics & IMAGE_FILE_DLL) ||
        nt.FileHeader.SizeOfOptionalHeader != sizeof(nt.OptionalHeader) ||
        nt.OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC || nt.OptionalHeader.SizeOfImage != size ||
        nt.OptionalHeader.NumberOfRvaAndSizes <= IMAGE_DIRECTORY_ENTRY_EXCEPTION) { return {}; }
    const auto sections = dos.e_lfanew + sizeof(nt);
    const auto count = nt.FileHeader.NumberOfSections;
    if (!count || count > 96 || !image.covers(sections,count*sizeof(IMAGE_SECTION_HEADER)) ||
        sections + count*sizeof(IMAGE_SECTION_HEADER) > nt.OptionalHeader.SizeOfHeaders) { return {}; }
    Layout result{};
    Range pdata{};
    auto end = nt.OptionalHeader.SizeOfHeaders;
    for (unsigned i = 0; i < count; ++i) {
        IMAGE_SECTION_HEADER section{};
        if (!read(base+sections+i*sizeof(section),&section,sizeof(section))) { return {}; }
        const Range range{section.VirtualAddress,section.Misc.VirtualSize};
        if (range.start < end || !image.covers(range.start,range.size)) { return {}; }
        end = range.start + range.size;
        constexpr DWORD r = IMAGE_SCN_MEM_READ, w = IMAGE_SCN_MEM_WRITE, x = IMAGE_SCN_MEM_EXECUTE;
        const auto flags = section.Characteristics & (r | w | x);
        const auto assign = [&](Range& dst, DWORD access) {
            if (dst.size || flags != access) { return false; }
            dst = range;
            return true;
        };
        if ((!std::memcmp(section.Name,".text\0\0",8) && !assign(result.code,r|x)) ||
            (!std::memcmp(section.Name,".rdata\0",8) && !assign(result.constants,r)) ||
            (!std::memcmp(section.Name,".data\0\0",8) && !assign(result.data,r|w)) ||
            (!std::memcmp(section.Name,".pdata\0",8) && !assign(pdata,r))) { return {}; }
    }
    const auto dir = nt.OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXCEPTION];
    if (!result.code.size || !result.constants.size || !result.data.size ||
        !pdata.covers(dir.VirtualAddress,dir.Size) || dir.VirtualAddress % 4 ||
        dir.Size % sizeof(RUNTIME_FUNCTION) || dir.Size > 32*1024*1024) { return {}; }
    result.functions = {dir.VirtualAddress,dir.Size};
    return result;
}

template<class Read, class Visit>
bool visit(uintptr_t base, const Layout& image, Read& read, Visit&& visit_entry) {
    std::array<RUNTIME_FUNCTION,512> batch;
    const size_t count = image.functions.size / sizeof(RUNTIME_FUNCTION);
    DWORD end{};
    for (size_t i = 0, n; i < count; i += n) {
        n = (std::min)(batch.size(),count-i);
        if (!read(base+image.functions.start+i*sizeof(RUNTIME_FUNCTION),batch.data(),n*sizeof(RUNTIME_FUNCTION))) {
            return false;
        }
        for (size_t j = 0; j < n; ++j) {
            const auto& f = batch[j];
            if (f.BeginAddress < end || f.EndAddress <= f.BeginAddress ||
                !image.code.covers(f.BeginAddress,f.EndAddress-f.BeginAddress) ||
                !image.constants.covers(f.UnwindData,4) ||
                !visit_entry(f.BeginAddress,f.EndAddress-f.BeginAddress)) { return false; }
            end = f.EndAddress;
        }
    }
    return end != 0;
}
} // namespace uevr::quadview::unwind
