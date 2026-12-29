// audio.h - mixer, 3D positional sources, buses, occlusion, DSP.
// Backend-agnostic: engine renders float32 interleaved frames into a
// caller buffer (WASAPI/ALSA/CoreAudio pull from Mix()).
#pragma once
#include <core/math.h>
#include <cstdint>
#include <cstring>
#include <deque>
#include <string>
#include <vector>
#include <algorithm>
#include <cmath>

namespace ne::audio {

struct SoundBuffer {
    std::vector<float> samples; // mono float32, -1..1
    int sampleRate = 44100;
    bool loop = false;
    float DurationSec() const {
        return sampleRate > 0 ? float(samples.size()) / float(sampleRate) : 0.0f;
    }
};

enum class Bus : uint8_t { Master, Music, Sfx, Weapons, Voice, Ui, Ambience, Count };

struct BusState {
    float gain = 1.0f;        // user volume 0..1
    float duckGain = 1.0f;    // sidechain ducking (voice over music)
    bool mute = false;
    // Simple one-pole lowpass state for underwater/zone muffle.
    float lowpassHz = 20000.0f;
    float lpStateL = 0, lpStateR = 0;
};

struct Listener {
    Vec3 position;
    Vec3 forward{1, 0, 0}, up{0, 0, 1}, right{0, -1, 0};
    Vec3 velocity;
};

struct Source {
    const SoundBuffer* buffer = nullptr;
    Bus bus = Bus::Sfx;
    Vec3 position, velocity;
    float volume = 1.0f;
    float pitch = 1.0f;
    float minDist = 2.0f;     // full volume inside
    float maxDist = 120.0f;   // silent beyond
    float rolloff = 1.0f;     // attenuation exponent
    float occlusion = 0.0f;   // 0 clear .. 1 fully occluded (set by raycast)
    bool positional = true;
    bool playing = false, paused = false;
    double cursor = 0;        // sample position (fractional for pitch)
    uint32_t id = 0;
    float priority = 1.0f;    // voice stealing: lower stolen first
};

// Distance attenuation + stereo pan + doppler for one source.
struct SpatialParams { float gainL, gainR, pitchScale, lowpassHz; };
inline SpatialParams Spatialize(const Listener& lis, const Source& src,
                                float speedOfSound = 343.0f) {
    if (!src.positional) return {src.volume, src.volume, src.pitch, 20000.0f};
    Vec3 to = src.position - lis.position;
    float dist = to.Length();
    Vec3 dir = dist > 1e-4f ? to / dist : lis.forward;
    float atten = 1.0f;
    if (dist > src.minDist) {
        float t = Clamp((dist - src.minDist) /
                        std::max(1.0f, src.maxDist - src.minDist), 0.0f, 1.0f);
        atten = std::pow(1.0f - t, src.rolloff);
        atten *= src.minDist / std::max(src.minDist, dist); // inverse falloff
    }
    float pan = Clamp(dir.Dot(lis.right), -1.0f, 1.0f);
    float angle = (pan + 1.0f) * kPi * 0.25f; // equal-power
    float gL = std::cos(angle), gR = std::sin(angle);
    // Doppler: relative radial velocity.
    float radial = (src.velocity - lis.velocity).Dot(dir);
    float doppler = speedOfSound / std::max(50.0f, speedOfSound + radial);
    float occGain = Lerp(1.0f, 0.25f, src.occlusion);
    float lp = Lerp(20000.0f, 600.0f, src.occlusion);
    // Air absorption: distant sounds lose highs.
    lp = std::min(lp, Lerp(20000.0f, 2500.0f, Clamp(dist / src.maxDist, 0.0f, 1.0f)));
    float g = src.volume * atten * occGain;
    return {g * gL * 1.4142f, g * gR * 1.4142f, src.pitch * doppler, lp};
}

class Mixer {
public:
    int sampleRate = 48000;
    Listener listener;
    BusState buses[size_t(Bus::Count)];
    static constexpr int kMaxVoices = 128;

    uint32_t Play(const SoundBuffer* buf, Bus bus, Vec3 pos, float volume = 1.0f,
                  float pitch = 1.0f, bool positional = true, float priority = 1.0f) {
        Source* slot = nullptr;
        for (auto& s : sources_) if (!s.playing) { slot = &s; break; }
        if (!slot) { // steal lowest priority, then quietest/farthest
            float worst = 1e9f;
            for (auto& s : sources_) {
                float score = s.priority * 1000.0f + s.volume;
                if (score < worst) { worst = score; slot = &s; }
            }
        }
        if (!slot) return 0;
        *slot = Source{};
        slot->buffer = buf; slot->bus = bus; slot->position = pos;
        slot->volume = volume; slot->pitch = pitch;
        slot->positional = positional; slot->playing = true;
        slot->priority = priority; slot->id = nextId_++;
        return slot->id;
    }
    Source* Find(uint32_t id) {
        for (auto& s : sources_) if (s.playing && s.id == id) return &s;
        return nullptr;
    }
    void Stop(uint32_t id) { if (auto* s = Find(id)) s->playing = false; }
    void StopBus(Bus bus) {
        for (auto& s : sources_) if (s.bus == bus) s.playing = false;
    }
    int ActiveVoices() const {
        int n = 0; for (auto& s : sources_) if (s.playing) n++;
        return n;
    }
    // Duck a bus (e.g. music under voice chat / zone warning).
    void Duck(Bus bus, float gain, float seconds) {
        duckTarget_[size_t(bus)] = gain;
        duckTimer_[size_t(bus)] = seconds;
    }

    // --- streaming voice (squad voice chat) -------------------------
    // Per-sender mono ring buffers mixed non-positionally on the
    // Voice bus (squad radio, not world audio). Push decoded frames
    // as they arrive; Mix() resamples to the device rate. Buffer is
    // capped at ~1 s per sender, oldest samples drop first.
    void PushVoiceSamples(uint32_t senderId, const float* samples,
                          int count, int sampleRate,
                          float gain = 1.0f) {
        if (!samples || count <= 0 || sampleRate <= 0) return;
        VoiceStream* stream = nullptr;
        for (auto& s : voiceStreams_)
            if (s.senderId == senderId) { stream = &s; break; }
        if (!stream) {
            if (voiceStreams_.size() >= 8) return; // squad is 4
            voiceStreams_.push_back(VoiceStream{});
            stream = &voiceStreams_.back();
            stream->senderId = senderId;
        }
        stream->sampleRate = sampleRate;
        stream->gain = Clamp(gain, 0.0f, 1.5f);
        for (int i = 0; i < count; ++i)
            stream->samples.push_back(Clamp(samples[i], -1.0f, 1.0f));
        const size_t cap = size_t(sampleRate); // 1 second
        while (stream->samples.size() > cap)
            stream->samples.pop_front();
    }
    void ClearVoiceStream(uint32_t senderId) {
        voiceStreams_.erase(
            std::remove_if(voiceStreams_.begin(), voiceStreams_.end(),
                           [&](const VoiceStream& s) {
                               return s.senderId == senderId;
                           }),
            voiceStreams_.end());
    }
    size_t VoiceStreamCount() const { return voiceStreams_.size(); }
    size_t VoiceBufferedSamples(uint32_t senderId) const {
        for (const auto& s : voiceStreams_)
            if (s.senderId == senderId) return s.samples.size();
        return 0;
    }

    // Render interleaved stereo float frames. Returns frames written.
    int Mix(float* out, int frames) {
        std::memset(out, 0, sizeof(float) * frames * 2);
        float dt = float(frames) / float(sampleRate);
        for (size_t i = 0; i < size_t(Bus::Count); ++i) {
            if (duckTimer_[i] > 0) {
                duckTimer_[i] -= dt;
                if (duckTimer_[i] <= 0) duckTarget_[i] = 1.0f;
            }
            buses[i].duckGain = Lerp(buses[i].duckGain, duckTarget_[i],
                                     Clamp(dt * 8.0f, 0.0f, 1.0f));
        }
        for (auto& src : sources_) {
            if (!src.playing || src.paused || !src.buffer) continue;
            const BusState& bus = buses[size_t(src.bus)];
            const BusState& master = buses[size_t(Bus::Master)];
            if (bus.mute || master.mute) continue;
            SpatialParams sp = Spatialize(listener, src);
            float busGain = bus.gain * bus.duckGain * master.gain;
            float gL = sp.gainL * busGain, gR = sp.gainR * busGain;
            if (gL < 1e-5f && gR < 1e-5f && src.positional) {
                AdvanceCursor(src, frames, sp.pitchScale);
                continue;
            }
            // One-pole lowpass coefficient from cutoff.
            float lpHz = std::min(sp.lowpassHz, bus.lowpassHz);
            float alpha = 1.0f - std::exp(-2.0f * kPi * lpHz / float(sampleRate));
            float lpL = srcLpL_[&src - sources_];
            float lpR = srcLpR_[&src - sources_];
            double step = double(sp.pitchScale) * src.buffer->sampleRate / sampleRate;
            for (int f = 0; f < frames; ++f) {
                float sample = SampleAt(src);
                if (!src.playing) break;
                lpL += alpha * (sample - lpL);
                lpR += alpha * (sample - lpR);
                out[f * 2] += lpL * gL;
                out[f * 2 + 1] += lpR * gR;
                src.cursor += step;
                if (src.cursor >= double(src.buffer->samples.size())) {
                    if (src.buffer->loop) src.cursor -= double(src.buffer->samples.size());
                    else { src.playing = false; break; }
                }
            }
            srcLpL_[&src - sources_] = lpL;
            srcLpR_[&src - sources_] = lpR;
        }
        // Streaming voice chat on the Voice bus.
        {
            const BusState& voiceBus = buses[size_t(Bus::Voice)];
            const BusState& master = buses[size_t(Bus::Master)];
            if (!voiceBus.mute && !master.mute) {
                const float busGain =
                    voiceBus.gain * voiceBus.duckGain * master.gain;
                for (auto& stream : voiceStreams_) {
                    if (stream.samples.empty()) continue;
                    const double step =
                        double(stream.sampleRate) / double(sampleRate);
                    double cursor = stream.cursor;
                    for (int f = 0; f < frames; ++f) {
                        const size_t i = size_t(cursor);
                        if (i >= stream.samples.size()) break;
                        const float frac = float(cursor - double(i));
                        const float a = stream.samples[i];
                        const float b =
                            i + 1 < stream.samples.size()
                                ? stream.samples[i + 1]
                                : a;
                        const float s = Lerp(a, b, frac) *
                                        stream.gain * busGain;
                        out[f * 2] += s;
                        out[f * 2 + 1] += s;
                        cursor += step;
                    }
                    const size_t consumed = std::min(
                        stream.samples.size(), size_t(cursor));
                    for (size_t i = 0; i < consumed; ++i)
                        stream.samples.pop_front();
                    stream.cursor = cursor - double(consumed);
                    if (stream.samples.empty()) stream.cursor = 0.0;
                }
            }
        }
        // Soft-clip limiter.
        for (int i = 0; i < frames * 2; ++i) out[i] = std::tanh(out[i]);
        return frames;
    }

private:
    struct VoiceStream {
        uint32_t senderId = 0;
        std::deque<float> samples;
        int sampleRate = 16000;
        float gain = 1.0f;
        double cursor = 0.0; // fractional read position
    };
    std::vector<VoiceStream> voiceStreams_;
    Source sources_[kMaxVoices];
    float srcLpL_[kMaxVoices] = {}, srcLpR_[kMaxVoices] = {};
    float duckTarget_[size_t(Bus::Count)] = {1, 1, 1, 1, 1, 1, 1};
    float duckTimer_[size_t(Bus::Count)] = {};
    uint32_t nextId_ = 1;

    float SampleAt(const Source& src) const {
        const auto& s = src.buffer->samples;
        if (s.empty()) return 0.0f;
        size_t i = size_t(src.cursor);
        float frac = float(src.cursor - double(i));
        float a = s[std::min(i, s.size() - 1)];
        float b = s[std::min(i + 1, s.size() - 1)];
        return Lerp(a, b, frac); // linear interp
    }
    void AdvanceCursor(Source& src, int frames, float pitchScale) {
        src.cursor += double(pitchScale) * src.buffer->sampleRate / sampleRate * frames;
        if (src.cursor >= double(src.buffer->samples.size())) {
            if (src.buffer->loop)
                src.cursor = std::fmod(src.cursor, double(src.buffer->samples.size()));
            else src.playing = false;
        }
    }
};

// Reverb send preset (zone/room): simple feedback comb network params
// consumed by the backend DSP; kept here as data for level designers.
struct ReverbPreset {
    std::string name;
    float roomSize = 0.5f, damping = 0.5f, wetGain = 0.25f, decaySec = 1.8f;
    static ReverbPreset Outdoor() { return {"outdoor", 0.9f, 0.2f, 0.08f, 0.6f}; }
    static ReverbPreset Indoor() { return {"indoor", 0.4f, 0.6f, 0.3f, 1.4f}; }
    static ReverbPreset Cave() { return {"cave", 0.95f, 0.3f, 0.5f, 3.5f}; }
};

} // namespace ne::audio
