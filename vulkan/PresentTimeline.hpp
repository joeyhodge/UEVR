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

    // Single use. A marker and the call it brackets can run on different
    // workers. Never block a worker, retain an engine object or allocate here.
    static constexpr unsigned capacity=2048;
    struct Slot {
        Stamp stamp{};
        std::atomic_bool ready{};
    } events[capacity];
    std::atomic_uint count{};

    void record(Stamp e) noexcept {
        const auto i=count.fetch_add(1,std::memory_order_relaxed);
        if (i>=capacity) return;
        events[i].stamp=e;
        events[i].ready.store(true,std::memory_order_release);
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
            if (!events[i].ready.load(std::memory_order_acquire)) { r.unreliable=true; break; }
            const auto& e=events[i].stamp;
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
