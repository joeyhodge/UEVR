#pragma once

#include <d3d12.h>
#include <cstdint>

namespace uevr::openvr_resources {

constexpr bool bgra8(DXGI_FORMAT format) noexcept {
    return format == DXGI_FORMAT_B8G8R8A8_UNORM ||
        format == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB ||
        format == DXGI_FORMAT_B8G8R8A8_TYPELESS;
}

constexpr bool convertible_slate_color(DXGI_FORMAT format) noexcept {
    switch (format) {
    case DXGI_FORMAT_R10G10B10A2_UNORM:
    case DXGI_FORMAT_R10G10B10A2_TYPELESS:
    case DXGI_FORMAT_R8G8B8A8_UNORM:
    case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
    case DXGI_FORMAT_R8G8B8A8_TYPELESS:
    case DXGI_FORMAT_R16G16B16A16_UNORM:
    case DXGI_FORMAT_R16G16B16A16_FLOAT:
    case DXGI_FORMAT_R16G16B16A16_TYPELESS:
        return true;
    default:
        return false;
    }
}

constexpr bool single_color_image(const D3D12_RESOURCE_DESC& desc) noexcept {
    return desc.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE2D &&
        desc.Width != 0 && desc.Width <= 16384 && desc.Height != 0 && desc.Height <= 16384 &&
        desc.DepthOrArraySize == 1 && desc.MipLevels == 1 &&
        desc.SampleDesc.Count == 1 && desc.SampleDesc.Quality == 0 &&
        !(desc.Flags & D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL);
}

constexpr bool same_extent(const D3D12_RESOURCE_DESC& a, const D3D12_RESOURCE_DESC& b) noexcept {
    return a.Width == b.Width && a.Height == b.Height;
}

constexpr bool copy_bgra_image(const D3D12_RESOURCE_DESC& source, const D3D12_RESOURCE_DESC& dest) noexcept {
    return single_color_image(source) && single_color_image(dest) && same_extent(source, dest) &&
        bgra8(source.Format) && bgra8(dest.Format);
}

enum class SlateRoute { blocked, direct, convert };

constexpr SlateRoute slate_route(const D3D12_RESOURCE_DESC& source, const D3D12_RESOURCE_DESC& dest,
    bool separate_dedicated_ui, bool concrete_color_view) noexcept {
    if (copy_bgra_image(source, dest)) { return SlateRoute::direct; }
    if (!single_color_image(source) || !single_color_image(dest) || !same_extent(source, dest) ||
        !bgra8(dest.Format) || !separate_dedicated_ui || !concrete_color_view ||
        !convertible_slate_color(source.Format) ||
        (source.Flags & D3D12_RESOURCE_FLAG_DENY_SHADER_RESOURCE) ||
        !(source.Flags & D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET)) { return SlateRoute::blocked; }
    return SlateRoute::convert;
}

constexpr bool eye_copy(const D3D12_RESOURCE_DESC& source, const D3D12_RESOURCE_DESC& dest,
    uint32_t x, uint32_t width, uint32_t height) noexcept {
    return single_color_image(source) && single_color_image(dest) && bgra8(source.Format) && bgra8(dest.Format) &&
        width != 0 && height != 0 && uint64_t{x} + width <= source.Width && height <= source.Height &&
        width == dest.Width && height == dest.Height;
}

enum class DuneLayout { unknown, packed, flat };
constexpr DuneLayout dune_layout(const D3D12_RESOURCE_DESC& source, uint32_t eye_width, uint32_t eye_height,
    bool flat_proven, bool sequential) noexcept {
    if (!eye_width || !eye_height || !single_color_image(source) ||
        (!bgra8(source.Format) && !convertible_slate_color(source.Format))) { return DuneLayout::unknown; }
    if (flat_proven) { return DuneLayout::flat; }
    if (source.Width == 2ull * eye_width && source.Height == eye_height) { return DuneLayout::packed; }
    if (sequential && source.Width == eye_width && source.Height == eye_height) { return DuneLayout::flat; }
    return DuneLayout::unknown;
}

constexpr bool use_exact_pair(bool requested, bool current_transaction, uint64_t accepted_epoch,
    uint64_t current_epoch) noexcept {
    return requested && current_epoch != 0 && (current_transaction || accepted_epoch == current_epoch);
}

} // namespace uevr::openvr_resources
