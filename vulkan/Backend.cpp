#include "NativeTracking.hpp"
#include "FactoryCamera.hpp"
#include "FactoryMarkers.hpp"
#include "Startup.hpp"
#include "Target.hpp"
#include <shellapi.h>

namespace uevr::vkprobe {
namespace {
HMODULE layer_module{};

bool on(const wchar_t* key) noexcept {
    wchar_t value[2]{};
    return GetEnvironmentVariableW(key,value,2)==1 && value[0]==L'1';
}

struct Module {
    HMODULE handle{};
    explicit Module(const wchar_t* name) noexcept { if (name) GetModuleHandleExW(0,name,&handle); }
    ~Module() { if (handle) FreeLibrary(handle); }
    uintptr_t address() const noexcept { return uintptr_t(handle); }
};
Startup startup() noexcept {
    // Both stores use modular Unreal. Steam can be identified for routing,
    // but is NOT authorized by the Epic-only binary layout below.
    const bool epic = GetModuleHandleW(L"FactoryGameEGS-Win64-Shipping.exe") != nullptr;
    const bool steam = GetModuleHandleW(L"FactoryGameSteam-Win64-Shipping.exe") != nullptr;
    HMODULE vk{}, dx11{}, dx12{};
    ActiveRhi active{};
    if (epic != steam) {
        Module rhi{epic ? L"FactoryGameEGS-RHI-Win64-Shipping.dll" : L"FactoryGameSteam-RHI-Win64-Shipping.dll"};
        vk = GetModuleHandleW(epic ? L"FactoryGameEGS-VulkanRHI-Win64-Shipping.dll" : L"FactoryGameSteam-VulkanRHI-Win64-Shipping.dll");
        dx11 = GetModuleHandleW(epic ? L"FactoryGameEGS-D3D11RHI-Win64-Shipping.dll" : L"FactoryGameSteam-D3D11RHI-Win64-Shipping.dll");
        dx12 = GetModuleHandleW(epic ? L"FactoryGameEGS-D3D12RHI-Win64-Shipping.dll" : L"FactoryGameSteam-D3D12RHI-Win64-Shipping.dll");
        if (rhi.handle && vk) {
            const auto symbol = GetProcAddress(rhi.handle,"?GDynamicRHI@@3PEAVFDynamicRHI@@EA");
            active = active_rhi(reinterpret_cast<const void*>(symbol),vk,dx11,dx12);
        }
    }
    const StartupModules modules{
        GetModuleHandleW(L"vulkan-1.dll") != nullptr,
        vk != nullptr, dx11 || dx12, GetModuleHandleW(L"UEVRVulkanProbe.dll") != nullptr,
        active
    };
    int n{};
    auto** args = CommandLineToArgvW(GetCommandLineW(),&n);
    const auto created=layer_module && StereoStartup::get().state.load()==StereoStartup::State::created;
    const auto route = startup_route(modules, n, args,created);
    if (args) LocalFree(args);
    return route == Startup::camera && !epic ? Startup::quarantine : route;
}

// Epic can relaunch without any of the launcher's environment. Read only
// the transient test token next to this specific DLL, never the game cwd.
bool open_test(HMODULE module, LiveChannel& ipc) noexcept {
    wchar_t path[MAX_PATH]{};
    const auto n=GetModuleFileNameW(module,path,MAX_PATH);
    if (!n || n>=MAX_PATH) return false;
    auto* leaf=std::wcsrchr(path,L'\\');
    constexpr wchar_t token[]=L"UEVRVulkanCamera.test";
    if (!leaf || size_t(leaf+1-path)+std::size(token)>MAX_PATH) return false;
    std::memcpy(leaf+1,token,sizeof(token));
    const auto file=CreateFileW(path,GENERIC_READ,FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE,
                                nullptr,OPEN_EXISTING,FILE_FLAG_OPEN_REPARSE_POINT,nullptr);
    if (file==INVALID_HANDLE_VALUE) return false;
    wchar_t nonce[33]{};
    DWORD read{};
    const bool ok=GetFileType(file)==FILE_TYPE_DISK &&
        ReadFile(file,nonce,sizeof(nonce),&read,nullptr) && read==32*sizeof(wchar_t);
    CloseHandle(file);
    return ok && ipc.open(nonce);
}
}

// DllMain: identify only the reserved copy, without parsing the command
// line, opening the channel or starting a worker during loader discovery.
bool reserve_layer_module(HMODULE module) noexcept {
    wchar_t path[1024]{};
    const auto n = GetModuleFileNameW(module, path, DWORD(std::size(path)));
    if (!n || n >= std::size(path)) return true;
    auto* leaf = std::wcsrchr(path, L'\\');
    if (!leaf || _wcsicmp(leaf + 1, L"UEVRBackendVulkan.dll")) return false;
    layer_module = module;
    return true;
}

bool factory_observer_requested() noexcept {
    // Epic's child processes can inherit the explicit layer. Non-targets
    // negotiate pass-through only; Log::attach and prepare both check the
    // exact executable. Never use the generic snapshot or live paths.
    return layer_module && on(L"UEVR_VULKAN_BACKEND_LAYER") && on(L"UEVR_VULKAN_FACTORY_CAMERA") &&
           on(L"UEVR_VULKAN_CLASSIC") && on(L"UEVR_VULKAN_TRACE_SLATE") &&
           on(L"UEVR_VULKAN_TRANSFERS") && on(L"UEVR_VULKAN_IMAGE_NAMES") &&
           !GetEnvironmentVariableW(L"UEVR_VULKAN_SNAPSHOT_AFTER",nullptr,0) &&
           !GetEnvironmentVariableW(L"UEVR_VULKAN_LIVE",nullptr,0) &&
           !on(L"UEVR_VULKAN_TRACK") && !on(L"UEVR_VULKAN_GPU");
}

bool backend_layer_requested() noexcept {
    if (on(L"UEVR_VULKAN_FACTORY_CAMERA")) return factory_observer_requested();
    if (!layer_module || !on(L"UEVR_VULKAN_BACKEND_LAYER") || !on(L"UEVR_VULKAN_TRACK") ||
        !on(L"UEVR_VULKAN_GPU") || !is_target() ||
        GetEnvironmentVariableW(L"UEVR_VULKAN_LIVE", nullptr, 0) != 33 ||
        GetModuleHandleW(L"UEVRVulkanProbe.dll") || GetModuleHandleW(L"UEVRBackend.dll") ||
        GetModuleHandleW(L"UnrealGame.exe") != GetModuleHandleW(nullptr)) return false;
    int n{};
    auto** args = CommandLineToArgvW(GetCommandLineW(), &n);
    const auto flags = LaunchFlags::parse(n, args);
    if (args) LocalFree(args);
    return flags.live_development(StereoStartup::requested()) &&
           StereoLayout::development(uintptr_t(GetModuleHandleW(nullptr))).ready();
}

// Only a claimed, GPU-backed, new session can take the camera. The
// camera-only Shipping fixture cannot be promoted to an image stream.
bool start_backend_tracking(LiveFrame& frame) noexcept {
    if (on(L"UEVR_VULKAN_FACTORY_CAMERA") || frame.owner != LONG(GetCurrentProcessId()) || frame.tracking || frame.camera_test ||
        frame.gpu_ready || frame.serial || !frame.offer.size || frame.state != LiveFrame::available ||
        !backend_layer_requested()) return false;
    const auto exe = uintptr_t(GetModuleHandleW(nullptr));
    const auto layout=StereoLayout::development(exe);
    auto& t=NativeTracking::get();
    if (!t.start(frame,exe,layout,exe)) return false;
    if (!StereoStartup::requested() || StereoStartup::get().arm(layout,exe,false)) return true;
    t.retire();
    return false;
}

// Runs on a control thread, never under loader or observation locks.
// No compositor submission here: an engine camera is not an image fence.
static void camera_exercise(HMODULE module,FactoryCamera* observer) noexcept {
    LiveChannel ipc;
    if (!open_test(module,ipc)) return;
    auto& f = *ipc.frame;
    auto* capture=observer ? observer->frames.get() : nullptr;
    const bool continuous=LiveFrame::host_requested();
    if (f.camera_test!=(capture ? 2 : 1) || f.camera_pid!=GetCurrentProcessId() || f.stopped() || f.tracking ||
        (capture && (!observer->correlate || !on(L"UEVR_VULKAN_FACTORY_PLANES"))) ||
        f.factory_gpu!=unsigned(capture && capture->output.enabled()) ||
        f.gpu_ready || f.offer.size || f.serial || f.transfer_serial || f.state!=LiveFrame::available ||
        InterlockedCompareExchange(&f.owner, LONG(GetCurrentProcessId()),0)) return;
    if (!f.negotiate(continuous,capture && capture->output.enabled() &&
            StereoStartup::get().state.load()==StereoStartup::State::created)) { f.close(); return; }
    if (capture) {
        capture->continuous=continuous;
        capture->split=continuous && LiveFrame::split(f.backend_version);
    }
    Module engine{L"FactoryGameEGS-Engine-Win64-Shipping.dll"};
    Module core{L"FactoryGameEGS-Core-Win64-Shipping.dll"};
    Module rhi{L"FactoryGameEGS-VulkanRHI-Win64-Shipping.dll"};
    const auto layout = StereoLayout::factory(uintptr_t(GetModuleHandleW(nullptr)),
        engine.address(),core.address(),rhi.address());
    const bool correlate=observer && observer->correlate;
    Module slate{correlate ? L"FactoryGameEGS-SlateRHIRenderer-Win64-Shipping.dll" : nullptr};
    Module commands{correlate ? L"FactoryGameEGS-RHI-Win64-Shipping.dll" : nullptr};
    Module renderer{LiveFrame::receipts(f.backend_version) ? L"FactoryGameEGS-Renderer-Win64-Shipping.dll" : nullptr};
    auto& adapter = NativeTracking::get();
    if (!layout.ready() || (observer && (observer->stopping.load() || core.handle!=observer->core)) ||
        (correlate && !FactoryMarkers::verified(slate.address(),commands.address(),engine.address(),core.address())) ||
        (capture && !capture->prepare(f,ipc.lease)) ||
        !adapter.start(f,engine.address(),layout,renderer.address())) {
        if (correlate) FactoryCamera::report({},false,false);
        InterlockedExchange(&f.tracking,-1);
        f.close();
        return;
    }
    FactoryMarkers markers;
    if (correlate && !markers.install(slate.address(),commands.address(),engine.address(),core.address())) {
        const bool restored=adapter.retire();
        FactoryCamera::report({},false,restored);
        InterlockedExchange(&f.tracking,restored ? -1 : -2);
        f.close();
        return;
    }
    if (observer) observer->active.store(true);
    if (capture) capture->armed.store(true);
    // The control process owns the timeout as well. Never let a crashed
    // simulator leave a camera override running indefinitely.
    const auto start = GetTickCount64();
    while (!f.stopped() && (!observer || !observer->stopping.load()) &&
           (continuous ? f.alive(GetTickCount64()) : GetTickCount64()-start < 45000)) {
        if (capture) capture->poll(f);
        Sleep(capture ? 1 : 20);
    }
    if (capture) capture->armed.store(false);
    if (observer) observer->active.store(false);
    const bool imports_restored=!correlate || markers.retire();
    const bool restored=adapter.retire() && imports_restored;
    if (correlate && !continuous) FactoryCamera::report(FactoryMarkers::timeline.finish(),true,restored);
    if (capture) FactoryCamera::results(*capture,restored);
    InterlockedExchange(&f.tracking,restored ? 2 : -2);
    f.close();
}

bool run_backend_view_test(HMODULE module) noexcept {
    const auto route=startup();
    if (route!=Startup::camera) return route==Startup::quarantine;
    camera_exercise(module,nullptr);
    return true;
}

bool FactoryCamera::prepare() noexcept {
    if (!factory_observer_requested() || !is_target() || trigger || core ||
        GetModuleHandleW(L"FactoryGameEGS-Win64-Shipping.exe")!=GetModuleHandleW(nullptr) ||
        GetModuleHandleW(L"UEVRVulkanProbe.dll") || GetModuleHandleW(L"UEVRBackend.dll") ||
        !GetModuleHandleExW(0,L"FactoryGameEGS-Core-Win64-Shipping.dll",&core)) return false;
    Module engine{L"FactoryGameEGS-Engine-Win64-Shipping.dll"};
    Module vk{L"FactoryGameEGS-VulkanRHI-Win64-Shipping.dll"};
    const auto layout=StereoLayout::factory(uintptr_t(GetModuleHandleW(nullptr)),
        engine.address(),uintptr_t(core),vk.address());
    if (!layout.ready()) return false;
    render_thread=reinterpret_cast<const volatile DWORD*>(GetProcAddress(core,"?GRenderThreadId@@3IA"));
    render_frame=reinterpret_cast<const volatile uint64_t*>(GetProcAddress(core,"?GFrameCounterRenderThread@@3_KA"));
    if (uintptr_t(render_thread)!=uintptr_t(core)+0x823364 ||
        uintptr_t(render_frame)!=uintptr_t(core)+0x823348) return false;

    correlate=on(L"UEVR_VULKAN_PRESENT_MARKERS");
    const bool bootstrap=StereoStartup::requested();
    const bool host=LiveFrame::host_requested();
    if (host && (!bootstrap || !frames || !frames->output.enabled())) return false;
    if (bootstrap) {
        int n{};
        auto** args=CommandLineToArgvW(GetCommandLineW(),&n);
        const auto flags=LaunchFlags::parse(n,args);
        if (args) LocalFree(args);
        if (!frames || !correlate || !flags.camera_only(true)) return false;
    }
    wchar_t name[64]{};
    swprintf_s(name,L"Local\\UEVR_Vulkan_Camera_%lu",GetCurrentProcessId());
    auto event=CreateEventW(nullptr,TRUE,FALSE,name);
    if (!event) return false;
    if (GetLastError()==ERROR_ALREADY_EXISTS) { CloseHandle(event); return false; }
    trigger=event;
    try {
        worker=std::thread([this,bootstrap,layout,host] {
            if (bootstrap) {
                // The game's module is not mapped yet at vkCreateDevice.
                // Wait only on this control worker. Never call the engine
                // from here, or fall back to late stereo activation.
                Module engine{L"FactoryGameEGS-Engine-Win64-Shipping.dll"};
                HMODULE fg{};
                const auto start=GetTickCount64();
                while (!stopping.load() && GetTickCount64()-start<60000) {
                    if (GetModuleHandleExW(0,L"FactoryGameEGS-FactoryGame-Win64-Shipping.dll",&fg)) break;
                    Sleep(20);
                }
                auto& init=StereoStartup::get();
                if (fg && !stopping.load() && engine.address() && layout.vtable==engine.address()+0x1c70388 &&
                    init.arm(layout,engine.address(),true)) {
                    while (!stopping.load() && GetTickCount64()-start<120000) {
                        const auto state=init.state.load();
                        if (state!=StereoStartup::State::armed && state!=StereoStartup::State::starting) break;
                        Sleep(20);
                    }
                    init.cancel();
                }
                if (fg) FreeLibrary(fg);
                report_startup(unsigned(init.state.load()));
                if (init.state.load()!=StereoStartup::State::created || stopping.load()) return;
            }
            // No polling the file system or doing symbol work on a draw.
            // A signal alone is insufficient: require a fresh, PID-bound
            // camera-only lease and the actual Vulkan RHI when activated.
            if (wait_for_request(host) && host==LiveFrame::host_requested() &&
                factory_observer_requested() && is_target() && !GetModuleHandleW(L"UEVRBackend.dll") &&
                startup()==Startup::camera && !stopping.load())
                camera_exercise(layer_module,this);
        });
    } catch (...) { return false; }
    return true;
}
} // namespace uevr::vkprobe
