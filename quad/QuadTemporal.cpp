#include <type_traits>
#include "QuadLinkCommon.hpp"
#include "Quad427Optics.hpp"
#include "Quad544.hpp"
#include "QuadTemporal.hpp"

namespace uevr::quadview::temporal {
namespace {
using linked_detail::Array;
using linked_detail::field;

// Only for independently verified Views/AllViews layouts. Unreal builds
// the prefix from FViewInfo copies; never compare renderer pointers with
// game-thread views or follow any trailing scene captures.
bool main_views(uintptr_t family, const Array& views, int count, bool renderer, uintptr_t& prefix) {
    if (!indexed::aligned(family,0x20) || (count!=2 && count!=4) ||
        views.count!=count || views.capacity<count || !indexed::aligned(views.data,0)) { return false; }
    const auto end = [](const Array& a) { return a.data+uintptr_t(a.capacity)*sizeof(uintptr_t); };
    if (end(views)<=views.data) { return false; }
    const auto all = field<Array>(family+0x18);
    if (renderer ? (all.count<count || all.count>16) : all.count!=0) { return false; }
    prefix = renderer ? all.data : views.data;
    if (!all.data) { return !renderer && !all.capacity; }
    if (!indexed::aligned(all.data,0) || all.capacity<=0 || all.capacity<all.count) { return false; }
    return end(all)>all.data && (end(views)<=all.data || end(all)<=views.data);
}

bool main_view(const EngineAdapter& a, uintptr_t family, uintptr_t prefix, uintptr_t view, int i, bool renderer) {
    const auto cut = view+a.temporal_cut;
    if (field<uint8_t>(cut+13)!=uint8_t(renderer)) { return false; }
    if (!a.indexed_all_views()) { return !field<uint8_t>(cut+14); }
    // UE5.4.4 inserts CustomRenderPass between bIsViewInfo and bIsSceneCapture.
    if (field<uintptr_t>(cut+20) || field<uint8_t>(cut+28) ||
        field<uintptr_t>(view+a.family_offset)!=family) { return false; }
    return field<uintptr_t>(prefix+i*sizeof(uintptr_t))==view;
}
}

// At BeginRenderViewFamily UE still owns these game-thread views. On a
// layout change ask UE to discard history via its normal one-frame cut,
// never clear a view state, alter matrices or write a render-thread copy.
bool prepare_views(const Config& config, Layout& previous, const Layout& next,
                   const std::array<uintptr_t,4>& views, int count) {
    using namespace linked_detail;
    if (!config.can_check_views() ||
        !next.resource || !next.viewport || !next.scene || count != (next.epoch ? 4 : 2)) { return false; }
    const auto& a = *config.adapter;
    const bool reset = config.enabled() && previous.needs_cut(next);
    // Unreal centers its vignette on each sub-view, producing an artificial
    // dark rim inside the wide image. Leave Native, grain and exposure alone.
    const bool quad_lens = count == 4 && a.image == Image::shipping544;
    __try {
        WriteRegion region{};
        bool clear_lens[4]{};
        uintptr_t family{}, prefix{};
        if (a.indexed_all_views()) {
            if (!indexed::aligned(views[0],a.family_offset)) { return false; }
            family=field<uintptr_t>(views[0]+a.family_offset);
            if (!indexed::aligned(family,0x20) || !main_views(family,field<Array>(family+8),count,false,prefix)) { return false; }
        }
        for (int i=0;i<count;++i) {
            const auto v = views[i];
            for (int j=0;j<i;++j) {
                if (views[j] == v || next.states[j] == next.states[i]) { return false; }
            }
            if (!indexed::aligned(v,a.temporal_cut+28) || !next.states[i] ||
                field<uintptr_t>(v+a.state_offset) != next.states[i] ||
                (config.enabled() && field<uint8_t>(v+a.temporal_jitter) != 1) ||
                field<uint8_t>(v+a.temporal_cut) > 1 ||
                !main_view(a,family,prefix,v,i,false) ||
                (reset && !region.covers(v+a.temporal_cut,1))) { return false; }
            if (quad_lens) {
                const auto intensity = field<float>(v+shipping544::vignette);
                if (!(intensity >= 0.f && intensity <= 1.f)) { return false; }
                clear_lens[i] = intensity != 0.f;
                if (clear_lens[i] && !region.covers(v+shipping544::vignette,sizeof(float))) { return false; }
            }
        }
        if (quad_lens) {
            for (int i=0;i<count;++i) {
                if (clear_lens[i]) { assign<float>(views[i]+shipping544::vignette,0.f); }
            }
        }
        if (!config.enabled()) { return true; }
        if (reset) {
            for (int i=0;i<count;++i) { assign<uint8_t>(views[i]+a.temporal_cut,1); }
        }
        previous = next;
        return true;
    } __except(EXCEPTION_EXECUTE_HANDLER) { return false; }
}

// BeginRenderViewFamily extensions can install a custom upscaler *after*
// our game-thread check. Inspect only the live private copy, not saved views.
Echo renderer(const Config& config, uintptr_t family) {
    using namespace linked_detail;
    const auto* a = config.adapter;
    if (!config.can_check_views() ||
        !indexed::aligned(family,a->screen_percentage+32)) { return {}; }
    __try {
        const bool legacy = a->legacy_passes();
        const auto views = field<Array>(family+(legacy ? 0 : 8));
        const auto slots = field<std::array<uintptr_t,4>>(family+a->screen_percentage);
        if ((views.count != 2 && views.count != 4) || !indexed::aligned(views.data,32) ||
            views.capacity < views.count || slots[1] || slots[2] || slots[3]) { return {}; }
        uintptr_t prefix{};
        if (a->indexed_all_views() && !main_views(family,views,views.count,true,prefix)) { return {}; }
        bool post_scale{};
        if (legacy) {
            // The legacy driver can apply a multiplier after r.ScreenPercentage.
            // Read only its verified render-family copy, never a game-thread pointer.
            if (!config.image || !indexed::aligned(slots[0],24)) { return {}; }
            const auto driver = field<indexed::FixedDriver>(slots[0]);
            if (driver.table <= config.image || driver.table-config.image != a->legacy_percentage_table ||
                driver.family != family || driver.fraction != 1.f || driver.upper != 1.f ||
                field<float>(family+0xa4) != 1.f) { return {}; }
            const auto flag = field<uint8_t>(slots[0]+24);
            if (flag > 1) { return {}; }
            post_scale = flag != 0;
        } else if (!indexed::fixed_output(*a,config.image,family,slots[0],[](uintptr_t p,auto& dst) {
                dst = field<std::remove_reference_t<decltype(dst)>>(p);
                return true;
            })) { return {}; }
        const auto resolve = legacy ? shipping427::aa_offset : a->pair_layout().resolve;
        Echo echo{};
        for (int i=0;i<views.count;++i) {
            const auto v = field<uintptr_t>(views.data+8*i);
            if (!indexed::aligned(v,resolve) || (!a->indexed_all_views() && field<uintptr_t>(v+a->family_offset)!=family) ||
                (legacy ? field<int32_t>(v+a->pass_offset)!=i+1 : !field<indexed::ViewIdentity>(v+a->pass_offset).matches(i)) ||
                (post_scale && field<float>(v+0x13b8)!=100.f) ||
                (config.enabled() && field<uint8_t>(v+a->temporal_jitter)!=1) ||
                !main_view(*a,family,prefix,v,i,true) ||
                !field<indexed::Resolve>(v+resolve).matches(config.aa)) { return {}; }
            const auto rect = field<std::array<int32_t,4>>(v+a->unconstrained_offset);
            if (rect[0]<0 || rect[1]<0 || rect[2]<=rect[0] || rect[3]<=rect[1] ||
                rect!=field<std::array<int32_t,4>>(v+a->constrained_offset)) { return {}; }
            echo.tiles[i] = {uint32_t(rect[0]),uint32_t(rect[1]),uint32_t(rect[2]-rect[0]),uint32_t(rect[3]-rect[1])};
            echo.states[i] = field<uintptr_t>(v+a->state_offset);
            const auto cut = field<uint8_t>(v+a->temporal_cut);
            if (cut > 1 || !echo.states[i]) { return {}; }
            echo.cuts += cut;
        }
        echo.count = unsigned(views.count);
        return echo;
    } __except(EXCEPTION_EXECUTE_HANDLER) { return {}; }
}
} // namespace uevr::quadview::temporal
