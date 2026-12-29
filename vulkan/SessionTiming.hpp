#pragma once
#include "GpuTiming.hpp"
#include "HeadsetPolicy.hpp"
#include "LiveFrame.hpp"

namespace uevr::vkprobe {
// The simulator opts in before connecting. Collect fixed-size samples;
// write once after the session. No raw handles, images or pose coordinates.
struct SessionTiming {
    struct Stamp { uint64_t sequence{}, tick{}; };
    Stamp issued[PoseHistory::capacity]{};
    uint64_t pose_ms{}, release_ms{};
    struct Row {
        uint64_t frame{}, sequence{}, refresh{}, fresh{}, held{}, gap{}, mailbox{};
        uint64_t pose{}, released{}, coarse_pose{}, coarse_released{};
        uint64_t to_scene{}, stage{}, queued{}, completion{}, published{}, release{};
        uint64_t gpu_export{}, gpu_prepare{}, gpu_copy{}, gpu_panel{};
        uint64_t wait{}, end{}, retire{}, verified{};
    } current{}, rows[16384]{};
    unsigned count{}, dropped{};

    static constexpr uint64_t us(uint64_t start,uint64_t stop) noexcept {
        return FrameClock::precise(start) && FrameClock::ordered(start,stop) ? stop-start : 0;
    }
    void issued_pose(uint64_t id,uint64_t ms) noexcept {
        issued[id%PoseHistory::capacity]={id,ms};
    }
    void received(const LiveFrame& f,uint64_t acquired,uint64_t released,uint64_t ms) noexcept {
        const auto& p=f.rendered.sample;
        const auto& t=f.times;
        const auto& old=issued[p.sequence%PoseHistory::capacity];
        pose_ms=old.sequence==p.sequence ? old.tick : 0;
        release_ms=ms;
        current.to_scene=us(p.tick,f.timestamp);
        current.stage=us(f.timestamp,t.staged);
        current.queued=us(t.staged,t.submit);
        current.completion=us(t.submit,t.published);
        current.published=us(t.published,acquired);
        current.release=us(acquired,released);
        current.gpu_export=t.export_ns;
    }
    void decide(const HeadsetPolicy& policy,bool fresh,bool show,uint64_t now,uint64_t coarse,LONG state) noexcept {
        current.fresh=fresh;
        current.held=show && !fresh;
        current.gap=!show;
        current.mailbox=state;
        current.frame=policy.visible.frame;
        current.sequence=policy.visible.sample.sequence;
        if (current.frame) {
            current.pose=us(policy.visible.sample.tick,now);
            current.released=us(policy.released,now);
            current.coarse_pose=FrameClock::ms(pose_ms,coarse);
            current.coarse_released=FrameClock::ms(release_ms,coarse);
        }
    }
    void finish() noexcept {
        if (count<std::size(rows)) rows[count++]=current;
        else ++dropped;
        current={};
    }
    bool save() const noexcept {
        FILE* out{};
        if (fopen_s(&out,"timing.csv","wx") || !out) return false;
        std::fputs("frame,sequence,refresh_us,fresh,held,gap,mailbox,pose_us,released_us,coarse_pose_ms,"
                   "coarse_released_ms,to_scene_us,scene_to_stage_us,queued_us,submit_to_publish_us,"
                   "publish_to_read_us,read_to_release_us,gpu_export_ns,gpu_prepare_ns,gpu_copy_ns,"
                   "gpu_panel_ns,xr_wait_us,xr_end_us,retire_us,verified_draws\n",out);
        unsigned exports{},host{};
        for (unsigned i=0;i<count;++i) {
            const auto& r=rows[i];
            exports+=r.gpu_export!=0;
            host+=r.gpu_prepare!=0 || r.gpu_copy!=0;
            std::fprintf(out,"%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,"
                             "%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu\n",
                         r.frame,r.sequence,r.refresh,r.fresh,r.held,r.gap,r.mailbox,r.pose,r.released,
                         r.coarse_pose,r.coarse_released,r.to_scene,r.stage,r.queued,r.completion,r.published,
                         r.release,r.gpu_export,r.gpu_prepare,r.gpu_copy,r.gpu_panel,r.wait,r.end,r.retire,r.verified);
        }
        const bool success=!std::ferror(out);
        if (std::fclose(out) || !success) return false;
        std::printf("OpenXR timing rows=%u dropped=%u gpu_exports=%u gpu_host=%u\n",count,dropped,exports,host);
        return true;
    }
};
} // namespace uevr::vkprobe
