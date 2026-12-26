#pragma once
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <map>
#include <ostream>
#include <tuple>
#include <vector>

namespace uevr::prospi::matchday {

// Timings are wall time of individual checks, not exclusive CPU or GPU
// durations. Drain both count and microseconds in one exchange per tick.
struct Timing {
    using Clock = std::chrono::steady_clock;
    std::atomic<uint64_t> packed{};
    template<class Check>
    bool measure(Check check) {
        const auto begin = Clock::now();
        const bool accepted = check();
        const auto ns = std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now()-begin).count();
        const auto us = uint64_t(std::clamp<int64_t>((ns+500)/1000,0,UINT32_MAX));
        packed.fetch_add((uint64_t{1} << 32) | us, std::memory_order_relaxed);
        return accepted;
    }
    uint64_t take() { return packed.exchange(0,std::memory_order_relaxed); }
};
struct ScoreRow {
    uint64_t rhi, scene;
    float ms, x, y, z;
    int preset, mode, rig, shadow, pre, seat;
    unsigned flags;
    bool pinned, paired, source, pages, single, native_pages;
};
struct Scores {
    // Two hours at 30 Hz. A rolling sample, never a list of overlapping events.
    static constexpr size_t capacity = 216000;
    std::vector<ScoreRow> rows;
    uint64_t total{}, missed{};
};
struct Stats {
    std::vector<float> ticks;
    double sum{}, rhi_us{}, scene_us{};
    uint64_t rhi_count{}, scene_count{}, slow{}, incomplete{};
    void add(const ScoreRow& r) {
        ticks.push_back(r.ms); sum += r.ms; slow += r.ms >= 37.5; incomplete += !r.paired;
        rhi_us += uint32_t(r.rhi); rhi_count += r.rhi >> 32;
        scene_us += uint32_t(r.scene); scene_count += r.scene >> 32;
    }
    double low() {
        // Mean duration of the slowest 1%, inverted. Do not imply a
        // meaningful percentile for a handful of transition frames.
        if (ticks.size() < 100) { return 0; }
        const auto n = (ticks.size()+99)/100;
        std::nth_element(ticks.begin(), ticks.begin()+n,ticks.end(),std::greater<float>{});
        double tail{};
        for (size_t i=0;i<n;++i) { tail += ticks[i]; }
        return 1000.0*n/tail;
    }
};
inline int sector(float cm) noexcept {
    return std::isfinite(cm) && std::abs(cm)<100000.f ? int(std::floor(cm/500.f)) : -999;
}
inline void write_scores(std::ostream& out, const Scores& scores, unsigned cut_flag) {
    using Key = std::tuple<int,int,int,int,int,int,int,int,int,int,int,int,int,int>;
    std::map<Key,Stats> groups;
    int previous=-1, from=-1, age=4;
    for (const auto& r : scores.rows) {
        if (r.flags & cut_flag) { from = previous; age = 0; }
        // Use the authored mount, not a guessed spectator/actor location.
        const int x = r.source ? sector(r.x) : -999, y = r.source ? sector(r.y) : -999;
        const int z = r.source ? sector(r.z) : -999;
        groups[{0,r.preset,r.mode,r.rig,r.pinned,r.seat,-1,-1,-1,-1,-1,-1,-1,-1}].add(r);
        groups[{1,r.preset,r.mode,r.rig,r.pinned,r.seat,x,y,z,r.shadow,r.pre,
            r.pages,r.single,r.native_pages}].add(r);
        if (age < 4 && from >= 0) {
            groups[{2,r.preset,r.mode,r.rig,r.pinned,r.seat,-1,-1,-1,-1,-1,from,-1,-1}].add(r);
        }
        if (age < 4) { ++age; }
        previous = r.preset;
    }
    out << "group,preset,mode,rig,pinned,seat,x_5m,y_5m,z_5m,shadow,preshadow,rhi_pages,single_roof,native_pages,from_preset,ticks,avg_tick_fps,low_1pct_tick_fps,worst_ms,over_37_5_ms,unpaired,rhi_calls,rhi_ms_per_tick,scene_checks,scene_ms_per_tick,session_samples,lock_drops\n";
    // Order locations by slow ticks, not isolated worst-frame outliers.
    std::vector<decltype(groups)::iterator> order;
    for (auto it=groups.begin();it!=groups.end();++it) { order.push_back(it); }
    std::stable_sort(order.begin(),order.end(),[](auto a,auto b) {
        const auto x=std::get<0>(a->first), y=std::get<0>(b->first);
        return x==y ? a->second.slow>b->second.slow : x<y;
    });
    for (auto it : order) {
        const auto [group,p,m,r,pin,seat,x,y,z,s,pre,a,b,c] = it->first;
        auto& stat = it->second;
        const auto n=stat.ticks.size();
        out << (group==0 ? "camera" : group==1 ? "mount" : "cut_first4") << ',' << p << ',' << m << ',' << r
            << ',' << pin << ',' << seat << ',' << x << ',' << y << ',' << z << ',' << s << ',' << pre
            << ',' << (group==2?-1:a) << ',' << b << ',' << c << ',' << (group==2?a:-1)
            << ',' << n << ',' << 1000.*n/stat.sum << ',';
        if (n>=100) { out << stat.low(); }
        out << ',' << *std::max_element(stat.ticks.begin(),stat.ticks.end()) << ',' << stat.slow << ',' << stat.incomplete
            << ',' << stat.rhi_count << ',' << stat.rhi_us/(1000.*n) << ',' << stat.scene_count << ',' << stat.scene_us/(1000.*n)
            << ',' << scores.total << ',' << scores.missed << '\n';
    }
}
} // namespace uevr::prospi::matchday
