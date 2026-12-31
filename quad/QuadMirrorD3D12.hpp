#pragma once

#include <d3d12.h>
#include <d3dcompiler.h>
#include <wrl/client.h>
#include "QuadMirror.hpp"

namespace uevr::quadview::desktop {
using Microsoft::WRL::ComPtr;

// Created at desktop PSO setup only, never on the per-frame submission path.
// Failure just leaves the existing wide-only SpriteBatch draw in place.
inline bool prepare(ID3D12Device* device, DXGI_FORMAT format, ComPtr<ID3D12RootSignature>& root,
                    ComPtr<ID3D12PipelineState>& pipeline) {
    // Match the existing spectator RTV. A 10-bit swapchain is not evidence
    // of HDR; sample the same verified BGRA scene SRV without color conversion.
    if (!device || (format != DXGI_FORMAT_B8G8R8A8_UNORM && format != DXGI_FORMAT_R8G8B8A8_UNORM &&
                    format != DXGI_FORMAT_R10G10B10A2_UNORM)) { return false; }
    struct Code { ComPtr<ID3DBlob> vs, ps; };
    static const auto shaders = [] {
        constexpr char shader[] = R"(
            Texture2D atlas : register(t0);
            SamplerState bilinear : register(s0);
            cbuffer Blend : register(b0) { float4 wide, focus, transform, guard; };
            struct Pixel { float4 pos : SV_Position; float2 uv : TEXCOORD0; };
            Pixel VS(uint id : SV_VertexID) {
                Pixel p;
                p.uv = float2(id==1 ? 2 : 0, id==2 ? 2 : 0);
                p.pos = float4(p.uv * float2(2,-2) + float2(-1,1),0,1);
                return p;
            }
            float4 PS(Pixel p) : SV_Target {
                float4 base = atlas.SampleLevel(bilinear,wide.xy + p.uv*wide.zw,0);
                float2 q = transform.xy + p.uv*transform.zw;
                float2 rim = min(q,1-q);
                float edge = min(rim.x,rim.y);
                [branch] if (edge <= 0) return base;
                float2 center = focus.xy + clamp(q,guard.xy,guard.zw)*focus.zw;
                float4 detail = atlas.SampleLevel(bilinear,center,0);
                return lerp(base,detail,smoothstep(.015,.095,edge));
            }
        )";
        Code result{};
        if (FAILED(D3DCompile(shader,sizeof(shader)-1,"Quad desktop",nullptr,nullptr,"VS","vs_5_0",
                D3DCOMPILE_OPTIMIZATION_LEVEL3,0,&result.vs,nullptr)) ||
            FAILED(D3DCompile(shader,sizeof(shader)-1,"Quad desktop",nullptr,nullptr,"PS","ps_5_0",
                D3DCOMPILE_OPTIMIZATION_LEVEL3,0,&result.ps,nullptr))) { return Code{}; }
        return result;
    }();
    if (!shaders.vs || !shaders.ps) { return false; }

    D3D12_DESCRIPTOR_RANGE range{D3D12_DESCRIPTOR_RANGE_TYPE_SRV,1,0,0,0};
    D3D12_ROOT_PARAMETER params[2]{};
    params[0].ShaderVisibility = params[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
    params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    params[0].DescriptorTable = {1,&range};
    params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    params[1].Constants = {0,0,sizeof(MirrorBlend)/sizeof(uint32_t)};
    D3D12_STATIC_SAMPLER_DESC sampler{};
    sampler.Filter = D3D12_FILTER_MIN_MAG_LINEAR_MIP_POINT;
    sampler.AddressU = sampler.AddressV = sampler.AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    sampler.ComparisonFunc = D3D12_COMPARISON_FUNC_ALWAYS;
    sampler.MaxAnisotropy = 1;
    sampler.ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
    D3D12_ROOT_SIGNATURE_DESC signature{2,params,1,&sampler,D3D12_ROOT_SIGNATURE_FLAG_NONE};
    ComPtr<ID3DBlob> bytes;
    ComPtr<ID3D12RootSignature> created;
    if (FAILED(D3D12SerializeRootSignature(&signature,D3D_ROOT_SIGNATURE_VERSION_1,&bytes,nullptr)) ||
        FAILED(device->CreateRootSignature(0,bytes->GetBufferPointer(),bytes->GetBufferSize(),IID_PPV_ARGS(&created)))) {
        return false;
    }
    D3D12_GRAPHICS_PIPELINE_STATE_DESC pso{};
    pso.pRootSignature = created.Get();
    pso.VS = {shaders.vs->GetBufferPointer(),shaders.vs->GetBufferSize()};
    pso.PS = {shaders.ps->GetBufferPointer(),shaders.ps->GetBufferSize()};
    pso.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
    pso.NumRenderTargets = 1;
    pso.RTVFormats[0] = format;
    pso.SampleDesc.Count = 1;
    pso.SampleMask = UINT_MAX;
    pso.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
    pso.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
    pso.RasterizerState.DepthClipEnable = TRUE;
    pso.BlendState.RenderTarget[0].RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
    ComPtr<ID3D12PipelineState> ps;
    if (FAILED(device->CreateGraphicsPipelineState(&pso,IID_PPV_ARGS(&ps)))) { return false; }
    root = std::move(created);
    pipeline = std::move(ps);
    return true;
}

inline void record(ID3D12GraphicsCommandList* list, ID3D12RootSignature* root, ID3D12PipelineState* pipeline,
                   D3D12_GPU_DESCRIPTOR_HANDLE atlas, const MirrorBlend& blend) {
    list->SetGraphicsRootSignature(root);
    list->SetPipelineState(pipeline);
    list->SetGraphicsRootDescriptorTable(0,atlas);
    list->SetGraphicsRoot32BitConstants(1,sizeof(blend)/sizeof(uint32_t),&blend,0);
    list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    list->DrawInstanced(3,1,0,0);
}
} // namespace uevr::quadview::desktop
