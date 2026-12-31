#include <Windows.h>

#include <atomic>
#include <cstring>
#include <intrin.h>
#include <safetyhook.hpp>
#include <sdk/DiscoveryMemory.hpp>
#include <spdlog/spdlog.h>
#include <utility/Logging.hpp>
#include <utility/Module.hpp>
#include "QuadDraw.hpp"
#include "QuadLink57.hpp"

namespace uevr::quadview {
bool verify_builder_copy(const Draw& d, uintptr_t renderer, uintptr_t source, int offset);
namespace {
using linked57::Sites;
safetyhook::InlineHook builder;
Sites sites{};
std::atomic<Lighting57> state{Lighting57::disabled};

struct Array {
    uintptr_t data;
    int32_t count, capacity;
};
struct Driver {
    uintptr_t table, owner;
    float scale, upper;
};
static_assert(sizeof(Array)==16 && sizeof(Driver)==24);

template<class T> T field(uintptr_t p) {
    T value;
    std::memcpy(&value,reinterpret_cast<const void*>(p),sizeof(value));
    return value;
}
template<class T> void assign(uintptr_t p,const T& value) {
    std::memcpy(reinterpret_cast<void*>(p),&value,sizeof(value));
}

bool writable(uintptr_t p, size_t n) {
    MEMORY_BASIC_INFORMATION info{};
    if (!p || VirtualQuery(reinterpret_cast<void*>(p),&info,sizeof(info)) != sizeof(info) ||
        info.State != MEM_COMMIT || info.Protect != PAGE_READWRITE || info.Type != MEM_PRIVATE) { return false; }
    const auto offset = p-reinterpret_cast<uintptr_t>(info.BaseAddress);
    return offset < info.RegionSize && n <= info.RegionSize-offset;
}

bool percentage(uintptr_t p, uintptr_t owner) {
    Driver driver{};
    return p && sdk::discovery::process_memory().load(p,driver) &&
        driver.table == sites.percentage_table && driver.owner == owner && driver.scale == 1 && driver.upper == 1;
}

bool source_ok(uintptr_t owner, const Draw& d, bool four) {
    // The reviewed Draw constructs the original owning Context on its stack.
    const auto* tib = reinterpret_cast<const NT_TIB*>(NtCurrentTeb());
    if (owner < reinterpret_cast<uintptr_t>(tib->StackLimit) ||
        owner > reinterpret_cast<uintptr_t>(tib->StackBase)-0x198 || owner%8 ||
        field<uintptr_t>(owner) != sites.context_table || field<uintptr_t>(owner+0x30) != d.viewport ||
        !field<uintptr_t>(owner+0x40) || field<uint8_t>(owner+0xb0) || field<int32_t>(owner+0x20)) { return false; }
    const auto views = field<Array>(owner+8);
    const auto slots = field<std::array<uintptr_t,4>>(owner+0x160);
    return views.data && views.count == (four ? 4 : 2) && views.capacity >= views.count && views.capacity <= 16 &&
        !slots[1] && !slots[2] && !slots[3] && percentage(slots[0],owner);
}

// Split only while Unreal creates its own FViewInfo copies. The owning
// Context still deletes all four original views after the viewport draw.
class Split {
    alignas(16) std::array<std::byte,0x198> storage{};
    Draw& d;
    const uintptr_t wide;
    bool constructed{}, active{};
    uintptr_t borrowed{}, fork{};
public:
    const uintptr_t focus = reinterpret_cast<uintptr_t>(storage.data());
    Split(Draw& draw, uintptr_t source) : d(draw), wide(source) {}
    Split(const Split&) = delete;
    Split& operator=(const Split&) = delete;
    ~Split() {
        if (active) {
            for (int i=1;i<4;++i) {
                const auto p = d.source_views[i];
                if (i>=2) { assign(p+8,wide); }
                assign(p+0xdd0,linked57::independent(i));
            }
            assign(wide+16,int32_t{4});
            d.focus_source = d.wide_source = 0;
        }
        if (constructed) {
            // Never destroy a driver owned by the source, including on
            // rejection. The temporary base family owns only its own fork.
            const auto source = field<std::array<uintptr_t,4>>(wide+0x160);
            for (int i=0;i<4;++i) {
                const auto slot = focus+0x160+i*8;
                const auto driver = field<uintptr_t>(slot);
                if (driver && (driver == borrowed || std::find(source.begin(),source.end(),driver) != source.end())) {
                    assign(slot,uintptr_t{});
                }
            }
            reinterpret_cast<void*(*)(uintptr_t,uint32_t)>(sites.destroy)(focus,0);
        }
    }
    bool enter() {
        if (!d.complete() || d.family_seen || !d.session->active() || d.session->suspended.load() ||
            d.scene.sample.epoch != d.session->lifecycle.epoch() ||
            !source_ok(wide,d,true) || !verify_source_views(*reinterpret_cast<sdk::FSceneViewFamily*>(wide),d)) {
            return false;
        }
        for (int i=0;i<4;++i) {
            const auto view = d.source_views[i];
            if (!view || view%8 || (i && !writable(view,0xddc)) ||
                field<linked57::Eye>(view+0xdd0) != linked57::independent(i)) { return false; }
        }
        const auto original = field<Array>(wide+8);
        borrowed = field<uintptr_t>(wide+0x160);
        const auto object = reinterpret_cast<uintptr_t(*)(uintptr_t,uintptr_t)>(sites.copy)(focus,wide);
        constructed = true;
        const auto data = field<Array>(focus+8);
        if (object != focus || field<uintptr_t>(focus) != sites.family_table ||
            field<uintptr_t>(focus+0x30) != d.viewport ||
            field<uintptr_t>(focus+0x40) != field<uintptr_t>(wide+0x40) ||
            field<uintptr_t>(focus+0xa8) != field<uintptr_t>(wide+0xa8) ||
            field<uint8_t>(focus+0xb0) || field<int32_t>(focus+0x20) ||
            field<std::array<uintptr_t,4>>(focus+0x160) != field<std::array<uintptr_t,4>>(wide+0x160) ||
            !data.data || data.data == original.data || data.count != 4 || data.capacity < 4 || data.capacity > 16 ||
            field<std::array<uintptr_t,4>>(data.data) != d.source_views) { return false; }
        assign(focus+0x160,uintptr_t{});
        fork = reinterpret_cast<uintptr_t(*)(uintptr_t,uintptr_t)>(sites.fork)(borrowed,focus);
        if (!fork || fork == borrowed) { return false; }
        assign(focus+0x160,fork);
        if (!percentage(fork,focus)) { return false; }
        assign(focus+0xb0,uint8_t{1}); // ELoad: preserve the first pair's color.
        assign(focus+16,int32_t{2});
        d.wide_source = wide;
        d.focus_source = focus;
        active = true;
        for (int i=1;i<4;++i) {
            const auto p = d.source_views[i];
            if (i>=2) {
                assign(data.data+(i-2)*8,p);
                assign(p+8,focus);
            }
            assign(p+0xdd0,linked57::stereo(i));
        }
        assign(wide+16,int32_t{2});
        return true;
    }
    bool accepted(uintptr_t result, uintptr_t output) const {
        const auto array = field<Array>(output);
        const std::array<uintptr_t,4> wide_drivers{borrowed}, focus_drivers{fork};
        if (result != output || !array.data || array.count != 2 || array.capacity < 2 ||
            !d.focus_seen || !d.verified || d.failed || d.planar_family != wide ||
            field<std::array<uintptr_t,4>>(wide+0x160) != wide_drivers ||
            field<std::array<uintptr_t,4>>(focus+0x160) != focus_drivers ||
            field<int32_t>(wide+16)!=2 || field<int32_t>(focus+16)!=2) { return false; }
        const auto copies = field<std::array<uintptr_t,2>>(array.data);
        for (int i=0;i<2;++i) {
            if (!verify_builder_copy(d,copies[i],i ? focus : wide,i*2)) { return false; }
            d.scene.linked.families[i] = copies[i]+0xb8;
        }
        return d.scene.linked.valid();
    }
};

uintptr_t create(void* self, uintptr_t output, const Array* input, void* hit) {
    const auto original = [&] { return builder.unsafe_call<uintptr_t>(self,output,input,hit); };
    auto* d = draw;
    if (!d || d->focus_source || hit || !self || !input || !output || !input->data || input->count!=1 ||
        !d->adapter || d->adapter->image != Image::shipping57 || !d->session || !d->counted ||
        d->failed || d->family_seen || reinterpret_cast<uintptr_t>(_ReturnAddress()) != sites.caller ||
        lighting57() == Lighting57::rejected) {
        return original();
    }
    const auto wide = field<uintptr_t>(input->data);
    if (!d->building()) {
        const bool compatible = source_ok(wide,*d,false);
        const auto result = original();
        const auto array = field<Array>(output);
        auto expected = Lighting57::observing;
        if (compatible && d->verified && !d->failed && (!planar_enabled() || (d->renderer_verified && d->planar_family == wide)) &&
            result == output && array.data && array.count == 1 && verify_builder_copy(*d,field<uintptr_t>(array.data),wide,0) &&
            state.compare_exchange_strong(expected,Lighting57::ready)) {
            SPDLOG_INFO("[QuadViews] Confirmed Native linked builder, Context and fixed resolution driver");
        }
        return result;
    }
    if (lighting57() != Lighting57::ready || (planar_enabled() && !planar_ready())) { return original(); }
    uintptr_t result{};
    bool entered{}, accepted{};
    {
        Split pair{*d,wide};
        entered = pair.enter();
        if (entered) {
            const std::array<uintptr_t,2> sources{wide,pair.focus};
            alignas(16) const Array families{reinterpret_cast<uintptr_t>(sources.data()),2,0};
            result = builder.unsafe_call<uintptr_t>(self,output,&families,hit);
            accepted = pair.accepted(result,output);
        }
    }
    if (!entered) {
        // Destroy any partial fork before calling UE on the untouched original.
        state.store(Lighting57::rejected);
        d->failed = true;
        SPDLOG_WARN("[QuadViews] Linked input not verified; requesting Native");
        return original();
    }
    // Both UE renderers now own private views; BeginRenderingViewFamilies
    // cannot queue them until this builder returns. Never invoke it twice.
    if (accepted && source_ok(wide,*d,true)) {
        if (!d->scene.linked.matches(d->scene.sample.frame)) {
            // A valid renderer is not permission to submit an old pose.
            // Draw will reset the journal, with the usual recovery deadline.
            SPDLOG_INFO_EVERY_N_SEC(1, "[QuadViews] Withholding linked draw: family frame={} pose frame={}",
                d->scene.linked.family_frame,d->scene.sample.frame);
            return result;
        }
        d->scene.planar_copies = true;
        d->renderer_verified = d->session->journal.publish(d->scene);
        static std::atomic_flag logged{};
        if (d->renderer_verified && !logged.test_and_set()) {
            SPDLOG_INFO("[QuadViews] Verified linked wide/focus copies; awaiting both render callbacks");
        }
    } else {
        d->failed = true;
        state.store(Lighting57::rejected);
        SPDLOG_WARN("[QuadViews] Linked copies rejected (wide={}, focus={}, extension={}, verified={}, failed={})",
            !!d->scene.linked.families[0],!!d->scene.linked.families[1],d->focus_seen,d->verified,d->failed);
    }
    return result;
}
} // namespace

Lighting57 lighting57() noexcept { return state.load(std::memory_order_acquire); }

bool prepare_linked57(const EngineAdapter& adapter) {
    const auto memory = sdk::discovery::process_memory();
    const auto exe = utility::get_executable();
    const auto layout = linked57::discover(adapter,reinterpret_cast<uintptr_t>(exe),utility::get_module_size(exe).value_or(0),
        [&](uintptr_t p,void* out,size_t n) { return memory.read(memory.context,p,out,n); });
    if (!layout) { SPDLOG_WARN("[QuadViews] Linked builder contract not proved"); return false; }
    sites = *layout;
    builder = safetyhook::create_inline(reinterpret_cast<void*>(sites.build),&create,safetyhook::InlineHook::StartDisabled);
    if (!builder || !builder.enable()) { return false; }
    state.store(Lighting57::observing);
    SPDLOG_INFO("[QuadViews] Linked builder observer installed");
    return true;
}
} // namespace uevr::quadview
