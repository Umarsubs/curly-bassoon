// environment.cpp - see environment.h.
#include "environment.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace ne::game {
namespace {

std::string Lower(std::string s) {
    for (char& c : s)
        if (c >= 'A' && c <= 'Z') c = char(c - 'A' + 'a');
    return s;
}

float WrapHours(float h) {
    h = std::fmod(h, 24.0f);
    if (h < 0.0f) h += 24.0f;
    if (!std::isfinite(h)) h = 10.5f;
    return h;
}

Color LerpColor(Color a, Color b, float t) {
    return {Lerp(a.r, b.r, t), Lerp(a.g, b.g, t), Lerp(a.b, b.b, t),
            1.0f};
}
// Grey-ify + darken toward a weather tint (overcast/rain skies).
Color Weatherize(Color c, Color tint, float amount) {
    float grey = (c.r + c.g + c.b) / 3.0f;
    Color flat{grey, grey, grey, 1.0f};
    return LerpColor(LerpColor(c, flat, amount * 0.65f), tint,
                     amount * 0.45f);
}

// One row of the day palette. Rows are keyed by sun elevation and
// blended, so dawn/noon/dusk/night all fall out of one table.
struct Palette {
    Color light, ambient, zenith, horizon, ground, fog;
    float intensity; // directional intensity at this elevation
    float disc;      // sky disc brightness
};
// Night (moonlight), dawn/dusk (low warm sun), morning, noon.
const Palette kNight{{0.55f, 0.65f, 0.95f, 1}, {0.030f, 0.040f, 0.070f, 1},
                     {0.012f, 0.020f, 0.055f, 1}, {0.045f, 0.060f, 0.105f, 1},
                     {0.015f, 0.016f, 0.022f, 1}, {0.030f, 0.042f, 0.070f, 1},
                     0.14f, 1.6f};
const Palette kDawn{{1.45f, 0.72f, 0.38f, 1}, {0.14f, 0.11f, 0.13f, 1},
                    {0.16f, 0.24f, 0.45f, 1}, {0.95f, 0.52f, 0.30f, 1},
                    {0.10f, 0.08f, 0.07f, 1}, {0.55f, 0.38f, 0.30f, 1},
                    0.85f, 5.0f};
const Palette kMorning{{1.28f, 1.12f, 0.94f, 1}, {0.20f, 0.23f, 0.28f, 1},
                       {0.18f, 0.32f, 0.55f, 1}, {0.62f, 0.68f, 0.75f, 1},
                       {0.16f, 0.14f, 0.12f, 1}, {0.55f, 0.62f, 0.72f, 1},
                       1.12f, 6.0f};
const Palette kNoon{{1.22f, 1.16f, 1.04f, 1}, {0.24f, 0.27f, 0.32f, 1},
                    {0.14f, 0.30f, 0.58f, 1}, {0.58f, 0.66f, 0.74f, 1},
                    {0.18f, 0.16f, 0.13f, 1}, {0.52f, 0.60f, 0.71f, 1},
                    1.22f, 6.5f};

Palette BlendPalette(const Palette& a, const Palette& b, float t) {
    Palette p;
    p.light = LerpColor(a.light, b.light, t);
    p.ambient = LerpColor(a.ambient, b.ambient, t);
    p.zenith = LerpColor(a.zenith, b.zenith, t);
    p.horizon = LerpColor(a.horizon, b.horizon, t);
    p.ground = LerpColor(a.ground, b.ground, t);
    p.fog = LerpColor(a.fog, b.fog, t);
    p.intensity = Lerp(a.intensity, b.intensity, t);
    p.disc = Lerp(a.disc, b.disc, t);
    return p;
}

// Weather preset targets the eased blends chase.
struct WeatherPreset {
    float cloud, rain, windBase, fog, sunScale;
};
WeatherPreset PresetFor(WeatherKind kind) {
    switch (kind) {
        case WeatherKind::Overcast: return {0.85f, 0.0f, 3.2f, 0.30f, 0.50f};
        case WeatherKind::Rain:     return {0.95f, 0.65f, 5.0f, 0.48f, 0.34f};
        case WeatherKind::Storm:    return {1.00f, 1.00f, 10.5f, 0.58f, 0.22f};
        case WeatherKind::Fog:      return {0.70f, 0.0f, 0.7f, 0.92f, 0.42f};
        case WeatherKind::Clear:
        default:                    return {0.10f, 0.0f, 1.3f, 0.08f, 1.0f};
    }
}

float EaseToward(float value, float target, float dt, float rate) {
    return Lerp(value, target, Clamp(dt * rate, 0.0f, 1.0f));
}

} // namespace

WeatherKind ParseWeather(const std::string& text, WeatherKind fallback) {
    const std::string s = Lower(text);
    if (s == "clear" || s == "sunny" || s == "fair")
        return WeatherKind::Clear;
    if (s == "overcast" || s == "cloudy" || s == "clouds")
        return WeatherKind::Overcast;
    if (s == "rain" || s == "rainy" || s == "drizzle")
        return WeatherKind::Rain;
    if (s == "storm" || s == "thunder" || s == "thunderstorm")
        return WeatherKind::Storm;
    if (s == "fog" || s == "foggy" || s == "mist")
        return WeatherKind::Fog;
    return fallback;
}

const char* WeatherName(WeatherKind kind) {
    switch (kind) {
        case WeatherKind::Overcast: return "overcast";
        case WeatherKind::Rain: return "rain";
        case WeatherKind::Storm: return "storm";
        case WeatherKind::Fog: return "fog";
        case WeatherKind::Clear:
        default: return "clear";
    }
}

float Environment::Rand01() {
    uint32_t x = rngState_ ? rngState_ : 0x9E3779B9u;
    x ^= x << 13; x ^= x >> 17; x ^= x << 5;
    rngState_ = x;
    return float(x >> 8) * (1.0f / 16777216.0f);
}

void Environment::Reset(const EnvironmentConfig& config) {
    cfg = config;
    cfg.timeOfDay = WrapHours(cfg.timeOfDay);
    if (!std::isfinite(cfg.dayLengthSec)) cfg.dayLengthSec = 1200.0f;
    rngState_ = cfg.seed ? cfg.seed : 0xE17A11u;
    elapsed_ = 0.0f;
    lightning_ = 0.0f;
    strikeTimer_ = 5.0f + Rand01() * 6.0f;
    strikePending_ = false;
    // Start already settled on the preset (no clear->rain fade-in
    // at match start); SetWeather eases, Reset snaps.
    const WeatherPreset p = PresetFor(cfg.weather);
    rainBlend_ = p.rain;
    cloudBlend_ = p.cloud;
    windBlend_ = p.windBase;
    fogBlend_ = p.fog;
    state_.timeOfDay = cfg.timeOfDay;
    Recompute();
}

void Environment::SetTimeOfDay(float hours) {
    state_.timeOfDay = WrapHours(hours);
    Recompute();
}

void Environment::SetWeather(WeatherKind kind, bool snap) {
    cfg.weather = kind;
    if (snap) {
        const WeatherPreset p = PresetFor(kind);
        rainBlend_ = p.rain;
        cloudBlend_ = p.cloud;
        windBlend_ = p.windBase;
        fogBlend_ = p.fog;
    }
    Recompute(); // otherwise blends chase the preset in Tick
}

void Environment::Tick(float dt) {
    if (dt <= 0.0f || !std::isfinite(dt)) return;
    dt = std::min(dt, 1.0f); // hitches never jump the sun
    elapsed_ += dt;
    if (cfg.dayLengthSec > 1.0f)
        state_.timeOfDay = WrapHours(
            state_.timeOfDay + dt * 24.0f / cfg.dayLengthSec);

    const WeatherPreset p = PresetFor(cfg.weather);
    rainBlend_ = EaseToward(rainBlend_, p.rain, dt, 0.35f);
    cloudBlend_ = EaseToward(cloudBlend_, p.cloud, dt, 0.25f);
    windBlend_ = EaseToward(windBlend_, p.windBase, dt, 0.30f);
    fogBlend_ = EaseToward(fogBlend_, p.fog, dt, 0.22f);

    // Storm lightning: irregular strikes, double-flash decay.
    lightning_ = std::max(0.0f, lightning_ - dt * 3.2f);
    if (cfg.weather == WeatherKind::Storm) {
        strikeTimer_ -= dt;
        if (strikeTimer_ <= 0.0f) {
            lightning_ = 0.75f + Rand01() * 0.45f;
            strikePending_ = true;
            strikeTimer_ = 4.0f + Rand01() * 11.0f;
        }
    }
    Recompute();
}

void Environment::Recompute() {
    EnvironmentState& s = state_;
    const float hour = s.timeOfDay;
    s.weather = cfg.weather;

    // Sun path: rises ~06:00 in the east (+X), peaks 62 deg at
    // noon slightly south (-Y tilt, the old fixed sun), sets
    // ~18:00 in the west. Elevation is a sine over the full day,
    // so it is continuous through the night (negative = below).
    const float dayArc = (hour - 6.0f) / 12.0f * kPi; // 0..pi daytime
    const float elevationDeg = std::sin(dayArc) * 62.0f;
    const float theta = (hour - 12.0f) / 12.0f * kPi; // noon = 0
    Vec3 toSun{-std::sin(theta), -0.38f, std::sin(dayArc) * 1.35f};
    toSun = toSun.Normalized();
    s.sunElevationDeg = elevationDeg;
    s.sunAzimuthDeg = RadToDeg(std::atan2(toSun.y, toSun.x));

    s.dayFactor = Smoothstep(-4.0f, 14.0f, elevationDeg);
    s.nightFactor = 1.0f - Smoothstep(-9.0f, 2.0f, elevationDeg);
    s.duskFactor = Clamp(1.0f - std::fabs(elevationDeg) / 11.0f,
                         0.0f, 1.0f) *
                   (elevationDeg > -9.0f ? 1.0f : 0.0f);

    // Palette by elevation: night -> dawn -> morning -> noon.
    Palette pal;
    if (elevationDeg < 2.0f)
        pal = BlendPalette(kNight, kDawn,
                           Smoothstep(-10.0f, 2.0f, elevationDeg));
    else if (elevationDeg < 22.0f)
        pal = BlendPalette(kDawn, kMorning,
                           Smoothstep(2.0f, 22.0f, elevationDeg));
    else
        pal = BlendPalette(kMorning, kNoon,
                           Smoothstep(22.0f, 55.0f, elevationDeg));

    // Directional light: sun by day, moon by night (mirrored path,
    // never below a usable grazing angle), crossfaded at dusk so
    // the light direction never flips in one frame.
    Vec3 toMoon = Vec3{-toSun.x, -toSun.y,
                       std::max(0.22f, -toSun.z)}.Normalized();
    Vec3 toLight = (toSun * s.dayFactor +
                    toMoon * (1.0f - s.dayFactor)).Normalized();
    if (toLight.Length() < 0.5f) toLight = toMoon;
    s.lightDirection = toLight * -1.0f; // toward the scene

    const WeatherPreset preset = PresetFor(cfg.weather);
    s.cloudCover01 = cloudBlend_;
    s.rainIntensity01 = rainBlend_;
    // Clouds eat the sun disc + directional first, ambient less.
    const float sunScale = Lerp(1.0f, preset.sunScale, cloudBlend_);
    s.lightColor = pal.light;
    s.lightIntensity = pal.intensity * sunScale;
    s.discIntensity = pal.disc * Lerp(1.0f, 0.06f, cloudBlend_);
    const float ambientScale = Lerp(1.0f, 0.72f, cloudBlend_);
    s.ambient = pal.ambient;
    s.ambient.r *= ambientScale;
    s.ambient.g *= ambientScale;
    s.ambient.b *= ambientScale;
    // Grey the sky out under cloud; fog colour follows horizon.
    const Color greyTint = LerpColor(
        Color{0.42f, 0.46f, 0.52f, 1},
        Color{0.05f, 0.06f, 0.08f, 1}, s.nightFactor);
    s.zenith = Weatherize(pal.zenith, greyTint, cloudBlend_);
    s.horizon = Weatherize(pal.horizon, greyTint, cloudBlend_);
    s.ground = Weatherize(pal.ground, greyTint, cloudBlend_ * 0.6f);
    s.fogColor = Weatherize(pal.fog, greyTint, cloudBlend_);
    // Fog density: weather base + dawn ground mist + night haze.
    s.fogDensity01 = Clamp(fogBlend_ + s.duskFactor * 0.10f +
                               s.nightFactor * 0.05f,
                           0.0f, 1.0f);

    // Wind: base by weather, slow veer + gusts (two sines, so it
    // breathes instead of sitting at one vector all match).
    const float veer = std::sin(elapsed_ * 0.021f) * 38.0f +
                       std::sin(elapsed_ * 0.0073f + 1.7f) * 55.0f;
    const float baseDirDeg = 35.0f + veer; // toward NE-ish, veering
    const float gust = 1.0f + 0.38f * std::sin(elapsed_ * 0.55f) *
                                  std::sin(elapsed_ * 0.13f + 0.6f);
    s.windSpeed = std::max(0.0f, windBlend_ * gust);
    s.windDirectionDeg = baseDirDeg;
    const float wr = DegToRad(baseDirDeg);
    s.wind = {std::cos(wr) * s.windSpeed,
              std::sin(wr) * s.windSpeed, 0.0f};

    // Lightning lifts ambient + sky for a few frames.
    s.lightning01 = Clamp(lightning_, 0.0f, 1.2f);
    if (s.lightning01 > 0.01f) {
        const float f = s.lightning01 * 0.55f;
        s.ambient.r += f; s.ambient.g += f; s.ambient.b += f * 1.15f;
        s.zenith.r += f * 0.7f; s.zenith.g += f * 0.7f;
        s.zenith.b += f * 0.9f;
        s.horizon.r += f * 0.5f; s.horizon.g += f * 0.5f;
        s.horizon.b += f * 0.65f;
    }
}

std::string Environment::ClockText() const {
    const float h = WrapHours(state_.timeOfDay);
    const int hh = int(h) % 24;
    const int mm = int((h - int(h)) * 60.0f) % 60;
    char buf[8];
    std::snprintf(buf, sizeof(buf), "%02d:%02d", hh, mm);
    return buf;
}

// ---- rain ------------------------------------------------------------

float RainSystem::Rand01() {
    uint32_t x = rngState_ ? rngState_ : 0x9E3779B9u;
    x ^= x << 13; x ^= x >> 17; x ^= x << 5;
    rngState_ = x;
    return float(x >> 8) * (1.0f / 16777216.0f);
}

void RainSystem::Reset(uint32_t seed) {
    rngState_ = seed ? seed : 0x9A17u;
    drops_.assign(kCapacity, RainDrop{});
    for (RainDrop& d : drops_) {
        d.position = {(Rand01() * 2.0f - 1.0f) * kBoxHalfXY,
                      (Rand01() * 2.0f - 1.0f) * kBoxHalfXY,
                      Rand01() * kBoxHeight};
        d.length = 0.40f + Rand01() * 0.45f;
    }
    activeCount_ = 0;
    seeded_ = false;
}

void RainSystem::Tick(float dt, Vec3 centre, Vec3 wind,
                      float intensity01) {
    intensity01 = Clamp(intensity01, 0.0f, 1.0f);
    activeCount_ = int(intensity01 * float(kCapacity) + 0.5f);
    if (activeCount_ <= 0 || dt <= 0.0f) return;
    dt = std::min(dt, 0.1f);
    if (!seeded_) { // first shower: scatter around the camera
        for (RainDrop& d : drops_) d.position = d.position + centre;
        seeded_ = true;
    }
    const float fall = Lerp(15.0f, 24.0f, intensity01);
    for (int i = 0; i < activeCount_; ++i) {
        RainDrop& d = drops_[(size_t)i];
        // Per-drop fall speed from its streak length (stable, no
        // extra state): longer streak = faster drop.
        const float speed = fall * (0.75f + d.length * 0.55f);
        d.velocity = {wind.x * 0.72f, wind.y * 0.72f, -speed};
        d.position = d.position + d.velocity * dt;
        // Wrap inside the camera box (toroidal shower).
        Vec3 rel = d.position - centre;
        if (rel.z < -2.0f) { // below camera: respawn overhead
            rel.z += kBoxHeight;
            rel.x = (Rand01() * 2.0f - 1.0f) * kBoxHalfXY;
            rel.y = (Rand01() * 2.0f - 1.0f) * kBoxHalfXY;
        } else if (rel.z > kBoxHeight) {
            rel.z = kBoxHeight - Rand01() * 2.0f;
        }
        if (rel.x > kBoxHalfXY) rel.x -= kBoxHalfXY * 2.0f;
        if (rel.x < -kBoxHalfXY) rel.x += kBoxHalfXY * 2.0f;
        if (rel.y > kBoxHalfXY) rel.y -= kBoxHalfXY * 2.0f;
        if (rel.y < -kBoxHalfXY) rel.y += kBoxHalfXY * 2.0f;
        d.position = centre + rel;
    }
}

} // namespace ne::game
