#pragma once
#include "Tracking.hpp"
#include <cstdio>

namespace uevr::vkprobe {
// Asymmetric eye frusta can legitimately put a distant object in only
// one eye. Report the optical axes once, not on the game's render thread.
inline void report_optics(const TrackingSample& sample,unsigned width,unsigned height) noexcept {
    for (unsigned i=0;i<2;++i) {
        const auto& e=sample.eyes[i];
        const double left=std::tan(e.left), right=std::tan(e.right);
        const double up=std::tan(e.up), down=std::tan(e.down);
        std::printf("optics eye=%u extent=%ux%u forward_px=(%.2f,%.2f) fov_rad=(%.4f,%.4f,%.4f,%.4f)\n",
            i,width,height,width*(-left)/(right-left),height*up/(up-down),e.left,e.right,e.up,e.down);
    }
}

// A submitted projection always refers to one completed packed transaction.
// A missed refresh may reuse only that entire layer set and the *rendered*
// views. Recenter and loss of tracking raise a floor on incoming requests.
struct HeadsetPolicy {
    uint64_t minimum{1};
    TrackedPair visible{};
    unsigned reused{};
    uint64_t released{};
    static constexpr uint64_t hold_ms=90;
    void invalidate(uint64_t last_request) noexcept {
        minimum=last_request+1;
        visible={};
    }
    bool eligible(const TrackedPair& pair,uint64_t now) const noexcept {
        return pair.frame && pair.sample.sequence>=minimum &&
               fresh_pose(pair.sample.tick,now) && pair.sample.valid();
    }
    bool hold(uint64_t now) const noexcept {
        return visible.frame && visible.sample.sequence>=minimum &&
               released && now>=released && now-released<=hold_ms &&
               fresh_pose(visible.sample.tick,now);
    }
};
} // namespace uevr::vkprobe
