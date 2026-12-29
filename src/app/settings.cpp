// settings.cpp - see settings.h.
#include "settings.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>

namespace ne::app {
namespace {

// Clamp to [lo, hi]; a non-finite value resets to fallback (the default).
float ClampFloat(float value, float lo, float hi, float fallback) {
    return std::isfinite(value) ? std::clamp(value, lo, hi) : fallback;
}

int ClampQuality(int quality) { return std::clamp(quality, 0, 4); }

// Short, human-editable float text ("0.11", "75", "0.9") that still
// round-trips exactly: use the lowest precision (6..9 significant
// digits) whose text parses back to the same float, so a sensitivity
// typed as 0.1234567 is stored as "0.1234567", not "0.123457".
std::string FormatFloat(float value) {
    char buf[64] = {};
    for (int precision = 6; precision <= 9; ++precision) {
        std::snprintf(buf, sizeof(buf), "%.*g", precision, (double)value);
        if (std::strtof(buf, nullptr) == value) break;
    }
    return buf;
}

} // namespace

void Settings::ClampAll() {
    const Settings defaults;
    mouseSensitivity = ClampFloat(mouseSensitivity, 0.01f, 1.0f,
                                  defaults.mouseSensitivity);
    fov = ClampFloat(fov, 60.0f, 110.0f, defaults.fov);
    masterVolume = ClampFloat(masterVolume, 0.0f, 1.0f, defaults.masterVolume);
    musicVolume = ClampFloat(musicVolume, 0.0f, 1.0f, defaults.musicVolume);
    sfxVolume = ClampFloat(sfxVolume, 0.0f, 1.0f, defaults.sfxVolume);
    weaponsVolume = ClampFloat(weaponsVolume, 0.0f, 1.0f,
                               defaults.weaponsVolume);
    uiVolume = ClampFloat(uiVolume, 0.0f, 1.0f, defaults.uiVolume);
    quality = ClampQuality(quality);
    graphics.ClampAll();
    graphics.preset = quality; // mirror stays in sync
}

void Settings::ApplyQualityPreset(int preset) {
    graphics.ApplyPreset(preset);
    quality = graphics.preset;
}

void Settings::Load(const ne::Config& config) {
    // Current field values are the fallbacks: missing/unparsable keys
    // leave them untouched (Config::Get* already guards bad numbers).
    mouseSensitivity =
        config.GetFloat("input.mouseSensitivity", mouseSensitivity);
    invertX = config.GetBool("input.invertX", invertX);
    invertY = config.GetBool("input.invertY", invertY);
    fov = config.GetFloat("game.fov", fov);
    masterVolume = config.GetFloat("audio.masterVolume", masterVolume);
    musicVolume = config.GetFloat("audio.musicVolume", musicVolume);
    sfxVolume = config.GetFloat("audio.sfxVolume", sfxVolume);
    weaponsVolume = config.GetFloat("audio.weaponsVolume", weaponsVolume);
    uiVolume = config.GetFloat("audio.uiVolume", uiVolume);
    fullscreen = config.GetBool("window.fullscreen", fullscreen);
    vsync = config.GetBool("render.vsync", vsync);
    quality = ClampQuality(config.GetInt("render.quality", quality));
    // Seed individual fields from the preset, then let any stored
    // individual keys override (a config with only render.quality
    // still gets that preset's full table).
    const bool overlay = graphics.showFrameStats;
    graphics.ApplyPreset(quality == 4 ? 2 : quality);
    graphics.showFrameStats = overlay;
    // Only keys actually present override the preset seed.
    auto has = [&](const char* key) { return !config.Get(key).empty(); };
    if (has("render.shadowQuality"))
        graphics.shadowQuality =
            config.GetInt("render.shadowQuality", graphics.shadowQuality);
    if (has("render.ssao"))
        graphics.ssao = config.GetInt("render.ssao", graphics.ssao);
    if (has("render.bloom"))
        graphics.bloom = config.GetBool("render.bloom", graphics.bloom);
    if (has("render.bloomIntensity"))
        graphics.bloomIntensity = config.GetFloat(
            "render.bloomIntensity", graphics.bloomIntensity);
    if (has("render.motionBlur"))
        graphics.motionBlur =
            config.GetBool("render.motionBlur", graphics.motionBlur);
    if (has("render.motionBlurStrength"))
        graphics.motionBlurStrength = config.GetFloat(
            "render.motionBlurStrength", graphics.motionBlurStrength);
    if (has("render.resolutionScale"))
        graphics.resolutionScale = config.GetFloat(
            "render.resolutionScale", graphics.resolutionScale);
    if (has("render.showFrameStats"))
        graphics.showFrameStats = config.GetBool(
            "render.showFrameStats", graphics.showFrameStats);
    graphics.ClampAll();
    // Hand-edited individual values that no longer match the named
    // preset are Custom, whatever render.quality claims.
    if (quality <= 3 && !graphics.MatchesPreset(quality)) quality = 4;
    graphics.preset = quality;
    ClampAll();
}

void Settings::Store(ne::Config& config) const {
    Settings clamped = *this;
    clamped.ClampAll();
    config.Set("input.mouseSensitivity",
               FormatFloat(clamped.mouseSensitivity), true);
    config.Set("input.invertX", clamped.invertX ? "1" : "0", true);
    config.Set("input.invertY", clamped.invertY ? "1" : "0", true);
    config.Set("game.fov", FormatFloat(clamped.fov), true);
    config.Set("audio.masterVolume", FormatFloat(clamped.masterVolume), true);
    config.Set("audio.musicVolume", FormatFloat(clamped.musicVolume), true);
    config.Set("audio.sfxVolume", FormatFloat(clamped.sfxVolume), true);
    config.Set("audio.weaponsVolume", FormatFloat(clamped.weaponsVolume),
               true);
    config.Set("audio.uiVolume", FormatFloat(clamped.uiVolume), true);
    config.Set("window.fullscreen", clamped.fullscreen ? "1" : "0", true);
    config.Set("render.vsync", clamped.vsync ? "1" : "0", true);
    config.Set("render.quality", std::to_string(clamped.quality), true);
    const auto& g = clamped.graphics;
    config.Set("render.shadowQuality", std::to_string(g.shadowQuality),
               true);
    config.Set("render.ssao", std::to_string(g.ssao), true);
    config.Set("render.bloom", g.bloom ? "1" : "0", true);
    config.Set("render.bloomIntensity", FormatFloat(g.bloomIntensity),
               true);
    config.Set("render.motionBlur", g.motionBlur ? "1" : "0", true);
    config.Set("render.motionBlurStrength",
               FormatFloat(g.motionBlurStrength), true);
    config.Set("render.resolutionScale",
               FormatFloat(g.resolutionScale), true);
    config.Set("render.showFrameStats", g.showFrameStats ? "1" : "0",
               true);
}

int Settings::MsaaSamples() const {
    GraphicsQuality g = graphics;
    g.preset = ClampQuality(quality);
    return g.MsaaSamples();
}

const char* Settings::QualityName() const {
    return GraphicsPresetName(ClampQuality(quality));
}

} // namespace ne::app
