#include <Windows.h>
#include <intrin.h>
#include <safetyhook.hpp>
#include <sdk/DiscoveryMemory.hpp>
#include <spdlog/spdlog.h>
#include <utility/Logging.hpp>
#include <utility/Module.hpp>
#include "QuadDraw.hpp"
#include "QuadLink52.hpp"

namespace uevr::quadview {
namespace {
using namespace linked_detail;
using linked52::Flags;
using Slots = std::array<uintptr_t,4>;
safetyhook::InlineHook builder;
linked52::Sites sites{};

bool driver_ok(const Draw& d, uintptr_t owner, uintptr_t driver) {
    return indexed::fixed_output(*d.adapter,d.image_base,owner,driver,
        [](uintptr_t p, auto& dst) { dst = field<std::remove_reference_t<decltype(dst)>>(p); return true; });
}

// Extensions run between the viewport callback and this builder. Check the
// current tile again and the renderer's private copy, without new page queries.
bool tile_ok(const Draw& d, uintptr_t view, int index) {
    if (!d.building()) { return true; }
    const auto& rect = d.scene.layout[index];
    const std::array<int32_t,4> expected{int32_t(rect.x),int32_t(rect.y),
        int32_t(rect.x+rect.w),int32_t(rect.y+rect.h)};
    if (field<std::array<int32_t,4>>(view+d.adapter->unconstrained_offset)!=expected ||
        field<std::array<int32_t,4>>(view+d.adapter->constrained_offset)!=expected ||
        d.physical_eye(field<std::array<double,3>>(view+d.adapter->origin_offset))!=uint64_t(1+(index&1))) { return false; }
    const auto matrix = field<Matrix>(view+d.adapter->projection_offset);
    for (size_t cell=0;cell<matrix.size();++cell) {
        if (!(std::abs(matrix[cell]-d.matrices[index][cell])<=0.00001)) { return false; }
    }
    return true;
}

// UE calls the builder after all extensions, so recheck the actual owner,
// interfaces, array and views here, not just in BeginRenderViewFamily.
bool source_ok(const Draw& d, uintptr_t owner) {
    const auto* tib = reinterpret_cast<const NT_TIB*>(NtCurrentTeb());
    if (!owner || owner != d.planar_family || owner%8 || owner < reinterpret_cast<uintptr_t>(tib->StackLimit) ||
        owner > reinterpret_cast<uintptr_t>(tib->StackBase)-0x128 || !d.viewport || !d.scene.render_scene) { return false; }
    __try {
        const auto views = field<Array>(owner+8);
        const auto slots = field<Slots>(owner+0xf0);
        if (field<uintptr_t>(owner)!=sites.context || field<uintptr_t>(owner+0x20)!=d.viewport ||
            field<uintptr_t>(owner+0x28)!=d.scene.render_scene || !field<Flags>(owner+0x88).accepts(false,false,false) ||
            !views.data || views.count!=(d.building()?4:2) || views.capacity<views.count || views.capacity>16 ||
            slots[1] || slots[2] || slots[3] || !driver_ok(d,owner,slots[0]) ||
            (d.building() && field<uint32_t>(owner+0x84)!=d.scene.linked.family_frame)) { return false; }
        for (int i=0;i<views.count;++i) {
            const auto v = field<uintptr_t>(views.data+8*i);
            if (!v || v!=d.source_views[i] || field<uintptr_t>(v+0x10)!=owner ||
                !field<indexed::ViewIdentity>(v+0x13a0).matches(i) ||
                field<uintptr_t>(v+0x18)!=d.histories[i] || !field<indexed::Resolve>(v+0x23e0).matches(d.session->temporal_config.aa) ||
                (d.session->shared_exposure && field<uintptr_t>(v+0x2450)!=d.histories[i & ~1]) ||
                !tile_ok(d,v,i)) { return false; }
        }
        return true;
    } __except(EXCEPTION_EXECUTE_HANDLER) { return false; }
}

// Only synchronous constructor results. The render thread will separately
// echo both family addresses before either pair can be submitted.
bool verified_copy(const Draw& d, uintptr_t renderer, uintptr_t source, int offset) {
    __try {
        const auto family = renderer+0x20;
        const auto views = field<Array>(family+8);
        const auto slots = field<Slots>(family+0xf0);
        const auto driver = field<uintptr_t>(source+0xf0);
        if (!renderer || field<uintptr_t>(renderer)!=sites.deferred || field<uintptr_t>(family)!=sites.info ||
            field<uint8_t>(renderer+0xa4c)!=uint8_t(offset==0) ||
            field<uint8_t>(renderer+0xa4d)!=uint8_t(!d.building() || offset==2) ||
            !field<Flags>(family+0x88).accepts(d.building(),offset!=0,true) ||
            field<uintptr_t>(family+0x20)!=d.viewport || field<uintptr_t>(family+0x28)!=d.scene.render_scene ||
            field<uint32_t>(family+0x84)!=field<uint32_t>(source+0x84) ||
            !views.data || views.data==field<uintptr_t>(source+8) || views.count!=2 || views.capacity<2 || views.capacity>16 ||
            slots[1] || slots[2] || slots[3] || slots[0]==driver || !driver_ok(d,family,slots[0]) ||
            field<float>(slots[0]+16)!=field<float>(driver+16)) { return false; }
        for (int i=0;i<2;++i) {
            const int index = offset+i;
            const auto v = field<uintptr_t>(views.data+i*8);
            if (!v || v==d.source_views[index] || field<uintptr_t>(v+0x10)!=family ||
                field<uintptr_t>(v+0x18)!=d.histories[index] ||
                !field<indexed::ViewIdentity>(v+0x13a0).matches(i) ||
                !field<indexed::Resolve>(v+0x23e0).matches(d.session->temporal_config.aa) ||
                field<uintptr_t>(v+0x2450)!=field<uintptr_t>(d.source_views[index]+0x2450)) { return false; }
            if (!tile_ok(d,v,index)) { return false; }
        }
        return true;
    } __except(EXCEPTION_EXECUTE_HANDLER) { return false; }
}

// Use UE's base copy, not a byte clone or an owning Context. All original
// FSceneViews remain owned by the viewport. Only the new driver is ours.
class FocusFamily {
    alignas(16) std::array<std::byte,0x128> storage{};
    bool constructed{};
public:
    const uintptr_t address = reinterpret_cast<uintptr_t>(storage.data());
    uintptr_t pointers{}, fork{};
    FocusFamily()=default;
    FocusFamily(const FocusFamily&)=delete;
    FocusFamily& operator=(const FocusFamily&)=delete;
    ~FocusFamily() {
        if (!constructed) { return; }
        assign(address+0xf0,Slots{fork});
        reinterpret_cast<void*(*)(uintptr_t,uint32_t)>(sites.destroy)(address,0);
    }
    bool prepare(const Draw& d, uintptr_t wide, uintptr_t borrowed) {
        for (int i=2;i<4;++i) {
            if (d.source_views[i]%8 || !writable(d.source_views[i],0x13ac)) { return false; }
        }
        const auto object = reinterpret_cast<uintptr_t(*)(uintptr_t,uintptr_t)>(sites.copy)(address,wide);
        constructed = true;
        const auto original = field<Slots>(address+0xf0);
        assign(address+0xf0,Slots{});
        const auto views = field<Array>(address+8);
        if (object!=address || original!=Slots{borrowed} || field<uintptr_t>(address)!=sites.family ||
            field<uintptr_t>(address+0x20)!=d.viewport || field<uintptr_t>(address+0x28)!=d.scene.render_scene ||
            field<uint32_t>(address+0x84)!=d.scene.linked.family_frame ||
            !field<Flags>(address+0x88).accepts(false,false,false) || views.count!=4 ||
            views.capacity<4 || views.capacity>16 || views.data==field<uintptr_t>(wide+8) ||
            !writable(views.data,sizeof(Slots)) || field<Slots>(views.data)!=d.source_views) { return false; }
        pointers = views.data;
        const auto copy = reinterpret_cast<uintptr_t(*)(uintptr_t,uintptr_t)>(sites.fork)(borrowed,address);
        if (!copy || copy==borrowed) { return false; }
        fork = copy;
        assign(address+0xf0,fork);
        return driver_ok(d,address,fork) && field<float>(fork+16)==field<float>(borrowed+16);
    }
};

void create(const Array* input, void* hit, Array* output) {
    const auto original = [&] { builder.unsafe_call<void>(input,hit,output); };
    auto* d = draw;
    if (!d || hit || !input || !output || !d->adapter || d->adapter->image!=Image::shipping52 ||
        !d->session || !d->counted || !d->verified || d->failed || !d->family_seen || !d->planar_family ||
        d->renderer_verified || reinterpret_cast<uintptr_t>(_ReturnAddress())!=sites.caller ||
        !input->data || input->count!=1 || output->data || output->count || output->capacity ||
        field<uintptr_t>(input->data)!=d->planar_family || linked_lighting()==Lighting::rejected) {
        return original();
    }
    const auto wide = d->planar_family;
    const bool compatible = source_ok(*d,wide);
    if (!d->building()) {
        original();
        d->renderer_verified = compatible && d->verified && !d->failed && output->data &&
            output->count==1 && output->capacity>=1 && verified_copy(*d,field<uintptr_t>(output->data),wide,0);
        auto expected = Lighting::observing;
        if (d->renderer_verified && state.compare_exchange_strong(expected,Lighting::ready)) {
            SPDLOG_INFO("[QuadViews] UE5.2 verified Native deferred builder and private stereo views");
        } else if (!d->renderer_verified) {
            SPDLOG_INFO_EVERY_N_SEC(5,"[QuadViews] UE5.2 waiting for linked observer (source={}, copies={})",compatible,output->count);
        }
        return;
    }
    if (!compatible || linked_lighting()!=Lighting::ready || !d->complete() || !d->session->active() ||
        d->session->suspended.load() || d->scene.sample.epoch!=d->session->lifecycle.epoch()) {
        d->failed = true;
        return original();
    }
    bool entered{}, accepted{};
    {
        FocusFamily focus;
        const auto borrowed = field<uintptr_t>(wide+0xf0);
        entered = focus.prepare(*d,wide,borrowed);
        if (entered) {
            linked52::PairScope scope{wide,focus.address,focus.pointers,d->source_views};
            const std::array<uintptr_t,2> sources{wide,focus.address};
            alignas(16) const Array pair{reinterpret_cast<uintptr_t>(sources.data()),2,0};
            builder.unsafe_call<void>(&pair,hit,output);
            if (output->count==2 && output->capacity>=2 && output->data && !d->failed &&
                field<Slots>(wide+0xf0)==Slots{borrowed} && field<Slots>(focus.address+0xf0)==Slots{focus.fork}) {
                const auto copies = field<std::array<uintptr_t,2>>(output->data);
                if (verified_copy(*d,copies[0],wide,0) && verified_copy(*d,copies[1],focus.address,2)) {
                    d->scene.linked.families = {copies[0]+0x20,copies[1]+0x20};
                    accepted = d->scene.linked.matches(d->scene.sample.frame);
                }
            }
        }
    }
    // The caller can only enqueue the family render after we return. Never
    // invoke the builder twice, including on failed post-construction proof.
    if (!accepted || !source_ok(*d,wide)) {
        d->failed = true;
        state.store(Lighting::rejected);
        SPDLOG_WARN("[QuadViews] UE5.2 linked families rejected (entered={}, copies={})",entered,output->count);
        if (!entered) { original(); }
        return;
    }
    d->scene.planar_copies = true;
    d->renderer_verified = d->session->journal.publish(d->scene);
    if (d->renderer_verified) {
        SPDLOG_INFO_ONCE("[QuadViews] UE5.2 linked wide/focus renderer copies verified at 100% driver scale; waiting for both callbacks");
    }
}
} // namespace

bool prepare_linked52(const EngineAdapter& adapter) {
    const auto memory = sdk::discovery::process_memory();
    const auto exe = utility::get_executable();
    const auto layout = linked52::discover(adapter,reinterpret_cast<uintptr_t>(exe),utility::get_module_size(exe).value_or(0),
        [&](uintptr_t p,void* out,size_t n) { return memory.read(memory.context,p,out,n); });
    if (!layout) { SPDLOG_WARN("[QuadViews] UE5.2 linked builder not verified"); return false; }
    sites = *layout;
    builder = safetyhook::create_inline(reinterpret_cast<void*>(sites.build),&create,safetyhook::InlineHook::StartDisabled);
    if (!builder || !builder.enable()) { return false; }
    state.store(Lighting::observing);
    SPDLOG_INFO("[QuadViews] UE5.2 linked builder observer installed");
    return true;
}
} // namespace uevr::quadview
