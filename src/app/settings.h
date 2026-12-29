// settings.h - player-facing settings, backed by ne::Config vars.
//
// Settings is a plain value struct: the settings screen edits the fields,
// Load() pulls them out of a Config (after Config::LoadFile) and Store()
// writes them back as archived vars so Config::SaveArchived persists them
// to the config file. Nothing here touches the window/renderer/audio
// directly; the app applies the values (fullscreen, vsync, volumes, ...)
// and re-applies after the settings screen changes them.
//
// Config keys (all archived on Store):
//   input.mouseSensitivity  degrees per mouse count   0.01..1.0
//   input.invertX           invert mouse look X       0/1
//   input.invertY           invert mouse look Y       0/1
//   game.fov                vertical FOV, degrees     60..110
//   audio.masterVolume      0..1
//   audio.musicVolume       0..1
//   audio.sfxVolume         0..1
//   audio.weaponsVolume     0..1
//   audio.uiVolume          0..1
//   window.fullscreen       0/1
//   render.vsync            0/1
//   render.quality          0 Low, 1 Medium, 2 High, 3 Ultra, 4 Custom
//   render.shadowQuality    0 Off .. 4 Ultra (core/graphics_quality.h)
//   render.ssao             0 Off, 1 Lite, 2 High
//   render.bloom / render.bloomIntensity          0/1, 0..1
//   render.motionBlur / render.motionBlurStrength 0/1, 0..1
//   render.resolutionScale  0.5..1.5 of output size
//   render.showFrameStats   0/1 (F4 overlay)
#pragma once

#include "../core/engine.h" // Config
#include "../core/graphics_quality.h"

namespace ne::app {

struct Settings {
    float mouseSensitivity = 0.11f;
    bool invertX = false;
    bool invertY = false;
    float fov = 75.0f;
    float masterVolume = 0.9f;
    float musicVolume = 0.7f;
    float sfxVolume = 0.9f;
    float weaponsVolume = 1.0f;
    float uiVolume = 0.8f;
    bool fullscreen = false;
    bool vsync = true;
    int quality = 2; // preset: 0 Low, 1 Medium, 2 High, 3 Ultra, 4 Custom
    // Individual graphics fields; quality mirrors graphics.preset.
    // Editing one marks the preset Custom (see GraphicsQuality).
    ne::GraphicsQuality graphics;

    // Reads every key from config; keys that are missing or unparsable
    // keep the field's current value (so defaults/pre-seeded values
    // survive a partial config file). Result is clamped.
    void Load(const ne::Config& config);

    // Writes every key to config as an archived var. The stored values
    // are clamped; *this is not modified.
    void Store(ne::Config& config) const;

    // Clamps every field to its valid range. Non-finite floats (NaN/inf,
    // e.g. from a hand-edited config or a broken slider) reset to the
    // field's default rather than propagating.
    void ClampAll();

    // Apply a quality preset (0..3) to the individual graphics
    // fields and mirror it into quality. Applied live by the app;
    // only MSAA (below) waits for the next launch.
    void ApplyQualityPreset(int preset);

    // MSAA sample count implied by the preset: Low/Medium 1 (off),
    // High/Custom 4, Ultra 8. Baked into the swapchain at device
    // creation, so a preset change applies it on next launch.
    int MsaaSamples() const;

    // "Low" / "Medium" / "High" / "Ultra" / "Custom".
    const char* QualityName() const;
};

} // namespace ne::app
