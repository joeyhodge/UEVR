#pragma once

namespace uevr::ue59_native::dx11 {
struct Binding;
}

#include <sdk/GalacticRacerRuntime.hpp>

#include <memory>
#include <array>
#include <atomic>
#include <chrono>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include <d3d12.h>
#include <wrl.h>
#include <openxr/openxr.h>

#include <SafetyHook.hpp>

#include <utility/PointerHook.hpp>

#include <sdk/StereoStuff.hpp>
#include <sdk/FViewportInfo.hpp>
#include <sdk/threading/ThreadWorker.hpp>
#include <sdk/RHICommandList.hpp>
#include <sdk/UTexture.hpp>
#include <sdk/UObjectReference.hpp>
#include <sdk/AActor.hpp>
#include <sdk/USceneCaptureComponent2D.hpp>
#include <sdk/UTexture.hpp>
#include <sdk/DynamicRHI.hpp>

#include "IXRTrackingSystemHook.hpp"
#include "CompatibilityPolicy.hpp"
#include "UE58UIInitialization.hpp"
#include "UE58OwnedUITexture.hpp"
#include "Pre57SlateSafety.hpp"
#include "GalacticRacerOwnedTexture.hpp"
#include "HellraiserCaptureLayout.hpp"
#include "utility/BufferedRTTextureCall.hpp"
#include "Subnautica2BetaRenderTarget.hpp"
#include "StupidNeverDiesUI.hpp"
#include "DuneMonoMenu.hpp"
#include "NativeFrameDiagnostics.hpp"
#include "ParadoxDriveRHI.hpp"
#include "Stalker2NativePolicy.hpp"
#include "OpenVRPoseIdentity.hpp"
#include "UE57SlateSymbols.hpp"
#include "utility/NascarHookCompatibility.hpp"

#include "Mod.hpp"

struct FRHICommandListImmediate;
struct FRDGBuilder;
struct FRDGTexture;
struct VRRenderTargetManager_418;
struct UCanvas;
struct IStereoLayers;

namespace uevr::openxr_submit_guard { struct StaleCapture; }

namespace sdk {
struct FSceneViewStateInterface;
class FViewport;
class FCanvas;
class UGameViewportClient;
class AActor;
class UObject;
class USceneCaptureComponent2D;
class UTexture;
class FRenderTarget;
class FSceneInterface;
class FSceneViewFamily;
class FSceneView;
}

// Injector-specific structure for VRRenderTargetManager that they will all secondarily inherit from
// because different engine versions can have a different IStereoRenderTargetManager virtual table
// so we need a unified way of storing data that can be used for all versions
struct VRRenderTargetManager_Base {
public:
    struct SceneCaptureTargetSnapshot {
        Microsoft::WRL::ComPtr<IUnknown> native_resource{};
        FRHITexture2D* rhi_texture{};
        uintptr_t owner_texture{};
        uint64_t generation{};
        uint32_t width{};
        uint32_t height{};
        std::optional<uevr::ue58_owned_ui::Resource> ue58_owned_resource{};
        std::optional<uevr::swgr_owned::Resource> swgr_owned_resource{};
        std::optional<uevr::hellraiser_capture::Resource> womansim_owned_resource{};
        std::optional<uevr::subnautica2_beta::proton_capture::Resource> subnautica2_proton_resource{};
    };

    struct Everspace2D3D12SceneTargetSnapshot {
        Microsoft::WRL::ComPtr<ID3D12Resource> resource{};
        D3D12_RESOURCE_DESC desc{};
        uintptr_t source_texture{};
        uint64_t generation{};
        const char* source{};
    };

    struct SWZeroCompanyD3D12SceneTargetSnapshot {
        Microsoft::WRL::ComPtr<ID3D12Resource> resource{};
        D3D12_RESOURCE_DESC desc{};
        uintptr_t source_texture{};
        uint64_t generation{};
    };

    struct Stalker2D3D12SceneTargetSnapshot {
        Microsoft::WRL::ComPtr<ID3D12Resource> resource{};
        D3D12_RESOURCE_DESC desc{};
        uintptr_t source_texture{};
        uint64_t generation{};
    };

    struct NascarTextureSnapshot {
        Microsoft::WRL::ComPtr<ID3D12Resource> resource{};
        D3D12_RESOURCE_DESC desc{};
        uintptr_t source_texture{};
        uintptr_t viewport{};
        mutable std::atomic_uint64_t last_seen_ms{};
    };

    struct GalacticRacerSceneSnapshot {
        Microsoft::WRL::ComPtr<ID3D12Resource> resource{};
        D3D12_RESOURCE_DESC desc{};
        uintptr_t source_texture{};
        uint64_t generation{};
        uintptr_t device_identity{};
    };
    std::shared_ptr<const GalacticRacerSceneSnapshot> get_swgr_scene_snapshot() const {
        return swgr_scene_snapshot.load(std::memory_order_acquire);
    }
    std::shared_ptr<const GalacticRacerSceneSnapshot> get_swgr_ui_snapshot() const {
        return swgr_ui_snapshot.load(std::memory_order_acquire);
    }
    std::unique_lock<std::mutex> try_pin_swgr_ui_registration() {
        return std::unique_lock<std::mutex>{swgr_ui_lifetime_mutex, std::try_to_lock};
    }
    bool observe_swgr_scene_target(sdk::FViewport* viewport);

    std::shared_ptr<const NascarTextureSnapshot> get_nascar_scene_target_snapshot() const {
        auto snapshot = nascar_scene_target_snapshot.load(std::memory_order_acquire);
        if (!snapshot) { return nullptr; }
        const auto observed = snapshot->last_seen_ms.load(std::memory_order_acquire);
        return uevr::nascar::scene_observation_fresh(GetTickCount64(), observed) ? snapshot : nullptr;
    }
    std::shared_ptr<const NascarTextureSnapshot> get_nascar_ui_target_snapshot() const {
        return nascar_ui_target_snapshot.load(std::memory_order_acquire);
    }
    bool observe_nascar_scene_target(uintptr_t viewport);
    void invalidate_nascar_scene_target();

    struct NascarNativeTarget {
        std::shared_ptr<const SceneCaptureTargetSnapshot> capture{};
        uintptr_t resource{}, render_target{}, instance{};
        uevr::nascar::NativeOwnedObject owner{};
    };
    void prepare_nascar_native_target(uintptr_t instance, uint32_t width, uint32_t height);
    static float nascar_native_capture_display_gamma(const sdk::FRenderTarget* target);
    bool nascar_native_gamma_owns(uintptr_t render_target) const {
        return nascar_native_gamma_hook.owns(render_target);
    }
    bool nascar_native_target_owner_valid(const NascarNativeTarget& target) const;
    void retire_nascar_native_target();
    std::shared_ptr<const NascarNativeTarget> get_nascar_native_target() const {
        return nascar_native_target.load(std::memory_order_acquire);
    }

    bool allocate_render_target_texture(uintptr_t return_address, FTexture2DRHIRef* tex, FTexture2DRHIRef* shader_resource);

    uint32_t get_number_of_buffered_frames() const { return 1; }

    bool should_use_separate_render_target() const;

    void update_viewport(bool use_separate_rt, const sdk::FViewport& vp, class SViewport* vp_widget = nullptr);

    void calculate_render_target_size(const sdk::FViewport& viewport, uint32_t& x, uint32_t& y);
    bool need_reallocate_view_target(const sdk::FViewport& Viewport);
    bool need_reallocate_depth_texture(const void* DepthTarget);

public:
    FRHITexture2D* get_ui_target() {
        if (uevr::nascar::is_target()) {
            const auto snapshot = get_nascar_ui_target_snapshot();
            return snapshot ? reinterpret_cast<FRHITexture2D*>(snapshot->source_texture) : nullptr;
        }
        auto& dedicated = static_cast<FRHITexture2D*&>(dedicated_ui_target);

        if (dedicated != nullptr) {
            return dedicated;
        }

        return static_cast<FRHITexture2D*&>(ui_target);
    }

    FRHITexture2D*& get_effective_ui_target_ref() {
        auto& dedicated = static_cast<FRHITexture2D*&>(dedicated_ui_target);

        if (dedicated != nullptr) {
            return dedicated;
        }

        return static_cast<FRHITexture2D*&>(ui_target);
    }

    FRHITexture2D*& get_fallback_ui_target_ref() {
        return static_cast<FRHITexture2D*&>(ui_target);
    }

    std::shared_ptr<const uevr::buffered_rt::TextureCall> get_buffered_rt_call() const {
        return buffered_rt_texture_call.load(std::memory_order_acquire);
    }
    FRHITexture2D* get_buffered_rt_ui_target() const { return buffered_rt_ui_owner.get(); }
    std::optional<uevr::stupid_never_dies_ui::Extent> get_stupid_never_dies_ui_extent() const {
        return uevr::stupid_never_dies_ui::extent_from_key(stupid_never_dies_ui_extent.load(std::memory_order_acquire));
    }
    void set_stupid_never_dies_ui_extent(uevr::stupid_never_dies_ui::Extent extent) {
        stupid_never_dies_ui_extent.store(uevr::stupid_never_dies_ui::extent_key(extent), std::memory_order_release);
    }
    bool request_stupid_never_dies_ui_resize(const D3D12_RESOURCE_DESC& current,
        uevr::stupid_never_dies_ui::Extent wanted) {
        return uevr::stupid_never_dies_ui::request_resize_once(stupid_never_dies_ui_resize_pending, current, wanted);
    }

    FRHITexture2D* get_dedicated_ui_target() {
        if (uevr::nascar::is_target()) { return get_ui_target(); }
        return static_cast<FRHITexture2D*&>(dedicated_ui_target);
    }

    bool has_dedicated_ui_target() {
        return get_dedicated_ui_target() != nullptr;
    }

    uint32_t get_dedicated_ui_width() const {
        return dedicated_ui_width;
    }

    uint32_t get_dedicated_ui_height() const {
        return dedicated_ui_height;
    }

    FRHITexture2D* get_render_target() {
        if (swgr_scene_observation.load(std::memory_order_acquire)) {
            const auto snapshot = get_swgr_scene_snapshot();
            return snapshot ? reinterpret_cast<FRHITexture2D*>(snapshot->source_texture) : nullptr;
        }
        if (uevr::nascar::is_target()) {
            const auto snapshot = get_nascar_scene_target_snapshot();
            // Identity only. D3D12 consumers retain the COM-owned snapshot.
            return snapshot ? reinterpret_cast<FRHITexture2D*>(snapshot->source_texture) : nullptr;
        }
        return render_target; 
    }

    std::shared_ptr<const Everspace2D3D12SceneTargetSnapshot> get_everspace2_scene_target_snapshot() const {
        return everspace2_scene_target_snapshot.load(std::memory_order_acquire);
    }

    std::shared_ptr<const SWZeroCompanyD3D12SceneTargetSnapshot> get_sw_zero_company_scene_target_snapshot() const {
        return sw_zero_company_scene_target_snapshot.load(std::memory_order_acquire);
    }

    std::shared_ptr<const Stalker2D3D12SceneTargetSnapshot> get_stalker2_scene_target_snapshot() const {
        return stalker2_scene_target_snapshot.load(std::memory_order_acquire);
    }

    bool publish_stalker2_scene_target_snapshot(
        FRHITexture2D* source_texture,
        ID3D12Resource* resource,
        const D3D12_RESOURCE_DESC& desc);

    bool publish_sw_zero_company_scene_target_snapshot(
        FRHITexture2D* source_texture,
        ID3D12Resource* resource,
        const D3D12_RESOURCE_DESC& desc);
    std::shared_ptr<const SWZeroCompanyD3D12SceneTargetSnapshot>
        retire_sw_zero_company_scene_target_snapshot(const char* reason);

    bool publish_everspace2_scene_target_snapshot(
        FRHITexture2D* source_texture,
        ID3D12Resource* resource,
        const D3D12_RESOURCE_DESC& desc,
        const char* source);
    std::shared_ptr<const Everspace2D3D12SceneTargetSnapshot>
        retire_everspace2_scene_target_snapshot(const char* reason);

    FRHITexture2D* get_scene_capture_render_target();
    std::shared_ptr<const SceneCaptureTargetSnapshot> get_scene_capture_target_snapshot() const {
        return scene_capture_target_snapshot.load(std::memory_order_acquire);
    }
    uint64_t get_scene_capture_generation() const {
        return scene_capture_generation.load(std::memory_order_acquire);
    }
    uintptr_t get_subnautica2_portable_scene_rhi() const {
        return subnautica2_portable_scene_rhi.load(std::memory_order_acquire);
    }
    void set_render_target(FRHITexture2D* rt) { render_target = rt; }
    void reset_ue58_scene_target_observation() {
        ue58_pending_scene_target = nullptr;
        ue58_pending_native_resource = nullptr;
        ue58_pending_scene_target_observations = 0;
    }
    uint32_t observe_ue58_scene_target(FRHITexture2D* texture, void* native_resource) {
        if (ue58_pending_scene_target != texture ||
            ue58_pending_native_resource != native_resource)
        {
            ue58_pending_scene_target = texture;
            ue58_pending_native_resource = native_resource;
            ue58_pending_scene_target_observations = 1;
            return ue58_pending_scene_target_observations;
        }

        if (ue58_pending_scene_target_observations < 2) {
            ++ue58_pending_scene_target_observations;
        }

        return ue58_pending_scene_target_observations;
    }
    void observe_sw_zero_company_desktop_extent(uint64_t width, uint32_t height) {
        if (width == 0 || width > UINT32_MAX || height == 0) {
            return;
        }

        sw_zero_company_desktop_extent.store(
            (width << 32) | static_cast<uint64_t>(height),
            std::memory_order_release);
    }
    uint64_t get_sw_zero_company_desktop_extent() const {
        return sw_zero_company_desktop_extent.load(std::memory_order_acquire);
    }
    void set_dedicated_ui_target(FRHITexture2D* rt, uint32_t width = 0, uint32_t height = 0);
    bool prepare_sw_zero_company_dedicated_ui_target(FRHITexture2D* rt, uint32_t width, uint32_t height);
    bool is_sw_zero_company_dedicated_ui_target_prepared(FRHITexture2D* rt) const;
    struct MibHudTarget {
        uintptr_t render_target{};
        std::shared_ptr<const void> owner;
    };
    std::optional<MibHudTarget> try_retain_mib_hud_target(uint32_t width, uint32_t height, const char*& reason);
    bool try_get_pre57_slate_ui_native(FRHITexture2D* texture, Microsoft::WRL::ComPtr<ID3D12Resource>& native);
    bool try_get_ue60_slate_ui_native(FRHITexture2D* texture, Microsoft::WRL::ComPtr<ID3D12Resource>& native,
        uint64_t& published_generation);
    bool request_ue60_ui_recovery(uint64_t generation) {
        return ue58_ui_initialization.request_recovery(generation, uevr::ue58_ui::now_ms());
    }
    bool try_get_sw_zero_company_pinned_ui_resource(FRHITexture2D* rt, ID3D12Resource*& native) const;
    void inherit_dedicated_ui_state_from(VRRenderTargetManager_Base& source, const char* reason);
    void request_dedicated_ui_target(uint32_t width, uint32_t height);
    void destroy_dedicated_ui_target();
    void cancel_dedicated_ui_creation_preserving_target(const char* reason = nullptr);
    void invalidate_resolution_dependent_targets();
    void ensure_dedicated_ui_target(uintptr_t command_list);
    bool create_dedicated_ui_texture();
    bool try_schedule_dedicated_ui_creation();
    bool can_attempt_dedicated_ui_creation();
    void service_ue58_ui_initialization(uevr::ue58_ui::Source source);
    void service_ue58_ui_game_thread();
    uevr::ue58_ui::Snapshot get_ue58_ui_initialization_snapshot() const {
        return ue58_ui_initialization.snapshot();
    }
    void reset_dedicated_ui_creation_state();
    bool is_dedicated_ui_generation_current(uint64_t generation) const {
        return in_flight_dedicated_ui_generation == generation;
    }
    bool is_dedicated_ui_target_pending() const {
        if (ue58_ui_initialization_enabled.load(std::memory_order_acquire)) {
            return ue58_ui_initialization.pending();
        }
        return dedicated_ui_creation_pending || in_flight_dedicated_ui_texture != nullptr || in_flight_dedicated_ui_generation != 0;
    }

    bool is_ue_5_0_3() const { return is_version_5_0_3; }

    const std::optional<size_t>& get_viewport_force_separate_rt_offset() const { 
        return m_viewport_force_separate_rt_offset; 
    }

    bool create_scene_capture(uint64_t missing_proton_owner_generation = 0);
    void destroy_scene_capture();

    sdk::UTexture* get_scene_capture_utexture();
    
    sdk::FViewport* get_viewport() const {
        return last_viewport;
    }
#if defined(UEVR_ENABLE_QUAD_VIEWS)
    sdk::FRenderTarget* verified_quad_viewport() const {
        if (auto* p = quad_direct_viewport.load(std::memory_order_acquire)) { return p; }
        return validated_view_family_render_target.load(std::memory_order_acquire);
    }
    // Identity only. Never promote a pilot observation to the Native target manager.
    void observe_quad_direct_viewport(sdk::FRenderTarget* p) {
        quad_direct_viewport.store(p, std::memory_order_release);
    }
    // UE4.27 and UE5.2 create an independent Slate texture in the stereo allocation
    // callback. Do not accept a later provider or scene fallback as Slate.
    void observe_quad_legacy_ui(FRHITexture2D* p) {
        quad_legacy_ui.store(p, std::memory_order_release);
    }
    FRHITexture2D* quad_mirror_ui(bool legacy) {
        if (!legacy) { return get_dedicated_ui_target(); }
        auto* created = quad_legacy_ui.load(std::memory_order_acquire);
        return created && !get_dedicated_ui_target() && created == get_fallback_ui_target_ref() ? created : nullptr;
    }
#endif

    sdk::FRenderTarget* get_view_family_render_target() const {
        if (auto* const validated = validated_view_family_render_target.load(std::memory_order_acquire);
            validated != nullptr)
        {
            return validated;
        }

        return reinterpret_cast<sdk::FRenderTarget*>(last_viewport);
    }

    void set_view_family_render_target(sdk::FRenderTarget* target) {
        validated_view_family_render_target.store(target, std::memory_order_release);
    }

    void set_viewport(sdk::FViewport* vp) {
        last_viewport = vp;
        if (vp != nullptr) {
            set_view_family_render_target(reinterpret_cast<sdk::FRenderTarget*>(vp));
        }
    }

protected:
    struct UE58UITextureOwner;
    bool create_ue58_ui_texture();
    void set_dedicated_ui_target_unlocked(FRHITexture2D* rt, uint32_t width, uint32_t height);
    uevr::ue58_ui::Initialization<UE58UITextureOwner> ue58_ui_initialization{};
    std::atomic_bool ue58_ui_initialization_enabled{};

    uint64_t invalidate_scene_capture_generation(const char* reason);
    bool publish_scene_capture_target_snapshot(
        sdk::UTexture* owner_texture,
        FRHITexture2D* rhi_texture,
        uint64_t generation,
        const uevr::ue58_owned_ui::Resource* ue58_owned_resource = nullptr,
        IUnknown* validated_native = nullptr,
        const uevr::hellraiser_capture::Resource* womansim_owned_resource = nullptr,
        const uevr::subnautica2_beta::proton_capture::Resource* subnautica2_proton_resource = nullptr);
    std::shared_ptr<const SceneCaptureTargetSnapshot> get_preservable_scene_capture_for_same_size_reallocation(
        uint32_t width,
        uint32_t height) const;

    void retain_everspace2_dedicated_ui_target(FRHITexture2D* rt);

    struct VerifiedFTexture2D {
        VerifiedFTexture2D() = default;
        VerifiedFTexture2D(FRHITexture2D* tex) 
            : texture{tex}
        {
            if (tex != nullptr) {
                original_vtable = *(void**)tex;
            } else {
                original_vtable = nullptr;
            }
        }

        VerifiedFTexture2D& operator=(FRHITexture2D* tex) {
            texture = tex;
            if (tex != nullptr) {
                original_vtable = *(void**)tex;
            } else {
                original_vtable = nullptr;
            }

            return *this;
        }

        operator FRHITexture2D*&() try {
            if (texture == nullptr) {
                return texture;
            }

            // First line of defense against catching an exception
            if (original_vtable != *(void**)texture) {
                texture = nullptr;
                original_vtable = nullptr;
            }

            return texture;
        } catch (...) {
            // welp
            texture = nullptr;
            original_vtable = nullptr;
            return texture;
        }

        FRHITexture2D* texture{nullptr};
        void* original_vtable{nullptr};
    };

    VerifiedFTexture2D ui_target{};
    VerifiedFTexture2D dedicated_ui_target{};
    VerifiedFTexture2D render_target{};
    static void pre_texture_hook_callback(safetyhook::Context& ctx, bool from_second = false); // only used if pixel format cvar is missing
    static void texture_hook_callback(safetyhook::Context& ctx, bool from_second = false);

    bool prepare_halloween_texture_hook(uintptr_t return_address);
    static void halloween_texture_completed(safetyhook::Context& ctx);
    std::once_flag halloween_texture_install_once{};
    safetyhook::MidHook halloween_texture_hook{};
    uintptr_t halloween_allocate_return{};
    uintptr_t halloween_texture_release{};
    std::atomic_bool halloween_texture_ready{};
    std::shared_ptr<FRHITexture2D> halloween_scene_owner{};

    bool prepare_ktjl_texture_hook(uintptr_t return_address);
    static void ktjl_create_texture_hook(uint32_t width, uint32_t height, uint8_t format, uint32_t mips,
        uint32_t flags, uint32_t target_flags, bool separate, void* create_info,
        FTexture2DRHIRef* out_rt, FTexture2DRHIRef* out_srv, uint32_t samples);
    std::once_flag ktjl_texture_install_once{};
    safetyhook::InlineHook ktjl_texture_hook{};
    std::atomic_bool ktjl_texture_ready{};
    uintptr_t ktjl_texture_base{};
    // Engine-owned TRefCountPtr output slots: only the engine assigns/releases
    // these references, just as in the existing duplicate-UI allocation path.
    FRHITexture2D* ktjl_ui_output{};
    FRHITexture2D* ktjl_ui_shader_output{};

    FTexture2DRHIRef* texture_hook_ref{nullptr};
    FTexture2DRHIRef* shader_resource_hook_ref{nullptr};
    safetyhook::MidHook pre_texture_hook{}; // only used if pixel format cvar is missing
    safetyhook::MidHook pre_texture_hook2{}; // only used if pixel format cvar is missing
    safetyhook::MidHook texture_hook{};
    safetyhook::MidHook texture_hook2{};
    uint32_t last_texture_index{0};
    bool allocated_views{false};
    bool set_up_texture_hook{false};
    bool is_pre_texture_call_e8{false};
    bool is_using_texture_desc{false};
    bool is_version_greq_5_1{false};
    bool is_version_5_0_3{false};
    bool wants_depth_reallocate{false};
    bool allocate_texture_called{false}; // used to determine if the pretexture hook should go ahead
    std::atomic_bool legacy_texture_replay_failed_closed{false};

    uint32_t last_width{0};
    uint32_t last_height{0};

    uintptr_t texture_desc_prepare_func{0};
    uintptr_t texture_create_wrapper_func{0};
    uintptr_t texture_release_func{0};
    uintptr_t texture_finalize_func{0};
    uintptr_t texture_extract_func{0};
    uintptr_t texture_finalize_callsite{0};
    std::optional<uevr::subnautica2_beta::FinalizeOutput> ue57_scene_finalize_output;
    std::atomic_uintptr_t subnautica2_portable_scene_rhi{};
    uintptr_t texture_extract_callsite{0};

    std::vector<uint8_t> texture_create_insn_bytes{};
    std::vector<uint8_t> texture_create_insn_bytes2{};
    std::atomic<std::shared_ptr<const uevr::buffered_rt::TextureCall>> buffered_rt_texture_call{nullptr};
    std::unique_ptr<FRHITexture2D, uevr::buffered_rt::ReleaseTexture> buffered_rt_ui_owner{nullptr, {}};
    std::atomic_uint64_t stupid_never_dies_ui_extent{};
    std::atomic_uint64_t stupid_never_dies_ui_resize_pending{};

    std::optional<size_t> m_viewport_force_separate_rt_offset{};
    bool m_attempted_find_force_separate_rt{false};

    sdk::UObjectReference<sdk::AActor> scene_capture_actor{nullptr};
    // One persistent, rooted target per injection. Never release its Unreal
    // wrapper while queued linked renderers or GPU copies can still borrow it.
    sdk::UObjectReference<sdk::UTexture> nascar_native_texture{nullptr};
    bool nascar_native_creation_started{};
    uevr::nascar::ObjectVTable nascar_native_gamma_hook{};
    uevr::nascar::NativeDisplayGamma nascar_native_gamma{};
    std::atomic<std::shared_ptr<const NascarNativeTarget>> nascar_native_target{};
    sdk::UObjectReference<sdk::USceneCaptureComponent2D> scene_capture_component{nullptr};
    sdk::UObjectReference<sdk::UTexture> scene_capture_target{nullptr}; // For custom compatibility rendering
    sdk::UObjectReference<sdk::UTexture> scene_capture_target_rhi_thread{nullptr}; // For custom compatibility rendering
    sdk::UTexture* in_flight_target{nullptr}; // Not a reference because this is basically a barrier against creating a new scene capture target
    uint64_t in_flight_scene_capture_generation{};
    std::atomic_bool scene_capture_lifetime_active{};
    std::atomic_bool scene_capture_creation_requested{};
    std::atomic_bool scene_capture_destruction_requested{};
    std::atomic<uint64_t> scene_capture_request_serial{};
    std::atomic<uint64_t> scene_capture_retry_after_ms{};
    sdk::UObjectReference<sdk::UTexture> dedicated_ui_texture{nullptr};
    sdk::UTexture* in_flight_dedicated_ui_texture{nullptr};
    std::unique_ptr<FTexture2DRHIRef> owned_dedicated_ui_target{};
    std::mutex everspace2_dedicated_ui_lifetime_mutex{};
    std::vector<FRHITexture2D*> everspace2_retained_dedicated_ui_targets{};
    uint32_t dedicated_ui_width{0};
    uint32_t dedicated_ui_height{0};
    std::chrono::steady_clock::time_point dedicated_ui_last_attempt{};
    std::chrono::steady_clock::time_point dedicated_ui_pending_since{};
    std::chrono::steady_clock::time_point dedicated_ui_resource_pending_since{};
    bool dedicated_ui_creation_pending{false};
    bool dedicated_ui_object_created{false};
    std::atomic_bool stalker2_dedicated_ui_creation_failed{};
    uint64_t dedicated_ui_generation{0};
    uint64_t in_flight_dedicated_ui_generation{0};
    sdk::FViewport* last_viewport{nullptr};
    std::atomic<sdk::FRenderTarget*> validated_view_family_render_target{};
#if defined(UEVR_ENABLE_QUAD_VIEWS)
    std::atomic<sdk::FRenderTarget*> quad_direct_viewport{};
    std::atomic<FRHITexture2D*> quad_legacy_ui{};
#endif
    FRHITexture2D* ue58_pending_scene_target{nullptr};
    void* ue58_pending_native_resource{nullptr};
    uint32_t ue58_pending_scene_target_observations{0};
    std::atomic<std::shared_ptr<const Everspace2D3D12SceneTargetSnapshot>> everspace2_scene_target_snapshot{};
    std::atomic<std::shared_ptr<const GalacticRacerSceneSnapshot>> swgr_scene_snapshot{};
    std::atomic<std::shared_ptr<const GalacticRacerSceneSnapshot>> swgr_ui_snapshot{};
    std::mutex swgr_ui_lifetime_mutex{};
    std::atomic_bool swgr_scene_observation{};
    std::atomic_uint64_t swgr_scene_generation{};
    std::atomic<uint64_t> everspace2_scene_target_generation{};
    std::atomic<std::shared_ptr<const SWZeroCompanyD3D12SceneTargetSnapshot>> sw_zero_company_scene_target_snapshot{};
    std::atomic<uint64_t> sw_zero_company_scene_target_generation{};
    std::atomic<std::shared_ptr<const Stalker2D3D12SceneTargetSnapshot>> stalker2_scene_target_snapshot{};
    std::atomic<uint64_t> stalker2_scene_target_generation{};
    std::atomic<std::shared_ptr<const NascarTextureSnapshot>> nascar_scene_target_snapshot{};
    std::atomic<std::shared_ptr<const NascarTextureSnapshot>> nascar_ui_target_snapshot{};
    uevr::nascar::SceneStability nascar_scene_stability{};
    std::atomic<uint64_t> sw_zero_company_desktop_extent{};
    std::atomic<std::shared_ptr<const SceneCaptureTargetSnapshot>> scene_capture_target_snapshot{};
    std::atomic<uint64_t> scene_capture_generation{};
};

struct VRRenderTargetManager : IStereoRenderTargetManager, VRRenderTargetManager_Base {
public:
    uint32_t GetNumberOfBufferedFrames() const override { return VRRenderTargetManager_Base::get_number_of_buffered_frames(); }
    virtual bool ShouldUseSeparateRenderTarget() const override { return VRRenderTargetManager_Base::should_use_separate_render_target(); }

    virtual void UpdateViewport(
        bool bUseSeparateRenderTarget, const sdk::FViewport& Viewport, class SViewport* ViewportWidget = nullptr) override 
    {
        VRRenderTargetManager_Base::update_viewport(bUseSeparateRenderTarget, Viewport, ViewportWidget);
    }

    virtual void CalculateRenderTargetSize(const sdk::FViewport& Viewport, uint32_t& InOutSizeX, uint32_t& InOutSizeY) override;
    virtual bool NeedReAllocateDepthTexture(const void* DepthTarget) override; // Not actually used, we are just checking the return address
    virtual bool NeedReAllocateShadingRateTexture(const void* ShadingRateTarget) override; // Not actually used, we are just checking the return address

    virtual bool NeedReAllocateViewportRenderTarget(const sdk::FViewport& Viewport) override {
        return VRRenderTargetManager_Base::need_reallocate_view_target(Viewport);
    }

    // We will use this to keep track of the game-allocated render targets.
    bool AllocateRenderTargetTexture(uint32_t Index, uint32_t SizeX, uint32_t SizeY, uint8_t Format, uint32_t NumMips,
        ETextureCreateFlags Flags, ETextureCreateFlags TargetableTextureFlags, FTexture2DRHIRef& OutTargetableTexture,
        FTexture2DRHIRef& OutShaderResourceTexture, uint32_t NumSamples = 1) override;
    bool AllocateRenderTargetTextures(uint32_t SizeX, uint32_t SizeY, uint8_t Format, uint32_t NumLayers,
        ETextureCreateFlags Flags, ETextureCreateFlags TargetableTextureFlags, TArray<FTexture2DRHIRef>& OutTargetableTextures,
        TArray<FTexture2DRHIRef>& OutShaderResourceTextures, uint32_t NumSamples = 1) override;
    uint8_t GetActualColorSwapchainFormat() const override { return 0; }
    int32_t AcquireColorTexture() override { return -1; }
    int32_t AcquireDepthTexture() override { return -1; }

public:
    uintptr_t m_last_calculate_render_size_return_address{0};
    uintptr_t m_last_needs_reallocate_depth_texture_return_address{0};
    uintptr_t m_last_allocate_render_target_return_address{0};

    // Allows signaling to the engine that depth texture reallocation is needed if return address analysis passed.
    bool depth_analysis_passed{false};
};

struct VRRenderTargetManager_58 : IStereoRenderTargetManager_58, VRRenderTargetManager_Base {
    bool ShouldUseSeparateRenderTarget() const override {
        return VRRenderTargetManager_Base::should_use_separate_render_target();
    }

    void CalculateRenderTargetSize(
        const sdk::FViewport& Viewport,
        uint32_t& InOutSizeX,
        uint32_t& InOutSizeY) override
    {
        VRRenderTargetManager_Base::calculate_render_target_size(Viewport, InOutSizeX, InOutSizeY);
    }

    bool NeedReAllocateViewportRenderTarget(const sdk::FViewport& Viewport) override {
        return VRRenderTargetManager_Base::need_reallocate_view_target(Viewport);
    }

    bool NeedReAllocateShadingRateTexture(const void* ShadingRateTarget) override {
        return false;
    }

    bool AllocateRenderTargetTextures(
        sdk::FRHICommandListBase& RHICmdList,
        uint32_t SizeX,
        uint32_t SizeY,
        uint8_t Format,
        uint32_t NumLayers,
        ETextureCreateFlags Flags,
        ETextureCreateFlags TargetableTextureFlags,
        TArray<FTexture2DRHIRef>& OutTargetableTextures,
        TArray<FTexture2DRHIRef>& OutShaderResourceTextures,
        uint32_t NumSamples = 1) override;

    bool AllocateRenderTargetTextures(
        uint32_t SizeX,
        uint32_t SizeY,
        uint8_t Format,
        uint32_t NumLayers,
        ETextureCreateFlags Flags,
        ETextureCreateFlags TargetableTextureFlags,
        TArray<FTexture2DRHIRef>& OutTargetableTextures,
        TArray<FTexture2DRHIRef>& OutShaderResourceTextures,
        uint32_t NumSamples = 1) override;

    uint8_t GetActualColorSwapchainFormat() const override { return 0; }
    int32_t AcquireColorTexture() override { return -1; }
    int32_t AcquireDepthTexture() override { return -1; }
};

struct VRRenderTargetManager_58_Transitional : IStereoRenderTargetManager_58_Transitional, VRRenderTargetManager_Base {
    bool ShouldUseSeparateRenderTarget() const override {
        return VRRenderTargetManager_Base::should_use_separate_render_target();
    }

    void CalculateRenderTargetSize(
        const sdk::FViewport& Viewport,
        uint32_t& InOutSizeX,
        uint32_t& InOutSizeY) override
    {
        VRRenderTargetManager_Base::calculate_render_target_size(Viewport, InOutSizeX, InOutSizeY);
    }

    bool NeedReAllocateViewportRenderTarget(const sdk::FViewport& Viewport) override {
        return VRRenderTargetManager_Base::need_reallocate_view_target(Viewport);
    }

    bool NeedReAllocateDepthTexture(const void* DepthTarget) override {
        return false;
    }

    bool NeedReAllocateShadingRateTexture(const void* ShadingRateTarget) override {
        return false;
    }

    bool AllocateRenderTargetTextures(
        sdk::FRHICommandListBase& RHICmdList,
        uint32_t SizeX,
        uint32_t SizeY,
        uint8_t Format,
        uint32_t NumLayers,
        ETextureCreateFlags Flags,
        ETextureCreateFlags TargetableTextureFlags,
        TArray<FTexture2DRHIRef>& OutTargetableTextures,
        TArray<FTexture2DRHIRef>& OutShaderResourceTextures,
        uint32_t NumSamples = 1) override;

    uint8_t GetActualColorSwapchainFormat() const override { return 0; }
    int32_t AcquireColorTexture() override { return -1; }
    int32_t AcquireDepthTexture() override { return -1; }
};

enum class UE58RenderTargetManagerABI : uint8_t {
    Unknown,
    Public,
    TransitionalDepthSlot,
};

struct VRRenderTargetManager_418 : IStereoRenderTargetManager_418, VRRenderTargetManager_Base {
    uint32_t GetNumberOfBufferedFrames() const override { return VRRenderTargetManager_Base::get_number_of_buffered_frames(); }
    virtual bool ShouldUseSeparateRenderTarget() const override { return VRRenderTargetManager_Base::should_use_separate_render_target(); }

    virtual void UpdateViewport(bool bUseSeparateRenderTarget, const sdk::FViewport& Viewport, class SViewport* ViewportWidget = nullptr) override {
        VRRenderTargetManager_Base::update_viewport(bUseSeparateRenderTarget, Viewport, ViewportWidget);
    }

    virtual void CalculateRenderTargetSize(const sdk::FViewport& Viewport, uint32_t& InOutSizeX, uint32_t& InOutSizeY) override {
        VRRenderTargetManager_Base::calculate_render_target_size(Viewport, InOutSizeX, InOutSizeY);
    }

    virtual bool NeedReAllocateViewportRenderTarget(const sdk::FViewport& Viewport) override {
        return VRRenderTargetManager_Base::need_reallocate_view_target(Viewport);
    }

    virtual bool NeedReAllocateDepthTexture(const void* DepthTarget) override {
        return VRRenderTargetManager_Base::need_reallocate_depth_texture(&DepthTarget);
    }

    // We will use this to keep track of the game-allocated render targets.
    bool AllocateRenderTargetTexture(uint32_t Index, uint32_t SizeX, uint32_t SizeY, uint8_t Format, uint32_t NumMips, uint32_t Flags,
        uint32_t TargetableTextureFlags, FTexture2DRHIRef& OutTargetableTexture, FTexture2DRHIRef& OutShaderResourceTexture,
        uint32_t NumSamples = 1) override;
};

struct VRRenderTargetManager_Special : IStereoRenderTargetManager_Special, VRRenderTargetManager_Base {
    uint32_t GetNumberOfBufferedFrames() const override { return VRRenderTargetManager_Base::get_number_of_buffered_frames(); }
    virtual bool ShouldUseSeparateRenderTarget() const override { return VRRenderTargetManager_Base::should_use_separate_render_target(); }

    virtual void UpdateViewport(bool bUseSeparateRenderTarget, const sdk::FViewport& Viewport, class SViewport* ViewportWidget = nullptr) override {
        VRRenderTargetManager_Base::update_viewport(bUseSeparateRenderTarget, Viewport, ViewportWidget);
    }

    virtual void CalculateRenderTargetSize(const sdk::FViewport& Viewport, uint32_t& InOutSizeX, uint32_t& InOutSizeY) override {
        VRRenderTargetManager_Base::calculate_render_target_size(Viewport, InOutSizeX, InOutSizeY);
    }

    virtual bool NeedReAllocateViewportRenderTarget(const sdk::FViewport& Viewport) override {
        return VRRenderTargetManager_Base::need_reallocate_view_target(Viewport);
    }

    // We will use this to keep track of the game-allocated render targets.
    bool AllocateRenderTargetTexture(uint32_t Index, uint32_t SizeX, uint32_t SizeY, uint8_t Format, uint32_t NumMips,
        ETextureCreateFlags Flags, ETextureCreateFlags TargetableTextureFlags, FTexture2DRHIRef& OutTargetableTexture,
        FTexture2DRHIRef& OutShaderResourceTexture, uint32_t NumSamples = 1) override;
};

class FFakeStereoRenderingHook : public ModComponent {
public:
    FFakeStereoRenderingHook();

    VRRenderTargetManager_Base* get_render_target_manager() {
        if (m_uses_ue58_rendertarget_manager) {
            if (m_ue58_rendertarget_manager_abi.load(std::memory_order_acquire) ==
                UE58RenderTargetManagerABI::TransitionalDepthSlot)
            {
                return static_cast<VRRenderTargetManager_Base*>(&m_rtm_58_transitional);
            }

            return static_cast<VRRenderTargetManager_Base*>(&m_rtm_58);
        }

        if (m_uses_old_rendertarget_manager) {
            return static_cast<VRRenderTargetManager_Base*>(&m_rtm_418);
        }

        if (m_special_detected) {
            return static_cast<VRRenderTargetManager_Base*>(&m_rtm_special);
        }

        return static_cast<VRRenderTargetManager_Base*>(&m_rtm);
    }

    /*void switch_to_old_rendertarget_manager() {
        m_uses_old_rendertarget_manager = true;
    }*/
    
    bool has_pixel_format_cvar() const {
        return m_pixel_format_cvar_found;
    }

    void attempt_hooking();
    void attempt_hook_game_engine_tick(uintptr_t return_address = 0);
    void attempt_hook_slate_thread(uintptr_t return_address = 0, bool alternate = false);
    void attempt_hook_stupid_never_dies_ui();
    void attempt_hook_ue57_slate_elements_pass();
    void attempt_hook_ue55_slate_output_texture_register();
    void attempt_hook_ue58_slate_output_texture_register();
    void attempt_hook_daysgone_slate_intermediate_buffer();
    void attempt_hook_daysgone_bend_taa_composite();
    void attempt_hook_update_viewport_rhi(uintptr_t return_address);
    void attempt_hook_fsceneview_constructor();
    

    bool has_double_precision() const {
        return m_has_double_precision;
    }

    bool has_attempted_to_hook_engine() const {
        return m_attempted_hook_game_engine_tick;
    }

    bool has_attempted_to_hook_slate() const {
        return m_attempted_hook_slate_thread;
    }

    bool has_attempted_to_hook_fsceneview() const {
        return m_attempted_hook_fsceneview_constructor;
    }

    bool is_slate_hooked() const {
        return m_hooked_slate_thread;
    }

    bool has_seen_stable_slate_draw() const {
        return m_has_seen_stable_slate_draw;
    }

    bool has_successful_command_list_hijack() const {
        return m_has_successful_command_list_hijack;
    }

    bool prefers_slate_thread_for_session() const {
        return m_prefer_slate_thread_for_session;
    }

    bool has_seen_prerender_viewfamily() const {
        return m_has_seen_prerender_viewfamily;
    }

    bool has_seen_nascar25_ui_render_callback() const {
        return m_nascar25_ui_render_callback_seen.load(std::memory_order_acquire);
    }

    void note_nascar25_render_pose_handoff(uint32_t frame_count);

    bool has_scene_view_family_offsets_ready() const {
        return m_has_scene_view_family_offsets_ready;
    }

    bool set_dune_character_creation_active(bool active) {
        return m_dune_character_creation_active.exchange(active, std::memory_order_acq_rel);
    }

    bool is_dune_character_creation_active() const {
        return m_dune_character_creation_active.load(std::memory_order_acquire);
    }

    void set_dune_has_live_pawn(bool active) {
        m_dune_has_live_pawn.store(active, std::memory_order_release);
    }

    bool dune_has_live_pawn() const {
        return m_dune_has_live_pawn.load(std::memory_order_acquire);
    }

    std::optional<uevr::dune_menu::Observation> get_dune_mono_menu_observation();
    std::optional<uevr::dune_menu::Observation> get_dune_openvr_menu_observation();

    struct DuneTrueStereoFrameSnapshot {
        uint32_t render_frame{};
        uint8_t eye{};
    };

    struct NativeStereoFramePacket {
        std::shared_ptr<const VRRenderTargetManager_Base::SceneCaptureTargetSnapshot> capture{};
        std::shared_ptr<const uevr::ue59_native::dx11::Binding> ue59_dx11_binding{};
        sdk::FSceneViewFamily* family{};
        sdk::FSceneView* left_view{};
        sdk::FSceneView* right_view{};
        sdk::FSceneViewStateInterface* left_state{};
        sdk::FSceneViewStateInterface* right_state{};
        sdk::FRenderTarget* main_target{};
        sdk::FSceneInterface* scene{};
        sdk::FRenderTarget* ue59_planar_right_target{};
        uint64_t serial{};
        uint64_t capture_generation{};
        uint64_t d3d11_snapshot_transaction{};
        uint32_t engine_frame{};
        int32_t render_frame{};
        int32_t player_index{-1};
        uint32_t left_pass{};
        uint32_t right_pass{};
        uevr::stalker2_native::Key stalker_key{};
        std::array<XrView, 2> stalker_views{};
        std::optional<uevr::openvr_pose::StereoSnapshot> stalker_openvr_pose;
        bool stalker_pose_valid{};
        uint32_t stalker_pose_frame{};
        // Observation only; never used to accept a packet or retime a frame.
        uevr::native_frame::ClockStamp diagnostic_clock{};
    };

    bool is_nascar_native_ready() const { return m_nascar_native_ready.load(std::memory_order_acquire); }

    std::shared_ptr<const NativeStereoFramePacket> get_native_stereo_frame_packet_for_submit(
        int32_t render_frame, uevr::native_frame::Backend backend = uevr::native_frame::Backend::unknown,
        uevr::native_frame::Ticket* diagnostic_ticket = nullptr,
        uevr::openxr_submit_guard::StaleCapture* stale_capture_for_submit_guard = nullptr) const;
    bool ue59_dx11_split_pending(int32_t render_frame) const;
    void note_native_stereo_frame_packet_consumed(uint64_t serial,
        const uevr::ue59_native::dx11::Binding* submitted_dx11_binding = nullptr);
    void reject_native_stereo_frame_packet(uint64_t serial, const char* detail);
    void sync_stalker2_native_experiment(bool enabled);
    uint64_t stalker2_native_epoch() const { return m_stalker2_native_packets.epoch(); }
    void note_stalker2_rhi_handoff(uint32_t frame);
    bool stalker2_native_capability() const;
    std::shared_ptr<const NativeStereoFramePacket> stalker2_latest_packet() const { return m_stalker2_native_packets.latest(); }
    std::shared_ptr<const NativeStereoFramePacket> get_stalker2_native_packet(uint32_t frame,
        uevr::native_frame::Ticket* ticket) const;
    void reject_stalker2_native_packet(const std::shared_ptr<const NativeStereoFramePacket>& packet, const char* detail);
    uevr::native_frame::Ticket observe_stalker2_native_pair(const NativeStereoFramePacket& packet,
        uint32_t frame, bool reused) const;
    void observe_native_frame_engine(uint32_t frame);
    void observe_native_frame_present(int32_t frame);
    void record_native_frame_stage(const NativeStereoFramePacket& packet,
        uevr::native_frame::Ticket ticket, uevr::native_frame::Backend backend,
        uevr::native_frame::Runtime runtime, uevr::native_frame::Stage stage,
        int32_t api_result = 0, uint8_t submit_eye = 2, uint8_t submit_call = 0,
        const void* copy_source = nullptr, const void* copy_destination = nullptr) const;

    std::optional<DuneTrueStereoFrameSnapshot> get_dune_true_stereo_frame_snapshot() const {
        const auto packed = m_dune_true_stereo_frame.load(std::memory_order_acquire);
        if ((packed & 0x2ull) == 0) {
            return std::nullopt;
        }

        return DuneTrueStereoFrameSnapshot{
            .render_frame = static_cast<uint32_t>(packed >> 2),
            .eye = static_cast<uint8_t>(packed & 0x1ull),
        };
    }

    std::string get_dune_final_output_probe_status_text() const;

    void note_stable_slate_draw() {
        if (!m_has_seen_stable_slate_draw) {
            m_has_seen_stable_slate_draw = true;
            m_first_stable_slate_draw_at = std::chrono::steady_clock::now();
        }
    }

    void note_prerender_viewfamily_seen() {
        m_has_seen_prerender_viewfamily = true;
    }

    void note_scene_view_family_offsets_ready() {
        m_has_scene_view_family_offsets_ready = true;
    }

    void note_successful_command_list_hijack() {
        m_has_successful_command_list_hijack = true;
    }

    uintptr_t get_daysgone_slate_native_ui_target() const {
        return m_daysgone_slate_native_ui_target.load();
    }

    uint32_t get_daysgone_slate_native_ui_width() const {
        return m_daysgone_slate_native_ui_width.load();
    }

    uint32_t get_daysgone_slate_native_ui_height() const {
        return m_daysgone_slate_native_ui_height.load();
    }

    bool should_use_daysgone_slate_ui_overlay() const {
        return m_daysgone_bend_ui_use_slate_overlay->value() &&
            m_daysgone_slate_native_ui_target.load() != 0;
    }

    uintptr_t get_daysgone_openvr_ahud_source() const;
    void note_daysgone_ahud_overlay_submitted(uintptr_t openvr_source = 0);

    void invalidate_daysgone_ahud_submission() {
        m_daysgone_ahud_overlay_ready.store(false, std::memory_order_release);
        m_daysgone_ahud_overlay_last_submit_frame.store(0, std::memory_order_relaxed);
        m_daysgone_openvr_ahud_submitted_source.store(0, std::memory_order_relaxed);
    }

    void reset_daysgone_ahud_overlay_readiness() {
        invalidate_daysgone_ahud_submission();
        m_daysgone_slate_consumer_target_frame.store(0, std::memory_order_relaxed);
    }

    float get_daysgone_slate_ui_key_threshold() const {
        return m_daysgone_bend_ui_key_threshold->value();
    }

    float get_daysgone_slate_ui_key_softness() const {
        return m_daysgone_bend_ui_key_softness->value();
    }

    float get_daysgone_slate_ui_key_opacity() const {
        return m_daysgone_bend_ui_key_opacity->value();
    }

    float get_daysgone_slate_ui_offset_x() const {
        return m_daysgone_bend_ui_screen_offset_x->value();
    }

    float get_daysgone_slate_ui_offset_y() const {
        return m_daysgone_bend_ui_screen_offset_y->value();
    }

    float get_daysgone_slate_ui_scale() const {
        return m_daysgone_bend_ui_screen_scale->value() * m_daysgone_bend_ui_draw_scale->value();
    }

    bool should_split_daysgone_slate_ui_overlay() const {
        return m_daysgone_bend_ui_split_overlay->value();
    }

    float get_daysgone_slate_ui_menu_src_x() const {
        return m_daysgone_bend_ui_menu_src_x->value();
    }

    float get_daysgone_slate_ui_menu_src_y() const {
        return m_daysgone_bend_ui_menu_src_y->value();
    }

    float get_daysgone_slate_ui_menu_src_w() const {
        return m_daysgone_bend_ui_menu_src_w->value();
    }

    float get_daysgone_slate_ui_menu_src_h() const {
        return m_daysgone_bend_ui_menu_src_h->value();
    }

    float get_daysgone_slate_ui_menu_offset_x() const {
        return m_daysgone_bend_ui_menu_offset_x->value();
    }

    float get_daysgone_slate_ui_menu_offset_y() const {
        return m_daysgone_bend_ui_menu_offset_y->value();
    }

    float get_daysgone_slate_ui_menu_scale() const {
        return m_daysgone_bend_ui_menu_scale->value();
    }

    float get_daysgone_slate_ui_footer_src_y() const {
        return m_daysgone_bend_ui_footer_src_y->value();
    }

    float get_daysgone_slate_ui_footer_src_h() const {
        return m_daysgone_bend_ui_footer_src_h->value();
    }

    bool should_recreate_textures() const {
        return m_wants_texture_recreation;
    }

    void set_should_recreate_textures(bool recreate) {
        m_wants_texture_recreation = recreate;
        m_skip_next_adjust_view_rect = true;
    }

    void on_device_reset() override {
        if (m_recreate_textures_on_reset->value()) {
            m_wants_texture_recreation = true;
        }
    }

    bool invalidate_ue57_resolution_dependent_state(
        uint32_t old_width,
        uint32_t old_height,
        uint32_t new_width,
        uint32_t new_height);

    void on_config_load(const utility::Config& cfg, bool set_defaults) {
        for (IModValue& option : m_options) {
            option.config_load(cfg, set_defaults);
        }
    }

    void on_config_save(utility::Config& cfg) {
        for (IModValue& option : m_options) {
            option.config_save(cfg);
        }
    }

    void on_frame() override;
    void on_draw_ui() override;
    void draw_daysgone_bend_ui_controls();

    auto get_frame_delay_compensation() const {
        return m_frame_delay_compensation->value();
    }

    auto& get_slate_thread_worker() {
        return m_slate_thread_worker;
    }

    bool has_slate_hook() {
        return (bool)m_slate_thread_hook || m_nascar_slate_getter.active() || (bool)m_swgr_slate_output_hook;
    }

    uintptr_t get_scene_view_constructor_hook_target_address() const {
        return reinterpret_cast<uintptr_t>(m_sceneview_data.constructor_hook.target());
    }

    const std::vector<uint8_t>& get_scene_view_constructor_original_bytes() const {
        return m_sceneview_data.constructor_hook.original_bytes();
    }

    uintptr_t get_slate_hook_target_address() const {
        if (m_swgr_slate_output_hook) { return m_swgr_slate_output_hook.target_address(); }
        return m_slate_thread_hook.target_address();
    }

    bool has_engine_tick_hook() {
        return m_hooked_game_engine_tick;
    }

    auto& get_embedded_rtm() {
        return m_embedded_rtm;
    }

    bool m_inside_manual_view_offset{false};

    void calculate_stereo_view_offset_(const int32_t view_index, Rotator<float>* view_rotation, const float world_to_meters, Vector3f* view_location) {
        m_inside_manual_view_offset = true;
        calculate_stereo_view_offset(nullptr, view_index, view_rotation, world_to_meters, view_location);
        m_inside_manual_view_offset = false;
    }

    bool is_in_viewport_client_draw() const;
    bool ue6_native_fix_supported() const;

    bool ue6_direct_redraw_ready() const {
        return m_ue6_direct_return.load(std::memory_order_acquire) != 0;
    }

    bool is_ignoring_next_viewport_draw() const {
        return m_ignore_next_viewport_draw;
    }

    auto& get_last_pre_rotation() {
        return m_last_pre_rotation;
    }

    auto& get_last_pre_rotation_double() {
        return m_last_pre_rotation_double;
    }

    // Do not call these directly
    static void setup_view(ISceneViewExtension* extension, sdk::FSceneViewFamily& view_family, sdk::FSceneView& view);
    static void setup_viewpoint(ISceneViewExtension* extension, void* player_controller, void* view_info);
    static void setup_view_projection_matrix(ISceneViewExtension* extension, void* projection_data);
    static void localplayer_setup_viewpoint(void* localplayer, void* view_info, void* pass);
    static void setup_view_family(ISceneViewExtension* extension, sdk::FSceneViewFamily& view_family);
    static void begin_render_viewfamily_real(void* render_module, sdk::FCanvas* canvas, sdk::FSceneViewFamily* view_family);
    static void begin_render_viewfamily(ISceneViewExtension* extension, sdk::FSceneViewFamily& view_family);
    static void pre_render_viewfamily_renderthread(ISceneViewExtension* extension, sdk::FRHICommandListBase* cmd_list, sdk::FSceneViewFamily& view_family);
    static void pre_render_view_renderthread(ISceneViewExtension* extension, sdk::FRHICommandListBase* cmd_list, sdk::FSceneView& view);
    static void pre_render_dune_frame(ISceneViewExtension* extension, void* graph, sdk::FSceneViewFamily& family);

    const char* get_ghosting_fix_status_text();
    const char* try_get_ghosting_fix_status_text() {
        std::unique_lock lock{m_sceneview_data.mtx, std::try_to_lock};
        return lock.owns_lock() ? get_ghosting_fix_status_text() : "snapshot busy; refresh later";
    }
    const char* get_native_stereo_fix_status_text() const;
    bool is_native_stereo_fix_operational() const;
    bool has_rdg_render_texture_input() const noexcept {
        return m_render_texture_command_input.load(std::memory_order_acquire) != uevr::paradoxdrive_rhi::Input::LegacyRHI;
    }
    bool is_hook_provenance_diagnostics_enabled() const noexcept {
        return m_hook_provenance_diagnostics.load(std::memory_order_acquire);
    }
    const char* get_pre57_slate_ui_observation_status() const {
        std::scoped_lock lock{m_pre57_slate_observation_mutex};
        return uevr::pre57_slate::name(m_pre57_slate_observation.state);
    }
    const char* try_get_pre57_slate_ui_observation_status() const {
        std::unique_lock lock{m_pre57_slate_observation_mutex, std::try_to_lock};
        return lock.owns_lock() ? uevr::pre57_slate::name(m_pre57_slate_observation.state) : "snapshot busy; refresh later";
    }
    uevr::vr_compatibility::UE58DedicatedUICapability get_ue58_dedicated_ui_capability() const {
        return m_ue58_slate_ui_capability.capability.load(std::memory_order_acquire);
    }
    bool is_ue58_automatic_ui_route_ready() const {
        return uevr::vr_compatibility::should_enable_ue58_automatic_ui_route(
            get_ue58_dedicated_ui_capability());
    }
    bool requires_ue58_synthetic_ui_target() const {
        return uevr::vr_compatibility::should_create_ue58_synthetic_ui_target(
            get_ue58_dedicated_ui_capability());
    }
    const char* get_dibr_single_view_status_text() const;
    bool is_dibr_single_view_active() const;
    uint32_t get_dibr_single_view_suppressed_frames() const { return m_dibr_single_view_suppressed_frames.load(std::memory_order_acquire); }
    uint32_t get_dibr_single_view_fallback_frames() const { return m_dibr_single_view_fallback_frames.load(std::memory_order_acquire); }
    const char* get_splitscreen_compatibility_status_text();

private:
    std::string build_hook_provenance_json();
    void update_pre57_slate_ui_observation();
    void note_pre57_slate_ui_texture(uintptr_t texture, uintptr_t renderer = 0);
    static void pre57_slate_ui_observation_hook(safetyhook::Context& context);
    void draw_hook_provenance_diagnostics();
    void note_ue58_slate_ui_runtime_observation(
        uintptr_t original,
        uintptr_t scene_target,
        uint64_t width,
        uint32_t height,
        uint32_t format,
        bool target_desc_valid,
        bool scene_relation_valid,
        bool target_is_scene,
        bool target_is_distinct_from_scene,
        uint32_t expected_width,
        uint32_t expected_height);

    std::atomic_bool m_dune_character_creation_active{false};
    std::atomic_bool m_dune_has_live_pawn{false};
    std::atomic_uint64_t m_dune_true_stereo_frame{0};

    void publish_dune_true_stereo_frame(uint32_t render_frame, uint8_t eye) {
        m_dune_true_stereo_frame.store(
            (static_cast<uint64_t>(render_frame) << 2) | 0x2ull | (eye & 0x1u),
            std::memory_order_release);
    }

    void invalidate_dune_true_stereo_frame() {
        m_dune_true_stereo_frame.store(0, std::memory_order_release);
    }

    bool hook();
    bool standard_fake_stereo_hook(uintptr_t vtable);
    bool nonstandard_create_stereo_device_hook();
    bool nonstandard_create_stereo_device_hook_5_54();
    bool nonstandard_create_stereo_device_hook_4_27();
    bool nonstandard_create_stereo_device_hook_4_22();
    bool nonstandard_create_stereo_device_hook_4_18();
    
    bool hook_game_viewport_client();
    void attempt_hook_bodycam_scene_viewport_init_rhi();
    void attempt_hook_bodycam_update_pre_exposure();
    void attempt_hook_ue59_planar_reflections();
    bool setup_view_extensions();

    static std::optional<uintptr_t> locate_fake_stereo_rendering_constructor();
    static std::optional<uintptr_t> locate_fake_stereo_rendering_vtable();
    static std::optional<uintptr_t> locate_active_stereo_rendering_device();
    static inline uintptr_t s_stereo_rendering_device_offset{0}; // GEngine

    std::optional<uint32_t> get_stereo_view_offset_index(uintptr_t vtable);

    bool patch_vtable_checks();
    bool attempt_runtime_inject_stereo();
    bool hook_ue418_oculus_pixel_density_sink();
    bool attempt_hook_dune_dlss_output();
    bool attempt_hook_dune_ffx_frame_resources();
    bool attempt_hook_dead_island_ue425_compute_light_grid();
    bool attempt_hook_dead_island_ue425_hair_light_indices();
    void attempt_hook_split_fiction_haze_view_builder(sdk::UGameViewportClient* viewport_client);
    void attempt_hook_naruto_ue416_init_dynamic_rhi(sdk::FViewport* viewport);
    void attempt_hook_naruto_ue416_projection_rect();
    void attempt_hook_naruto_ue416_draw_stereo_predicate();
    void post_init_properties(uintptr_t localplayer);
    void try_adopt_scene_viewport_render_target(sdk::FViewport* viewport, const char* source);
    void update_daysgone_ui_telemetry();
    void log_daysgone_ui_telemetry_game_thread();
    void update_daysgone_bend_ui_placement_fix();
    void apply_daysgone_bend_ui_placement_fix_game_thread();
    void restore_daysgone_bend_ui_placement_fix_game_thread();

    // Hooks
    // UGameEngine
    static void* engine_tick_hook(sdk::UGameEngine* engine, float delta, bool idle);

    // FSceneView
    static sdk::FSceneView* sceneview_constructor(sdk::FSceneView* sceneview, sdk::FSceneViewInitOptions* init_options, void* a3, void* a4);

    // Naruto's UE4.16 build omits the stock stereo sizing branch in
    // FSceneViewport::InitDynamicRHI. This hook changes only its allocation locals.
    static void naruto_ue416_init_dynamic_rhi_size_hook(safetyhook::Context& ctx);
    // Its LocalPlayer projection override also skips AdjustViewRect. Restore only
    // the validated per-eye rectangles after GetProjectionData succeeds.
    static void naruto_ue416_projection_rect_hook(safetyhook::Context& ctx);
    // Naruto's UGameViewportClient::Draw calls a shipping stub that always
    // reports stereo disabled. Override only that validated Draw callsite.
    static void naruto_ue416_draw_stereo_predicate_hook(safetyhook::Context& ctx);
    
    // IStereoRendering
    static bool is_stereo_enabled(FFakeStereoRendering* stereo);
    static void adjust_view_rect(FFakeStereoRendering* stereo, int32_t index, int* x, int* y, uint32_t* w, uint32_t* h);
    static void calculate_stereo_view_offset(FFakeStereoRendering* stereo, const int32_t view_index, Rotator<float>* view_rotation,
        const float world_to_meters, Vector3f* view_location);
    static Matrix4x4f* calculate_stereo_projection_matrix(FFakeStereoRendering* stereo, Matrix4x4f* out, const int32_t view_index);
    static void render_texture_render_thread(FFakeStereoRendering* stereo, void* command_input,
        FRHITexture2D* backbuffer, FRHITexture2D* src_texture, double window_size);
    static void init_canvas(FFakeStereoRendering* stereo, sdk::FSceneView* view, UCanvas* canvas);
    static uint32_t get_desired_number_of_views_hook(FFakeStereoRendering* stereo, bool is_stereo_enabled);
    static EStereoscopicPass get_view_pass_for_index_hook(FFakeStereoRendering* stereo, bool stereo_requested, int32_t view_index);
    static bool ue418_oculus_update_pixel_density_hook(void* settings);
    static void* dune_dlss_add_passes_hook(
        void* upscaler,
        void* outputs,
        void* graph_builder,
        void* view,
        void* pass_inputs);
    static void dune_ffx_register_frame_resources_hook(
        void* backend,
        void* resource,
        uint64_t frame_id);
    static void dead_island_ue425_compute_light_grid_hook(safetyhook::Context& ctx);
    static void dead_island_ue425_hair_light_indices_hook(safetyhook::Context& ctx);
    static void split_fiction_haze_view_builder_hook(
        void* viewport_client,
        void* viewport,
        void* family_output,
        void* build_flags,
        void* collected_views,
        void* auxiliary_output);

    static IStereoRenderTargetManager* get_render_target_manager_hook(FFakeStereoRendering* stereo);
    void observe_ue58_render_target_manager_abi(uintptr_t return_address);
    static IStereoLayers* get_stereo_layers_hook(FFakeStereoRendering* stereo);

    // LocalPlayer
    static void post_calculate_stereo_projection_matrix(safetyhook::Context& ctx);
    static void pre_get_projection_data(safetyhook::Context& ctx);

    // Slate
    static void* slate_draw_window_render_thread(void* renderer, void* command_list, void* viewport_info, 
                                                 void* elements, void* params, void* unk1, void* unk2);
    static void ue57_add_slate_draw_elements_pass_hook(safetyhook::Context& ctx);
    static void slate_output_texture_register_hook_impl(safetyhook::Context& ctx, bool ue58);
    static void ue55_slate_output_texture_register_hook(safetyhook::Context& ctx);
    static void stupid_never_dies_ui_hook(safetyhook::Context& ctx, bool lookup);
    static void swgr_slate_output_hook(safetyhook::Context& ctx);
    static void swgr_slate_output_restore_hook(safetyhook::Context& ctx);
    static void swgr_bink_overlay_hook(void* viewport_closure, void* commands);
    static void swgr_bink_packet_hook(safetyhook::Context& ctx);
    void attempt_hook_swgr_bink_overlay();
    static void swgr_bink_seek_hook(safetyhook::Context& ctx);
    static void swgr_bink_seek_display_hook(safetyhook::Context& ctx);
    void service_swgr_bink_seek_budget();
    static void* sw_zero_company_ue56_register_external_texture_hook(
        void* graph_builder, void* texture, const wchar_t* name, uint8_t flags);
    static void* goweday_register_external_texture_hook(
        void* graph_builder, void* texture, const wchar_t* name, uint8_t flags);
    static void ue58_slate_output_texture_register_hook(safetyhook::Context& ctx);
    static void daysgone_slate_intermediate_buffer_hook(safetyhook::Context& ctx);
    static void daysgone_bend_taa_composite_hook(safetyhook::Context& ctx);
    static void daysgone_bend_taa_slate_texture_hook(safetyhook::Context& ctx);
    static void daysgone_bend_taa_temporal_slate_texture_hook(safetyhook::Context& ctx);
    bool try_redirect_daysgone_bend_slate_texture(
        uintptr_t pass,
        uintptr_t loaded_rhi_texture,
        const char* variant,
        uintptr_t& replacement_rhi_texture);
    static void windrose_hfsm_state_enter_hook(void* state);
    static void windrose_hfsm_state_exit_hook(void* state, uintptr_t destination_name);
    static void windrose_hfsm_component_enter_hook(void* component);
    static void windrose_hfsm_component_exit_hook(void* component, uintptr_t destination_name, int32_t reason);
    static void windrose_layout_template_enter_hook(void* layout);
    static void windrose_layout_template_exit_hook(void* layout, uintptr_t destination_name, int32_t reason);
    bool attempt_hook_windrose_hfsm_ui();

    // FViewport
    static void* viewport_destructor_hook(void* viewport, void* a2, void* a3, void* a4);
    static void viewport_draw_hook(void* viewport, bool should_present);
    static FRHITexture2D** viewport_get_render_target_texture_hook(sdk::FViewport* viewport);

    // UGameViewportClient
    static void game_viewport_client_draw_hook(sdk::UGameViewportClient*, sdk::FViewport*, sdk::FCanvas*, void*);
    bool attempt_hook_mib_chase_hud();
    static void mib_chase_draw_hud_hook(void* hud);
    static void mib_chase_draw_tile_hook(void* item, sdk::FCanvas* canvas);

    // FSceneViewport
    static void update_viewport_rhi_hook(void* viewport, size_t destroyed, size_t new_size_x, size_t new_size_y, size_t new_window_mode, size_t preferred_pixel_format);
    static void bodycam_scene_viewport_init_rhi_hook(
        void* render_resource,
        void* rhi_command_list);
    static void bodycam_update_pre_exposure_hook(void* view);
    static void ue59_planar_reflection_setup_hook(const void* view, const void* proxy, void* uniforms);

    std::unique_ptr<ThreadWorker<FRHICommandListImmediate*>> m_slate_thread_worker{std::make_unique<ThreadWorker<FRHICommandListImmediate*>>()};

    enum class GhostingFixState : uint8_t {
        Off,
        WaitingForHooks,
        LearningViewStates,
        OrientingViewStates,
        PairReady,
        NaturallySeparated,
        Active,
        FailedClosed,
    };

    enum class NativeStereoFixState : uint8_t {
        Off,
        WaitingForHooks,
        WaitingForTarget,
        LearningMainFamily,
        LearningEyePair,
        TransitionHold,
        PairReady,
        Active,
        FailedClosed,
        RequiresPrimarySingleton,
    };

    struct NativeStereoViewMetadata {
        sdk::FSceneViewFamily* family{};
        sdk::FSceneViewStateInterface* state{};
        sdk::FSceneInterface* scene{};
        int32_t player_index{-1};
        bool player_index_valid{};
        uint32_t original_stereo_pass{};
        uint32_t frame{};
        FIntRect view_rect{};
        FIntRect constrained_view_rect{};
        uint64_t projection_hash{};
        bool projection_valid{};
    };

    void set_native_stereo_fix_state(NativeStereoFixState state, const char* detail = nullptr);
    void invalidate_native_stereo_frame_packet(NativeStereoFixState state, const char* detail);
    void publish_native_stereo_frame_packet(std::shared_ptr<const NativeStereoFramePacket> packet);

    struct GhostingFixOwner {
        sdk::UObject* engine{};
        uintptr_t engine_vtable{};
        uintptr_t engine_class{};
        int32_t engine_index{-1};
        int32_t engine_serial{};
        uintptr_t game_instance_slot{};
        sdk::UObject* game_instance{};
        uintptr_t game_instance_vtable{};
        uintptr_t game_instance_class{};
        int32_t game_instance_index{-1};
        int32_t game_instance_serial{};
        uintptr_t local_players_header{};
        uintptr_t local_players_data{};
        int32_t local_players_count{};
        int32_t local_players_capacity{};
        uintptr_t local_player_slot{};
        sdk::UObject* local_player{};
        uintptr_t local_player_vtable{};
        uintptr_t local_player_class{};
        int32_t local_player_index{-1};
        int32_t local_player_serial{};
        uintptr_t view_states_header{};
        uintptr_t view_states_data{};
        int32_t view_states_count{};
        int32_t view_states_capacity{};
        uint32_t view_state_stride{};
        uintptr_t view_state_reference_vtable{};
        uintptr_t eye_state_slot[2]{};
        uintptr_t viewport_client_slot{};
        sdk::UObject* viewport_client{};
        uintptr_t viewport_client_vtable{};
        uintptr_t viewport_client_class{};
        int32_t viewport_client_index{-1};
        int32_t viewport_client_serial{};
        uintptr_t world_slot{};
        sdk::UObject* world{};
        uintptr_t world_vtable{};
        uintptr_t world_class{};
        int32_t world_index{-1};
        int32_t world_serial{};
        uint32_t last_validated_frame{};
        uint32_t stable_frames{};
        bool view_states_are_array{};
        bool uses_uobject_hook_validation{};
        bool verified{};
    };

    struct GhostingFixPair {
        sdk::FSceneViewStateInterface* eye_state[2]{};
        sdk::FSceneViewStateInterface* pending_eye_state[2]{};
        uint8_t pending_eye_observations[2]{};
        sdk::FSceneViewStateInterface* pending_left_source_state{};
        uint8_t pending_left_source_observations{};
        uint32_t pending_left_source_frame{};
        bool pending_left_source_frame_valid{};
        uintptr_t scene{};
        uintptr_t pending_scene{};
        uint8_t pending_scene_observations[2]{};
        bool pending_scene_has_unknown_state{};
        uint64_t first_seen_observation{};
        uint64_t last_seen_observation{};
        uint32_t generation{};
        bool orientation_confirmed{};
        bool logged_naturally_separated{};
        bool logged_owner_unavailable{};
        bool logged_owner_stabilizing{};
        bool logged_owner_validation_failed{};
        GhostingFixOwner owner{};
    };

    static bool bind_ghosting_fix_owner(GhostingFixPair& pair, const char* log_label = "GhostingFix");
    static bool orient_legacy_ghosting_fix_pair_from_owner(GhostingFixPair& pair);
    static bool validate_ghosting_fix_owner(const GhostingFixPair& pair, const char** failure_stage = nullptr);
    static bool refresh_ghosting_fix_owner(GhostingFixPair& pair, const char* log_label = "GhostingFix");

    enum class SplitScreenCompatibilityState : uint8_t {
        Off,
        WaitingForViews,
        PairReady,
        FailedClosed,
    };

    struct SplitScreenViewMetadata {
        sdk::FSceneViewFamily* family{};
        sdk::FSceneViewStateInterface* state{};
        int32_t player_index{};
        uint32_t original_stereo_pass{};
        uint8_t effective_eye{};
        uint32_t frame{};
        bool synthetic_split_fiction_haze{};
    };

    struct {
        std::recursive_mutex mtx{};
        safetyhook::InlineHook constructor_hook{};
        std::unordered_set<sdk::FSceneViewStateInterface*> known_scene_states;
        bool inside_post_init_properties{false};

        uint32_t last_frame_count{};
        uint32_t last_index{};

        GhostingFixPair ghosting_pair{};
        GhostingFixState ghosting_state{GhostingFixState::Off};
        uint64_t ghosting_observation_serial{};
        uint64_t ghosting_learning_start_observation{};
        uint64_t ghosting_fail_observation{};
        uint64_t ghosting_last_right_eye_remap_observation{};
        uint64_t ghosting_right_eye_remap_count{};
        std::chrono::steady_clock::time_point ghosting_last_right_eye_remap_time{};
        bool ghosting_logged_bootstrap_disabled{};
        uintptr_t ghosting_bootstrap_scene{};
        uint32_t ghosting_bootstrap_last_frame{};
        uint32_t ghosting_bootstrap_stable_frames{};
        uint32_t ghosting_bootstrap_next_attempt_frame{};
        uint32_t ghosting_bootstrap_pulse_until_frame{};
        uint8_t ghosting_bootstrap_attempts{};
        bool ghosting_bootstrap_ready{};
        bool ghosting_logged_bootstrap_deferred{};
        bool ghosting_bootstrap_was_enabled{};

        // Source-backed pair used only to separate Native Fix histories when
        // legacy LocalPlayer code feeds both constructors the left-eye state.
        GhostingFixPair native_stereo_state_pair{};
        std::unordered_map<sdk::FSceneView*, NativeStereoViewMetadata> native_stereo_views{};
        uint32_t native_stereo_metadata_frame{};
        uintptr_t native_stereo_target{};
        uintptr_t native_stereo_scene{};
        uint64_t native_stereo_capture_generation{};
        uint32_t native_stereo_stable_frames{};

        std::unordered_map<sdk::FSceneView*, SplitScreenViewMetadata> splitscreen_views{};
        uint32_t splitscreen_metadata_frame{};
        uint32_t splitscreen_last_success_frame{};
        SplitScreenCompatibilityState splitscreen_state{SplitScreenCompatibilityState::Off};

        // For keeping track of what the states were before our modifications.
        std::unordered_map<sdk::FSceneViewStateInterface*, sdk::FSceneViewInitOptionsUE4> view_init_options_ue4{};
        std::unordered_map<sdk::FSceneViewStateInterface*, sdk::FSceneViewInitOptionsUE50To53> view_init_options_ue50_to_53{};
        std::unordered_map<sdk::FSceneViewStateInterface*, sdk::FSceneViewInitOptionsUE5> view_init_options_ue5{};
        std::unordered_set<uintptr_t> seen_retaddrs{};
    } m_sceneview_data;

    std::atomic<NativeStereoFixState> m_native_stereo_fix_state{NativeStereoFixState::Off};
    std::atomic<std::shared_ptr<const NativeStereoFramePacket>> m_native_stereo_frame_packet{};
    std::atomic<uint64_t> m_ue59_dx11_split_clocks{UINT64_MAX};
    uevr::stalker2_native::PacketRing<NativeStereoFramePacket> m_stalker2_native_packets{};
    std::atomic_bool m_stalker2_native_experiment{};
    std::atomic<uint64_t> m_native_stereo_packet_serial{};
    std::atomic<uint64_t> m_native_stereo_consumed_serial{};
    std::atomic<uint64_t> m_native_stereo_rejected_capture_generation{};
    mutable uevr::native_frame::Recorder<> m_native_frame_diagnostics{};
    std::atomic<uint64_t> m_native_stereo_ue57_capability_failure_generation{};
    std::atomic_bool m_native_stereo_localplayer_bootstrap_failed{};
    std::atomic_bool m_ktjl_view_states_ready{};

    safetyhook::InlineHook m_localplayer_get_viewpoint_hook{};
    safetyhook::InlineHook m_tick_hook{};
    uevr::nascar::ObjectVTable m_nascar_tick{}, m_nascar_draw{}, m_nascar_slate_getter{}, m_nascar_stereo{};
    std::atomic_uintptr_t m_nascar_viewport{};
    std::atomic_bool m_nascar_ready{};
    std::atomic_uint64_t m_nascar_ui_routes{};
    std::atomic_bool m_nascar_synced_redraw_validated{};
    std::atomic_uint64_t m_nascar_synced_redraws{}, m_nascar_synced_redraw_rejections{};
    uevr::nascar::SyncedRedraw m_nascar_pending_redraw{};
    uint64_t m_nascar_draw_serial{};
    bool m_nascar_redrawing{};
    uevr::nascar::ObjectVTable m_nascar_localplayer{};
    uevr::nascar::ObjectVTable m_nascar_renderer{};
    uevr::nascar::GhostOwnerGate m_nascar_native_owner{};
    uevr::nascar::NativePairGate m_nascar_native_pair{};
    std::array<uevr::nascar::NativeView, 2> m_nascar_native_views{};
    std::array<uint32_t, 2> m_nascar_native_view_counts{};
    std::atomic_bool m_nascar_native_ready{};
    std::atomic_uint32_t m_nascar25_first_render_pose_frame{};
    bool m_nascar_native_attempted{}, m_nascar_native_validated{}, m_nascar_native_requested{}, m_nascar_native_failed{};
    bool install_nascar_localplayer(uintptr_t player);
    void prepare_nascar_native_view();
    void record_nascar_native_view(const uevr::nascar::NativeCall& call, sdk::FSceneView* view);
    static void nascar_begin_render_family(void* renderer, sdk::FCanvas* canvas, sdk::FSceneViewFamily* family);
    uevr::nascar::GhostOwnerGate m_nascar_ghost_owner{};
    bool m_nascar_ghost_validated{}, m_nascar_ghost_validation_attempted{}, m_nascar_ghost_failed{};
    std::atomic<uevr::nascar::GhostStatus> m_nascar_ghost_status{uevr::nascar::GhostStatus::Off};
    std::atomic_uint64_t m_nascar_ghost_last_consumer_ms{}, m_nascar_ghost_consumers{};
    uint64_t m_nascar_ghost_left_frame{UINT64_MAX};
    uint32_t m_nascar_ghost_pairs{};
    uintptr_t m_nascar_ghost_right_state{};
    std::optional<uevr::nascar::GhostOwner> nascar_ghost_owner() const;
    bool nascar_ghost_states(uintptr_t player, uintptr_t& left, uintptr_t& right) const;
    void prepare_nascar_ghost_view();
    static sdk::FSceneView* nascar_calc_scene_view(void* player, sdk::FSceneViewFamily* family,
        void* location, void* rotation, sdk::FViewport* viewport, void* drawer, int32_t index);
    static bool nascar_init_options(void* player, void* options, sdk::FViewport* viewport, void* drawer, int32_t index);
    static bool nascar_projection_data(void* player, sdk::FViewport* viewport, void* data, int32_t index);
    std::optional<uevr::nascar::RedrawIdentity> nascar_redraw_identity() const;
    void queue_nascar_synced_redraw();
    void service_nascar_synced_redraw(sdk::UGameEngine* engine);
    static sdk::FSlateResource* nascar_slate_texture_getter(sdk::ISlateViewport* viewport);
    static void nascar_render_texture(FFakeStereoRendering* stereo, FRDGBuilder* graph,
        FRDGTexture* backbuffer, FRDGTexture* source, uevr::nascar::WindowSize window_size);
    static void nascar25_render_texture(FFakeStereoRendering* stereo, FRHICommandListImmediate* immediate,
        FRHITexture2D* backbuffer, FRHITexture2D* source, uevr::nascar::WindowSize25 window_size);
    void call_game_viewport_draw_original(sdk::UGameViewportClient* self, sdk::FViewport* viewport, sdk::FCanvas* canvas, void* a4);
    safetyhook::InlineHook m_adjust_view_rect_hook{};
    safetyhook::InlineHook m_calculate_stereo_view_offset_hook_inline{};
    std::unique_ptr<PointerHook> m_calculate_stereo_view_offset_hook_ptr{}; // some games have a short jmp which isnt supported by safetyhook right now so we use pointerhook
    safetyhook::InlineHook m_calculate_stereo_projection_matrix_hook{};
    safetyhook::InlineHook m_render_texture_render_thread_hook{};
    std::atomic<uevr::paradoxdrive_rhi::Input> m_render_texture_command_input{uevr::paradoxdrive_rhi::Input::LegacyRHI};
    safetyhook::InlineHook m_ue418_oculus_pixel_density_hook{};
    safetyhook::InlineHook m_dune_dlss_add_passes_hook{};
    safetyhook::InlineHook m_dune_ffx_register_frame_resources_hook{};
    safetyhook::MidHook m_dead_island_ue425_compute_light_grid_hook{};
    safetyhook::MidHook m_dead_island_ue425_hair_light_indices_hook{};
    safetyhook::InlineHook m_split_fiction_haze_view_builder_hook{};
    // State outlives both the observer hook and the existing adapter callbacks.
    std::atomic_bool m_pre57_slate_observation_enabled{};
    std::atomic_uint64_t m_pre57_slate_observation_next_ms{};
    bool m_pre57_slate_observation_attempted{};
    mutable std::mutex m_pre57_slate_observation_mutex{};
    uevr::pre57_slate::Observation m_pre57_slate_observation{};
    std::optional<uevr::pre57_slate::Registration> m_pre57_slate_observation_registration{};
    safetyhook::InlineHook m_slate_thread_hook{};
    safetyhook::MidHook m_stupid_never_dies_ui_hook{};
    safetyhook::MidHook m_stupid_never_dies_ui_lookup_hook{};
    std::optional<uevr::stupid_never_dies_ui::Call> m_stupid_never_dies_ui_call{};
    std::vector<safetyhook::MidHook> m_ue57_slate_elements_hooks{};
    safetyhook::MidHook m_ue55_slate_output_texture_register_hook{};
    safetyhook::MidHook m_pre57_slate_observation_hook{};
    safetyhook::MidHook m_swgr_slate_output_restore_hook{};
    safetyhook::MidHook m_swgr_slate_output_hook{};
    safetyhook::MidHook m_swgr_bink_packet_hook{};
    safetyhook::InlineHook m_swgr_bink_overlay_hook{};
    bool m_swgr_bink_attempted{};
    safetyhook::MidHook m_swgr_bink_seek_hook{};
    safetyhook::MidHook m_swgr_bink_seek_display_hook{};
    bool m_swgr_bink_seek_attempted{};
    std::atomic_bool m_swgr_bink_seek_enabled{};
    std::atomic_uint64_t m_swgr_bink_budgeted_seeks{}, m_swgr_bink_seek_displays{};
    safetyhook::InlineHook m_sw_zero_company_ue56_slate_output_texture_register_hook{};
    safetyhook::InlineHook m_goweday_slate_output_texture_register_hook{};
    std::vector<safetyhook::MidHook> m_ue58_slate_output_texture_register_hooks{};

    struct UE58SlateUICapabilityDiagnostics {
        std::atomic<uevr::vr_compatibility::UE58SlateScannerState> scanner_state{
            uevr::vr_compatibility::UE58SlateScannerState::NotRun};
        std::atomic<uevr::vr_compatibility::UE58SlateRouteABI> route_abi{
            uevr::vr_compatibility::UE58SlateRouteABI::Unknown};
        std::atomic<uevr::vr_compatibility::UE58DedicatedUICapability> capability{
            uevr::vr_compatibility::UE58DedicatedUICapability::Unproven};
        std::atomic_uint32_t proven_draw_functions{};
        std::atomic_uint32_t cross_anchor_candidates{};
        std::atomic_uint32_t direct_raw_transactions{};
        std::atomic_uint32_t pooled_wrapper_transactions{};
        std::atomic_uint32_t unclassified_candidates{};
        std::atomic_uint32_t hooked_callsites{};
        std::atomic_uintptr_t draw_function{};
        std::atomic_uintptr_t first_hook_callsite{};
        std::atomic_uintptr_t first_hook_target{};
        std::atomic_uint64_t runtime_observations{};
        std::atomic_uint32_t stable_observations{};
        std::atomic_uint64_t last_observation_signature{};
        std::atomic_uintptr_t original_target{};
        std::atomic_uintptr_t scene_target{};
        std::atomic_uint64_t original_width{};
        std::atomic_uint32_t original_height{};
        std::atomic_uint32_t original_format{};
        std::atomic_uint32_t trusted_width{};
        std::atomic_uint32_t trusted_height{};
        std::atomic_bool runtime_name_validated{};
        std::atomic_bool target_desc_valid{};
        std::atomic_bool scene_relation_valid{};
        std::atomic_bool target_is_scene{};
        std::atomic_bool target_is_distinct_from_scene{};
    } m_ue58_slate_ui_capability{};

    safetyhook::MidHook m_daysgone_slate_intermediate_buffer_hook{};
    safetyhook::MidHook m_daysgone_bend_taa_composite_hook{};
    safetyhook::MidHook m_daysgone_bend_taa_slate_texture_hook{};
    safetyhook::MidHook m_daysgone_bend_taa_temporal_slate_texture_hook{};
    safetyhook::MidHook m_naruto_ue416_init_dynamic_rhi_size_hook{};
    safetyhook::MidHook m_naruto_ue416_projection_rect_hook{};
    safetyhook::MidHook m_naruto_ue416_draw_stereo_predicate_hook{};
    safetyhook::InlineHook m_windrose_hfsm_state_enter_hook{};
    safetyhook::InlineHook m_windrose_hfsm_state_exit_hook{};
    safetyhook::InlineHook m_windrose_hfsm_component_enter_hook{};
    safetyhook::InlineHook m_windrose_hfsm_component_exit_hook{};
    safetyhook::InlineHook m_windrose_layout_template_enter_hook{};
    safetyhook::InlineHook m_windrose_layout_template_exit_hook{};
    safetyhook::InlineHook m_gameviewportclient_draw_hook{};
    safetyhook::InlineHook m_bodycam_scene_viewport_init_rhi_hook{};
    safetyhook::InlineHook m_bodycam_update_pre_exposure_hook{};
    safetyhook::InlineHook m_ue59_planar_reflection_setup_hook{};
    safetyhook::InlineHook m_viewport_draw_hook{}; // for AFR
    safetyhook::InlineHook m_render_module_begin_render_viewfamily_hook{};
    std::atomic<bool> m_render_module_begin_render_viewfamily_observed{};

    // DIBR single-view state is separate from Native Stereo Fix. It only
    // controls the temporary renderer-visible view count after D3D12 has
    // proven a matching DIBR scene/depth source is stable.
    std::atomic<uint32_t> m_dibr_single_view_status{};
    std::atomic<uint32_t> m_dibr_single_view_suppressed_frames{};
    std::atomic<uint32_t> m_dibr_single_view_fallback_frames{};
    uint64_t m_dibr_single_view_generation{};
    uint64_t m_dibr_single_view_latched_generation{};
    uintptr_t m_dibr_single_view_family{};
    uintptr_t m_dibr_single_view_target{};
    uintptr_t m_dibr_single_view_scene{};
    uint32_t m_dibr_single_view_stable_frames{};
    uint32_t m_dibr_single_view_failure_frames{};

    // both of these are used to figure out where the localplayer is, they aren't actively
    // used for anything else, the second one is an alternative hook if the first one
    // deems fruitless.
    safetyhook::MidHook m_calculate_stereo_projection_matrix_post_hook{};
    safetyhook::MidHook m_get_projection_data_pre_hook{};

    std::unique_ptr<PointerHook> m_is_stereo_enabled_hook{};
    std::unique_ptr<PointerHook> m_get_render_target_manager_hook{};
    std::unique_ptr<PointerHook> m_get_stereo_layers_hook{};
    std::unique_ptr<PointerHook> m_init_canvas_hook{};
    std::unique_ptr<PointerHook> m_get_desired_number_of_views_hook{};
    std::unique_ptr<PointerHook> m_get_view_pass_for_index_hook{};
    std::unique_ptr<PointerHook> m_update_viewport_rhi_hook{};
    std::unique_ptr<PointerHook> m_viewport_get_render_target_texture_hook{};
#if defined(UEVR_ENABLE_QUAD_VIEWS)
    uintptr_t m_quad_ahud_slot{}; // Installed and checked on the viewport Draw thread.
#endif
    std::unique_ptr<PointerHook> m_viewport_destructor_hook{};
    std::unique_ptr<PointerHook> m_mib_chase_draw_tile_hook{};
    std::unique_ptr<PointerHook> m_mib_chase_draw_hud_hook{};
    bool m_mib_chase_hud_attempted{};

    std::unique_ptr<IXRTrackingSystemHook> m_tracking_system_hook{};

    struct {
        std::unordered_set<uintptr_t> seen_retaddrs{};
        std::unordered_set<uintptr_t> call_original_retaddrs{};
        std::unordered_set<uintptr_t> redirected_retaddrs{};
        std::recursive_mutex retaddr_mutex{};
        bool has_view_family_tex{false};
        int32_t selected_retaddr{0};
    } m_viewport_rt_hook_data{};

    VRRenderTargetManager m_rtm{};
    VRRenderTargetManager_58 m_rtm_58{};
    VRRenderTargetManager_58_Transitional m_rtm_58_transitional{};
    VRRenderTargetManager_418 m_rtm_418{};
    VRRenderTargetManager_Special m_rtm_special{};
    std::atomic<FRHITexture2D*> m_validated_ue58_scene_viewport_texture{};
    std::atomic<void*> m_validated_ue58_scene_viewport_texture_vtable{};

    Rotator<float> m_last_afr_rotation{};
    Rotator<double> m_last_afr_rotation_double{};

    Rotator<float> m_last_pre_rotation{};
    Rotator<double> m_last_pre_rotation_double{};

    std::atomic<Rotator<float>> m_last_rotation{};
    std::atomic<Rotator<double>> m_last_rotation_double{};

    std::vector<uintptr_t> m_projection_matrix_stack{};
    bool m_hooked_alternative_localplayer_scan{false};

    bool m_hooked{false};
    bool m_tried_hooking{false};
    bool m_finished_hooking{false};
    bool m_hooked_game_engine_tick{false};
    bool m_hooked_slate_thread{false};
    bool m_hooked_ue57_slate_elements_pass{false};
    bool m_hooked_ue55_slate_output_texture_register{false};
    bool m_hooked_ue58_slate_output_texture_register{false};
    bool m_prefer_slate_thread_for_session{false};
    bool m_has_seen_stable_slate_draw{false};
    bool m_has_seen_prerender_viewfamily{false};
    std::atomic<bool> m_nascar25_ui_render_callback_seen{false};
    bool m_has_scene_view_family_offsets_ready{false};
    bool m_has_successful_command_list_hijack{false};
    std::chrono::steady_clock::time_point m_first_stable_slate_draw_at{};
    bool m_attempted_hook_game_engine_tick{false};
    bool m_attempted_hook_slate_thread{false};
    bool m_attempted_hook_slate_thread_alternate{false};
    bool m_attempted_hook_ue57_slate_elements_pass{false};
    std::chrono::steady_clock::time_point m_ue57_dedicated_ui_missing_since{};
    uint32_t m_ue57_dedicated_ui_missing_frames{0};
    bool m_attempted_hook_ue55_slate_output_texture_register{false};
    bool m_attempted_hook_ue58_slate_output_texture_register{false};
    bool m_attempted_hook_daysgone_slate_intermediate_buffer{false};
    bool m_attempted_hook_daysgone_bend_taa_composite{false};
    bool m_attempted_hook_windrose_hfsm_ui{false};
    std::atomic<uintptr_t> m_daysgone_slate_intermediate_last_target{0};
    std::atomic<uintptr_t> m_daysgone_slate_native_ui_target{0};
    std::atomic<uint32_t> m_daysgone_slate_native_ui_width{0};
    std::atomic<uint32_t> m_daysgone_slate_native_ui_height{0};
    static constexpr size_t DAYSGONE_RECENT_SLATE_TARGET_COUNT = 4;
    std::array<std::atomic<uintptr_t>, DAYSGONE_RECENT_SLATE_TARGET_COUNT> m_daysgone_recent_slate_pooled_targets{};
    std::array<std::atomic<uintptr_t>, DAYSGONE_RECENT_SLATE_TARGET_COUNT> m_daysgone_recent_slate_native_targets{};
    std::array<std::atomic<uint32_t>, DAYSGONE_RECENT_SLATE_TARGET_COUNT> m_daysgone_recent_slate_target_frames{};
    std::atomic<uint32_t> m_daysgone_recent_slate_target_write_index{0};
    std::atomic<uint32_t> m_daysgone_slate_consumer_target_frame{0};
    std::atomic_bool m_daysgone_ahud_overlay_ready{false};
    std::atomic<uint32_t> m_daysgone_ahud_overlay_last_submit_frame{0};
    std::atomic_uintptr_t m_daysgone_openvr_ahud_submitted_source{};
    std::atomic_uintptr_t m_daysgone_openvr_ahud_observed_source{};
    std::atomic<uint64_t> m_daysgone_bend_taa_composite_seen{0};
    std::atomic<uint64_t> m_daysgone_bend_taa_composite_crop_suppressed{0};
    std::atomic<uint64_t> m_daysgone_bend_taa_slate_consumer_seen{0};
    std::atomic<uint64_t> m_daysgone_bend_taa_slate_rejected{0};
    std::atomic<uint64_t> m_daysgone_bend_taa_slate_suppressed{0};
    std::atomic<uint64_t> m_daysgone_bend_taa_composite_extent_overrides{0};
    std::atomic<uint64_t> m_daysgone_bend_taa_shader_param_overrides{0};
    std::chrono::steady_clock::time_point m_daysgone_ui_telemetry_last_queue{};
    std::atomic_bool m_daysgone_ui_telemetry_queued{false};
    std::string m_daysgone_ui_telemetry_last_signature{};
    uint64_t m_daysgone_ui_telemetry_log_counter{0};
    std::atomic_bool m_daysgone_bend_ui_fix_queued{false};
    std::chrono::steady_clock::time_point m_daysgone_bend_ui_last_apply{};
    struct DaysGoneBendUIApplySettings {
        uint64_t manual_generation{};
        int32_t mode{};
        bool force_player_camera{};
        bool override_widget_transform{};
        bool override_root_transform{};
        bool force_widget_refresh{};
        bool viewport_slot_fix{};
        bool apply_child_render_transform{};
        bool use_slate_overlay{};
        bool suppress_in_scene_composite{};
        float viewport_slot_offset_x{};
        float viewport_slot_offset_y{};
        float viewport_slot_scale{};
        float viewport_slot_opacity{};
        float distance_from_camera{};
        float camera_fov{};
        float widget_loc_x{};
        float widget_loc_y{};
        float widget_loc_z{};
        float widget_rot_pitch{};
        float widget_rot_yaw{};
        float widget_rot_roll{};
        float widget_scale{};
        float screen_offset_x{};
        float screen_offset_y{};
        float screen_scale{};
        float draw_scale{};
        float root_loc_x{};
        float root_loc_y{};
        float root_loc_z{};
        float key_opacity{};

        bool operator==(const DaysGoneBendUIApplySettings&) const = default;
    };
    std::optional<DaysGoneBendUIApplySettings> m_daysgone_bend_ui_last_apply_settings{};
    std::atomic<uint64_t> m_daysgone_bend_ui_manual_apply_generation{0};
    struct DaysGoneBendUIOriginalState {
        uintptr_t menu3d{};
        uintptr_t widget_main{};
        uintptr_t default_root{};
        bool captured{false};
        float distance_from_camera{};
        float camera_fov{};
        uint8_t use_player_camera{};
        struct {
            float x{};
            float y{};
            float z{};
        } widget_location{}, widget_rotation{}, widget_scale{}, root_location{}, root_rotation{}, root_scale{};
        struct {
            float x{};
            float y{};
        } screen_offset{}, pivot{};
        float screen_scale{};
        float draw_scale{};
        uint8_t disable_occlusion{};
        uint8_t tick_when_offscreen{};
        uint8_t tick_override{};
        uint8_t tick_enabled{};
    } m_daysgone_bend_ui_originals{};
    std::atomic<uintptr_t> m_daysgone_bend_ui_last_menu3d{0};
    std::atomic<uintptr_t> m_daysgone_bend_ui_last_widget_main{0};
    std::atomic<uint64_t> m_daysgone_bend_ui_apply_count{0};
    std::atomic<uint64_t> m_daysgone_bend_ui_restore_count{0};
    bool m_attempted_hook_update_viewport_rhi{false};
    bool m_attempted_hook_fsceneview_constructor{false};
#if defined(UEVR_ENABLE_QUAD_VIEWS)
    std::atomic<bool> m_quad_exposure_constructor{}; // published before enabling the pilot-only hook
#endif
    bool m_attempted_hook_dead_island_ue425_compute_light_grid{false};
    bool m_attempted_hook_dead_island_ue425_hair_light_indices{false};
    bool m_attempted_hook_split_fiction_haze_view_builder{false};
    bool m_attempted_hook_naruto_ue416_init_dynamic_rhi{false};
    bool m_attempted_hook_naruto_ue416_projection_rect{false};
    bool m_attempted_hook_naruto_ue416_draw_stereo_predicate{false};
    bool m_uses_old_rendertarget_manager{false};
    bool m_uses_ue58_rendertarget_manager{false};
    std::atomic<UE58RenderTargetManagerABI> m_ue58_rendertarget_manager_abi{
        UE58RenderTargetManagerABI::Unknown};
    std::mutex m_ue58_rendertarget_manager_abi_mutex{};
    bool m_rendertarget_manager_embedded_in_stereo_device{false}; // 4.17 and below...?
    bool m_special_detected{false};
    bool m_special_detected_4_18{false};
    bool m_special_detected_4_22{false};
    bool m_special_detected_4_27{false};
    bool m_special_detected_5_54{false};
    bool m_manually_constructed{false};
    bool m_pixel_format_cvar_found{false};
    bool m_injected_stereo_at_runtime{false};
    bool m_has_double_precision{false}; // for the projection matrix... AND the view offset... IS UE5 DOING THIS NOW???
    bool m_fixed_localplayer_view_count{false};
    bool m_wants_texture_recreation{false};
    bool m_has_view_extension_hook{false};
    bool m_has_game_viewport_client_draw_hook{false};
    std::atomic_uintptr_t m_ue6_direct_return{0};
    std::atomic_bool m_game_viewport_client_draw_observed{false};
    std::atomic_bool m_bodycam_scene_target_rebuild_requested{false};
    bool m_attempted_hook_bodycam_scene_viewport_init_rhi{false};
    bool m_attempted_hook_bodycam_update_pre_exposure{false};
    std::atomic_bool m_dead_island_2_viewport_allocation_requested{false};
    bool m_skip_next_adjust_view_rect{true};
    bool m_inside_slate_draw_window{false};
    int32_t m_skip_next_adjust_view_rect_count{1};
    uint32_t m_slate_draw_window_thread_id{0};

    // Synchronized AFR
    float m_ignored_engine_delta{0.0f};
    bool m_in_engine_tick{false};
    bool m_in_viewport_client_draw{false};
    bool m_was_in_viewport_client_draw{false}; // for IsStereoEnabled
    bool m_ignore_next_viewport_draw{false};
    bool m_ignore_next_engine_tick{false};
    void* m_last_destroyed_viewport{nullptr}; // used to check if the viewport is destroyed when we call FViewport::Draw again
    void** m_last_viewport_vtable{nullptr};
    std::atomic_uint64_t m_synced_draw_lifecycle_generation{1};
    std::atomic<void*> m_synced_draw_viewport{nullptr};
    std::atomic<void*> m_synced_draw_viewport_client{nullptr};


    bool m_analyzing_view_extensions{false};
    bool m_has_view_extensions_installed{false};

    std::chrono::time_point<std::chrono::high_resolution_clock> m_analyze_view_extensions_start_time{};

    /*FFakeStereoRendering m_stereo_recreation {
        90.0f, 
        (int32_t)1920, 
        (int32_t)1080, 
        (int32_t)2
    };*/

    struct FallbackDevice {
        void* vtable;
        char padding[0x20]{};
    } m_fallback_device;
    std::vector<void*> m_fallback_vtable{};

    // Seems to be the case in <= 4.17
    struct EmbeddedRenderTargetManagerInfo {
        std::unique_ptr<PointerHook> should_use_separate_render_target_hook{};
        std::unique_ptr<PointerHook> calculate_render_target_size_hook{};
        std::unique_ptr<PointerHook> allocate_render_target_texture_hook{};
        std::unique_ptr<PointerHook> need_reallocate_viewport_render_target_hook{};
        std::chrono::steady_clock::time_point last_time_needed_hmd_reallocate{};
        bool should_use_separate_rt_called{true};
        bool need_reallocate_viewport_render_target_called{true};
    } m_embedded_rtm;

    const ModToggle::Ptr m_recreate_textures_on_reset{ ModToggle::create("VR_RecreateTexturesOnReset", true) };
    const ModInt32::Ptr m_frame_delay_compensation{ ModInt32::create("VR_FrameDelayCompensation", 0) };
    const ModToggle::Ptr m_asynchronous_scan{ ModToggle::create("VR_AsynchronousScan", true) };
    // Off by default because it can cause issues with some games
    const ModToggle::Ptr m_use_fmalloc_scene_view_extensions{ ModToggle::create("VR_UseFMallocSceneViewExtensions", false) };
    // Off by default: restores safetyhook's trampoline lock path for games that dislike the faster original-call path.
    const ModToggle::Ptr m_safe_tick_hook{ ModToggle::create("VR_SafeTickHook", false) };
    std::atomic_bool m_hook_provenance_diagnostics{false};
    std::string m_hook_provenance_json{};
    std::string m_hook_provenance_export_status{};
    std::string m_native_frame_export_status{};
    uint64_t m_hook_provenance_cvar_revision{};
    struct RtmDiscoveryDiagnostic {
        bool attempted{};
        bool accepted{};
        size_t index{};
        size_t examined{};
        const char* accessor{"not_observed"};
        const char* reason{"not_observed"};
    };
    std::mutex m_rtm_discovery_mutex{};
    RtmDiscoveryDiagnostic m_rtm_discovery{};
    const ModInt32::Ptr m_daysgone_bend_ui_mode{ ModInt32::create("VR_DaysGoneBendUI_Mode", 2, true) };
    const ModToggle::Ptr m_daysgone_bend_ui_force_player_camera{ ModToggle::create("VR_DaysGoneBendUI_ForcePlayerCamera", true, true) };
    const ModToggle::Ptr m_daysgone_bend_ui_override_widget_transform{ ModToggle::create("VR_DaysGoneBendUI_OverrideWidgetTransform", true, true) };
    const ModToggle::Ptr m_daysgone_bend_ui_override_root_transform{ ModToggle::create("VR_DaysGoneBendUI_OverrideRootTransform", false, true) };
    const ModToggle::Ptr m_daysgone_bend_ui_force_widget_refresh{ ModToggle::create("VR_DaysGoneBendUI_ForceWidgetRefresh", true, true) };
    const ModToggle::Ptr m_daysgone_bend_ui_viewport_slot_fix{ ModToggle::create("VR_DaysGoneBendUI_ViewportSlotFix", true, true) };
    const ModToggle::Ptr m_daysgone_bend_ui_live_watchdog{ ModToggle::create("VR_DaysGoneBendUI_LiveWatchdog", false, true) };
    const ModToggle::Ptr m_daysgone_bend_ui_apply_child_render_transform{ ModToggle::create("VR_DaysGoneBendUI_ApplyChildRenderTransform", false, true) };
    const ModSlider::Ptr m_daysgone_bend_ui_viewport_slot_offset_x{ ModSlider::create("VR_DaysGoneBendUI_ViewportSlotOffsetX", -1920.0f, 1920.0f, -240.0f, true) };
    const ModSlider::Ptr m_daysgone_bend_ui_viewport_slot_offset_y{ ModSlider::create("VR_DaysGoneBendUI_ViewportSlotOffsetY", -1080.0f, 1080.0f, 0.0f, true) };
    const ModSlider::Ptr m_daysgone_bend_ui_viewport_slot_scale{ ModSlider::create("VR_DaysGoneBendUI_ViewportSlotScale", 0.1f, 4.0f, 0.85f, true) };
    const ModSlider::Ptr m_daysgone_bend_ui_viewport_slot_opacity{ ModSlider::create("VR_DaysGoneBendUI_ViewportSlotOpacity", 0.0f, 2.0f, 1.0f, true) };
    const ModToggle::Ptr m_daysgone_bend_ui_use_slate_overlay{ ModToggle::create("VR_DaysGoneBendUI_UseSlateOverlay", false, true) };
    const ModToggle::Ptr m_daysgone_bend_ui_suppress_in_scene_composite{ ModToggle::create("VR_DaysGoneBendUI_SuppressInSceneComposite", false, true) };
    const ModToggle::Ptr m_daysgone_bend_ui_split_overlay{ ModToggle::create("VR_DaysGoneBendUI_SplitOverlay", true, true) };
    const ModSlider::Ptr m_daysgone_bend_ui_menu_src_x{ ModSlider::create("VR_DaysGoneBendUI_MenuSrcX", 0.0f, 1.0f, 0.52f, true) };
    const ModSlider::Ptr m_daysgone_bend_ui_menu_src_y{ ModSlider::create("VR_DaysGoneBendUI_MenuSrcY", 0.0f, 1.0f, 0.0f, true) };
    const ModSlider::Ptr m_daysgone_bend_ui_menu_src_w{ ModSlider::create("VR_DaysGoneBendUI_MenuSrcW", 0.05f, 1.0f, 0.48f, true) };
    const ModSlider::Ptr m_daysgone_bend_ui_menu_src_h{ ModSlider::create("VR_DaysGoneBendUI_MenuSrcH", 0.05f, 1.0f, 0.48f, true) };
    const ModSlider::Ptr m_daysgone_bend_ui_menu_offset_x{ ModSlider::create("VR_DaysGoneBendUI_MenuOffsetX", -2400.0f, 2400.0f, -450.0f, true) };
    const ModSlider::Ptr m_daysgone_bend_ui_menu_offset_y{ ModSlider::create("VR_DaysGoneBendUI_MenuOffsetY", -2400.0f, 2400.0f, -650.0f, true) };
    const ModSlider::Ptr m_daysgone_bend_ui_menu_scale{ ModSlider::create("VR_DaysGoneBendUI_MenuScale", 0.1f, 4.0f, 1.0f, true) };
    const ModSlider::Ptr m_daysgone_bend_ui_footer_src_y{ ModSlider::create("VR_DaysGoneBendUI_FooterSrcY", 0.0f, 1.0f, 0.68f, true) };
    const ModSlider::Ptr m_daysgone_bend_ui_footer_src_h{ ModSlider::create("VR_DaysGoneBendUI_FooterSrcH", 0.05f, 1.0f, 0.32f, true) };
    const ModSlider::Ptr m_daysgone_bend_ui_key_threshold{ ModSlider::create("VR_DaysGoneBendUI_KeyThreshold", 0.0f, 0.5f, 0.025f, true) };
    const ModSlider::Ptr m_daysgone_bend_ui_key_softness{ ModSlider::create("VR_DaysGoneBendUI_KeySoftness", 0.001f, 0.5f, 0.045f, true) };
    const ModSlider::Ptr m_daysgone_bend_ui_key_opacity{ ModSlider::create("VR_DaysGoneBendUI_KeyOpacity", 0.0f, 2.0f, 1.0f, true) };
    const ModToggle::Ptr m_daysgone_bend_ui_disable_taa_crop{ ModToggle::create("VR_DaysGoneBendUI_DisableBendTAACrop", true, true) };
    const ModToggle::Ptr m_daysgone_bend_ui_override_composite_extent{ ModToggle::create("VR_DaysGoneBendUI_OverrideCompositeExtent", false, true) };
    const ModSlider::Ptr m_daysgone_bend_ui_composite_width{ ModSlider::create("VR_DaysGoneBendUI_CompositeWidth", 320.0f, 8192.0f, 1920.0f, true) };
    const ModSlider::Ptr m_daysgone_bend_ui_composite_height{ ModSlider::create("VR_DaysGoneBendUI_CompositeHeight", 180.0f, 8192.0f, 1080.0f, true) };
    const ModToggle::Ptr m_daysgone_bend_ui_override_shader_params{ ModToggle::create("VR_DaysGoneBendUI_OverrideShaderParams", false, true) };
    const ModInt32::Ptr m_daysgone_bend_ui_shader_param_target{ ModInt32::create("VR_DaysGoneBendUI_ShaderParamTarget", 3, true) };
    const ModSlider::Ptr m_daysgone_bend_ui_shader_offset_x{ ModSlider::create("VR_DaysGoneBendUI_ShaderOffsetX", -4.0f, 4.0f, 0.0f, true) };
    const ModSlider::Ptr m_daysgone_bend_ui_shader_offset_y{ ModSlider::create("VR_DaysGoneBendUI_ShaderOffsetY", -4.0f, 4.0f, 0.0f, true) };
    const ModSlider::Ptr m_daysgone_bend_ui_shader_scale_x{ ModSlider::create("VR_DaysGoneBendUI_ShaderScaleX", 0.05f, 8.0f, 1.0f, true) };
    const ModSlider::Ptr m_daysgone_bend_ui_shader_scale_y{ ModSlider::create("VR_DaysGoneBendUI_ShaderScaleY", 0.05f, 8.0f, 1.0f, true) };
    const ModSlider::Ptr m_daysgone_bend_ui_distance_from_camera{ ModSlider::create("VR_DaysGoneBendUI_DistanceFromCamera", -6000.0f, 6000.0f, -1371.022f, true) };
    const ModSlider::Ptr m_daysgone_bend_ui_camera_fov{ ModSlider::create("VR_DaysGoneBendUI_CameraFOV", 10.0f, 140.0f, 70.0f, true) };
    const ModSlider::Ptr m_daysgone_bend_ui_widget_loc_x{ ModSlider::create("VR_DaysGoneBendUI_WidgetLocX", -4000.0f, 4000.0f, 0.0f, true) };
    const ModSlider::Ptr m_daysgone_bend_ui_widget_loc_y{ ModSlider::create("VR_DaysGoneBendUI_WidgetLocY", -4000.0f, 4000.0f, 0.0f, true) };
    const ModSlider::Ptr m_daysgone_bend_ui_widget_loc_z{ ModSlider::create("VR_DaysGoneBendUI_WidgetLocZ", -6000.0f, 2000.0f, -1371.022f, true) };
    const ModSlider::Ptr m_daysgone_bend_ui_widget_rot_pitch{ ModSlider::create("VR_DaysGoneBendUI_WidgetRotPitch", -180.0f, 180.0f, 90.0f, true) };
    const ModSlider::Ptr m_daysgone_bend_ui_widget_rot_yaw{ ModSlider::create("VR_DaysGoneBendUI_WidgetRotYaw", -180.0f, 180.0f, 90.0f, true) };
    const ModSlider::Ptr m_daysgone_bend_ui_widget_rot_roll{ ModSlider::create("VR_DaysGoneBendUI_WidgetRotRoll", -180.0f, 180.0f, 0.0f, true) };
    const ModSlider::Ptr m_daysgone_bend_ui_widget_scale{ ModSlider::create("VR_DaysGoneBendUI_WidgetScale", 0.05f, 8.0f, 1.0f, true) };
    const ModSlider::Ptr m_daysgone_bend_ui_screen_offset_x{ ModSlider::create("VR_DaysGoneBendUI_ScreenOffsetX", -1920.0f, 1920.0f, 0.0f, true) };
    const ModSlider::Ptr m_daysgone_bend_ui_screen_offset_y{ ModSlider::create("VR_DaysGoneBendUI_ScreenOffsetY", -1080.0f, 1080.0f, 0.0f, true) };
    const ModSlider::Ptr m_daysgone_bend_ui_screen_scale{ ModSlider::create("VR_DaysGoneBendUI_ScreenScale", 0.1f, 4.0f, 1.0f, true) };
    const ModSlider::Ptr m_daysgone_bend_ui_draw_scale{ ModSlider::create("VR_DaysGoneBendUI_DrawScale", 0.1f, 4.0f, 1.0f, true) };
    const ModSlider::Ptr m_daysgone_bend_ui_root_loc_x{ ModSlider::create("VR_DaysGoneBendUI_RootLocX", -4000.0f, 4000.0f, 0.0f, true) };
    const ModSlider::Ptr m_daysgone_bend_ui_root_loc_y{ ModSlider::create("VR_DaysGoneBendUI_RootLocY", -4000.0f, 4000.0f, 0.0f, true) };
    const ModSlider::Ptr m_daysgone_bend_ui_root_loc_z{ ModSlider::create("VR_DaysGoneBendUI_RootLocZ", -6000.0f, 2000.0f, -1200.0f, true) };


    void setup_options() {
        m_options = {
            *m_recreate_textures_on_reset,
            *m_frame_delay_compensation,
            *m_asynchronous_scan,
            *m_use_fmalloc_scene_view_extensions,
            *m_safe_tick_hook,
            *m_daysgone_bend_ui_mode,
            *m_daysgone_bend_ui_force_player_camera,
            *m_daysgone_bend_ui_override_widget_transform,
            *m_daysgone_bend_ui_override_root_transform,
            *m_daysgone_bend_ui_force_widget_refresh,
            *m_daysgone_bend_ui_viewport_slot_fix,
            *m_daysgone_bend_ui_live_watchdog,
            *m_daysgone_bend_ui_apply_child_render_transform,
            *m_daysgone_bend_ui_viewport_slot_offset_x,
            *m_daysgone_bend_ui_viewport_slot_offset_y,
            *m_daysgone_bend_ui_viewport_slot_scale,
            *m_daysgone_bend_ui_viewport_slot_opacity,
            *m_daysgone_bend_ui_use_slate_overlay,
            *m_daysgone_bend_ui_suppress_in_scene_composite,
            *m_daysgone_bend_ui_split_overlay,
            *m_daysgone_bend_ui_menu_src_x,
            *m_daysgone_bend_ui_menu_src_y,
            *m_daysgone_bend_ui_menu_src_w,
            *m_daysgone_bend_ui_menu_src_h,
            *m_daysgone_bend_ui_menu_offset_x,
            *m_daysgone_bend_ui_menu_offset_y,
            *m_daysgone_bend_ui_menu_scale,
            *m_daysgone_bend_ui_footer_src_y,
            *m_daysgone_bend_ui_footer_src_h,
            *m_daysgone_bend_ui_key_threshold,
            *m_daysgone_bend_ui_key_softness,
            *m_daysgone_bend_ui_key_opacity,
            *m_daysgone_bend_ui_disable_taa_crop,
            *m_daysgone_bend_ui_override_composite_extent,
            *m_daysgone_bend_ui_composite_width,
            *m_daysgone_bend_ui_composite_height,
            *m_daysgone_bend_ui_override_shader_params,
            *m_daysgone_bend_ui_shader_param_target,
            *m_daysgone_bend_ui_shader_offset_x,
            *m_daysgone_bend_ui_shader_offset_y,
            *m_daysgone_bend_ui_shader_scale_x,
            *m_daysgone_bend_ui_shader_scale_y,
            *m_daysgone_bend_ui_distance_from_camera,
            *m_daysgone_bend_ui_camera_fov,
            *m_daysgone_bend_ui_widget_loc_x,
            *m_daysgone_bend_ui_widget_loc_y,
            *m_daysgone_bend_ui_widget_loc_z,
            *m_daysgone_bend_ui_widget_rot_pitch,
            *m_daysgone_bend_ui_widget_rot_yaw,
            *m_daysgone_bend_ui_widget_rot_roll,
            *m_daysgone_bend_ui_widget_scale,
            *m_daysgone_bend_ui_screen_offset_x,
            *m_daysgone_bend_ui_screen_offset_y,
            *m_daysgone_bend_ui_screen_scale,
            *m_daysgone_bend_ui_draw_scale,
            *m_daysgone_bend_ui_root_loc_x,
            *m_daysgone_bend_ui_root_loc_y,
            *m_daysgone_bend_ui_root_loc_z

        };
    }

    friend class IXRTrackingSystemHook;
};
