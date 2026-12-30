#pragma once

#include <Windows.h>
#include <Psapi.h>
#include <cstddef>
#include <cstdint>

namespace utility::scene_state_validation {
// VirtualQuery walks to the end of a protection region. In large game
// images this can be costly even for a single vtable slot. Do not cache
// any pointer, value or page permission between reads.
struct ImagePages {
    using Query = BOOL (WINAPI*)(HANDLE, PVOID, DWORD);
    uintptr_t base{};
    size_t size{};
    Query query{};

    static ImagePages for_main_executable(bool requested) noexcept {
        // Do not even resolve PSAPI on the normal path. Only the main EXE
        // has a lifetime spanning the entire process; never cache DLL bounds.
        if (!requested) { return {}; }
        static const auto image = []() -> ImagePages {
            const auto nt = GetModuleHandleW(L"ntdll.dll");
            const auto kernel = GetModuleHandleW(L"kernel32.dll");
            if (!nt || !kernel || GetProcAddress(nt, "wine_get_version")) { return {}; }
            SYSTEM_INFO info{};
            GetSystemInfo(&info);
            if (info.dwPageSize != 4096) { return {}; }
            using ModuleInfo = BOOL (WINAPI*)(HANDLE, HMODULE, LPMODULEINFO, DWORD);
            const auto describe = reinterpret_cast<ModuleInfo>(GetProcAddress(kernel, "K32GetModuleInformation"));
            const auto query_page = reinterpret_cast<Query>(GetProcAddress(kernel, "K32QueryWorkingSetEx"));
            const auto exe = GetModuleHandleW(nullptr);
            MODULEINFO module{};
            MEMORY_BASIC_INFORMATION region{};
            const auto start = reinterpret_cast<uintptr_t>(exe);
            if (!exe || !describe || !query_page ||
                !describe(GetCurrentProcess(), exe, &module, sizeof(module)) ||
                module.lpBaseOfDll != exe || !module.SizeOfImage || module.SizeOfImage > UINTPTR_MAX - start ||
                VirtualQuery(exe, &region, sizeof(region)) != sizeof(region) ||
                region.AllocationBase != exe || region.Type != MEM_IMAGE || region.State != MEM_COMMIT) {
                return {};
            }
            return {start, module.SizeOfImage, query_page};
        }();
        return image;
    }

    bool resident(uintptr_t address, bool code) const noexcept {
        if (!query || !base || address < base || size > UINTPTR_MAX - base ||
            address - base >= size) { return false; }
        // A natural pointer slot cannot straddle a 4 KiB page. For executable
        // validation the existing contract tests just the first byte.
        if (!code && (address % sizeof(uintptr_t) || sizeof(uintptr_t) > size - (address - base))) {
            return false;
        }
        PSAPI_WORKING_SET_EX_INFORMATION page{};
        page.VirtualAddress = reinterpret_cast<void*>(address);
        if (!query(GetCurrentProcess(), &page, sizeof(page))) { return false; }
        const auto attr = page.VirtualAttributes;
        if (!attr.Valid || attr.Bad || attr.LargePage) { return false; }
        // Exact matches only: guard, writable, copy-on-write and other
        // modifiers must go through the original full-range checks.
        return attr.Win32Protection == (code ? PAGE_EXECUTE_READ : PAGE_READONLY);
    }

    template<class Read>
    bool read(uintptr_t address, uintptr_t& value, Read fallback) const {
        if (!resident(address, false)) { return fallback(address, value); }
        SIZE_T copied{};
        return ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<void*>(address),
            &value, sizeof(value), &copied) && copied == sizeof(value);
    }
};
}
