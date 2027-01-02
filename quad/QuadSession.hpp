#pragma once

#include "QuadLayer.hpp"
#include "QuadBaseball.hpp"
#include "QuadMirror.hpp"
#include "QuadSwitch.hpp"
#include "QuadTemporal.hpp"
#include <algorithm>
#include <chrono>
#include <mutex>

namespace uevr::quadview {

// Guarded by OpenXR's existing sync_assignment_mtx. The display period is
// the headset refresh interval, not necessarily the game's frame interval.
// Use completed wait samples only, never a previous extrapolation.
class Forecast {
public:
    void waited(uint64_t epoch, uint32_t next, const XrFrameState& wait) {
        const auto t = wait.predictedDisplayTime;
        const auto period = wait.predictedDisplayPeriod;
        if (!epoch || t <= 0 || period <= 0 || period >= 1000000000) { *this = {}; return; }
        const auto elapsed = t - m_when;
        const bool visible = wait.shouldRender == XR_TRUE;
        const bool consecutive = visible && m_visible && m_epoch == epoch && m_period == period &&
            next == m_next + 1 && elapsed > 0;
        if (consecutive && elapsed <= horizon_periods * period) {
            // A sustained 55-60 ms cadence at 90 Hz must not reset the
            // estimate to 11 ms. Seed from consecutive visible waits, limit
            // the influence of stalls and follow speedups faster.
            const auto observed = std::clamp(elapsed, period, 6 * period);
            if (!m_intervals) {
                m_step = (period + 2 * observed) / 3;
            } else if (observed < m_step) {
                m_step = (m_step + observed) / 2;
            } else {
                m_step = (3 * m_step + observed) / 4;
            }
            if (m_intervals < 2) { ++m_intervals; }
        } else if (consecutive && m_intervals == 2 && elapsed <= 2 * horizon_periods * period) {
            // One missed interval during pipeline creation is not a new
            // cadence. Anchor to this fresh wait, never to the missed pose.
            // A second stall before a normal sample clears the estimate.
            m_intervals = 1;
        } else {
            m_step = period;
            m_intervals = 0;
        }
        m_visible = visible;
        m_when = t;
        m_next = next;
        m_period = period;
        m_epoch = epoch;
    }
    XrTime predict(uint64_t epoch, uint32_t frame) const {
        if (!epoch || epoch != m_epoch) { return 0; }
        // Frame 1 may be just a placeholder before the first UE render echo.
        const uint32_t lead = frame - m_next;
        if (lead > 2) { return m_when; }
        // Keep the original maximum lookahead even on a slow renderer.
        const auto extra = (std::min)(m_step * lead, horizon_periods * m_period);
        return m_when <= INT64_MAX - extra ? m_when + extra : 0;
    }
private:
    static constexpr XrDuration horizon_periods = 8;
    XrTime m_when{};
    XrDuration m_step{}, m_period{};
    uint64_t m_epoch{};
    uint32_t m_next{};
    uint8_t m_intervals{};
    bool m_visible{};
};

// A late xrWaitFrame may seed an already-rendering pipeline slot. That is a
// forecast for pacing, not permission to change the time of the located views.
struct PoseStamp {
    enum class Route { reject, original, locate_again };
    uint64_t epoch{};
    uint32_t frame{};
    XrTime time{};
    Route route(uint64_t session, uint32_t index, const XrFrameState& wait) const noexcept {
        const auto period = wait.predictedDisplayPeriod;
        if (!epoch || epoch != session || frame != index || time <= 0 ||
            wait.shouldRender != XR_TRUE || wait.predictedDisplayTime <= 0 ||
            period <= 0 || period >= 1000000000) { return Route::reject; }
        const auto age = wait.predictedDisplayTime - time;
        if (age >= -period && age <= 2 * period) { return Route::original; }
        // This only permits a fresh locate, never a late projection by itself.
        const auto limit = (std::min)(12 * period, XrDuration{125'000'000});
        return age >= -limit && age <= limit ? Route::locate_again : Route::reject;
    }
    bool eligible(uint64_t session, uint32_t index, const XrFrameState& wait) const noexcept {
        return route(session, index, wait) == Route::original;
    }
};

// Pointers are identities only, never dereferenced across a callback boundary.
// UE copies FSceneViewFamily for the renderer, so compare the render target,
// generation and frame, not the address of the game-thread family copy.
struct Target {
    uintptr_t viewport{}, resource{};
    uint64_t generation{};
    uint32_t width{}, height{};
    bool operator==(const Target&) const = default;
    bool eligible() const { return viewport && resource && width && height && width<=16384 && height<=16384; }
};

// Present-local only. The renderer saw the engine target, but both the XR
// copy and desktop sample an owned snapshot. Never replace the engine
// resource in a packet or let a matching size authorize a different pair.
struct StableSceneCopy {
    Target input{};
    uintptr_t destination{}, queue{};
    bool ordered{};

    Target origin(Target current, uintptr_t consumer) const noexcept {
        if (!ordered || !queue || queue != consumer || !current.eligible() ||
            current.resource != destination || destination == input.resource) { return {}; }
        current.resource = input.resource;
        return current == input && input.eligible() ? input : Target{};
    }
};

// SHf can allocate a different external output every frame. Only use the
// owned copy as a history key after two different inputs have reached it.
// This is never evidence for claiming or submitting a frame.
struct HistoryRotation {
    void observe(uint64_t epoch, const Target& input, const StableSceneCopy& copy) noexcept {
        auto output = input;
        output.resource = copy.destination;
        if (!epoch || !input.eligible() || copy.origin(output,copy.queue) != input) {
            *this = {};
            return;
        }
        if (epoch != m_epoch || output != m_output || copy.queue != m_queue) {
            m_epoch = epoch;
            m_output = output;
            m_queue = copy.queue;
            m_first = input.resource;
            m_rotating = false;
        } else if (input.resource != m_first) {
            m_rotating = true;
        }
    }

    void apply(temporal::Layout& layout, const Target& current) const noexcept {
        if (!m_rotating || layout.epoch != m_epoch || layout.viewport != current.viewport ||
            layout.generation != current.generation || layout.resource != current.resource ||
            !current.eligible() || current.resource == m_output.resource) { return; }
        auto output = current;
        output.resource = m_output.resource;
        if (output != m_output) { return; }
        layout.resource = output.resource;
        layout.owned_width = output.width;
        layout.owned_height = output.height;
    }
private:
    uint64_t m_epoch{};
    Target m_output{};
    uintptr_t m_queue{}, m_first{};
    bool m_rotating{};
};

// An empty or UI-only xrEndFrame can succeed while the scene is black.
// One call-local receipt joins the real copy and submission for this pair.
struct NativeCopy {
    const PairProof* owner{};
    uint64_t ticket{};
    XrSwapchain color{XR_NULL_HANDLE};
    int32_t width{}, height{};

    bool confirm(PairProof& current, XrResult result, const XrCompositionLayerProjection& scene,
        std::span<XrCompositionLayerBaseHeader* const> layers) const noexcept {
        if (&current != owner || !ticket || !color || result != XR_SUCCESS || width <= 0 || height <= 0 ||
            width % 2 || scene.type != XR_TYPE_COMPOSITION_LAYER_PROJECTION || !scene.views || scene.viewCount != 2 ||
            std::find(layers.begin(), layers.end(), reinterpret_cast<const XrCompositionLayerBaseHeader*>(&scene)) ==
                layers.end()) { return false; }
        const auto half = width / 2;
        for (int i = 0; i < 2; ++i) {
            const auto& view = scene.views[i];
            const auto& sub = view.subImage;
            const auto& rect = sub.imageRect;
            if (view.type != XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW || sub.swapchain != color ||
                sub.imageArrayIndex || rect.extent.width <= 0 || rect.extent.height <= 0 ||
                rect.offset.x < i * half || rect.offset.x > (i + 1) * half - rect.extent.width ||
                rect.offset.y < 0 || rect.offset.y > height - rect.extent.height) { return false; }
        }
        return current.presented(ticket);
    }
};

// Call-local receipt for the desktop. Never lend a released XR image or
// infer a half-width eye from the size of a four-view render target.
struct DesktopMirror {
    Target owner{};
    uint64_t epoch{};
    uint32_t frame{};
    std::array<Rect, 2> wide{};
    std::array<Rect, 2> focus{};
    std::array<XrFovf, 4> fovs{};
    uint64_t movie_revision{}; // Nonzero selects a private opaque copy, never a projection.

    std::optional<MirrorBlend> blend(unsigned index, Rect crop) const {
        if (movie_revision || !epoch || !owner.eligible()) { return {}; }
        return mirror_blend({wide[0],wide[1],focus[0],focus[1]}, fovs, index, crop, owner.width, owner.height);
    }

    std::optional<Rect> eye(uint64_t session, const Target& source, unsigned index) const noexcept {
        if (movie_revision || !epoch || epoch != session || !source.eligible() || source != owner || index >= wide.size() ||
            wide[0].overlaps(wide[1])) { return {}; }
        for (const auto& r : wide) {
            if (!r.inside(source.width, source.height) || r.w < 64 || r.h < 64) { return {}; }
        }
        const auto& r = wide[index];
        // Keep the linear filter footprint inside this eye, even when upscaling.
        return Rect{r.x + 1, r.y + 1, r.w - 2, r.h - 2};
    }
};

// Call-local only. The XR image is owned by the runtime after release;
// only match its identity, never sample it in the desktop pass.
struct DesktopSlate {
    uint64_t epoch{};
    uint32_t frame{};
    uintptr_t dedicated{};
    XrSwapchain released{XR_NULL_HANDLE};
    int32_t width{}, height{};

    bool included{};

    bool matches(const DesktopMirror& mirror, uintptr_t current) const noexcept {
        return epoch && epoch == mirror.epoch && frame == mirror.frame && dedicated &&
            dedicated == current && released && included;
    }

    static bool whole_image(const XrCompositionLayerBaseHeader& layer, XrEyeVisibility eye,
        XrSwapchain released, int32_t width, int32_t height) noexcept {
        if (!released || width <= 0 || height <= 0) { return false; }
        const auto whole = [&](const auto& ui) {
            const auto& image = ui.subImage;
            const auto& rect = image.imageRect;
            return ui.eyeVisibility == eye && image.swapchain == released &&
                !image.imageArrayIndex && !rect.offset.x && !rect.offset.y &&
                rect.extent.width == width && rect.extent.height == height;
        };
        switch (layer.type) {
        case XR_TYPE_COMPOSITION_LAYER_QUAD:
            return whole(reinterpret_cast<const XrCompositionLayerQuad&>(layer));
        case XR_TYPE_COMPOSITION_LAYER_CYLINDER_KHR:
            return whole(reinterpret_cast<const XrCompositionLayerCylinderKHR&>(layer));
        default: return false;
        }
    }

    bool covers(const XrCompositionLayerBaseHeader& layer) const noexcept {
        return whole_image(layer, XR_EYE_VISIBILITY_BOTH, released, width, height);
    }

    XrCompositionLayerBaseHeader* loading_layer(uint64_t current, XrSwapchain ui,
        std::span<XrCompositionLayerBaseHeader* const> layers) const noexcept {
        if (!included || !dedicated || !epoch || epoch != current || !ui || ui != released) { return nullptr; }
        XrCompositionLayerBaseHeader* found{};
        for (auto* layer : layers) {
            if (!layer || !covers(*layer)) { continue; }
            if (found) { return nullptr; }
            found = layer;
        }
        return found;
    }
};

// Present-local, never cached. SHf draws the same movie and Slate to two
// distinct eye images. A previous release or ImGui alone cannot cover a gap.
struct CinematicPair {
    XrSession owner{};
    uint64_t epoch{}, returning{};
    XrSwapchain left{}, right{};

    // SHf expands its single 16:9 opening movie to twice the window width.
    // Only undo that stretch after the Present-local movie handoff is proven.
    constexpr bool expanded_movie(uint64_t width, uint32_t height, uint64_t screen_width, uint32_t screen_height) const noexcept {
        return owner && bool(epoch) != bool(returning) && screen_width && screen_width <= 8192 &&
            width == 2 * screen_width && height == screen_height && screen_width * 9 == uint64_t(height) * 16;
    }

    template<class Chain>
    bool matches(XrSession session, uint64_t current, uint64_t ticket, XrSpace stage, XrSpace view,
        const Chain& a, const Chain& b, const Chain& overlay,
        std::span<XrCompositionLayerBaseHeader* const> layers) const noexcept {
        if (!owner || owner != session || epoch != current || returning != ticket || bool(epoch) == bool(ticket) ||
            !left || !right || left == right || left != a.handle || right != b.handle ||
            a.width != b.width || a.height != b.height || layers.size() < 2 || layers.size() > 3) { return false; }
        const auto valid = [&](size_t index, XrEyeVisibility eye, const Chain& chain) {
            const auto* layer = layers[index];
            return layer && !layer->next && layer->space && (layer->space == stage || layer->space == view) &&
                DesktopSlate::whole_image(*layer, eye, chain.handle, chain.width, chain.height);
        };
        return valid(0, XR_EYE_VISIBILITY_LEFT, a) && valid(1, XR_EYE_VISIBILITY_RIGHT, b) &&
            layers[0]->type == layers[1]->type && layers[0]->space == layers[1]->space &&
            (layers.size() == 2 || (overlay.handle != left && overlay.handle != right &&
                valid(2, XR_EYE_VISIBILITY_BOTH, overlay) && layers[2]->type == XR_TYPE_COMPOSITION_LAYER_QUAD));
    }
};

// Render-thread identities only. No engine pointer is retained for dereference.
struct LinkedEcho {
    std::array<uintptr_t,2> families{};
    bool wide_seen{};
    uint32_t family_frame{};

    bool enabled() const { return families[0] || families[1]; }
    bool valid() const {
        return !wide_seen && (!enabled() || (families[0] && families[1] && families[0] != families[1]));
    }
    bool matches(uint32_t pose_frame) const {
        return valid() && (!enabled() || family_frame == pose_frame);
    }
};

struct Scene {
    uintptr_t render_scene{};
    Sample sample{};
    Atlas layout{};
    Target target{};
    Packet packet{};
    Observed observed{};
    uint64_t storage{};
    bool rendered{};
    bool planar_copies{};
    bool requires_echo{};
    bool history_reset{};
    LinkedEcho linked{};
    XrTime confirmed_at{}; // Set only on the claimed copy, never by a draw.
    std::optional<baseball::Windows> baseball_windows;

    const XrFovf& render_fov(unsigned i) const {
        return baseball_windows ? baseball_windows->common : sample.stage[i].fov;
    }
    Rect display_rect(unsigned i) const {
        return baseball_windows ? baseball_windows->visible[i] : packet.expected[i].rect;
    }
};

struct Ready {
    Scene scene{};
    Receipt proof{};
    XrSwapchain chain{};
};

enum class ViewUpdate { none, applied, unchanged, invalid, no_space, busy };

// A timing miss may prove renderer progress, never ownership of an XR image.
struct LateRender {
    uint64_t epoch{}, storage{}, serial{};
    uint32_t frame{};
    XrTime time{};

    bool follows(const LateRender& prior) const {
        return epoch && epoch == prior.epoch && storage && storage == prior.storage &&
            prior.serial && serial > prior.serial && frame == prior.frame + 1u &&
            prior.time > 0 && time > prior.time;
    }
};

// One writer per stage. Never hold the journal lock across XR, UE or D3D calls.
// A late callback cannot resurrect a retired frame or relabel a different image.
class Journal {
public:
    // The renderer never reads layer-owned structures. Repack once for a new
    // recommendation or an actual target resize, not on every game frame.
    void configure(const Config& config) {
        std::scoped_lock lock{m_lock};
        m_config = config;
        m_changed.reset();
        m_next_layout.reset();
        m_layout = {};
        m_width = m_height = 0;
        invalidate_locked();
    }

    std::optional<Atlas> layout() const {
        std::unique_lock lock{m_lock, std::try_to_lock};
        if (!lock) { return {}; }
        if (m_baseball) { return m_baseball->windows.visible; }
        return m_layout;
    }

#if defined(UEVR_QV_CLIENT_PREVIEW)
    // Preflight only. The event handler must still re-query all four views;
    // the layer's preview may not match the final runtime recommendations.
    bool fits(uint32_t wide_w, uint32_t wide_h, uint32_t focus_w, uint32_t focus_h) const {
        std::unique_lock lock{m_lock, std::try_to_lock};
        if (!lock || !m_layout || m_next_layout) { return false; }
        auto forecast = m_config;
        for (size_t i = 0; i < forecast.size(); ++i) {
            forecast[i].recommendedImageRectWidth = i < 2 ? wide_w : focus_w;
            forecast[i].recommendedImageRectHeight = i < 2 ? wide_h : focus_h;
        }
        return pack(m_config, m_width, m_height, &forecast).has_value();
    }
#endif

    // Only the presentation owner commits a whole layout. No XR call or
    // GPU resource operation under the journal lock.
    ViewUpdate resize(uint32_t width, uint32_t height, const Config* layer, ViewScale manual = {}) {
        std::scoped_lock lock{m_lock};
        if (!m_layout || width != m_width || height != m_height) { return ViewUpdate::invalid; }
        const auto next = layer ? std::optional{*layer} : scaled_views(m_config, manual);
        if (!next || !compatible_views(m_config, *next)) { return ViewUpdate::invalid; }
        const auto packed = pack(m_config, width, height, &*next);
        if (!packed) { return ViewUpdate::no_space; }
        m_changed = *next;
        if (packed == (m_next_layout ? m_next_layout : m_layout)) { return ViewUpdate::unchanged; }
        if (m_pending || m_ready) {
            // A caller out of sequence must not carry a claimed/released
            // image across the boundary.
            invalidate_locked();
        }
        m_next_layout = packed;
        return ViewUpdate::applied;
    }
    void reset() {
        std::scoped_lock lock{m_lock};
        invalidate_locked();
    }

    void invalidate_pose() {
        std::scoped_lock lock{m_lock};
        m_current = {};
    }

    void update(Sample sample) {
        std::scoped_lock lock{m_lock};
        // Change layouts only between pose samples. A queued Unreal Draw
        // keeps its original four rectangles, pose, frame and target proof.
        // The normal monotonic claim still rejects late or reused frames.
        if (m_next_layout) {
            m_layout = m_next_layout;
            m_next_layout.reset();
            m_baseball.reset();
        }
        sample.serial = ++m_sequence;
        m_current = sample;
    }

    std::optional<Sample> current(uint64_t epoch) const {
        std::scoped_lock lock{m_lock};
        if (!epoch || epoch != m_current.epoch || !m_current.serial) { return {}; }
        return m_current;
    }

    bool prepare(uint64_t epoch, uint32_t width, uint32_t height, Scene& scene, bool baseball_alignment = false,
                 HistoryRotation* history = nullptr) {
        std::scoped_lock lock{m_lock};
        if (!epoch || epoch != m_current.epoch || !m_current.serial) { return false; }
        if (width != m_width || height != m_height) {
            m_history = {};
            m_baseball.reset();
            m_layout = pack(m_config, width, height, m_changed ? &*m_changed : nullptr);
            m_next_layout.reset();
            m_width = width;
            m_height = height;
        }
        if (!m_layout) { return false; }
        scene.baseball_windows.reset();
        if (baseball_alignment) {
            const auto& views = m_current.stage;
            if (!baseball::parallel(views)) { return false; }
            if (!m_baseball || !m_baseball->matches(views)) {
                const auto original = pack(m_config,width,height);
                if (!original) { return false; }
                m_baseball = baseball::make_plan(views,*original,*m_layout,width,height);
                if (!m_baseball) { return false; }
            }
            scene.baseball_windows = m_baseball->windows;
        } else {
            m_baseball.reset();
        }
        scene.sample = m_current;
        scene.layout = m_baseball ? m_baseball->raster : *m_layout;
        if (history) { *history = m_history; }
        return true;
    }

    bool publish(Scene scene) {
        std::scoped_lock lock{m_lock};
        const auto& s = scene.sample;
        auto& slot = m_frames[s.frame % m_frames.size()];
        if (s.frame == slot.sample.frame && slot.sample.epoch == s.epoch) {
            slot.rendered = false;
            slot.observed.bad = true;
            m_pending = {};
            m_ready = {};
            return false;
        }
        if (!s.epoch || !s.serial || s.serial != m_current.serial || s.frame != m_current.frame ||
            s.epoch != m_current.epoch || s.time != m_current.time || s.space != m_current.space ||
            s.view_space != m_current.view_space ||
            !scene.render_scene || scene.observed.bad || scene.observed.mask != 15 || !scene.target.eligible() ||
            !scene.linked.matches(s.frame) || (scene.linked.enabled() && !scene.planar_copies) ||
            scene.packet.key.resource != scene.target.resource || scene.packet.width != scene.target.width ||
            scene.packet.height != scene.target.height || scene.packet.key.session != s.epoch ||
            scene.packet.key.sequence != s.serial || scene.packet.key.display_time != s.time ||
            scene.packet.key.image_ticket) { return false; }
        // Authorize the complete raster against the current prepared plan.
        // Its windows travel with this draw, not the next XR pose or resize.
        if (bool(scene.baseball_windows) != bool(m_baseball)) { return false; }
        if (m_baseball && (!m_layout || !m_baseball->matches(s.stage) ||
            !m_baseball->accepts(*scene.baseball_windows) || scene.linked.enabled() ||
            scene.layout != m_baseball->raster)) { return false; }
        if (m_layout) {
            if (m_width != scene.target.width || m_height != scene.target.height) { return false; }
            const auto& raster = m_baseball ? m_baseball->raster : *m_layout;
            for (size_t i = 0; i < m_layout->size(); ++i) {
                if (scene.packet.expected[i].rect != raster[i]) { return false; }
            }
        }
        if (m_scene != scene.render_scene || m_player != scene.packet.key.owner || m_target != scene.target) {
            if (m_scene != scene.render_scene || m_player != scene.packet.key.owner) { m_history = {}; }
            ++m_storage;
            m_ready = {};
            m_pending = {};
            m_frames = {};
            m_scene = scene.render_scene;
            m_player = scene.packet.key.owner;
            m_target = scene.target;
        }
        scene.storage = m_storage;
        scene.rendered = false;
        slot = scene;
        return true;
    }

    // Used only while qualifying Native for a switch, not steady-state submission.
    void probe(temporal::Probe sample) {
        std::scoped_lock lock{m_lock};
        m_probes[sample.frame % m_probes.size()] = sample;
    }
    bool confirm_probe(uint64_t ticket, uint32_t frame, const temporal::Echo* echo = nullptr,
                       uintptr_t viewport = 0, uintptr_t scene = 0, uint64_t generation = 0) {
        std::scoped_lock lock{m_lock};
        auto& p = m_probes[frame % m_probes.size()];
        if (!ticket || ticket != p.ticket || frame != p.frame || p.rejected) { return false; }
        if (echo) { return p.observe(viewport,scene,generation,*echo); }
        p.drawn = true;
        return p.rendered;
    }

    bool render(uint64_t epoch, uint32_t frame, uintptr_t viewport, uint64_t generation, uintptr_t render_scene,
                uintptr_t family = 0, bool* focus = nullptr, const temporal::Echo* echo = nullptr) {
        if (focus) { *focus = false; }
        std::scoped_lock lock{m_lock};
        auto& scene = m_frames[frame % m_frames.size()];
        if (!epoch || epoch != scene.sample.epoch || scene.storage != m_storage ||
            !viewport || scene.sample.frame != frame || scene.target.viewport != viewport) { return false; }
        auto& pair = scene.linked;
        if (focus && pair.enabled()) { *focus = family == pair.families[1]; }
        if (scene.rendered || generation != scene.target.generation || !render_scene || scene.render_scene != render_scene ||
            (scene.requires_echo && (!echo || !echo->matches(scene.packet,pair.enabled(),pair.wide_seen) ||
                                (scene.history_reset && echo->cuts != echo->count))) ||
            (pair.enabled() && pair.families[pair.wide_seen ? 1 : 0] != family)) {
            scene.observed.bad = true;
            if (m_pending && m_pending->sample.serial == scene.sample.serial) { m_pending = {}; }
            if (m_ready && m_ready->scene.sample.serial == scene.sample.serial) { m_ready = {}; }
        } else if (pair.enabled() && !pair.wide_seen) {
            pair.wide_seen = true;
            return false; // Not eligible to submit until the focus renderer echoes too.
        }
        scene.rendered = true;
        return !scene.observed.bad;
    }

    // This claim is final, including timeout, queue failure and release failure.
    std::optional<Scene> claim(uint64_t epoch, uint32_t frame, const Target& source, XrTime predicted,
                               const char** reason = nullptr, const Sample* confirmation = nullptr,
                               const StableSceneCopy* snapshot = nullptr) {
        std::scoped_lock lock{m_lock};
        m_pending = {};
        m_ready = {};
        auto& scene = m_frames[frame % m_frames.size()];
        const auto reject = [&](const char* message) -> std::optional<Scene> {
            m_history = {};
            if (reason) { *reason = message; }
            return {};
        };
        if (!epoch || scene.sample.epoch != epoch || scene.sample.frame != frame) { return reject("no matching draw"); }
        if (scene.storage != m_storage) { return reject("retired target"); }
        if (scene.sample.serial <= m_claimed) { return reject("already claimed"); }
        m_claimed = scene.sample.serial;
        if (scene.observed.bad) { return reject("invalid or duplicate render"); }
        if (!scene.rendered) { return reject("no render confirmation"); }
        if (scene.target != source) { return reject("different target"); }
        if (scene.sample.time != predicted) { return reject("different pose time"); }
        if (confirmation && !same_render_views(scene.sample, *confirmation)) { return reject("views changed at display time"); }
        if (snapshot) { m_history.observe(epoch,source,*snapshot); }
        else { m_history = {}; }
        m_pending = scene;
        m_pending->confirmed_at = confirmation ? confirmation->time : 0;
        return m_pending;
    }

    std::optional<Key> bind(const Scene& scene, XrSwapchain chain, uint32_t image) {
        std::scoped_lock lock{m_lock};
        if (!chain || !m_pending || m_pending->sample.serial != scene.sample.serial ||
            m_pending->storage != m_storage || m_pending->packet.key.image_ticket) { return {}; }
        m_bound_chain = chain;
        m_image = image;
        m_pending->packet.key.image_ticket = ++m_ticket;
        return m_pending->packet.key;
    }

    bool release(const Receipt& proof, XrSwapchain chain, uint32_t image) {
        std::scoped_lock lock{m_lock};
        m_ready = {};
        if (!chain || !m_pending || chain != m_bound_chain || image != m_image ||
            !proof.key.image_ticket || m_pending->storage != m_storage ||
            proof.key != m_pending->packet.key) { m_pending = {}; return false; }
        m_ready = Ready{*m_pending, proof, chain};
        m_pending = {};
        return true;
    }

    bool consume(Projection& out, uint64_t epoch, uint32_t frame, XrTime predicted,
                 XrSpace space, XrSwapchain chain, bool should_render, DesktopMirror* mirror = nullptr,
                 bool* startup_echo = nullptr, bool* planar_echo = nullptr, XrTime confirmed_at = 0,
                 LateRender* late = nullptr) {
        if (mirror) { *mirror = {}; }
        if (planar_echo) { *planar_echo = false; }
        std::scoped_lock lock{m_lock};
        // Progress only, not permission to submit: a proven four-view render
        // can miss the pose window while pipelines are being created.
        if (startup_echo || late) {
            const auto& slot = m_frames[frame % m_frames.size()];
            const bool complete = epoch && slot.sample.epoch == epoch && slot.sample.frame == frame &&
                slot.sample.time == predicted && slot.sample.space == space && slot.storage == m_storage &&
                slot.rendered && !slot.observed.bad && slot.observed.mask == 15;
            if (startup_echo) { *startup_echo = complete; }
            if (planar_echo) { *planar_echo = complete && slot.planar_copies; }
            if (late) {
                *late = {};
                if (complete && !should_render && !confirmed_at && chain && space && !m_pending && !m_ready &&
                    !slot.linked.enabled() && slot.target == m_target && slot.target.eligible() &&
                    slot.sample.serial > m_claimed && predicted > m_last_sample) {
                    *late = {epoch,slot.storage,slot.sample.serial,frame,predicted};
                }
            }
        }
        out.layer = {XR_TYPE_COMPOSITION_LAYER_PROJECTION};
        const auto ready = m_ready;
        m_ready = {};
        m_pending = {};
        if (!ready || !should_render || ready->chain != chain || ready->scene.storage != m_storage) { return false; }
        const auto& scene = ready->scene;
        const auto display = confirmed_at ? confirmed_at : predicted;
        if (!epoch || scene.sample.epoch != epoch || scene.sample.space != space ||
            scene.sample.frame != frame || scene.sample.time != predicted || predicted <= m_last_sample ||
            confirmed_at != scene.confirmed_at || display <= m_last_time ||
            scene.sample.serial != m_claimed) { return false; }
        bool consumed{};
        if (!assemble(out, scene.sample, scene.packet, scene.observed, ready->proof, chain, consumed)) { return false; }
        if (scene.baseball_windows) {
            for (unsigned i=0; i<4; ++i) {
                const auto r = scene.display_rect(i);
                out.views[i].subImage.imageRect = {{int32_t(r.x),int32_t(r.y)}, {int32_t(r.w),int32_t(r.h)}};
            }
        }
        if (mirror) { *mirror = desktop(scene); }
        m_last_sample = predicted;
        m_last_time = display;
        return true;
    }
    // The desktop reads Unreal's own texture. A missed XR prediction does
    // not invalidate its render echo. Never grant an image ticket here.
    DesktopMirror desktop_only(uint64_t epoch, uint32_t frame, XrTime predicted, XrSpace space) {
        std::scoped_lock lock{m_lock};
        const auto& scene = m_frames[frame % m_frames.size()];
        const auto& s = scene.sample;
        if (!epoch || s.epoch != epoch || s.frame != frame || !space || space != s.space ||
            m_pending || m_ready || s.serial <= m_claimed || s.time != predicted ||
            predicted <= m_last_sample || scene.storage != m_storage || !scene.rendered ||
            scene.observed.bad || scene.observed.mask != 15 || scene.target != m_target ||
            !scene.target.eligible() || scene.linked.enabled() ||
            !valid(s.stage, XR_VIEW_STATE_POSITION_VALID_BIT | XR_VIEW_STATE_ORIENTATION_VALID_BIT)) { return {}; }
        m_claimed = s.serial;
        return desktop(scene);
    }
private:
    static DesktopMirror desktop(const Scene& scene) {
        DesktopMirror result{scene.target, scene.sample.epoch, scene.sample.frame,
            {scene.display_rect(0), scene.display_rect(1)}, {scene.display_rect(2), scene.display_rect(3)}};
        // The aligned grid has no additional center density. Do not let
        // one-pixel crop rounding turn desktop blending on and off with gaze.
        if (scene.baseball_windows) { result.focus = {}; }
        for (unsigned i=0;i<4;++i) { result.fovs[i] = scene.sample.stage[i].fov; }
        return result;
    }
    void invalidate_locked() {
        ++m_storage;
        m_history = {};
        m_baseball.reset();
        m_current = {};
        m_ready = {};
        m_pending = {};
        m_frames = {};
        m_probes = {};
    }
    Config m_config{};
    std::optional<Config> m_changed{};
    std::optional<Atlas> m_layout{}, m_next_layout{};
    std::optional<baseball::Plan> m_baseball;
    uint32_t m_width{}, m_height{};
    mutable std::mutex m_lock;
    std::array<Scene,4> m_frames{};
    std::array<temporal::Probe,4> m_probes{};
    Sample m_current{};
    std::optional<Scene> m_pending;
    std::optional<Ready> m_ready;
    uint64_t m_storage{1}, m_sequence{}, m_claimed{}, m_ticket{};
    uintptr_t m_scene{}, m_player{};
    Target m_target{};
    HistoryRotation m_history{};
    XrSwapchain m_bound_chain{};
    uint32_t m_image{};
    XrTime m_last_time{}, m_last_sample{};
};

// The loading screen can Present on its own while the game thread is
// blocked in LoadMap. Never extend the allowance by sampling a new tick.
struct LoadGap {
    using Time = std::chrono::steady_clock::time_point;
    Time frozen{};
    static constexpr bool eligible(Time tick, Time now) {
        return tick > Time{} && tick <= now && now - tick >= std::chrono::milliseconds(50) &&
            now - tick < std::chrono::seconds(90);
    }
    bool hold(Time tick, Time now) {
        if (!eligible(tick, now)) { return false; }
        if (frozen == Time{}) { frozen = tick; }
        return frozen == tick;
    }
};

struct Recovery {
    static constexpr unsigned limit = 16;
    static constexpr XrDuration budget = 350'000'000; // 350 ms on the OpenXR clock
    unsigned consecutive{};
    XrTime first_miss{};
    bool startup_complete{};
    bool cold_planar{};
    LateRender first_late{};
    uint8_t warm_frames{};
    bool final_attempt{};
    LoadGap slate_gap{};
    XrTime last_loading_ui{};
    // Called only for an accepted full, binocular game UI layer with
    // no render-frame ticket. An overlay or a rejected scene is not proof.
    bool pause_slate(LoadGap::Time tick, LoadGap::Time now) {
        return (warm_frames == limit || slate_gap.frozen != LoadGap::Time{}) &&
            !final_attempt && slate_gap.hold(tick, now);
    }
    bool load_candidate() const { return warm_frames == limit && consecutive < 2; }
    bool post_load_candidate(XrTime now) const {
        return last_loading_ui > 0 && now > last_loading_ui && now-last_loading_ui <= 5'000'000'000 &&
            warm_frames == limit && consecutive < 3 && !final_attempt;
    }
    // A success between late frames resets the consecutive timeout, allowing
    // visible blinking indefinitely. Count only proved timing misses after
    // the first projection, not a hidden frame, a movie, or missing resources.
    uint8_t samples{}, late{};
    bool primed{}, overloaded{};
    bool repeated_lateness(bool visible, bool submitted, bool missed_pose) {
        if (!visible) {
            samples = late = 0;
            primed = overloaded = false;
            return false;
        }
        if (!primed) { primed = submitted; return false; }
        if (!submitted && !missed_pose) { return false; }
        if (!submitted) { ++late; }
        if (++samples < 16) { return false; }
        const bool previous = overloaded;
        overloaded = late >= 3;
        samples = late = 0;
        return previous && overloaded;
    }
    // Tick only after retiring a begun frame. Paused/hidden frames don't count.
    bool failed(bool visible, bool submitted, XrTime predicted, bool startup_echo = false, bool planar_echo = false,
                const LateRender* late_render = nullptr, bool slate_only = false, bool track_resume = false) {
        if (slate_only || !visible) {
            last_loading_ui = visible && slate_only && track_resume && slate_gap.frozen != LoadGap::Time{} ? predicted : 0;
        }
        if (!slate_only) { slate_gap = {}; }
        if (submitted || !visible || slate_only) {
            if (!visible || slate_only) { warm_frames = 0; }
            else if (warm_frames < limit) { ++warm_frames; }
            final_attempt = false;
            consecutive = 0;
            first_miss = 0;
            cold_planar = false;
            startup_complete |= submitted;
            return false;
        }
        if (!first_miss && predicted > 0) { first_miss = predicted; }
        const bool resuming = post_load_candidate(predicted);
        if (consecutive < limit) { ++consecutive; }
        if (consecutive >= limit || final_attempt) { return true; }
        if (consecutive == 1) { first_late = late_render ? *late_render : LateRender{}; }
        else if (last_loading_ui) {
            first_late = resuming && late_render && late_render->follows(first_late) ? *late_render : LateRender{};
        }
        // First-use planar PSOs can stall a proved four-view render across
        // the first deadline. Spend the same two startup budgets measured
        // from the ORIGINAL miss. Never refresh the clock on this path.
        if (!startup_complete && startup_echo && planar_echo && first_miss > 0 && predicted >= first_miss) {
            cold_planar = true;
            startup_complete = true;
        }
        if (first_miss > 0 && predicted >= first_miss &&
            predicted - first_miss >= (cold_planar ? 2*budget : budget)) {
            // On 5.4 a proven Slate load can be followed by three consecutive
            // complete but late renders. Spend one fresh attempt, once per
            // load. Never renew the clock or authorize any of the late poses.
            const bool resume = resuming && consecutive >= 2 && first_late.epoch &&
                predicted - first_miss <= 2*budget;
            const bool legacy = !last_loading_ui && consecutive == 2 && warm_frames == limit && late_render &&
                predicted - first_miss <= 2'000'000'000 && late_render->follows(first_late);
            if (startup_complete && !cold_planar && (resume || legacy)) {
                last_loading_ui = 0;
                final_attempt = true;
                warm_frames = 0;
                return false;
            }
            return true;
        }
        // The replacement viewport first has to prove a Native pair. Only
        // the first matching four-view echo can restart the clock, never
        // after timeout, and never reset the hard visible-frame limit.
        if (!startup_complete && startup_echo && first_miss > 0 && predicted >= first_miss) {
            first_miss = predicted;
            startup_complete = true;
        }
        return false;
    }
};

// The layer is the sole size authority when it advertises the event.
// Otherwise the pilot can temporarily reduce the two pairs independently.
struct ViewChanges {
    bool enabled{}; // immutable after instance publication
#if defined(UEVR_QV_CLIENT_PREVIEW)
    std::atomic<uint64_t> updates{};
#endif
    std::atomic<bool> pending{};
    std::atomic<ViewUpdate> result{};
    std::atomic<ViewScale> requested{}, applied{};
    std::chrono::steady_clock::time_point next_poll{}; // presentation owner only
    unsigned attempts{};

    void reset() {
        pending.store(false);
        requested.store(ViewScale{});
        applied.store(ViewScale{});
        result.store(ViewUpdate::none);
        next_poll = {};
        attempts = 0;
    }
    void observe(const XrEventDataBuffer& event, XrSystemId system) {
        if (enabled && view_change_for(event, system)) { pending.store(true); }
    }
    bool request(ViewScale scale) {
        if (enabled || !scale.valid() || pending.load()) { return false; }
        requested.store(scale);
        pending.store(true);
        return true;
    }
    bool due() const {
        return pending.load() && (!enabled || std::chrono::steady_clock::now() >= next_poll);
    }
    void complete(ViewUpdate status) {
        if (!enabled && (status == ViewUpdate::applied || status == ViewUpdate::unchanged)) {
            applied.store(requested.load());
        }
        if (enabled) { next_poll = std::chrono::steady_clock::now() + std::chrono::seconds(1); }
        attempts = 0;
        result.store(status);
#if defined(UEVR_QV_CLIENT_PREVIEW)
        ++updates;
#endif
        pending.store(false);
    }
    // Caller holds the event lease and has closed the previous XR frame.
    ViewUpdate apply(Journal& journal, const Runtime& api, XrInstance instance, XrSystemId system,
                     uint32_t width, uint32_t height) {
        if (!pending.load()) { return ViewUpdate::none; }
        const auto cfg = enabled ? query(api, instance, system) : std::nullopt;
        const auto status = (enabled && !cfg) ? ViewUpdate::invalid :
            journal.resize(width, height, cfg ? &*cfg : nullptr, requested.load());
        complete(status);
        return status;
    }
};

struct Session {
    Switch change{};
    ViewChanges view_changes{};
    NativeReturn native_return{};
    std::atomic<bool> borrowed{};
    std::atomic<bool> missed_deadline{};
    unsigned drain_attempts{};
    Forecast clock{};
    Recovery recovery{};
    Lifecycle lifecycle{};
    XrInstance prepared_instance{};
    XrSystemId prepared_system{};
    // UE5.4 can create the XR instance before the SDK knows the console ABI.
    // Only the game-thread Native Draw can publish these settings, once.
    std::atomic<bool> settings_pending{};
    bool shared_exposure{}; // immutable once settings_ready()
    bool linked52{}; // immutable; only with a verified UE5.2 builder
    bool legacy427{}; // immutable; verified one-based four-pass renderer
    bool slate_load{}; // immutable capability; each UI-only Present still needs a receipt
    LoadGap return_gap{}; // presentation thread only
    temporal::Config temporal_config{};
    bool settings_ready() const { return !settings_pending.load(std::memory_order_acquire); }
    bool publish_deferred(const temporal::Config& config, bool shared) {
        if (settings_ready() || !config.adapter || !config.adapter->deferred_settings() ||
            !config.image || !config.can_check_views() || !config.requires_echo()) { return false; }
        temporal_config = config;
        shared_exposure = shared;
        settings_pending.store(false, std::memory_order_release);
        return true;
    }
    temporal::Layout last_layout{}; // game thread only
    Journal journal{};
    bool candidate{};
    std::atomic<bool> suspended{};
    PairProof verified_pair{};
    // 5.3.2 can hand off its first packed SRV while only the left half
    // has been drawn. Defer that handoff once if Draw hasn't proved a
    // pair yet. Never wait for hook discovery, or re-arm on a live switch.
    std::atomic<bool> cold_native_target{};
    bool defer_initial_scene(const NativeCopy& copy) {
        if (!cold_native_target.load(std::memory_order_relaxed) || copy.owner != &verified_pair) { return false; }
        return cold_native_target.exchange(false, std::memory_order_relaxed) && !copy.ticket;
    }
    std::atomic<unsigned> submits{}, withheld{}, reconfirmed{}, movies{};
    bool native_return_expired(LoadGap::Time tick, LoadGap::Time now) {
        // Don't spend the Native return budget on a frozen game tick.
        // The render-thread pair, target and generation are still required.
        if (slate_load && return_gap.hold(tick, now)) { return false; }
        return ++drain_attempts > 600;
    }
    bool active() const { return lifecycle.active(); }
    bool using_linked52() const {
        return linked52 && active() && !suspended.load() && change.phase() == Change::idle;
    }
    bool native_controls_available() const {
        return change.phase() == Change::idle && !suspended.load() && !active() && !native_return.ticket();
    }
    bool request_quad(bool recheck_native) {
        if (!settings_ready() || !native_controls_available() || borrowed.load() || !verified_pair.ready()) { return false; }
        // A menu can pass the pilot and then change the renderer settings
        // on level load. Only a new Draw and a new submission may authorize
        // the switch. Do not call engine CVar getters under XR locks.
        if (recheck_native || temporal_config.requires_echo()) { verified_pair.retire(); }
        return change.request(true);
    }
    bool awaiting_native_check() {
        if (change.phase() != Change::to_quad || verified_pair.ready()) { return false; }
        // Presentation thread only. Cancel rather than arm a delayed switch
        // if the user later resolves a blocker or the game resumes drawing.
        if (drain_attempts >= 16) {
            change.leaving(false);
            drain_attempts = 0;
        }
        return true;
    }
    bool begin_native_resize() {
        if (!native_controls_available()) { return false; }
        // A Draw that began before the resize cannot prove the replacement target.
        verified_pair.retire();
        return true;
    }
    // Caller holds the input lease. Never lend a replaceable four-view
    // session: a client retaining it could prevent even the safety return.
    bool lend_native_handle() {
        if (!native_controls_available()) { return false; }
        borrowed.store(true);
        return true;
    }
    void stop() {
        lifecycle.stop();
        journal.reset();
        recovery = {};
        verified_pair.retire();
    }
};

} // namespace uevr::quadview
