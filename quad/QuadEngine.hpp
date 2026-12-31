#pragma once
#include <cstdint>
#include <optional>
namespace uevr::quadview {
enum class Image { unknown, development58, development59, shipping59, shipping57 };

constexpr bool version_matches(Image image, uint32_t major, uint32_t minor, uint32_t patch) noexcept {
    if (major != 5) { return false; }
    switch (image) {
    case Image::shipping57: return minor == 7 && patch <= 4;
    case Image::development58: return minor == 8 && patch == 4;
    case Image::development59:
    case Image::shipping59: return minor == 9 && patch == 0;
    default: return false;
    }
}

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
        if (minor == 0) { return "Native: UE5.0 resolve and D3D12 submission path not verified"; }
        if (minor <= 5) { return "Native: index, view-state and exposure contract not verified"; }
        if (version_matches(Image::shipping57, major, minor, patch) ||
            version_matches(Image::development58, major, minor, patch) ||
            version_matches(Image::development59, major, minor, patch)) { return nullptr; }
        if (minor <= 7) { return "Native: explicit exposure ownership not verified"; }
        if (minor <= 9) { return "Native: external view-state and render layout not verified"; }
    }
    if (major == 6) { return "Native: UE6 renderer construction and history ownership not verified"; }
    return "Native: unknown engine layout";
}

// The reviewed UE5.7 getter selects the first reference (+8) on the game
// thread. This is an identity check, not ownership of the pointed-to object.
struct ViewportHead57 {
    uintptr_t table{}, texture{};

    constexpr bool ready(uintptr_t scene) const noexcept {
        return table && texture && texture == scene;
    }
};
static_assert(sizeof(ViewportHead57) == 16);

// These Shipping builds call DXGI directly under FD3D12Viewport::Present
// after WaitForSubmission, rather than the later dynamic-RHI scheduling gate.
struct DirectPresent {
    uintptr_t dxgi_return{}, checked_return{}, end_return{}, gpu_count{};

    constexpr bool matches(uintptr_t base, uintptr_t caller, uintptr_t checked, uintptr_t end) const {
        return base && dxgi_return && checked_return && end_return && gpu_count &&
            caller > base && caller - base == dxgi_return &&
            checked > base && checked - base == checked_return &&
            end > base && end - base == end_return;
    }
};

struct PlanarSites {
    uintptr_t construct{}, destroy{}, visible{}, uniform{}, store{}, check{}, second{};
};

struct EngineAdapter {
    Image image{Image::unknown};
    uintptr_t count_return_rva{}, view_constructor_rva{};
    uintptr_t viewport_subobject{}, screen_percentage{};
    uintptr_t family_offset{}, state_offset{}, eye_offset{}, pass_offset{};
    uintptr_t unconstrained_offset{}, constrained_offset{}, projection_offset{}, origin_offset{};
    int32_t primary_pass{}, secondary_pass{};
    uintptr_t exposure_offset{};
    uintptr_t local_view_return_rva{};
    DirectPresent direct{};
    uintptr_t viewport_vtable{}, viewport_getter{};
    PlanarSites planar{};
};

// With the pilot's manual exposure, UE may omit eye adaptation entirely.
// Auto exposure requires one verified owner across the entire family.
constexpr bool exposure_matches(bool enabled, uintptr_t expected, uintptr_t actual) {
    return enabled ? expected != 0 && actual == expected : actual == 0;
}

// Allocated FSceneViewStateReferences have intrusive list links. Expansion
// is only allowed in existing storage; never relocate a live Native pair.
struct LocalStates {
    uintptr_t data{};
    int32_t count{}, capacity{};

    constexpr bool room_for_four() const noexcept {
        return data && data % alignof(uintptr_t) == 0 &&
            count >= 2 && count <= 4 && capacity >= 4 && capacity <= 32;
    }
};
static_assert(sizeof(LocalStates) == 16);

constexpr bool shader_read_handoff(uint32_t access, uint8_t pipelines) {
    // UE5.7 FSceneViewport::EndRenderFrame uses SRVMask on the separated
    // target. No copy, UAV, async compute, or unknown access is equivalent.
    return access == 0x70 && pipelines == 1;
}

// The returned adapter has both compiled allocation/call-site evidence and
// live constructor layout proof. Unknown images must keep the native pair.
const EngineAdapter* verified_engine_adapter();
const char* settings_blocker(bool allow_shared_exposure, bool& shared_exposure);
enum class Lighting57 { disabled, observing, ready, rejected };
Lighting57 lighting57() noexcept;
const char* project_blocker(bool request_linked);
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
