#pragma once

#include <vector>
#include "mods/vr/TrollheimRenderTarget.hpp"

template<class Expect> void test_trollheim_render_target(const Expect& expect) {
    namespace t = uevr::trollheim;
    constexpr auto exe = L"D:\\Steam\\TrollheimGnomes-Win64-Test.exe";
    expect(t::demo_image(exe, 0x50007, 0x40000, t::image_size, t::image_stamp), "Trollheim exact Test build is eligible");
    expect(!t::demo_image(exe, 0x50007, 0x40001, t::image_size, t::image_stamp) &&
        !t::demo_image(exe, 0x50007, 0x40000, t::image_size, t::image_stamp + 1) &&
        !t::demo_image(L"TrollheimGnomes-Win64-Shipping.exe", 0x50007, 0x40000, t::image_size, t::image_stamp),
        "another UE5.7.4 image cannot select the demo contract");

    struct Segment { uintptr_t base; std::vector<uint8_t> bytes; };
    struct Fixture {
        std::vector<Segment> segments;
        uintptr_t non_executable{};
        const Segment* find(uintptr_t address, size_t size) const {
            for (const auto& segment : segments) {
                if (address >= segment.base && address - segment.base <= segment.bytes.size() &&
                    size <= segment.bytes.size() - (address - segment.base)) { return &segment; }
            }
            return nullptr;
        }
    } fixture;
    const sdk::discovery::Memory memory{&fixture,
        [](void* context, uintptr_t address, void* out, size_t size) {
            const auto* segment = static_cast<Fixture*>(context)->find(address, size);
            if (!segment) { return false; }
            std::memcpy(out, segment->bytes.data() + address - segment->base, size);
            return true;
        }, [](void* context, uintptr_t address, size_t size) {
            const auto* fixture = static_cast<Fixture*>(context);
            return address != fixture->non_executable && fixture->find(address, size);
        }};
    const auto add = [&](uintptr_t address, std::span<const uint8_t> bytes) {
        fixture.segments.push_back({address, {bytes.begin(), bytes.end()}});
    };
    constexpr uevr::subnautica2_beta::ShippingCodeImage image{0x180000000, t::image_size};
    constexpr auto call = image.base + t::finalize_call_rva, target = image.base + t::finalize_rva;
    add(call - t::finalize_setup.size(), t::finalize_setup);
    add(call, std::to_array<uint8_t>({0xe8,0x12,0x8a,0xb2,0xfe}));
    add(target + 0x2d, t::finalize_out_arg);
    add(target + 0x2c0, t::finalize_store);
    add(call + 0x60, t::scene_transfer);
    add(call + 0x13d, t::viewport_owner);

    const auto output = [&] { return t::scene_output(image, memory, call, target); };
    const auto proven = output();
    expect(proven && proven->address(0x100000, 0x100100) == 0x100078,
        "Finalize result comes from the proven stack cell, not RAX or the initializer");
    for (auto& segment : fixture.segments) {
        segment.bytes.back() ^= 1;
        expect(!output(), "changed result ABI, call target or owner transfer rejects scene adoption");
        segment.bytes.back() ^= 1;
    }
    fixture.non_executable = target + 0x2d;
    expect(!output(), "Finalize witnesses must be executable");
    fixture.non_executable = 0;
    expect(!t::scene_output(image, memory, call + 1, target) && !t::scene_output(image, memory, call, target + 1),
        "a different Finalize invocation cannot adopt the scene");
    add(image.base + 0x3fff347, std::to_array<uint8_t>({
        0x48,0x8b,0x06, 0x48,0x8b,0xce, 0xff,0x50,0x18, 0x48,0x8b,0x78,0x10}));
    expect(t::slate_texture_member(image, memory), "DrawWindow reads the shader resource at +0x10");
    fixture.segments.back().bytes.back() = 8;
    expect(!t::slate_texture_member(image, memory), "do not redirect a different Slate field");
}
