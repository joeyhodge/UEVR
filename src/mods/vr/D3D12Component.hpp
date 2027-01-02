#pragma once

#include <array>
#include <span>
#include <atomic>
#include <chrono>
#include <optional>
#include <vector>

#include <d3d12.h>
#include <dxgi.h>
#include <mutex>
#include <wrl.h>

#define XR_USE_PLATFORM_WIN32
#define XR_USE_GRAPHICS_API_D3D11
#define XR_USE_GRAPHICS_API_D3D12
#include <openxr/openxr.h>
#include <openxr/openxr_platform.h>

#include <../../directxtk12-src/Inc/GraphicsMemory.h>
#include <../../directxtk12-src/Inc/SpriteBatch.h>
#include <../../directxtk12-src/Inc/DescriptorHeap.h>

#include "d3d12/CommandContext.hpp"
#include "d3d12/DIBRPreview.hpp"
#include "d3d12/TextureContext.hpp"
#include "UIAlpha.hpp"
#include "UIComposition.hpp"
#include "DispatchMovieOpenXR.hpp"
#include "DesktopSpectator.hpp"
#include "Stalker2NativeD3D12.hpp"
#include "OpenVRPoseIdentity.hpp"
#include "NativeOpenXRArrayPolicy.hpp"
#include "DuneMonoMenu.hpp"
#include "GalacticRacerOpenVRUI.hpp"
#include "utility/DiagnosticSnapshot.hpp"
#include "UE60TargetRecovery.hpp"

class VR;
#if defined(UEVR_ENABLE_QUAD_VIEWS)
namespace uevr::quadview { struct DesktopMirror; struct NativeCopy; struct StableSceneCopy; }
#endif
namespace uevr::dispatch_movie { struct Frame; }
namespace runtimes { struct OpenXR; }
namespace render {
class FrameResourceInspector;
}

namespace vrmod {
class D3D12Component {
public:
    D3D12Component() 
        : m_openvr{this}
    {

    }

    vr::EVRCompositorError on_frame(VR* vr);
    void on_post_present(VR* vr);
    void on_reset(VR* vr, bool mono_retired = false);
    bool mono_consumers_retired();

    void force_reset() { m_force_reset = true; }

    const auto& get_backbuffer_size() const { return m_backbuffer_size; }

    auto is_initialized() const { return m_openvr.left_eye_tex[0].texture != nullptr; }
    const auto& get_last_on_frame_time() const { return m_last_on_frame; }

    auto& openxr() { return m_openxr; }
    const auto& openxr() const { return m_openxr; }
    auto& get_openvr_ui_tex() { return m_openvr.ui_tex; }
    bool openvr_ui_suppressed() const { return m_openvr_ui_suppressed.load(std::memory_order_acquire); }
    bool openvr_ui_uses_verified_extent() const { return m_openvr_ui_verified_extent.load(std::memory_order_acquire); }
    ID3D12CommandQueue* openvr_ui_verified_queue() const { return m_openvr_slate_queue.Get(); }

    struct SwgrOpenVRSlateView {
        ID3D12Resource* texture{};
        ID3D12CommandQueue* queue{};
        uevr::swgr::openvr_ui::Extent size{};
        uint64_t generation{};
    };
    static bool uses_swgr_openvr_slate(const VR* vr);
    std::optional<SwgrOpenVRSlateView> get_swgr_openvr_slate(const VR* vr) const;

    struct HitchFrameSnapshot {
        bool sample_available{};
        bool sample_busy{};
        bool swapchain_stats_available{};
        bool swapchain_stats_busy{};
        int64_t captured_steady_ns{};
        bool initialized{};
        bool force_reset{};
        bool last_afr_state{};
        bool has_prev_backbuffer{};
        bool has_game_tex{};
        bool has_ui_tex{};
        bool has_scene_capture_tex{};
        uint32_t backbuffer_width{};
        uint32_t backbuffer_height{};
        uint32_t ui_extent_width{};
        uint32_t ui_extent_height{};
        uint32_t hmd_width{};
        uint32_t hmd_height{};
        uint32_t openxr_swapchain_count{};
        uint32_t ui_swapchain_width{};
        uint32_t ui_swapchain_height{};
        uint32_t eye_swapchain_width{};
        uint32_t eye_swapchain_height{};
        uint32_t depth_swapchain_width{};
        uint32_t depth_swapchain_height{};
        uint64_t swapchain_recreate_count{};
        uint32_t last_swapchain_recreate_reasons{};
        uint64_t perf_on_frame_count{};
        double perf_on_frame_avg_ms{};
        double perf_on_frame_max_ms{};
        uint64_t perf_ui_copy_count{};
        double perf_ui_copy_avg_ms{};
        double perf_ui_copy_max_ms{};
        uint64_t perf_swapchain_copy_count{};
        double perf_swapchain_copy_avg_ms{};
        double perf_swapchain_copy_max_ms{};
        uint64_t perf_openxr_submit_count{};
        double perf_openxr_submit_avg_ms{};
        double perf_openxr_submit_max_ms{};
    };

    HitchFrameSnapshot get_hitch_frame_snapshot(VR* vr) const;
    bool has_game_and_ui_textures() const;
    const char* get_dibr_preview_status() const { return m_dibr_slots[0].preview.status_name(); }
    std::string get_dibr_preview_failure_reason() const { return m_dibr_slots[0].preview.failure_reason(); }
    std::string get_dibr_preview_depth_trace_summary() const { return m_dibr_depth_capture.depth_trace_summary(); }

    struct DIBRSingleViewReadiness {
        uint64_t generation{};
        uint32_t consecutive_ready_frames{};
        uint32_t source_width{};
        uint32_t source_height{};
        bool preview_ready{};
    };

    DIBRSingleViewReadiness get_dibr_single_view_readiness() const;

private:
    friend class render::FrameResourceInspector;
    void publish_hitch_frame_snapshot(VR* vr) noexcept;
    utility::diagnostics::Snapshot<HitchFrameSnapshot> m_hitch_snapshot;
    uint64_t m_mono_generation{};
    bool m_mono_block_post_present{};
    bool m_dune_mono_ui_only_active{};
    std::array<uint64_t, 3> m_dune_mono_ui_resize_key{};
    bool copy_dune_mono_menu_ui(VR* vr);
    void submit_dune_mono_ui_only(VR* vr, const uevr::dune_menu::Observation& owner);

    bool setup();
    std::unique_ptr<DirectX::DX12::SpriteBatch> setup_sprite_batch_pso(
        DXGI_FORMAT output_format, 
        std::span<const uint8_t> vs = {}, std::span<const uint8_t> ps = {},
        std::optional<DirectX::SpriteBatchPipelineStateDescription> pd = std::nullopt
    );

#if defined(UEVR_ENABLE_QUAD_VIEWS)
    struct QuadDesktop {
        const uevr::quadview::DesktopMirror& receipt;
        uevr::desktop_spectator::Rect region;
        unsigned eye;
        bool composited{};
    };
#endif
    bool draw_spectator_view(
        d3d12::CommandContext& commands,
        bool is_right_eye_frame,
        d3d12::TextureContext& game_tex,
        uevr::desktop_spectator::Source scene,
        d3d12::TextureContext* ui_tex_override = nullptr,
        std::optional<D3D12_RESOURCE_STATES> scene_state = std::nullopt
#if defined(UEVR_ENABLE_QUAD_VIEWS)
        , QuadDesktop* desktop = nullptr
#endif
    );
#if defined(UEVR_ENABLE_QUAD_VIEWS)
    struct QuadSlateCopy;
    bool stage_quad_movie(d3d12::CommandContext& commands, const uevr::dispatch_movie::Frame& movie,
        D3D12_RESOURCE_STATES source_state);
    void draw_quad_spectator(const uevr::quadview::DesktopMirror& mirror, uevr::desktop_spectator::Eye eye,
        d3d12::TextureContext& empty_ui, D3D12_RESOURCE_STATES handoff, const QuadSlateCopy& slate,
        const uevr::quadview::StableSceneCopy* snapshot);
#endif
    void release_retired_spectator_capture_reads();
    bool retain_spectator_capture_read(const d3d12::CommandContext& commands, const d3d12::TextureContext& source
#if defined(UEVR_ENABLE_QUAD_VIEWS)
        , const d3d12::TextureContext* slate = nullptr, bool composite = false
#endif
    );

    void draw_spectator_view(
        ID3D12GraphicsCommandList* command_list,
        bool is_right_eye_frame,
        d3d12::TextureContext* game_tex_override = nullptr,
        std::optional<D3D12_RESOURCE_STATES> game_tex_state = std::nullopt,
        bool prefer_left_eye = false,
        bool source_is_single_eye = false,
        d3d12::TextureContext* ui_tex_override = nullptr,
        bool ui_only = false);
    bool carry_forward_spectator_backbuffer();
    bool ensure_ue58_spectator_texture(ID3D12Device* device, ID3D12Resource* source);
    void reset_ue58_converted_ui_textures(bool reset_sources = true);
    bool ensure_ue58_slate_ui_consumer_fence(ID3D12Device* device);
    bool is_ue58_converted_ui_slot_reusable(uint32_t slot_index);
    void release_ue58_converted_ui_source_slot(uint32_t converted_slot_index);
    d3d12::TextureContext* acquire_ue58_slate_ui_source_slot(
        ID3D12Device* device,
        ID3D12Resource* resource,
        DXGI_FORMAT view_format);
    void mark_ue58_converted_ui_slot_consumed(uint32_t slot_index);
    void wait_for_ue58_slate_ui_consumers();
    bool record_openvr_slate_conversion(ID3D12Device* device, ID3D12Resource* source,
        d3d12::CommandContext& commands, float invert_alpha);
    bool openvr_slate_consumers_retired();
    bool retire_openvr_guarded_slate(VR* vr);
    void clear_backbuffer();
    bool ensure_2d_screen_textures(ID3D12Device* device, const D3D12_RESOURCE_DESC& base_desc);
    bool ensure_halo_electra_quad_source_texture(ID3D12Device* device, uint64_t width, uint32_t height);

    enum class ShfSceneMode {
        Unknown,
        Stereo3D,
        Mono2D,
    };

    static const char* shf_scene_mode_name(ShfSceneMode mode);
    ShfSceneMode classify_shf_scene_mode(const D3D12_RESOURCE_DESC& source_desc, const D3D12_RESOURCE_DESC& real_desc) const;
    void log_shf_scene_mode_if_needed(
        ShfSceneMode mode,
        const D3D12_RESOURCE_DESC& source_desc,
        const D3D12_RESOURCE_DESC& real_desc,
        uint64_t frame_count,
        bool using_mono_expansion);
    bool ensure_shf_mono_scene_texture(ID3D12Device* device, const D3D12_RESOURCE_DESC& source_desc);
    bool shf_scene_consumers_retired(bool include_stable_copy_producers);
    d3d12::TextureContext* render_shf_mono_scene_texture(ID3D12Device* device);
    bool run_dibr_preview(
        VR* vr,
        ID3D12Device* device,
        ID3D12Resource* scene_color,
        D3D12_RESOURCE_STATES scene_color_state,
        ID3D12Resource* scene_depth,
        D3D12_RESOURCE_STATES scene_depth_state);
    bool ensure_dibr_present_texture(d3d12::TextureContext& texture, ID3D12Device* device, const D3D12_RESOURCE_DESC& source_desc);
    bool capture_dibr_ui_alpha_snapshot(
        ID3D12Device* device,
        d3d12::CommandContext& commands,
        ID3D12Resource* submitted_ui_texture);
    void reset_dibr_preview();
    void note_dibr_single_view_preview_result(bool success, const D3D12_RESOURCE_DESC* source_desc = nullptr);
    bool ensure_dune_hmd_mono_scene_texture(ID3D12Device* device, const D3D12_RESOURCE_DESC& source_desc);
    d3d12::TextureContext* render_dune_hmd_mono_scene_texture(
        ID3D12Device* device,
        D3D12_RESOURCE_STATES source_state, bool packed_source = false);

    template <typename T> using ComPtr = Microsoft::WRL::ComPtr<T>;

    struct FrameTimingStats {
        uint64_t count{};
        double total_ms{};
        double max_ms{};

        void add(std::chrono::steady_clock::duration duration) {
            const auto ms = std::chrono::duration<double, std::milli>{duration}.count();
            ++count;
            total_ms += ms;
            if (ms > max_ms) {
                max_ms = ms;
            }
        }

        double avg() const {
            return count == 0 ? 0.0 : total_ms / (double)count;
        }

        void reset() {
            count = 0;
            total_ms = 0.0;
            max_ms = 0.0;
        }
    };

    void reset_frame_timing_stats();
    void log_frame_timing_stats_if_needed(VR* vr);
    void log_openxr_swapchain_recreate(VR* vr, uint32_t reasons, uint32_t new_depth_width = 0, uint32_t new_depth_height = 0);

    enum class DepthCandidateDecision {
        Use,
        Defer,
        Reject,
        ResizeReady,
    };

    void sync_depth_target_stability_guard_state(VR* vr);
    void clear_depth_target_stability_candidates(bool clear_stable);
    DepthCandidateDecision evaluate_depth_candidate(VR* vr, const D3D12_RESOURCE_DESC& desc);

    struct SpectatorCaptureRead {
        ComPtr<ID3D12Fence> fence{};
        ComPtr<ID3D12Resource> source{};
        ComPtr<ID3D12DescriptorHeap> srv{};
#if defined(UEVR_ENABLE_QUAD_VIEWS)
        ComPtr<ID3D12Resource> slate{};
        ComPtr<ID3D12DescriptorHeap> slate_srv{}, source_rtv{};
        ComPtr<ID3D12RootSignature> mirror_root{};
        ComPtr<ID3D12PipelineState> mirror_pipeline{};
#endif
        uint64_t completion{};
    };
    // Keep pending reads alive until after the command contexts are destroyed.
#if defined(UEVR_ENABLE_QUAD_VIEWS)
    // A Full movie mirror can have a Slate copy, a movie copy and a
    // desktop read in flight on each presentation.
    std::array<SpectatorCaptureRead, 12> m_spectator_capture_reads{};
    d3d12::TextureContext m_quad_movie{};
    ComPtr<ID3D12CommandQueue> m_quad_movie_queue{};
    uint64_t m_quad_movie_extent{}, m_quad_movie_revision{};
    d3d12::TextureContext m_quad_slate{};
    ComPtr<ID3D12CommandQueue> m_quad_slate_queue{};
    uint64_t m_quad_slate_extent{};
#else
    std::array<SpectatorCaptureRead, 8> m_spectator_capture_reads{};
#endif
    ComPtr<ID3D12Resource> m_prev_backbuffer{};
    std::array<d3d12::CommandContext, 3> m_generic_commands{};
    std::chrono::steady_clock::time_point m_last_on_frame{};
    std::chrono::steady_clock::time_point m_last_frame_timing_log{};
    bool m_frame_timing_collection_active{};
    FrameTimingStats m_perf_on_frame{};
    FrameTimingStats m_perf_ui_copy{};
    FrameTimingStats m_perf_swapchain_copy{};
    FrameTimingStats m_perf_openxr_submit{};
    FrameTimingStats m_perf_spectator_mirror{};
    FrameTimingStats m_perf_post_present{};

    d3d12::TextureContext m_backbuffer_copy{};
    uevr::stalker2_native::PairCache m_stalker2_pair_cache{};
    bool m_stalker2_pair_was_enabled{};
    uint64_t m_stalker2_established_epoch{};
    struct StalkerOpenVRPair {
        uevr::stalker2_native::PairValidity validity{};
        uevr::openvr_pose::StereoSnapshot optics{};
        std::shared_ptr<const void> packet;
        size_t slot{};
    } m_stalker2_openvr_pair{};
    bool m_stalker2_openvr_was_enabled{};
    uint64_t m_stalker2_openvr_established_epoch{};

    d3d12::TextureContext m_game_ui_tex{};
    uevr::ue60::GlorySlateWarmup m_glory_slate_warmup{};
    static constexpr uint32_t UE58_CONVERTED_UI_SLOT_COUNT = 3;
    // Slate can rotate native D3D12 resources between frames. Keep each source
    // SRV alive until the conversion command list that binds it has completed.
    static constexpr uint32_t UE58_SLATE_UI_SOURCE_SLOT_COUNT = UE58_CONVERTED_UI_SLOT_COUNT + 1;
    struct UE58SlateUiSourceSlot {
        d3d12::TextureContext texture{};
        uint32_t conversion_references{};
    };
    std::array<UE58SlateUiSourceSlot, UE58_SLATE_UI_SOURCE_SLOT_COUNT> m_ue58_ui_source_slots{};
    std::array<d3d12::TextureContext, UE58_CONVERTED_UI_SLOT_COUNT> m_ue58_converted_ui_tex{};
    uint32_t m_ue58_converted_ui_slot_cursor{};
    d3d12::TextureContext* m_ue58_active_converted_ui_tex{};
    uint32_t m_ue58_active_converted_ui_slot{UE58_CONVERTED_UI_SLOT_COUNT};
    std::array<int32_t, UE58_CONVERTED_UI_SLOT_COUNT> m_ue58_converted_ui_source_slots{ -1, -1, -1 };
    std::array<uint64_t, UE58_CONVERTED_UI_SLOT_COUNT> m_ue58_converted_ui_consumer_fence_values{};
    ComPtr<ID3D12Fence> m_ue58_converted_ui_consumer_fence{};
    uint64_t m_ue58_converted_ui_consumer_fence_value{};
    d3d12::TextureContext m_game_tex{};
    // SW Zero Company renders its separate viewport target as R10 HDR, while
    // the OpenXR runtime accepts BGRA. Keep descriptors for the borrowed engine
    // source, snapshot it into an owned R10 texture, then convert to m_game_tex.
    d3d12::TextureContext m_sw_zero_company_scene_source_tex{};
    d3d12::TextureContext m_sw_zero_company_scene_snapshot_tex{};
    d3d12::TextureContext m_ue58_spectator_tex{};
    bool m_ue58_dedicated_ui_spectator_valid{};
    d3d12::TextureContext m_scene_capture_tex{};
    uint64_t m_scene_capture_generation{};
    uint64_t m_last_native_fix_guarded_serial{};
    uint64_t m_last_openvr_native_fix_guarded_serial{};
    uint32_t m_scene_capture_width{};
    uint32_t m_scene_capture_height{};
    d3d12::TextureContext m_shf_mono_scene_tex{};
    static constexpr uint32_t DIBR_FRAME_SLOT_COUNT = 3;
    struct DIBRFrameSlot {
        d3d12::TextureContext present_tex{};
        d3d12::DIBRPreview preview{};
        d3d12::CommandContext commands{};
    };

    // Capture runs every frame. Each frame slot has independent source,
    // output, descriptors and command allocator so one slow DIBR dispatch
    // cannot stall the CPU before the next frame is recorded.
    d3d12::DIBRPreview m_dibr_depth_capture{};
    std::array<DIBRFrameSlot, DIBR_FRAME_SLOT_COUNT> m_dibr_slots{};
    uint32_t m_dibr_slot_cursor{};
    d3d12::TextureContext* m_dibr_active_present_tex{};
    // Owned copy of the OpenXR UI swapchain image. It exists solely for the
    // opt-in DIBR Single View UI-edge guard and is never submitted or rendered
    // back into the UI path.
    ComPtr<ID3D12Resource> m_dibr_ui_alpha_snapshot{};
    // A resize can replace the snapshot while an older DIBR command list is
    // still queued. Retain replaced resources until the DIBR ring is drained.
    std::vector<ComPtr<ID3D12Resource>> m_dibr_retired_ui_alpha_snapshots{};
    uint64_t m_dibr_ui_alpha_snapshot_width{};
    uint32_t m_dibr_ui_alpha_snapshot_height{};
    DXGI_FORMAT m_dibr_ui_alpha_snapshot_format{DXGI_FORMAT_UNKNOWN};
    bool m_dibr_ui_alpha_captured_this_frame{};
    std::atomic<uint64_t> m_dibr_single_view_generation{1};
    std::atomic<uint64_t> m_dibr_single_view_source_signature{};
    std::atomic<uint32_t> m_dibr_single_view_ready_frames{};
    std::atomic<uint32_t> m_dibr_single_view_source_width{};
    std::atomic<uint32_t> m_dibr_single_view_source_height{};
    std::atomic<bool> m_dibr_single_view_preview_ready{};
    d3d12::TextureContext m_dune_hmd_mono_scene_tex{};
    d3d12::TextureContext m_halo_electra_quad_source_tex{};
    // Declared before the copy contexts so destruction drains them first.
    std::array<ComPtr<ID3D12Resource>, 3> m_nascar_scene_copy_sources{};
    std::array<ComPtr<ID3D12Resource>, 3> m_swgr_scene_copy_sources{};
#if defined(UEVR_ENABLE_QUAD_VIEWS)
    struct {
        std::array<ComPtr<ID3D12Resource>, 3> sources{};
        ComPtr<ID3D12Resource> destination{};
        ComPtr<ID3D12CommandQueue> queue{};
        bool fault{};
    } m_quad_shf_copy;
#endif
    std::array<d3d12::CommandContext, 3> m_game_tex_commands{};
    d3d12::CommandContext m_shf_mono_scene_commands{};
    bool m_shf_scene_retirement_deferred{};
    d3d12::CommandContext m_dune_hmd_mono_scene_commands{};
    uint64_t m_shf_mono_scene_width{};
    uint32_t m_shf_mono_scene_height{};
    DXGI_FORMAT m_shf_mono_scene_format{DXGI_FORMAT_UNKNOWN};
    uint64_t m_dune_hmd_mono_scene_width{};
    uint32_t m_dune_hmd_mono_scene_height{};
    DXGI_FORMAT m_dune_hmd_mono_scene_format{DXGI_FORMAT_UNKNOWN};
    ComPtr<ID3D12Resource> m_openvr_dune_expand_source;
    ComPtr<ID3D12DescriptorHeap> m_openvr_dune_expand_srv;
    std::array<d3d12::TextureContext, 2> m_2d_screen_tex{};
    std::vector<std::unique_ptr<d3d12::TextureContext>> m_backbuffer_textures{};
    bool m_skip_spectator_view_for_volatile_external_rt{};
    ShfSceneMode m_shf_scene_mode{ShfSceneMode::Unknown};

    std::unique_ptr<DirectX::DX12::GraphicsMemory> m_graphics_memory{};
    std::unique_ptr<DirectX::DX12::SpriteBatch> m_backbuffer_batch{};
#if defined(UEVR_ENABLE_QUAD_VIEWS)
    ComPtr<ID3D12RootSignature> m_quad_mirror_root;
    ComPtr<ID3D12PipelineState> m_quad_mirror_pipeline;
    DXGI_FORMAT m_quad_mirror_format{DXGI_FORMAT_UNKNOWN};
#endif
    std::unique_ptr<DirectX::DX12::SpriteBatch> m_game_batch{};
    std::unique_ptr<DirectX::DX12::SpriteBatch> m_sw_zero_company_scene_conversion_batch{};
    std::unique_ptr<DirectX::DX12::SpriteBatch> m_ui_batch_alpha_invert{};
    Microsoft::WRL::ComPtr<ID3D12RootSignature> m_ue60_ui_alpha_root{};
    Microsoft::WRL::ComPtr<ID3D12PipelineState> m_ue60_ui_alpha_pso{};

    ID3D12Resource* m_last_checked_native{nullptr};
    std::atomic_uint64_t m_stupid_never_dies_openvr_ui_resize_pending{};
    // Converted Slate and its SRV are consumed only by the OpenVR UI command list.
    d3d12::TextureContext m_openvr_slate_source{};
    d3d12::TextureContext m_openvr_converted_ui{};
    bool m_openvr_guarded_slate_used{};
    ComPtr<ID3D12CommandQueue> m_openvr_slate_queue;
    ComPtr<ID3D12Fence> m_openvr_slate_retire_fence;
    std::atomic_bool m_openvr_ui_suppressed{};
    std::atomic_bool m_openvr_ui_verified_extent{};
    std::atomic_uint64_t m_openvr_ui_resize_pending{};

    bool prepare_swgr_openvr_slate(VR* vr, ID3D12Device* device, ID3D12CommandQueue* queue,
        uevr::swgr::openvr_ui::Extent size);
    struct {
        ComPtr<ID3D12Resource> texture;
        ComPtr<ID3D12CommandQueue> queue;
        ComPtr<ID3D12Device> device;
        D3D12_RESOURCE_DESC desc{};
        uevr::swgr::openvr_ui::Source copied{};
        ComPtr<ID3D12Resource> copy_source;
        ComPtr<ID3D12DescriptorHeap> copy_source_srv;
        ComPtr<ID3D12Fence> copy_fence;
        uint64_t copy_completion{};
        ComPtr<ID3D12Fence> retire_fence;
        std::chrono::steady_clock::time_point retry_after{};
    } m_swgr_openvr_slate;

    bool prepare_openvr_black(ID3D12Device* device, ID3D12CommandQueue* queue);
    bool submit_openvr_movie(VR* vr, ID3D12Device* device, ID3D12CommandQueue* queue, ID3D12Resource* source,
        D3D12_RESOURCE_STATES source_state, uint32_t width, uint32_t height, const uevr::dispatch_movie::Frame* dispatch = nullptr,
        const uevr::dune_menu::Observation* menu = nullptr);
    struct {
        d3d12::TextureContext picture;
        d3d12::TextureContext black;
        ComPtr<ID3D12CommandQueue> queue;
        ComPtr<ID3D12Device> device;
        ComPtr<ID3D12Resource> source;
        ComPtr<ID3D12Fence> retire_fence;
        std::chrono::steady_clock::time_point retry_after{};
        bool faulted{};
    } m_openvr_cinematic;

    // Mimicking what OpenXR does.
    struct OpenVR {
        OpenVR(D3D12Component* p) : parent{p} {}

        struct EyeInput {
            ID3D12Resource* source{};
            D3D12_RESOURCE_STATES state{};
            bool packed{};
            bool second_half{};
        };
        bool copy_verified(ID3D12Device* device, ID3D12CommandQueue* queue,
            const EyeInput& left, const EyeInput& right);
        bool bind_verified_queue(ID3D12Device* device, ID3D12CommandQueue* queue);
        bool retire_verified_copies();
        void reset_verified_copies();
        struct ReadLease {
            ComPtr<ID3D12Resource> first;
            ComPtr<ID3D12Resource> second;
        };
        std::array<ReadLease, 3> verified_left_reads{}, verified_right_reads{};
        ComPtr<ID3D12CommandQueue> verified_queue;
        ComPtr<ID3D12Fence> verified_retire_fence;
        
        d3d12::TextureContext& get_left() {
            auto& ctx = this->left_eye_tex[this->texture_counter % left_eye_tex.size()];

            return ctx;
        }

        d3d12::TextureContext& get_right() {
            auto& ctx = this->right_eye_tex[this->texture_counter % right_eye_tex.size()];

            return ctx;
        }

        d3d12::TextureContext& acquire_left() {
            auto& ctx = get_left();
            ctx.commands.wait(INFINITE);

            return ctx;
        }

        d3d12::TextureContext& acquire_right() {
            auto& ctx = get_right();
            ctx.commands.wait(INFINITE);

            return ctx;
        }

        void copy_left(ID3D12Resource* src, D3D12_RESOURCE_STATES src_state = D3D12_RESOURCE_STATE_PRESENT) {
            auto& ctx = this->acquire_left();
            //ctx.commands.copy(src, ctx.texture.Get(), D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
            // Copy the left half of the backbuffer to the left eye texture.
            D3D12_BOX src_box{};
            src_box.left = 0;
            src_box.top = 0;
            src_box.right = parent->m_backbuffer_size[0] / 2;
            src_box.bottom = parent->m_backbuffer_size[1];
            src_box.front = 0;
            src_box.back = 1;
            ctx.commands.copy_region(src, ctx.texture.Get(), &src_box, src_state, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
            ctx.commands.execute();
        }

        void copy_right(ID3D12Resource* src, D3D12_RESOURCE_STATES src_state = D3D12_RESOURCE_STATE_PRESENT) {
            auto& ctx = this->acquire_right();
            //ctx.commands.copy(src, ctx.texture.Get(), D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
            // Copy the right half of the backbuffer to the right eye texture.
            D3D12_BOX src_box{};
            src_box.left = parent->m_backbuffer_size[0] / 2;
            src_box.top = 0;
            src_box.right = parent->m_backbuffer_size[0];
            src_box.bottom = parent->m_backbuffer_size[1];
            src_box.front = 0;
            src_box.back = 1;
            ctx.commands.copy_region(src, ctx.texture.Get(), &src_box, src_state, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
            ctx.commands.execute();
        }
        
        // For AFR
        void copy_left_to_right(ID3D12Resource* src, D3D12_RESOURCE_STATES src_state = D3D12_RESOURCE_STATE_PRESENT) {
            auto& ctx = this->acquire_right();
            //ctx.commands.copy(src, ctx.texture.Get(), D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
            // Copy the right half of the backbuffer to the right eye texture.
            D3D12_BOX src_box{};
            src_box.left = 0;
            src_box.top = 0;
            src_box.right = parent->m_backbuffer_size[0] / 2;
            src_box.bottom = parent->m_backbuffer_size[1];
            src_box.front = 0;
            src_box.back = 1;
            ctx.commands.copy_region(src, ctx.texture.Get(), &src_box, src_state, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
            ctx.commands.execute();
        }

        std::array<d3d12::TextureContext, 3> left_eye_tex{};
        std::array<d3d12::TextureContext, 3> right_eye_tex{};
        d3d12::TextureContext ui_tex{};
        uint32_t texture_counter{0};
        D3D12Component* parent{};

        friend class D3D12Component;
    } m_openvr;

    struct OpenXR {
        void initialize(XrSessionCreateInfo& session_info);
        std::optional<std::string> create_swapchains();
        void destroy_swapchains();
        bool retained_ui_gpu_unproven() {
            return m_retained_ui_gpu_unproven.load(std::memory_order_acquire);
        }
        std::atomic_bool m_retained_ui_gpu_unproven{};
        bool ensure_dispatch_movie(uint32_t width, uint32_t height, uint64_t epoch);
        bool copy_dispatch_movie(const uevr::dispatch_movie::Frame& frame
#if defined(UEVR_ENABLE_QUAD_VIEWS)
            , D3D12Component* mirror = nullptr, uint64_t revision = 0
#endif
        );
#if defined(UEVR_ENABLE_QUAD_VIEWS)
        bool copy_quad_scene(ID3D12Resource* source, D3D12_RESOURCE_STATES state,
            const uevr::quadview::StableSceneCopy* snapshot);
#endif
        bool retire_dispatch_movie(bool drain);
        uint64_t dispatch_movie_failed_epoch{};
        void ensure_native_array(bool during_setup = false);
        bool native_array_ready(XrSession session, uint32_t width, uint32_t height) const {
            return session != XR_NULL_HANDLE && m_native_array_session.load(std::memory_order_acquire) == session &&
                m_native_array_width.load(std::memory_order_relaxed) == width &&
                m_native_array_height.load(std::memory_order_relaxed) == height &&
                m_native_array_session.load(std::memory_order_acquire) == session;
        }
        bool native_array_last_copy_ok() const { return m_native_array_copy_ok.load(std::memory_order_acquire); }
        void note_native_array_copy(bool success) { m_native_array_copy_ok.store(success, std::memory_order_release); }
        const char* native_array_status() const;
        using NativeArraySources = std::array<ComPtr<ID3D12Resource>, 2>;
        bool wait_native_array_image(uint32_t swapchain_idx, XrDuration timeout);
        bool wait_native_array_image(runtimes::OpenXR& runtime, uint32_t swapchain_idx, XrDuration timeout);
        bool native_array_faulted(uint32_t swapchain_idx) const;
        void fault_native_array(uint64_t generation);
        void retire_native_array_sources();
        uint64_t native_array_generation() const { return m_native_array_generation.load(std::memory_order_acquire); }
        bool pre_acquire_native_array(runtimes::OpenXR& runtime, uevr::native_array::FrameKey frame, uint64_t generation);
        void release_acquired(uint32_t swapchain_idx);
        bool copy(uint32_t swapchain_idx, ID3D12Resource* src,
            std::optional<std::function<void(d3d12::CommandContext&, ID3D12Resource*)>> pre_commands = std::nullopt,
            std::optional<std::function<void(d3d12::CommandContext&)>> additional_commands = std::nullopt,
            D3D12_RESOURCE_STATES src_state = D3D12_RESOURCE_STATE_PRESENT,
            D3D12_BOX* src_box = nullptr,
            std::optional<std::function<void(d3d12::CommandContext&, ID3D12Resource*)>> post_copy_commands = std::nullopt,
            ID3D12Resource* retained_mono_source = nullptr,
            std::shared_ptr<uevr::stalker2_native::PairFrame> retained_stalker_pair = nullptr,
            const NativeArraySources* retained_native_sources = nullptr
            , uevr::ue60::GloryFrame* glory = nullptr
#if defined(UEVR_ENABLE_QUAD_VIEWS)
            , uevr::quadview::NativeCopy* native_copy = nullptr
            , QuadSlateCopy* slate = nullptr
#endif
        );

        bool copy(uint32_t swapchain_idx, ID3D12Resource* src,
            D3D12_RESOURCE_STATES src_state = D3D12_RESOURCE_STATE_PRESENT, D3D12_BOX* src_box = nullptr)
        {
            return this->copy(swapchain_idx, src, std::nullopt, std::nullopt, src_state, src_box);
        }
        void retire_stalker2_pair_references();
        void retire_framework_ui_delayed_release(bool force_wait = false);
        void copy_framework_ui_ue58(
            ID3D12Resource* src,
            uint64_t source_generation,
            D3D12_RESOURCE_STATES src_state = D3D12_RESOURCE_STATE_PRESENT);
        void wait_for_all_copies(bool drain_native_array = false);

        bool ever_acquired(uint32_t swapchain_idx) {
            std::scoped_lock _{this->mtx};

            auto it = this->contexts.find(swapchain_idx);
            if (it == this->contexts.end()) {
                return false;
            }

            return it->second.ever_acquired;
        }

        uint32_t get_last_acquired_frame(uint32_t swapchain_idx) {
            std::scoped_lock _{this->mtx};

            auto it = this->contexts.find(swapchain_idx);
            if (it == this->contexts.end()) {
                return 0;
            }

            return it->second.last_acquired_frame;
        }

        XrGraphicsBindingD3D12KHR binding{XR_TYPE_GRAPHICS_BINDING_D3D12_KHR};
        uevr::ui_alpha::D3D12 game_ui_alpha, framework_ui_alpha;
        uevr::ui_composition::D3D12 ui_composition;
        void process_ui_alpha(uint32_t swapchain_idx, uint32_t texture_index);

        struct SwapchainContext {
#if defined(UEVR_ENABLE_QUAD_VIEWS)
            struct QuadImages {
                uevr::dispatch_movie::ImageAccess access;
                std::vector<ComPtr<ID3D12Resource>> retained;
                bool used{};
                bool fault{};
            };
            std::unique_ptr<QuadImages> quad;
#endif
            uevr::dispatch_movie::ImageAccess movie_access;
            // Declared first so command contexts retire before these references are destroyed.
            std::vector<ComPtr<ID3D12Resource>> mono_sources{};
            std::vector<std::shared_ptr<uevr::stalker2_native::PairFrame>> stalker_pairs{};
            std::vector<NativeArraySources> native_array_sources{};
            uevr::native_array::ImageWait native_array_wait;
            bool native_array_release_pending{false};
            bool retained_ui_copy_faulted{false};
            uevr::native_array::ImageWait retained_ui_wait;
            bool dispatch_movie_gpu_fault{false};
            std::vector<XrSwapchainImageD3D12KHR> textures{};
            std::vector<std::unique_ptr<d3d12::TextureContext>> texture_contexts{};
            uint32_t num_textures_acquired{0};
            uint32_t last_acquired_texture{0};
            uint32_t last_acquired_frame{0};
            bool ever_acquired{false};
            bool pre_acquired{false};
            bool framework_ui_pending_release{false};
            uint32_t framework_ui_pending_texture{0};
            uint32_t framework_ui_pending_frame{0};
            uint64_t framework_ui_stale_reuse_count{0};
            uint64_t framework_ui_recovery_wait_count{0};
            bool framework_ui_has_released_texture{false};
            uint32_t framework_ui_last_released_texture{0};
            uint32_t framework_ui_last_release_frame{0};
            uint64_t framework_ui_front_buffer_skip_count{0};
            uint64_t framework_ui_last_submitted_generation{0};
        };

        std::unordered_map<uint32_t, SwapchainContext> contexts{};
        std::recursive_mutex mtx{};
        std::array<uint32_t, 2> last_resolution{};
        bool made_depth_with_null_defaults{false};
        D3D12_RESOURCE_DESC stable_depth_desc{};
        bool has_stable_depth_desc{};

        enum class NativeArrayStatus : uint8_t { unavailable, waiting, ready, failed, exhausted, gpu_unproven };
        std::atomic<NativeArrayStatus> m_native_array_status{NativeArrayStatus::unavailable};
        std::atomic<XrSession> m_native_array_session{XR_NULL_HANDLE};
        std::atomic<uint32_t> m_native_array_width{0}, m_native_array_height{0};
        std::atomic_bool m_native_array_requested{false};
        std::atomic_bool m_native_array_copy_ok{false};
        std::atomic_bool m_native_array_acquired{false};
        std::atomic_bool m_native_array_references_pending{false};
        std::atomic<uint64_t> m_native_array_generation{1};
        uevr::native_array::Retry m_native_array_retry;
        bool m_native_array_gpu_fault{false}; // Copy-mutex owned; an unproven submission cannot be reused.

        friend class D3D12Component;
    } m_openxr;

    uint32_t m_backbuffer_size[2]{};

    uint32_t m_last_rendered_frame{0};
    bool m_force_reset{true};
    bool m_last_afr_state{false};
    bool m_dead_island_2_synced_eye_rebase_pending{};
    bool m_submitted_left_eye{false};
    bool m_dibr_was_active{};
    uint64_t m_swapchain_recreate_count{};
    uint32_t m_last_swapchain_recreate_reasons{};
    D3D12_RESOURCE_DESC m_pending_depth_desc{};
    bool m_has_pending_depth_desc{};
    uint32_t m_pending_depth_frames{};
    std::chrono::steady_clock::time_point m_pending_depth_since{};
    bool m_depth_target_stability_guard_was_active{};
};
} // namespace vrmod
