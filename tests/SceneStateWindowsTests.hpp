#pragma once

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>
#include <array>
#include <cstring>
#include "utility/SceneStateValidation.hpp"
#include "utility/SceneStateImagePages.hpp"
#include "utility/RHICommandValidation.hpp"

namespace scene_state_windows_tests {
using utility::scene_state_validation::ImagePages;
inline uintptr_t image_code() noexcept { return 1; }

template<class Expect> void exercise(const Expect& expect, bool use_pages) {
    SYSTEM_INFO system{};
    GetSystemInfo(&system);
    if (system.dwPageSize != 4096) { expect(false, "owned-page fixture requires 4 KiB Windows pages"); return; }
    constexpr size_t page = 4096;
    alignas(page) static std::array<uintptr_t, page / sizeof(uintptr_t)> image_table{};
    auto* states = static_cast<uint8_t*>(VirtualAlloc(nullptr, 2 * page, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
    auto* code = static_cast<uint8_t*>(VirtualAlloc(nullptr, page, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
    if (!states || !code) {
        expect(false, "Windows safety fixture allocation succeeds");
        if (states) { VirtualFree(states, 0, MEM_RELEASE); }
        if (code) { VirtualFree(code, 0, MEM_RELEASE); }
        return;
    }
    const auto left = reinterpret_cast<uintptr_t>(states), right = left + page;
    const auto table = reinterpret_cast<uintptr_t>(image_table.data());
    std::memcpy(states, &table, sizeof(table));
    std::memcpy(states + page, &table, sizeof(table));
    image_table[0] = reinterpret_cast<uintptr_t>(code);
    const auto range = [](uintptr_t address, size_t size, bool executable) {
        MEMORY_BASIC_INFORMATION info{};
        if (!address || !size || size > UINTPTR_MAX - address ||
            !VirtualQuery(reinterpret_cast<void*>(address), &info, sizeof(info)) ||
            (info.Protect & (PAGE_GUARD | PAGE_NOACCESS))) { return false; }
        const auto base = reinterpret_cast<uintptr_t>(info.BaseAddress);
        if (address < base || address - base > info.RegionSize || size > info.RegionSize - (address - base)) { return false; }
        const auto p = info.Protect & 0xff;
        return executable ? p == PAGE_EXECUTE || p == PAGE_EXECUTE_READ || p == PAGE_EXECUTE_READWRITE || p == PAGE_EXECUTE_WRITECOPY
                          : p == PAGE_READONLY || p == PAGE_READWRITE || p == PAGE_WRITECOPY ||
                            p == PAGE_EXECUTE_READ || p == PAGE_EXECUTE_READWRITE || p == PAGE_EXECUTE_WRITECOPY;
    };
    const auto pages = ImagePages::for_main_executable(use_pages);
    if (!use_pages || GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "wine_get_version")) {
        expect(!pages.query && !pages.base && !pages.size, "disabled and Wine paths never query pages");
    } else {
        expect(pages.query && pages.base == reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr)) &&
            table >= pages.base && table - pages.base < pages.size, "only the executable supplies page bounds");
    }
    const auto make = [&] {
        return utility::scene_state_validation::batch<2>(
            [&](uintptr_t address, uintptr_t& out) {
                return pages.read(address, out, [&](uintptr_t ptr, uintptr_t& value) {
                    if (!range(ptr, sizeof(value), false)) { return false; }
                    std::memcpy(&value, reinterpret_cast<void*>(ptr), sizeof(value));
                    return true;
                });
            },
            [&](uintptr_t vtable, uintptr_t first) {
                HMODULE module{};
                return (pages.resident(first, true) || range(first, 1, true)) && GetModuleHandleExW(
                    GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                    reinterpret_cast<LPCWSTR>(vtable), &module) != FALSE;
            });
    };
    const auto pair = [&] { auto checks = make(); return checks.check(left) && checks.check(right); };
    unsigned reads{}, owners{}, execs{};
    const auto dispatch = [&](uintptr_t slot, const ImagePages& image, bool owned = true) {
        reads = owners = execs = 0;
        const char* reason = "unset";
        const auto ok = utility::rhi_command_validation::check_dispatch(slot, reason, image,
            [&](uintptr_t p, size_t size) { ++reads; return size == sizeof(uintptr_t) && range(p, size, false); },
            [&](uintptr_t p) { ++owners; return owned && p == table; },
            [&](uintptr_t p, size_t size) { ++execs; return size == 1 && range(p, size, true); });
        expect((reason == nullptr) == ok, "RHI validation reports rejection or clears the reason");
        return ok;
    };
    DWORD previous{};
    const auto protect = [&](void* address, DWORD flags) {
        const auto ok = VirtualProtect(address, page, flags, &previous) != FALSE;
        expect(ok, "owned-page protection changes succeed");
        return ok;
    };
    expect(!pair(), "readable but non-executable code is rejected");
    expect(!dispatch(0, pages) && !owners, "bad RHI table fails before ownership");
    expect(!dispatch(table, pages) && reads && owners && execs, "writable table plus NX code uses full RHI checks");
    if (protect(code, PAGE_EXECUTE_READ)) {
        if (protect(image_table.data(), PAGE_READONLY)) {
            expect(dispatch(table, pages) && owners == 1 && execs == 1, "read-only RHI table with private RX uses normal code check");
            expect(!dispatch(table, pages, false) && owners == 1 && !execs, "RHI slot eligibility never grants ownership");
            expect(dispatch(table, {}) && reads == 1 && execs == 1, "turning RHI pages off restores both range checks");
            expect(pair(), "an image slot can be read without widening its protection");
            expect(!pages.resident(reinterpret_cast<uintptr_t>(code), true) && !pages.resident(left, false),
                "a private executable page and the states never use the image path");
            protect(image_table.data(), PAGE_READWRITE);
        }
        // A real image table and real code, including a mid-session opt-out.
        image_table[0] = reinterpret_cast<uintptr_t>(&image_code);
        if (protect(image_table.data(), PAGE_READONLY)) {
            expect(pair(), "a main-image code slot passes with either validator");
            const auto disabled = ImagePages::for_main_executable(false);
            expect(!disabled.query && !disabled.resident(table, false) && !disabled.resident(image_table[0], true),
                "turning the option off cannot reuse the process resolver");
            protect(image_table.data(), PAGE_READWRITE);
        }
        image_table[0] = reinterpret_cast<uintptr_t>(code);
        expect(pair(), "two live states can share an image-owned type with executable code");
        if (protect(code, PAGE_READWRITE)) { expect(!pair(), "a new operation sees revoked execution permission"); }
        protect(code, PAGE_EXECUTE_READ);
    }
    for (const DWORD flags : {DWORD(PAGE_READWRITE | PAGE_GUARD), DWORD(PAGE_NOACCESS)}) {
        auto checks = make();
        expect(checks.check(left), "first eye establishes the local type proof");
        if (protect(image_table.data(), flags)) {
            expect(!dispatch(table, pages) && reads == 1 && !owners, "a guarded or inaccessible RHI slot is not read");
            expect(!checks.check(right), "even a common table is read freshly after protection changes");
            MEMORY_BASIC_INFORMATION info{};
            const auto queried = VirtualQuery(image_table.data(), &info, sizeof(info));
            expect(queried && (!(flags & PAGE_GUARD) || (info.Protect & PAGE_GUARD)),
                "rejecting a guarded slot does not consume the guard via a second read");
            protect(image_table.data(), PAGE_READWRITE);
        }
    }
    for (const DWORD flags : {DWORD(PAGE_READWRITE | PAGE_GUARD), DWORD(PAGE_NOACCESS)}) {
        if (protect(states + page, flags)) {
            expect(!pair(), "guard/noaccess on the other eye's state cannot reuse the common table proof");
            protect(states + page, PAGE_READWRITE);
        }
    }
    if (protect(code, PAGE_EXECUTE_READ | PAGE_GUARD)) {
        expect(!dispatch(table, pages), "a guarded RHI entry is not executable");
        expect(!pair(), "guarded executable code is not callable");
        MEMORY_BASIC_INFORMATION info{};
        expect(VirtualQuery(code, &info, sizeof(info)) && (info.Protect & PAGE_GUARD), "code guard is not consumed");
        protect(code, PAGE_EXECUTE_READ);
    }
    {
        image_table[0] = reinterpret_cast<uintptr_t>(&image_code);
        expect(dispatch(table, pages) && reads == 1 && owners == 1, "writable RHI table still uses standard slot validation");
        if (protect(image_table.data(), PAGE_READONLY)) {
            const bool fast_table = pages.resident(table, false);
            const bool fast_code = pages.resident(image_table[0], true);
            expect(dispatch(table, pages) && reads == !fast_table && execs == !fast_code && owners == 1,
                "RHI dispatch uses only independently verified image pages");
            auto missing = pages;
            missing.query = [](HANDLE, PVOID, DWORD) -> BOOL { return FALSE; };
            expect(dispatch(table, missing) && reads == 1 && execs == 1, "unavailable RHI query uses full validation");
            protect(image_table.data(), PAGE_READWRITE);
        }
        image_table[0] = right;
        expect(!dispatch(table, pages), "a replaced RHI execute slot needs fresh proof");
        image_table[0] = reinterpret_cast<uintptr_t>(code);
        auto checks = make();
        expect(checks.check(left), "live type is initially accepted");
        image_table[0] = right;
        expect(!checks.check(right), "a slot rewritten to non-executable state memory requires fresh proof");
        image_table[0] = reinterpret_cast<uintptr_t>(code);
    }
    const auto private_table = right + sizeof(uintptr_t);
    std::memcpy(states + page + sizeof(uintptr_t), &image_table[0], sizeof(uintptr_t));
    std::memcpy(states + page, &private_table, sizeof(private_table));
    expect(!pair(), "an unowned private vtable does not borrow module ownership from the first eye");
    expect(!dispatch(private_table, pages) && reads == 1 && owners == 1 && !execs, "private RHI table cannot borrow ownership");
    if (protect(states + page, PAGE_NOACCESS)) {
        const ImagePages stale{right, page, [](HANDLE, PVOID data, DWORD) -> BOOL {
            auto& page_info = static_cast<PSAPI_WORKING_SET_EX_INFORMATION*>(data)->VirtualAttributes;
            page_info.Valid = 1;
            page_info.Win32Protection = PAGE_READONLY;
            return TRUE;
        }};
        const char* reason{};
        const auto allow = [](auto...) { return true; };
        expect(!utility::rhi_command_validation::check_dispatch(private_table, reason, stale, allow, allow, allow),
            "lost read access after RHI page query fails closed without a raw retry");
    }
    VirtualFree(states, 0, MEM_RELEASE);
    expect(!make().check(left), "released state pages remain rejected");
    VirtualFree(code, 0, MEM_RELEASE);
    image_table[0] = 0;
}
template<class Expect> void run(const Expect& expect) {
    exercise(expect, false);
    exercise(expect, true);
    uintptr_t slot = 0xabc;
    const auto ptr = reinterpret_cast<uintptr_t>(&slot);
    const auto readable = [](HANDLE, PVOID data, DWORD) -> BOOL {
        auto& page = static_cast<PSAPI_WORKING_SET_EX_INFORMATION*>(data)->VirtualAttributes;
        page.Valid = 1;
        page.Win32Protection = PAGE_READONLY;
        return TRUE;
    };
    ImagePages image{ptr, sizeof(slot), readable};
    uintptr_t value{};
    int fallbacks{};
    const auto reject = [&](uintptr_t, uintptr_t&) { ++fallbacks; return false; };
    expect(image.read(ptr, value, reject) && value == slot && !fallbacks, "resident fast path reads the current value");
    slot = 0xdef;
    expect(image.read(ptr, value, reject) && value == slot && !fallbacks, "no value cached across reads");
    expect(!image.resident(ptr, true), "read only is not executable");
    expect(!image.read(ptr - 8, value, reject) && !image.read(ptr + sizeof(slot), value, reject) && fallbacks == 2,
        "outside-image slots take the original path");
    image.size = sizeof(slot) - 1;
    expect(!image.resident(ptr, false), "partial pointer at image end falls back");
    image.size = 4096;
    expect(!image.resident(ptr + 1, false), "unaligned pointer falls back");
    expect(!ImagePages{ptr, UINTPTR_MAX, readable}.resident(ptr, false), "overflowing image cannot qualify");
    for (DWORD flags : {DWORD(PAGE_READWRITE), DWORD(PAGE_WRITECOPY), DWORD(PAGE_EXECUTE_READWRITE),
            DWORD(PAGE_EXECUTE_WRITECOPY), DWORD(PAGE_NOACCESS), DWORD(PAGE_READONLY | PAGE_GUARD)}) {
        PSAPI_WORKING_SET_EX_INFORMATION fixture{};
        fixture.VirtualAttributes.Valid = 1;
        fixture.VirtualAttributes.Win32Protection = flags;
        static PSAPI_WORKING_SET_EX_BLOCK attributes{};
        attributes = fixture.VirtualAttributes;
        image.query = [](HANDLE, PVOID data, DWORD) -> BOOL {
            static_cast<PSAPI_WORKING_SET_EX_INFORMATION*>(data)->VirtualAttributes = attributes;
            return TRUE;
        };
        expect(!image.resident(ptr, false) && !image.resident(ptr, true),
            "ambiguous or mutable protection never substitutes for a normal check");
    }
    image.query = [](HANDLE, PVOID, DWORD) -> BOOL { return FALSE; };
    expect(!image.read(ptr, value, reject) && fallbacks == 3, "query failure uses normal checks");
    image.query = [](HANDLE, PVOID data, DWORD) -> BOOL {
        auto& page = static_cast<PSAPI_WORKING_SET_EX_INFORMATION*>(data)->VirtualAttributes;
        page.Valid = 1;
        page.Win32Protection = PAGE_EXECUTE_READ;
        return TRUE;
    };
    expect(image.resident(ptr, true) && !image.resident(ptr, false), "exact executable permission only");
    image.query = [](HANDLE, PVOID data, DWORD) -> BOOL {
        auto& page = static_cast<PSAPI_WORKING_SET_EX_INFORMATION*>(data)->VirtualAttributes;
        page.Valid = 1;
        page.Win32Protection = PAGE_EXECUTE_READ | PAGE_GUARD;
        return TRUE;
    };
    expect(!image.resident(ptr, true), "a guard cannot be masked out");
    expect(!ImagePages{}.read(ptr, value, reject) && fallbacks == 4, "disabled uses normal validation");
}
}
#else
namespace scene_state_windows_tests { template<class Expect> void run(const Expect&) {} }
#endif
