// audio_output.h - owns the mixer + procedural sound bank and feeds a
// real output device. Windows: WASAPI shared-mode render endpoint
// (float32 stereo 48 kHz, autoconvert). Any failure - or a non-Windows
// build - falls back to a silent backend that still mixes and discards
// on a thread, so voices register and expire exactly as with a device.
//
// Thread-safety: Play/SetVolumes/SetListener may be called from any
// thread; a mutex serializes them against the render thread's Mix().
#pragma once
#include <audio/audio.h>
#include <audio/synth.h>
#include <cstdint>
#include <memory>

namespace ne::audio {

class AudioEngine {
public:
    AudioEngine();
    ~AudioEngine();
    AudioEngine(const AudioEngine&) = delete;
    AudioEngine& operator=(const AudioEngine&) = delete;

    // Starts the render thread. Returns true when audio is usable,
    // including the silent fallback; check usingDevice() for hardware.
    bool Init();
    void Shutdown();
    bool usingDevice() const;
    const char* backendName() const; // "wasapi" or "silent"

    // Direct access for advanced use (ducking, bus lowpass, ...).
    // NOTE: not internally synchronized - prefer the Play/Set* methods
    // below from gameplay threads.
    Mixer& mixer();
    const SoundBank& bank() const;

    // User volumes, clamped to [0, 1.5].
    void SetVolumes(float master, float music, float sfx, float weapons,
                    float ui);
    // forward/up need not be orthogonal; right is derived to match the
    // engine convention (Z-up, right = forward x up).
    void SetListener(Vec3 pos, Vec3 forward, Vec3 up, Vec3 velocity = {});
    // Sidechain-duck a bus (e.g. music under the zone warning).
    void Duck(Bus bus, float gain, float seconds);

    // Replace a procedural buffer with decoded CoD4 audio (startup).
    bool SetSoundBuffer(SoundId id, SoundBuffer buffer);
    uint32_t Play(SoundId id, Bus bus, Vec3 pos, float volume = 1.0f,
                  float pitch = 1.0f, bool positional = true,
                  float priority = 1.0f);
    uint32_t PlayUi(SoundId id, float volume = 1.0f);
    // Looping ambience voice (rain/wind beds): non-positional,
    // top priority so gunfire never steals it. Ride the volume
    // with SetVoiceVolume as weather changes; StopVoice ends it.
    // Returns the voice id (0 = could not start).
    uint32_t PlayLoop(SoundId id, Bus bus, float volume);
    void SetVoiceVolume(uint32_t voiceId, float volume);
    void StopVoice(uint32_t voiceId);
    bool VoicePlaying(uint32_t voiceId);
    // weaponId: catalog 0 AR, 1 SMG, 2 sniper, 3 shotgun,
    // 4 pistol, 99 = bot (muffled). volume: muzzle-device scale
    // (suppressor quiet, compensator loud).
    // anything else = AR. Local player's own shot is non-positional
    // and top priority; remote shots are positional.
    uint32_t PlayGunshot(int weaponId, Vec3 pos, bool localPlayer,
                         float volume = 1.0f);
    // Squad voice chat playback: push decoded mono frames per
    // sender; mixed on the Voice bus (see Mixer::PushVoiceSamples).
    void PushVoiceSamples(uint32_t senderId, const float* samples,
                          int count, int sampleRate, float gain = 1.0f);
    void ClearVoiceStream(uint32_t senderId);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace ne::audio
