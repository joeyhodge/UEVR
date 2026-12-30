#pragma once
#include "mods/vr/ProSpiPlatePair.hpp"

namespace prospi_plate_pair_tests {
template<class Require>
void run(Require require) {
    using namespace uevr::prospi;
    const trace::Pose stock{{-15.58f,309.5f,99.4f},{-2.18f,-87.21f,0},69.703f,0,0,true};
    auto input = stock;
    input.fov = 0; // The stereo view does not supply the source lens.
    require(plate::behind_plate(stock,input), "standard plate stance not recognized");
    auto other = stock;
    other.location[0] *= -1;
    other.rotation[1] = -92.79f;
    require(plate::behind_plate(other,other) && !plate::behind_plate(other,input),
        "mixed plate camera hands");
    auto wide = stock;
    wide.fov = 24;
    auto foul = input;
    foul.location[2] = 1300;
    require(!plate::behind_plate(wide,input) && !plate::behind_plate(stock,foul),
        "another lens or a pop-up authorized plate actors");
    for (unsigned park=0; park<tv_pitching::park_count(false); ++park) {
        for (unsigned seat=0; seat<matchday::seats::presets; ++seat) {
            const auto v = matchday::seats::preset(park,seat);
            require(v.valid && plate::clear_of_plate(v.pos) == (seat != 0),
                "seat too close to catcher or an unobstructed seat excluded");
        }
    }
    const players::Layout layout{0x140000000,0x3365b000,0x6e0,0x7e0,0x388,0x5905d08,false};
    const players::Identity catcher{0x10000,0x140030000,0x20000,15};
    const players::Identity ump{0x30000,0x140030000,0x40000,39};
    // Two hidden models from the saved plate roster (no runtime addresses).
    std::array<float,6> bounds{-20,-1,-20,20,25,20};
    players::Matrix matrix{-1.011f,0,.0045f,0, 0,1.011f,0,0, -.0045f,0,-1.011f,0, -.22f,0,14.12f,1};
    uint32_t role = 3;
    std::array<uintptr_t,8> prefix{0x140010000};
    bool unstable{};
    unsigned sample{};
    auto identify = [&](players::Identity id, uint8_t enabled = 0) {
        const auto read = [&](uintptr_t address, void* out, size_t bytes) {
            if (address == id.state+0x4a8 && bytes == sizeof(role)) { std::memcpy(out,&role,bytes); }
            else if (address == id.transform && bytes == sizeof(prefix)) { std::memcpy(out,prefix.data(),bytes); }
            else if (address == id.state+0x7e0 && bytes == sizeof(bounds)) { std::memcpy(out,bounds.data(),bytes); }
            else if (address == id.transform+0x110 && bytes == sizeof(matrix)) {
                if (unstable && ++sample == 2) { matrix[12] += 1; }
                std::memcpy(out,matrix.data(),bytes);
            } else { return false; }
            return true;
        };
        return plate::identify(read,layout,{id,enabled});
    };
    const auto receiver = identify(catcher);
    require(receiver.has_value() && !identify(catcher,1), "catcher not found or enabled model intercepted");
    auto invalid = catcher;
    invalid.transform += 8;
    require(!identify(invalid), "unaligned renderer transform accepted");
    prefix[0] = 0;
    require(!identify(catcher), "retired native transform accepted");
    prefix[0] = 0x140010000;
    for (auto wrong : {0u,1u,2u,4u,5u,6u,7u,8u,UINT32_MAX}) {
        role = wrong;
        require(!identify(catcher), "bench, fielder or base official matched catcher");
    }
    role = 7;
    matrix = {-.946f,0,-.25f,0, 0,.978f,0,0, .25f,0,-.946f,0, -9.325f,0,35.23f,1};
    require(identify(ump).has_value(), "plate umpire rejected");
    matrix[14] = -190;
    require(!identify(ump), "umpire outside plate band restored");
    matrix[14] = 35;
    bounds[1] = 0;
    require(!identify(ump), "unexpected bounds accepted");
    bounds[1] = -1;
    unstable = true;
    require(!identify(ump), "changed player transform accepted");

    const auto seat = matchday::seats::preset(2,4);
    const plate::Scope scope{0x50000,0x60000,2,3,2};
    plate::Window window;
    const auto ready = [&](uint32_t tick) { return window.ready(tick,1030,2,3,2); };
    const auto pair = [&](unsigned tick, const auto& v) {
        for (bool first : {true,false}) { window.eye(first,scope,tick,100+tick,200+tick,1000,v); }
    };
    require(!ready(0), "empty plate window");
    window.eye(true,scope,10,110,210,1000,seat);
    require(!ready(10), "single eye authorized plate actors");
    window.eye(false,scope,10,110,211,1000,seat);
    require(!ready(10), "cross-frame pair authorized plate actors");
    pair(10,matchday::seats::preset(2,0));
    require(!ready(10), "field level camera authorized plate actors");
    pair(10,seat);
    require(ready(10) && ready(11) && !ready(12) && !window.ready(10,1101,2,3,2) &&
        !window.ready(10,990,2,3,2) && !window.ready(10,1030,3,3,2) &&
        !window.ready(10,1030,2,4,2) && !window.ready(10,1030,2,3,3), "stale or retired plate authorization");
    const players::View facing{seat.pos,{0,1,0},{1,0,0},{0,0,1},1,1,1000,3};
    std::array eyes{facing,facing};
    require(receiver && window.in_view(eyes,receiver->bounds,1030), "pinned mound view rejected");
    eyes[0].origin = stock.location;
    require(receiver && !window.in_view(eyes,receiver->bounds,1030), "original close eye substituted for pinned eye");
    eyes = {facing,facing};
    eyes[0].forward = eyes[1].forward = {0,-1,0};
    require(receiver && !window.in_view(eyes,receiver->bounds,1030), "out-of-view plate actors restored");
    require(!window.observe(10,3,catcher) && !window.observe(11,7,ump), "single actor authorized a pair");
    pair(11,seat);
    require(!window.observe(11,3,catcher) && window.observe(12,3,catcher) && window.observe(12,7,ump),
        "verified pair not carried to next player update");
    auto substitute = ump;
    ++substitute.model;
    require(!window.observe(12,7,substitute) && !window.observe(13,3,catcher), "ambiguous actor authorized");
    window.close();
    require(!ready(11), "released seat retained plate eligibility");
}
} // namespace prospi_plate_pair_tests
