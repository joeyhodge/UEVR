#include <atomic>
#include <mutex>
#include <type_traits>
#include <windows.h>
#include "utility/TracyProfiling.hpp"
#include <common/TracyVersion.hpp>

static_assert(tracy::Version::Major == 0 && tracy::Version::Minor == 15 &&
              tracy::Version::Patch == 1);

#if UEVR_EXPECT_TRACY
#if !defined(TRACY_ENABLE) || !defined(TRACY_MANUAL_LIFETIME) || !defined(TRACY_DELAYED_INIT) || \
    !defined(TRACY_ON_DEMAND) || !defined(TRACY_ONLY_LOCALHOST) || !defined(TRACY_ONLY_IPV4) || \
    !defined(TRACY_NO_BROADCAST) || !defined(TRACY_NO_CODE_TRANSFER) || !defined(TRACY_NO_CRASH_HANDLER) || \
    !defined(TRACY_NO_SYSTEM_TRACING) || !defined(TRACY_NO_CALLSTACK)
#error Incorrect Tracy diagnostic configuration
#endif
#elif defined(TRACY_ENABLE)
#error A normal backend must not enable Tracy
#endif

namespace {
HANDLE worker{};
std::atomic<bool> ready{};

DWORD WINAPI startup(void* module) {
    if (TracyIsStarted) { return 1; }
#ifdef TRACY_ENABLE
    if (!utility::profiling::start_process_lifetime_profiler(static_cast<HMODULE>(module))) { return 2; }
#endif
    ready.store(true, std::memory_order_release);
    return 0;
}
}

BOOL WINAPI DllMain(HINSTANCE module, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        worker = CreateThread(nullptr, 0, startup, module, 0, nullptr);
        return worker != nullptr;
    }
    return TRUE;
}

extern "C" __declspec(dllexport) int fixture_start() {
    if (WaitForSingleObject(worker, 5000) != WAIT_OBJECT_0) { return 1; }
    CloseHandle(worker);
    worker = nullptr;
    if (!ready.load(std::memory_order_acquire)) { return 2; }
    if (TracyIsStarted != (UEVR_EXPECT_TRACY != 0)) { return 3; }

    ZoneScopedN("UEVR test fixture");
    TracyLockable(std::recursive_mutex, lock);
#ifndef TRACY_ENABLE
    static_assert(std::is_same_v<decltype(lock), std::recursive_mutex>);
#endif
    std::scoped_lock guard{lock};
    int evaluations{};
    const auto result = UEVR_TRACY_CALL("Fixture return value", ++evaluations);
    UEVR_TRACY_CALL("Fixture void return", static_cast<void>(++evaluations));
    if (result != 1 || evaluations != 2) { return 4; }
#ifndef TRACY_ENABLE
    ZoneValue(++evaluations);
    if (evaluations != 2 || TracyIsConnected || TracyPort != 0) { return 5; }
#endif
    FrameMark;
    return 0;
}

extern "C" __declspec(dllexport) void fixture_frame() {
    ZoneScopedN("Fixture frame work");
    UEVR_TRACY_CALL("Fixture timed wait", Sleep(2));
    FrameMark;
}
