// synth.h - procedural sound bank: every effect is synthesized at startup
// (seeded noise, envelopes, one-pole filtering, sine/triangle partials).
// No audio assets needed; buffers are 48 kHz mono, peak-normalized.
#pragma once
#include <audio/audio.h>
#include <cstddef>
#include <cstdint>

namespace ne::audio {

enum class SoundId : uint8_t {
    GunshotAR,
    GunshotSMG,
    GunshotSniper,
    GunshotShotgun,
    GunshotPistol,
    GunshotBot,
    Reload,
    Hitmarker,
    Hurt,
    Footstep,
    UiClick,
    UiHover,
    ZoneWarning,
    Pickup,
    DryFire,
    WeaponSwitch,
    RainLoop, // looping weather beds (game/environment.h)
    WindLoop,
    Thunder,  // storm strike rumble
    Count
};

const char* SoundName(SoundId id);

// All procedural sounds, synthesized once in the constructor.
struct SoundBank {
    SoundBuffer buffers[size_t(SoundId::Count)];

    SoundBank();
    const SoundBuffer& Get(SoundId id) const;
};

} // namespace ne::audio
