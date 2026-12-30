#pragma once

#include <openxr/openxr.h>
#include <atomic>
#include <array>
#include <cstdint>
#include <optional>
#include <string_view>
#include "QuadPolicy.hpp"

namespace uevr::quadview {

constexpr auto configuration = XR_VIEW_CONFIGURATION_TYPE_PRIMARY_QUAD_VARJO;
constexpr auto layer_name = "XR_APILAYER_MBUCCHIA_quad_views_foveated";
constexpr int virtual_id = 8; // Never persisted as VR_RenderingMethod.
constexpr bool selected(std::string_view method, std::string_view request) noexcept {
    return method == "0" && request == "true";
}

using Config = std::array<XrViewConfigurationView, 4>;
using Views = std::array<XrView, 4>;
using Atlas = std::array<Rect, 4>;
using Matrix = std::array<double, 16>;

struct Sample {
    uint64_t epoch{}, serial{};
    uint32_t frame{};
    XrTime time{};
    XrSpace space{};
    Views relative{}, stage{};
};

struct Projection {
    std::array<XrCompositionLayerProjectionView,4> views{};
    XrCompositionLayerProjection layer{XR_TYPE_COMPOSITION_LAYER_PROJECTION};
    Projection() = default;
    Projection(const Projection&) = delete;
    Projection& operator=(const Projection&) = delete;
};

struct Runtime {
    PFN_xrEnumerateViewConfigurations configurations;
    PFN_xrEnumerateViewConfigurationViews dimensions;
    PFN_xrBeginSession begin;
    PFN_xrLocateViews locate;
};

std::optional<Config> query(const Runtime& api, XrInstance instance, XrSystemId system);
std::optional<Atlas> pack(const Config& config, uint32_t width, uint32_t height);
bool valid(const Views& views, XrViewStateFlags flags);
std::optional<Matrix> projection(const XrFovf& fov, double near_plane);
bool locate(const Runtime& api, XrSession session, XrSpace view, XrSpace stage, XrTime time,
            Sample& out, XrViewState& relative_state, XrViewState& stage_state);
bool assemble(Projection& out, const Sample& sample, const Packet& packet,
              const Observed& observed, const Receipt& receipt, XrSwapchain chain, bool& consumed);

// Serialized by the session owner. No automatic fallback to two views in a begun Quad session.
class Lifecycle {
public:
    XrResult begin(const Runtime& api, XrSession session, const XrSessionBeginInfo& stereo, bool admitted);
    void stop();
    uint64_t epoch() const { return m_epoch.load(std::memory_order_acquire); }
    bool active() const { return epoch() != 0; }
private:
    std::atomic<uint64_t> m_epoch{};
    bool m_running{};
};

} // namespace uevr::quadview
