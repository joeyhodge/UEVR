#pragma once
#include <cstdint>
#include <optional>
#include <span>
#include "QuadIndexed.hpp"
namespace uevr::quadview {
enum class Image { unknown, development58, development59, shipping59, shipping57, shipping427, shipping52, shipping532, shipping544, shipping542 };
enum class Shape57 : uint8_t { contiguous, chained_classic_draw, chained_extended_draw };

constexpr bool version_matches(Image image, uint32_t major, uint32_t minor, uint32_t patch) noexcept {
    if (image == Image::shipping427) { return major == 4 && minor == 27 && patch == 2; }
    if (major != 5) { return false; }
    switch (image) {
    case Image::shipping52: return minor == 2 && patch <= 1;
    case Image::shipping532: return minor == 3 && patch == 2;
    case Image::shipping542: return minor == 4 && patch == 2;
    case Image::shipping544: return minor == 4 && patch == 4;
    case Image::shipping57: return minor == 7 && patch <= 4;
    case Image::development58: return minor == 8 && patch == 4;
    case Image::development59:
    case Image::shipping59: return minor == 9 && patch == 0;
    default: return false;
    }
}

namespace shipping427 {
// A product version may request the dedicated 4.27 image check. Never
// reinterpret a conflicting Unreal version (including an earlier 4.27 patch).
constexpr bool product_metadata(uint32_t major) noexcept { return major > 0 && major < 4; }
}

// Version metadata can reject an incompatible layout, never authorize one.
// The positive path still needs the exact image, constructor, four-state
// allocation, and observed draw and resource contracts.
constexpr const char* version_blocker(uint32_t major, uint32_t minor, uint32_t patch) noexcept {
    if (shipping427::product_metadata(major)) { return nullptr; }
    if (major == 4 && minor >= 8 && minor <= 27) {
        if (version_matches(Image::shipping427, major, minor, patch)) { return nullptr; }
        if (minor <= 19) { return "Native: no verified four-state path for early UE4"; }
        if (minor <= 25 || (minor == 26 && patch < 2)) {
            return "Native: UE4 pass mapping and four preallocated view states not verified";
        }
        return "Native: UE4 ordered view-state insertion and inverse pass mapping not verified";
    }
    if (major == 5) {
        if (version_matches(Image::shipping52, major, minor, patch) ||
            version_matches(Image::shipping532, major, minor, patch) ||
            version_matches(Image::shipping542, major, minor, patch) ||
            version_matches(Image::shipping544, major, minor, patch)) { return nullptr; }
        if (version_matches(Image::shipping57, major, minor, patch) ||
            version_matches(Image::development58, major, minor, patch) ||
            version_matches(Image::development59, major, minor, patch)) { return nullptr; }
        if (minor <= 7) { return indexed::missing_layout(minor); }
        if (minor <= 9) { return "Native: external view-state and render layout not verified"; }
    }
    if (major == 6) { return "Native: UE6 renderer construction and history ownership not verified"; }
    return "Native: unknown engine layout";
}

// The reviewed Shipping getters select the first reference (+8) on the game
// thread. This is an identity check, not ownership of the pointed-to object.
struct ViewportHead57 {
    uintptr_t table{}, texture{};

    constexpr bool ready(uintptr_t scene) const noexcept {
        return table && texture && texture == scene;
    }
};
static_assert(sizeof(ViewportHead57) == 16);

// These Shipping builds call DXGI directly under FD3D12Viewport::Present
// after flushing prior work, rather than the later dynamic-RHI scheduling gate.
struct DirectPresent {
    uintptr_t dxgi_return{}, checked_return{}, end_return{}, gpu_count{};
    bool inlined_checked{};

    constexpr bool matches(uintptr_t base, uintptr_t caller, uintptr_t checked, uintptr_t end) const {
        return base && dxgi_return && end_return && gpu_count &&
            caller > base && caller - base == dxgi_return &&
            checked > base && (inlined_checked ?
                !checked_return && checked - base == end_return :
                checked_return && checked - base == checked_return && end > base && end - base == end_return);
    }

    // A forwarding hook must be inside the engine's Present, not just
    // somewhere on the stack. Still require the complete original chain.
    bool stack_matches(uintptr_t base, uintptr_t caller, uintptr_t forwarded,
                       std::span<void* const> stack) const {
        bool observed = !forwarded;
        for (size_t i = 0; i < stack.size(); ++i) {
            const auto frame = reinterpret_cast<uintptr_t>(stack[i]);
            if (frame == caller) {
                return observed && stack.size() - i >= (inlined_checked ? 2 : 3) &&
                    matches(base, caller, reinterpret_cast<uintptr_t>(stack[i+1]),
                            inlined_checked ? 0 : reinterpret_cast<uintptr_t>(stack[i+2]));
            }
            if (frame == forwarded) { observed = true; }
        }
        return false;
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
    uintptr_t legacy_device_offset{};
    uintptr_t legacy_calc_view_rva{};
    bool legacy_optics{};
    uintptr_t legacy_percentage_table{};
    // Optional constructor witnesses; leaving these empty keeps spatial Quad available.
    uintptr_t temporal_cut{}, temporal_jitter{};
    bool temporal_capable() const {
        return temporal_cut && temporal_jitter &&
            (indexed_pairs() || (legacy_passes() && legacy_optics && legacy_percentage_table));
    }
    struct IndexedSites {
        uintptr_t init{}, calc{}, texture_table{}, texture_getter{};
        uintptr_t cull_offset_return{}, cull_projection_return{};
        uintptr_t percentage_table{};
    } indexed_sites{};
    Shape57 shape57{};
    struct PairLayout {
        uintptr_t init_slot{}, secondary_fraction{}, resolve{};
    };
    // These fields move independently. Select a complete reviewed layout,
    // never use the older virtual slot as a fallback for a new engine.
    constexpr PairLayout pair_layout() const {
        switch (image) {
        case Image::shipping52:  return {0x2d8,0xc8,0x23e0};
        case Image::shipping532: return {0x2e0,0xe0,0x24f0};
        case Image::shipping542:
        case Image::shipping544: return {0x2e0,0xf0,0x2530};
        default: return {};
        }
    }
    constexpr bool indexed_pairs() const { return pair_layout().init_slot != 0; }
    constexpr bool reviewed54() const { return image == Image::shipping542 || image == Image::shipping544; }
    constexpr bool indexed_all_views() const { return reviewed54(); }
    constexpr bool deferred_settings() const { return reviewed54(); }
    constexpr bool direct_bootstrap() const { return image == Image::shipping532 || reviewed54(); }
    constexpr bool legacy_passes() const { return image == Image::shipping427; }
    constexpr bool allocation_slate() const { return legacy_passes() || indexed_pairs(); }
    // These layouts can Present a separate, verifiable UI layer during LoadMap.
    constexpr bool loading_slate() const { return reviewed54() || image == Image::shipping57; }
    constexpr bool owns_legacy_device(uintptr_t offset) const {
        return legacy_passes() && legacy_device_offset && legacy_device_offset == offset;
    }
    constexpr unsigned viewport_slot() const { return legacy_passes() ? 1 : 2; }
};

// With the pilot's manual exposure, UE may omit eye adaptation entirely.
// Verify the exposure owner selected by the adapter (per stereo pair on 5.2 and 5.3.2).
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
bool verified_legacy_device(uintptr_t device);
const char* presentation_blocker(const EngineAdapter& adapter);
const char* settings_blocker(const EngineAdapter& adapter, bool& shared_exposure, int* requested_aa = nullptr,
                             bool qualifying = true);
enum class Lighting { disabled, observing, ready, rejected };
Lighting linked_lighting() noexcept;
const char* project_blocker(bool request_linked, bool automatic_exposure);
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
        if (*value != 0 && *value != 1) { return "Blocked: use Off or FXAA (r.AntiAliasingMethod 0 or 1) and restart"; }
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
