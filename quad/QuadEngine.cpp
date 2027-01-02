#include <Windows.h>

#include <algorithm>
#include <cmath>
#include <cstddef>

#include <sdk/DiscoveryMemory.hpp>
#include <sdk/CVar.hpp>
#include <sdk/FName.hpp>
#include <sdk/UE59ViewLayout.hpp>
#include <sdk/Utility.hpp>
#include <utility/Module.hpp>

#include "QuadEngine.hpp"
#include "mods/vr/UE584Development.hpp"
#include "mods/vr/UE59D3D12PresentState.hpp"
#include "QuadImage.hpp"
#include "Quad52.hpp"
#include "Quad532.hpp"
#include "Quad54.hpp"
#include "QuadLinkCommon.hpp"
#include "QuadTemporal.hpp"
#include "Quad57.hpp"
#include "Quad427.hpp"
#include "Quad427Optics.hpp"

namespace uevr::quadview {
bool install_renderer_adapter(const EngineAdapter& adapter, bool planar);
bool prepare_linked52(const EngineAdapter& adapter);
bool prepare_linked57(const EngineAdapter& adapter);
namespace {

constexpr EngineAdapter stock_development{
    .image = Image::development58,
    .count_return_rva = 0x54d19d4,
    .view_constructor_rva = 0x5e36770,
    .viewport_subobject = 0x28,
    .screen_percentage = 0x178,
    .family_offset = 0x8,
    .state_offset = 0x10,
    .eye_offset = ue58_native::eye_index_offset,
    .pass_offset = ue58_native::pass_offset,
    .unconstrained_offset = ue58_native::unconstrained_offset,
    .constrained_offset = ue58_native::constrained_offset,
    .projection_offset = 0xdb0,
    // FViewMatrices::ViewOrigin, not the unshifted FSceneView::ViewLocation.
    .origin_offset = 0x3c0 + 0x898,
    .primary_pass = 1,
    .secondary_pass = 2,
};

constexpr EngineAdapter development59{
    .image = Image::development59,
    .count_return_rva = 0x5341454,
    .view_constructor_rva = 0x5bed470,
    .viewport_subobject = 0x28,
    .screen_percentage = 0x178,
    .family_offset = 0x8,
    .state_offset = 0x10,
    .eye_offset = sdk::ue59::view_layout.eye,
    .pass_offset = sdk::ue59::view_layout.pass,
    .unconstrained_offset = sdk::ue59::view_layout.unconstrained,
    .constrained_offset = sdk::ue59::view_layout.constrained,
    .projection_offset = 0xdc0,
    .origin_offset = 0x3d0 + 0x898,
    .primary_pass = 1,
    .secondary_pass = 2,
};

constexpr auto shipping59 = [] {
    auto adapter = development59;
    adapter.image = Image::shipping59;
    adapter.count_return_rva = 0x2af6d3e;
    adapter.view_constructor_rva = 0x2f6b5b0;
    adapter.screen_percentage = 0x168;
    return adapter;
}();

const EngineAdapter* reviewed_image() {
    static const auto file = sdk::get_file_version_info();
    static const auto* const reviewed = []() -> const EngineAdapter* {
        const auto image = reinterpret_cast<uintptr_t>(utility::get_executable());
        const auto memory = sdk::discovery::process_memory();
        const auto read = [&](uintptr_t address, auto& value) { return memory.load(address, value); };
        const bool product = shipping427::product_metadata(HIWORD(file.dwFileVersionMS));
        if (product || version_matches(Image::shipping427,HIWORD(file.dwFileVersionMS),LOWORD(file.dwFileVersionMS),
                HIWORD(file.dwFileVersionLS))) {
            static const auto result = shipping427::discover(image,utility::get_module_size(utility::get_executable()).value_or(0),
                [&](uintptr_t p, void* out, size_t n) { return memory.read(memory.context,p,out,n); },
                product ? unwind::Sections::primary_image : unwind::Sections::standard);
            return result ? &*result : nullptr;
        }
        if (version_matches(Image::shipping52,HIWORD(file.dwFileVersionMS),LOWORD(file.dwFileVersionMS),
                            HIWORD(file.dwFileVersionLS))) {
            static const auto result = shipping52::discover(image,utility::get_module_size(utility::get_executable()).value_or(0),
                [&](uintptr_t p, void* out, size_t n) { return memory.read(memory.context,p,out,n); });
            return result ? &*result : nullptr;
        }
        if (shipping532::applicable(HIWORD(file.dwFileVersionMS),LOWORD(file.dwFileVersionMS),
                                   HIWORD(file.dwFileVersionLS))) {
            static const auto result = shipping532::discover(image,utility::get_module_size(utility::get_executable()).value_or(0),
                [&](uintptr_t p, void* out, size_t n) { return memory.read(memory.context,p,out,n); });
            return result ? &*result : nullptr;
        }
        if (version_matches(Image::shipping542,HIWORD(file.dwFileVersionMS),LOWORD(file.dwFileVersionMS),
                            HIWORD(file.dwFileVersionLS))) {
            static const auto result = shipping54::discover<Image::shipping542>(image,utility::get_module_size(utility::get_executable()).value_or(0),
                [&](uintptr_t p, void* out, size_t n) { return memory.read(memory.context,p,out,n); });
            return result ? &*result : nullptr;
        }
        if (version_matches(Image::shipping544,HIWORD(file.dwFileVersionMS),LOWORD(file.dwFileVersionMS),
                            HIWORD(file.dwFileVersionLS))) {
            static const auto result = shipping54::discover<Image::shipping544>(image,utility::get_module_size(utility::get_executable()).value_or(0),
                [&](uintptr_t p, void* out, size_t n) { return memory.read(memory.context,p,out,n); });
            return result ? &*result : nullptr;
        }
        if (version_matches(Image::shipping57,HIWORD(file.dwFileVersionMS),LOWORD(file.dwFileVersionMS),
                            HIWORD(file.dwFileVersionLS))) {
            // Cold opt-in discovery only. Never enumerate code or unwind records in Draw or Present.
            static const auto result = shipping57::discover(image,utility::get_module_size(utility::get_executable()).value_or(0),
                [&](uintptr_t p, void* out, size_t n) { return memory.read(memory.context,p,out,n); });
            return result ? &*result : nullptr;
        }
        if (image_contract::matches_shipping59(image,read)) {
            return image_contract::shipping_draw59(image,read) ? &shipping59 : nullptr;
        }
        const bool newer = image_contract::matches59(image, read);
        if (!newer && !ue584_development::matches_development_image(image, read)) { return nullptr; }
        const auto* adapter = newer ? &development59 : &stock_development;
        // CalcSceneViewInitOptions grows (index + 1 - Num) before indexing
        // the LocalPlayer view states. Do not borrow a legacy PostInit ABI.
        constexpr std::array<uint8_t, 32> lazy_growth{
            0x41, 0x83, 0xff, 0xff, 0x48, 0x8d, 0x96, 0xd8, 0x00, 0x00, 0x00, 0x45, 0x8b, 0xe5,
            0x48, 0x8d, 0xbe, 0xd0, 0x00, 0x00, 0x00, 0x45, 0x0f, 0x45, 0xe7, 0x41, 0x8b, 0xcc,
            0x2b, 0x0a, 0xff, 0xc1};
        std::array<uint8_t, lazy_growth.size()> growth{};
        constexpr std::array<uint8_t, 10> count_call{0x40, 0x0f, 0xb6, 0xd7, 0x48, 0x8b, 0x01, 0xff, 0x50, 0x20};
        std::array<uint8_t, count_call.size()> call{};
        // The Draw anchor can be found before the SDK resolves its secondary
        // vtable. This binary calls the owner through [this-0x28] in Draw.
        constexpr std::array<uint8_t,14> dispatch_owner{
            0x48,0x8b,0x46,0xd8,0x48,0x8d,0x4e,0xd8,0xff,0x90,0x70,0x01,0x00,0x00};
        std::array<uint8_t,dispatch_owner.size()> owner{};
        // Both store the driver at +178h. The stack base changed by 16 in 5.9.
        const bool wide = newer ?
            image_contract::witness(read,image+0x53408e4,{0x48,0x8d,0x8d,0x50,5,0,0}) &&
            image_contract::witness(read,image+0x5342393,{0x48,0x89,0x9d,0xc8,6,0,0}) :
            image_contract::witness(read,image+0x54d0e04,{0x48,0x8d,0x8d,0x40,5,0,0}) &&
            image_contract::witness(read,image+0x54d290f,{0x48,0x89,0x9d,0xb8,6,0,0});
        return wide && read(image + (newer ? 0x5340815 : 0x54d0d35), owner) && owner == dispatch_owner &&
            read(image + (newer ? 0x560d56e : 0x57879ee), growth) && growth == lazy_growth &&
            read(image + adapter->count_return_rva - count_call.size(), call) && call == count_call ? adapter : nullptr;
    }();
    if (!reviewed) { return nullptr; }
    // Both legacy routes completed their own version and layout proof in
    // discover(). Product metadata must never authorize any other adapter.
    if (reviewed->legacy_passes()) { return reviewed; }
    return version_matches(reviewed->image, HIWORD(file.dwFileVersionMS), LOWORD(file.dwFileVersionMS),
        HIWORD(file.dwFileVersionLS)) ? reviewed : nullptr;
}

} // namespace

bool verified_legacy_device(uintptr_t device) {
    // UEVR shadows the device vtable. Verify the actual, unhooked pass
    // mapping slots on the device used by this Draw, not a table by name.
    const auto memory = sdk::discovery::process_memory();
    uintptr_t table{};
    shipping427::Mapping live{};
    if (!memory.load(device,table) || !table || table > UINTPTR_MAX - 80 ||
        !memory.load(table+5*sizeof(uintptr_t),live)) { return false; }
    static const auto reviewed = [&]() -> std::optional<shipping427::Mapping> {
        const auto base = reinterpret_cast<uintptr_t>(utility::get_executable());
        const auto size = utility::get_module_size(utility::get_executable()).value_or(0);
        if (!shipping427::mapping(live,[&](uintptr_t address, auto& bytes) {
            return address >= base && size >= sizeof(bytes) && address-base <= size-sizeof(bytes) &&
                sdk::discovery::executable_image(nullptr,address,sizeof(bytes)) && memory.load(address,bytes);
        })) { return {}; }
        return live;
    }();
    return reviewed && live == *reviewed;
}

Lighting linked_lighting() noexcept { return linked_detail::state.load(std::memory_order_acquire); }

const char* presentation_blocker(const EngineAdapter& adapter) {
    if (!adapter.direct_bootstrap()) { return nullptr; }
    // Called only on the initial D3D12 Present, before the API layer is
    // prepared. Reject here to retain normal stereo rather than UI alone.
    // This is not a substitute for the per-submission resource checks.
    const auto base = reinterpret_cast<uintptr_t>(utility::get_executable());
    const auto caller = ue59_present_state::present_caller;
    const auto& path = adapter.direct;
    if (caller && caller != base+path.dxgi_return) {
        MEMORY_BASIC_INFORMATION info{};
        if (VirtualQuery(reinterpret_cast<void*>(caller),&info,sizeof(info)) && info.AllocationBase &&
            (info.AllocationBase == GetModuleHandleW(L"amd_fidelityfx_dx12.dll") ||
             info.AllocationBase == GetModuleHandleW(L"amd_fidelityfx_framegeneration_dx12.dll"))) {
            return "Native: FidelityFX proxy Present. Disable frame generation and set "
                   "r.FidelityFX.FI.OverrideSwapChainDX12=0 in Engine.ini [SystemSettings], then restart.";
        }
    }
    std::array<void*,64> stack{};
    const auto depth = RtlCaptureStackBackTrace(0,static_cast<DWORD>(stack.size()),stack.data(),nullptr);
    uint32_t gpu_count{};
    if (!path.gpu_count || !sdk::discovery::process_memory().load(base+path.gpu_count,gpu_count) ||
        !shipping532::direct_start(path,base,caller,std::span{stack}.first(depth),gpu_count)) {
        return "Native: needs a verified direct D3D12 Present on one GPU. Check frame generation or overlays.";
    }
    return nullptr;
}

const char* project_blocker(bool request_linked, bool automatic_exposure) {
    // Read-only shader setting. Never change it or infer that an actor is present.
    const auto clip = sdk::get_cvar_int(L"Renderer", L"r.AllowGlobalClipPlane");
    // Lumen does not require the global clip plane. Only the planar
    // remapper needs that project's visibility and uniform hooks.
    const auto* adapter = verified_engine_adapter();
    if (auto reason = planar_blocker(clip, clip == 1 && adapter && install_renderer_adapter(*adapter, true))) {
        return reason;
    }
    if (clip == 0 && automatic_exposure && adapter && adapter->legacy_passes() &&
        !install_renderer_adapter(*adapter, false)) {
        return "Native: UE4.27 automatic exposure requires verified renderer copies";
    }
    if (request_linked && adapter && adapter->image == Image::shipping52) {
        if (clip != 0 || !prepare_linked52(*adapter)) {
            return "Native: unverified UE5.2 linked renderer. Disable linked lighting and restart.";
        }
    } else if (request_linked && (!adapter || adapter->image != Image::shipping57 || !prepare_linked57(*adapter))) {
        return "Native: linked lighting requires a verified UE5.7 Shipping renderer. Disable it and restart.";
    }
    return nullptr;
}

namespace {
// The regular numeric getters can return 0 when UE5.4's tagged interface
// isn't ready. Zero would accidentally approve several incompatible modes.
// Keep a registration, not a cached value, and reject a changed owner.
struct Registration54 {
    sdk::IConsoleVariable** registration{};
    sdk::IConsoleVariable* owner{};

    Registration54(const wchar_t* module, const wchar_t* name) {
        if (const auto* manager = sdk::FConsoleManager::get()) {
            const auto object = manager->find(name);
            if (object) {
                // Once, on the game thread. Avoid sharing the SDK's mutable
                // name cache with console edits on other threads.
                registration = sdk::find_cvar(module,name);
                owner = static_cast<sdk::IConsoleVariable*>(object);
                if (!verify()) { owner = nullptr; }
            }
        }
    }

    bool verify() const {
        __try {
            // Ask UESDK to establish the vtable once, not on each failed
            // game-thread read. TryGet below never scans for a new index.
            return registration && *registration == owner && !owner->AsCommand() && *registration == owner;
        } __except(EXCEPTION_EXECUTE_HANDLER) { return false; }
    }

    template<class T>
    std::optional<T> read(std::optional<T> (sdk::IConsoleVariable::*get)()) const {
        __try {
            if (!owner || !registration || *registration != owner) { return {}; }
            return (owner->*get)();
        } __except(EXCEPTION_EXECUTE_HANDLER) { return {}; }
    }
};

struct Settings54 {
    Registration54 aa{L"Engine",L"r.AntiAliasingMethod"};
    Registration54 taau{L"Engine",L"r.TemporalAA.Upsampling"};
    Registration54 stereo{L"Engine",L"vr.InstancedStereo"};
    Registration54 multiview{L"Engine",L"vr.MobileMultiView"};
    Registration54 dynamic{L"Engine",L"r.DynamicRes.OperationMode"};
    Registration54 exposure{L"Renderer",L"r.EyeAdaptationQuality"};
    Registration54 percentage{L"Engine",L"r.ScreenPercentage"};
    Registration54 clip{L"Renderer",L"r.AllowGlobalClipPlane"};
};
}

const char* settings_blocker(const EngineAdapter& adapter, bool& shared_exposure, int* requested_aa, bool qualifying) {
    using S = PreviewSetting;
    const auto check = preview_setting_blocker;
    const Settings54* deferred{};
    if (adapter.deferred_settings()) {
        if (!sdk::FName::s_checked_case_preserving.load(std::memory_order_acquire)) {
            return "Native: waiting for UE5.4 console ABI verification";
        }
        static const Settings54 settings{};
        deferred = &settings;
        // Read-only project setting. Only install the complete optional
        // group after tagged CVar verification, before the first Native draw.
        if (qualifying) {
            const auto clip=settings.clip.read(&sdk::IConsoleVariable::TryGetInt);
            if (auto p = planar_blocker(clip,clip == 1 && adapter.image == Image::shipping542 &&
                    adapter.planar.construct && install_renderer_adapter(adapter,true))) { return p; }
        }
    }
    const auto integer = [deferred](Registration54 Settings54::*slot, const wchar_t* name, const wchar_t* module = L"Engine") {
        return deferred ? (deferred->*slot).read(&sdk::IConsoleVariable::TryGetInt) : sdk::get_cvar_int(module,name);
    };
    if (adapter.legacy_passes()) {
        const auto aa = sdk::get_cvar_int(L"Engine", L"r.DefaultFeature.AntiAliasing");
        if (!shipping427::allow_aa(aa, adapter.legacy_optics,
                aa == 2 ? sdk::get_cvar_int(L"Engine", L"r.TemporalAA.Upsampling") : std::nullopt)) {
            return "Native: UE4.27 needs Off, FXAA or verified TAA without temporal upsampling";
        }
        if (requested_aa) { *requested_aa = *aa; }
    } else {
        const auto aa = integer(&Settings54::aa,L"r.AntiAliasingMethod");
        if (adapter.temporal_capable() && temporal::mode(aa.value_or(-1))) {
            // Once active, check the resolved method on both threads instead
            // of looking up an extra CVar by name on every Draw.
            if (qualifying && *aa == 2 && integer(&Settings54::taau,L"r.TemporalAA.Upsampling") != 0) {
                return "Native: Quad TAA requires r.TemporalAA.Upsampling=0, not TAAU";
            }
        } else if (auto p = check(S::anti_aliasing, aa)) { return p; }
        if (requested_aa) { *requested_aa = *aa; }
    }
    if (auto p = check(S::instanced_stereo, integer(&Settings54::stereo,L"vr.InstancedStereo"))) { return p; }
    if (auto p = check(S::mobile_multiview, integer(&Settings54::multiview,L"vr.MobileMultiView"))) { return p; }
    if (auto p = check(S::dynamic_resolution, integer(&Settings54::dynamic,L"r.DynamicRes.OperationMode"))) { return p; }
    const auto quality = integer(&Settings54::exposure,L"r.EyeAdaptationQuality",L"Renderer");
    shared_exposure = adapter.indexed_pairs() ? quality == 2 :
        adapter.legacy_passes() ? adapter.legacy_optics && quality == 2 :
        adapter.local_view_return_rva && adapter.exposure_offset && quality && *quality >= 1 && *quality <= 3;
    if (!shared_exposure) {
        if (auto p = check(S::eye_adaptation, quality)) { return p; }
    }
    return check(S::screen_percentage, deferred ? deferred->percentage.read(&sdk::IConsoleVariable::TryGetFloat) :
        sdk::get_cvar_float(L"Engine", L"r.ScreenPercentage"));
}

const EngineAdapter* verified_engine_adapter() {
    const auto* adapter = reviewed_image();
    if (!adapter) { return nullptr; }
    if (adapter->legacy_passes()) { return adapter; }
    const auto base = reinterpret_cast<uintptr_t>(utility::get_executable());
    const auto ctor = base + adapter->view_constructor_rva;
    const auto memory = sdk::discovery::process_memory();
    if (adapter->image == Image::shipping52) {
        return shipping52::constructor(ctor, [&](uintptr_t p, auto& dst) { return memory.load(p, dst); }) ?
            adapter : nullptr;
    }
    if (adapter->image == Image::shipping532) {
        return shipping532::constructor(ctor, [&](uintptr_t p, auto& dst) { return memory.load(p, dst); }) ?
            adapter : nullptr;
    }
    if (adapter->reviewed54()) {
        const auto code = [&](uintptr_t p, auto& dst) { return memory.load(p, dst); };
        const bool match = adapter->image == Image::shipping542 ?
            shipping54::constructor<Image::shipping542>(ctor,code) : shipping54::constructor<Image::shipping544>(ctor,code);
        return match ? adapter : nullptr;
    }
    if (adapter->direct.dxgi_return) {
        return shipping57::constructor(ctor, [&](uintptr_t p, auto& dst) { return memory.load(p, dst); }, adapter->shape57) ?
            adapter : nullptr;
    }
    const bool valid = adapter != &stock_development ?
        image_contract::constructor59(ctor, [&](uintptr_t p, auto& dst) { return memory.load(p, dst); }) :
        ue584_development::view_layout(memory, ctor);
    return valid ? adapter : nullptr;
}

} // namespace uevr::quadview
