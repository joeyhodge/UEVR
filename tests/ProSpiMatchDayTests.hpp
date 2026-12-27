#pragma once
#include "mods/vr/ProSpiMatchDay.hpp"
#include "mods/vr/ProSpiParkCard.hpp"
#include "mods/vr/ProSpiProfiles.hpp"
#include <map>
#include <sstream>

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

template<class Expect> void season(Expect expect) {
    md::State state;
    auto& s=state.stand;
    const auto input=seats::preset(7,0);
    uint64_t now=1, f=0;
    unsigned reads{};
    auto step=[&](unsigned proof=seats::unknown,bool cut=false,bool legacy=false) {
        ++f; now+=33'333'333;
        return s.sample(1,2,f,f,now,true,input,cut,[&]{ ++reads; return 7u; },proof,legacy);
    };
    using C=md::Command;
    s.favorites[7]=3;
    s.armed=md::Mode::director;
    expect(!step().valid && !step(7,true).valid && reads==0,"unverified shot armed director");
    const auto anchor=step(7);
    expect(anchor.valid && anchor.pos==seats::preset(7,2).pos && s.mode==md::Mode::director,"director did not take pitch");
    expect(s.sample(1,2,f,f,now,false,input).pos==anchor.pos,"director changed within a pair");
    expect(!step().valid && !s.active && step(7).valid && reads==0,"director leaked into replay or reread stadium");
    expect(!step(6).valid && !s.saved,"director followed another park");
    s.armed=md::Mode::season;
    expect(step(7).valid && step().valid && step(7,true).valid && reads==0,"ticket did not hold through a cut");
    s.post(C::release,now);
    expect(!step(7).valid && !step(7).valid && !s.needs_pitch(),"release failed");
    s.post(C::next,now);
    expect(step().valid && s.selected==3 && reads==1,"seat cycle missed");
    s.post(C::favorite,now);
    expect(step().valid && s.selected==2,"favorite recall");
    expect(s.cycle(7,0,false,false)==8 && s.cycle(7,8,true,false)==0,"empty slots break wrap");
    s.book.rows[7][12]=input;
    state.trims.rows[7*2*md::views].store(md::encode({30,101}));
    const auto card=md::ParkCard::capture(state,7,false);
    expect(card.has_value(),"failed to capture active park");
    if (!card) { return; }
    const auto text=card->encode_for(7,false);
    auto ok=md::ParkCard::parse(text,7,false);
    expect(ok && !md::ParkCard::parse(text,7,true) && !md::ParkCard::parse(text,8,false) &&
        !md::ParkCard::parse(text+"x",7,false) && !md::ParkCard::parse(text.substr(0,text.size()-1),7,false) &&
        !md::ParkCard::parse(std::string(4097,'0'),7,false),"cross-park or malformed import");
    expect(!md::ParkCard::safe_name("../foo") && md::ParkCard::safe_name("Tokyo_1"),"unsafe park file name");
    s.book.rows[7][12]={};
    expect(ok && ok->apply(state,7,false) && s.book.rows[7][12].pos==input.pos &&
        !s.spirits.book.rows[7][12].valid && !ok->apply(state,8,false),"wrong rows on import");
    if (ok) {
        ok->tv_rows.back()=123;
        ok->favorite=4;
        expect(!ok->apply(state,7,false) && s.favorites[7]==3,"partial import on malformed trim");
    }
    s.reset();
    const auto count=reads;
    s.post(C::detect,now); step(seats::unknown,false,true);
    s.spirits.favorites[7]=5;
    s.post(C::ticket,now,7);
    expect(step(seats::unknown,false,true).pos==seats::preset(7,4).pos && reads==count+2,
        "2025 must recheck park on seat requests");
    expect(s.spirits.lookup(19,7,true).pos==seats::preset(20,7).pos &&
        s.spirits.lookup(20,7,true).pos==seats::preset(21,7).pos &&
        !s.spirits.lookup(21,7,true).valid && s.spirits.cycle(7,6,true,true)==7,"2025 center-field table");
    const auto legacy=md::ParkCard::capture(state,7,true);
    expect(legacy && md::ParkCard::parse(legacy->encode_for(7,true),7,true),"2025 round trip");
    expect(legacy && legacy->encode_for(21,true).empty(),"2025 accepted unsupported park");
    s.reset();
    s.armed=md::Mode::director;
    expect(!step(21,false,true).valid && !step(7,true,true).valid &&
        step(7,false,true).pos==seats::preset(7,4).pos && s.mode==md::Mode::director,
        "Director used the wrong edition's seat");
    expect(!step(seats::unknown,false,true).valid && step(7,false,true).valid &&
        !step(8,false,true).valid && !s.saved && reads==count+2,"2025 stale or repeated park lookup");
}

template<class Expect> void controls(Expect expect) {
    using A=md::Shortcuts::Action;
    md::Shortcuts pad;
    constexpr unsigned mapping=0x10000021;
    expect(!pad.bindings && !pad.valid(0x10000011) && !pad.valid(0x1000000f),"shortcuts not opt-in or duplicates");
    pad.configure(mapping);
    pad.input(mapping,0x21,true,1000);
    expect(pad.take(1001)==A::none,"held chord fired on enable");
    pad.input(mapping,0x20,true,1000);
    pad.input(mapping,0x21,true,1000);
    expect(pad.take(1100)==A::next,"chord lost");
    pad.input(mapping,0x21,true,1200);
    expect(pad.take(1300)==A::none,"held chord repeated");
    pad.input(mapping,0,true,1500);
    pad.input(mapping,0x22,true,1700);
    expect(pad.take(400'000'000)==A::none,"stale chord fired");
    const auto a=seats::preset(2,1);
    auto b=a; b.pos[2]+=20; b.rotation[1]+=5;
    auto limited=md::Comfort::limit(b,a,.03f,true,true);
    expect(limited.pos[2]==b.pos[2]-10 && limited.rotation[1]==b.rotation[1]-1.25f,"pan limits");
    expect(md::Comfort::limit(b,a,.2f,true,true).pos==b.pos,"held across hitch");
    md::Comfort c;
    c.vertical=true; c.turn=true;
    uevr::prospi::shot::Identity id{{1,2,3,4},{5,6,7,8},{9,10,11,12},13,14,true,true,false};
    expect(!c.sample(true,1,1,1,id,true,false,a),"first pose changed");
    auto* pan=c.sample(true,2,2,30'000'001,id,true,false,b);
    expect(pan && pan->pos==limited.pos && c.sample(false,2,2,31'000'000,id,true,false,b)==pan,"comfort split eyes");
    id.cut=true;
    expect(!c.sample(true,3,3,60'000'001,id,true,false,a),"comfort crossed cut");
    expect(!c.sample(true,4,4,90'000'001,id,false,false,b),"comfort changed gameplay");
    c.dim=true;
    c.sample(true,5,5,120'000'001,id,false,true,seats::preset(2,2));
    expect(c.relocated==120'000'001 && c.brightness(c.relocated,120'000'001)<1 &&
        c.brightness(c.relocated,300'000'000)==1 && c.brightness(0,100)==1,"seat dim duration");
}
template<class Expect> void broadcast_controls(Expect expect) {
    namespace b=uevr::prospi::matchday::broadcast;
    using C=md::Command;
    constexpr auto overhead=md::slot(2,tv::Preset::overhead,false);
    constexpr md::Trim close{2100,78,-20,0};
    static_assert(md::decode_row(overhead,md::encode(close))==close);
    static_assert(!md::decode_row(overhead+1,md::encode(close)));
    static_assert(!md::decode_row(overhead+md::views,md::encode(close)));
    static_assert(!md::encode({2101}));
    md::ParkCard card{};
    card.tv_rows[3]=md::encode(close);
    const auto card_text=card.encode_for(2,false);
    expect(md::ParkCard::parse(card_text,2,false).has_value(),"extended pitch row lost on export");
    card.tv_rows[8]=md::encode(close);
    expect(!card.valid_for(2,false),"batting row imported extended range");

    struct Config {
        std::map<std::string,std::string> data;
        void set(std::string k,std::string v) { data[k]=v; }
        std::optional<std::string> get(const std::string& k) const {
            const auto it=data.find(k);
            if (it==data.end()) { return {}; }
            return it->second;
        }
    } cfg;
    b::Park setup;
    setup.save(cfg,b::key(false,2));
    expect(cfg.data.empty(),"untouched director saved data");
    setup.plan.preset(b::Style::fan);
    setup.plan.rotation=b::Rotation::manual;
    setup.plan.order={1,0,seats::count+1,5};
    setup.board=seats::preset(2,7);
    setup.local[0]=seats::preset(2,2);
    setup.save(cfg,b::key(false,2));
    b::Park restored;
    restored.load(cfg,b::key(false,2));
    expect(restored.plan==setup.plan && restored.local[0].pos==setup.local[0].pos &&
        restored.board.rotation==setup.board.rotation,"park program round trip");
    restored.load(cfg,b::key(true,2));
    expect(!restored.board.valid && !restored.local[0].valid && restored.plan==b::Plan{},"program crossed editions");
    const auto encoded=b::encode_plan(setup.plan);
    expect(!b::decode_plan(encoded+",1") && !b::decode_plan(encoded.substr(2)) &&
        !b::decode_plan("8"+encoded.substr(1)) && !b::decode_plan(encoded+"999999999999"),
        "bad program accepted");
    for (const bool legacy:{false,true}) {
        md::Stand s;
        unsigned park=2, ids{}, checks{};
        auto status=tv::Replay::live;
        uint64_t now=1, frame{};
        const auto a=seats::preset(2,1), bseat=seats::preset(2,2);
        auto input=a;
        auto take=[&](bool pitch=false, b::Phase phase=b::Phase::unknown, bool gap=false) {
            ++frame; now+=33'333'333;
            return s.sample(1,2,frame,frame,now,true,input,gap,[&]{ ++ids; return park; },
                pitch ? park : seats::unknown,legacy,nullptr,phase,[&](unsigned id){
                    ++checks; return id==park ? status : tv::Replay::unknown;
                });
        };
        auto cmd=[&](C c,unsigned index=0) { s.post(c,now,park,index); };
        auto& settings=s.setup(legacy,park);
        auto& lib=s.library(legacy);
        lib.favorites[park]=2;
        expect(!s.recording && !s.needs_pitch() && !take().valid && !ids && !checks,"director enabled on startup");
        settings.plan.preset(b::Style::traditional);
        s.armed=md::Mode::smart;
        expect(!take().valid && take(true).pos==seats::preset(2,4).pos && !take().valid &&
            !checks && !ids,"traditional TV took over a non-pitch");
        settings.plan.preset(b::Style::immersive);
        cmd(C::program);
        expect(take(true).pos==seats::preset(2,0).pos && !take(false,b::Phase::action).valid,
            "immersive overwrote ball follow");
        settings.plan.preset(b::Style::cinematic);
        cmd(C::program);
        expect(take(true).pos==a.pos && !take(false,b::Phase::show).valid && !checks,"cinematic took over presentation");
        settings.plan.preset(b::Style::premium);
        cmd(C::program);
        expect(take(true).pos==a.pos && take(false,b::Phase::action).valid && checks==1,"live handoff");
        const auto before=ids;
        for (unsigned i=0;i<1000;++i) { take(false,b::Phase::action); }
        expect(checks==1 && ids==before,"steady play reread the match or replay subsystem");
        input=bseat; status=tv::Replay::replay;
        expect(!take(false,b::Phase::action).valid && checks==2,"replay stayed seated");
        status=tv::Replay::unknown; input=a;
        expect(!take(false,b::Phase::action).valid,"unverified cut resumed seat");
        status=tv::Replay::live; input=bseat;
        expect(take(false,b::Phase::action).valid,"eligible live cut failed to return");
        settings.plan.resume=b::Return::manual;
        cmd(C::program);
        expect(take(true).valid && !take().valid && !take(true).valid,"manual return resumed itself");
        cmd(C::resume);
        expect(take(true).valid,"manual resume");
        settings=setup;
        cmd(C::program);
        expect(take().pos==seats::preset(2,0).pos && take(false,b::Phase::show,true).valid &&
            !s.needs_pitch(),"continuous fan lost seat or unnecessarily requested TV proof");
        cmd(C::next);
        expect(s.sample(1,2,frame,frame,now,false,input,false,md::Stand::NoPark{},seats::unknown,legacy).pos==
            seats::preset(2,0).pos,"playlist moved second eye");
        expect(take().pos==bseat.pos && s.playing==2,"manual playlist skip empty");
        cmd(C::previous); take();
        cmd(C::previous);
        expect(take().pos==seats::preset(2,4).pos && s.playing==3,"manual playlist wrap");
        cmd(C::step,1);
        expect(take().valid && s.playing==3 && s.feedback==md::Feedback::empty,"invalid inning slot");
        settings.local[0]={}; cmd(C::program);
        expect(take().valid && s.playing==3 && s.feedback==md::Feedback::empty,"partial program replaced running show");
        cmd(C::store_local,0);
        const auto saved=take();
        expect(settings.local[0].pos==saved.pos && !s.setup(!legacy,2).local[0].valid,"dugout calibration crossed editions");
        cmd(C::local,0);
        expect(take().pos==saved.pos && s.mode==md::Mode::manual,"recall calibrated dugout");
        cmd(C::look,unsigned(b::Aim::board));
        const auto board=take();
        expect(board.pos==saved.pos && board.rotation==settings.board.rotation,"scoreboard moved position");
        cmd(C::look,unsigned(b::Aim::mound));
        expect(take().pos==saved.pos,"aim changed position");
        cmd(C::look,unsigned(b::Aim::original));
        expect(take().rotation==saved.rotation,"aim failed to restore orientation");
        cmd(C::release); take();
        input=a;
        cmd(C::remember);
        take(); take(); take();
        input=bseat;
        expect(!take().valid && s.history.rows[0].pose.pos==a.pos,"previous camera used incoming pose");
        const auto token=s.history.rows[0].id;
        cmd(C::recent,token);
        expect(take().pos==a.pos,"could not pin previous camera");
        take(); input=a; take();
        expect(s.history.rows[0].pose.pos==bseat.pos,"history recorded the pin instead of the game");
        cmd(C::discard,token); take();
        cmd(C::recent,token); take();
        expect(s.feedback==md::Feedback::unavailable,"discarded camera could be selected");
        cmd(C::forget); take();
        expect(!s.recording && s.active,"stopping history moved camera");
        settings.plan.rotation=b::Rotation::pitching;
        cmd(C::program); take(true); take(true); take(true);
        take(); take(true); take(true); take(true);
        expect(s.playing==0,"single missed pitch advanced playlist");
        for (int i=0;i<45;++i) { take(); }
        take(true); take(true);
        expect(s.playing==0,"unconfirmed pitch advanced");
        take(true); take(true);
        expect(s.playing==2,"confirmed return failed or double advanced");
        park=3;
        expect(!take(true).valid && !s.saved && !s.recording && !s.needs_pitch(),"director crossed active stadium");
        uevr::prospi::shot::Identity identity{};
        identity.valid=true;
        identity.world={1,2,3,4}; identity.manager={2,3,4,5};
        const auto owned=[&] {
            ++frame; now+=33'333'333;
            return s.sample(1,2,frame,frame,now,true,input,false,[&] { return park; },
                seats::unknown,legacy,&identity);
        };
        cmd(C::remember); owned(); owned(); owned();
        ++identity.manager.serial;
        expect(!owned().valid && !s.recording && !s.saved,"reused camera manager retained previous cuts");
        cmd(C::remember); owned(); owned(); owned();
        now+=300'000'000;
        expect(!owned().valid && !s.recording,"history crossed time gap");
        cmd(C::remember); owned(); owned(); owned();
        cmd(C::pin); owned();
        cmd(C::reset); owned();
        expect(!s.active && !s.saved && !s.recording && !s.needs_pitch(),"profile reset kept a pin or history");
    }
    b::Recent ring;
    const auto home=seats::preset(2,0);
    ring.add(home);
    const auto stale=ring.rows[0].id;
    for (unsigned i=0;i<b::capacity;++i) { ring.add(home); }
    expect(!ring.find(stale) && !ring.find(0),"stale history selection reused newer pose");
    auto unsafe=home;
    unsafe.pos[2]=30;
    const auto serial=ring.serial;
    ring.add(unsafe);
    expect(serial==ring.serial,"out-of-bounds camera stored");
}

template<class Expect> void run(Expect expect) {
    season(expect);
    controls(expect);
    seat_library(expect);
    broadcast_controls(expect);
    {
        md::State off;
        expect(!off.roof_check && !off.recorder.enabled,"performance experiments must default off");
        auto& r = off.recorder;
        expect(!r.mark(md::Mark::high),"empty history cannot be marked");
        r.enable(true);
        int calls{};
        md::Sample s{.ms=30,.preset=2,.paired=true,.source_valid=true};
        for (unsigned i=1;i<=200;++i) {
            s.ns=i*40'000'000ull; s.frame=i; s.ms=i==161 ? 80.f : 30.f;
            const auto ok = r.rhi.measure([&]{ ++calls; return i!=177; });
            expect(ok==(i!=177),"timing altered validation");
            r.push(s);
        }
        r.push(s);
        expect(r.mark(md::Mark::automatic) && calls==200,"duplicate tick or timing calls");
        const auto h=r.copy();
        expect(h->bookmarks[0].size==126 && h->bookmarks[0].context[0].frame==200 &&
            h->bookmarks[0].context[125].frame==75,"retrospective mark must preserve five seconds");
        for (int i=0;i<15;++i) { r.mark(md::Mark::outside); }
        expect(r.marked==12 && !r.mark(md::Mark(255)),"bounded manual retention");
        r.enable(false);
        auto scores=r.scores();
        md::Stats stats;
        for (auto row:scores.rows) { stats.add(row); }
        expect(stats.rhi_count==200 && scores.total==200 && std::abs(stats.low()-2000.0/110)<.001,
            "scorecard duplicates, timings or slowest percentile");
        std::ostringstream out;
        md::write_scores(out,scores,md::cut);
        expect(out.str().find("camera,2,")!=std::string::npos && out.str().find("mount,2,")!=std::string::npos,
            "scorecard lost source grouping");
        r.clear();
        expect(!r.marked && r.scores().rows.empty(),"clear did not reset recording");
    }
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
