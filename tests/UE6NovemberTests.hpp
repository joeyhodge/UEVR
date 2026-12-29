#pragma once

#include <sdk/UE6Contracts.hpp>
#include "mods/vr/UE60ViewExtension.hpp"
#include "mods/vr/UE60Draw.hpp"
#include "mods/vr/UE60Stereo.hpp"

namespace ue6_november_tests {
template<size_t Words> struct ConsoleModel {
    uint32_t flags;
    std::array<uint32_t, Words> tag, anchor;
};
static_assert(sizeof(ConsoleModel<1>) == 12 && sizeof(ConsoleModel<2>) == 20 && sizeof(ConsoleModel<3>) == 28);

template<size_t Words> struct FamilyModel {
    uintptr_t vtable;
    std::array<uint8_t, 16> views, all_views;
    uint8_t mode;
    uintptr_t target, depth;
    std::array<uint8_t, 16> requests;
    std::array<uint32_t, Words> context;
    float maximum_nits, paper_white_nits;
    uintptr_t scene;
};
static_assert(offsetof(FamilyModel<1>, target) == sdk::ue6::family_render_target);
static_assert(offsetof(FamilyModel<1>, scene) == 0x60 && offsetof(FamilyModel<2>, scene) == 0x60 &&
    offsetof(FamilyModel<3>, scene) == 0x68);

template<size_t Words, size_t Flags> struct DecemberFamilyModel {
    FamilyModel<Words> prefix;
    struct {
        std::array<uint32_t, 4> custom_bits;
        uintptr_t spill;
        int32_t num_bits, max_bits;
        uint16_t initialized_bytes;
        uint8_t init_mode;
        std::array<uint8_t, Flags> modular;
    } engine_show_flags;
    double real_seconds, world_seconds;
    float delta_real, delta_world;
    uint32_t frame;
};
using Family256Name8 = DecemberFamilyModel<2, 256>;
using Family256Name12 = DecemberFamilyModel<3, 256>;
using Family512Name8 = DecemberFamilyModel<2, 512>;
using Family512Name12 = DecemberFamilyModel<3, 512>;
static_assert(offsetof(Family256Name8, frame) == sdk::ue6::december_frame_offsets[0] &&
    offsetof(Family256Name12, frame) == sdk::ue6::december_frame_offsets[1] &&
    offsetof(Family512Name8, frame) == sdk::ue6::december_frame_offsets[2] &&
    offsetof(Family512Name12, frame) == sdk::ue6::december_frame_offsets[3]);

template<class Expect>
void run(Expect&& expect) {
    using namespace uevr::ue60;
    using sdk::ue6::DrawLayout;
    {
    struct Image {
            uintptr_t base{0x100000};
            std::array<uint8_t,0x4000> bytes{};
            bool retire{};
            int reads{};
            void put(size_t at, uintptr_t value) { std::memcpy(bytes.data()+at, &value, sizeof(value)); }
        } image;
        sdk::discovery::Memory memory{&image, [](void* p, uintptr_t address, void* dest, size_t n) {
            auto& im = *static_cast<Image*>(p);
            if (n > im.bytes.size() || address < im.base || address-im.base > im.bytes.size()-n) { return false; }
            if (im.retire && address == im.base + 0x1200 && ++im.reads > 1) { return false; }
            std::memcpy(dest, im.bytes.data()+(address-im.base), n);
            return true;
        }};
        constexpr uint8_t tables[]{0x48,0x8d,5,0xb1,0x1e,0,0,0x48,0x89,7,0x48,0x8d,5,0xa7,0x1f,0,0,0x48,0x89,0x47,8};
        constexpr uint8_t publish[]{0x48,0x89,0xbe,0,2,0,0,0x48,0x8b,0xbe,8,2,0,0,0x48,0x89,0xd9,
            0x48,0x39,0xfb,0x74,0x4f,0x48,0x89,0x9e,8,2,0,0};
        std::memcpy(image.bytes.data()+0x148, tables, sizeof(tables));
        std::memcpy(image.bytes.data()+0xb09, publish, sizeof(publish));
        const auto stock = inlined_stereo(memory, image.base, 0x1000);
        expect(stock && stock->primary == 0x102000 && stock->manager == 0x102100 &&
            stock->member == 0x200, "inlined constructor and shared device publication");
        expect(!inlined_stereo(memory, image.base, 0xb25), "truncated assignment");
        image.bytes[0xb09+25] = 0;
        expect(!inlined_stereo(memory, image.base, 0x1000), "wrong control member");
        image.bytes[0xb09+25] = 8;
        image.bytes[0x148+20] = 16;
        expect(!inlined_stereo(memory, image.base, 0x1000), "wrong secondary table placement");
        if (stock) {
            image.put(0x1200,0x103000); image.put(0x1208,0x103100);
            image.put(0x3000,stock->primary); image.put(0x3008,stock->manager);
            const auto live = [&] { return live_stereo(memory, 0x101000, 0x200, *stock); };
            expect(!live(), "wrong shared controller");
            image.put(0x3110,0x103000);
            expect(live() == 0x103000, "live shared stereo pair");
            expect(!live_stereo(memory, 0x101100, 0x100, *stock), "wrong GEngine member");
            image.put(0x3008,stock->primary);
            expect(!live(), "wrong RTM subobject");
            image.put(0x3008,stock->manager);
            image.retire = true;
            expect(!live(), "device retired during discovery");
        }
    }
{
        int32_t value{};
        bool permit = true, setter_ok = true, reset_ok = true;
        int calls{}, writes{};
        auto run = [&](bool creates) {
            return create_stock_device(
                [&](int32_t expected) { return permit && value == expected; },
                [&](bool enable) {
                    ++writes;
                    if (!enable && !reset_ok) { return false; }
                    value = enable;
                    return setter_ok;
                },
                [&] { ++calls; return value == 1 && creates; });
        };
        expect(run(true) == BootResult::created && !value && calls == 1 && writes == 2,
            "stock engine owns creation; scoped request restored");
        expect(run(false) == BootResult::rejected && !value && calls == 2 && writes == 4,
            "failed creation also restores request without a second call");
        value = 1;
        expect(run(true) == BootResult::unavailable && value == 1 && writes == 4,
            "existing non-default request is untouched");
        permit = false;
        value = 0;
        expect(run(true) == BootResult::unavailable && !value && calls == 2 && writes == 4,
            "unverified request does nothing");
        permit = true;
        setter_ok = false;
        expect(run(true) == BootResult::restore_failed && !value && calls == 2,
            "setter failure does not authorize the factory");
        setter_ok = true;
        reset_ok = false;
        expect(run(true) == BootResult::restore_failed && calls == 3,
            "restore failure blocks installation");
    }
    DrawEvidence proof{};
    const uint8_t spill[]{0x49,0x89,0xcc};
    const uint8_t client[]{0x4c,0x8b,0x69,0x48,0x49,0x8b,0x45,0,0x4c,0x89,0xe9,0xff,0x50,0x30};
    std::memcpy(proof.entry.data() + 27, spill, sizeof(spill));
    std::memcpy(proof.entry.data() + 48, client, sizeof(client));
    proof.dispatch = {0x49,0x8b,0x45,0,0x48,0x8d,0x9c,0x24,0xe0,0,0,0,0x4c,0x89,0xe9,0x4c,
                      0x89,0xe2,0x49,0x89,0xd8,0xff,0x50,0x20,0x48,0x89,0xd9,0x31,0xd2,0xe8};
    expect(owns_direct_draw(DrawLayout::direct, 0x1d36, 0x1879, proof), "reviewed standalone Draw");
    expect(!owns_direct_draw(DrawLayout::context, 0x1d36, 0x1879, proof) &&
        !owns_direct_draw(DrawLayout::frame_context, 0x1d36, 0x1879, proof) &&
        !owns_direct_draw(DrawLayout::direct, 0x1d36, 0x9af, proof) &&
        !owns_direct_draw(DrawLayout::direct, 0x1d35, 0x1879, proof), "no context, screenshot or different outer frame");
    proof.dispatch[23] = 0x28;
    expect(!owns_direct_draw(DrawLayout::direct, 0x1d36, 0x1879, proof), "different client slot rejected");
    expect(sdk::ue6::never_replay_viewstate_postinit(6) && !sdk::ue6::never_replay_viewstate_postinit(5),
        "UE6 histories use original engine view setup, never PostInitProperties replay; UE5 policy is unchanged");
    const sdk::ue6::ConsoleSetContext context{0x09000000};
    for (const size_t words : {1, 2, 3}) {
        const size_t used = 4 + 2 * words * 4;
        const auto* bytes = reinterpret_cast<const uint8_t*>(&context);
        expect(used <= sizeof(context) && context.flags == 0x09000000,
            "resolved context has room for Tag and AnchorTag at all reviewed name widths");
        for (size_t i = 4; i < used; ++i) { expect(bytes[i] == 0, "both name tags remain NAME_None"); }
    }
    expect(sdk::ue6::family_prefix(8, 0x30, 0x48) && sdk::ue6::family_prefix(8, 0x30, 0x60) &&
        sdk::ue6::family_prefix(8, 0x30, 0x68), "old and new independently validated family prefixes");
    expect(!sdk::ue6::family_prefix(8, 0x30, 0x40) && !sdk::ue6::family_prefix(0, 0x30, 0x60),
        "request array and legacy view offset cannot become the scene");
    expect(sdk::ue6::extension_mapping(true, 20, 4, 6, 0xb8) &&
        sdk::ue6::extension_mapping(true, 22, 4, 8, 0xd0), "both source callback topologies need live frame proof");
    expect(!sdk::ue6::extension_mapping(true, 22, 4, 6, 0xd0) &&
        !sdk::ue6::extension_mapping(true, 21, 4, 8, 0xd0) &&
        !sdk::ue6::extension_mapping(false, 22, 4, 8, 0xd0) &&
        !sdk::ue6::extension_mapping(true, 22, 4, 8, 0x100), "mixed, UE5.9 and out-of-prefix mappings rejected");
    for (const auto offset : sdk::ue6::december_frame_offsets) {
        expect(sdk::ue6::extension_mapping(true, 25, 4, 8, offset) &&
            !sdk::ue6::extension_mapping(true, 25, 4, 11, offset) &&
            !sdk::ue6::extension_mapping(true, 22, 4, 8, offset),
            "December adds slots after the render-family callback and does not widen prior profiles");
    }
    expect(!sdk::ue6::extension_mapping(true, 25, 4, 8, 0xd0) &&
        !sdk::ue6::extension_mapping(true, 25, 4, 8, 0x1ac),
        "old and unreviewed frame offsets cannot qualify the December topology");

    uevr::ue60::SlateInputPrefix input{};
    input.renderer = input.window_element_list = input.window = input.viewport_info = reinterpret_cast<void*>(0x10000);
    input.hdr.maximum_nits = input.hdr.full_frame_nits = 100;
    input.hdr.paper_white_nits = 203;
    input.scene_rect.max = {1920,1080}; input.ui_scale = 1;
    input.screenshot.colors = reinterpret_cast<void*>(UINTPTR_MAX);
    std::array<uint8_t, sizeof(input)> bytes{};
    std::memcpy(bytes.data(), &input, sizeof(input));
    const auto saved = bytes;
    auto decoded = uevr::ue60::decode_sdr_input(bytes, input.renderer);
    expect(decoded && decoded->layout == uevr::ue60::InputLayout::november && decoded->prefix.scene_rect.max.x == 1920 &&
        decoded->has_screenshot && bytes == saved, "screenshot-aware decoding never touches screenshot pointers or engine storage");
    if (!decoded) { return; }
    const uevr::ue60::IntRect old_rect{{0,0},{800,600}};
    const float scale = 1;
    std::memcpy(bytes.data() + offsetof(uevr::ue60::SlateInputPrefixOctober, scene_rect), &old_rect, sizeof(old_rect));
    std::memcpy(bytes.data() + offsetof(uevr::ue60::SlateInputPrefixOctober, ui_scale), &scale, sizeof(scale));
    expect(!uevr::ue60::decode_sdr_input(bytes, input.renderer), "ambiguous same-version Slate inputs fail closed");
    bytes = {};
    auto october = decoded->prefix;
    std::memcpy(bytes.data(), &october, sizeof(october));
    decoded = uevr::ue60::decode_sdr_input(bytes, input.renderer);
    expect(decoded && decoded->layout == uevr::ue60::InputLayout::october,
        "November refresh preserves the uniquely validated October input");
    expect(!uevr::ue60::decode_sdr_input(std::span{bytes}.first(0x100), input.renderer), "truncated Slate header rejected");

    constexpr uintptr_t base = 0x10000;
    std::array<uint8_t, 0x1000> memory{};
    const auto put = [&]<class T>(uintptr_t address, const T& value) { std::memcpy(memory.data() + address - base, &value, sizeof(value)); };
    const auto read = [&](uintptr_t address, void* out, size_t size) {
        if (address < base || address - base > memory.size() || size > memory.size() - (address - base)) { return false; }
        std::memcpy(out, memory.data() + address - base, size); return true;
    };
    const auto polymorphic = [](uintptr_t address) { return address == base || address == base + 0x300 ||
        address == base + 0x400 || address == base + 0x500; };
    put(base + 8, base + 0x200); put(base + 16, int32_t{1}); put(base + 20, int32_t{1});
    put(base + 0x30, base + 0x400); put(base + 0x60, base + 0x500); put(base + 0xd0, uint32_t{45});
    put(base + 0x200, base + 0x300); put(base + 0x308, base);
    expect(uevr::ue60::valid_family(base, 0xd0, read, polymorphic), "new family identity and exact view backlinks validate");
    put(base + 0x308, base + 8);
    expect(!uevr::ue60::valid_family(base, 0xd0, read, polymorphic), "a different family backlink rejects an RDG or auxiliary candidate");
    put(base + 0x308, base); put(base + 0x48, base + 0x500);
    expect(!uevr::ue60::valid_family(base, 0xd0, read, polymorphic), "ambiguous scene owners cannot qualify a callback");
    put(base + 0x48, uintptr_t{});
    expect(!uevr::ue60::valid_family(UINTPTR_MAX - 16, 0xd0, read, polymorphic), "family read cannot wrap");
    int reads{};
    const auto changing = [&](uintptr_t address, void* out, size_t size) {
        if (!read(address, out, size)) { return false; }
        if (address == base + 0xd0 && ++reads == 2) { static_cast<uint8_t*>(out)[0] ^= 1; }
        return true;
    };
    expect(!uevr::ue60::valid_family(base, 0xd0, changing, polymorphic), "racing frame snapshots are discarded");
    put(base + 0x1a8, uint32_t{81});
    put(base + 0x1b0, uint32_t{81});
    using sdk::ue6::ExtensionLayout;
    const auto dec = uevr::ue60::read_family(base, 0x1a8, ExtensionLayout::december, read, polymorphic);
    expect(dec && dec->frame == 81 && dec->target == base + 0x400 && dec->scene == base + 0x500 &&
        !uevr::ue60::read_family(base, 0x1b0, ExtensionLayout::december, read, polymorphic),
        "moved frame field must agree with the family name width implied by the observed scene");

    const auto verify_progress = [](bool ambiguous, bool separate_targets, bool advancing) {
        uevr::ue60::DecemberFrameProof proof;
        std::optional<uint32_t> verified;
        for (uint32_t i = 0; i < 8; ++i) {
            for (const bool begin : {true, false}) {
                verified = proof.observe(begin, [&](uint32_t offset) -> std::optional<uevr::ue60::FamilyEvidence> {
                    if (offset != 0x1a8 && !(ambiguous && offset == 0x2a8)) { return {}; }
                    return uevr::ue60::FamilyEvidence{30u + (advancing ? i : 0u),
                        begin || !separate_targets ? uintptr_t{0x10000} : uintptr_t{0x20000}, uintptr_t{0x30000}};
                });
            }
        }
        return verified;
    };
    expect(verify_progress(false, false, true) == 0x1a8 && !verify_progress(true, false, true) &&
        !verify_progress(false, true, true) && !verify_progress(false, false, false),
        "December requires one progressing frame field belonging to the same scene and target on both threads");

    constexpr auto stack_low = base + 0x800;
    constexpr auto stack_high = base + 0x1000;
    constexpr auto viewport = base + 0x400;
    constexpr auto canvas = base + 0x900;
    constexpr auto wrapped = base + 0xa00;
    const auto is_viewport = [=](uintptr_t p) { return p == viewport; };
    put(wrapped, sdk::ue6::DrawArguments{viewport, canvas});
    const auto old_draw = sdk::ue6::decode_draw(viewport, canvas, stack_low, stack_high, read, is_viewport);
    const auto new_draw = sdk::ue6::decode_draw(wrapped, UINTPTR_MAX, stack_low, stack_high, read, is_viewport);
    expect(old_draw && new_draw && old_draw->viewport == new_draw->viewport && old_draw->canvas == new_draw->canvas,
        "UE6 DrawContext normalizes viewport and canvas without requiring R8 or changing the original call");
    put(wrapped, sdk::ue6::DrawArguments{viewport, wrapped + 8});
    expect(!sdk::ue6::decode_draw(wrapped, canvas, stack_low, stack_high, read, is_viewport) &&
        !sdk::ue6::decode_draw(wrapped, canvas, stack_low, wrapped + 8, read, is_viewport) &&
        !sdk::ue6::decode_draw(viewport, base + 0x500, stack_low, stack_high, read, is_viewport),
        "overlapping, truncated and out-of-stack Draw inputs are not passed to viewport hooks");
    constexpr auto frame = base + 0xc00;
    put(wrapped, sdk::ue6::FrameDrawArguments{frame, {viewport, canvas}});
    const auto late = sdk::ue6::decode_draw(wrapped, UINTPTR_MAX, stack_low, stack_high, read, is_viewport);
    expect(late && late->layout == sdk::ue6::DrawLayout::frame_context &&
        late->viewport == viewport && late->canvas == canvas, "frame-bearing DrawContext preserves the caller's frame");
    expect(!sdk::ue6::decode_draw(wrapped, canvas, stack_low, wrapped + 16, read, is_viewport),
        "frame context needs a readable third field");
    for (const uintptr_t invalid : std::array<uintptr_t, 5>{0, wrapped, canvas, viewport, UINTPTR_MAX - 7}) {
        put(wrapped, sdk::ue6::FrameDrawArguments{invalid, {viewport, canvas}});
        expect(!sdk::ue6::decode_draw(wrapped, canvas, stack_low, stack_high, read, is_viewport),
            "absent, aliased or unreadable frame rejected");
    }
    put(wrapped, sdk::ue6::FrameDrawArguments{frame, {viewport, wrapped + 16}});
    expect(!sdk::ue6::decode_draw(wrapped, canvas, stack_low, stack_high, read, is_viewport),
        "canvas cannot overlap the frame context");
}
} // namespace ue6_november_tests
