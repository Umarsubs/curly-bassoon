// shaders.h - embedded HLSL for the built-in programs: lit (PBR-ish
// GGX), skinned variant, unlit, sky, UI quad. Compiled at runtime via
// shader.h; no .hlsl files to ship for the core passes.
//
// Constant/texture layout (must match the C++ structs):
//   b0 FrameCB     camera.h    FrameConstants
//   b1 ObjectCB    camera.h    ObjectConstants
//   b2 MaterialCB  material.h  MaterialConstants (pad = alphaTest flag)
//   b3 LightingCB  lighting.h  LightingConstants
//   b4 SkinCB      scene_renderer.h SkinConstants (skinned VS only)
//   b5 ShadowCB    scene_renderer.h ShadowConstants
//   t0 baseColor  t1 normal  t2 roughMetal (G=rough B=metal)  t3 emissive
//   t4 shadowMap, s0 material sampler, s1 shadow comparison sampler
// Matrices are row-major / row-vector on CPU and in HLSL: shader.h
// compiles with D3DCOMPILE_PACK_MATRIX_ROW_MAJOR (HLSL defaults to
// column-major cbuffer packing, which transposes them), and all
// transforms use mul(vector, matrix).
#pragma once

#include <string>
#include <vector>
#include "mesh.h"
#include "shader.h"

namespace ne::render {

// Shared declarations prepended to lit/skinned/unlit programs.
inline const char* commonHlsl() {
    return R"(
cbuffer FrameCB : register(b0) {
    float4x4 view; float4x4 proj; float4x4 viewProj;
    float4 cameraPos; float frameTime; float3 framePad;
};
cbuffer ObjectCB : register(b1) {
    float4x4 world; float4x4 worldInvTranspose;
};
cbuffer MaterialCB : register(b2) {
    float4 baseColor; float4 emissive;
    float roughness; float metalness; float alphaCutoff; float alphaTest;
    float normalMode; float specularMode; float2 materialPad;
};
struct OmniLight { float4 posRadius; float4 color; };
struct SpotLight { float4 posRadius; float4 dirCos; float4 color; float4 params; };
cbuffer LightingCB : register(b3) {
    float4 sunDirection; float4 sunColor;
    float4 ambient; float4 fogColor; float4 fogParams;
    OmniLight omni[32];
    SpotLight spot[16];
    uint omniCount; uint spotCount; uint2 lightingPad;
};
cbuffer ShadowCB : register(b5) {
    float4x4 lightViewProj;
    float4 shadowParams; // xy texel size, z depth bias, w strength (0=off)
    float4 shadowExtra;  // x PCF radius in texels (0/1/2), yzw unused
};
Texture2D baseColorTex  : register(t0);
Texture2D normalTex     : register(t1);
Texture2D roughMetalTex : register(t2);
Texture2D emissiveTex   : register(t3);
Texture2D shadowMap     : register(t4);
SamplerState materialSampler : register(s0);
SamplerComparisonState shadowSampler : register(s1);

struct VSIn {
    float3 pos     : POSITION;
    float3 normal  : NORMAL;
    float2 uv      : TEXCOORD0;
    float4 tangent : TANGENT;
};
struct VSOut {
    float4 clipPos   : SV_Position;
    float3 worldPos  : TEXCOORD0;
    float3 normal    : TEXCOORD1;
    float4 tangent   : TEXCOORD2; // xyz + handedness
    float2 uv        : TEXCOORD3;
    float4 shadowPos : TEXCOORD4;
};
VSOut FinishVertex(float3 worldPos, float3 worldNormal, float4 worldTangent,
                   float2 uv) {
    VSOut o;
    o.clipPos = mul(float4(worldPos, 1.0), viewProj);
    o.worldPos = worldPos;
    o.normal = worldNormal;
    o.tangent = worldTangent;
    o.uv = uv;
    o.shadowPos = mul(float4(worldPos, 1.0), lightViewProj);
    return o;
}
)";
}

// Lit pixel shader body, shared by rigid + skinned programs.
inline const char* litPsHlsl() {
    return R"(
static const float PI = 3.14159265;

float DistributionGGX(float nDotH, float rough) {
    float a = rough * rough;
    float a2 = a * a;
    float d = nDotH * nDotH * (a2 - 1.0) + 1.0;
    return a2 / max(PI * d * d, 1e-6);
}
float GeometrySmith(float nDotV, float nDotL, float rough) {
    float k = (rough + 1.0) * (rough + 1.0) / 8.0;
    float gv = nDotV / (nDotV * (1.0 - k) + k);
    float gl = nDotL / (nDotL * (1.0 - k) + k);
    return gv * gl;
}
float3 FresnelSchlick(float cosTheta, float3 f0) {
    return f0 + (1.0 - f0) * pow(saturate(1.0 - cosTheta), 5.0);
}

// One direct light: L toward light, radiance = color * intensity * att.
float3 DirectLight(float3 N, float3 V, float3 L, float3 radiance,
                   float3 albedo, float rough, float metal, float3 specTint = float3(1,1,1)) {
    float nDotL = saturate(dot(N, L));
    if (nDotL <= 0.0) return 0.0;
    float3 H = normalize(V + L);
    float nDotV = saturate(dot(N, V));
    float nDotH = saturate(dot(N, H));
    float3 f0 = lerp(float3(0.04, 0.04, 0.04) * specTint, albedo * specTint, metal);
    float3 F = FresnelSchlick(saturate(dot(H, V)), f0);
    float D = DistributionGGX(nDotH, rough);
    float G = GeometrySmith(nDotV, nDotL, rough);
    float3 specular = D * G * F / max(4.0 * nDotV * nDotL, 1e-4);
    float3 kd = (1.0 - F) * (1.0 - metal);
    return (kd * albedo / PI + specular) * radiance * nDotL;
}

float ShadowFactor(float4 shadowPos, float nDotL) {
    if (shadowParams.w <= 0.0) return 1.0;
    float3 p = shadowPos.xyz / shadowPos.w;
    float2 uv = float2(p.x * 0.5 + 0.5, -p.y * 0.5 + 0.5);
    if (any(uv < 0.0) || any(uv > 1.0) || p.z > 1.0) return 1.0;
    float bias = shadowParams.z * (1.0 + (1.0 - nDotL) * 2.0);
    // PCF radius from shadow quality: Low 1 tap, Medium 3x3,
    // High/Ultra 5x5 (texel offsets, comparison sampler filters).
    int radius = int(clamp(shadowExtra.x, 0.0, 2.0) + 0.5);
    float sum = 0.0;
    float taps = 0.0;
    for (int y = -2; y <= 2; ++y)
        for (int x = -2; x <= 2; ++x) {
            if (abs(x) > radius || abs(y) > radius) continue;
            sum += shadowMap.SampleCmpLevelZero(
                shadowSampler, uv + float2(x, y) * shadowParams.xy,
                p.z - bias);
            taps += 1.0;
        }
    return lerp(1.0, sum / max(taps, 1.0), shadowParams.w);
}

float4 PSMain(VSOut i) : SV_Target {
    float4 albedoSample = baseColorTex.Sample(materialSampler, i.uv);
    float3 albedo = albedoSample.rgb * baseColor.rgb;
    float alpha = albedoSample.a * baseColor.a;
    if (alphaTest > 0.5 && alpha < alphaCutoff) discard;

    float3 N = normalize(i.normal);
    float3 T = normalize(i.tangent.xyz - N * dot(N, i.tangent.xyz));
    float3 B = cross(N, T) * i.tangent.w;
    float4 nTex = normalTex.Sample(materialSampler, i.uv);
    float3 nSample;
    if (normalMode > 1.5) {          // CoD DXT5: x in alpha, y in green
        nSample.xy = float2(nTex.a, nTex.g) * 2.0 - 1.0;
        nSample.z = sqrt(saturate(1.0 - dot(nSample.xy, nSample.xy)));
    } else if (normalMode > 0.5) {   // BC5/ATI2: xy in RG
        nSample.xy = nTex.rg * 2.0 - 1.0;
        nSample.z = sqrt(saturate(1.0 - dot(nSample.xy, nSample.xy)));
    } else {                         // plain RGB normal map
        nSample = nTex.rgb * 2.0 - 1.0;
    }
    N = normalize(T * nSample.x + B * nSample.y + N * nSample.z);

    float4 rmTex = roughMetalTex.Sample(materialSampler, i.uv);
    float rough = clamp(roughness * rmTex.g, 0.05, 1.0);
    float metal = saturate(metalness * rmTex.b);
    float3 specTint = float3(1,1,1);
    if (specularMode > 0.5) {
        // CoD4 specularMap: RGB specular colour, alpha gloss.
        // Convert gloss to roughness; keep a dielectric floor so
        // cloth/skin do not turn chrome, metals retain tint.
        float gloss = saturate(rmTex.a);
        rough = clamp(1.0 - gloss * 0.82, 0.16, 0.92);
        // CoD specularMap is a dielectric F0 tint, not metalness:
        // treating skin's orange specular as metal made forearms
        // flat orange (Charles screenshot 2026-12-29).
        metal = 0.0;
        specTint = lerp(float3(1,1,1), rmTex.rgb, 0.5);
    }
    float3 V = normalize(cameraPos.xyz - i.worldPos);

    // Ambient (hemisphere-ish) + emissive.
    float3 color = albedo * ambient.rgb * (0.55 + 0.65 * saturate(N.y * 0.5 + 0.5)) * (1.0 - metal * 0.6);
    color += emissiveTex.Sample(materialSampler, i.uv).rgb * emissive.rgb;

    // Sun.
    float3 sunL = normalize(-sunDirection.xyz);
    float sunShadow = ShadowFactor(i.shadowPos, saturate(dot(N, sunL)));
    color += DirectLight(N, V, sunL, sunColor.rgb * sunColor.a * sunShadow,
                         albedo, rough, metal, specTint);

    // Omni lights (physical falloff, smooth radius window).
    for (uint n = 0; n < omniCount; ++n) {
        float3 toLight = omni[n].posRadius.xyz - i.worldPos;
        float dist = length(toLight);
        float radius = omni[n].posRadius.w;
        float window = saturate(1.0 - pow(dist / radius, 4.0));
        float att = window * window / (dist * dist + 1.0);
        color += DirectLight(N, V, toLight / max(dist, 1e-4),
                             omni[n].color.rgb * omni[n].color.a * att,
                             albedo, rough, metal, specTint);
    }
    // Spot lights.
    for (uint n = 0; n < spotCount; ++n) {
        float3 toLight = spot[n].posRadius.xyz - i.worldPos;
        float dist = length(toLight);
        float3 L = toLight / max(dist, 1e-4);
        float radius = spot[n].posRadius.w;
        float window = saturate(1.0 - pow(dist / radius, 4.0));
        float cone = smoothstep(spot[n].dirCos.w, spot[n].params.x,
                                dot(-L, normalize(spot[n].dirCos.xyz)));
        float att = window * window * cone / (dist * dist + 1.0);
        color += DirectLight(N, V, L,
                             spot[n].color.rgb * spot[n].color.a * att,
                             albedo, rough, metal, specTint);
    }

    // Linear fog (fogParams.x = start, .y = end; end<=start disables).
    if (fogParams.y > fogParams.x) {
        float dist = length(cameraPos.xyz - i.worldPos);
        float f = saturate((dist - fogParams.x) / (fogParams.y - fogParams.x));
        f = f * f * (3.0 - 2.0 * f); // aerial perspective, soft onset
        color = lerp(color, fogColor.rgb, f);
    }
    return float4(color, alpha); // HDR linear; post.h tonemaps
}
)";
}

inline std::string litHlsl() {
    return std::string(commonHlsl()) + R"(
VSOut VSMain(VSIn i) {
    float3 worldPos = mul(float4(i.pos, 1.0), world).xyz;
    float3 worldNormal = mul(i.normal, (float3x3)worldInvTranspose);
    float3 worldTangent = mul(i.tangent.xyz, (float3x3)world);
    return FinishVertex(worldPos, worldNormal,
                        float4(worldTangent, i.tangent.w), i.uv);
}
)" + litPsHlsl();
}

// Skinned: bone matrices in b4 already include character world transform
// (and the Z-up -> Y-up conversion), so ObjectCB is unused here.
inline std::string skinnedHlsl() {
    return std::string(commonHlsl()) + R"(
cbuffer SkinCB : register(b4) { float4x4 bones[128]; };
struct SkinnedVSIn {
    float3 pos : POSITION; float3 normal : NORMAL;
    float2 uv : TEXCOORD0; float4 tangent : TANGENT;
    uint4 boneIndex : BLENDINDICES; float4 boneWeight : BLENDWEIGHT;
};
VSOut VSMain(SkinnedVSIn i) {
    float wSum = max(dot(i.boneWeight, 1.0), 1e-6);
    float4 weights = i.boneWeight / wSum;
    float3 worldPos = 0.0; float3 worldNormal = 0.0; float3 worldTangent = 0.0;
    [unroll] for (int n = 0; n < 4; ++n) {
        float4x4 bone = bones[i.boneIndex[n]];
        worldPos     += mul(float4(i.pos, 1.0), bone).xyz * weights[n];
        worldNormal  += mul(i.normal, (float3x3)bone) * weights[n];
        worldTangent += mul(i.tangent.xyz, (float3x3)bone) * weights[n];
    }
    return FinishVertex(worldPos, worldNormal,
                        float4(worldTangent, i.tangent.w), i.uv);
}
)" + litPsHlsl();
}

// Unlit textured (lobby backdrop, debug, emissive props). Same VS as lit.
inline std::string unlitHlsl() {
    return std::string(commonHlsl()) + R"(
VSOut VSMain(VSIn i) {
    float3 worldPos = mul(float4(i.pos, 1.0), world).xyz;
    return FinishVertex(worldPos, i.normal, i.tangent, i.uv);
}
float4 PSMain(VSOut i) : SV_Target {
    float4 c = baseColorTex.Sample(materialSampler, i.uv) * baseColor;
    if (alphaTest > 0.5 && c.a < alphaCutoff) discard;
    c.rgb += emissiveTex.Sample(materialSampler, i.uv).rgb * emissive.rgb;
    return c;
}
)";
}

// Sky gradient + sun disc. Fullscreen triangle, depth = far plane;
// draw first with depth-write off, depth func LESS_EQUAL.
inline const char* skyHlsl() {
    return R"(
cbuffer SkyCB : register(b2) {
    float4x4 invViewProj;
    float4 sunDirection;   // xyz toward scene (same as LightingCB)
    float4 zenithColor; float4 horizonColor; float4 groundColor;
    float4 sunColor;       // rgb, a = disc intensity
    float4 cameraPos;
};
struct VSOut { float4 pos : SV_Position; float2 ndc : TEXCOORD0; };
VSOut VSMain(uint id : SV_VertexID) {
    VSOut o;
    float2 uv = float2((id << 1) & 2, id & 2);
    o.ndc = uv * float2(2, -2) + float2(-1, 1);
    o.pos = float4(o.ndc, 1.0, 1.0); // far plane
    return o;
}
float4 PSMain(VSOut i) : SV_Target {
    float4 farPoint = mul(float4(i.ndc, 1.0, 1.0), invViewProj);
    float3 dir = normalize(farPoint.xyz / farPoint.w - cameraPos.xyz);
    float h = dir.y;
    float3 color = h >= 0.0
        ? lerp(horizonColor.rgb, zenithColor.rgb, pow(saturate(h), 0.55))
        : lerp(horizonColor.rgb, groundColor.rgb, pow(saturate(-h), 0.7));
    float sunAmount = saturate(dot(dir, normalize(-sunDirection.xyz)));
    color += sunColor.rgb * (pow(sunAmount, 350.0) * sunColor.a   // disc
                             + pow(sunAmount, 8.0) * 0.18);       // glow
    return float4(color, 1.0);
}
)";
}

// UI quad: pixel-space position, uv, vertex color; texture t0 * color.
// Drawn after post, alpha-blended, depth off (renderer sets states).
inline const char* uiHlsl() {
    return R"(
cbuffer UiCB : register(b0) { float4 viewport; }; // xy size, zw 1/size
Texture2D uiTex : register(t0);
SamplerState uiSampler : register(s0);
struct VSIn { float2 pos : POSITION; float2 uv : TEXCOORD0; float4 color : COLOR; };
struct VSOut { float4 pos : SV_Position; float2 uv : TEXCOORD0; float4 color : COLOR; };
VSOut VSMain(VSIn i) {
    VSOut o;
    float2 ndc = i.pos * viewport.zw * float2(2, -2) + float2(-1, 1);
    o.pos = float4(ndc, 0.0, 1.0);
    o.uv = i.uv;
    o.color = i.color;
    return o;
}
float4 PSMain(VSOut i) : SV_Target {
    return uiTex.Sample(uiSampler, i.uv) * i.color;
}
)";
}

// SDF text: same VS/vertex layout as uiHlsl, pixel shader turns the
// atlas distance (0.5 = glyph edge) into anti-aliased coverage.
// fwidth keeps the edge ~1px at any size/zoom; the slight negative
// bias keeps small HUD text from thinning out.
inline const char* uiSdfHlsl() {
    return R"(
cbuffer UiCB : register(b0) { float4 viewport; };
Texture2D uiTex : register(t0);
SamplerState uiSampler : register(s0);
struct VSIn { float2 pos : POSITION; float2 uv : TEXCOORD0; float4 color : COLOR; };
struct VSOut { float4 pos : SV_Position; float2 uv : TEXCOORD0; float4 color : COLOR; };
VSOut VSMain(VSIn i) {
    VSOut o;
    float2 ndc = i.pos * viewport.zw * float2(2, -2) + float2(-1, 1);
    o.pos = float4(ndc, 0.0, 1.0);
    o.uv = i.uv;
    o.color = i.color;
    return o;
}
float4 PSMain(VSOut i) : SV_Target {
    float dist = uiTex.Sample(uiSampler, i.uv).r;
    float w = max(fwidth(dist) * 0.75, 1e-4);
    float alpha = smoothstep(0.5 - w, 0.5 + w, dist + 0.02);
    if (alpha * i.color.a < 0.004) discard;
    return float4(i.color.rgb, i.color.a * alpha);
}
)";
}

inline const std::vector<VertexAttrib>& skinnedAttribs() {
    static const std::vector<VertexAttrib> a = {
        {"POSITION",     0, DXGI_FORMAT_R32G32B32_FLOAT,    0},
        {"NORMAL",       0, DXGI_FORMAT_R32G32B32_FLOAT,    12},
        {"TEXCOORD",     0, DXGI_FORMAT_R32G32_FLOAT,       24},
        {"TANGENT",      0, DXGI_FORMAT_R32G32B32A32_FLOAT, 32},
        {"BLENDINDICES", 0, DXGI_FORMAT_R8G8B8A8_UINT,      48},
        {"BLENDWEIGHT",  0, DXGI_FORMAT_R32G32B32A32_FLOAT, 52},
    };
    return a;
}
inline const std::vector<VertexAttrib>& uiAttribs() {
    static const std::vector<VertexAttrib> a = {
        {"POSITION", 0, DXGI_FORMAT_R32G32_FLOAT,       0},
        {"TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT,       8},
        {"COLOR",    0, DXGI_FORMAT_R32G32B32A32_FLOAT, 16},
    };
    return a;
}

// Fullscreen-triangle program (sky): no input layout, like post.h.
inline bool buildFullscreenProgram(ID3D11Device* dev, const char* hlsl,
                                   ShaderProgram& out, std::string* error) {
    auto vs = compileHlsl(hlsl, "VSMain", "vs_5_0", error);
    auto ps = compileHlsl(hlsl, "PSMain", "ps_5_0", error);
    if (!vs || !ps) return false;
    if (FAILED(dev->CreateVertexShader(vs->GetBufferPointer(),
                                       vs->GetBufferSize(), nullptr, &out.vs)))
        return false;
    return SUCCEEDED(dev->CreatePixelShader(ps->GetBufferPointer(),
                                            ps->GetBufferSize(), nullptr, &out.ps));
}

// All built-in programs, compiled once at renderer init.
struct BuiltinShaders {
    ShaderProgram lit, skinned, unlit, sky, ui, uiSdf;

    bool build(ID3D11Device* dev, std::string* error = nullptr) {
        return lit.build(dev, litHlsl(), standardAttribs(), sizeof(Vertex), error) &&
               skinned.build(dev, skinnedHlsl(), skinnedAttribs(),
                             sizeof(SkinnedVertex), error) &&
               unlit.build(dev, unlitHlsl(), standardAttribs(), sizeof(Vertex), error) &&
               buildFullscreenProgram(dev, skyHlsl(), sky, error) &&
               ui.build(dev, uiHlsl(), uiAttribs(), 32, error) &&
               uiSdf.build(dev, uiSdfHlsl(), uiAttribs(), 32, error);
    }
};

} // namespace ne::render
