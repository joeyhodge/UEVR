#pragma once

#include <array>
#include <cstring>
#include <span>
#include "mods/vr/UE59Slate.hpp"
#include "mods/vr/CompatibilityPolicy.hpp"
#include "mods/vr/UE59ViewExtension.hpp"
#include "mods/vr/UE59NativeFix.hpp"
#include "mods/vr/UE59PlanarReflection.hpp"
#include "mods/vr/UE59D3D12PresentState.hpp"
#if defined(_WIN64)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include "mods/vr/UE584DevelopmentImage.hpp"
#endif

namespace ue59_render_tests {
template<class Expect> void run(Expect&& expect) {
    namespace ui = uevr::ue59_slate;
    using namespace uevr::vr_compatibility;
#if defined(_WIN64)
    {
        namespace dev = uevr::ue584_development;
        constexpr uintptr_t base = 0x140000000;
        IMAGE_DOS_HEADER dos{};
        dos.e_magic = IMAGE_DOS_SIGNATURE;
        dos.e_lfanew = 0x200;
        IMAGE_NT_HEADERS64 nt{};
        nt.Signature = IMAGE_NT_SIGNATURE;
        nt.FileHeader.Machine = IMAGE_FILE_MACHINE_AMD64;
        nt.OptionalHeader.Magic = IMAGE_NT_OPTIONAL_HDR64_MAGIC;
        nt.OptionalHeader.SizeOfImage = 337604608;
        nt.OptionalHeader.NumberOfRvaAndSizes = IMAGE_NUMBEROF_DIRECTORY_ENTRIES;
        auto& dir = nt.OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_DEBUG];
        dir = {0x1200, sizeof(IMAGE_DEBUG_DIRECTORY)};
        IMAGE_DEBUG_DIRECTORY debug{};
        debug.Type = IMAGE_DEBUG_TYPE_CODEVIEW;
        debug.AddressOfRawData = 0x11948520;
        debug.SizeOfData = 64;
        auto codeview = dev::reviewed_codeview;
        const auto read = [&](uintptr_t address, auto& out) {
            const auto copy = [&](uintptr_t rva, const auto& data) {
                if constexpr (sizeof(out) == sizeof(data)) {
                    if (address == base + rva) {
                        std::memcpy(&out, &data, sizeof(data));
                        return true;
                    }
                }
                return false;
            };
            return copy(0, dos) || copy(0x200, nt) || copy(0x1200, debug) || copy(0x11948520, codeview);
        };
        expect(dev::matches_development_image(base, read), "reviewed 5.8.4 Development image");
        for (auto& byte : codeview) {
            byte ^= 1;
            expect(!dev::matches_development_image(base, read), "wrong CodeView signature, GUID or age");
            byte ^= 1;
        }
        debug.SizeOfData = 23;
        expect(!dev::matches_development_image(base, read), "short Development record");
        debug.SizeOfData = UINT32_MAX;
        expect(!dev::matches_development_image(base, read), "out-of-image Development record");
        debug.SizeOfData = 64;
        dir.Size = UINT32_MAX;
        expect(!dev::matches_development_image(base, read), "out-of-image Development directory");
        dir.Size = sizeof(debug);
        --nt.OptionalHeader.SizeOfImage;
        expect(!dev::matches_development_image(base, read), "other 5.8.4 image size");
        expect(!dev::matches_development_image(UINTPTR_MAX, read), "wrapped module address");
    }
#endif
    {
        namespace state = uevr::ue59_present_state;
        const auto& development = state::texture_layouts[0];
        const auto& shipping = state::texture_layouts[1];
        constexpr std::array<uint8_t, 5> dev_setter{0x48, 0x89, 0x51, 0x20, 0xc3}, ship_setter{0x48, 0x89, 0x51, 0x18, 0xc3};
        constexpr std::array<uint8_t, state::getter_code_size> dev_getter{
            0x40, 0x53, 0x48, 0x83, 0xec, 0x20, 0x48, 0x8b, 0x81, 0x90, 0x01, 0, 0,
            0x33, 0xdb, 0x48, 0x85, 0xc0, 0x74, 0x09, 0x48, 0x8b, 0x58, 0x20, 0x48, 0x85, 0xdb, 0x75, 0x21,
            0x48, 0x8b, 0x01, 0xff, 0x50, 0x48, 0x48, 0x85, 0xc0, 0x74, 0x16,
            0x48, 0x8b, 0x80, 0x90, 0x01, 0, 0, 0x48, 0x85, 0xc0, 0x74, 0x0a, 0x48, 0x8b, 0x40, 0x20,
            0x48, 0x83, 0xc4, 0x20, 0x5b, 0xc3, 0x48, 0x8b, 0xc3, 0x48, 0x83, 0xc4, 0x20, 0x5b, 0xc3};
        auto ship_getter = dev_getter;
        ship_getter[9] = ship_getter[43] = 0xd0;
        ship_getter[10] = ship_getter[44] = 0;
        ship_getter[34] = 0x38;
        expect(state::matches_texture_layout(development, dev_setter, dev_getter) &&
            state::matches_texture_layout(shipping, ship_setter, ship_getter) &&
            !state::matches_texture_layout(development, ship_setter, ship_getter) &&
            !state::matches_texture_layout(shipping, dev_setter, ship_getter) &&
            !state::matches_texture_layout(development, dev_setter, ship_getter),
            "UE5.9 Development and Shipping require their own tracked-access setter AND native resource getter");
        for (size_t i = 0; i < dev_getter.size(); ++i) {
            auto changed = dev_getter;
            changed[i] ^= 0x80;
            expect(!state::matches_texture_layout(development, dev_setter, changed),
                "a changed UE5.9 getter cannot authorize an RHI layout");
            expect(!state::matches_texture_layout(development, dev_setter, std::span{dev_getter}.first(i)),
                "a truncated UE5.9 getter cannot authorize an RHI layout");
        }
        expect(state::tracked_present({2, 1}) && !state::tracked_present({2, 2}) &&
            !state::tracked_present({2, 3}) && !state::tracked_present({2 | (1 << 16), 1}),
            "only exact graphics PRESENT access is accepted");

        constexpr uintptr_t begin = 0x140000000;
        constexpr std::array<uint8_t, 20> dev_present{0x48, 0x8b, 0x8b, 0xb0, 0, 0, 0,
            0x44, 0x8b, 0xc7, 0x8b, 0xd6, 0x48, 0x8b, 0x01, 0xff, 0x50, 0x40, 0x8b, 0xf8};
        constexpr std::array<uint8_t, 20> ship_present{0x48, 0x8b, 0x8f, 0xa0, 0, 0, 0,
            0x44, 0x8b, 0xc3, 0x8b, 0xd6, 0x48, 0x8b, 0x01, 0xff, 0x50, 0x40, 0x48, 0x8b};
        auto wrong_present = dev_present;
        wrong_present[17] = 0x48;
        expect(state::matches_dxgi_present(dev_present) && state::matches_dxgi_present(ship_present) &&
            !state::matches_dxgi_present(wrong_present) && !state::matches_dxgi_present(std::span{ship_present}.first<18>()),
            "only reviewed DXGI Present callsite shapes qualify");
        constexpr std::array<uint8_t, 16> checked_call{0x8b, 0xd6, 0x48, 0x8b, 0xcf, 0xe8,
            0x30, 0xff, 0xff, 0xff, 0x8b, 0xd8, 0x85, 0xc0, 0x78, 0x0f};
        constexpr std::array<uint8_t, 16> end_call{0x8b, 0xd6, 0x48, 0x8b, 0xcf, 0xe8,
            0x98, 0x62, 0, 0, 0x41, 0xb7, 0x01, 0x4d, 0x85, 0xed};
        auto wrong_end = end_call;
        wrong_end[5] = 0xe9;
        expect(state::present_checked_target(checked_call, begin) == begin - 0xd0 &&
            state::end_rendering_target(end_call, begin) == begin + 0x6298 &&
            !state::end_rendering_target(wrong_end, begin) &&
            !state::rip_target(UINTPTR_MAX, state::u32_bytes(1)) && !state::rip_target(1, state::u32_bytes(0xfffffffe)),
            "checked Present edges resolve signed displacements and reject jumps or overflow");

        constexpr state::UnwindRecord first{0x1000, 0x1010, 0x4000}, prologue{0x1010, 0x1030, 0x4010},
            sibling{0x10d0, 0x1120, 0x4030};
        const auto lookup = [&](uint32_t rva) -> std::optional<state::UnwindRecord> {
            for (auto e : {first, prologue, sibling}) {
                if (rva >= e.begin && rva < e.end) { return e; }
            }
            return {};
        };
        auto parent = prologue;
        auto read = [&]<class T>(uint32_t rva, T& value) {
            if constexpr (sizeof(T) == 4) {
                if (rva == first.unwind) { value = {1, 0, 0, 0}; return true; }
                if (rva == prologue.unwind) { value = {0x21, 0, 3, 0}; return true; }
                if (rva == sibling.unwind) { value = {0x21, 0, 0, 0}; return true; }
            } else {
                if (rva == prologue.unwind + 12) { value = first; return true; }
                if (rva == sibling.unwind + 4) { value = parent; return true; }
            }
            return false;
        };
        expect(state::function_root(0x10e0, lookup, read) == first.begin &&
            state::function_root(0x1015, lookup, read) == first.begin && !state::function_root(0x1040, lookup, read),
            "the Present proof follows verified chained unwind siblings, not unrelated code in a gap");
        parent.unwind++;
        expect(!state::function_root(0x10e0, lookup, read), "reject an unwind chain parent that is not in the image table");
        parent = sibling;
        expect(!state::function_root(0x10e0, lookup, read), "reject a cyclic unwind chain");

        constexpr std::array<uint8_t, 36> dev_gate{
            0x44, 0x38, 0x2d, 0xf9, 0x1f, 0, 0, 0x74, 0x13,
            0x4d, 0x8b, 0xc4, 0x49, 0x8b, 0xd7, 0x48, 0x8b, 0xce, 0xe8, 0xe9, 0x2f, 0, 0,
            0xe9, 0xe4, 0x01, 0, 0, 0x8b, 0x0d, 0, 0, 0, 0, 0x48, 0x89};
        auto ship_gate = dev_gate;
        ship_gate[0] = 0x40;
        ship_gate[2] = 0x35;
        ship_gate[9] = 0x4c;
        ship_gate[11] = 0xc3;
        ship_gate[14] = 0xd4;
        ship_gate[17] = 0xcf;
        for (const auto& gate : {dev_gate, ship_gate}) {
            std::array<uint8_t, 0x100> body{};
            std::memcpy(body.data(), gate.data(), gate.size());
            const auto result = state::sync_gate(body, begin);
            expect(result && result->submission_thread_flag == begin + 0x2000 &&
                result->schedule_present == begin + 0x3000 && result->skip_sync == begin + 0x200,
                "both UE5.9 code shapes resolve a separate branch that skips the observed synchronous Present");
            std::memcpy(body.data() + gate.size(), gate.data(), gate.size());
            expect(!state::sync_gate(body, begin), "two plausible submission flags are ambiguous");
            std::memset(body.data() + gate.size(), 0, gate.size());
            body[25] = 0; // The asynchronous arm now jumps into the observed synchronous path.
            expect(!state::sync_gate(body, begin), "the scheduled arm must skip the observed PresentChecked call");
        }
        {
            const state::PresentCallScope outer{begin};
            {
                const state::PresentCallScope nested{0};
                expect(state::present_caller == 0, "DXGI Present1 cannot borrow the enclosing Present proof");
            }
            expect(state::present_caller == begin, "nested Present preserves the enclosing caller");
        }
        expect(state::present_caller == 0, "Present evidence does not survive the callback scope");
    }
    {
        namespace planar = uevr::ue59_planar;
        constexpr planar::Owner owner{0x300000, 0x400000, 0x500000, 7};
        constexpr uintptr_t view = 0x600000;
        constexpr planar::ViewPrefix prefix{0x100000, 0x200000, owner.right_state};
        planar::FamilyPrefix family{};
        family.views = 0x210000;
        family.count = family.capacity = 1;
        family.target = owner.target;
        family.scene = owner.scene;
        constexpr planar::EyeFields right{1, 1, 0};
        expect(planar::owns_split_right(owner, 7, view, prefix, family, view, right) &&
            !planar::owns_split_right(owner, 8, view, prefix, family, view, right) &&
            !planar::owns_split_right(owner, 7, view, prefix, family, view + 8, right) &&
            !planar::owns_split_right(owner, 7, view, prefix, family, view, {1, 0, 0}) &&
            !planar::owns_split_right(owner, 7, view, prefix, family, view, {2, 1, 0}) &&
            !planar::owns_split_right(owner, 7, view, prefix, family, view, {1, 1, 1}),
            "planar reflection repair is confined to the generation-safe logical right singleton");
        auto wrong_family = family;
        wrong_family.count = wrong_family.capacity = 2;
        expect(!planar::owns_split_right(owner, 7, view, prefix, wrong_family, view, right),
            "a packed stereo family must retain its real slot 1");
        wrong_family = family;
        wrong_family.target += 8;
        expect(!planar::owns_split_right(owner, 7, view, prefix, wrong_family, view, right),
            "a different render target cannot borrow the Native Fix right-eye authorization");
        wrong_family = family;
        wrong_family.scene += 8;
        expect(!planar::owns_split_right(owner, 7, view, prefix, wrong_family, view, right) &&
            !planar::owns_split_right(owner, 7, view, {prefix.vtable, prefix.family, owner.right_state + 8}, family, view, right),
            "planar reflection ownership must match both the scene and temporal view state");

        planar::Uniforms original{};
        original.plane = {0, 0, 1, -444};
        original.projection[0] = {1.2f, 0, 0, 0, 0, 1.4f, 0, 0, -0.07f, 0.01f, 0.01f, 1, 0, 0, 10, 0};
        original.projection[1].fill(-1.f);
        original.uv[0] = {0.5f, -0.5f, 0.5f, 0.5f};
        original.bounds = {0.98f, 0.97f};
        original.stereo = 1;
        original.texture = 0x900000;
        original.sampler = 0x910000;
        auto repaired = original;
        expect(planar::fill_missing_right_slot(repaired) && repaired.projection[1] == original.projection[0] &&
            repaired.uv[1] == original.uv[0] && repaired.projection[0] == original.projection[0] &&
            repaired.uv[0] == original.uv[0] && repaired.plane == original.plane &&
            repaired.stereo == original.stereo && repaired.bounds == original.bounds &&
            repaired.texture == original.texture && repaired.sampler == original.sampler,
            "only the missing planar projection and UV slot change, never any shared texture or settings");
        expect(!planar::fill_missing_right_slot(repaired), "existing stereo planar data must not be overwritten");
        auto invalid = original;
        invalid.stereo = 0;
        expect(!planar::fill_missing_right_slot(invalid), "mono or null-proxy uniforms cannot authorize a repair");
        invalid = original;
        invalid.uv[0][1] = 0;
        expect(!planar::fill_missing_right_slot(invalid), "an empty source slot cannot be mirrored");
        invalid = original;
        invalid.projection[0][0] = std::numeric_limits<float>::quiet_NaN();
        expect(!planar::fill_missing_right_slot(invalid), "invalid projection data is not copied into the right slot");

        // Explicit interleavings for the owner observed after the packet/capture
        // checks. The render-side views are copies, not the source family/view.
        const auto callback = [&](const planar::Owner* observed, uint64_t generation,
                const planar::FamilyPrefix& current_family, planar::EyeFields current_eye, planar::Uniforms& sample) {
            constexpr uintptr_t render_view = 0xa00000;
            const planar::ViewPrefix render_prefix{prefix.vtable, 0xb00000, prefix.state};
            return observed && planar::owns_split_right(*observed, generation, render_view,
                render_prefix, current_family, render_view, current_eye) && planar::fill_missing_right_slot(sample);
        };
        auto current = original;
        expect(!callback(nullptr, 7, family, right, current) && current.uv[1] == original.uv[1],
            "first queued callback before publication leaves the engine result alone");
        expect(callback(&owner, 7, family, right, current), "callback after publication can repair the right singleton");

        current = original;
        current.projection[0][0] = 1.7f;
        current.uv[0][2] = 0.4f;
        expect(callback(&owner, 7, family, right, current) && current.projection[1][0] == 1.7f &&
            current.uv[1][2] == 0.4f, "queued work may see a prior owner but copies only this invocation's uniforms");

        current = original;
        auto main_family = family;
        main_family.target += 8;
        expect(!callback(&owner, 7, main_family, right, current) &&
            !callback(&owner, 7, main_family, {0, 0, 0}, current) && current.uv[1] == original.uv[1],
            "a still-published owner cannot change an ordinary Synced or Mono main view");
        expect(!callback(nullptr, 7, family, right, current),
            "queued work starting after a failed transaction cleared publication has no owner");
        expect(!callback(&owner, 8, family, right, current) && current.uv[1] == original.uv[1],
            "a held owner cannot authorize a new capture generation even if the addresses match");
        auto recreated = owner;
        recreated.generation = 8;
        expect(callback(&recreated, 8, family, right, current), "a fresh validated capture can resume repair");
    }
    {
        const bool lazy=sdk::ue59::lazy_viewstates(sdk::ue59::Identity::ReviewedSnapshot);
        expect(lazy && is_ghosting_bootstrap_allocator_ready(false,lazy,true,true) &&
            !is_ghosting_bootstrap_allocator_ready(true,lazy,false,true) &&
            !is_ghosting_bootstrap_allocator_ready(true,lazy,true,false),
            "UE5.9 lazy bootstrap requires main Draw and the live view-count hook, not a PostInit flag");
        expect(should_enable_ghosting_remap(true,true,false,false,false) &&
            !should_enable_ghosting_remap(false,true,false,false,false) &&
            !should_enable_ghosting_remap(true,false,false,false,false) &&
            !should_enable_ghosting_remap(true,true,true,false,false) &&
            !should_enable_ghosting_remap(true,true,false,true,false) &&
            !should_enable_ghosting_remap(true,true,false,false,true),
            "5.9 Synced/AFR Ghost is opt-in and remains separate from Native/Fix and other compatibility modes");
        expect(is_native_stereo_fix_active(true,RenderingMethod::NativeStereo,false) &&
            !is_native_stereo_fix_active(false,RenderingMethod::NativeStereo,false) &&
            !is_native_stereo_fix_active(true,RenderingMethod::NativeStereo,true),
            "UE5.9 Native and Native Fix do not enable each other's transaction implicitly");
    }
    {
        std::array<uint8_t,0x200> code{};
        const auto base=reinterpret_cast<uintptr_t>(code.data());
        std::memcpy(code.data()+0x2a,uevr::ue58_native::contract::renderer_span_code.data(),uevr::ue58_native::contract::renderer_span_code.size());
        std::memcpy(code.data()+0x19c,uevr::ue59_native::renderer_frame_code.data(),uevr::ue59_native::renderer_frame_code.size());
        sdk::discovery::Memory memory{&code,[](void* c,uintptr_t p,void* out,size_t n) {
            const auto& data=*static_cast<std::array<uint8_t,0x200>*>(c);
            const auto b=reinterpret_cast<uintptr_t>(data.data());
            if(p<b || p-b>data.size() || n>data.size()-(p-b)) { return false; }
            std::memcpy(out,data.data()+p-b,n); return true;
        },[](void* c,uintptr_t p,size_t n) {
            const auto& data=*static_cast<std::array<uint8_t,0x200>*>(c);
            const auto b=reinterpret_cast<uintptr_t>(data.data());
            return p>=b && p-b<=data.size() && n<=data.size()-(p-b);
        }};
        expect(uevr::ue59_native::renderer_layout(memory,base) && !uevr::ue58_native::renderer_layout(memory,base),
            "5.9 scene-interface call has a separate contract, not a widened 5.8 gate");
        for(size_t i=0;i<uevr::ue59_native::renderer_frame_code.size();++i) {
            code[0x19c+i]^=1;
            expect(!uevr::ue59_native::renderer_layout(memory,base),"every renderer member/control-flow/virtual-slot byte remains required");
            code[0x19c+i]^=1;
        }
        for(size_t i=0;i<uevr::ue58_native::contract::renderer_span_code.size();++i) {
            code[0x2a+i]^=1;
            expect(!uevr::ue59_native::renderer_layout(memory,base),"changed plural renderer span ABI cannot authorize a second submission");
            code[0x2a+i]^=1;
        }
    }
    expect(!is_validated_ue58_slate_source_version(0x50009,0) &&
        is_validated_modern_slate_source_version(0x50009,0), "5.9 gets its own explicit reviewed Slate contract");
    for (uint32_t patch=0; patch<=4; ++patch) {
        expect(is_validated_modern_slate_source_version(0x50008,patch<<16) &&
            is_validated_ue58_slate_source_version(0x50008,patch<<16), "all previously reviewed UE5.8 patches remain admitted");
    }
    for (const auto version : {std::array<uint32_t,2>{0x50009,0x10000}, {0x5000a,0}, {0x5005a,0}, {0x60000,0}, {0x50008,0x50000}}) {
        expect(!is_validated_modern_slate_source_version(version[0],version[1]), "future minor/patch Slate layouts are not implicitly enabled");
    }
    ui::DrawInputs input{};
    input.renderer=0x110000; input.elements=0x120000; input.window=0x130000; input.viewport=0x140000;
    // Poisoned screenshot pointers must remain opaque to the UI reader.
    input.screenshot={{-100,-200,3,4},UINTPTR_MAX,UINTPTR_MAX-1,UINTPTR_MAX-2};
    input.cursor={123,456}; input.scene={0,0,2000,1000}; input.scale=1.25f;
    const auto bytes=std::span{reinterpret_cast<const uint8_t*>(&input),sizeof(input)};
    using Layout = ui::InputLayout;
    const auto decoded=ui::decode(bytes,input.renderer,Layout::screenshot);
    expect(decoded && decoded->cursor==input.cursor && decoded->scene.right==2000 &&
        decoded->scene.bottom==1000 && decoded->scale==1.25f && decoded->screenshot.colors==UINTPTR_MAX-1,
        "5.9 reader skips screenshot fields and preserves correct cursor/scene rect/scale");
    for (size_t size=0; size<sizeof(input); ++size) {
        expect(!ui::decode(bytes.first(size),input.renderer,Layout::screenshot), "truncated Slate prefix is rejected");
    }
    expect(!ui::decode(bytes,0,Layout::screenshot) && !ui::decode(bytes,0x220000,Layout::screenshot) &&
        !ui::decode(bytes,input.renderer,Layout::unobserved), "unproven layout, wrong renderer and missing owner are rejected");
    auto bad=input; bad.window=0;
    expect(!ui::decode({reinterpret_cast<const uint8_t*>(&bad),sizeof(bad)},input.renderer,Layout::screenshot), "missing live window cannot publish UI metadata");
    bad=input; bad.viewport=0;
    expect(!ui::decode({reinterpret_cast<const uint8_t*>(&bad),sizeof(bad)},input.renderer,Layout::screenshot), "missing viewport cannot publish UI metadata");
    // A decoder cannot establish actual window/resource ownership; production
    // still performs the independent checked-pointer and texture validations.
    expect(input.renderer==0x110000 && input.screenshot.viewport==UINTPTR_MAX,
        "read-only decoding never mutates engine input or screenshots");

    {
        const uintptr_t sret = 0x180000;
        ui::LayoutProbe probe{};
        std::memcpy(&probe, bytes.data(), sizeof(probe));
        expect(ui::observe_layout(probe, input.renderer, sret, sret, input.viewport) == Layout::screenshot,
            "original 5.9 Slate layout is confirmed by its own returned viewport info");

        auto shifted = ui::ViewportSnapshotInputs{input.renderer, input.elements, input.window, 0x160000,
            input.viewport, input.screenshot, input.cursor, input.scene, input.scale};
        const auto snapshot = std::span{reinterpret_cast<const uint8_t*>(&shifted), sizeof(shifted)};
        std::memcpy(&probe, snapshot.data(), sizeof(probe));
        const auto layout = ui::observe_layout(probe, input.renderer, sret, sret, input.viewport);
        const auto current = ui::decode(snapshot, input.renderer, layout);
        expect(layout == Layout::viewport_snapshot && current && current->viewport == input.viewport &&
            current->cursor == input.cursor && current->scene.right == input.scene.right &&
            current->scene.bottom == input.scene.bottom && current->scale == input.scale &&
            current->screenshot.colors == input.screenshot.colors,
            "December 5.9 uses the returned viewport info, not the inserted ISlateViewport or shifted rect");
        for (size_t size = 0; size < snapshot.size(); ++size) {
            expect(!ui::decode(snapshot.first(size), input.renderer, layout),
                "truncated viewport snapshot never falls back to a smaller prefix");
        }
        expect(ui::observe_layout(probe, input.renderer, sret, sret + 8, input.viewport) == Layout::unobserved &&
            ui::observe_layout(probe, input.renderer, sret, sret, 0) == Layout::unobserved &&
            ui::observe_layout(probe, input.renderer, sret, sret, 0x190000) == Layout::unobserved,
            "non-sret, missing or unmatched ownership evidence cannot authorize a layout");
        probe.viewport_slot[0] = input.viewport;
        expect(ui::observe_layout(probe, input.renderer, sret, sret, input.viewport) == Layout::unobserved,
            "ambiguous offsets cannot authorize a layout");
        probe.viewport_slot[0] = 0;
        expect(ui::observe_layout(probe, input.renderer, sret, sret, input.viewport) == Layout::viewport_snapshot,
            "a Slate window may have no optional ISlateViewport but must still return its viewport info");
    }

    const nlohmann::json cached{{"ue59_schema",1},{"index_0_called",true},{"is_active_this_frame_index",21},
        {"begin_render_viewfamily_index",4},{"pre_render_viewfamily_renderthread_index",6},{"frame_count_offset",0xa0}};
    expect(uevr::ue59_extension::valid_cache(cached), "only versioned 5.9 cache topology is admitted");
    expect(uevr::ue59_extension::source_discovery_eligible(true,false,true,21,true,false),
        "live 5.9 stage 2 admits observed slot 21 so validated render callbacks can publish real frames");
    expect(!uevr::ue59_extension::source_discovery_eligible(true,false,true,20,true,false),
        "live 5.9 discovery cannot reuse the old active slot 20");
    for (const auto active_slot : {20u,21u,UINT32_MAX}) {
        for (uint32_t flags=0; flags<32; ++flags) {
            const bool reviewed59=(flags&1)!=0, legacy=(flags&2)!=0, active=(flags&4)!=0;
            const bool setup=(flags&8)!=0, mapped=(flags&16)!=0;
            const bool expected=(reviewed59 || legacy) && active && setup && !mapped &&
                active_slot==(reviewed59 ? 21u : 20u);
            expect(uevr::ue59_extension::source_discovery_eligible(reviewed59,legacy,active,active_slot,setup,mapped)==expected,
                "stage 2 preserves legacy slot 20, rejects unknown profiles and requires active/setup evidence before mapping");
        }
    }
    for (const auto& [key, value] : cached.items()) {
        auto stale=cached; stale.erase(key);
        expect(!uevr::ue59_extension::valid_cache(stale), "incomplete view-extension caches are refused");
        stale=cached; stale[key]="invalid";
        expect(!uevr::ue59_extension::valid_cache(stale), "malformed cache fields fail closed without throwing");
    }
    for (const auto value : {nlohmann::json(-1), nlohmann::json(0x100000000ull), nlohmann::json(UINT64_MAX), nlohmann::json(4.0)}) {
        auto stale=cached; stale["begin_render_viewfamily_index"]=value;
        expect(!uevr::ue59_extension::valid_cache(stale), "negative, overflowing and floating-point slots cannot wrap into a valid index");
    }
}
} // namespace ue59_render_tests
