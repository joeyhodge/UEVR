#include <type_traits>
#include "QuadLinkCommon.hpp"
#include "Quad427Optics.hpp"
#include "QuadTemporal.hpp"

namespace uevr::quadview::temporal {
namespace {
// The reviewed layouts have CursorPos and bIsGameView after bCameraCut.
constexpr uintptr_t view_info = 13, scene_capture = 14;
}

// At BeginRenderViewFamily UE still owns these game-thread views. On a
// layout change ask UE to discard history via its normal one-frame cut,
// never clear a view state, alter matrices or write a render-thread copy.
bool prepare_views(const Config& config, Layout& previous, const Layout& next,
                   const std::array<uintptr_t,4>& views, int count) {
    using namespace linked_detail;
    if (!config.supported() ||
        !next.resource || !next.viewport || !next.scene || count != (next.epoch ? 4 : 2)) { return false; }
    const auto& a = *config.adapter;
    const bool reset = previous.needs_cut(next);
    __try {
        for (int i=0;i<count;++i) {
            const auto v = views[i];
            for (int j=0;j<i;++j) {
                if (views[j] == v || next.states[j] == next.states[i]) { return false; }
            }
            if (!indexed::aligned(v,a.temporal_cut+16) || !next.states[i] ||
                field<uintptr_t>(v+a.state_offset) != next.states[i] ||
                field<uint8_t>(v+a.temporal_jitter) != 1 ||
                field<uint8_t>(v+a.temporal_cut) > 1 ||
                field<uint8_t>(v+a.temporal_cut+view_info) || field<uint8_t>(v+a.temporal_cut+scene_capture) ||
                (reset && !writable(v+a.temporal_cut,1))) { return false; }
        }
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
    if (!config.supported() ||
        !indexed::aligned(family,a->screen_percentage+32)) { return {}; }
    __try {
        const bool legacy = a->legacy_passes();
        const auto views = field<Array>(family+(legacy ? 0 : 8));
        const auto slots = field<std::array<uintptr_t,4>>(family+a->screen_percentage);
        if ((views.count != 2 && views.count != 4) || !indexed::aligned(views.data,32) ||
            views.capacity < views.count || slots[1] || slots[2] || slots[3]) { return {}; }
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
            if (!indexed::aligned(v,resolve) || field<uintptr_t>(v+a->family_offset)!=family ||
                (legacy ? field<int32_t>(v+a->pass_offset)!=i+1 : !field<indexed::ViewIdentity>(v+a->pass_offset).matches(i)) ||
                (post_scale && field<float>(v+0x13b8)!=100.f) ||
                field<uint8_t>(v+a->temporal_jitter)!=1 || field<uint8_t>(v+a->temporal_cut+view_info)!=1 ||
                field<uint8_t>(v+a->temporal_cut+scene_capture) ||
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
