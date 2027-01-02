#include <d3dcompiler.h>

#include <openvr.h>
#include <utility/Module.hpp>
#include <utility/Scan.hpp>
#include <utility/String.hpp>
#include <utility/ScopeGuard.hpp>
#include <utility/Logging.hpp>
#include <utility/PacingRecorder.hpp>
#include <utility/TracyProfiling.hpp>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <DirectXMath.h>
#include <limits>
#include <mutex>
#include <limits>
#include <sstream>
#include <unordered_set>

#include "Framework.hpp"
#include "utility/BoundedTextureDiagnostics.hpp"
#include "render/D3D12Diagnostics.hpp"
#include "../GameSpecific.hpp"
#include "../VR.hpp"
#if defined(UEVR_ENABLE_QUAD_VIEWS)
#include <QuadEngine.hpp>
#include <QuadMirrorD3D12.hpp>
#endif

#include <sdk/Utility.hpp>
#include <sdk/DiscoveryMemory.hpp>
#include <sdk/UE59Compatibility.hpp>
#include <sdk/PhantomBladeZeroObjectArray.hpp>

#include <../../directxtk12-src/Inc/ResourceUploadBatch.h>
#include <../../directxtk12-src/Inc/RenderTargetState.h>

#include "shaders/Compiled/alpha_luminance_sprite_ps_SpritePixelShader.inc"
#include "shaders/Compiled/alpha_luminance_sprite_ps_SpriteVertexShader.inc"

#include "d3d12/DirectXTK.hpp"

#include "D3D12Component.hpp"
#include "UECompatibility.hpp"
#include "d3d12/UE60SlateAlpha.hpp"
#include "UE60TargetRecovery.hpp"
#include "NativeOpenXRArrayD3D12.hpp"
#include "NativeOpenXRSubmitGuard.hpp"
#include "GalacticRacerRenderTargets.hpp"
#include "MonoD3D12.hpp"
#include "DuneMonoMenuD3D12.hpp"
#include "DuneWorldOffMenuD3D12.hpp"
#include "PhantomBladeZeroNative.hpp"
#include "UE58NativeFix.hpp"
#include "UE59D3D12PresentState.hpp"
#include "UE584DevelopmentImage.hpp"
#include "DispatchMovie.hpp"
#include "DispatchMovieD3D12.hpp"
#include "DispatchMovieOpenXR.hpp"
#include "OpenVRResourcePolicy.hpp"
#include "OpenVRSlateConversionD3D12.hpp"
#if defined(UEVR_ENABLE_QUAD_VIEWS)
#include "Quad427Texture.hpp"
#include "QuadIndexedLive.hpp"
#endif

//#define AFR_DEPTH_TEMP_DISABLED

constexpr auto ENGINE_SRC_DEPTH = D3D12_RESOURCE_STATE_DEPTH_READ | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
constexpr auto ENGINE_SRC_COLOR = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;

namespace vrmod {
namespace {
constexpr auto FRAME_TIMING_LOG_INTERVAL = std::chrono::seconds(5);
constexpr bool SHF_AUTO_MONO_CINEMATIC = true;
constexpr bool SHF_AUTO_2D_SCREEN_FROM_MONO_CINEMATIC = true;

namespace present_state = uevr::ue59_present_state;

struct UE59PresentImage {
    uintptr_t base{};
    size_t size{};

    enum class Region { code, readonly_data, writable_data };

    bool contains(uintptr_t address, size_t count) const {
        return address >= base && address - base < size && count <= size - (address - base);
    }

    bool has(uintptr_t address, size_t count, Region kind) const {
        MEMORY_BASIC_INFORMATION region{};
        if (!contains(address, count) ||
            VirtualQuery(reinterpret_cast<const void*>(address), &region, sizeof(region)) != sizeof(region) ||
            reinterpret_cast<uintptr_t>(region.AllocationBase) != base || region.State != MEM_COMMIT ||
            region.Type != MEM_IMAGE || (region.Protect & (PAGE_GUARD | PAGE_NOACCESS)) != 0) { return false; }
        const auto protection = region.Protect & 0xff;
        const auto offset = address - reinterpret_cast<uintptr_t>(region.BaseAddress);
        return offset < region.RegionSize && count <= region.RegionSize - offset &&
            (kind == Region::code ? protection == PAGE_EXECUTE_READ :
                kind == Region::readonly_data ? protection == PAGE_READONLY :
                protection == PAGE_READWRITE || protection == PAGE_WRITECOPY);
    }

    template<class T> bool read(uintptr_t address, T& value, Region kind = Region::code) const {
        return has(address, sizeof(value), kind) && sdk::discovery::read_process(nullptr, address, &value, sizeof(value));
    }

    uintptr_t function_start(uintptr_t pc) const {
        if (!contains(pc, 1) || pc - base > UINT32_MAX) { return 0; }
        const auto root = present_state::function_root(static_cast<uint32_t>(pc - base),
            [&](uint32_t rva) -> std::optional<present_state::UnwindRecord> {
                if (!has(base + rva, 1, Region::code)) { return {}; }
                DWORD64 owner{};
                const auto* entry = RtlLookupFunctionEntry(base + rva, &owner, nullptr);
                RUNTIME_FUNCTION current{};
                if (entry == nullptr || owner != base ||
                    !read(reinterpret_cast<uintptr_t>(entry), current, Region::readonly_data)) { return {}; }
                return present_state::UnwindRecord{current.BeginAddress, current.EndAddress, current.UnwindData};
            }, [&](uint32_t rva, auto& value) { return read(base + rva, value, Region::readonly_data); });
        return root ? base + *root : 0;
    }
};

uintptr_t discover_ue59_submission_thread_flag(const UE59PresentImage& image, uintptr_t caller) {
    std::array<uint8_t, 20> dxgi_call{};
    if (caller < 18 || !image.read(caller - 18, dxgi_call) || !present_state::matches_dxgi_present(dxgi_call)) { return 0; }

    std::array<void*, 32> stack{};
    const auto depth = RtlCaptureStackBackTrace(0, static_cast<DWORD>(stack.size()), stack.data(), nullptr);
    const auto frames = std::span{stack}.first(depth);
    const auto match = std::ranges::find(frames, reinterpret_cast<void*>(caller));
    if (frames.end() - match < 3) { return 0; }
    const auto checked_return = reinterpret_cast<uintptr_t>(match[1]);
    const auto end_return = reinterpret_cast<uintptr_t>(match[2]);
    const auto internal = image.function_start(caller - 1);
    const auto checked = checked_return != 0 ? image.function_start(checked_return - 1) : 0;
    const auto end = end_return != 0 ? image.function_start(end_return - 1) : 0;
    std::array<uint8_t, 16> checked_call{}, end_call{};
    if (internal == 0 || checked == 0 || end == 0 || end_return <= end ||
        end_return - end > present_state::end_rendering_code_limit || checked_return - checked < 10 ||
        end_return - end < 10 || !image.read(checked_return - 10, checked_call) ||
        !image.read(end_return - 10, end_call) ||
        present_state::present_checked_target(checked_call, checked_return) != internal ||
        present_state::end_rendering_target(end_call, end_return) != checked) { return 0; }

    std::array<uint8_t, present_state::end_rendering_code_limit> body{};
    const auto extent = end_return - end;
    if (!image.has(end, extent, UE59PresentImage::Region::code) ||
        !sdk::discovery::read_process(nullptr, end, body.data(), extent)) { return 0; }
    const auto gate = present_state::sync_gate(std::span{body}.first(extent), end);
    if (!gate || !image.has(gate->submission_thread_flag, 1, UE59PresentImage::Region::writable_data) ||
        image.function_start(gate->schedule_present) != gate->schedule_present ||
        image.function_start(gate->skip_sync) != end) { return 0; }
    return gate->submission_thread_flag;
}

const present_state::TextureLayout* discover_ue59_texture_layout(const UE59PresentImage& image, uintptr_t vtable) {
    std::array<uintptr_t, present_state::texture_slot_count> slots{};
    if (!image.read(vtable, slots, UE59PresentImage::Region::readonly_data)) { return nullptr; }

    const present_state::TextureLayout* found{};
    for (const auto& layout : present_state::texture_layouts) {
        std::array<uint8_t, 5> setter{};
        std::array<uint8_t, present_state::getter_code_size> getter{};
        if (image.read(slots[layout.setter_slot], setter) && image.read(slots[layout.getter_slot], getter) &&
            present_state::matches_texture_layout(layout, setter, getter)) {
            if (found != nullptr) { return nullptr; }
            found = &layout;
        }
    }
    return found;
}

template<class Result, class Discover>
Result cached_ue59_witness(uintptr_t key, Discover discover) {
    // Cache positive and negative code proofs on the Present thread. An
    // unknown caller or vtable cannot trigger a recurring scan on that thread.
    struct Entry { uintptr_t key{}; Result result{}; };
    static thread_local std::array<Entry, 4> entries{};
    if (key == 0) { return {}; }
    for (auto& entry : entries) {
        if (entry.key == key) { return entry.result; }
        if (entry.key == 0) {
            entry = {key, discover()};
            return entry.result;
        }
    }
    return {};
}

#if defined(UEVR_ENABLE_QUAD_VIEWS)
// Only the reviewed synchronous Shipping builds reach this path. Cache the
// call-chain proof, not the GPU count, owner, generation or tracked access.
bool verified_quad_direct_present(const UE59PresentImage& image, const uevr::quadview::EngineAdapter& adapter) {
    const auto& path = adapter.direct;
    auto caller = present_state::present_caller;
    const bool forwarded = adapter.legacy_passes() && !image.contains(caller, 1);
    if (!caller) { return false; }
    if (forwarded) {
        const auto& hook = g_framework->get_d3d12_hook();
        if (!hook) { return false; }
        caller = uevr::dispatch_movie::engine_present_caller(hook->get_swap_chain());
    }
    if (caller != image.base + path.dxgi_return) { return false; }
    const auto verified = cached_ue59_witness<bool>(forwarded ? present_state::present_caller : caller, [&] {
        std::array<void*, 32> stack{};
        const auto depth = RtlCaptureStackBackTrace(0, static_cast<DWORD>(stack.size()), stack.data(), nullptr);
        return path.stack_matches(image.base, caller, forwarded ? present_state::present_caller : 0,
                                  std::span{stack}.first(depth));
    });
    if (adapter.legacy_passes()) {
        std::array<uint32_t,2> topology{};
        return verified && sdk::discovery::process_memory().load(image.base + path.gpu_count, topology) &&
            topology[0] == 1 && topology[1] == 1;
    }
    uint32_t gpu_count{};
    return verified && sdk::discovery::process_memory().load(image.base + path.gpu_count, gpu_count) && gpu_count == 1;
}

bool verified_legacy_target(const UE59PresentImage& image, uintptr_t rhi, uintptr_t vtable,
                            ID3D12Resource* resource, const D3D12_RESOURCE_DESC& desc) {
    namespace legacy = uevr::quadview::shipping427;
    if (!cached_ue59_witness<bool>(vtable, [&] {
        std::array<uintptr_t,8> slots{};
        legacy::GetterBody getter{};
        return image.read(vtable, slots, UE59PresentImage::Region::readonly_data) &&
            image.read(slots[7], getter) && legacy::direct_getter(getter);
    })) { return false; }
    const auto memory = sdk::discovery::process_memory();
    uintptr_t owner{};
    uint32_t flags{};
    legacy::TrackedTarget target{};
    return rhi <= UINTPTR_MAX - 0xc0 && memory.load(rhi + 0x40, flags) && !(flags & 0x20000) &&
        memory.load(rhi + 0xc0, owner) && owner >= 0x10000 && owner % alignof(uintptr_t) == 0 &&
        owner <= UINTPTR_MAX - 0x20 - sizeof(target) && memory.load(owner + 0x20, target) &&
        target.matches(reinterpret_cast<uintptr_t>(resource), desc);
}

const uevr::quadview::EngineAdapter* quad_present_adapter() {
    static const auto* const adapter = uevr::quadview::verified_engine_adapter();
    return adapter;
}

// The Slate allocation and the scene handoff are independent: 5.2 and 5.3.2 have
// the old allocation callback but hand the scene off as an SRV, not an RT.
bool quad_allocation_slate() {
    const auto* adapter = quad_present_adapter();
    return adapter && adapter->allocation_slate();
}

bool quad_source_state(D3D12_RESOURCE_STATES state) {
    if (state == D3D12_RESOURCE_STATE_PRESENT || state == ENGINE_SRC_COLOR) { return true; }
    const auto* adapter = quad_present_adapter();
    return state == D3D12_RESOURCE_STATE_RENDER_TARGET && adapter && adapter->legacy_passes();
}
#endif

bool verify_scene_handoff(FRHITexture2D* texture, ID3D12Resource* resource, ID3D12CommandQueue* queue,
    uint32_t eye_width, uint32_t eye_height, D3D12_RESOURCE_STATES& state)
{
    if (texture == nullptr || resource == nullptr || queue == nullptr || present_state::present_caller == 0) {
        return false;
    }
    const bool ue59 = sdk::ue59::reviewed_runtime();
    bool direct = false;
#if defined(UEVR_ENABLE_QUAD_VIEWS)
    const uevr::quadview::EngineAdapter* adapter{};
    if (!ue59 && VR::get()->quad_attached()) {
        adapter = quad_present_adapter();
        direct = adapter && adapter->direct.dxgi_return;
    }
#endif
    if (!ue59) {
        // The same handoff was verified independently in ordinary Native
        // on this Development image. Never infer the resource state from
        // the image alone: the live Present and texture proofs still apply.
        static const bool reviewed_development = [] {
            const auto version = sdk::get_file_version_info();
            if (version.dwFileVersionMS != 0x00050008 || HIWORD(version.dwFileVersionLS) != 4) { return false; }
            const auto memory = sdk::discovery::process_memory();
            return uevr::ue584_development::matches_development_image(
                reinterpret_cast<uintptr_t>(utility::get_executable()),
                [&](uintptr_t address, auto& value) { return memory.load(address, value); });
        }();
        if ((!reviewed_development && !direct) || !VR::get()->get_runtime()->is_openxr() ||
            VR::get()->is_native_stereo_fix_enabled()) { return false; }
    }

    const auto desc = resource->GetDesc();
    const auto packed_scene = eye_width != 0 && eye_height != 0 && desc.Width == 2ull * eye_width && desc.Height == eye_height &&
        desc.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE2D && desc.MipLevels == 1 && desc.DepthOrArraySize == 1 &&
        desc.SampleDesc.Count == 1 && desc.Format == DXGI_FORMAT_B8G8R8A8_TYPELESS &&
        (desc.Flags & D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET) != 0 &&
        (desc.Flags & (D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL | D3D12_RESOURCE_FLAG_DENY_SHADER_RESOURCE |
            D3D12_RESOURCE_FLAG_ALLOW_SIMULTANEOUS_ACCESS)) == 0;
    if (!packed_scene || queue->GetDesc().Type != D3D12_COMMAND_LIST_TYPE_DIRECT) { return false; }

    static const auto image = [] {
        const auto module = utility::get_executable();
        return UE59PresentImage{reinterpret_cast<uintptr_t>(module), utility::get_module_size(module).value_or(0)};
    }();
    if (image.base == 0) { return false; }

#if defined(UEVR_ENABLE_QUAD_VIEWS)
    if (direct) {
        if (!verified_quad_direct_present(image, *adapter)) { return false; }
    } else
#endif
    {
        if (!image.contains(present_state::present_caller, 1)) { return false; }
        const auto flag = cached_ue59_witness<uintptr_t>(present_state::present_caller, [&] {
            return discover_ue59_submission_thread_flag(image, present_state::present_caller);
        });
        uint8_t submission_thread{};
        if (flag == 0 || !sdk::discovery::process_memory().load(flag, submission_thread) || submission_thread != 0) { return false; }
    }
    const auto memory = sdk::discovery::process_memory();

    const auto rhi = reinterpret_cast<uintptr_t>(texture);
    uintptr_t vtable{};
    if (!memory.load(rhi, vtable)) { return false; }
#if defined(UEVR_ENABLE_QUAD_VIEWS)
    if (direct && adapter->indexed_pairs()) {
        if (!uevr::quadview::indexed::scene(*adapter, image.base, rhi, vtable,
                reinterpret_cast<uintptr_t>(resource), [&](uintptr_t p, auto& value) { return memory.load(p,value); })) {
            return false;
        }
        state = ENGINE_SRC_COLOR;
        SPDLOG_INFO_ONCE("[QuadViews] Verified indexed direct viewport SRV handoff");
        return true;
    }
    if (direct && adapter->legacy_passes()) {
        if (!verified_legacy_target(image, rhi, vtable, resource, desc)) { return false; }
        state = D3D12_RESOURCE_STATE_RENDER_TARGET;
        SPDLOG_INFO_ONCE("[QuadViews] Verified UE4.27.2 direct viewport render-target handoff");
        return true;
    }
#endif
    const auto* layout = cached_ue59_witness<const present_state::TextureLayout*>(vtable, [&] {
        return discover_ue59_texture_layout(image, vtable);
    });
    if (layout == nullptr || (!ue59 && layout != &present_state::texture_layouts[direct ? 1 : 0])) { return false; }

    // The synchronous RHI Present path submits prior work before this copy.
    // Only use the exact live, directly owned texture. A DXGI backbuffer's
    // state says nothing about a separate UE5.7 viewport texture.
    present_state::TrackedAccess tracked{};
    uintptr_t resource_owner{}, native{};
    if (!memory.load(rhi + layout->tracked_offset, tracked) ||
        (!direct && !present_state::tracked_present(tracked))) { return false; }
#if defined(UEVR_ENABLE_QUAD_VIEWS)
    if (direct && !uevr::quadview::shader_read_handoff(tracked.access, tracked.pipelines)) {
        SPDLOG_INFO_ONCE("[QuadViews] Rejected direct scene access={} pipelines={}", tracked.access, unsigned(tracked.pipelines));
        return false;
    }
#endif
    const bool verified =
        memory.load(rhi + layout->resource_offset, resource_owner) && resource_owner >= 0x10000 &&
        resource_owner <= UINTPTR_MAX - present_state::native_resource_offset &&
        memory.load(resource_owner + present_state::native_resource_offset, native) &&
        native == reinterpret_cast<uintptr_t>(resource);
#if defined(UEVR_ENABLE_QUAD_VIEWS)
    if (direct) {
        if (!verified) { return false; }
        state = ENGINE_SRC_COLOR;
        SPDLOG_INFO_ONCE("[QuadViews] Verified UE5.7 graphics SRV handoff and direct viewport resource");
        return true;
    }
#endif
    if (verified) {
        state = D3D12_RESOURCE_STATE_PRESENT;
        SPDLOG_INFO_ONCE("[D3D12] Verified graphics PRESENT access for the viewport scene (tracked=+0x{:x}, native getter slot {}). Restoring COMMON/PRESENT after copies",
            unsigned(layout->tracked_offset), layout->getter_slot);
    }
    return verified;
}

bool dibr_ui_alpha_format_supported(DXGI_FORMAT format) {
    switch (format) {
    case DXGI_FORMAT_R8G8B8A8_UNORM:
    case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
    case DXGI_FORMAT_B8G8R8A8_UNORM:
    case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
    case DXGI_FORMAT_B8G8R8A8_TYPELESS:
    case DXGI_FORMAT_R10G10B10A2_UNORM:
    case DXGI_FORMAT_R16G16B16A16_FLOAT:
    case DXGI_FORMAT_R16G16B16A16_UNORM:
        return true;
    default:
        return false;
    }
}

enum SwapchainRecreateReason : uint32_t {
    SWAPCHAIN_RECREATE_NONE = 0,
    SWAPCHAIN_RECREATE_HMD_RESOLUTION = 1 << 0,
    SWAPCHAIN_RECREATE_EMPTY = 1 << 1,
    SWAPCHAIN_RECREATE_UI_EXTENT = 1 << 2,
    SWAPCHAIN_RECREATE_AFR_STATE = 1 << 3,
    SWAPCHAIN_RECREATE_DEPTH_EXTENT = 1 << 4,
    SWAPCHAIN_RECREATE_DEPTH_NULL_DEFAULTS = 1 << 5,
    SWAPCHAIN_RECREATE_SCENE_TARGET_READY = 1 << 6,
};

std::string format_swapchain_recreate_reasons(uint32_t reasons) {
    if (reasons == SWAPCHAIN_RECREATE_NONE) {
        return "none";
    }

    std::string out{};
    const auto append = [&](uint32_t flag, const char* name) {
        if ((reasons & flag) == 0) {
            return;
        }

        if (!out.empty()) {
            out += "|";
        }

        out += name;
    };

    append(SWAPCHAIN_RECREATE_HMD_RESOLUTION, "hmd_resolution");
    append(SWAPCHAIN_RECREATE_EMPTY, "empty_swapchains");
    append(SWAPCHAIN_RECREATE_UI_EXTENT, "ui_extent");
    append(SWAPCHAIN_RECREATE_AFR_STATE, "afr_state");
    append(SWAPCHAIN_RECREATE_DEPTH_EXTENT, "depth_extent");
    append(SWAPCHAIN_RECREATE_DEPTH_NULL_DEFAULTS, "depth_null_defaults");
    append(SWAPCHAIN_RECREATE_SCENE_TARGET_READY, "scene_target_ready");
    return out;
}

bool is_prospi_executable_cached() {
    static const bool is_prospi = []() {
        const auto exe_path = utility::get_module_pathw(utility::get_executable());
        return exe_path && uevr::games::is_prospi_executable_path(*exe_path);
    }();

    return is_prospi;
}

bool is_depth_target_stability_guard_active(VR* vr) {
    return vr != nullptr && vr->is_openxr_afr_depth_target_stability_enabled();
}

bool is_depth_aspect_compatible(VR* vr, uint32_t width, uint32_t height) {
    if (vr == nullptr || width == 0 || height == 0 || vr->get_hmd_width() == 0 || vr->get_hmd_height() == 0) {
        return false;
    }

    const uint64_t candidate_cross = (uint64_t)width * vr->get_hmd_height();
    const uint64_t expected_cross = (uint64_t)height * vr->get_hmd_width();
    const uint64_t difference = candidate_cross > expected_cross
        ? candidate_cross - expected_cross
        : expected_cross - candidate_cross;
    const uint64_t scale = (std::max)(candidate_cross, expected_cross);

    // A real AFR eye depth follows the HMD aspect ratio even when dynamic
    // resolution changes its extent. Desktop, UI, and cutscene targets do not.
    return scale > 0 && difference * 100 <= scale * 3;
}

std::string_view get_invalid_depth_candidate_reason(const D3D12_RESOURCE_DESC& desc) {
    if (desc.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D) {
        return "not a 2D texture";
    }

    if (desc.Width == 0 || desc.Height == 0 ||
        desc.Width > D3D12_REQ_TEXTURE2D_U_OR_V_DIMENSION ||
        desc.Height > D3D12_REQ_TEXTURE2D_U_OR_V_DIMENSION)
    {
        return "invalid extent";
    }

    if (desc.DepthOrArraySize != 1 || desc.MipLevels != 1) {
        return "unsupported array or mip layout";
    }

    if (desc.SampleDesc.Count != 1) {
        return "multisampled depth is unsupported";
    }

    if ((desc.Flags & D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL) == 0) {
        return "missing depth-stencil resource flag";
    }

    if (desc.Format != DXGI_FORMAT_R24G8_TYPELESS && desc.Format != DXGI_FORMAT_R32G8X24_TYPELESS) {
        return "unsupported depth format";
    }

    return {};
}

bool depth_candidate_descriptors_match(const D3D12_RESOURCE_DESC& lhs, const D3D12_RESOURCE_DESC& rhs) {
    return lhs.Dimension == rhs.Dimension &&
        lhs.Alignment == rhs.Alignment &&
        lhs.Width == rhs.Width &&
        lhs.Height == rhs.Height &&
        lhs.DepthOrArraySize == rhs.DepthOrArraySize &&
        lhs.MipLevels == rhs.MipLevels &&
        lhs.Format == rhs.Format &&
        lhs.SampleDesc.Count == rhs.SampleDesc.Count &&
        lhs.SampleDesc.Quality == rhs.SampleDesc.Quality &&
        lhs.Layout == rhs.Layout &&
        lhs.Flags == rhs.Flags;
}

uint8_t depth_format_family(DXGI_FORMAT format) {
    switch (format) {
    case DXGI_FORMAT_R24G8_TYPELESS:
    case DXGI_FORMAT_D24_UNORM_S8_UINT:
    case DXGI_FORMAT_R24_UNORM_X8_TYPELESS:
    case DXGI_FORMAT_X24_TYPELESS_G8_UINT:
        return 1;
    case DXGI_FORMAT_R32G8X24_TYPELESS:
    case DXGI_FORMAT_D32_FLOAT_S8X24_UINT:
    case DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS:
    case DXGI_FORMAT_X32_TYPELESS_G8X24_UINT:
        return 2;
    case DXGI_FORMAT_R32_TYPELESS:
    case DXGI_FORMAT_D32_FLOAT:
    case DXGI_FORMAT_R32_FLOAT:
        return 3;
    default:
        return 0;
    }
}

bool copy_resource_depth_descriptors_compatible(
    const D3D12_RESOURCE_DESC& src,
    const D3D12_RESOURCE_DESC& dst)
{
    const auto src_family = depth_format_family(src.Format);
    const auto dst_family = depth_format_family(dst.Format);

    return src.Dimension == dst.Dimension &&
        src.Width == dst.Width &&
        src.Height == dst.Height &&
        src.DepthOrArraySize == dst.DepthOrArraySize &&
        src.MipLevels == dst.MipLevels &&
        src.SampleDesc.Count == dst.SampleDesc.Count &&
        src.SampleDesc.Quality == dst.SampleDesc.Quality &&
        src_family != 0 &&
        src_family == dst_family;
}

std::pair<uint32_t, uint32_t> get_openxr_depth_extent(VR* vr) {
    if (vr == nullptr || vr->get_openxr_runtime() == nullptr) {
        return {};
    }

    const auto openxr = vr->get_openxr_runtime();
    const auto index = vr->is_using_afr()
        ? runtimes::OpenXR::SwapchainIndex::AFR_DEPTH_LEFT_EYE
        : runtimes::OpenXR::SwapchainIndex::DEPTH;
    std::scoped_lock _{openxr->swapchain_mtx};
    const auto it = openxr->swapchains.find((uint32_t)index);

    if (it == openxr->swapchains.end()) {
        return {};
    }

    return {(uint32_t)it->second.width, (uint32_t)it->second.height};
}

bool is_ue58_runtime_cached() {
    if (sdk::get_engine_version().major == 6) { return sdk::get_engine_version().is_validated_ue6(); }
    static const bool is_ue58 = []() {
        if (sdk::ue59::reviewed_runtime()) { return true; }
        const auto file_version = sdk::get_file_version_info();

        if (file_version.dwFileVersionMS == 0x00050008) {
            return true;
        }

        const auto embedded_version =
            utility::narrow(sdk::search_for_version(utility::get_executable()).value_or(L"0.00"));
        return embedded_version.starts_with("5.8");
    }();

    return is_ue58;
}

void prepare_openxr_swapchain_recreate(VR* vr, uint32_t reasons) {
    const auto cadence_sensitive_recreate =
        (reasons & (SWAPCHAIN_RECREATE_AFR_STATE |
                    SWAPCHAIN_RECREATE_DEPTH_EXTENT |
                    SWAPCHAIN_RECREATE_DEPTH_NULL_DEFAULTS |
                    SWAPCHAIN_RECREATE_SCENE_TARGET_READY)) != 0;

    if (!cadence_sensitive_recreate) {
        return;
    }

    if (vr == nullptr || vr->get_runtime() == nullptr || !vr->get_runtime()->is_openxr()) {
        return;
    }

    const auto openxr = vr->get_openxr_runtime();

    if (openxr == nullptr) {
        return;
    }

    if (is_prospi_executable_cached() && reasons == SWAPCHAIN_RECREATE_AFR_STATE) {
        SPDLOG_INFO_EVERY_N_SEC(
            2,
            "[PROSPI_CUT_CADENCE] Leaving OpenXR frame loop untouched before AFR-only swapchain recreate");
        return;
    }

    const auto reason_text = "d3d12_swapchain_recreate:" + format_swapchain_recreate_reasons(reasons);
    openxr->prepare_resolution_scale_reconfigure(reason_text.c_str());
}

std::pair<uint32_t, uint32_t> get_ui_extent() {
    const auto fallback = std::pair<uint32_t, uint32_t>{
        (uint32_t)g_framework->get_d3d12_rt_size().x,
        (uint32_t)g_framework->get_d3d12_rt_size().y
    };

    const auto vr = VR::get();

    if (vr == nullptr) {
        return fallback;
    }

    const auto& fake_stereo_hook = vr->get_fake_stereo_hook();

    if (fake_stereo_hook == nullptr) {
        return fallback;
    }

    const auto rtm = fake_stereo_hook->get_render_target_manager();

    if (rtm == nullptr) {
        return fallback;
    }

    if (const auto requested_width = rtm->get_dedicated_ui_width();
        requested_width > 0 && rtm->get_dedicated_ui_height() > 0)
    {
        return {requested_width, rtm->get_dedicated_ui_height()};
    }

    if (uevr::nascar::is_target()) { return fallback; }

    const auto ui_target = rtm->get_ui_target();

    if (ui_target == nullptr || !g_framework->is_dx12()) {
        return fallback;
    }

    ID3D12Resource* native{};
    if (!rtm->try_get_sw_zero_company_pinned_ui_resource(ui_target, native)) {
        native = static_cast<ID3D12Resource*>(ui_target->get_native_resource());
    }

    if (native == nullptr) {
        return fallback;
    }

    const auto desc = native->GetDesc();

    if (desc.Width == 0 || desc.Height == 0) {
        return fallback;
    }

    return {(uint32_t)desc.Width, (uint32_t)desc.Height};
}

bool is_shf_current_game() {
    static const bool result = []() {
        const auto exe_path = utility::get_module_pathw(utility::get_executable());
        return exe_path && exe_path->find(L"SHf-Win64-Shipping") != std::wstring::npos;
    }();

    return result;
}

bool shf_texture_diagnostics_enabled() {
    const auto vr = VR::get();
    return vr != nullptr && vr->get_fake_stereo_hook() != nullptr &&
        vr->get_fake_stereo_hook()->is_hook_provenance_diagnostics_enabled();
}

bool is_deadzone_rogue_current_game() {
    static const bool result = []() {
        const auto exe_path = utility::get_module_pathw(utility::get_executable());
        return exe_path && exe_path->find(L"DeadzoneSteam-Win64-Shipping") != std::wstring::npos;
    }();

    return result;
}

bool is_sw_zero_company_ue56_dx12_current_game() {
    static const bool game_and_engine_match = []() {
        const auto executable = utility::get_executable();
        const auto exe_path = utility::get_module_pathw(executable);

        if (!exe_path) {
            return false;
        }

        const auto detected_version = sdk::search_for_version(executable).value_or(L"0.00");
        const auto file_version = sdk::get_file_version_info();
        return uevr::games::is_sw_zero_company_ue56_runtime(
            *exe_path,
            detected_version,
            file_version.dwFileVersionMS);
    }();

    return game_and_engine_match && g_framework != nullptr && g_framework->is_dx12();
}

bool is_bodycam_ue554_dx12_current_game() {
    static const bool game_and_engine_match = []() {
        const auto executable = utility::get_executable();
        const auto exe_path = utility::get_module_pathw(executable);

        if (!exe_path) {
            return false;
        }

        const auto detected_version = sdk::search_for_version(executable).value_or(L"0.00");
        const auto file_version = sdk::get_file_version_info();
        return uevr::games::should_use_bodycam_ue554_dx12_texture_layout(
            *exe_path,
            detected_version,
            file_version.dwFileVersionMS,
            file_version.dwFileVersionLS,
            true);
    }();

    return game_and_engine_match && g_framework != nullptr && g_framework->is_dx12();
}

std::unique_lock<std::recursive_mutex> acquire_bodycam_openxr_reconfigure_guard(
    VR* vr,
    uint32_t reasons)
{
    constexpr uint32_t serialized_reasons =
        SWAPCHAIN_RECREATE_AFR_STATE |
        SWAPCHAIN_RECREATE_DEPTH_EXTENT |
        SWAPCHAIN_RECREATE_DEPTH_NULL_DEFAULTS;

    if (!is_bodycam_ue554_dx12_current_game() ||
        vr == nullptr ||
        vr->get_runtime() == nullptr ||
        !vr->get_runtime()->is_openxr() ||
        (reasons & serialized_reasons) == 0)
    {
        return {};
    }

    const auto openxr = vr->get_openxr_runtime();
    if (openxr == nullptr) {
        return {};
    }

    std::unique_lock<std::recursive_mutex> guard{openxr->sync_mtx};
    SPDLOG_INFO(
        "[Bodycam][UE5.5.4][OpenXR] Serializing frame loop across D3D12 swapchain recreate reasons={}",
        format_swapchain_recreate_reasons(reasons));
    return guard;
}

bool is_dead_island_2_ue425_current_game() {
    static const bool result = []() {
        const auto exe_path = utility::get_module_pathw(utility::get_executable());

        if (!exe_path) {
            return false;
        }

        const auto lowered = uevr::games::lowercase_path(*exe_path);
        const bool matching_executable =
            lowered.ends_with(L"\\deadisland-win64-shipping.exe") ||
            lowered.ends_with(L"/deadisland-win64-shipping.exe") ||
            lowered == L"deadisland-win64-shipping.exe";

        if (!matching_executable) {
            return false;
        }

        const auto version = sdk::get_file_version_info();
        return HIWORD(version.dwFileVersionMS) == 4 &&
            LOWORD(version.dwFileVersionMS) == 25;
    }();

    return result;
}

bool should_disable_dead_island_2_afr_depth(VR* vr) {
    return vr != nullptr &&
        is_dead_island_2_ue425_current_game() &&
        vr->is_using_afr();
}

bool is_everspace2_current_game() {
    static const bool result = []() {
        const auto exe_path = utility::get_module_pathw(utility::get_executable());
        return exe_path && uevr::games::is_everspace2_executable_path(*exe_path);
    }();

    return result;
}

bool is_pbz_ue574_dx12_current_game() {
    if (g_framework == nullptr || !g_framework->is_dx12()) { return false; }
    static const bool exact_game = [] {
        const auto path = utility::get_module_pathw(utility::get_executable());
        const auto version = sdk::get_file_version_info();
        return path && sdk::pbz::eligible(*path, version.dwFileVersionMS, version.dwFileVersionLS);
    }();
    return exact_game;
}

bool is_paradox_drive_ue58_dx12_current_game() {
    if (g_framework == nullptr || !g_framework->is_dx12()) { return false; }
    static const bool exact_game = [] {
        const auto path = utility::get_module_pathw(utility::get_executable());
        return path && uevr::ue58_native::needs_copy_extent_revalidation(*path,
            sdk::get_file_version_info().dwFileVersionMS);
    }();
    return exact_game;
}

Microsoft::WRL::ComPtr<ID3D12Resource> acquire_scene_target_resource(
    VR* vr,
    const char* consumer,
    bool* from_everspace2_snapshot = nullptr,
    bool* from_sw_zero_company_snapshot = nullptr,
    bool* from_stalker2_snapshot = nullptr,
    FRHITexture2D** viewport_texture = nullptr)
{
    if (viewport_texture != nullptr) {
        *viewport_texture = nullptr;
    }
    if (from_everspace2_snapshot != nullptr) {
        *from_everspace2_snapshot = false;
    }

    if (from_sw_zero_company_snapshot != nullptr) {
        *from_sw_zero_company_snapshot = false;
    }

    if (from_stalker2_snapshot != nullptr) {
        *from_stalker2_snapshot = false;
    }

    if (vr == nullptr) {
        return nullptr;
    }

    const auto& fake_stereo_hook = vr->get_fake_stereo_hook();
    if (fake_stereo_hook == nullptr) {
        return nullptr;
    }

    const auto rtm = fake_stereo_hook->get_render_target_manager();
    if (rtm == nullptr) {
        return nullptr;
    }

    if (sdk::galactic_racer::current_game() && g_framework->is_dx12()) {
        const auto snapshot = rtm->get_swgr_scene_snapshot();
        const auto device = g_framework->get_d3d12_hook()->get_device();
        if (!snapshot || !snapshot->resource || snapshot->device_identity != reinterpret_cast<uintptr_t>(device)) { return nullptr; }
        const auto& d = snapshot->desc;
        if (!uevr::swgr::valid_scene({d.Width, d.Height, uint32_t(d.Dimension), uint32_t(d.Format),
                uint32_t(d.Flags), d.SampleDesc.Count, d.SampleDesc.Quality, d.DepthOrArraySize, d.MipLevels},
                vr->get_hmd_width() * 2u, vr->get_hmd_height())) { return nullptr; }
        return snapshot->resource;
    }

    if (uevr::nascar::is_target()) {
        const auto snapshot = rtm->get_nascar_scene_target_snapshot();
        if (!uevr::nascar::is_validated_build() || !g_framework->is_dx12() ||
            !vr->is_nascar_code_preserving_mode() || !snapshot || !snapshot->resource ||
            !uevr::nascar::valid_texture_desc(snapshot->desc, vr->get_hmd_width() * 2, vr->get_hmd_height(), false)) {
            SPDLOG_INFO_EVERY_N_SEC(5, "[NASCAR][CodePreserving][Scene] {} waiting for the validated main Slate viewport source", consumer);
            return nullptr;
        }
        return snapshot->resource;
    }

    static const bool stalker2_ue55_runtime = []() {
        const auto exe_path = utility::get_module_pathw(utility::get_executable());
        if (!exe_path) {
            return false;
        }

        const auto detected_version = sdk::search_for_version(utility::get_executable()).value_or(L"0.00");
        const auto file_version = sdk::get_file_version_info();
        return uevr::games::is_stalker2_ue55_runtime(
            *exe_path,
            detected_version,
            file_version.dwFileVersionMS);
    }();

    if (stalker2_ue55_runtime && g_framework->is_dx12() && vr->is_using_afr()) {
        const auto snapshot = rtm->get_stalker2_scene_target_snapshot();
        const auto eye_width = static_cast<uint64_t>(vr->get_hmd_width());
        const auto expected_height = static_cast<uint32_t>(vr->get_hmd_height());
        const bool valid_extent =
            eye_width != 0 &&
            expected_height != 0 &&
            snapshot != nullptr &&
            (snapshot->desc.Width == eye_width || snapshot->desc.Width == eye_width * 2ull) &&
            snapshot->desc.Height == expected_height;
        const bool valid_snapshot =
            valid_extent &&
            snapshot->resource != nullptr &&
            snapshot->source_texture != 0 &&
            snapshot->desc.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE2D &&
            snapshot->desc.DepthOrArraySize == 1 &&
            snapshot->desc.MipLevels == 1 &&
            snapshot->desc.SampleDesc.Count == 1 &&
            snapshot->desc.Format != DXGI_FORMAT_UNKNOWN &&
            (snapshot->desc.Flags & D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET) != 0 &&
            (snapshot->desc.Flags & D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL) == 0;

        if (!valid_snapshot) {
            SPDLOG_INFO_EVERY_N_SEC(
                1,
                "[Stalker2][UE5.5][SyncedRT] {} waiting for a validated completed-Draw scene snapshot; observed={}x{} expected={} or {} x {}",
                consumer != nullptr ? consumer : "<unknown>",
                snapshot != nullptr ? snapshot->desc.Width : 0,
                snapshot != nullptr ? snapshot->desc.Height : 0,
                eye_width,
                eye_width * 2ull,
                expected_height);
            return nullptr;
        }

        if (from_stalker2_snapshot != nullptr) {
            *from_stalker2_snapshot = true;
        }

        SPDLOG_INFO_EVERY_N_SEC(
            5,
            "[Stalker2][UE5.5][SyncedRT] {} consuming generation={} rhi={:x} native={:x} size={}x{}",
            consumer != nullptr ? consumer : "<unknown>",
            snapshot->generation,
            snapshot->source_texture,
            reinterpret_cast<uintptr_t>(snapshot->resource.Get()),
            snapshot->desc.Width,
            snapshot->desc.Height);
        return snapshot->resource;
    }

    if (is_sw_zero_company_ue56_dx12_current_game()) {
        const auto snapshot = rtm->get_sw_zero_company_scene_target_snapshot();
        const auto current_target = rtm->get_render_target();
        const auto expected_width = static_cast<uint64_t>(vr->get_hmd_width()) * 2ull;
        const auto expected_height = static_cast<uint32_t>(vr->get_hmd_height());
        if (snapshot == nullptr ||
            snapshot->resource == nullptr ||
            current_target == nullptr ||
            snapshot->source_texture != reinterpret_cast<uintptr_t>(current_target) ||
            expected_width == 0 ||
            expected_height == 0 ||
            snapshot->desc.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D ||
            snapshot->desc.Width != expected_width ||
            snapshot->desc.Height != expected_height ||
            snapshot->desc.DepthOrArraySize != 1 ||
            snapshot->desc.MipLevels != 1 ||
            snapshot->desc.SampleDesc.Count != 1 ||
            (snapshot->desc.Format != DXGI_FORMAT_R10G10B10A2_TYPELESS &&
             snapshot->desc.Format != DXGI_FORMAT_R10G10B10A2_UNORM) ||
            (snapshot->desc.Flags & D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET) == 0 ||
            (snapshot->desc.Flags & D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL) != 0)
        {
            SPDLOG_INFO_EVERY_N_SEC(
                1,
                "[SWZeroCompany][UE5.6][SceneTargetSnapshot] {} waiting for an exact packed HMD Draw target; observed={}x{} array={} mips={} samples={} expected={}x{}",
                consumer != nullptr ? consumer : "<unknown>",
                snapshot != nullptr ? snapshot->desc.Width : 0,
                snapshot != nullptr ? snapshot->desc.Height : 0,
                snapshot != nullptr ? snapshot->desc.DepthOrArraySize : 0,
                snapshot != nullptr ? snapshot->desc.MipLevels : 0,
                snapshot != nullptr ? snapshot->desc.SampleDesc.Count : 0,
                expected_width,
                expected_height);
            return nullptr;
        }

        if (from_sw_zero_company_snapshot != nullptr) {
            *from_sw_zero_company_snapshot = true;
        }

        SPDLOG_INFO_EVERY_N_SEC(
            5,
            "[SWZeroCompany][UE5.6][SceneTargetSnapshot] {} consuming generation={} rhi={:x} native={:x} size={}x{}",
            consumer != nullptr ? consumer : "<unknown>",
            snapshot->generation,
            snapshot->source_texture,
            reinterpret_cast<uintptr_t>(snapshot->resource.Get()),
            snapshot->desc.Width,
            snapshot->desc.Height);
        return snapshot->resource;
    }

    if (is_everspace2_current_game() && g_framework->is_dx12()) {
        const auto snapshot = rtm->get_everspace2_scene_target_snapshot();
        if (snapshot == nullptr || snapshot->resource == nullptr) {
            SPDLOG_INFO_EVERY_N_SEC(
                1,
                "[Everspace2][SceneTargetSnapshot] {} waiting for a valid native scene target",
                consumer != nullptr ? consumer : "<unknown>");
            return nullptr;
        }

        if (from_everspace2_snapshot != nullptr) {
            *from_everspace2_snapshot = true;
        }

        SPDLOG_INFO_EVERY_N_SEC(
            5,
            "[Everspace2][SceneTargetSnapshot] {} consuming generation={} frhi={:x} native={:x} size={}x{}",
            consumer != nullptr ? consumer : "<unknown>",
            snapshot->generation,
            snapshot->source_texture,
            (uintptr_t)snapshot->resource.Get(),
            snapshot->desc.Width,
            snapshot->desc.Height);
        return snapshot->resource;
    }

    const auto ue4_texture = rtm->get_render_target();
    if (ue4_texture == nullptr) {
        return nullptr;
    }

    if (viewport_texture != nullptr) {
        *viewport_texture = ue4_texture;
    }
    return (ID3D12Resource*)ue4_texture->get_native_resource();
}

bool is_stalker2_current_game() {
    static const bool result = []() {
        const auto exe_path = utility::get_module_pathw(utility::get_executable());
        return exe_path && exe_path->find(L"Stalker2-Win64-Shipping") != std::wstring::npos;
    }();

    return result;
}

bool is_avowed_current_game() {
    static const bool result = []() {
        const auto exe_path = utility::get_module_pathw(utility::get_executable());
        return exe_path && uevr::games::is_avowed_executable_path(*exe_path);
    }();

    return result;
}

bool is_dune_awakening_current_game() {
    static const bool result = []() {
        const auto exe_path = utility::get_module_pathw(utility::get_executable());
        return uevr::games::dune_experimental_rendering_enabled &&
               exe_path && uevr::games::is_dune_awakening_executable_path(*exe_path);
    }();

    return result;
}

bool is_dune_descriptor_guard_candidate() {
    static const bool result = []() {
        const auto exe_path = utility::get_module_pathw(utility::get_executable());
        return exe_path && uevr::games::is_dune_awakening_executable_path(*exe_path);
    }();

    return result;
}

std::array<uintptr_t, 2> g_dune_null_residency_reference{};
std::atomic_uint64_t g_dune_null_residency_reference_count{};
safetyhook::MidHook g_dune_descriptor_cache_null_guard{};

void dune_descriptor_cache_null_guard(safetyhook::Context& ctx) {
    if (ctx.rdx != 0) {
        return;
    }

    // Dune added residency-reference tracking after OMSetRenderTargets, but
    // unlike stock UE5.2 it dereferences optional null RTV/DSV references.
    // Preserve the null semantics by supplying readable zero storage only for
    // that tracking check; the actual render-target binding already happened.
    ctx.rdx = reinterpret_cast<uintptr_t>(g_dune_null_residency_reference.data());

    const auto count = g_dune_null_residency_reference_count.fetch_add(1) + 1;
    if (count == 1) {
        SPDLOG_WARN("[Dune][D3D12] Guarded the first null SetRenderTargets residency reference");
    } else {
        SPDLOG_INFO_EVERY_N_SEC(
            2,
            "[Dune][D3D12] Guarded null SetRenderTargets residency references count={}",
            count);
    }
}

void apply_dune_descriptor_cache_guard(VR* vr) {
    if (!is_dune_descriptor_guard_candidate() ||
        vr == nullptr ||
        !vr->is_using_native_stereo())
    {
        return;
    }

    // Dune's custom UE5.2 residency-reference loop lacks the null check present
    // in the surrounding render-target logic. Guard only that dereference,
    // leaving residency tracking enabled for every valid offscreen target.
    constexpr auto DUNE_DESCRIPTOR_TRACKING_PATTERN =
        "0F B6 0D ? ? ? ? 48 89 7C 24 20 48 8B 13 48 8B F8 "
        "84 C9 74 1E 48 83 7A 08 00 74 17";
    constexpr uintptr_t NULL_REFERENCE_DEREFERENCE_OFFSET = 0x16;
    constexpr std::array<uint8_t, 5> EXPECTED_DEREFERENCE_BYTES{
        0x48, 0x83, 0x7a, 0x08, 0x00,
    };

    static bool s_attempted = false;
    if (s_attempted) {
        return;
    }
    s_attempted = true;

    const auto module = utility::get_executable();
    const auto module_base = reinterpret_cast<uintptr_t>(module);
    const auto module_size = utility::get_module_size(module).value_or(0);
    const auto module_end = module_base + module_size;

    if (module_base == 0 || module_size == 0 || module_end < module_base) {
        SPDLOG_WARN(
            "[Dune][D3D12] Descriptor-cache guard skipped because the executable range is invalid base={:x} size=0x{:x}",
            module_base,
            module_size);
        return;
    }

    const auto sequence = utility::scan(module, DUNE_DESCRIPTOR_TRACKING_PATTERN);
    if (!sequence ||
        *sequence < module_base ||
        *sequence + NULL_REFERENCE_DEREFERENCE_OFFSET + EXPECTED_DEREFERENCE_BYTES.size() > module_end)
    {
        SPDLOG_WARN(
            "[Dune][D3D12] Descriptor-cache null guard signature was not found; leaving Dune D3D12 code untouched");
        return;
    }

    const auto second_start = *sequence + 1;
    if (second_start < module_end &&
        utility::scan(second_start, module_end - second_start, DUNE_DESCRIPTOR_TRACKING_PATTERN).has_value())
    {
        SPDLOG_WARN(
            "[Dune][D3D12] Descriptor-cache null guard signature is ambiguous; leaving Dune D3D12 code untouched");
        return;
    }

    const auto hook_address = *sequence + NULL_REFERENCE_DEREFERENCE_OFFSET;
    const auto* const hook_bytes = reinterpret_cast<const uint8_t*>(hook_address);
    if (!std::equal(
            EXPECTED_DEREFERENCE_BYTES.begin(),
            EXPECTED_DEREFERENCE_BYTES.end(),
            hook_bytes))
    {
        SPDLOG_WARN(
            "[Dune][D3D12] Descriptor-cache null guard instruction did not validate at {:x}; leaving Dune D3D12 code untouched",
            hook_address);
        return;
    }

    auto hook_result = safetyhook::create_mid(
        reinterpret_cast<void*>(hook_address),
        &dune_descriptor_cache_null_guard);
    if (!hook_result) {
        SPDLOG_ERROR(
            "[Dune][D3D12] Failed to install narrow SetRenderTargets null guard at {:x}",
            hook_address);
        return;
    }

    g_dune_descriptor_cache_null_guard = std::move(hook_result);

    SPDLOG_WARN(
        "[Dune][D3D12] Installed signature-validated Native SetRenderTargets null guard at {:x} (RVA 0x{:x})",
        hook_address,
        hook_address - module_base);
}

bool is_ue_5_1_dx12_backend() {
    if (g_framework == nullptr || !g_framework->is_dx12()) {
        return false;
    }

    static const bool result = []() {
        const auto found_version = sdk::search_for_version(utility::get_executable());

        if (found_version) {
            const auto version = utility::narrow(*found_version);
            return version == "5.1" || version.starts_with("5.1.");
        }

        const auto disk_version = sdk::get_file_version_info();
        return disk_version.dwFileVersionMS == 0x00050001;
    }();

    return result;
}

bool texture_context_has_views(const d3d12::TextureContext& context) {
    return context.texture.Get() != nullptr &&
        context.rtv_heap != nullptr &&
        context.rtv_heap->Heap() != nullptr &&
        context.srv_heap != nullptr &&
        context.srv_heap->Heap() != nullptr;
}

void log_shf_texture_source_observation(
    ID3D12Resource* backbuffer,
    ID3D12Resource* real_backbuffer,
    ID3D12Resource* current_game_texture,
    uint64_t frame_count)
{
    if (!is_shf_current_game() || backbuffer == nullptr) {
        return;
    }

    static utility::diagnostics::BoundedTextureObservations<> observations{};
    const auto observation = observations.observe(shf_texture_diagnostics_enabled(), [backbuffer]() {
        return (uintptr_t)backbuffer;
    });
    if (!observation) {
        return;
    }

    if (observation->first_seen) {
        const auto backbuffer_desc = backbuffer->GetDesc();
        const auto real_desc = real_backbuffer != nullptr ? std::optional<D3D12_RESOURCE_DESC>{real_backbuffer->GetDesc()} : std::nullopt;
        if (real_desc) {
            SPDLOG_INFO("[SHf][D3D12] Scene source observation #{} frame={} tracked_keys={} backbuffer={:x} real_backbuffer={:x} current_game_texture={:x} bb=[{}x{} fmt={} flags=0x{:x}] real=[{}x{} fmt={} flags=0x{:x}]",
                observation->seen, frame_count, observation->tracked_keys, (uintptr_t)backbuffer, (uintptr_t)real_backbuffer, (uintptr_t)current_game_texture,
                backbuffer_desc.Width, backbuffer_desc.Height, (uint32_t)backbuffer_desc.Format, (uint32_t)backbuffer_desc.Flags,
                real_desc->Width, real_desc->Height, (uint32_t)real_desc->Format, (uint32_t)real_desc->Flags);
        } else {
            SPDLOG_INFO("[SHf][D3D12] Scene source observation #{} frame={} tracked_keys={} backbuffer={:x} real_backbuffer=<null> current_game_texture={:x} bb=[{}x{} fmt={} flags=0x{:x}]",
                observation->seen, frame_count, observation->tracked_keys, (uintptr_t)backbuffer, (uintptr_t)current_game_texture,
                backbuffer_desc.Width, backbuffer_desc.Height, (uint32_t)backbuffer_desc.Format, (uint32_t)backbuffer_desc.Flags);
        }
    } else {
        SPDLOG_INFO_EVERY_N_SEC(2,
            "[SHf][D3D12] Scene source observation summary seen={} tracked_keys={} duplicate_suppressed={} overflow_observations={} frame={} backbuffer={:x} real_backbuffer={:x} current_game_texture={:x}",
            observation->seen, observation->tracked_keys, observation->duplicate_suppressed, observation->overflow_suppressed,
            frame_count, (uintptr_t)backbuffer, (uintptr_t)real_backbuffer, (uintptr_t)current_game_texture);
    }
}

bool shf_texture_desc_matches(const D3D12_RESOURCE_DESC& a, const D3D12_RESOURCE_DESC& b) {
    return a.Dimension == b.Dimension &&
           a.Alignment == b.Alignment &&
           a.Width == b.Width &&
           a.Height == b.Height &&
           a.DepthOrArraySize == b.DepthOrArraySize &&
           a.MipLevels == b.MipLevels &&
           a.Format == b.Format &&
           a.SampleDesc.Count == b.SampleDesc.Count &&
           a.SampleDesc.Quality == b.SampleDesc.Quality;
}

std::optional<DXGI_FORMAT> dune_view_format_for_resource(DXGI_FORMAT format) {
    switch (format) {
    case DXGI_FORMAT_B8G8R8A8_TYPELESS:
        return DXGI_FORMAT_B8G8R8A8_UNORM;
    case DXGI_FORMAT_B8G8R8X8_TYPELESS:
        return DXGI_FORMAT_B8G8R8X8_UNORM;
    case DXGI_FORMAT_R8G8B8A8_TYPELESS:
        return DXGI_FORMAT_R8G8B8A8_UNORM;
    case DXGI_FORMAT_R10G10B10A2_TYPELESS:
        return DXGI_FORMAT_R10G10B10A2_UNORM;
    case DXGI_FORMAT_R16G16B16A16_TYPELESS:
        return DXGI_FORMAT_R16G16B16A16_FLOAT;
    default:
        return std::nullopt;
    }
}

std::optional<DXGI_FORMAT> concrete_color_view_format_for_resource(DXGI_FORMAT format) {
    switch (format) {
    case DXGI_FORMAT_B8G8R8A8_TYPELESS:
        return DXGI_FORMAT_B8G8R8A8_UNORM;
    case DXGI_FORMAT_B8G8R8X8_TYPELESS:
        return DXGI_FORMAT_B8G8R8X8_UNORM;
    case DXGI_FORMAT_R8G8B8A8_TYPELESS:
        return DXGI_FORMAT_R8G8B8A8_UNORM;
    case DXGI_FORMAT_R10G10B10A2_TYPELESS:
        return DXGI_FORMAT_R10G10B10A2_UNORM;
    case DXGI_FORMAT_R16G16B16A16_TYPELESS:
        return DXGI_FORMAT_R16G16B16A16_FLOAT;
    case DXGI_FORMAT_B8G8R8A8_UNORM:
    case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
    case DXGI_FORMAT_R8G8B8A8_UNORM:
    case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
    case DXGI_FORMAT_R10G10B10A2_UNORM:
    case DXGI_FORMAT_R16G16B16A16_FLOAT:
    case DXGI_FORMAT_R16G16B16A16_UNORM:
        return format;
    default:
        return std::nullopt;
    }
}

bool can_copy_to_openxr_ui_swapchain(DXGI_FORMAT format) {
    switch (format) {
    case DXGI_FORMAT_B8G8R8A8_UNORM:
    case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
    case DXGI_FORMAT_B8G8R8A8_TYPELESS:
        return true;
    default:
        return false;
    }
}

}

const char* D3D12Component::shf_scene_mode_name(ShfSceneMode mode) {
    switch (mode) {
    case ShfSceneMode::Stereo3D:
        return "Stereo3D";
    case ShfSceneMode::Mono2D:
        return "Mono2D";
    default:
        return "Unknown";
    }
}

bool D3D12Component::ensure_2d_screen_textures(ID3D12Device* device, const D3D12_RESOURCE_DESC& base_desc) {
    if (device == nullptr) {
        return false;
    }

    auto screen_desc = base_desc;
    screen_desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    screen_desc.Alignment = 0;
    screen_desc.Width = (uint32_t)g_framework->get_d3d12_rt_size().x;
    screen_desc.Height = (uint32_t)g_framework->get_d3d12_rt_size().y;
    screen_desc.DepthOrArraySize = 1;
    screen_desc.MipLevels = 1;
    screen_desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    screen_desc.SampleDesc.Count = 1;
    screen_desc.SampleDesc.Quality = 0;
    screen_desc.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
    screen_desc.Flags |= D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
    screen_desc.Flags &= ~D3D12_RESOURCE_FLAG_DENY_SHADER_RESOURCE;

    if (screen_desc.Width == 0 || screen_desc.Height == 0) {
        SPDLOG_ERROR_EVERY_N_SEC(1, "[VR] Refusing to create zero-sized 2D screen textures (D3D12).");
        return false;
    }

    D3D12_HEAP_PROPERTIES heap_props{};
    heap_props.Type = D3D12_HEAP_TYPE_DEFAULT;
    heap_props.CPUPageProperty = D3D12_CPU_PAGE_PROPERTY_UNKNOWN;
    heap_props.MemoryPoolPreference = D3D12_MEMORY_POOL_UNKNOWN;

    bool all_ready = true;

    for (auto& context : m_2d_screen_tex) {
        bool needs_create = context.texture.Get() == nullptr;

        if (!needs_create) {
            const auto existing_desc = context.texture->GetDesc();
            needs_create =
                existing_desc.Width != screen_desc.Width ||
                existing_desc.Height != screen_desc.Height ||
                existing_desc.Format != screen_desc.Format ||
                existing_desc.SampleDesc.Count != screen_desc.SampleDesc.Count ||
                existing_desc.SampleDesc.Quality != screen_desc.SampleDesc.Quality;
        }

        if (!needs_create) {
            continue;
        }

        context.reset();

        ComPtr<ID3D12Resource> screen_tex{};
        if (FAILED(device->CreateCommittedResource(
                &heap_props,
                D3D12_HEAP_FLAG_NONE,
                &screen_desc,
                ENGINE_SRC_COLOR,
                nullptr,
                IID_PPV_ARGS(&screen_tex)))) {
            spdlog::error("[VR] Failed to create 2D screen texture.");
            all_ready = false;
            continue;
        }

        screen_tex->SetName(L"2D Screen Texture");

        if (!context.setup(device, screen_tex.Get(), DXGI_FORMAT_B8G8R8A8_UNORM, DXGI_FORMAT_B8G8R8A8_UNORM, L"2D Screen")) {
            spdlog::error("[VR] Failed to setup 2D screen context.");
            context.reset();
            all_ready = false;
            continue;
        }

        SPDLOG_INFO("[VR] Created D3D12 2D screen texture [{}x{} fmt={}]", screen_desc.Width, screen_desc.Height, (uint32_t)screen_desc.Format);
    }

    return all_ready;
}

bool D3D12Component::ensure_halo_electra_quad_source_texture(ID3D12Device* device, uint64_t width, uint32_t height) {
    if (device == nullptr || width == 0 || height == 0 ||
        width > D3D12_REQ_TEXTURE2D_U_OR_V_DIMENSION || height > D3D12_REQ_TEXTURE2D_U_OR_V_DIMENSION)
    {
        SPDLOG_ERROR_EVERY_N_SEC(
            1,
            "[Halo][D3D12] Refusing invalid cinematic staging extent [{}x{}]",
            width,
            height);
        return false;
    }

    D3D12_RESOURCE_DESC staging_desc{};
    staging_desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    staging_desc.Width = width;
    staging_desc.Height = height;
    staging_desc.DepthOrArraySize = 1;
    staging_desc.MipLevels = 1;
    // Keep the resource typeless so the copy exactly matches Halo's Electra
    // target while exposing typed BGRA views to SpriteBatch.
    staging_desc.Format = DXGI_FORMAT_B8G8R8A8_TYPELESS;
    staging_desc.SampleDesc.Count = 1;
    staging_desc.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
    staging_desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;

    if (m_halo_electra_quad_source_tex.texture != nullptr) {
        const auto existing_desc = m_halo_electra_quad_source_tex.texture->GetDesc();
        if (existing_desc.Width == staging_desc.Width &&
            existing_desc.Height == staging_desc.Height &&
            existing_desc.Format == staging_desc.Format &&
            existing_desc.SampleDesc.Count == 1 &&
            m_halo_electra_quad_source_tex.rtv_heap != nullptr &&
            m_halo_electra_quad_source_tex.srv_heap != nullptr)
        {
            return true;
        }
    }

    if (m_halo_electra_quad_source_tex.commands.ready()) {
        m_halo_electra_quad_source_tex.commands.wait(INFINITE);
    }
    m_halo_electra_quad_source_tex.reset();

    D3D12_HEAP_PROPERTIES heap_props{};
    heap_props.Type = D3D12_HEAP_TYPE_DEFAULT;

    ComPtr<ID3D12Resource> staging_texture{};
    const auto create_result = device->CreateCommittedResource(
        &heap_props,
        D3D12_HEAP_FLAG_NONE,
        &staging_desc,
        ENGINE_SRC_COLOR,
        nullptr,
        IID_PPV_ARGS(&staging_texture));
    if (FAILED(create_result)) {
        SPDLOG_ERROR(
            "[Halo][D3D12] Failed to create owned cinematic staging texture hr=0x{:08x} [{}x{} fmt={}]",
            (uint32_t)create_result,
            staging_desc.Width,
            staging_desc.Height,
            (uint32_t)staging_desc.Format);
        return false;
    }

    if (!m_halo_electra_quad_source_tex.setup(
            device,
            staging_texture.Get(),
            DXGI_FORMAT_B8G8R8A8_UNORM,
            DXGI_FORMAT_B8G8R8A8_UNORM,
            L"Halo Electra Quad Source"))
    {
        SPDLOG_ERROR("[Halo][D3D12] Failed to create typed views for the owned cinematic staging texture");
        m_halo_electra_quad_source_tex.reset();
        return false;
    }

    SPDLOG_INFO(
        "[Halo][D3D12] Created owned cinematic staging texture [{}x{} resource_fmt={} view_fmt={}]",
        staging_desc.Width,
        staging_desc.Height,
        (uint32_t)staging_desc.Format,
        (uint32_t)DXGI_FORMAT_B8G8R8A8_UNORM);
    return true;
}

bool D3D12Component::ensure_ue58_spectator_texture(ID3D12Device* device, ID3D12Resource* source) {
    if (device == nullptr || source == nullptr) {
        return false;
    }

    const auto source_desc = source->GetDesc();
    if (source_desc.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D ||
        source_desc.Width < 2 ||
        source_desc.Height == 0 ||
        source_desc.SampleDesc.Count != 1)
    {
        SPDLOG_WARNING_EVERY_N_SEC(
            2,
            "[UE5.8][spectator] Cannot stage unsupported scene resource dim={} extent={}x{} samples={}",
            (uint32_t)source_desc.Dimension,
            source_desc.Width,
            source_desc.Height,
            source_desc.SampleDesc.Count);
        return false;
    }

    auto spectator_desc = source_desc;
    spectator_desc.Width /= 2;
    spectator_desc.DepthOrArraySize = 1;
    spectator_desc.MipLevels = 1;
    spectator_desc.Flags |= D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
    spectator_desc.Flags &= ~D3D12_RESOURCE_FLAG_DENY_SHADER_RESOURCE;

    if (m_ue58_spectator_tex.texture != nullptr &&
        shf_texture_desc_matches(m_ue58_spectator_tex.texture->GetDesc(), spectator_desc) &&
        texture_context_has_views(m_ue58_spectator_tex) &&
        m_ue58_spectator_tex.commands.ready())
    {
        return true;
    }

    if (m_ue58_spectator_tex.commands.ready()) {
        m_ue58_spectator_tex.commands.wait(INFINITE);
    }
    m_ue58_spectator_tex.reset();

    D3D12_HEAP_PROPERTIES heap_props{};
    heap_props.Type = D3D12_HEAP_TYPE_DEFAULT;

    ComPtr<ID3D12Resource> spectator_texture{};
    const auto create_result = device->CreateCommittedResource(
        &heap_props,
        D3D12_HEAP_FLAG_NONE,
        &spectator_desc,
        ENGINE_SRC_COLOR,
        nullptr,
        IID_PPV_ARGS(&spectator_texture));
    if (FAILED(create_result)) {
        SPDLOG_ERROR(
            "[UE5.8][spectator] Failed to create owned eye texture hr=0x{:08x} [{}x{} fmt={} flags=0x{:x}]",
            (uint32_t)create_result,
            spectator_desc.Width,
            spectator_desc.Height,
            (uint32_t)spectator_desc.Format,
            (uint32_t)spectator_desc.Flags);
        return false;
    }

    auto view_format = dune_view_format_for_resource(spectator_desc.Format);
    if (!view_format && spectator_desc.Format != DXGI_FORMAT_UNKNOWN) {
        view_format = spectator_desc.Format;
    }

    if (!m_ue58_spectator_tex.setup(
            device,
            spectator_texture.Get(),
            view_format,
            view_format,
            L"UE5.8 Spectator Eye Copy"))
    {
        SPDLOG_ERROR("[UE5.8][spectator] Failed to set up owned eye texture views");
        m_ue58_spectator_tex.reset();
        return false;
    }

    SPDLOG_INFO(
        "[UE5.8][spectator] Created owned shader-readable eye texture [{}x{} resource_fmt={} view_fmt={}]",
        spectator_desc.Width,
        spectator_desc.Height,
        (uint32_t)spectator_desc.Format,
        view_format ? (uint32_t)*view_format : (uint32_t)DXGI_FORMAT_UNKNOWN);
    return true;
}

bool D3D12Component::OpenVR::bind_verified_queue(ID3D12Device* device, ID3D12CommandQueue* queue) {
    if (!device || !queue || verified_retire_fence ||
        (verified_queue && verified_queue.Get() != queue) ||
        queue->GetDesc().Type != D3D12_COMMAND_LIST_TYPE_DIRECT || queue->GetDesc().NodeMask > 1 ||
        FAILED(device->GetDeviceRemovedReason())) { return false; }
    if (!verified_queue) {
        ComPtr<ID3D12Device> owner;
        if (FAILED(queue->GetDevice(IID_PPV_ARGS(&owner))) || owner.Get() != device) { return false; }
    }
    verified_queue = queue;
    return true;
}

bool D3D12Component::OpenVR::copy_verified(ID3D12Device* device, ID3D12CommandQueue* queue,
    const EyeInput& left, const EyeInput& right) {
    ZoneScopedN("D3D12/OpenVR verified copy");
    namespace policy = uevr::openvr_resources;
    if ((!left.source && !right.source) || !bind_verified_queue(device, queue)) { return false; }
    auto& left_dst = get_left();
    auto& right_dst = get_right();
    const auto box = [&](const EyeInput& eye, d3d12::TextureContext& dst) -> std::optional<D3D12_BOX> {
        if (!eye.source || !dst.texture || eye.source == dst.texture.Get()) { return {}; }
        const auto source = eye.source->GetDesc(), dest = dst.texture->GetDesc();
        if (!policy::single_color_image(dest) || (eye.second_half && !eye.packed) ||
            source.Width != dest.Width * (eye.packed ? 2ull : 1ull) || source.Height != dest.Height) { return {}; }
        const auto width = static_cast<uint32_t>(dest.Width);
        const auto x = eye.second_half ? width : 0u;
        if (!policy::eye_copy(source, dest, x, width, dest.Height)) { return {}; }
        ComPtr<ID3D12Device> owner;
        if (FAILED(eye.source->GetDevice(IID_PPV_ARGS(&owner))) || owner.Get() != device ||
            FAILED(dst.texture->GetDevice(IID_PPV_ARGS(&owner))) || owner.Get() != device) { return {}; }
        return D3D12_BOX{x, 0, 0, x + width, dest.Height, 1};
    };
    const auto left_box = box(left, left_dst), right_box = box(right, right_dst);
    if ((left.source && !left_box) || (right.source && !right_box) ||
        (left.source && right.source &&
         (left_dst.texture.Get() == right_dst.texture.Get() ||
          left.source == right_dst.texture.Get() || right.source == left_dst.texture.Get()))) { return false; }

    // Record a Native pair on one list, and retain both inputs until that list
    // completes. A rejected eye must never leave a half-recorded pair.
    auto& commands = left.source ? left_dst.commands : right_dst.commands;
    if (!commands.references_retired() || !commands.try_wait() || !commands.fence ||
        commands.fence->GetCompletedValue() == UINT64_MAX) { return false; }
    const auto slot = texture_counter % verified_left_reads.size();
    auto& lease = left.source ? verified_left_reads[slot] : verified_right_reads[slot];
    lease.first = left.source;
    lease.second = right.source;
    if (left_box) {
        auto region = *left_box;
        commands.copy_region(left.source, left_dst.texture.Get(), &region, left.state, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    }
    if (right_box) {
        auto region = *right_box;
        commands.copy_region(right.source, right_dst.texture.Get(), &region, right.state, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    }
    const auto before = commands.fence_value;
    commands.execute(queue);
    return !commands.poisoned && commands.waiting_for_fence && commands.fence_value > before;
}

bool D3D12Component::OpenVR::retire_verified_copies() {
    if (!verified_queue) { return true; }
    for (auto& tex : left_eye_tex) { if (!tex.commands.references_retired()) { return false; } }
    for (auto& tex : right_eye_tex) { if (!tex.commands.references_retired()) { return false; } }
    if (!verified_retire_fence) {
        ComPtr<ID3D12Device> device;
        ComPtr<ID3D12Fence> fence;
        if (FAILED(verified_queue->GetDevice(IID_PPV_ARGS(&device))) || !device ||
            FAILED(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence))) ||
            FAILED(verified_queue->Signal(fence.Get(), 1))) { return false; }
        verified_retire_fence = std::move(fence);
    }
    const auto completed = verified_retire_fence->GetCompletedValue();
    return completed != UINT64_MAX && completed >= 1;
}

void D3D12Component::OpenVR::reset_verified_copies() {
    verified_left_reads = {};
    verified_right_reads = {};
    verified_retire_fence.Reset();
    verified_queue.Reset();
}

bool D3D12Component::openvr_slate_consumers_retired() {
    return !m_openvr_guarded_slate_used ||
        m_openvr.ui_tex.commands.references_retired();
}

bool D3D12Component::retire_openvr_guarded_slate(VR* vr) {
    if (!m_openvr_guarded_slate_used) { return true; }
    m_openvr_ui_suppressed.store(true, std::memory_order_release);
    if (!openvr_slate_consumers_retired() || !m_openvr_slate_queue) { return false; }
    if (!m_openvr_slate_retire_fence) {
        // The overlay's runtime copy can be queued after our UI list's fence.
        if (!vr->get_overlay_component().clear_guarded_openvr_slate()) { return false; }
        ComPtr<ID3D12Device> owner;
        ComPtr<ID3D12Fence> fence;
        if (FAILED(m_openvr_slate_queue->GetDevice(IID_PPV_ARGS(&owner))) || !owner ||
            FAILED(owner->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence))) ||
            FAILED(m_openvr_slate_queue->Signal(fence.Get(), 1))) { return false; }
        m_openvr_slate_retire_fence = std::move(fence);
    }
    const auto completed = m_openvr_slate_retire_fence->GetCompletedValue();
    return completed != UINT64_MAX && completed >= 1;
}

bool D3D12Component::record_openvr_slate_conversion(ID3D12Device* device, ID3D12Resource* source,
    d3d12::CommandContext& commands, float invert_alpha) {
    namespace policy = uevr::openvr_resources;
    if (!device || !source || !commands.ready() || !m_game_batch ||
        !m_openvr.ui_tex.texture || !openvr_slate_consumers_retired()) { return false; }
    const auto desc = source->GetDesc();
    const auto output = m_openvr.ui_tex.texture->GetDesc();
    const auto format = concrete_color_view_format_for_resource(desc.Format);
    if (!format || policy::slate_route(desc, output, true, true) != policy::SlateRoute::convert) {
        return false;
    }

    if (m_openvr_slate_source.texture.Get() != source) {
        ComPtr<ID3D12Device> owner;
        D3D12_FEATURE_DATA_FORMAT_SUPPORT support{*format};
        if (FAILED(source->GetDevice(IID_PPV_ARGS(&owner))) || owner.Get() != device ||
            FAILED(device->CheckFeatureSupport(D3D12_FEATURE_FORMAT_SUPPORT, &support, sizeof(support))) ||
            !(support.Support1 & D3D12_FORMAT_SUPPORT1_SHADER_SAMPLE)) { return false; }
        m_openvr_slate_source.reset();
        m_openvr_slate_source.texture = source;
        if (!m_openvr_slate_source.create_srv(device, *format)) {
            m_openvr_slate_source.reset();
            return false;
        }
    }
    if (!m_openvr_converted_ui.texture ||
        !policy::copy_bgra_image(m_openvr_converted_ui.texture->GetDesc(), output)) {
        auto converted = output;
        converted.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        converted.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
        D3D12_HEAP_PROPERTIES heap{};
        heap.Type = D3D12_HEAP_TYPE_DEFAULT;
        ComPtr<ID3D12Resource> texture;
        if (FAILED(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &converted,
                ENGINE_SRC_COLOR, nullptr, IID_PPV_ARGS(&texture))) ||
            !m_openvr_converted_ui.setup(device, texture.Get(), converted.Format, converted.Format,
                L"OpenVR Converted Slate UI")) {
            m_openvr_converted_ui.reset();
            return false;
        }
        SPDLOG_INFO("[OpenVR][SlateUI] Prepared shader conversion for [{}x{} format={}]",
            desc.Width, desc.Height, static_cast<uint32_t>(desc.Format));
    }

    // All consumers use this command list; no descriptor or conversion texture
    // can be replaced until its fence retires. The runtime only sees the owned
    // BGRA overlay, never the borrowed engine resource.
    if (!policy::record_slate_conversion(m_game_batch.get(), commands.cmd_list.Get(), source,
            m_openvr_slate_source.srv_heap->Heap(), m_openvr_slate_source.get_srv_gpu(),
            m_openvr_converted_ui.texture.Get(), m_openvr_converted_ui.get_rtv())) { return false; }
    commands.has_commands = true;
    if (invert_alpha > 0.0f && m_ui_batch_alpha_invert) {
        d3d12::render_srv_to_rtv(m_ui_batch_alpha_invert.get(), commands.cmd_list.Get(),
            m_openvr_slate_source, m_openvr_converted_ui, ENGINE_SRC_COLOR, ENGINE_SRC_COLOR,
            std::array<float, 4>{1, 1, 1, invert_alpha}, DirectX::XMFLOAT4{1, 1, 1, invert_alpha});
    }
    return true;
}

bool D3D12Component::ensure_ue58_slate_ui_consumer_fence(ID3D12Device* device) {
    if (m_ue58_converted_ui_consumer_fence != nullptr) {
        return true;
    }

    if (device == nullptr || FAILED(device->CreateFence(
        0,
        D3D12_FENCE_FLAG_NONE,
        IID_PPV_ARGS(&m_ue58_converted_ui_consumer_fence))))
    {
        SPDLOG_ERROR_EVERY_N_SEC(1, "[UE5.8][SlateUI] failed to create converted UI consumer fence");
        m_ue58_converted_ui_consumer_fence.Reset();
        return false;
    }

    m_ue58_converted_ui_consumer_fence->SetName(L"UE5.8 Slate UI Consumer Fence");
    return true;
}

void D3D12Component::wait_for_ue58_slate_ui_consumers() {
    if (m_ue58_converted_ui_consumer_fence == nullptr ||
        m_ue58_converted_ui_consumer_fence_value == 0 ||
        m_ue58_converted_ui_consumer_fence->GetCompletedValue() >= m_ue58_converted_ui_consumer_fence_value)
    {
        return;
    }

    const auto event = CreateEvent(nullptr, FALSE, FALSE, nullptr);

    if (event == nullptr) {
        SPDLOG_ERROR("[UE5.8][SlateUI] failed to create a consumer-fence wait event during reset");
        return;
    }

    const auto result = m_ue58_converted_ui_consumer_fence->SetEventOnCompletion(
        m_ue58_converted_ui_consumer_fence_value,
        event);

    if (FAILED(result)) {
        SPDLOG_ERROR("[UE5.8][SlateUI] failed to arm consumer-fence wait during reset");
        CloseHandle(event);
        return;
    }

    WaitForSingleObject(event, INFINITE);
    CloseHandle(event);
}

void D3D12Component::release_ue58_converted_ui_source_slot(uint32_t converted_slot_index) {
    if (converted_slot_index >= UE58_CONVERTED_UI_SLOT_COUNT) {
        return;
    }

    auto& source_slot_index = m_ue58_converted_ui_source_slots[converted_slot_index];

    if (source_slot_index < 0 || source_slot_index >= (int32_t)UE58_SLATE_UI_SOURCE_SLOT_COUNT) {
        source_slot_index = -1;
        return;
    }

    auto& source_slot = m_ue58_ui_source_slots[source_slot_index];

    if (source_slot.conversion_references > 0) {
        --source_slot.conversion_references;
    } else {
        SPDLOG_WARN("[UE5.8][SlateUI] converted UI source-slot reference underflow");
    }

    source_slot_index = -1;
}

bool D3D12Component::is_ue58_converted_ui_slot_reusable(uint32_t slot_index) {
    if (slot_index >= UE58_CONVERTED_UI_SLOT_COUNT) {
        return false;
    }

    auto& slot = m_ue58_converted_ui_tex[slot_index];

    // The source SRV remains valid until the conversion command list retires.
    if (slot.commands.ready() && !slot.commands.try_wait()) {
        return false;
    }

    const auto consumer_fence_value = m_ue58_converted_ui_consumer_fence_values[slot_index];

    // The converted output also stays immutable until the OpenXR UI copy that
    // reads it has retired on the same graphics queue.
    if (consumer_fence_value != 0 &&
        (m_ue58_converted_ui_consumer_fence == nullptr ||
         m_ue58_converted_ui_consumer_fence->GetCompletedValue() < consumer_fence_value))
    {
        return false;
    }

    release_ue58_converted_ui_source_slot(slot_index);
    m_ue58_converted_ui_consumer_fence_values[slot_index] = 0;
    return true;
}

d3d12::TextureContext* D3D12Component::acquire_ue58_slate_ui_source_slot(
    ID3D12Device* device,
    ID3D12Resource* resource,
    DXGI_FORMAT view_format)
{
    if (device == nullptr || resource == nullptr) {
        return nullptr;
    }

    for (auto& source_slot : m_ue58_ui_source_slots) {
        if (source_slot.texture.texture.Get() == resource && source_slot.texture.srv_heap != nullptr) {
            return &source_slot.texture;
        }
    }

    for (auto& source_slot : m_ue58_ui_source_slots) {
        if (source_slot.conversion_references != 0) {
            continue;
        }

        if (!source_slot.texture.setup(
                device,
                resource,
                view_format,
                view_format,
                L"UE5.8 Slate UI Source Texture"))
        {
            source_slot.texture.reset();
            return nullptr;
        }

        return &source_slot.texture;
    }

    SPDLOG_WARNING_EVERY_N_SEC(
        1,
        "[UE5.8][SlateUI] all source descriptor slots are still referenced; preserving the last completed converted UI frame");
    return nullptr;
}

void D3D12Component::mark_ue58_converted_ui_slot_consumed(uint32_t slot_index) {
    if (slot_index >= UE58_CONVERTED_UI_SLOT_COUNT ||
        m_ue58_converted_ui_consumer_fence == nullptr ||
        g_framework == nullptr)
    {
        return;
    }

    const auto& d3d12_hook = g_framework->get_d3d12_hook();

    if (d3d12_hook == nullptr) {
        return;
    }

    const auto command_queue = d3d12_hook->get_command_queue();

    if (command_queue == nullptr) {
        return;
    }

    const auto fence_value = ++m_ue58_converted_ui_consumer_fence_value;

    if (FAILED(command_queue->Signal(m_ue58_converted_ui_consumer_fence.Get(), fence_value))) {
        --m_ue58_converted_ui_consumer_fence_value;
        SPDLOG_ERROR_EVERY_N_SEC(1, "[UE5.8][SlateUI] failed to signal converted UI consumer fence");
        return;
    }

    m_ue58_converted_ui_consumer_fence_values[slot_index] = fence_value;
}

void D3D12Component::reset_ue58_converted_ui_textures(bool reset_sources) {
    // Reset is exceptional (resize/device reset). Wait here rather than on the
    // frame path so an OpenXR UI copy never observes a released ring resource.
    wait_for_ue58_slate_ui_consumers();

    for (uint32_t slot_index = 0; slot_index < UE58_CONVERTED_UI_SLOT_COUNT; ++slot_index) {
        auto& converted_ui = m_ue58_converted_ui_tex[slot_index];

        if (converted_ui.commands.ready()) {
            converted_ui.commands.wait(INFINITE);
        }

        release_ue58_converted_ui_source_slot(slot_index);
        converted_ui.reset();
        m_ue58_converted_ui_consumer_fence_values[slot_index] = 0;
    }

    m_ue58_active_converted_ui_tex = nullptr;
    m_ue58_active_converted_ui_slot = UE58_CONVERTED_UI_SLOT_COUNT;
    m_ue58_converted_ui_slot_cursor = 0;
    m_ue58_converted_ui_consumer_fence.Reset();
    m_ue58_converted_ui_consumer_fence_value = 0;

    if (reset_sources) {
        for (auto& source_slot : m_ue58_ui_source_slots) {
            source_slot.texture.reset();
            source_slot.conversion_references = 0;
        }
    }
}

D3D12Component::ShfSceneMode D3D12Component::classify_shf_scene_mode(
    const D3D12_RESOURCE_DESC& source_desc,
    const D3D12_RESOURCE_DESC& real_desc) const
{
    const auto source_width = (uint64_t)source_desc.Width;
    const auto source_height = (uint32_t)source_desc.Height;
    const auto real_width = (uint64_t)real_desc.Width;
    const auto real_height = (uint32_t)real_desc.Height;

    if (real_width > 0 && real_height > 0 && source_width == real_width * 2 && source_height == real_height) {
        return ShfSceneMode::Mono2D;
    }

    if (m_backbuffer_size[0] != 0 && m_backbuffer_size[1] != 0 &&
        source_width == m_backbuffer_size[0] && source_height == m_backbuffer_size[1]) {
        return ShfSceneMode::Stereo3D;
    }

    if (source_width > real_width * 2 || source_height > real_height) {
        return ShfSceneMode::Stereo3D;
    }

    return ShfSceneMode::Unknown;
}

void D3D12Component::log_shf_scene_mode_if_needed(
    ShfSceneMode mode,
    const D3D12_RESOURCE_DESC& source_desc,
    const D3D12_RESOURCE_DESC& real_desc,
    uint64_t frame_count,
    bool using_mono_expansion)
{
    if (!is_shf_current_game()) {
        return;
    }

    if (m_shf_scene_mode != mode) {
        SPDLOG_WARN(
            "[SHf][D3D12] Scene mode changed {} -> {} frame={} src=[{}x{} fmt={} flags=0x{:x}] real=[{}x{} fmt={} flags=0x{:x}] normal_dw={}x{} mono_expanded={}",
            shf_scene_mode_name(m_shf_scene_mode),
            shf_scene_mode_name(mode),
            frame_count,
            source_desc.Width,
            source_desc.Height,
            (uint32_t)source_desc.Format,
            (uint32_t)source_desc.Flags,
            real_desc.Width,
            real_desc.Height,
            (uint32_t)real_desc.Format,
            (uint32_t)real_desc.Flags,
            m_backbuffer_size[0],
            m_backbuffer_size[1],
            using_mono_expansion);
        m_shf_scene_mode = mode;
        return;
    }

    if (!shf_texture_diagnostics_enabled()) {
        return;
    }

    SPDLOG_INFO_EVERY_N_SEC(
        5,
        "[SHf][D3D12] Scene mode summary mode={} frame={} src=[{}x{} fmt={} flags=0x{:x}] real=[{}x{} fmt={} flags=0x{:x}] normal_dw={}x{} mono_expanded={}",
        shf_scene_mode_name(mode),
        frame_count,
        source_desc.Width,
        source_desc.Height,
        (uint32_t)source_desc.Format,
        (uint32_t)source_desc.Flags,
        real_desc.Width,
        real_desc.Height,
        (uint32_t)real_desc.Format,
        (uint32_t)real_desc.Flags,
        m_backbuffer_size[0],
        m_backbuffer_size[1],
        using_mono_expansion);
}

bool D3D12Component::shf_scene_consumers_retired(bool include_stable_copy_producers) {
    // on_frame owns scene submissions. Inspect prior submissions before recording
    // any new consumer; unlike wait_for_all_copies(), do not release XR images or
    // reset command lists. Keep the old resource AND its heaps on any failure.
    if (include_stable_copy_producers) {
        for (auto& commands : m_game_tex_commands) {
            if (!commands.references_retired()) { return false; }
        }
    }
    for (auto* commands : {&m_shf_mono_scene_commands, &m_game_tex.commands,
             &m_shf_mono_scene_tex.commands, &m_game_ui_tex.commands, &m_openvr.ui_tex.commands}) {
        if (!commands->references_retired()) { return false; }
    }
    for (auto& commands : m_generic_commands) {
        if (!commands.references_retired()) { return false; }
    }
    for (auto& slot : m_dibr_slots) {
        if (!slot.commands.references_retired()) { return false; }
    }
    for (auto& texture : m_2d_screen_tex) {
        if (!texture.commands.references_retired()) { return false; }
    }
    for (auto& texture : m_openvr.left_eye_tex) {
        if (!texture.commands.references_retired()) { return false; }
    }
    for (auto& texture : m_openvr.right_eye_tex) {
        if (!texture.commands.references_retired()) { return false; }
    }
    std::scoped_lock _{m_openxr.mtx};
    for (auto& [index, context] : m_openxr.contexts) {
        for (auto& texture : context.texture_contexts) {
            if (texture != nullptr && !texture->commands.references_retired()) { return false; }
        }
    }
    return true;
}

bool D3D12Component::mono_consumers_retired() {
    if (m_openxr.retained_ui_gpu_unproven()) { return false; }
    if (m_ue58_converted_ui_consumer_fence && m_ue58_converted_ui_consumer_fence_value != 0) {
        const auto completed = m_ue58_converted_ui_consumer_fence->GetCompletedValue();
        if (completed == UINT64_MAX || completed < m_ue58_converted_ui_consumer_fence_value) { return false; }
    }
    for (auto& slot : m_ue58_ui_source_slots) {
        if (!slot.texture.commands.references_retired()) { return false; }
    }
    for (auto& texture : m_ue58_converted_ui_tex) {
        if (!texture.commands.references_retired()) { return false; }
    }
    for (auto& texture : m_backbuffer_textures) {
        if (texture && !texture->commands.references_retired()) { return false; }
    }
    return shf_scene_consumers_retired(true) &&
        m_dune_hmd_mono_scene_commands.references_retired() &&
        m_dune_hmd_mono_scene_tex.commands.references_retired() &&
        m_halo_electra_quad_source_tex.commands.references_retired() &&
        m_backbuffer_copy.commands.references_retired() &&
        m_ue58_spectator_tex.commands.references_retired() &&
        m_scene_capture_tex.commands.references_retired() &&
        m_sw_zero_company_scene_source_tex.commands.references_retired() &&
        m_sw_zero_company_scene_snapshot_tex.commands.references_retired();
}

bool D3D12Component::ensure_shf_mono_scene_texture(ID3D12Device* device, const D3D12_RESOURCE_DESC& source_desc) {
    if (device == nullptr || m_backbuffer_size[0] == 0 || m_backbuffer_size[1] == 0) {
        return false;
    }

    auto mono_desc = source_desc;
    mono_desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    mono_desc.Alignment = 0;
    mono_desc.Width = m_backbuffer_size[0];
    mono_desc.Height = m_backbuffer_size[1];
    mono_desc.DepthOrArraySize = 1;
    mono_desc.MipLevels = 1;
    mono_desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    mono_desc.SampleDesc.Count = 1;
    mono_desc.SampleDesc.Quality = 0;
    mono_desc.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
    mono_desc.Flags |= D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
    mono_desc.Flags &= ~D3D12_RESOURCE_FLAG_DENY_SHADER_RESOURCE;

    const auto needs_create =
        m_shf_mono_scene_tex.texture.Get() == nullptr ||
        m_shf_mono_scene_width != mono_desc.Width ||
        m_shf_mono_scene_height != mono_desc.Height ||
        m_shf_mono_scene_format != mono_desc.Format;

    if (!needs_create) {
        return m_shf_mono_scene_tex.srv_heap != nullptr && m_shf_mono_scene_tex.rtv_heap != nullptr;
    }

    // The current frame's stable-copy producer does not reference the old mono
    // expansion. Including it here would defer forever while copying each frame.
    if (m_shf_mono_scene_tex.texture != nullptr && !shf_scene_consumers_retired(false)) {
        m_shf_scene_retirement_deferred = true;
        SPDLOG_WARNING_EVERY_N_SEC(2, "[SHf][D3D12] Deferring mono scene replacement until prior GPU consumers retire");
        return false;
    }

    D3D12_HEAP_PROPERTIES heap_props{};
    heap_props.Type = D3D12_HEAP_TYPE_DEFAULT;
    heap_props.CPUPageProperty = D3D12_CPU_PAGE_PROPERTY_UNKNOWN;
    heap_props.MemoryPoolPreference = D3D12_MEMORY_POOL_UNKNOWN;

    m_shf_mono_scene_tex.reset();

    ComPtr<ID3D12Resource> mono_tex{};
    if (FAILED(device->CreateCommittedResource(
            &heap_props,
            D3D12_HEAP_FLAG_NONE,
            &mono_desc,
            ENGINE_SRC_COLOR,
            nullptr,
            IID_PPV_ARGS(&mono_tex)))) {
        SPDLOG_ERROR_EVERY_N_SEC(
            1,
            "[SHf][D3D12] Failed to create mono cutscene expansion texture [{}x{} fmt={} flags=0x{:x}]",
            mono_desc.Width,
            mono_desc.Height,
            (uint32_t)mono_desc.Format,
            (uint32_t)mono_desc.Flags);
        return false;
    }

    mono_tex->SetName(L"SHf Mono Cutscene Expansion");

    if (!m_shf_mono_scene_tex.setup(device, mono_tex.Get(), DXGI_FORMAT_B8G8R8A8_UNORM, DXGI_FORMAT_B8G8R8A8_UNORM, L"SHf Mono Cutscene Expansion")) {
        spdlog::error("[SHf][D3D12] Failed to setup mono cutscene expansion texture.");
        m_shf_mono_scene_tex.reset();
        m_shf_mono_scene_width = 0;
        m_shf_mono_scene_height = 0;
        m_shf_mono_scene_format = DXGI_FORMAT_UNKNOWN;
        return false;
    }

    m_shf_mono_scene_width = mono_desc.Width;
    m_shf_mono_scene_height = mono_desc.Height;
    m_shf_mono_scene_format = mono_desc.Format;

    if (!m_shf_mono_scene_commands.ready()) {
        m_shf_mono_scene_commands.setup(L"SHf Mono Cutscene Expansion Commands");
    }

    SPDLOG_WARN(
        "[SHf][D3D12] Created mono cutscene expansion texture [{}x{}] from source [{}x{}]",
        mono_desc.Width,
        mono_desc.Height,
        source_desc.Width,
        source_desc.Height);

    return true;
}

d3d12::TextureContext* D3D12Component::render_shf_mono_scene_texture(ID3D12Device* device) {
    if (!SHF_AUTO_MONO_CINEMATIC ||
        m_game_batch == nullptr ||
        m_game_tex.texture.Get() == nullptr ||
        m_game_tex.srv_heap == nullptr ||
        m_game_tex.srv_heap->Heap() == nullptr) {
        return nullptr;
    }

    const auto source_desc = m_game_tex.texture->GetDesc();

    if (!ensure_shf_mono_scene_texture(device, source_desc) ||
        m_shf_mono_scene_tex.texture.Get() == nullptr ||
        m_shf_mono_scene_tex.rtv_heap == nullptr) {
        return nullptr;
    }

    auto& command_ctx = m_shf_mono_scene_commands;

    if (!command_ctx.ready()) {
        command_ctx.setup(L"SHf Mono Cutscene Expansion Commands");
    }

    if (!command_ctx.ready()) {
        return nullptr;
    }

    command_ctx.wait(INFINITE);

    const float clear_color[] = {0.0f, 0.0f, 0.0f, 0.0f};
    command_ctx.clear_rtv(m_shf_mono_scene_tex, clear_color, ENGINE_SRC_COLOR);

    const auto half_width = (LONG)(m_backbuffer_size[0] / 2);
    const auto full_width = (LONG)m_backbuffer_size[0];
    const auto full_height = (LONG)m_backbuffer_size[1];
    const auto source_half_width = (LONG)(source_desc.Width / 2);
    const auto source_height = (LONG)source_desc.Height;

    const RECT left_src{0, 0, source_half_width, source_height};
    const RECT right_src{source_half_width, 0, (LONG)source_desc.Width, source_height};

    auto fit_eye_rect = [&](LONG eye_left, LONG eye_right) {
        RECT dest{eye_left, 0, eye_right, full_height};
        const auto eye_width = (float)(eye_right - eye_left);
        const auto eye_height = (float)full_height;
        const auto source_aspect = source_half_width > 0 && source_height > 0 ? (float)source_half_width / (float)source_height : 1.0f;
        const auto eye_aspect = eye_height > 0.0f ? eye_width / eye_height : source_aspect;

        if (source_aspect > eye_aspect) {
            const auto fitted_height = (LONG)(eye_width / source_aspect);
            const auto y = (full_height - fitted_height) / 2;
            dest.top = y;
            dest.bottom = y + fitted_height;
        } else {
            const auto fitted_width = (LONG)(eye_height * source_aspect);
            const auto x = eye_left + ((LONG)eye_width - fitted_width) / 2;
            dest.left = x;
            dest.right = x + fitted_width;
        }

        return dest;
    };

    const auto left_dest = fit_eye_rect(0, half_width);
    const auto right_dest = fit_eye_rect(half_width, full_width);

    d3d12::render_srv_to_rtv(
        m_game_batch.get(),
        command_ctx.cmd_list.Get(),
        m_game_tex,
        m_shf_mono_scene_tex,
        left_src,
        left_dest,
        ENGINE_SRC_COLOR,
        ENGINE_SRC_COLOR);

    d3d12::render_srv_to_rtv(
        m_game_batch.get(),
        command_ctx.cmd_list.Get(),
        m_game_tex,
        m_shf_mono_scene_tex,
        right_src,
        right_dest,
        ENGINE_SRC_COLOR,
        ENGINE_SRC_COLOR);

    command_ctx.execute();

    if (shf_texture_diagnostics_enabled()) {
        SPDLOG_INFO_EVERY_N_SEC(
            2,
            "[SHf][D3D12] Expanded low-res cutscene source [{}x{}] into stereo-safe double-wide [{}x{}]",
            source_desc.Width,
            source_desc.Height,
            m_backbuffer_size[0],
            m_backbuffer_size[1]);
    }

    return &m_shf_mono_scene_tex;
}

bool D3D12Component::ensure_dibr_present_texture(
    d3d12::TextureContext& texture,
    ID3D12Device* device,
    const D3D12_RESOURCE_DESC& source_desc)
{
    const auto existing = texture.texture.Get();
    if (existing != nullptr) {
        const auto existing_desc = existing->GetDesc();
        if (existing_desc.Width == source_desc.Width && existing_desc.Height == source_desc.Height) {
            return true;
        }
    }

    texture.reset();

    D3D12_HEAP_PROPERTIES heap_props{};
    heap_props.Type = D3D12_HEAP_TYPE_DEFAULT;

    auto present_desc = source_desc;
    present_desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    present_desc.DepthOrArraySize = 1;
    present_desc.MipLevels = 1;
    present_desc.SampleDesc.Count = 1;
    present_desc.SampleDesc.Quality = 0;
    present_desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    present_desc.Flags |= D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
    present_desc.Flags &= ~D3D12_RESOURCE_FLAG_DENY_SHADER_RESOURCE;

    ComPtr<ID3D12Resource> present{};
    if (FAILED(device->CreateCommittedResource(
            &heap_props,
            D3D12_HEAP_FLAG_NONE,
            &present_desc,
            D3D12_RESOURCE_STATE_RENDER_TARGET,
            nullptr,
            IID_PPV_ARGS(&present)))) {
        SPDLOG_WARN("[DIBR] Could not create a compatible presentation texture");
        return false;
    }

    if (!texture.setup(
            device,
            present.Get(),
            DXGI_FORMAT_B8G8R8A8_UNORM,
            DXGI_FORMAT_B8G8R8A8_UNORM,
            L"DIBR Preview Presentation")) {
        SPDLOG_WARN("[DIBR] Could not create presentation texture views");
        texture.reset();
        return false;
    }

    return true;
}

bool D3D12Component::capture_dibr_ui_alpha_snapshot(
    ID3D12Device* device,
    d3d12::CommandContext& commands,
    ID3D12Resource* submitted_ui_texture)
{
    ZoneScopedN("DIBR/Capture UI alpha");
    if (device == nullptr || submitted_ui_texture == nullptr) {
        return false;
    }

    const auto source_desc = submitted_ui_texture->GetDesc();
    const auto valid_source =
        source_desc.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE2D &&
        source_desc.Width > 0 && source_desc.Width <= 32768 &&
        source_desc.Height > 0 && source_desc.Height <= 32768 &&
        source_desc.DepthOrArraySize == 1 &&
        source_desc.MipLevels == 1 &&
        source_desc.SampleDesc.Count == 1 &&
        (source_desc.Flags & D3D12_RESOURCE_FLAG_DENY_SHADER_RESOURCE) == 0 &&
        dibr_ui_alpha_format_supported(source_desc.Format);
    if (!valid_source) {
        SPDLOG_WARNING_EVERY_N_SEC(
            2,
            "[DIBR][UI edge guard] Skipping UI alpha capture for unsupported UI target {}x{} fmt={} samples={} array={} mips={} flags=0x{:X}",
            source_desc.Width,
            source_desc.Height,
            static_cast<uint32_t>(source_desc.Format),
            source_desc.SampleDesc.Count,
            source_desc.DepthOrArraySize,
            source_desc.MipLevels,
            static_cast<uint32_t>(source_desc.Flags));
        return false;
    }

    const auto snapshot_matches =
        m_dibr_ui_alpha_snapshot != nullptr &&
        m_dibr_ui_alpha_snapshot_width == source_desc.Width &&
        m_dibr_ui_alpha_snapshot_height == source_desc.Height &&
        m_dibr_ui_alpha_snapshot_format == source_desc.Format;
    if (!snapshot_matches) {
        if (m_dibr_ui_alpha_snapshot != nullptr) {
            m_dibr_retired_ui_alpha_snapshots.emplace_back(std::move(m_dibr_ui_alpha_snapshot));
        }
        m_dibr_ui_alpha_snapshot_width = 0;
        m_dibr_ui_alpha_snapshot_height = 0;
        m_dibr_ui_alpha_snapshot_format = DXGI_FORMAT_UNKNOWN;

        D3D12_HEAP_PROPERTIES heap_props{};
        heap_props.Type = D3D12_HEAP_TYPE_DEFAULT;

        auto snapshot_desc = source_desc;
        snapshot_desc.Flags &= ~(
            D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET |
            D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL |
            D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS |
            D3D12_RESOURCE_FLAG_DENY_SHADER_RESOURCE);
        snapshot_desc.Alignment = 0;

        ComPtr<ID3D12Resource> snapshot{};
        const auto result = device->CreateCommittedResource(
            &heap_props,
            D3D12_HEAP_FLAG_NONE,
            &snapshot_desc,
            D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
            nullptr,
            IID_PPV_ARGS(&snapshot));
        if (FAILED(result) || snapshot == nullptr) {
            SPDLOG_WARNING_EVERY_N_SEC(
                2,
                "[DIBR][UI edge guard] Could not allocate isolated UI alpha snapshot: 0x{:08X}",
                static_cast<uint32_t>(result));
            return false;
        }

        snapshot->SetName(L"DIBR Single View UI Alpha Snapshot");
        m_dibr_ui_alpha_snapshot = std::move(snapshot);
        m_dibr_ui_alpha_snapshot_width = source_desc.Width;
        m_dibr_ui_alpha_snapshot_height = source_desc.Height;
        m_dibr_ui_alpha_snapshot_format = source_desc.Format;
        SPDLOG_INFO(
            "[DIBR][UI edge guard] Created isolated UI alpha snapshot {}x{} format={}",
            m_dibr_ui_alpha_snapshot_width,
            m_dibr_ui_alpha_snapshot_height,
            static_cast<uint32_t>(m_dibr_ui_alpha_snapshot_format));
    }

    // This is recorded after the ordinary OpenXR UI copy, so the snapshot is
    // exact submitted UI alpha. The OpenXR texture returns to RENDER_TARGET;
    // only the DIBR-owned copy stays shader-readable for the later synthesis.
    commands.copy(
        submitted_ui_texture,
        m_dibr_ui_alpha_snapshot.Get(),
        D3D12_RESOURCE_STATE_RENDER_TARGET,
        D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    m_dibr_ui_alpha_captured_this_frame = true;
    return true;
}

bool D3D12Component::run_dibr_preview(
    VR* vr,
    ID3D12Device* device,
    ID3D12Resource* scene_color,
    D3D12_RESOURCE_STATES scene_color_state,
    ID3D12Resource* scene_depth,
    D3D12_RESOURCE_STATES scene_depth_state)
{
    ZoneScopedN("DIBR/Record synthesis");
    if (vr == nullptr || !vr->is_dibr_preview_active() || device == nullptr || scene_color == nullptr || m_game_batch == nullptr) {
        SPDLOG_INFO_EVERY_N_SEC(
            2,
            "[DIBR] Waiting for a usable scene path: vr={} active={} device={} color={} game_batch={}",
            vr != nullptr,
            vr != nullptr && vr->is_dibr_preview_active(),
            device != nullptr,
            scene_color != nullptr,
            m_game_batch != nullptr);
        return false;
    }

    DIBRFrameSlot* slot{};
    for (uint32_t offset = 0; offset < DIBR_FRAME_SLOT_COUNT; ++offset) {
        const auto index = (m_dibr_slot_cursor + offset) % DIBR_FRAME_SLOT_COUNT;
        auto& candidate = m_dibr_slots[index];

        if (!candidate.commands.ready() && !candidate.commands.setup(L"DIBR Preview Commands")) {
            continue;
        }

        if (candidate.commands.try_wait()) {
            slot = &candidate;
            m_dibr_slot_cursor = (index + 1) % DIBR_FRAME_SLOT_COUNT;
            break;
        }
    }

    if (slot == nullptr) {
        // A ring miss is rare and means the GPU is genuinely more than three
        // DIBR frames behind. Preserve the known-good path rather than
        // resetting an in-flight allocator or presenting a stale texture.
        slot = &m_dibr_slots[m_dibr_slot_cursor];
        SPDLOG_WARNING_EVERY_N_SEC(2, "[DIBR] All in-flight slots are busy; waiting for slot {}", m_dibr_slot_cursor);
        slot->commands.wait(INFINITE);
        if (!slot->commands.ready()) {
            SPDLOG_WARN("[DIBR] Could not reclaim the fallback command context");
            return false;
        }
        m_dibr_slot_cursor = (m_dibr_slot_cursor + 1) % DIBR_FRAME_SLOT_COUNT;
    }

    SPDLOG_INFO_ONCE("[DIBR] Using a {}-slot nonblocking command and resource ring", DIBR_FRAME_SLOT_COUNT);

    auto parameters = d3d12::DIBRPreview::Parameters{
        .disparity_pixels = vr->get_dibr_disparity_pixels(),
        .reversed_depth = vr->is_dibr_reversed_depth_enabled(),
        .reprojection_strength = vr->get_dibr_reprojection_strength(),
        .ui_footprint_reprojection = vr->is_dibr_ui_footprint_reprojection_enabled() &&
            m_dibr_ui_alpha_captured_this_frame && m_dibr_ui_alpha_snapshot != nullptr,
        .show_ui_footprint_reprojection_mask = vr->is_dibr_ui_footprint_reprojection_debug_mask_enabled() &&
            m_dibr_ui_alpha_captured_this_frame && m_dibr_ui_alpha_snapshot != nullptr,
        .ui_footprint_reprojection_strength = vr->get_dibr_ui_footprint_reprojection_strength(),
        .legacy_depth_curve = vr->get_dibr_legacy_depth_curve(),
        .legacy_near_depth_cap = vr->get_dibr_legacy_near_depth_cap(),
        .depth_edge_stabilization = vr->is_dibr_depth_edge_stabilization_enabled(),
        .depth_edge_threshold = vr->get_dibr_depth_edge_threshold(),
        .depth_edge_stabilization_strength = vr->get_dibr_depth_edge_stabilization_strength(),
        .spatial_repair = vr->is_dibr_spatial_repair_enabled(),
        .show_spatial_repair_mask = vr->is_dibr_spatial_repair_debug_mask_enabled(),
        .ui_edge_guard = vr->is_dibr_single_view_ui_edge_guard_enabled() &&
            m_dibr_ui_alpha_captured_this_frame && m_dibr_ui_alpha_snapshot != nullptr,
        .show_ui_edge_guard_mask = vr->is_dibr_single_view_ui_edge_guard_debug_mask_enabled() &&
            m_dibr_ui_alpha_captured_this_frame && m_dibr_ui_alpha_snapshot != nullptr,
    };

    if (parameters.spatial_repair) {
        SPDLOG_INFO_ONCE("[DIBR] Current-frame depth-aware spatial repair enabled; no temporal history is retained");
        if (parameters.show_spatial_repair_mask) {
            SPDLOG_INFO_ONCE("[DIBR] Spatial repair diagnostic overlay enabled (red=repaired, amber=rejected)");
        }
    }

    if (parameters.ui_footprint_reprojection) {
        SPDLOG_INFO_ONCE(
            "[DIBR][UI footprint reprojection] Active; submitted UI footprint uses separate true-reprojection strength={:.3f}",
            parameters.ui_footprint_reprojection_strength);
        if (parameters.show_ui_footprint_reprojection_mask) {
            SPDLOG_INFO_ONCE("[DIBR][UI footprint reprojection] Diagnostic mask enabled (green = softened visible UI edge band)");
        }
    }

    if (parameters.ui_edge_guard) {
        SPDLOG_INFO_ONCE(
            "[DIBR][UI edge guard] Active for DIBR Single View only; a 2-pixel submitted-UI alpha transition band is stabilized against the left scene");
        if (parameters.show_ui_edge_guard_mask) {
            SPDLOG_INFO_ONCE("[DIBR][UI edge guard] Diagnostic mask enabled (cyan = UI alpha transition band)");
        }
    }

    // DIBR's first safety phase preserves the engine's two views, but its
    // synthesized right eye can still use the exact runtime projection pair.
    // Do not enable it unless every input is finite; the legacy shift remains
    // the fallback for unusual runtimes and titles.
    const auto runtime = vr->get_runtime();
    if (runtime != nullptr && runtime->is_openxr()) {
        const auto projection_left = vr->get_projection_matrix(VRRuntime::Eye::LEFT);
        const auto projection_right = vr->get_projection_matrix(VRRuntime::Eye::RIGHT);
        const auto offset_left = glm::vec3{vr->get_eye_offset(VRRuntime::Eye::LEFT)};
        const auto offset_right = glm::vec3{vr->get_eye_offset(VRRuntime::Eye::RIGHT)};
        const auto world_to_meters = vr->get_world_to_meters();
        const auto ipd_ue = glm::length(offset_right - offset_left) * world_to_meters;

        const auto matrix_is_finite = [](const Matrix4x4f& matrix) {
            for (uint32_t column = 0; column < 4; ++column) {
                for (uint32_t row = 0; row < 4; ++row) {
                    if (!std::isfinite(matrix[column][row])) {
                        return false;
                    }
                }
            }

            return true;
        };

        if (std::isfinite(world_to_meters) && world_to_meters > 0.0f && world_to_meters <= 100000.0f &&
            std::isfinite(ipd_ue) && ipd_ue > 0.0001f && ipd_ue < 10000.0f &&
            matrix_is_finite(projection_left) && matrix_is_finite(projection_right)) {
            // World points shift opposite the camera translation in the target
            // view. GLM memory layout matches HLSL's default column-major
            // float4x4, so the matrix can be copied directly to the CBV.
            const auto source_to_right = projection_right *
                glm::translate(Matrix4x4f{1.0f}, glm::vec3{-ipd_ue, 0.0f, 0.0f}) *
                glm::inverse(projection_left);

            if (matrix_is_finite(source_to_right)) {
                std::memcpy(parameters.source_to_right.data(), &source_to_right[0][0], sizeof(source_to_right));
                parameters.use_true_reprojection = true;
                SPDLOG_INFO_ONCE(
                    "[DIBR] Using true left-to-right projection reprojection (IPD={:.4f} UE units)",
                    ipd_ue);
            }
        }
    }

    if (!slot->preview.synthesize(
            device,
            slot->commands.cmd_list.Get(),
            scene_color,
            scene_color_state,
            scene_depth,
            scene_depth_state,
            parameters.ui_edge_guard ? m_dibr_ui_alpha_snapshot.Get() : nullptr,
            parameters)) {
        return false;
    }

    const auto output = slot->preview.output().texture.Get();
    if (output == nullptr || !ensure_dibr_present_texture(slot->present_tex, device, output->GetDesc())) {
        SPDLOG_INFO_EVERY_N_SEC(2, "[DIBR] Synthesis completed but the packed presentation texture is unavailable");
        return false;
    }

    const auto output_desc = output->GetDesc();
    const auto present_desc = slot->present_tex.texture->GetDesc();
    if (output_desc.Width != present_desc.Width || output_desc.Height != present_desc.Height ||
        output_desc.Format != present_desc.Format) {
        SPDLOG_WARN(
            "[DIBR] Packed output [{}x{} fmt={}] cannot be copied directly into presentation [{}x{} fmt={}]; normal scene path retained",
            output_desc.Width,
            output_desc.Height,
            static_cast<uint32_t>(output_desc.Format),
            present_desc.Width,
            present_desc.Height,
            static_cast<uint32_t>(present_desc.Format));
        return false;
    }

    // Do not route a synthesized B8 scene through SpriteBatch. Subnautica 2's
    // scene alpha is not presentation alpha, and that conversion can produce
    // an opaque white frame. The DIBR output and presentation texture share a
    // typed format, so an exact copy preserves the scene bits.
    D3D12_RESOURCE_BARRIER copy_barriers[2]{};
    for (auto& barrier : copy_barriers) {
        barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    }
    copy_barriers[0].Transition.pResource = output;
    copy_barriers[0].Transition.StateBefore = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
    copy_barriers[0].Transition.StateAfter = D3D12_RESOURCE_STATE_COPY_SOURCE;
    copy_barriers[1].Transition.pResource = slot->present_tex.texture.Get();
    copy_barriers[1].Transition.StateBefore = D3D12_RESOURCE_STATE_RENDER_TARGET;
    copy_barriers[1].Transition.StateAfter = D3D12_RESOURCE_STATE_COPY_DEST;
    slot->commands.cmd_list->ResourceBarrier(static_cast<UINT>(std::size(copy_barriers)), copy_barriers);

    slot->commands.cmd_list->CopyResource(slot->present_tex.texture.Get(), output);

    copy_barriers[0].Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_SOURCE;
    copy_barriers[0].Transition.StateAfter = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
    copy_barriers[1].Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_DEST;
    copy_barriers[1].Transition.StateAfter = D3D12_RESOURCE_STATE_RENDER_TARGET;
    slot->commands.cmd_list->ResourceBarrier(static_cast<UINT>(std::size(copy_barriers)), copy_barriers);

    // DIBR records directly into this context rather than through one of its
    // copy helpers, so mark it for submission explicitly.
    slot->commands.has_commands = true;
    slot->commands.execute();
    m_dibr_active_present_tex = &slot->present_tex;
    return true;
}

D3D12Component::DIBRSingleViewReadiness D3D12Component::get_dibr_single_view_readiness() const {
    const auto generation_before = m_dibr_single_view_generation.load(std::memory_order_acquire);
    const auto snapshot = DIBRSingleViewReadiness{
        .generation = generation_before,
        .consecutive_ready_frames = m_dibr_single_view_ready_frames.load(std::memory_order_acquire),
        .source_width = m_dibr_single_view_source_width.load(std::memory_order_acquire),
        .source_height = m_dibr_single_view_source_height.load(std::memory_order_acquire),
        .preview_ready = m_dibr_single_view_preview_ready.load(std::memory_order_acquire),
    };

    // Resource resets can happen on the D3D thread while the renderer hook is
    // reading this snapshot. Reject a mixed-generation read instead of using a
    // depth/color pair that may already have been released.
    if (m_dibr_single_view_generation.load(std::memory_order_acquire) != generation_before) {
        return DIBRSingleViewReadiness{};
    }

    return snapshot;
}

void D3D12Component::note_dibr_single_view_preview_result(bool success, const D3D12_RESOURCE_DESC* source_desc) {
    if (!success || source_desc == nullptr || source_desc->Width == 0 || source_desc->Height == 0) {
        m_dibr_single_view_preview_ready.store(false, std::memory_order_release);
        return;
    }

    const auto width = static_cast<uint32_t>(std::min<uint64_t>(source_desc->Width, std::numeric_limits<uint32_t>::max()));
    const auto height = source_desc->Height;
    // A DIBR resource generation is about output geometry, not the exact DXGI
    // alias used by this frame. UE5.7 can alternate compatible typeless/typed
    // scene-color aliases without changing the image layout; preview success
    // still validates the actual resource before single-view is considered.
    const auto signature =
        (static_cast<uint64_t>(width) << 32) |
        static_cast<uint64_t>(height);
    const auto previous_signature = m_dibr_single_view_source_signature.exchange(signature, std::memory_order_acq_rel);

    if (previous_signature != 0 && previous_signature != signature) {
        m_dibr_single_view_generation.fetch_add(1, std::memory_order_acq_rel);
        m_dibr_single_view_ready_frames.store(0, std::memory_order_release);
    }

    m_dibr_single_view_source_width.store(width, std::memory_order_release);
    m_dibr_single_view_source_height.store(height, std::memory_order_release);
    m_dibr_single_view_preview_ready.store(true, std::memory_order_release);

    auto ready_frames = m_dibr_single_view_ready_frames.load(std::memory_order_relaxed);
    while (ready_frames != std::numeric_limits<uint32_t>::max() &&
        !m_dibr_single_view_ready_frames.compare_exchange_weak(
            ready_frames,
            ready_frames + 1,
            std::memory_order_release,
            std::memory_order_relaxed))
    {
    }
}

void D3D12Component::reset_dibr_preview() {
    if (auto& hook = g_framework->get_d3d12_hook(); hook != nullptr) {
        hook->set_depth_stencil_observer(nullptr);
    }

    // Keep each slot's producer resources alive until its last dispatch has
    // completed before returning to an untouched rendering path.
    for (auto& slot : m_dibr_slots) {
        slot.commands.wait(INFINITE);
        slot.commands.reset();
        slot.present_tex.reset();
        slot.preview.reset();
    }
    m_dibr_depth_capture.reset();
    m_dibr_slot_cursor = 0;
    m_dibr_active_present_tex = nullptr;
    m_dibr_ui_alpha_snapshot.Reset();
    m_dibr_retired_ui_alpha_snapshots.clear();
    m_dibr_ui_alpha_snapshot_width = 0;
    m_dibr_ui_alpha_snapshot_height = 0;
    m_dibr_ui_alpha_snapshot_format = DXGI_FORMAT_UNKNOWN;
    m_dibr_ui_alpha_captured_this_frame = false;
    m_dibr_single_view_source_signature.store(0, std::memory_order_release);
    m_dibr_single_view_ready_frames.store(0, std::memory_order_release);
    m_dibr_single_view_source_width.store(0, std::memory_order_release);
    m_dibr_single_view_source_height.store(0, std::memory_order_release);
    m_dibr_single_view_preview_ready.store(false, std::memory_order_release);
    m_dibr_single_view_generation.fetch_add(1, std::memory_order_acq_rel);
    m_dibr_was_active = false;
}

bool D3D12Component::ensure_dune_hmd_mono_scene_texture(ID3D12Device* device, const D3D12_RESOURCE_DESC& source_desc) {
    auto vr = VR::get();

    if (device == nullptr || vr == nullptr || vr->get_hmd_width() == 0 || vr->get_hmd_height() == 0) {
        return false;
    }

    const auto width_multiplier = vr->is_using_afr() ? 1u : 2u;
    const auto target_width = (uint64_t)vr->get_hmd_width() * width_multiplier;
    const auto target_height = vr->get_hmd_height();

    auto mono_desc = source_desc;
    mono_desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    mono_desc.Alignment = 0;
    mono_desc.Width = target_width;
    mono_desc.Height = target_height;
    mono_desc.DepthOrArraySize = 1;
    mono_desc.MipLevels = 1;
    mono_desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    mono_desc.SampleDesc.Count = 1;
    mono_desc.SampleDesc.Quality = 0;
    mono_desc.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
    mono_desc.Flags |= D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
    mono_desc.Flags &= ~D3D12_RESOURCE_FLAG_DENY_SHADER_RESOURCE;

    const auto needs_create =
        m_dune_hmd_mono_scene_tex.texture.Get() == nullptr ||
        m_dune_hmd_mono_scene_width != mono_desc.Width ||
        m_dune_hmd_mono_scene_height != mono_desc.Height ||
        m_dune_hmd_mono_scene_format != mono_desc.Format;

    if (!needs_create) {
        return m_dune_hmd_mono_scene_tex.srv_heap != nullptr && m_dune_hmd_mono_scene_tex.rtv_heap != nullptr;
    }
    if (vr->get_runtime()->is_openvr() && m_dune_hmd_mono_scene_tex.texture) {
        // The OpenVR eye copies can still be reading the previous expansion.
        m_force_reset = true;
        return false;
    }

    D3D12_HEAP_PROPERTIES heap_props{};
    heap_props.Type = D3D12_HEAP_TYPE_DEFAULT;
    heap_props.CPUPageProperty = D3D12_CPU_PAGE_PROPERTY_UNKNOWN;
    heap_props.MemoryPoolPreference = D3D12_MEMORY_POOL_UNKNOWN;

    m_dune_hmd_mono_scene_tex.reset();

    ComPtr<ID3D12Resource> mono_tex{};
    if (FAILED(device->CreateCommittedResource(
            &heap_props,
            D3D12_HEAP_FLAG_NONE,
            &mono_desc,
            ENGINE_SRC_COLOR,
            nullptr,
            IID_PPV_ARGS(&mono_tex)))) {
        SPDLOG_ERROR_EVERY_N_SEC(
            1,
            "[Dune][D3D12] Failed to create HMD mono scene texture [{}x{} fmt={} flags=0x{:x}]",
            mono_desc.Width,
            mono_desc.Height,
            (uint32_t)mono_desc.Format,
            (uint32_t)mono_desc.Flags);
        return false;
    }

    mono_tex->SetName(L"Dune HMD Mono Scene");

    if (!m_dune_hmd_mono_scene_tex.setup(device, mono_tex.Get(), DXGI_FORMAT_B8G8R8A8_UNORM, DXGI_FORMAT_B8G8R8A8_UNORM, L"Dune HMD Mono Scene")) {
        spdlog::error("[Dune][D3D12] Failed to setup HMD mono scene texture.");
        m_dune_hmd_mono_scene_tex.reset();
        m_dune_hmd_mono_scene_width = 0;
        m_dune_hmd_mono_scene_height = 0;
        m_dune_hmd_mono_scene_format = DXGI_FORMAT_UNKNOWN;
        return false;
    }

    m_dune_hmd_mono_scene_width = mono_desc.Width;
    m_dune_hmd_mono_scene_height = mono_desc.Height;
    m_dune_hmd_mono_scene_format = mono_desc.Format;

    if (!m_dune_hmd_mono_scene_commands.ready()) {
        m_dune_hmd_mono_scene_commands.setup(L"Dune HMD Mono Scene Commands");
    }

    SPDLOG_WARN(
        "[Dune][D3D12] Created HMD mono scene texture [{}x{}] from desktop source [{}x{}] afr={}",
        mono_desc.Width,
        mono_desc.Height,
        source_desc.Width,
        source_desc.Height,
        vr->is_using_afr());

    return true;
}

d3d12::TextureContext* D3D12Component::render_dune_hmd_mono_scene_texture(
    ID3D12Device* device,
    D3D12_RESOURCE_STATES source_state, bool packed_source)
{
    ZoneScopedN("Mono/Render scene texture");
    if (!is_dune_awakening_current_game() ||
        m_game_batch == nullptr ||
        m_game_tex.texture.Get() == nullptr ||
        m_game_tex.srv_heap == nullptr ||
        m_game_tex.srv_heap->Heap() == nullptr) {
        return nullptr;
    }

    auto vr = VR::get();
    const auto source_desc = m_game_tex.texture->GetDesc();

    const bool openvr = vr && vr->get_runtime()->is_openvr();
    if (openvr && (!uevr::openvr_resources::single_color_image(source_desc) ||
        (source_desc.Flags & D3D12_RESOURCE_FLAG_DENY_SHADER_RESOURCE) ||
        (!uevr::openvr_resources::bgra8(source_desc.Format) &&
         !uevr::openvr_resources::convertible_slate_color(source_desc.Format)) ||
        !m_openvr.verified_queue || !m_dune_hmd_mono_scene_commands.references_retired())) { return nullptr; }
    if (vr == nullptr ||
        !ensure_dune_hmd_mono_scene_texture(device, source_desc) ||
        m_dune_hmd_mono_scene_tex.texture.Get() == nullptr ||
        m_dune_hmd_mono_scene_tex.rtv_heap == nullptr) {
        return nullptr;
    }

    auto& command_ctx = m_dune_hmd_mono_scene_commands;

    if (!command_ctx.ready()) {
        command_ctx.setup(L"Dune HMD Mono Scene Commands");
    }

    if (!command_ctx.ready()) {
        return nullptr;
    }

    if (openvr) {
        if (!command_ctx.try_wait() || !command_ctx.fence || command_ctx.fence->GetCompletedValue() == UINT64_MAX) {
            return nullptr;
        }
        m_openvr_dune_expand_source = m_game_tex.texture;
        m_openvr_dune_expand_srv = m_game_tex.srv_heap->Heap();
    } else {
        command_ctx.wait(INFINITE);
    }

    const auto transition_source = source_state != ENGINE_SRC_COLOR;
    D3D12_RESOURCE_BARRIER source_to_srv{};
    if (transition_source) {
        source_to_srv.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        source_to_srv.Flags = D3D12_RESOURCE_BARRIER_FLAG_NONE;
        source_to_srv.Transition.pResource = m_game_tex.texture.Get();
        source_to_srv.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
        source_to_srv.Transition.StateBefore = source_state;
        source_to_srv.Transition.StateAfter = ENGINE_SRC_COLOR;
        command_ctx.cmd_list->ResourceBarrier(1, &source_to_srv);
    }

    const float clear_color[] = {0.0f, 0.0f, 0.0f, 0.0f};
    command_ctx.clear_rtv(m_dune_hmd_mono_scene_tex, clear_color, ENGINE_SRC_COLOR);

    const auto target_desc = m_dune_hmd_mono_scene_tex.texture->GetDesc();
    const auto target_width = (LONG)target_desc.Width;
    const auto target_height = (LONG)target_desc.Height;
    const RECT source_rect{0, 0,
        (LONG)(openvr && packed_source && vr->is_using_afr() ? source_desc.Width / 2 : source_desc.Width),
        (LONG)source_desc.Height};

    if (vr->is_using_afr() || (openvr && packed_source)) {
        const RECT dest_rect{0, 0, target_width, target_height};
        d3d12::render_srv_to_rtv(
            m_game_batch.get(),
            command_ctx.cmd_list.Get(),
            m_game_tex,
            m_dune_hmd_mono_scene_tex,
            source_rect,
            dest_rect,
            ENGINE_SRC_COLOR,
            ENGINE_SRC_COLOR);
    } else {
        const auto half_width = target_width / 2;
        const RECT left_dest{0, 0, half_width, target_height};
        const RECT right_dest{half_width, 0, target_width, target_height};

        d3d12::render_srv_to_rtv(
            m_game_batch.get(),
            command_ctx.cmd_list.Get(),
            m_game_tex,
            m_dune_hmd_mono_scene_tex,
            source_rect,
            left_dest,
            ENGINE_SRC_COLOR,
            ENGINE_SRC_COLOR);

        d3d12::render_srv_to_rtv(
            m_game_batch.get(),
            command_ctx.cmd_list.Get(),
            m_game_tex,
            m_dune_hmd_mono_scene_tex,
            source_rect,
            right_dest,
            ENGINE_SRC_COLOR,
            ENGINE_SRC_COLOR);
    }

    if (transition_source) {
        source_to_srv.Transition.StateBefore = ENGINE_SRC_COLOR;
        source_to_srv.Transition.StateAfter = source_state;
        command_ctx.cmd_list->ResourceBarrier(1, &source_to_srv);
    }

    command_ctx.execute(openvr ? m_openvr.verified_queue.Get() : nullptr);

    if (openvr && (command_ctx.poisoned || !command_ctx.waiting_for_fence)) { return nullptr; }
    SPDLOG_INFO_EVERY_N_SEC(
        2,
        "[Dune][D3D12] Expanded desktop scene [{}x{}] into HMD mono scene [{}x{}] afr={} source_state=0x{:x}",
        source_desc.Width,
        source_desc.Height,
        target_desc.Width,
        target_desc.Height,
        vr->is_using_afr(),
        (uint32_t)source_state);

    return &m_dune_hmd_mono_scene_tex;
}

D3D12Component::DepthCandidateDecision D3D12Component::evaluate_depth_candidate(
    VR* vr,
    const D3D12_RESOURCE_DESC& desc)
{
    if (!is_depth_target_stability_guard_active(vr)) {
        return DepthCandidateDecision::Use;
    }

    const auto width = (uint32_t)desc.Width;
    const auto height = desc.Height;

    if (const auto reason = get_invalid_depth_candidate_reason(desc); !reason.empty()) {
        clear_depth_target_stability_candidates(false);
        SPDLOG_INFO_EVERY_N_SEC(
            2,
            "[OPENXR_DEPTH_STABILITY] Ignoring invalid SceneDepthZ {}x{} format={} flags=0x{:x}: {}",
            width,
            height,
            (uint32_t)desc.Format,
            (uint32_t)desc.Flags,
            reason);
        return DepthCandidateDecision::Reject;
    }

    if (!is_depth_aspect_compatible(vr, width, height)) {
        clear_depth_target_stability_candidates(false);
        SPDLOG_INFO_EVERY_N_SEC(
            2,
            "[OPENXR_DEPTH_STABILITY] Ignoring auxiliary SceneDepthZ {}x{}; expected per-eye aspect near {}x{}",
            width,
            height,
            vr->get_hmd_width(),
            vr->get_hmd_height());
        return DepthCandidateDecision::Reject;
    }

    const auto [active_width, active_height] = get_openxr_depth_extent(vr);
    const bool active_extent_matches = active_width == width && active_height == height;

    if (m_openxr.has_stable_depth_desc && depth_candidate_descriptors_match(m_openxr.stable_depth_desc, desc))
    {
        clear_depth_target_stability_candidates(false);
        return active_extent_matches && !m_openxr.made_depth_with_null_defaults
            ? DepthCandidateDecision::Use
            : DepthCandidateDecision::ResizeReady;
    }

    const auto now = std::chrono::steady_clock::now();
    if (!m_has_pending_depth_desc || !depth_candidate_descriptors_match(m_pending_depth_desc, desc)) {
        m_pending_depth_desc = desc;
        m_has_pending_depth_desc = true;
        m_pending_depth_frames = 1;
        m_pending_depth_since = now;
        SPDLOG_INFO(
            "[OPENXR_DEPTH_STABILITY] Observing compatible SceneDepthZ {}x{} format={} before acceptance",
            width,
            height,
            (uint32_t)desc.Format);
        return DepthCandidateDecision::Defer;
    }

    ++m_pending_depth_frames;
    constexpr uint32_t MIN_STABLE_FRAMES = 12;
    constexpr auto MIN_STABLE_TIME = std::chrono::milliseconds{500};
    if (m_pending_depth_frames < MIN_STABLE_FRAMES || now - m_pending_depth_since < MIN_STABLE_TIME) {
        return DepthCandidateDecision::Defer;
    }

    const bool descriptor_changed =
        m_openxr.has_stable_depth_desc && !depth_candidate_descriptors_match(m_openxr.stable_depth_desc, desc);
    m_openxr.stable_depth_desc = desc;
    m_openxr.has_stable_depth_desc = true;
    clear_depth_target_stability_candidates(false);
    SPDLOG_INFO(
        "[OPENXR_DEPTH_STABILITY] Accepted stable SceneDepthZ {}x{} format={} after bounded confirmation",
        width,
        height,
        (uint32_t)desc.Format);

    return descriptor_changed || !active_extent_matches || m_openxr.made_depth_with_null_defaults
        ? DepthCandidateDecision::ResizeReady
        : DepthCandidateDecision::Use;
}

void D3D12Component::clear_depth_target_stability_candidates(bool clear_stable) {
    m_pending_depth_desc = {};
    m_has_pending_depth_desc = false;
    m_pending_depth_frames = 0;
    m_pending_depth_since = {};

    if (clear_stable) {
        m_openxr.stable_depth_desc = {};
        m_openxr.has_stable_depth_desc = false;
    }
}

void D3D12Component::sync_depth_target_stability_guard_state(VR* vr) {
    const bool active = is_depth_target_stability_guard_active(vr);
    if (active == m_depth_target_stability_guard_was_active) {
        return;
    }

    m_depth_target_stability_guard_was_active = active;
    clear_depth_target_stability_candidates(true);
    SPDLOG_INFO(
        "[OPENXR_DEPTH_STABILITY] Guard {}; candidate history cleared",
        active ? "enabled" : "disabled");
}

bool D3D12Component::copy_dune_mono_menu_ui(VR* vr) {
    ZoneScopedN("Mono/Copy world-off menu");
    const auto xr = vr->get_openxr_runtime();
    auto* manager = vr->get_fake_stereo_hook()->get_render_target_manager();
    auto* ui = manager->get_ui_target();
    auto& hook = g_framework->get_d3d12_hook();
    if (!hook || !ui || ui == manager->get_render_target()) { return false; }
    auto* device = hook->get_device();
    ComPtr<ID3D12Resource> source = static_cast<ID3D12Resource*>(ui->get_native_resource());
    ComPtr<ID3D12Device> source_device;
    if (!source || !device || m_openxr.binding.device != device || m_openxr.binding.queue != hook->get_command_queue() ||
        FAILED(source->GetDevice(IID_PPV_ARGS(&source_device))) || source_device.Get() != device ||
        FAILED(device->GetDeviceRemovedReason())) { return false; }
    const auto desc = source->GetDesc();
    const auto ui_index = static_cast<uint32_t>(runtimes::OpenXR::SwapchainIndex::UI);
    const auto image = xr->swapchains.find(ui_index);
    const auto context = m_openxr.contexts.find(ui_index);
    if (image == xr->swapchains.end() || context == m_openxr.contexts.end() || context->second.textures.empty() ||
        !context->second.textures.front().texture) { return false; }
    const auto destination = context->second.textures.front().texture->GetDesc();
    if (desc.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D || !uevr::mono::dx12::bgra8(desc.Format) ||
        !uevr::mono::dx12::bgra8(destination.Format) || desc.SampleDesc.Quality != 0 ||
        !(desc.Flags & D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET) || (desc.Flags & D3D12_RESOURCE_FLAG_DENY_SHADER_RESOURCE) ||
        !uevr::dune_menu::ui_extent(desc.Width, desc.Height, desc.DepthOrArraySize, desc.MipLevels,
            desc.SampleDesc.Count, destination.Width, destination.Height)) {
        const std::array<uint64_t, 3> key{reinterpret_cast<uintptr_t>(source.Get()), desc.Width,
            (static_cast<uint64_t>(desc.Height) << 32) | static_cast<uint32_t>(desc.Format)};
        if ((desc.Width != destination.Width || desc.Height != destination.Height) && m_dune_mono_ui_resize_key != key) {
            m_dune_mono_ui_resize_key = key;
            vr->get_fake_stereo_hook()->set_should_recreate_textures(true);
        }
        return false;
    }
    m_dune_mono_ui_resize_key = {};
    if (m_game_ui_tex.texture.Get() != source.Get()) {
        if (!mono_consumers_retired()) { return false; }
        if (!m_game_ui_tex.setup(device, source.Get(), DXGI_FORMAT_B8G8R8A8_UNORM,
            DXGI_FORMAT_B8G8R8A8_UNORM, L"Dune Mono Menu UI")) {
            m_game_ui_tex.reset();
            return false;
        }
    }
    if (!m_game_ui_tex.rtv_heap || !m_game_ui_tex.rtv_heap->Heap() ||
        !m_game_ui_tex.srv_heap || !m_game_ui_tex.srv_heap->Heap() || !m_backbuffer_batch) { return false; }
    const auto invert = vr->get_overlay_component().get_ui_invert_alpha();
    if (invert > 0.0f && !m_ui_batch_alpha_invert) { return false; }
    utility::pacing::ScopedEvent ui_timing{utility::pacing::Stage::ui_copy};
    bool recorded{};
    const bool copied = m_openxr.copy(ui_index, nullptr,
        [&](d3d12::CommandContext& commands, ID3D12Resource* destination) {
            recorded = uevr::dune_menu::dx12::copy_ui(commands.cmd_list.Get(), device, source.Get(), destination,
                ENGINE_SRC_COLOR, D3D12_RESOURCE_STATE_RENDER_TARGET, [&] {
                    if (invert > 0.0f) {
                        d3d12::render_srv_to_rtv(m_ui_batch_alpha_invert.get(), commands.cmd_list.Get(), m_game_ui_tex,
                            m_game_ui_tex, ENGINE_SRC_COLOR, ENGINE_SRC_COLOR, std::array<float, 4>{1.0f, 1.0f, 1.0f, invert},
                            DirectX::XMFLOAT4{1.0f, 1.0f, 1.0f, invert});
                    }
                    draw_spectator_view(commands.cmd_list.Get(), true, &m_game_ui_tex, ENGINE_SRC_COLOR,
                        true, true, &m_game_ui_tex, true);
                });
            commands.has_commands |= recorded;
        },
        [&](d3d12::CommandContext& commands) {
            if (!recorded) { return; }
            const float clear[] = {0.0f, 0.0f, 0.0f, invert};
            commands.clear_rtv(m_game_ui_tex, clear, ENGINE_SRC_COLOR);
        }, ENGINE_SRC_COLOR, nullptr, std::nullopt, source.Get());
    return copied && recorded;
}

void D3D12Component::submit_dune_mono_ui_only(VR* vr, const uevr::dune_menu::Observation& owner) {
    const auto xr = vr->get_openxr_runtime();
    const auto frame = xr->begin_dune_mono_ui_frame(owner);
    if (!frame) {
        vr->set_mono_status("Waiting: Dune UI-only menu frame/session is not ready");
        xr->end_mono_transition_frame();
        return;
    }
    std::array<const XrCompositionLayerBaseHeader*, 2> layers{};
    size_t layer_count{};
    ComPtr<ID3D12CommandQueue> frame_queue = m_openxr.binding.queue;
    utility::ScopeGuard finish{[&]() noexcept {
        // The normal Mono post-present path remains blocked (no world image).
        // Retire SpriteBatch pages here instead; do not leak them per UI frame.
        try { if (m_graphics_memory && frame_queue) { m_graphics_memory->Commit(frame_queue.Get()); } }
        catch (...) { layer_count = 0; xr->wants_reinitialize = true; }
        try { vr->m_submitted = xr->end_dune_mono_ui_frame(*frame, {layers.data(), layer_count}) == XR_SUCCESS; }
        catch (...) { vr->m_submitted = false; xr->wants_reinitialize = true; }
    }};
    vr->get_overlay_component().set_ui_composition_status(
        (vr->get_overlay_component().get_ui_composition_request() & 1)
            ? uevr::ui_composition::Status::unsupported : uevr::ui_composition::Status::off);
    const bool copied = copy_dune_mono_menu_ui(vr);
    auto& overlay = vr->get_overlay_component().get_openxr();
    if (copied) {
        if (const auto layer = overlay.generate_slate_layer(runtimes::OpenXR::SwapchainIndex::UI, XR_EYE_VISIBILITY_BOTH)) {
            layers[layer_count++] = &layer->get();
        }
    }
    auto& hook = g_framework->get_d3d12_hook();
    if (!hook) { return; }
    auto* device = hook->get_device();
    ComPtr<ID3D12Resource> framework = g_framework->get_rendertarget_d3d12();
    if (framework && g_framework->is_drawing_anything()) {
        const auto index = static_cast<uint32_t>(runtimes::OpenXR::SwapchainIndex::FRAMEWORK_UI);
        const auto ctx = m_openxr.contexts.find(index);
        const auto fw = framework->GetDesc();
        ComPtr<ID3D12Device> fw_device;
        if (ctx != m_openxr.contexts.end() && !ctx->second.textures.empty() && ctx->second.textures.front().texture &&
            SUCCEEDED(framework->GetDevice(IID_PPV_ARGS(&fw_device))) && fw_device.Get() == device) {
            const auto dst = ctx->second.textures.front().texture->GetDesc();
            const bool same_format = fw.Format == dst.Format ||
                (uevr::mono::dx12::bgra8(fw.Format) && uevr::mono::dx12::bgra8(dst.Format));
            if (fw.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE2D && dst.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE2D &&
                dst.DepthOrArraySize == 1 && dst.MipLevels == 1 && dst.SampleDesc.Count == 1 && dst.SampleDesc.Quality == 0 && same_format &&
                fw.SampleDesc.Quality == 0 && uevr::dune_menu::ui_extent(fw.Width, fw.Height, fw.DepthOrArraySize,
                    fw.MipLevels, fw.SampleDesc.Count, dst.Width, dst.Height) &&
                m_openxr.copy(index, framework.Get(), std::nullopt, std::nullopt,
                    D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, nullptr, std::nullopt, framework.Get())) {
                if (const auto layer = overlay.generate_framework_ui_quad()) {
                    layers[layer_count++] = reinterpret_cast<const XrCompositionLayerBaseHeader*>(&layer->get());
                }
            }
        }
    }
}

bool D3D12Component::uses_swgr_openvr_slate(const VR* vr) {
    const auto* runtime = vr->get_runtime();
    return runtime != nullptr && runtime->loaded && runtime->is_openvr() &&
        uevr::swgr::openvr_ui::Scope{
            g_framework->is_dx12() && sdk::galactic_racer::current_game(), true,
            vr->is_using_native_stereo(), vr->is_using_2d_screen(),
            vr->is_splitscreen_compatibility_enabled(), vr->is_stereo_emulation_enabled()}.enabled();
}

std::optional<D3D12Component::SwgrOpenVRSlateView> D3D12Component::get_swgr_openvr_slate(const VR* vr) const {
    namespace ui = uevr::swgr::openvr_ui;
    const auto& slate = m_swgr_openvr_slate;
    const auto* hook = g_framework->get_d3d12_hook().get();
    if (!slate.texture || slate.retire_fence || !slate.copied.valid() || !hook ||
        hook->get_command_queue() != slate.queue.Get() || hook->get_device() != slate.device.Get()) { return {}; }

    const auto* manager = vr->m_fake_stereo_hook ? vr->m_fake_stereo_hook->get_render_target_manager() : nullptr;
    const auto snapshot = manager != nullptr ? manager->get_swgr_ui_snapshot() : nullptr;
    const auto size = snapshot ? ui::extent(snapshot->desc) : std::nullopt;
    if (!size || !ui::can_present(slate.copied, {reinterpret_cast<uintptr_t>(snapshot->resource.Get()),
        snapshot->device_identity, snapshot->generation, *size})) { return {}; }
    return SwgrOpenVRSlateView{slate.texture.Get(), slate.queue.Get(), *size, snapshot->generation};
}

bool D3D12Component::prepare_swgr_openvr_slate(VR* vr, ID3D12Device* device, ID3D12CommandQueue* queue,
    uevr::swgr::openvr_ui::Extent size) {
    ZoneScopedN("D3D12/OpenVR Slate preparation");
    namespace ui = uevr::swgr::openvr_ui;
    auto& slate = m_swgr_openvr_slate;
    if (!device || !queue) { return false; }
    if (slate.texture && !slate.retire_fence && slate.device.Get() == device && slate.queue.Get() == queue &&
        ui::extent(slate.desc) == size) { return true; }

    const auto now = std::chrono::steady_clock::now();
    if (now < slate.retry_after) { return false; }
    if (slate.texture) {
        slate.copied = {};
        if (!slate.retire_fence) {
            // Unbind first, then retire any compositor copy on the old queue.
            // Keep the old allocation if either handoff fails.
            if (!vr->get_overlay_component().clear_swgr_openvr_slate()) { return false; }
            ComPtr<ID3D12Fence> fence;
            if (FAILED(slate.device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence))) ||
                !fence || FAILED(slate.queue->Signal(fence.Get(), 1))) {
                slate.retry_after = now + std::chrono::seconds(1);
                SPDLOG_WARNING_EVERY_N_SEC(2, "[SWGR][OpenVR][SlateUI] Overlay retirement fence failed; retaining the old surface");
                return false;
            }
            slate.retire_fence = std::move(fence);
        }
        if (!ui::completed(slate.retire_fence->GetCompletedValue(), 1)) { return false; }
        slate = {};
    }

    ComPtr<ID3D12Device> queue_device;
    if (FAILED(queue->GetDevice(IID_PPV_ARGS(&queue_device))) || queue_device.Get() != device ||
        queue->GetDesc().Type != D3D12_COMMAND_LIST_TYPE_DIRECT) { return false; }

    D3D12_HEAP_PROPERTIES heap{};
    heap.Type = D3D12_HEAP_TYPE_DEFAULT;
    D3D12_RESOURCE_DESC desc{};
    desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    desc.Width = size.width;
    desc.Height = size.height;
    desc.DepthOrArraySize = 1;
    desc.MipLevels = 1;
    desc.Format = ui::overlay_format;
    desc.SampleDesc.Count = 1;
    desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
    ComPtr<ID3D12Resource> texture;
    if (FAILED(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc,
        D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, nullptr, IID_PPV_ARGS(&texture))) || !texture) {
        slate.retry_after = now + std::chrono::seconds(1);
        SPDLOG_WARNING_EVERY_N_SEC(2, "[SWGR][OpenVR][SlateUI] Could not allocate overlay [{}x{}]", size.width, size.height);
        return false;
    }
    texture->SetName(L"SWGR OpenVR Slate Overlay");
    slate.desc = texture->GetDesc();
    slate.texture = std::move(texture);
    slate.queue = queue;
    slate.device = device;
    SPDLOG_INFO("[SWGR][OpenVR][SlateUI] Created dedicated overlay [{}x{}]", size.width, size.height);
    return true;
}

bool D3D12Component::prepare_openvr_black(ID3D12Device* device, ID3D12CommandQueue* queue) {
    auto& layer = m_openvr_cinematic;
    if (layer.faulted || !device || !queue) { return false; }
    if (layer.black.texture) {
        return layer.device.Get() == device && layer.queue.Get() == queue && layer.black.commands.ready();
    }
    if (std::chrono::steady_clock::now() < layer.retry_after) { return false; }
    layer.retry_after = std::chrono::steady_clock::now() + std::chrono::seconds(1);
    ComPtr<ID3D12Device> queue_device;
    const auto qdesc = queue->GetDesc();
    if (qdesc.Type != D3D12_COMMAND_LIST_TYPE_DIRECT || qdesc.NodeMask > 1 ||
        FAILED(queue->GetDevice(IID_PPV_ARGS(&queue_device))) || queue_device.Get() != device ||
        FAILED(device->GetDeviceRemovedReason())) { return false; }
    D3D12_HEAP_PROPERTIES heap{};
    heap.Type = D3D12_HEAP_TYPE_DEFAULT;
    D3D12_RESOURCE_DESC desc{};
    desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    desc.Width = desc.Height = 64;
    desc.DepthOrArraySize = desc.MipLevels = desc.SampleDesc.Count = 1;
    desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
    ComPtr<ID3D12Resource> black;
    if (FAILED(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc,
        D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, nullptr, IID_PPV_ARGS(&black))) ||
        !layer.black.setup(device, black.Get(), desc.Format, std::nullopt, L"OpenVR Cinematic Black Eye")) {
        layer.black.reset();
        return false;
    }
    layer.device = device;
    layer.queue = queue;
    constexpr float black_color[]{0, 0, 0, 1};
    auto& commands = layer.black.commands;
    commands.clear_rtv(layer.black, black_color);
    commands.execute();
    layer.faulted = commands.poisoned || !commands.waiting_for_fence;
    if (!layer.faulted) { layer.retry_after = {}; }
    return !layer.faulted;
}

bool D3D12Component::submit_openvr_movie(VR* vr, ID3D12Device* device, ID3D12CommandQueue* queue, ID3D12Resource* source,
    D3D12_RESOURCE_STATES source_state, uint32_t width, uint32_t height, const uevr::dispatch_movie::Frame* dispatch,
    const uevr::dune_menu::Observation* menu) {
    ZoneScopedN("D3D12/OpenVR movie submit");
    namespace movie = uevr::dispatch_movie;
    if (!source || !movie::extent(width, height) || !vr->is_openvr_native_layer_mode() ||
        !prepare_openvr_black(device, queue)) { return false; }
    const auto source_desc = source->GetDesc();
    if (!movie::movie_desc(source_desc) || source_desc.Width != width || source_desc.Height != height ||
        source_desc.SampleDesc.Quality != 0) { return false; }

    auto& overlay = vr->get_overlay_component();
    auto& layer = m_openvr_cinematic;
    auto& picture = layer.picture;
    auto& commands = picture.commands;
    if ((picture.texture && !commands.try_wait()) || FAILED(device->GetDeviceRemovedReason())) { return false; }
    layer.source.Reset();
    const auto old = picture.texture ? picture.texture->GetDesc() : D3D12_RESOURCE_DESC{};
    if (!picture.texture || layer.retire_fence || old.Width != width || old.Height != height) {
        const auto now = std::chrono::steady_clock::now();
        if (now < layer.retry_after) { return false; }
        if (picture.texture) {
            if (!layer.retire_fence) {
                // Valve copies the image on this queue. Retire those reads
                // after unbinding, not merely the earlier UEVR upload.
                ComPtr<ID3D12Fence> fence;
                if (!overlay.clear_openvr_movie() ||
                    FAILED(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence))) ||
                    FAILED(queue->Signal(fence.Get(), 1))) {
                    layer.retry_after = now + std::chrono::seconds(1);
                    return false;
                }
                layer.retire_fence = std::move(fence);
            }
            if (layer.retire_fence->GetCompletedValue() != 1) { return false; }
            picture.reset();
            layer.retire_fence.Reset();
        }
        D3D12_HEAP_PROPERTIES heap{};
        heap.Type = D3D12_HEAP_TYPE_DEFAULT;
        D3D12_RESOURCE_DESC desc{};
        desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
        desc.Width = width;
        desc.Height = height;
        desc.DepthOrArraySize = desc.MipLevels = desc.SampleDesc.Count = 1;
        desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        if (menu) { desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET; }
        ComPtr<ID3D12Resource> texture;
        if (FAILED(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc,
            D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, nullptr, IID_PPV_ARGS(&texture))) ||
            !picture.setup(device, texture.Get(), std::nullopt, std::nullopt, L"OpenVR Cinematic Overlay")) {
            picture.reset();
            layer.retry_after = now + std::chrono::seconds(1);
            return false;
        }
        layer.retry_after = {};
    }
    if (layer.retire_fence || !commands.ready() || commands.fence_value >= UINT64_MAX - 1 ||
        commands.fence->GetCompletedValue() == UINT64_MAX ||
        (dispatch && !movie::current(*dispatch))) { return false; }
    const bool copied = menu
        ? uevr::dune_menu::dx12::copy_ui(commands.cmd_list.Get(), device, source, picture.texture.Get(),
            source_state, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, [] {})
        : movie::copy_movie(commands.cmd_list.Get(), picture.texture.Get(), source, source_state,
            D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    if (!copied) { return false; }
    layer.source = source;
    commands.has_commands = true;
    commands.execute();
    if (commands.poisoned || !commands.waiting_for_fence) {
        // A failed signal need not mean that ExecuteCommandLists did no work.
        layer.faulted = true;
        return false;
    }
    if (dispatch && !movie::current(*dispatch)) { return false; }
    if (menu) {
        const auto observed = vr->get_fake_stereo_hook()->get_dune_openvr_menu_observation();
        if (!observed || !uevr::dune_menu::same_owner(*menu, *observed)) { return false; }
    }
    vr::D3D12TextureData_t data{picture.texture.Get(), queue, 0};
    const vr::Texture_t texture{&data, vr::TextureType_DirectX12, vr::ColorSpace_Auto};
    return overlay.present_openvr_movie(texture, width, height, dispatch != nullptr, menu != nullptr);
}

#if defined(UEVR_ENABLE_QUAD_VIEWS)
struct D3D12Component::QuadSlateCopy {
    D3D12Component& owner;
    d3d12::TextureContext* input{};
    uevr::quadview::DesktopSlate receipt{};
    bool loading{};
    uevr::quadview::CinematicPair cinematic{};
    bool movie_drawn{};

    bool movie_copy(uint32_t index, ID3D12Resource* source, int32_t width, int32_t height) const {
        using Index = runtimes::OpenXR::SwapchainIndex;
        if (!cinematic.owner || !movie_drawn || !source || width <= 0 || height <= 0 ||
            (index != uint32_t(Index::UI) && index != uint32_t(Index::UI_RIGHT))) { return false; }
        auto& screens = owner.m_2d_screen_tex;
        const auto desc = source->GetDesc();
        return screens[0].texture != screens[1].texture &&
            source == screens[index == uint32_t(Index::UI_RIGHT)].texture.Get() &&
            desc.Width == uint32_t(width) && desc.Height == uint32_t(height) &&
            desc.DepthOrArraySize == 1 && desc.SampleDesc.Count == 1 && desc.MipLevels == 1;
    }

    bool record(d3d12::CommandContext& commands, ID3D12Resource* source, int32_t width, int32_t height) {
        const auto& binding = owner.m_openxr.binding;
        const auto& hook = g_framework->get_d3d12_hook();
        if (!source || !input || input->texture.Get() != source || !input->srv_heap || !input->srv_heap->Heap() ||
            !hook || !binding.device || !binding.queue || binding.device != hook->get_device() ||
            binding.queue != hook->get_command_queue() || width <= 0 || height <= 0 ||
            width > 16384 || height > 16384 || uint64_t(width) * height > 4096u * 4096u) { return false; }
        auto desc = source->GetDesc();
        if (desc.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D || desc.Width != uint32_t(width) ||
            desc.Height != uint32_t(height) || desc.DepthOrArraySize != 1 || desc.MipLevels != 1 ||
            desc.SampleDesc.Count != 1 || desc.SampleDesc.Quality != 0 ||
            (desc.Format != DXGI_FORMAT_B8G8R8A8_UNORM && desc.Format != DXGI_FORMAT_B8G8R8A8_TYPELESS)) {
            return false;
        }
        ComPtr<ID3D12Device> device;
        if (FAILED(source->GetDevice(IID_PPV_ARGS(&device))) || device.Get() != binding.device) { return false; }

        // Slate can present without a world during LoadMap. Prove the normal
        // XR copy without creating a mirror or borrowing the old scene.
        if (loading) {
            if (!commands.has_commands || !owner.retain_spectator_capture_read(commands, *input)) { return false; }
            receipt.width = width;
            receipt.height = height;
            return true;
        }

        // One private texture is sufficient: writes and reads are submitted in
        // order on the same queue. A failed allocation stays off until resize.
        auto& snapshot = owner.m_quad_slate;
        const auto extent = (uint64_t(width) << 32) | uint32_t(height);
        if (owner.m_quad_slate_queue.Get() != binding.queue || owner.m_quad_slate_extent != extent) {
            snapshot.reset();
            owner.m_quad_slate_queue = binding.queue;
            owner.m_quad_slate_extent = extent;
            D3D12_HEAP_PROPERTIES heap{};
            heap.Type = D3D12_HEAP_TYPE_DEFAULT;
            heap.CreationNodeMask = heap.VisibleNodeMask = 1;
            desc.Alignment = 0;
            desc.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
            desc.Flags = D3D12_RESOURCE_FLAG_NONE;
            desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
            if (FAILED(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc,
                D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, nullptr, IID_PPV_ARGS(&snapshot.texture))) ||
                !snapshot.create_srv(device.Get(), desc.Format)) {
                snapshot.reset();
                return false;
            }
            snapshot.texture->SetName(L"Quad desktop Slate");
        }
        if (!snapshot.texture || snapshot.texture.Get() == source ||
            !owner.retain_spectator_capture_read(commands, *input, &snapshot)) { return false; }
        // After alpha processing, before the engine target is cleared. The
        // headset still reads the original, not this optional desktop copy.
        commands.copy(source, snapshot.texture.Get(), ENGINE_SRC_COLOR, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
        receipt.width = width;
        receipt.height = height;
        return true;
    }
};
#endif

vr::EVRCompositorError D3D12Component::on_frame(VR* vr) {
    ZoneScopedN("D3D12/Frame");
    const bool wants_dispatch_movie = vr->wants_dispatch_openvr_movie();
    bool openvr_movie_submitted{};
    const utility::ScopeGuard retire_openvr_movie{[&] {
        if (const auto* runtime = vr->get_runtime(); runtime && runtime->is_openvr() && !openvr_movie_submitted) {
            vr->get_overlay_component().clear_openvr_movie();
        }
        if (wants_dispatch_movie) { uevr::dispatch_movie::note_submission(true, openvr_movie_submitted); }
    }};
    utility::pacing::ScopedEvent pacing_frame{utility::pacing::Stage::d3d12_frame,
        vr->get_frame_count() >= 0 ? utility::pacing::Domain::uevr_render : utility::pacing::Domain::unknown,
        static_cast<uint32_t>(vr->get_frame_count())};
    const auto ui_alpha_allowed = [vr] {
        return uevr::ui_alpha::eligible(vr->get_runtime()->is_openxr(), vr->is_using_mono(),
            vr->is_dibr_rendering_method_selected(), vr->is_mono_transition_pending(), vr->is_using_2d_screen());
    };
    const auto ui_composition_request = ui_alpha_allowed() ? vr->get_overlay_component().get_ui_composition_request() : 0;
    m_openxr.ui_composition.begin_frame(ui_composition_request);
    vr->get_overlay_component().set_ui_composition_status((ui_composition_request & 1)
        ? uevr::ui_composition::Status::waiting : uevr::ui_composition::Status::off);
    for (bool framework : {false, true}) {
        const auto mode = vr->get_overlay_component().get_ui_alpha_mode(framework);
        if (!ui_alpha_allowed() || mode == uevr::ui_alpha::Mode::unchanged) {
            (framework ? m_openxr.framework_ui_alpha : m_openxr.game_ui_alpha).begin_frame();
            vr->get_overlay_component().set_ui_alpha_status(framework, mode == uevr::ui_alpha::Mode::unchanged
                ? uevr::ui_alpha::Status::off : uevr::ui_alpha::Status::unsupported);
        }
    }
    m_mono_block_post_present = vr->mono_generation() != 0;
    m_shf_scene_retirement_deferred = false;
    const bool collect_frame_timing = vr != nullptr && vr->is_hitch_diagnostics_enabled();
    d3d12::set_fence_profiler_enabled(collect_frame_timing);

    if (collect_frame_timing != m_frame_timing_collection_active) {
        reset_frame_timing_stats();
        m_hitch_snapshot.try_clear();
        m_frame_timing_collection_active = collect_frame_timing;
    }

    const auto on_frame_start = collect_frame_timing
        ? std::chrono::steady_clock::now()
        : std::chrono::steady_clock::time_point{};
    utility::ScopeGuard frame_timing_guard{[&]() {
        if (collect_frame_timing) {
            m_perf_on_frame.add(std::chrono::steady_clock::now() - on_frame_start);
            publish_hitch_frame_snapshot(vr);
            log_frame_timing_stats_if_needed(vr);
        }
    }};

    sync_depth_target_stability_guard_state(vr);
    m_last_on_frame = std::chrono::steady_clock::now();
    if (m_openxr.retained_ui_gpu_unproven()) {
        vr->set_mono_status("Stopped: Dune UI GPU retirement is unproven; restart the game");
        if (vr->get_runtime()->is_openxr()) { vr->m_openxr->end_mono_transition_frame(); }
        return vr::VRCompositorError_None;
    }
    // Never use a prior UI snapshot if this frame did not submit a fresh UI
    // swapchain image. The optional edge guard simply skips that frame.
    m_dibr_ui_alpha_captured_this_frame = false;
    apply_dune_descriptor_cache_guard(vr);
    bool defer_stalker2_transition_openxr = false;

    auto close_openxr_setup_failure_frame = [&]() {
        if (vr->m_openxr == nullptr || !vr->get_runtime()->is_openxr()) {
            return;
        }

        if (vr->m_openxr->close_synced_frame_without_layers("d3d12_setup_failed")) {
            SPDLOG_WARNING_EVERY_N_SEC(
                1,
                "[D3D12 VR] Closed pending OpenXR frame after D3D12 setup failure so the runtime can keep advancing");
        }
    };

    if (!vr->is_dibr_preview_active() && m_dibr_was_active) {
        reset_dibr_preview();
    }

    if (!is_dead_island_2_ue425_current_game() || !vr->is_using_strict_synchronized_afr()) {
        m_dead_island_2_synced_eye_rebase_pending = false;
    }

    if (m_mono_generation != vr->mono_generation()) {
        // Native <-> Mono retains the allocation shape, but never its queued
        // captures/parity. GPU retirement is polled, not an unbounded new wait.
        if (!mono_consumers_retired()) {
            vr->m_openxr->end_mono_transition_frame();
            return vr::VRCompositorError_None;
        }
        m_mono_generation = vr->mono_generation();
        m_last_rendered_frame = 0;
        m_submitted_left_eye = false;
        m_force_reset = true;
    }

    const bool ue60 = sdk::get_engine_version().is_validated_ue6();
    const auto ue60_retired = [&] {
        // Scene and UI descriptors can be read by lists other than their own.
        // Poll only at generation boundaries, before recording new consumers.
        if (m_ue58_converted_ui_consumer_fence_value) {
            if (!m_ue58_converted_ui_consumer_fence) { return false; }
            const auto completed = m_ue58_converted_ui_consumer_fence->GetCompletedValue();
            if (completed == UINT64_MAX || completed < m_ue58_converted_ui_consumer_fence_value) { return false; }
        }
        for (auto& slot : m_ue58_ui_source_slots) {
            if (!slot.texture.commands.references_retired()) { return false; }
        }
        for (auto& texture : m_ue58_converted_ui_tex) {
            if (!texture.commands.references_retired()) { return false; }
        }
        return shf_scene_consumers_retired(true) && m_backbuffer_copy.commands.references_retired() &&
            m_scene_capture_tex.commands.references_retired() && m_ue58_spectator_tex.commands.references_retired() &&
            std::all_of(m_backbuffer_textures.begin(), m_backbuffer_textures.end(), [](const auto& t) {
                return !t || t->commands.references_retired();
            });
    };
    if (m_force_reset || m_last_afr_state != vr->is_using_afr()) {
        if (vr->mono_generation() != 0 && !mono_consumers_retired()) {
            vr->m_openxr->end_mono_transition_frame();
            return vr::VRCompositorError_None;
        }
        if (ue60 && vr->get_runtime()->is_openxr() &&
            (m_game_tex.texture || m_backbuffer_copy.texture || m_game_ui_tex.texture) && !ue60_retired()) {
            vr->m_openxr->close_synced_frame_without_layers("ue6_resize_retirement");
            return vr::VRCompositorError_None;
        }
        if (!setup()) {
            SPDLOG_ERROR_EVERY_N_SEC(1, "[D3D12 VR] Could not set up, trying again next frame");
            close_openxr_setup_failure_frame();
            m_force_reset = true;
            return vr::VRCompositorError_None;
        }

        m_last_afr_state = vr->is_using_afr();
    }

    if (vr->get_runtime()->is_openxr()) { m_openxr.ensure_native_array(); }

    const auto dune_menu = vr->is_using_mono()
        ? vr->get_fake_stereo_hook()->get_dune_mono_menu_observation() : std::nullopt;
    if (dune_menu && dune_menu->world_disabled) {
        if (!m_dune_mono_ui_only_active) {
            SPDLOG_INFO("[Dune][MonoMenu] World rendering is suppressed; submitting the current UI without a world image");
        }
        m_dune_mono_ui_only_active = true;
        submit_dune_mono_ui_only(vr, *dune_menu);
        return vr::VRCompositorError_None;
    }
    if (m_dune_mono_ui_only_active) {
        if (!mono_consumers_retired()) {
            vr->set_mono_status("Waiting: Dune menu UI consumers are retiring before the world resumes");
            vr->m_openxr->end_mono_transition_frame();
            return vr::VRCompositorError_None;
        }
        m_dune_mono_ui_only_active = false;
        SPDLOG_INFO("[Dune][MonoMenu] UI-only menu closed; waiting for a newly rendered Mono scene/pose");
    }

    if (vr->mono_frame_gate_required()) {
        if (!vr->m_openxr->has_mono_frame(static_cast<uint32_t>(vr->m_frame_count))) {
            vr->set_mono_status("Waiting for a current main-view pose and validated common projection");
            vr->m_openxr->end_mono_transition_frame();
            return vr::VRCompositorError_None;
        }
        vr->note_mono_frame_ready(m_mono_generation);
    }
    m_mono_block_post_present = false;

    auto& hook = g_framework->get_d3d12_hook();
    if (hook != nullptr) {
        m_dibr_depth_capture.set_ue5_rdg_depth_capture_enabled(vr->is_dibr_ue5_rdg_depth_capture_enabled());
        hook->set_depth_stencil_observer(vr->is_dibr_depth_trace_requested() ? &m_dibr_depth_capture : nullptr);
    }

    hook->set_next_present_interval(0); // disable vsync for vr
    
    // get device
    auto device = hook->get_device();

    // get command queue
    auto command_queue = hook->get_command_queue();

    // get swapchain
    auto swapchain = hook->get_swap_chain();

    if (vr->wants_dune_openvr_world_off_menu()) {
        const auto& stereo = vr->get_fake_stereo_hook();
        const auto owner = stereo->get_dune_openvr_menu_observation();
        const auto* runtime = vr->get_runtime();
        auto* compositor = vr::VRCompositor();
        if (owner && device && command_queue && runtime->got_first_poses && runtime->frame_synced && compositor) {
            auto* manager = stereo->get_render_target_manager();
            auto* ui = manager->get_ui_target();
            auto* scene = manager->get_render_target();
            if (ui && ui != scene) {
                const auto source = static_cast<ID3D12Resource*>(ui->get_native_resource());
                const auto* scene_resource = scene ? scene->get_native_resource() : nullptr;
                if (source && source != scene_resource) {
                    const auto desc = source->GetDesc();
                    if (desc.Width <= 8192 && submit_openvr_movie(vr, device, command_queue, source, ENGINE_SRC_COLOR,
                        static_cast<uint32_t>(desc.Width), desc.Height, nullptr, &*owner)) {
                        const auto pose = vr->get_runtime<runtimes::OpenVR>()->get_pose_for_submit();
                        vr::D3D12TextureData_t black{m_openvr_cinematic.black.texture.Get(), command_queue, 0};
                        const vr::VRTextureWithPose_t texture{&black, vr::TextureType_DirectX12, vr::ColorSpace_Auto, pose};
                        const auto submit = [&](vr::EVREye eye) {
                            const auto& b = runtime->view_bounds[eye];
                            const vr::VRTextureBounds_t bounds{b[0], b[2], b[1], b[3]};
                            return UEVR_TRACY_CALL("D3D12/OpenVR Submit", compositor->Submit(eye, &texture, &bounds, vr::Submit_TextureWithPose));
                        };
                        const auto left = submit(vr::Eye_Left);
                        const auto right = submit(vr::Eye_Right);
                        vr->get_runtime()->frame_synced = false;
                        openvr_movie_submitted = left == vr::VRCompositorError_None && right == vr::VRCompositorError_None;
                        vr->m_submitted = openvr_movie_submitted;
                        if (openvr_movie_submitted) {
                            m_last_rendered_frame = vr->m_render_frame_count;
                            SPDLOG_INFO_ONCE("[Dune][OpenVR] Submitted verified world-off menu without a stale world image");
                        }
                        return right != vr::VRCompositorError_None ? right : left;
                    }
                }
            }
        }
    }

    // get back buffer
    ComPtr<ID3D12Resource> backbuffer{};
    ComPtr<ID3D12Resource> real_backbuffer{};
    bool sw_zero_company_validated_scene_target{};
    bool stalker2_validated_synced_scene_target{};
    FRHITexture2D* viewport_scene_texture{};
    backbuffer = acquire_scene_target_resource(
        vr,
        "D3D12Component::on_frame",
        nullptr,
        &sw_zero_company_validated_scene_target,
        &stalker2_validated_synced_scene_target,
        &viewport_scene_texture);

    if (FAILED(swapchain->GetBuffer(swapchain->GetCurrentBackBufferIndex(), IID_PPV_ARGS(&real_backbuffer)))) {
        spdlog::error("[VR] Failed to get real back buffer.");
        return vr::VRCompositorError_None;
    }

    const auto dune_use_final_present_backbuffer =
        is_dune_awakening_current_game() &&
        !vr->is_using_native_stereo() &&
        vr->m_fake_stereo_hook != nullptr &&
        (vr->m_fake_stereo_hook->is_dune_character_creation_active() ||
         vr->m_fake_stereo_hook->dune_has_live_pawn());

    if (dune_use_final_present_backbuffer) {
        backbuffer = real_backbuffer;

        const auto desc = real_backbuffer->GetDesc();
        SPDLOG_INFO_EVERY_N_SEC(
            2,
            "[Dune][CustomPresent] Using final AMD replacement-swapchain output as scene source [{}x{} fmt={} flags=0x{:x}] state=COMMON",
            desc.Width,
            desc.Height,
            (uint32_t)desc.Format,
            (uint32_t)desc.Flags);
    }

    if (vr->is_extreme_compatibility_mode_enabled() &&
        !sw_zero_company_validated_scene_target)
    {
        backbuffer = real_backbuffer;
    } else if (vr->is_extreme_compatibility_mode_enabled() &&
               sw_zero_company_validated_scene_target)
    {
        SPDLOG_INFO_EVERY_N_SEC(
            5,
            "[SWZeroCompany][UE5.6][D3D12] Extreme Compatibility is consuming the validated scene target instead of the UI-only swapchain backbuffer");
    }

    if (is_deadzone_rogue_current_game() && backbuffer == nullptr && real_backbuffer != nullptr) {
        SPDLOG_WARNING_EVERY_N_SEC(2, "[Deadzone][D3D12] UE render target unavailable on frame; using real swapchain backbuffer fallback");
        backbuffer = real_backbuffer;
    } else if (is_dead_island_2_ue425_current_game() && backbuffer == nullptr && real_backbuffer != nullptr) {
        SPDLOG_WARNING_EVERY_N_SEC(
            2,
            "[DeadIsland2][UE4.25][D3D12] Scene target unavailable on frame; using desktop backbuffer until completed Draw publishes the stereo target");
        backbuffer = real_backbuffer;
    }

    if (backbuffer == nullptr) {
        SPDLOG_ERROR_EVERY_N_SEC(1, "[VR] Failed to get back buffer.");
        if (is_everspace2_current_game()) {
            close_openxr_setup_failure_frame();
        }
        return vr::VRCompositorError_None;
    }

    const auto is_shf_external_backbuffer =
        is_shf_current_game() &&
        g_framework->is_dx12() &&
        backbuffer.Get() != nullptr &&
        real_backbuffer.Get() != nullptr &&
        backbuffer.Get() != real_backbuffer.Get();
    const auto is_stalker2_ue51_external_backbuffer =
        is_stalker2_current_game() &&
        is_ue_5_1_dx12_backend() &&
        backbuffer.Get() != nullptr &&
        real_backbuffer.Get() != nullptr &&
        backbuffer.Get() != real_backbuffer.Get();
    bool is_dune_external_backbuffer =
        is_dune_awakening_current_game() &&
        g_framework != nullptr &&
        g_framework->is_dx12() &&
        backbuffer.Get() != nullptr &&
        real_backbuffer.Get() != nullptr &&
        backbuffer.Get() != real_backbuffer.Get();
    const auto is_dead_island_2_ue425_external_backbuffer =
        is_dead_island_2_ue425_current_game() &&
        g_framework != nullptr &&
        g_framework->is_dx12() &&
        backbuffer.Get() != nullptr &&
        real_backbuffer.Get() != nullptr &&
        backbuffer.Get() != real_backbuffer.Get();
    const auto is_sw_zero_company_ue56_external_backbuffer =
        is_sw_zero_company_ue56_dx12_current_game() &&
        backbuffer.Get() != nullptr &&
        real_backbuffer.Get() != nullptr &&
        backbuffer.Get() != real_backbuffer.Get();
    const auto is_stalker2_ue55_synced_external_backbuffer =
        stalker2_validated_synced_scene_target &&
        backbuffer.Get() != nullptr &&
        real_backbuffer.Get() != nullptr &&
        backbuffer.Get() != real_backbuffer.Get();
    const auto is_nascar_external_backbuffer =
        uevr::nascar::is_validated_build() && vr->is_nascar_code_preserving_mode() &&
        backbuffer.Get() != nullptr && backbuffer.Get() != real_backbuffer.Get();
    const auto is_swgr_external_backbuffer = sdk::galactic_racer::current_game() && g_framework->is_dx12() &&
        backbuffer.Get() != nullptr && backbuffer.Get() != real_backbuffer.Get();
    const auto is_swgr_scene_conversion = is_swgr_external_backbuffer &&
        uevr::swgr::requires_scene_conversion(static_cast<uint32_t>(backbuffer->GetDesc().Format));
    // Volatile engine-owned viewport targets must not be retained as UEVR view
    // resources. Copy them into an owned texture and restore the engine's state.
    const auto use_stable_external_backbuffer_copy =
        is_swgr_external_backbuffer ||
        is_nascar_external_backbuffer ||
        is_shf_external_backbuffer ||
        is_stalker2_ue51_external_backbuffer ||
        is_stalker2_ue55_synced_external_backbuffer ||
        is_dune_external_backbuffer ||
        is_dead_island_2_ue425_external_backbuffer ||
        is_sw_zero_company_ue56_external_backbuffer;
    // FSceneViewport::EndRenderFrame transitions a separate stereo target to
    // SRVMask before Present. Declaring these validated sources as RENDER_TARGET
    // creates an invalid barrier and can poison the engine's next transition.
    const auto volatile_external_source_state =
        (is_swgr_external_backbuffer || is_nascar_external_backbuffer || is_shf_external_backbuffer ||
         is_dune_external_backbuffer ||
         is_dead_island_2_ue425_external_backbuffer ||
         is_sw_zero_company_ue56_external_backbuffer ||
         is_stalker2_ue55_synced_external_backbuffer)
            ? ENGINE_SRC_COLOR
            : D3D12_RESOURCE_STATE_RENDER_TARGET;
    const char* stable_external_copy_label =
        is_swgr_external_backbuffer ? "SWGR UE5.7.4" :
        is_nascar_external_backbuffer ? "NASCAR26" :
        is_dune_external_backbuffer ? "Dune" :
        is_dead_island_2_ue425_external_backbuffer ? "DeadIsland2 UE4.25" :
        is_sw_zero_company_ue56_external_backbuffer ? "SWZeroCompany UE5.6" :
        is_stalker2_ue55_synced_external_backbuffer ? "Stalker2 UE5.5 Synced" :
        is_stalker2_ue51_external_backbuffer ? "Stalker2 UE5.1" : "SHf";
    const wchar_t* stable_external_copy_name =
        is_swgr_external_backbuffer ? L"SWGR Stable Scene Copy" :
        is_nascar_external_backbuffer ? L"NASCAR26 Stable Scene Copy" :
        is_dune_external_backbuffer ? L"Dune Stable Scene Copy" :
        is_dead_island_2_ue425_external_backbuffer ? L"DeadIsland2 UE4.25 Stable Scene Copy" :
        is_sw_zero_company_ue56_external_backbuffer ? L"SWZeroCompany UE5.6 Stable Scene Copy" :
        is_stalker2_ue55_synced_external_backbuffer ? L"Stalker2 UE5.5 Synced Stable Scene Copy" :
        is_stalker2_ue51_external_backbuffer ? L"Stalker2 UE5.1 Stable Scene Copy" : L"SHf Stable Scene Copy";
    const wchar_t* stable_external_copy_command_name =
        is_swgr_external_backbuffer ? L"SWGR Stable Scene Copy Commands" :
        is_nascar_external_backbuffer ? L"NASCAR26 Stable Scene Copy Commands" :
        is_dune_external_backbuffer ? L"Dune Stable Scene Copy Commands" :
        is_dead_island_2_ue425_external_backbuffer ? L"DeadIsland2 UE4.25 Stable Scene Copy Commands" :
        is_sw_zero_company_ue56_external_backbuffer ? L"SWZeroCompany UE5.6 Stable Scene Copy Commands" :
        is_stalker2_ue55_synced_external_backbuffer ? L"Stalker2 UE5.5 Synced Stable Scene Copy Commands" :
        is_stalker2_ue51_external_backbuffer ? L"Stalker2 UE5.1 Stable Scene Copy Commands" : L"SHf Stable Scene Copy Commands";
    const auto skip_in_place_ui_invert = false;
    m_skip_spectator_view_for_volatile_external_rt =
        is_swgr_external_backbuffer ||
        is_nascar_external_backbuffer ||
        is_shf_external_backbuffer ||
        is_dune_external_backbuffer ||
        is_dead_island_2_ue425_external_backbuffer ||
        is_sw_zero_company_ue56_external_backbuffer ||
        is_stalker2_ue55_synced_external_backbuffer;
    auto handoff_state = D3D12_RESOURCE_STATE_PRESENT;
#if defined(UEVR_ENABLE_QUAD_VIEWS)
    uevr::quadview::NativeCopy native_copy{};
    if (vr->quad_attached() && vr->m_openxr && vr->m_openxr->quad && !vr->m_openxr->quad_active()) {
        const auto& pair = vr->m_openxr->quad->verified_pair;
        native_copy.owner = &pair;
        native_copy.ticket = pair.pending();
    }
    const bool quad_shf_copy = is_shf_external_backbuffer && vr->quad_attached() &&
        vr->get_runtime()->is_openxr() && vr->m_openxr && vr->m_openxr->quad &&
        quad_present_adapter() && quad_present_adapter()->image == uevr::quadview::Image::shipping542;
    const auto scene_identity = [&](ID3D12Resource* texture) -> uevr::quadview::Target {
        const auto& stereo = vr->get_fake_stereo_hook();
        auto* targets = stereo ? stereo->get_render_target_manager() : nullptr;
        if (!targets || !texture || !command_queue || device != m_openxr.binding.device ||
            command_queue != m_openxr.binding.queue || hook->get_command_queue() != command_queue ||
            hook->get_device() != device) { return {}; }
        const auto desc = texture->GetDesc();
        if (desc.Width > 16384) { return {}; }
        return {reinterpret_cast<uintptr_t>(targets->verified_quad_viewport()),
            reinterpret_cast<uintptr_t>(texture), targets->get_scene_capture_generation(),
            uint32_t(desc.Width), desc.Height};
    };
    uevr::quadview::StableSceneCopy stable_scene{};
    if (quad_shf_copy) { stable_scene.input = scene_identity(backbuffer.Get()); }
    const auto* quad_snapshot = quad_shf_copy ? &stable_scene : nullptr;
    // The movie changes the external target to twice the desktop width,
    // not the headset extent. Prove the same direct handoff separately;
    // this resource must never authorize a stereo projection.
    bool verified_movie_input = false;
    if (quad_shf_copy && vr->quad_shf_movie() && !vr->quad_blocker(true) && real_backbuffer &&
        backbuffer.Get() != real_backbuffer.Get() &&
        (vr->m_openxr->quad_active() || vr->m_openxr->quad->native_return.ticket())) {
        const auto desktop = real_backbuffer->GetDesc();
        verified_movie_input = desktop.Width <= 8192 && desktop.Height <= 16384 &&
            verify_scene_handoff(viewport_scene_texture, backbuffer.Get(), command_queue,
                uint32_t(desktop.Width), desktop.Height, handoff_state);
    }
#else
    constexpr bool quad_shf_copy = false;
#endif
    const bool verified_input =
        (vr->get_runtime()->is_openxr() || vr->get_runtime()->is_openvr()) &&
        vr->is_using_native_stereo() && !vr->is_using_2d_screen() &&
        !vr->is_extreme_compatibility_mode_enabled() && !vr->is_splitscreen_compatibility_enabled() &&
        (!use_stable_external_backbuffer_copy || quad_shf_copy) && backbuffer.Get() != real_backbuffer.Get() &&
        verify_scene_handoff(viewport_scene_texture, backbuffer.Get(), command_queue,
            vr->get_hmd_width(), vr->get_hmd_height(), handoff_state);
    bool verified_scene_handoff = verified_input && !use_stable_external_backbuffer_copy;
    auto scene_source_state = verified_scene_handoff ? handoff_state :
        use_stable_external_backbuffer_copy ? ENGINE_SRC_COLOR : D3D12_RESOURCE_STATE_RENDER_TARGET;
    if (is_stalker2_ue51_external_backbuffer) {
        static auto s_stalker2_last_d3d12_frame = std::chrono::steady_clock::time_point{};
        const auto now = std::chrono::steady_clock::now();

        if (s_stalker2_last_d3d12_frame.time_since_epoch().count() != 0 &&
            now - s_stalker2_last_d3d12_frame > std::chrono::milliseconds{100})
        {
            vr->note_stalker2_transition_stress("d3d12_frame_gap");
        }

        s_stalker2_last_d3d12_frame = now;
    }

    const auto ui_invert_alpha = vr->get_overlay_component().get_ui_invert_alpha();

    // Update the UI overlay.
    auto runtime = vr->get_runtime();
    const auto openxr_runtime = runtime->is_openxr() ? vr->m_openxr.get() : nullptr;
    if (runtime->is_openvr() && !vr->is_extreme_compatibility_mode_enabled() &&
        !vr->is_splitscreen_compatibility_enabled() && !vr->is_stereo_emulation_enabled() &&
        !vr->is_sceneview_compatibility_enabled() &&
        (is_dune_awakening_current_game() || is_dead_island_2_ue425_current_game() ||
         is_pbz_ue574_dx12_current_game() || is_paradox_drive_ue58_dx12_current_game() ||
         sdk::ue59::reviewed_runtime() || vr->is_stalker2_openvr_pair_experiment_enabled()) &&
        !m_openvr.bind_verified_queue(device, command_queue)) {
        m_force_reset |= m_openvr.verified_queue != nullptr;
        return vr::VRCompositorError_None;
    }
    const auto debug_submit_empty_frame = openxr_runtime != nullptr && openxr_runtime->debug_submit_empty_frame->value();
    const auto debug_skip_scene_copy = openxr_runtime != nullptr && openxr_runtime->debug_skip_scene_copy->value();
    const auto debug_skip_ui_copy = openxr_runtime != nullptr && openxr_runtime->debug_skip_ui_copy->value();
    const auto debug_disable_depth_submit = openxr_runtime != nullptr && openxr_runtime->debug_disable_depth_submit->value();
    auto suppress_scene_copy = debug_submit_empty_frame || debug_skip_scene_copy;
    const auto suppress_ui_copy = debug_submit_empty_frame || debug_skip_ui_copy;
    bool omit_native_fix_scene = false;

    if (is_dune_external_backbuffer && (runtime->is_openxr() || runtime->is_openvr())) {
        const auto adopted_desc = backbuffer->GetDesc();
        const auto real_desc = real_backbuffer->GetDesc();

        SPDLOG_INFO_EVERY_N_SEC(
            2,
            "[Dune][D3D12] Using adopted viewport RT as the VR scene source [{}x{} fmt={} flags=0x{:x}], real backbuffer [{}x{} fmt={}] remains the desktop destination",
            adopted_desc.Width,
            adopted_desc.Height,
            (uint32_t)adopted_desc.Format,
            (uint32_t)adopted_desc.Flags,
            real_desc.Width,
            real_desc.Height,
            (uint32_t)real_desc.Format);
        scene_source_state = D3D12_RESOURCE_STATE_RENDER_TARGET;
    }

    const auto is_same_frame = m_last_rendered_frame > 0 && m_last_rendered_frame == vr->m_render_frame_count;
    m_last_rendered_frame = vr->m_render_frame_count;

    const auto is_actually_afr = vr->is_using_afr();
    const auto is_afr = !is_same_frame && vr->is_using_afr();
    auto is_left_eye_frame = is_afr && vr->m_render_frame_count % 2 == vr->m_left_eye_interval;
    auto is_right_eye_frame = !is_afr || vr->m_render_frame_count % 2 == vr->m_right_eye_interval;
    const auto scene_source_desc = backbuffer->GetDesc();
    const bool dead_island_2_synced_mode =
        is_dead_island_2_ue425_current_game() &&
        (runtime->is_openxr() || (runtime->is_openvr() &&
            !vr->is_extreme_compatibility_mode_enabled() && !vr->is_splitscreen_compatibility_enabled() &&
            !vr->is_stereo_emulation_enabled() && !vr->is_sceneview_compatibility_enabled())) &&
        vr->is_using_strict_synchronized_afr();
    const bool dead_island_2_synced_current_eye_source =
        dead_island_2_synced_mode &&
        is_dead_island_2_ue425_external_backbuffer &&
        scene_source_desc.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE2D &&
        scene_source_desc.Width == static_cast<uint64_t>(vr->get_hmd_width()) * 2ull &&
        scene_source_desc.Height == vr->get_hmd_height();
    const bool nascar_synced_current_eye_source =
        is_nascar_external_backbuffer && vr->is_using_strict_synchronized_afr() &&
        uevr::nascar::valid_texture_desc(scene_source_desc, vr->get_hmd_width() * 2, vr->get_hmd_height(), false);
    const bool dead_island_2_afr_depth_disabled =
        should_disable_dead_island_2_afr_depth(vr);

    if (dead_island_2_synced_mode && !dead_island_2_synced_current_eye_source) {
        // The desktop bootstrap is smaller than an OpenXR eye. Recording a
        // right-eye copy from it makes D3D12 reject AFR_RIGHT_EYE's command
        // list permanently. Keep UI/frame cadence alive, but do not touch the
        // eye command lists until Draw publishes the real stereo target.
        m_dead_island_2_synced_eye_rebase_pending = true;
        suppress_scene_copy = true;
        SPDLOG_INFO_EVERY_N_SEC(
            2,
            "[DeadIsland2][UE4.25][Synced] Deferring eye copies until the verified stereo target is ready source={}x{} external={}",
            scene_source_desc.Width,
            scene_source_desc.Height,
            is_dead_island_2_ue425_external_backbuffer);
    } else if (dead_island_2_synced_current_eye_source && m_dead_island_2_synced_eye_rebase_pending) {
        // Normally target adoption has already requested this reset. Keep a
        // fallback here for a same-wrapper target transition that did not.
        m_force_reset = true;
        suppress_scene_copy = true;
        SPDLOG_INFO_ONCE(
            "[DeadIsland2][UE4.25][Synced] Verified stereo target arrived; scheduling a clean AFR eye-context rebase");
    }

    if (dead_island_2_synced_current_eye_source) {
        SPDLOG_INFO_ONCE(
            "[DeadIsland2][UE4.25][Synced] Using the current-eye source region for both right-eye submits and disabling the invalid AFR depth layer");
    }

    if (dead_island_2_synced_current_eye_source) {
        SPDLOG_INFO_EVERY_N_SEC(
            2,
            "[DeadIsland2][UE4.25][D3D12] Synced Sequential retained the double-wide scene source; submitting UEVR's current-eye region [{}x{}]",
            scene_source_desc.Width,
            scene_source_desc.Height);
    }
    bool dune_true_stereo_submit_active = false;

    if (is_dune_awakening_current_game() &&
        vr->is_dune_true_stereo_enabled() &&
        is_afr &&
        vr->m_fake_stereo_hook != nullptr)
    {
        const auto snapshot =
            vr->m_fake_stereo_hook->get_dune_true_stereo_frame_snapshot();
        const auto submit_frame = static_cast<uint32_t>(vr->m_render_frame_count);
        const auto snapshot_is_current_or_previous =
            snapshot &&
            submit_frame >= snapshot->render_frame &&
            (submit_frame - snapshot->render_frame) <= 1u;

        if (snapshot_is_current_or_previous &&
            snapshot->eye <= static_cast<uint8_t>(VRRuntime::Eye::RIGHT))
        {
            const auto snapshot_age = submit_frame - snapshot->render_frame;
            is_left_eye_frame =
                snapshot->eye == static_cast<uint8_t>(VRRuntime::Eye::LEFT);
            is_right_eye_frame = !is_left_eye_frame;
            dune_true_stereo_submit_active = true;

            SPDLOG_INFO_EVERY_N_SEC(
                1,
                "[Dune][TrueStereo] Matched D3D12 submit frame={} view_frame={} age={} eye={}",
                submit_frame,
                snapshot->render_frame,
                snapshot_age,
                is_left_eye_frame ? "left" : "right");
        } else {
            const auto snapshot_age =
                snapshot && submit_frame >= snapshot->render_frame
                    ? submit_frame - snapshot->render_frame
                    : std::numeric_limits<uint32_t>::max();
            SPDLOG_WARNING_EVERY_N_SEC(
                2,
                "[Dune][TrueStereo] No matching view for D3D12 submit frame={} snapshot_frame={} snapshot_age={} snapshot_eye={}; "
                "using existing AFR fallback",
                submit_frame,
                snapshot ? snapshot->render_frame : 0u,
                snapshot_age,
                snapshot ? snapshot->eye : 0xffu);
        }
    }
    bool native_stereo_array_submit_active = false;

    // Sometimes this can happen if pipeline execution does not go exactly as planned
    // so we need to resynchronized or begin the frame again.
    if (runtime->ready()) {
        if (runtime->is_openxr()) {
            // Keep xrWaitFrame ownership where it already is, but do not let the D3D12
            // path begin the frame here. We open it at the first OpenXR copy/acquire.
            defer_stalker2_transition_openxr =
                vr->should_defer_stalker2_openxr_frame_for_transition("d3d12_pre_wait");

            if (!defer_stalker2_transition_openxr) {
                runtime->synchronize_frame(std::nullopt, VRRuntime::SyncFrameCallsite::RuntimeFixFrame);
            }
        } else {
            runtime->fix_frame();
        }
    }

    const auto& ffsr = VR::get()->m_fake_stereo_hook;
    const auto swgr_ui_snapshot = sdk::galactic_racer::current_game() && g_framework->is_dx12()
        ? ffsr->get_render_target_manager()->get_swgr_ui_snapshot() : nullptr;
    namespace swgr_slate = uevr::swgr::openvr_ui;
    const bool swgr_openvr_slate = runtime->is_openvr() && uses_swgr_openvr_slate(vr);
    const auto swgr_slate_source = [&]() -> swgr_slate::Source {
        if (!swgr_openvr_slate || !swgr_ui_snapshot || !swgr_ui_snapshot->resource ||
            swgr_ui_snapshot->device_identity != reinterpret_cast<uintptr_t>(device) ||
            swgr_ui_snapshot->resource.Get() == backbuffer.Get() ||
            swgr_ui_snapshot->resource.Get() == real_backbuffer.Get()) { return {}; }
        const auto size = swgr_slate::extent(swgr_ui_snapshot->desc);
        return size ? swgr_slate::Source{reinterpret_cast<uintptr_t>(swgr_ui_snapshot->resource.Get()),
            swgr_ui_snapshot->device_identity, swgr_ui_snapshot->generation, *size} : swgr_slate::Source{};
    }();
    if (!swgr_slate_source.valid() && m_swgr_openvr_slate.copied.valid()) { m_swgr_openvr_slate.copied = {}; }
    const auto nascar_ui_snapshot = uevr::nascar::is_target()
        ? ffsr->get_render_target_manager()->get_nascar_ui_target_snapshot() : nullptr;
    const auto ui_target = sdk::galactic_racer::current_game() && g_framework->is_dx12()
        ? (swgr_ui_snapshot ? reinterpret_cast<FRHITexture2D*>(swgr_ui_snapshot->source_texture) : nullptr)
        : uevr::nascar::is_target()
        ? (nascar_ui_snapshot ? reinterpret_cast<FRHITexture2D*>(nascar_ui_snapshot->source_texture) : nullptr)
        : ffsr->get_render_target_manager()->get_ui_target();
    // Keep one validated native resource for this submission. Do not rediscover
    // a getter from a raw UI wrapper midway through a resize or target change.
    ComPtr<ID3D12Resource> pre57_ui_native;
    const bool pre57_ui_handled = ffsr->get_render_target_manager()->try_get_pre57_slate_ui_native(ui_target, pre57_ui_native);
    ComPtr<ID3D12Resource> ue60_ui;
    const bool ue60_openxr = ue60 && runtime->is_openxr();
    uevr::ue60::GloryFrame glory_frame{};
    const bool had_native_capture = m_scene_capture_generation != 0;
    auto missing_slate = uevr::ue60::MissingSlate::Legacy;
    if (ue60) {
        auto* const rtm = ffsr->get_render_target_manager();
        uint64_t generation{};
        const bool owned = rtm->try_get_ue60_slate_ui_native(ui_target, ue60_ui, generation);
        if (!owned && ui_target && ui_target != rtm->get_render_target()) {
            ue60_ui = static_cast<ID3D12Resource*>(ui_target->get_native_resource());
        }
        if (ue60_ui.Get() == backbuffer.Get() || ue60_ui.Get() == real_backbuffer.Get() ||
            ue60_ui.Get() == m_scene_capture_tex.texture.Get()) { ue60_ui.Reset(); }

        if (ue60_openxr) {
            namespace recovery = uevr::ue60;
            if (!ue60_ui) { missing_slate = recovery::missing_slate(owned, generation); }
            const bool recover = missing_slate == recovery::MissingSlate::RecoverPublished;
            const bool rebind = backbuffer.Get() != real_backbuffer.Get() && !use_stable_external_backbuffer_copy &&
                (m_backbuffer_copy.texture || recovery::replacing_borrowed_scene(
                    m_game_tex.texture.Get(), backbuffer.Get(), texture_context_has_views(m_game_tex)));
            const bool replace_ui = recover || (m_game_ui_tex.texture && m_game_ui_tex.texture.Get() != ue60_ui.Get());
            const auto pending = recovery::pending_target(rebind, replace_ui, ue60_retired);
            if (pending != recovery::PendingTarget::None) {
                vr->m_openxr->close_synced_frame_without_layers(pending == recovery::PendingTarget::Scene
                    ? "ue6_scene_retirement" : "ue6_slate_retirement");
                return vr::VRCompositorError_None;
            }
            if (recover && rtm->request_ue60_ui_recovery(generation)) {
                SPDLOG_INFO_EVERY_N_SEC(2, "[UE6][Glory][SlateUI] Requested dedicated-only recovery for generation {}", generation);
            }
            if (owned && (m_glory_slate_warmup.pending() || ue60_ui)) {
                const bool eligible = !recover && ffsr->ue6_native_fix_supported() &&
                    !vr->is_using_mono() && !vr->is_mono_transition_pending() && !vr->is_dibr_rendering_method_selected() &&
                    vr->is_using_native_stereo() && !is_actually_afr && !vr->is_using_2d_screen() &&
                    vr->is_gui_enabled() && !vr->m_disable_overlay && !vr->is_stereo_emulation_enabled() &&
                    !vr->is_splitscreen_compatibility_enabled() && !vr->is_extreme_compatibility_mode_enabled() &&
                    !vr->is_sceneview_compatibility_enabled() && !suppress_scene_copy && !suppress_ui_copy &&
                    !vr->m_native_stereo_fix_texture_array_submit->value() &&
                    !vr->m_native_stereo_fix_async_openxr_wait->value() && !vr->m_native_openxr_wait_only->value();
                if (m_glory_slate_warmup.pending() &&
                    m_glory_slate_warmup.defer(eligible, ue60_ui.Get() != nullptr, GetTickCount64())) {
                    vr->m_openxr->close_synced_frame_without_layers("glory_slate_warmup");
                    return vr::VRCompositorError_None;
                }
                if (eligible && ue60_ui && !rebind && !replace_ui && !vr->is_depth_enabled() &&
                    !use_stable_external_backbuffer_copy && !debug_disable_depth_submit &&
                    backbuffer.Get() != real_backbuffer.Get() && backbuffer.Get() == m_game_tex.texture.Get() &&
                    scene_source_state == D3D12_RESOURCE_STATE_RENDER_TARGET) {
                    glory_frame.ui_generation = generation;
                    glory_frame.scene = reinterpret_cast<uintptr_t>(backbuffer.Get());
                }
            }
        }
    }
    const auto native_ui_resource = [&]() -> ID3D12Resource* {
        if (ue60) { return ue60_ui.Get(); }
        if (sdk::galactic_racer::current_game() && g_framework->is_dx12()) {
            return swgr_ui_snapshot && swgr_ui_snapshot->device_identity == reinterpret_cast<uintptr_t>(device)
                ? swgr_ui_snapshot->resource.Get() : nullptr;
        }
        if (uevr::nascar::is_target()) { return nascar_ui_snapshot ? nascar_ui_snapshot->resource.Get() : nullptr; }
        ID3D12Resource* native{};
        if (ffsr->get_render_target_manager()->try_get_sw_zero_company_pinned_ui_resource(ui_target, native)) {
            return native;
        }
        if (pre57_ui_handled) { return pre57_ui_native.Get(); }
        return ui_target ? static_cast<ID3D12Resource*>(ui_target->get_native_resource()) : nullptr;
    };

    // Mono copies this Present's producer, not the preceding Present counter
    // used by the historical Native Fix/AFR capture contracts.
    const auto frame_count = vr->is_using_mono() ? vr->m_frame_count : vr->m_render_frame_count;
    namespace frame_diag = uevr::native_frame;
    frame_diag::Ticket native_frame_ticket{};
    namespace stalker = uevr::stalker2_native;
    const bool stalker_requested = vr->is_stalker2_native_fix_experiment_enabled();
    const bool stalker_openvr_requested = vr->is_stalker2_openvr_pair_experiment_enabled();
    ffsr->sync_stalker2_native_experiment(stalker_requested || stalker_openvr_requested);
    if (!stalker_openvr_requested && m_stalker2_openvr_was_enabled) {
        m_stalker2_openvr_pair = {};
        m_stalker2_openvr_established_epoch = 0;
    }
    m_stalker2_openvr_was_enabled = stalker_openvr_requested;
    if (stalker_requested || m_stalker2_pair_was_enabled) {
        vr->get_openxr_runtime()->set_stalker2_pair_submit(std::nullopt);
        if (!stalker_requested) { m_stalker2_pair_cache.invalidate(); m_stalker2_established_epoch = 0; }
    }
    m_stalker2_pair_was_enabled = stalker_requested;
    uint32_t stalker_frame{};
    D3D12_RESOURCE_DESC stalker_output_desc{};
    bool stalker_exact = false;
    if (stalker_requested && ffsr->stalker2_native_capability()) {
        const auto xr = vr->get_openxr_runtime();
        const auto capture = ffsr->get_render_target_manager()->get_scene_capture_target_snapshot();
        ComPtr<ID3D12Resource> right;
        if (capture) { capture->native_resource.As(&right); }
        bool has_rhi_frame = false;
        {
            std::scoped_lock poses_lock{xr->sync_assignment_mtx};
            stalker_frame = xr->internal_render_frame_count;
            has_rhi_frame = xr->has_render_frame_count;
        }
        std::scoped_lock copies_lock{m_openxr.mtx};
        const auto output = m_openxr.contexts.find(static_cast<uint32_t>(runtimes::OpenXR::SwapchainIndex::DOUBLE_WIDE));
        const auto queue = g_framework->get_d3d12_hook()->get_command_queue();
        if (output != m_openxr.contexts.end() && !output->second.textures.empty() &&
            output->second.textures[0].texture && queue && queue->GetDesc().Type == D3D12_COMMAND_LIST_TYPE_DIRECT &&
            queue == m_openxr.binding.queue && device == m_openxr.binding.device &&
            stalker::on_device(output->second.textures[0].texture, device)) {
            stalker_output_desc = output->second.textures[0].texture->GetDesc();
            stalker_exact = has_rhi_frame &&
                stalker::pair_sources(device, m_game_tex.texture.Get(), right.Get(), stalker_output_desc,
                    m_backbuffer_size[0] / 2, m_backbuffer_size[1]);
        }
    }
    if (!stalker_exact && stalker_requested) { m_stalker2_pair_cache.invalidate(); m_stalker2_established_epoch = 0; }
    const bool probe_native_fix_submit_guard = openxr_runtime != nullptr &&
        openxr_runtime->guard_native_fix_stereo_submit.load(std::memory_order_relaxed) &&
        vr->is_native_stereo_fix_enabled() && vr->is_using_native_stereo() && !is_actually_afr &&
        !vr->is_using_mono() && !vr->is_mono_transition_pending() && !vr->is_dibr_rendering_method_selected() &&
        !vr->is_using_2d_screen() && !vr->is_stereo_emulation_enabled() && !vr->is_splitscreen_compatibility_enabled() &&
        !vr->is_sceneview_compatibility_enabled() && !stalker_requested && !use_stable_external_backbuffer_copy &&
        !vr->m_native_stereo_fix_texture_array_submit->value() && !vr->m_native_stereo_fix_async_openxr_wait->value() &&
        !vr->m_native_openxr_wait_only->value() && !vr->m_compatibility_dispatch_world_locked_movies->value() &&
        !openxr_runtime->push_dummy_projection && !openxr_runtime->is_everspace2_coherent_submit_active() &&
        !suppress_scene_copy && !suppress_ui_copy && !debug_disable_depth_submit;
    const bool openvr_native_submit_guard = runtime->is_openvr() && vr->is_native_stereo_fix_enabled() &&
        vr->is_using_native_stereo() && !is_actually_afr && !vr->is_using_2d_screen() &&
        !vr->is_extreme_compatibility_mode_enabled() && !vr->is_splitscreen_compatibility_enabled() &&
        !vr->is_stereo_emulation_enabled() && !vr->is_sceneview_compatibility_enabled() &&
        !stalker_openvr_requested && (sdk::ue59::reviewed_runtime() || is_dune_awakening_current_game() ||
            is_pbz_ue574_dx12_current_game() || is_paradox_drive_ue58_dx12_current_game());
    uevr::openxr_submit_guard::StaleCapture stale_native_capture{};
    auto native_stereo_packet = ffsr != nullptr && !vr->is_using_mono()
        ? stalker_exact ? ffsr->get_stalker2_native_packet(stalker_frame, &native_frame_ticket)
            : ffsr->get_native_stereo_frame_packet_for_submit(frame_count, frame_diag::Backend::d3d12, &native_frame_ticket,
                (probe_native_fix_submit_guard || openvr_native_submit_guard) ? &stale_native_capture : nullptr)
        : nullptr;
    if (stalker_exact && !native_stereo_packet && m_stalker2_established_epoch != ffsr->stalker2_native_epoch()) {
        // Do not activate a new acceptance policy until one exact transaction
        // has actually submitted. Unsupported/unproven cadence stays unchanged.
        stalker_exact = false;
        native_stereo_packet = ffsr->get_native_stereo_frame_packet_for_submit(
            frame_count, frame_diag::Backend::d3d12, &native_frame_ticket);
    }
    bool stalker_openvr_exact = false;
    bool stalker_openvr_frame_proven = false;
    uint32_t stalker_openvr_frame{};
    if (stalker_openvr_requested) {
        auto* openvr = static_cast<runtimes::OpenVR*>(runtime);
        const auto epoch = ffsr->stalker2_native_epoch();
        if (ffsr->stalker2_native_capability()) {
            std::shared_lock lock{openvr->pose_mtx, std::try_to_lock};
            if (lock && openvr->has_render_frame_count) {
                stalker_openvr_frame = openvr->internal_render_frame_count;
                stalker_openvr_frame_proven = openvr->exact_pose_unsafe(stalker_openvr_frame).has_value();
            }
        }
        frame_diag::Ticket exact_ticket{};
        auto exact = stalker_openvr_frame_proven
            ? ffsr->get_stalker2_native_packet(stalker_openvr_frame, &exact_ticket) : nullptr;
        stalker_openvr_exact = uevr::openvr_resources::use_exact_pair(true, exact && exact->stalker_openvr_pose,
            m_stalker2_openvr_established_epoch, epoch);
        if (stalker_openvr_exact) {
            // Lock contention or an exhausted reuse window is not permission
            // to copy an unpaired right half within an established epoch.
            native_stereo_packet = std::move(exact);
            native_frame_ticket = exact_ticket;
        } else {
            m_stalker2_openvr_pair = {};
            m_stalker2_openvr_established_epoch = 0;
        }
    }
    auto* const native_stereo_hook = ffsr.get();
    const auto record_native_submit = [&](frame_diag::Runtime api, frame_diag::Stage stage,
        int32_t result = 0, uint8_t eye = 2, uint8_t call = 0) {
        if (native_frame_ticket && !glory_frame.bridge && native_stereo_packet != nullptr && native_stereo_hook != nullptr) {
            native_stereo_hook->record_native_frame_stage(*native_stereo_packet, native_frame_ticket,
                frame_diag::Backend::d3d12, api, stage, result, eye, call);
        }
    };

    if (native_stereo_packet != nullptr &&
        vr->is_using_native_stereo() && vr->is_native_stereo_fix_enabled() &&
        (runtime->is_openxr() || runtime->is_openvr()) && !vr->is_extreme_compatibility_mode_enabled() &&
        (is_pbz_ue574_dx12_current_game() || is_paradox_drive_ue58_dx12_current_game()))
    {
        const bool descriptor_valid =
            scene_source_desc.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE2D &&
            scene_source_desc.DepthOrArraySize == 1 && scene_source_desc.MipLevels == 1 &&
            scene_source_desc.SampleDesc.Count == 1 && scene_source_desc.SampleDesc.Quality == 0 &&
            (scene_source_desc.Flags & D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET) != 0 &&
            (scene_source_desc.Flags & D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL) == 0 &&
            (scene_source_desc.Format == DXGI_FORMAT_B8G8R8A8_TYPELESS ||
             scene_source_desc.Format == DXGI_FORMAT_B8G8R8A8_UNORM);
        const auto action = uevr::native_stereo_copy::copy_extent_action({
            true, backbuffer.Get() != real_backbuffer.Get(), descriptor_valid,
            scene_source_desc.Width, scene_source_desc.Height,
            m_backbuffer_size[0], m_backbuffer_size[1],
            static_cast<uint32_t>(vr->get_hmd_width()), static_cast<uint32_t>(vr->get_hmd_height())});
        if (action != uevr::native_stereo_copy::CopyExtentAction::unchanged) {
            ComPtr<ID3D12Device4> source_device{};
            const bool can_rebuild = action == uevr::native_stereo_copy::CopyExtentAction::rebuild &&
                SUCCEEDED(backbuffer->GetDevice(IID_PPV_ARGS(&source_device))) &&
                source_device.Get() == device;
            ffsr->reject_native_stereo_frame_packet(native_stereo_packet->serial, can_rebuild
                ? "Scene extent changed; rebuilding Native Fix copy resources"
                : "Native Fix requires the current packed HMD scene target");
            if (can_rebuild) {
                // Startup/resizing can publish the stereo RT after setup cached
                // the old extent. Rebuild with normal GPU retirement, not a size edit.
                m_force_reset = true;
                SPDLOG_INFO_EVERY_N_SEC(2,
                    "[NativeStereoFix][D3D12] Refreshing cached copy extent {}x{} -> {}x{} before eye submission",
                    m_backbuffer_size[0], m_backbuffer_size[1], scene_source_desc.Width, scene_source_desc.Height);
            } else {
                SPDLOG_INFO_EVERY_N_SEC(2,
                    "[NativeStereoFix][D3D12] Waiting for a packed HMD scene target; source={}x{} format={} expected={}x{}",
                    scene_source_desc.Width, scene_source_desc.Height, uint32_t(scene_source_desc.Format),
                    uint64_t{static_cast<uint32_t>(vr->get_hmd_width())} * 2, vr->get_hmd_height());
            }
            close_openxr_setup_failure_frame();
            return vr::VRCompositorError_None;
        }
    }

    const auto real_backbuffer_copy_needs_setup = [&]() {
        if (backbuffer.Get() != real_backbuffer.Get() ||
            m_game_tex.texture.Get() == nullptr ||
            m_backbuffer_copy.texture.Get() == nullptr) {
            return backbuffer.Get() == real_backbuffer.Get();
        }

        const auto real_desc = real_backbuffer->GetDesc();
        const auto copy_desc = m_backbuffer_copy.texture->GetDesc();
        const auto game_desc = m_game_tex.texture->GetDesc();
        return copy_desc.Width != real_desc.Width ||
            copy_desc.Height != real_desc.Height ||
            copy_desc.Format != real_desc.Format ||
            game_desc.Width != real_desc.Width ||
            game_desc.Height != real_desc.Height;
    }();

    if (real_backbuffer_copy_needs_setup) {
        if (ue60_openxr && (m_game_tex.texture || m_backbuffer_copy.texture) && !ue60_retired()) {
            vr->m_openxr->close_synced_frame_without_layers("ue6_scene_retirement");
            return vr::VRCompositorError_None;
        }
        spdlog::info("[VR] Setting up game texture as copy of backbuffer");

        if (dune_use_final_present_backbuffer && m_game_tex.texture.Get() != nullptr) {
            for (auto& commands : m_game_tex_commands) {
                commands.wait(INFINITE);
            }

            if (runtime->is_openxr()) {
                m_openxr.wait_for_all_copies();
            }

            m_game_tex.reset();
        }
        
        ComPtr<ID3D12Resource> backbuffer_copy{};
        D3D12_HEAP_PROPERTIES heap_props{};
        heap_props.Type = D3D12_HEAP_TYPE_DEFAULT;
        heap_props.CPUPageProperty = D3D12_CPU_PAGE_PROPERTY_UNKNOWN;
        heap_props.MemoryPoolPreference = D3D12_MEMORY_POOL_UNKNOWN;

        auto desc = backbuffer->GetDesc();
        desc.Flags |= D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
        desc.Flags &= ~D3D12_RESOURCE_FLAG_DENY_SHADER_RESOURCE;

        m_backbuffer_copy.reset();

        ComPtr<ID3D12Resource> backbuffer_copy2{};

        if (FAILED(device->CreateCommittedResource(&heap_props, D3D12_HEAP_FLAG_NONE, &desc, D3D12_RESOURCE_STATE_RENDER_TARGET, nullptr, IID_PPV_ARGS(&backbuffer_copy2)))) {
            spdlog::error("[VR] Failed to create backbuffer copy.");
            if (ue60_openxr) { close_openxr_setup_failure_frame(); }
            return vr::VRCompositorError_None;
        }

        if (!m_backbuffer_copy.setup(device, backbuffer_copy2.Get(), std::nullopt, std::nullopt, L"Backbuffer Copy")) {
            spdlog::error("[VR] Failed to fully setup backbuffer copy.");
            m_backbuffer_copy.reset();
            if (ue60_openxr) {
                close_openxr_setup_failure_frame();
                return vr::VRCompositorError_None;
            }
        }

        desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM; // UE backbuffer is not VR compatible, so we need to copy it to a new texture with this one.

        if (FAILED(device->CreateCommittedResource(&heap_props, D3D12_HEAP_FLAG_NONE, &desc, D3D12_RESOURCE_STATE_RENDER_TARGET, nullptr, IID_PPV_ARGS(&backbuffer_copy)))) {
            spdlog::error("[VR] Failed to create backbuffer copy.");
            if (ue60_openxr) {
                m_backbuffer_copy.reset();
                close_openxr_setup_failure_frame();
            }
            return vr::VRCompositorError_None;
        }

        if (!m_game_tex.setup(device, backbuffer_copy.Get(), DXGI_FORMAT_B8G8R8A8_UNORM, DXGI_FORMAT_B8G8R8A8_UNORM, L"Game Texture")) {
            spdlog::error("[VR] Failed to fully setup game texture.");
            m_game_tex.reset();
            if (ue60_openxr) {
                m_backbuffer_copy.reset();
                close_openxr_setup_failure_frame();
                return vr::VRCompositorError_None;
            }
        } else {
            for (auto& commands : m_game_tex_commands) {
                commands.setup(L"Game Texture Commands");
            }
        }
    } else if (backbuffer.Get() != real_backbuffer.Get() &&
               (is_sw_zero_company_ue56_external_backbuffer || is_swgr_scene_conversion)) {
        const auto source_desc = backbuffer->GetDesc();
        const auto source_view_format = concrete_color_view_format_for_resource(source_desc.Format);
        const auto conversion_label = is_swgr_scene_conversion ? "SWGR UE5.7.4" : "SWZeroCompany UE5.6";
        const bool source_is_valid_r10 =
            source_desc.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE2D &&
            source_desc.Width > 0 &&
            source_desc.Height > 0 &&
            source_desc.DepthOrArraySize == 1 &&
            source_desc.MipLevels == 1 &&
            source_desc.SampleDesc.Count == 1 &&
            (source_desc.Format == DXGI_FORMAT_R10G10B10A2_TYPELESS ||
             source_desc.Format == DXGI_FORMAT_R10G10B10A2_UNORM) &&
            source_view_format == DXGI_FORMAT_R10G10B10A2_UNORM &&
            (source_desc.Flags & D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET) != 0 &&
            (source_desc.Flags & D3D12_RESOURCE_FLAG_DENY_SHADER_RESOURCE) == 0;

        const bool source_is_valid_swgr = is_swgr_scene_conversion && source_view_format &&
            uevr::swgr::valid_scene({source_desc.Width, source_desc.Height, uint32_t(source_desc.Dimension),
                uint32_t(source_desc.Format), uint32_t(source_desc.Flags), source_desc.SampleDesc.Count,
                source_desc.SampleDesc.Quality, source_desc.DepthOrArraySize, source_desc.MipLevels},
                vr->get_hmd_width() * 2u, vr->get_hmd_height());
        if (is_swgr_scene_conversion ? !source_is_valid_swgr : !source_is_valid_r10) {
            SPDLOG_ERROR_EVERY_N_SEC(
                1,
                "[{}][D3D12] Refusing scene conversion because the validated color viewport contract failed "
                "[{}x{} depth={} mips={} samples={} fmt={} flags=0x{:x}]",
                conversion_label,
                source_desc.Width,
                source_desc.Height,
                source_desc.DepthOrArraySize,
                source_desc.MipLevels,
                source_desc.SampleDesc.Count,
                static_cast<uint32_t>(source_desc.Format),
                static_cast<uint32_t>(source_desc.Flags));
            m_skip_spectator_view_for_volatile_external_rt = true;
            return vr::VRCompositorError_None;
        }

        auto converted_desc = source_desc;
        converted_desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        converted_desc.Flags |= D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
        converted_desc.Flags &= ~D3D12_RESOURCE_FLAG_DENY_SHADER_RESOURCE;

        auto snapshot_desc = source_desc;
        snapshot_desc.Flags |= D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
        snapshot_desc.Flags &= ~D3D12_RESOURCE_FLAG_DENY_SHADER_RESOURCE;

        const bool source_needs_setup =
            m_sw_zero_company_scene_source_tex.texture.Get() != backbuffer.Get() ||
            !texture_context_has_views(m_sw_zero_company_scene_source_tex);
        const bool snapshot_needs_setup =
            m_sw_zero_company_scene_snapshot_tex.texture.Get() == nullptr ||
            !shf_texture_desc_matches(
                m_sw_zero_company_scene_snapshot_tex.texture->GetDesc(),
                snapshot_desc) ||
            !texture_context_has_views(m_sw_zero_company_scene_snapshot_tex);
        const bool output_needs_setup =
            m_game_tex.texture.Get() == nullptr ||
            !shf_texture_desc_matches(m_game_tex.texture->GetDesc(), converted_desc) ||
            !texture_context_has_views(m_game_tex);

        if (source_needs_setup || snapshot_needs_setup || output_needs_setup) {
            // The source descriptors are referenced by our conversion command
            // lists, while the owned snapshot and converted output can still be
            // in an OpenXR copy. Drain all users before replacing any context.
            if (is_swgr_scene_conversion) {
                if (!shf_scene_consumers_retired(true)) {
                    SPDLOG_WARNING_EVERY_N_SEC(2, "[SWGR][D3D12] Keeping previous conversion resources until all consumers retire");
                    return vr::VRCompositorError_None;
                }
            } else {
                for (auto& commands : m_game_tex_commands) {
                    if (commands.ready()) { commands.wait(INFINITE); }
                }
                if (runtime->is_openxr()) { m_openxr.wait_for_all_copies(); }
            }

            m_sw_zero_company_scene_source_tex.reset();
            m_sw_zero_company_scene_snapshot_tex.reset();
            m_game_tex.reset();

            if (!m_sw_zero_company_scene_source_tex.setup(
                    device,
                    backbuffer.Get(),
                    *source_view_format,
                    *source_view_format,
                    is_swgr_scene_conversion ? L"SWGR Color Scene Source" : L"SWZeroCompany UE5.6 R10 Scene Source"))
            {
                SPDLOG_ERROR(
                    "[{}][D3D12] Failed to create validated color scene-source descriptors", conversion_label);
                m_sw_zero_company_scene_source_tex.reset();
                return vr::VRCompositorError_None;
            }

            D3D12_HEAP_PROPERTIES heap_props{};
            heap_props.Type = D3D12_HEAP_TYPE_DEFAULT;
            heap_props.CPUPageProperty = D3D12_CPU_PAGE_PROPERTY_UNKNOWN;
            heap_props.MemoryPoolPreference = D3D12_MEMORY_POOL_UNKNOWN;

            ComPtr<ID3D12Resource> scene_snapshot{};
            if (FAILED(device->CreateCommittedResource(
                    &heap_props,
                    D3D12_HEAP_FLAG_NONE,
                    &snapshot_desc,
                    ENGINE_SRC_COLOR,
                    nullptr,
                    IID_PPV_ARGS(&scene_snapshot))) ||
                scene_snapshot == nullptr)
            {
                SPDLOG_ERROR(
                    "[{}][D3D12] Failed to create owned R10 scene snapshot [{}x{}]",
                    conversion_label,
                    snapshot_desc.Width,
                    snapshot_desc.Height);
                m_sw_zero_company_scene_source_tex.reset();
                return vr::VRCompositorError_None;
            }

            if (!m_sw_zero_company_scene_snapshot_tex.setup(
                    device,
                    scene_snapshot.Get(),
                    *source_view_format,
                    *source_view_format,
                    is_swgr_scene_conversion ? L"SWGR Owned Color Scene Snapshot" : L"SWZeroCompany UE5.6 Owned R10 Scene Snapshot"))
            {
                SPDLOG_ERROR(
                    "[{}][D3D12] Failed to setup owned color scene snapshot", conversion_label);
                m_sw_zero_company_scene_source_tex.reset();
                m_sw_zero_company_scene_snapshot_tex.reset();
                return vr::VRCompositorError_None;
            }

            ComPtr<ID3D12Resource> converted_scene{};
            if (FAILED(device->CreateCommittedResource(
                    &heap_props,
                    D3D12_HEAP_FLAG_NONE,
                    &converted_desc,
                    ENGINE_SRC_COLOR,
                    nullptr,
                    IID_PPV_ARGS(&converted_scene))) ||
                converted_scene == nullptr)
            {
                SPDLOG_ERROR(
                    "[{}][D3D12] Failed to create owned BGRA scene-conversion texture [{}x{}]",
                    conversion_label,
                    converted_desc.Width,
                    converted_desc.Height);
                m_sw_zero_company_scene_source_tex.reset();
                m_sw_zero_company_scene_snapshot_tex.reset();
                return vr::VRCompositorError_None;
            }

            if (!m_game_tex.setup(
                    device,
                    converted_scene.Get(),
                    DXGI_FORMAT_B8G8R8A8_UNORM,
                    DXGI_FORMAT_B8G8R8A8_UNORM,
                    is_swgr_scene_conversion ? L"SWGR BGRA Scene Conversion" : L"SWZeroCompany UE5.6 BGRA Scene Conversion"))
            {
                SPDLOG_ERROR(
                    "[{}][D3D12] Failed to setup owned BGRA scene-conversion texture", conversion_label);
                m_sw_zero_company_scene_source_tex.reset();
                m_sw_zero_company_scene_snapshot_tex.reset();
                m_game_tex.reset();
                return vr::VRCompositorError_None;
            }

            for (auto& commands : m_game_tex_commands) {
                if (!commands.ready()) {
                    commands.setup(is_swgr_scene_conversion ? L"SWGR Scene Conversion Commands" : L"SWZeroCompany UE5.6 Scene Conversion Commands");
                }
            }

            SPDLOG_WARN(
                "[{}][D3D12] Rebuilt owned color snapshot and BGRA scene conversion [{}x{} src_fmt={} dst_fmt={}]",
                conversion_label,
                source_desc.Width,
                source_desc.Height,
                static_cast<uint32_t>(source_desc.Format),
                static_cast<uint32_t>(converted_desc.Format));
        }

        const auto idx = swapchain->GetCurrentBackBufferIndex() % m_game_tex_commands.size();
        auto& command_ctx = m_game_tex_commands[idx];
        if (m_sw_zero_company_scene_conversion_batch == nullptr ||
            !command_ctx.ready() ||
            !texture_context_has_views(m_sw_zero_company_scene_source_tex) ||
            !texture_context_has_views(m_sw_zero_company_scene_snapshot_tex) ||
            !texture_context_has_views(m_game_tex))
        {
            SPDLOG_ERROR_EVERY_N_SEC(
                1,
                "[{}][D3D12] Color-to-BGRA conversion is not ready; refusing an incompatible fallback copy",
                conversion_label);
            return vr::VRCompositorError_None;
        }

        if (is_swgr_scene_conversion) {
            if (!command_ctx.wait(INFINITE)) { return vr::VRCompositorError_None; }
            m_swgr_scene_copy_sources[idx] = backbuffer;
        } else { command_ctx.wait(INFINITE); }
        command_ctx.copy(
            m_sw_zero_company_scene_source_tex.texture.Get(),
            m_sw_zero_company_scene_snapshot_tex.texture.Get(),
            ENGINE_SRC_COLOR,
            ENGINE_SRC_COLOR);
        const float opaque_black[4]{0.0f, 0.0f, 0.0f, 1.0f};
        command_ctx.clear_rtv(m_game_tex, opaque_black, ENGINE_SRC_COLOR);
        d3d12::render_srv_to_rtv(
            m_sw_zero_company_scene_conversion_batch.get(),
            command_ctx.cmd_list.Get(),
            m_sw_zero_company_scene_snapshot_tex,
            m_game_tex,
            ENGINE_SRC_COLOR,
            ENGINE_SRC_COLOR);
        command_ctx.execute();

        SPDLOG_INFO_ONCE(
            "[{}][D3D12] Snapshotted the scene target before BGRA conversion for HMD/mirror/OpenXR",
            conversion_label);

        m_skip_spectator_view_for_volatile_external_rt = false;
        backbuffer = m_game_tex.texture;
        scene_source_state = ENGINE_SRC_COLOR;
    } else if (backbuffer.Get() != real_backbuffer.Get() && (is_shf_external_backbuffer || m_game_tex.texture.Get() != backbuffer.Get() || !texture_context_has_views(m_game_tex))) {
        log_shf_texture_source_observation(backbuffer.Get(), real_backbuffer.Get(), m_game_tex.texture.Get(), frame_count);

        if (is_swgr_external_backbuffer || is_nascar_external_backbuffer || is_shf_external_backbuffer ||
            is_dead_island_2_ue425_external_backbuffer ||
            is_stalker2_ue55_synced_external_backbuffer)
        {
            const auto source_desc = backbuffer->GetDesc();
#if defined(UEVR_ENABLE_QUAD_VIEWS)
            if (quad_shf_copy && (m_quad_shf_copy.fault || !command_queue ||
                command_queue != m_openxr.binding.queue || device != m_openxr.binding.device)) {
                close_openxr_setup_failure_frame();
                return vr::VRCompositorError_None;
            }
#endif
            const auto needs_copy_texture =
                m_game_tex.texture.Get() == nullptr ||
#if defined(UEVR_ENABLE_QUAD_VIEWS)
                (quad_shf_copy && (m_game_tex.texture != m_quad_shf_copy.destination ||
                    m_quad_shf_copy.queue.Get() != command_queue)) ||
#endif
                !shf_texture_desc_matches(m_game_tex.texture->GetDesc(), source_desc) ||
                (is_stalker2_ue55_synced_external_backbuffer &&
                 m_game_tex.texture.Get() == real_backbuffer.Get());

            if (needs_copy_texture) {
                if (is_swgr_external_backbuffer && m_game_tex.texture && !shf_scene_consumers_retired(true)) {
                    SPDLOG_WARNING_EVERY_N_SEC(2, "[SWGR][D3D12] Keeping stable scene resource until all consumers retire");
                    return vr::VRCompositorError_None;
                }
                if (is_shf_external_backbuffer && m_game_tex.texture != nullptr && !shf_scene_consumers_retired(true)) {
                    SPDLOG_WARNING_EVERY_N_SEC(2, "[SHf][D3D12] Deferring stable scene replacement until prior GPU consumers retire");
                    if (runtime->is_openxr() && vr->m_openxr != nullptr) {
                        vr->m_openxr->close_synced_frame_without_layers("shf_scene_retirement_pending");
                    }
                    return vr::VRCompositorError_None;
                }
                if ((is_nascar_external_backbuffer || is_dune_external_backbuffer ||
                     is_dead_island_2_ue425_external_backbuffer ||
                     is_stalker2_ue55_synced_external_backbuffer) &&
                    m_game_tex.texture.Get() != nullptr)
                {
                    // Startup can use a desktop-sized copy before gameplay
                    // publishes its stereo viewport target. Drain consumers
                    // before replacing that owned texture and its descriptors.
                    // Drain every queue that may still reference the old copy
                    // before TextureContext::setup releases its resource and
                    // descriptor heaps.
                    for (auto& commands : m_game_tex_commands) {
                        commands.wait(INFINITE);
                    }

                    if (runtime->is_openxr()) {
                        m_openxr.wait_for_all_copies();
                    }

                    SPDLOG_WARN(
                        "[{}][D3D12] Drained stable-scene GPU users before RT transition [{}x{} fmt={}] -> [{}x{} fmt={}]",
                        stable_external_copy_label,
                        m_game_tex.texture->GetDesc().Width,
                        m_game_tex.texture->GetDesc().Height,
                        (uint32_t)m_game_tex.texture->GetDesc().Format,
                        source_desc.Width,
                        source_desc.Height,
                        (uint32_t)source_desc.Format);
                }

                SPDLOG_WARN("[{}][D3D12] Creating owned stable scene copy for volatile external RT [{}x{} fmt={} flags=0x{:x}]",
                    stable_external_copy_label, source_desc.Width, source_desc.Height, (uint32_t)source_desc.Format, (uint32_t)source_desc.Flags);

                D3D12_HEAP_PROPERTIES heap_props{};
                heap_props.Type = D3D12_HEAP_TYPE_DEFAULT;
                heap_props.CPUPageProperty = D3D12_CPU_PAGE_PROPERTY_UNKNOWN;
                heap_props.MemoryPoolPreference = D3D12_MEMORY_POOL_UNKNOWN;

                auto copy_desc = source_desc;
                copy_desc.Flags |= D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
                copy_desc.Flags &= ~D3D12_RESOURCE_FLAG_DENY_SHADER_RESOURCE;

                ComPtr<ID3D12Resource> stable_copy{};
                const auto needs_concrete_stable_view =
                    is_swgr_external_backbuffer ||
                    is_nascar_external_backbuffer ||
                    is_dune_external_backbuffer ||
                    is_dead_island_2_ue425_external_backbuffer ||
                    is_stalker2_ue55_synced_external_backbuffer;
                const auto concrete_stable_view_format = needs_concrete_stable_view
                    ? concrete_color_view_format_for_resource(copy_desc.Format)
                    : std::optional<DXGI_FORMAT>{DXGI_FORMAT_B8G8R8A8_UNORM};
                const auto stable_rtv_format = concrete_stable_view_format;
                const auto stable_srv_format = concrete_stable_view_format;

                if (needs_concrete_stable_view && concrete_stable_view_format) {
                    SPDLOG_INFO_EVERY_N_SEC(
                        2,
                        "[{}][D3D12] Using concrete view format {} for stable scene copy format {}",
                        stable_external_copy_label,
                        (uint32_t)*concrete_stable_view_format,
                        (uint32_t)copy_desc.Format);
                }

                if (!concrete_stable_view_format) {
                    SPDLOG_ERROR_EVERY_N_SEC(
                        1,
                        "[{}][D3D12] Refusing stable scene copy because resource format {} has no compatible color view",
                        stable_external_copy_label,
                        (uint32_t)copy_desc.Format);
                    m_game_tex.reset();
                    return vr::VRCompositorError_None;
                }

                if (FAILED(device->CreateCommittedResource(&heap_props, D3D12_HEAP_FLAG_NONE, &copy_desc, ENGINE_SRC_COLOR, nullptr, IID_PPV_ARGS(&stable_copy)))) {
                    SPDLOG_ERROR_EVERY_N_SEC(1,
                        "[{}][D3D12] Failed to create owned stable scene copy [{}x{} fmt={} flags=0x{:x}]; keeping volatile RT path disabled for mirror/2D",
                        stable_external_copy_label,
                        copy_desc.Width, copy_desc.Height, (uint32_t)copy_desc.Format, (uint32_t)copy_desc.Flags);
                    m_game_tex.reset();
                } else if (!m_game_tex.setup(device, stable_copy.Get(), stable_rtv_format, stable_srv_format, stable_external_copy_name)) {
                    spdlog::error("[{}][D3D12] Failed to setup owned stable scene copy.", stable_external_copy_label);
                    m_game_tex.reset();
                } else {
#if defined(UEVR_ENABLE_QUAD_VIEWS)
                    if (quad_shf_copy) {
                        m_quad_shf_copy.destination = stable_copy;
                        m_quad_shf_copy.queue = command_queue;
                    }
#endif
                    for (auto& commands : m_game_tex_commands) {
                        if (!commands.ready()) {
                            commands.setup(stable_external_copy_command_name);
                        }
                    }
                }
            }

            if (m_game_tex.texture.Get() != nullptr) {
                const auto idx = swapchain->GetCurrentBackBufferIndex() % m_game_tex_commands.size();
                auto& command_ctx = m_game_tex_commands[idx];

                if (!command_ctx.ready()) {
                    command_ctx.setup(stable_external_copy_command_name);
                }

                if (quad_shf_copy && (!command_ctx.ready() || command_ctx.has_commands ||
                    backbuffer.Get() == m_game_tex.texture.Get() || command_ctx.fence_value >= UINT64_MAX - 1)) {
                    close_openxr_setup_failure_frame();
                    return vr::VRCompositorError_None;
                }
                if (command_ctx.ready()) {
                    const bool retired = command_ctx.wait(INFINITE);
                    if (is_nascar_external_backbuffer || is_swgr_external_backbuffer) {
                        if (!retired) { return vr::VRCompositorError_None; }
                        // The RHI owner may retire on resize after recording our
                        // copy. Keep its native resource until this slot's fence.
                        if (is_swgr_external_backbuffer) { m_swgr_scene_copy_sources[idx] = backbuffer; }
                        else { m_nascar_scene_copy_sources[idx] = backbuffer; }
                    }
#if defined(UEVR_ENABLE_QUAD_VIEWS)
                    if (quad_shf_copy) {
                        if (!retired || !command_ctx.ready() || command_ctx.waiting_for_fence) {
                            close_openxr_setup_failure_frame();
                            return vr::VRCompositorError_None;
                        }
                        // Retain the actual input until this allocator retires. A
                        // signal failure is not proof that the GPU did no work.
                        m_quad_shf_copy.sources[idx] = backbuffer;
                    }
                    const auto before_copy = command_ctx.fence_value;
#endif
                    command_ctx.copy(backbuffer.Get(), m_game_tex.texture.Get(), ENGINE_SRC_COLOR, ENGINE_SRC_COLOR);
#if defined(UEVR_ENABLE_QUAD_VIEWS)
                    if (quad_shf_copy) {
                        const bool recorded = command_ctx.has_commands;
                        command_ctx.execute(m_quad_shf_copy.queue.Get());
                        if (!uevr::native_array::copy_enqueued(recorded, command_ctx.ready(),
                            command_ctx.waiting_for_fence, before_copy, command_ctx.fence_value)) {
                            m_quad_shf_copy.fault = true;
                            close_openxr_setup_failure_frame();
                            return vr::VRCompositorError_None;
                        }
                        stable_scene.queue = reinterpret_cast<uintptr_t>(m_quad_shf_copy.queue.Get());
                        stable_scene.destination = reinterpret_cast<uintptr_t>(m_quad_shf_copy.destination.Get());
                        stable_scene.ordered = (verified_input || verified_movie_input) &&
                            handoff_state == volatile_external_source_state;
                    } else
#endif
                    { command_ctx.execute(); }

                    if (!is_shf_external_backbuffer || shf_texture_diagnostics_enabled()) {
                        SPDLOG_INFO_EVERY_N_SEC(2,
                            "[{}][D3D12] Copied volatile external RT into owned stable scene texture for HMD{}",
                            stable_external_copy_label,
                            (is_swgr_external_backbuffer || is_nascar_external_backbuffer || is_dune_external_backbuffer ||
                             is_dead_island_2_ue425_external_backbuffer ||
                             is_stalker2_ue55_synced_external_backbuffer)
                                ? "/mirror/2D using SRVMask source state"
                                : "/mirror/2D");
                    }

                    // Spectator and HMD consumers read the owned texture, never the
                    // engine's volatile viewport target.
                    m_skip_spectator_view_for_volatile_external_rt = false;
                    backbuffer = m_game_tex.texture;
                    scene_source_state = ENGINE_SRC_COLOR;
                }
            }

            if (m_game_tex.texture.Get() == nullptr) {
                if (quad_shf_copy) {
                    close_openxr_setup_failure_frame();
                    return vr::VRCompositorError_None;
                }
                if (is_swgr_external_backbuffer || is_nascar_external_backbuffer || is_dune_external_backbuffer ||
                    is_dead_island_2_ue425_external_backbuffer ||
                    is_stalker2_ue55_synced_external_backbuffer)
                {
                    SPDLOG_ERROR_EVERY_N_SEC(
                        1,
                        "[{}][D3D12] Stable scene copy unavailable; refusing volatile viewport RT reference to avoid stale descriptors",
                        stable_external_copy_label);
                    return vr::VRCompositorError_None;
                }

                SPDLOG_WARNING_EVERY_N_SEC(
                    1,
                    "[{}][D3D12] Stable scene copy unavailable; falling back to volatile external RT reference",
                    stable_external_copy_label);
                scene_source_state = volatile_external_source_state;

                if (!m_game_tex.setup(device, backbuffer.Get(), DXGI_FORMAT_B8G8R8A8_UNORM, DXGI_FORMAT_B8G8R8A8_UNORM, L"Game Texture")) {
                    spdlog::error("[VR] Failed to fully setup fallback game texture reference.");
                    m_game_tex.reset();
                }
            }
        } else {
            spdlog::info("[VR] Setting up game texture as reference to original");

            // Dune's current UE5.2 render target is R10G10B10A2. Forcing a BGRA view
            // on the adopted engine RT can poison D3D12 setup, so let D3D infer the
            // resource's native view format for this borrowed texture.
            const auto borrowed_rtv_format = is_dune_external_backbuffer
                ? (runtime->is_openvr() ? concrete_color_view_format_for_resource(backbuffer->GetDesc().Format) : std::optional<DXGI_FORMAT>{})
                : std::optional<DXGI_FORMAT>{DXGI_FORMAT_B8G8R8A8_UNORM};
            const auto borrowed_srv_format = borrowed_rtv_format;

            if (is_dune_external_backbuffer) {
                const auto borrowed_desc = backbuffer->GetDesc();
                SPDLOG_WARN_ONCE(
                    "[Dune][D3D12] Borrowed viewport RT uses native view format [{}x{} fmt={} flags=0x{:x}]",
                    borrowed_desc.Width,
                    borrowed_desc.Height,
                    (uint32_t)borrowed_desc.Format,
                    (uint32_t)borrowed_desc.Flags);
            }

            // A later fallback to a same-size real backbuffer must allocate its
            // own destination, never clear or render into the borrowed scene.
            if (ue60_openxr && m_backbuffer_copy.texture) { m_backbuffer_copy.reset(); }
            if (!m_game_tex.setup(device, backbuffer.Get(), borrowed_rtv_format, borrowed_srv_format, L"Game Texture")) {
                spdlog::error("[VR] Failed to fully setup game texture.");
                m_game_tex.reset();
                if (ue60_openxr) {
                    close_openxr_setup_failure_frame();
                    return vr::VRCompositorError_None;
                }
            }
        }
    }

    bool scene_capture_packet_ready = false;
    const auto retire_native_scene_capture = [&]() {
        if (stalker_requested) { m_stalker2_pair_cache.invalidate(); m_stalker2_established_epoch = 0; }
        if (stalker_openvr_requested) { m_stalker2_openvr_pair = {}; }
        if (m_scene_capture_tex.texture.Get() != nullptr) {
            // The Native Fix source is borrowed by the runtime copy command
            // lists. Retire those GPU users only when the source generation
            // changes; never add a wait to the steady-state frame path.
            if (runtime->is_openxr()) {
                m_openxr.wait_for_all_copies();
            } else if (runtime->is_openvr()) {
                for (auto& texture_ctx : m_openvr.right_eye_tex) {
                    texture_ctx.commands.wait(INFINITE);
                }
            }
        }

        m_scene_capture_tex.reset();
        release_retired_spectator_capture_reads();
        m_scene_capture_generation = 0;
        m_scene_capture_width = 0;
        m_scene_capture_height = 0;
    };

    if (vr->is_native_stereo_fix_enabled() && native_stereo_packet != nullptr) {
        ComPtr<ID3D12Resource> scene_capture_rt{};
        ComPtr<ID3D12Device4> scene_capture_device{};
        const auto capture = native_stereo_packet->capture;
        const auto query_result = capture != nullptr
            ? capture->native_resource.As(&scene_capture_rt)
            : E_NOINTERFACE;
        D3D12_RESOURCE_DESC scene_capture_desc{};

        if (SUCCEEDED(query_result) && scene_capture_rt != nullptr) {
            scene_capture_desc = scene_capture_rt->GetDesc();
            scene_capture_rt->GetDevice(IID_PPV_ARGS(&scene_capture_device));
        }

        const bool bgra_compatible =
            scene_capture_desc.Format == DXGI_FORMAT_B8G8R8A8_TYPELESS ||
            scene_capture_desc.Format == DXGI_FORMAT_B8G8R8A8_UNORM ||
            scene_capture_desc.Format == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB;
        const bool desc_valid =
            scene_capture_rt != nullptr &&
            scene_capture_device.Get() == device &&
            scene_capture_desc.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE2D &&
            bgra_compatible &&
            scene_capture_desc.Width == static_cast<uint64_t>(vr->get_hmd_width()) &&
            scene_capture_desc.Height == static_cast<uint32_t>(vr->get_hmd_height()) &&
            scene_capture_desc.DepthOrArraySize == 1 &&
            scene_capture_desc.MipLevels == 1 &&
            scene_capture_desc.SampleDesc.Count == 1;

        if (is_avowed_current_game()) {
            SPDLOG_INFO_EVERY_N_SEC(
                2,
                "[Avowed][D3D12][NativeStereoFix] Scene capture texture state: generation={} native={} cached={} game_tex={}",
                capture != nullptr ? capture->generation : 0,
                (uintptr_t)scene_capture_rt.Get(),
                (uintptr_t)m_scene_capture_tex.texture.Get(),
                (uintptr_t)m_game_tex.texture.Get());
        }

        if (desc_valid) {
            const auto view_format = scene_capture_desc.Format == DXGI_FORMAT_B8G8R8A8_TYPELESS
                ? DXGI_FORMAT_B8G8R8A8_UNORM
                : scene_capture_desc.Format;

            if (m_scene_capture_generation != capture->generation ||
                m_scene_capture_tex.texture.Get() != scene_capture_rt.Get())
            {
                retire_native_scene_capture();

                if (m_scene_capture_tex.setup(device, scene_capture_rt.Get(), view_format, view_format, L"Native Stereo Scene Capture Texture")) {
                    m_scene_capture_generation = capture->generation;
                    m_scene_capture_width = static_cast<uint32_t>(scene_capture_desc.Width);
                    m_scene_capture_height = scene_capture_desc.Height;
                    spdlog::info(
                        "[NativeStereoFix][D3D12] Accepted scene capture generation {} format {} {}x{}",
                        capture->generation,
                        static_cast<uint32_t>(scene_capture_desc.Format),
                        scene_capture_desc.Width,
                        scene_capture_desc.Height);
                } else {
                    spdlog::error("[NativeStereoFix][D3D12] Failed to set up validated scene capture texture");
                    m_scene_capture_tex.reset();
                }
            }

            scene_capture_packet_ready =
                m_scene_capture_generation == capture->generation &&
                m_scene_capture_tex.texture.Get() == scene_capture_rt.Get();
        } else {
            SPDLOG_WARNING_EVERY_N_SEC(
                2,
                "[NativeStereoFix][D3D12] Rejecting capture generation {} device_match={} dimension={} format={} size={}x{} mips={} array={} samples={}",
                capture != nullptr ? capture->generation : 0,
                scene_capture_device.Get() == device,
                static_cast<uint32_t>(scene_capture_desc.Dimension),
                static_cast<uint32_t>(scene_capture_desc.Format),
                scene_capture_desc.Width,
                scene_capture_desc.Height,
                scene_capture_desc.MipLevels,
                scene_capture_desc.DepthOrArraySize,
                scene_capture_desc.SampleDesc.Count);
        }
    }

    if (native_stereo_packet != nullptr && !scene_capture_packet_ready && native_stereo_hook != nullptr) {
        if (stalker_exact || stalker_openvr_exact) {
            native_stereo_hook->reject_stalker2_native_packet(native_stereo_packet,
                "Stalker exact transaction rejected by D3D12 descriptors");
            m_stalker2_pair_cache.invalidate();
            if (stalker_openvr_exact) { m_stalker2_openvr_pair = {}; }
        } else {
            native_stereo_hook->reject_native_stereo_frame_packet(
                native_stereo_packet->serial,
                "D3D12 rejected the capture resource or its descriptors");
        }
    }

    bool cached_capture_is_current = false;
    if (!scene_capture_packet_ready) {
        // A duplicate Present can occur between engine draws. Preserve the
        // descriptor context across that packet-less call when the target
        // manager still publishes the exact same generation and resource.
        // Submission paths below remain packet-gated, so this only avoids a
        // needless GPU wait and descriptor rebuild on the next valid frame.
        if (native_stereo_packet == nullptr &&
            vr->is_native_stereo_fix_enabled() &&
            m_scene_capture_generation != 0 &&
            m_scene_capture_tex.texture.Get() != nullptr)
        {
            const auto current_capture = ffsr != nullptr
                ? ffsr->get_render_target_manager()->get_scene_capture_target_snapshot()
                : nullptr;
            ComPtr<ID3D12Resource> current_resource{};

            cached_capture_is_current =
                current_capture != nullptr &&
                current_capture->generation == m_scene_capture_generation &&
                SUCCEEDED(current_capture->native_resource.As(&current_resource)) &&
                current_resource.Get() == m_scene_capture_tex.texture.Get();
        }

        if (!cached_capture_is_current) {
            retire_native_scene_capture();
        }

        native_stereo_packet.reset();
    }

    const auto nascar25_native_copy_states = uevr::nascar::title25::native_copy_source_states(
        uevr::nascar::is_title25(), uevr::nascar::title25::is_validated_build(), g_framework->is_dx12(),
        native_stereo_packet != nullptr && vr->is_nascar_native_stereo_fix_requested(),
        is_nascar_external_backbuffer && m_game_tex.texture.Get() != nullptr &&
            backbuffer.Get() == m_game_tex.texture.Get() && scene_source_state == ENGINE_SRC_COLOR);
    if (nascar25_native_copy_states) {
        SPDLOG_INFO_ONCE("[NASCAR25][NativeFix][D3D12] Copying with independent source states: left=SRVMask, right=RENDER_TARGET; restoring both");
    }

    // We need to render the scene capture texture to the right side of the double wide texture
    bool stalker_composed = false;
    auto pre_render = [
        left_source = m_game_tex.texture,
        left_source_state = verified_scene_handoff && m_game_tex.texture.Get() == backbuffer.Get()
            ? handoff_state : D3D12_RESOURCE_STATE_RENDER_TARGET,
        right_source = m_scene_capture_tex.texture,
        left_width = m_backbuffer_size[0] / 2,
        left_height = m_backbuffer_size[1],
        right_width = m_scene_capture_width,
        right_height = m_scene_capture_height,
        nascar25_native_copy_states,
        stalker_exact,
        &stalker_composed,
        native_stereo_packet,
        native_frame_ticket,
        native_stereo_hook](d3d12::CommandContext& commands, ID3D12Resource* render_target) {
        if (render_target == nullptr || left_source == nullptr || right_source == nullptr || native_stereo_packet == nullptr) {
            return;
        }

        D3D12_BOX left_src_box{
            .left = 0,
            .top = 0,
            .front = 0,
            .right = left_width,
            .bottom = left_height,
            .back = 1
        };
        D3D12_BOX right_src_box{
            .left = 0,
            .top = 0,
            .front = 0,
            .right = right_width,
            .bottom = right_height,
            .back = 1
        };

        if (stalker_exact) {
            if (!commands.ready()) { return; }
            ComPtr<ID3D12Device> device;
            if (FAILED(render_target->GetDevice(IID_PPV_ARGS(&device)))) { return; }
            stalker_composed = uevr::stalker2_native::record_pair(commands.cmd_list.Get(), device.Get(),
                left_source.Get(), right_source.Get(), render_target, left_width, left_height);
            if (!stalker_composed) { return; }
            commands.has_commands = true;
        } else if (nascar25_native_copy_states) {
            uevr::nascar::title25::copy_native_eye_pair(commands,
                left_source.Get(), right_source.Get(), render_target,
                left_src_box, right_src_box, left_width, *nascar25_native_copy_states,
                uevr::nascar::title25::NativeCopyLayout::double_wide);
        } else {
            commands.copy_region_stereo(
                left_source.Get(), right_source.Get(), render_target,
                &left_src_box, &right_src_box,
                0, 0, 0, left_width, 0, 0,
                left_source_state,
                D3D12_RESOURCE_STATE_RENDER_TARGET,
                D3D12_RESOURCE_STATE_RENDER_TARGET
            );
        }

        if (native_stereo_hook != nullptr) {
            if (native_frame_ticket) {
                native_stereo_hook->record_native_frame_stage(*native_stereo_packet, native_frame_ticket,
                    frame_diag::Backend::d3d12, frame_diag::Runtime::openxr, frame_diag::Stage::copy_recorded,
                    0, 2, 0, right_source.Get(), render_target);
            }
            if (!stalker_exact) { native_stereo_hook->note_native_stereo_frame_packet_consumed(native_stereo_packet->serial); }
        }
    };

    const auto copy_stalker_pair = [&]() {
        const auto xr = vr->get_openxr_runtime();
        const auto latest = ffsr->stalker2_latest_packet();
        const auto capture = ffsr->get_render_target_manager()->get_scene_capture_target_snapshot();
        stalker::PairIdentity identity{};
        identity.epoch = ffsr->stalker2_native_epoch();
        identity.device = reinterpret_cast<uintptr_t>(device);
        identity.queue = reinterpret_cast<uintptr_t>(m_openxr.binding.queue);
        identity.left = reinterpret_cast<uintptr_t>(m_game_tex.texture.Get());
        identity.right = reinterpret_cast<uintptr_t>(m_scene_capture_tex.texture.Get());
        identity.generation = capture ? capture->generation : 0;
        identity.scene = latest ? reinterpret_cast<uintptr_t>(latest->scene) : 0;
        identity.target = latest ? reinterpret_cast<uintptr_t>(latest->main_target) : 0;
        xr->set_stalker2_pair_submit(runtimes::OpenXR::Stalker2PairSubmit{
            {}, identity.epoch, identity.generation, stalker_frame, false, false});
        const auto now = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count();
        ComPtr<ID3D12Resource> current_right;
        if (capture) { capture->native_resource.As(&current_right); }
        if (!latest || latest->stalker_key.epoch != identity.epoch ||
            latest->capture_generation != identity.generation || current_right.Get() != m_scene_capture_tex.texture.Get() ||
            !stalker::pair_sources(device, m_game_tex.texture.Get(), current_right.Get(), stalker_output_desc,
                m_backbuffer_size[0] / 2, m_backbuffer_size[1])) {
            m_stalker2_pair_cache.invalidate(); return;
        }
        if (native_stereo_packet) {
            if (native_stereo_packet->serial != latest->serial || !stalker::valid_views(native_stereo_packet->stalker_views)) {
                m_stalker2_pair_cache.invalidate(); return;
            }
            m_openxr.retire_stalker2_pair_references();
            auto pair = m_stalker2_pair_cache.prepare(device, m_openxr.binding.queue, stalker_output_desc);
            if (!pair) {
                // No idle owned slot: keep the proven current-pair path, without
                // allocating or freeing resources still referenced by the GPU.
                // An older cached image is no longer the last displayed pair.
                m_stalker2_pair_cache.invalidate();
                bool recorded = false;
                const auto current_copy = [&](d3d12::CommandContext& commands, ID3D12Resource* destination) {
                    const auto current = ffsr->stalker2_latest_packet();
                    if (!commands.ready() || !current || current->serial != native_stereo_packet->serial ||
                        ffsr->stalker2_native_epoch() != identity.epoch) { return; }
                    pre_render(commands, destination);
                    recorded = stalker_composed;
                };
                const bool submitted = m_openxr.copy(static_cast<uint32_t>(runtimes::OpenXR::SwapchainIndex::DOUBLE_WIDE),
                    nullptr, current_copy, std::nullopt, D3D12_RESOURCE_STATE_RENDER_TARGET);
                if (submitted && recorded) {
                    xr->set_stalker2_pair_submit(runtimes::OpenXR::Stalker2PairSubmit{
                        native_stereo_packet->stalker_views, identity.epoch, identity.generation, stalker_frame});
                    ffsr->note_native_stereo_frame_packet_consumed(native_stereo_packet->serial);
                }
                return;
            }
            pair->packet = native_stereo_packet;
            pair->views = native_stereo_packet->stalker_views;
            pair->left = m_game_tex.texture; pair->right = m_scene_capture_tex.texture;
            identity.serial = native_stereo_packet->serial; identity.source_frame = stalker_frame;
            bool recorded = false;
            const auto compose = [&](d3d12::CommandContext& commands, ID3D12Resource* destination) {
                const auto current_packet = ffsr->stalker2_latest_packet();
                if (!destination || !stalker::on_device(destination, device) ||
                    !stalker::same_descriptor(destination->GetDesc(), pair->descriptor) ||
                    ffsr->stalker2_native_epoch() != identity.epoch || !current_packet ||
                    current_packet->serial != native_stereo_packet->serial ||
                    ffsr->get_render_target_manager()->get_scene_capture_generation() != identity.generation) { return; }
                pre_render(commands, destination);
                recorded = stalker_composed && stalker::record_cache_copy(commands.cmd_list.Get(), destination, pair->texture.Get());
            };
            const bool submitted = m_openxr.copy(static_cast<uint32_t>(runtimes::OpenXR::SwapchainIndex::DOUBLE_WIDE),
                nullptr, compose, std::nullopt, D3D12_RESOURCE_STATE_RENDER_TARGET, nullptr, std::nullopt, nullptr, pair);
            const bool current = submitted && recorded && ffsr->stalker2_native_epoch() == identity.epoch &&
                ffsr->get_render_target_manager()->get_scene_capture_generation() == identity.generation;
            m_stalker2_pair_cache.commit(pair, identity, now, current);
            if (current && pair->validity.submitted) {
                m_stalker2_established_epoch = identity.epoch;
                SPDLOG_INFO_EVERY_N_SEC(5, "[Stalker2][NativeFix][ExactPair] Confirmed serial={} primary={} secondary={} consumer={} pose={} epoch={} generation={} queue={:x} device={:x} fence={}",
                    native_stereo_packet->serial, native_stereo_packet->stalker_key.primary,
                    native_stereo_packet->stalker_key.secondary, stalker_frame, native_stereo_packet->stalker_pose_frame,
                    identity.epoch, identity.generation, identity.queue, identity.device, pair->fence_value);
                xr->set_stalker2_pair_submit(runtimes::OpenXR::Stalker2PairSubmit{
                    pair->views, identity.epoch, identity.generation, identity.source_frame});
                ffsr->note_native_stereo_frame_packet_consumed(native_stereo_packet->serial);
            } else { m_stalker2_established_epoch = 0; }
            return;
        }
        auto pair = m_stalker2_pair_cache.reuse(identity, stalker_frame, now, stalker_output_desc);
        if (!pair || !pair->packet) {
            SPDLOG_WARNING_EVERY_N_SEC(2, "[Stalker2][NativeFix][ExactPair] No exact transaction or bounded owned pair; withholding the scene layer, not copying an unpaired eye");
            return;
        }
        const auto source_packet = std::static_pointer_cast<const FFakeStereoRenderingHook::NativeStereoFramePacket>(pair->packet);
        native_stereo_packet = source_packet;
        native_frame_ticket = ffsr->observe_stalker2_native_pair(*source_packet, stalker_frame, true);
        bool recorded = false;
        const auto repeat = [&](d3d12::CommandContext& commands, ID3D12Resource* destination) {
            if (!destination || !stalker::on_device(destination, device) ||
                !stalker::same_descriptor(destination->GetDesc(), pair->descriptor) ||
                ffsr->stalker2_native_epoch() != identity.epoch) { return; }
            commands.copy(pair->texture.Get(), destination, D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_RENDER_TARGET);
            recorded = true;
            ffsr->record_native_frame_stage(*source_packet, native_frame_ticket,
                frame_diag::Backend::d3d12, frame_diag::Runtime::openxr, frame_diag::Stage::copy_recorded,
                0, 2, 0, pair->texture.Get(), destination);
        };
        const bool submitted = m_openxr.copy(static_cast<uint32_t>(runtimes::OpenXR::SwapchainIndex::DOUBLE_WIDE),
            nullptr, repeat, std::nullopt, D3D12_RESOURCE_STATE_RENDER_TARGET, nullptr, std::nullopt, nullptr, pair);
        if (submitted && recorded && ffsr->stalker2_native_epoch() == identity.epoch &&
            ffsr->get_render_target_manager()->get_scene_capture_generation() == identity.generation) {
            ++pair->validity.reuses;
            xr->set_stalker2_pair_submit(runtimes::OpenXR::Stalker2PairSubmit{
                pair->views, identity.epoch, identity.generation, pair->validity.identity.source_frame, true});
        } else { m_stalker2_pair_cache.invalidate(); }
    };

    // For copying the real backbuffer if we need to
    if (m_game_tex.texture.Get() != nullptr && backbuffer == real_backbuffer) {
        const auto idx = swapchain->GetCurrentBackBufferIndex() % m_game_tex_commands.size();
        auto& command_ctx = m_game_tex_commands[idx];
        if (command_ctx.cmd_list != nullptr) {
            command_ctx.wait(INFINITE);
            float clear_color[] = { 0.0f, 0.0f, 0.0f, 0.0f };
            command_ctx.clear_rtv(m_game_tex, (float*)&clear_color, D3D12_RESOURCE_STATE_RENDER_TARGET);
            const auto real_backbuffer_source_state =
                dune_use_final_present_backbuffer
                    ? D3D12_RESOURCE_STATE_COMMON
                    : D3D12_RESOURCE_STATE_PRESENT;
            command_ctx.copy(real_backbuffer.Get(), m_backbuffer_copy.texture.Get(), real_backbuffer_source_state, D3D12_RESOURCE_STATE_RENDER_TARGET);
            //m_game_tex_commands[idx].copy(backbuffer.Get(), m_game_tex.texture.Get(), D3D12_RESOURCE_STATE_PRESENT, ENGINE_SRC_COLOR);
            d3d12::render_srv_to_rtv(
                m_game_batch.get(),
                command_ctx.cmd_list.Get(),
                m_backbuffer_copy,
                m_game_tex,
                D3D12_RESOURCE_STATE_RENDER_TARGET,
                D3D12_RESOURCE_STATE_RENDER_TARGET
            );
            command_ctx.execute();
        }

        backbuffer = m_game_tex.texture;
        scene_source_state = D3D12_RESOURCE_STATE_RENDER_TARGET;
    }

    auto* effective_game_tex = &m_game_tex;
    bool dune_using_hmd_mono_expansion = false;
    bool dune_openvr_scene_converted = false;
    bool dune_openvr_single_eye = false;
    bool shf_using_mono_expansion = false;
    auto shf_scene_mode = ShfSceneMode::Unknown;

    if (is_dune_awakening_current_game() &&
        runtime->is_openxr() &&
        m_game_tex.texture.Get() != nullptr) {
        const auto source_desc = m_game_tex.texture->GetDesc();
        const auto expected_hmd_width =
            (uint64_t)vr->get_hmd_width() * (vr->is_using_afr() ? 1ull : 2ull);
        const auto hmd_height = vr->get_hmd_height();
        const auto dune_source_is_flat_desktop =
            expected_hmd_width > 0 &&
            hmd_height > 0 &&
            (source_desc.Width < expected_hmd_width || source_desc.Height < hmd_height);

        if (dune_source_is_flat_desktop) {
            if (auto* dune_scene = render_dune_hmd_mono_scene_texture(device, scene_source_state);
                dune_scene != nullptr && dune_scene->texture.Get() != nullptr)
            {
                effective_game_tex = dune_scene;
                backbuffer = dune_scene->texture;
                scene_source_state = ENGINE_SRC_COLOR;
                dune_using_hmd_mono_expansion = true;
                if (dune_true_stereo_submit_active) {
                    SPDLOG_INFO_EVERY_N_SEC(
                        2,
                        "[Dune][TrueStereo] Scaling verified per-eye scene into the HMD eye target");
                }
            } else {
                SPDLOG_ERROR_EVERY_N_SEC(
                    1,
                    "[Dune][D3D12] HMD mono scene expansion unavailable; leaving desktop source path active");
            }
        } else {
            SPDLOG_INFO_EVERY_N_SEC(
                2,
                "[Dune][D3D12] Source already matches HMD scene expectations [{}x{}], skipping mono desktop expansion",
                source_desc.Width,
                source_desc.Height);
        }
    } else if (is_dune_awakening_current_game() && runtime->is_openvr() &&
        !vr->is_extreme_compatibility_mode_enabled() && !vr->is_splitscreen_compatibility_enabled() &&
        !vr->is_stereo_emulation_enabled() && !vr->is_sceneview_compatibility_enabled() &&
        m_game_tex.texture) {
        namespace policy = uevr::openvr_resources;
        const auto source = m_game_tex.texture->GetDesc();
        const auto width = vr->get_hmd_width(), height = vr->get_hmd_height();
        // Dune explicitly retains the final AMD single-view output in its
        // non-Native path. Size alone does not prove a small stereo RT is mono.
        const bool flat_proven = dune_use_final_present_backbuffer ||
            (!native_stereo_packet && !is_dune_external_backbuffer &&
             (source.Width != 2ull * width || source.Height != height) &&
             (vr->is_using_2d_screen() || !ffsr->dune_has_live_pawn()));
        const auto layout = policy::dune_layout(source, width, height, flat_proven, is_actually_afr);
        const bool packed = layout == policy::DuneLayout::packed;
        const bool flat = layout == policy::DuneLayout::flat;
        const bool convert = !policy::bgra8(source.Format) || (flat &&
            (!is_actually_afr || source.Width != width || source.Height != height));
        if ((!packed && !flat) || (!packed && native_stereo_packet && !is_actually_afr)) {
            suppress_scene_copy = true;
        } else if (convert) {
            if (auto* scene = render_dune_hmd_mono_scene_texture(device, scene_source_state, packed);
                scene && scene->texture) {
                effective_game_tex = scene;
                backbuffer = scene->texture;
                scene_source_state = ENGINE_SRC_COLOR;
                dune_openvr_scene_converted = true;
                dune_using_hmd_mono_expansion = !packed || is_actually_afr;
                dune_openvr_single_eye = is_actually_afr;
            } else { suppress_scene_copy = true; }
        } else {
            dune_openvr_single_eye = flat && is_actually_afr;
        }
    }

    if (is_shf_external_backbuffer && m_game_tex.texture.Get() != nullptr && real_backbuffer.Get() != nullptr) {
        const auto source_desc = m_game_tex.texture->GetDesc();
        const auto real_desc = real_backbuffer->GetDesc();
        shf_scene_mode = classify_shf_scene_mode(source_desc, real_desc);

        if (SHF_AUTO_MONO_CINEMATIC && shf_scene_mode == ShfSceneMode::Mono2D) {
            if (auto* mono_scene = render_shf_mono_scene_texture(device); mono_scene != nullptr && mono_scene->texture.Get() != nullptr) {
                effective_game_tex = mono_scene;
                backbuffer = mono_scene->texture;
                scene_source_state = ENGINE_SRC_COLOR;
                shf_using_mono_expansion = true;
            } else if (m_shf_scene_retirement_deferred) {
                if (runtime->is_openxr() && vr->m_openxr != nullptr) {
                    vr->m_openxr->close_synced_frame_without_layers("shf_mono_retirement_pending");
                }
                return vr::VRCompositorError_None;
            } else {
                SPDLOG_ERROR_EVERY_N_SEC(
                    1,
                    "[SHf][D3D12] Mono scene source detected but expansion texture was unavailable; leaving existing stereo copy path active");
            }
        }

        log_shf_scene_mode_if_needed(shf_scene_mode, source_desc, real_desc, frame_count, shf_using_mono_expansion);
    }

    bool ue58_ui_uses_shader_conversion = false;
#if defined(UEVR_ENABLE_QUAD_VIEWS)
    bool quad_fresh_conversion = false;
#endif
    bool ue58_ui_copy_blocked = false;
    bool ue58_ui_reuse_last_converted_frame = false;
    d3d12::TextureContext* ue58_ui_source_context = nullptr;
    std::optional<uint32_t> ue58_ui_source_slot_index{};
    d3d12::TextureContext* ue58_ui_submit_context = nullptr;
    uint32_t ue58_ui_submit_slot = UE58_CONVERTED_UI_SLOT_COUNT;

    namespace openvr_resources = uevr::openvr_resources;
    const bool openvr_slate_candidate = runtime->is_openvr() && is_ue58_runtime_cached() && !swgr_openvr_slate;
    bool openvr_slate_guard = openvr_slate_candidate && m_openvr_guarded_slate_used;
    auto openvr_slate_route = openvr_resources::SlateRoute::blocked;
    ComPtr<ID3D12Resource> openvr_slate_native;
    if (ui_target != nullptr && (!swgr_openvr_slate || swgr_slate_source.valid())) {
        const auto native_ui = native_ui_resource();

        // No dedicated source at startup must not permanently select the
        // guarded path for an otherwise healthy BGRA-only title.
        openvr_slate_guard |= openvr_slate_candidate && native_ui != nullptr;
        if (openvr_slate_candidate && native_ui && native_ui != backbuffer.Get() &&
            native_ui != real_backbuffer.Get() && m_openvr.ui_tex.texture) {
            openvr_slate_native = native_ui;
            const auto source_desc = native_ui->GetDesc();
            const auto dest_desc = m_openvr.ui_tex.texture->GetDesc();
            const auto rtm = ffsr->get_render_target_manager();
            const auto dedicated = rtm->get_dedicated_ui_target();
            const bool separate_ui = dedicated == ui_target && dedicated != rtm->get_render_target();
            openvr_slate_route = openvr_resources::slate_route(source_desc, dest_desc,
                separate_ui, concrete_color_view_format_for_resource(source_desc.Format).has_value());
            if (openvr_resources::single_color_image(source_desc) && separate_ui &&
                !openvr_resources::same_extent(source_desc, dest_desc)) {
                const auto extent = get_ui_extent();
                if (extent.first == source_desc.Width && extent.second == source_desc.Height &&
                    uevr::stupid_never_dies_ui::request_resize_once(m_openvr_ui_resize_pending, dest_desc,
                        {static_cast<uint32_t>(source_desc.Width), source_desc.Height})) {
                    m_force_reset = true;
                }
            } else if (openvr_resources::same_extent(source_desc, dest_desc)) {
                m_openvr_ui_resize_pending.store(0, std::memory_order_relaxed);
            }
            // Leave a healthy, never-converted BGRA overlay on its existing path.
            openvr_slate_guard = m_openvr_guarded_slate_used ||
                openvr_slate_route != openvr_resources::SlateRoute::direct;
        }

        if (native_ui != nullptr && is_ue58_runtime_cached()) {
            const auto native_desc = native_ui->GetDesc();
            const auto needs_shader_conversion = runtime->is_openxr() && !can_copy_to_openxr_ui_swapchain(native_desc.Format);

            if (needs_shader_conversion) {
                const auto native_view_format = concrete_color_view_format_for_resource(native_desc.Format);

                if (!native_view_format) {
                    SPDLOG_WARNING_EVERY_N_SEC(
                        1,
                        "[UE5.8][SlateUI] blocking dedicated UI copy because source format {} cannot be safely viewed or copied to the OpenXR UI swapchain",
                        (uint32_t)native_desc.Format);
                    m_game_ui_tex.reset();
                    reset_ue58_converted_ui_textures();
                    ue58_ui_copy_blocked = true;
                } else {
                    ue58_ui_source_context = acquire_ue58_slate_ui_source_slot(device, native_ui, *native_view_format);

                    if (ue58_ui_source_context != nullptr) {
                        for (uint32_t source_slot_index = 0; source_slot_index < UE58_SLATE_UI_SOURCE_SLOT_COUNT; ++source_slot_index) {
                            if (&m_ue58_ui_source_slots[source_slot_index].texture == ue58_ui_source_context) {
                                ue58_ui_source_slot_index = source_slot_index;
                                break;
                            }
                        }
                    }

                    ue58_ui_uses_shader_conversion =
                        ue58_ui_source_context != nullptr &&
                        ue58_ui_source_context->texture.Get() == native_ui &&
                        ue58_ui_source_context->srv_heap != nullptr &&
                        ue58_ui_source_slot_index.has_value();

                    if (!ue58_ui_uses_shader_conversion) {
                        if (m_ue58_active_converted_ui_tex != nullptr &&
                            m_ue58_active_converted_ui_tex->texture.Get() != nullptr &&
                            m_ue58_active_converted_ui_slot < UE58_CONVERTED_UI_SLOT_COUNT)
                        {
                            // All source slots are still referenced by queued
                            // conversions. Reuse a completed output instead of
                            // destroying a descriptor heap the GPU may read.
                            ue58_ui_uses_shader_conversion = true;
                            ue58_ui_reuse_last_converted_frame = true;
                            ue58_ui_submit_context = m_ue58_active_converted_ui_tex;
                            ue58_ui_submit_slot = m_ue58_active_converted_ui_slot;
                        } else {
                            SPDLOG_ERROR_EVERY_N_SEC(
                                1,
                                "[UE5.8][SlateUI] no safe Slate UI source descriptor is available [{}x{} fmt={}]; blocking UI layer this frame",
                                native_desc.Width,
                                native_desc.Height,
                                (uint32_t)native_desc.Format);
                            m_game_ui_tex.reset();
                            ue58_ui_copy_blocked = true;
                        }
                    }

                    if (ue58_ui_uses_shader_conversion && m_game_ui_tex.texture.Get() != nullptr) {
                        // The converted UE5.8 UI path uses its own ring below.
                        // Leaving a stale direct UI context alive makes later
                        // clear/draw paths race against a texture that is no
                        // longer the submitted UI source.
                        m_game_ui_tex.reset();
                    }
                }
            } else {
                reset_ue58_converted_ui_textures();
            }
        } else {
            reset_ue58_converted_ui_textures();
        }

        if (!ue58_ui_uses_shader_conversion &&
            !ue58_ui_copy_blocked &&
            !openvr_slate_guard &&
            native_ui != nullptr &&
            m_game_ui_tex.texture.Get() != native_ui)
        {
            if (!m_game_ui_tex.setup(device,
                native_ui,
                DXGI_FORMAT_B8G8R8A8_UNORM, DXGI_FORMAT_B8G8R8A8_UNORM,
                L"Game UI Texture"))
            {
                spdlog::error("[VR] Failed to fully setup game UI texture.");
                m_game_ui_tex.reset();
            }
        }

        // Recreate UI texture if needed
        if (!swgr_openvr_slate && !openvr_slate_guard && !vr->is_extreme_compatibility_mode_enabled()) {
            const auto native = native_ui_resource();
            const auto is_same_native = native == m_last_checked_native;
            m_last_checked_native = native;

            if (native != nullptr && !is_same_native) {
                const auto desc = native->GetDesc();

                if (runtime->is_openxr()) {
                    if (auto it = vr->m_openxr->swapchains.find((uint32_t)runtimes::OpenXR::SwapchainIndex::UI);
                        it != vr->m_openxr->swapchains.end()) 
                    {
                        const auto& uisc = it->second;
                        if (desc.Width != uisc.width ||
                            desc.Height != uisc.height)
                        {
                            SPDLOG_INFO_EVERY_N_SEC(1, "[OpenXR] UI size changed, recreating [{}x{}]->[{}x{}]", desc.Width, desc.Height, uisc.width, uisc.height);
                            ffsr->set_should_recreate_textures(true);
                        }
                    }
                } else if (m_game_ui_tex.texture != nullptr) {
                    const auto ui_desc = m_game_ui_tex.texture->GetDesc();

                    if (desc.Width != ui_desc.Width || desc.Height != ui_desc.Height) {
                        SPDLOG_INFO_EVERY_N_SEC(1, "[OpenVR] UI size changed, recreating texture [{}x{}]->[{}x{}]", desc.Width, desc.Height, ui_desc.Width, ui_desc.Height);
                        ffsr->set_should_recreate_textures(true);
                    }
                }
            } else if (native == nullptr && missing_slate == uevr::ue60::MissingSlate::Legacy) {
                spdlog::error("[VR] Recreating UI texture because native resource is null");
                ffsr->set_should_recreate_textures(true);
            }
        }
    } else if (!swgr_openvr_slate) {
        reset_ue58_converted_ui_textures();

        const bool keep_pending_ue57_ui =
            ffsr->get_render_target_manager()->get_dedicated_ui_width() != 0 &&
            ffsr->get_render_target_manager()->get_dedicated_ui_height() != 0 &&
            ffsr->get_render_target_manager()->is_dedicated_ui_target_pending();

        if (!keep_pending_ue57_ui && !openvr_slate_guard) {
            m_game_ui_tex.reset(); // Probably fixes non-resident errors.
        }
    }

    if (runtime->is_openvr()) {
        m_openvr_ui_verified_extent.store(openvr_slate_guard, std::memory_order_release);
        if (!openvr_slate_guard) { m_openvr_ui_suppressed.store(false, std::memory_order_release); }
        else if (!m_openvr.ui_tex.texture) { m_openvr_ui_suppressed.store(true, std::memory_order_release); }
    }
    const float clear_color[] = { 0.0f, 0.0f, 0.0f, 0.0f };

    if (ue58_ui_uses_shader_conversion && !ue58_ui_reuse_last_converted_frame) {
        if (m_game_batch != nullptr &&
            ue58_ui_source_context != nullptr &&
            ue58_ui_source_context->texture.Get() != nullptr &&
            ue58_ui_source_context->srv_heap != nullptr &&
            ue58_ui_source_slot_index.has_value() &&
            ensure_ue58_slate_ui_consumer_fence(device))
        {
            const auto native_desc = ue58_ui_source_context->texture->GetDesc();
            auto converted_desc = native_desc;
            converted_desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
            converted_desc.Flags |= D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
            converted_desc.Flags &= ~D3D12_RESOURCE_FLAG_DENY_SHADER_RESOURCE;

            if (m_ue58_active_converted_ui_tex != nullptr &&
                m_ue58_active_converted_ui_tex->texture.Get() != nullptr &&
                !shf_texture_desc_matches(m_ue58_active_converted_ui_tex->texture->GetDesc(), converted_desc))
            {
                // Keep source descriptors alive; only the owned BGRA output
                // ring changes with the destination description.
                reset_ue58_converted_ui_textures(false);
            }

            const auto setup_converted_slot = [&](d3d12::TextureContext& slot) -> bool {
                bool needs_create = slot.texture.Get() == nullptr;

                if (!needs_create) {
                    needs_create = !shf_texture_desc_matches(slot.texture->GetDesc(), converted_desc) ||
                        slot.rtv_heap == nullptr ||
                        slot.srv_heap == nullptr ||
                        !slot.commands.ready();
                }

                if (!needs_create) {
                    return true;
                }

                slot.reset();

                D3D12_HEAP_PROPERTIES heap_props{};
                heap_props.Type = D3D12_HEAP_TYPE_DEFAULT;
                heap_props.CPUPageProperty = D3D12_CPU_PAGE_PROPERTY_UNKNOWN;
                heap_props.MemoryPoolPreference = D3D12_MEMORY_POOL_UNKNOWN;

                ComPtr<ID3D12Resource> converted_ui{};
                if (FAILED(device->CreateCommittedResource(
                        &heap_props,
                        D3D12_HEAP_FLAG_NONE,
                        &converted_desc,
                        ENGINE_SRC_COLOR,
                        nullptr,
                        IID_PPV_ARGS(&converted_ui))))
                {
                    SPDLOG_ERROR_EVERY_N_SEC(
                        1,
                        "[UE5.8][SlateUI] failed to create BGRA UI conversion texture [{}x{} src_fmt={}]",
                        native_desc.Width,
                        native_desc.Height,
                        (uint32_t)native_desc.Format);
                    return false;
                }

                if (!slot.setup(
                        device,
                        converted_ui.Get(),
                        DXGI_FORMAT_B8G8R8A8_UNORM,
                        DXGI_FORMAT_B8G8R8A8_UNORM,
                        L"UE5.8 Converted Game UI Ring Texture"))
                {
                    SPDLOG_ERROR_EVERY_N_SEC(
                        1,
                        "[UE5.8][SlateUI] failed to setup BGRA UI conversion texture [{}x{} src_fmt={}]",
                        native_desc.Width,
                        native_desc.Height,
                        (uint32_t)native_desc.Format);
                    slot.reset();
                    return false;
                }

                SPDLOG_INFO_EVERY_N_SEC(
                    2,
                    "[UE5.8][SlateUI] using shader conversion ring for Slate UI source [{}x{} fmt={}] -> BGRA OpenXR UI",
                    native_desc.Width,
                    native_desc.Height,
                    (uint32_t)native_desc.Format);
                return true;
            };

            for (uint32_t attempt = 0; attempt < UE58_CONVERTED_UI_SLOT_COUNT; ++attempt) {
                const auto slot_index = (m_ue58_converted_ui_slot_cursor + attempt) % UE58_CONVERTED_UI_SLOT_COUNT;
                auto& slot = m_ue58_converted_ui_tex[slot_index];

                if (!is_ue58_converted_ui_slot_reusable(slot_index)) {
                    continue;
                }

                if (!setup_converted_slot(slot)) {
                    ue58_ui_copy_blocked = true;
                    break;
                }

                slot.commands.clear_rtv(slot, (float*)&clear_color, ENGINE_SRC_COLOR);
                d3d12::render_srv_to_rtv(
                    m_game_batch.get(),
                    slot.commands.cmd_list.Get(),
                    *ue58_ui_source_context,
                    slot,
                    ENGINE_SRC_COLOR,
                    ENGINE_SRC_COLOR);
#if defined(UEVR_ENABLE_QUAD_VIEWS)
            const auto conversion_before = slot.commands.fence_value;
#endif
            slot.commands.execute();
#if defined(UEVR_ENABLE_QUAD_VIEWS)
            quad_fresh_conversion = uevr::native_array::copy_enqueued(true, slot.commands.ready(),
                slot.commands.waiting_for_fence, conversion_before, slot.commands.fence_value);
#endif
            m_ue58_converted_ui_source_slots[slot_index] = (int32_t)*ue58_ui_source_slot_index;
                ++m_ue58_ui_source_slots[*ue58_ui_source_slot_index].conversion_references;
                m_ue58_active_converted_ui_tex = &slot;
                m_ue58_active_converted_ui_slot = slot_index;
                m_ue58_converted_ui_slot_cursor = (slot_index + 1) % UE58_CONVERTED_UI_SLOT_COUNT;
                ue58_ui_submit_context = &slot;
                ue58_ui_submit_slot = slot_index;
                break;
            }

            if (!ue58_ui_copy_blocked && ue58_ui_submit_context == nullptr) {
                if (m_ue58_active_converted_ui_tex != nullptr &&
                    m_ue58_active_converted_ui_tex->texture.Get() != nullptr &&
                    m_ue58_active_converted_ui_slot < UE58_CONVERTED_UI_SLOT_COUNT)
                {
                    ue58_ui_submit_context = m_ue58_active_converted_ui_tex;
                    ue58_ui_submit_slot = m_ue58_active_converted_ui_slot;
                    SPDLOG_INFO_EVERY_N_SEC(
                        1,
                        "[UE5.8][SlateUI] all shader-converted UI output slots are still consumed; reusing the most recent stable UI texture");
                } else {
                    SPDLOG_WARNING_EVERY_N_SEC(
                        1,
                        "[UE5.8][SlateUI] blocking shader-converted UI copy because no converted UI ring slot is safe to reuse yet");
                    ue58_ui_copy_blocked = true;
                }
            }
        } else {
            SPDLOG_WARNING_EVERY_N_SEC(
                1,
                "[UE5.8][SlateUI] blocking shader-converted UI copy because the conversion resources are incomplete");
            ue58_ui_copy_blocked = true;
        }
    }

    // nullptr means "use m_game_ui_tex" to the spectator helper. Use an empty
    // override on rejection so neither it nor alpha/clear passes reuse a stale
    // source that may now alias the scene. Keep old GPU references, do not reset.
    static d3d12::TextureContext unavailable_ui;
    const bool pre57_ui_rejected = pre57_ui_handled && native_ui_resource() == nullptr;
    auto* active_ui_tex = ((ue60 && !ue60_ui) || pre57_ui_rejected || (swgr_openvr_slate && !swgr_slate_source.valid()) ||
        (openvr_slate_guard && openvr_slate_route != openvr_resources::SlateRoute::direct)) ? &unavailable_ui
        : ue58_ui_uses_shader_conversion ? ue58_ui_submit_context : &m_game_ui_tex;

    const auto halo_electra_renderer_2d_screen =
        vr->is_halo_electra_cinematic_active() &&
        !is_actually_afr &&
        m_game_tex.texture.Get() != nullptr &&
        m_game_tex.srv_heap != nullptr;
    const auto is_2d_screen = vr->is_using_2d_screen();
    const auto shf_auto_2d_screen =
        SHF_AUTO_2D_SCREEN_FROM_MONO_CINEMATIC &&
        is_shf_external_backbuffer &&
        shf_scene_mode == ShfSceneMode::Mono2D &&
        m_game_tex.texture.Get() != nullptr &&
        m_game_tex.srv_heap != nullptr;
    const auto mixtape_auto_2d_screen =
        vr->is_mixtape_auto_2d_active() &&
        m_game_tex.texture.Get() != nullptr &&
        m_game_tex.srv_heap != nullptr;
    const auto use_2d_screen =
        is_2d_screen || shf_auto_2d_screen || mixtape_auto_2d_screen || halo_electra_renderer_2d_screen;
#if defined(UEVR_ENABLE_QUAD_VIEWS)
    if (quad_snapshot && quad_snapshot->ordered) {
        verified_scene_handoff = verified_input && !verified_movie_input && !use_2d_screen && !shf_using_mono_expansion &&
            quad_snapshot->origin(scene_identity(backbuffer.Get()),
                reinterpret_cast<uintptr_t>(m_openxr.binding.queue)).eligible();
        if (verified_scene_handoff) {
            SPDLOG_INFO_ONCE("[QuadViews] Verified SHf viewport snapshot on the OpenXR queue");
        }
    }
#endif
    const bool halo_openvr_movie = halo_electra_renderer_2d_screen && vr->is_openvr_native_layer_mode() &&
        vr->is_gui_enabled() && !vr->m_disable_overlay;
    bool halo_openvr_image_recorded{};
    bool halo_openvr_image_ready{};
    const auto defer_dibr_single_view_spectator =
        vr->is_dibr_single_view_projection_configured() &&
        vr->m_desktop_fix->value() &&
        !use_2d_screen;
    const auto capture_dibr_single_view_ui_alpha =
        (vr->is_dibr_single_view_ui_edge_guard_enabled() ||
            vr->is_dibr_ui_footprint_reprojection_enabled() ||
            vr->is_dibr_ui_footprint_reprojection_debug_mask_enabled()) &&
        !use_2d_screen;
    namespace spectator = uevr::desktop_spectator;
    const auto requested_spectator_eye = vr->get_desktop_spectator_eye();
    const auto spectator_native_fix = vr->is_native_stereo_fix_enabled();
    const bool keep_legacy_spectator_mode = use_2d_screen || vr->is_using_mono() ||
        vr->is_dibr_preview_active() || vr->is_dibr_single_view_projection_configured();
    const bool allow_spectator_eye_override = !keep_legacy_spectator_mode && requested_spectator_eye != spectator::Eye::automatic &&
        vr->m_desktop_fix->value() && vr->is_using_native_stereo() && !is_actually_afr && !use_2d_screen &&
        !vr->is_extreme_compatibility_mode_enabled() && !shf_using_mono_expansion &&
        !dune_using_hmd_mono_expansion && !stalker_exact;
    const bool spectator_capture_current = allow_spectator_eye_override &&
        requested_spectator_eye == spectator::Eye::right && spectator_native_fix &&
        scene_capture_packet_ready && native_stereo_packet != nullptr && m_scene_capture_tex.texture != nullptr &&
        m_scene_capture_tex.texture.Get() != m_game_tex.texture.Get();
    const auto choose_spectator_source = [&](const d3d12::TextureContext& tex, bool prefer_left, bool allow_capture) {
        bool packed_native = false;
        if (allow_spectator_eye_override && tex.texture != nullptr) {
            const auto desc = tex.texture->GetDesc();
            packed_native = desc.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE2D && desc.DepthOrArraySize == 1 &&
                desc.SampleDesc.Count == 1 && spectator::matches_packed_extent(
                    desc.Width, desc.Height, vr->get_hmd_width(), vr->get_hmd_height());
        }
        return spectator::select({
            .requested = requested_spectator_eye,
            .auto_left = prefer_left || is_actually_afr,
            .packed_native = packed_native,
            .native_fix = spectator_native_fix,
            .current_right_capture = allow_capture && spectator_capture_current,
        });
    };
#if defined(UEVR_ENABLE_QUAD_VIEWS)
    // Never crop the four-view atlas as a pair, including while retiring it.
    const bool pair_mirror = !openxr_runtime || !openxr_runtime->quad ||
        (!openxr_runtime->quad_active() && !openxr_runtime->quad->native_return.ticket() &&
         (!vr->is_using_native_stereo() || vr->is_native_stereo_fix_enabled() || use_2d_screen || verified_scene_handoff) &&
            !openxr_runtime->quad->suspended.load() &&
            openxr_runtime->quad->change.phase() == uevr::quadview::Change::idle);
    QuadSlateCopy quad_slate{*this};
    if (verified_movie_input && shf_auto_2d_screen && shf_using_mono_expansion &&
        !is_actually_afr && !native_stereo_packet && openxr_runtime && openxr_runtime->quad &&
        stable_scene.origin(scene_identity(m_game_tex.texture.Get()),
            reinterpret_cast<uintptr_t>(m_openxr.binding.queue)).eligible()) {
        quad_slate.cinematic.owner = openxr_runtime->session;
        quad_slate.cinematic.epoch = openxr_runtime->quad->lifecycle.epoch();
        quad_slate.cinematic.returning = openxr_runtime->quad->native_return.ticket();
    }
    const bool request_mirror = !pair_mirror && openxr_runtime->quad_active() &&
        vr->m_desktop_fix->value() && verified_scene_handoff && !is_actually_afr && !use_2d_screen &&
        scene_source_state == handoff_state && backbuffer.Get() == m_game_tex.texture.Get();
#else
    constexpr bool pair_mirror = true;
#endif
    const auto carry_ue58_dedicated_ui_spectator =
        pair_mirror &&
        is_ue58_runtime_cached() &&
        is_actually_afr &&
        ui_target != nullptr &&
        vr->m_desktop_fix->value() &&
        !use_2d_screen &&
        !defer_dibr_single_view_spectator;
    bool spectator_mirror_drawn = false;

    if (shf_auto_2d_screen && shf_texture_diagnostics_enabled()) {
        SPDLOG_INFO_EVERY_N_SEC(
            2,
            "[SHf][D3D12] Auto 2D screen active for detected Mono2D cinematic segment");
    }

    if (mixtape_auto_2d_screen) {
        SPDLOG_INFO_EVERY_N_SEC(
            2,
            "[Mixtape][D3D12] Auto 2D screen using mono Bink source for both eyes");
    }

    if (halo_electra_renderer_2d_screen) {
        const auto source_desc = backbuffer->GetDesc();
        SPDLOG_INFO_EVERY_N_SEC(
            2,
            "[Halo][D3D12] Renderer-only cinematic quad active global_2d={} source=[{}x{} fmt={}]",
            vr->is_using_2d_screen(),
            source_desc.Width,
            source_desc.Height,
            (uint32_t)source_desc.Format);
    }

    if (use_2d_screen && effective_game_tex != nullptr && effective_game_tex->texture.Get() != nullptr) {
        ensure_2d_screen_textures(device, effective_game_tex->texture->GetDesc());
    }

    auto draw_2d_view = [&](d3d12::CommandContext& commands, ID3D12Resource* render_target) {
        auto& view_game_tex = effective_game_tex != nullptr ? *effective_game_tex : m_game_tex;
        const auto view_game_tex_clear_state =
            (is_shf_external_backbuffer || shf_using_mono_expansion ||
             dune_openvr_scene_converted)
                ? ENGINE_SRC_COLOR : D3D12_RESOURCE_STATE_RENDER_TARGET;

        if (ue60) {
            if (ui_invert_alpha > 0.0f && active_ui_tex && active_ui_tex != &m_openvr_converted_ui &&
                active_ui_tex->texture && active_ui_tex->rtv_heap && active_ui_tex->rtv_heap->Heap() &&
                (active_ui_tex != &m_game_ui_tex || active_ui_tex->texture.Get() == ue60_ui.Get())) {
                if (uevr::ue60::slate_alpha::record(commands.cmd_list.Get(), m_ue60_ui_alpha_root.Get(),
                    m_ue60_ui_alpha_pso.Get(), active_ui_tex->texture.Get(), active_ui_tex->get_rtv(),
                    ENGINE_SRC_COLOR, ui_invert_alpha)) {
                    commands.has_commands = true;
                    SPDLOG_INFO_ONCE("[UE6][SlateUI] Applying destination-only alpha without sampling the render target");
                } else {
                    SPDLOG_WARN_ONCE("[UE6][SlateUI] Alpha adjustment unavailable; preserving original UI");
                }
            }
        } else if (ui_invert_alpha > 0.0f && !skip_in_place_ui_invert &&
            active_ui_tex != &m_openvr_converted_ui &&
            active_ui_tex != nullptr && active_ui_tex->texture.Get() != nullptr && active_ui_tex->srv_heap != nullptr) {
            const std::array<float, 4> blend_factor{ 1.0f, 1.0f, 1.0f, ui_invert_alpha };
            const DirectX::XMFLOAT4 invert_alpha_tint{ 1.0f, 1.0f, 1.0f, ui_invert_alpha };
            d3d12::render_srv_to_rtv(
                m_ui_batch_alpha_invert.get(),
                commands.cmd_list.Get(),
                *active_ui_tex,
                *active_ui_tex,
                ENGINE_SRC_COLOR,
                ENGINE_SRC_COLOR,
                blend_factor,
                invert_alpha_tint);
        }

        // Single-view DIBR leaves the engine's second half intentionally
        // empty. Draw its desktop mirror after synthesis instead, from the
        // packed DIBR output that the HMD submits.
        if (pair_mirror && !defer_dibr_single_view_spectator) {
            if (keep_legacy_spectator_mode) {
                draw_spectator_view(commands.cmd_list.Get(), is_right_eye_frame, &view_game_tex, std::nullopt, false, false, active_ui_tex);
                spectator_mirror_drawn = true;

                if (carry_ue58_dedicated_ui_spectator && is_right_eye_frame) {
                    // The command list is queued by the caller before the next
                    // desktop Present, so the following AFR frame can safely copy it.
                    m_ue58_dedicated_ui_spectator_valid = true;
                }
            } else {
                const auto source = choose_spectator_source(view_game_tex, false, true);
                bool mirrored = false;
                if (source == spectator::Source::native_fix_right) {
                    mirrored = draw_spectator_view(commands, is_right_eye_frame, m_scene_capture_tex, source, active_ui_tex);
                }
                if (!mirrored) {
                    const auto packed_source = source == spectator::Source::native_fix_right ? spectator::Source::left_half : source;
                    const auto packed_state = verified_scene_handoff && view_game_tex.texture.Get() == backbuffer.Get()
                        ? std::optional{scene_source_state} : std::nullopt;
                    mirrored = draw_spectator_view(commands, is_right_eye_frame, view_game_tex, packed_source, active_ui_tex, packed_state);
                }
                spectator_mirror_drawn |= mirrored;

                if (carry_ue58_dedicated_ui_spectator && is_right_eye_frame && mirrored) {
                    // The command list is queued by the caller before the next
                    // desktop Present, so the following AFR frame can safely copy it.
                    m_ue58_dedicated_ui_spectator_valid = true;
                }
            }
        }

        const auto has_2d_screen_textures =
            m_2d_screen_tex[0].texture.Get() != nullptr &&
            m_2d_screen_tex[1].texture.Get() != nullptr &&
            m_2d_screen_tex[0].rtv_heap != nullptr &&
            m_2d_screen_tex[1].rtv_heap != nullptr;

        if (use_2d_screen && has_2d_screen_textures && view_game_tex.texture.Get() != nullptr && view_game_tex.srv_heap != nullptr) {
            // Clear previous frame
            for (auto& screen : m_2d_screen_tex) {
                commands.clear_rtv(screen, clear_color, ENGINE_SRC_COLOR);
            }

            const auto use_shf_flat_screen_source = is_shf_current_game();
            const auto use_mono_flat_screen_source =
                use_shf_flat_screen_source || mixtape_auto_2d_screen || halo_electra_renderer_2d_screen;
            auto* screen_source_tex = &view_game_tex;

            if (use_shf_flat_screen_source &&
                shf_scene_mode == ShfSceneMode::Mono2D &&
                m_game_tex.texture.Get() != nullptr &&
                m_game_tex.srv_heap != nullptr) {
                screen_source_tex = &m_game_tex;
            }

            const auto view_desc = screen_source_tex->texture->GetDesc();
            RECT left_source_rect{0, 0, (LONG)((float)m_backbuffer_size[0] / 2.0f), (LONG)m_backbuffer_size[1]};
            RECT right_source_rect{(LONG)((float)m_backbuffer_size[0] / 2.0f), 0, (LONG)((float)m_backbuffer_size[0]), (LONG)m_backbuffer_size[1]};
            std::optional<RECT> screen_dest_rect = std::nullopt;

            if (use_mono_flat_screen_source) {
                const auto source_width = (LONG)view_desc.Width;
                const auto source_height = (LONG)view_desc.Height;
                left_source_rect = RECT{0, 0, source_width, source_height};

                // Mono movies need the full source copied to both eyes; stereo/manual 2D keeps a single-eye crop.
                if (!mixtape_auto_2d_screen &&
                    shf_scene_mode != ShfSceneMode::Mono2D &&
                    view_desc.Width >= (uint64_t)view_desc.Height * 2 &&
                    view_desc.Width >= 2) {
                    left_source_rect.right = (LONG)(view_desc.Width / 2);
                }

                right_source_rect = left_source_rect;
                const auto screen_desc = m_2d_screen_tex[0].texture->GetDesc();
                const auto source_rect_width = (float)(left_source_rect.right - left_source_rect.left);
                const auto source_rect_height = (float)(left_source_rect.bottom - left_source_rect.top);
                const auto screen_width = (float)screen_desc.Width;
                const auto screen_height = (float)screen_desc.Height;
                RECT dest_rect{0, 0, (LONG)screen_desc.Width, (LONG)screen_desc.Height};

                if (source_rect_width > 0.0f && source_rect_height > 0.0f && screen_width > 0.0f && screen_height > 0.0f) {
                    const auto screen_aspect = screen_width / screen_height;
                    auto source_aspect = source_rect_width / source_rect_height;
#if defined(UEVR_ENABLE_QUAD_VIEWS)
                    if (screen_source_tex == &m_game_tex && shf_scene_mode == ShfSceneMode::Mono2D &&
                        quad_slate.cinematic.expanded_movie(view_desc.Width, view_desc.Height, screen_desc.Width, screen_desc.Height)) {
                        source_aspect = screen_aspect;
                    }
#endif

                    if (halo_electra_renderer_2d_screen) {
                        // Halo renders the 16:9 movie inside each near-square native eye target.
                        // Crop that eye around its center before placing it on the floating quad;
                        // destination-side fitting would preserve the eye target's black padding.
                        if (source_aspect > screen_aspect) {
                            const auto cropped_width = std::clamp<LONG>(
                                (LONG)(source_rect_height * screen_aspect),
                                1,
                                left_source_rect.right - left_source_rect.left);
                            const auto x = left_source_rect.left +
                                ((left_source_rect.right - left_source_rect.left) - cropped_width) / 2;
                            left_source_rect.left = x;
                            left_source_rect.right = x + cropped_width;
                        } else if (source_aspect < screen_aspect) {
                            const auto cropped_height = std::clamp<LONG>(
                                (LONG)(source_rect_width / screen_aspect),
                                1,
                                left_source_rect.bottom - left_source_rect.top);
                            const auto y = left_source_rect.top +
                                ((left_source_rect.bottom - left_source_rect.top) - cropped_height) / 2;
                            left_source_rect.top = y;
                            left_source_rect.bottom = y + cropped_height;
                        }

                        right_source_rect = left_source_rect;
                    } else {
                        if (source_aspect > screen_aspect) {
                            const auto fitted_height = (LONG)(screen_width / source_aspect);
                            const auto y = ((LONG)screen_desc.Height - fitted_height) / 2;
                            dest_rect.top = y;
                            dest_rect.bottom = y + fitted_height;
                        } else {
                            const auto fitted_width = (LONG)(screen_height * source_aspect);
                            const auto x = ((LONG)screen_desc.Width - fitted_width) / 2;
                            dest_rect.left = x;
                            dest_rect.right = x + fitted_width;
                        }

                        screen_dest_rect = dest_rect;
                    }
                }

                SPDLOG_INFO_EVERY_N_SEC(
                    2,
                    "[D3D12] 2D screen using matched mono source game={} mode={} auto={} tex=[{}x{} fmt={}] src=[{},{} -> {},{}] dst=[{},{} -> {},{}]",
                    halo_electra_renderer_2d_screen ? "Halo" : (mixtape_auto_2d_screen ? "Mixtape" : "SHf"),
                    shf_scene_mode_name(m_shf_scene_mode),
                    shf_auto_2d_screen || mixtape_auto_2d_screen || halo_electra_renderer_2d_screen,
                    view_desc.Width,
                    view_desc.Height,
                    (uint32_t)view_desc.Format,
                    left_source_rect.left,
                    left_source_rect.top,
                    left_source_rect.right,
                    left_source_rect.bottom,
                    screen_dest_rect ? screen_dest_rect->left : 0,
                    screen_dest_rect ? screen_dest_rect->top : 0,
                    screen_dest_rect ? screen_dest_rect->right : (LONG)m_2d_screen_tex[0].texture->GetDesc().Width,
                    screen_dest_rect ? screen_dest_rect->bottom : (LONG)m_2d_screen_tex[0].texture->GetDesc().Height);
            }

            if (halo_electra_renderer_2d_screen) {
                const auto crop_width = left_source_rect.right - left_source_rect.left;
                const auto crop_height = left_source_rect.bottom - left_source_rect.top;
                const auto source_is_bgra =
                    view_desc.Format == DXGI_FORMAT_B8G8R8A8_TYPELESS ||
                    view_desc.Format == DXGI_FORMAT_B8G8R8A8_UNORM ||
                    view_desc.Format == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB;

                if (!source_is_bgra || crop_width <= 0 || crop_height <= 0 ||
                    !ensure_halo_electra_quad_source_texture(
                        device,
                        static_cast<uint64_t>(crop_width),
                        static_cast<uint32_t>(crop_height)) ||
                    m_halo_electra_quad_source_tex.texture == nullptr ||
                    m_halo_electra_quad_source_tex.srv_heap == nullptr)
                {
                    SPDLOG_ERROR_EVERY_N_SEC(
                        1,
                        "[Halo][D3D12] Cinematic staging unavailable; skipping unsafe borrowed-texture sampling src=[{}x{} fmt={}] crop=[{},{} -> {},{}]",
                        view_desc.Width,
                        view_desc.Height,
                        (uint32_t)view_desc.Format,
                        left_source_rect.left,
                        left_source_rect.top,
                        left_source_rect.right,
                        left_source_rect.bottom);
                    return;
                }

                D3D12_BOX source_box{};
                source_box.left = static_cast<UINT>(left_source_rect.left);
                source_box.top = static_cast<UINT>(left_source_rect.top);
                source_box.front = 0;
                source_box.right = static_cast<UINT>(left_source_rect.right);
                source_box.bottom = static_cast<UINT>(left_source_rect.bottom);
                source_box.back = 1;

                commands.copy_region(
                    screen_source_tex->texture.Get(),
                    m_halo_electra_quad_source_tex.texture.Get(),
                    &source_box,
                    scene_source_state,
                    ENGINE_SRC_COLOR);

                screen_source_tex = &m_halo_electra_quad_source_tex;
                left_source_rect = RECT{0, 0, crop_width, crop_height};
                right_source_rect = left_source_rect;
                screen_dest_rect = std::nullopt;

                SPDLOG_INFO_EVERY_N_SEC(
                    2,
                    "[Halo][D3D12] Staged cinematic eye crop through owned BGRA source [{}x{}] source_state=0x{:x}",
                    crop_width,
                    crop_height,
                    (uint32_t)scene_source_state);
            }

            d3d12::render_srv_to_rtv(
                m_game_batch.get(),
                commands.cmd_list.Get(),
                *screen_source_tex,
                m_2d_screen_tex[0],
                left_source_rect,
                screen_dest_rect,
                ENGINE_SRC_COLOR,
                ENGINE_SRC_COLOR
            );

#if defined(UEVR_ENABLE_QUAD_VIEWS)
            // Mirror the newly fitted mono image on the same list, before Slate.
            // The mirror adds Slate only for Full. Never sample an atlas as stereo.
            if (quad_slate.cinematic.owner && !pair_mirror && !is_afr && is_right_eye_frame &&
                screen_source_tex == &m_game_tex && vr->m_desktop_fix->value()) {
                spectator_mirror_drawn |= draw_spectator_view(commands, true, m_2d_screen_tex[0],
                    spectator::Source::whole, active_ui_tex ? active_ui_tex : &unavailable_ui, ENGINE_SRC_COLOR);
            }
#endif

            if (active_ui_tex != nullptr && active_ui_tex->texture.Get() != nullptr && active_ui_tex->srv_heap != nullptr) {
                d3d12::render_srv_to_rtv(
                    m_game_batch.get(),
                    commands.cmd_list.Get(),
                    *active_ui_tex,
                    m_2d_screen_tex[0],
                    ENGINE_SRC_COLOR,
                    ENGINE_SRC_COLOR
                );
            }

            if (!is_afr) {
                if (!use_mono_flat_screen_source &&
                    native_stereo_packet != nullptr &&
                    m_scene_capture_tex.texture.Get() != nullptr)
                {
                    d3d12::render_srv_to_rtv(
                        m_game_batch.get(),
                        commands.cmd_list.Get(),
                        m_scene_capture_tex,
                        m_2d_screen_tex[1],
                        ENGINE_SRC_COLOR,
                        ENGINE_SRC_COLOR
                    );
                } else {
                    d3d12::render_srv_to_rtv(
                        m_game_batch.get(),
                        commands.cmd_list.Get(),
                        *screen_source_tex,
                        m_2d_screen_tex[1],
                        right_source_rect,
                        screen_dest_rect,
                        ENGINE_SRC_COLOR,
                        ENGINE_SRC_COLOR
                    );
                }

                if (active_ui_tex != nullptr && active_ui_tex->texture.Get() != nullptr && active_ui_tex->srv_heap != nullptr) {
                    d3d12::render_srv_to_rtv(
                        m_game_batch.get(),
                        commands.cmd_list.Get(),
                        *active_ui_tex,
                        m_2d_screen_tex[1],
                        ENGINE_SRC_COLOR,
                        ENGINE_SRC_COLOR
                    );
                }
            }

#if defined(UEVR_ENABLE_QUAD_VIEWS)
            quad_slate.movie_drawn = quad_slate.cinematic.owner && !is_afr &&
                screen_source_tex == &m_game_tex && commands.has_commands;
#endif
            if (halo_openvr_movie) {
                // Never clear the game's scene for OpenVR. Substitute a
                // separate black eye only after the movie texture is accepted.
                halo_openvr_image_recorded = true;
                return;
            }
            // Clear the RT so the entire background is black when submitting to the compositor
            commands.clear_rtv(view_game_tex, (float*)&clear_color, view_game_tex_clear_state);

            if (m_scene_capture_tex.texture.Get() != nullptr) {
                commands.clear_rtv(m_scene_capture_tex, (float*)&clear_color, D3D12_RESOURCE_STATE_RENDER_TARGET);
            }
        }
    };

    // Draws the spectator view
    auto clear_rt = [&](d3d12::CommandContext& commands) {
		if (defer_dibr_single_view_spectator) {
            // The deferred mirror consumes this UI source after DIBR finishes.
            return;
        }

        if (ue58_ui_uses_shader_conversion || active_ui_tex == &m_openvr_converted_ui) {
            // Converted UE5.8 Slate UI may be reused while all ring slots are
            // busy. Clearing the submitted copy creates the right-eye/UI
            // flicker we are trying to avoid; the engine-owned Slate target
            // remains isolated by the dedicated UI redirect.
            return;
        }

		if (active_ui_tex == nullptr || active_ui_tex->texture.Get() == nullptr) {
            return;
        }
		
        const float ui_clear_color[] = { 0.0f, 0.0f, 0.0f, ui_invert_alpha };
        commands.clear_rtv(*active_ui_tex, (float*)&ui_clear_color, ENGINE_SRC_COLOR);
    };

    auto ensure_openxr_frame_began = [&](const char* caller) -> bool {
        if (!runtime->is_openxr() || !vr->m_openxr->can_run_frame_loop()) {
            return false;
        }

        if (vr->m_openxr->frame_began) {
            return true;
        }

        if (defer_stalker2_transition_openxr && !vr->m_openxr->frame_synced) {
            return false;
        }

        const auto begin_result = vr->m_openxr->begin_frame(caller);

        if (!vr->m_openxr->frame_began) {
            if (is_prospi_executable_cached() &&
                vr->is_prospi_cut_cadence_guard_active() &&
                vr->m_openxr->frame_synced)
            {
                vr->m_openxr->discard_synced_frame_without_layers("prospi_d3d12_begin_failed_cut_guard");
            }

            SPDLOG_INFO_EVERY_N_SEC(
                1,
                "[OpenXR] Skipping D3D12 OpenXR copy because begin_frame did not leave a frame open: {}",
                vr->m_openxr->get_result_string(begin_result)
            );
            return false;
        }

        return true;
    };

    auto allow_openxr_scene_copy = [&](const char* caller) -> bool {
        if (!runtime->is_openxr() || !vr->m_openxr->can_run_frame_loop()) {
            return false;
        }

        if (!is_dune_awakening_current_game()) {
            return true;
        }

        if (ensure_openxr_frame_began(caller)) {
            return true;
        }

        SPDLOG_INFO_EVERY_N_SEC(
            1,
            "[Dune][OpenXR] Deferring D3D12 scene copy because xrBeginFrame refused; avoiding stale command-list work this frame");
        return false;
    };

    if (runtime->is_openvr() && m_openvr.ui_tex.texture.Get() != nullptr) {
        ZoneScopedN("D3D12/UI composition");
        utility::pacing::ScopedEvent pacing_ui_copy{utility::pacing::Stage::ui_copy};
        const auto ui_copy_start = collect_frame_timing
            ? std::chrono::steady_clock::now()
            : std::chrono::steady_clock::time_point{};
        utility::ScopeGuard ui_copy_timing_guard{[&]() {
            if (collect_frame_timing) {
                m_perf_ui_copy.add(std::chrono::steady_clock::now() - ui_copy_start);
            }
        }};

        auto& commands = m_openvr.ui_tex.commands;
        if (swgr_openvr_slate && !use_2d_screen) {
            auto& slate = m_swgr_openvr_slate;
            const bool source_retired = !slate.copy_source ||
                (slate.copy_fence && swgr_slate::completed(slate.copy_fence->GetCompletedValue(), slate.copy_completion));
            if (source_retired && commands.try_wait() && commands.fence_value < UINT64_MAX - 1 &&
                commands.fence->GetCompletedValue() != UINT64_MAX) {
                slate.copy_source.Reset();
                slate.copy_source_srv.Reset();
                slate.copy_fence.Reset();
                const bool source_ready = swgr_slate_source.valid() &&
                    active_ui_tex->texture.Get() == swgr_ui_snapshot->resource.Get();
                const bool copy = is_right_eye_frame && vr->is_gui_enabled() && source_ready &&
                    prepare_swgr_openvr_slate(vr, device, command_queue, swgr_slate_source.size) &&
                    swgr_slate::can_copy(swgr_slate_source, reinterpret_cast<uintptr_t>(slate.texture.Get()),
                        reinterpret_cast<uintptr_t>(slate.device.Get()), slate.desc);

                draw_2d_view(commands, nullptr);
                if (copy) {
                    commands.copy(swgr_ui_snapshot->resource.Get(), slate.texture.Get(), ENGINE_SRC_COLOR);
                } else if (vr->is_gui_enabled() && !swgr_slate_source.valid()) {
                    SPDLOG_INFO_EVERY_N_SEC(5, "[SWGR][OpenVR][SlateUI] Waiting for validated BGRA Slate source (generation={}, format={})",
                        swgr_ui_snapshot ? swgr_ui_snapshot->generation : 0,
                        swgr_ui_snapshot ? static_cast<uint32_t>(swgr_ui_snapshot->desc.Format) : 0);
                }
                clear_rt(commands);
                if (source_ready && commands.has_commands) {
                    // Alpha and clear work can still reference the borrowed source without an overlay copy.
                    slate.copy_source = swgr_ui_snapshot->resource;
                    slate.copy_source_srv = active_ui_tex->srv_heap ? active_ui_tex->srv_heap->Heap() : nullptr;
                    slate.copy_fence = commands.fence;
                    slate.copy_completion = commands.fence_value + 1;
                }
                commands.execute();
                if (copy) {
                    slate.copied = commands.waiting_for_fence && !commands.poisoned &&
                        commands.fence_value == slate.copy_completion ? swgr_slate_source : swgr_slate::Source{};
                }
            }
        } else if (openvr_slate_guard) {
            // Unlike the OpenXR swapchain ring, the OpenVR overlay has a single
            // command-list owner. Do not replace a borrowed SRV or overwrite its
            // converted image while that list is still executing.
            if (m_openvr_slate_queue && m_openvr_slate_queue.Get() != command_queue) {
                m_openvr_ui_suppressed.store(true, std::memory_order_release);
                m_force_reset = true;
            } else if (m_openvr.bind_verified_queue(device, command_queue) &&
                !m_openvr_slate_retire_fence && openvr_slate_consumers_retired() && commands.try_wait() &&
                commands.fence && commands.fence->GetCompletedValue() != UINT64_MAX) {
                active_ui_tex = &unavailable_ui;
                if (openvr_slate_route == openvr_resources::SlateRoute::direct) {
                    auto* source = openvr_slate_native.Get();
                    ComPtr<ID3D12Device> owner;
                    if (source && SUCCEEDED(source->GetDevice(IID_PPV_ARGS(&owner))) && owner.Get() == device &&
                        ((m_game_ui_tex.texture.Get() == source && texture_context_has_views(m_game_ui_tex)) ||
                         m_game_ui_tex.setup(device, source, DXGI_FORMAT_B8G8R8A8_UNORM,
                             DXGI_FORMAT_B8G8R8A8_UNORM, L"OpenVR Game UI"))) {
                        active_ui_tex = &m_game_ui_tex;
                    }
                } else if (openvr_slate_route == openvr_resources::SlateRoute::convert &&
                    record_openvr_slate_conversion(device, openvr_slate_native.Get(), commands, ui_invert_alpha)) {
                    active_ui_tex = &m_openvr_converted_ui;
                }
                m_openvr_slate_queue = command_queue;
                m_openvr_guarded_slate_used = true;
                draw_2d_view(commands, nullptr);

                const bool copy_frame = is_right_eye_frame || use_2d_screen;
                auto* source = use_2d_screen && !halo_openvr_movie
                    ? m_2d_screen_tex[0].texture.Get() : active_ui_tex->texture.Get();
                const bool copy = copy_frame && source && source != m_openvr.ui_tex.texture.Get() &&
                    openvr_resources::copy_bgra_image(source->GetDesc(), m_openvr.ui_tex.texture->GetDesc());
                if (copy) {
                    commands.copy(source, m_openvr.ui_tex.texture.Get(), ENGINE_SRC_COLOR);
                }
                clear_rt(commands);
                if (spectator_mirror_drawn) { commands.has_commands = true; }
                const auto previous_fence = commands.fence_value;
                commands.execute(command_queue);
                const bool recorded = !commands.poisoned && commands.waiting_for_fence &&
                    commands.fence_value > previous_fence;
                if (copy_frame) {
                    m_openvr_ui_suppressed.store(!copy || !recorded, std::memory_order_release);
                    if (!copy) {
                        SPDLOG_WARNING_EVERY_N_SEC(2, "[OpenVR][SlateUI] Withheld unverified UI image");
                    }
                }
                halo_openvr_image_ready = halo_openvr_image_recorded && recorded;
            } else if (openvr_slate_route == openvr_resources::SlateRoute::blocked || commands.poisoned ||
                (openvr_slate_native.Get() != m_openvr_slate_source.texture.Get() &&
                 openvr_slate_native.Get() != m_game_ui_tex.texture.Get())) {
                m_openvr_ui_suppressed.store(true, std::memory_order_release);
            }
        } else {
            commands.wait(INFINITE);
            draw_2d_view(commands, nullptr);

            bool stupid_never_dies_ui_copy_blocked = false;
            if (!use_2d_screen && ffsr->get_render_target_manager()->get_stupid_never_dies_ui_extent()) {
                auto* const source = native_ui_resource();
                const auto destination_desc = m_openvr.ui_tex.texture->GetDesc();
                const auto source_desc = source ? source->GetDesc() : D3D12_RESOURCE_DESC{};
                stupid_never_dies_ui_copy_blocked = !source ||
                    !uevr::stupid_never_dies_ui::copy_target_matches(source_desc, destination_desc);
                if (source && uevr::stupid_never_dies_ui::ui_target(source_desc,
                    static_cast<uint32_t>(source_desc.Width), source_desc.Height) &&
                    uevr::stupid_never_dies_ui::request_resize_once(m_stupid_never_dies_openvr_ui_resize_pending,
                        destination_desc, {static_cast<uint32_t>(source_desc.Width), source_desc.Height})) {
                    ffsr->set_should_recreate_textures(true);
                    SPDLOG_INFO("[StupidNeverDies][OpenVR] Queued one UI destination rebuild [{}x{}]->[{}x{}]; mismatched copy blocked",
                        destination_desc.Width, destination_desc.Height, source_desc.Width, source_desc.Height);
                }
            }

            if (is_right_eye_frame) {
                if (use_2d_screen && !halo_openvr_movie) {
                    commands.copy(m_2d_screen_tex[0].texture.Get(), m_openvr.ui_tex.texture.Get(), ENGINE_SRC_COLOR);
                } else if (ui_target != nullptr && !pre57_ui_rejected && !stupid_never_dies_ui_copy_blocked) {
                    commands.copy(native_ui_resource(), m_openvr.ui_tex.texture.Get(), ENGINE_SRC_COLOR);
                }
            } else if (use_2d_screen) {
                commands.copy(m_2d_screen_tex[0].texture.Get(), m_openvr.ui_tex.texture.Get(), ENGINE_SRC_COLOR);
            }

            clear_rt(commands);
            commands.execute();
            halo_openvr_image_ready = halo_openvr_image_recorded && !commands.poisoned && commands.waiting_for_fence;
        }
    } else if (runtime->is_openxr() && vr->m_openxr->can_run_frame_loop() && ensure_openxr_frame_began("d3d12_first_copy")) {
        ZoneScopedN("D3D12/UI composition");
        utility::pacing::ScopedEvent pacing_ui_copy{utility::pacing::Stage::ui_copy};
        const auto ui_copy_start = collect_frame_timing
            ? std::chrono::steady_clock::now()
            : std::chrono::steady_clock::time_point{};
        utility::ScopeGuard ui_copy_timing_guard{[&]() {
            if (collect_frame_timing) {
                m_perf_ui_copy.add(std::chrono::steady_clock::now() - ui_copy_start);
            }
        }};

        if (suppress_ui_copy) {
            SPDLOG_INFO_EVERY_N_SEC(2, "[OpenXR][debug] Skipping UI copy for perf isolation");
        } else {
            if (is_right_eye_frame) {
                if (use_2d_screen) {
                    if (is_afr) {
                        m_openxr.copy((uint32_t)runtimes::OpenXR::SwapchainIndex::UI_RIGHT, m_2d_screen_tex[0].texture.Get(), draw_2d_view, clear_rt, ENGINE_SRC_COLOR);
                    } else {
                        m_openxr.copy((uint32_t)runtimes::OpenXR::SwapchainIndex::UI, m_2d_screen_tex[0].texture.Get(),
                            draw_2d_view, std::nullopt, ENGINE_SRC_COLOR
#if defined(UEVR_ENABLE_QUAD_VIEWS)
                            , nullptr, std::nullopt, nullptr, nullptr, nullptr, nullptr, nullptr, quad_slate.cinematic.owner ? &quad_slate : nullptr
#endif
                        );
                        m_openxr.copy((uint32_t)runtimes::OpenXR::SwapchainIndex::UI_RIGHT, m_2d_screen_tex[1].texture.Get(),
                            std::nullopt, clear_rt, ENGINE_SRC_COLOR
#if defined(UEVR_ENABLE_QUAD_VIEWS)
                            , nullptr, std::nullopt, nullptr, nullptr, nullptr, nullptr, nullptr, quad_slate.cinematic.owner ? &quad_slate : nullptr
#endif
                        );
                    }
                } else if (ui_target != nullptr && !ue58_ui_copy_blocked) {
                    bool ue58_converted_ui_copied = false;
                    auto* ui_submit_texture = ue58_ui_uses_shader_conversion
                        ? (ue58_ui_submit_context != nullptr ? ue58_ui_submit_context->texture.Get() : nullptr)
                        : native_ui_resource();

                    if (ui_submit_texture == nullptr) {
                        SPDLOG_INFO_EVERY_N_SEC(
                            1,
                            "[UE5.8][SlateUI] skipping OpenXR UI layer copy this frame because no converted UI texture is available");
                    } else if (capture_dibr_single_view_ui_alpha) {
                        m_openxr.copy(
                            (uint32_t)runtimes::OpenXR::SwapchainIndex::UI,
                            ui_submit_texture,
                            draw_2d_view,
                            clear_rt,
                            ENGINE_SRC_COLOR,
                            nullptr,
                            [this, device](d3d12::CommandContext& commands, ID3D12Resource* submitted_ui_texture) {
                                // The normal UI copy is complete at this point.
                                // Keep a private alpha source for DIBR only;
                                // the original UI swapchain content and state
                                // are restored before OpenXR receives it.
                                capture_dibr_ui_alpha_snapshot(device, commands, submitted_ui_texture);
                            });
                        ue58_converted_ui_copied = ue58_ui_uses_shader_conversion;
                    } else {
#if defined(UEVR_ENABLE_QUAD_VIEWS)
                        const bool mirror_ui = request_mirror && vr->get_desktop_mirror_mode() == VR::DESKTOP_MIRROR_FULL;
                        // A retained scene texture can still pass the handoff check during LoadMap.
                        // Without a mirror, skip the try-lock on ordinary ticks. Recheck at xrEndFrame.
                        const bool check_load = openxr_runtime && openxr_runtime->quad_active() &&
                            openxr_runtime->quad->slate_load && !ue58_ui_uses_shader_conversion &&
                            (mirror_ui || uevr::quadview::LoadGap::eligible(vr->quad_engine_tick(), std::chrono::steady_clock::now()));
                        if ((mirror_ui || check_load) &&
                            active_ui_tex && active_ui_tex->texture.Get() == ui_submit_texture &&
                            ui_submit_texture != backbuffer.Get() && ui_submit_texture != real_backbuffer.Get() &&
                            (!ue58_ui_uses_shader_conversion || quad_fresh_conversion)) {
                            const auto targets = ffsr->get_render_target_manager();
                            std::unique_lock lock{openxr_runtime->sync_assignment_mtx, std::try_to_lock};
                            if (lock && (openxr_runtime->has_render_frame_count ? mirror_ui : check_load) && targets &&
                                targets->quad_mirror_ui(quad_allocation_slate()) == ui_target &&
                                targets->get_render_target() != ui_target) {
                                quad_slate.input = active_ui_tex;
                                quad_slate.loading = !openxr_runtime->has_render_frame_count;
                                quad_slate.receipt.epoch = openxr_runtime->quad->lifecycle.epoch();
                                quad_slate.receipt.frame = openxr_runtime->internal_render_frame_count;
                                quad_slate.receipt.dedicated = reinterpret_cast<uintptr_t>(ui_target);
                            }
                        }
#endif
                        m_openxr.copy(
                            (uint32_t)runtimes::OpenXR::SwapchainIndex::UI,
                            ui_submit_texture,
                            draw_2d_view,
                            clear_rt,
                            ENGINE_SRC_COLOR
#if defined(UEVR_ENABLE_QUAD_VIEWS)
                            , nullptr, std::nullopt, nullptr, nullptr, nullptr, nullptr, nullptr, quad_slate.input ? &quad_slate : nullptr
#endif
                        );
                        ue58_converted_ui_copied = ue58_ui_uses_shader_conversion;
                    }

                    if (ue58_converted_ui_copied &&
                        ue58_ui_submit_slot < UE58_CONVERTED_UI_SLOT_COUNT)
                    {
                        // This signal follows the OpenXR UI copy on the
                        // graphics queue, so the converted output stays
                        // immutable until the runtime-facing read retires.
                        mark_ue58_converted_ui_slot_consumed(ue58_ui_submit_slot);
                    }
                } else if (ui_target != nullptr && ue58_ui_copy_blocked) {
                    SPDLOG_INFO_EVERY_N_SEC(
                        1,
                        "[UE5.8][SlateUI] skipping OpenXR UI layer copy this frame because the Slate UI source was not safe to submit");
                }

                auto fw_rt = g_framework->get_rendertarget_d3d12();

                if (fw_rt && g_framework->is_drawing_anything()) {
                    if (is_ue58_runtime_cached()) {
                        m_openxr.copy_framework_ui_ue58(
                            fw_rt.Get(),
                            g_framework->get_d3d12_ui_generation(),
                            D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
                    } else {
                        m_openxr.copy((uint32_t)runtimes::OpenXR::SwapchainIndex::FRAMEWORK_UI, fw_rt.Get(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
                    }
                }
            } else if (use_2d_screen) {
                m_openxr.copy((uint32_t)runtimes::OpenXR::SwapchainIndex::UI, m_2d_screen_tex[0].texture.Get(), draw_2d_view, clear_rt, ENGINE_SRC_COLOR);
            } else if (!ue58_ui_uses_shader_conversion && m_game_ui_tex.commands.ready()) {
                m_game_ui_tex.commands.wait(INFINITE);
                draw_2d_view(m_game_ui_tex.commands, nullptr);
                clear_rt(m_game_ui_tex.commands);
                m_game_ui_tex.commands.execute();
            }
        }
    }

    // The dedicated UE5.8 UI copy invokes draw_2d_view only on the right-eye
    // AFR frame. Carry that completed desktop composition into the alternate
    // backbuffer so the spectator never alternates with the untouched game
    // Present. This is desktop-only and leaves all OpenXR images unchanged.
    if (carry_ue58_dedicated_ui_spectator &&
        !is_right_eye_frame &&
        !spectator_mirror_drawn &&
        m_ue58_dedicated_ui_spectator_valid)
    {
        if (carry_forward_spectator_backbuffer()) {
            spectator_mirror_drawn = true;
            SPDLOG_INFO_ONCE(
                "[UE5.8][spectator] Carrying the completed dedicated-UI spectator image across alternate Synced/AFR desktop presents");
        } else {
            SPDLOG_WARNING_EVERY_N_SEC(
                2,
                "[UE5.8][spectator] No completed desktop backbuffer or command slot was ready for AFR spectator carry-forward");
        }
    }

    // A valid separate eye can exist even when no Slate texture was published.
    // Use an already-created command context and leave the normal mirror alone if busy.
    if (pair_mirror && !spectator_mirror_drawn && spectator_capture_current &&
        (ui_target == nullptr || vr->get_desktop_mirror_mode() == VR::DESKTOP_MIRROR_SCENE_ONLY) &&
        effective_game_tex != nullptr &&
        choose_spectator_source(*effective_game_tex, false, true) == spectator::Source::native_fix_right) {
        for (auto& commands : m_generic_commands) {
            if (!commands.ready() || !commands.try_wait() || commands.has_commands) { continue; }
            if (draw_spectator_view(commands, is_right_eye_frame, m_scene_capture_tex,
                spectator::Source::native_fix_right, &unavailable_ui)) {
                commands.execute();
                spectator_mirror_drawn = true;
            }
            break;
        }
    }

    // UE5.8 can render Slate directly into the scene without publishing a
    // dedicated UI target. In that case draw_2d_view is never invoked and the
    // desktop backbuffer remains cleared even though HMD submission succeeds.
    // Mirror the already-validated scene texture only. EndRenderFrame has
    // transitioned this separate stereo target to SRVMask before Present, so
    // the spectator must not describe it as an active render target.
    if (pair_mirror && is_ue58_runtime_cached() &&
        !defer_dibr_single_view_spectator &&
        !spectator_mirror_drawn &&
        !use_2d_screen &&
        ui_target == nullptr &&
        !m_skip_spectator_view_for_volatile_external_rt &&
        vr->m_desktop_fix->value() &&
        effective_game_tex != nullptr &&
        effective_game_tex->texture.Get() != nullptr &&
        effective_game_tex->srv_heap != nullptr &&
        ensure_ue58_spectator_texture(device, effective_game_tex->texture.Get()))
    {
        auto& spectator_commands = m_ue58_spectator_tex.commands;
        const auto spectator_desc = effective_game_tex->texture->GetDesc();
        const auto source = choose_spectator_source(*effective_game_tex, true, false);
        const auto eye = spectator::source_rect(spectator_desc.Width, spectator_desc.Height, source);
        if (eye && spectator_commands.wait(INFINITE)) {
            D3D12_BOX box{eye->left, eye->top, 0, eye->right, eye->bottom, 1};
            spectator_commands.copy_region(effective_game_tex->texture.Get(), m_ue58_spectator_tex.texture.Get(),
                &box, scene_source_state, ENGINE_SRC_COLOR);
            if (keep_legacy_spectator_mode) {
                draw_spectator_view(spectator_commands.cmd_list.Get(), is_right_eye_frame,
                    &m_ue58_spectator_tex, ENGINE_SRC_COLOR, true, true,
                    ue60_openxr ? &unavailable_ui : nullptr);
                spectator_mirror_drawn = true;
            } else {
                spectator_mirror_drawn = draw_spectator_view(spectator_commands, is_right_eye_frame,
                    m_ue58_spectator_tex, spectator::Source::whole,
                    ue60_openxr ? &unavailable_ui : nullptr);
            }
            spectator_commands.execute();

            SPDLOG_INFO_ONCE(
                "[UE5.8][spectator] Mirroring owned eye copy from validated scene source={} [{}x{} fmt={}] because the borrowed engine SRV is not spectator-safe",
                (uintptr_t)effective_game_tex->texture.Get(), spectator_desc.Width, spectator_desc.Height, (uint32_t)spectator_desc.Format);
        }
    }

    ComPtr<ID3D12Resource> scene_depth_tex{};
    ComPtr<ID3D12Resource> dibr_depth_tex{};

    // DIBR depth tracing uses the actual scene source extent to select a
    // matching DSV/RDG candidate, without retaining or submitting that
    // candidate yet.
    if (vr->is_dibr_depth_trace_requested() && backbuffer.Get() != nullptr) {
        const auto source_desc = backbuffer->GetDesc();
        m_dibr_depth_capture.set_depth_trace_expected_extent(
            static_cast<uint32_t>(source_desc.Width),
            source_desc.Height);
    }

    // DIBR consumes SceneDepthZ internally even when compositor depth submit
    // is disabled. The opt-in DSV/RDG depth-copy path uses a separately owned
    // shader-readable copy for DIBR, leaving pooled SceneDepthZ untouched for
    // normal OpenXR depth submit.
    const auto needs_dibr_depth = vr->is_dibr_preview_active();
    const auto dibr_uses_dsv_depth_capture = needs_dibr_depth && vr->is_dibr_ue5_rdg_depth_capture_enabled();
    if (dibr_uses_dsv_depth_capture) {
        dibr_depth_tex = m_dibr_depth_capture.captured_depth_snapshot();
    }

    const auto should_submit_depth = vr->is_depth_enabled() && runtime->is_depth_allowed();
    if (should_submit_depth || (needs_dibr_depth && !dibr_uses_dsv_depth_capture)) {
        auto& rt_pool = vr->get_render_target_pool_hook();
        scene_depth_tex = rt_pool->get_texture<ID3D12Resource>(L"SceneDepthZ");

        if (scene_depth_tex != nullptr) {
            const auto desc = scene_depth_tex->GetDesc();

            if (should_submit_depth && runtime->is_openxr()) {
                const auto depth_decision = evaluate_depth_candidate(vr, desc);
                if (depth_decision == DepthCandidateDecision::Reject ||
                    depth_decision == DepthCandidateDecision::Defer)
                {
                    scene_depth_tex.Reset();
                } else if (depth_decision == DepthCandidateDecision::ResizeReady ||
                    vr->m_openxr->needs_depth_resize(desc.Width, desc.Height) ||
                    m_openxr.made_depth_with_null_defaults)
                {
                    uint32_t reasons = SWAPCHAIN_RECREATE_DEPTH_EXTENT;
                    if (m_openxr.made_depth_with_null_defaults) {
                        reasons |= SWAPCHAIN_RECREATE_DEPTH_NULL_DEFAULTS;
                    }
                    log_openxr_swapchain_recreate(vr, reasons, (uint32_t)desc.Width, (uint32_t)desc.Height);
                    auto bodycam_frame_loop_guard = acquire_bodycam_openxr_reconfigure_guard(vr, reasons);
                    prepare_openxr_swapchain_recreate(vr, reasons);
                    m_openxr.create_swapchains(); // recreate swapchains to match the new depth size
                }
            }
        }

    #ifdef AFR_DEPTH_TEMP_DISABLED
        if (is_actually_afr) {
            scene_depth_tex.Reset();
        }
    #endif
    }

    if (!dibr_uses_dsv_depth_capture) {
        dibr_depth_tex = scene_depth_tex;
    }

    if (shf_using_mono_expansion && scene_depth_tex != nullptr) {
        if (shf_texture_diagnostics_enabled()) {
            SPDLOG_INFO_EVERY_N_SEC(2, "[SHf][D3D12] Suppressing depth submit while mono cutscene expansion is active");
        }
        scene_depth_tex.Reset();
    }

    if (dune_using_hmd_mono_expansion && scene_depth_tex != nullptr) {
        SPDLOG_INFO_EVERY_N_SEC(2, "[Dune][D3D12] Suppressing depth submit while HMD mono scene expansion is active");
        scene_depth_tex.Reset();
    }

    if (halo_electra_renderer_2d_screen && scene_depth_tex != nullptr) {
        SPDLOG_INFO_EVERY_N_SEC(2, "[Halo][D3D12] Suppressing depth submit while the renderer-only cinematic quad is active");
        scene_depth_tex.Reset();
    }

    if ((debug_disable_depth_submit || debug_submit_empty_frame || debug_skip_scene_copy) && scene_depth_tex != nullptr) {
        SPDLOG_INFO_EVERY_N_SEC(2, "[OpenXR][debug] Suppressing depth submit for perf isolation");
        scene_depth_tex.Reset();
    }

    // DIBR is a self-contained scene-source replacement. It deliberately runs
    // before the existing copy/submission code so OpenXR consumes it through
    // the normal double-wide path; UI, spectator, timing, and swapchains stay
    // exactly as they are for Native/Synced/AFR.
    if (vr->is_dibr_preview_active()) {
        m_dibr_was_active = true;
    }

    const auto dibr_preview_succeeded = vr->is_dibr_preview_active() &&
        run_dibr_preview(
            vr,
            device,
            backbuffer.Get(),
            scene_source_state,
            dibr_depth_tex.Get(),
            dibr_uses_dsv_depth_capture ? ENGINE_SRC_COLOR : ENGINE_SRC_DEPTH);

    if (vr->is_dibr_preview_active()) {
        const auto source_desc = backbuffer.Get() != nullptr ? backbuffer->GetDesc() : D3D12_RESOURCE_DESC{};
        note_dibr_single_view_preview_result(dibr_preview_succeeded, dibr_preview_succeeded ? &source_desc : nullptr);
    }

    if (dibr_preview_succeeded) {
        // The DSV/RDG observer captures before the engine overwrites the next
        // scene depth. Re-arm exactly once after consuming this snapshot rather
        // than copying every matching depth transition in the current frame.
        if (dibr_uses_dsv_depth_capture) {
            m_dibr_depth_capture.request_ue5_rdg_depth_capture();
        }
        if (m_dibr_active_present_tex != nullptr) {
            backbuffer = m_dibr_active_present_tex->texture;
        }
        scene_source_state = D3D12_RESOURCE_STATE_RENDER_TARGET;
        SPDLOG_INFO_ONCE("[DIBR] Preview scene source is active. The engine still renders both views in this safety-first phase.");
    }

    if (defer_dibr_single_view_spectator) {
        auto& spectator_commands = m_generic_commands[frame_count % m_generic_commands.size()];
        if (spectator_commands.ready()) {
            spectator_commands.wait(INFINITE);

            auto* spectator_source = effective_game_tex;
            auto spectator_source_state = scene_source_state;
            if (dibr_preview_succeeded && m_dibr_active_present_tex != nullptr) {
                spectator_source = m_dibr_active_present_tex;
                spectator_source_state = D3D12_RESOURCE_STATE_RENDER_TARGET;
            }

            if (spectator_source != nullptr && spectator_source->texture != nullptr) {
                draw_spectator_view(
                    spectator_commands.cmd_list.Get(),
                    is_right_eye_frame,
                    spectator_source,
                    spectator_source_state,
                    true);

                if (!ue58_ui_uses_shader_conversion && active_ui_tex != nullptr && active_ui_tex->texture != nullptr) {
                    const float ui_clear_color[] = {0.0f, 0.0f, 0.0f, ui_invert_alpha};
                    spectator_commands.clear_rtv(*active_ui_tex, ui_clear_color, ENGINE_SRC_COLOR);
                }

                // This path records SpriteBatch commands directly rather than
                // through a CommandContext helper, so explicitly submit them.
                spectator_commands.has_commands = true;
                spectator_commands.execute();
                SPDLOG_INFO_ONCE("[DIBR][spectator] Mirroring the synthesized packed scene after DIBR instead of the intentionally empty engine eye");
            }
        } else {
            SPDLOG_WARNING_EVERY_N_SEC(2, "[DIBR][spectator] Deferred mirror command context is unavailable");
        }
    }

    const bool openvr_verified_scene = runtime->is_openvr() &&
        !vr->is_extreme_compatibility_mode_enabled() && !vr->is_splitscreen_compatibility_enabled() &&
        !vr->is_stereo_emulation_enabled() && !vr->is_sceneview_compatibility_enabled() &&
        (dead_island_2_synced_mode || is_dune_awakening_current_game() || stalker_openvr_exact ||
         (vr->is_using_native_stereo() && !use_2d_screen &&
          (sdk::ue59::reviewed_runtime() || (vr->is_native_stereo_fix_enabled() &&
            (is_pbz_ue574_dx12_current_game() || is_paradox_drive_ue58_dx12_current_game())))));
    if (openvr_verified_scene && !is_actually_afr && backbuffer && m_openvr.get_left().texture &&
        m_openvr.get_right().texture) {
        const auto source = backbuffer->GetDesc();
        const auto left = m_openvr.get_left().texture->GetDesc(), right = m_openvr.get_right().texture->GetDesc();
        const auto width = vr->get_hmd_width(), height = vr->get_hmd_height();
        if (width && height && uevr::openvr_resources::single_color_image(source) &&
            uevr::openvr_resources::bgra8(source.Format) && source.Width == 2ull * width && source.Height == height &&
            (left.Width != width || right.Width != width || left.Height != height || right.Height != height)) {
            m_force_reset = true;
            suppress_scene_copy = true;
        }
    }
    const auto openvr_current_eye = [&]() -> OpenVR::EyeInput {
        const auto desc = backbuffer->GetDesc();
        const bool single = (dune_using_hmd_mono_expansion || dune_true_stereo_submit_active || dune_openvr_single_eye) &&
            desc.Width == static_cast<uint64_t>(vr->get_hmd_width());
        return {backbuffer.Get(), scene_source_state, !single, false};
    };
    const auto openvr_withhold_scene = [&]() {
        m_submitted_left_eye = false;
        vr->m_submitted = false;
        runtime->frame_synced = false;
        SPDLOG_INFO_EVERY_N_SEC(2, "[OpenVR] Withheld eye submission until current scene and copy resources agree");
        return vr::VRCompositorError_None;
    };

    // If m_frame_count is even, we're rendering the left eye.
    if (is_left_eye_frame) {
        m_submitted_left_eye = true;

        // OpenXR texture
        if (runtime->is_openxr() && vr->m_openxr->can_run_frame_loop() && allow_openxr_scene_copy("dune_d3d12_left_scene_copy")) {
            ZoneScopedN("D3D12/Scene copy");
            utility::pacing::ScopedEvent pacing_scene_copy{utility::pacing::Stage::scene_copy};
            const auto swapchain_copy_start = collect_frame_timing
                ? std::chrono::steady_clock::now()
                : std::chrono::steady_clock::time_point{};
            utility::ScopeGuard swapchain_copy_timing_guard{[&]() {
                if (collect_frame_timing) {
                    m_perf_swapchain_copy.add(std::chrono::steady_clock::now() - swapchain_copy_start);
                }
            }};

            D3D12_BOX src_box{};
            src_box.left = 0;
            src_box.top = 0;
            src_box.bottom = m_backbuffer_size[1];
            src_box.front = 0;
            src_box.back = 1;

            if (dune_using_hmd_mono_expansion && backbuffer.Get() != nullptr) {
                const auto source_desc = backbuffer->GetDesc();
                src_box.right = (UINT)source_desc.Width;
                src_box.bottom = source_desc.Height;
            } else if (vr->is_extreme_compatibility_mode_enabled()) {
                src_box.right = m_backbuffer_size[0];
            } else {
                src_box.right = m_backbuffer_size[0] / 2;
            }

            if (suppress_scene_copy) {
                SPDLOG_INFO_EVERY_N_SEC(2, "[OpenXR][debug] Skipping left-eye scene copy for perf isolation");
                if (!debug_submit_empty_frame) {
                    m_openxr.copy((uint32_t)runtimes::OpenXR::SwapchainIndex::AFR_LEFT_EYE, nullptr, scene_source_state, nullptr);
                }
            } else {
                m_openxr.copy((uint32_t)runtimes::OpenXR::SwapchainIndex::AFR_LEFT_EYE, backbuffer.Get(), scene_source_state, &src_box);

                if (scene_depth_tex != nullptr && !dead_island_2_afr_depth_disabled) {
                    m_openxr.copy((uint32_t)runtimes::OpenXR::SwapchainIndex::AFR_DEPTH_LEFT_EYE, scene_depth_tex.Get(), ENGINE_SRC_DEPTH, nullptr);
                }
            }
        }

        // OpenVR texture
        // Copy the back buffer to the left eye texture
        if (runtime->is_openvr()) {
            if (openvr_verified_scene) {
                if (suppress_scene_copy || !m_openvr.copy_verified(device, command_queue, openvr_current_eye(), {})) {
                    return openvr_withhold_scene();
                }
            } else {
                m_openvr.copy_left(backbuffer.Get(), scene_source_state);
            }

            auto openvr = vr->get_runtime<runtimes::OpenVR>();
            const auto submit_pose = openvr->get_pose_for_submit();

            vr::D3D12TextureData_t left {
                m_openvr.get_left().texture.Get(),
                command_queue,
                0
            };
            
            vr::VRTextureWithPose_t left_eye{
                (void*)&left, vr::TextureType_DirectX12, vr::ColorSpace_Auto,
                submit_pose
            };
            const auto left_bounds = vr::VRTextureBounds_t{runtime->view_bounds[0][0], runtime->view_bounds[0][2],
                                                           runtime->view_bounds[0][1], runtime->view_bounds[0][3]};
            record_native_submit(frame_diag::Runtime::openvr, frame_diag::Stage::submit_attempt, 0, 0);
            auto e = UEVR_TRACY_CALL("D3D12/OpenVR Submit", vr::VRCompositor()->Submit(vr::Eye_Left, &left_eye, &left_bounds, vr::EVRSubmitFlags::Submit_TextureWithPose));
            record_native_submit(frame_diag::Runtime::openvr, frame_diag::Stage::submit_result, static_cast<int32_t>(e), 0);

            if (e != vr::VRCompositorError_None) {
                if (openvr_verified_scene) { m_submitted_left_eye = false; }
                spdlog::error("[VR] VRCompositor failed to submit left eye: {}", (int)e);
                return e;
            }
        }
    } else {
        utility::ScopeGuard __{[&]() {
            m_submitted_left_eye = false;
        }};

        // OpenXR texture
        if (runtime->is_openxr() && vr->m_openxr->can_run_frame_loop() && allow_openxr_scene_copy("dune_d3d12_right_scene_copy")) {
            ZoneScopedN("D3D12/Scene copy");
            utility::pacing::ScopedEvent pacing_scene_copy{utility::pacing::Stage::scene_copy};
            const auto swapchain_copy_start = collect_frame_timing
                ? std::chrono::steady_clock::now()
                : std::chrono::steady_clock::time_point{};
            utility::ScopeGuard swapchain_copy_timing_guard{[&]() {
                if (collect_frame_timing) {
                    m_perf_swapchain_copy.add(std::chrono::steady_clock::now() - swapchain_copy_start);
                }
            }};

#if defined(UEVR_ENABLE_QUAD_VIEWS)
            const auto returning_to_native = [&] {
                if (!openxr_runtime->quad || openxr_runtime->quad_active() ||
                    !openxr_runtime->quad->native_return.ticket()) { return false; }
                std::scoped_lock lock{openxr_runtime->sync_assignment_mtx};
                const auto& stereo = vr->get_fake_stereo_hook();
                if (!stereo) { return true; }
                auto* targets = stereo->get_render_target_manager();
                if (verified_scene_handoff && openxr_runtime->has_render_frame_count && targets &&
                    backbuffer.Get() == m_game_tex.texture.Get() && openxr_runtime->quad->native_return.accept(
                        openxr_runtime->internal_render_frame_count,
                        reinterpret_cast<uintptr_t>(targets->verified_quad_viewport()), targets->get_scene_capture_generation())) {
                    spdlog::info("[QuadViews] Verified fresh Native render frame {}", openxr_runtime->internal_render_frame_count);
                    return false;
                }
                return true;
            };
            if (returning_to_native()) {
                omit_native_fix_scene = true;
            } else if (openxr_runtime->quad && vr->is_using_native_stereo() &&
                !vr->is_native_stereo_fix_enabled() && !use_2d_screen && !verified_scene_handoff) {
                omit_native_fix_scene = true;
                SPDLOG_INFO_EVERY_N_SEC(3, "[QuadViews] Waiting for verified viewport scene access");
            } else if (openxr_runtime->quad_active()) {
                // A Quad session never consumes the stereo atlas or stereo depth path.
                omit_native_fix_scene = true;
                if (verified_scene_handoff && scene_source_state == handoff_state &&
                    !suppress_scene_copy && !debug_submit_empty_frame && !vr->quad_blocker() &&
                    !use_2d_screen && !is_actually_afr && !native_stereo_packet &&
                    backbuffer.Get() == m_game_tex.texture.Get()) {
                    m_openxr.copy_quad_scene(backbuffer.Get(), scene_source_state, quad_snapshot);
                }
            } else if (openxr_runtime->quad && verified_scene_handoff && !suppress_scene_copy &&
                       backbuffer.Get() == m_game_tex.texture.Get() &&
                       openxr_runtime->quad->defer_initial_scene(native_copy)) {
                omit_native_fix_scene = true;
            } else {
#endif
            if (is_actually_afr && !is_afr && !m_submitted_left_eye) {
                D3D12_BOX src_box{};
                src_box.left = 0;
                src_box.top = 0;
                src_box.bottom = m_backbuffer_size[1];
                src_box.front = 0;
                src_box.back = 1;

                if (dune_using_hmd_mono_expansion && backbuffer.Get() != nullptr) {
                    const auto source_desc = backbuffer->GetDesc();
                    src_box.right = (UINT)source_desc.Width;
                    src_box.bottom = source_desc.Height;
                } else if (vr->is_extreme_compatibility_mode_enabled()) {
                    src_box.right = m_backbuffer_size[0];
                } else {
                    src_box.right = m_backbuffer_size[0] / 2;
                }

                if (suppress_scene_copy) {
                    SPDLOG_INFO_EVERY_N_SEC(2, "[OpenXR][debug] Skipping staged left-eye scene copy for perf isolation");
                    if (!debug_submit_empty_frame) {
                        m_openxr.copy((uint32_t)runtimes::OpenXR::SwapchainIndex::AFR_LEFT_EYE, nullptr, scene_source_state, nullptr);
                    }
                } else {
                    m_openxr.copy((uint32_t)runtimes::OpenXR::SwapchainIndex::AFR_LEFT_EYE, backbuffer.Get(), scene_source_state, &src_box);

                    if (scene_depth_tex != nullptr && !dead_island_2_afr_depth_disabled) {
                        m_openxr.copy((uint32_t)runtimes::OpenXR::SwapchainIndex::AFR_DEPTH_LEFT_EYE, scene_depth_tex.Get(), ENGINE_SRC_DEPTH, nullptr);
                    }
                }
            }

            if (is_actually_afr) {
                D3D12_BOX src_box{};

                if (dune_using_hmd_mono_expansion && backbuffer.Get() != nullptr) {
                    const auto source_desc = backbuffer->GetDesc();
                    src_box.left = 0;
                    src_box.right = (UINT)source_desc.Width;
                    src_box.top = 0;
                    src_box.bottom = source_desc.Height;
                    src_box.front = 0;
                    src_box.back = 1;
                } else if (!vr->is_extreme_compatibility_mode_enabled()) {
                    if (!is_afr && !dead_island_2_synced_current_eye_source && !nascar_synced_current_eye_source) {
                        src_box.left = m_backbuffer_size[0] / 2;
                        src_box.right = m_backbuffer_size[0];
                        src_box.top = 0;
                        src_box.bottom = m_backbuffer_size[1];
                        src_box.front = 0;
                        src_box.back = 1;
                    } else { // Validated sequential sources keep each eye in the current-eye region, even on a repeated submit.
                        src_box.left = 0;
                        src_box.right = m_backbuffer_size[0] / 2;
                        src_box.top = 0;
                        src_box.bottom = m_backbuffer_size[1];
                        src_box.front = 0;
                        src_box.back = 1;
                    }   
                } else {
                    src_box.left = 0;
                    src_box.right = m_backbuffer_size[0];
                    src_box.top = 0;
                    src_box.bottom = m_backbuffer_size[1];
                    src_box.front = 0;
                    src_box.back = 1;
                }

                if (suppress_scene_copy) {
                    SPDLOG_INFO_EVERY_N_SEC(2, "[OpenXR][debug] Skipping right-eye scene copy for perf isolation");
                    if (!debug_submit_empty_frame) {
                        m_openxr.copy((uint32_t)runtimes::OpenXR::SwapchainIndex::AFR_RIGHT_EYE, nullptr, scene_source_state, nullptr);
                    }
                } else {
                    m_openxr.copy((uint32_t)runtimes::OpenXR::SwapchainIndex::AFR_RIGHT_EYE, backbuffer.Get(), scene_source_state, &src_box);

                    if (scene_depth_tex != nullptr && !dead_island_2_afr_depth_disabled) {
                        m_openxr.copy((uint32_t)runtimes::OpenXR::SwapchainIndex::AFR_DEPTH_RIGHT_EYE, scene_depth_tex.Get(), ENGINE_SRC_DEPTH, nullptr);
                    }
                }
            } else {
                // Copy over the entire double wide, or submit native stereo as texture-array slices.
                if (suppress_scene_copy) {
                    SPDLOG_INFO_EVERY_N_SEC(2, "[OpenXR][debug] Skipping double-wide scene copy for perf isolation");
                    if (!debug_submit_empty_frame) {
                        m_openxr.copy((uint32_t)runtimes::OpenXR::SwapchainIndex::DOUBLE_WIDE, nullptr, scene_source_state, nullptr);
                    }
                } else {
                    const auto native_stereo_array_swapchain = (uint32_t)runtimes::OpenXR::SwapchainIndex::NATIVE_STEREO_ARRAY;
                    const auto use_native_array_submit =
                        vr->is_native_stereo_fix_texture_array_submit_enabled() &&
                        vr->is_native_stereo_array_ready();

                    if (vr->is_using_mono()) {
                        bool recorded = false;
                        vr->m_openxr->note_mono_copy(static_cast<uint32_t>(frame_count), false);
                        const bool submitted = m_openxr.copy(
                            (uint32_t)runtimes::OpenXR::SwapchainIndex::DOUBLE_WIDE, nullptr,
                            [source = backbuffer, scene_source_state, device, &recorded](
                                d3d12::CommandContext& commands, ID3D12Resource* destination) {
                                if (!commands.ready()) { return; }
                                recorded = uevr::mono::dx12::copy_scene(commands.cmd_list.Get(), device,
                                    source.Get(), destination, scene_source_state, D3D12_RESOURCE_STATE_RENDER_TARGET);
                                if (recorded) { commands.has_commands = true; }
                            }, std::nullopt, scene_source_state, nullptr, std::nullopt, backbuffer.Get());
                        vr->m_openxr->note_mono_copy(static_cast<uint32_t>(frame_count), submitted && recorded);
                        if (!submitted || !recorded) {
                            vr->set_mono_status("Waiting: Mono scene/device/format/extent or GPU copy validation failed");
                        }
                    } else {
                        if (use_native_array_submit) {
                            const auto source_desc = backbuffer->GetDesc();
                            const auto half_width = static_cast<UINT>(source_desc.Width / 2);
                            D3D12_BOX left_box{0, 0, 0, half_width, source_desc.Height, 1};
                            D3D12_BOX right_box{half_width, 0, 0, static_cast<UINT>(source_desc.Width), source_desc.Height, 1};
                            OpenXR::NativeArraySources sources{backbuffer, backbuffer};
                            auto left_state = scene_source_state, right_state = scene_source_state;
                            const bool native_capture = !shf_using_mono_expansion && native_stereo_packet &&
                                m_scene_capture_tex.texture && m_game_tex.texture;
                            if (native_capture) {
                                sources = {m_game_tex.texture, m_scene_capture_tex.texture};
                                left_state = verified_scene_handoff && sources[0].Get() == backbuffer.Get()
                                    ? scene_source_state : D3D12_RESOURCE_STATE_RENDER_TARGET;
                                right_state = D3D12_RESOURCE_STATE_RENDER_TARGET;
                                right_box = {0, 0, 0, m_scene_capture_width, m_scene_capture_height, 1};
                            }
                            D3D12_RESOURCE_DESC expected{};
                            expected.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
                            expected.Width = vr->get_hmd_width(); expected.Height = vr->get_hmd_height();
                            expected.DepthOrArraySize = 2; expected.MipLevels = 1; expected.SampleDesc.Count = 1;
                            expected.Format = DXGI_FORMAT_B8G8R8A8_UNORM_SRGB;
                            bool recorded = false;
                            ID3D12Resource* array_destination{};
                            // Own the selection through copy/release; failed copies must not consume it.
                            const auto complete_array_copy = [native_stereo_packet, native_stereo_hook, native_frame_ticket](
                                bool native_capture, ID3D12Resource* source, ID3D12Resource* destination) {
                                if (!native_capture || !native_stereo_packet || !native_stereo_hook) { return; }
                                if (native_frame_ticket) {
                                    native_stereo_hook->record_native_frame_stage(*native_stereo_packet, native_frame_ticket,
                                        frame_diag::Backend::d3d12, frame_diag::Runtime::openxr, frame_diag::Stage::copy_recorded,
                                        0, 2, 0, source, destination);
                                }
                                native_stereo_hook->note_native_stereo_frame_packet_consumed(native_stereo_packet->serial);
                            };
                            if (uevr::native_array::pair_copy(sources[0]->GetDesc(), sources[1]->GetDesc(), expected, left_box, right_box)) {
                                native_stereo_array_submit_active = m_openxr.copy(native_stereo_array_swapchain, nullptr,
                                    [sources, left_box, right_box, left_state, right_state, &recorded, &array_destination](
                                        d3d12::CommandContext& commands, ID3D12Resource* dst) mutable {
                                        if (!commands.ready() || !dst || !uevr::native_array::pair_copy(
                                            sources[0]->GetDesc(), sources[1]->GetDesc(), dst->GetDesc(), left_box, right_box)) { return; }
                                        recorded = commands.copy_pair_to_array(sources[0].Get(), sources[1].Get(), dst,
                                            left_box, right_box, left_state, right_state);
                                        if (recorded) { array_destination = dst; }
                                    }, std::nullopt, D3D12_RESOURCE_STATE_RENDER_TARGET, nullptr, std::nullopt, nullptr, nullptr, &sources) && recorded;
                            }
                            m_openxr.note_native_array_copy(native_stereo_array_submit_active);
                            vr->m_openxr->note_native_array_copy(native_stereo_array_submit_active);
                            if (native_stereo_array_submit_active) {
                                SPDLOG_INFO_ONCE("[OpenXR][native] Texture-array submit active: validated left/right slices");
                                complete_array_copy(native_capture, sources[1].Get(), array_destination);
                            } else {
                                m_openxr.release_acquired(native_stereo_array_swapchain);
                                SPDLOG_INFO_ONCE("[OpenXR][native] Array copy not validated; preserving double-wide fallback");
                            }
                        }
                        if (!native_stereo_array_submit_active) {
                            using Source = uevr::ue60::GlorySource;
                            if (glory_frame.ui_generation && !use_2d_screen && !stalker_exact && !use_native_array_submit &&
                                !scene_depth_tex && !shf_using_mono_expansion && !dune_using_hmd_mono_expansion &&
                                !openxr_runtime->push_dummy_projection && !suppress_scene_copy) {
                                const bool enabled = vr->is_native_stereo_fix_enabled();
                                if (enabled && native_stereo_packet && scene_capture_packet_ready) {
                                    glory_frame.source = Source::Split;
                                } else if (!native_stereo_packet && (!enabled || !had_native_capture)) {
                                    glory_frame.source = enabled ? Source::Warming : Source::Native;
                                }
                                if ((glory_frame.source == Source::Split && !had_native_capture) ||
                                    (glory_frame.source == Source::Native && had_native_capture)) {
                                    glory_frame.bridge = openxr_runtime->can_bridge_glory(glory_frame);
                                }
                            }
                            auto* const receipt = glory_frame.source != Source::None ? &glory_frame : nullptr;
                            if (glory_frame.bridge) {
                                // Leave DOUBLE_WIDE untouched. The last released image and
                                // its projection stay together; UI is still submitted live.
                            } else if (stalker_exact) {
                                copy_stalker_pair();
                            } else if (native_stereo_packet == nullptr ||
                                       m_scene_capture_tex.texture.Get() == nullptr ||
                                       shf_using_mono_expansion || dune_using_hmd_mono_expansion) {
                                // A packed target does not prove that the engine rendered both eyes after a split.
                                omit_native_fix_scene = stale_native_capture.may_withhold(
                                    m_scene_capture_generation, cached_capture_is_current, m_last_native_fix_guarded_serial) &&
                                    !use_2d_screen && !shf_using_mono_expansion && !dune_using_hmd_mono_expansion &&
                                    backbuffer.Get() == m_game_tex.texture.Get() &&
                                    (scene_source_state == D3D12_RESOURCE_STATE_RENDER_TARGET || verified_scene_handoff) &&
                                    openxr_runtime->frame_state.shouldRender == XR_TRUE;
                                if (!omit_native_fix_scene) {
                                    m_openxr.copy((uint32_t)runtimes::OpenXR::SwapchainIndex::DOUBLE_WIDE, backbuffer.Get(),
                                        std::nullopt, std::nullopt, scene_source_state, nullptr,
                                        std::nullopt, nullptr, nullptr, nullptr, receipt
#if defined(UEVR_ENABLE_QUAD_VIEWS)
                                    , native_copy.ticket && verified_scene_handoff && scene_source_state == handoff_state &&
                                        backbuffer.Get() == m_game_tex.texture.Get() && !debug_submit_empty_frame &&
                                        !native_stereo_packet && !vr->quad_blocker() ? &native_copy : nullptr
#endif
                                        );
                                } else {
                                    m_last_native_fix_guarded_serial = stale_native_capture.serial;
                                }
                            } else {
                                m_openxr.copy((uint32_t)runtimes::OpenXR::SwapchainIndex::DOUBLE_WIDE, nullptr,
                                    pre_render, std::nullopt, D3D12_RESOURCE_STATE_RENDER_TARGET, nullptr,
                                    std::nullopt, nullptr, nullptr, nullptr, receipt);
                            }
                        }
                    }

                    if (!omit_native_fix_scene && scene_depth_tex != nullptr && !native_stereo_array_submit_active) {
                        m_openxr.copy((uint32_t)runtimes::OpenXR::SwapchainIndex::DEPTH, scene_depth_tex.Get(), ENGINE_SRC_DEPTH, nullptr);
                    }
                }
            }
#if defined(UEVR_ENABLE_QUAD_VIEWS)
            }
#endif
        }

        // OpenVR texture
        // Copy the back buffer to the left and right eye textures.
        if (runtime->is_openvr()) {
            auto openvr = vr->get_runtime<runtimes::OpenVR>();
            auto submit_pose = openvr->get_pose_for_submit();
            std::array<vr::VRTextureBounds_t, 2> submit_bounds{{
                {runtime->view_bounds[0][0], runtime->view_bounds[0][2], runtime->view_bounds[0][1], runtime->view_bounds[0][3]},
                {runtime->view_bounds[1][0], runtime->view_bounds[1][2], runtime->view_bounds[1][1], runtime->view_bounds[1][3]}}};
            bool movie_accepted = false;
            if (wants_dispatch_movie) {
                namespace movie = uevr::dispatch_movie;
                if (const auto frame = movie::read(); frame && frame->texture12 && movie::current(*frame)) {
                    const auto state = movie::source_state(*frame, device, command_queue, g_framework->get_d3d12_hook()->get_swap_chain());
                    if (state) {
                        movie_accepted = submit_openvr_movie(vr, device, command_queue, frame->texture12.Get(), *state,
                            frame->width, frame->height, &*frame);
                    }
                }
            } else if (halo_openvr_image_ready && vr->is_halo_electra_cinematic_active()) {
                auto* texture = m_2d_screen_tex[0].texture.Get();
                const auto desc = texture->GetDesc();
                if (desc.Width <= 8192) {
                    movie_accepted = submit_openvr_movie(vr, device, command_queue, texture, ENGINE_SRC_COLOR,
                        static_cast<uint32_t>(desc.Width), desc.Height);
                }
            }
            if (!movie_accepted) { vr->get_overlay_component().clear_openvr_movie(); }
            auto* black = movie_accepted ? m_openvr_cinematic.black.texture.Get() : nullptr;
            bool left_submitted = false;
            bool verified_capture = false;
            bool stalker_reused = false;
            stalker::PairIdentity stalker_identity{};
            const auto stalker_now = [&] {
                return std::chrono::duration_cast<std::chrono::milliseconds>(
                    std::chrono::steady_clock::now().time_since_epoch()).count();
            };
            auto* left_output = m_openvr.get_left().texture.Get();
            auto* right_output = m_openvr.get_right().texture.Get();

            if (stalker_openvr_exact && !black) {
                if (!vr->is_stalker2_openvr_pair_experiment_enabled()) {
                    m_stalker2_openvr_pair = {};
                    return openvr_withhold_scene();
                }
                if (!stalker_openvr_frame_proven) { return openvr_withhold_scene(); }
                const auto latest = ffsr->stalker2_latest_packet();
                const auto capture = ffsr->get_render_target_manager()->get_scene_capture_target_snapshot();
                ComPtr<ID3D12Resource> right;
                if (capture) { capture->native_resource.As(&right); }
                auto& cached = m_stalker2_openvr_pair;
                stalker_identity = {ffsr->stalker2_native_epoch(), capture ? capture->generation : 0,
                    latest ? latest->serial : 0, reinterpret_cast<uintptr_t>(device),
                    reinterpret_cast<uintptr_t>(command_queue), reinterpret_cast<uintptr_t>(backbuffer.Get()),
                    reinterpret_cast<uintptr_t>(right.Get()), latest ? reinterpret_cast<uintptr_t>(latest->scene) : 0,
                    latest ? reinterpret_cast<uintptr_t>(latest->main_target) : 0, stalker_openvr_frame};
                const bool identity_valid = latest && capture && latest->capture == capture &&
                    latest->capture_generation == capture->generation &&
                    latest->stalker_key.epoch == stalker_identity.epoch && right &&
                    stalker::same_session(stalker_identity, stalker_identity);
                const bool fresh = identity_valid && native_stereo_packet && scene_capture_packet_ready &&
                    native_stereo_packet->serial == latest->serial && native_stereo_packet->stalker_openvr_pose &&
                    native_stereo_packet->stalker_openvr_pose->width == vr->get_hmd_width() &&
                    native_stereo_packet->stalker_openvr_pose->height == vr->get_hmd_height() &&
                    openvr->snapshot_current(*native_stereo_packet->stalker_openvr_pose) &&
                    (!cached.validity.submitted || cached.validity.identity.serial != native_stereo_packet->serial);
                if (fresh) {
                    submit_pose = native_stereo_packet->stalker_openvr_pose->pose.matrix;
                    submit_bounds = native_stereo_packet->stalker_openvr_pose->bounds;
                    if (cached.slot == m_openvr.texture_counter % m_openvr.left_eye_tex.size()) { cached = {}; }
                } else if (identity_valid && cached.packet &&
                    cached.validity.reusable(stalker_identity, stalker_openvr_frame, stalker_now()) &&
                    cached.slot < m_openvr.left_eye_tex.size() && openvr->snapshot_current(cached.optics) &&
                    m_openvr.verified_queue.Get() == command_queue &&
                    m_openvr.left_eye_tex[cached.slot].texture && m_openvr.right_eye_tex[cached.slot].texture) {
                    // SteamVR reads the previous owned eye surfaces on the same
                    // graphics queue. No new copy or retiming of their saved pose.
                    stalker_reused = true;
                    left_output = m_openvr.left_eye_tex[cached.slot].texture.Get();
                    right_output = m_openvr.right_eye_tex[cached.slot].texture.Get();
                    submit_pose = cached.optics.pose.matrix;
                    submit_bounds = cached.optics.bounds;
                    native_stereo_packet = std::static_pointer_cast<const FFakeStereoRenderingHook::NativeStereoFramePacket>(cached.packet);
                    native_frame_ticket = ffsr->observe_stalker2_native_pair(*native_stereo_packet, stalker_openvr_frame, true);
                } else {
                    cached = {};
                    return openvr_withhold_scene();
                }
            }

            if (openvr_verified_scene && !black) {
                if (suppress_scene_copy || (is_actually_afr && !is_afr) ||
                    (is_afr && !m_submitted_left_eye)) { return openvr_withhold_scene(); }
                if (stalker_reused) {
                    // Both images and their original pose are already owned.
                } else if (!is_afr) {
                    if (openvr_native_submit_guard && !native_stereo_packet &&
                        stale_native_capture.may_withhold(m_scene_capture_generation, cached_capture_is_current,
                            m_last_openvr_native_fix_guarded_serial) && !dune_using_hmd_mono_expansion) {
                        m_last_openvr_native_fix_guarded_serial = stale_native_capture.serial;
                        return openvr_withhold_scene();
                    }
                    if (native_stereo_packet && !scene_capture_packet_ready &&
                        !dune_using_hmd_mono_expansion) { return openvr_withhold_scene(); }
                    verified_capture = native_stereo_packet && scene_capture_packet_ready &&
                        !dune_using_hmd_mono_expansion;
                    const OpenVR::EyeInput left{backbuffer.Get(), scene_source_state, true, false};
                    const OpenVR::EyeInput right = verified_capture
                        ? OpenVR::EyeInput{m_scene_capture_tex.texture.Get(), D3D12_RESOURCE_STATE_RENDER_TARGET, false, false}
                        : OpenVR::EyeInput{backbuffer.Get(), scene_source_state, true, true};
                    if (!m_openvr.copy_verified(device, command_queue, left, right)) { return openvr_withhold_scene(); }
                    if (verified_capture) { record_native_submit(frame_diag::Runtime::openvr, frame_diag::Stage::copy_recorded, 0, 1); }
                } else if (!m_openvr.copy_verified(device, command_queue, {}, openvr_current_eye())) {
                    return openvr_withhold_scene();
                }
            }

            if (!is_afr) {
                if (!black && !openvr_verified_scene) { m_openvr.copy_left(backbuffer.Get(), scene_source_state); }

                vr::D3D12TextureData_t left {
                    black ? black : left_output,
                    command_queue,
                    0
                };

                vr::VRTextureWithPose_t left_eye{
                    (void*)&left, vr::TextureType_DirectX12, vr::ColorSpace_Auto,
                    submit_pose
                };
                const auto left_bounds = submit_bounds[0];
                record_native_submit(frame_diag::Runtime::openvr, frame_diag::Stage::submit_attempt, 0, 0);
                auto e = UEVR_TRACY_CALL("D3D12/OpenVR Submit", vr::VRCompositor()->Submit(vr::Eye_Left, &left_eye, &left_bounds, vr::EVRSubmitFlags::Submit_TextureWithPose));
                left_submitted = e == vr::VRCompositorError_None;
                record_native_submit(frame_diag::Runtime::openvr, frame_diag::Stage::submit_result, static_cast<int32_t>(e), 0);

                if (e != vr::VRCompositorError_None) {
                    spdlog::error("[VR] VRCompositor failed to submit left eye: {}", (int)e);
                    if (openvr_verified_scene) {
                        if (stalker_openvr_exact) { m_stalker2_openvr_pair = {}; }
                        vr->m_submitted = false;
                        runtime->frame_synced = false;
                        return e;
                    }
                    //return e; // dont return because it will just completely stop us from even getting to the right eye which could be catastrophic
                }
            }

            // The movie supplies scene color; retain the original eye
            // textures and their history for the first gameplay frame.
            if (!black && !is_afr && !openvr_verified_scene) {
                if (native_stereo_packet == nullptr || m_scene_capture_tex.texture.Get() == nullptr) {
                    m_openvr.copy_right(backbuffer.Get(), scene_source_state);
                } else {
                    m_openvr.copy_left_to_right(m_scene_capture_tex.texture.Get(), D3D12_RESOURCE_STATE_RENDER_TARGET);
                    if (native_stereo_packet != nullptr && native_stereo_hook != nullptr) {
                        if (native_frame_ticket) {
                            native_stereo_hook->record_native_frame_stage(*native_stereo_packet, native_frame_ticket,
                                frame_diag::Backend::d3d12, frame_diag::Runtime::openvr, frame_diag::Stage::copy_recorded,
                                0, 1, 0, m_scene_capture_tex.texture.Get(), m_openvr.get_right().texture.Get());
                        }
                        native_stereo_hook->note_native_stereo_frame_packet_consumed(native_stereo_packet->serial);
                    }
                }
            } else if (!black && !openvr_verified_scene) {
                m_openvr.copy_left_to_right(backbuffer.Get(), scene_source_state);
            }

            vr::D3D12TextureData_t right {
                black ? black : right_output,
                command_queue,
                0
            };

            vr::VRTextureWithPose_t right_eye{
                (void*)&right, vr::TextureType_DirectX12, vr::ColorSpace_Auto,
                submit_pose
            };
            const auto right_bounds = submit_bounds[1];
            record_native_submit(frame_diag::Runtime::openvr, frame_diag::Stage::submit_attempt, 0, 1);
            auto e = UEVR_TRACY_CALL("D3D12/OpenVR Submit", vr::VRCompositor()->Submit(vr::Eye_Right, &right_eye, &right_bounds, vr::EVRSubmitFlags::Submit_TextureWithPose));
            record_native_submit(frame_diag::Runtime::openvr, frame_diag::Stage::submit_result, static_cast<int32_t>(e), 1);
            runtime->frame_synced = false;

            if (e != vr::VRCompositorError_None) {
                if (stalker_openvr_exact) { m_stalker2_openvr_pair = {}; }
                spdlog::error("[VR] VRCompositor failed to submit right eye: {}", (int)e);
                return e;
            } else {
                vr->m_submitted = true;
                if (verified_capture && left_submitted && native_stereo_hook) {
                    native_stereo_hook->note_native_stereo_frame_packet_consumed(native_stereo_packet->serial);
                }
                if (stalker_openvr_exact) {
                    auto& cached = m_stalker2_openvr_pair;
                    if (!left_submitted) { cached = {}; }
                    else if (stalker_reused) { ++cached.validity.reuses; }
                    else if (verified_capture && native_stereo_packet->stalker_openvr_pose) {
                        cached.validity.commit(stalker_identity, stalker_now(), true, true);
                        m_stalker2_openvr_established_epoch = cached.validity.submitted ? stalker_identity.epoch : 0;
                        cached.optics = *native_stereo_packet->stalker_openvr_pose;
                        cached.packet = native_stereo_packet;
                        cached.slot = m_openvr.texture_counter % m_openvr.left_eye_tex.size();
                        SPDLOG_INFO_ONCE("[Stalker2][OpenVR] Accepted exact paired eye submission; bounded same-pose reuse available");
                    } else { cached = {}; }
                }
                openvr_movie_submitted = movie_accepted && left_submitted;
            }

            if (!stalker_reused) { ++m_openvr.texture_counter; }
        }
    }

    if (is_right_eye_frame) {
        if ((runtime->ready() && vr->get_synchronize_stage() == VR::SynchronizeStage::VERY_LATE) || !runtime->got_first_sync) {
            //vr->update_hmd_state();
        }
    }

    vr::EVRCompositorError e = vr::EVRCompositorError::VRCompositorError_None;

    if (is_right_eye_frame) {
        ////////////////////////////////////////////////////////////////////////////////
        // OpenXR start ////////////////////////////////////////////////////////////////
        ////////////////////////////////////////////////////////////////////////////////
        if (runtime->is_openxr() && vr->m_openxr->can_run_frame_loop()) {
            const auto openxr_submit_start = collect_frame_timing
                ? std::chrono::steady_clock::now()
                : std::chrono::steady_clock::time_point{};
            utility::ScopeGuard openxr_submit_timing_guard{[&]() {
                if (collect_frame_timing) {
                    m_perf_openxr_submit.add(std::chrono::steady_clock::now() - openxr_submit_start);
                }
            }};
            vr->m_openxr->set_everspace2_d3d12_submit_active(true);
            utility::ScopeGuard everspace2_submit_guard{[&]() {
                vr->m_openxr->set_everspace2_d3d12_submit_active(false);
            }};

            if (defer_stalker2_transition_openxr && !vr->m_openxr->frame_synced && !vr->m_openxr->frame_began) {
                SPDLOG_INFO_EVERY_N_SEC(
                    1,
                    "[Stalker2][OpenXR] Skipping D3D12 OpenXR submit for transition guard because no frame was synchronized");
                return e;
            }

            if (!vr->m_openxr->frame_began) {
                const auto begin_result = vr->m_openxr->begin_frame("d3d12_submit");

                if (!vr->m_openxr->frame_began) {
                    SPDLOG_INFO_EVERY_N_SEC(
                        1,
                        "[OpenXR] Skipping D3D12 submit because begin_frame did not leave a frame open: {}",
                        vr->m_openxr->get_result_string(begin_result)
                    );
                    return e;
                }
            }

            if (!vr->is_using_mono()) {
                vr->m_openxr->refresh_stale_pose_before_submit(frame_count, "d3d12_submit");
            }

            thread_local std::vector<XrCompositionLayerBaseHeader*> quad_layers{};
            std::shared_ptr<void> game_alpha_lease, framework_alpha_lease;
            quad_layers.clear();

            auto& openxr_overlay = vr->get_overlay_component().get_openxr();
            uevr::dispatch_movie::Submission dispatch_movie{.allow_handoff=true};
            bool allow_movie = !omit_native_fix_scene;
#if defined(UEVR_ENABLE_QUAD_VIEWS)
            // Quad always omits the *stereo* scene. A separately validated
            // movie is not part of that pair or the four-view atlas.
            if (openxr_runtime->quad_active()) {
                allow_movie = verified_scene_handoff && handoff_state == D3D12_RESOURCE_STATE_RENDER_TARGET &&
                    scene_source_state == handoff_state && backbuffer.Get() == m_game_tex.texture.Get() &&
                    !suppress_scene_copy && !debug_submit_empty_frame && !is_actually_afr && !native_stereo_packet &&
                    !openxr_runtime->quad->suspended.load() && !vr->quad_blocker() &&
                    openxr_runtime->quad->change.phase() == uevr::quadview::Change::idle;
                if (allow_movie) { dispatch_movie.quad_epoch = openxr_runtime->quad->lifecycle.epoch(); }
            }
#endif
            if (const auto movie=uevr::dispatch_movie::read(); allow_movie && movie && movie->texture12 &&
                vr->is_using_native_stereo() && !use_2d_screen && !vr->is_using_mono() &&
                !vr->is_dibr_rendering_method_selected() && !vr->is_stereo_emulation_enabled() && !vr->is_mono_transition_pending() &&
                vr->m_openxr->frame_began) {
                dispatch_movie.allow_handoff=false;
                const auto revision=uevr::dispatch_movie::invalidate_presentation();
                if (uevr::dispatch_movie::source_state(*movie,m_openxr.binding.device,m_openxr.binding.queue,g_framework->get_d3d12_hook()->get_swap_chain()) &&
                    m_openxr.ensure_dispatch_movie(movie->width,movie->height,movie->epoch) &&
                    m_openxr.copy_dispatch_movie(*movie
#if defined(UEVR_ENABLE_QUAD_VIEWS)
                        , request_mirror && dispatch_movie.quad_epoch ? this : nullptr, revision
#endif
                    ) && uevr::dispatch_movie::current(*movie)) {
                    if (const auto layer=openxr_overlay.generate_dispatch_movie_layer()) {
#if defined(UEVR_ENABLE_QUAD_VIEWS)
                        // Keep the movie out of the UI list: it may lose its
                        // epoch or decoder revision before end_frame.
                        if (dispatch_movie.quad_epoch) {
                            dispatch_movie.quad_movie = &layer->get();
                        } else
#endif
                        {
                            quad_layers.push_back(reinterpret_cast<XrCompositionLayerBaseHeader*>(&layer->get()));
                        }
                        dispatch_movie.epoch = movie->epoch;
                        dispatch_movie.revision = revision;
                    }
                }
            }
            const auto ui_pose_diagnostics_enabled = vr->is_ui_layer_pose_telemetry_enabled() || vr->is_ui_layer_pose_stabilizer_enabled();
            const auto ui_pose_basis = ui_pose_diagnostics_enabled ? vr->build_ui_layer_pose_basis(frame_count) : vrmod::UILayerPoseBasis{};
            const auto* ui_pose_basis_ptr = ui_pose_diagnostics_enabled ? &ui_pose_basis : nullptr;

            if (!suppress_ui_copy && use_2d_screen) {
                if (shf_auto_2d_screen && shf_texture_diagnostics_enabled()) {
                    SPDLOG_INFO_EVERY_N_SEC(
                        2,
                        "[SHf][D3D12] Submitting auto 2D screen as eye-specific OpenXR slate layers");
                }

                const auto left_layer = openxr_overlay.generate_slate_layer(runtimes::OpenXR::SwapchainIndex::UI, XrEyeVisibility::XR_EYE_VISIBILITY_LEFT, ui_pose_basis_ptr);
                const auto right_layer = openxr_overlay.generate_slate_layer(runtimes::OpenXR::SwapchainIndex::UI_RIGHT, XrEyeVisibility::XR_EYE_VISIBILITY_RIGHT, ui_pose_basis_ptr);

                if (left_layer && m_openxr.ever_acquired((uint32_t)runtimes::OpenXR::SwapchainIndex::UI)) {
                    quad_layers.push_back((XrCompositionLayerBaseHeader*)&left_layer->get());
                }

                if (right_layer && m_openxr.ever_acquired((uint32_t)runtimes::OpenXR::SwapchainIndex::UI_RIGHT)) {
                    quad_layers.push_back((XrCompositionLayerBaseHeader*)&right_layer->get());
                }

                if (halo_electra_renderer_2d_screen) {
                    SPDLOG_INFO_EVERY_N_SEC(
                        2,
                        "[Halo][OpenXR] Submitting opaque eye-specific cinematic layers left={} right={} layer_count={}",
                        left_layer.has_value(),
                        right_layer.has_value(),
                        quad_layers.size());
                }
            } else if (!suppress_ui_copy && m_openxr.ever_acquired((uint32_t)runtimes::OpenXR::SwapchainIndex::UI)) {
                const auto slate_layer = openxr_overlay.generate_slate_layer(runtimes::OpenXR::SwapchainIndex::UI, XrEyeVisibility::XR_EYE_VISIBILITY_BOTH, ui_pose_basis_ptr);

                if (slate_layer) {
                    const auto alpha = vr->get_overlay_component().get_ui_alpha_mode();
                    if (ui_alpha_allowed() && alpha != uevr::ui_alpha::Mode::unchanged) {
                        const auto flags = slate_layer->get().layerFlags;
                        game_alpha_lease = m_openxr.game_ui_alpha.apply(slate_layer->get(), alpha);
                        if (game_alpha_lease) { vr->get_overlay_component().set_ui_alpha_status(false, uevr::ui_alpha::Status::active); }
                        vr->get_overlay_component().observe_ui_alpha_layer(false, flags, slate_layer->get().layerFlags);
                    }
                    if (ui_composition_request & 1) {
                        m_openxr.ui_composition.bind(false, &slate_layer->get(),
                            vr->m_openxr->swapchains[(uint32_t)runtimes::OpenXR::SwapchainIndex::UI].handle,
                            game_alpha_lease ? alpha : uevr::ui_alpha::Mode::unchanged);
                    }
                    quad_layers.push_back(&slate_layer->get());
#if defined(UEVR_ENABLE_QUAD_VIEWS)
                    quad_slate.receipt.included = quad_slate.receipt.covers(slate_layer->get());
#endif
                }   
            }
            
            if (is_ue58_runtime_cached()) {
                // Keep presenting the last released overlay image until the
                // new GPU copy retires instead of serializing every frame.
                // The delayed-release helper still has a bounded recovery wait.
                m_openxr.retire_framework_ui_delayed_release(false);
            }

            if (!suppress_ui_copy && m_openxr.ever_acquired((uint32_t)runtimes::OpenXR::SwapchainIndex::FRAMEWORK_UI)) {
                const auto framework_quad = openxr_overlay.generate_framework_ui_quad();
                if (framework_quad) {
                    if (ui_alpha_allowed() && vr->get_overlay_component().get_ui_alpha_mode(true) != uevr::ui_alpha::Mode::unchanged) {
                        const auto flags = framework_quad->get().layerFlags;
                        framework_alpha_lease = m_openxr.framework_ui_alpha.apply(
                            reinterpret_cast<XrCompositionLayerBaseHeader&>(framework_quad->get()), vr->get_overlay_component().get_ui_alpha_mode(true));
                        if (framework_alpha_lease) { vr->get_overlay_component().set_ui_alpha_status(true, uevr::ui_alpha::Status::active); }
                        vr->get_overlay_component().observe_ui_alpha_layer(true, flags, framework_quad->get().layerFlags);
                    }
                    if (ui_composition_request & 1) {
                        m_openxr.ui_composition.bind(true, reinterpret_cast<XrCompositionLayerBaseHeader*>(&framework_quad->get()),
                            vr->m_openxr->swapchains[(uint32_t)runtimes::OpenXR::SwapchainIndex::FRAMEWORK_UI].handle,
                            framework_alpha_lease ? vr->get_overlay_component().get_ui_alpha_mode(true) : uevr::ui_alpha::Mode::unchanged);
                    }
                    quad_layers.push_back((XrCompositionLayerBaseHeader*)&framework_quad->get());
                }
            }

#if defined(UEVR_ENABLE_QUAD_VIEWS)
            uevr::quadview::DesktopMirror mirror{};
#endif
            const bool submit_scene_depth = !omit_native_fix_scene && scene_depth_tex.Get() != nullptr &&
                !native_stereo_array_submit_active && !dead_island_2_afr_depth_disabled;
            record_native_submit(frame_diag::Runtime::openxr, frame_diag::Stage::submit_attempt);
            auto result = vr->m_openxr->end_frame(quad_layers, submit_scene_depth,
                (ui_composition_request & 1) ? &m_openxr.ui_composition : nullptr, nullptr, dispatch_movie, omit_native_fix_scene
#if defined(UEVR_ENABLE_QUAD_VIEWS)
                , request_mirror ? &mirror : nullptr, native_copy.color ? &native_copy : nullptr
                , quad_slate.loading && quad_slate.receipt.included ? &quad_slate.receipt : nullptr
                , quad_slate.cinematic.owner ? &quad_slate.cinematic : nullptr
#endif
            , glory_frame.source != uevr::ue60::GlorySource::None ? &glory_frame : nullptr
            );
            record_native_submit(frame_diag::Runtime::openxr, frame_diag::Stage::submit_result, static_cast<int32_t>(result));
#if defined(UEVR_ENABLE_QUAD_VIEWS)
            if (result == XR_SUCCESS && mirror.epoch && backbuffer.Get() == m_game_tex.texture.Get()) {
                draw_quad_spectator(mirror, requested_spectator_eye, unavailable_ui, handoff_state, quad_slate, quad_snapshot);
            }
#endif

            if (!glory_frame.bridge && !omit_native_fix_scene && result == XR_ERROR_LAYER_INVALID) {
                spdlog::info("[VR] Attempting to correct invalid layer");

                m_openxr.wait_for_all_copies();

                spdlog::info("[VR] Calling xrEndFrame again");
                record_native_submit(frame_diag::Runtime::openxr, frame_diag::Stage::submit_attempt, 0, 2, 1);
                dispatch_movie.allow_handoff=false;
                result = vr->m_openxr->end_frame(quad_layers,false,nullptr,nullptr,dispatch_movie);
                record_native_submit(frame_diag::Runtime::openxr, frame_diag::Stage::submit_result, static_cast<int32_t>(result), 2, 1);
            }

            vr->m_openxr->needs_pose_update = true;
            vr->m_submitted = result == XR_SUCCESS;
        }

        ////////////////////////////////////////////////////////////////////////////////
        // OpenVR start ////////////////////////////////////////////////////////////////
        ////////////////////////////////////////////////////////////////////////////////
        if (runtime->is_openvr()) {
            if (runtime->needs_pose_update) {
                vr->m_submitted = false;
                spdlog::info("[VR] Runtime needed pose update inside present (frame {})", vr->m_frame_count);
                return vr::VRCompositorError_None;
            }

            //++m_openvr.texture_counter;
        }

        // Allows the desktop window to be recorded.
        /*if (vr->m_desktop_fix->value()) {
            if (runtime->ready() && m_prev_backbuffer != backbuffer && m_prev_backbuffer != nullptr) {
                m_generic_commands[frame_count % 3].wait(INFINITE);
                m_generic_commands[frame_count % 3].copy(m_prev_backbuffer.Get(), backbuffer.Get(), D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_PRESENT);
                m_generic_commands[frame_count % 3].execute();
            }
        }*/
    }

    m_prev_backbuffer = backbuffer;

    return e;
}

void D3D12Component::reset_frame_timing_stats() {
    m_last_frame_timing_log = {};
    m_perf_on_frame.reset();
    m_perf_ui_copy.reset();
    m_perf_swapchain_copy.reset();
    m_perf_openxr_submit.reset();
    m_perf_spectator_mirror.reset();
    m_perf_post_present.reset();
}

void D3D12Component::log_frame_timing_stats_if_needed(VR* vr) {
    if (vr == nullptr || !vr->is_hitch_diagnostics_enabled()) {
        return;
    }

    const auto now = std::chrono::steady_clock::now();

    if (m_last_frame_timing_log.time_since_epoch().count() == 0) {
        m_last_frame_timing_log = now;
        return;
    }

    if (now - m_last_frame_timing_log < FRAME_TIMING_LOG_INTERVAL) {
        return;
    }

    if (m_perf_on_frame.count == 0 &&
        m_perf_ui_copy.count == 0 &&
        m_perf_swapchain_copy.count == 0 &&
        m_perf_openxr_submit.count == 0 &&
        m_perf_spectator_mirror.count == 0 &&
        m_perf_post_present.count == 0)
    {
        m_last_frame_timing_log = now;
        return;
    }

    bool has_ui_target = false;
    bool ui_target_pending = false;
    uint32_t dedicated_ui_width = 0;
    uint32_t dedicated_ui_height = 0;

    if (vr != nullptr && vr->m_fake_stereo_hook != nullptr) {
        const auto rtm = vr->m_fake_stereo_hook->get_render_target_manager();

        if (rtm != nullptr) {
            has_ui_target = rtm->get_ui_target() != nullptr;
            ui_target_pending = rtm->is_dedicated_ui_target_pending();
            dedicated_ui_width = rtm->get_dedicated_ui_width();
            dedicated_ui_height = rtm->get_dedicated_ui_height();
        }
    }

    const auto mirror_mode = vr != nullptr ? (int)vr->get_desktop_mirror_mode() : -1;
    const auto desktop_fix = vr != nullptr && vr->m_desktop_fix->value();
    const auto hmd_active = vr != nullptr && vr->is_hmd_active();
    const auto afr = vr != nullptr && vr->is_using_afr();
    const auto native_stereo = vr != nullptr && vr->is_native_stereo_fix_enabled();
    const auto has_ui_tex = m_game_ui_tex.texture.Get() != nullptr ||
        (m_ue58_active_converted_ui_tex != nullptr && m_ue58_active_converted_ui_tex->texture.Get() != nullptr);
    const auto has_game_tex = m_game_tex.texture.Get() != nullptr;

    spdlog::info(
        "[D3D12][frame-profiler] on_frame avg={:.2f}ms max={:.2f}ms n={} ui_copy avg={:.2f}ms max={:.2f}ms n={} swapchain_copy avg={:.2f}ms max={:.2f}ms n={} openxr_submit avg={:.2f}ms max={:.2f}ms n={} spectator_mirror avg={:.2f}ms max={:.2f}ms n={} post_present avg={:.2f}ms max={:.2f}ms n={} mirror_mode={} desktop_fix={} hmd={} afr={} native_stereo={} has_game_tex={} has_ui_tex={} has_ui_target={} ui_pending={} ui_extent={}x{} submitted={} dbg_empty={} dbg_skip_scene={} dbg_skip_ui={} dbg_no_depth={}",
        m_perf_on_frame.avg(),
        m_perf_on_frame.max_ms,
        m_perf_on_frame.count,
        m_perf_ui_copy.avg(),
        m_perf_ui_copy.max_ms,
        m_perf_ui_copy.count,
        m_perf_swapchain_copy.avg(),
        m_perf_swapchain_copy.max_ms,
        m_perf_swapchain_copy.count,
        m_perf_openxr_submit.avg(),
        m_perf_openxr_submit.max_ms,
        m_perf_openxr_submit.count,
        m_perf_spectator_mirror.avg(),
        m_perf_spectator_mirror.max_ms,
        m_perf_spectator_mirror.count,
        m_perf_post_present.avg(),
        m_perf_post_present.max_ms,
        m_perf_post_present.count,
        mirror_mode,
        desktop_fix,
        hmd_active,
        afr,
        native_stereo,
        has_game_tex,
        has_ui_tex,
        has_ui_target,
        ui_target_pending,
        dedicated_ui_width,
        dedicated_ui_height,
        vr != nullptr && vr->m_submitted,
        vr != nullptr && vr->m_openxr != nullptr && vr->m_openxr->debug_submit_empty_frame->value(),
        vr != nullptr && vr->m_openxr != nullptr && vr->m_openxr->debug_skip_scene_copy->value(),
        vr != nullptr && vr->m_openxr != nullptr && vr->m_openxr->debug_skip_ui_copy->value(),
        vr != nullptr && vr->m_openxr != nullptr && vr->m_openxr->debug_disable_depth_submit->value()
    );

    m_last_frame_timing_log = now;
    m_perf_on_frame.reset();
    m_perf_ui_copy.reset();
    m_perf_swapchain_copy.reset();
    m_perf_openxr_submit.reset();
    m_perf_spectator_mirror.reset();
    m_perf_post_present.reset();
}

bool D3D12Component::has_game_and_ui_textures() const {
    const auto has_ue58_converted_ui =
        m_ue58_active_converted_ui_tex != nullptr &&
        m_ue58_active_converted_ui_tex->texture.Get() != nullptr;

    return m_game_tex.texture.Get() != nullptr &&
        (m_game_ui_tex.texture.Get() != nullptr || has_ue58_converted_ui);
}

D3D12Component::HitchFrameSnapshot D3D12Component::get_hitch_frame_snapshot(VR*) const {
    // The game-thread sampler must not call engine/RHI getters or wait for XR.
    const auto read = m_hitch_snapshot.try_read();
    if (read.value) { return *read.value; }
    HitchFrameSnapshot unavailable{};
    unavailable.sample_busy = read.busy;
    return unavailable;
}

void D3D12Component::publish_hitch_frame_snapshot(VR* vr) noexcept try {
    HitchFrameSnapshot snapshot{};
    snapshot.sample_available = true;
    snapshot.captured_steady_ns = std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
    snapshot.initialized = is_initialized();
    snapshot.force_reset = m_force_reset;
    snapshot.last_afr_state = m_last_afr_state;
    snapshot.has_prev_backbuffer = m_prev_backbuffer.Get() != nullptr;
    snapshot.has_game_tex = m_game_tex.texture.Get() != nullptr;
    snapshot.has_ui_tex = m_game_ui_tex.texture.Get() != nullptr ||
        (m_ue58_active_converted_ui_tex != nullptr && m_ue58_active_converted_ui_tex->texture.Get() != nullptr);
    snapshot.has_scene_capture_tex = m_scene_capture_tex.texture.Get() != nullptr;
    snapshot.backbuffer_width = m_backbuffer_size[0];
    snapshot.backbuffer_height = m_backbuffer_size[1];
    // Observe the rendered UI allocation, not a new engine texture lookup.
    if (vr != nullptr && vr->get_runtime() != nullptr && vr->get_runtime()->is_openvr() && m_openvr.ui_tex.texture) {
        const auto desc = m_openvr.ui_tex.texture->GetDesc();
        snapshot.ui_extent_width = static_cast<uint32_t>(desc.Width);
        snapshot.ui_extent_height = desc.Height;
    }
    snapshot.hmd_width = vr != nullptr ? vr->get_hmd_width() : 0;
    snapshot.hmd_height = vr != nullptr ? vr->get_hmd_height() : 0;
    snapshot.swapchain_recreate_count = m_swapchain_recreate_count;
    snapshot.last_swapchain_recreate_reasons = m_last_swapchain_recreate_reasons;
    snapshot.perf_on_frame_count = m_perf_on_frame.count;
    snapshot.perf_on_frame_avg_ms = m_perf_on_frame.avg();
    snapshot.perf_on_frame_max_ms = m_perf_on_frame.max_ms;
    snapshot.perf_ui_copy_count = m_perf_ui_copy.count;
    snapshot.perf_ui_copy_avg_ms = m_perf_ui_copy.avg();
    snapshot.perf_ui_copy_max_ms = m_perf_ui_copy.max_ms;
    snapshot.perf_swapchain_copy_count = m_perf_swapchain_copy.count;
    snapshot.perf_swapchain_copy_avg_ms = m_perf_swapchain_copy.avg();
    snapshot.perf_swapchain_copy_max_ms = m_perf_swapchain_copy.max_ms;
    snapshot.perf_openxr_submit_count = m_perf_openxr_submit.count;
    snapshot.perf_openxr_submit_avg_ms = m_perf_openxr_submit.avg();
    snapshot.perf_openxr_submit_max_ms = m_perf_openxr_submit.max_ms;

    if (vr != nullptr && vr->get_runtime() != nullptr && vr->get_runtime()->is_openxr() && vr->m_openxr != nullptr) {
        // Creation mutates the map under the D3D12 XR mutex; teardown also
        // takes the runtime map mutex in this order. Neither diagnostic lock waits.
        std::unique_lock copies{m_openxr.mtx, std::try_to_lock};
        std::unique_lock map{vr->m_openxr->swapchain_mtx, std::defer_lock};
        if (copies.owns_lock() && map.try_lock()) {
            snapshot.swapchain_stats_available = true;
            snapshot.openxr_swapchain_count = (uint32_t)vr->m_openxr->swapchains.size();

            const auto read_swapchain = [&](runtimes::OpenXR::SwapchainIndex index, uint32_t& width, uint32_t& height) {
                const auto it = vr->m_openxr->swapchains.find((uint32_t)index);

                if (it != vr->m_openxr->swapchains.end()) {
                    width = (uint32_t)std::max(0, it->second.width);
                    height = (uint32_t)std::max(0, it->second.height);
                }
            };

            read_swapchain(runtimes::OpenXR::SwapchainIndex::DOUBLE_WIDE, snapshot.eye_swapchain_width, snapshot.eye_swapchain_height);
            if (snapshot.eye_swapchain_width == 0 || snapshot.eye_swapchain_height == 0) {
                read_swapchain(runtimes::OpenXR::SwapchainIndex::AFR_LEFT_EYE, snapshot.eye_swapchain_width, snapshot.eye_swapchain_height);
            }
            read_swapchain(runtimes::OpenXR::SwapchainIndex::UI, snapshot.ui_swapchain_width, snapshot.ui_swapchain_height);
            read_swapchain(runtimes::OpenXR::SwapchainIndex::DEPTH, snapshot.depth_swapchain_width, snapshot.depth_swapchain_height);
            if (snapshot.depth_swapchain_width == 0 || snapshot.depth_swapchain_height == 0) {
                read_swapchain(runtimes::OpenXR::SwapchainIndex::AFR_DEPTH_LEFT_EYE, snapshot.depth_swapchain_width, snapshot.depth_swapchain_height);
            }
            if (vr->get_runtime() != nullptr && vr->get_runtime()->is_openxr()) {
                snapshot.ui_extent_width = snapshot.ui_swapchain_width;
                snapshot.ui_extent_height = snapshot.ui_swapchain_height;
            }
        } else {
            snapshot.swapchain_stats_busy = true;
        }
    }

    m_hitch_snapshot.try_publish(snapshot);
} catch (...) {
    // A failed optional observation must not affect frame submission.
}

void D3D12Component::log_openxr_swapchain_recreate(VR* vr, uint32_t reasons, uint32_t new_depth_width, uint32_t new_depth_height) {
    if (reasons == SWAPCHAIN_RECREATE_NONE || vr == nullptr || vr->m_openxr == nullptr) {
        return;
    }

    uint32_t old_ui_width = 0;
    uint32_t old_ui_height = 0;
    uint32_t old_depth_width = 0;
    uint32_t old_depth_height = 0;
    uint32_t old_eye_width = 0;
    uint32_t old_eye_height = 0;
    size_t swapchain_count = 0;

    {
        std::scoped_lock _{vr->m_openxr->swapchain_mtx};
        swapchain_count = vr->m_openxr->swapchains.size();

        const auto read_swapchain = [&](runtimes::OpenXR::SwapchainIndex index, uint32_t& width, uint32_t& height) {
            const auto it = vr->m_openxr->swapchains.find((uint32_t)index);

            if (it != vr->m_openxr->swapchains.end()) {
                width = (uint32_t)std::max(0, it->second.width);
                height = (uint32_t)std::max(0, it->second.height);
            }
        };

        read_swapchain(runtimes::OpenXR::SwapchainIndex::DOUBLE_WIDE, old_eye_width, old_eye_height);
        if (old_eye_width == 0 || old_eye_height == 0) {
            read_swapchain(runtimes::OpenXR::SwapchainIndex::AFR_LEFT_EYE, old_eye_width, old_eye_height);
        }
        read_swapchain(runtimes::OpenXR::SwapchainIndex::UI, old_ui_width, old_ui_height);
        read_swapchain(runtimes::OpenXR::SwapchainIndex::DEPTH, old_depth_width, old_depth_height);
        if (old_depth_width == 0 || old_depth_height == 0) {
            read_swapchain(runtimes::OpenXR::SwapchainIndex::AFR_DEPTH_LEFT_EYE, old_depth_width, old_depth_height);
        }
    }

    const auto [new_ui_width, new_ui_height] = get_ui_extent();
    ++m_swapchain_recreate_count;
    m_last_swapchain_recreate_reasons = reasons;

    SPDLOG_INFO(
        "[OpenXR][swapchain-recreate] reasons={} old_hmd={}x{} new_hmd={}x{} old_eye={}x{} old_ui={}x{} new_ui={}x{} old_depth={}x{} new_depth={}x{} old_afr={} new_afr={} swapchains={}",
        format_swapchain_recreate_reasons(reasons),
        m_openxr.last_resolution[0],
        m_openxr.last_resolution[1],
        vr->get_hmd_width(),
        vr->get_hmd_height(),
        old_eye_width,
        old_eye_height,
        old_ui_width,
        old_ui_height,
        new_ui_width,
        new_ui_height,
        old_depth_width,
        old_depth_height,
        new_depth_width,
        new_depth_height,
        m_last_afr_state,
        vr->is_using_afr(),
        swapchain_count);
}

std::unique_ptr<DirectX::DX12::SpriteBatch> D3D12Component::setup_sprite_batch_pso(
    DXGI_FORMAT output_format, 
    std::span<const uint8_t> ps, 
    std::span<const uint8_t> vs, 
    std::optional<DirectX::SpriteBatchPipelineStateDescription> pd) 
{
    spdlog::info("[D3D12] Setting up sprite batch PSO");

    auto& hook = g_framework->get_d3d12_hook();

    auto device = hook->get_device();
    auto command_queue = hook->get_command_queue();
    auto swapchain = hook->get_swap_chain();

    DirectX::ResourceUploadBatch upload{ device };
    upload.Begin();

    if (!pd) {
        pd = DirectX::SpriteBatchPipelineStateDescription{DirectX::RenderTargetState{output_format, DXGI_FORMAT_UNKNOWN}};
    }

    if (ps.size() > 0) {
        pd->customPixelShader = D3D12_SHADER_BYTECODE{ps.data(), ps.size()};
    }

    if (vs.size() > 0) {
        pd->customVertexShader = D3D12_SHADER_BYTECODE{vs.data(), vs.size()};
    }

    auto batch = std::make_unique<DirectX::DX12::SpriteBatch>(device, upload, *pd);

    auto result = upload.End(command_queue);
    result.wait();

    spdlog::info("[D3D12] Sprite batch PSO setup complete");

    return batch;
}

void D3D12Component::release_retired_spectator_capture_reads() {
    for (auto& read : m_spectator_capture_reads) {
        if (read.fence != nullptr &&
            uevr::desktop_spectator::capture_read_retired(read.fence->GetCompletedValue(), read.completion)) {
            read = {};
        }
    }
}

bool D3D12Component::retain_spectator_capture_read(const d3d12::CommandContext& commands, const d3d12::TextureContext& source
#if defined(UEVR_ENABLE_QUAD_VIEWS)
    , const d3d12::TextureContext* slate, bool composite
#endif
) {
    if (!commands.ready() || commands.waiting_for_fence || commands.fence_value >= UINT64_MAX - 1 ||
        commands.fence->GetCompletedValue() == UINT64_MAX) { return false; }
    release_retired_spectator_capture_reads();
    for (auto& read : m_spectator_capture_reads) {
        if (read.fence == nullptr) {
            // The desktop draw may have a different fence from the HMD copy.
            // Keep its SRV and resource alive across capture target replacement.
            read.fence = commands.fence;
            read.source = source.texture;
            read.srv = source.srv_heap->Heap();
#if defined(UEVR_ENABLE_QUAD_VIEWS)
            if (composite) {
                read.mirror_root = m_quad_mirror_root;
                read.mirror_pipeline = m_quad_mirror_pipeline;
            }
            if (slate) {
                read.slate = slate->texture;
                read.slate_srv = slate->srv_heap->Heap();
                if (source.rtv_heap) { read.source_rtv = source.rtv_heap->Heap(); }
            }
#endif
            read.completion = commands.fence_value + 1;
            return true;
        }
    }
    return false;
}

void D3D12Component::draw_spectator_view(
    ID3D12GraphicsCommandList* command_list,
    bool is_right_eye_frame,
    d3d12::TextureContext* game_tex_override,
    std::optional<D3D12_RESOURCE_STATES> game_tex_state,
    bool prefer_left_eye,
    bool source_is_single_eye,
    d3d12::TextureContext* ui_tex_override,
    bool ui_only)
{
    ZoneScopedN("D3D12/Spectator view");
    if (command_list == nullptr) {
        SPDLOG_INFO_EVERY_N_SEC(5, "[D3D12][spectator] disabled: command list is null");
        return;
    }

    if (m_skip_spectator_view_for_volatile_external_rt && !ui_only) {
        if (!is_shf_current_game() || shf_texture_diagnostics_enabled()) {
            SPDLOG_INFO_EVERY_N_SEC(2, "[SHf][D3D12] Skipping desktop mirror for volatile external RT");
        }
        return;
    }

    const auto& vr = VR::get();
    const auto mirror_mode = vr->get_desktop_mirror_mode();
    auto& ui_tex = ui_tex_override != nullptr ? *ui_tex_override : m_game_ui_tex;
    const auto has_ui_tex = ui_tex.texture != nullptr && ui_tex.srv_heap != nullptr && ui_tex.srv_heap->Heap() != nullptr;

    if (!vr->is_hmd_active()) {
        SPDLOG_INFO_EVERY_N_SEC(
            5,
            "[D3D12][spectator] disabled: HMD inactive mirror_mode={} desktop_fix={} has_ui_tex={}",
            (int)mirror_mode,
            vr->m_desktop_fix->value(),
            has_ui_tex);
        return;
    }

    if (!vr->m_desktop_fix->value()) {
        SPDLOG_INFO_EVERY_N_SEC(
            5,
            "[D3D12][spectator] disabled: Desktop Spectator View is off mirror_mode={} has_ui_tex={} right_eye_frame={}",
            (int)mirror_mode,
            has_ui_tex,
            is_right_eye_frame);
        return;
    }

    auto& game_tex = game_tex_override != nullptr ? *game_tex_override : m_game_tex;
    const auto has_game_tex = game_tex.texture != nullptr && game_tex.srv_heap != nullptr && game_tex.srv_heap->Heap() != nullptr;

    if (!has_game_tex) {
        SPDLOG_INFO_EVERY_N_SEC(
            5,
            "[D3D12][spectator] disabled: game texture context unavailable tex={} srv_heap={} srv={} mirror_mode={} desktop_fix={}",
            game_tex.texture.Get() != nullptr,
            game_tex.srv_heap != nullptr,
            game_tex.srv_heap != nullptr && game_tex.srv_heap->Heap() != nullptr,
            (int)mirror_mode,
            vr->m_desktop_fix->value());
        return;
    }

    const auto game_desc = game_tex.texture->GetDesc();
    if (game_desc.Width < 2 || game_desc.Height == 0) {
        SPDLOG_INFO_EVERY_N_SEC(
            5,
            "[D3D12][spectator] disabled: game source has invalid packed size {}x{}",
            game_desc.Width,
            game_desc.Height);
        return;
    }

    const bool collect_frame_timing = vr->is_hitch_diagnostics_enabled();
    utility::pacing::ScopedEvent pacing_spectator{utility::pacing::Stage::spectator};
    const auto spectator_mirror_start = collect_frame_timing
        ? std::chrono::steady_clock::now()
        : std::chrono::steady_clock::time_point{};
    utility::ScopeGuard spectator_mirror_timing_guard{[&]() {
        if (collect_frame_timing) {
            m_perf_spectator_mirror.add(std::chrono::steady_clock::now() - spectator_mirror_start);
        }
    }};

    auto& hook = g_framework->get_d3d12_hook();

    auto device = hook->get_device();
    auto command_queue = hook->get_command_queue();
    auto swapchain = hook->get_swap_chain();

    ComPtr<ID3D12Resource> backbuffer{};
    const auto index = swapchain->GetCurrentBackBufferIndex();

    if (FAILED(swapchain->GetBuffer(index, IID_PPV_ARGS(&backbuffer)))) {
        return;
    }

    if (index >= m_backbuffer_textures.size()) {
        m_backbuffer_textures.resize(index + 1);
        spdlog::info("[VR] Resized backbuffer textures to {}", index + 1);

        for (auto& tex : m_backbuffer_textures) {
            if (tex == nullptr) {
                tex = std::make_unique<d3d12::TextureContext>();
            }
        }
    }

    auto& backbuffer_ctx_ptr = m_backbuffer_textures[index];
    
    if (backbuffer_ctx_ptr == nullptr) {
        // if this has happened, assume the rest of the textures are also null
        for (auto& tex : m_backbuffer_textures) {
            if (tex == nullptr) {
                tex = std::make_unique<d3d12::TextureContext>();
            }
        }
    }

    auto& backbuffer_ctx = *backbuffer_ctx_ptr;

    const auto desc = backbuffer->GetDesc();

    if (backbuffer_ctx.texture.Get() != backbuffer.Get()) {
        if (!backbuffer_ctx.setup(device, backbuffer.Get(), std::nullopt, std::nullopt, L"Backbuffer")) {
            spdlog::error("[VR] Failed to setup backbuffer RTV (D3D12)");
            return;
        }

        spdlog::info("[VR] Created backbuffer RTV (D3D12)");
    }

    if (backbuffer_ctx.rtv_heap == nullptr || backbuffer_ctx.rtv_heap->Heap() == nullptr) {
        spdlog::error("[VR] Backbuffer RTV heap is null (D3D12)");
        return;
    }

    // Copy the previous right eye frame to the left eye frame
    const auto prev_index = (index + m_backbuffer_textures.size() - 1) % m_backbuffer_textures.size();
    if (vr->is_using_afr() && !is_right_eye_frame && m_backbuffer_textures[prev_index]->texture != nullptr) {
        const auto& last_right_eye_buffer = m_backbuffer_textures[prev_index]->texture;

        if (backbuffer.Get() != last_right_eye_buffer.Get()) {
            m_generic_commands[index % 3].wait(INFINITE);
            m_generic_commands[index % 3].copy(last_right_eye_buffer.Get(), backbuffer.Get(), D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_PRESENT);
            m_generic_commands[index % 3].execute();

            return;
        }
    }

    auto& batch = m_backbuffer_batch;

    D3D12_VIEWPORT viewport{};
    viewport.Width = (float)desc.Width;
    viewport.Height = (float)desc.Height;
    viewport.MaxDepth = 1.0f;
    
    batch->SetViewport(viewport);

    D3D12_RECT scissor_rect{};
    scissor_rect.left = 0;
    scissor_rect.top = 0;
    scissor_rect.right = (LONG)desc.Width;
    scissor_rect.bottom = (LONG)desc.Height;

    // Transition backbuffer to D3D12_RESOURCE_STATE_RENDER_TARGET
    D3D12_RESOURCE_BARRIER barrier{};
    barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    barrier.Transition.pResource = backbuffer.Get();
    barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_PRESENT;
    barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_RENDER_TARGET;
    barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    render::D3D12Diagnostics::get().record_resource_barriers("VR::D3D12Component::draw_spectator_view/BackbufferToRT", 1, &barrier);
    command_list->ResourceBarrier(1, &barrier);

    // Set RTV to backbuffer
    D3D12_CPU_DESCRIPTOR_HANDLE rtv_heaps[] = { backbuffer_ctx.get_rtv() };
    render::D3D12Diagnostics::get().record_rtv_bind("VR::D3D12Component::draw_spectator_view/BackbufferRT", 1, rtv_heaps, nullptr);
    command_list->OMSetRenderTargets(1, rtv_heaps, FALSE, nullptr);

    // Clear backbuffer
    const float bb_clear_color[] = { 0.0f, 0.0f, 0.0f, 0.0f };
    command_list->ClearRenderTargetView(backbuffer_ctx.get_rtv(), bb_clear_color, 0, nullptr);

    // Setup viewport and scissor rects
    command_list->RSSetViewports(1, &viewport);
    command_list->RSSetScissorRects(1, &scissor_rect);

    // The packed DIBR presentation image stays render-target writable for
    // OpenXR's later copy. Sample it for the desktop mirror, then restore the
    // exact state so the HMD path remains untouched.
    const auto transition_game_tex_for_sampling =
        game_tex_state.has_value() &&
        *game_tex_state != D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE &&
        game_tex.texture.Get() != backbuffer.Get();
    D3D12_RESOURCE_BARRIER game_tex_barrier{};
    if (transition_game_tex_for_sampling) {
        game_tex_barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        game_tex_barrier.Transition.pResource = game_tex.texture.Get();
        game_tex_barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
        game_tex_barrier.Transition.StateBefore = *game_tex_state;
        game_tex_barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
        render::D3D12Diagnostics::get().record_resource_barriers("VR::D3D12Component::draw_spectator_view/GameToSRV", 1, &game_tex_barrier);
        command_list->ResourceBarrier(1, &game_tex_barrier);
    }

    batch->Begin(command_list, DirectX::DX12::SpriteSortMode::SpriteSortMode_Immediate);

    RECT dest_rect{ 0, 0, (LONG)desc.Width, (LONG)desc.Height };

    const auto aspect_ratio = (float)desc.Width / (float)desc.Height;

    const auto eye_width = static_cast<float>(source_is_single_eye ? game_desc.Width : game_desc.Width / 2);
    const auto eye_height = static_cast<float>(game_desc.Height);
    const auto eye_aspect_ratio = eye_width / eye_height;

    const auto original_centerw = (float)eye_width / 2.0f;
    const auto original_centerh = (float)eye_height / 2.0f;

    ///////////////
    // Eye (game) texture
    ///////////////
    // only show one half of the double wide texture (right side)
    RECT source_rect{};

    if (source_is_single_eye) {
        source_rect.left = 0;
        source_rect.top = 0;
        source_rect.right = static_cast<LONG>(game_desc.Width);
        source_rect.bottom = static_cast<LONG>(game_desc.Height);
    // Show left side when using AFR or native stereo fix
    } else if (prefer_left_eye || vr->is_using_mono() || vr->is_using_afr() || vr->is_native_stereo_fix_enabled()) {
        source_rect.left = 0;
        source_rect.top = 0;
        source_rect.right = static_cast<LONG>(game_desc.Width / 2);
        source_rect.bottom = static_cast<LONG>(game_desc.Height);
    } else {
        source_rect.left = static_cast<LONG>(game_desc.Width / 2);
        source_rect.top = 0;
        source_rect.right = static_cast<LONG>(game_desc.Width);
        source_rect.bottom = static_cast<LONG>(game_desc.Height);
    }

    // Correct left/top/right/bottom to match the aspect ratio of the game
    if (ui_only) {
        source_rect = {0, 0, static_cast<LONG>(game_desc.Width), static_cast<LONG>(game_desc.Height)};
    } else if (eye_aspect_ratio > aspect_ratio) {
        const auto new_width = eye_height * aspect_ratio;
        const auto new_centerw = new_width / 2.0f;
        source_rect.left = (LONG)(original_centerw - new_centerw);
        source_rect.right = (LONG)(original_centerw + new_centerw);
    } else {
        const auto new_height = eye_width / aspect_ratio;
        const auto new_centerh = new_height / 2.0f;
        source_rect.top = (LONG)(original_centerh - new_centerh);
        source_rect.bottom = (LONG)(original_centerh + new_centerh);
    }

    // Set descriptor heaps
    ID3D12DescriptorHeap* game_heaps[] = { game_tex.srv_heap->Heap() };
    render::D3D12Diagnostics::get().record_descriptor_heaps_set("VR::D3D12Component::draw_spectator_view/GameSRV", 1, game_heaps);
    command_list->SetDescriptorHeaps(1, game_heaps);

    batch->Draw(game_tex.get_srv_gpu(),
        DirectX::XMUINT2{ static_cast<uint32_t>(game_desc.Width), game_desc.Height },
        dest_rect,
        &source_rect, 
        DirectX::Colors::White);

    bool has_separate_ue58_ui = false;

    if (is_ue58_runtime_cached()) {
        const auto& fake_stereo_hook = vr->get_fake_stereo_hook();

        if (fake_stereo_hook != nullptr) {
            auto* const rtm = fake_stereo_hook->get_render_target_manager();

            if (rtm != nullptr) {
                auto* const dedicated_ui = rtm->get_dedicated_ui_target();
                auto* const scene_target = rtm->get_render_target();
                has_separate_ue58_ui =
                    dedicated_ui != nullptr &&
                    dedicated_ui != scene_target;
            }
        }
    }

    const auto draw_ui_overlay =
        !ui_only &&
        mirror_mode == VR::DESKTOP_MIRROR_FULL &&
        has_ui_tex &&
        (!is_ue58_runtime_cached() || has_separate_ue58_ui);

    if (draw_ui_overlay) {
        if (has_separate_ue58_ui) {
            SPDLOG_INFO_ONCE(
                "[UE5.8][spectator] Compositing proven separate Slate UI over the desktop scene mirror");
        }

        const auto ui_desc = ui_tex.texture->GetDesc();
        ID3D12DescriptorHeap* ui_heaps[] = { ui_tex.srv_heap->Heap() };
        render::D3D12Diagnostics::get().record_descriptor_heaps_set("VR::D3D12Component::draw_spectator_view/UISRV", 1, ui_heaps);
        command_list->SetDescriptorHeaps(1, ui_heaps);

        batch->Draw(ui_tex.get_srv_gpu(),
            DirectX::XMUINT2{ (uint32_t)ui_desc.Width, (uint32_t)ui_desc.Height },
            dest_rect, 
            DirectX::Colors::White);
    }

    batch->End();

    if (transition_game_tex_for_sampling) {
        std::swap(game_tex_barrier.Transition.StateBefore, game_tex_barrier.Transition.StateAfter);
        render::D3D12Diagnostics::get().record_resource_barriers("VR::D3D12Component::draw_spectator_view/GameFromSRV", 1, &game_tex_barrier);
        command_list->ResourceBarrier(1, &game_tex_barrier);
    }

    // Transition backbuffer to D3D12_RESOURCE_STATE_PRESENT
    barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_RENDER_TARGET;
    barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_PRESENT;
    render::D3D12Diagnostics::get().record_resource_barriers("VR::D3D12Component::draw_spectator_view/BackbufferToPresent", 1, &barrier);
    command_list->ResourceBarrier(1, &barrier);
}

#if defined(UEVR_ENABLE_QUAD_VIEWS)
bool D3D12Component::stage_quad_movie(d3d12::CommandContext& commands,
    const uevr::dispatch_movie::Frame& movie, D3D12_RESOURCE_STATES source_state) {
    // The decoder and the released XR image are both off limits at mirror
    // time. Snapshot mip zero in the verified movie copy list, on its queue.
    m_quad_movie_revision = 0;
    const auto& binding = m_openxr.binding;
    if (!movie.texture12 || !binding.queue || !binding.device ||
        !uevr::dispatch_movie::extent(movie.width,movie.height) ||
        uint64_t(movie.width) * movie.height > 4096u * 4096u) { return false; }
    const auto extent = (uint64_t(movie.width) << 32) | movie.height;
    if (m_quad_movie_queue.Get() != binding.queue || m_quad_movie_extent != extent) {
        m_quad_movie.reset();
        m_quad_movie_queue = binding.queue;
        m_quad_movie_extent = extent;
        auto desc = movie.texture12->GetDesc();
        desc.Alignment = 0;
        desc.MipLevels = 1;
        desc.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
        desc.Flags = D3D12_RESOURCE_FLAG_NONE;
        desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        D3D12_HEAP_PROPERTIES heap{};
        heap.Type = D3D12_HEAP_TYPE_DEFAULT;
        heap.CreationNodeMask = heap.VisibleNodeMask = 1;
        if (FAILED(binding.device->CreateCommittedResource(&heap,D3D12_HEAP_FLAG_NONE,&desc,
                D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE,nullptr,IID_PPV_ARGS(&m_quad_movie.texture))) ||
            !m_quad_movie.create_srv(binding.device,desc.Format)) {
            m_quad_movie.reset();
            return false;
        }
        // The movie is opaque, not premultiplied UI. The new descriptor is
        // private and hasn't been submitted yet. Never edit it in flight.
        D3D12_SHADER_RESOURCE_VIEW_DESC view{};
        view.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
        view.Format = desc.Format;
        view.Texture2D.MipLevels = 1;
        view.Shader4ComponentMapping = D3D12_ENCODE_SHADER_4_COMPONENT_MAPPING(
            0,1,2,D3D12_SHADER_COMPONENT_MAPPING_FORCE_VALUE_1);
        binding.device->CreateShaderResourceView(m_quad_movie.texture.Get(),&view,m_quad_movie.get_srv_cpu());
        m_quad_movie.texture->SetName(L"Quad desktop movie");
    }
    return m_quad_movie.texture && retain_spectator_capture_read(commands,m_quad_movie) &&
        uevr::dispatch_movie::copy_movie(commands.cmd_list.Get(),m_quad_movie.texture.Get(),
            movie.texture12.Get(),source_state,D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
}

void D3D12Component::draw_quad_spectator(const uevr::quadview::DesktopMirror& mirror,
    uevr::desktop_spectator::Eye eye, d3d12::TextureContext& empty_ui, D3D12_RESOURCE_STATES handoff,
    const QuadSlateCopy& slate, const uevr::quadview::StableSceneCopy* snapshot)
{
    namespace spectator = uevr::desktop_spectator;
    const auto& vr = VR::get();
    const auto& xr = vr->m_openxr;
    const auto& stereo = vr->get_fake_stereo_hook();
    const auto& hook = g_framework->get_d3d12_hook();
    if (!xr || !xr->quad_active() || xr->quad->suspended.load() ||
        xr->quad->change.phase() != uevr::quadview::Change::idle || vr->quad_blocker() ||
        !vr->m_desktop_fix->value() || !stereo || !hook || !m_game_tex.texture ||
        !m_openxr.binding.queue || !m_openxr.binding.device ||
        hook->get_device() != m_openxr.binding.device || hook->get_command_queue() != m_openxr.binding.queue) { return; }

    auto* targets = stereo->get_render_target_manager();
    const auto desc = m_game_tex.texture->GetDesc();
    if (!targets || desc.Width > 16384 || desc.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D ||
        desc.DepthOrArraySize != 1 || desc.MipLevels != 1 || desc.SampleDesc.Count != 1) { return; }
    uevr::quadview::Target source{reinterpret_cast<uintptr_t>(targets->verified_quad_viewport()),
        reinterpret_cast<uintptr_t>(m_game_tex.texture.Get()), targets->get_scene_capture_generation(),
        uint32_t(desc.Width), desc.Height};
    const auto index = eye == spectator::Eye::left ? 0u : 1u;
    auto* background = &m_game_tex;
    spectator::Rect region{};
    std::optional<D3D12_RESOURCE_STATES> state = handoff;
    if (mirror.movie_revision) {
        if (!mirror.epoch || mirror.epoch != xr->quad->lifecycle.epoch() ||
            mirror.movie_revision != m_quad_movie_revision ||
            mirror.movie_revision != uevr::dispatch_movie::presentation_revision() ||
            m_quad_movie_queue.Get() != m_openxr.binding.queue || !m_quad_movie.texture) { return; }
        background = &m_quad_movie;
        region = {0,0,uint32_t(m_quad_movie_extent >> 32),uint32_t(m_quad_movie_extent)};
        state.reset(); // already in PIXEL_SHADER_RESOURCE
    } else {
        if (snapshot) { source = snapshot->origin(source, reinterpret_cast<uintptr_t>(m_openxr.binding.queue)); }
        const auto r = mirror.eye(xr->quad->lifecycle.epoch(), source, index);
        if (!r) { return; }
        region = {r->x, r->y, r->x + r->w, r->y + r->h};
    }
    auto* ui = &empty_ui;
    if (vr->get_desktop_mirror_mode() == VR::DESKTOP_MIRROR_FULL && slate.receipt.included &&
        m_quad_slate_queue.Get() == m_openxr.binding.queue && m_quad_slate.texture) {
        auto* dedicated = targets->quad_mirror_ui(quad_allocation_slate());
        if (dedicated != targets->get_render_target() &&
            slate.receipt.matches(mirror, reinterpret_cast<uintptr_t>(dedicated))) {
            ui = &m_quad_slate;
        }
    }

    // The HMD copy is complete on the CPU and ordered ahead of this read on
    // the same queue. Never wait for a busy desktop slot or use a previous eye.
    for (auto& commands : m_generic_commands) {
        if (!commands.ready() || !commands.references_retired() || !commands.try_wait() || commands.has_commands) { continue; }
        const auto before = commands.fence_value;
        QuadDesktop desktop{mirror,region,index};
        if (!draw_spectator_view(commands, true, *background, spectator::Source::whole, ui,
                state, &desktop)) { return; }
        commands.execute(m_openxr.binding.queue);
        if (uevr::native_array::copy_enqueued(true, commands.ready(), commands.waiting_for_fence, before, commands.fence_value)) {
            SPDLOG_INFO_EVERY_N_SEC(3, "[QuadViews] Desktop wide eye={} frame={} region=({},{}) {}x{} slate={} focus={} movie={}",
                index, mirror.frame, region.left, region.top, region.right-region.left, region.bottom-region.top,
                ui == &m_quad_slate, desktop.composited, mirror.movie_revision != 0);
        }
        return;
    }
}
#endif

bool D3D12Component::draw_spectator_view(
    d3d12::CommandContext& commands,
    bool is_right_eye_frame,
    d3d12::TextureContext& game_tex,
    uevr::desktop_spectator::Source scene,
    d3d12::TextureContext* ui_tex_override,
    std::optional<D3D12_RESOURCE_STATES> scene_state
#if defined(UEVR_ENABLE_QUAD_VIEWS)
    , QuadDesktop* desktop
#endif
)
{
    ZoneScopedN("D3D12/Spectator view");
    if (!commands.ready() || commands.waiting_for_fence) {
        SPDLOG_INFO_EVERY_N_SEC(5, "[D3D12][spectator] disabled: command context not ready");
        return false;
    }
    auto* const command_list = commands.cmd_list.Get();

    if (m_skip_spectator_view_for_volatile_external_rt) {
        if (!is_shf_current_game() || shf_texture_diagnostics_enabled()) {
            SPDLOG_INFO_EVERY_N_SEC(2, "[SHf][D3D12] Skipping desktop mirror for volatile external RT");
        }
        return false;
    }

    const auto& vr = VR::get();
    const auto mirror_mode = vr->get_desktop_mirror_mode();
    auto& ui_tex = ui_tex_override != nullptr ? *ui_tex_override : m_game_ui_tex;
    const auto has_ui_tex = ui_tex.texture != nullptr && ui_tex.srv_heap != nullptr && ui_tex.srv_heap->Heap() != nullptr;

    if (!vr->is_hmd_active()) {
        SPDLOG_INFO_EVERY_N_SEC(
            5,
            "[D3D12][spectator] disabled: HMD inactive mirror_mode={} desktop_fix={} has_ui_tex={}",
            (int)mirror_mode,
            vr->m_desktop_fix->value(),
            has_ui_tex);
        return false;
    }

    if (!vr->m_desktop_fix->value()) {
        SPDLOG_INFO_EVERY_N_SEC(
            5,
            "[D3D12][spectator] disabled: Desktop Spectator View is off mirror_mode={} has_ui_tex={} right_eye_frame={}",
            (int)mirror_mode,
            has_ui_tex,
            is_right_eye_frame);
        return false;
    }

    const auto has_game_tex = game_tex.texture != nullptr && game_tex.srv_heap != nullptr && game_tex.srv_heap->Heap() != nullptr;

    if (!has_game_tex) {
        SPDLOG_INFO_EVERY_N_SEC(
            5,
            "[D3D12][spectator] disabled: game texture context unavailable tex={} srv_heap={} srv={} mirror_mode={} desktop_fix={}",
            game_tex.texture.Get() != nullptr,
            game_tex.srv_heap != nullptr,
            game_tex.srv_heap != nullptr && game_tex.srv_heap->Heap() != nullptr,
            (int)mirror_mode,
            vr->m_desktop_fix->value());
        return false;
    }

    const auto game_desc = game_tex.texture->GetDesc();
    const bool collect_frame_timing = vr->is_hitch_diagnostics_enabled();
    utility::pacing::ScopedEvent pacing_spectator{utility::pacing::Stage::spectator};
    const auto spectator_mirror_start = collect_frame_timing
        ? std::chrono::steady_clock::now()
        : std::chrono::steady_clock::time_point{};
    utility::ScopeGuard spectator_mirror_timing_guard{[&]() {
        if (collect_frame_timing) {
            m_perf_spectator_mirror.add(std::chrono::steady_clock::now() - spectator_mirror_start);
        }
    }};

    auto& hook = g_framework->get_d3d12_hook();

    auto device = hook->get_device();
    auto swapchain = hook->get_swap_chain();
    if (device == nullptr || swapchain == nullptr) { return false; }

    ComPtr<ID3D12Resource> backbuffer{};
    const auto index = swapchain->GetCurrentBackBufferIndex();

    if (FAILED(swapchain->GetBuffer(index, IID_PPV_ARGS(&backbuffer))) || backbuffer == nullptr) {
        return false;
    }

    namespace spectator = uevr::desktop_spectator;
    const auto desc = backbuffer->GetDesc();
    auto eye = spectator::source_rect(game_desc.Width, game_desc.Height, scene);
    bool retain_read = scene == spectator::Source::native_fix_right;
#if defined(UEVR_ENABLE_QUAD_VIEWS)
    if (desktop) {
        const bool opaque_movie = desktop->receipt.movie_revision != 0;
        if (!eye || scene != spectator::Source::whole ||
            (opaque_movie ? (&game_tex != &m_quad_movie || scene_state || game_tex.texture.Get() == backbuffer.Get())
                          : (&game_tex != &m_game_tex || !scene_state || !quad_source_state(*scene_state))) ||
            desktop->region.right > eye->right || desktop->region.bottom > eye->bottom ||
            (has_ui_tex && (&ui_tex != &m_quad_slate || ui_tex.texture.Get() == backbuffer.Get())) ||
            vr->is_using_afr() || !is_right_eye_frame) { return false; }
        eye = desktop->region;
        retain_read = true;
    }
#endif
    const auto crop = eye ? spectator::center_crop(*eye, desc.Width, desc.Height) : std::nullopt;
    if (!crop) { return false; }

    const bool sample_native_capture = scene == spectator::Source::native_fix_right;
    if ((sample_native_capture || scene_state.has_value()) &&
        (game_tex.texture.Get() == backbuffer.Get() || game_tex.texture.Get() == ui_tex.texture.Get() ||
         (game_desc.Format != DXGI_FORMAT_B8G8R8A8_TYPELESS && game_desc.Format != DXGI_FORMAT_B8G8R8A8_UNORM) ||
         (game_desc.Flags & D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET) == 0 ||
         (game_desc.Flags & D3D12_RESOURCE_FLAG_DENY_SHADER_RESOURCE) != 0)) {
        return false;
    }

    if (index >= m_backbuffer_textures.size()) {
        m_backbuffer_textures.resize(index + 1);
        spdlog::info("[VR] Resized backbuffer textures to {}", index + 1);

        for (auto& tex : m_backbuffer_textures) {
            if (tex == nullptr) {
                tex = std::make_unique<d3d12::TextureContext>();
            }
        }
    }

    auto& backbuffer_ctx_ptr = m_backbuffer_textures[index];

    if (backbuffer_ctx_ptr == nullptr) {
        // if this has happened, assume the rest of the textures are also null
        for (auto& tex : m_backbuffer_textures) {
            if (tex == nullptr) {
                tex = std::make_unique<d3d12::TextureContext>();
            }
        }
    }

    auto& backbuffer_ctx = *backbuffer_ctx_ptr;

    if (backbuffer_ctx.texture.Get() != backbuffer.Get()) {
        if (!backbuffer_ctx.setup(device, backbuffer.Get(), std::nullopt, std::nullopt, L"Backbuffer")) {
            spdlog::error("[VR] Failed to setup backbuffer RTV (D3D12)");
            return false;
        }

        spdlog::info("[VR] Created backbuffer RTV (D3D12)");
    }

    if (backbuffer_ctx.rtv_heap == nullptr || backbuffer_ctx.rtv_heap->Heap() == nullptr) {
        spdlog::error("[VR] Backbuffer RTV heap is null (D3D12)");
        return false;
    }

    // Copy the previous right eye frame to the left eye frame
    const auto prev_index = (index + m_backbuffer_textures.size() - 1) % m_backbuffer_textures.size();
    if (vr->is_using_afr() && !is_right_eye_frame && m_backbuffer_textures[prev_index] != nullptr &&
        m_backbuffer_textures[prev_index]->texture != nullptr) {
        const auto& last_right_eye_buffer = m_backbuffer_textures[prev_index]->texture;

        if (backbuffer.Get() != last_right_eye_buffer.Get()) {
            m_generic_commands[index % 3].wait(INFINITE);
            m_generic_commands[index % 3].copy(last_right_eye_buffer.Get(), backbuffer.Get(), D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_PRESENT);
            m_generic_commands[index % 3].execute();

            return true;
        }
    }

#if defined(UEVR_ENABLE_QUAD_VIEWS)
    std::optional<uevr::quadview::MirrorBlend> blend;
    if (desktop && m_quad_mirror_root && m_quad_mirror_pipeline && desc.Format == m_quad_mirror_format &&
        desc.SampleDesc.Count == 1 && desc.DepthOrArraySize == 1 && desc.MipLevels == 1) {
        blend = desktop->receipt.blend(desktop->eye,
            {crop->left,crop->top,crop->right-crop->left,crop->bottom-crop->top});
    }
#endif
    auto& batch = m_backbuffer_batch;
    if (batch == nullptr || (retain_read && !retain_spectator_capture_read(commands, game_tex
#if defined(UEVR_ENABLE_QUAD_VIEWS)
        , desktop && has_ui_tex ? &ui_tex : nullptr, blend.has_value()
#endif
    ))) {
        return false;
    }

    D3D12_VIEWPORT viewport{};
    viewport.Width = (float)desc.Width;
    viewport.Height = (float)desc.Height;
    viewport.MaxDepth = 1.0f;

    batch->SetViewport(viewport);

    D3D12_RECT scissor_rect{};
    scissor_rect.left = 0;
    scissor_rect.top = 0;
    scissor_rect.right = (LONG)desc.Width;
    scissor_rect.bottom = (LONG)desc.Height;

    // Transition backbuffer to D3D12_RESOURCE_STATE_RENDER_TARGET
    D3D12_RESOURCE_BARRIER barrier{};
    barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    barrier.Transition.pResource = backbuffer.Get();
    barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_PRESENT;
    barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_RENDER_TARGET;
    barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    render::D3D12Diagnostics::get().record_resource_barriers("VR::D3D12Component::draw_spectator_view/BackbufferToRT", 1, &barrier);
    command_list->ResourceBarrier(1, &barrier);

    // Set RTV to backbuffer
    D3D12_CPU_DESCRIPTOR_HANDLE rtv_heaps[] = { backbuffer_ctx.get_rtv() };
    render::D3D12Diagnostics::get().record_rtv_bind("VR::D3D12Component::draw_spectator_view/BackbufferRT", 1, rtv_heaps, nullptr);
    command_list->OMSetRenderTargets(1, rtv_heaps, FALSE, nullptr);

    // Clear backbuffer
    const float bb_clear_color[] = { 0.0f, 0.0f, 0.0f, 0.0f };
    command_list->ClearRenderTargetView(backbuffer_ctx.get_rtv(), bb_clear_color, 0, nullptr);

    // Setup viewport and scissor rects
    command_list->RSSetViewports(1, &viewport);
    command_list->RSSetScissorRects(1, &scissor_rect);

#if defined(UEVR_ENABLE_QUAD_VIEWS)
    if (!blend)
#endif
    {
        batch->Begin(command_list, DirectX::DX12::SpriteSortMode::SpriteSortMode_Immediate);
    }

    RECT dest_rect{ 0, 0, (LONG)desc.Width, (LONG)desc.Height };
    const RECT source_rect{(LONG)crop->left, (LONG)crop->top, (LONG)crop->right, (LONG)crop->bottom};

    const auto state_to_restore = sample_native_capture ? std::optional{D3D12_RESOURCE_STATE_RENDER_TARGET} : scene_state;
    bool transition_scene = state_to_restore && *state_to_restore != D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
#if defined(UEVR_ENABLE_QUAD_VIEWS)
    // The verified 5.7 SRVMask already includes pixel shader access.
    if (state_to_restore == ENGINE_SRC_COLOR && vr->quad_attached()) { transition_scene = false; }
#endif
    D3D12_RESOURCE_BARRIER scene_barrier{};
    if (transition_scene) {
        scene_barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        scene_barrier.Transition = {game_tex.texture.Get(), D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES,
            *state_to_restore, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE};
        render::D3D12Diagnostics::get().record_resource_barriers(
            sample_native_capture ? "Spectator/NSFRightToSRV" : "Spectator/SceneToSRV", 1, &scene_barrier);
        command_list->ResourceBarrier(1, &scene_barrier);
    }

    // Set descriptor heaps
    ID3D12DescriptorHeap* game_heaps[] = { game_tex.srv_heap->Heap() };
    render::D3D12Diagnostics::get().record_descriptor_heaps_set("VR::D3D12Component::draw_spectator_view/GameSRV", 1, game_heaps);
    command_list->SetDescriptorHeaps(1, game_heaps);

#if defined(UEVR_ENABLE_QUAD_VIEWS)
    if (blend) {
        uevr::quadview::desktop::record(command_list, m_quad_mirror_root.Get(), m_quad_mirror_pipeline.Get(),
            game_tex.get_srv_gpu(), *blend);
        desktop->composited = true;
        // Restore SpriteBatch state for the independent Slate draw.
        batch->Begin(command_list, DirectX::DX12::SpriteSortMode::SpriteSortMode_Immediate);
    } else
#endif
    {
        batch->Draw(game_tex.get_srv_gpu(),
            DirectX::XMUINT2{ static_cast<uint32_t>(game_desc.Width), game_desc.Height },
            dest_rect,
            &source_rect,
            DirectX::Colors::White);
    }

    bool has_separate_ue58_ui = false;

    if (is_ue58_runtime_cached()) {
        const auto& fake_stereo_hook = vr->get_fake_stereo_hook();

        if (fake_stereo_hook != nullptr) {
            auto* const rtm = fake_stereo_hook->get_render_target_manager();

            if (rtm != nullptr) {
                auto* const dedicated_ui = rtm->get_dedicated_ui_target();
                auto* const scene_target = rtm->get_render_target();
                has_separate_ue58_ui =
                    dedicated_ui != nullptr &&
                    dedicated_ui != scene_target;
            }
        }
    }

    const auto draw_ui_overlay =
        mirror_mode == VR::DESKTOP_MIRROR_FULL &&
        has_ui_tex &&
        (!is_ue58_runtime_cached() || has_separate_ue58_ui);

    if (draw_ui_overlay) {
        if (has_separate_ue58_ui) {
            SPDLOG_INFO_ONCE(
                "[UE5.8][spectator] Compositing proven separate Slate UI over the desktop scene mirror");
        }

        const auto ui_desc = ui_tex.texture->GetDesc();
        ID3D12DescriptorHeap* ui_heaps[] = { ui_tex.srv_heap->Heap() };
        render::D3D12Diagnostics::get().record_descriptor_heaps_set("VR::D3D12Component::draw_spectator_view/UISRV", 1, ui_heaps);
        command_list->SetDescriptorHeaps(1, ui_heaps);

        batch->Draw(ui_tex.get_srv_gpu(),
            DirectX::XMUINT2{ (uint32_t)ui_desc.Width, (uint32_t)ui_desc.Height },
            dest_rect,
            DirectX::Colors::White);
    }

    batch->End();

    if (transition_scene) {
        std::swap(scene_barrier.Transition.StateBefore, scene_barrier.Transition.StateAfter);
        render::D3D12Diagnostics::get().record_resource_barriers(
            sample_native_capture ? "Spectator/NSFRightToRT" : "Spectator/RestoreScene", 1, &scene_barrier);
        command_list->ResourceBarrier(1, &scene_barrier);
    }
    if (sample_native_capture) {
        SPDLOG_INFO_ONCE("[D3D12][spectator] Mirroring the validated Native Fix right-eye capture");
    }

    // Transition backbuffer to D3D12_RESOURCE_STATE_PRESENT
    barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_RENDER_TARGET;
    barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_PRESENT;
    render::D3D12Diagnostics::get().record_resource_barriers("VR::D3D12Component::draw_spectator_view/BackbufferToPresent", 1, &barrier);
    command_list->ResourceBarrier(1, &barrier);
    commands.has_commands = true;
    return true;
}

bool D3D12Component::carry_forward_spectator_backbuffer() {
    if (g_framework == nullptr) {
        return false;
    }

    const auto& hook = g_framework->get_d3d12_hook();
    if (hook == nullptr) {
        return false;
    }

    const auto device = hook->get_device();
    const auto swapchain = hook->get_swap_chain();
    if (device == nullptr || swapchain == nullptr) {
        return false;
    }

    const auto index = swapchain->GetCurrentBackBufferIndex();
    ComPtr<ID3D12Resource> backbuffer{};
    if (FAILED(swapchain->GetBuffer(index, IID_PPV_ARGS(&backbuffer)))) {
        return false;
    }

    if (index >= m_backbuffer_textures.size()) {
        m_backbuffer_textures.resize(index + 1);
    }

    for (auto& texture : m_backbuffer_textures) {
        if (texture == nullptr) {
            texture = std::make_unique<d3d12::TextureContext>();
        }
    }

    auto& current = m_backbuffer_textures[index];
    if (current == nullptr) {
        return false;
    }

    if (current->texture.Get() != backbuffer.Get() &&
        !current->setup(device, backbuffer.Get(), std::nullopt, std::nullopt, L"Backbuffer"))
    {
        return false;
    }

    if (m_backbuffer_textures.size() < 2) {
        return false;
    }

    const auto previous_index =
        (index + m_backbuffer_textures.size() - 1) % m_backbuffer_textures.size();
    const auto& previous = m_backbuffer_textures[previous_index];
    if (previous == nullptr ||
        previous->texture == nullptr ||
        previous->texture.Get() == backbuffer.Get())
    {
        return false;
    }

    // Queue ordering guarantees the previous spectator draw completes before
    // this copy. Select a retired allocator without blocking the render thread.
    d3d12::CommandContext* commands = nullptr;
    for (uint32_t offset = 0; offset < m_generic_commands.size(); ++offset) {
        auto& candidate = m_generic_commands[(index + offset) % m_generic_commands.size()];
        if (candidate.ready() && candidate.try_wait()) {
            commands = &candidate;
            break;
        }
    }

    if (commands == nullptr) {
        return false;
    }

    commands->copy(
        previous->texture.Get(),
        backbuffer.Get(),
        D3D12_RESOURCE_STATE_PRESENT,
        D3D12_RESOURCE_STATE_PRESENT);
    commands->execute();
    return true;
}

void D3D12Component::clear_backbuffer() {
    auto& hook = g_framework->get_d3d12_hook();
    auto device = hook->get_device();
    auto swapchain = hook->get_swap_chain();

    if (device == nullptr || swapchain == nullptr) {
        return;
    }

    ComPtr<ID3D12Resource> backbuffer{};
    const auto index = swapchain->GetCurrentBackBufferIndex();

    if (FAILED(swapchain->GetBuffer(index, IID_PPV_ARGS(&backbuffer)))) {
        return;
    }

    if (backbuffer == nullptr) {
        return;
    }

    if (index >= m_backbuffer_textures.size()) {
        m_backbuffer_textures.resize(index + 1);
        spdlog::info("[VR] Resized backbuffer textures to {}", index + 1);

        for (auto& tex : m_backbuffer_textures) {
            if (tex == nullptr) {
                tex = std::make_unique<d3d12::TextureContext>();
            }
        }
    }

    auto& backbuffer_ctx_ptr = m_backbuffer_textures[index];
    
    if (backbuffer_ctx_ptr == nullptr) {
        // if this has happened, assume the rest of the textures are also null
        for (auto& tex : m_backbuffer_textures) {
            if (tex == nullptr) {
                tex = std::make_unique<d3d12::TextureContext>();
            }
        }
    }

    auto& backbuffer_ctx = *backbuffer_ctx_ptr;

    if (backbuffer_ctx.texture.Get() != backbuffer.Get()) {
        if (!backbuffer_ctx.setup(device, backbuffer.Get(), std::nullopt, std::nullopt, L"Backbuffer")) {
            spdlog::error("[VR] Failed to setup backbuffer RTV (D3D12)");
            return;
        }

        spdlog::info("[VR] Created backbuffer RTV (D3D12)");
    }

    // oh well
    if (backbuffer_ctx.rtv_heap == nullptr || backbuffer_ctx.rtv_heap->Heap() == nullptr) {
        return;
    }

    // Clear the backbuffer
    if (!backbuffer_ctx.commands.try_wait()) {
        return;
    }
    const float clear_color[] = { 0.0f, 0.0f, 0.0f, 0.0f };
    backbuffer_ctx.commands.clear_rtv(backbuffer_ctx.texture.Get(), backbuffer_ctx.get_rtv(), clear_color, D3D12_RESOURCE_STATE_PRESENT);
    backbuffer_ctx.commands.execute();
}

void D3D12Component::on_post_present(VR* vr) {
    ZoneScopedN("D3D12/Post present");
    if (vr->is_mono_transition_quiescing()) { return; }
    if (vr->is_mono_transition_waiting() || m_mono_block_post_present) {
        // A rejected scene must not suppress backbuffer clearing indefinitely.
        // Never add queue work while retiring/replacing Mono resources.
        if (vr->is_hmd_active() && uevr::mono::clear_waiting_backbuffer(vr->is_using_mono(),
            vr->is_mono_transition_quiescing(), !m_force_reset, m_mono_generation, vr->mono_generation())) {
            clear_backbuffer();
        }
        return;
    }
    const bool collect_frame_timing = vr != nullptr && vr->is_hitch_diagnostics_enabled();
    const auto post_present_start = collect_frame_timing
        ? std::chrono::steady_clock::now()
        : std::chrono::steady_clock::time_point{};
    utility::ScopeGuard post_present_timing_guard{[&]() {
        if (collect_frame_timing) {
            m_perf_post_present.add(std::chrono::steady_clock::now() - post_present_start);
        }
    }};

    if (m_graphics_memory != nullptr) {
        auto& hook = g_framework->get_d3d12_hook();

        auto device = hook->get_device();
        auto command_queue = hook->get_command_queue();

        m_graphics_memory->Commit(command_queue);
    }

    // Clear the (real) backbuffer if VR is enabled. Otherwise it will flicker and all sorts of nasty things.
    if (vr->is_hmd_active()) {
        clear_backbuffer();
    }
}

void D3D12Component::on_reset(VR* vr, bool mono_retired) {
    m_dune_mono_ui_only_active = false;
    m_dune_mono_ui_resize_key = {};
    if (vr->mono_generation() != 0 && !mono_retired) {
        m_force_reset = true;
        m_mono_block_post_present = true;
        return;
    }
    if (!retire_openvr_guarded_slate(vr) || !m_openvr.retire_verified_copies() ||
        (m_openvr_dune_expand_source && !m_dune_hmd_mono_scene_commands.references_retired())) {
        m_openvr_ui_suppressed.store(true, std::memory_order_release);
        m_force_reset = true;
        return;
    }
    sync_depth_target_stability_guard_state(vr);
    m_force_reset = true;
    reset_frame_timing_stats();
    m_hitch_snapshot.try_clear();
    m_frame_timing_collection_active = false;

    auto runtime = vr->get_runtime();
    if (runtime->is_openvr()) {
        m_submitted_left_eye = false;
        m_last_openvr_native_fix_guarded_serial = 0;
        runtime->frame_synced = false;
    }

    // OpenXR copy contexts can still reference the borrowed Native Fix source.
    // Drain them before releasing any source or descriptor wrappers below.
    if (runtime->is_openxr() && runtime->loaded) {
        m_openxr.wait_for_all_copies();
    }
#if defined(UEVR_ENABLE_QUAD_VIEWS)
    // A normal command-context reset clears the fence even on timeout.
    // Keep the SHf owners and allocator intact if completion isn't known.
    if (m_quad_shf_copy.destination) {
        for (size_t i = 0; i < m_game_tex_commands.size(); ++i) {
            if (!m_quad_shf_copy.sources[i]) { continue; }
            auto& commands = m_game_tex_commands[i];
            if (!m_quad_shf_copy.fault && commands.references_retired()) { continue; }
            if (m_quad_shf_copy.fault || commands.poisoned || commands.has_commands ||
                !commands.waiting_for_fence || !commands.wait(2000) || !commands.references_retired()) {
                SPDLOG_WARNING_EVERY_N_SEC(2, "[QuadViews] SHf snapshot reset deferred: copy retirement unverified");
                return;
            }
        }
    }
#endif
    if (m_stalker2_pair_was_enabled) {
        m_stalker2_pair_cache.invalidate();
        if (vr->m_fake_stereo_hook) { vr->m_fake_stereo_hook->sync_stalker2_native_experiment(false); }
        vr->get_openxr_runtime()->set_stalker2_pair_submit(std::nullopt);
        m_stalker2_pair_was_enabled = false;
        m_stalker2_established_epoch = 0;
    }
    if (m_stalker2_openvr_was_enabled) {
        m_stalker2_openvr_pair = {};
        m_stalker2_openvr_established_epoch = 0;
        if (vr->m_fake_stereo_hook) { vr->m_fake_stereo_hook->sync_stalker2_native_experiment(false); }
        m_stalker2_openvr_was_enabled = false;
    }

    for (auto& ctx : m_openvr.left_eye_tex) {
        ctx.reset();
    }

    for (auto& ctx : m_openvr.right_eye_tex) {
        ctx.reset();
    }
    m_openvr.reset_verified_copies();

    for (auto& commands : m_generic_commands) {
        commands.reset();
    }

    for (auto& commands : m_game_tex_commands) {
        commands.reset();
    }

#if defined(UEVR_ENABLE_QUAD_VIEWS)
    m_quad_shf_copy = {};
    m_quad_slate.reset();
    m_quad_slate_queue.Reset();
    m_quad_slate_extent = 0;
    m_quad_movie.reset();
    m_quad_movie_queue.Reset();
    m_quad_movie_extent = m_quad_movie_revision = 0;
#endif
    // ResizeBuffers can enter on_reset directly. Drain the two desktop
    // readers before dropping their backbuffer, UI and scene descriptors.
    const bool reset_mirror_first = (m_ue58_spectator_tex.texture || m_game_ui_tex.texture) &&
        runtime->is_openxr() && sdk::get_engine_version().is_validated_ue6();
    if (reset_mirror_first) {
        m_ue58_spectator_tex.reset();
        m_game_ui_tex.reset();
    }

    for (auto& backbuffer : m_backbuffer_textures) {
        backbuffer.reset();
    }

    for (auto & screen : m_2d_screen_tex) {
        screen.reset();
    }

    m_swgr_openvr_slate.copied = {};
    m_openvr.ui_tex.reset();
    m_openvr_slate_source.reset();
    m_openvr_converted_ui.reset();
    m_openvr_guarded_slate_used = false;
    m_openvr_slate_queue.Reset();
    m_openvr_slate_retire_fence.Reset();
    m_openvr_ui_suppressed.store(true, std::memory_order_release);
    m_openvr_ui_verified_extent.store(false, std::memory_order_release);
    if (!reset_mirror_first) { m_game_ui_tex.reset(); }
    m_glory_slate_warmup.reset();
    reset_ue58_converted_ui_textures();
    m_game_tex.reset();
    m_sw_zero_company_scene_source_tex.reset();
    m_sw_zero_company_scene_snapshot_tex.reset();
    if (!reset_mirror_first) { m_ue58_spectator_tex.reset(); }
    m_ue58_dedicated_ui_spectator_valid = false;
    m_scene_capture_tex.reset();
    release_retired_spectator_capture_reads();
    m_scene_capture_generation = 0;
    m_scene_capture_width = 0;
    m_scene_capture_height = 0;
    m_shf_mono_scene_tex.reset();
    m_halo_electra_quad_source_tex.reset();
    m_shf_mono_scene_commands.reset();
    reset_dibr_preview();
    m_shf_mono_scene_width = 0;
    m_shf_mono_scene_height = 0;
    m_shf_mono_scene_format = DXGI_FORMAT_UNKNOWN;
    m_dune_hmd_mono_scene_tex.reset();
    m_dune_hmd_mono_scene_commands.reset();
    m_openvr_dune_expand_source.Reset();
    m_openvr_dune_expand_srv.Reset();
    m_dune_hmd_mono_scene_width = 0;
    m_dune_hmd_mono_scene_height = 0;
    m_dune_hmd_mono_scene_format = DXGI_FORMAT_UNKNOWN;
    m_skip_spectator_view_for_volatile_external_rt = false;
    m_shf_scene_mode = ShfSceneMode::Unknown;
    m_backbuffer_batch.reset();
#if defined(UEVR_ENABLE_QUAD_VIEWS)
    m_quad_mirror_root.Reset();
    m_quad_mirror_pipeline.Reset();
    m_quad_mirror_format = DXGI_FORMAT_UNKNOWN;
#endif
    m_game_batch.reset();
    m_sw_zero_company_scene_conversion_batch.reset();
    m_ui_batch_alpha_invert.reset();
    m_ue60_ui_alpha_pso.Reset();
    m_ue60_ui_alpha_root.Reset();
    m_graphics_memory.reset();

    if (runtime->is_openxr() && runtime->loaded) {
        auto& rt_pool = vr->get_render_target_pool_hook();
        ComPtr<ID3D12Resource> scene_depth_tex{rt_pool->get_texture<ID3D12Resource>(L"SceneDepthZ")};

        bool needs_depth_resize = false;
        uint32_t selected_depth_width = 0;
        uint32_t selected_depth_height = 0;

        if (is_depth_target_stability_guard_active(vr) && m_openxr.has_stable_depth_desc) {
            selected_depth_width = (uint32_t)m_openxr.stable_depth_desc.Width;
            selected_depth_height = m_openxr.stable_depth_desc.Height;
            needs_depth_resize = vr->m_openxr->needs_depth_resize(selected_depth_width, selected_depth_height);
        } else if (!is_depth_target_stability_guard_active(vr) && scene_depth_tex != nullptr) {
            const auto desc = scene_depth_tex->GetDesc();
            selected_depth_width = (uint32_t)desc.Width;
            selected_depth_height = desc.Height;
            needs_depth_resize = vr->m_openxr->needs_depth_resize(desc.Width, desc.Height);

            if (needs_depth_resize) {
                spdlog::info("[VR] SceneDepthZ needs resize ({}x{})", desc.Width, desc.Height);
            }
        }


        const auto [ui_width, ui_height] = get_ui_extent();
        uint32_t reasons = SWAPCHAIN_RECREATE_NONE;
        int32_t old_ui_width = 0;
        int32_t old_ui_height = 0;
        bool swapchains_empty = false;

        {
            std::scoped_lock _{vr->m_openxr->swapchain_mtx};
            swapchains_empty = vr->m_openxr->swapchains.empty();
            const auto ui_it = vr->m_openxr->swapchains.find((uint32_t)runtimes::OpenXR::SwapchainIndex::UI);

            if (ui_it != vr->m_openxr->swapchains.end()) {
                old_ui_width = ui_it->second.width;
                old_ui_height = ui_it->second.height;
            }
        }

        if (m_openxr.last_resolution[0] != vr->get_hmd_width() || m_openxr.last_resolution[1] != vr->get_hmd_height()) {
            reasons |= SWAPCHAIN_RECREATE_HMD_RESOLUTION;
        }

        if (swapchains_empty) {
            reasons |= SWAPCHAIN_RECREATE_EMPTY;
        } else if ((uint32_t)old_ui_width != ui_width || (uint32_t)old_ui_height != ui_height) {
            reasons |= SWAPCHAIN_RECREATE_UI_EXTENT;
        }

        if (m_last_afr_state != vr->is_using_afr()) {
            reasons |= SWAPCHAIN_RECREATE_AFR_STATE;
        }

        if (needs_depth_resize) {
            reasons |= SWAPCHAIN_RECREATE_DEPTH_EXTENT;
        }

        if (is_dead_island_2_ue425_current_game() &&
            vr->is_using_strict_synchronized_afr() &&
            m_dead_island_2_synced_eye_rebase_pending)
        {
            reasons |= SWAPCHAIN_RECREATE_SCENE_TARGET_READY;
        }

        if (reasons != SWAPCHAIN_RECREATE_NONE) {
            uint32_t new_depth_width = 0;
            uint32_t new_depth_height = 0;

            new_depth_width = selected_depth_width;
            new_depth_height = selected_depth_height;

            const auto defer_prospi_afr_recreate =
                is_prospi_executable_cached() &&
                reasons == SWAPCHAIN_RECREATE_AFR_STATE &&
                vr->is_prospi_cut_cadence_guard_active();

            if (defer_prospi_afr_recreate) {
                SPDLOG_INFO_EVERY_N_SEC(
                    1,
                    "[PROSPI_CUT_CADENCE] Deferring AFR-only OpenXR swapchain recreate during camera-cut guard generation={}",
                    vr->get_prospi_cut_cadence_guard_generation());
            } else {
                log_openxr_swapchain_recreate(vr, reasons, new_depth_width, new_depth_height);
                auto bodycam_frame_loop_guard = acquire_bodycam_openxr_reconfigure_guard(vr, reasons);
                prepare_openxr_swapchain_recreate(vr, reasons);
                const auto swapchain_error = m_openxr.create_swapchains();
                if ((reasons & SWAPCHAIN_RECREATE_SCENE_TARGET_READY) != 0) {
                    if (swapchain_error) {
                        SPDLOG_ERROR(
                            "[DeadIsland2][UE4.25][Synced] AFR eye-context rebase failed: {}",
                            *swapchain_error);
                    } else {
                        m_dead_island_2_synced_eye_rebase_pending = false;
                        SPDLOG_INFO(
                            "[DeadIsland2][UE4.25][Synced] AFR eye contexts rebased after the verified stereo target became ready");
                    }
                }
                m_last_afr_state = vr->is_using_afr();
            }
        }

        // end the frame before something terrible happens
        //vr->m_openxr.synchronize_frame();
        //vr->m_openxr.begin_frame();
        //vr->m_openxr.end_frame();
    }

    m_prev_backbuffer.Reset();
    m_openvr.texture_counter = 0;
}

bool D3D12Component::setup() {
    SPDLOG_INFO_EVERY_N_SEC(1, "[VR] Setting up d3d12 textures...");

    auto vr = VR::get();
    if (!retire_openvr_guarded_slate(vr.get()) || !m_openvr.retire_verified_copies() ||
        (m_openvr_dune_expand_source && !m_dune_hmd_mono_scene_commands.references_retired())) { return false; }
    if (vr->mono_generation() != 0 && !mono_consumers_retired()) { return false; }
    on_reset(vr.get(), true);
#if defined(UEVR_ENABLE_QUAD_VIEWS)
    if (m_quad_shf_copy.destination) { return false; } // Deferred reset; do not rebuild over a live copy.
#endif
    
    m_prev_backbuffer.Reset();

    auto& hook = g_framework->get_d3d12_hook();

    auto device = hook->get_device();
    auto swapchain = hook->get_swap_chain();

    ComPtr<ID3D12Resource> backbuffer{};
    bool sw_zero_company_validated_scene_target{};
    bool stalker2_validated_synced_scene_target{};
    backbuffer = acquire_scene_target_resource(
        vr.get(),
        "D3D12Component::setup",
        nullptr,
        &sw_zero_company_validated_scene_target,
        &stalker2_validated_synced_scene_target);

    ComPtr<ID3D12Resource> real_backbuffer{};
    if (FAILED(swapchain->GetBuffer(swapchain->GetCurrentBackBufferIndex(), IID_PPV_ARGS(&real_backbuffer)))) {
        spdlog::error("[VR] Failed to get real back buffer (D3D12).");
        return false;
    }

    if (vr->is_extreme_compatibility_mode_enabled() &&
        !sw_zero_company_validated_scene_target)
    {
        backbuffer = real_backbuffer;
    } else if (vr->is_extreme_compatibility_mode_enabled() &&
               sw_zero_company_validated_scene_target)
    {
        SPDLOG_INFO_EVERY_N_SEC(
            5,
            "[SWZeroCompany][UE5.6][D3D12] Setup retained the validated scene target under Extreme Compatibility");
    }

    const bool deadzone_real_backbuffer_bootstrap =
        is_deadzone_rogue_current_game() &&
        backbuffer == nullptr &&
        real_backbuffer != nullptr;
    const bool dead_island_2_real_backbuffer_bootstrap =
        is_dead_island_2_ue425_current_game() &&
        backbuffer == nullptr &&
        real_backbuffer != nullptr;
    const bool real_backbuffer_bootstrap =
        deadzone_real_backbuffer_bootstrap || dead_island_2_real_backbuffer_bootstrap;

    if (deadzone_real_backbuffer_bootstrap) {
        SPDLOG_WARNING_EVERY_N_SEC(2, "[Deadzone][D3D12] UE render target unavailable during setup; using real swapchain backbuffer bootstrap");
        backbuffer = real_backbuffer;
    } else if (dead_island_2_real_backbuffer_bootstrap) {
        SPDLOG_WARNING_EVERY_N_SEC(
            2,
            "[DeadIsland2][UE4.25][D3D12] Scene target unavailable during setup; bootstrapping from the desktop backbuffer");
        backbuffer = real_backbuffer;
    }

    if (backbuffer == nullptr) {
        SPDLOG_ERROR_EVERY_N_SEC(1, "[VR] Failed to get back buffer (D3D12).");
        return false;
    }

    if (m_graphics_memory == nullptr) {
        m_graphics_memory = std::make_unique<DirectX::DX12::GraphicsMemory>(device);
    }

    const auto real_backbuffer_desc = real_backbuffer->GetDesc();

    auto backbuffer_desc = backbuffer->GetDesc();
    const bool stalker2_single_eye_synced_source =
        stalker2_validated_synced_scene_target &&
        vr->is_using_afr() &&
        backbuffer_desc.Width == static_cast<uint64_t>(vr->get_hmd_width()) &&
        backbuffer_desc.Height == vr->get_hmd_height();

    spdlog::info("[VR] D3D12 Real backbuffer width: {}, height: {}, format: {}", real_backbuffer_desc.Width, real_backbuffer_desc.Height, (uint32_t)real_backbuffer_desc.Format);

    backbuffer_desc.Flags |= D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
    backbuffer_desc.Flags &= ~D3D12_RESOURCE_FLAG_DENY_SHADER_RESOURCE;
    backbuffer_desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;

    if (!vr->is_extreme_compatibility_mode_enabled() &&
        !real_backbuffer_bootstrap &&
        !stalker2_single_eye_synced_source)
    {
        backbuffer_desc.Width /= 2; // The texture we get from UE is both eyes combined. we will copy the regions later.
    }

    spdlog::info("[VR] D3D12 RT width: {}, height: {}, format: {}", backbuffer_desc.Width, backbuffer_desc.Height, (uint32_t)backbuffer_desc.Format);

    D3D12_HEAP_PROPERTIES heap_props{};
    heap_props.Type = D3D12_HEAP_TYPE_DEFAULT;
    heap_props.CPUPageProperty = D3D12_CPU_PAGE_PROPERTY_UNKNOWN;
    heap_props.MemoryPoolPreference = D3D12_MEMORY_POOL_UNKNOWN;

    if (vr->is_using_2d_screen()) {
        ensure_2d_screen_textures(device, backbuffer_desc);
    }

    if (vr->get_runtime()->is_openvr()) {
        auto eye_desc = backbuffer_desc;
        if (is_dune_awakening_current_game() && !vr->is_extreme_compatibility_mode_enabled() &&
            !vr->is_splitscreen_compatibility_enabled() && vr->get_hmd_width() && vr->get_hmd_height()) {
            eye_desc.Width = vr->get_hmd_width();
            eye_desc.Height = vr->get_hmd_height();
        }
        for (auto& ctx : m_openvr.left_eye_tex) {
            if (FAILED(device->CreateCommittedResource(&heap_props, D3D12_HEAP_FLAG_NONE, &eye_desc, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, nullptr,
                    IID_PPV_ARGS(&ctx.texture)))) {
                spdlog::error("[VR] Failed to create left eye texture.");
                return false;
            }

            ctx.texture->SetName(L"OpenVR Left Eye Texture");
            if (!ctx.commands.setup(L"OpenVR Left Eye")) {
                spdlog::error("[VR] Failed to setup left eye context.");
                return false;
            }
        }

        for (auto& ctx : m_openvr.right_eye_tex) {
            if (FAILED(device->CreateCommittedResource(&heap_props, D3D12_HEAP_FLAG_NONE, &eye_desc, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, nullptr,
                    IID_PPV_ARGS(&ctx.texture)))) {
                spdlog::error("[VR] Failed to create right eye texture.");
                return false;
            }

            ctx.texture->SetName(L"OpenVR Right Eye Texture");
            if (!ctx.commands.setup(L"OpenVR Right Eye")) {
                spdlog::error("[VR] Failed to setup right eye context.");
                return false;
            }
        }

        // Set up the UI texture to match the engine-provided UI extent when available.
        auto ui_desc = backbuffer_desc;
        const auto [ui_width, ui_height] = get_ui_extent();
        ui_desc.Width = ui_width;
        ui_desc.Height = ui_height;

        ComPtr<ID3D12Resource> ui_tex{};
        if (FAILED(device->CreateCommittedResource(&heap_props, D3D12_HEAP_FLAG_NONE, &ui_desc, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, nullptr,
                IID_PPV_ARGS(&ui_tex)))) {
            spdlog::error("[VR] Failed to create UI texture.");
            return false;
        }

        ui_tex->SetName(L"OpenVR UI Texture");

        if (!m_openvr.ui_tex.setup(device, ui_tex.Get(), DXGI_FORMAT_B8G8R8A8_UNORM, DXGI_FORMAT_B8G8R8A8_UNORM, L"OpenVR UI")) {
            spdlog::error("[VR] Failed to setup OpenVR UI context.");
            return false;
        }
    }

    for (auto& commands : m_generic_commands) {
        if (!commands.setup(L"Generic commands")) {
            return false;
        }
    }

    if (!vr->is_extreme_compatibility_mode_enabled()) {
        m_backbuffer_size[0] = backbuffer_desc.Width * 2;
    } else {
        m_backbuffer_size[0] = backbuffer_desc.Width;
    }

    m_backbuffer_size[1] = backbuffer_desc.Height;

    m_backbuffer_batch = setup_sprite_batch_pso(real_backbuffer_desc.Format);
#if defined(UEVR_ENABLE_QUAD_VIEWS)
    if (vr->quad_attached() && uevr::quadview::desktop::prepare(device,real_backbuffer_desc.Format,
            m_quad_mirror_root,m_quad_mirror_pipeline)) {
        m_quad_mirror_format = real_backbuffer_desc.Format;
    }
#endif
    m_game_batch = setup_sprite_batch_pso(backbuffer_desc.Format);

    if (sdk::get_engine_version().is_validated_ue6() &&
        !uevr::ue60::slate_alpha::prepare(device, m_ue60_ui_alpha_root, m_ue60_ui_alpha_pso)) {
        SPDLOG_WARN_ONCE("[UE6][SlateUI] Could not set up destination-only alpha");
    }

    if (is_sw_zero_company_ue56_dx12_current_game() || (sdk::galactic_racer::current_game() && g_framework->is_dx12())) {
        DirectX::SpriteBatchPipelineStateDescription scene_conversion_pd{
            DirectX::RenderTargetState{DXGI_FORMAT_B8G8R8A8_UNORM, DXGI_FORMAT_UNKNOWN}};
        auto& scene_blend = scene_conversion_pd.blendDesc.RenderTarget[0];
        // Copy RGB while keeping the destination alpha at the opaque value
        // established by the per-frame clear. The engine's R10 target does not
        // guarantee meaningful alpha, but OpenXR must receive an opaque scene.
        scene_blend.BlendEnable = TRUE;
        scene_blend.LogicOpEnable = FALSE;
        scene_blend.SrcBlend = D3D12_BLEND_ONE;
        scene_blend.DestBlend = D3D12_BLEND_ZERO;
        scene_blend.BlendOp = D3D12_BLEND_OP_ADD;
        scene_blend.SrcBlendAlpha = D3D12_BLEND_ZERO;
        scene_blend.DestBlendAlpha = D3D12_BLEND_ONE;
        scene_blend.BlendOpAlpha = D3D12_BLEND_OP_ADD;
        scene_blend.RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;

        m_sw_zero_company_scene_conversion_batch = setup_sprite_batch_pso(
            DXGI_FORMAT_B8G8R8A8_UNORM,
            {},
            {},
            scene_conversion_pd);
    }

    // Custom blend state to flip the alpha in-place of the UI texture without an intermediate render target
    {
        DirectX::SpriteBatchPipelineStateDescription invert_alpha_in_place_pd{DirectX::RenderTargetState{backbuffer_desc.Format, DXGI_FORMAT_UNKNOWN}};

        auto& bd = invert_alpha_in_place_pd.blendDesc;
        auto& bdrt = bd.RenderTarget[0];
        bdrt.BlendEnable = TRUE;

        bdrt.SrcBlend = D3D12_BLEND_ONE;
        bdrt.DestBlend = D3D12_BLEND_ZERO;
        bdrt.BlendOp = D3D12_BLEND_OP_ADD;

        bdrt.SrcBlendAlpha = D3D12_BLEND_BLEND_FACTOR;
        bdrt.DestBlendAlpha = D3D12_BLEND_INV_BLEND_FACTOR;
        bdrt.BlendOpAlpha = D3D12_BLEND_OP_ADD;
        bdrt.RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;

        m_ui_batch_alpha_invert = setup_sprite_batch_pso(
            backbuffer_desc.Format, 
            alpha_luminance_sprite_ps_SpritePixelShader, 
            alpha_luminance_sprite_ps_SpriteVertexShader, 
            invert_alpha_in_place_pd
        );
    }

    spdlog::info("[VR] d3d12 textures have been setup");
    if (vr->get_runtime()->is_openvr() && m_dead_island_2_synced_eye_rebase_pending &&
        vr->is_using_strict_synchronized_afr() && backbuffer.Get() != real_backbuffer.Get()) {
        const auto desc = backbuffer->GetDesc();
        if (desc.Width == 2ull * vr->get_hmd_width() && desc.Height == vr->get_hmd_height()) {
            m_dead_island_2_synced_eye_rebase_pending = false;
            SPDLOG_INFO("[DeadIsland2][OpenVR][Synced] Rebuilt eye textures from the verified packed source");
        }
    }
    m_force_reset = false;

    return true;
}

void D3D12Component::OpenXR::initialize(XrSessionCreateInfo& session_info) {
    std::scoped_lock _{this->mtx};

	auto& hook = g_framework->get_d3d12_hook();

    auto device = hook->get_device();
    auto command_queue = hook->get_command_queue();

    this->binding.device = device;
    this->binding.queue = command_queue;

    spdlog::info("[VR] Searching for xrGetD3D12GraphicsRequirementsKHR...");
    PFN_xrGetD3D12GraphicsRequirementsKHR fn = nullptr;
    xrGetInstanceProcAddr(VR::get()->m_openxr->instance, "xrGetD3D12GraphicsRequirementsKHR", (PFN_xrVoidFunction*)(&fn));

    XrGraphicsRequirementsD3D12KHR gr{XR_TYPE_GRAPHICS_REQUIREMENTS_D3D12_KHR};
    gr.adapterLuid = device->GetAdapterLuid();
    gr.minFeatureLevel = D3D_FEATURE_LEVEL_11_0;

    spdlog::info("[VR] Calling xrGetD3D12GraphicsRequirementsKHR");
    fn(VR::get()->m_openxr->instance, VR::get()->m_openxr->system, &gr);

    session_info.next = &this->binding;
}

std::optional<std::string> D3D12Component::OpenXR::create_swapchains() {
    std::scoped_lock _{this->mtx};

    spdlog::info("[VR] Creating OpenXR swapchains for D3D12");

    this->destroy_swapchains();
    
    auto& hook = g_framework->get_d3d12_hook();
    auto device = hook->get_device();
    auto swapchain = hook->get_swap_chain();

    ComPtr<ID3D12Resource> backbuffer{};

    auto vr = VR::get();
    bool has_actual_vr_backbuffer = false;

    if (vr != nullptr) {
        backbuffer = acquire_scene_target_resource(vr.get(), "D3D12Component::OpenXR::create_swapchains");
        has_actual_vr_backbuffer = backbuffer != nullptr;
    }
    
    // Get the existing backbuffer
    // so we can get the format and stuff.
    if (backbuffer == nullptr && FAILED(swapchain->GetBuffer(swapchain->GetCurrentBackBufferIndex(), IID_PPV_ARGS(&backbuffer)))) {
        spdlog::error("[VR] Failed to get back buffer.");
        return "Failed to get back buffer.";
    }

    D3D12_HEAP_PROPERTIES heap_props{};
    heap_props.Type = D3D12_HEAP_TYPE_DEFAULT;
    heap_props.CPUPageProperty = D3D12_CPU_PAGE_PROPERTY_UNKNOWN;
    heap_props.MemoryPoolPreference = D3D12_MEMORY_POOL_UNKNOWN;

    auto backbuffer_desc = backbuffer->GetDesc();
    auto& openxr = vr->m_openxr;

    this->contexts.clear();

    auto create_swapchain = [&](uint32_t i, const XrSwapchainCreateInfo& swapchain_create_info, const D3D12_RESOURCE_DESC& desc) -> std::optional<std::string> {
        // Create the swapchain.
        runtimes::OpenXR::Swapchain swapchain{};
        swapchain.width = swapchain_create_info.width;
        swapchain.height = swapchain_create_info.height;

        if (xrCreateSwapchain(openxr->session, &swapchain_create_info, &swapchain.handle) != XR_SUCCESS) {
            spdlog::error("[VR] D3D12: Failed to create swapchain.");
            return "Failed to create swapchain.";
        }

        vr->m_openxr->swapchains[i] = swapchain;

        uint32_t image_count{};
        auto result = xrEnumerateSwapchainImages(swapchain.handle, 0, &image_count, nullptr);

        if (result != XR_SUCCESS) {
            spdlog::error("[VR] Failed to enumerate swapchain images.");
            return "Failed to enumerate swapchain images.";
        }

        SPDLOG_INFO("[VR] Runtime wants {} images for swapchain {}", image_count, i);

        auto& ctx = this->contexts[i];

        ctx.textures.clear();
        ctx.textures.resize(image_count);
#if defined(UEVR_ENABLE_QUAD_VIEWS)
        if (i == uint32_t(runtimes::OpenXR::SwapchainIndex::DOUBLE_WIDE) && VR::get()->m_openxr->quad) {
            ctx.quad = std::make_unique<SwapchainContext::QuadImages>();
            ctx.quad->retained.resize(image_count);
        }
#endif
        ctx.texture_contexts.clear();
        ctx.texture_contexts.resize(image_count);

        for (uint32_t j = 0; j < image_count; ++j) {
            ctx.textures[j] = {XR_TYPE_SWAPCHAIN_IMAGE_D3D12_KHR};
            ctx.texture_contexts[j] = std::make_unique<d3d12::TextureContext>();
            ctx.texture_contexts[j]->commands.setup((std::wstring{L"OpenXR commands "} + std::to_wstring(i) + L" " + std::to_wstring(j)).c_str());
        }

        result = xrEnumerateSwapchainImages(swapchain.handle, image_count, &image_count, (XrSwapchainImageBaseHeader*)&ctx.textures[0]);
        
        if (result != XR_SUCCESS) {
            spdlog::error("[VR] Failed to enumerate swapchain images after texture creation.");
            return "Failed to enumerate swapchain images after texture creation.";
        }

        for (uint32_t j = 0; j < image_count; ++j) {
            ctx.textures[j].texture->AddRef();
            const auto ref_count = ctx.textures[j].texture->Release();

            spdlog::info("[VR] AFTER Swapchain texture {} {} ref count: {}", i, j, ref_count);
        }

        if (swapchain_create_info.createFlags & XR_SWAPCHAIN_CREATE_STATIC_IMAGE_BIT) {
            for (uint32_t j = 0; j < image_count; ++j) {
                XrSwapchainImageAcquireInfo acquire_info{XR_TYPE_SWAPCHAIN_IMAGE_ACQUIRE_INFO};
                XrSwapchainImageWaitInfo wait_info{XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO};
                wait_info.timeout = XR_INFINITE_DURATION;
                XrSwapchainImageReleaseInfo release_info{XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO};

                uint32_t index{};
                UEVR_TRACY_CALL("D3D12/xrAcquireSwapchainImage", xrAcquireSwapchainImage(swapchain.handle, &acquire_info, &index));
                UEVR_TRACY_CALL("D3D12/xrWaitSwapchainImage", xrWaitSwapchainImage(swapchain.handle, &wait_info));

                auto& texture_ctx = ctx.texture_contexts[index];
                texture_ctx->texture = ctx.textures[index].texture;

                // Depth stencil textures don't need an RTV.
                if ((desc.Flags & D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL) == 0) {
                    if (ctx.texture_contexts[index]->create_rtv(device, (DXGI_FORMAT)swapchain_create_info.format)) {
                        const float clear_color[4] = {0.0f, 0.0f, 0.0f, 0.0f};
                        texture_ctx->commands.clear_rtv(ctx.textures[index].texture, texture_ctx->get_rtv(), clear_color, D3D12_RESOURCE_STATE_RENDER_TARGET);
                        texture_ctx->commands.execute();
                        if (!texture_ctx->commands.wait(INFINITE)) {
                            UEVR_TRACY_CALL("D3D12/xrReleaseSwapchainImage", xrReleaseSwapchainImage(swapchain.handle, &release_info));
                            return "Failed to retire static swapchain image clear.";
                        }
                    } else {
                        spdlog::error("[VR] Failed to create RTV for swapchain image {}.", index);
                    }
                }

                texture_ctx->texture.Reset();
                texture_ctx->rtv_heap.reset();

                UEVR_TRACY_CALL("D3D12/xrReleaseSwapchainImage", xrReleaseSwapchainImage(swapchain.handle, &release_info));
            }
        }

        return std::nullopt;
    };

    const auto double_wide_multiple = vr->is_using_afr() ? 1 : 2;

    XrSwapchainCreateInfo standard_swapchain_create_info{XR_TYPE_SWAPCHAIN_CREATE_INFO};
    standard_swapchain_create_info.arraySize = 1;
    standard_swapchain_create_info.format = DXGI_FORMAT_B8G8R8A8_UNORM_SRGB;
    standard_swapchain_create_info.width = vr->get_hmd_width() * double_wide_multiple;
    standard_swapchain_create_info.height = vr->get_hmd_height();
    standard_swapchain_create_info.mipCount = 1;
    standard_swapchain_create_info.faceCount = 1;
    standard_swapchain_create_info.sampleCount = backbuffer_desc.SampleDesc.Count;
    standard_swapchain_create_info.usageFlags = XR_SWAPCHAIN_USAGE_SAMPLED_BIT | XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT | XR_SWAPCHAIN_USAGE_TRANSFER_DST_BIT;

    auto hmd_desc = backbuffer_desc;
    hmd_desc.Width = vr->get_hmd_width() * double_wide_multiple;
    hmd_desc.Height = vr->get_hmd_height();
    hmd_desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM_SRGB;

    hmd_desc.Flags |= D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
    hmd_desc.Flags &= ~D3D12_RESOURCE_FLAG_DENY_SHADER_RESOURCE;

    // Above is outdated, we will just use a double wide texture
    if (!vr->is_using_afr()) {
        spdlog::info("[VR] Creating double wide swapchain for eyes");
        spdlog::info("[VR] Width: {}", vr->get_hmd_width() * 2);
        spdlog::info("[VR] Height: {}", vr->get_hmd_height());

        if (auto err = create_swapchain((uint32_t)runtimes::OpenXR::SwapchainIndex::DOUBLE_WIDE, standard_swapchain_create_info, hmd_desc)) {
            return err;
        }

        ensure_native_array(true);
    } else {
        spdlog::info("[VR] Creating AFR swapchain for eyes");
        spdlog::info("[VR] Width: {}", vr->get_hmd_width());
        spdlog::info("[VR] Height: {}", vr->get_hmd_height());

        spdlog::info("[VR] Creating AFR left eye swapchain");
        if (auto err = create_swapchain((uint32_t)runtimes::OpenXR::SwapchainIndex::AFR_LEFT_EYE, standard_swapchain_create_info, hmd_desc)) {
            return err;
        }

        spdlog::info("[VR] Creating AFR right eye swapchain");
        if (auto err = create_swapchain((uint32_t)runtimes::OpenXR::SwapchainIndex::AFR_RIGHT_EYE, standard_swapchain_create_info, hmd_desc)) {
            return err;
        }
    }

    auto virtual_desktop_dummy_desc = backbuffer_desc;
    auto virtual_desktop_dummy_swapchain_create_info = standard_swapchain_create_info;

    virtual_desktop_dummy_desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM_SRGB;
    virtual_desktop_dummy_desc.Width = 4;
    virtual_desktop_dummy_desc.Height = 4;
    virtual_desktop_dummy_swapchain_create_info.width = 4;
    virtual_desktop_dummy_swapchain_create_info.height = 4;
    virtual_desktop_dummy_swapchain_create_info.createFlags = XR_SWAPCHAIN_CREATE_STATIC_IMAGE_BIT; // so we dont need to acquire/release/wait

    // The virtual desktop dummy texture
    if (auto err = create_swapchain((uint32_t)runtimes::OpenXR::SwapchainIndex::DUMMY_VIRTUAL_DESKTOP, virtual_desktop_dummy_swapchain_create_info, virtual_desktop_dummy_desc)) {
        return err;
    }

    const auto [ui_width, ui_height] = get_ui_extent();
    spdlog::info("[VR] OpenXR UI extent: {}x{}", ui_width, ui_height);

    auto desktop_rt_swapchain_create_info = standard_swapchain_create_info;
    desktop_rt_swapchain_create_info.format = DXGI_FORMAT_B8G8R8A8_UNORM_SRGB;
    desktop_rt_swapchain_create_info.width = ui_width;
    desktop_rt_swapchain_create_info.height = ui_height;

    auto desktop_rt_desc = backbuffer_desc;
    desktop_rt_desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM_SRGB;
    desktop_rt_desc.Width = ui_width;
    desktop_rt_desc.Height = ui_height;

    desktop_rt_desc.Flags |= D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
    desktop_rt_desc.Flags &= ~D3D12_RESOURCE_FLAG_DENY_SHADER_RESOURCE;

    // The UI texture
    if (auto err = create_swapchain((uint32_t)runtimes::OpenXR::SwapchainIndex::UI, desktop_rt_swapchain_create_info, desktop_rt_desc)) {
        return err;
    }

    if (auto err = create_swapchain((uint32_t)runtimes::OpenXR::SwapchainIndex::UI_RIGHT, desktop_rt_swapchain_create_info, desktop_rt_desc)) {
        return err;
    }

    if (auto err = create_swapchain((uint32_t)runtimes::OpenXR::SwapchainIndex::FRAMEWORK_UI, desktop_rt_swapchain_create_info, desktop_rt_desc)) {
        return err;
    }

    // Snapshot the mode once so a frontend/profile transition cannot enter the
    // block as Native and create AFR depth swapchains at the end of setup.
    const bool create_afr_depth = vr->is_using_afr();
    const bool skip_dead_island_2_afr_depth =
        create_afr_depth && is_dead_island_2_ue425_current_game();

    // Depth textures
    if (vr->get_openxr_runtime()->is_depth_allowed()) {
        // Even when using AFR, the depth tex is always the size of a double wide.
        // That's kind of unfortunate in terms of how many copies we have to do but whatever.
        auto depth_swapchain_create_info = standard_swapchain_create_info;
        depth_swapchain_create_info.format = DXGI_FORMAT_D32_FLOAT_S8X24_UINT;
        depth_swapchain_create_info.createFlags = 0;
        depth_swapchain_create_info.usageFlags = XR_SWAPCHAIN_USAGE_SAMPLED_BIT | XR_SWAPCHAIN_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | XR_SWAPCHAIN_USAGE_MUTABLE_FORMAT_BIT;
        depth_swapchain_create_info.width = vr->get_hmd_width() * 2;
        depth_swapchain_create_info.height = vr->get_hmd_height();

        auto depth_desc = backbuffer_desc;
        depth_desc.Format = DXGI_FORMAT_R32G8X24_TYPELESS;
        //depth_desc.BindFlags = D3D11_BIND_DEPTH_STENCIL | D3D11_BIND_SHADER_RESOURCE;
        depth_desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL;
        depth_desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
        depth_desc.DepthOrArraySize = 1;

        depth_desc.Flags &= ~D3D12_RESOURCE_FLAG_DENY_SHADER_RESOURCE;

        depth_desc.Width = vr->get_hmd_width() * 2;
        depth_desc.Height = vr->get_hmd_height();

        auto& rt_pool = vr->get_render_target_pool_hook();
        auto depth_tex = rt_pool->get_texture<ID3D12Resource>(L"SceneDepthZ");
        const auto use_stable_depth =
            is_depth_target_stability_guard_active(vr.get()) && this->has_stable_depth_desc;

        if (use_stable_depth) {
            this->made_depth_with_null_defaults = false;
            depth_desc = this->stable_depth_desc;

            SPDLOG_INFO(
                "[OPENXR_DEPTH_STABILITY] Reusing accepted depth swapchain descriptor {}x{} format={}",
                depth_desc.Width,
                depth_desc.Height,
                (uint32_t)depth_desc.Format);
        } else if (!is_depth_target_stability_guard_active(vr.get()) && depth_tex != nullptr) {
            this->made_depth_with_null_defaults = false;
            depth_desc = depth_tex->GetDesc();
        } else {
            this->made_depth_with_null_defaults = true;
            if (is_depth_target_stability_guard_active(vr.get())) {
                SPDLOG_INFO("[OPENXR_DEPTH_STABILITY] No accepted depth descriptor yet; using temporary defaults");
            } else {
                spdlog::error("[VR] Depth texture is null! Using default values");
            }
            depth_desc.Width = vr->get_hmd_width() * 2;
            depth_desc.Height = vr->get_hmd_height();
        }

        const bool defer_bodycam_afr_depth =
            create_afr_depth &&
            is_bodycam_ue554_dx12_current_game() &&
            this->made_depth_with_null_defaults;

        if (!this->made_depth_with_null_defaults) {

            if (depth_desc.Format == DXGI_FORMAT_R24G8_TYPELESS) {
                depth_swapchain_create_info.format = DXGI_FORMAT_D24_UNORM_S8_UINT;
            }

            spdlog::info("[VR] Depth texture size: {}x{}", depth_desc.Width, depth_desc.Height);
            spdlog::info("[VR] Depth texture format: {}", (uint32_t)depth_desc.Format);
            spdlog::info("[VR] Depth texture flags: {}", (uint32_t)depth_desc.Flags);

            if (depth_desc.Width > hmd_desc.Width || depth_desc.Height > hmd_desc.Height) {
                spdlog::info("[VR] Depth texture is larger than the HMD");
                //depth_desc.Width = hmd_desc.Width;
                //depth_desc.Height = hmd_desc.Height;
            }

            depth_desc.Flags |= D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL;
            depth_desc.Flags &= ~D3D12_RESOURCE_FLAG_DENY_SHADER_RESOURCE;

            depth_swapchain_create_info.width = depth_desc.Width;
            depth_swapchain_create_info.height = depth_desc.Height;
        }

        if (!create_afr_depth) {
            spdlog::info("[VR] Creating double wide depth swapchain");
            if (auto err = create_swapchain((uint32_t)runtimes::OpenXR::SwapchainIndex::DEPTH, depth_swapchain_create_info, depth_desc)) {
                return err;
            }
        } else if (!skip_dead_island_2_afr_depth && !defer_bodycam_afr_depth) {
            spdlog::info("[VR] Creating AFR depth swapchain");
            spdlog::info("[VR] Creating AFR left eye depth swapchain");
            if (auto err = create_swapchain((uint32_t)runtimes::OpenXR::SwapchainIndex::AFR_DEPTH_LEFT_EYE, depth_swapchain_create_info, depth_desc)) {
                return err;
            }

            spdlog::info("[VR] Creating AFR right eye depth swapchain");
            if (auto err = create_swapchain((uint32_t)runtimes::OpenXR::SwapchainIndex::AFR_DEPTH_RIGHT_EYE, depth_swapchain_create_info, depth_desc)) {
                return err;
            }
        } else if (skip_dead_island_2_afr_depth) {
            SPDLOG_INFO_ONCE("[DeadIsland2][UE4.25][OpenXR] Skipping invalid AFR depth swapchain creation");
        } else {
            SPDLOG_INFO(
                "[Bodycam][UE5.5.4][OpenXR] Deferring AFR depth swapchains until SceneDepthZ has a validated live descriptor");
        }
    }

    this->last_resolution = {vr->get_hmd_width(), vr->get_hmd_height()};

    return std::nullopt;
}

const char* D3D12Component::OpenXR::native_array_status() const {
    switch (m_native_array_status.load(std::memory_order_acquire)) {
    case NativeArrayStatus::ready: return "ready: two-slice swapchain allocated";
    case NativeArrayStatus::waiting: return "waiting: session/extent or main swapchain not ready";
    case NativeArrayStatus::failed: return "fell back: array allocation failed; bounded retry pending";
    case NativeArrayStatus::exhausted: return "fell back: array allocation retry limit; toggle off/on to retry";
    case NativeArrayStatus::gpu_unproven: return "fell back: array GPU submission unproven; reinject before retrying";
    default: return "waiting: array swapchain not allocated";
    }
}

void D3D12Component::OpenXR::ensure_native_array(bool during_setup) {
    const auto vr = VR::get();
    if (!vr || !vr->m_openxr || !vr->get_runtime()->is_openxr()) { return; }
    auto& runtime = *vr->m_openxr;
    const bool requested = vr->is_native_stereo_fix_texture_array_submit_enabled();
    const auto was_requested = m_native_array_requested.exchange(requested, std::memory_order_acq_rel);
    if (requested != was_requested) { m_native_array_generation.fetch_add(1, std::memory_order_acq_rel); }
    auto key = uevr::native_array::Key{reinterpret_cast<uintptr_t>(runtime.session), vr->get_hmd_width(), vr->get_hmd_height()};
    if (requested && native_array_ready(runtime.session, key.width, key.height)) { return; }
    if (!requested && !was_requested && !m_native_array_acquired.load(std::memory_order_acquire) &&
        !m_native_array_references_pending.load(std::memory_order_acquire)) { return; }
    std::scoped_lock lock{mtx};
    key = {reinterpret_cast<uintptr_t>(runtime.session), vr->get_hmd_width(), vr->get_hmd_height()};
    // Config initialization and the first present may both reach this path.
    // A successful allocation by the other caller is not a stale allocation.
    if (requested && native_array_ready(runtime.session, key.width, key.height)) { return; }
    constexpr auto index = static_cast<uint32_t>(runtimes::OpenXR::SwapchainIndex::NATIVE_STEREO_ARRAY);
    const auto now = static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count());
    if (!requested) {
        m_native_array_retry.attempt(false, key, false, now);
        m_native_array_copy_ok.store(false, std::memory_order_release);
        const auto it = contexts.find(index);
        if (it != contexts.end() && it->second.num_textures_acquired > 0) { release_acquired(index); }
        retire_native_array_sources();
        return;
    }
    if (m_native_array_gpu_fault) { m_native_array_status.store(NativeArrayStatus::gpu_unproven); return; }
    if (!key.valid() || (!during_setup && !runtime.can_run_frame_loop())) { return; }
    const auto main = contexts.find(static_cast<uint32_t>(runtimes::OpenXR::SwapchainIndex::DOUBLE_WIDE));
    if (main == contexts.end() || main->second.textures.empty() || !main->second.textures[0].texture) {
        m_native_array_status.store(NativeArrayStatus::waiting); return;
    }
    const auto base = main->second.textures[0].texture->GetDesc();
    // Never replace a live allocation here. Normal extent/session rebuilds own
    // its GPU retirement; hot enable only adds a previously missing swapchain.
    if (base.Width != uint64_t(key.width) * 2 || base.Height != key.height ||
        base.SampleDesc.Count != 1 || base.SampleDesc.Quality != 0 || contexts.contains(index) || runtime.swapchains.contains(index)) {
        m_native_array_session.store(XR_NULL_HANDLE, std::memory_order_release);
        m_native_array_status.store(NativeArrayStatus::waiting); return;
    }
    if (!m_native_array_retry.attempt(true, key, false, now)) { return; }
    m_native_array_status.store(m_native_array_retry.exhausted() ? NativeArrayStatus::exhausted : NativeArrayStatus::failed);
    auto* device = g_framework->get_d3d12_hook()->get_device();
    if (!device || binding.device != device) { return; }
    ComPtr<IUnknown> device_identity;
    if (FAILED(device->QueryInterface(IID_PPV_ARGS(&device_identity)))) { return; }
    XrSwapchainCreateInfo info{XR_TYPE_SWAPCHAIN_CREATE_INFO};
    info.arraySize = 2; info.format = DXGI_FORMAT_B8G8R8A8_UNORM_SRGB;
    info.width = key.width; info.height = key.height; info.mipCount = info.faceCount = info.sampleCount = 1;
    info.usageFlags = XR_SWAPCHAIN_USAGE_SAMPLED_BIT | XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT | XR_SWAPCHAIN_USAGE_TRANSFER_DST_BIT;
    XrSwapchain handle{XR_NULL_HANDLE};
    const auto created = xrCreateSwapchain(runtime.session, &info, &handle);
    if (XR_FAILED(created) || handle == XR_NULL_HANDLE) {
        SPDLOG_WARN("[OpenXR][native] Texture-array allocation failed ({}); keeping double-wide submit", runtime.get_result_string(created));
        return;
    }
    bool published = false, context_inserted = false;
    utility::ScopeGuard cleanup{[&] {
        if (!published) {
            if (context_inserted) { contexts.erase(index); }
            xrDestroySwapchain(handle);
        }
    }};
    try {
        uint32_t count{};
        auto result = xrEnumerateSwapchainImages(handle, 0, &count, nullptr);
        if (XR_FAILED(result) || count == 0 || count > 64) {
            SPDLOG_WARN("[OpenXR][native] Invalid array image enumeration: {} count={}", runtime.get_result_string(result), count);
            return;
        }
        SwapchainContext candidate;
        candidate.textures.resize(count, {XR_TYPE_SWAPCHAIN_IMAGE_D3D12_KHR});
        candidate.native_array_sources.resize(count);
        uint32_t actual{};
        result = xrEnumerateSwapchainImages(handle, count, &actual, reinterpret_cast<XrSwapchainImageBaseHeader*>(candidate.textures.data()));
        if (XR_FAILED(result) || actual != count) { return; }
        candidate.texture_contexts.reserve(count);
        for (const auto& image : candidate.textures) {
            ComPtr<ID3D12Device> owner;
            ComPtr<IUnknown> owner_identity;
            if (!image.texture || FAILED(image.texture->GetDevice(IID_PPV_ARGS(&owner))) ||
                FAILED(owner.As(&owner_identity)) || owner_identity.Get() != device_identity.Get() ||
                !uevr::native_array::array_destination(image.texture->GetDesc(), key.width, key.height) ||
                uevr::native_array::format_family(image.texture->GetDesc().Format) !=
                    uevr::native_array::format_family(static_cast<DXGI_FORMAT>(info.format))) {
                SPDLOG_WARN("[OpenXR][native] Array image has an incompatible device/extent/format; keeping double-wide submit");
                return;
            }
            auto context = std::make_unique<d3d12::TextureContext>();
            if (!context->commands.setup(L"OpenXR native array copy") || !context->commands.ready()) { return; }
            context->texture = image.texture;
            candidate.texture_contexts.push_back(std::move(context));
        }
        std::scoped_lock map_lock{runtime.swapchain_mtx};
        if (runtime.session != reinterpret_cast<XrSession>(key.session)) { return; }
        if (!contexts.emplace(index, std::move(candidate)).second) { return; }
        context_inserted = true;
        runtimes::OpenXR::Swapchain swapchain{};
        swapchain.handle = handle; swapchain.width = key.width; swapchain.height = key.height;
        if (!runtime.swapchains.emplace(index, swapchain).second) { return; }
        published = true;
        m_native_array_width.store(key.width, std::memory_order_relaxed);
        m_native_array_height.store(key.height, std::memory_order_relaxed);
        m_native_array_session.store(runtime.session, std::memory_order_release);
        m_native_array_retry.succeeded();
        m_native_array_status.store(NativeArrayStatus::ready, std::memory_order_release);
        SPDLOG_INFO("[OpenXR][native] Created opt-in texture-array swapchain {}x{} layers=2 images={} without rebuilding other swapchains",
            key.width, key.height, count);
    } catch (...) {
        SPDLOG_WARN("[OpenXR][native] Array initialization failed; keeping double-wide submit");
    }
}

bool D3D12Component::OpenXR::ensure_dispatch_movie(uint32_t width, uint32_t height, uint64_t epoch) {
    std::scoped_lock lock{mtx};
    auto& runtime=*VR::get()->m_openxr;
    std::scoped_lock swapchain_lock{runtime.swapchain_mtx};
    constexpr auto index=static_cast<uint32_t>(runtimes::OpenXR::SwapchainIndex::DISPATCH_MOVIE);
    const auto old=runtime.swapchains.find(index);
    const auto context=contexts.find(index);
    if (!epoch || dispatch_movie_failed_epoch == epoch || !uevr::dispatch_movie::extent(width,height)) { return false; }
    if (context != contexts.end() && (context->second.dispatch_movie_gpu_fault || context->second.movie_access.failed)) { return false; }
    if (old != runtime.swapchains.end() && context != contexts.end() &&
        old->second.width == width && old->second.height == height && !context->second.textures.empty()) { return true; }
    if (!retire_dispatch_movie(false)) { return false; }
    if (context != contexts.end()) {
        for (const auto& texture:context->second.texture_contexts) {
            if (texture && !texture->commands.references_retired()) { return false; }
        }
    }
    auto created=uevr::dispatch_movie::create_images<XrSwapchainImageD3D12KHR>(runtime.session,width,height,
        XR_TYPE_SWAPCHAIN_IMAGE_D3D12_KHR,DXGI_FORMAT_B8G8R8A8_UNORM_SRGB);
    SwapchainContext replacement;
    if (created) {
        replacement.textures=std::move(created->images);
        for (size_t i=0;i<replacement.textures.size();++i) {
            auto texture=std::make_unique<d3d12::TextureContext>();
            texture->texture=replacement.textures[i].texture;
            if (!texture->commands.setup(L"Dispatch movie copy")) { created.reset(); break; }
            replacement.texture_contexts.push_back(std::move(texture));
        }
    }
    if (!created || (old != runtime.swapchains.end() && XR_FAILED(xrDestroySwapchain(old->second.handle)))) {
        dispatch_movie_failed_epoch=epoch;
        SPDLOG_WARN("[Dispatch][Movie][D3D12] Could not create/retire movie swapchain; keeping the original presentation");
        return false;
    }
    contexts[index]=std::move(replacement);
    contexts[index].mono_sources.resize(contexts[index].textures.size());
    runtime.swapchains[index]={std::exchange(created->handle,XR_NULL_HANDLE),static_cast<int32_t>(width),static_cast<int32_t>(height)};
    SPDLOG_INFO("[Dispatch][Movie][D3D12] Independent opaque movie swapchain {}x{}",width,height);
    return true;
}

bool D3D12Component::OpenXR::retire_dispatch_movie(bool drain) {
    std::scoped_lock lock{mtx};
    constexpr auto index=static_cast<uint32_t>(runtimes::OpenXR::SwapchainIndex::DISPATCH_MOVIE);
    const auto found=contexts.find(index);
    if (found == contexts.end()) { return true; }
    auto& ctx=found->second;
    if (ctx.dispatch_movie_gpu_fault) { return false; }
    const auto retired=[&] {
        return std::all_of(ctx.texture_contexts.begin(),ctx.texture_contexts.end(),[](const auto& texture) {
            return texture && texture->commands.references_retired();
        });
    };
    if (drain && !retired()) {
        for (auto& texture:ctx.texture_contexts) {
            if (!texture) { continue; }
            auto& commands=texture->commands;
            if (!commands.references_retired() && commands.ready() && commands.waiting_for_fence && commands.fence &&
                commands.fence->GetCompletedValue() != UINT64_MAX) { commands.wait(2000); }
        }
    }
    auto& runtime=*VR::get()->m_openxr;
    const auto chain=runtime.swapchains.find(index);
    const bool safe=retired() && chain != runtime.swapchains.end() && ctx.movie_access.retire(chain->second.handle,retired);
    if (!safe && drain) { ctx.dispatch_movie_gpu_fault=true; }
    return safe;
}

#if defined(UEVR_ENABLE_QUAD_VIEWS)
bool D3D12Component::OpenXR::copy_quad_scene(ID3D12Resource* source, D3D12_RESOURCE_STATES state,
    const uevr::quadview::StableSceneCopy* snapshot) {
    namespace qv = uevr::quadview;
    auto& vr = VR::get();
    auto& runtime = *vr->m_openxr;
    auto& hook = g_framework->get_d3d12_hook();
    const auto& stereo = vr->get_fake_stereo_hook();
    if (!runtime.quad_active() || !runtime.frame_began || !runtime.frame_state.shouldRender ||
        !source || !stereo || !hook || !binding.device || !binding.queue ||
        hook->get_device() != binding.device || hook->get_command_queue() != binding.queue ||
        !quad_source_state(state)) { return false; }
    auto& trial = *runtime.quad;
    if (trial.suspended.load()) { return false; }
    uint32_t frame{};
    XrTime predicted{};
    std::optional<qv::Sample> confirmation;
    {
        std::scoped_lock lock{runtime.sync_assignment_mtx};
        if (!runtime.has_render_frame_count) { return false; }
        frame = runtime.internal_render_frame_count;
        const auto& pipeline = runtime.pipeline_states[frame % runtime.pipeline_states.size()];
        if (pipeline.frame_count != frame || !pipeline.frame_state.shouldRender) { return false; }
        const auto epoch = trial.lifecycle.epoch();
        const auto route = pipeline.quad_pose.route(epoch, frame, runtime.frame_state);
        if (route == qv::PoseStamp::Route::reject) {
            SPDLOG_INFO_EVERY_N_SEC(1,"[QuadViews] Outside prediction window: frame={} stamp={} age={} period={}",
                frame, pipeline.quad_pose.frame, runtime.frame_state.predictedDisplayTime - pipeline.quad_pose.time,
                runtime.frame_state.predictedDisplayPeriod);
            return false;
        }
        if (route == qv::PoseStamp::Route::locate_again) {
            // Match both reference spaces before acquiring an image. Do not
            // disturb the application's pose buffers or the render ticket.
            XrViewState relative{}, stage{};
            if (!qv::locate(qv::loader(), runtime.session, runtime.view_space, runtime.stage_space,
                runtime.frame_state.predictedDisplayTime, confirmation.emplace(), relative, stage)) { return false; }
            confirmation->epoch = epoch;
            confirmation->frame = frame;
        }
        predicted = pipeline.quad_pose.time;
    }
    auto* targets = stereo->get_render_target_manager();
    if (!targets) { return false; }
    const auto src = source->GetDesc();
    if (src.Width > 16384 || src.Height > 16384 || src.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D ||
        src.DepthOrArraySize != 1 || src.SampleDesc.Count != 1 || src.MipLevels != 1) { return false; }
    qv::Target target{reinterpret_cast<uintptr_t>(targets->verified_quad_viewport()), reinterpret_cast<uintptr_t>(source),
        targets->get_scene_capture_generation(), uint32_t(src.Width), src.Height};
    if (snapshot) {
        target = snapshot->origin(target, reinterpret_cast<uintptr_t>(binding.queue));
        if (!target.eligible()) { return false; }
    }
    std::scoped_lock lock{mtx};
    constexpr auto index = uint32_t(runtimes::OpenXR::SwapchainIndex::DOUBLE_WIDE);
    auto it = contexts.find(index);
    const auto chain = runtime.swapchains.find(index);
    if (it == contexts.end() || chain == runtime.swapchains.end() || !it->second.quad) { return false; }
    const auto handle = chain->second.handle;
    auto& ctx = it->second;
    auto& images = *ctx.quad;
    images.used = true;
    auto& image = images.access;
    if (!handle || images.fault) { return false; }
    const auto fault = [&] {
        images.fault = true;
        trial.suspended.store(true);
        vr->quad_status("Trial stopped: XR image or GPU ownership not proven");
        return false;
    };
    const auto epoch = trial.lifecycle.epoch();
    const char* reason = "unverified";
    const auto scene = trial.journal.claim(epoch, frame, target, predicted, &reason,
        confirmation ? &*confirmation : nullptr, snapshot);
    if (!scene) {
        SPDLOG_INFO_EVERY_N_SEC(1,"[QuadViews] No verified render echo frame={} ({})", frame, reason);
        return false;
    }
    if (!image.acquire(handle)) {
        SPDLOG_INFO_EVERY_N_SEC(1,"[QuadViews] No image available");
        return image.failed ? fault() : false;
    }
    if (image.index >= ctx.texture_contexts.size() || image.index >= ctx.textures.size() ||
        image.index >= images.retained.size() || !ctx.texture_contexts[image.index]) { return fault(); }
    auto& commands = ctx.texture_contexts[image.index]->commands;
    if (!commands.references_retired()) {
        SPDLOG_INFO_EVERY_N_SEC(1,"[QuadViews] Waiting for allocator retirement");
        return false;
    }
    if (!commands.try_wait() || !commands.ready() || commands.has_commands) { return fault(); }
    auto* dst = ctx.textures[image.index].texture;
    if (!dst || dst == source) { return fault(); }
    const auto desc = dst->GetDesc();
    const auto bgra = [](DXGI_FORMAT f) {
        return f == DXGI_FORMAT_B8G8R8A8_UNORM || f == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB ||
               f == DXGI_FORMAT_B8G8R8A8_TYPELESS;
    };
    ComPtr<ID3D12Device> src_device, dst_device;
    if (!bgra(src.Format) || !bgra(desc.Format) || src.Width != desc.Width || src.Height != desc.Height ||
        desc.Dimension != src.Dimension || desc.MipLevels != 1 || desc.DepthOrArraySize != 1 ||
        desc.SampleDesc.Count != 1 || src.SampleDesc.Quality != desc.SampleDesc.Quality ||
        FAILED(source->GetDevice(IID_PPV_ARGS(&src_device))) || FAILED(dst->GetDevice(IID_PPV_ARGS(&dst_device))) ||
        src_device.Get() != binding.device || dst_device.Get() != binding.device) {
        if (!image.release(handle)) { return fault(); }
        return false;
    }
    const auto token = trial.journal.bind(*scene, handle, image.index);
    if (!token || epoch != trial.lifecycle.epoch() || target.generation != targets->get_scene_capture_generation()) {
        if (!image.release(handle)) { return fault(); }
        return false;
    }
    // Hold the source until THIS image's allocator retires, including during resize.
    images.retained[image.index] = source;
    commands.copy(source, dst, state, D3D12_RESOURCE_STATE_RENDER_TARGET);
    const bool recorded = commands.has_commands;
    const auto before = commands.fence_value;
    commands.execute(binding.queue);
    const bool ordered = uevr::native_array::copy_enqueued(recorded, commands.ready(),
        commands.waiting_for_fence, before, commands.fence_value) &&
        binding.device == hook->get_device() && binding.queue == hook->get_command_queue();
    if (!ordered || !image.release(handle)) { return fault(); }
    ctx.ever_acquired = true;
    const qv::Receipt proof{*token, uint32_t(desc.Width), desc.Height, trial.active(),
        runtime.frame_state.shouldRender == XR_TRUE, scene->observed.mask == 15,
        !scene->observed.bad, !vr->quad_blocker(), target.generation == targets->get_scene_capture_generation(),
        recorded, ordered, images.retained[image.index].Get() == source, !image.acquired};
    return trial.journal.release(proof, handle, image.index);
}
#endif

bool D3D12Component::OpenXR::copy_dispatch_movie(const uevr::dispatch_movie::Frame& frame
#if defined(UEVR_ENABLE_QUAD_VIEWS)
    , D3D12Component* mirror, uint64_t revision
#endif
) {
    ZoneScopedN("D3D12/OpenXR movie copy");
    std::scoped_lock lock{mtx};
    auto& runtime=*VR::get()->m_openxr;
    constexpr auto index=static_cast<uint32_t>(runtimes::OpenXR::SwapchainIndex::DISPATCH_MOVIE);
    auto context=contexts.find(index);
    const auto chain=runtime.swapchains.find(index);
    auto& hook=g_framework->get_d3d12_hook();
    if (context == contexts.end() || chain == runtime.swapchains.end() || !runtime.frame_began ||
        runtime.frame_state.shouldRender != XR_TRUE || !frame.texture12 || !uevr::dispatch_movie::current(frame) ||
        binding.device != hook->get_device() || binding.queue != hook->get_command_queue()) { return false; }
    auto& ctx=context->second;
    auto& image=ctx.movie_access;
    if (ctx.dispatch_movie_gpu_fault) { return false; }
    if (image.release_pending) { retire_dispatch_movie(false); return false; }
    if (!image.acquire(chain->second.handle)) {
        if (image.failed) { SPDLOG_WARN("[Dispatch][Movie][D3D12] Image acquisition failed: {}",int32_t(image.error)); }
        return false;
    }
    if (image.index >= ctx.texture_contexts.size() || image.index >= ctx.mono_sources.size() ||
        image.index >= ctx.textures.size() || !ctx.texture_contexts[image.index]) { image.failed=true; return false; }
    auto& commands=ctx.texture_contexts[image.index]->commands;
    if (!commands.references_retired() || !commands.try_wait()) { return false; }
    if (!commands.ready()) { ctx.dispatch_movie_gpu_fault=true; return false; }
    // Recheck the engine state after the successful nonblocking XR wait.
    const auto state=uevr::dispatch_movie::source_state(frame,binding.device,binding.queue,hook->get_swap_chain());
    if (!state) { image.retire(chain->second.handle,[&]{return commands.references_retired();}); return false; }
    ctx.mono_sources[image.index]=frame.texture12;
    const bool recorded=uevr::dispatch_movie::copy_movie(commands.cmd_list.Get(),ctx.textures[image.index].texture,frame.texture12.Get(),*state);
    if (!recorded) {
        dispatch_movie_failed_epoch=frame.epoch;
        image.retire(chain->second.handle,[&]{return commands.references_retired();});
        return false;
    }
    commands.has_commands=true;
    const auto before=commands.fence_value;
#if defined(UEVR_ENABLE_QUAD_VIEWS)
    const bool staged = mirror && revision && mirror->stage_quad_movie(commands,frame,*state);
#endif
    commands.execute();
    if (!uevr::native_array::copy_enqueued(recorded,commands.ready(),commands.waiting_for_fence,before,commands.fence_value) ||
        binding.device != hook->get_device() || binding.queue != hook->get_command_queue()) {
        ctx.dispatch_movie_gpu_fault=true;
        SPDLOG_ERROR("[Dispatch][Movie] Unproven submission; retaining the source, destination, image and allocator");
        return false;
    }
    const bool released=image.release(chain->second.handle);
    if (!released) { SPDLOG_WARNING_EVERY_N_SEC(2,"[Dispatch][Movie][D3D12] Image release deferred: {}",int32_t(image.error)); }
    if (released) { ctx.ever_acquired=true; }
#if defined(UEVR_ENABLE_QUAD_VIEWS)
    if (released && staged) { mirror->m_quad_movie_revision = revision; }
#endif
    return released;
}

void D3D12Component::OpenXR::destroy_swapchains() {
#if defined(UEVR_ENABLE_QUAD_VIEWS)
    if (auto vr = VR::get(); vr && vr->m_openxr && vr->m_openxr->quad) { vr->m_openxr->quad->journal.reset(); }
#endif
    dispatch_movie_failed_epoch=0;
    m_native_array_generation.fetch_add(1, std::memory_order_acq_rel);
    m_native_array_session.store(XR_NULL_HANDLE, std::memory_order_release);
    m_native_array_copy_ok.store(false, std::memory_order_release);
    m_native_array_status.store(NativeArrayStatus::unavailable);
    if (const auto vr = VR::get(); vr && vr->m_openxr) { vr->m_openxr->native_array_copy_time.store(0, std::memory_order_release); }
    std::scoped_lock _{this->mtx};
    m_native_array_acquired.store(false, std::memory_order_release);
    m_native_array_references_pending.store(false, std::memory_order_release);
    const bool composition_retired = this->ui_composition.reset();
    const bool game_alpha_retired = this->game_ui_alpha.reset();
    const bool framework_alpha_retired = this->framework_ui_alpha.reset();

    if (this->contexts.empty()) {
        return;
    }
    
    auto& vr = VR::get();
    std::scoped_lock __{vr->m_openxr->swapchain_mtx};

    if (contexts.contains(static_cast<uint32_t>(runtimes::OpenXR::SwapchainIndex::DISPATCH_MOVIE))) {
        uevr::dispatch_movie::invalidate_presentation();
    }
    spdlog::info("[VR] Destroying swapchains.");

    this->wait_for_all_copies(true);

    for (auto& it : this->contexts) {
        auto& ctx = it.second;
        const auto i = it.first;

#if defined(UEVR_ENABLE_QUAD_VIEWS)
        if (ctx.quad && ctx.quad->fault) {
            (void)new SwapchainContext(std::move(ctx));
            SPDLOG_ERROR("[QuadViews] Retaining an unretired image generation");
            continue;
        }
#endif
        if (native_array_faulted(i) || ctx.dispatch_movie_gpu_fault || ctx.retained_ui_copy_faulted) {
            // Keep the complete generation, including destinations and command
            // allocators, rather than freeing references after an unknown fence.
            (void)new SwapchainContext(std::move(ctx));
            if (ctx.retained_ui_copy_faulted) { SPDLOG_ERROR("[Dune][MonoMenu] Retaining complete UI generation after unproven GPU/image retirement"); }
            else if (ctx.dispatch_movie_gpu_fault) { SPDLOG_ERROR("[Dispatch][Movie] Retaining movie generation after unproven GPU/image retirement"); }
            else { spdlog::error("[OpenXR][native] Retaining array generation after unproven GPU/image retirement"); }
            continue;
        }

        //ctx.texture_contexts.clear();
        for (auto& texture_context : ctx.texture_contexts) {
            if (texture_context != nullptr) {
                texture_context->reset();
            }
        }

        ctx.texture_contexts.clear();

        std::vector<ID3D12Resource*> needs_release{};

        for (auto& tex : ctx.textures) {
            if (tex.texture != nullptr) {
                tex.texture->AddRef();
                needs_release.push_back(tex.texture);
            }
        }

        if ((i == (uint32_t)runtimes::OpenXR::SwapchainIndex::UI && (!game_alpha_retired || !composition_retired)) ||
            (i == (uint32_t)runtimes::OpenXR::SwapchainIndex::FRAMEWORK_UI && (!framework_alpha_retired || !composition_retired))) {
            spdlog::error("[UI Processing] Retaining original UI swapchain after unproven GPU retirement");
        } else if (vr->m_openxr->swapchains.contains(i)) {
            const auto result = xrDestroySwapchain(vr->m_openxr->swapchains[i].handle);

            if (result != XR_SUCCESS) {
                spdlog::error("[VR] Failed to destroy swapchain {}.", i);
            } else {
                spdlog::info("[VR] Destroyed swapchain {}.", i);
            }
        } else {
            spdlog::error("[VR] Swapchain {} does not exist.", i);
        }

        for (auto& tex : needs_release) {
            if (const auto ref_count = tex->Release(); ref_count != 0) {
                spdlog::info("[VR] Memory leak detected in swapchain texture {} ({} refs)", i, ref_count);
            } else {
                spdlog::info("[VR] Swapchain texture {} released.", i);
            }
        }
        
        ctx.textures.clear();
    }

    this->contexts.clear();
    vr->m_openxr->swapchains.clear();
    m_native_array_gpu_fault = false;
}

bool D3D12Component::OpenXR::native_array_faulted(uint32_t swapchain_idx) const {
    return m_native_array_gpu_fault && swapchain_idx == static_cast<uint32_t>(runtimes::OpenXR::SwapchainIndex::NATIVE_STEREO_ARRAY);
}

void D3D12Component::OpenXR::fault_native_array(uint64_t generation) {
    std::scoped_lock lock{mtx};
    if (generation != native_array_generation()) { return; }
    m_native_array_gpu_fault = true;
    m_native_array_session.store(XR_NULL_HANDLE, std::memory_order_release);
    m_native_array_copy_ok.store(false, std::memory_order_release);
    m_native_array_status.store(NativeArrayStatus::gpu_unproven, std::memory_order_release);
}

void D3D12Component::OpenXR::retire_native_array_sources() {
    std::scoped_lock lock{mtx};
    constexpr auto index = static_cast<uint32_t>(runtimes::OpenXR::SwapchainIndex::NATIVE_STEREO_ARRAY);
    const auto context = contexts.find(index);
    if (context == contexts.end()) { m_native_array_references_pending.store(false, std::memory_order_release); return; }
    auto& ctx = context->second;
    bool pending = false;
    for (size_t i = 0; i < ctx.native_array_sources.size(); ++i) {
        auto& sources = ctx.native_array_sources[i];
        if (!sources[0] && !sources[1]) { continue; }
        if (!native_array_faulted(index) && i < ctx.texture_contexts.size() && ctx.texture_contexts[i] &&
            ctx.texture_contexts[i]->commands.references_retired()) { sources = {}; }
        else { pending = true; }
    }
    m_native_array_references_pending.store(pending, std::memory_order_release);
}

void D3D12Component::OpenXR::wait_for_all_copies(bool drain_native_array) {
    ZoneScopedN("D3D12/OpenXR drain copies");
    std::scoped_lock lock{mtx};
    constexpr auto array_index = static_cast<uint32_t>(runtimes::OpenXR::SwapchainIndex::NATIVE_STEREO_ARRAY);
    for (auto& [index, context] : contexts) {
        const bool retained_ui = (index == static_cast<uint32_t>(runtimes::OpenXR::SwapchainIndex::UI) ||
            index == static_cast<uint32_t>(runtimes::OpenXR::SwapchainIndex::FRAMEWORK_UI)) &&
            (context.retained_ui_copy_faulted || context.retained_ui_wait.pending() ||
                context.retained_ui_wait.writable() || !context.mono_sources.empty());
        if (retained_ui) {
            // UI-only generations use the same poll/bounded-drain discipline
            // as the hardened array path, never the legacy indefinite waits.
            if (drain_native_array) {
                for (auto& texture : context.texture_contexts) {
                    if (texture && !texture->commands.references_retired() && texture->commands.ready() &&
                        texture->commands.waiting_for_fence && texture->commands.fence &&
                        texture->commands.fence->GetCompletedValue() != UINT64_MAX) { texture->commands.wait(2000); }
                }
            }
            if (context.num_textures_acquired > 0) { release_acquired(index); }
            if (drain_native_array) {
                const bool retired = context.num_textures_acquired == 0 &&
                    std::all_of(context.texture_contexts.begin(), context.texture_contexts.end(),
                        [](const auto& texture) { return texture && texture->commands.references_retired(); });
                context.retained_ui_copy_faulted = !retired;
                if (!retired) { m_retained_ui_gpu_unproven = true; }
            }
            continue;
        }
#if defined(UEVR_ENABLE_QUAD_VIEWS)
        if (context.quad && context.quad->used) {
            if (!drain_native_array || context.quad->fault) { continue; }
            auto& images = *context.quad;
            for (auto& item : context.texture_contexts) {
                if (!item) { images.fault = true; break; }
                auto& commands = item->commands;
                if (!commands.references_retired() && commands.ready() && commands.waiting_for_fence &&
                    commands.fence && commands.fence->GetCompletedValue() != UINT64_MAX) { commands.wait(2000); }
                if (!commands.references_retired()) { images.fault = true; break; }
            }
            if (!images.fault && images.access.acquired) {
                auto& chains = VR::get()->m_openxr->swapchains;
                const auto chain = chains.find(index);
                if (chain == chains.end() || !images.access.retire(chain->second.handle, [] { return true; })) {
                    images.fault = true;
                }
            }
            continue;
        }
#endif
        if (index == static_cast<uint32_t>(runtimes::OpenXR::SwapchainIndex::DISPATCH_MOVIE)) {
            retire_dispatch_movie(drain_native_array);
            continue;
        }
        if (native_array_faulted(index)) { continue; }
        if (index == array_index) {
            // Normal cleanup only polls. Actual destruction may drain once,
            // boundedly; unknown retirement keeps the complete generation alive.
            if (drain_native_array) {
                for (auto& texture : context.texture_contexts) {
                    if (texture && !texture->commands.references_retired() && texture->commands.ready() &&
                        texture->commands.waiting_for_fence && texture->commands.fence &&
                        texture->commands.fence->GetCompletedValue() != UINT64_MAX) { texture->commands.wait(2000); }
                    if (!texture || !texture->commands.references_retired()) { break; }
                }
                if (context.native_array_wait.pending()) { wait_native_array_image(index, 100'000'000); }
            }
            if (context.num_textures_acquired > 0) { release_acquired(index); }
            if (drain_native_array && (context.num_textures_acquired > 0 ||
                std::any_of(context.texture_contexts.begin(), context.texture_contexts.end(),
                    [](const auto& texture) { return !texture || !texture->commands.references_retired(); }))) {
                m_native_array_gpu_fault = true;
                m_native_array_session.store(XR_NULL_HANDLE, std::memory_order_release);
                m_native_array_status.store(NativeArrayStatus::gpu_unproven, std::memory_order_release);
            }
            continue;
        }
        if (context.num_textures_acquired > 0) { release_acquired(index); }
        for (auto& texture : context.texture_contexts) { texture->commands.wait(INFINITE); }
    }
}

bool D3D12Component::OpenXR::wait_native_array_image(uint32_t swapchain_idx, XrDuration timeout) {
    const auto vr = VR::get();
    if (!vr || !vr->m_openxr) { return false; }
    return wait_native_array_image(*vr->m_openxr, swapchain_idx, timeout);
}

bool D3D12Component::OpenXR::wait_native_array_image(runtimes::OpenXR& runtime, uint32_t swapchain_idx, XrDuration timeout) {
    std::scoped_lock lock{mtx};
    if (swapchain_idx != static_cast<uint32_t>(runtimes::OpenXR::SwapchainIndex::NATIVE_STEREO_ARRAY)) {
        return false;
    }
    const auto context = contexts.find(swapchain_idx);
    const auto chain = runtime.swapchains.find(swapchain_idx);
    if (context == contexts.end() || chain == runtime.swapchains.end() || context->second.num_textures_acquired != 1) {
        return false;
    }
    auto& wait = context->second.native_array_wait;
    if (wait.writable()) { return true; }
    if (!wait.pending()) { return false; }
    XrSwapchainImageWaitInfo info{XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO};
    info.timeout = timeout;
    const auto result = UEVR_TRACY_CALL("D3D12/xrWaitSwapchainImage", xrWaitSwapchainImage(chain->second.handle, &info));
    const bool available = result == XR_SUCCESS || result == XR_SESSION_LOSS_PENDING;
    if (!available && result != XR_TIMEOUT_EXPIRED) {
        SPDLOG_WARNING_EVERY_N_SEC(2, "[OpenXR][native] Array image wait deferred: {}", runtime.get_result_string(result));
    }
    return wait.waited(available);
}

bool D3D12Component::OpenXR::pre_acquire_native_array(runtimes::OpenXR& runtime,
    uevr::native_array::FrameKey frame, uint64_t generation) {
    ZoneScopedN("D3D12/Native array pre-acquire");
    // Never wait for a copy lock while owning the frame lock (or vice versa).
    // The render path remains responsible if this opportunistic handoff loses.
    std::unique_lock copies{mtx, std::try_to_lock};
    if (!copies.owns_lock()) { return false; }
    std::unique_lock frame_lock{runtime.sync_mtx, std::try_to_lock};
    if (!frame_lock.owns_lock() || generation != native_array_generation() || !m_native_array_requested.load() ||
        !native_array_last_copy_ok() || m_native_array_session.load(std::memory_order_acquire) != runtime.session ||
        m_native_array_gpu_fault || !runtime.native_async_pre_acquire_allowed(frame)) { return false; }

    constexpr auto swapchain_idx = static_cast<uint32_t>(runtimes::OpenXR::SwapchainIndex::NATIVE_STEREO_ARRAY);
    const auto context = contexts.find(swapchain_idx);
    const auto chain = runtime.swapchains.find(swapchain_idx);
    if (context == contexts.end() || chain == runtime.swapchains.end()) { return false; }
    auto& ctx = context->second;
    if (ctx.native_array_release_pending) { return false; }
    if (ctx.num_textures_acquired > 0 || ctx.pre_acquired) {
        if (ctx.num_textures_acquired == 1 && ctx.native_array_wait.pending()) {
            ctx.pre_acquired = wait_native_array_image(runtime, swapchain_idx, 1'000'000);
            return ctx.pre_acquired;
        }
        return false;
    }

    const auto& swapchain = chain->second;
    XrSwapchainImageAcquireInfo acquire_info{XR_TYPE_SWAPCHAIN_IMAGE_ACQUIRE_INFO};

    uint32_t texture_index{};
    auto result = UEVR_TRACY_CALL("D3D12/xrAcquireSwapchainImage", xrAcquireSwapchainImage(swapchain.handle, &acquire_info, &texture_index));

    if (result != XR_SUCCESS && result != XR_SESSION_LOSS_PENDING) {
        if (result != XR_ERROR_CALL_ORDER_INVALID) {
            SPDLOG_WARNING_EVERY_N_SEC(
                2,
                "[OpenXR][native] Async pre-acquire failed for swapchain {}: {}",
                swapchain_idx,
                runtime.get_result_string(result));
        }
        return false;
    }

    ctx.num_textures_acquired++;
    ctx.last_acquired_texture = texture_index;

    ctx.native_array_wait.acquired();
    m_native_array_acquired.store(true, std::memory_order_release);
    ctx.pre_acquired = wait_native_array_image(runtime, swapchain_idx, 1'000'000);
    if (ctx.pre_acquired) { SPDLOG_INFO_ONCE("[OpenXR][native] Async worker pre-acquired a validated array image"); }
    return ctx.pre_acquired;
}

void D3D12Component::OpenXR::release_acquired(uint32_t swapchain_idx) {
    ZoneScopedN("D3D12/OpenXR release acquired");
    std::scoped_lock _{this->mtx};

    auto vr = VR::get();

    if (vr == nullptr || vr->m_openxr == nullptr) {
        return;
    }
    if (native_array_faulted(swapchain_idx)) { return; }

    if (!this->contexts.contains(swapchain_idx) || !vr->m_openxr->swapchains.contains(swapchain_idx)) {
        return;
    }

    auto& ctx = this->contexts[swapchain_idx];
    const bool native_array = swapchain_idx == static_cast<uint32_t>(runtimes::OpenXR::SwapchainIndex::NATIVE_STEREO_ARRAY);

    if (ctx.num_textures_acquired == 0) {
        ctx.pre_acquired = false;
        ctx.retained_ui_wait.released();
        if (native_array) {
            ctx.native_array_release_pending = false;
            ctx.native_array_wait.released();
            m_native_array_acquired.store(false, std::memory_order_release);
        }
        return;
    }

    const auto texture_index = ctx.last_acquired_texture;
    const auto& swapchain = vr->m_openxr->swapchains[swapchain_idx];
    XrSwapchainImageReleaseInfo release_info{XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO};
    if (native_array) {
        ctx.native_array_release_pending = true;
        const bool released = uevr::native_array::poll_array_release(ctx.native_array_wait,
            [&] { return wait_native_array_image(swapchain_idx, 0); },
            [&] { return texture_index < ctx.texture_contexts.size() && ctx.texture_contexts[texture_index] &&
                ctx.texture_contexts[texture_index]->commands.references_retired(); },
            [&] {
                const auto result = UEVR_TRACY_CALL("D3D12/xrReleaseSwapchainImage", xrReleaseSwapchainImage(swapchain.handle, &release_info));
                const bool released = result == XR_SUCCESS || result == XR_SESSION_LOSS_PENDING;
                if (!released) {
                    SPDLOG_WARNING_EVERY_N_SEC(2, "[OpenXR][native] Array release deferred: {}", vr->m_openxr->get_result_string(result));
                }
                return released;
            });
        if (!released) { return; }
        ctx.native_array_release_pending = false;
    } else if (ctx.retained_ui_wait.pending() || ctx.retained_ui_wait.writable()) {
        const bool released = uevr::native_array::poll_array_release(ctx.retained_ui_wait,
            [&] {
                XrSwapchainImageWaitInfo wait{XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO};
                wait.timeout = 0;
                const auto result = UEVR_TRACY_CALL("D3D12/xrWaitSwapchainImage", xrWaitSwapchainImage(swapchain.handle, &wait));
                return ctx.retained_ui_wait.waited(result == XR_SUCCESS || result == XR_SESSION_LOSS_PENDING);
            },
            [&] { return texture_index < ctx.texture_contexts.size() && ctx.texture_contexts[texture_index] &&
                ctx.texture_contexts[texture_index]->commands.references_retired(); },
            [&] {
                const auto result = UEVR_TRACY_CALL("D3D12/xrReleaseSwapchainImage", xrReleaseSwapchainImage(swapchain.handle, &release_info));
                return result == XR_SUCCESS || result == XR_SESSION_LOSS_PENDING;
            });
        if (!released) { return; }
    } else {

        if (texture_index < ctx.texture_contexts.size() && ctx.texture_contexts[texture_index] != nullptr) {
            ctx.texture_contexts[texture_index]->commands.wait(INFINITE);
        }

        auto result = UEVR_TRACY_CALL("D3D12/xrReleaseSwapchainImage", xrReleaseSwapchainImage(swapchain.handle, &release_info));

        if (result == XR_ERROR_RUNTIME_FAILURE) {
            for (auto& texture_ctx : ctx.texture_contexts) {
                if (texture_ctx != nullptr) {
                    texture_ctx->commands.wait(INFINITE);
                }
            }

            result = UEVR_TRACY_CALL("D3D12/xrReleaseSwapchainImage", xrReleaseSwapchainImage(swapchain.handle, &release_info));
        }

        if (result != XR_SUCCESS) {
            SPDLOG_WARNING_EVERY_N_SEC(
                2,
                "[OpenXR][native] xrReleaseSwapchainImage failed for swapchain {}: {}",
                swapchain_idx,
                vr->m_openxr->get_result_string(result));
            ctx.pre_acquired = false;
            return;
        }
    }

    ctx.num_textures_acquired--;
    ctx.pre_acquired = false;
    if (native_array) {
        ctx.native_array_wait.released();
        m_native_array_acquired.store(false, std::memory_order_release);
    }
    ctx.last_acquired_frame = vr->get_frame_count();
    ctx.ever_acquired = true;

    if (swapchain_idx == (uint32_t)runtimes::OpenXR::SwapchainIndex::FRAMEWORK_UI) {
        ctx.framework_ui_pending_release = false;
        ctx.framework_ui_pending_texture = 0;
        ctx.framework_ui_pending_frame = 0;
        ctx.framework_ui_has_released_texture = true;
        ctx.framework_ui_last_released_texture = texture_index;
        ctx.framework_ui_last_release_frame = ctx.last_acquired_frame;
    }
}

void D3D12Component::OpenXR::retire_framework_ui_delayed_release(bool force_wait) {
    if (!is_ue58_runtime_cached()) {
        return;
    }

    std::scoped_lock _{this->mtx};

    auto vr = VR::get();

    if (vr == nullptr || vr->m_openxr == nullptr) {
        return;
    }

    constexpr auto framework_ui_idx = (uint32_t)runtimes::OpenXR::SwapchainIndex::FRAMEWORK_UI;

    auto ctx_it = this->contexts.find(framework_ui_idx);
    auto swapchain_it = vr->m_openxr->swapchains.find(framework_ui_idx);

    if (ctx_it == this->contexts.end() || swapchain_it == vr->m_openxr->swapchains.end()) {
        return;
    }

    auto& ctx = ctx_it->second;

    if (!ctx.framework_ui_pending_release) {
        return;
    }

    const auto texture_index = ctx.framework_ui_pending_texture;

    if (texture_index >= ctx.texture_contexts.size() || ctx.texture_contexts[texture_index] == nullptr) {
        SPDLOG_WARNING_EVERY_N_SEC(
            2,
            "[UE5.8][FrameworkUI] Pending FRAMEWORK_UI image {} is invalid; forcing stale acquisition release",
            texture_index);

        XrSwapchainImageReleaseInfo release_info{XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO};
        const auto result = UEVR_TRACY_CALL("D3D12/xrReleaseSwapchainImage", xrReleaseSwapchainImage(swapchain_it->second.handle, &release_info));

        if (result == XR_SUCCESS && ctx.num_textures_acquired > 0) {
            ctx.num_textures_acquired--;
        } else if (result != XR_SUCCESS) {
            spdlog::error("[UE5.8][FrameworkUI] Failed to release invalid pending FRAMEWORK_UI image: {}", vr->m_openxr->get_result_string(result));
        }

        ctx.pre_acquired = false;
        ctx.framework_ui_pending_release = false;
        ctx.framework_ui_pending_texture = 0;
        ctx.framework_ui_pending_frame = 0;
        return;
    }

    auto& texture_ctx = ctx.texture_contexts[texture_index];
    const auto current_frame = vr->get_frame_count();
    const auto pending_age = current_frame >= ctx.framework_ui_pending_frame
        ? current_frame - ctx.framework_ui_pending_frame
        : 0u;
    constexpr uint32_t max_pending_frames = 8;
    const auto use_recovery_wait = force_wait || pending_age > max_pending_frames;

    if (use_recovery_wait) {
        ++ctx.framework_ui_recovery_wait_count;
        SPDLOG_WARNING_EVERY_N_SEC(
            2,
            "[UE5.8][FrameworkUI] Waiting for delayed FRAMEWORK_UI copy before release (force={} age={} recoveries={})",
            force_wait,
            pending_age,
            ctx.framework_ui_recovery_wait_count);
        texture_ctx->commands.wait(INFINITE);
    } else if (!texture_ctx->commands.try_wait()) {
        ++ctx.framework_ui_stale_reuse_count;
        SPDLOG_INFO_EVERY_N_SEC(
            1,
            "[UE5.8][FrameworkUI] Reusing last completed FRAMEWORK_UI image while copy is pending (texture={} age={} stale_reuse={})",
            texture_index,
            pending_age,
            ctx.framework_ui_stale_reuse_count);
        return;
    }

    // The old converted ImGui image stays valid while this copy is pending.
    // Process the new image only now, immediately before its original release.
    if (!texture_ctx->commands.poisoned) { process_ui_alpha(framework_ui_idx, texture_index); }
    else { framework_ui_alpha.begin_frame(); ui_composition.invalidate(true); }
    XrSwapchainImageReleaseInfo release_info{XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO};
    auto result = UEVR_TRACY_CALL("D3D12/xrReleaseSwapchainImage", xrReleaseSwapchainImage(swapchain_it->second.handle, &release_info));

    if (result == XR_ERROR_RUNTIME_FAILURE) {
        SPDLOG_WARNING_EVERY_N_SEC(
            2,
            "[UE5.8][FrameworkUI] xrReleaseSwapchainImage failed during delayed release; waiting all UI contexts and retrying");

        for (auto& pending_ctx : ctx.texture_contexts) {
            if (pending_ctx != nullptr) {
                pending_ctx->commands.wait(INFINITE);
            }
        }

        result = UEVR_TRACY_CALL("D3D12/xrReleaseSwapchainImage", xrReleaseSwapchainImage(swapchain_it->second.handle, &release_info));
    }

    if (result != XR_SUCCESS) {
        spdlog::error("[UE5.8][FrameworkUI] Delayed xrReleaseSwapchainImage failed: {}", vr->m_openxr->get_result_string(result));
        framework_ui_alpha.begin_frame(); ui_composition.invalidate(true);
        return;
    }

    if (ctx.num_textures_acquired > 0) {
        ctx.num_textures_acquired--;
    } else {
        SPDLOG_WARNING_EVERY_N_SEC(2, "[UE5.8][FrameworkUI] Delayed release completed with no tracked acquired images");
    }

    ctx.pre_acquired = false;
    ctx.last_acquired_texture = texture_index;
    ctx.last_acquired_frame = current_frame;
    ctx.ever_acquired = true;
    ctx.framework_ui_pending_release = false;
    ctx.framework_ui_pending_texture = 0;
    ctx.framework_ui_pending_frame = 0;
    ctx.framework_ui_has_released_texture = true;
    ctx.framework_ui_last_released_texture = texture_index;
    ctx.framework_ui_last_release_frame = current_frame;
}

void D3D12Component::OpenXR::copy_framework_ui_ue58(
    ID3D12Resource* resource,
    uint64_t source_generation,
    D3D12_RESOURCE_STATES src_state)
{
    ZoneScopedN("D3D12/Framework UI copy");
    constexpr auto framework_ui_idx = (uint32_t)runtimes::OpenXR::SwapchainIndex::FRAMEWORK_UI;

    if (!is_ue58_runtime_cached()) {
        copy(framework_ui_idx, resource, src_state);
        return;
    }

    if (source_generation == 0) {
        return;
    }

    // Multiple game/render submissions can observe the same Framework render.
    // Retire any completed work without blocking, then keep the already
    // released image instead of reacquiring and copying identical contents.
    retire_framework_ui_delayed_release(false);

    {
        std::scoped_lock _{this->mtx};
        const auto ctx_it = this->contexts.find(framework_ui_idx);

        if (ctx_it != this->contexts.end() &&
            ctx_it->second.framework_ui_last_submitted_generation == source_generation)
        {
            return;
        }
    }

    std::scoped_lock _{this->mtx};

    auto vr = VR::get();

    if (vr == nullptr || vr->m_openxr == nullptr || resource == nullptr) {
        return;
    }

    if (vr->m_openxr->frame_state.shouldRender != XR_TRUE) {
        return;
    }

    if (!vr->m_openxr->frame_began) {
        if (vr->get_synchronize_stage() != VR::SynchronizeStage::VERY_LATE) {
            spdlog::error("[UE5.8][FrameworkUI] OpenXR frame not begun when trying to copy FRAMEWORK_UI.");
            return;
        }
    }

    auto ctx_it = this->contexts.find(framework_ui_idx);
    auto swapchain_it = vr->m_openxr->swapchains.find(framework_ui_idx);

    if (ctx_it == this->contexts.end() || swapchain_it == vr->m_openxr->swapchains.end()) {
        SPDLOG_INFO_EVERY_N_SEC(1, "[UE5.8][FrameworkUI] FRAMEWORK_UI swapchain is not available yet");
        return;
    }

    auto& ctx = ctx_it->second;

    if (ctx.framework_ui_pending_release) {
        SPDLOG_INFO_EVERY_N_SEC(
            2,
            "[UE5.8][FrameworkUI] Reusing the last released FRAMEWORK_UI image while the next copy is pending");
        return;
    }

    if (ctx.num_textures_acquired > 0) {
        SPDLOG_WARNING_EVERY_N_SEC(
            2,
            "[UE5.8][FrameworkUI] Releasing unexpected stale FRAMEWORK_UI acquisition before non-blocking copy");
        release_acquired(framework_ui_idx);

        if (ctx.num_textures_acquired > 0) {
            return;
        }
    }

    uint32_t texture_index{};
    XrSwapchainImageAcquireInfo acquire_info{XR_TYPE_SWAPCHAIN_IMAGE_ACQUIRE_INFO};
    auto result = UEVR_TRACY_CALL("D3D12/xrAcquireSwapchainImage", xrAcquireSwapchainImage(swapchain_it->second.handle, &acquire_info, &texture_index));

    if (result != XR_SUCCESS) {
        spdlog::error("[UE5.8][FrameworkUI] xrAcquireSwapchainImage failed: {}", vr->m_openxr->get_result_string(result));
        return;
    }

    ctx.num_textures_acquired++;
    ctx.last_acquired_texture = texture_index;

    XrSwapchainImageWaitInfo wait_info{XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO};
    wait_info.timeout = XR_INFINITE_DURATION;
    result = UEVR_TRACY_CALL("D3D12/xrWaitSwapchainImage", xrWaitSwapchainImage(swapchain_it->second.handle, &wait_info));

    if (result != XR_SUCCESS) {
        spdlog::error("[UE5.8][FrameworkUI] xrWaitSwapchainImage failed: {}", vr->m_openxr->get_result_string(result));
        release_acquired(framework_ui_idx);
        return;
    }

    if (texture_index >= ctx.texture_contexts.size() || texture_index >= ctx.textures.size() || ctx.texture_contexts[texture_index] == nullptr) {
        spdlog::error("[UE5.8][FrameworkUI] Invalid FRAMEWORK_UI texture index {}", texture_index);
        release_acquired(framework_ui_idx);
        return;
    }

    auto& texture_ctx = ctx.texture_contexts[texture_index];

    if (!texture_ctx->commands.try_wait()) {
        SPDLOG_WARNING_EVERY_N_SEC(
            2,
            "[UE5.8][FrameworkUI] FRAMEWORK_UI texture {} was re-acquired before its command context retired; waiting once to preserve swapchain ownership",
            texture_index);
        texture_ctx->commands.wait(INFINITE);
    }

    texture_ctx->commands.copy(
        resource,
        ctx.textures[texture_index].texture,
        src_state,
        D3D12_RESOURCE_STATE_RENDER_TARGET);
    texture_ctx->commands.execute();

    ctx.pre_acquired = false;
    ctx.framework_ui_last_submitted_generation = source_generation;
    ctx.framework_ui_pending_release = true;
    ctx.framework_ui_pending_texture = texture_index;
    ctx.framework_ui_pending_frame = vr->get_frame_count();
}

void D3D12Component::OpenXR::retire_stalker2_pair_references() {
    std::scoped_lock lock{mtx};
    const auto it = contexts.find(static_cast<uint32_t>(runtimes::OpenXR::SwapchainIndex::DOUBLE_WIDE));
    if (it == contexts.end()) { return; }
    auto& ctx = it->second;
    for (size_t i = 0; i < ctx.stalker_pairs.size() && i < ctx.texture_contexts.size(); ++i) {
        if (ctx.stalker_pairs[i] && ctx.texture_contexts[i] && ctx.texture_contexts[i]->commands.references_retired()) {
            ctx.stalker_pairs[i].reset(); // Poll only; never add a healthy-frame wait.
        }
    }
}

bool D3D12Component::OpenXR::copy(
    uint32_t swapchain_idx,
    ID3D12Resource* resource,
    std::optional<std::function<void(d3d12::CommandContext&, ID3D12Resource*)>> pre_commands,
    std::optional<std::function<void(d3d12::CommandContext&)>> additional_commands,
    D3D12_RESOURCE_STATES src_state,
    D3D12_BOX* src_box,
    std::optional<std::function<void(d3d12::CommandContext&, ID3D12Resource*)>> post_copy_commands,
    ID3D12Resource* retained_mono_source,
    std::shared_ptr<uevr::stalker2_native::PairFrame> retained_stalker_pair,
    const NativeArraySources* retained_native_sources
    , uevr::ue60::GloryFrame* glory
#if defined(UEVR_ENABLE_QUAD_VIEWS)
    , uevr::quadview::NativeCopy* native_copy
    , QuadSlateCopy* slate
#endif
)
{
    ZoneScopedN("D3D12/OpenXR swapchain copy");
    std::scoped_lock _{this->mtx};

    auto vr = VR::get();

    if (vr == nullptr || vr->m_openxr == nullptr) {
        return false;
    }

    const bool mono_ui_copy = retained_mono_source && vr->is_using_mono() &&
        (swapchain_idx == static_cast<uint32_t>(runtimes::OpenXR::SwapchainIndex::UI) ||
         swapchain_idx == static_cast<uint32_t>(runtimes::OpenXR::SwapchainIndex::FRAMEWORK_UI));
    if ((retained_native_sources || mono_ui_copy) && (binding.device != g_framework->get_d3d12_hook()->get_device() ||
        binding.queue != g_framework->get_d3d12_hook()->get_command_queue())) { return false; }
    if (retained_native_sources && native_array_faulted(swapchain_idx)) { return false; }
    if ((retained_native_sources != nullptr) !=
        (swapchain_idx == static_cast<uint32_t>(runtimes::OpenXR::SwapchainIndex::NATIVE_STEREO_ARRAY))) { return false; }

    if (vr->m_openxr->frame_state.shouldRender != XR_TRUE) {
        return false;
    }

    if (!vr->m_openxr->frame_began) {
        if (vr->get_synchronize_stage() != VR::SynchronizeStage::VERY_LATE) {
            spdlog::error("[VR] OpenXR: Frame not begun when trying to copy.");
            return false;
        }
    }

    if (!this->contexts.contains(swapchain_idx)) {
        spdlog::error("[VR] OpenXR: Trying to copy to swapchain {} but it doesn't exist.", swapchain_idx);
        return false;
    }

    if (!vr->m_openxr->swapchains.contains(swapchain_idx)) {
        spdlog::error("[VR] OpenXR: Trying to copy to swapchain {} but it doesn't exist.", swapchain_idx);
        return false;
    }

    const auto& swapchain = vr->m_openxr->swapchains[swapchain_idx];
    auto& ctx = this->contexts[swapchain_idx];

    if (ctx.retained_ui_copy_faulted) { return false; }
    if (ctx.num_textures_acquired > 0 && (ctx.retained_ui_wait.pending() || ctx.retained_ui_wait.writable())) {
        // A deferred UI release belongs to this image, even after a mode
        // change. Settle it before another acquisition; never acquire over it.
        release_acquired(swapchain_idx);
        return false;
    }

    const auto is_afr_depth_swapchain =
        swapchain_idx == (uint32_t)runtimes::OpenXR::SwapchainIndex::AFR_DEPTH_LEFT_EYE ||
        swapchain_idx == (uint32_t)runtimes::OpenXR::SwapchainIndex::AFR_DEPTH_RIGHT_EYE;
    const auto is_depth_swapchain =
        swapchain_idx == (uint32_t)runtimes::OpenXR::SwapchainIndex::DEPTH ||
        is_afr_depth_swapchain;

    // These indices are AFR-only. Reject them by executable rather than current
    // UI mode so an injection-time Native -> Synced transition cannot race us.
    if (is_afr_depth_swapchain && is_dead_island_2_ue425_current_game()) {
        return false;
    }

    if (resource != nullptr &&
        src_box == nullptr &&
        is_depth_swapchain &&
        is_dead_island_2_ue425_current_game() &&
        !ctx.textures.empty() &&
        ctx.textures[0].texture != nullptr)
    {
        const auto src_desc = resource->GetDesc();
        const auto dst_desc = ctx.textures[0].texture->GetDesc();
        if (!copy_resource_depth_descriptors_compatible(src_desc, dst_desc)) {
            SPDLOG_WARNING_EVERY_N_SEC(
                1,
                "[DeadIsland2][UE4.25][Depth] Deferring incompatible startup depth copy swapchain={} src={}x{} fmt={} dst={}x{} fmt={}",
                swapchain_idx,
                src_desc.Width,
                src_desc.Height,
                static_cast<uint32_t>(src_desc.Format),
                dst_desc.Width,
                dst_desc.Height,
                static_cast<uint32_t>(dst_desc.Format));
            return false;
        }
    }

    uint32_t texture_index{};
    bool used_pre_acquired_image = false;

    if (retained_native_sources && ctx.native_array_release_pending) {
        release_acquired(swapchain_idx);
        return false;
    }

    if (retained_native_sources && ctx.num_textures_acquired > 0 && ctx.native_array_wait.pending()) {
        if (!wait_native_array_image(swapchain_idx, 0)) { return false; }
        ctx.pre_acquired = true;
    }

    if (ctx.pre_acquired && ctx.num_textures_acquired > 0) {
        texture_index = ctx.last_acquired_texture;
        ctx.pre_acquired = false;
        used_pre_acquired_image = true;
    } else {
        if (ctx.num_textures_acquired > 0) {
            SPDLOG_WARNING_EVERY_N_SEC(2, "[VR] Releasing stale OpenXR acquisition for swapchain {} before copy", swapchain_idx);
            release_acquired(swapchain_idx);

            if (ctx.num_textures_acquired > 0) {
                return false;
            }
        }

        XrSwapchainImageAcquireInfo acquire_info{XR_TYPE_SWAPCHAIN_IMAGE_ACQUIRE_INFO};
        auto result = UEVR_TRACY_CALL("D3D12/xrAcquireSwapchainImage", xrAcquireSwapchainImage(swapchain.handle, &acquire_info, &texture_index));

        if (mono_ui_copy && result == XR_SESSION_LOSS_PENDING) { result = XR_SUCCESS; }
        if (mono_ui_copy && result != XR_SUCCESS) {
            ctx.retained_ui_copy_faulted = true;
            vr->m_openxr->wants_reinitialize = true;
            SPDLOG_WARNING_EVERY_N_SEC(2, "[Dune][MonoMenu] UI image acquire failed without legacy reset/retry: {}",
                vr->m_openxr->get_result_string(result));
            return false;
        }

        if (retained_native_sources && result != XR_SUCCESS && result != XR_SESSION_LOSS_PENDING) {
            SPDLOG_WARNING_EVERY_N_SEC(2, "[OpenXR][native] Array acquire deferred: {}", vr->m_openxr->get_result_string(result));
            return false;
        }

        if (result == XR_ERROR_RUNTIME_FAILURE) {
            spdlog::error("[VR] xrAcquireSwapchainImage failed: {}", vr->m_openxr->get_result_string(result));
            spdlog::info("[VR] Attempting to correct...");

            for (auto& texture_ctx : ctx.texture_contexts) {
                if (texture_ctx != nullptr) {
                    texture_ctx->commands.reset();
                }
            }

            texture_index = 0;
            result = UEVR_TRACY_CALL("D3D12/xrAcquireSwapchainImage", xrAcquireSwapchainImage(swapchain.handle, &acquire_info, &texture_index));
        }

        if (result != XR_SUCCESS && !(retained_native_sources && result == XR_SESSION_LOSS_PENDING)) {
            spdlog::error("[VR] xrAcquireSwapchainImage failed: {}", vr->m_openxr->get_result_string(result));
            return false;
        }

        ctx.num_textures_acquired++;
        ctx.last_acquired_texture = texture_index;
        if (mono_ui_copy) { ctx.retained_ui_wait.acquired(); }

        if (retained_native_sources) {
            ctx.native_array_wait.acquired();
            m_native_array_acquired.store(true, std::memory_order_release);
            if (!wait_native_array_image(swapchain_idx, 0)) { return false; }
        } else {
            XrSwapchainImageWaitInfo wait_info{XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO};
            wait_info.timeout = XR_INFINITE_DURATION;
            result = UEVR_TRACY_CALL("D3D12/xrWaitSwapchainImage", xrWaitSwapchainImage(swapchain.handle, &wait_info));

            if (mono_ui_copy) {
                const bool waited = result == XR_SUCCESS || result == XR_SESSION_LOSS_PENDING;
                if (!ctx.retained_ui_wait.waited(waited)) {
                    ctx.retained_ui_copy_faulted = true;
                    vr->m_openxr->wants_reinitialize = true;
                    SPDLOG_WARNING_EVERY_N_SEC(2, "[Dune][MonoMenu] UI wait failed; unwaited acquisition retained: {}",
                        vr->m_openxr->get_result_string(result));
                    return false;
                }
                result = XR_SUCCESS;
            }

            if (result != XR_SUCCESS) {
                spdlog::error("[VR] xrWaitSwapchainImage failed: {}", vr->m_openxr->get_result_string(result));
                release_acquired(swapchain_idx);
                return false;
            }
        }
    }

    if (texture_index >= ctx.texture_contexts.size() || texture_index >= ctx.textures.size() || ctx.texture_contexts[texture_index] == nullptr) {
        spdlog::error("[VR] OpenXR: Invalid texture index {} for swapchain {}", texture_index, swapchain_idx);
        if (ctx.num_textures_acquired > 0) {
            release_acquired(swapchain_idx);
        }
        return false;
    }

    auto& texture_ctx = ctx.texture_contexts[texture_index];
    const bool retired = retained_native_sources != nullptr ? uevr::native_array::reclaim_array_commands(texture_ctx->commands) :
        (retained_mono_source != nullptr ? texture_ctx->commands.try_wait() : texture_ctx->commands.wait(INFINITE));
    if (retained_native_sources != nullptr) {
        if (!retired || !texture_ctx->commands.ready()) { release_acquired(swapchain_idx); return false; }
        if (ctx.native_array_sources.size() != ctx.textures.size()) { release_acquired(swapchain_idx); return false; }
        ctx.native_array_sources[texture_index] = *retained_native_sources;
        m_native_array_references_pending.store(true, std::memory_order_release);
    }
    if (retained_stalker_pair && (!retired || !texture_ctx->commands.ready())) {
        release_acquired(swapchain_idx); return false;
    }
    if (retired && texture_index < ctx.stalker_pairs.size()) { ctx.stalker_pairs[texture_index].reset(); }
    if (retained_stalker_pair) {
        if (ctx.stalker_pairs.size() != ctx.textures.size()) { ctx.stalker_pairs.resize(ctx.textures.size()); }
        ctx.stalker_pairs[texture_index] = retained_stalker_pair;
    }
    if (retained_mono_source != nullptr) {
        if (!retired || !texture_ctx->commands.ready()) {
            // No new commands reference this acquired image. Keep the old
            // source owned; never reset an allocator or block on its fence.
            if (mono_ui_copy) { release_acquired(swapchain_idx); return false; }
            XrSwapchainImageReleaseInfo release_info{XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO};
            if (XR_SUCCEEDED(xrReleaseSwapchainImage(swapchain.handle, &release_info))) {
                --ctx.num_textures_acquired;
                ctx.pre_acquired = false;
            }
            return false;
        }
        if (ctx.mono_sources.size() != ctx.textures.size()) { ctx.mono_sources.resize(ctx.textures.size()); }
        ctx.mono_sources[texture_index] = retained_mono_source;
    }

    bool ui_recording_completed{};
    utility::ScopeGuard ui_unwind{[&] {
        if (mono_ui_copy && !ui_recording_completed) {
            // Do not replay a partially recorded UI/mirror list after an
            // allocation/shader exception (including /EHa unwinds). Its
            // retained source and parent descriptor heaps remain owned.
            texture_ctx->commands.poisoned = true;
            ctx.retained_ui_copy_faulted = true;
            m_retained_ui_gpu_unproven = true;
            vr->m_openxr->wants_reinitialize = true;
        }
    }};

    const bool check_pair = glory
#if defined(UEVR_ENABLE_QUAD_VIEWS)
        || native_copy || slate
#endif
        ;
    const bool clean_pair_list = check_pair && retired && texture_ctx->commands.ready() &&
        !texture_ctx->commands.waiting_for_fence && !texture_ctx->commands.has_commands;
    if (pre_commands) {
        (*pre_commands)(texture_ctx->commands, ctx.textures[texture_index].texture);
    }

    // We may simply just want to render to the render target directly, hence a null resource is allowed.
    if (resource != nullptr) {
        if (src_box == nullptr) {
            const auto dst_state = is_depth_swapchain ? D3D12_RESOURCE_STATE_DEPTH_WRITE : D3D12_RESOURCE_STATE_RENDER_TARGET;

            texture_ctx->commands.copy(
                resource,
                ctx.textures[texture_index].texture,
                src_state,
                dst_state);
        } else {
            texture_ctx->commands.copy_region(
                resource,
                ctx.textures[texture_index].texture, src_box,
                src_state,
                D3D12_RESOURCE_STATE_RENDER_TARGET);
        }
    }

#if defined(UEVR_ENABLE_QUAD_VIEWS)
    const bool staging_screen = slate && clean_pair_list && !src_box && src_state == ENGINE_SRC_COLOR &&
        slate->movie_copy(swapchain_idx, resource, swapchain.width, swapchain.height);
    const bool staging_slate = slate && slate->input && clean_pair_list && resource && !src_box && src_state == ENGINE_SRC_COLOR &&
        swapchain_idx == uint32_t(runtimes::OpenXR::SwapchainIndex::UI) &&
        vr->m_openxr->quad_active() && vr->m_openxr->quad->lifecycle.epoch() == slate->receipt.epoch &&
        slate->record(texture_ctx->commands, resource, swapchain.width, swapchain.height);
#endif
    if (additional_commands) {
        (*additional_commands)(texture_ctx->commands);
    }

    if (post_copy_commands) {
        (*post_copy_commands)(texture_ctx->commands, ctx.textures[texture_index].texture);
    }

    const auto mono_ui_fence_before = mono_ui_copy ? texture_ctx->commands.fence_value : 0;
    const bool mono_ui_recorded = mono_ui_copy && texture_ctx->commands.has_commands;
    const auto native_fence_before = retained_native_sources ? texture_ctx->commands.fence_value : 0;
    const bool native_recorded = retained_native_sources && texture_ctx->commands.has_commands;
    const auto stalker_fence_before = retained_stalker_pair ? texture_ctx->commands.fence_value : 0;
    const bool stalker_recorded = retained_stalker_pair && texture_ctx->commands.has_commands;
    const auto pair_fence = check_pair ? texture_ctx->commands.fence_value : 0;
    const bool pair_recorded = clean_pair_list && !src_box && !additional_commands &&
        swapchain_idx == (uint32_t)runtimes::OpenXR::SwapchainIndex::DOUBLE_WIDE && texture_ctx->commands.has_commands;
#if defined(UEVR_ENABLE_QUAD_VIEWS)
    texture_ctx->commands.execute((staging_slate || staging_screen) ? binding.queue : nullptr);
#else
    texture_ctx->commands.execute();
#endif
    const bool mono_ui_enqueued = mono_ui_copy && uevr::native_array::copy_enqueued(mono_ui_recorded,
        texture_ctx->commands.ready(), texture_ctx->commands.waiting_for_fence, mono_ui_fence_before, texture_ctx->commands.fence_value);
    if (mono_ui_recorded && !mono_ui_enqueued) {
        ctx.retained_ui_copy_faulted = true;
        m_retained_ui_gpu_unproven = true;
    }
    ui_recording_completed = true;
    const bool native_enqueued = retained_native_sources && uevr::native_array::copy_enqueued(native_recorded,
        texture_ctx->commands.ready(), texture_ctx->commands.waiting_for_fence, native_fence_before, texture_ctx->commands.fence_value);
    if (native_recorded && !native_enqueued) {
        fault_native_array(native_array_generation());
        m_native_array_acquired.store(false, std::memory_order_release);
        return false;
    }
    bool stalker_enqueued = false;
    if (retained_stalker_pair) {
        const auto& commands = texture_ctx->commands;
        const auto active_queue = g_framework->get_d3d12_hook()->get_command_queue();
        stalker_enqueued = uevr::stalker2_native::SubmissionProof{stalker_fence_before, commands.fence_value,
            stalker_recorded, !commands.poisoned, commands.waiting_for_fence, commands.fence != nullptr,
            active_queue == retained_stalker_pair->queue.Get() && binding.queue == active_queue,
            binding.device == retained_stalker_pair->device.Get()}.confirmed();
        if (stalker_recorded) { retained_stalker_pair->gpu_references = true; }
        // A signalled fence is still usable for retirement when only arming its
        // CPU event failed. It is not sufficient to publish a successful pair.
        if (commands.fence && commands.fence_value > stalker_fence_before &&
            active_queue == retained_stalker_pair->queue.Get() && binding.queue == active_queue) {
            retained_stalker_pair->fence = commands.fence;
            retained_stalker_pair->fence_value = commands.fence_value;
        } else if (stalker_recorded) {
            retained_stalker_pair->fence.Reset(); retained_stalker_pair->fence_value = 0;
        }
        if (!stalker_enqueued) { retained_stalker_pair->validity.invalidate(); }
    }

    if (swapchain_idx == (uint32_t)runtimes::OpenXR::SwapchainIndex::UI ||
        swapchain_idx == (uint32_t)runtimes::OpenXR::SwapchainIndex::FRAMEWORK_UI) {
        if (src_box == nullptr && !texture_ctx->commands.poisoned) { this->process_ui_alpha(swapchain_idx, texture_index); }
        else {
            (swapchain_idx == (uint32_t)runtimes::OpenXR::SwapchainIndex::UI ? game_ui_alpha : framework_ui_alpha).begin_frame();
            ui_composition.invalidate(swapchain_idx == (uint32_t)runtimes::OpenXR::SwapchainIndex::FRAMEWORK_UI);
        }
    }
    XrSwapchainImageReleaseInfo release_info{XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO};
    auto result = UEVR_TRACY_CALL("D3D12/xrReleaseSwapchainImage", xrReleaseSwapchainImage(swapchain.handle, &release_info));

    if (mono_ui_copy && result == XR_SESSION_LOSS_PENDING) { result = XR_SUCCESS; }
    if (mono_ui_copy && result != XR_SUCCESS) {
        // The retained source/command context stays owned. Do not enter the
        // legacy indefinite-fence recovery or acquire over an uncertain image.
        ctx.retained_ui_copy_faulted = true;
        vr->m_openxr->wants_reinitialize = true;
        SPDLOG_WARNING_EVERY_N_SEC(2, "[Dune][MonoMenu] UI image release failed; retained image quarantined: {}",
            vr->m_openxr->get_result_string(result));
        return false;
    }

    if (retained_native_sources && result == XR_SESSION_LOSS_PENDING) { result = XR_SUCCESS; }
    if (retained_native_sources && result != XR_SUCCESS) {
        ctx.native_array_release_pending = true;
        ctx.pre_acquired = false;
        SPDLOG_WARNING_EVERY_N_SEC(2, "[OpenXR][native] Submitted array release deferred: {}", vr->m_openxr->get_result_string(result));
        return false;
    }

    // SteamVR shenanigans.
    if (result == XR_ERROR_RUNTIME_FAILURE) {
        spdlog::error("[VR] xrReleaseSwapchainImage failed: {}", vr->m_openxr->get_result_string(result));
        spdlog::info("[VR] Attempting to correct...");

        if (!retained_native_sources) {
            XrSwapchainImageWaitInfo wait_info{XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO};
            wait_info.timeout = XR_INFINITE_DURATION;
            result = UEVR_TRACY_CALL("D3D12/xrWaitSwapchainImage", xrWaitSwapchainImage(swapchain.handle, &wait_info));

            if (result != XR_SUCCESS) {
                spdlog::error("[VR] xrWaitSwapchainImage failed: {}", vr->m_openxr->get_result_string(result));
            }
        }

        for (auto& pending_ctx : ctx.texture_contexts) {
            if (pending_ctx != nullptr) {
                pending_ctx->commands.wait(INFINITE);
            }
        }

        result = UEVR_TRACY_CALL("D3D12/xrReleaseSwapchainImage", xrReleaseSwapchainImage(swapchain.handle, &release_info));
    }

    if (result != XR_SUCCESS) {
        spdlog::error("[VR] xrReleaseSwapchainImage failed: {}", vr->m_openxr->get_result_string(result));
        ctx.pre_acquired = used_pre_acquired_image;
        this->game_ui_alpha.begin_frame();
        this->framework_ui_alpha.begin_frame();
        this->ui_composition.invalidate(false); this->ui_composition.invalidate(true);
        return false;
    }

    ctx.num_textures_acquired--;
    ctx.pre_acquired = false;
    ctx.last_acquired_texture = texture_index;
    if (mono_ui_copy) { ctx.retained_ui_wait.released(); }
    if (retained_native_sources) {
        ctx.native_array_wait.released();
        ctx.native_array_release_pending = false;
        m_native_array_acquired.store(false, std::memory_order_release);
    }
    ctx.last_acquired_frame = vr->get_frame_count();
    ctx.ever_acquired = true;
#if defined(UEVR_ENABLE_QUAD_VIEWS)
    if (staging_screen && texture_ctx->commands.fence && !texture_ctx->commands.poisoned &&
        uevr::native_array::copy_enqueued(true, texture_ctx->commands.ready(),
            texture_ctx->commands.waiting_for_fence, pair_fence, texture_ctx->commands.fence_value)) {
        const auto& hook = g_framework->get_d3d12_hook();
        if (hook && binding.device == hook->get_device() && binding.queue && binding.queue == hook->get_command_queue()) {
            auto& eye = swapchain_idx == uint32_t(runtimes::OpenXR::SwapchainIndex::UI)
                ? slate->cinematic.left : slate->cinematic.right;
            eye = swapchain.handle;
        }
    }
    if (staging_slate && uevr::native_array::copy_enqueued(true, texture_ctx->commands.ready(),
        texture_ctx->commands.waiting_for_fence, pair_fence, texture_ctx->commands.fence_value)) {
        slate->receipt.released = swapchain.handle;
    }
#endif
    if (pair_recorded && uevr::native_array::copy_enqueued(true, texture_ctx->commands.ready(),
        texture_ctx->commands.waiting_for_fence, pair_fence, texture_ctx->commands.fence_value)) {
        const auto& hook = g_framework->get_d3d12_hook();
        if (hook && binding.queue && binding.queue == hook->get_command_queue()) {
            if (glory && binding.device == hook->get_device() &&
                (glory->source == uevr::ue60::GlorySource::Split
                    ? !resource && pre_commands.has_value() : resource && !pre_commands)) {
                glory->released_color = reinterpret_cast<uintptr_t>(swapchain.handle);
            }
#if defined(UEVR_ENABLE_QUAD_VIEWS)
            if (native_copy && resource && !pre_commands) {
                native_copy->color = swapchain.handle;
                native_copy->width = swapchain.width;
                native_copy->height = swapchain.height;
            }
#endif
        }
    }
    return !texture_ctx->commands.poisoned && (!retained_stalker_pair || stalker_enqueued) &&
        (!mono_ui_copy || mono_ui_enqueued) &&
        (!retained_native_sources || native_enqueued);
}
void D3D12Component::OpenXR::process_ui_alpha(uint32_t swapchain_idx, uint32_t texture_index) {
    const auto vr = VR::get();
    const bool framework = swapchain_idx == (uint32_t)runtimes::OpenXR::SwapchainIndex::FRAMEWORK_UI;
    auto& helper = framework ? framework_ui_alpha : game_ui_alpha;
    if (!vr || !vr->m_openxr || !vr->m_openxr->frame_began ||
        this->binding.queue != g_framework->get_d3d12_hook()->get_command_queue() ||
        !uevr::ui_alpha::eligible(vr->get_runtime()->is_openxr(), vr->is_using_mono(),
            vr->is_dibr_rendering_method_selected(), vr->is_mono_transition_pending(), vr->is_using_2d_screen())) {
        helper.begin_frame(); ui_composition.invalidate(framework); return;
    }
    const auto it = contexts.find(swapchain_idx);
    const auto chain = vr->m_openxr->swapchains.find(swapchain_idx);
    if (it == contexts.end() || chain == vr->m_openxr->swapchains.end() || it->second.num_textures_acquired == 0 ||
        texture_index >= it->second.textures.size() || it->second.textures.size() > 16 || chain->second.width <= 0 || chain->second.height <= 0) {
        helper.begin_frame(); ui_composition.invalidate(framework); return;
    }
    std::array<ID3D12Resource*, 16> sources{};
    for (size_t i = 0; i < it->second.textures.size(); ++i) { sources[i] = it->second.textures[i].texture; }
    const uevr::ui_alpha::Request request{vr->m_openxr->instance, vr->m_openxr->system, vr->m_openxr->session,
        chain->second.handle, {static_cast<uint32_t>(chain->second.width), static_cast<uint32_t>(chain->second.height)},
        vr->get_overlay_component().get_ui_alpha_mode(framework)};
    const auto status = helper.copy(request, binding.device, binding.queue,
        std::span<ID3D12Resource* const>{sources.data(), it->second.textures.size()}, texture_index);
    if (vr->get_overlay_component().get_ui_composition_request() & 1) {
        ui_composition.capture(framework, {request.session, request.source, request.extent, request.mode},
            binding.device, binding.queue,
            std::span<ID3D12Resource* const>{sources.data(), it->second.textures.size()}, texture_index);
    }
    vr->get_overlay_component().set_ui_alpha_status(framework, status);
    if (const auto sample = helper.sample()) { vr->get_overlay_component().set_ui_alpha_sample(framework, *sample); }
}
} // namespace vrmod
