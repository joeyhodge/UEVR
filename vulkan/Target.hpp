#pragma once
#include <windows.h>
#include <memory>
#include <new>

namespace uevr::vkprobe {
inline bool is_target() noexcept {
    wchar_t enabled[2]{};
    if (GetEnvironmentVariableW(L"UEVR_VULKAN_PROBE", enabled, 2) != 1 || enabled[0] != L'1') {
        return false;
    }
    // Some games create the instance on a small worker stack.
    struct Paths { wchar_t expected[32768], actual[32768]; };
    std::unique_ptr<Paths> paths{new (std::nothrow) Paths};
    if (!paths) {
        return false;
    }
    const DWORD n = GetEnvironmentVariableW(L"UEVR_VULKAN_TARGET", paths->expected, 32768);
    const DWORD m = GetModuleFileNameW(nullptr, paths->actual, 32768);
    return n > 0 && n < 32768 && m == n &&
        CompareStringOrdinal(paths->expected, n, paths->actual, m, TRUE) == CSTR_EQUAL;
}
} // namespace uevr::vkprobe
