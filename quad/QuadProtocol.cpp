#include "QuadProtocol.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace uevr::quadview {
namespace {
constexpr auto valid_flags = XR_VIEW_STATE_POSITION_VALID_BIT | XR_VIEW_STATE_ORIENTATION_VALID_BIT;

bool usable(const XrViewConfigurationView& v) {
    return v.type == XR_TYPE_VIEW_CONFIGURATION_VIEW && !v.next &&
        v.recommendedImageRectWidth >= 64 && v.recommendedImageRectWidth <= 16384 &&
        v.recommendedImageRectHeight >= 64 && v.recommendedImageRectHeight <= 16384 &&
        v.recommendedImageRectWidth <= v.maxImageRectWidth &&
        v.recommendedImageRectHeight <= v.maxImageRectHeight &&
        v.recommendedSwapchainSampleCount && v.recommendedSwapchainSampleCount <= v.maxSwapchainSampleCount;
}

bool sane(const XrFovf& f) {
    return f.angleLeft > -1.5707f && f.angleRight < 1.5707f &&
           f.angleDown > -1.5707f && f.angleUp < 1.5707f &&
           f.angleRight - f.angleLeft > 0.001f && f.angleUp - f.angleDown > 0.001f;
}

float distance_squared(const XrVector3f& a, const XrVector3f& b) {
    const auto x = a.x-b.x, y = a.y-b.y, z = a.z-b.z;
    return x*x + y*y + z*z;
}

float dot(const XrQuaternionf& a, const XrQuaternionf& b) {
    return a.x*b.x + a.y*b.y + a.z*b.z + a.w*b.w;
}

bool same_rotation(const XrQuaternionf& a, const XrQuaternionf& b) {
    const auto sign = dot(a,b) < 0 ? -1.f : 1.f;
    const auto equal = [sign](float p, float q) { return std::abs(p-sign*q) < 0.00001f; };
    return equal(a.x,b.x) && equal(a.y,b.y) && equal(a.z,b.z) && equal(a.w,b.w);
}
} // namespace

LayerSupport support(std::span<const XrExtensionProperties> properties) {
    unsigned quad{}, change{};
    for (const auto& ext : properties) {
        const auto* end = std::find(std::begin(ext.extensionName), std::end(ext.extensionName), '\0');
        if (ext.type != XR_TYPE_EXTENSION_PROPERTIES || end == std::end(ext.extensionName)) { return {}; }
        const std::string_view name{ext.extensionName, size_t(end - ext.extensionName)};
        if (name == XR_VARJO_QUAD_VIEWS_EXTENSION_NAME) {
            if (ext.extensionVersion != 1) { return {}; }
            ++quad;
        } else if (name == view_change_name) {
            change += ext.extensionVersion == 1 ? 1 : 2;
        }
    }
    return {quad == 1, quad == 1 && change == 1};
}

bool view_change_for(const XrEventDataBuffer& event, XrSystemId system) {
    if (!system || event.type != view_change_type) { return false; }
    ViewChangeEvent change{};
    static_assert(sizeof(change) <= sizeof(event));
    std::memcpy(&change, &event, sizeof(change));
    return change.systemId == system && change.viewConfigurationType == configuration;
}

std::optional<Config> query(const Runtime& api, XrInstance instance, XrSystemId system) {
    std::array<XrViewConfigurationType, 32> types{};
    uint32_t count{};
    if (!instance || !system || api.configurations(instance, system, 0, &count, nullptr) != XR_SUCCESS ||
        !count || count > types.size()) { return {}; }
    uint32_t returned{};
    if (api.configurations(instance, system, count, &returned, types.data()) != XR_SUCCESS ||
        returned != count || std::count(types.begin(), types.begin()+count, configuration) != 1) { return {}; }
    Config cfg{};
    cfg.fill({XR_TYPE_VIEW_CONFIGURATION_VIEW});
    if (api.dimensions(instance, system, configuration, 0, &count, nullptr) != XR_SUCCESS ||
        count != cfg.size() ||
        api.dimensions(instance, system, configuration, count, &returned, cfg.data()) != XR_SUCCESS ||
        returned != count || !std::all_of(cfg.begin(), cfg.end(), usable)) { return {}; }
    return cfg;
}

std::optional<Config> scaled_views(const Config& original, ViewScale scale) {
    if (!scale.valid()) { return {}; }
    auto changed = original;
    for (size_t i = 0; i < changed.size(); ++i) {
        auto& v = changed[i];
        if (!usable(v)) { return {}; }
        const auto percent = uint32_t(i < 2 ? scale.wide : scale.focus);
        v.recommendedImageRectWidth = v.recommendedImageRectWidth * percent / 100;
        v.recommendedImageRectHeight = v.recommendedImageRectHeight * percent / 100;
        if (!usable(v)) { return {}; }
    }
    return changed;
}

bool compatible_views(const Config& original, const Config& changed) {
    for (size_t i = 0; i < original.size(); ++i) {
        const auto& a = original[i];
        const auto& b = changed[i];
        if (!usable(b) || a.maxImageRectWidth != b.maxImageRectWidth ||
            a.maxImageRectHeight != b.maxImageRectHeight ||
            a.maxSwapchainSampleCount != b.maxSwapchainSampleCount ||
            a.recommendedSwapchainSampleCount != b.recommendedSwapchainSampleCount) { return false; }
    }
    return true;
}

// Preserve the session's initial density. Otherwise changing the wide
// recommendation could also resize the focus pair or undo a uniform shrink.
std::optional<Atlas> pack(const Config& cfg, uint32_t width, uint32_t height, const Config* changed) {
    if (width > 16384 || height > 16384 || !std::all_of(cfg.begin(), cfg.end(), usable)) { return {}; }
    if (changed && !compatible_views(cfg, *changed)) { return {}; }
    const auto& views = changed ? *changed : cfg;
    const auto w = [&](int i) { return cfg[i].recommendedImageRectWidth; };
    const auto h = [&](int i) { return cfg[i].recommendedImageRectHeight; };
    const double scale = std::min({1., double(width) / std::max(w(0)+w(1),w(2)+w(3)),
        double(height) / (std::max(h(0),h(1)) + std::max(h(2),h(3)))});
    Atlas slots{};
    for (int i=0; i<4; ++i) {
        auto& s = slots[i];
        s.x = (i & 1) ? slots[i-1].w : 0;
        s.y = i < 2 ? 0 : std::max(slots[0].h, slots[1].h);
        s.w = uint32_t(scale*views[i].recommendedImageRectWidth) & ~7u;
        s.h = uint32_t(scale*views[i].recommendedImageRectHeight) & ~7u;
        if (s.w < 64 || s.h < 64 || !s.inside(width,height)) { return {}; }
    }
    return slots;
}

bool valid(const Views& views, XrViewStateFlags flags) {
    if ((flags & valid_flags) != valid_flags) { return false; }
    for (const auto& v : views) {
        const auto& p = v.pose.position;
        const auto& q = v.pose.orientation;
        if (v.type != XR_TYPE_VIEW || !sane(v.fov) ||
            !std::isfinite(p.x) || !std::isfinite(p.y) || !std::isfinite(p.z) ||
            !(std::abs(dot(q,q)-1.f) < 0.001f)) { return false; }
    }
    const float separation = distance_squared(views[0].pose.position, views[1].pose.position);
    if (!(separation > 1e-6f && separation < 0.04f)) { return false; }
    for (int i=0; i<2; ++i) {
        const auto& wide = views[i];
        const auto& focus = views[i+2];
        if (distance_squared(wide.pose.position, focus.pose.position) > 1e-10f ||
            !same_rotation(wide.pose.orientation, focus.pose.orientation) ||
            focus.fov.angleLeft < wide.fov.angleLeft-0.0001f ||
            focus.fov.angleRight > wide.fov.angleRight+0.0001f ||
            focus.fov.angleDown < wide.fov.angleDown-0.0001f ||
            focus.fov.angleUp > wide.fov.angleUp+0.0001f) { return false; }
    }
    return true;
}

std::optional<Matrix> projection(const XrFovf& f, double near_plane) {
    if (!sane(f) || !std::isfinite(near_plane) || near_plane <= 0) { return {}; }
    const auto l = std::tan(double(f.angleLeft)), r = std::tan(double(f.angleRight));
    const auto u = std::tan(double(f.angleUp)), b = std::tan(double(f.angleDown));
    Matrix m{};
    m[0] = 2./(r-l);
    m[5] = 2./(u-b);
    m[8] = -(r+l)/(r-l);
    m[9] = -(u+b)/(u-b);
    m[11] = 1.;
    m[14] = near_plane;
    return m;
}

bool locate(const Runtime& api, XrSession session, XrSpace view, XrSpace stage, XrTime time,
            Sample& out, XrViewState& relative_state, XrViewState& stage_state) {
    out = {};
    if (!session || !view || !stage || view == stage || time <= 0) { return false; }
    const auto read = [&](XrSpace space, Views& views, XrViewState& state) {
        XrViewLocateInfo info{XR_TYPE_VIEW_LOCATE_INFO};
        info.viewConfigurationType = configuration;
        info.space = space;
        info.displayTime = time;
        state = {XR_TYPE_VIEW_STATE};
        views.fill({XR_TYPE_VIEW});
        uint32_t count{};
        return api.locate(session, &info, &state, uint32_t(views.size()), &count, views.data()) == XR_SUCCESS &&
            count == views.size() && valid(views, state.viewStateFlags);
    };
    Sample local{};
    if (!read(view, local.relative, relative_state) || !read(stage, local.stage, stage_state)) { return false; }
    // UE's standard view offset path does not represent canted view-space eye rotations.
    const XrQuaternionf identity{0,0,0,1};
    for (int i=0; i<4; ++i) {
        const auto& a = local.relative[i].fov;
        const auto& b = local.stage[i].fov;
        if (!same_rotation(local.relative[i].pose.orientation, identity) ||
            a.angleLeft != b.angleLeft || a.angleRight != b.angleRight ||
            a.angleUp != b.angleUp || a.angleDown != b.angleDown) { return false; }
    }
    local.space = stage;
    local.view_space = view;
    local.time = time;
    out = local;
    return true;
}

bool same_render_views(const Sample& rendered, const Sample& confirmed) noexcept {
    // Not a motion tolerance. A different eye, focus direction or head pose
    // needs a different render, even if the change is very small.
    if (!rendered.epoch || rendered.epoch != confirmed.epoch || rendered.frame != confirmed.frame ||
        !rendered.space || rendered.space != confirmed.space || !rendered.view_space ||
        rendered.view_space != confirmed.view_space || rendered.space == rendered.view_space ||
        confirmed.time <= 0 || confirmed.time == rendered.time) { return false; }
    const auto same = [](const Views& a, const Views& b) {
        for (unsigned i = 0; i < a.size(); ++i) {
            const auto& x = a[i];
            const auto& y = b[i];
            if (x.type != XR_TYPE_VIEW || y.type != XR_TYPE_VIEW || x.next || y.next ||
                x.pose.position.x != y.pose.position.x || x.pose.position.y != y.pose.position.y ||
                x.pose.position.z != y.pose.position.z || x.pose.orientation.x != y.pose.orientation.x ||
                x.pose.orientation.y != y.pose.orientation.y || x.pose.orientation.z != y.pose.orientation.z ||
                x.pose.orientation.w != y.pose.orientation.w || x.fov.angleLeft != y.fov.angleLeft ||
                x.fov.angleRight != y.fov.angleRight || x.fov.angleUp != y.fov.angleUp ||
                x.fov.angleDown != y.fov.angleDown) { return false; }
        }
        return true;
    };
    return same(rendered.relative, confirmed.relative) && same(rendered.stage, confirmed.stage);
}

bool assemble(Projection& out, const Sample& sample, const Packet& packet,
              const Observed& observed, const Receipt& receipt, XrSwapchain chain, bool& consumed) {
    out.layer = {XR_TYPE_COMPOSITION_LAYER_PROJECTION};
    if (!take_projection(packet, observed, receipt, consumed) ||
        !chain || !sample.space || sample.epoch != packet.key.session ||
        sample.serial != packet.key.sequence || sample.time != packet.key.display_time ||
        !valid(sample.stage, valid_flags)) { return false; }
    for (int i=0; i<4; ++i) {
        const auto& r = packet.expected[i].rect;
        auto& dst = out.views[i];
        dst = {XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW};
        dst.pose = sample.stage[i].pose;
        dst.fov = sample.stage[i].fov;
        dst.subImage = {chain, {{int32_t(r.x),int32_t(r.y)}, {int32_t(r.w),int32_t(r.h)}}, 0};
    }
    out.layer.space = sample.space;
    out.layer.views = out.views.data();
    out.layer.viewCount = 4;
    return true;
}

XrResult Lifecycle::begin(const Runtime& api, XrSession session, const XrSessionBeginInfo& stereo, bool admitted) {
    if (m_running) { return XR_ERROR_SESSION_RUNNING; }
    if (!session || stereo.primaryViewConfigurationType != XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO) {
        return XR_ERROR_VALIDATION_FAILURE;
    }
    auto info = stereo;
    if (admitted) { info.primaryViewConfigurationType = configuration; }
    auto result = api.begin(session, &info);
    if (admitted && result == XR_ERROR_VIEW_CONFIGURATION_TYPE_UNSUPPORTED) {
        result = api.begin(session, &stereo);
        admitted = false;
    }
    if (result == XR_SUCCESS) {
        m_running = true;
        if (admitted) {
            static std::atomic<uint64_t> next{1};
            m_epoch.store(next.fetch_add(1, std::memory_order_relaxed), std::memory_order_release);
        }
    }
    return result;
}

void Lifecycle::stop() {
    m_epoch.store(0, std::memory_order_release);
    m_running = false;
}
} // namespace uevr::quadview
