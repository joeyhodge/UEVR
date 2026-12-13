#pragma once

#include <algorithm>
#include <array>
#include <vector>
#include "mods/vr/Subnautica2BetaRenderTarget.hpp"

template<class Expect> void test_subnautica2_shipping_fallback(const Expect& expect) {
    namespace b = uevr::subnautica2_beta;
    constexpr b::ShippingCodeImage relocated{0x180000000, 0x100000};
    constexpr auto shipping = L"D:\\Steam\\subnautica2-WIN64-SHIPPING.EXE";
    expect(b::shipping_target(shipping, 0x50007, 0x40000) &&
        !b::shipping_layout_for(shipping, 0x50007, 0x40000, 0x100000, 0xf7531010),
        "an unlisted UE5.7.4 Shipping image must prove its relocated code");
    expect(!b::shipping_target(shipping, 0x50007, 0x50000) && !b::shipping_target(shipping, 0x50008, 0x40000) &&
        !b::shipping_target(L"Subnautica2-Win64-Test.exe", 0x50007, 0x40000) &&
        !b::shipping_target(L"Subnautica2-WinGDK-Shipping.exe", 0x50007, 0x40000),
        "only Win64 UE5.7.4 Shipping may attempt the fallback");

    struct Segment { uintptr_t address; std::vector<uint8_t> bytes; bool code; };
    struct Fixture {
        std::vector<Segment> segments;
        const Segment* find(uintptr_t address, size_t length) const {
            for (const auto& segment : segments) {
                if (address >= segment.address && address - segment.address <= segment.bytes.size() &&
                    length <= segment.bytes.size() - (address - segment.address)) { return &segment; }
            }
            return nullptr;
        }
    } fixture;
    const sdk::discovery::Memory memory{&fixture,
        [](void* context, uintptr_t address, void* out, size_t size) {
            const auto* segment = static_cast<Fixture*>(context)->find(address, size);
            if (!segment) { return false; }
            std::memcpy(out, segment->bytes.data() + (address - segment->address), size);
            return true;
        }, [](void* context, uintptr_t address, size_t size) {
            const auto* segment = static_cast<Fixture*>(context)->find(address, size);
            return segment && segment->code;
        }};
    const auto add = [&](uintptr_t address, std::span<const uint8_t> bytes, bool code = true) {
        fixture.segments.push_back({address, {bytes.begin(), bytes.end()}, code});
        return fixture.segments.size() - 1;
    };
    const auto call_bytes = [](uintptr_t call, uintptr_t target) {
        std::array<uint8_t, 5> bytes{0xe8};
        const auto rel = static_cast<int32_t>(static_cast<int64_t>(target) - static_cast<int64_t>(call + 5));
        std::memcpy(bytes.data() + 1, &rel, sizeof(rel));
        return bytes;
    };
    const auto pointer = [&](uintptr_t address, uintptr_t value) {
        std::array<uint8_t, sizeof(value)> bytes{};
        std::memcpy(bytes.data(), &value, sizeof(value));
        return add(address, bytes, false);
    };

    constexpr auto ctor = relocated.base + 0x80000, renderer = relocated.base + 0x22000;
    constexpr auto predicate = relocated.base + 0x40000, predicate_call = ctor + 0x1531;
    add(ctor + 0x3b0, b::shipping_rect_store);
    add(ctor + 0x539, b::shipping_pass_store);
    add(ctor + 0x1525, b::shipping_primary_store);
    const auto call_site = add(predicate_call, call_bytes(predicate_call, predicate));
    add(predicate_call + 5, b::shipping_primary_index_use);
    const auto predicate_body = add(predicate, b::shipping_secondary_predicate);
    add(renderer + 0x2a, b::shipping_renderer_array_access);
    const auto linked = [&] { return b::shipping_relocated_linked_view_layout(relocated, memory, ctor, renderer, 14); };
    expect(linked(), "matching constructor and array renderer prove relocated eye ownership");
    expect(!b::shipping_relocated_linked_view_layout(relocated, memory, ctor, renderer, 0) &&
        !b::shipping_relocated_linked_view_layout(relocated, memory, ctor, renderer, 0x2b) &&
        !b::shipping_relocated_linked_view_layout(relocated, memory, ctor + 1, renderer, 14),
        "a missing or overlapping renderer hook or another constructor does not authorize a split");
    for (auto& segment : fixture.segments) {
        segment.bytes.back() ^= 1;
        expect(!linked(), "changed eye code or direct-call target refuses the relocated split");
        segment.bytes.back() ^= 1;
    }
    fixture.segments[predicate_body].code = false;
    expect(!linked(), "predicate must be in an executable image region");
    fixture.segments[predicate_body].code = true;
    const auto outside = call_bytes(predicate_call, relocated.base - 0x1000);
    auto& bad_call = fixture.segments[call_site].bytes;
    const auto saved_call = bad_call;
    bad_call.assign(outside.begin(), outside.end());
    expect(!linked(), "a direct call outside the main image does not prove a predicate");
    bad_call = saved_call;

    constexpr auto finalize_call = relocated.base + 0x60000, finalize = relocated.base + 0x50000;
    add(finalize_call, call_bytes(finalize_call, finalize));
    add(finalize, b::shipping_finalize_entry);
    add(finalize + 0x8d, b::shipping_finalize_store);
    const auto transfer = add(finalize_call + 0x54, b::shipping_finalize_transfer);
    const b::FinalizeOutput output{{NDR_RBP, -0x40}, {NDR_RSP, 0x70}};
    expect(b::shipping_relocated_finalize_layout(relocated, memory, finalize_call, finalize, output),
        "matching output write and caller ownership transfer prove relocated Finalize");
    auto different_output = output;
    different_output.output.displacement += 8;
    expect(!b::shipping_relocated_finalize_layout(relocated, memory, finalize_call, finalize, different_output) &&
        !b::shipping_relocated_finalize_layout(relocated, memory, finalize_call, finalize + 1, output),
        "another output slot or callee cannot adopt the scene");
    fixture.segments[transfer].bytes.back() ^= 1;
    expect(!b::shipping_relocated_finalize_layout(relocated, memory, finalize_call, finalize, output),
        "a changed owner transfer is not a scene source");

    constexpr auto table = relocated.base + 0x10000, getter = relocated.base + 0x70000;
    constexpr uintptr_t texture = 0x200000000, wrapper = texture + 0x1000, native = texture + 0x2000;
    pointer(texture, table);
    pointer(table + 5 * sizeof(uintptr_t), getter);
    pointer(texture + 0xd0, wrapper);
    const auto native_pointer = pointer(wrapper + 0x20, native);
    const auto getter_code = add(getter, b::shipping_native_getter_direct);
    add(getter + 0x3e, b::shipping_native_getter_return);
    expect(b::shipping_relocated_native_resource(relocated, memory, texture) == native,
        "portable DX12 scene uses the proven initialized pointer path without calling a virtual");
    fixture.segments[getter_code].bytes.back() ^= 1;
    expect(!b::shipping_relocated_native_resource(relocated, memory, texture), "changed native getter rejects");
    fixture.segments[getter_code].bytes.back() ^= 1;
    std::fill(fixture.segments[native_pointer].bytes.begin(), fixture.segments[native_pointer].bytes.end(), 0);
    expect(!b::shipping_relocated_native_resource(relocated, memory, texture),
        "an uninitialized native pointer never triggers the getter's virtual fallback");

    namespace p = b::proton_capture;
    const auto* const previous = p::layout_for(0xd559000, 0xf73574dc);
    const auto* const hotfix = p::layout_for(0xd552000, 0x0238b1c8);
    expect(previous && previous->changelist == 141370 && hotfix && hotfix->changelist == 142521,
        "select a separate capture contract for each verified Proton image");
    expect(!p::layout_for(0xd52c000, 0xf7339778) && !p::layout_for(0xd552000, 0xf73574dc) &&
        !p::layout_for(0xd559000, 0x0238b1c8) && !p::layout_for(0xd552000, 0x0238b1c9),
        "earlier, mixed and future unverified executable identities stay disabled");
    expect(!b::shipping_layout_for(shipping, 0x50007, 0x40000, 0xd552000, 0x0238b1c8),
        "the Proton identity cannot enable the Windows exact-layout shortcut");
    for (const auto* layout : {previous, hotfix}) {
        expect(p::selected(layout, true, true, true) &&
            !p::selected(layout, false, true, true) && !p::selected(layout, true, false, true) &&
            !p::selected(layout, true, true, false) && !p::selected(nullptr, true, true, true),
            "each adapter is confined to its verified Wine, OpenXR and Native Fix combination");
    }

    constexpr uint64_t menu_capture = 1, retired_capture = 2, gameplay_capture = 3;
    expect(p::missing_owner_retry_matches(menu_capture, menu_capture, menu_capture, true, true),
        "a still-published Proton capture with a missing owner can request game-thread recreation");
    expect(!p::missing_owner_retry_matches(menu_capture, retired_capture, menu_capture, true, true) &&
        !p::missing_owner_retry_matches(menu_capture, gameplay_capture, gameplay_capture, true, true) &&
        !p::missing_owner_retry_matches(gameplay_capture, gameplay_capture, 0, true, true),
        "a delayed retry cannot retire a newer or unpublished capture generation");
    expect(!p::missing_owner_retry_matches(menu_capture, menu_capture, menu_capture, true, false) &&
        !p::missing_owner_retry_matches(menu_capture, menu_capture, menu_capture, false, true) &&
        !p::missing_owner_retry_matches(0, 0, 0, true, true),
        "a mode switch, ordinary capture or missing generation cannot enter the Proton recovery path");

    for (const auto& layout : p::layouts) {
        fixture.segments.clear();
        const b::ShippingCodeImage exact{0x150000000, layout.image_size};
        const auto stock_table = exact.base + layout.target_table_rva;
        std::array<uintptr_t, p::target_count> capture_table{};
        for (size_t i = 0; i < capture_table.size(); ++i) {
            capture_table[i] = exact.base + layout.target_functions[i];
            if (i == 2) { add(capture_table[i], p::target_getter); }
            else if (i == p::gamma_slot) { add(capture_table[i], p::target_gamma); }
            else { add(capture_table[i], std::array<uint8_t, 1>{0xc3}); }
        }
        const auto table_segment = add(stock_table,
            std::span{reinterpret_cast<const uint8_t*>(capture_table.data()), sizeof(capture_table)}, false);
        const auto factory_segment = add(exact.base + layout.factory_stores_rva, layout.factory_stores);
        expect(p::validated_table(exact, layout, memory) == capture_table, "copy only the verified capture's complete FRenderTarget table");
        fixture.segments[table_segment].bytes[sizeof(uintptr_t)] ^= 1;
        expect(!p::validated_table(exact, layout, memory), "a changed table entry is not copied even when the texture getter matches");
        fixture.segments[table_segment].bytes[sizeof(uintptr_t)] ^= 1;
        fixture.segments[factory_segment].bytes.back() ^= 1;
        expect(!p::validated_table(exact, layout, memory), "changed resource construction refuses the capture table");
        fixture.segments[factory_segment].bytes.back() ^= 1;

        constexpr uintptr_t owner = 0x210000000, capture_resource = owner + 0x1000, capture_rhi = owner + 0x2000;
        constexpr uintptr_t capture_wrapper = owner + 0x3000, capture_native = owner + 0x4000;
        const uintptr_t capture_rhi_table = exact.base + 0x95df9b0, capture_getter = exact.base + 0x60000;
        const std::array<uintptr_t, 2> mirrors{capture_resource, capture_resource};
        const auto mirror_segment = add(owner + 0x130,
            std::span{reinterpret_cast<const uint8_t*>(mirrors.data()), sizeof(mirrors)}, false);
        const auto write = [&](size_t segment, size_t offset, auto value) {
            std::memcpy(fixture.segments[segment].bytes.data() + offset, &value, sizeof(value));
        };
        const auto target_info = add(capture_resource, std::array<uint8_t, 0xd0>{}, false);
        write(target_info, 0, exact.base + layout.resource_table_rva);
        write(target_info, 8, int32_t{0});
        write(target_info, 0x10, capture_rhi);
        write(target_info, p::target_offset, stock_table);
        write(target_info, 0x58, capture_rhi);
        write(target_info, 0x90, owner);
        write(target_info, 0xbc, uint32_t{1282});
        write(target_info, 0xc0, uint32_t{1410});
        pointer(capture_rhi, capture_rhi_table);
        pointer(capture_rhi_table + 5 * sizeof(uintptr_t), capture_getter);
        pointer(capture_rhi + 0xd0, capture_wrapper);
        const auto backing = pointer(capture_wrapper + 0x20, capture_native);
        add(capture_getter, b::shipping_native_getter_direct);
        add(capture_getter + 0x3e, b::shipping_native_getter_return);
        const auto capture = [&](uintptr_t table) {
            return p::read_owned(exact, layout, memory, owner, 1282, 1410, table);
        };
        const p::Resource expected{capture_resource, capture_rhi, capture_native};
        expect(capture(stock_table) == expected, "the freshly initialized right-eye target resolves without cached offsets or virtual calls");
        write(mirror_segment, sizeof(uintptr_t), uintptr_t{0});
        expect(!capture(stock_table), "never accept an uninitialized or replaced render-thread resource");
        write(mirror_segment, sizeof(uintptr_t), capture_resource);
        write(target_info, 0x90, owner + 8);
        expect(!capture(stock_table), "a resource owned by a different UObject cannot publish");
        write(target_info, 0x90, owner);
        write(target_info, 0x58, capture_rhi + 8);
        expect(!capture(stock_table), "reject a render target that does not match the source RHI texture");
        write(target_info, 0x58, capture_rhi);
        write(target_info, 0xbc, uint32_t{2564});
        expect(!capture(stock_table), "never adopt a packed scene as a single-eye capture");
        write(target_info, 0xbc, uint32_t{1282});
        write(target_info, 8, int32_t{-1});
        expect(!capture(stock_table), "the render resource must be initialized");
        write(target_info, 8, int32_t{0});
        write(target_info, p::target_offset, exact.base + 0x915b280);
        expect(!capture(stock_table), "reject the false-positive subobject from the Proton report without calling its slot 1");
        constexpr uintptr_t retained_table = 0x230000000;
        write(target_info, p::target_offset, retained_table);
        expect(!capture(stock_table) && capture(retained_table) == expected,
            "rendering revalidates the capture against its exact installed table");
        write(backing, 0, capture_native + 8);
        expect(capture(retained_table) != expected, "a replaced native resource cannot match the published right-eye capture");
        write(backing, 0, uintptr_t{0});
        expect(!capture(retained_table), "an uninitialized D3D12 wrapper never falls back to a virtual call");
        constexpr uintptr_t viewport = 0x240000000;
        const auto gamma_table = exact.base + layout.viewport_table_rva;
        const auto gamma_entry = exact.base + layout.viewport_gamma_rva;
        const auto viewport_vtable = pointer(viewport, gamma_table);
        pointer(gamma_table + p::gamma_slot * sizeof(uintptr_t), gamma_entry);
        const auto gamma = add(gamma_entry, layout.viewport_gamma_code);
        expect(p::viewport_gamma(exact, layout, memory, viewport) == gamma_entry,
            "only the live viewport's original table and full gamma witness authorize the getter");
        fixture.segments[gamma].bytes.back() ^= 1;
        expect(!p::viewport_gamma(exact, layout, memory, viewport), "a changed gamma tail target rejects");
        fixture.segments[gamma].bytes.back() ^= 1;
        write(viewport_vtable, 0, stock_table);
        expect(!p::viewport_gamma(exact, layout, memory, viewport), "a capture target is not the main viewport");
        const auto& other = p::layouts[layout.changelist == 141370 ? 1 : 0];
        expect(!p::validated_table(exact, other, memory) &&
            !p::read_owned(exact, other, memory, owner, 1282, 1410, stock_table) &&
            !p::viewport_gamma(exact, other, memory, viewport),
            "one changelist cannot borrow another's table, owner or viewport proof");
    }
}

template<class Expect> void test_subnautica2_beta_render_target(const Expect& expect) {
    namespace b = uevr::subnautica2_beta;
    test_subnautica2_shipping_fallback(expect);
    expect(b::target(L"D:\\Games\\Subnautica2\\Subnautica2-Win64-Test.exe", 0x50007) &&
        b::target(L"subnautica2-WIN64-TEST.EXE", 0x50007), "Subnautica beta is an exact, case-insensitive UE5.7 Test target");
    for (auto name : {L"Subnautica2-Win64-Shipping.exe", L"Subnautica2-WinGDK-Shipping.exe", L"Subnautica2.exe",
                      L"OtherGame-Win64-Test.exe", L"Subnautica2-Win64-Test.exe.bak", L"Subnautica2-Win64-TestEditor.exe"}) {
        expect(!b::target(name, 0x50007), "Shipping, launchers and unrelated binaries stay unchanged");
    }
    expect(!b::target(L"Subnautica2-Win64-Test.exe", 0x50006) && !b::target(L"Subnautica2-Win64-Test.exe", 0x50008),
        "another engine family must establish its own contract");
    constexpr auto shipping = L"Subnautica2-Win64-Shipping.exe";
    constexpr uintptr_t image = 0x140000000;
    struct Witness {
        uintptr_t rva;
        std::span<const uint8_t> code;
    };
    struct ShippingFixture {
        uint32_t changelist, size, stamp;
        uintptr_t ctor, rect, pass, primary, secondary;
    };
    constexpr ShippingFixture fixtures[]{
        {137997, 0xd52c000, 0xf7339778, 0x4211bd0, 0x4211f80, 0x4212109, 0x42130f5, 0x4363230},
        {141370, 0xd559000, 0xf73574dc, 0x421cea0, 0x421d250, 0x421d3d9, 0x421e3c5, 0x436e8b0},
    };
    expect(!b::target(shipping, 0x50007), "verified Shipping still avoids the Test-only Slate/bootstrap path");
    for (const auto& f : fixtures) {
        const auto* layout = b::shipping_layout_for(shipping, 0x50007, 0x40000, f.size, f.stamp);
        expect(layout && layout->changelist == f.changelist,
            "both verified Shipping builds select their individual contracts");
        expect(!b::shipping_layout_for(shipping, 0x50007, 0x30000, f.size, f.stamp) &&
            !b::shipping_layout_for(shipping, 0x50007, 0x40000, f.size + 4096, f.stamp) &&
            !b::shipping_layout_for(shipping, 0x50007, 0x40000, f.size, f.stamp + 1),
            "another engine patch or unverified Shipping image cannot inherit the layout");
        for (const auto name : {L"Subnautica2-WinGDK-Shipping.exe", L"Subnautica2-Win64-Test.exe", L"Subnautica2.exe"}) {
            expect(!b::shipping_layout_for(name, 0x50007, 0x40000, f.size, f.stamp),
                "the Shipping proof does not authorize GDK, Test or launchers");
        }
        if (!layout) { continue; }
        const Witness witnesses[]{
            {f.rect, b::shipping_rect_store}, {f.pass, b::shipping_pass_store},
            {f.primary, b::shipping_primary_store}, {f.secondary, b::shipping_secondary_predicate},
        };
        uintptr_t changed_rva{};
        const auto read = [&](uintptr_t address, auto& out) {
            for (const auto& witness : witnesses) {
                if (address != image + witness.rva || out.size() != witness.code.size()) { continue; }
                std::memcpy(out.data(), witness.code.data(), witness.code.size());
                if (witness.rva == changed_rva) { out.back() ^= 1; }
                return true;
            }
            return false;
        };
        expect(b::shipping_linked_view_layout(*layout, image, image + f.ctor, read),
            "each Shipping constructor proves its packed rectangles and secondary metadata");
        expect(!b::shipping_linked_view_layout(*layout, image, image + f.ctor + 1, read) &&
            !b::shipping_linked_view_layout(*layout, 0, f.ctor, read) &&
            !b::shipping_linked_view_layout(*layout, UINTPTR_MAX - 32, 0, read),
            "another constructor or invalid image cannot authorize the override");
        for (const auto& other : fixtures) {
            if (f.changelist == other.changelist) { continue; }
            expect(!b::shipping_layout_for(shipping, 0x50007, 0x40000, f.size, other.stamp) &&
                !b::shipping_linked_view_layout(*layout, image, image + other.ctor, read),
                "a build cannot borrow another changelist's stamp or constructor");
        }
        for (const auto& witness : witnesses) {
            changed_rva = witness.rva;
            expect(!b::shipping_linked_view_layout(*layout, image, image + f.ctor, read),
                "changed engine code refuses the split and leaves the packed pair intact");
        }
    }

    // The developer Test and both verified Shipping builds use these two LEAs.
    constexpr std::array<uint8_t, 9> captured{0x48,0x8d,0x54,0x24,0x70,0x48,0x8d,0x4d,0xc0};
    const auto found = b::finalize_output(captured);
    expect(found && found->output == b::StackCell{NDR_RSP, 0x70} &&
        found->initializer == b::StackCell{NDR_RBP, -0x40}, "captured Finalize output is not the initializer or RAX");
    expect(found && found->address(0x100000, 0x100200) == 0x100070, "the decoded output follows the current stack, not fixed EXE addresses");
    expect(found && found->address(0x900000, 0x900200) == 0x900070, "relocation and a different stack preserve the same ownership rule");
    for (size_t n = 0; n < captured.size(); ++n) {
        expect(!b::finalize_output(std::span{captured}.first(n)), "partial argument setup rejects");
    }
    auto reversed = std::vector<uint8_t>(captured.begin() + 5, captured.end());
    reversed.insert(reversed.end(), captured.begin(), captured.begin() + 5);
    expect(b::finalize_output(reversed).has_value(), "both compiler LEA orders resolve");
    constexpr std::array<uint8_t, 12> other_stack{0x48,0x8d,0x55,0x68,0x48,0x8d,0x8c,0x24,0x90,0,0,0};
    const auto changed_stack = b::finalize_output(other_stack);
    expect(changed_stack && changed_stack->address(0x100000,0x100200) == 0x100268,
        "a different compiler displacement and RBP output resolve without patching addresses");
    auto padded = std::vector<uint8_t>(captured.begin(),captured.end()); padded.insert(padded.begin()+5,{0x66,0x90});
    expect(b::finalize_output(padded).has_value(), "alignment NOPs do not change the ownership proof");
    for (auto extra : {std::vector<uint8_t>{0x31,0xd2}, std::vector<uint8_t>{0x48,0x83,0xec,0x20},
                      std::vector<uint8_t>{0x48,0x83,0xc5,0x08}, std::vector<uint8_t>{0x50},
                      std::vector<uint8_t>{0xe8,0,0,0,0}, std::vector<uint8_t>{0x75,0},
                      std::vector<uint8_t>{0xc3}, std::vector<uint8_t>{0x48,0x89,0x02}}) {
        auto code = std::vector<uint8_t>(captured.begin(), captured.end()); code.insert(code.end(), extra.begin(), extra.end());
        expect(!b::finalize_output(code), "clobbers, calls, branches, stack changes and writes cannot authorize a post-call reference");
    }
    auto duplicate = std::vector<uint8_t>(captured.begin(), captured.end()); duplicate.insert(duplicate.end(), captured.begin(), captured.end());
    expect(!b::finalize_output(duplicate), "ambiguous repeated argument definitions reject");
    auto different_register = captured; different_register[2] = 0x44;
    expect(!b::finalize_output(different_register), "RAX is not a substitute for the hidden output argument");
    auto narrow_address = std::vector<uint8_t>(captured.begin(), captured.end()); narrow_address.insert(narrow_address.begin(), 0x67);
    expect(!b::finalize_output(narrow_address), "32-bit stack addressing cannot be resolved as the 64-bit stack");
    auto oversized = std::vector<uint8_t>(captured.begin(), captured.end()); oversized.resize(0x31, 0x90);
    expect(!b::finalize_output(oversized), "oversized setup cannot expand the bounded decoder window");
    expect(found && !found->address(0, 0x100200) && !found->address(UINTPTR_MAX - 16, 0x100200) &&
        !found->address(0x100001, 0x100200), "invalid, wrapped or unaligned stack locations reject");
    b::FinalizeOutput overlap{{NDR_RSP, 0x40}, {NDR_RSP, 0x70}};
    expect(!overlap.address(0x100000, 0x100200), "an initializer member is never the returned texture reference");
    expect(b::scene_extent(4944,2416,2472,2416) && b::scene_extent(2472,2416,2472,2416), "native and single-eye viewport extents validate");
    expect(!b::scene_extent(1920,1080,2472,2416) && !b::scene_extent(4945,2416,2472,2416) &&
        !b::scene_extent(4944,2415,2472,2416) && !b::scene_extent(0,0,0,0), "desktop/UI, scaled and empty candidates reject");
    std::array<uint8_t, 0x78> rhi{};
    rhi[0x20] = 1; rhi[0x50] = rhi[0x51] = 1;
    const uint32_t width = 4944, height = 2416;
    std::memcpy(rhi.data() + 0x44, &width, sizeof(width)); std::memcpy(rhi.data() + 0x48, &height, sizeof(height));
    expect(b::rhi_shape(rhi,2472,2416), "PDB-matched main RHI shape validates before a virtual call");
    for (size_t n = 0; n < 0x54; ++n) { expect(!b::rhi_shape(std::span{rhi}.first(n),2472,2416), "truncated RHI descriptor rejects"); }
    for (size_t offset : {size_t{0x20},size_t{0x44},size_t{0x48},size_t{0x50},size_t{0x51}}) {
        auto changed = rhi; changed[offset] ^= 1;
        expect(!b::rhi_shape(changed,2472,2416), "changed flags, extent, mips or samples cannot authorize a virtual call");
    }
    rhi[0x20] = 3; expect(b::rhi_shape(rhi,2472,2416), "color resolve-target support is not mistaken for depth");
    rhi[0x20] = 5; expect(!b::rhi_shape(rhi,2472,2416), "a depth-stencil allocation is not scene color");
    rhi[0x20] = 1; rhi[0x23] = 8;
    expect(!b::rhi_shape(rhi,2472,2416), "a depth-stencil resolve allocation is not scene color");
    for (const uint32_t w : {640u,960u,1920u,2472u,4096u,8192u}) {
        for (const uint32_t h : {720u,1080u,2160u,2416u,4096u}) {
            expect(b::scene_extent(uint64_t(w)*2,h,w,h) && !b::scene_extent(uint64_t(w)*2+1,h,w,h),
                "framing validation follows current eye resolution, not a 1920x1080 assumption");
        }
    }
}
