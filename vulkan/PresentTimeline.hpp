#pragma once
#include <atomic>
#include <cstdint>

namespace uevr::vkprobe {
// Retrospective timing only. A Slate marker labels a presentation, not
// individual draws, GPU completion, the Slate boundary or an XR image.
struct PresentTimeline {
    enum class Stage : uint8_t { start, enter, leave, end };
    struct Stamp {
        Stage stage{};
        uint32_t thread{};
        uint64_t id{};      // UE frame (markers) or presentation serial
        uint64_t key{};     // exact camera request or acquired chain generation
        uint64_t recorded{}; // optional frame explicitly seen on the render thread
        bool valid{};
    };
    struct Match {
        uint64_t frame{}, request{}, present{}, generation{};
        bool handoff{};
    };
    struct Report {
        unsigned starts{}, ends{}, entered{}, returned{}, brackets{}, absent_pose{}, rejected{}, matched{}, handoffs{};
        bool unreliable{};
        static constexpr unsigned max_samples=96;
        Match samples[max_samples]{};
    };

    // A marker and the call it brackets can run on different workers. Keep
    // full tickets, not just indexes: a wrapped slot cannot authorize a
    // pending presentation. A contended sample is lost, never waited on.
    static constexpr unsigned capacity=2048;
    static constexpr uint64_t invalid=UINT64_MAX;
    struct Slot {
        Stamp stamp{};
        uint64_t ticket{invalid};
        mutable std::atomic_flag busy{};
    } events[capacity];
    std::atomic_uint64_t count{};

    uint64_t record(Stamp e) noexcept {
        const auto i=count.fetch_add(1,std::memory_order_relaxed);
        auto& slot=events[i%capacity];
        if (slot.busy.test_and_set(std::memory_order_acquire)) return invalid;
        if (slot.ticket==invalid || slot.ticket<i) {
            slot.stamp=e;
            slot.ticket=i;
        }
        slot.busy.clear(std::memory_order_release);
        return i;
    }

    bool read(uint64_t ticket,Stamp& value) const noexcept {
        const auto& slot=events[ticket%capacity];
        if (ticket==invalid || slot.busy.test_and_set(std::memory_order_acquire)) return false;
        const bool ok=slot.ticket==ticket;
        if (ok) value=slot.stamp;
        slot.busy.clear(std::memory_order_release);
        return ok;
    }

    // Resolve only a completed, contiguous bracket. Never use the latest
    // observed frame as a stand-in for a missing RHI/Slate marker.
    bool bracket(uint64_t i,uint64_t present,uint64_t generation,Match& out) const noexcept {
        if (!i || i>=invalid-2 || !present || !generation) return false;
        Stamp a{},b{},c{},d{};
        if (!read(i-1,a) || !read(i,b) || !read(i+1,c) || !read(i+2,d)) return false;
        if (a.stage!=Stage::start || b.stage!=Stage::enter || c.stage!=Stage::leave || d.stage!=Stage::end ||
            !a.valid || !b.valid || !c.valid || !d.valid || !a.thread || a.thread!=b.thread ||
            b.thread!=c.thread || c.thread!=d.thread || !a.id || a.id!=d.id || !a.key || a.key!=d.key ||
            b.id!=present || c.id!=present || b.key!=generation || c.key!=generation ||
            (b.recorded && b.recorded!=a.id)) return false;
        out={a.id,a.key,present,generation,false};
        return true;
    }

    // Called on the control thread after disabling observation. An unfinished
    // slot, repeated frame or nested interval makes the session inconclusive.
    Report finish() const noexcept {
        Report r{};
        const auto n=count.load();
        if (n>capacity) { r.unreliable=true; return r; }
        uint64_t last_frame{}, last_present{}, generation{};
        Stamp begin{}, enter{}, leave{};
        unsigned step{};
        for (unsigned i=0;i<n;++i) {
            Stamp e{};
            if (!read(i,e)) { r.unreliable=true; break; }
            switch (e.stage) {
            case Stage::start:
                ++r.starts;
                if (step || !e.id || e.id<=last_frame) r.unreliable=true;
                last_frame=e.id;
                begin=e;
                step=1;
                break;
            case Stage::enter:
                ++r.entered;
                if (!e.id || e.id<=last_present) r.unreliable=true;
                last_present=e.id;
                if (step!=1) { if (step) step=4; break; }
                enter=e;
                step=2;
                break;
            case Stage::leave:
                ++r.returned;
                if (step!=2) { if (step) step=4; break; }
                leave=e;
                step=3;
                break;
            case Stage::end:
                ++r.ends;
                if (step==3 && e.id==begin.id && begin.valid && e.valid &&
                    enter.id==leave.id && enter.thread && enter.thread==leave.thread &&
                    enter.valid && leave.valid && enter.key && enter.key==leave.key &&
                    (!enter.recorded || enter.recorded==e.id)) {
                    if (generation && generation!=enter.key) r.unreliable=true;
                    generation=enter.key;
                    ++r.brackets;
                    if (e.key && e.key==begin.key) {
                        const bool handoff=begin.thread!=enter.thread || enter.thread!=e.thread;
                        if (r.matched<Report::max_samples)
                            r.samples[r.matched]={e.id,e.key,enter.id,generation,handoff};
                        ++r.matched;
                        r.handoffs+=handoff;
                    } else ++r.absent_pose;
                } else ++r.rejected;
                step=0;
                break;
            }
        }
        if (step) ++r.rejected;
        if (r.unreliable) { r.matched=0; r.handoffs=0; }
        return r;
    }
};
} // namespace uevr::vkprobe
