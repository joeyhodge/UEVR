#pragma once
#include <cstdint>
#include <optional>
namespace uevr::quadview {
// Version metadata can reject an incompatible layout, never authorize one.
// The positive path still needs the exact image, constructor, four-state
// allocation, and observed draw and resource contracts.
constexpr const char* version_blocker(uint32_t major, uint32_t minor, uint32_t patch) noexcept {
    if (major == 4 && minor >= 8 && minor <= 27) {
        if (minor <= 19) { return "Native: no verified four-state path for early UE4"; }
        if (minor <= 25 || (minor == 26 && patch < 2)) {
            return "Native: UE4 pass mapping and four preallocated view states not verified";
        }
        return "Native: UE4 ordered view-state insertion and inverse pass mapping not verified";
    }
    if (major == 5) {
        if (minor <= 5) { return "Native: index, view-state and exposure contract not verified"; }
        if (minor <= 7) { return "Native: explicit exposure ownership not verified"; }
        if ((minor == 8 && patch == 4) || (minor == 9 && patch == 0)) { return nullptr; }
        if (minor <= 9) { return "Native: external view-state and render layout not verified"; }
    }
    if (major == 6) { return "Native: UE6 renderer construction and history ownership not verified"; }
    return "Native: unknown engine layout";
}

struct EngineAdapter {
    uintptr_t count_return_rva{}, view_constructor_rva{};
    uintptr_t viewport_subobject{}, screen_percentage{};
    uintptr_t family_offset{}, state_offset{}, eye_offset{}, pass_offset{};
    uintptr_t unconstrained_offset{}, constrained_offset{}, projection_offset{}, origin_offset{};
    int32_t primary_pass{}, secondary_pass{};
};
enum class Image { development58, development59, shipping59 };

// The returned adapter has both compiled allocation/call-site evidence and
// live constructor layout proof. Unknown images must keep the native pair.
const EngineAdapter* verified_engine_adapter();
const char* settings_blocker();
const char* project_blocker();
bool planar_enabled() noexcept;
bool planar_ready() noexcept;
bool planar_conflict() noexcept;

// In the reviewed renderers HasDeferredPlanarReflections excludes
// family indices >= 2. The two focus views would sample a different path.
constexpr const char* planar_blocker(std::optional<int> clip_plane, bool verified_adapter = false) {
    if (!clip_plane) { return "Native: project clip-plane support could not be verified"; }
    return (*clip_plane == 0 || (*clip_plane == 1 && verified_adapter)) ? nullptr :
        "Native: projects with global clip planes need a four-view planar reflection path";
}

enum class PreviewSetting : uint8_t {
    anti_aliasing, instanced_stereo, mobile_multiview, dynamic_resolution, eye_adaptation, screen_percentage,
};

constexpr const char* preview_setting_blocker(PreviewSetting setting, std::optional<double> value) {
    switch (setting) {
    case PreviewSetting::anti_aliasing:
        if (!value) { return "Blocked: could not verify r.AntiAliasingMethod"; }
        if (*value != 0 && *value != 1) { return "Blocked: r.AntiAliasingMethod must be 0 or 1 for this adapter"; }
        return nullptr;
    case PreviewSetting::instanced_stereo:
        if (!value) { return "Blocked: could not verify vr.InstancedStereo"; }
        return *value == 0 ? nullptr : "Blocked: instanced stereo is not supported by this adapter";
    case PreviewSetting::mobile_multiview:
        if (!value) { return "Blocked: could not verify vr.MobileMultiView"; }
        return *value == 0 ? nullptr : "Blocked: mobile multiview is not supported by this adapter";
    case PreviewSetting::dynamic_resolution:
        if (!value) { return "Blocked: could not verify r.DynamicRes.OperationMode"; }
        return *value == 0 ? nullptr : "Blocked: dynamic resolution is not supported by this adapter";
    case PreviewSetting::eye_adaptation:
        if (!value) { return "Blocked: could not verify r.EyeAdaptationQuality"; }
        return *value == 0 ? nullptr : "Blocked: this adapter requires manual exposure (r.EyeAdaptationQuality=0)";
    case PreviewSetting::screen_percentage:
        if (!value) { return "Blocked: could not verify r.ScreenPercentage"; }
        return *value == 100 ? nullptr : "Blocked: this adapter requires r.ScreenPercentage=100";
    }
    return "Blocked: unknown Quad preview setting";
}

} // namespace uevr::quadview
