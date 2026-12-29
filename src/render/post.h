// post.h - HDR scene target -> [bloom bright/blur] -> SSAO-lite /
// contact shadows + camera motion blur + bloom composite + ACES
// tonemap + colorblind correction matrix + gamma + vignette ->
// backbuffer. Fullscreen triangles. The correction rows/strength
// come from app/a11y_wiring.h MakePostColorblind (daltonize);
// strength 0 / identity rows = no-op.
//
// Effect parameters come from ne::GraphicsQuality (core/
// graphics_quality.h) via SceneRenderer::setGraphicsQuality; the
// per-frame matrices are filled by SceneRenderer::endFrame. Depth
// is the renderer's 1x depth target SRV, sampled directly.
//
//   post.resize(device, renderW, renderH); // bloom targets, half res
//   post.renderBloom(ctx, hdr);            // no-op when bloom off
//   device.bindBackBuffer();
//   post.apply(ctx, hdr, depthSrv);        // final composite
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
#include <algorithm>
#include <cstdint>
#include <string>
#include "camera.h" // Mat4
#include "render_device.h"
#include "shader.h"

namespace ne::render {

using Microsoft::WRL::ComPtr;

// Mirrors cbuffer PostCB (b0) in postHlsl() exactly.
struct PostConstants {
    float exposure = 1.0f;
    float vignette = 0.25f;
    float saturation = 1.0f;
    float pad0 = 0.0f;
    float bloomIntensity = 0.0f;  // 0 = bloom composite off
    float bloomThreshold = 1.0f;  // HDR luminance knee (bright pass)
    float ssaoIntensity = 0.0f;   // 0 = SSAO/contact off
    float ssaoRadius = 0.55f;     // view-space world units
    float motionBlurStrength = 0.0f; // 0 = off, 1 = full shutter
    float motionBlurSamples = 8.0f;
    float ssaoSamples = 8.0f;
    float pad1 = 0.0f;
    float projScale[2] = {1.0f, 1.0f}; // proj m00/m11 (SSAO uv radius)
    float pad2[2] = {0.0f, 0.0f};
    // Colorblind correction (daltonize matrix rows + blend).
    float cbRow0[3] = {1.0f, 0.0f, 0.0f};
    float cbStrength = 0.0f;
    float cbRow1[3] = {0.0f, 1.0f, 0.0f};
    float cbPad0 = 0.0f;
    float cbRow2[3] = {0.0f, 0.0f, 1.0f};
    float cbPad1 = 0.0f;
    Mat4 invProj = Mat4::identity();
    Mat4 invViewProj = Mat4::identity();
    Mat4 prevViewProj = Mat4::identity();
};

// Mirrors cbuffer BloomCB (b0) in bloomHlsl().
struct BloomConstants {
    float dir[2] = {1.0f, 0.0f}; // blur direction, one texel in uv
    float threshold = 1.0f;
    float mode = 0.0f;           // 0 bright-pass, 1 separable blur
};

inline const char* postHlsl() {
    return R"(
cbuffer PostCB : register(b0) {
    float exposure; float vignette; float saturation; float pad0;
    float bloomIntensity; float bloomThreshold;
    float ssaoIntensity; float ssaoRadius;
    float motionBlurStrength; float motionBlurSamples;
    float ssaoSamples; float pad1;
    float2 projScale; float2 pad2;
    float3 cbRow0; float cbStrength;
    float3 cbRow1; float cbPad0;
    float3 cbRow2; float cbPad1;
    float4x4 invProj; float4x4 invViewProj; float4x4 prevViewProj;
};
Texture2D sceneTex : register(t0);
Texture2D depthTex : register(t1);
Texture2D bloomTex : register(t2);
SamplerState linearClamp : register(s0);

struct VSOut { float4 pos : SV_Position; float2 uv : TEXCOORD0; };
VSOut VSMain(uint id : SV_VertexID) {
    VSOut o;
    o.uv = float2((id << 1) & 2, id & 2);
    o.pos = float4(o.uv * float2(2, -2) + float2(-1, 1), 0, 1);
    return o;
}
float3 ACES(float3 x) {
    return saturate((x * (2.51 * x + 0.03)) / (x * (2.43 * x + 0.59) + 0.14));
}
float DepthAt(float2 uv) {
    uint w, h;
    depthTex.GetDimensions(w, h);
    int2 px = clamp(int2(uv * float2(w, h)), int2(0, 0),
                    int2(int(w) - 1, int(h) - 1));
    return depthTex.Load(int3(px, 0)).r;
}
float3 ViewPos(float2 uv, float depth) {
    float4 p = mul(float4(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0, depth, 1.0),
                   invProj);
    return p.xyz / max(p.w, 1e-6);
}
// Depth-discontinuity SSAO-lite: neighbours closer than this
// surface, inside the radius and in front of its normal, occlude
// it. Near samples double as contact shadows (feet/props
// grounding), the far ring as ambient occlusion in corners.
static const float2 kSsaoKernel[16] = {
    float2( 1.0,  0.0), float2(-1.0,  0.0),
    float2( 0.0,  1.0), float2( 0.0, -1.0),
    float2( 0.7,  0.7), float2(-0.7,  0.7),
    float2( 0.7, -0.7), float2(-0.7, -0.7),
    float2( 0.38, 0.92), float2(-0.38, 0.92),
    float2( 0.92, 0.38), float2(-0.92, 0.38),
    float2( 0.38,-0.92), float2(-0.38,-0.92),
    float2( 0.92,-0.38), float2(-0.92,-0.38)};
// viewPos/normal are computed in PSMain (derivatives must stay in
// uniform control flow, so they cannot live behind this early-out).
float SsaoFactor(float2 uv, float depth, float3 viewPos, float3 n) {
    if (ssaoIntensity <= 0.0 || depth >= 0.9999) return 1.0;
    float noise = frac(52.9829189 *
                       frac(dot(uv * float2(1920.0, 1080.0),
                                float2(0.06711056, 0.00583715))));
    float ang = noise * 6.2831853;
    float2 rot = float2(cos(ang), sin(ang));
    int samples = int(clamp(ssaoSamples, 1.0, 16.0));
    float2 uvRadius = 0.5 * projScale * ssaoRadius /
                      max(viewPos.z, 1.0);
    float occlusion = 0.0;
    for (int i = 0; i < samples; ++i) {
        float ring = (i & 1) ? 1.0 : 0.35; // contact + AO rings
        float2 dir = kSsaoKernel[i];
        dir = float2(dir.x * rot.x - dir.y * rot.y,
                     dir.x * rot.y + dir.y * rot.x);
        float2 uv2 = uv + dir * uvRadius * ring;
        if (any(uv2 < 0.0) || any(uv2 > 1.0)) continue;
        float depth2 = DepthAt(uv2);
        if (depth2 >= 0.9999) continue; // sky occludes nothing
        float3 diff = ViewPos(uv2, depth2) - viewPos;
        float dist = length(diff);
        if (dist < 1.0 || dist > ssaoRadius) continue;
        float facing = saturate(dot(n, diff / dist));
        float falloff = 1.0 - dist / ssaoRadius;
        occlusion += facing * falloff * falloff;
    }
    occlusion /= float(samples);
    return saturate(1.0 - occlusion * ssaoIntensity * 2.2);
}
// Camera motion blur: reproject world position with last frame's
// view-projection, gather along the screen velocity.
float3 MotionBlurred(float2 uv, float depth, float3 center) {
    if (motionBlurStrength <= 0.0) return center;
    float4 world = mul(float4(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0,
                              depth, 1.0), invViewProj);
    world /= max(world.w, 1e-6);
    float4 prev = mul(world, prevViewProj);
    if (prev.w <= 0.0) return center;
    float2 prevUv = float2(prev.x / prev.w * 0.5 + 0.5,
                           0.5 - prev.y / prev.w * 0.5);
    float2 velocity = (uv - prevUv) * motionBlurStrength;
    float len = length(velocity);
    if (len < 0.0005) return center;
    velocity *= min(len, 0.08) / len; // clamp: no full-screen smear
    int samples = int(clamp(motionBlurSamples, 2.0, 16.0));
    float3 sum = center;
    for (int i = 1; i < samples; ++i) {
        float t = float(i) / float(samples - 1) - 0.5;
        sum += sceneTex.SampleLevel(linearClamp, uv - velocity * t, 0).rgb;
    }
    return sum / float(samples);
}
float4 PSMain(VSOut i) : SV_Target {
    float depth = DepthAt(i.uv);
    float3 viewPos = ViewPos(i.uv, depth);
    float3 normal = normalize(cross(ddx(viewPos), ddy(viewPos)));
    if (normal.z > 0.0) normal = -normal; // view: camera looks +Z
    float3 c = sceneTex.SampleLevel(linearClamp, i.uv, 0).rgb;
    c = MotionBlurred(i.uv, depth, c);
    c *= SsaoFactor(i.uv, depth, viewPos, normal);
    if (bloomIntensity > 0.0)
        c += bloomTex.SampleLevel(linearClamp, i.uv, 0).rgb * bloomIntensity;
    c *= exposure;
    c = ACES(c);
    float luma = dot(c, float3(0.2126, 0.7152, 0.0722));
    c = lerp(luma.xxx, c, saturation);
    // Colorblind correction: after tonemap, before gamma, in
    // display space (app/accessibility.h). Strength blends for
    // partial deficiency; 0 = identity, exact no-op.
    if (cbStrength > 0.0) {
        float3 corr = float3(dot(cbRow0, c), dot(cbRow1, c),
                             dot(cbRow2, c));
        c = saturate(lerp(c, corr, cbStrength));
    }
    float2 d = i.uv - 0.5;
    c *= 1.0 - vignette * dot(d, d) * 2.0;
    return float4(pow(saturate(c), 1.0 / 2.2), 1.0);
}
)";
}

inline const char* bloomHlsl() {
    return R"(
cbuffer BloomCB : register(b0) {
    float2 dir; float threshold; float mode;
};
static const float kBloomW[5] = {0.227027, 0.194595, 0.121622,
                                 0.054054, 0.016216};
Texture2D srcTex : register(t0);
SamplerState linearClamp : register(s0);
struct VSOut { float4 pos : SV_Position; float2 uv : TEXCOORD0; };
VSOut VSMain(uint id : SV_VertexID) {
    VSOut o;
    o.uv = float2((id << 1) & 2, id & 2);
    o.pos = float4(o.uv * float2(2, -2) + float2(-1, 1), 0, 1);
    return o;
}
float4 PSMain(VSOut i) : SV_Target {
    if (mode < 0.5) {
        // Soft-knee bright pass: only HDR energy above the knee
        // blooms, so lit diffuse does not wash out.
        float3 c = srcTex.SampleLevel(linearClamp, i.uv, 0).rgb;
        float luma = dot(c, float3(0.2126, 0.7152, 0.0722));
        float knee = threshold * 0.5;
        float soft = clamp(luma - threshold + knee, 0.0, 2.0 * knee);
        soft = soft * soft / (4.0 * knee + 1e-4);
        float weight = max(soft, luma - threshold) / max(luma, 1e-4);
        return float4(c * saturate(weight), 1.0);
    }
    float3 sum = srcTex.SampleLevel(linearClamp, i.uv, 0).rgb * kBloomW[0];
    [unroll] for (int k = 1; k < 5; ++k) {
        sum += srcTex.SampleLevel(linearClamp, i.uv + dir * float(k), 0).rgb
               * kBloomW[k];
        sum += srcTex.SampleLevel(linearClamp, i.uv - dir * float(k), 0).rgb
               * kBloomW[k];
    }
    return float4(sum, 1.0);
}
)";
}

struct PostProcess {
    ShaderProgram shader;      // final composite
    ShaderProgram bloomShader; // bright + blur
    ConstantBuffer<PostConstants> cb;
    ConstantBuffer<BloomConstants> bloomCb;
    ComPtr<ID3D11SamplerState> sampler;
    ComPtr<ID3D11DepthStencilState> depthOff;
    ComPtr<ID3D11RasterizerState> rasterNoCull;
    ComPtr<ID3D11ShaderResourceView> blackTex; // bloom-off binding
    RenderTarget bloomA, bloomB;               // half-res ping-pong
    PostConstants constants;
    int bloomIterations = 1; // blur H+V pairs (Ultra: 2)

    bool create(ID3D11Device* dev, std::string* error = nullptr) {
        if (!buildProgram(dev, postHlsl(), shader, error)) return false;
        if (!buildProgram(dev, bloomHlsl(), bloomShader, error))
            return false;
        if (!cb.create(dev) || !bloomCb.create(dev)) return false;
        D3D11_SAMPLER_DESC sd{};
        sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
        sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
        sd.MaxLOD = D3D11_FLOAT32_MAX;
        if (FAILED(dev->CreateSamplerState(&sd, &sampler))) return false;
        D3D11_DEPTH_STENCIL_DESC dd{};
        dd.DepthEnable = FALSE;
        dd.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ZERO;
        if (FAILED(dev->CreateDepthStencilState(&dd, &depthOff)))
            return false;
        // Fullscreen triangle winding is clockwise in screen space;
        // the scene pass leaves FrontCounterClockwise raster states
        // bound (RH scene winding), which culls this triangle as a
        // backface and leaves the backbuffer clear colour on screen
        // (black lobby, UI fine). Post must own its raster state.
        D3D11_RASTERIZER_DESC rd{};
        rd.FillMode = D3D11_FILL_SOLID;
        rd.CullMode = D3D11_CULL_NONE;
        rd.DepthClipEnable = TRUE;
        if (FAILED(dev->CreateRasterizerState(&rd, &rasterNoCull)))
            return false;
        D3D11_TEXTURE2D_DESC td{};
        td.Width = td.Height = 1;
        td.MipLevels = td.ArraySize = 1;
        td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_IMMUTABLE;
        td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        const uint8_t pixel[4] = {0, 0, 0, 255};
        D3D11_SUBRESOURCE_DATA init{pixel, 4, 0};
        ComPtr<ID3D11Texture2D> tex;
        if (FAILED(dev->CreateTexture2D(&td, &init, &tex))) return false;
        return SUCCEEDED(
            dev->CreateShaderResourceView(tex.Get(), nullptr, &blackTex));
    }

    // (Re)create half-res bloom targets for a render size; called
    // from SceneRenderer::resize so resolution scale moves bloom
    // cost with the scene. Allocated even when bloom is off, so
    // toggling it on live needs no allocation.
    bool resize(RenderDevice& device, uint32_t w, uint32_t h) {
        uint32_t bw = std::max(1u, w / 2), bh = std::max(1u, h / 2);
        if (bloomA.valid() && bloomA.width == bw && bloomA.height == bh)
            return true;
        bloomA = device.createRenderTarget(
            bw, bh, DXGI_FORMAT_R16G16B16A16_FLOAT, true);
        bloomB = device.createRenderTarget(
            bw, bh, DXGI_FORMAT_R16G16B16A16_FLOAT, true);
        return bloomA.valid() && bloomB.valid();
    }

    bool bloomEnabled() const {
        return constants.bloomIntensity > 0.001f && bloomA.valid() &&
               bloomB.valid();
    }

    // Bright-pass + separable blur into bloomA. Binds its own
    // targets; caller rebinds the backbuffer before apply().
    void renderBloom(ID3D11DeviceContext* ctx, const RenderTarget& scene) {
        if (!bloomEnabled()) return;
        setupFullscreen(ctx, bloomShader);
        BloomConstants bc;
        bc.threshold = constants.bloomThreshold;
        bc.mode = 0.0f; // bright
        pass(ctx, scene.srv.Get(), bloomA, bc);
        const float stepX = 1.0f / (float)bloomA.width;
        const float stepY = 1.0f / (float)bloomA.height;
        for (int i = 0; i < std::max(1, bloomIterations); ++i) {
            bc.mode = 1.0f;
            bc.dir[0] = stepX; bc.dir[1] = 0.0f;
            pass(ctx, bloomA.srv.Get(), bloomB, bc);
            bc.dir[0] = 0.0f; bc.dir[1] = stepY;
            pass(ctx, bloomB.srv.Get(), bloomA, bc);
        }
        ID3D11ShaderResourceView* nullSrv = nullptr;
        ctx->PSSetShaderResources(0, 1, &nullSrv);
    }

    // Final composite. Caller binds the backbuffer first. A null
    // depthSrv binds black; the renderer zeroes SSAO/motion-blur
    // intensities in that case.
    void apply(ID3D11DeviceContext* ctx, const RenderTarget& scene,
               ID3D11ShaderResourceView* depthSrv = nullptr) {
        setupFullscreen(ctx, shader);
        ID3D11ShaderResourceView* srvs[3] = {
            scene.srv.Get(),
            depthSrv ? depthSrv : blackTex.Get(),
            bloomEnabled() ? bloomA.srv.Get() : blackTex.Get()};
        ctx->PSSetShaderResources(0, 3, srvs);
        cb.update(ctx, constants);
        cb.bindPS(ctx, 0);
        ctx->Draw(3, 0);
        ID3D11ShaderResourceView* nullSrvs[3] = {nullptr, nullptr, nullptr};
        ctx->PSSetShaderResources(0, 3, nullSrvs);
    }

private:
    static bool buildProgram(ID3D11Device* dev, const char* hlsl,
                             ShaderProgram& out, std::string* error) {
        auto vs = compileHlsl(hlsl, "VSMain", "vs_5_0", error);
        auto ps = compileHlsl(hlsl, "PSMain", "ps_5_0", error);
        if (!vs || !ps) return false;
        if (FAILED(dev->CreateVertexShader(vs->GetBufferPointer(),
                                           vs->GetBufferSize(), nullptr,
                                           &out.vs)))
            return false;
        return SUCCEEDED(dev->CreatePixelShader(ps->GetBufferPointer(),
                                                ps->GetBufferSize(),
                                                nullptr, &out.ps));
    }
    void setupFullscreen(ID3D11DeviceContext* ctx,
                         const ShaderProgram& program) {
        ctx->IASetInputLayout(nullptr);
        ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        ctx->VSSetShader(program.vs.Get(), nullptr, 0);
        ctx->PSSetShader(program.ps.Get(), nullptr, 0);
        ID3D11SamplerState* s = sampler.Get();
        ctx->PSSetSamplers(0, 1, &s);
        ctx->OMSetDepthStencilState(depthOff.Get(), 0);
        ctx->RSSetState(rasterNoCull.Get());
        const float blendFactor[4] = {0, 0, 0, 0};
        ctx->OMSetBlendState(nullptr, blendFactor, 0xFFFFFFFF);
    }
    void pass(ID3D11DeviceContext* ctx, ID3D11ShaderResourceView* src,
              const RenderTarget& dst, const BloomConstants& bc) {
        ID3D11RenderTargetView* rtv = dst.rtv.Get();
        ctx->OMSetRenderTargets(1, &rtv, nullptr);
        D3D11_VIEWPORT vp{0, 0, (float)dst.width, (float)dst.height, 0, 1};
        ctx->RSSetViewports(1, &vp);
        ctx->PSSetShaderResources(0, 1, &src);
        bloomCb.update(ctx, bc);
        bloomCb.bindPS(ctx, 0);
        ctx->Draw(3, 0);
        ID3D11ShaderResourceView* nullSrv = nullptr;
        ctx->PSSetShaderResources(0, 1, &nullSrv);
    }
};

} // namespace ne::render
