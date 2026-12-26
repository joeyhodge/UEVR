#pragma once
#include "mods/vr/ProSpiMatchDay.hpp"
#include "mods/vr/ProSpiProfiles.hpp"
#include <map>

namespace prospi_matchday_tests {
namespace md = uevr::prospi::matchday;
namespace profiles = uevr::prospi::profiles;
namespace tv = uevr::prospi::tv_pitching;
namespace ss = uevr::prospi::slow_shots;
namespace seats = md::seats;

template<class Expect> void seat_library(Expect expect) {
    using C = md::Command;
    for (unsigned park=0; park<seats::parks; ++park) {
        for (unsigned i=0; i<seats::presets; ++i) {
            const auto v = seats::preset(park,i);
            const auto restored = seats::decode(seats::encode(v));
            expect(seats::valid(v) && restored.pos == v.pos && restored.rotation == v.rotation,
                "park preset must be finite, bounded and round-trip exactly");
            const auto y = v.rotation[1]*seats::rad;
            const auto aim = i==0 ? -1844 : (i==4 || i==7) ? 0 : -850;
            expect((aim-v.pos[1])*std::sin(y)-v.pos[0]*std::cos(y) > 0,"starting view looks away from play");
            if (i==7) { expect(v.pos == tv::ballpark_rig(park).origin,"wrong park used for center field"); }
        }
    }
    expect(!seats::preset(22,0).valid && !seats::preset(0,9).valid,"no default for unknown park or custom seat");
    for (auto text : {"","0,0,100,0","0,0,100,0,0,","0,nan,100,0,0","0,0,74,0,0",
        "0,0,100,0,1x","0,0,100,90,0","0,0,100,0,181","1e30,0,100,0,0","0,0,100,inf,0"}) {
        expect(!seats::decode(text).valid,"malformed seat accepted");
    }
    const md::Seat home{{-13.6665f,800.1978f,79.986f},{1.24401f,-89.02527f,0},{717.864f,0,0},true};
    const auto actual = seats::neutral(home);
    expect(actual.valid && uevr::prospi::trace::distance(actual.pos,{-1.46f,82.67f,95.57f}) < .1f,
        "saved seat must contain the neutral position, not the raw eight-meter mount");
    expect(!seats::adjust(actual,{0,0,-100}).valid && !seats::adjust(actual,{201}).valid,
        "unsafe trim crossed the ground or exceeded travel");
    md::Stand stand;
    uint64_t t=100, frame=0;
    unsigned park=13, probes=0;
    const auto identify = [&](){ ++probes; return park; };
    const auto sample = [&](bool cut=false) {
        ++frame; return stand.sample(1,2,frame,frame,++t,true,home,cut,identify);
    };
    stand.post(C::detect,t);
    expect(!sample().valid && stand.park==park && !stand.saved,"detect must never pin");
    t += 3'000'000'000;
    stand.post(C::visit,t,park,1);
    const auto base=sample();
    expect(base.valid && base.pos==seats::preset(park,1).pos,"idle library lost first selection");
    const auto calls=probes;
    for (int i=0;i<2000;++i) { expect(sample(true).pos==base.pos,"camera change moved a saved seat"); }
    expect(probes==calls,"ordinary pinned frames must not re-read game memory");
    stand.post(C::adjust,t,park,1,{60,40,25,-10,4});
    expect(stand.sample(1,2,frame,frame,t,false,home,false,identify).pos==base.pos,"edit split the eye pair");
    const auto adjusted=sample();
    expect(adjusted.pos[2]==base.pos[2]+25 && adjusted.rotation[0]==base.rotation[0]+4,"height/angle adjustment");
    stand.post(C::adjust,t,park,1,{60,40,25,-10,4});
    expect(sample().pos==adjusted.pos,"repeated adjustment drifted");
    stand.post(C::store,t,park,9);
    expect(sample().pos==adjusted.pos && stand.book.get(13,9).pos==adjusted.pos &&
        !stand.book.get(14,9).valid,"distinct parks with shared rigs must not share saved seats");
    struct Config {
        std::map<std::string,std::string> data;
        const auto& get_key_values() const { return data; }
        void set(std::string k,std::string v) { data.emplace(k,v); }
    } cfg;
    stand.book.save(cfg);
    expect(cfg.data.size()==1,"only explicitly saved poses belong in the profile");
    cfg.data["VR_ProSpiEBaseballSeatV1_1409"]="0,0,100,999,0";
    cfg.data["VR_ProSpiEBaseballSeatV1_1410x"]="0,0,100,0,0";
    cfg.data["VR_ProSpiEBaseballSeatV1_2200"]="0,0,100,0,0";
    md::Stand fresh;
    fresh.book.load(cfg);
    expect(!fresh.active && !fresh.saved && !fresh.book.get(14,9).valid && !fresh.book.get(14,10).valid &&
        fresh.book.get(13,9).pos==adjusted.pos,"profile reload must not activate or accept malformed seats");
    stand.post(C::visit,t,park,10);
    expect(sample().pos==adjusted.pos,"empty slot changed a pin");
    stand.post(C::clear,t,park,9);
    expect(sample().pos==adjusted.pos && !stand.book.get(park,9).valid,"clearing a slot moved the camera");
    stand.post(C::visit,t,park,3);
    ++park;
    expect(!sample().valid && !stand.saved && !stand.active,"park changed during selection");
    stand.post(C::visit,t,park,3);
    expect(!sample(true).valid,"cut authorized a new seat");
    stand.post(C::pin,t);
    expect(sample().pos==home.pos,"library broke existing pin");
    stand.post(C::store,t,park,0);
    sample();
    expect(stand.book.get(park,0).pos==actual.pos,"saved unadjusted dolly twice");
    stand.post(C::clear,t,park,0);
    sample();
    expect(stand.book.get(park,0).pos==seats::preset(park,0).pos,"clear failed to restore factory view");
    stand.post(C::release,t);
    expect(!sample().valid,"return to game camera");
    stand.post(C::recall,t);
    park=seats::unknown;
    expect(!sample().valid,"known pose recalled without stadium proof");
}

template<class Expect> void run(Expect expect) {
    seat_library(expect);
    md::State state{};
    expect(!state.ease && !state.extended && !state.haptics && !state.crowd &&
        !state.recorder.enabled && !state.stand.active, "Match Day must be opt in");
    using Mount = md::PanMount;
    expect(md::conflicting_pan_mount(Mount::plate,{300,2800,950},{300,2800,550}) &&
        md::conflicting_pan_mount(Mount::deck,{-2446.2f,1997.8f,1305},{-3260,2830,1300}),
        "unrelated fixed mounts must not take over a continuous pan");
    expect(!md::conflicting_pan_mount(Mount::plate,{300,2800,950},{300,2800,950}) &&
        !md::conflicting_pan_mount(Mount::deck,{-3260,2830,1300},{-2446.2f,1997.8f,1305}) &&
        !md::conflicting_pan_mount(Mount::deck,{2446.2f,1997.8f,1305},{-3260,2830,1300}) &&
        !md::conflicting_pan_mount(Mount::plate,{300,2800,950},{300,2800,553}) &&
        !md::conflicting_pan_mount(Mount::deck,{300,2800,950},{300,2800,550}),
        "do not discard same-mount, reversed, mirrored or unverified calibrations");
    using P = tv::Preset;
    using T = md::Trim;
    constexpr T wide{-1200,130,30,30}, narrow{1600,70,-30,-30};
    static_assert(md::decode(md::encode(wide)) == wide && md::decode(md::encode(narrow)) == narrow);
    static_assert(!md::encode({-1201}) && !md::encode({0,69}) && !md::encode({0,100,31}));
    static_assert(!md::decode(0) && !md::decode(UINT64_MAX));
    static_assert(md::slot(0,P::unknown,false) == md::slots);
    static_assert(md::slot(UINT32_MAX,P::side,false) == md::slots);
    std::array<bool,md::slots> seen{};
    for (unsigned park = 0; park <= md::parks; ++park) {
        for (const auto& rig : tv::rigs) {
            for (bool batting : {false,true}) {
                const auto idx = md::slot(park,rig.preset,batting);
                expect(idx < seen.size() && !seen[idx],"overlapping TV rows");
                seen.at(idx) = true;
            }
        }
    }
    tv::Evidence proof{tv::Status::unchanged,P::normal,1,7,0,false};
    auto& trims = state.trims;
    trims.rows[md::slot(md::parks,P::normal,false)].store(md::encode(wide));
    trims.rows[md::slot(0,P::normal,false)].store(md::encode(narrow));
    expect(trims.get(proof) == narrow,"local TV override lost");
    proof.batting = true;
    expect(!trims.get(proof),"pitching leaked into batting");
    proof.batting = false; proof.stadium = UINT32_MAX;
    expect(trims.get(proof) == wide,"unknown stadium aliased to park zero");
    proof.status = tv::Status::replay;
    expect(!trims.get(proof),"replay inherited TV override");

    auto& budget = state.budget;
    expect(!state.extra_shadows && !state.preshadows,"experimental shadow expansion enabled by default");
    state.crowd=true;
    for (unsigned i=0;i<25;++i) {
        state.tick(ss::Rig::backstop,48,ss::Status::active,true);
        expect(!state.relief,"seat requested a crowd change");
        state.tick(ss::Rig::plate_pan,48,ss::Status::active);
        expect(!state.relief,"expanded rig requested a crowd change");
    }
    state.crowd=false;
    for (unsigned i=0; i<120; ++i) {
        expect(!budget.update(ss::Rig::none,60),"slow normal shot changed");
        expect(!budget.update(ss::Rig::backstop,33.4),"healthy backstop changed");
    }
    for (unsigned i=0; i<5; ++i) { expect(!budget.update(ss::Rig::backstop,36),"early LOD reduction"); }
    expect(budget.update(ss::Rig::backstop,36) && budget.update(ss::Rig::backstop,32),"budget oscillated");
    expect(!budget.update(ss::Rig::center_replay,55) && !budget.update(ss::Rig::none,55),"cross-rig relief");
    for (auto rig : {ss::Rig::upper_left,ss::Rig::upper_right,ss::Rig::outfield_pan,ss::Rig::side_sweep}) {
        for (unsigned i=0; i<12; ++i) { expect(!budget.update(rig,55),"shadow-only camera changed crowd"); }
    }
    expect(md::CrowdBudget::slope(.25f)==.375f && md::CrowdBudget::slope(.9f)==1 &&
        md::CrowdBudget::slope(1.1f)==1.1f,"stock LOD boundary");

    auto& seat = state.stand;
    md::Seat first{{1,2,3},{0,22,0},{100,5,0},true};
    auto next = first; next.pos[1] += 800;
    seat.post(md::Command::pin,1);
    expect(!seat.sample(1,2,1,0,1,false,first).valid,"secondary committed seat");
    expect(seat.sample(1,2,1,0,2,true,first).valid,"pin failed");
    seat.command.store(md::Command::release);
    expect(seat.sample(1,2,1,0,3,false,next).pos == first.pos,"release split eye pair");
    expect(!seat.sample(1,2,2,1,4,true,next).valid,"release missed");
    seat.post(md::Command::recall,4);
    expect(seat.sample(1,2,3,2,5,true,next).pos == first.pos,"recall lost");
    expect(!seat.sample(2,2,4,3,6,true,next).valid && !seat.saved,"seat survived travel");
    seat.post(md::Command::pin,1);
    seat.sample(1,2,1,1,1,true,first);
    expect(!seat.sample(1,2,2,2,300'000'001,true,next).valid && !seat.active,"stale seat");
    seat.post(md::Command::pin,2);
    expect(!seat.sample(1,2,3,3,600'000'001,true,next).valid && !seat.saved,"late command");
    seat.reset();
    seat.post(md::Command::pin,1);
    expect(!seat.sample(1,2,1,1,2,true,next,true).valid && !seat.saved,"cut seeded a seat");
    seat.post(md::Command::pin,3);
    seat.sample(1,2,2,2,4,true,first);
    seat.post(md::Command::pin,5);
    expect(seat.sample(1,2,3,3,6,true,next,true).pos == first.pos &&
        seat.sample(1,2,3,3,7,false,next,true).pos == first.pos,"same-owner pan broke pin or split eyes");
    seat.post(md::Command::release,8);
    expect(!seat.sample(1,2,4,4,9,true,next,true).valid && seat.saved,"release ignored on a cut");
    seat.post(md::Command::recall,10);
    expect(!seat.sample(1,2,5,5,11,true,next,true).valid,"recall on cut");
    seat.post(md::Command::recall,12);
    expect(seat.sample(1,2,6,6,13,true,next).pos == first.pos,"stable recall failed after cut");
    expect(!seat.sample(1,3,7,7,14,true,next,true).valid && !seat.saved,"cut bypassed manager change");

    auto& rec = state.recorder;
    {
        md::Recorder diagnostic;
        diagnostic.enable(true);
        md::Sample u{.ns=1,.ms=42,.preset=777,.paired=true,.pinned=true,.source_valid=true};
        auto step = [&](float ms) {
            u.ns+=42'000'000; ++u.frame; u.ms=ms;
            return diagnostic.push(u);
        };
        for (int i=0;i<14;++i) { expect(!step(44),"early capture"); }
        u.source_pos[1]=3800;
        for (int i=0;i<13;++i) { expect(!step(46),"borrowed pressure on pinned cut"); }
        u.paired=false;
        for (int i=0;i<20;++i) { expect(!step(44),"unpaired trigger"); }
        u.paired=true;
        expect(!step(300),"single hitch");
        for (int i=0;i<15;++i) { expect(!step(i%4==0?33:43),"early trigger"); }
        expect(step(48),"unknown source not detected");
        for (int i=0;i<200;++i) { expect(!step(48),"retriggered in same sustained dip"); }
        for (int i=0;i<20;++i) { expect(!step(33),"recovery triggered"); }
        for (int i=0;i<11;++i) { expect(!step(42),"early rearm"); }
        expect(step(44),"sustained trigger did not rearm");
    }
    md::Sample s{.ns=1,.ms=33};
    rec.push(s);
    expect(!rec.copy(),"disabled recorder allocated history");
    rec.enable(true);
    const auto emit = [&](float ms) { s.ns+=33'000'000; ++s.frame; s.ms=ms; rec.push(s); };
    for (int i=0; i<30; ++i) { emit(33); }
    for (int i=0; i<6; ++i) { emit(36); }
    for (int i=0; i<2000; ++i) { emit(33); }
    auto report = rec.copy();
    const auto& e = report->events[0];
    expect(report->triggers==1 && e.size==31 && (e.context[15].flags & md::slow) &&
        e.context[0].frame==21 && e.context[30].frame==51, "missing incident context after wrap");
    for (int i=0; i<120; ++i) {
        emit(60); for (int j=0; j<20; ++j) { emit(33); }
    }
    rec.enable(false);
    const auto count = rec.copy()->total;
    emit(200);
    expect(rec.retained==md::History::count && rec.copy()->total==count,"stop/wrap");
    rec.clear(); rec.enable(true); s.target = true; s.depth = -1;
    emit(33); emit(33); rec.push(s);
    expect(rec.copy()->total==2 && rec.copy()->triggers==1 &&
        (rec.copy()->ring[0].flags & md::crossing),"aim crossing or duplicate sample");
    s.ns+=800'000'000; s.depth=3; s.target_y=-1.3f; emit(33);
    expect(rec.copy()->events[1].size==1 && (rec.copy()->ring[2].flags & md::clip),"hitch borrowed previous context");
    s.paired = true; s.eye_delta = .25f;
    s.dolly=10; s.lift=20;
    uevr::prospi::trace::NativeSource aim{};
    aim.pose.aspect_valid = true; aim.pose.aspect = 2; aim.focus_distance = 90; aim.frame = 17;
    s.record_aim(aim,90); emit(33);
    expect(s.target && s.native_frame == 17 && std::abs(s.target_y + .5f)<.0001f &&
        (rec.copy()->ring[3].flags & md::jump), "eye disagreement or aim sample lost");

    namespace fs = std::filesystem;
    using E = profiles::Edition;
    expect(profiles::identify("eBaseball PRO SPIRIT/Game/prospi-Win64-Shipping.exe")==E::baseball &&
        profiles::identify("Prospi_2024/Game/prospi-Win64-Shipping.exe")==E::spirits &&
        profiles::identify("Prospi_2024/Game/Other.exe")==E::unknown &&
        profiles::identify("prospi-Win64-Shipping.exe")==E::unknown, "edition discrimination");
    auto root = fs::temp_directory_path() / ("prospi-matchday-" + profiles::stamp());
    if (!fs::create_directory(root)) { expect(false,"test temp profile"); return; }
    expect(!profiles::stage(root),"no settings still enabled profiles");
    for (auto file : profiles::files) { std::ofstream{root/file} << "shared"; }
    expect(profiles::stage(root),"split profiles");
    auto a = profiles::select(root,E::baseball), b = profiles::select(root,E::spirits);
    expect(a != b && a != root && b != root && profiles::select(root,E::unknown)==root,"split roots");
    std::ofstream{a/"config.txt"} << "custom";
    expect(!profiles::stage(root) && fs::file_size(a/"config.txt")==6 && fs::exists(b/"camera_presets.json"),
        "repeated split overwrote existing profile");
    for (auto path : {a,b,root}) {
        for (auto file : profiles::files) { fs::remove(path/file); }
        if (path!=root) { fs::remove(path); }
    }
    fs::remove(root/"prospi_editions"/"enabled"); fs::remove(root/"prospi_editions"); fs::remove(root);
}
}
