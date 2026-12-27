// dllmain
#include <windows.h>
#include <cstdint>
#include <spdlog/spdlog.h>
#include <spdlog/sinks/basic_file_sink.h>

#include <utility/Thread.hpp>

#include "Framework.hpp"

#ifdef UEVR_ENABLE_VULKAN
#include "../vulkan/Target.hpp"
#endif

#ifdef TRACY_ENABLE
#include <utility/TracyProfiling.hpp>
#endif

void startup_thread(HMODULE poc_module) {
#ifdef UEVR_ENABLE_VULKAN
    // Phase 1 observes presentation only. Do not start DX discovery in a probe session.
    if (uevr::vkprobe::is_target()) {
        OutputDebugStringA("UEVR: Vulkan probe session; no DX backend or VR submission.\n");
        return;
    }
#endif
#ifdef TRACY_ENABLE
    if (!utility::profiling::start_process_lifetime_profiler(poc_module)) {
        OutputDebugStringA("UEVR Tracy diagnostic backend: cannot pin module; refusing injection.\n");
        return;
    }
#endif
    g_framework = std::make_unique<Framework>(poc_module);
}

BOOL APIENTRY DllMain(HANDLE handle, DWORD reason, LPVOID reserved) {
    if (reason == DLL_PROCESS_ATTACH) {
        CreateThread(nullptr, 0, (LPTHREAD_START_ROUTINE)startup_thread, handle, 0, nullptr);
    }

    // The game is exiting (reserved != nullptr: ExitProcess, not FreeLibrary). Its other threads are already gone,
    // so tearing the framework down from the CRT's static destructors releases D3D objects into a driver that
    // waits on those threads forever (TEKKEN 8 Demo stayed in ~TextureContext -> dxgi -> Intel driver after quitting).
    // The OS reclaims everything anyway: leave the framework alone.
    if (reason == DLL_PROCESS_DETACH && reserved != nullptr) {
        (void)g_framework.release();
    }

    return TRUE;
}
