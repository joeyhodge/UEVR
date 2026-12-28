#pragma once
#include <cwchar>
#include <windows.h>

namespace uevr::vkprobe {
enum class Startup { ordinary, quarantine, camera };
enum class ActiveRhi { unknown, vulkan, directx };

// A single startup sample of the exported Unreal RHI pointer. Never call an
// engine virtual here or treat a plugin's graphics loader as renderer proof.
inline ActiveRhi active_rhi(const void* symbol, HMODULE vk, HMODULE dx11, HMODULE dx12) noexcept {
    auto read = [](const void* p, const void*& value) noexcept {
        SIZE_T bytes{};
        return p && ReadProcessMemory(GetCurrentProcess(), p, &value, sizeof(value), &bytes) &&
               bytes == sizeof(value) && value;
    };
    const void *object{}, *vtable{}, *confirm{};
    MEMORY_BASIC_INFORMATION info{};
    if (!read(symbol,object) || !read(object,vtable) ||
        VirtualQuery(vtable,&info,sizeof(info)) != sizeof(info) ||
        info.Type != MEM_IMAGE || info.State != MEM_COMMIT || info.Protect != PAGE_READONLY ||
        !read(symbol,confirm) || object != confirm) return ActiveRhi::unknown;
    if (vk && info.AllocationBase == vk) return ActiveRhi::vulkan;
    if ((dx11 && info.AllocationBase == dx11) || (dx12 && info.AllocationBase == dx12)) return ActiveRhi::directx;
    return ActiveRhi::unknown;
}

struct StartupModules {
    bool loader{}, factory_vk{}, factory_dx{}, probe{};
    ActiveRhi active{};
};

struct LaunchFlags {
    bool vk{}, stereo{}, no_hmd{}, dx{}, null_rhi{}, sm5{}, sm6{}, other{};
    bool stereo_override{};
    static LaunchFlags parse(int argc, const wchar_t* const* argv) noexcept {
        LaunchFlags flags{};
        for (int i = 1; argv && i < argc; ++i) {
            if (!argv[i]) { flags.other=true; continue; }
            const auto eq = [&](const wchar_t* arg) { return !_wcsicmp(argv[i], arg); };
            flags.vk |= eq(L"-vulkan");
            flags.stereo |= eq(L"-emulatestereo");
            // An ini/ExecCmds override can create a stereo device without
            // the usual flag. Never try to take ownership in that case.
            for (const auto* p=argv[i];*p && !flags.stereo_override;++p) {
                flags.stereo_override = !_wcsnicmp(p,L"EnableStereoEmulation",21) ||
                    !_wcsnicmp(p,L"emulatestereo",13);
            }
            flags.no_hmd |= eq(L"-nohmd");
            flags.dx |= eq(L"-dx11") || eq(L"-dx12") || eq(L"-d3d11") || eq(L"-d3d12");
            flags.null_rhi |= eq(L"-nullrhi");
            flags.sm5 |= eq(L"-sm5");
            flags.sm6 |= eq(L"-sm6");
            flags.other |= eq(L"-opengl") || eq(L"-vr") || eq(L"-hmd");
        }
        return flags;
    }
    bool live_development(bool bootstrap=false) const noexcept {
        return camera_only(bootstrap) && sm5 != sm6;
    }
    bool camera_only(bool bootstrap=false) const noexcept {
        return vk && (bootstrap ? (!stereo && !stereo_override) : stereo) &&
               no_hmd && !dx && !null_rhi && !other && !(sm5 && sm6);
    }
};

// Only the opt-in Vulkan build calls this. DXGI, D3D12 and the Vulkan loader
// alone can all belong to overlays; none identifies Unreal's active RHI.
inline Startup startup_route(StartupModules loaded, int argc, const wchar_t* const* argv,
                             bool verified_device=false) noexcept {
    if (!argv || argc < 1) return loaded.factory_vk || loaded.probe ? Startup::quarantine : Startup::ordinary;
    const auto args = LaunchFlags::parse(argc, argv);
    // Epic can drop inherited environment variables or relaunch with an
    // ini-selected RHI. Never arm camera callbacks on module presence alone.
    if (loaded.probe) return Startup::quarantine;
    if (loaded.active == ActiveRhi::directx) return args.vk ? Startup::quarantine : Startup::ordinary;
    if (!args.vk) return loaded.active == ActiveRhi::vulkan || (loaded.factory_vk && (!args.dx || !loaded.factory_dx))
        ? Startup::quarantine : Startup::ordinary;
    // Explicit Vulkan also applies before the loader or the RHI is resident.
    if (loaded.active != ActiveRhi::vulkan || !loaded.loader || !loaded.factory_vk ||
        !args.camera_only(verified_device)) return Startup::quarantine;
    return Startup::camera;
}
} // namespace uevr::vkprobe
