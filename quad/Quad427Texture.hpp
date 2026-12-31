#pragma once
#include <array>
#include <cstddef>
#include <cstdint>
#include <d3d12.h>

namespace uevr::quadview::shipping427 {
// FD3D12Texture2D::GetNativeResource, direct (non-presentable) texture.
// Check the live vtable, not a title-dependent function address.
inline constexpr std::array<uint8_t,36> texture_getter{
    0x40,0x53,0x48,0x83,0xec,0x20,0x48,0x8b,0x81,0xc0,0,0,0,0x33,0xdb,
    0x48,0x85,0xc0,0x74,0x09,0x48,0x8b,0x58,0x20,0x48,0x85,0xdb,0x75,0x53,
    0xf7,0x41,0x40,0,0,2,0};

// Both compilers branch to the direct return, bypassing the lazy resolve.
using GetterBody = std::array<uint8_t,121>;
constexpr bool direct_getter(const GetterBody& code) {
    constexpr std::array<uint8_t,9> epilogue{0x48,0x8b,0xc3,0x48,0x83,0xc4,0x20,0x5b,0xc3};
    if (code[28] != 0x52 && code[28] != 0x53) { return false; }
    for (size_t i=0; i<texture_getter.size(); ++i) {
        if (i != 28 && code[i] != texture_getter[i]) { return false; }
    }
    for (size_t i=0; i<epilogue.size(); ++i) {
        if (code[29+code[28]+i] != epilogue[i]) { return false; }
    }
    return true;
}

// Bounded copy from FD3D12Resource + 0x20. CResourceState stores the
// uniform-state bit in bit 31. Never guess a state from the DXGI backbuffer.
struct TrackedTarget {
    uintptr_t native;
    std::byte reserved[0x60];
    D3D12_RESOURCE_DESC desc;
    uint8_t planes, padding;
    uint16_t subresources;
    uint32_t reserved2, uniform_state;
    std::byte reserved3[0x1c];
    int32_t count, capacity;
    uint32_t initial, readable, writable;
    uint8_t flags;
    std::byte reserved4[3];
    uint32_t heap;

    bool matches(uintptr_t resource, const D3D12_RESOURCE_DESC& actual) const noexcept {
        constexpr auto srv = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
        return resource && native == resource && desc.Dimension == actual.Dimension &&
            desc.Width == actual.Width && desc.Height == actual.Height && desc.Format == actual.Format &&
            desc.DepthOrArraySize == 1 && desc.MipLevels == 1 && desc.SampleDesc.Count == 1 &&
            desc.SampleDesc.Quality == 0 && desc.Layout == actual.Layout && desc.Flags == actual.Flags &&
            planes == 1 && subresources == 1 && count == 1 && capacity == 4 &&
            uniform_state == (0x80000000u | D3D12_RESOURCE_STATE_RENDER_TARGET) &&
            readable == srv && writable == D3D12_RESOURCE_STATE_RENDER_TARGET &&
            (flags & 0xb) == 1 && heap == D3D12_HEAP_TYPE_DEFAULT;
    }
};
static_assert(offsetof(TrackedTarget, desc) == 0x88 - 0x20);
static_assert(offsetof(TrackedTarget, uniform_state) == 0xc8 - 0x20);
static_assert(offsetof(TrackedTarget, count) == 0xe8 - 0x20);
static_assert(offsetof(TrackedTarget, heap) == 0x100 - 0x20);
} // namespace uevr::quadview::shipping427
