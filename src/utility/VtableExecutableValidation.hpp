#pragma once

#include <windows.h>

#include "ValidationThreshold.hpp"

namespace utility::validation {
inline bool has_executable_vtable_entries(const std::array<uintptr_t, 12>& entries) {
    auto regions = executable_regions<12>([](uintptr_t address) -> std::optional<ExecutableRegion> {
        MEMORY_BASIC_INFORMATION info{};
        if (VirtualQuery(reinterpret_cast<void*>(address), &info, sizeof(info)) != sizeof(info) ||
            info.State != MEM_COMMIT) {
            return std::nullopt;
        }
        const auto protect = info.Protect & 0xff;
        const bool executable = !(info.Protect & (PAGE_GUARD | PAGE_NOACCESS)) &&
            (protect == PAGE_EXECUTE || protect == PAGE_EXECUTE_READ ||
             protect == PAGE_EXECUTE_READWRITE || protect == PAGE_EXECUTE_WRITECOPY);
        return ExecutableRegion{reinterpret_cast<uintptr_t>(info.BaseAddress), info.RegionSize, executable};
    });
    return at_least<12, 6>([&](size_t i) { return regions.check(entries[i], 1); });
}
}
