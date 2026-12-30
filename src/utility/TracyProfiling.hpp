#pragma once

#include <tracy/Tracy.hpp>

#ifdef TRACY_ENABLE
#include <windows.h>

namespace utility::profiling {

// Only the backend startup thread calls this, before constructing Framework
// (including VR's instrumented locks). UEVR has no safe hot-unload boundary.
inline bool start_process_lifetime_profiler(HMODULE module) {
    HMODULE pinned{};
    if (!module || !GetModuleHandleExW(
        GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
        reinterpret_cast<LPCWSTR>(module), &pinned) || pinned != module) {
        return false;
    }

    tracy::StartupProfiler();
    // Never join Tracy workers in DLL_PROCESS_DETACH. The OS reclaims the
    // process-lifetime client on exit. Finish/save captures before exiting.
    return true;
}

} // namespace utility::profiling

// Exact API-call duration; do not use for calls whose GetLastError is consumed
// by the caller, or for returning references to temporary objects.
#define UEVR_TRACY_CALL(name, ...) ([&]() -> decltype(auto) { \
    ZoneScopedN(name); return (__VA_ARGS__); }())

#else

// No lambda, branch, argument evaluation for the label, or profiler code.
#define UEVR_TRACY_CALL(name, ...) (__VA_ARGS__)

#endif
