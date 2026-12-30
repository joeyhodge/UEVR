#pragma once

#include <algorithm>
#include <cmath>
#include <d3d12.h>
#include <d3dcompiler.h>
#include <wrl/client.h>

namespace uevr::ue60::slate_alpha {
using Microsoft::WRL::ComPtr;

// The legacy PS interpolated the sampled alpha, then interpolated AGAIN
// with the blend factor. Preserve that transfer function without sampling
// a texture while it is bound for output.
constexpr float weight(float invert) noexcept {
    const float t = std::clamp(invert, 0.0f, 1.0f);
    return t * t;
}

inline bool prepare(ID3D12Device* device, ComPtr<ID3D12RootSignature>& root,
    ComPtr<ID3D12PipelineState>& pipeline) {
    if (!device) { return false; }
    struct Code { ComPtr<ID3DBlob> vs, ps; };
    static const Code code = [] {
        constexpr char shader[] = R"(
            cbuffer Alpha : register(b0) { float amount; };
            float4 VS(uint id : SV_VertexID) : SV_Position {
                return float4(id == 1 ? 3.0 : -1.0, id == 2 ? -3.0 : 1.0, 0, 1);
            }
            float4 PS() : SV_Target { return float4(0, 0, 0, amount); }
        )";
        Code compiled{};
        if (FAILED(D3DCompile(shader, sizeof(shader)-1, "UE6 Slate alpha", nullptr, nullptr,
                "VS", "vs_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &compiled.vs, nullptr)) ||
            FAILED(D3DCompile(shader, sizeof(shader)-1, "UE6 Slate alpha", nullptr, nullptr,
                "PS", "ps_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &compiled.ps, nullptr))) { return Code{}; }
        return compiled;
    }();
    if (!code.vs || !code.ps) { return false; }
    D3D12_ROOT_PARAMETER parameter{};
    parameter.ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    parameter.Constants = {0, 0, 1};
    parameter.ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
    D3D12_ROOT_SIGNATURE_DESC signature{};
    signature.NumParameters = 1;
    signature.pParameters = &parameter;
    ComPtr<ID3DBlob> bytes;
    ComPtr<ID3D12RootSignature> created;
    if (FAILED(D3D12SerializeRootSignature(&signature, D3D_ROOT_SIGNATURE_VERSION_1, &bytes, nullptr)) ||
        FAILED(device->CreateRootSignature(0, bytes->GetBufferPointer(), bytes->GetBufferSize(),
            IID_PPV_ARGS(&created)))) { return false; }

    D3D12_GRAPHICS_PIPELINE_STATE_DESC pso{};
    pso.pRootSignature = created.Get();
    pso.VS = {code.vs->GetBufferPointer(), code.vs->GetBufferSize()};
    pso.PS = {code.ps->GetBufferPointer(), code.ps->GetBufferSize()};
    pso.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
    pso.NumRenderTargets = 1;
    pso.RTVFormats[0] = DXGI_FORMAT_B8G8R8A8_UNORM;
    pso.SampleDesc.Count = 1;
    pso.SampleMask = UINT_MAX;
    pso.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
    pso.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
    pso.RasterizerState.DepthClipEnable = TRUE;
    auto& blend = pso.BlendState.RenderTarget[0];
    blend.BlendEnable = TRUE;
    blend.SrcBlend = D3D12_BLEND_ZERO;
    blend.DestBlend = D3D12_BLEND_ONE;
    blend.BlendOp = D3D12_BLEND_OP_ADD;
    blend.SrcBlendAlpha = D3D12_BLEND_INV_DEST_ALPHA;
    blend.DestBlendAlpha = D3D12_BLEND_INV_SRC_ALPHA;
    blend.BlendOpAlpha = D3D12_BLEND_OP_ADD;
    blend.LogicOp = D3D12_LOGIC_OP_NOOP;
    blend.RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALPHA;
    ComPtr<ID3D12PipelineState> result;
    if (FAILED(device->CreateGraphicsPipelineState(&pso, IID_PPV_ARGS(&result)))) { return false; }
    root = std::move(created);
    pipeline = std::move(result);
    return true;
}

inline bool record(ID3D12GraphicsCommandList* list, ID3D12RootSignature* root, ID3D12PipelineState* pipeline,
    ID3D12Resource* texture, D3D12_CPU_DESCRIPTOR_HANDLE rtv, D3D12_RESOURCE_STATES state, float invert) {
    if (!list || !root || !pipeline || !texture || !rtv.ptr || !std::isfinite(invert) || invert <= 0) { return false; }
    const auto desc = texture->GetDesc();
    if (desc.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D || !desc.Width || !desc.Height ||
        desc.DepthOrArraySize != 1 || desc.MipLevels != 1 || desc.SampleDesc.Count != 1 ||
        !(desc.Flags & D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET) ||
        (desc.Format != DXGI_FORMAT_B8G8R8A8_TYPELESS && desc.Format != DXGI_FORMAT_B8G8R8A8_UNORM)) { return false; }
    D3D12_RESOURCE_BARRIER barrier{};
    barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    barrier.Transition = {texture, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, state, D3D12_RESOURCE_STATE_RENDER_TARGET};
    if (state != D3D12_RESOURCE_STATE_RENDER_TARGET) { list->ResourceBarrier(1, &barrier); }
    const D3D12_VIEWPORT view{0, 0, static_cast<float>(desc.Width), static_cast<float>(desc.Height), 0, 1};
    const D3D12_RECT rect{0, 0, static_cast<LONG>(desc.Width), static_cast<LONG>(desc.Height)};
    const float amount = weight(invert);
    list->SetGraphicsRootSignature(root);
    list->SetGraphicsRoot32BitConstants(0, 1, &amount, 0);
    list->SetPipelineState(pipeline);
    list->OMSetRenderTargets(1, &rtv, FALSE, nullptr);
    list->RSSetViewports(1, &view);
    list->RSSetScissorRects(1, &rect);
    list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    list->DrawInstanced(3, 1, 0, 0);
    if (state != D3D12_RESOURCE_STATE_RENDER_TARGET) {
        std::swap(barrier.Transition.StateBefore, barrier.Transition.StateAfter);
        list->ResourceBarrier(1, &barrier);
    }
    return true;
}
}
