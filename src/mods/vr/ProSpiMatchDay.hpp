#pragma once

#include "ProSpiTvPitching.hpp"
#include "ProSpiPlayerFocus.hpp"
#include "ProSpiPlatePair.hpp"
#include "ProSpiSpectatorSeats.hpp"
#include "ProSpiBroadcast.hpp"
#include "EBaseballSlowShots.hpp"
#include "ProSpiScorecard.hpp"
#include "ProSpiCameraComfort.hpp"

#include <atomic>
#include <future>
#include <memory>
#include <mutex>

namespace uevr::prospi::matchday {

namespace tv = tv_pitching;
constexpr unsigned parks = std::size(tv::ballpark_cases);
constexpr unsigned views = std::size(tv::rigs);
constexpr unsigned slots = (parks + 1) * views * 2;

// The same preset can describe different physical mounts. These two pairs
// crossed the nearest-match threshold mid-pan, then fell back to base again.
enum class PanMount { plate, deck };
inline bool conflicting_pan_mount(PanMount mount,
    const trace::Vector& current, const trace::Vector& learned) noexcept {
    const auto at = [](const trace::Vector& v, float x, float y, float z) {
        return std::abs(v[0]-x) <= 2 && std::abs(v[1]-y) <= 2 && std::abs(v[2]-z) <= 2;
    };
    return (mount == PanMount::plate && at(current,300,2800,950) && at(learned,300,2800,550)) ||
        (mount == PanMount::deck && at(current,-2446.2f,1997.8f,1305) && at(learned,-3260,2830,1300));
}

// The final park row is the edition-wide default. An unknown stadium
// must never inherit park zero's overrides, even if its authored rig matches.
inline constexpr unsigned slot(unsigned park, tv::Preset view, bool batting) {
    return park <= parks && view >= tv::Preset::ballpark && view <= tv::Preset::side ?
        (park * 2 + unsigned(batting)) * views + unsigned(view) - unsigned(tv::Preset::ballpark) : slots;
}

struct Trim {
    int dolly{}, fov{100}, height{}, side{};
    bool operator==(const Trim&) const = default;
};
inline constexpr bool valid(Trim t) noexcept {
    return t.dolly >= tv::dolly_min_cm && t.dolly <= tv::overhead_max_cm &&
        t.fov >= tv::fov_min_percent && t.fov <= tv::fov_max_percent &&
        t.height >= -30 && t.height <= 30 && t.side >= -30 && t.side <= 30;
}
inline constexpr uint64_t encode(Trim t) noexcept {
    if (!valid(t)) { return 0; }
    return uint64_t(t.dolly - tv::dolly_min_cm) | (uint64_t(t.fov) << 12) |
        (uint64_t(t.height + 30) << 20) | (uint64_t(t.side + 30) << 26);
}
inline constexpr std::optional<Trim> decode(uint64_t value) noexcept {
    const Trim t{int(value & 4095) + tv::dolly_min_cm, int((value >> 12) & 255),
        int((value >> 20) & 63) - 30, int((value >> 26) & 63) - 30};
    if (!value || encode(t) != value) { return {}; }
    return t;
}

static_assert(tv::overhead_max_cm - tv::dolly_min_cm < 4096);
inline constexpr int row_max(unsigned row) noexcept {
    return row % (2*views) == slot(0,tv::Preset::overhead,false) ? tv::overhead_max_cm : tv::dolly_max_cm;
}
inline constexpr std::optional<Trim> decode_row(unsigned row, uint64_t value) noexcept {
    const auto t = decode(value);
    return t && row < slots && t->dolly <= row_max(row) ? t : std::nullopt;
}

struct Table {
    static_assert(std::atomic<uint64_t>::is_always_lock_free);
    std::array<std::atomic<uint64_t>, slots> rows{};
    std::optional<Trim> get(const tv::Evidence& e) const noexcept {
        if (e.status != tv::Status::unchanged || e.view < tv::Preset::ballpark || e.view > tv::Preset::side) { return {}; }
        if (e.stadium < parks) {
            const auto value = rows[slot(e.stadium,e.view,e.batting)].load(std::memory_order_relaxed);
            if (value) { return decode_row(slot(e.stadium,e.view,e.batting),value); }
        }
        const auto row = slot(parks,e.view,e.batting);
        return decode_row(row,rows[row].load(std::memory_order_relaxed));
    }
};

struct Placement {
    tv::Adjustment forward{};
    float lift{}, side{};
};
inline Placement place(const tv::Evidence& e, const trace::NativeSource& n,
    float dolly, float lift, const tv::Tunings& legacy, std::optional<Trim> trim) noexcept {
    if (!trim || !valid(*trim) || trim->dolly > row_max(slot(0,e.view,e.batting))) {
        return {tv::adjust(e,n,dolly,lift,legacy)};
    }
    auto change = tv::adjust(e,n,dolly,lift,legacy,tv::Tuning{trim->dolly,trim->fov});
    if (e.view < tv::Preset::ballpark || e.view > tv::Preset::side ||
        e.status != tv::Status::unchanged || e.frame != n.frame || !trace::valid_source(n) ||
        (!change.applied() && change.status != tv::Status::unchanged) ||
        (!trim->height && !trim->side)) { return {change}; }
    // A manual, small camera-relative trim is not collision detection. Refuse
    // the entire lateral/vertical trim if it would compromise the field floor.
    const auto distance = dolly + change.dolly_delta;
    const auto pitch = n.pose.rotation[0] * 0.01745329252f;
    const auto height = n.pose.location[2] + std::sin(pitch) * distance + std::cos(pitch) * (lift + trim->height);
    if (!std::isfinite(height) || std::abs(n.pose.rotation[2]) > .01f ||
        height < 125 || distance < 5900 || distance > tv::ballpark_max_dolly ||
        n.focus_distance - distance < (trim->dolly > tv::dolly_max_cm ? tv::overhead_standoff : 1400.f) ||
        lift < 0 || lift > 80) {
        return {change.applied() ? change : tv::Adjustment{0,tv::Status::clearance_needed}};
    }
    if (change.status == tv::Status::unchanged) { change.status = tv::Status::applied; }
    return {change, float(trim->height), float(trim->side)};
}

// Only return an existing spectator quality boost towards the native slope.
// Never widen the visible set or select a more aggressive LOD than stock.
class CrowdBudget {
public:
    bool update(slow_shots::Rig rig, double ms) noexcept {
        if (!slow_shots::crowd_eligible(rig) || !(ms > 0 && ms <= 150)) { rig = slow_shots::Rig::none; }
        if (rig != m_rig || rig == slow_shots::Rig::none) {
            m_rig = rig; m_run = 0; return false;
        }
        if (m_run < 6) { m_run = ms >= 35.5 ? m_run + 1 : 0; }
        return m_run >= 6;
    }
    static float slope(float user) noexcept {
        return user > 0 && user < 1 ? (std::min)(1.f,user * 1.5f) : user;
    }
private:
    slow_shots::Rig m_rig{};
    unsigned m_run{};
};

enum Trigger : unsigned { stall=1, slow=2, crossing=4, jump=8, shadow=16, cut=32, crowd=64, clip=128, sustained=256 };
struct Sample {
    uint64_t ns{}, frame{};
    float ms{}, x{}, y{}, z{}, pitch{}, yaw{}, fov{}, dolly{}, lift{}, depth{}, target_y{};
    int preset{}, mode{}, guard{}, repair{}, rig{}, shadows{};
    unsigned flags{};
    bool target{}, relief{};
    float right{}, eye_delta{};
    trace::Vector aim{};
    uint32_t native_frame{};
    bool paired{}, pinned{};
    trace::Vector source_pos{}, source_rot{};
    bool source_valid{};
    int preshadows{}, instances{}, lods{};
    float cot_in{}, cot_out{}, slope_in{}, slope_out{}, bias_out{};
    uint64_t cull_calls{}, player_calls{}, restored{}, intentional_off{};
    int seat_index{-1};
    bool rhi_pages{}, single_roof{}, native_pages{};
    void record_aim(const trace::NativeSource& n, float base) noexcept {
        if (!(base >= 5 && base <= 175 && n.pose.aspect_valid && n.pose.aspect > 0 && n.pose.aspect <= 3)) { return; }
        target = true;
        native_frame = n.frame;
        aim = n.look_at;
        depth = n.focus_distance - dolly;
        target_y = depth > 0 ? -lift * n.pose.aspect / (depth * std::tan(base*.00872664626f)) : 0;
    }
};

// Diagnostic only. A hitch, menu, discontinuity or missing eye cannot arm
// the trigger. Keep unknown camera families observable without changing them.
struct Pressure {
    unsigned bits{}, length{}, slow_count{};
    uint64_t last_trigger{};
    bool latched{};
    bool observe(const Sample& s, bool changed) noexcept {
        if (changed || !s.paired || !s.source_valid || !(s.ms > 0 && s.ms <= 120)) {
            bits = length = slow_count = 0;
            latched = false;
            return false;
        }
        slow_count -= bits >> 15;
        bits = ((bits << 1) | unsigned(s.ms >= 37.5f)) & 0xffffu;
        slow_count += bits & 1;
        if (length < 16) { ++length; }
        if (slow_count <= 3) { latched = false; }
        if (latched || length < 16 || slow_count < 12 ||
            (last_trigger && s.ns - last_trigger < 5'000'000'000)) { return false; }
        last_trigger = s.ns;
        latched = true;
        return true;
    }
};

// One bounded producer, no disk IO, formatting or dynamic storage in tick.
// Keep a running window and context around rare incidents long after they pass.
enum class Mark : unsigned { automatic, overshot, high, low, outside, jump, fps, unspecified };
inline constexpr const char* marks[]{"Infer from previous 5 seconds","Overshot","Too high","Too low",
    "Outside stadium","Jump","Low FPS","Unclassified"};
struct History {
    static constexpr unsigned before = 15, after = 15, count = 96, capacity = 1024;
    struct Incident {
        uint64_t trigger{};
        unsigned size{};
        std::array<Sample,before + after + 1> context{};
    };
    std::array<Sample,capacity> ring{};
    std::array<Incident,count> events{};
    struct Bookmark {
        uint64_t trigger{};
        Mark category{};
        unsigned size{};
        std::array<Sample,360> context{};
    };
    std::array<Bookmark,12> bookmarks{};
    unsigned marked{};
    bool mark(Mark category) noexcept {
        if (!total || unsigned(category)>=std::size(marks)) { return false; }
        auto& m = bookmarks[marked++ % bookmarks.size()];
        m.trigger = ring[(total-1)%capacity].ns;
        m.size = 0;
        unsigned flags{};
        for (size_t i=0; i<total && i<m.context.size(); ++i) {
            const auto& s=ring[(total-1-i)%capacity];
            if (m.trigger-s.ns > 5'000'000'000) { break; }
            flags |= s.flags;
            m.context[m.size++] = s;
        }
        m.category = category!=Mark::automatic ? category :
            (flags&crossing) ? Mark::overshot : (flags&jump) ? Mark::jump :
            (flags&(slow|sustained)) ? Mark::fps : Mark::unspecified;
        return true;
    }
    uint64_t total{}, triggers{};
    unsigned streak{}, remaining{};
    Pressure pressure{};
    void push(Sample s) noexcept {
        if (!(s.ms > 0 && std::isfinite(s.ms)) || !s.ns) { return; }
        const auto& prev = ring[(total + capacity - 1) % capacity];
        if (total && s.ns <= prev.ns) { return; }
        const bool gap = total && s.ns - prev.ns > 500'000'000;
        const bool source_cut = s.source_valid && prev.source_valid &&
            (std::abs(s.source_pos[0]-prev.source_pos[0]) > 750 ||
             std::abs(s.source_pos[1]-prev.source_pos[1]) > 750 ||
             std::abs(s.source_pos[2]-prev.source_pos[2]) > 750 ||
             trace::angle_delta(s.source_rot[1],prev.source_rot[1]) > 30);
        const bool changed = !total || gap || source_cut || prev.pinned != s.pinned ||
            prev.preset != s.preset || prev.mode != s.mode ||
            std::abs(prev.fov - s.fov) > 8 || trace::angle_delta(prev.yaw,s.yaw) > 30 ||
            std::abs(prev.x-s.x) > 750 || std::abs(prev.y-s.y) > 750 || std::abs(prev.z-s.z) > 750;
        if (changed) { s.flags |= cut; streak = 0; }
        if (s.ms >= 50) { s.flags |= stall; }
        if (s.ms > 1000.f/29) {
            if (streak < 6) { ++streak; }
            if (streak == 6) { s.flags |= slow; }
        } else { streak = 0; }
        if (s.target && s.depth <= 0) { s.flags |= crossing; }
        if (s.target && s.depth > 0 && std::abs(s.target_y) > 1.05f) { s.flags |= clip; }
        if ((!changed && (std::abs(s.dolly-prev.dolly) > 100 || std::abs(s.lift-prev.lift) > 50)) ||
            (s.paired && s.eye_delta > .1f)) { s.flags |= jump; }
        if (pressure.observe(s,changed || s.ns-prev.ns > 150'000'000)) { s.flags |= sustained; }
        if (total && (s.shadows != prev.shadows || s.preshadows != prev.preshadows)) { s.flags |= shadow; }
        if (total && s.relief != prev.relief) { s.flags |= crowd; }
        const auto onset = s.flags & ~(cut | (changed ? 0u : (prev.flags & (crossing | clip | slow | stall | jump))));
        if (remaining && !gap) {
            auto& event = events[(triggers-1)%count];
            event.context[event.size++] = s;
            --remaining;
        } else if (onset) {
            auto& event = events[triggers++%count];
            event.trigger = s.ns; event.size = 0;
            const auto keep = gap ? 0u : unsigned((std::min)(total,uint64_t(before)));
            for (auto i=keep; i; --i) { event.context[event.size++] = ring[(total-i)%capacity]; }
            event.context[event.size++] = s; remaining = after;
        } else if (gap) { remaining = 0; }
        ring[total++ % capacity] = s;
    }
};

class Recorder {
public:
    void enable(bool on) {
        std::lock_guard lock{m_mutex};
        if (on && !m_data) { m_data = std::make_unique<History>(); }
        if (on && !m_rows) { m_rows.reset(new ScoreRow[Scores::capacity]); }
        rhi.take(); scene.take();
        enabled.store(on,std::memory_order_release);
    }
    Timing rhi, scene;
    std::atomic<unsigned> marked{};
    bool mark(Mark reason) {
        std::unique_lock lock{m_mutex,std::try_to_lock};
        if (!lock || !m_data || !m_data->mark(reason)) { return false; }
        marked.store(unsigned((std::min)(size_t(m_data->marked),m_data->bookmarks.size())));
        return true;
    }
    bool push(Sample s) {
        const auto r = rhi.take(), v = scene.take();
        std::unique_lock lock{m_mutex,std::try_to_lock};
        if (!lock) { m_missed.fetch_add(1,std::memory_order_relaxed); return false; }
        if (!m_data || !m_rows || !enabled.load(std::memory_order_relaxed)) { return false; }
        const auto before = m_data->pressure.last_trigger;
        const auto index = m_data->total;
        m_data->push(s);
        if (index != m_data->total) {
            s.flags = m_data->ring[index%History::capacity].flags;
            m_rows[index%Scores::capacity] = {r,v,s.ms,s.source_pos[0],s.source_pos[1],s.source_pos[2],
                s.preset,s.mode,s.rig,s.shadows,s.preshadows,s.seat_index,s.flags,s.pinned,s.paired,
                s.source_valid,s.rhi_pages,s.single_roof,s.native_pages};
        }
        retained.store(unsigned((std::min)(m_data->triggers,uint64_t(History::count))),std::memory_order_relaxed);
        return before != m_data->pressure.last_trigger;
    }
    std::unique_ptr<History> copy() {
        auto result = std::make_unique<History>();
        std::lock_guard lock{m_mutex};
        if (!m_data) { return {}; }
        *result = *m_data; return result;
    }
    Scores scores() {
        Scores result;
        result.rows.reserve(Scores::capacity);
        std::lock_guard lock{m_mutex};
        if (!m_data || !m_rows) { return result; }
        result.total=m_data->total; result.missed=m_missed.load();
        const auto end = size_t(result.total%Scores::capacity);
        if (result.total>=Scores::capacity) {
            result.rows.insert(result.rows.end(),m_rows.get()+end,m_rows.get()+Scores::capacity);
        }
        result.rows.insert(result.rows.end(),m_rows.get(),m_rows.get()+end);
        return result;
    }
    void clear() {
        auto fresh = std::make_unique<History>();
        std::lock_guard lock{m_mutex};
        m_data.swap(fresh); retained.store(0); marked.store(0); m_missed.store(0);
        rhi.take(); scene.take();
    }
    std::atomic<bool> enabled{};
    std::atomic<unsigned> retained{};
private:
    std::mutex m_mutex;
    std::unique_ptr<History> m_data;
    std::unique_ptr<ScoreRow[]> m_rows;
    std::atomic<uint64_t> m_missed{};
};

enum class Command : uint8_t { none, pin, release, recall, detect, visit, adjust, store, clear,
    ticket, direct, favorite, next, previous, program, resume, step,
    remember, forget, recent, discard, look, save_board, local, store_local, clear_local, rebase, reset };
enum class Mode : uint8_t { manual, season, director, smart };
enum class Feedback : uint8_t { idle, retry, unavailable, changed, empty, invalid, stored, cleared, applied };
struct Stand : seats::Library {
    // UI posts a command; only the camera publisher consumes it, once per pair.
    std::atomic<Command> command{};
    std::atomic<Feedback> feedback{};
    std::atomic<unsigned> park{seats::unknown};
    std::mutex edit;
    seats::Library spirits;
    std::array<std::array<broadcast::Park,seats::parks>,2> settings{};
    broadcast::Park& setup(bool legacy, unsigned id) noexcept { return settings[legacy][id]; }
    broadcast::Show show{};
    broadcast::Cuts cuts{};
    broadcast::Recent history{}; // edit protects both history and settings.
    std::atomic<bool> recording{}, continuous{};
    std::atomic<unsigned> playing{seats::unknown};
    unsigned history_park{seats::unknown};
    bool edition{};
    std::atomic<Mode> mode{};
    std::atomic<Mode> armed{};
    bool needs_pitch() const noexcept {
        const auto intent=mode.load(std::memory_order_relaxed);
        return intent==Mode::director || (intent==Mode::smart && !continuous.load(std::memory_order_relaxed)) ||
            armed.load(std::memory_order_relaxed)!=Mode::manual;
    }
    std::atomic<unsigned> selected{seats::unknown};
    seats::Library& library(bool legacy) noexcept { return legacy ? spirits : *this; }
    void unpin() noexcept {
        armed.store(Mode::manual); mode.store(Mode::manual); active.store(false);
    }
    struct Request { uint64_t time{}; unsigned park{}, index{}; seats::Trim trim{}; } pending;
    void post(Command action, uint64_t now, unsigned expected = seats::unknown, unsigned index = 0,
        seats::Trim trim = {}) {
        std::scoped_lock guard{edit};
        if (command.load()==Command::reset || (command.load()==Command::release && action!=Command::release)) { return; }
        pending = {now,expected,index,trim};
        feedback.store(Feedback::idle);
        command.store(action,std::memory_order_release);
    }
    std::atomic<bool> active{}, saved{};
    uintptr_t world{}, manager{};
    uint64_t last{}, epoch{}, frame{};
    Seat seat{}, pair{}, anchor{}, before_aim{};
    unsigned seat_park{seats::unknown};
    void reset() noexcept {
        world = manager = last = epoch = frame = 0; seat = pair = anchor = {};
        seat_park = seats::unknown;
        park.store(seats::unknown); feedback.store(Feedback::idle);
        saved.store(false); active.store(false); command.store(Command::none);
        selected.store(seats::unknown); mode.store(Mode::manual);
        armed.store(Mode::manual);
        stop_history();
        before_aim={}; playing.store(seats::unknown);
    }
    void stop_history() noexcept {
        recording.store(false); history_park=seats::unknown;
        cuts.stable=0;
        if (mode.load()!=Mode::smart) { cuts={}; }
    }
    void tune_in() noexcept {
        seat=anchor=show.poses[show.step]; before_aim={};
        selected.store(show.plan.order[show.step]-1);
        playing.store(show.plan.rotation==broadcast::Rotation::off ? seats::unknown : show.step);
    }
    void start(unsigned current, bool legacy) noexcept {
        broadcast::Show candidate{};
        if (!candidate.prepare(setup(legacy,current),library(legacy),current,legacy)) {
            feedback.store(Feedback::empty); return;
        }
        show=candidate;
        tune_in(); seat_park=current;
        continuous.store(show.continuous());
        saved.store(true); mode.store(Mode::smart);
        feedback.store(Feedback::applied);
    }

    bool visit(unsigned current, unsigned index, Mode intent, bool legacy) noexcept {
        const auto v=library(legacy).lookup(current,index,legacy);
        if (!v.valid) { feedback.store(Feedback::empty); return false; }
        seat=anchor=v; before_aim={}; seat_park=current; selected.store(index);
        saved.store(true); mode.store(intent); active.store(intent!=Mode::director);
        feedback.store(Feedback::applied);
        return true;
    }
    template<class Identify>
    void consume(uint64_t now, const Seat& input, bool camera_cut, Identify identify, bool legacy) noexcept {
        // Only a pending button press takes this path. Never wait on ImGui,
        // profile serialization or another thread to produce an eye.
        std::unique_lock lock{edit,std::try_to_lock};
        if (!lock) { return; }
        const auto action = command.exchange(Command::none);
        if (action == Command::none) { return; }
        if (action == Command::reset) { reset(); history.rows={}; return; }
        if (action == Command::release) { unpin(); feedback.store(Feedback::idle); return; }
        if (action == Command::forget) { stop_history(); history.rows={}; return; }
        if (action!=Command::remember && action!=Command::discard && action!=Command::detect) {
            armed.store(Mode::manual);
        }
        if (camera_cut || !pending.time || now < pending.time || now - pending.time > 500'000'000) {
            feedback.store(Feedback::retry); return;
        }
        auto& lib=library(legacy);
        const auto id = identify();
        const auto current = id < tv::park_count(legacy) ? id : seats::unknown;
        park.store(current);
        if (recording.load() && current!=history_park) { stop_history(); }
        if (seat_park < seats::parks && current != seat_park) {
            seat = anchor = {}; seat_park = seats::unknown;
            saved.store(false); unpin(); selected.store(seats::unknown);
            if (action!=Command::detect) { feedback.store(Feedback::changed); return; }
        }
        if (action == Command::pin) {
            mode.store(Mode::manual); selected.store(seats::unknown);
            seat = input; anchor = seats::neutral(input); before_aim={}; seat_park = current;
            saved.store(true); active.store(true); return;
        }
        if (action == Command::recall) {
            if (seat.valid) { mode.store(Mode::manual); active.store(true); }
            else { feedback.store(Feedback::unavailable); }
            return;
        }
        if (current >= seats::parks) { feedback.store(Feedback::unavailable); return; }
        if (action == Command::detect) { return; }
        if (action==Command::remember) {
            history.rows={}; history_park=current; recording.store(true);
            cuts.stable=0; return;
        }
        if (action==Command::next || action==Command::previous) {
            if (mode.load()==Mode::smart && show.advance(action==Command::next)) {
                tune_in(); feedback.store(Feedback::applied); return;
            }
            visit(current,lib.cycle(current,selected.load(),action==Command::next,legacy),Mode::manual,legacy);
            return;
        }
        if (action==Command::ticket || action==Command::direct || action==Command::favorite) {
            if (pending.park!=seats::unknown && pending.park!=current) { feedback.store(Feedback::changed); return; }
            visit(current,lib.favorite(current),action==Command::direct ? Mode::director :
                action==Command::ticket ? Mode::season : Mode::manual,legacy);
            return;
        }
        if (current != pending.park) {
            feedback.store(Feedback::changed); return;
        }
        auto& cfg=setup(legacy,current);
        if (action==Command::program) { start(current,legacy); return; }
        if (action==Command::resume || action==Command::step) {
            if (mode.load()!=Mode::smart) { feedback.store(Feedback::unavailable); return; }
            if (action==Command::resume) { show.started=false; show.latched=false; return; }
            if (pending.index>=broadcast::steps || !show.poses[pending.index].valid) {
                feedback.store(Feedback::empty); return;
            }
            show.step=pending.index; show.pending_next=false; tune_in(); return;
        }
        if (action==Command::recent || action==Command::discard) {
            auto* row=history.find(pending.index);
            if (!recording.load() || current!=history_park || !row || !seats::valid(row->pose)) {
                feedback.store(Feedback::unavailable); return;
            }
            if (action==Command::discard) { *row={}; return; }
            seat=anchor=row->pose; before_aim={}; seat_park=current;
            selected.store(seats::unknown); mode.store(Mode::manual);
            saved.store(true); active.store(true); return;
        }
        if (action==Command::local || action==Command::clear_local || action==Command::store_local) {
            if (pending.index>=broadcast::extras) { feedback.store(Feedback::invalid); return; }
            auto& row=cfg.local[pending.index];
            if (action==Command::clear_local) { row={}; feedback.store(Feedback::cleared); return; }
            if (action==Command::local) {
                if (!seats::valid(row)) { feedback.store(Feedback::empty); return; }
                seat=anchor=row; before_aim={}; seat_park=current;
                selected.store(seats::count+pending.index); mode.store(Mode::manual);
                saved.store(true); active.store(true); return;
            }
        }
        if (action==Command::look || action==Command::save_board || action==Command::store_local || action==Command::rebase) {
            const auto neutral=seats::neutral(seat);
            if (!active.load() || current!=seat_park || !neutral.valid) {
                feedback.store(Feedback::unavailable); return;
            }
            if (action==Command::save_board) { cfg.board=neutral; feedback.store(Feedback::stored); return; }
            if (action==Command::store_local) {
                cfg.local[pending.index]=neutral; feedback.store(Feedback::stored); return;
            }
            if (action==Command::rebase) {
                seat=anchor=neutral; before_aim={}; feedback.store(Feedback::applied); return;
            }
            const auto original=before_aim.valid ? before_aim : neutral;
            const auto v=broadcast::aim(original,broadcast::Aim(pending.index),cfg.board);
            if (!v.valid) { feedback.store(Feedback::invalid); return; }
            before_aim=original; seat=v; feedback.store(Feedback::applied); return;
        }
        if (pending.index >= seats::count) { feedback.store(Feedback::invalid); return; }
        auto& row = lib.book.rows[current][pending.index];
        if (action == Command::clear) {
            row = {};
            if (lib.favorite(current)==pending.index) { lib.favorites[current]=0; }
            feedback.store(Feedback::cleared); return;
        }
        if (action == Command::visit) {
            visit(current,pending.index,Mode::manual,legacy); return;
        }
        if (!active.load() || current != seat_park || !anchor.valid) {
            feedback.store(Feedback::unavailable); return;
        }
        if (action == Command::adjust) {
            const auto v = seats::adjust(anchor,pending.trim);
            if (!v.valid) { feedback.store(Feedback::invalid); return; }
            seat = v; before_aim={}; feedback.store(Feedback::applied);
        } else if (action == Command::store) {
            const auto v = seats::neutral(seat);
            if (!v.valid) { feedback.store(Feedback::invalid); return; }
            row = v; feedback.store(Feedback::stored);
        }
    }

    struct NoPark { unsigned operator()() const noexcept { return seats::unknown; } };
    struct NoReplay { tv::Replay operator()(unsigned) const noexcept { return tv::Replay::unknown; } };
    template<class Identify = NoPark, class Observe = NoReplay>
    Seat sample(uintptr_t w, uintptr_t pcm, uint64_t e, uint64_t f, uint64_t now,
        bool first, Seat input, bool camera_cut = false, Identify identify = {},
        unsigned live_pitch_park = seats::unknown, bool legacy = false,
        const shot::Identity* identity=nullptr, broadcast::Phase phase=broadcast::Phase::unknown,
        Observe observe={}) noexcept {
        if (!w || !pcm || !now || !e || !input.valid || !trace::finite(input.pos) ||
            !trace::finite(input.rotation) || !trace::finite(input.offsets)) {
            if (first) { reset(); }
            return {};
        }
        // A park lookup alone does not subscribe to frame updates. Only a
        // retained pose requires uninterrupted samples between button presses.
        if (world && (world != w || manager != pcm || legacy!=edition || now < last ||
            ((seat.valid || recording.load()) && now-last > 250'000'000))) {
            reset(); return {};
        }
        if (e == epoch && f == frame) { return pair; }
        if (!first) { return {}; }
        edition=legacy;
        if (command.load(std::memory_order_acquire) != Command::none) {
            consume(now,input,camera_cut,identify,legacy);
        } else if (!camera_cut && live_pitch_park<tv::park_count(legacy) && armed.load()!=Mode::manual) {
            std::unique_lock lock{edit,std::try_to_lock};
            if (lock && command.load()==Command::none) {
                const auto request=armed.exchange(Mode::manual);
                if (request!=Mode::manual) {
                    park.store(live_pitch_park);
                    if (request==Mode::smart) { start(live_pitch_park,legacy); }
                    else { visit(live_pitch_park,library(legacy).favorite(live_pitch_park),request,legacy); }
                }
            }
        }
        const auto intent=mode.load(std::memory_order_relaxed);
        if (live_pitch_park<parks && ((intent!=Mode::manual && live_pitch_park!=seat_park) ||
            (recording.load() && live_pitch_park!=history_park))) {
            reset(); return {};
        }
        const bool pitch=!camera_cut && live_pitch_park<tv::park_count(legacy) && live_pitch_park==seat_park;
        if (intent==Mode::director) {
            if (active.load()!=pitch) { active.store(pitch); }
        }
        if ((intent==Mode::smart && !show.continuous()) || recording.load(std::memory_order_relaxed)) {
            const auto reason=identity ? shot::compare(cuts.previous,*identity) : shot::Change::unavailable;
            if (reason==shot::Change::owner) { reset(); return {}; }
            const bool edge=cuts.change(input,camera_cut,identity,reason);
            if (edge && cuts.stable>=3 && recording.load()) {
                std::unique_lock lock{edit,std::try_to_lock};
                if (lock) { history.add(seats::neutral(cuts.last)); }
            }
            if (edge || camera_cut) { cuts.stable=0; }
            if (!camera_cut && cuts.stable<3) { ++cuts.stable; }
            cuts.last=input;
            if (intent==Mode::smart) {
                if (show.pitch_edge(pitch,now)) { tune_in(); }
                const auto current=pitch ? broadcast::Phase::pitch :
                    (camera_cut || phase==broadcast::Phase::pitch) ? broadcast::Phase::unknown : phase;
                const bool wanted=show.choose(current,edge,[&] { return observe(seat_park); });
                if (active.load()!=wanted) { active.store(wanted); }
            }
        } else if (intent==Mode::smart && !active.load()) {
            active.store(true);
        }
        world = w; manager = pcm; epoch = e; frame = f; last = now;
        pair = active.load() ? seat : Seat{};
        return pair;
    }
};

// Observe the existing physical XInput callback. Never poll or consume buttons.
struct Shortcuts {
    enum class Action : uint8_t { none, next, previous, broadcast, favorite, pin, recenter, mark };
    static constexpr uint16_t keys[]{0,1,2,4,8,0x1000,0x2000,0x4000,0x8000,0x100,0x200};
    static constexpr uint16_t modifiers[]{0,0x20,0x40,0x80};
    static constexpr unsigned count = unsigned(Action::mark);
    std::atomic<uint32_t> bindings{};
    std::atomic<bool> down{true};
    std::atomic<uint64_t> pending{};
    static constexpr unsigned button(uint32_t mapping, unsigned i) {
        return (mapping>>(4*i)) & 15;
    }
    static constexpr bool valid(uint32_t mapping) {
        unsigned used{};
        if (mapping>>30) { return false; }
        for (unsigned i=0;i<count;++i) {
            const auto key=button(mapping,i);
            if (!key) { continue; }
            if (key>=std::size(keys) || (used & (1u<<key))) { return false; }
            used |= 1u<<key;
        }
        return true;
    }
    void configure(uint32_t mapping) noexcept {
        bindings.store(0); pending.store(0); down.store(true);
        if (valid(mapping)) { bindings.store(mapping); }
    }
    void input(uint32_t mapping, unsigned buttons, bool usable, uint64_t now) noexcept {
        const auto mod=modifiers[mapping>>28];
        if (!mod || !usable) { down.store(true); pending.store(0); return; }
        if (!buttons || buttons==mod) { if (down.load()) { down.store(false); } return; }
        if (!(buttons & mod) || down.exchange(true)) { return; }
        for (unsigned i=0;i<count;++i) {
            if ((keys[button(mapping,i)]|mod)==buttons) {
                pending.store((now & ~uint64_t{255}) | (i+1));
                break;
            }
        }
    }
    Action take(uint64_t now) noexcept {
        const auto stamp=pending.exchange(0);
        const auto start=stamp & ~uint64_t{255};
        return stamp && now>=start && now-start<250'000'000 ? Action(stamp&255) : Action::none;
    }
};

struct State {
    player_focus::Distances focus;
    std::atomic<bool> preserve_plate{};
    bool plate_supported{}; // Published with the verified native player layout.
    plate::Window plate_window; // Game thread only.
    std::array<std::atomic<uint64_t>, 2> plate_restores{};
    Comfort comfort;
    Shortcuts shortcuts;
    std::future<bool> report;
    std::atomic<bool> roof_check{};
    std::atomic<bool> ease{}, extended{}, crowd{}, haptics{};
    std::atomic<bool> extra_shadows{}, preshadows{};
    std::atomic<slow_shots::Status> pre_status{};
    std::atomic<int> strength{65};
    std::atomic<bool> relief{};
    std::atomic<unsigned> current_slot{slots};
    Table trims;
    CrowdBudget budget;
    Recorder recorder;
    Stand stand;
    Sample pending{};
    uint64_t seen_epoch{};
    bool tick(slow_shots::Rig rig, double ms, slow_shots::Status status, bool pinned = false) {
        const bool requested = crowd.load(std::memory_order_relaxed);
        const bool active = budget.update(requested && !pinned ? rig : slow_shots::Rig::none, ms);
        if (active != relief.load(std::memory_order_relaxed)) { relief.store(active); }
        bool triggered = false;
        if (pending.ns && recorder.enabled.load(std::memory_order_acquire)) {
            pending.ms = float(ms);
            triggered = recorder.push(pending);
        }
        pending.ns = 0;
        last_rig = rig; shadows = status;
        return triggered;
    }
    slow_shots::Rig last_rig{};
    slow_shots::Status shadows{};
};
} // namespace uevr::prospi::matchday
