// material.h - PBR-ish material: textures, constants, blend/depth state.
#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h> // HWND/BOOL/TRUE: d3d11.h does not pull these in
#include <d3d11.h>
#include <wrl/client.h>
#include <string>
#include "shader.h"

namespace ne::render {

using Microsoft::WRL::ComPtr;

// Mirrors cbuffer MaterialCB in HLSL (register b2).
struct MaterialConstants {
    float baseColor[4] = {1, 1, 1, 1};
    float emissive[4]  = {0, 0, 0, 1};
    float roughness = 0.6f;
    float metalness = 0.0f;
    float alphaCutoff = 0.5f;
    float pad = 0.0f; // alphaTest flag, set by SceneRenderer::bindMaterial
    // Normal-map encoding: 0 = RGB xyz, 1 = RG xy (BC5/ATI2, z
    // reconstructed), 2 = CoD DXT5 swizzle (x in alpha, y in green).
    float normalMode = 0.0f;
    float specularMode = 0.0f; // 1 = t2 is CoD specular/gloss
    float pad2[2] = {0, 0};
};

enum class BlendMode { Opaque, AlphaTest, Transparent, Additive };

struct Material {
    std::string name;
    ShaderProgram* shader = nullptr;              // not owned
    ComPtr<ID3D11ShaderResourceView> baseColorTex; // t0
    ComPtr<ID3D11ShaderResourceView> normalTex;    // t1
    ComPtr<ID3D11ShaderResourceView> roughMetalTex;// t2 (G=rough, B=metal)
    ComPtr<ID3D11ShaderResourceView> emissiveTex;  // t3
    MaterialConstants constants;
    BlendMode blend = BlendMode::Opaque;
    bool doubleSided = false;
    bool depthWrite = true; // false for decals/transparent retail mats

    ConstantBuffer<MaterialConstants> cb;
    ComPtr<ID3D11BlendState>       blendState;
    ComPtr<ID3D11DepthStencilState> depthState;
    ComPtr<ID3D11RasterizerState>  rasterState;
    ComPtr<ID3D11SamplerState>     sampler;

    bool createStates(ID3D11Device* dev) {
        if (!cb.create(dev)) return false;
        D3D11_BLEND_DESC bd{};
        bd.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
        if (blend == BlendMode::Transparent || blend == BlendMode::Additive) {
            auto& rt = bd.RenderTarget[0];
            rt.BlendEnable = TRUE;
            rt.SrcBlend = D3D11_BLEND_SRC_ALPHA;
            rt.DestBlend = blend == BlendMode::Additive ? D3D11_BLEND_ONE
                                                        : D3D11_BLEND_INV_SRC_ALPHA;
            rt.BlendOp = D3D11_BLEND_OP_ADD;
            rt.SrcBlendAlpha = D3D11_BLEND_ONE;
            rt.DestBlendAlpha = D3D11_BLEND_INV_SRC_ALPHA;
            rt.BlendOpAlpha = D3D11_BLEND_OP_ADD;
        }
        if (FAILED(dev->CreateBlendState(&bd, &blendState))) return false;

        D3D11_DEPTH_STENCIL_DESC dd{};
        dd.DepthEnable = TRUE;
        dd.DepthWriteMask = (!depthWrite ||
                             blend == BlendMode::Transparent ||
                             blend == BlendMode::Additive)
                                ? D3D11_DEPTH_WRITE_MASK_ZERO
                                : D3D11_DEPTH_WRITE_MASK_ALL;
        dd.DepthFunc = D3D11_COMPARISON_LESS_EQUAL;
        if (FAILED(dev->CreateDepthStencilState(&dd, &depthState))) return false;

        D3D11_RASTERIZER_DESC rd{};
        rd.FillMode = D3D11_FILL_SOLID;
        rd.CullMode = doubleSided ? D3D11_CULL_NONE : D3D11_CULL_BACK;
        rd.DepthClipEnable = TRUE;
        if (FAILED(dev->CreateRasterizerState(&rd, &rasterState))) return false;

        D3D11_SAMPLER_DESC sd{};
        sd.Filter = D3D11_FILTER_ANISOTROPIC;
        sd.MaxAnisotropy = 8;
        sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_WRAP;
        sd.ComparisonFunc = D3D11_COMPARISON_NEVER;
        sd.MaxLOD = D3D11_FLOAT32_MAX;
        return SUCCEEDED(dev->CreateSamplerState(&sd, &sampler));
    }

    void bind(ID3D11DeviceContext* ctx) {
        if (shader) shader->bind(ctx);
        ID3D11ShaderResourceView* srvs[4] = {baseColorTex.Get(), normalTex.Get(),
                                             roughMetalTex.Get(), emissiveTex.Get()};
        ctx->PSSetShaderResources(0, 4, srvs);
        ID3D11SamplerState* s = sampler.Get();
        ctx->PSSetSamplers(0, 1, &s);
        cb.update(ctx, constants);
        cb.bindPS(ctx, 2);
        const float bf[4] = {0, 0, 0, 0};
        ctx->OMSetBlendState(blendState.Get(), bf, 0xFFFFFFFF);
        ctx->OMSetDepthStencilState(depthState.Get(), 0);
        ctx->RSSetState(rasterState.Get());
    }
};

} // namespace ne::render
