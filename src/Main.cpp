// dllmain
#include <windows.h>
#include <cstdint>
#include <spdlog/spdlog.h>
#include <spdlog/sinks/basic_file_sink.h>

#include <utility/Thread.hpp>

#include "Framework.hpp"

#ifdef UEVR_ENABLE_VULKAN
#include "../vulkan/Target.hpp"
namespace uevr::vkprobe {
bool reserve_layer_module(HMODULE) noexcept;
bool run_backend_view_test(HMODULE) noexcept;
}
#endif

#ifdef TRACY_ENABLE
#include <utility/TracyProfiling.hpp>
#endif

void startup_thread(HMODULE poc_module) {
#ifdef UEVR_ENABLE_VULKAN
    // Never run DX discovery in a Vulkan test process. The camera fixture
    // has its own opt-in and verifies all Shipping modules independently.
    if (uevr::vkprobe::is_target() || uevr::vkprobe::run_backend_view_test(poc_module)) {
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
#ifdef UEVR_ENABLE_VULKAN
        if (uevr::vkprobe::reserve_layer_module(static_cast<HMODULE>(handle))) return TRUE;
#endif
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
