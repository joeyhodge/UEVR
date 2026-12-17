#pragma once

#pragma push_macro("NOMINMAX")
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include "mods/vr/GalacticRacerOpenVRUI.hpp"
#pragma pop_macro("NOMINMAX")

void test_swgr_openvr_ui() {
    namespace ui = uevr::swgr::openvr_ui;

    constexpr ui::Scope supported{true, true, true, false, false, false};
    static_assert(supported.enabled());
    static_assert(!ui::Scope{true, false, true}.enabled()); // OpenXR
    static_assert(!ui::Scope{false, true, true}.enabled()); // Another title or RHI
    static_assert(!ui::Scope{true, true, false}.enabled()); // Sequential
    static_assert(!ui::Scope{true, true, true, true}.enabled()); // Manual 2D
    static_assert(!ui::Scope{true, true, true, false, true}.enabled()); // Split-screen
    static_assert(!ui::Scope{true, true, true, false, false, true}.enabled()); // Emulation

    D3D12_RESOURCE_DESC desc{};
    desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    desc.Width = 1920;
    desc.Height = 1080;
    desc.DepthOrArraySize = 1;
    desc.MipLevels = 1;
    desc.SampleDesc = {1, 0};
    desc.Format = DXGI_FORMAT_B8G8R8A8_TYPELESS;
    const ui::Extent initial{1920, 1080};
    expect(ui::extent(desc) == initial, "SWGR OpenVR uses the retained Slate canvas, not the packed scene extent");
    desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM_SRGB;
    expect(ui::extent(desc) == initial, "SWGR OpenVR copies the known sRGB BGRA bytes without transforming alpha");

    const auto rejects = [&](auto modify) {
        auto changed = desc;
        modify(changed);
        return !ui::extent(changed);
    };
    for (const auto fmt : {DXGI_FORMAT_UNKNOWN, DXGI_FORMAT_R8G8B8A8_UNORM, DXGI_FORMAT_R10G10B10A2_UNORM,
        DXGI_FORMAT_R16G16B16A16_FLOAT, DXGI_FORMAT_D32_FLOAT}) {
        expect(rejects([&](auto& d) { d.Format = fmt; }), "SWGR OpenVR refuses sources that require an unproven conversion");
    }
    expect(rejects([](auto& d) { d.Width = 0; }) &&
        rejects([](auto& d) { d.Height = D3D12_REQ_TEXTURE2D_U_OR_V_DIMENSION + 1; }) &&
        rejects([](auto& d) { d.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE3D; }) &&
        rejects([](auto& d) { d.DepthOrArraySize = 2; }) && rejects([](auto& d) { d.MipLevels = 2; }) &&
        rejects([](auto& d) { d.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR; }) &&
        rejects([](auto& d) { d.SampleDesc.Count = 2; }) && rejects([](auto& d) { d.SampleDesc.Quality = 1; }) &&
        rejects([](auto& d) { d.Flags = D3D12_RESOURCE_FLAG_DENY_SHADER_RESOURCE; }),
        "SWGR OpenVR rejects invalid canvas and subresource descriptions");

    const ui::Source copied{0x1000, 0x3000, 7, initial};
    expect(!ui::can_copy(copied, 0x2000, 0x3000, desc), "SWGR OpenVR destination uses an explicit typed BGRA format");
    desc.Format = ui::overlay_format;
    expect(ui::can_copy(copied, 0x2000, 0x3000, desc), "SWGR OpenVR copies only into a matching owned overlay");
    expect(!ui::can_copy(copied, 0x1000, 0x3000, desc) && !ui::can_copy(copied, 0x2000, 0x4000, desc),
        "SWGR OpenVR rejects aliasing and wrong-device destinations");

    const ui::Source resized{0x4000, 0x3000, 8, {2560, 1440}};
    expect(!ui::can_copy(resized, 0x2000, 0x3000, desc), "SWGR OpenVR resize blocks a mismatched full copy");
    desc.Width = 2560;
    desc.Height = 1440;
    expect(ui::can_copy(resized, 0x2000, 0x3000, desc), "SWGR OpenVR resumes with a matching resized overlay");

    expect(ui::can_present(copied, copied), "SWGR OpenVR may retain a valid image for the current generation");
    expect(!ui::can_present(copied, {}) && !ui::can_present(copied, resized) &&
        !ui::can_present(copied, {0x1000, 0x3000, 8, initial}) &&
        !ui::can_present(copied, {0x2000, 0x3000, 7, initial}) &&
        !ui::can_present(copied, {0x1000, 0x4000, 7, initial}),
        "SWGR OpenVR never presents across stale identity, including same-size recreation or device change");
    expect(!ui::completed(0, 1) && !ui::completed(UINT64_MAX, 1) && !ui::completed(1, 0) &&
        ui::completed(1, 1), "SWGR OpenVR retains queued resources until a real completion, not a lost-device sentinel");

    expect(ui::overlay_width({1920, 1080}, 2.f) == ui::overlay_width({2560, 1440}, 2.f) &&
        ui::overlay_width({1920, 1200}, 2.f) == 3.2f &&
        ui::overlay_width({3840, 1080}, 2.f).value_or(0.f) > 7.f,
        "SWGR OpenVR preserves overlay height and uses the real aspect, including wide layouts");
    expect(!ui::overlay_width({1920, 0}, 2.f) && !ui::overlay_width(initial, 0.f),
        "SWGR OpenVR rejects invalid overlay scales");
}
