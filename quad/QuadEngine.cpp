#include <Windows.h>

#include <algorithm>
#include <cmath>
#include <cstddef>

#include <sdk/DiscoveryMemory.hpp>
#include <sdk/CVar.hpp>
#include <utility/Module.hpp>

#include "QuadEngine.hpp"
#include "mods/vr/UE584Development.hpp"
#include "mods/vr/UE584DevelopmentImage.hpp"

namespace uevr::quadview {
namespace {
constexpr EngineAdapter stock_development{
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

bool reviewed_development_image() {
    static const bool reviewed = [] {
        const auto image = reinterpret_cast<uintptr_t>(utility::get_executable());
        const auto memory = sdk::discovery::process_memory();
        if (!ue584_development::matches_development_image(image, [&](uintptr_t address, auto& value) {
            return memory.load(address, value);
        })) { return false; }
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
        // Development has the wide family. Draw constructs it at rbp+540h,
        // then stores its screen-percentage driver at rbp+6b8h.
        constexpr std::array<uint8_t,7> family_base{0x48,0x8d,0x8d,0x40,0x05,0,0};
        constexpr std::array<uint8_t,7> driver{0x48,0x89,0x9d,0xb8,0x06,0,0};
        std::array<uint8_t,7> probe{};
        return memory.load(image + 0x54d0e04, probe) && probe == family_base &&
            memory.load(image + 0x54d290f, probe) && probe == driver &&
            memory.load(image + 0x54d0d35, owner) && owner == dispatch_owner &&
            memory.load(image + 0x57879ee, growth) && growth == lazy_growth &&
            memory.load(image + stock_development.count_return_rva - count_call.size(), call) && call == count_call;
    }();
    return reviewed;
}

} // namespace

const char* project_blocker() {
    // Read-only shader setting. Never change it or infer that an actor is present.
    return planar_blocker(sdk::get_cvar_int(L"Renderer", L"r.AllowGlobalClipPlane"));
}

const char* settings_blocker() {
    using S = PreviewSetting;
    const auto check = preview_setting_blocker;
    if (auto p = check(S::anti_aliasing, sdk::get_cvar_int(L"Engine", L"r.AntiAliasingMethod"))) { return p; }
    if (auto p = check(S::instanced_stereo, sdk::get_cvar_int(L"Engine", L"vr.InstancedStereo"))) { return p; }
    if (auto p = check(S::mobile_multiview, sdk::get_cvar_int(L"Engine", L"vr.MobileMultiView"))) { return p; }
    if (auto p = check(S::dynamic_resolution, sdk::get_cvar_int(L"Engine", L"r.DynamicRes.OperationMode"))) { return p; }
    if (auto p = check(S::eye_adaptation, sdk::get_cvar_int(L"Renderer", L"r.EyeAdaptationQuality"))) { return p; }
    return check(S::screen_percentage, sdk::get_cvar_float(L"Engine", L"r.ScreenPercentage"));
}

const EngineAdapter* verified_engine_adapter() {
    if (!reviewed_development_image()) { return nullptr; }
    const auto base = reinterpret_cast<uintptr_t>(utility::get_executable());
    if (!ue584_development::view_layout(sdk::discovery::process_memory(), base + stock_development.view_constructor_rva)) {
        return nullptr;
    }
    return &stock_development;
}

} // namespace uevr::quadview
