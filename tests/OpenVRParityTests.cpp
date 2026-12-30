#ifndef NOMINMAX
#define NOMINMAX
#endif
#include "mods/vr/OpenVRSlateConversionD3D12.hpp"
#include "mods/vr/OpenVRPoseIdentity.hpp"
#include "mods/vr/UE59NativeD3D11.hpp"
#include "mods/vr/DuneFrameHandoff.hpp"
#include "mods/vr/Stalker2NativePolicy.hpp"

#include <../../directxtk12-src/Inc/GraphicsMemory.h>
#include <../../directxtk12-src/Inc/ResourceUploadBatch.h>
#include <../../directxtk12-src/Inc/RenderTargetState.h>
#include <d3d12sdklayers.h>
#include <dxgi1_4.h>
#include <wrl.h>
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <limits>
#include <stdexcept>
#include <vector>

using Microsoft::WRL::ComPtr;
namespace resources = uevr::openvr_resources;
namespace poses = uevr::openvr_pose;
static unsigned failures{};

static void expect(bool value, const char* message) {
    if (!value) { std::fprintf(stderr, "FAIL: %s\n", message); ++failures; }
}
static void require(HRESULT hr, const char* message) {
    if (FAILED(hr)) { throw std::runtime_error(message); }
}

static D3D12_RESOURCE_DESC image(uint32_t width, uint32_t height, DXGI_FORMAT format = DXGI_FORMAT_B8G8R8A8_UNORM) {
    return {D3D12_RESOURCE_DIMENSION_TEXTURE2D, 0, width, height, 1, 1, format, {1, 0},
        D3D12_TEXTURE_LAYOUT_UNKNOWN, D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET};
}

static void policy_tests() {
    using Route = resources::SlateRoute;
    const auto bgra = image(1920, 1080);
    const auto r10 = image(1920, 1080, DXGI_FORMAT_R10G10B10A2_UNORM);
    expect(resources::slate_route(bgra, bgra, false, false) == Route::direct, "ordinary compatible Slate remains a direct copy");
    expect(!resources::copy_bgra_image(r10, bgra) && resources::slate_route(r10, bgra, true, true) == Route::convert,
        "dedicated R10 Slate requires shader conversion, never a bitwise copy");
    expect(resources::slate_route(r10, bgra, false, true) == Route::blocked &&
        resources::slate_route(r10, bgra, true, false) == Route::blocked, "unproven UI ownership or view rejected");
    auto wrong = bgra; wrong.Width /= 2;
    expect(resources::slate_route(r10, wrong, true, true) == Route::blocked, "resize cannot clip a converted UI");
    auto unsafe = r10; unsafe.Flags |= D3D12_RESOURCE_FLAG_DENY_SHADER_RESOURCE;
    expect(resources::slate_route(unsafe, bgra, true, true) == Route::blocked, "deny-SRV source rejected");
    unsafe = r10; unsafe.Format = DXGI_FORMAT_R32_UINT;
    expect(resources::slate_route(unsafe, bgra, true, true) == Route::blocked, "unknown color encoding is not guessed");
    unsafe = r10; unsafe.SampleDesc.Count = 2;
    expect(resources::slate_route(unsafe, bgra, true, true) == Route::blocked, "multisampled source rejected");
    const auto packed = image(3840, 1080);
    expect(resources::eye_copy(packed, bgra, 0, 1920, 1080) &&
        resources::eye_copy(packed, bgra, 1920, 1920, 1080), "both packed eye regions fit");
    expect(!resources::eye_copy(bgra, bgra, 1920, 1920, 1080) &&
        !resources::eye_copy(packed, wrong, 0, 1920, 1080), "stale eye extents fail before recording");
    using Layout = resources::DuneLayout;
    expect(resources::dune_layout(packed, 1920, 1080, false, false) == Layout::packed &&
        resources::dune_layout(r10, 1920, 1080, true, true) == Layout::flat &&
        resources::dune_layout(r10, 1920, 1080, false, false) == Layout::unknown,
        "known flat Dune output is distinct from an undersized unknown Native target");
    expect(resources::dune_layout(image(3840, 1080, DXGI_FORMAT_R10G10B10A2_UNORM),
        1920, 1080, false, false) == Layout::packed, "10-bit packed scene keeps two separate views");

    poses::Tags<6> tags;
    tags.publish(21, true);
    tags.clone(21, 22);
    expect(tags.contains(21) && tags.contains(22), "full frame tokens follow the actual cloned pose");
    tags.publish(27, true);
    expect(!tags.contains(21) && tags.contains(27), "ring slot collision cannot authorize an older frame");
    tags.clone(21, 23);
    expect(!tags.contains(23), "invalid source cannot authorize a cloned frame");
    const auto epoch = tags.epoch;
    tags.reset();
    expect(tags.epoch != epoch && !tags.contains(22), "origin change retires old assignments");
    vr::HmdMatrix34_t pose{{{1,0,0,0}, {0,1,0,0}, {0,0,1,0}}};
    expect(poses::valid_matrix(pose), "rigid OpenVR pose accepted");
    pose.m[0][0] = -1;
    expect(!poses::valid_matrix(pose), "reflected or uninitialized pose rejected");
    pose.m[0][0] = 1; pose.m[2][3] = std::numeric_limits<float>::quiet_NaN();
    expect(!poses::valid_matrix(pose), "nonfinite pose rejected");
    uevr::dune_frame::PendingFrames<> pending;
    expect(pending.reserve({10, 20, 22, 4, {}, 123, 5}), "OpenVR Dune command retains runtime and origin identity");
    const auto command = pending.take(10);
    expect(command && command->openvr_runtime == 123 && command->openvr_pose_epoch == 5,
        "Dune callback cannot relabel a queued runtime generation");

    using namespace uevr::stalker2_native;
    PairIdentity identity{1, 2, 3, 4, 5, 6, 7, 8, 9, 21};
    PairValidity pair;
    pair.commit(identity, 100, true, false);
    expect(!pair.reusable(identity, 22, 102), "one accepted eye cannot authorize reuse");
    pair.commit(identity, 100, true, true);
    expect(pair.reusable(identity, 24, 200) && !pair.reusable(identity, 25, 200) &&
        !pair.reusable(identity, 24, 201), "both frame and time limits bound OpenVR pair reuse");
    auto changed = identity; ++changed.generation;
    expect(!pair.reusable(changed, 22, 101), "new capture generation cannot reuse an old pair");
    expect(!resources::use_exact_pair(true, false, 0, 7) &&
        resources::use_exact_pair(true, true, 0, 7), "startup uses the original path until an exact transaction exists");
    expect(resources::use_exact_pair(true, false, 7, 7) &&
        !resources::use_exact_pair(true, false, 7, 8) &&
        !resources::use_exact_pair(true, true, 0, 0) &&
        !resources::use_exact_pair(false, true, 7, 7),
        "an established epoch survives a temporary miss, but not a new epoch or disabled experiment");
}

static void dx11_pair_test() {
    namespace native = uevr::ue59_native::dx11;
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    require(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0,
        D3D11_SDK_VERSION, &device, nullptr, &context), "DX11 WARP");
    constexpr uint32_t width = 8, height = 4;
    constexpr uint32_t left_color = 0xff203040, wrong_color = 0xff1100ff, right_color = 0xff80a0c0;
    const auto texture = [&](uint32_t w, uint32_t first, uint32_t second) {
        D3D11_TEXTURE2D_DESC desc{};
        desc.Width = w; desc.Height = height; desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
        desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM; desc.Usage = D3D11_USAGE_DEFAULT;
        desc.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
        std::vector<uint32_t> pixels(w * height);
        for (uint32_t y = 0; y < height; ++y) {
            for (uint32_t x = 0; x < w; ++x) { pixels[y*w+x] = x < width ? first : second; }
        }
        D3D11_SUBRESOURCE_DATA data{pixels.data(), w*4, 0};
        ComPtr<ID3D11Texture2D> result;
        require(device->CreateTexture2D(&desc, &data, &result), "DX11 eye allocation");
        return result;
    };
    auto packed = texture(width*2, left_color, wrong_color);
    auto capture = texture(width, right_color, right_color);
    auto left = texture(width, wrong_color, wrong_color), right = texture(width, wrong_color, wrong_color);
    native::Binding binding{{1, 2, 3, 4, 5, 6, 0, 7, 8, 9}, packed, capture, left, right};
    expect(binding.matches_runtime(true, 7) && !binding.matches_runtime(false, 7) &&
        !binding.matches_runtime(true, 8), "DX11 OpenVR binding cannot be used as an OpenXR image");
    const auto check = [&](ID3D11Texture2D* source, uint32_t color) {
        D3D11_TEXTURE2D_DESC desc{};
        source->GetDesc(&desc); desc.Usage = D3D11_USAGE_STAGING; desc.BindFlags = 0;
        desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        ComPtr<ID3D11Texture2D> staging;
        require(device->CreateTexture2D(&desc, nullptr, &staging), "DX11 readback");
        context->CopyResource(staging.Get(), source);
        D3D11_MAPPED_SUBRESOURCE read{};
        require(context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &read), "DX11 readback map");
        bool ok = true;
        for (uint32_t y = 0; y < height; ++y) {
            const auto* row = reinterpret_cast<const uint32_t*>(static_cast<const uint8_t*>(read.pData) + y*read.RowPitch);
            for (uint32_t x = 0; x < width; ++x) { ok &= row[x] == color; }
        }
        context->Unmap(staging.Get(), 0);
        return ok;
    };
    expect(!native::copy_pair_to_eyes(context.Get(), binding, left.Get(), left.Get()) &&
        check(left.Get(), wrong_color) && check(right.Get(), wrong_color), "rejected eye leaves both outputs untouched");
    expect(native::copy_pair_to_eyes(context.Get(), binding, left.Get(), right.Get()) &&
        check(left.Get(), left_color) && check(right.Get(), right_color),
        "UE5.9 DX11 copies independent eyes, not the obsolete packed right half");
}

static void dx12_slate_test() {
    ComPtr<ID3D12Debug> debug;
    if (SUCCEEDED(D3D12GetDebugInterface(IID_PPV_ARGS(&debug)))) { debug->EnableDebugLayer(); }
    ComPtr<IDXGIFactory4> factory;
    ComPtr<IDXGIAdapter> warp;
    ComPtr<ID3D12Device> device;
    require(CreateDXGIFactory1(IID_PPV_ARGS(&factory)), "DXGI factory");
    require(factory->EnumWarpAdapter(IID_PPV_ARGS(&warp)), "WARP adapter");
    require(D3D12CreateDevice(warp.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&device)), "D3D12 WARP");
    ComPtr<ID3D12InfoQueue> messages;
    device.As(&messages);
    ComPtr<ID3D12CommandQueue> queue;
    const D3D12_COMMAND_QUEUE_DESC queue_desc{D3D12_COMMAND_LIST_TYPE_DIRECT};
    require(device->CreateCommandQueue(&queue_desc, IID_PPV_ARGS(&queue)), "command queue");
    DirectX::DX12::GraphicsMemory graphics{device.Get()};
    DirectX::ResourceUploadBatch init{device.Get()};
    init.Begin();
    DirectX::SpriteBatchPipelineStateDescription pipeline{DirectX::RenderTargetState{DXGI_FORMAT_B8G8R8A8_UNORM, DXGI_FORMAT_UNKNOWN}};
    DirectX::DX12::SpriteBatch batch{device.Get(), init, pipeline};
    init.End(queue.Get()).get();
    ComPtr<ID3D12CommandAllocator> allocator;
    ComPtr<ID3D12GraphicsCommandList> list;
    require(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&allocator)), "allocator");
    require(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator.Get(), nullptr, IID_PPV_ARGS(&list)), "command list");
    ComPtr<ID3D12Fence> fence;
    require(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence)), "fence");
    struct Event { HANDLE handle{CreateEventW(nullptr, FALSE, FALSE, nullptr)}; ~Event() { if (handle) { CloseHandle(handle); } } } event;
    if (!event.handle) { throw std::runtime_error("event"); }
    uint64_t serial{};
    constexpr auto shader_read = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
    const auto resource = [&](const D3D12_RESOURCE_DESC& desc, D3D12_HEAP_TYPE type, D3D12_RESOURCE_STATES state) {
        D3D12_HEAP_PROPERTIES heap{type, D3D12_CPU_PAGE_PROPERTY_UNKNOWN, D3D12_MEMORY_POOL_UNKNOWN, 1, 1};
        ComPtr<ID3D12Resource> texture;
        require(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc, state, nullptr,
            IID_PPV_ARGS(&texture)), "resource");
        return texture;
    };
    for (uint32_t width : {8u, 16u}) {
        constexpr uint32_t height = 4;
        const auto native = image(width, height, width == 8 ? DXGI_FORMAT_R10G10B10A2_UNORM : DXGI_FORMAT_R10G10B10A2_TYPELESS);
        const auto bgra = image(width, height);
        auto src = resource(native, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_COPY_DEST);
        auto dst = resource(bgra, D3D12_HEAP_TYPE_DEFAULT, shader_read);
        auto overlay = resource(bgra, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
        D3D12_PLACED_SUBRESOURCE_FOOTPRINT footprint{};
        uint64_t bytes{};
        device->GetCopyableFootprints(&native, 0, 1, 0, &footprint, nullptr, nullptr, &bytes);
        D3D12_RESOURCE_DESC buffer{D3D12_RESOURCE_DIMENSION_BUFFER, 0, bytes, 1, 1, 1,
            DXGI_FORMAT_UNKNOWN, {1, 0}, D3D12_TEXTURE_LAYOUT_ROW_MAJOR, D3D12_RESOURCE_FLAG_NONE};
        auto upload = resource(buffer, D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ);
        auto readback = resource(buffer, D3D12_HEAP_TYPE_READBACK, D3D12_RESOURCE_STATE_COPY_DEST);
        const auto color = [](uint32_t x, uint32_t y) {
            const uint32_t r = x % 4, g = y % 4, b = (x+y+1) % 4, a = (x+2*y) % 4;
            return std::pair{r*341 | (g*341 << 10) | (b*341 << 20) | (a << 30),
                b*85 | (g*85 << 8) | (r*85 << 16) | (a*85 << 24)};
        };
        void* mapped{};
        constexpr D3D12_RANGE no_read{0, 0};
        require(upload->Map(0, &no_read, &mapped), "upload map");
        for (uint32_t y = 0; y < height; ++y) {
            auto* row = reinterpret_cast<uint32_t*>(static_cast<uint8_t*>(mapped) + footprint.Offset + y*footprint.Footprint.RowPitch);
            for (uint32_t x = 0; x < width; ++x) { row[x] = color(x,y).first; }
        }
        upload->Unmap(0, nullptr);
        D3D12_TEXTURE_COPY_LOCATION from{}, to{};
        from.pResource = upload.Get(); from.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT; from.PlacedFootprint = footprint;
        to.pResource = src.Get(); to.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        list->CopyTextureRegion(&to, 0, 0, 0, &from, nullptr);
        const auto transition = [&](ID3D12Resource* r, D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after) {
            D3D12_RESOURCE_BARRIER barrier{};
            barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
            barrier.Transition = {r, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, before, after};
            list->ResourceBarrier(1, &barrier);
        };
        transition(src.Get(), D3D12_RESOURCE_STATE_COPY_DEST, shader_read);
        ComPtr<ID3D12DescriptorHeap> srv_heap, rtv_heap;
        D3D12_DESCRIPTOR_HEAP_DESC srv_desc{D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, 1, D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE, 0};
        D3D12_DESCRIPTOR_HEAP_DESC rtv_desc{D3D12_DESCRIPTOR_HEAP_TYPE_RTV, 1, D3D12_DESCRIPTOR_HEAP_FLAG_NONE, 0};
        require(device->CreateDescriptorHeap(&srv_desc, IID_PPV_ARGS(&srv_heap)), "SRV heap");
        require(device->CreateDescriptorHeap(&rtv_desc, IID_PPV_ARGS(&rtv_heap)), "RTV heap");
        D3D12_SHADER_RESOURCE_VIEW_DESC srv{};
        srv.Format = DXGI_FORMAT_R10G10B10A2_UNORM;
        srv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
        srv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        srv.Texture2D.MipLevels = 1;
        device->CreateShaderResourceView(src.Get(), &srv, srv_heap->GetCPUDescriptorHandleForHeapStart());
        const auto rtv = rtv_heap->GetCPUDescriptorHandleForHeapStart();
        device->CreateRenderTargetView(dst.Get(), nullptr, rtv);
        expect(!resources::record_slate_conversion(&batch, list.Get(), src.Get(), srv_heap.Get(),
            srv_heap->GetGPUDescriptorHandleForHeapStart(), src.Get(), rtv), "actual conversion rejects aliased destination");
        expect(resources::record_slate_conversion(&batch, list.Get(), src.Get(), srv_heap.Get(),
            srv_heap->GetGPUDescriptorHandleForHeapStart(), dst.Get(), rtv), "production shader conversion recorded");
        transition(dst.Get(), shader_read, D3D12_RESOURCE_STATE_COPY_SOURCE);
        transition(overlay.Get(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COPY_DEST);
        list->CopyResource(overlay.Get(), dst.Get());
        transition(dst.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE, shader_read);
        transition(overlay.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_COPY_SOURCE);
        device->GetCopyableFootprints(&bgra, 0, 1, 0, &footprint, nullptr, nullptr, nullptr);
        from.pResource = overlay.Get(); from.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX; from.SubresourceIndex = 0;
        to.pResource = readback.Get(); to.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT; to.PlacedFootprint = footprint;
        list->CopyTextureRegion(&to, 0, 0, 0, &from, nullptr);
        transition(overlay.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
        require(list->Close(), "close");
        ID3D12CommandList* lists[]{list.Get()};
        queue->ExecuteCommandLists(1, lists);
        graphics.Commit(queue.Get());
        require(queue->Signal(fence.Get(), ++serial), "signal");
        require(fence->SetEventOnCompletion(serial, event.handle), "event completion");
        if (WaitForSingleObject(event.handle, 5000) != WAIT_OBJECT_0) { throw std::runtime_error("GPU fence timeout"); }
        D3D12_RANGE range{0, static_cast<SIZE_T>(bytes)};
        require(readback->Map(0, &range, &mapped), "readback map");
        bool correct = true;
        for (uint32_t y = 0; y < height; ++y) {
            const auto* row = reinterpret_cast<const uint32_t*>(static_cast<const uint8_t*>(mapped) + footprint.Offset + y*footprint.Footprint.RowPitch);
            for (uint32_t x = 0; x < width; ++x) {
                const auto expected = color(x,y).second;
                for (unsigned shift = 0; shift < 32; shift += 8) {
                    correct &= std::abs(int((row[x] >> shift) & 255) - int((expected >> shift) & 255)) <= 1;
                }
            }
        }
        readback->Unmap(0, &no_read);
        expect(correct, "R10 Slate shader preserves BGRA channel order and 2-bit alpha across resolution changes");
        require(allocator->Reset(), "reset allocator");
        require(list->Reset(allocator.Get(), nullptr), "reset list");
    }
    if (messages) {
        for (uint64_t i = 0; i < messages->GetNumStoredMessages(); ++i) {
            SIZE_T bytes{};
            messages->GetMessage(i, nullptr, &bytes);
            std::vector<uint8_t> data(bytes);
            auto* message = reinterpret_cast<D3D12_MESSAGE*>(data.data());
            if (SUCCEEDED(messages->GetMessage(i, message, &bytes))) {
                expect(message->Severity != D3D12_MESSAGE_SEVERITY_ERROR &&
                    message->Severity != D3D12_MESSAGE_SEVERITY_CORRUPTION, message->pDescription);
            }
        }
    }
}

int main() try {
    policy_tests();
    dx11_pair_test();
    dx12_slate_test();
    if (!failures) { std::puts("OpenVR parity policy and WARP tests passed"); }
    return failures ? 1 : 0;
} catch (const std::exception& error) {
    std::fprintf(stderr, "%s\n", error.what());
    return 1;
}
