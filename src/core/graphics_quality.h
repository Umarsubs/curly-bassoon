// graphics_quality.h - graphics quality preset + individual effect
// settings, shared by the settings screen (lobby), persistence
// (app/settings) and the DX11 renderer. Pure data + derived values,
// no renderer dependency, so presets/clamping are unit-testable.
//
// Presets (quality): 0 Low, 1 Medium, 2 High, 3 Ultra, 4 Custom.
// Applying a preset overwrites every individual field below (but not
// FOV / the FPS overlay, which are player prefs, not quality).
// Editing any individual field marks the preset Custom (4); the
// values themselves stay exactly as edited. Everything here is
// applied live by the renderer except MSAA sample count, which is
// baked into the swapchain at device creation (next launch).
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace ne {

struct GraphicsQuality {
    int preset = 2;        // 0 Low 1 Medium 2 High 3 Ultra 4 Custom
    int shadowQuality = 3; // 0 Off 1 Low 2 Medium 3 High 4 Ultra
    int ssao = 1;          // 0 Off 1 Lite 2 High (depth SSAO + contact)
    bool bloom = true;
    float bloomIntensity = 0.35f;    // 0..1 composite strength
    bool motionBlur = false;         // camera-velocity reprojection
    float motionBlurStrength = 0.5f; // 0..1 shutter fraction
    float resolutionScale = 1.0f;    // 0.5..1.5 of output size
    bool showFrameStats = false;     // F4 overlay (persisted pref)

    static constexpr int kPresetCustom = 4;

    void ClampAll() {
        const GraphicsQuality d;
        preset = std::clamp(preset, 0, kPresetCustom);
        shadowQuality = std::clamp(shadowQuality, 0, 4);
        ssao = std::clamp(ssao, 0, 2);
        bloomIntensity = ClampFloat(bloomIntensity, 0.0f, 1.0f,
                                    d.bloomIntensity);
        motionBlurStrength = ClampFloat(motionBlurStrength, 0.0f, 1.0f,
                                        d.motionBlurStrength);
        resolutionScale = ClampFloat(resolutionScale, 0.5f, 1.5f,
                                     d.resolutionScale);
    }

    // Overwrite the individual fields from a preset table (0..3;
    // out-of-range clamps, Custom keeps current values). FOV and
    // showFrameStats are deliberately untouched.
    void ApplyPreset(int p) {
        p = std::clamp(p, 0, kPresetCustom);
        if (p == kPresetCustom) { preset = p; ClampAll(); return; }
        //          shadow ssao bloom bInt  mBlur mInt  resScale
        static const struct {
            int shadow, ssao; bool bloom; float bloomI;
            bool motionBlur; float motionI; float resScale;
        } kTable[4] = {
            {1, 0, false, 0.25f, false, 0.5f, 0.75f}, // Low
            {2, 1, true,  0.25f, false, 0.5f, 0.85f}, // Medium
            {3, 1, true,  0.35f, false, 0.5f, 1.00f}, // High
            {4, 2, true,  0.45f, true,  0.5f, 1.00f}, // Ultra
        };
        const auto& t = kTable[p];
        preset = p;
        shadowQuality = t.shadow;
        ssao = t.ssao;
        bloom = t.bloom;
        bloomIntensity = t.bloomI;
        motionBlur = t.motionBlur;
        motionBlurStrength = t.motionI;
        resolutionScale = t.resScale;
        ClampAll();
    }

    // True when the individual fields still equal preset p's table
    // (used to detect a hand-edited config drifting from its preset).
    bool MatchesPreset(int p) const {
        if (p < 0 || p > 3) return false;
        GraphicsQuality want;
        want.ApplyPreset(p);
        auto nearEq = [](float a, float b) { return std::fabs(a - b) < 1e-4f; };
        return shadowQuality == want.shadowQuality && ssao == want.ssao &&
               bloom == want.bloom &&
               nearEq(bloomIntensity, want.bloomIntensity) &&
               motionBlur == want.motionBlur &&
               nearEq(motionBlurStrength, want.motionBlurStrength) &&
               nearEq(resolutionScale, want.resolutionScale);
    }

    // Individual edit -> the preset no longer describes the values.
    void MarkCustom() { preset = kPresetCustom; }

    bool operator==(const GraphicsQuality& o) const {
        return preset == o.preset && shadowQuality == o.shadowQuality &&
               ssao == o.ssao && bloom == o.bloom &&
               bloomIntensity == o.bloomIntensity &&
               motionBlur == o.motionBlur &&
               motionBlurStrength == o.motionBlurStrength &&
               resolutionScale == o.resolutionScale &&
               showFrameStats == o.showFrameStats;
    }
    bool operator!=(const GraphicsQuality& o) const { return !(*this == o); }

    // ---- derived renderer values ------------------------------------
    bool ShadowsEnabled() const { return shadowQuality > 0; }
    uint32_t ShadowMapSize() const {
        switch (std::clamp(shadowQuality, 0, 4)) {
            case 0: return 0;    // off: no shadow pass at all
            case 1: return 512;
            case 2: return 1024;
            case 4: return 4096;
            default: return 2048;
        }
    }
    // PCF kernel radius in shadow texels (0 = single tap).
    int ShadowPcfRadius() const {
        switch (std::clamp(shadowQuality, 0, 4)) {
            case 0: case 1: return 0;
            case 2: return 1;
            default: return 2; // High/Ultra: 5x5
        }
    }
    float ShadowStrength() const { return ShadowsEnabled() ? 1.0f : 0.0f; }
    // Depth bias grows as the map shrinks (texel covers more world).
    float ShadowDepthBias() const {
        switch (std::clamp(shadowQuality, 0, 4)) {
            case 1: return 0.004f;
            case 2: return 0.0025f;
            case 4: return 0.0008f;
            default: return 0.0015f;
        }
    }

    bool SsaoEnabled() const { return ssao > 0; }
    int SsaoSamples() const { return ssao >= 2 ? 16 : ssao == 1 ? 8 : 0; }
    // View-space radius in metres; the renderer scales it by the
    // scene's world units per metre (lobby cm, map m).
    float SsaoRadius() const { return ssao >= 2 ? 0.9f : 0.55f; }
    float SsaoIntensity() const { return ssao >= 2 ? 0.85f : 0.6f; }

    bool BloomEnabled() const { return bloom && bloomIntensity > 0.001f; }
    float BloomThreshold() const { return 1.0f; } // HDR luminance knee
    bool MotionBlurEnabled() const {
        return motionBlur && motionBlurStrength > 0.001f;
    }
    int MotionBlurSamples() const { return preset == 3 ? 12 : 8; }

    // MSAA from preset (device creation only). Custom keeps High's
    // unless the preset it drifted from is still recorded... it is
    // not, so Custom = 4, matching the old High default.
    int MsaaSamples() const {
        switch (std::clamp(preset, 0, kPresetCustom)) {
            case 0: case 1: return 1;
            case 3: return 8;
            default: return 4; // High / Custom
        }
    }

    // Internal render size for an output (window) size. Never below
    // 16px on a side, so a tiny window at 50% still renders.
    uint32_t RenderWidth(uint32_t outputW) const {
        return Scaled(outputW);
    }
    uint32_t RenderHeight(uint32_t outputH) const {
        return Scaled(outputH);
    }

private:
    static float ClampFloat(float v, float lo, float hi, float fallback) {
        return std::isfinite(v) ? std::clamp(v, lo, hi) : fallback;
    }
    uint32_t Scaled(uint32_t output) const {
        float scale = std::isfinite(resolutionScale)
                          ? std::clamp(resolutionScale, 0.5f, 1.5f)
                          : 1.0f;
        long v = std::lround((double)output * (double)scale);
        return (uint32_t)std::max<long>(16, v);
    }
};

inline const char* GraphicsPresetName(int preset) {
    switch (std::clamp(preset, 0, GraphicsQuality::kPresetCustom)) {
        case 0: return "Low";
        case 1: return "Medium";
        case 3: return "Ultra";
        case 4: return "Custom";
        default: return "High";
    }
}
inline const char* ShadowQualityName(int quality) {
    switch (std::clamp(quality, 0, 4)) {
        case 0: return "Off";
        case 1: return "Low";
        case 2: return "Medium";
        case 4: return "Ultra";
        default: return "High";
    }
}
inline const char* SsaoName(int ssao) {
    switch (std::clamp(ssao, 0, 2)) {
        case 0: return "Off";
        case 2: return "High";
        default: return "Lite";
    }
}

} // namespace ne
