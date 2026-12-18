#pragma once

#include <../../directxtk12-src/Inc/SpriteBatch.h>
#include <DirectXColors.h>
#include "OpenVRResourcePolicy.hpp"

namespace uevr::openvr_resources {

// The caller retains the SRV, input, output and sprite batch through its
// command-list fence. Both textures are in the engine shader-read state.
inline bool record_slate_conversion(DirectX::DX12::SpriteBatch* batch, ID3D12GraphicsCommandList* list,
    ID3D12Resource* source, ID3D12DescriptorHeap* source_heap, D3D12_GPU_DESCRIPTOR_HANDLE srv,
    ID3D12Resource* destination, D3D12_CPU_DESCRIPTOR_HANDLE rtv) {
    if (!batch || !list || !source || !destination || source == destination || !source_heap || !srv.ptr || !rtv.ptr) {
        return false;
    }
    const auto src = source->GetDesc(), dst = destination->GetDesc();
    const auto heap = source_heap->GetDesc();
    if (slate_route(src, dst, true, true) != SlateRoute::convert ||
        dst.Format != DXGI_FORMAT_B8G8R8A8_UNORM ||
        !(dst.Flags & D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET) ||
        heap.Type != D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV || !heap.NumDescriptors ||
        !(heap.Flags & D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE)) { return false; }

    constexpr auto read = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
    D3D12_RESOURCE_BARRIER barrier{};
    barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    barrier.Transition = {destination, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, read, D3D12_RESOURCE_STATE_RENDER_TARGET};
    list->ResourceBarrier(1, &barrier);
    constexpr float transparent[]{0, 0, 0, 0};
    list->ClearRenderTargetView(rtv, transparent, 0, nullptr);
    list->OMSetRenderTargets(1, &rtv, FALSE, nullptr);
    const D3D12_VIEWPORT viewport{0, 0, static_cast<float>(dst.Width), static_cast<float>(dst.Height), 0, 1};
    const D3D12_RECT rect{0, 0, static_cast<LONG>(dst.Width), static_cast<LONG>(dst.Height)};
    batch->SetViewport(viewport);
    list->RSSetViewports(1, &viewport);
    list->RSSetScissorRects(1, &rect);
    batch->Begin(list, DirectX::DX12::SpriteSortMode::SpriteSortMode_Immediate);
    list->SetDescriptorHeaps(1, &source_heap);
    batch->Draw(srv, DirectX::XMUINT2{static_cast<uint32_t>(src.Width), src.Height}, rect, DirectX::Colors::White);
    batch->End();
    barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_RENDER_TARGET;
    barrier.Transition.StateAfter = read;
    list->ResourceBarrier(1, &barrier);
    return true;
}

} // namespace uevr::openvr_resources
