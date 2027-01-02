#include <Windows.h>

#include <atomic>
#include <cstring>
#include <mutex>
#include <safetyhook.hpp>
#include <sdk/DiscoveryMemory.hpp>
#include <spdlog/spdlog.h>
#include <utility/Module.hpp>

#include "QuadImage.hpp"
#include "Quad427Planar.hpp"
#include "Quad542Planar.hpp"
#include "QuadDraw.hpp"
#include "QuadPlanar.hpp"

namespace uevr::quadview {
namespace {
using namespace planar;
using Sites = PlanarSites;
constexpr Sites dev58{0x7962f80,0x7968470,0x7538b30,0x7995ba0,0x7998c73,0x7540a6a};
constexpr Sites dev59{0x77f6740,0x77fbd60,0x73bad40,0x7829bc0,0x782cd12,0x73c2c9a};
constexpr Sites ship59{0x3bf6340,0x3bf97a0,0x39e4b90,0x3c0e160,0x3c10c3e,0x366da8d,0x36837ea};

// Private ABI: use only with a verified renderer and Draw/Ctor witnesses.
// Reject alternate dispatchers and previously patched entries.
bool matches(uintptr_t base, const Sites& s, const EngineAdapter& adapter) {
    using image_contract::witness;
    const auto image = adapter.image;
    const auto mem = sdk::discovery::process_memory();
    const auto read = [&](uintptr_t p, auto& v) {
        return sdk::discovery::executable_image(nullptr,p,sizeof(v)) && mem.load(p,v);
    };
    int32_t delta{};
    const auto calls_visibility = [&](uintptr_t site) {
        return witness(read,base+site,{0xe8}) && read(base+site+1,delta) &&
            int64_t(site)+5+delta == int64_t(s.visible);
    };
    if (image == Image::shipping542) {
        const auto code = [&](uintptr_t p, auto& dst) { return read(base+p,dst); };
        return shipping542::PlanarProbe::matches(s,code);
    }
    if (adapter.legacy_passes()) {
        if (!s.construct || !s.destroy || !s.visible || !s.uniform || !s.store || !s.check ||
            !calls_visibility(s.check)) { return false; }
        const auto code = [&](uintptr_t p, auto& dst) { return read(base+p,dst); };
        const bool folded = adapter.direct.inlined_checked;
        const bool padded = adapter.legacy_device_offset == 0xb28;
        const auto match = [&](uint32_t ctor) {
            return shipping427::PlanarProbe::matches(s,folded,padded,ctor,folded ? 0x187 : 0x184,code);
        };
        return match(0x58a) || (folded && !padded && match(0x5ba));
    }
    // In Shipping the extra assertion inside RenderDeferredPlanarReflections
    // is compiled out. Verify both real compose call sites instead.
    const bool early = image == Image::shipping57;
    if (image == Image::shipping59 || early) {
        const auto stack_lo = uint8_t(early ? 0x20 : 0xd0);
        const auto stack_hi = uint8_t(early ? 0xe0 : 0xde);
        const auto family = uint8_t(early ? 0xb8 : 0xc0);
        const auto views = uint8_t(family + 8), count = uint8_t(family + 16);
        const auto capture_lo = uint8_t(early ? 0xed : 0xad), capture_hi = uint8_t(early ? 0x11 : 0x12);
        const auto eye = uint8_t(early ? 0xd4 : 0x84), slot = uint8_t(early ? 0xdc : 0x1c);
        const auto page = uint8_t(early ? 0x0d : 0x0e);
        return witness(read,base+s.construct,{
            0x48,0x89,0x5c,0x24,0x18,0x55,0x56,0x57,0x41,0x54,0x41,0x55,0x41,0x56,0x41,0x57,
            0x48,0x8d,0xac,0x24,stack_lo,stack_hi,0xff,0xff}) &&
            witness(read,base+s.construct+(early ? 0xd3 : 0xd6),{0x48,0x8d,0x8f,family,0,0,0}) &&
            witness(read,base+s.destroy,{
                0x48,0x89,0x5c,0x24,8,0x48,0x89,0x6c,0x24,0x10,0x48,0x89,0x74,0x24,0x18,0x57,0x48,0x83,0xec,0x20}) &&
            witness(read,base+s.visible,{
                0x48,0x89,0x5c,0x24,0x20,0x55,0x48,0x81,0xec,0x80,0,0,0,0x80,0xba,capture_lo,capture_hi,0,0,0}) &&
            witness(read,base+s.visible+0x2d,{0x48,0x8b,0x91,views,0,0,0,0x48,0x63,0x81,count,0,0,0}) &&
            witness(read,base+s.visible+0x5e,{0x41,0x83,0xf8,2}) &&
            s.check && s.second && s.check != s.second && calls_visibility(s.check) && calls_visibility(s.second) &&
            witness(read,base+s.uniform,{
                0x4c,0x8b,0xdc,0x55,0x41,0x55,0x41,0x56,0x49,0x8d,0xab,0x48,0xfd,0xff,0xff,
                0x48,0x81,0xec,0xa0,3,0,0}) &&
            witness(read,base+s.store,{
                0x41,0x8b,0x85,eye,page,0,0,0x83,0xf8,0xff,0x4c,0x8b,0xa4,0x24,0x80,3,0,0,
                0x41,0x0f,0x44,0xc7,0x41,0x89,0x86,slot,page,0,0});
    }
    const bool newer = image == Image::development59;
    const auto eye = uint8_t(newer ? 0x84 : 0x74);
    const auto capture = uint8_t(newer ? 0xad : 0x9d);
    const auto stack = uint8_t(newer ? 0x80 : 0xa0);
    const auto frame = uint8_t(newer ? 0x80 : 0x60);
    return witness(read,base+s.construct,{
        0x48,0x89,0x5c,0x24,0x18,0x55,0x56,0x57,0x41,0x54,0x41,0x55,0x41,0x56,0x41,0x57,
        0x48,0x8d,0xac,0x24,stack,0xd1,0xff,0xff,0xb8,frame,0x2f,0,0}) &&
        witness(read,base+s.construct+0x156,{0x48,0x8d,0x8f,0xc0,0,0,0}) &&
        witness(read,base+s.destroy,{
            0x48,0x89,0x5c,0x24,0x10,0x48,0x89,0x6c,0x24,0x18,0x56,0x57,0x41,0x56,0x48,0x83,0xec,0x20}) &&
        witness(read,base+s.visible,{
            0x40,0x55,0x56,0x48,0x81,0xec,0x98,0,0,0,0x80,0xba,capture,0x12,0,0,0,0x48,0x8b,0xf2,0x48,0x8b,0xe9}) &&
        witness(read,base+s.visible+0x2a,{0x48,0x8b,0x89,0xc8,0,0,0,0x48,0x63,0x85,0xd0,0,0,0}) &&
        witness(read,base+s.visible+0x5b,{0x41,0x83,0xf8,2}) &&
        calls_visibility(s.check) &&
        witness(read,base+s.uniform,{
            0x4c,0x8b,0xdc,0x55,0x41,0x55,0x41,0x56,0x49,0x8d,0xab,0x58,0xf9,0xff,0xff,
            0x48,0x81,0xec,0x90,7,0,0}) &&
        witness(read,base+s.store,{
            0x41,0x8b,0x85,eye,0x0e,0,0,0x83,0xf8,0xff,0x4c,0x8b,0xa4,0x24,0x70,7,0,0,
            0x41,0x0f,0x44,0xc7,0x41,0x89,0x86,0x1c,0x0e,0,0});
}

std::atomic_bool installed{}, observed_pair{}, conflict{};
std::atomic_uint registered{};
std::mutex table_mutex;
Owners owners;
safetyhook::InlineHook construct_hook, destroy_hook, visible_hook, uniform_hook;

template<class T> T field(uintptr_t p) {
    T value;
    std::memcpy(&value,reinterpret_cast<const void*>(p),sizeof(value));
    return value;
}

// Only called synchronously on the object just returned from its real
// constructor. Never follow a game-thread pointer saved by an earlier frame.
bool identify(const Draw& d, Family& f, uintptr_t owner, int offset) {
    const auto& a = *d.adapter;
    const auto family = f.renderer + (a.direct.dxgi_return ? 0xb8 : 0xc0);
    const bool linked = d.focus_source != 0;
    const int count = f.pair || linked ? 2 : 4;
    __try {
        if (a.image == Image::shipping542) {
            return !linked && !offset && shipping542::identify(f, owner, d.viewport, d.scene.render_scene,
                d.source_views, d.histories, [](uintptr_t p, auto type) { return field<decltype(type)>(p); });
        }
        if (a.legacy_passes()) {
            return !linked && !offset && shipping427::identify(f, owner, d.viewport, d.scene.render_scene,
                d.source_views, d.histories, [](uintptr_t p, auto type) { return field<decltype(type)>(p); });
        }
        // Views, AllViews, ViewMode, RenderTarget, RenderTargetDepth, Scene.
        // Both families must still describe the verified main viewport.
        const auto source = field<uintptr_t>(owner+8);
        const auto data = field<uintptr_t>(family+8);
        if (!source || !data || source == data || !d.viewport || !d.scene.render_scene ||
            field<int>(owner+16) != count || field<int>(owner+20) < count ||
            field<int>(family+16) != count || field<int>(family+20) < count ||
            field<uintptr_t>(owner+0x30) != d.viewport || field<uintptr_t>(family+0x30) != d.viewport ||
            field<uintptr_t>(owner+0x40) != d.scene.render_scene ||
            field<uintptr_t>(family+0x40) != d.scene.render_scene) { return false; }
        if (linked && (field<uint8_t>(family+0xb0) != (offset ? 1 : 0) ||
            field<uintptr_t>(family+0x160) == field<uintptr_t>(owner+0x160) ||
            !field<uintptr_t>(family+0x160))) { return false; }
        for (int i=0; i<count; ++i) {
            const auto view = field<uintptr_t>(data+i*sizeof(uintptr_t));
            const auto logical = offset+i;
            if (!view || field<uintptr_t>(source+i*sizeof(uintptr_t)) != d.source_views[logical] ||
                field<uintptr_t>(view+a.family_offset) != family ||
                field<uintptr_t>(view+a.state_offset) != d.histories[logical] ||
                field<int>(view+a.eye_offset) != i ||
                field<int>(view+a.pass_offset) != ((f.pair || linked) && i ? a.secondary_pass : a.primary_pass)) {
                return false;
            }
            for (auto original : d.source_views) { if (view == original) { return false; } }
            if (linked) {
                const auto& r = d.scene.layout[logical];
                const std::array<int32_t,4> rect{int32_t(r.x),int32_t(r.y),int32_t(r.x+r.w),int32_t(r.y+r.h)};
                if (field<int>(view+0xdd8) != 0 ||
                    field<std::array<int32_t,4>>(view+a.unconstrained_offset) != rect ||
                    field<std::array<int32_t,4>>(view+a.constrained_offset) != rect ||
                    (d.session->shared_exposure && field<uintptr_t>(view+a.exposure_offset) != d.histories[0]) ||
                    d.physical_eye(field<std::array<double,3>>(view+a.origin_offset)) != uint64_t(i+1)) { return false; }
            }
            f.views[i] = view;
        }
        return true;
    } __except(EXCEPTION_EXECUTE_HANDLER) { return false; }
}

// This is inside the game-thread constructor, after UE has copied its
// views and before it queues the renderer. Never edit the LocalPlayer's
// originals, the wide pair, or State (temporal history).
bool match_legacy_exposure(const Draw& d, const Family& f) {
    using namespace shipping427;
    const int n = f.pair ? 2 : 4;
    const auto plan = exposure_plan(n, d.histories, d.legacy_owners);
    if (plan == Exposure::reject || !d.adapter->legacy_optics) { return false; }
    __try {
        for (int i=0; i<n; ++i) {
            if (field<Resolve>(f.views[i]+aa_offset) != d.resolved ||
                field<uintptr_t>(f.views[i]+exposure_owner) != d.legacy_owners[i]) { return false; }
        }
        if (plan == Exposure::pair_focus) {
            auto* reader = reinterpret_cast<uintptr_t*>(f.views[3]+exposure_owner);
            if (uintptr_t(reader) % alignof(uintptr_t)) { return false; }
            *reader = d.histories[2];
        }
        return true;
    } __except(EXCEPTION_EXECUTE_HANDLER) { return false; }
}

void* construct(void* self, const void* family, void* hit_proxy) {
    auto* result = construct_hook.unsafe_call<void*>(self, family, hit_proxy);
    auto* d = draw;
    if (!d || d->focus_source || !d->verified || d->failed || d->renderer_verified || !d->planar_family ||
        d->planar_family != reinterpret_cast<uintptr_t>(family) || !self || result != self || hit_proxy) {
        return result;
    }
    Family f{.renderer=reinterpret_cast<uintptr_t>(self), .pair=!d->building()};
    if (!identify(*d, f, d->planar_family,0)) { return result; }
    if (d->adapter->legacy_passes() && d->session->shared_exposure &&
        !match_legacy_exposure(*d, f)) { return result; }
    const bool planar = installed.load();
    if (planar && (!f.pair || !observed_pair.load())) {
        std::lock_guard guard(table_mutex);
        if (!owners.add(f)) { return result; }
        registered.fetch_add(1, std::memory_order_release);
    }
    d->scene.planar_copies = planar && !f.pair;
    d->renderer_verified = f.pair || d->session->journal.publish(d->scene);
    return result;
}

void destroy(void* self) {
    if (registered.load(std::memory_order_acquire)) {
        Family f;
        {
            std::lock_guard guard(table_mutex);
            f = owners.retire(reinterpret_cast<uintptr_t>(self));
            if (f.renderer) { registered.fetch_sub(1, std::memory_order_release); }
        }
        // Require both original eye slots and the real visibility query on
        // the same completed Native renderer before offering a live switch.
        if (f.pair && f.uniform_mask == 3 && f.visibility_mask == 3 && !observed_pair.exchange(true)) {
            SPDLOG_INFO("[QuadViews] Verified Native renderer copies, planar visibility and both uniform slots");
        }
        if (f.renderer && !f.pair) {
            static std::atomic_flag once{};
            if (!once.test_and_set()) {
                SPDLOG_INFO("[QuadViews] Retired Quad renderer: planar visibility mask={}, uniform mask={}",
                    unsigned(f.visibility_mask), unsigned(f.uniform_mask));
            }
        }
    }
    destroy_hook.unsafe_call<void>(self);
}

bool visible(const void* self, const void* view) {
    const void* representative = view;
    if (registered.load(std::memory_order_acquire)) {
        std::lock_guard guard(table_mutex);
        representative = reinterpret_cast<const void*>(owners.visibility_view(
            reinterpret_cast<uintptr_t>(self), reinterpret_cast<uintptr_t>(view)));
    }
    // UE still tests the real capture, scene and wide frustum. Focus is
    // contained in its same-eye wide view. Never force visibility true.
    return visible_hook.unsafe_call<bool>(self, representative);
}

template<size_t Slot>
void remap_uniform(const void* view, void* output) {
    if (!output || !registered.load(std::memory_order_acquire)) { return; }
    // FViewInfo wrote this word in this invocation. Never touch a history,
    // the FSceneView eye index, the projection, or an uploaded GPU buffer.
    const auto slot = reinterpret_cast<uintptr_t>(output) + Slot;
    std::lock_guard guard(table_mutex);
    if (auto eye = owners.physical_slot(reinterpret_cast<uintptr_t>(view), [slot] { return field<uint32_t>(slot); })) {
        std::memcpy(reinterpret_cast<void*>(slot), &*eye, sizeof(*eye));
    }
    // A different writer/slot on a proved owner invalidates this adapter.
    // Withhold submission and return to Native; let live renderers retire.
    if (owners.conflict) { conflict.store(true, std::memory_order_release); }
}

template<size_t Slot>
void uniform(const void* view, const void* matrices, const void* previous, void* bounds, int num, void* output) {
    uniform_hook.unsafe_call<void>(view, matrices, previous, bounds, num, output);
    remap_uniform<Slot>(view,output);
}

// UE4 passes FSceneRenderTargets before the two view matrices. Preserve
// the real seven-argument ABI, including the stack-passed output.
void uniform427(const void* view, void* targets, const void* matrices, const void* previous,
                void* bounds, int num, void* output) {
    uniform_hook.unsafe_call<void>(view, targets, matrices, previous, bounds, num, output);
    remap_uniform<0xc5c>(view,output);
}

bool install(const EngineAdapter& adapter, bool planar) {
    const auto image = adapter.image;
    Sites s{};
    switch (image) {
    case Image::shipping427:
    case Image::shipping542:
    case Image::shipping57: s = adapter.planar; break;
    case Image::shipping59: s = ship59; break;
    case Image::development59: s = dev59; break;
    case Image::development58: s = dev58; break;
    default: return false;
    }
    const auto base = reinterpret_cast<uintptr_t>(utility::get_executable());
    const auto on_uniform = image == Image::shipping542 ? &uniform<shipping542::uniform_slot> :
        image == Image::shipping57 ? &uniform<0xddc> : &uniform<0xe1c>;
    if (!matches(base,s,adapter)) { return false; }
    const auto prepare = [&](auto& hook, uintptr_t rva, auto callback) {
        hook = safetyhook::create_inline(reinterpret_cast<void*>(base+rva), callback, safetyhook::InlineHook::StartDisabled);
        return bool(hook);
    };
    if (!planar) {
        return adapter.legacy_passes() && adapter.legacy_optics &&
            prepare(construct_hook,s.construct,&construct) && construct_hook.enable();
    }
    // Publish the producer last. A partial installation cannot authorize
    // anything; enabled consumers remain transparent without a producer.
    return prepare(destroy_hook,s.destroy,&destroy) &&
        (adapter.legacy_passes() ? prepare(uniform_hook,s.uniform,&uniform427) : prepare(uniform_hook,s.uniform,on_uniform)) &&
        prepare(visible_hook,s.visible,&visible) && prepare(construct_hook,s.construct,&construct) &&
        destroy_hook.enable() && uniform_hook.enable() && visible_hook.enable() && construct_hook.enable();
}
} // namespace

// A linked pair uses shader slots 0/1 directly. Prove renderer-owned
// copies in output order without registering either for slot remapping.
bool verify_builder_copy(const Draw& d, uintptr_t renderer, uintptr_t source, int offset) {
    Family f{.renderer=renderer, .pair=!d.building()};
    return renderer && source && d.adapter && d.adapter->image == Image::shipping57 &&
        (offset == 0 || offset == 2) && identify(d,f,source,offset);
}

bool install_renderer_adapter(const EngineAdapter& adapter, bool planar) {
    // Global clip plane support is a read-only project setting. A later
    // session cannot upgrade a constructor-only hook to a full planar hook.
    static const bool with_planar = planar;
    static const bool ok = install(adapter, with_planar);
    if (!ok || with_planar != planar) { return false; }
    installed.store(with_planar);
    return true;
}
bool planar_enabled() noexcept { return installed.load(); }
bool planar_ready() noexcept { return observed_pair.load(); }
bool planar_conflict() noexcept { return conflict.load(std::memory_order_acquire); }
} // namespace uevr::quadview
