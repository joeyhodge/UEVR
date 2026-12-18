#pragma once

#include <string>
#include <optional>
#include <cstdint>
#include <algorithm>
#include <chrono>
#include <atomic>
#include <array>
#include "UIAlphaPolicy.hpp"
#include "UICompositionPolicy.hpp"
#include <mutex>

#include "Mod.hpp"

#include "imgui.h"

namespace vrmod{
class D3D11Component;
class D3D12Component;

struct UILayerPoseBasis {
    bool valid{false};
    bool stabilizer_allowed{false};
    uint32_t render_frame_count{};
    uint32_t openxr_internal_frame_count{};
    uint32_t openxr_internal_render_frame_count{};
    uint32_t pose_update_frame_count{};
    XrTime predicted_display_time{};
    glm::quat rotation_offset{1.0f, 0.0f, 0.0f, 0.0f};
    glm::quat pre_flattened_rotation{1.0f, 0.0f, 0.0f, 0.0f};
    Vector4f standing_origin{};
    std::chrono::steady_clock::time_point capture_time{};
    std::chrono::steady_clock::time_point pose_update_time{};
};

class OverlayComponent : public ModComponent {
public:
    void on_reset();
    std::optional<std::string> on_initialize_openvr();

    void on_pre_imgui_frame() override;
    void on_post_compositor_submit();
    bool clear_swgr_openvr_slate();
    bool clear_guarded_openvr_slate();
    bool present_openvr_movie(const vr::Texture_t& texture, uint32_t width, uint32_t height, bool dispatch, bool menu = false);
    bool clear_openvr_movie();

    void on_config_save(utility::Config& cfg) override;
    void on_config_load(const utility::Config& cfg, bool set_defaults)  override;
    void on_draw_ui() override;

    auto& get_openxr() {
        return m_openxr;
    }

    struct IntersectState {
        bool intersecting{false};
        glm::vec2 quad_intersection_point{};
        glm::vec2 swapchain_intersection_point{};
    };

    const auto& get_intersect_state() const {
        return m_intersect_state;
    }

    const auto& get_framework_intersect_state() const {
        return m_intersect_state;
    }

    float get_ui_invert_alpha() const {
        return std::clamp(m_ui_invert_alpha->value(), 0.0f, 1.0f);
    }

    uevr::ui_alpha::Mode get_ui_alpha_mode(bool framework = false) const {
        return m_ui_alpha_modes[framework ? 1 : 0].load(std::memory_order_relaxed);
    }
    void set_ui_alpha_status(bool framework, uevr::ui_alpha::Status status) {
        m_ui_alpha_status[framework ? 1 : 0].store(status, std::memory_order_relaxed);
        if (status == uevr::ui_alpha::Status::off || status == uevr::ui_alpha::Status::unsupported) {
            m_ui_alpha_layers[framework ? 1 : 0].store(0, std::memory_order_relaxed);
        }
    }
    void observe_ui_alpha_layer(bool framework, XrCompositionLayerFlags original, XrCompositionLayerFlags submitted);
    void set_ui_alpha_sample(bool framework, const uevr::ui_alpha::Sample& sample);

    uint64_t get_ui_composition_request() const { return m_ui_composition_request.load(std::memory_order_relaxed); }
    void set_ui_composition_status(uevr::ui_composition::Status status) {
        m_ui_composition_status.store(status, std::memory_order_relaxed);
    }

private:
    // Cached data for imgui VR overlay so we know when we need to update it
    // instead of doing it constantly every frame
    struct {
        uint32_t last_render_target_width{};
        uint32_t last_render_target_height{};
        float last_width{};
        float last_height{};
        float last_x{};
        float last_y{};
    } m_overlay_data;

    // initial input state for imgui on the left eye frame
    struct {
        ImVec2      MousePos{};
        bool        MouseDown[5]{};
        float       MouseWheel{};
        float       MouseWheelH{};
        bool        KeyCtrl{};
        bool        KeyShift{};
        bool        KeyAlt{};
        bool        KeySuper{};
        bool        KeysDown[512]{};
    } m_initial_imgui_input_state;

    // overlay handle
    vr::VROverlayHandle_t m_overlay_handle{};
    vr::VROverlayHandle_t m_thumbnail_handle{};
    vr::VROverlayHandle_t m_slate_overlay_handle{};
    bool m_swgr_openvr_slate_mode{};
    bool m_swgr_openvr_slate_bound{};
    bool m_guarded_openvr_slate_bound{};
    uint64_t m_swgr_openvr_slate_generation{};
    vr::VROverlayHandle_t m_openvr_movie_handle{};
    bool m_openvr_movie_bound{};
    bool m_openvr_movie_visible{};
    bool m_openvr_panel_replaces_slate{};
    bool m_daysgone_openvr_ahud_bound{};
    UILayerPoseBasis m_daysgone_openvr_pose{};

    bool place_openvr_panel(vr::VROverlayHandle_t handle, uint32_t width, uint32_t height, bool follow_view,
        const UILayerPoseBasis* pose = nullptr, float depth_bias = 0.0f);

    bool m_closed_ui{false};
    bool m_just_closed_ui{false};
    bool m_just_opened_ui{false};
    bool m_forced_aim{false};
    
    glm::vec2 m_last_mouse_pos{};
    std::chrono::steady_clock::time_point m_last_mouse_move_time{};

    IntersectState m_intersect_state{};
    IntersectState m_framework_intersect_state{};

    enum OverlayType {
        DEFAULT = 0,
        QUAD = 0,
        CYLINDER = 1,
        MAX
    };

    static const inline std::vector<std::string> s_overlay_type_names{
        "Quad",
        "Cylinder"
    };

    const ModCombo::Ptr m_slate_overlay_type{ ModCombo::create("UI_OverlayType", s_overlay_type_names) };
    const ModSlider::Ptr m_slate_distance{ ModSlider::create("UI_Distance", 0.5f, 10.0f, 2.0f) };
    const ModSlider::Ptr m_slate_x_offset{ ModSlider::create("UI_X_Offset", -10.0f, 10.0f, 0.0f) };
    const ModSlider::Ptr m_slate_y_offset{ ModSlider::create("UI_Y_Offset", -10.0f, 10.0f, 0.0f) };
    const ModSlider::Ptr m_slate_size{ ModSlider::create("UI_Size", 0.5f, 10.0f, 2.0f) };
    const ModSlider::Ptr m_slate_cylinder_angle{ ModSlider::create("UI_Cylinder_Angle", 0.0f, 360.0f, 90.0f) };
    const ModToggle::Ptr m_ui_follows_view{ ModToggle::create("UI_FollowView", false) };
    const ModSlider::Ptr m_ui_invert_alpha{ ModSlider::create("UI_InvertAlpha", 0.0f, 1.0f, 0.01f) };
    const ModCombo::Ptr m_game_ui_alpha{ModCombo::create("UI_AlphaMode_MonoDIBR",
        {"Unchanged", "Inspect only (no visual change)", "Straight RGB -> premultiplied", "Encoded-premultiplied -> linear-premultiplied"})};
    const ModCombo::Ptr m_imgui_alpha{ModCombo::create("UI_Framework_AlphaMode_MonoDIBR",
        {"Unchanged", "Inspect only (no visual change)", "Straight RGB -> premultiplied", "Encoded-premultiplied -> linear-premultiplied"})};
    std::array<std::atomic<uevr::ui_alpha::Mode>, 2> m_ui_alpha_modes{};
    std::array<std::atomic<uevr::ui_alpha::Status>, 2> m_ui_alpha_status{};
    std::array<std::atomic<uint8_t>, 2> m_ui_alpha_layers{};
    std::mutex m_ui_alpha_sample_mutex;
    std::array<uevr::ui_alpha::Sample, 2> m_ui_alpha_samples{};

    const ModCombo::Ptr m_ui_composition{ModCombo::create("UI_PerEyeComposition_MonoDIBR",
        {"Runtime layers (default)", "Per-eye projection (experimental)"})};
    std::atomic<uint64_t> m_ui_composition_request{};
    std::atomic<uevr::ui_composition::Status> m_ui_composition_status{};
    void publish_ui_composition(bool enabled) {
        auto old = m_ui_composition_request.load(std::memory_order_relaxed);
        while (!m_ui_composition_request.compare_exchange_weak(old, ((old & ~uint64_t{1}) + 2) | (enabled ? 1 : 0),
            std::memory_order_relaxed)) {}
    }

    const ModSlider::Ptr m_framework_distance{ ModSlider::create("UI_Framework_Distance", 0.5f, 10.0f, 1.75f) };
    const ModSlider::Ptr m_framework_size{ ModSlider::create("UI_Framework_Size", 0.5f, 10.0f, 2.0f) };
    const ModToggle::Ptr m_framework_ui_follows_view{ ModToggle::create("UI_Framework_FollowView", false) };
    const ModToggle::Ptr m_framework_wrist_ui{ ModToggle::create("UI_Framework_WristUI", false) };
    const ModToggle::Ptr m_framework_mouse_emulation{ ModToggle::create("UI_Framework_MouseEmulation", true) };

public:
    OverlayComponent() 
        : m_openxr{this}
    {
        m_options = { 
            *m_slate_overlay_type,
            *m_slate_x_offset,
            *m_slate_y_offset,
            *m_slate_distance,
            *m_slate_size,
            *m_slate_cylinder_angle,
            *m_ui_follows_view,
            *m_ui_invert_alpha,
            *m_game_ui_alpha,
            *m_imgui_alpha,
            *m_ui_composition,
            *m_framework_distance,
            *m_framework_size,
            *m_framework_ui_follows_view,
            *m_framework_wrist_ui,
            *m_framework_mouse_emulation
        };
    }

    // OpenXR
private:
    class OpenXR {
    public:
        OpenXR(OverlayComponent* parent)
            : m_parent{parent}
        {

        }

        std::optional<std::reference_wrapper<XrCompositionLayerQuad>> generate_slate_quad(
            runtimes::OpenXR::SwapchainIndex swapchain = runtimes::OpenXR::SwapchainIndex::UI, 
            XrEyeVisibility eye = XR_EYE_VISIBILITY_BOTH,
            const UILayerPoseBasis* pose_basis = nullptr,
            bool force_stage_space = false
        );
        std::optional<std::reference_wrapper<XrCompositionLayerCylinderKHR>> generate_slate_cylinder(
            runtimes::OpenXR::SwapchainIndex swapchain = runtimes::OpenXR::SwapchainIndex::UI, 
            XrEyeVisibility eye = XR_EYE_VISIBILITY_BOTH,
            const UILayerPoseBasis* pose_basis = nullptr,
            bool force_stage_space = false
        );
        std::optional<std::reference_wrapper<XrCompositionLayerBaseHeader>> generate_slate_layer(
            runtimes::OpenXR::SwapchainIndex swapchain = runtimes::OpenXR::SwapchainIndex::UI, 
            XrEyeVisibility eye = XR_EYE_VISIBILITY_BOTH,
            const UILayerPoseBasis* pose_basis = nullptr,
            bool force_stage_space = false
        );
        std::optional<std::reference_wrapper<XrCompositionLayerBaseHeader>> generate_daysgone_ahud_slate_layer();
        void reset_daysgone_ahud_pose();
        std::optional<std::reference_wrapper<XrCompositionLayerQuad>> generate_framework_ui_quad();
        std::optional<std::reference_wrapper<XrCompositionLayerQuad>> generate_dispatch_movie_layer();
        
    private:
        XrCompositionLayerQuad m_slate_layer{};
        XrCompositionLayerQuad m_dispatch_movie_layer{};
        XrCompositionLayerQuad m_slate_layer_right{};
        XrCompositionLayerCylinderKHR m_slate_layer_cylinder{};
        XrCompositionLayerCylinderKHR m_slate_layer_cylinder_right{};
        UILayerPoseBasis m_daysgone_ahud_pose_basis{};
        XrCompositionLayerQuad m_framework_ui_layer{};
        OverlayComponent* m_parent{ nullptr };
        
        friend class OverlayComponent;
    } m_openxr;

private:
    void update_input_openvr();
    void update_input_mouse_emulation();
    void update_overlay_openvr();
    bool update_wrist_overlay_openvr();
    void update_slate_openvr();
};}
