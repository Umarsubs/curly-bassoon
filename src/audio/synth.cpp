// synth.cpp - procedural synthesis for the whole sound bank.
//
// Building blocks: deterministic xorshift noise through one-pole
// low/high-pass filters with exponential envelopes (cracks, thumps,
// swishes), pitch-swept sine/triangle partials (body boom, UI tones),
// and short metallic partial clusters (clicks, bolt, dry fire).
// Every buffer is 48 kHz mono and peak-normalized to a per-sound
// target <= 0.95 so nothing clips and UI stays quieter than gunfire.
#include <audio/synth.h>
#include <algorithm>
#include <cmath>

namespace ne::audio {
namespace {

constexpr int kSampleRate = 48000;

// Deterministic noise source (xorshift32): same bank every run.
struct Rng {
    uint32_t state;
    explicit Rng(uint32_t seed) : state(seed ? seed : 0x9E3779B9u) {}
    float Next() { // white noise in [-1, 1)
        state ^= state << 13;
        state ^= state >> 17;
        state ^= state << 5;
        return float(state >> 8) * (1.0f / 8388608.0f) - 1.0f;
    }
};

struct Builder {
    std::vector<float> buf;
    explicit Builder(float durationSec)
        : buf(size_t(durationSec * kSampleRate + 0.5f), 0.0f) {}
    size_t At(float sec) const { return size_t(sec * kSampleRate); }
};

float OnePoleAlpha(float hz) {
    hz = std::min(hz, kSampleRate * 0.45f);
    return 1.0f - std::exp(-2.0f * kPi * hz / float(kSampleRate));
}

// Filtered noise burst: lowpass at lpHz, optional highpass at hpHz
// (0 = off), exponential decay with time constant tauSec.
void NoiseBurst(Builder& b, float startSec, float durSec, float amp,
                float lpHz, float hpHz, float tauSec, uint32_t seed,
                float attackSec = 0.001f) {
    Rng rng(seed);
    const float aLp = OnePoleAlpha(lpHz);
    const float aHp = hpHz > 0.0f ? OnePoleAlpha(hpHz) : 0.0f;
    float lp = 0.0f, hpLp = 0.0f;
    const size_t begin = b.At(startSec);
    const size_t count = std::min(b.At(durSec),
                                  b.buf.size() > begin ? b.buf.size() - begin : 0);
    for (size_t i = 0; i < count; ++i) {
        const float t = float(i) / kSampleRate;
        lp += aLp * (rng.Next() - lp);
        float s = lp;
        if (aHp > 0.0f) { // highpass = signal minus its lowpassed self
            hpLp += aHp * (s - hpLp);
            s -= hpLp;
        }
        const float attack = attackSec > 0.0f
                                 ? std::min(1.0f, t / attackSec)
                                 : 1.0f;
        b.buf[begin + i] += amp * attack * std::exp(-t / tauSec) * s;
    }
}

enum class Wave { Sine, Triangle };

// Pitch-swept tone (exponential sweep freqStart -> freqEnd).
void Tone(Builder& b, float startSec, float durSec, float freqStart,
          float freqEnd, float amp, float tauSec, Wave wave = Wave::Sine,
          float attackSec = 0.002f) {
    const size_t begin = b.At(startSec);
    const size_t count = std::min(b.At(durSec),
                                  b.buf.size() > begin ? b.buf.size() - begin : 0);
    double phase = 0.0;
    for (size_t i = 0; i < count; ++i) {
        const float t = float(i) / kSampleRate;
        const float frac = durSec > 0.0f ? t / durSec : 1.0f;
        const float freq = freqStart * std::pow(freqEnd / freqStart, frac);
        phase += double(freq) / kSampleRate;
        float s;
        if (wave == Wave::Sine) {
            s = std::sin(float(phase) * 2.0f * kPi);
        } else {
            const float p = float(phase - std::floor(phase));
            s = 4.0f * std::abs(p - 0.5f) - 1.0f;
        }
        const float attack = attackSec > 0.0f
                                 ? std::min(1.0f, t / attackSec)
                                 : 1.0f;
        // tauSec <= 0 means a held tone with only attack/release shaping.
        const float decay = tauSec > 0.0f ? std::exp(-t / tauSec) : 1.0f;
        b.buf[begin + i] += amp * attack * decay * s;
    }
}

// Metallic click: a few inharmonic high partials decaying fast,
// plus a snap of highpassed noise.
void MetalClick(Builder& b, float startSec, float amp, float baseHz,
                uint32_t seed) {
    Tone(b, startSec, 0.06f, baseHz, baseHz * 0.92f, amp * 0.6f, 0.012f,
         Wave::Sine, 0.0005f);
    Tone(b, startSec, 0.05f, baseHz * 1.51f, baseHz * 1.4f, amp * 0.35f,
         0.008f, Wave::Sine, 0.0005f);
    Tone(b, startSec, 0.04f, baseHz * 2.27f, baseHz * 2.1f, amp * 0.2f,
         0.005f, Wave::Sine, 0.0005f);
    NoiseBurst(b, startSec, 0.03f, amp * 0.8f, 14000.0f, 2500.0f, 0.004f,
               seed, 0.0003f);
}

// Cloth swish: noise whose lowpass cutoff sweeps up then down under a
// swell envelope (weapon handling, mag scrape).
void Swish(Builder& b, float startSec, float durSec, float amp,
           float lpLowHz, float lpHighHz, uint32_t seed) {
    Rng rng(seed);
    float lp = 0.0f, hpLp = 0.0f;
    const float aHp = OnePoleAlpha(300.0f);
    const size_t begin = b.At(startSec);
    const size_t count = std::min(b.At(durSec),
                                  b.buf.size() > begin ? b.buf.size() - begin : 0);
    for (size_t i = 0; i < count; ++i) {
        const float frac = count > 1 ? float(i) / float(count - 1) : 1.0f;
        const float swell = std::sin(frac * kPi); // 0 -> 1 -> 0
        const float lpHz = lpLowHz + (lpHighHz - lpLowHz) * swell;
        lp += OnePoleAlpha(lpHz) * (rng.Next() - lp);
        hpLp += aHp * (lp - hpLp);
        b.buf[begin + i] += amp * swell * (lp - hpLp);
    }
}

// Peak-normalize to targetPeak (<= 0.95) and fade the last 4 ms so
// no buffer ends on a click.
SoundBuffer Finish(Builder&& b, float targetPeak) {
    float peak = 0.0f;
    for (float s : b.buf) peak = std::max(peak, std::abs(s));
    const float gain = peak > 1e-6f ? targetPeak / peak : 0.0f;
    const size_t fade = std::min<size_t>(b.buf.size(), kSampleRate * 4 / 1000);
    for (size_t i = 0; i < b.buf.size(); ++i) {
        float s = b.buf[i] * gain;
        if (fade > 0 && i >= b.buf.size() - fade)
            s *= float(b.buf.size() - i) / float(fade);
        b.buf[i] = Clamp(s, -0.95f, 0.95f);
    }
    SoundBuffer out;
    out.samples = std::move(b.buf);
    out.sampleRate = kSampleRate;
    out.loop = false;
    return out;
}

// Gunshot = supersonic crack + body boom (noise + sub sine sweep) +
// room tail. Parameters give each weapon its character.
struct GunParams {
    float duration, crackLpHz, crackTau, bodyLpHz, bodyTau;
    float subStartHz, subEndHz, subTau, tailTau, peak;
    uint32_t seed;
};

SoundBuffer MakeGunshot(const GunParams& p) {
    Builder b(p.duration);
    // Crack: bright, near-instant attack, gone in ~30 ms.
    NoiseBurst(b, 0.0f, 0.12f, 1.0f, p.crackLpHz, 700.0f, p.crackTau,
               p.seed, 0.0002f);
    // Body: lowpassed noise blast.
    NoiseBurst(b, 0.0f, p.duration * 0.7f, 0.9f, p.bodyLpHz, 0.0f,
               p.bodyTau, p.seed ^ 0x51AB3u, 0.001f);
    // Sub boom: pitch drops as the pressure wave expands.
    Tone(b, 0.0f, p.duration * 0.8f, p.subStartHz, p.subEndHz, 0.85f,
         p.subTau, Wave::Sine, 0.001f);
    // Tail: diffuse reflections, darker and quieter.
    NoiseBurst(b, 0.012f, p.duration - 0.012f, 0.28f, 2200.0f, 150.0f,
               p.tailTau, p.seed ^ 0x9E377u, 0.004f);
    // Action cycling click shortly after the shot.
    MetalClick(b, 0.07f, 0.18f, 1900.0f, p.seed ^ 0x1234u);
    return Finish(std::move(b), p.peak);
}

SoundBuffer MakeSniper() {
    Builder b(0.80f);
    NoiseBurst(b, 0.0f, 0.15f, 1.0f, 13000.0f, 600.0f, 0.016f, 0x5EED01u,
               0.0002f);
    NoiseBurst(b, 0.0f, 0.6f, 1.0f, 700.0f, 0.0f, 0.11f, 0x5EED02u, 0.001f);
    Tone(b, 0.0f, 0.65f, 115.0f, 32.0f, 0.95f, 0.20f, Wave::Sine, 0.001f);
    NoiseBurst(b, 0.015f, 0.78f, 0.32f, 1800.0f, 120.0f, 0.30f, 0x5EED03u,
               0.005f);
    // Distant echoes rolling back.
    NoiseBurst(b, 0.20f, 0.35f, 0.13f, 900.0f, 100.0f, 0.12f, 0x5EED04u,
               0.01f);
    NoiseBurst(b, 0.42f, 0.30f, 0.07f, 650.0f, 80.0f, 0.10f, 0x5EED05u,
               0.015f);
    MetalClick(b, 0.28f, 0.22f, 1500.0f, 0x5EED06u); // bolt lift
    MetalClick(b, 0.48f, 0.18f, 1700.0f, 0x5EED07u); // bolt close
    return Finish(std::move(b), 0.95f);
}

SoundBuffer MakeReload() {
    Builder b(0.90f);
    // Magazine out: release click + scrape.
    MetalClick(b, 0.02f, 0.55f, 2100.0f, 0xBE1001u);
    Swish(b, 0.04f, 0.16f, 0.35f, 500.0f, 2600.0f, 0xBE1002u);
    // Magazine in: dull thud, then latch click.
    Tone(b, 0.30f, 0.14f, 130.0f, 65.0f, 0.7f, 0.035f);
    NoiseBurst(b, 0.30f, 0.08f, 0.5f, 900.0f, 0.0f, 0.02f, 0xBE1003u);
    MetalClick(b, 0.36f, 0.6f, 2400.0f, 0xBE1004u);
    // Bolt racked back: scrape + stop click.
    Swish(b, 0.52f, 0.13f, 0.4f, 700.0f, 3400.0f, 0xBE1005u);
    MetalClick(b, 0.65f, 0.5f, 1800.0f, 0xBE1006u);
    // Bolt slams home.
    MetalClick(b, 0.74f, 0.85f, 1600.0f, 0xBE1007u);
    Tone(b, 0.74f, 0.12f, 180.0f, 80.0f, 0.55f, 0.03f);
    NoiseBurst(b, 0.74f, 0.07f, 0.45f, 1400.0f, 0.0f, 0.018f, 0xBE1008u);
    return Finish(std::move(b), 0.85f);
}

SoundBuffer MakeHitmarker() {
    Builder b(0.07f);
    Tone(b, 0.0f, 0.06f, 2100.0f, 1900.0f, 0.7f, 0.014f, Wave::Sine,
         0.0005f);
    Tone(b, 0.0f, 0.05f, 3350.0f, 3100.0f, 0.35f, 0.009f, Wave::Sine,
         0.0005f);
    NoiseBurst(b, 0.0f, 0.03f, 0.5f, 12000.0f, 3000.0f, 0.005f, 0x1177u,
               0.0003f);
    return Finish(std::move(b), 0.65f);
}

SoundBuffer MakeHurt() {
    Builder b(0.30f);
    Tone(b, 0.0f, 0.28f, 95.0f, 48.0f, 0.9f, 0.09f);          // chest thud
    NoiseBurst(b, 0.0f, 0.20f, 0.55f, 450.0f, 0.0f, 0.06f, 0xBEEF01u);
    Tone(b, 0.01f, 0.20f, 150.0f, 95.0f, 0.28f, 0.08f,
         Wave::Triangle); // grunt-ish undertone
    return Finish(std::move(b), 0.85f);
}

SoundBuffer MakeFootstep() {
    Builder b(0.18f);
    NoiseBurst(b, 0.0f, 0.14f, 0.8f, 550.0f, 0.0f, 0.035f, 0xF00701u,
               0.003f); // sole thump
    Tone(b, 0.0f, 0.12f, 78.0f, 45.0f, 0.6f, 0.04f);
    NoiseBurst(b, 0.015f, 0.10f, 0.22f, 2200.0f, 600.0f, 0.03f, 0xF00702u,
               0.006f); // grit scrape
    return Finish(std::move(b), 0.70f);
}

SoundBuffer MakeUiClick() {
    Builder b(0.05f);
    Tone(b, 0.0f, 0.045f, 1250.0f, 950.0f, 0.7f, 0.011f, Wave::Sine,
         0.0005f);
    NoiseBurst(b, 0.0f, 0.02f, 0.35f, 10000.0f, 3000.0f, 0.003f, 0xC11Cu,
               0.0003f);
    return Finish(std::move(b), 0.55f);
}

SoundBuffer MakeUiHover() {
    Builder b(0.06f);
    Tone(b, 0.0f, 0.055f, 780.0f, 1020.0f, 0.6f, 0.02f, Wave::Triangle,
         0.004f);
    return Finish(std::move(b), 0.35f);
}

SoundBuffer MakeZoneWarning() {
    Builder b(0.90f);
    // Two-tone alarm: high/low beep pairs with soft edges.
    const float freqs[4] = {880.0f, 659.0f, 880.0f, 659.0f};
    for (int i = 0; i < 4; ++i) {
        const float start = 0.02f + float(i) * 0.22f;
        Tone(b, start, 0.19f, freqs[i], freqs[i], 0.65f, 0.0f, Wave::Sine,
             0.012f);
        Tone(b, start, 0.19f, freqs[i] * 2.0f, freqs[i] * 2.0f, 0.16f, 0.0f,
             Wave::Sine, 0.012f);
        // Short release ramp at the end of each beep.
        const size_t begin = b.At(start + 0.16f);
        const size_t count = std::min(b.At(0.03f), b.buf.size() - begin);
        for (size_t j = 0; j < count; ++j)
            b.buf[begin + j] *= 1.0f - float(j) / float(count);
    }
    return Finish(std::move(b), 0.80f);
}

SoundBuffer MakePickup() {
    Builder b(0.25f);
    Tone(b, 0.0f, 0.22f, 660.0f, 1320.0f, 0.65f, 0.09f, Wave::Sine, 0.003f);
    Tone(b, 0.0f, 0.22f, 1320.0f, 2640.0f, 0.18f, 0.07f, Wave::Sine,
         0.003f);
    Tone(b, 0.11f, 0.13f, 1568.0f, 1568.0f, 0.3f, 0.05f, Wave::Triangle,
         0.003f); // little confirmation note on top
    return Finish(std::move(b), 0.70f);
}

SoundBuffer MakeDryFire() {
    Builder b(0.08f);
    MetalClick(b, 0.0f, 0.9f, 2600.0f, 0xD12F1u); // striker falls on empty
    Tone(b, 0.0f, 0.05f, 320.0f, 180.0f, 0.25f, 0.012f);
    return Finish(std::move(b), 0.75f);
}

// Seamless weather loop: filtered noise whose tail crossfades
// into its head, so the mixer wrap never clicks. Unlike Finish()
// there is no end fade; peak-normalized like the one-shots.
SoundBuffer MakeWeatherLoop(float durationSec, float lpHz, float hpHz,
                            float swellHz, float targetPeak,
                            uint32_t seed) {
    const size_t fade = size_t(0.4f * kSampleRate);
    Builder b(durationSec + 0.4f); // extra tail folds over the head
    Rng rng(seed);
    const float aLp = OnePoleAlpha(lpHz);
    const float aHp = hpHz > 0.0f ? OnePoleAlpha(hpHz) : 0.0f;
    float lp = 0.0f, hpLp = 0.0f;
    // Warm the filters up so the loop head is not a fade-in.
    for (int i = 0; i < kSampleRate / 2; ++i) {
        lp += aLp * (rng.Next() - lp);
        if (aHp > 0.0f) hpLp += aHp * (lp - hpLp);
    }
    for (size_t i = 0; i < b.buf.size(); ++i) {
        const float t = float(i) / kSampleRate;
        lp += aLp * (rng.Next() - lp);
        float s = lp;
        if (aHp > 0.0f) {
            hpLp += aHp * (s - hpLp);
            s -= hpLp;
        }
        // Slow swell (gusts / rain sheets) - whole cycles per loop
        // so the wrap stays seamless.
        const float swell =
            0.82f + 0.18f * std::sin(2.0f * kPi * swellHz * t);
        b.buf[i] = s * swell;
    }
    // Fold the extra tail over the head: sample N-1 flows into
    // the tail continuation at out[0], and the head takes over
    // smoothly by out[fade]. Wrap is sample-continuous.
    const size_t count = b.buf.size() - fade;
    std::vector<float> looped(count);
    for (size_t i = 0; i < count; ++i) {
        if (i < fade) {
            const float t = float(i) / float(fade);
            looped[i] = b.buf[i] * t + b.buf[count + i] * (1.0f - t);
        } else {
            looped[i] = b.buf[i];
        }
    }
    float peak = 0.0f;
    for (float s : looped) peak = std::max(peak, std::abs(s));
    const float gain = peak > 1e-6f ? targetPeak / peak : 0.0f;
    SoundBuffer out;
    out.samples.resize(count);
    for (size_t i = 0; i < count; ++i)
        out.samples[i] = Clamp(looped[i] * gain, -0.95f, 0.95f);
    out.sampleRate = kSampleRate;
    out.loop = true;
    return out;
}

SoundBuffer MakeThunder() {
    Builder b(2.6f);
    // Crack, then a long rolling low rumble with echo swells.
    NoiseBurst(b, 0.0f, 0.35f, 0.9f, 5000.0f, 300.0f, 0.05f, 0x7A01u,
               0.002f);
    NoiseBurst(b, 0.03f, 2.4f, 1.0f, 320.0f, 0.0f, 0.55f, 0x7A02u,
               0.03f);
    NoiseBurst(b, 0.55f, 1.6f, 0.45f, 220.0f, 0.0f, 0.45f, 0x7A03u,
               0.12f);
    Tone(b, 0.02f, 1.8f, 62.0f, 34.0f, 0.55f, 0.5f, Wave::Sine, 0.02f);
    return Finish(std::move(b), 0.92f);
}

SoundBuffer MakeWeaponSwitch() {
    Builder b(0.35f);
    Swish(b, 0.0f, 0.24f, 0.55f, 400.0f, 3000.0f, 0x5117C1u); // cloth/gear
    MetalClick(b, 0.20f, 0.55f, 2000.0f, 0x5117C2u);           // grip settles
    Tone(b, 0.26f, 0.09f, 150.0f, 75.0f, 0.45f, 0.025f);       // soft clunk
    MetalClick(b, 0.27f, 0.4f, 2300.0f, 0x5117C3u);
    return Finish(std::move(b), 0.80f);
}

} // namespace

const char* SoundName(SoundId id) {
    switch (id) {
        case SoundId::GunshotAR: return "GunshotAR";
        case SoundId::GunshotSMG: return "GunshotSMG";
        case SoundId::GunshotSniper: return "GunshotSniper";
        case SoundId::GunshotShotgun: return "GunshotShotgun";
        case SoundId::GunshotPistol: return "GunshotPistol";
        case SoundId::GunshotBot: return "GunshotBot";
        case SoundId::Reload: return "Reload";
        case SoundId::Hitmarker: return "Hitmarker";
        case SoundId::Hurt: return "Hurt";
        case SoundId::Footstep: return "Footstep";
        case SoundId::UiClick: return "UiClick";
        case SoundId::UiHover: return "UiHover";
        case SoundId::ZoneWarning: return "ZoneWarning";
        case SoundId::Pickup: return "Pickup";
        case SoundId::DryFire: return "DryFire";
        case SoundId::WeaponSwitch: return "WeaponSwitch";
        case SoundId::RainLoop: return "RainLoop";
        case SoundId::WindLoop: return "WindLoop";
        case SoundId::Thunder: return "Thunder";
        case SoundId::Count: return "Count";
    }
    return "Unknown";
}

SoundBank::SoundBank() {
    buffers[size_t(SoundId::GunshotAR)] = MakeGunshot(
        {0.45f, 12000.0f, 0.011f, 900.0f, 0.055f, 145.0f, 46.0f, 0.085f,
         0.16f, 0.95f, 0xA12001u});
    buffers[size_t(SoundId::GunshotSMG)] = MakeGunshot(
        {0.28f, 13000.0f, 0.008f, 1100.0f, 0.035f, 185.0f, 70.0f, 0.05f,
         0.09f, 0.92f, 0x51C001u});
    buffers[size_t(SoundId::GunshotSniper)] = MakeSniper();
    buffers[size_t(SoundId::GunshotShotgun)] = MakeGunshot(
        {0.60f, 9000.0f, 0.014f, 650.0f, 0.085f, 120.0f, 38.0f, 0.12f,
         0.22f, 0.97f, 0x5A1201u});
    buffers[size_t(SoundId::GunshotPistol)] = MakeGunshot(
        {0.30f, 12500.0f, 0.009f, 1000.0f, 0.040f, 175.0f, 62.0f, 0.055f,
         0.10f, 0.92f, 0x915701u});
    // Bot shots are muffled: crack and body lowpassed much harder.
    buffers[size_t(SoundId::GunshotBot)] = MakeGunshot(
        {0.40f, 3200.0f, 0.013f, 500.0f, 0.06f, 125.0f, 50.0f, 0.08f,
         0.15f, 0.90f, 0xB07001u});
    buffers[size_t(SoundId::Reload)] = MakeReload();
    buffers[size_t(SoundId::Hitmarker)] = MakeHitmarker();
    buffers[size_t(SoundId::Hurt)] = MakeHurt();
    buffers[size_t(SoundId::Footstep)] = MakeFootstep();
    buffers[size_t(SoundId::UiClick)] = MakeUiClick();
    buffers[size_t(SoundId::UiHover)] = MakeUiHover();
    buffers[size_t(SoundId::ZoneWarning)] = MakeZoneWarning();
    buffers[size_t(SoundId::Pickup)] = MakePickup();
    buffers[size_t(SoundId::DryFire)] = MakeDryFire();
    buffers[size_t(SoundId::WeaponSwitch)] = MakeWeaponSwitch();
    // Weather beds: rain = bright hiss, wind = dark swell. Both
    // loop seamlessly; the app rides their volume from the
    // environment state (rain intensity / wind speed).
    buffers[size_t(SoundId::RainLoop)] =
        MakeWeatherLoop(4.0f, 6500.0f, 900.0f, 0.25f, 0.55f, 0x9A1101u);
    buffers[size_t(SoundId::WindLoop)] =
        MakeWeatherLoop(5.0f, 650.0f, 60.0f, 0.20f, 0.60f, 0xA11D01u);
    buffers[size_t(SoundId::Thunder)] = MakeThunder();
}

const SoundBuffer& SoundBank::Get(SoundId id) const {
    const size_t i = size_t(id);
    return buffers[i < size_t(SoundId::Count) ? i : 0];
}

} // namespace ne::audio
