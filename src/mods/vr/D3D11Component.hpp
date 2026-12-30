#pragma once

#include <atomic>
#include <memory>
#include <d3d11.h>
#include <dxgi.h>
#include <openvr.h>
#include <wrl.h>

#define XR_USE_PLATFORM_WIN32
#define XR_USE_GRAPHICS_API_D3D11
#define XR_USE_GRAPHICS_API_D3D12
#include <openxr/openxr.h>
#include <openxr/openxr_platform.h>

#include <DirectXMath.h>
#include <SpriteBatch.h>
#include "DispatchMovieOpenXR.hpp"

class VR;
namespace uevr::dispatch_movie { struct Frame; }
namespace render {
class FrameResourceInspector;
}
namespace uevr::ue59_native::dx11 {
struct Binding;
}

namespace vrmod {
class D3D11Component {
public:
    D3D11Component() 
        : m_openxr{this}
    {

    }

    vr::EVRCompositorError on_frame(VR* vr);
    void on_post_present(VR* vr);
    void on_reset(VR* vr);

    static bool ue59_native_fix_mode_supported(VR* vr);
    std::shared_ptr<const uevr::ue59_native::dx11::Binding> get_ue59_native_fix_binding() const {
        return m_ue59_native_fix_binding.load(std::memory_order_acquire);
    }

    auto& openxr() { return m_openxr; }

    auto& get_ui_tex() { return m_ui_tex; }
    uintptr_t get_daysgone_openvr_ahud_image_source() const { return m_daysgone_openvr_ahud_image_source; }
    bool uses_daysgone_openvr_ahud() const { return m_daysgone_openvr_ahud_mode; }

    bool clear_tex(ID3D11Resource* rsrc, std::optional<DXGI_FORMAT> format = std::nullopt);
    bool clear_tex(ID3D11Resource* rsrc, float* color, std::optional<DXGI_FORMAT> format = std::nullopt);
    void copy_tex(ID3D11Resource* src, ID3D11Resource* dst);

    void force_reset() { m_force_reset = true; }

private:
    friend class render::FrameResourceInspector;

    template <typename T> using ComPtr = Microsoft::WRL::ComPtr<T>;
    struct TextureContext;

    void render_srv_to_rtv(
        DirectX::DX11::SpriteBatch* batch,
        TextureContext& srv,
        TextureContext& rtv,
        float w, float h);

    void render_srv_to_rtv(
        DirectX::DX11::SpriteBatch* batch,
        TextureContext& srv,
        TextureContext& rtv);

    void render_srv_to_rtv(
        DirectX::DX11::SpriteBatch* batch,
        TextureContext& srv,
        TextureContext& rtv,
        const RECT& src_rect);

    bool ensure_ui_invert_resources();
    bool ensure_quad_compose_resources();
    bool compose_quad_atlas(ID3D11Texture2D* destination);
    void draw_quad_layer_outline(ID3D11Texture2D* destination);
    void reset_quad_compose_resources();
    void render_ui_invert_to_rt(ID3D11Texture2D* render_target, TextureContext& srv, float invert_amount);
    bool ensure_daysgone_ui_key_resources();
    bool render_daysgone_ui_key_to_rt(
        ID3D11Texture2D* render_target,
        TextureContext& srv,
        float threshold,
        float softness,
        float opacity,
        float invert_amount,
        float offset_x,
        float offset_y,
        float scale,
        bool split_overlay = false,
        float menu_src_x = 0.52f,
        float menu_src_y = 0.0f,
        float menu_src_w = 0.48f,
        float menu_src_h = 0.48f,
        float menu_offset_x = -450.0f,
        float menu_offset_y = -650.0f,
        float menu_scale = 1.0f,
        float footer_src_y = 0.68f,
        float footer_src_h = 0.32f);

    struct ShaderGlobals {
        DirectX::XMMATRIX mvp{};
		DirectX::XMFLOAT4 resolution{};
        float time{};
    } m_shader_globals{};

    glm::mat4 m_model_mat{glm::identity<glm::mat4>()};

    struct Vertex {
        DirectX::XMFLOAT3 position{};
        DirectX::XMFLOAT4 color{};
        DirectX::XMFLOAT2 texuv0{};
        DirectX::XMFLOAT2 texuv1{};
        DirectX::XMFLOAT3 normal{};
        DirectX::XMFLOAT3 tangent{};
        DirectX::XMFLOAT3 bitangent{};
	};

    struct TextureContext {
        ComPtr<ID3D11Resource> tex{};
        ComPtr<ID3D11RenderTargetView> rtv{};
        ComPtr<ID3D11ShaderResourceView> srv{};

        TextureContext(ID3D11Resource* in_tex, std::optional<DXGI_FORMAT> rtv_format = std::nullopt, std::optional<DXGI_FORMAT> srv_format = std::nullopt);
        TextureContext() = default;

        virtual ~TextureContext() {
            reset();
        }

        bool set(ID3D11Resource* in_tex, std::optional<DXGI_FORMAT> rtv_format = std::nullopt, std::optional<DXGI_FORMAT> srv_format = std::nullopt);
        bool clear_rtv(float* color);

        void reset() {
            tex.Reset();
            rtv.Reset();
            srv.Reset();
        }

        bool has_texture() const {
            return tex != nullptr;
        }

        bool has_rtv() const {
            return rtv != nullptr;
        }

        bool has_srv() const {
            return srv != nullptr;
        }

        operator bool() const {
            return tex != nullptr;
        }

        operator ID3D11Resource*() const {
            return tex.Get();
        }

        operator ID3D11Texture2D*() const {
            return (ID3D11Texture2D*)tex.Get();
        }

        operator ID3D11RenderTargetView*() const {
            return rtv.Get();
        }

        operator ID3D11ShaderResourceView*() const {
            return srv.Get();
        }
    };

    ComPtr<ID3D11Texture2D> m_ui_tex{};
    TextureContext m_engine_ui_ref{};
    TextureContext m_engine_tex_ref{};
    TextureContext m_scene_capture_tex_ref{};
    std::atomic<std::shared_ptr<const uevr::ue59_native::dx11::Binding>> m_ue59_native_fix_binding{};
    uint64_t m_scene_capture_generation{};
    uint64_t m_scene_capture_snapshot_transaction{};
    uint32_t m_scene_capture_width{};
    uint32_t m_scene_capture_height{};
    std::array<TextureContext, 2> m_2d_screen_tex{};
    ComPtr<ID3D11Texture2D> m_left_eye_tex{};
    ComPtr<ID3D11Texture2D> m_right_eye_tex{};
    ComPtr<ID3DBlob> m_vs_shader_blob{};
    ComPtr<ID3DBlob> m_ps_shader_blob{};

    ComPtr<ID3D11VertexShader> m_vs_shader{};
    ComPtr<ID3D11PixelShader> m_ps_shader{};
    ComPtr<ID3D11InputLayout> m_input_layout{};
    ComPtr<ID3D11Buffer> m_constant_buffer{};
    ComPtr<ID3D11Buffer> m_vertex_buffer{};
    ComPtr<ID3D11Buffer> m_index_buffer{};
    ComPtr<ID3D11RenderTargetView> m_left_eye_rtv{};
    ComPtr<ID3D11RenderTargetView> m_right_eye_rtv{};
    ComPtr<ID3D11ShaderResourceView> m_left_eye_srv{};
    ComPtr<ID3D11ShaderResourceView> m_right_eye_srv{};

    std::unique_ptr<DirectX::DX11::SpriteBatch> m_backbuffer_batch{};
    std::unique_ptr<DirectX::DX11::SpriteBatch> m_game_batch{};
    ComPtr<ID3D11PixelShader> m_ui_invert_ps{};
    ComPtr<ID3D11BlendState> m_ui_invert_blend{};
    bool m_ui_invert_ready{false};
    ComPtr<ID3D11PixelShader> m_daysgone_ui_key_ps{};
    ComPtr<ID3D11BlendState> m_daysgone_ui_key_blend{};
    ComPtr<ID3D11BlendState> m_quad_compose_blend{};
    ComPtr<ID3D11Texture2D> m_quad_compose_tex{};
    ComPtr<ID3D11RenderTargetView> m_quad_compose_rtv{};
    ComPtr<ID3D11PixelShader> m_quad_compose_ps{};
    ComPtr<ID3D11Buffer> m_quad_compose_cb{};
    ComPtr<ID3D11BlendState> m_quad_compose_alpha_blend{};
    ComPtr<ID3D11ShaderResourceView> m_quad_source_srv{};
    ID3D11Texture2D* m_quad_source_tex{};
    bool m_quad_compose_ps_ready{false};
    uint32_t m_quad_compose_width{};
    uint32_t m_quad_compose_height{};
    DXGI_FORMAT m_quad_compose_format{DXGI_FORMAT_UNKNOWN};
    bool m_daysgone_ui_key_ready{false};

    vr::HmdMatrix44_t m_left_eye_proj{};
    vr::HmdMatrix44_t m_right_eye_proj{};

    ComPtr<ID3D11Texture2D> m_backbuffer{};
    ComPtr<ID3D11RenderTargetView> m_backbuffer_rtv{};
    ComPtr<ID3D11Texture2D> m_spectator_view_backbuffer{};
    ComPtr<ID3D11Texture2D> m_extreme_compat_backbuffer{};
    ComPtr<ID3D11Texture2D> m_converted_backbuffer{};
    TextureContext m_extreme_compat_backbuffer_ctx{};
    std::array<uint32_t, 2> m_backbuffer_size{};
    std::array<uint32_t, 2> m_real_backbuffer_size{};

    ID3D11Texture2D* m_last_checked_native{nullptr};

    uint32_t m_last_rendered_frame{0};
    bool m_force_reset{true};
    bool m_submitted_left_eye{false};
    bool m_is_shader_setup{false};
    bool m_last_afr_state{false};
    bool m_daysgone_ahud_was_active{false};
    uintptr_t m_daysgone_openvr_ahud_image_source{};
    bool m_daysgone_openvr_ahud_mode{};
    ComPtr<ID3D11Texture2D> m_openvr_dispatch_movie_tex{};

    struct OpenXR {
        OpenXR(D3D11Component* p) : parent(p) {}

        void initialize(XrSessionCreateInfo& session_info);
        std::optional<std::string> create_swapchains();
        void destroy_swapchains();
        bool ensure_dispatch_movie(uint32_t width, uint32_t height, uint64_t epoch);
        bool copy_dispatch_movie(const uevr::dispatch_movie::Frame& frame);
        bool copy(uint32_t swapchain_idx, ID3D11Texture2D* resource, D3D11_BOX* src_box = nullptr, std::function<void(ID3D11Texture2D*)> pre_commands = nullptr);

        bool ever_acquired(uint32_t swapchain_idx) {
            std::scoped_lock _{this->mtx};

            auto it = this->contexts.find(swapchain_idx);
            if (it == this->contexts.end()) {
                return false;
            }

            return it->second.ever_acquired;
        }

        XrGraphicsBindingD3D11KHR binding{XR_TYPE_GRAPHICS_BINDING_D3D11_KHR};

        struct SwapchainContext {
            std::vector<ComPtr<ID3D11Texture2D>> movie_sources{};
            uevr::dispatch_movie::ImageAccess movie_access;
            std::vector<XrSwapchainImageD3D11KHR> textures{};
            uint32_t num_textures_acquired{0};
            bool ever_acquired{false};
        };

        std::unordered_map<uint32_t, SwapchainContext> contexts{};
        std::recursive_mutex mtx{};
        uint64_t dispatch_movie_failed_epoch{};
        std::array<uint32_t, 2> last_resolution{};
        bool made_depth_with_null_defaults{false};

        D3D11Component* parent{};
        friend class D3D11Component;
    } m_openxr;

    std::shared_ptr<const uevr::ue59_native::dx11::Binding> prepare_ue59_native_fix_binding(
        VR* vr, uintptr_t scene_rhi, ID3D11Device* device, ID3D11Texture2D* packed,
        const D3D11_TEXTURE2D_DESC& packed_desc);
    bool setup();
    bool setup_shader();
    void invoke_shader(uint32_t frame_count, uint32_t eye, uint32_t width, uint32_t height);
};
} // namespace vrmod
