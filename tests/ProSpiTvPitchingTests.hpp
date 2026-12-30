#pragma once

#include "mods/vr/ProSpiCameraCutGuard.hpp"
#include "mods/vr/ProSpiMatchDay.hpp"
#include "mods/vr/ProSpiPlayerFocus.hpp"
#include <unordered_map>
#include <utility>

namespace prospi_tv_pitching_tests {

template <class Require>
void run(Require require) {
    using namespace uevr::prospi;
    using namespace tv_pitching;
    using trace::NativeSource;
    constexpr uintptr_t base = 0x140000000, match = 0x200000000, bridge = 0x200100000;
    constexpr uintptr_t scene = 0x200200000, factory = 0x200300000, controller = 0x200400000;
    constexpr uintptr_t world = 0x200500000, instance = 0x200600000, klass = 0x200700000;
    constexpr uintptr_t subsystem = 0x200800000, rows = 0x200900000, manager = 0x200a00000;
    constexpr uintptr_t collection = instance + instance_subsystems;
    constexpr uint32_t frame = 431;
    auto layout = trace::native::verified_builds.back().layout;
    layout.base = base;
    std::unordered_map<uintptr_t, uint8_t> memory;
    auto write = [&]<class T>(uintptr_t address, const T& data) {
        const auto* bytes = reinterpret_cast<const uint8_t*>(&data);
        for (size_t i = 0; i < sizeof(T); ++i) { memory[address+i] = bytes[i]; }
    };
    auto read = [&](uintptr_t address, void* data, size_t size) {
        auto* output = static_cast<uint8_t*>(data);
        for (size_t i = 0; i < size; ++i) {
            const auto it = memory.find(address+i);
            if (it == memory.end()) { return false; }
            output[i] = it->second;
        }
        return true;
    };
    write(base + baseball.live, uint8_t{1});
    write(base + baseball.root, match);
    write(base + layout.frame_rva, frame);
    write(match, base + baseball.direct);
    write(match + 0x9c40, bridge);
    write(bridge, match);
    write(bridge + 0x70, scene);
    write(scene, base + baseball.scene);
    write(scene + 0x5910, factory);
    write(factory, base + baseball.factory);
    write(factory + 0x50, match);
    write(scene + 0x59e8, controller);
    write(controller, base + baseball.controller);
    write(controller + 8, match);
    write(controller + 0x288, scene);
    write(match + 0x40, 0u);
    write(match + 0xd0, 0u);
    write(match + 0x8694, 7u);
    write(controller + 0x320, 0u);
    write(manager + camera_cut_flags, 0u);
    write(world + world_game_instance, instance);
    write(base + baseball.replay_type, klass);
    write(collection + 0xb8, instance);
    write(collection + 0xc0, uint8_t{0});
    const SubsystemMap map{.rows = rows, .count = 3, .capacity = 4, .inline_bits = {0b101},
        .bit_count = 3, .bit_capacity = 128, .first_free = 1, .free_count = 1};
    write(collection + 0x10, map);
    write(rows, std::array<uintptr_t, 9>{klass, subsystem, 0, klass, 0x200b00000, 0, klass + 0x800, 0, 0});
    const std::array header{base + baseball.replay_table, uintptr_t{}, klass, uintptr_t{}, instance};
    write(subsystem, header);
    write(subsystem + 0x65, uint8_t{0});
    bool registered = true;
    const auto live = [&](uintptr_t object) { return object == instance || (object == subsystem && registered); };
    const auto cut_live = [&](uintptr_t object) { return object == world || live(object); };
    require(at_cut(read,layout,world,0,cut_live)==Replay::live &&
        at_cut(read,layout,world,1,cut_live)==Replay::unknown &&
        at_cut(read,layout,world,0,live)==Replay::unknown,"director cut accepted wrong park or retired world");
    write(subsystem + 0x65,uint8_t{1});
    require(at_cut(read,layout,world,0,cut_live)==Replay::replay,"director missed a replay on a non-TV handoff");
    write(subsystem + 0x65,uint8_t{0});

    const auto source = [&](const Rig& r) {
        constexpr float rad = 0.017453292519943295f;
        NativeSource sample{};
        sample.pose.location = r.origin;
        sample.pose.aspect = 16.0f / 9;
        sample.pose.aspect_valid = sample.pose.valid = true;
        sample.pose.fov = 2 * std::atan(std::tan(r.vertical_degrees * rad * 0.5f) * sample.pose.aspect) / rad;
        sample.look_at = r.target;
        sample.focus_distance = trace::distance(sample.pose.location, sample.look_at);
        sample.frame = frame;
        sample.camera_manager = manager;
        sample.time_ns = 1;
        sample.status = trace::SourceStatus::accepted;
        const std::array packet{
            r.origin[0]/10, r.origin[2]/10, r.origin[1]/10, 1.0f,
            r.target[0]/10, r.target[2]/10, r.target[1]/10, 1.0f, r.vertical_degrees * rad,
        };
        write(controller + 0x50, packet);
        return sample;
    };
    auto sample = source(rigs[0]);
    const auto get = [&] { return observe(read, layout, sample, world, live); };
    require(get().status == Status::unchanged, "verified standby TV packet was rejected");
    {
        // Same stadium and scene, but Player Focus pairs the regular match
        // with the direct controller and leaves the TV packet stale.
        const auto saved = memory;
        constexpr uintptr_t focus_input = 0x200d00000;
        const auto owns = [&] { return player_focus::owns_view(read, layout, sample, world, live); };
        require(!owns(), "TV matched Player Focus");
        write(match, base + baseball.regular);
        write(match + 0x10, std::array{1u, 3u});
        write(match + baseball.input_offset, focus_input);
        write(focus_input, base + 0x0b312458);
        write(match + baseball.phase_offset, uint8_t{});
        write(match + baseball.batting_offset, 0u);
        write(match + baseball.role_offset, 15u);
        write(controller + 0x10, 4u);
        write(controller + 0x324, 0u);
        require(owns() && get().status == Status::no_owner, "Player Focus and TV routes mixed");
        write(match + baseball.role_offset, 7u);
        require(!owns(), "Player Focus expanded without a verified role table");
        player_focus::Owner observed;
        const auto expanded_owner = [&] { return player_focus::owns_view(read, layout, sample, world, live, true, &observed); };
        for (unsigned park = 0; park < player_focus::parks; ++park) {
            write(match + 0x40, park);
            for (unsigned role = 7; role <= 15; ++role) {
                write(match + baseball.role_offset, role);
                for (unsigned side : {0u,1u}) {
                    write(match + baseball.batting_offset, side);
                    require(expanded_owner() && observed.park == park && observed.role == role,
                        "defensive role or park not proven");
                }
            }
        }
        write(match + 0x40, player_focus::parks);
        require(!expanded_owner() && !observed.role, "unknown park authorized Player Focus");
        write(match + 0x40, 0u);
        write(match + baseball.batting_offset, 2u);
        require(!expanded_owner(), "unknown team authorized Player Focus");
        write(match + baseball.batting_offset, 0u);
        for (auto role : {0u,1u,6u,16u,UINT32_MAX}) {
            write(match + baseball.role_offset, role);
            require(!expanded_owner(), "non-defensive role authorized Player Focus");
        }
        write(match + baseball.role_offset, 15u);
        write(match + 0x14, 1u);
        require(!owns(), "ordinary game matched Player Focus");
        write(match + 0x14, 3u);
        write(focus_input, base + baseball.input);
        require(!owns(), "normal input owner matched Player Focus");
        write(focus_input, base + 0x0b312458);
        write(subsystem + 0x65, uint8_t{1});
        require(!owns() && !expanded_owner(), "Player Focus affected a replay");
        write(subsystem + 0x65, uint8_t{0});
        write(manager + camera_cut_flags, camera_cut_mask);
        require(!owns(), "Player Focus accepted a cut");
        write(manager + camera_cut_flags, 0u);
        write(base + layout.frame_rva, frame + 1);
        require(!owns(), "Player Focus accepted a stale frame");
        write(base + layout.frame_rva, frame);
        const auto retire = [&](uintptr_t p) {
            write(controller + 0x288, scene + 8);
            return live(p);
        };
        require(!player_focus::owns_view(read, layout, sample, world, retire), "Player Focus lost its owner during verification");
        memory = saved;
    }
    require(adjust(get(), sample, 9198.19f, 21.20f).dolly_delta == -60, "ballpark trim");
    require(adjust(get(), sample, 4000, 21.20f).dolly_delta == 0, "unverified baseline moved");
    const auto expanded = [&] { return observe(read,layout,sample,world,live,true); };
    for (const auto& r : rigs) {
        sample = source(r);
        const auto proof = expanded();
        const auto d = r.preset == Preset::overhead ? 7200.f : 9100.f;
        require(candidate(sample.pose.location,true) && proof.view == r.preset &&
            proof.status == Status::unchanged && proof.stadium == 0 && !proof.batting,"unrecognized direct rig");
        const auto placement = matchday::place(proof,sample,d,20,{},matchday::Trim{-30,100,5,3});
        require(placement.forward.dolly_delta == -30 && placement.lift == 5 && placement.side == 3,"expanded trim");
        require(!matchday::place(proof,sample,2000,20,{},matchday::Trim{0,100,1,5}).side,"invalid baseline lateral");
    }
    sample = source(rigs[0]);
    write(match + 0x8694, 1u);
    require(get().status == Status::not_ready && expanded().batting && expanded().status == Status::unchanged &&
        !adjust(expanded(),sample,9198,21).applied(),"direct batting opt-in or default scope");
    write(subsystem + 0x65, uint8_t{1});
    require(expanded().status == Status::replay,"batting replay moved");
    write(match + 0x8694, 7u);
    write(subsystem + 0x65, uint8_t{1});
    require(get().status == Status::replay, "same-pose replay was not recognized");
    write(subsystem + 0x65, uint8_t{2});
    require(get().status == Status::replay_unknown, "unknown replay state moved camera");
    write(subsystem + 0x65, uint8_t{0});
    write(subsystem + 0x20, instance + 8);
    require(get().status == Status::replay_unknown, "another instance's replay state was accepted");
    write(subsystem, header);
    registered = false;
    require(get().status == Status::replay_unknown, "retired replay subsystem was accepted");
    registered = true;
    write(collection + 0xc0, uint8_t{1});
    require(get().status == Status::replay_unknown, "initializing subsystem map was accepted");
    write(collection + 0xc0, uint8_t{0});
    auto bad_map = map;
    bad_map.count = 65;
    write(collection + 0x10, bad_map);
    require(get().status == Status::replay_unknown, "unbounded subsystem map was accepted");
    write(collection + 0x10, map);
    write(manager + camera_cut_flags, camera_cut_mask);
    require(get().status == Status::camera_cut, "camera-cut frame retained trim");
    write(manager + camera_cut_flags, 0u);
    bool first_replay_read = true;
    const auto torn = [&](uintptr_t address, void* data, size_t size) {
        if (!read(address, data, size)) { return false; }
        if (address == subsystem + 0x65 && size == 1 && !std::exchange(first_replay_read, false)) {
            *static_cast<uint8_t*>(data) = 1;
        }
        return true;
    };
    require(observe(torn, layout, sample, world, live).status == Status::different_view, "replay handoff was not rechecked");
    first_replay_read=true;
    require(at_cut(torn,layout,world,0,cut_live)==Replay::unknown,"torn director replay status accepted");
    write(match + 0x8694, 1u);
    require(get().status == Status::not_ready, "shared TV Batting preset leaked into pitching");
    write(match + 0x8694, 7u);
    write(controller + 0x320, 1u);
    require(get().status == Status::not_ready, "ball-follow handoff retained the trim");
    write(controller + 0x320, 0u);
    write(base + layout.frame_rva, frame + 1u);
    require(get().status == Status::no_owner, "pre-cut native packet was reused");
    write(base + layout.frame_rva, frame);
    write(controller + 0x288, scene + 0x1000);
    require(get().status == Status::no_owner, "unrelated controller was accepted");
    write(controller + 0x288, scene);
    sample.look_at[0] += 12;
    require(get().status == Status::different_view, "moving target retained stationary trim");
    for (const auto& r : rigs) {
        sample = source(r);
        const auto proof = get();
        require(proof.status == Status::unchanged && proof.view == r.preset, "native preset identity was not recovered");
        require(candidate(r.origin) == (r.preset == Preset::overhead || r.preset == Preset::ballpark),
            "an untuned angle requested live TV validation");
        const auto delta = adjust(proof, sample, r.preset == Preset::overhead ? 7189.26f : 9198.19f, 20.0f);
        if (r.preset == Preset::overhead) { require(delta.dolly_delta == 400, "overhead trim"); }
        else if (r.preset != Preset::ballpark) { require(delta.dolly_delta == 0, "good preset was changed"); }
    }
    for (uint32_t stadium = 0; stadium <= std::size(ballpark_cases); ++stadium) {
        write(match + 0x40, stadium);
        require(matchday::seats::park_id(read,layout) ==
            (stadium < std::size(ballpark_cases) ? stadium : UINT32_MAX),
            "park identity must come from the match, not its shared broadcast rig");
        sample = source(ballpark_rig(stadium));
        const auto proof = get();
        require(candidate(sample.pose.location) && proof.status == Status::unchanged && proof.view == Preset::ballpark,
            "direct pitching did not recognize a compiled stadium case");
    }
    write(match + 0x40, 0u);

    constexpr uintptr_t wrapper = 0x200d00000, alternate = 0x200e00000, input = 0x200f00000;
    const std::array wrapped{controller, controller, alternate, match, scene};
    write(match, base + baseball.regular);
    require(matchday::seats::park_id(read,layout) == UINT32_MAX,"seat accepted another match's factory");
    write(factory, base + baseball.regular_factory);
    require(matchday::seats::park_id(read,layout) == 0,"regular exhibition park not recognized");
    write(factory + 0x50, scene);
    require(matchday::seats::park_id(read,layout) == UINT32_MAX,"wrong park owner");
    write(factory + 0x50, match);
    write(base + baseball.live, uint8_t{0});
    require(matchday::seats::park_id(read,layout) == UINT32_MAX,"park read outside a live match");
    write(base + baseball.live, uint8_t{1});
    auto changing = [&](uintptr_t address, void* out, size_t size) {
        const bool ok = read(address,out,size);
        if (address == match + 0x40) { write(match + 0x40, 1u); }
        return ok;
    };
    require(matchday::seats::park_id(changing,layout) == UINT32_MAX,"unverified park change");
    write(match + 0x40, 0u);
    write(scene + 0x59e8, wrapper);
    write(wrapper, base + baseball.wrapper);
    write(wrapper + 8, 0u);
    write(wrapper + 0x10, wrapped);
    write(controller, base + baseball.primary);
    write(match + 0x8694, 0u);
    write(match + 0x10, std::array<uint32_t, 2>{2, 0});
    write(match + 0x8668, uint8_t{0});
    write(match + 0x46c, 0u);
    write(match + 0x30a0, input);
    write(input, std::array{base + baseball.input, match});
    write(input + 0x50, 0u);
    sample = source(rigs[1]);
    write(controller + 0x10, 5u);
    // Ordinary TV pitching in the failing live run: role 0 and case 5.
    write(controller + 0x50, std::array{-56.559528f, 50.0f, -1076.29260f, 1.0f,
        13.7315617f, -2.75632906f, 228.780762f, 1.0f, 0.027924695f});
    require(get().status == Status::unchanged, "regular TV pitching wrapper was rejected");
    require(adjust(get(), sample, 9206.92f, 46.34f).dolly_delta == 0, "close TV view was moved");
    write(match + 0x46c, 1u);
    require(get().status == Status::not_ready, "ordinary wrapper reused an exact TV pose in batting");
    write(input + 0x50, 1u);
    require(get().status == Status::unchanged, "verified visiting/home side reversal changed eligibility");
    write(match + 0x46c, 0u);
    require(get().status == Status::not_ready, "other batting half-inning was treated as pitching");
    write(input + 0x50, 0u);
    write(input + 8, match + 8);
    require(get().status == Status::not_ready, "another match's local controller was accepted");
    write(input + 8, match);
    write(match + 0x8668, uint8_t{1});
    require(get().status == Status::not_ready, "unverified phase was treated as pitching");
    write(match + 0x8668, uint8_t{0});
    write(wrapper + 0x28, match + 8);
    require(get().status == Status::no_owner, "another match's wrapper was accepted");
    write(wrapper + 0x10, wrapped);
    write(wrapper + 0x10, alternate);
    require(get().status == Status::not_ready, "inactive primary child authorized the trim");
    write(wrapper + 0x10, wrapped);
    write(wrapper + 8, 1u);
    require(get().status == Status::not_ready, "pitch-start handoff retained a stationary placement");
    write(wrapper + 8, 0u);
    write(controller + 0x320, 2u);
    require(get().status == Status::not_ready, "ball-follow child retained a stationary placement");
    write(controller + 0x320, 0u);
    write(controller + 0x10, 8u);
    require(get().status == Status::not_ready, "authored rig and presented view disagreed");
    write(controller + 0x10, 5u);
    write(subsystem + 0x65, uint8_t{1});
    require(get().status == Status::replay, "regular wrapper moved a replay with an identical pose");
    write(subsystem + 0x65, uint8_t{0});
    write(manager + camera_cut_flags, camera_cut_mask);
    require(get().status == Status::camera_cut, "regular wrapper moved during a camera cut");
    write(manager + camera_cut_flags, 0u);
    bool first_selection_read = true;
    const auto switching = [&](uintptr_t address, void* data, size_t size) {
        if (!read(address, data, size)) { return false; }
        if (address == wrapper + 0x10 && size == sizeof(wrapped) && !std::exchange(first_selection_read, false)) {
            std::memcpy(data, &alternate, sizeof(alternate));
        }
        return true;
    };
    require(observe(switching, layout, sample, world, live).status == Status::different_view,
        "wrapper switched child after its ownership was sampled");
    for (const auto& r : rigs) {
        sample = source(r);
        write(controller + 0x10, uint32_t(r.preset));
        const auto proof = get();
        require(proof.status == Status::unchanged && proof.view == r.preset && proof.role == 0,
            "regular wrapper did not identify the authored pitching preset");
        const auto placed = adjust(proof, sample, r.preset == Preset::overhead ? 7189.26f : 9198.19f, 20.0f);
        const auto expected = r.preset == Preset::ballpark ? -60.0f : r.preset == Preset::overhead ? 400.0f : 0.0f;
        require(placed.dolly_delta == expected, "regular wrapper changed a trim's amount or scope");
    }

    // December 19 live failure: the selected child really was case 4, but
    // this stadium's camera did not resemble the one previously hardcoded.
    write(match + 0x40, 2u);
    write(controller + 0x10, 4u);
    sample = source(ballpark_rig(2));
    const std::array alternate_packet{-114.759132385f, 48.430297852f, -1099.965332031f, 1.0f,
        16.690971375f, 5.405204773f, 57.563232422f, 1.0f, 0.03314333409f};
    write(controller + 0x50, alternate_packet);
    require(candidate(sample.pose.location), "live stadium-2 By Ballpark was filtered before owner validation");
    const auto alternate_proof = get();
    require(alternate_proof.status == Status::unchanged && alternate_proof.view == Preset::ballpark && alternate_proof.role == 0,
        "live stadium-2 By Ballpark owner was rejected");
    constexpr float alternate_baseline = 9195.96f, alternate_lift = 30.09f;
    Tunings alternate_tuning{{-250, 100}, {1600, 70}};
    require(adjust(alternate_proof, sample, alternate_baseline, alternate_lift, alternate_tuning).dolly_delta == -250,
        "By Ballpark dolly slider did not move the live stadium-2 camera");
    alternate_tuning.ballpark = {0, 85};
    require(adjust(alternate_proof, sample, alternate_baseline, alternate_lift, alternate_tuning).dolly_delta > 0,
        "By Ballpark tighter FOV did not move toward the authored focus");
    alternate_tuning.ballpark = {0, 115};
    require(adjust(alternate_proof, sample, alternate_baseline, alternate_lift, alternate_tuning).dolly_delta < 0,
        "By Ballpark wider FOV did not move back from the authored focus");
    write(match + 0x40, 1u);
    require(!adjust(get(), sample, alternate_baseline, alternate_lift, alternate_tuning).applied(),
        "another stadium's authored packet authorized the slider");
    write(match + 0x40, 2u);
    write(controller + 0x10, 6u);
    require(!adjust(get(), sample, alternate_baseline, alternate_lift, alternate_tuning).applied(),
        "a stale stadium pose overrode the selected Normal preset");
    write(controller + 0x10, 0x104u);
    require(!adjust(get(), sample, alternate_baseline, alternate_lift, alternate_tuning).applied(),
        "an unrelated selector aliased a byte-sized preset");
    write(controller + 0x10, 4u);
    bool first_stadium_read = true;
    const auto changed_stadium = [&](uintptr_t address, void* data, size_t size) {
        if (!read(address, data, size)) { return false; }
        if (address == match + 0x40 && size == sizeof(uint32_t) && !std::exchange(first_stadium_read, false)) {
            const uint32_t changed = 1;
            std::memcpy(data, &changed, sizeof(changed));
        }
        return true;
    };
    require(observe(changed_stadium, layout, sample, world, live).status == Status::different_view,
        "stadium replacement was not rechecked");
    write(subsystem + 0x65, uint8_t{1});
    require(!adjust(get(), sample, alternate_baseline, alternate_lift, alternate_tuning).applied(),
        "stadium-specific TV placement moved a replay");
    write(subsystem + 0x65, uint8_t{0});
    write(controller + 0x320, 2u);
    require(!adjust(get(), sample, alternate_baseline, alternate_lift, alternate_tuning).applied(),
        "stadium-specific TV placement moved a ball-follow view");
    write(controller + 0x320, 0u);

    // Every compiled stadium entry, including the shared cases and fallback,
    // must admit its actual camera, while keeping the other TV sliders local.
    for (uint32_t stadium = 0; stadium <= std::size(ballpark_cases); ++stadium) {
        write(match + 0x40, stadium);
        sample = source(ballpark_rig(stadium));
        const auto proof = get();
        const auto lift = (std::max)(0.0f, 175.0f - sample.pose.location[2] + 9198.0f *
            (sample.pose.location[2] - sample.look_at[2]) / sample.focus_distance);
        require(candidate(sample.pose.location) && proof.status == Status::unchanged && proof.view == Preset::ballpark,
            "regular pitching did not recognize a compiled stadium case");
        require(adjust(proof, sample, 9198, lift, {{-250, 100}, {1600, 70}}).dolly_delta == -250,
            "a stadium's By Ballpark slider was inactive or read Overhead tuning");
    }
    write(match + 0x40, 2u);
    sample = source(ballpark_rig(2));
    require(adjust(get(), sample, 8800, 30, {{-250, 100}, {0, 100}}).dolly_delta == -250,
        "a safe automatic baseline outside the old absolute band disabled By Ballpark");
    require(adjust(get(), sample, 8000, 30, {{dolly_min_cm, 130}, {0, 100}}).dolly_delta == ballpark_min_dolly - 8000,
        "a changed baseline extended the existing ballpark rearward travel envelope");
    require(!adjust(get(), sample, 4000, 30, {{-250, 100}, {0, 100}}).applied(),
        "an unrelated baseline outside the ballpark travel envelope moved");
    write(match + 0x40, 0u);

    Tunings tuning{{-250, 100}, {950, 100}};
    constexpr float overhead_baseline = 7189.26f;
    for (const auto& r : rigs) {
        sample = source(r);
        write(controller + 0x10, uint32_t(r.preset));
        const auto placed = adjust(get(), sample,
            r.preset == Preset::overhead ? overhead_baseline : 9198.19f, 20, tuning);
        const auto expected = r.preset == Preset::ballpark ? -250.0f : r.preset == Preset::overhead ? 950.0f : 0.0f;
        require(placed.dolly_delta == expected, "one TV slider affected a different preset");
        require(placed.applied() == (expected != 0), "tuned placement status disagreed with its movement");
    }
    sample = source(rigs[3]);
    write(controller + 0x10, uint32_t(Preset::overhead));
    tuning.overhead = {0, 100};
    require(!adjust(get(), sample, overhead_baseline, 0, tuning).applied(), "neutral sliders changed Mode 3");
    tuning.overhead.fov_percent = 85;
    const auto narrow = adjust(get(), sample, overhead_baseline, 0, tuning);
    constexpr float half_radians = 0.008726646259971648f;
    const auto half = sample.pose.fov * half_radians;
    const auto ratio = std::tan(half * 0.85f) / std::tan(half);
    require(narrow.applied() && narrow.dolly_delta > 0 &&
        std::abs(narrow.dolly_delta - (sample.focus_distance - overhead_baseline) * (1 - ratio)) < 0.01f,
        "narrower FOV did not reproduce the scale at the authored focus");
    tuning.overhead.fov_percent = 115;
    require(adjust(get(), sample, overhead_baseline, 0, tuning).dolly_delta < 0, "wider FOV moved forward");
    tuning.overhead={1208,78};
    const auto previous=adjust(get(),sample,7181.49f,0,tuning);
    require(std::abs(previous.dolly_delta-1600)<.01f,"saved overhead shot moved without opting in");
    float last=previous.dolly_delta;
    for (int cm=dolly_max_cm+1;cm<=overhead_max_cm;++cm) {
        tuning.overhead={cm,78};
        const auto forward=adjust(get(),sample,7181.49f,0,tuning);
        require(forward.applied() && forward.dolly_delta>=last && forward.dolly_delta<=last+1.01f &&
            sample.focus_distance-7181.49f-forward.dolly_delta>=overhead_standoff-.01f,
            "overhead closer range jumped or exceeded standoff");
        last=forward.dolly_delta;
    }
    require(last>1990,"overhead still hits old shared cap");
    auto not_pitch=get();
    not_pitch.batting=true;
    require(adjust(not_pitch,sample,7181.49f,0,tuning,tuning.overhead).dolly_delta<=dolly_max_cm,
        "closer range leaked into TV batting");
    write(subsystem+0x65,uint8_t{1});
    require(!adjust(get(),sample,7181.49f,0,tuning).applied(),"closer range moved replay");
    write(subsystem+0x65,uint8_t{0});
    tuning.overhead = {INT32_MAX, INT32_MIN};
    const auto limited = adjust(get(), sample, overhead_baseline, 0, tuning);
    require(limited.applied() && limited.status == Status::limited &&
        limited.dolly_delta <= float(dolly_max_cm) &&
        sample.focus_distance - (overhead_baseline + limited.dolly_delta) >= 1399.99f,
        "combined slider extremes bypassed the range or focus standoff");
    write(subsystem + 0x65, uint8_t{1});
    require(!adjust(get(), sample, overhead_baseline, 0, tuning).applied(), "TV sliders moved a same-pose replay");
    write(subsystem + 0x65, uint8_t{0});
    write(match + 0x46c, 1u);
    require(!adjust(get(), sample, overhead_baseline, 0, tuning).applied(), "TV sliders moved a batting view");
    write(match + 0x46c, 0u);
    write(wrapper + 8, 1u);
    require(!adjust(get(), sample, overhead_baseline, 0, tuning).applied(), "TV sliders moved a ball-follow handoff");
    write(wrapper + 8, 0u);
    sample = source(rigs[0]);
    write(controller + 0x10, uint32_t(Preset::ballpark));
    tuning.ballpark = {dolly_max_cm, fov_min_percent};
    constexpr float ballpark_baseline = 9250.0f;
    const auto field_limited = adjust(get(), sample, ballpark_baseline, 0, tuning);
    const auto final_z = sample.pose.location[2] + (ballpark_baseline + field_limited.dolly_delta) *
        (sample.look_at[2] - sample.pose.location[2]) / sample.focus_distance;
    require(field_limited.applied() && field_limited.status == Status::limited &&
        field_limited.dolly_delta < dolly_max_cm && final_z >= 119.99f,
        "combined TV adjustments went below the field floor");

    auto other = trace::native::verified_builds[2].layout;
    other.base = base;
    require(observe(read, other, sample, world, live).status == Status::unsupported, "2025 borrowed the eBaseball layout");
    const auto watch = [&] { return observe(read,other,sample,world,live,true); };
    require(watch().status==Status::no_owner && matchday::seats::park_id(read,other)==UINT32_MAX,
        "2025 accepted eBaseball roots");
    write(base + 0x106a2de0, frame);
    write(base + 0x10bc0340, uint8_t{1});
    write(base + 0x10bc0318, match);
    write(match, base + 0x09ba61a8);
    write(match + 0x8350, bridge);
    write(scene, base + 0x09e1a4c8);
    write(factory, base + 0x0a416598);
    write(wrapper, base + 0x0a4afa38);
    write(wrapper + 0x10, wrapped);
    write(controller, base + 0x0a51bde8);
    write(match + 0x6e14, 0u);
    write(match + 0x6de8, uint8_t{0});
    write(match + 0x47c, 0u);
    write(match + 0x30b0, input);
    write(input, std::array{base + 0x09e14c28, match});
    write(input + 0x50, 0u);
    write(base + 0x104241f0, klass);
    write(subsystem, base + 0x07ac8e08);
    // In particular, ID 19 is not eBaseball's variant 14.
    constexpr unsigned variants[]{0,1,2,3,4,5,6,7,8,9,10,11,12,13,13,13,13,13,2,15,16};
    for (uint32_t park=0; park<std::size(variants); ++park) {
        write(match + 0x40, park);
        require(matchday::seats::park_id(read,other)==park,"2025 stadium ID");
        for (unsigned index=0; index<std::size(rigs); ++index) {
            const auto& rig = index ? rigs[index] : ballpark_variants[variants[park]];
            sample = source(rig);
            write(controller + 0x10, uint32_t(rig.preset));
            const auto p=watch();
            require(p.status==Status::director_only && p.stadium==park && p.view==rig.preset &&
                p.frame==frame && !p.batting,"2025 standby not verified");
            const auto placement=matchday::place(p,sample,index==3?7200.f:9200.f,20,{},matchday::Trim{-60,90,10,10});
            require(!placement.forward.applied() && !placement.side && !placement.lift,
                "Director activated an eBaseball trim in 2025");
        }
    }
    write(match + 0x40, 21u);
    require(watch().status==Status::no_owner && matchday::seats::park_id(read,other)==UINT32_MAX,
        "accepted eBaseball-only stadium");
    write(match + 0x40, 19u);
    write(controller + 0x10, 4u);
    sample=source(ballpark_rig(19));
    require(watch().status!=Status::director_only,"wrong edition park pose");
    sample=source(ballpark_rig(19,true));
    write(match + 0x47c, 1u);
    require(watch().status==Status::not_ready,"2025 batting selected Director");
    write(match + 0x47c, 0u);
    write(match + 0x6de8, uint8_t{1});
    require(watch().status==Status::not_ready,"2025 inactive phase");
    write(match + 0x6de8, uint8_t{0});
    write(wrapper + 0x10, alternate);
    require(watch().status==Status::not_ready,"2025 alternate child");
    write(wrapper + 0x10, controller);
    write(manager + camera_cut_flags, camera_cut_mask);
    require(watch().status==Status::camera_cut,"2025 cut selected Director");
    write(manager + camera_cut_flags, 0u);
    write(subsystem + 0x65,uint8_t{1});
    require(watch().status==Status::replay,"2025 replay selected Director");
    write(subsystem + 0x65,uint8_t{0});
    write(subsystem, base + baseball.replay_table);
    require(watch().status==Status::replay_unknown,"2025 accepted eBaseball replay type");
    write(subsystem, base + 0x07ac8e08);
    write(match, base + 0x084f8ab0);
    require(matchday::seats::park_id(read,other)==UINT32_MAX,"2025 wrong owner/factory pair");
    write(factory, base + 0x0a3591d8);
    write(scene + 0x59e8,controller);
    write(controller,base + 0x0a4ba478);
    write(match + 0x6e14,1u);
    require(watch().status==Status::not_ready,"2025 direct TV batting selected Director");
    write(match + 0x6e14,7u);
    require(watch().status==Status::director_only,"2025 direct pitching");
    require(observe(changing,other,sample,world,live,true).status!=Status::director_only,
        "2025 match changed during verification");
    write(base + 0x106a2de0,frame+1);
    require(watch().status==Status::no_owner,"2025 stale frame");
    sample=source(rigs[0]);

    cut_guard::ViewCache cache;
    cut_guard::Decision settled{};
    settled.dolly = ballpark_baseline + field_limited.dolly_delta;
    settled.tv_status = field_limited.status;
    settled.current_source = sample;
    cache.publish(12, frame, sample.pose, 1000, settled, true, 0, true);
    const auto other_eye = cache.read(12, frame, sample.pose, 1001, true, 0, true);
    require(other_eye && other_eye->dolly == settled.dolly, "matching eye did not reuse the verified placement");
    require(!cache.read(12, frame, sample.pose, 1001, true), "TV placement leaked into another camera policy");
    require(!cache.read(13, frame, sample.pose, 1001, true, 0, true), "TV placement survived cut publication");
}

} // namespace prospi_tv_pitching_tests
