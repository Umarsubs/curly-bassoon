// lighting.h - sun/omni/spot lights + the HLSL constant layout.
// Mirrors cbuffer LightingCB (register b3). Keep in sync with lighting.hlsl.
#pragma once

#include <cstdint>
#include <cmath>
#include "shader.h"

namespace ne::render {

inline constexpr uint32_t kMaxOmniLights = 32;
inline constexpr uint32_t kMaxSpotLights = 16;

struct SunLight {
    float direction[4] = {-0.5f, -0.8f, 0.3f, 0.0f}; // xyz = toward scene
    float color[4]     = {1.2f, 1.15f, 1.05f, 1.0f}; // rgb * intensity in a
};

struct OmniLight {
    float posRadius[4] = {0, 0, 0, 10.0f};  // xyz pos, w radius
    float color[4]     = {1, 1, 1, 1};      // rgb, a intensity
};

struct SpotLight {
    float posRadius[4] = {0, 0, 0, 20.0f};
    float dirCos[4]    = {0, -1, 0, 0.8f};  // xyz dir, w cos(outer angle)
    float color[4]     = {1, 1, 1, 1};
    float params[4]    = {0.9f, 0, 0, 0};   // x cos(inner angle)
};

struct LightingConstants {
    SunLight  sun;
    float     ambient[4] = {0.12f, 0.13f, 0.16f, 1.0f}; // sky ambient
    float     fogColor[4] = {0.55f, 0.62f, 0.72f, 1.0f};
    float     fogParams[4] = {50.0f, 800.0f, 0.0f, 0.0f}; // start, end
    OmniLight omni[kMaxOmniLights];
    SpotLight spot[kMaxSpotLights];
    uint32_t  omniCount = 0;
    uint32_t  spotCount = 0;
    uint32_t  pad[2] = {0, 0};
};

struct Lighting {
    LightingConstants constants;
    ConstantBuffer<LightingConstants> cb;

    bool create(ID3D11Device* dev) { return cb.create(dev); }

    void setSun(float dx, float dy, float dz,
                float r, float g, float b, float intensity) {
        float len = std::sqrt(dx*dx + dy*dy + dz*dz);
        if (len > 1e-6f) { dx /= len; dy /= len; dz /= len; }
        constants.sun.direction[0] = dx; constants.sun.direction[1] = dy;
        constants.sun.direction[2] = dz;
        constants.sun.color[0] = r; constants.sun.color[1] = g;
        constants.sun.color[2] = b;
        // BRDF diffuse is albedo/PI; authored env intensity ~1.2
        // needs physical scale or CoD albedo renders muddy/flat.
        constants.sun.color[3] = intensity * 3.2f;
    }

    bool addOmni(const float pos[3], float radius,
                 float r, float g, float b, float intensity) {
        if (constants.omniCount >= kMaxOmniLights) return false;
        auto& l = constants.omni[constants.omniCount++];
        l.posRadius[0] = pos[0]; l.posRadius[1] = pos[1];
        l.posRadius[2] = pos[2]; l.posRadius[3] = radius;
        l.color[0] = r; l.color[1] = g; l.color[2] = b; l.color[3] = intensity;
        return true;
    }

    bool addSpot(const float pos[3], const float dir[3], float radius,
                 float innerDeg, float outerDeg,
                 float r, float g, float b, float intensity) {
        if (constants.spotCount >= kMaxSpotLights) return false;
        auto& l = constants.spot[constants.spotCount++];
        l.posRadius[0] = pos[0]; l.posRadius[1] = pos[1];
        l.posRadius[2] = pos[2]; l.posRadius[3] = radius;
        float len = std::sqrt(dir[0]*dir[0] + dir[1]*dir[1] + dir[2]*dir[2]);
        if (len > 1e-6f) {
            l.dirCos[0] = dir[0]/len; l.dirCos[1] = dir[1]/len; l.dirCos[2] = dir[2]/len;
        }
        const float kDeg = 3.14159265f / 180.0f;
        l.dirCos[3] = std::cos(outerDeg * kDeg);
        l.params[0] = std::cos(innerDeg * kDeg);
        l.color[0] = r; l.color[1] = g; l.color[2] = b; l.color[3] = intensity;
        return true;
    }

    void clearDynamic() { constants.omniCount = 0; constants.spotCount = 0; }

    void bind(ID3D11DeviceContext* ctx) {
        cb.update(ctx, constants);
        cb.bindPS(ctx, 3);
    }
};

} // namespace ne::render
