#pragma once
#include "../src/mods/vr/ProSpiCrowdViews.hpp"
#include "../src/mods/vr/ProSpiTickTiming.hpp"
#include <cstring>

namespace prospi_crowd_tests {
template<class Expect> void run(const Expect& expect) {
    using namespace uevr::prospi::crowd;
    constexpr uintptr_t target = 0x9000;
    Family family{};
    const auto owner = uintptr_t(&family);
    struct Data {
        uintptr_t owner{}, state{};
        std::array<char,0x26c> pad{};
        int32_t shadow{-1};
        std::array<char,0x870> pad2{};
        int32_t pass{};
        std::array<char,0x2ac> pad3{};
        uint16_t capture{};
    };
    static_assert(offsetof(Data,shadow)==0x27c && offsetof(Data,pass)==0xaf0 && offsetof(Data,capture)==0xda0);
    std::array<Data,4> v{};
    std::array<uintptr_t,4> src{};
    for (int i=0;i<4;++i) {
        v[i].owner=owner;
        v[i].state=100+i;
        v[i].pass=i+1;
        src[i]=uintptr_t(&v[i]);
    }
    family={uintptr_t(src.data()),2,2,0,target,30};
    struct { std::array<char,0x70> pad; CollectorViews c; } collector{};
    auto& c=collector.c;
    c={{src[0],src[1]},0,2,2};
    uintptr_t blocked{};
    auto run=[&](unsigned mask, bool quad=false) {
        return destinations([&](uintptr_t p,void* dst,size_t n) {
            if (p==blocked) { return false; }
            std::memcpy(dst,reinterpret_cast<const void*>(p),n);
            return true;
        },target,owner,owner,uintptr_t(&collector),mask,quad);
    };
    expect(run(3)==2 && run(1)==0 && !run(0) && !run(7),"Native: only missing visible eye");
    auto reject=[&](auto& field,auto bad) {
        auto saved=field;
        field=static_cast<decltype(saved)>(bad);
        expect(run(family.count==4 ? 15 : 3,true)==0,"Reject mismatched crowd owner, layout or history");
        field=saved;
    };
    reject(family.target,0); reject(family.scene,0); reject(family.capacity,1);
    reject(c.count,1); reject(c.first[1],src[0]); reject(v[1].shadow,0);
    reject(v[1].owner,0); reject(v[0].capture,1); reject(v[1].pass,1); reject(v[1].state,v[0].state);
    blocked=src[1]+0xaf0;
    expect(!run(3),"Unreadable view");
    blocked=0;
    auto copy=src;
    c={{},uintptr_t(copy.data()),4,4};
    family.count=family.capacity=4;
    expect(!run(15) && run(15,true)==14 && run(5,true)==4 && run(9,true)==8,"Verified four views and selective visibility");
    for (unsigned mask=0; mask<32; ++mask) {
        expect(run(mask,true)==(mask<16 ? mask & 14u : 0u) && run(mask,false)==0,
            "Only the enabled four-view family may add visible wide or focus views");
    }
    reject(c.external,0); reject(copy[2],src[1]); reject(v[3].capture,0x100);
    reject(family.count,3); reject(c.capacity,2); reject(v[3].owner,0);
    reject(v[3].state,v[1].state); reject(v[2].pass,1); reject(v[2].shadow,0);
    blocked=src[3]+8;
    expect(!run(15,true),"Reject the entire extension if the final history cannot be read");
    blocked=0;
    Binding call{123,456,3};
    expect(call.accepts(123,456,0,111,111) && !call.accepts(222,456,0,111,111) &&
        !call.accepts(123,455,0,111,111) && !call.accepts(123,456,1,111,111) &&
        !call.accepts(123,456,0,111,112),"Only this active proxy, collector and fresh mesh");

    using Timing = uevr::prospi::TickTiming;
    Timing timing{};
    Timing::Clock::time_point at{};
    auto next=[&](int mode) {
        at+=std::chrono::milliseconds(50);
        return timing.sample(at,mode,0.025);
    };
    expect(!next(0),"No artificial first delta");
    for (int i=0;i<10;++i) { next(0); }
    expect(!next(1) && !timing.current.ticks,"Discard mixed-mode timing windows");
    for (int i=0;i<63;++i) {
        if (auto w=next(1)) {
            expect(w->ticks>=60 && w->engine/w->real==0.5,"Detect half-rate tick clock");
            break;
        }
        expect(i!=62,"Close timing window");
    }
    at+=std::chrono::seconds(2);
    expect(!next(1) && !timing.current.ticks,"Ignore a load or pause gap");
}
}
