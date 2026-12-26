#pragma once
#include "ProSpiShotIdentity.hpp"
#include "ProSpiSpectatorSeats.hpp"
#include <atomic>

namespace uevr::prospi::matchday {

struct Comfort {
    std::atomic<bool> vertical{}, turn{}, dim{};
    std::atomic<uint64_t> relocated{};
    uint64_t epoch{}, frame{}, time{};
    shot::Identity owner{};
    Seat last{}, pair{};
    bool seated{};

    // Clamp neutral camera movement only. Never filter a headset pose, span
    // a camera cut, postpone a safety correction, or carry unlimited lag.
    static Seat limit(const Seat& input, const Seat& prev, float dt, bool lift, bool rotate) noexcept {
        auto result=input;
        if (!seats::valid(input) || !seats::valid(prev) || !(dt>0 && dt<=.1f) ||
            trace::distance(input.pos,prev.pos)>175 ||
            trace::angle_delta(input.rotation[0],prev.rotation[0])>10 ||
            trace::angle_delta(input.rotation[1],prev.rotation[1])>15) { return input; }
        const auto residual=[](float delta,float step,float cap) {
            return std::clamp(delta-std::clamp(delta,-step,step),-cap,cap);
        };
        if (lift && input.pos[2]>=150) {
            result.pos[2]-=residual(input.pos[2]-prev.pos[2],160*dt,10);
        }
        if (rotate) {
            for (int i=0;i<2;++i) {
                const float diff=std::remainder(input.rotation[i]-prev.rotation[i],360.f);
                result.rotation[i]=std::remainder(input.rotation[i]-residual(diff,75*dt,1.25f),360.f);
            }
        }
        return seats::valid(result) ? result : input;
    }
    const Seat* sample(bool first, uint64_t e, uint64_t f, uint64_t now, const shot::Identity& id,
        bool cinematic, bool pinned, const Seat& base) noexcept {
        if (e==epoch && frame==f && time) { return pair.valid ? &pair : nullptr; }
        if (!first) { return nullptr; }
        epoch=e; frame=f; pair={};
        const auto input=seats::neutral(base);
        const bool continuous=time && now>time && now-time<=100'000'000 && last.valid && input.valid;
        if (pinned && continuous && dim.load(std::memory_order_relaxed) &&
            (trace::distance(last.pos,input.pos)>500 || trace::angle_delta(last.rotation[1],input.rotation[1])>45)) {
            const auto previous=relocated.load(std::memory_order_relaxed);
            if (!previous || now-previous>750'000'000) { relocated.store(now,std::memory_order_relaxed); }
        }
        if (!pinned && !seated && cinematic && continuous && id.valid && id.cut_known && !id.cut &&
            shot::compare(owner,id)==shot::Change::unchanged && owner.native_camera==id.native_camera &&
            owner.camera_actor==id.camera_actor) {
            const auto output=limit(input,last,float(now-time)*1.e-9f,vertical.load(),turn.load());
            if (output.pos!=input.pos || output.rotation!=input.rotation) { pair=output; }
        }
        last=pair.valid ? pair : input;
        time=now; seated=pinned;
        owner=cinematic && !pinned && id.cut_known && !id.cut ? id : shot::Identity{};
        return pair.valid ? &pair : nullptr;
    }
    static float brightness(uint64_t when, uint64_t now) noexcept {
        if (!when || when>now || now-when>=160'000'000) { return 1; }
        return .45f+.55f*(float(now-when)/160'000'000.f);
    }
};
} // namespace uevr::prospi::matchday
