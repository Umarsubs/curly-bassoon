// environment.h - day/night cycle + weather for a match (and the
// lobby showcase, which runs the same clock so PLAY starts at the
// time the lobby was showing). Z-up, metres, hours 0..24.
//
// Config (wired in lobby_app / engine defaults):
//   game.timeOfDay   start hour, 0..24 (default 10.5, late morning)
//   game.dayLength   seconds per full 24 h cycle (default 1200 =
//                    20 min; 0 or negative = frozen clock)
//   game.weather     clear | overcast | rain | storm | fog
//
// The Environment owns no renderer/audio state: Tick(dt) advances
// the clock + weather and recomputes an EnvironmentState snapshot
// (sun/moon direction + colour, sky/ambient/fog colours, fog
// density, wind, rain intensity, night factor) that the map draw
// path copies into the renderer's lighting/sky constants. Wind is
// fed to the parachute (drop.h) and simulated projectiles
// (weapon.h) so weather is felt, not just seen. Rain particles are
// simulated here (camera-centred box, wrap-around) and drawn as
// streaks by the map GPU scene; the rain/wind loops live in the
// synth bank (audio/synth.h) and are volume-driven from
// rainIntensity / windSpeed by the app.
#pragma once

#include <core/math.h>

#include <cstdint>
#include <string>
#include <vector>

namespace ne::game {

enum class WeatherKind : uint8_t { Clear, Overcast, Rain, Storm, Fog };

// "clear|overcast|rain|storm|fog" (case-insensitive, a few aliases:
// sunny/cloudy/thunder). Unknown text keeps the fallback.
WeatherKind ParseWeather(const std::string& text,
                         WeatherKind fallback = WeatherKind::Clear);
const char* WeatherName(WeatherKind kind); // lowercase config name

struct EnvironmentConfig {
    float timeOfDay = 10.5f;    // start hour 0..24
    float dayLengthSec = 1200.0f; // full cycle; <=0 = frozen
    WeatherKind weather = WeatherKind::Clear;
    uint32_t seed = 0xE17A11u;  // wind veer / lightning rolls
};

// Everything the renderer + gameplay need for one frame. Colours
// are linear-ish RGB in Color (a unused), matching the values the
// map draw path used to hard-code for a warm afternoon, so the
// default 10:30 clear sky looks like the old fixed lighting.
struct EnvironmentState {
    float timeOfDay = 10.5f;      // hours, wraps 0..24
    float sunElevationDeg = 45.0f; // + above horizon, - below
    float sunAzimuthDeg = 0.0f;    // toward the sun, CCW from +X
    // Direction the directional light travels (toward the scene,
    // Z-up). Day: from the sun. Night: from the moon (opposite
    // side of the sky), so shadows/highlights stay coherent and
    // the sky disc drawn along -direction reads as the moon.
    Vec3 lightDirection{0.4f, 0.3f, -0.85f};
    Color lightColor{1.25f, 1.15f, 1.0f, 1.0f}; // sun / moon tint
    float lightIntensity = 1.1f;  // 0 at deep dusk, ~1.1 noon
    float discIntensity = 6.0f;   // sky sun/moon disc brightness
    Color ambient{0.20f, 0.23f, 0.28f, 1.0f};
    Color zenith{0.18f, 0.32f, 0.55f, 1.0f};
    Color horizon{0.62f, 0.68f, 0.75f, 1.0f};
    Color ground{0.16f, 0.14f, 0.12f, 1.0f};
    Color fogColor{0.55f, 0.62f, 0.72f, 1.0f};
    // 0 = crystal clear .. 1 = pea soup. The draw path turns this
    // into fog start/end against the map diagonal (visibility).
    float fogDensity01 = 0.08f;
    float dayFactor = 1.0f;   // 1 full day, 0 full night
    float nightFactor = 0.0f; // drives town/building night lights
    float duskFactor = 0.0f;  // peaks at sunrise/sunset
    WeatherKind weather = WeatherKind::Clear;
    float cloudCover01 = 0.1f;
    float rainIntensity01 = 0.0f; // 0 dry, ~0.65 rain, 1 storm
    Vec3 wind{};                  // m/s, horizontal (z = 0)
    float windSpeed = 0.0f;       // |wind|, gusting
    float windDirectionDeg = 0.0f; // direction wind blows toward
    float lightning01 = 0.0f;     // storm flash, decays in ~0.3 s
};

class Environment {
public:
    EnvironmentConfig cfg;

    Environment() { Reset(cfg); }
    explicit Environment(const EnvironmentConfig& config) {
        Reset(config);
    }

    // (Re)start the clock at cfg.timeOfDay with cfg.weather.
    void Reset(const EnvironmentConfig& config);
    // Advance clock + weather by dt seconds of match time. The
    // clock runs during the drop, driving and editor alike; the
    // session ticks this every frame while in-map.
    void Tick(float dt);

    const EnvironmentState& State() const { return state_; }
    float TimeOfDay() const { return state_.timeOfDay; }
    // Jump the clock (editor F3 / layout load); wraps into 0..24.
    void SetTimeOfDay(float hours);
    // Switch weather live (editor F2); wind/rain/fog ease toward
    // the new preset over a few seconds instead of snapping.
    // snap=true settles blends immediately (layout load, lobby
    // clock hand-off) instead of easing over a few seconds.
    void SetWeather(WeatherKind kind, bool snap = false);
    WeatherKind Weather() const { return cfg.weather; }
    // True once per lightning strike (storm only); the session
    // turns this into a thunder sound event. Consuming read.
    bool ConsumeLightningStrike() {
        bool struck = strikePending_;
        strikePending_ = false;
        return struck;
    }
    // "18:42" for the HUD clock.
    std::string ClockText() const;

private:
    void Recompute();
    float Rand01();

    EnvironmentState state_;
    float elapsed_ = 0.0f;       // weather clock (gusts/veer)
    float rainBlend_ = 0.0f;     // eased rain intensity
    float cloudBlend_ = 0.1f;    // eased cloud cover
    float windBlend_ = 1.2f;     // eased base wind speed
    float fogBlend_ = 0.08f;     // eased weather fog density
    float lightning_ = 0.0f;
    float strikeTimer_ = 6.0f;   // seconds to next possible strike
    bool strikePending_ = false;
    uint32_t rngState_ = 0xE17A11u;
};

// ---- rain particles --------------------------------------------------
// Camera-centred streaks: a fixed pool in a box around the camera,
// falling at terminal speed + wind drift, wrapping top/bottom and
// sides so the shower follows the player across the island. The
// pool is simulated headless (tests step it); the GPU scene draws
// the first ActiveCount() as thin stretched boxes along velocity.
struct RainDrop {
    Vec3 position;
    Vec3 velocity; // m/s, mostly -Z plus wind
    float length = 0.55f; // streak length, metres
};

class RainSystem {
public:
    static constexpr int kCapacity = 1100;
    static constexpr float kBoxHalfXY = 34.0f; // shower footprint
    static constexpr float kBoxHeight = 30.0f;

    RainSystem() { Reset(0x9A17u); }
    void Reset(uint32_t seed);
    // intensity01 scales how many of the pool are active (and how
    // fast they fall); centre is the camera eye. No rain = no work.
    void Tick(float dt, Vec3 centre, Vec3 wind, float intensity01);
    const std::vector<RainDrop>& Drops() const { return drops_; }
    int ActiveCount() const { return activeCount_; }

private:
    float Rand01();
    std::vector<RainDrop> drops_;
    int activeCount_ = 0;
    uint32_t rngState_ = 0x9A17u;
    bool seeded_ = false; // pool scattered around first centre
};

} // namespace ne::game
