#pragma once

#include <cmath>
#include <cstdint>
#include <optional>

#include <d3d12.h>

namespace uevr::swgr::openvr_ui {

struct Scope {
    bool verified_game{}, openvr{}, native{}, flat_screen{}, split_screen{}, emulated{};

    constexpr bool enabled() const noexcept {
        return verified_game && openvr && native && !flat_screen && !split_screen && !emulated;
    }
};

struct Extent {
    uint32_t width{}, height{};
    constexpr bool operator==(const Extent&) const = default;
};

inline constexpr auto overlay_format = DXGI_FORMAT_B8G8R8A8_UNORM;

constexpr std::optional<Extent> extent(const D3D12_RESOURCE_DESC& d) noexcept {
    if (d.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D ||
        d.Width == 0 || d.Height == 0 ||
        d.Width > D3D12_REQ_TEXTURE2D_U_OR_V_DIMENSION || d.Height > D3D12_REQ_TEXTURE2D_U_OR_V_DIMENSION ||
        d.DepthOrArraySize != 1 || d.MipLevels != 1 || d.Layout != D3D12_TEXTURE_LAYOUT_UNKNOWN ||
        d.SampleDesc.Count != 1 || d.SampleDesc.Quality != 0 ||
        (d.Flags & (D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL | D3D12_RESOURCE_FLAG_DENY_SHADER_RESOURCE)) != 0 ||
        (d.Format != overlay_format && d.Format != DXGI_FORMAT_B8G8R8A8_TYPELESS &&
            d.Format != DXGI_FORMAT_B8G8R8A8_UNORM_SRGB)) {
        return {};
    }
    return Extent{static_cast<uint32_t>(d.Width), d.Height};
}

struct Source {
    uintptr_t texture{}, device{};
    uint64_t generation{};
    Extent size{};

    constexpr bool operator==(const Source&) const = default;
    constexpr bool valid() const noexcept { return texture && device && generation && size.width && size.height; }
};

constexpr bool can_copy(const Source& source, uintptr_t destination, uintptr_t device,
    const D3D12_RESOURCE_DESC& desc) noexcept {
    return source.valid() && destination && destination != source.texture && device == source.device &&
        desc.Format == overlay_format && extent(desc) == source.size;
}

constexpr bool can_present(const Source& copied, const Source& current) noexcept {
    return copied.valid() && copied == current;
}

constexpr bool completed(uint64_t observed, uint64_t required) noexcept {
    return required != 0 && observed != UINT64_MAX && observed >= required;
}

inline std::optional<float> overlay_width(Extent size, float height_meters) noexcept {
    if (!size.width || !size.height || !std::isfinite(height_meters) || height_meters <= 0.f) { return {}; }
    const auto width = height_meters * (static_cast<float>(size.width) / static_cast<float>(size.height));
    return std::isfinite(width) && width > 0.f ? std::optional{width} : std::nullopt;
}

}
