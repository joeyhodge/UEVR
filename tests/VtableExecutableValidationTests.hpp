#pragma once

#ifdef _WIN32
#include <memory>

#include "utility/VtableExecutableValidation.hpp"

namespace vtable_executable_validation_tests {
template<class Expect> void run(const Expect& expect) {
    using utility::validation::has_executable_vtable_entries;
    SYSTEM_INFO system{};
    GetSystemInfo(&system);
    const size_t page = system.dwPageSize;
    const auto release = [](void* address) { VirtualFree(address, 0, MEM_RELEASE); };
    const std::unique_ptr<void, decltype(release)> storage{
        page ? VirtualAlloc(nullptr, 2 * page, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READ) : nullptr, release};
    if (!storage) {
        expect(false, "vtable fixture allocates two committed pages");
        return;
    }
    const auto base = reinterpret_cast<uintptr_t>(storage.get());
    auto* second_page = reinterpret_cast<void*>(base + page);
    std::array<uintptr_t, 12> slots{};
    for (size_t i{}; i < slots.size(); ++i) {
        slots[i] = base + (i < 5 ? 0 : page) + i;
    }

    expect(has_executable_vtable_entries(slots), "live executable slots pass without being called");
    for (const DWORD flags : {DWORD(PAGE_READONLY), DWORD(PAGE_NOACCESS), DWORD(PAGE_EXECUTE_READ | PAGE_GUARD)}) {
        DWORD previous{};
        if (!VirtualProtect(second_page, page, flags, &previous)) {
            expect(false, "fixture changes protection on only the second page");
            return;
        }
        expect(!has_executable_vtable_entries(slots),
            "a new validation sees the split region and cannot reuse a previous executable result");
        if (flags & PAGE_GUARD) {
            MEMORY_BASIC_INFORMATION info{};
            expect(VirtualQuery(second_page, &info, sizeof(info)) == sizeof(info) && (info.Protect & PAGE_GUARD),
                "the validator never touches guarded code bytes");
        }
        DWORD ignored{};
        if (!VirtualProtect(second_page, page, previous, &ignored)) {
            expect(false, "fixture restores executable protection");
            return;
        }
        expect(has_executable_vtable_entries(slots), "a new validation sees restored permissions");
    }

    expect(VirtualFree(second_page, page, MEM_DECOMMIT) != FALSE, "fixture retires the second page");
    expect(!has_executable_vtable_entries(slots), "decommitted code cannot reuse a prior positive result");
    slots.fill(base);
    expect(has_executable_vtable_entries(slots), "the current entries, not the table's identity, are evaluated");
    slots.fill(0);
    expect(!has_executable_vtable_entries(slots), "rewriting slots in place invalidates the table shape");
}
}
#else
namespace vtable_executable_validation_tests { template<class Expect> void run(const Expect&) {} }
#endif
