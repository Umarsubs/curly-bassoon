// voice_chat.h - squad voice chat placeholder: push-to-talk (V),
// mic level meter, mu-law frame codec, jitter-buffered playback,
// packets that ride the existing UDP session (net/session.h relays
// Msg::Voice to squadmates only).
//
// Capture: there is no mic API in the engine yet, so capture is a
// stub (StubVoiceCapture: silence, or a test tone with
// voice.testTone 1 so the meter/packet path is demonstrable).
// A real WASAPI/ALSA capture backend only has to implement
// IVoiceCapture::ReadFrame - everything downstream (meter, codec,
// packets, jitter buffer, mixer playback) is real.
//
// Format: 16 kHz mono, 20 ms frames (320 samples), G.711 mu-law
// at 1 byte/sample = 16 kbit/s per talker, one packet per frame,
// ~340 bytes on the wire - well inside the 1200-byte MTU budget.
#pragma once
#include <core/math.h>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <deque>
#include <map>
#include <string>
#include <utility>
#include <vector>

namespace ne::audio {

inline constexpr int kVoiceSampleRate = 16000;
inline constexpr int kVoiceFrameMs = 20;
inline constexpr int kVoiceFrameSamples =
    kVoiceSampleRate * kVoiceFrameMs / 1000; // 320
inline constexpr size_t kVoiceMaxPayload = kVoiceFrameSamples;

enum VoicePacketFlags : uint8_t {
    kVoiceFlagNone = 0,
    kVoiceFlagStart = 1, // first frame of a transmission
    kVoiceFlagEnd = 2,   // PTT released (payload may be empty)
};

struct VoicePacket {
    uint32_t senderId = 0;    // net player id (server stamps it)
    uint32_t seq = 0;         // per-sender frame sequence
    uint32_t timestampMs = 0; // sender clock, informational
    uint8_t flags = kVoiceFlagNone;
    std::vector<uint8_t> payload; // mu-law, <= kVoiceMaxPayload
};

// Byte form (also what the net layer embeds): sender U32 LE,
// seq U32, timestamp U32, flags U8, length U16, payload.
inline std::vector<uint8_t> SerializeVoicePacket(const VoicePacket& p) {
    std::vector<uint8_t> out;
    out.reserve(15 + p.payload.size());
    auto put32 = [&](uint32_t v) {
        for (int i = 0; i < 4; ++i)
            out.push_back(uint8_t((v >> (i * 8)) & 0xffu));
    };
    put32(p.senderId);
    put32(p.seq);
    put32(p.timestampMs);
    out.push_back(p.flags);
    const uint16_t len =
        uint16_t(std::min(p.payload.size(), kVoiceMaxPayload));
    out.push_back(uint8_t(len & 0xffu));
    out.push_back(uint8_t(len >> 8));
    out.insert(out.end(), p.payload.begin(), p.payload.begin() + len);
    return out;
}
inline bool ParseVoicePacket(const uint8_t* data, size_t size,
                             VoicePacket& out) {
    if (!data || size < 15) return false;
    auto get32 = [&](size_t at) {
        return uint32_t(data[at]) | (uint32_t(data[at + 1]) << 8) |
               (uint32_t(data[at + 2]) << 16) |
               (uint32_t(data[at + 3]) << 24);
    };
    out.senderId = get32(0);
    out.seq = get32(4);
    out.timestampMs = get32(8);
    out.flags = data[12];
    const size_t len = size_t(data[13]) | (size_t(data[14]) << 8);
    if (len > kVoiceMaxPayload || size < 15 + len) return false;
    out.payload.assign(data + 15, data + 15 + len);
    return true;
}

// --- G.711 mu-law codec ---------------------------------------------------
inline uint8_t MuLawEncodeSample(float sample) {
    constexpr float kMu = 255.0f;
    const float x = Clamp(sample, -1.0f, 1.0f);
    const float y = std::log(1.0f + kMu * std::fabs(x)) /
                    std::log(1.0f + kMu);
    const int magnitude = int(y * 127.0f + 0.5f);
    const int code = (x < 0.0f ? 0x80 : 0x00) | magnitude;
    return uint8_t(~code & 0xff); // G.711 stores the complement
}
inline float MuLawDecodeSample(uint8_t byte) {
    constexpr float kMu = 255.0f;
    const int code = ~byte & 0xff;
    const float y = float(code & 0x7f) / 127.0f;
    const float x =
        (std::pow(1.0f + kMu, y) - 1.0f) / kMu;
    return (code & 0x80) ? -x : x;
}
inline std::vector<uint8_t> MuLawEncode(const float* samples, int count) {
    std::vector<uint8_t> out;
    out.reserve(size_t(std::max(0, count)));
    for (int i = 0; i < count; ++i)
        out.push_back(MuLawEncodeSample(samples[i]));
    return out;
}
inline std::vector<float> MuLawDecode(const uint8_t* data, size_t count) {
    std::vector<float> out;
    out.reserve(count);
    for (size_t i = 0; i < count; ++i)
        out.push_back(MuLawDecodeSample(data[i]));
    return out;
}

// --- mic level meter --------------------------------------------------------
struct LevelMeter {
    float rms = 0.0f;       // latest frame RMS, 0..1
    float peak = 0.0f;      // latest frame peak
    float smoothed = 0.0f;  // display level (fast attack, slow decay)
    float peakHold = 0.0f;  // held peak marker, decays slowly

    void Update(const float* samples, int count) {
        if (!samples || count <= 0) return;
        double sum = 0.0;
        float pk = 0.0f;
        for (int i = 0; i < count; ++i) {
            const float s = Clamp(samples[i], -1.0f, 1.0f);
            sum += double(s) * double(s);
            pk = std::max(pk, std::fabs(s));
        }
        rms = float(std::sqrt(sum / double(count)));
        peak = pk;
        smoothed = std::max(rms * 1.6f, smoothed * 0.82f);
        peakHold = std::max(pk, peakHold * 0.985f);
    }
    void Decay(float dt) {
        const float k = std::exp(-dt * 6.0f);
        smoothed *= k;
        rms *= k;
        peak *= k;
        peakHold *= std::exp(-dt * 0.7f);
        if (smoothed < 0.001f) smoothed = 0.0f;
    }
    float Level01() const { return Clamp(smoothed, 0.0f, 1.0f); }
    float Peak01() const { return Clamp(peakHold, 0.0f, 1.0f); }
    float Db() const {
        return rms > 1e-6f ? 20.0f * std::log10(rms) : -90.0f;
    }
};

// --- capture ---------------------------------------------------------------
struct IVoiceCapture {
    virtual ~IVoiceCapture() = default;
    virtual bool Available() const = 0;
    virtual const char* Name() const = 0;
    // Fill `samples` mono float frames at kVoiceSampleRate.
    // False = no frame right now (meter/packets just skip).
    virtual bool ReadFrame(float* out, int samples) = 0;
};

// Placeholder until a WASAPI/ALSA capture backend lands. Silence
// mode reports unavailable (honest "no mic"); TestTone mode feeds
// a soft 220 Hz tone so PTT, the meter, packets and playback can
// be exercised end-to-end (config voice.testTone 1).
class StubVoiceCapture : public IVoiceCapture {
public:
    enum class Mode { Silence, TestTone };
    Mode mode = Mode::Silence;
    float toneHz = 220.0f;
    float toneAmplitude = 0.35f;

    bool Available() const override { return mode == Mode::TestTone; }
    const char* Name() const override {
        return mode == Mode::TestTone ? "stub test tone"
                                      : "stub (no mic API)";
    }
    bool ReadFrame(float* out, int samples) override {
        if (!out || samples <= 0) return false;
        if (mode == Mode::Silence) {
            std::fill(out, out + samples, 0.0f);
            return true; // frames flow, meter honestly reads zero
        }
        for (int i = 0; i < samples; ++i) {
            phase_ += 2.0f * kPi * toneHz / float(kVoiceSampleRate);
            if (phase_ > 2.0f * kPi) phase_ -= 2.0f * kPi;
            out[i] = std::sin(phase_) * toneAmplitude;
        }
        return true;
    }

private:
    float phase_ = 0.0f;
};

// One decoded playback frame, ready for the mixer voice stream.
struct VoicePlaybackFrame {
    uint32_t senderId = 0;
    std::vector<float> samples; // mono, kVoiceSampleRate
    bool concealed = false;     // silence filling a lost frame
};

struct VoiceStats {
    uint64_t packetsSent = 0;
    uint64_t packetsReceived = 0;
    uint64_t packetsDropped = 0; // dup/late/oversize/muted/own
    uint64_t framesConcealed = 0;
    uint64_t framesPlayed = 0;
};

class VoiceChat {
public:
    struct Config {
        int jitterBufferFrames = 3;   // frames buffered before play
        int maxBufferedFrames = 25;   // 500 ms cap per sender
        float gapConcealSec = 0.06f;  // wait for a missing frame
        float speakingHoldSec = 0.35f;
        float vadThreshold = 0.02f;   // meter level = "speaking"
    };
    Config cfg;

    void SetLocalId(uint32_t id) { localId_ = id; }
    uint32_t LocalId() const { return localId_; }
    void SetMuted(bool muted) { muted_ = muted; }
    bool Muted() const { return muted_; }
    void SetDeafened(bool deafened) { deafened_ = deafened; }
    bool Deafened() const { return deafened_; }
    void MuteSender(uint32_t id, bool mute) {
        if (mute) mutedSenders_[id] = true;
        else mutedSenders_.erase(id);
    }
    bool SenderMuted(uint32_t id) const {
        return mutedSenders_.count(id) != 0;
    }

    // Push-to-talk (hold V). Release queues an End packet so peers
    // drop the speaking indicator immediately.
    void SetPushToTalk(bool held) {
        if (held == pttHeld_) return;
        pttHeld_ = held;
        if (!held && transmitting_) {
            VoicePacket end;
            end.senderId = localId_;
            end.seq = nextSeq_++;
            end.timestampMs = uint32_t(time_ * 1000.0);
            end.flags = kVoiceFlagEnd;
            outgoing_.push_back(std::move(end));
            stats_.packetsSent++;
            transmitting_ = false;
        }
        if (!held) frameAccumulator_ = 0.0f;
    }
    bool PushToTalkHeld() const { return pttHeld_; }
    bool Transmitting() const { return transmitting_; }
    // Local speaking = PTT held and the meter hears something
    // (with the silence stub this stays false: honest no-mic).
    bool LocalSpeaking() const {
        return transmitting_ && meter_.Level01() > cfg.vadThreshold;
    }
    float LocalLevel01() const { return meter_.Level01(); }
    float LocalPeak01() const { return meter_.Peak01(); }
    const LevelMeter& Meter() const { return meter_; }

    // Capture + encode while PTT is held (one packet per 20 ms).
    // Also advances speaking timers and jitter-buffer release.
    void Tick(float dt, IVoiceCapture* capture) {
        time_ += dt;
        if (pttHeld_ && !muted_ && capture) {
            frameAccumulator_ += dt;
            const float frameSec =
                float(kVoiceFrameMs) / 1000.0f;
            int frames = 0;
            while (frameAccumulator_ >= frameSec && frames < 5) {
                frameAccumulator_ -= frameSec;
                ++frames;
                float samples[kVoiceFrameSamples];
                if (!capture->ReadFrame(samples, kVoiceFrameSamples))
                    continue;
                meter_.Update(samples, kVoiceFrameSamples);
                VoicePacket packet;
                packet.senderId = localId_;
                packet.seq = nextSeq_++;
                packet.timestampMs = uint32_t(time_ * 1000.0);
                packet.flags =
                    transmitting_ ? kVoiceFlagNone : kVoiceFlagStart;
                packet.payload =
                    MuLawEncode(samples, kVoiceFrameSamples);
                outgoing_.push_back(std::move(packet));
                stats_.packetsSent++;
                transmitting_ = true;
            }
            if (frameAccumulator_ >= frameSec)
                frameAccumulator_ = 0.0f; // hitch: drop backlog
        } else {
            meter_.Decay(dt);
        }
        UpdateReceivers(dt);
    }

    // Feed one captured frame directly (real capture callback /
    // tests), bypassing the Tick accumulator.
    void InjectLocalFrame(const float* samples, int count) {
        if (!samples || count <= 0 || muted_) return;
        meter_.Update(samples, count);
        VoicePacket packet;
        packet.senderId = localId_;
        packet.seq = nextSeq_++;
        packet.timestampMs = uint32_t(time_ * 1000.0);
        packet.flags = transmitting_ ? kVoiceFlagNone : kVoiceFlagStart;
        packet.payload = MuLawEncode(
            samples, std::min(count, kVoiceFrameSamples));
        outgoing_.push_back(std::move(packet));
        stats_.packetsSent++;
        transmitting_ = true;
    }

    std::vector<VoicePacket> DrainOutgoing() {
        std::vector<VoicePacket> out;
        out.swap(outgoing_);
        return out;
    }

    // Incoming relayed packet (net layer already authenticated the
    // sender as a squadmate; we still drop own/muted/oversize).
    void OnPacket(const VoicePacket& packet) {
        if (packet.senderId == localId_ || deafened_ ||
            SenderMuted(packet.senderId) ||
            packet.payload.size() > kVoiceMaxPayload) {
            stats_.packetsDropped++;
            return;
        }
        stats_.packetsReceived++;
        Receiver& rx = receivers_[packet.senderId];
        rx.lastPacketAt = time_;
        if (packet.flags & kVoiceFlagStart) {
            // New transmission: resync sequence expectations.
            rx.frames.clear();
            rx.nextSeq = packet.seq;
            rx.started = false;
            rx.gapWait = 0.0f;
        }
        if (packet.flags & kVoiceFlagEnd) {
            rx.endSeen = true;
            rx.speakingUntil = time_; // indicator off now
            return;
        }
        if (packet.payload.empty()) return;
        if (!rx.haveSeq) {
            rx.haveSeq = true;
            rx.nextSeq = packet.seq;
        }
        // Duplicate or already played/concealed past: drop.
        if (int32_t(packet.seq - rx.nextSeq) < 0 ||
            rx.frames.count(packet.seq)) {
            stats_.packetsDropped++;
            return;
        }
        std::vector<float> decoded =
            MuLawDecode(packet.payload.data(), packet.payload.size());
        rx.meter.Update(decoded.data(), int(decoded.size()));
        rx.speakingUntil = time_ + cfg.speakingHoldSec;
        rx.frames[packet.seq] = std::move(decoded);
        while (int(rx.frames.size()) > cfg.maxBufferedFrames) {
            // Overflow (burst / stall): skip to the newest window.
            rx.nextSeq = rx.frames.begin()->first + 1;
            rx.frames.erase(rx.frames.begin());
            stats_.packetsDropped++;
        }
    }

    bool IsSpeaking(uint32_t id) const {
        if (id == localId_) return LocalSpeaking();
        auto it = receivers_.find(id);
        return it != receivers_.end() && time_ < it->second.speakingUntil;
    }
    float SpeakingLevel(uint32_t id) const {
        if (id == localId_) return LocalLevel01();
        auto it = receivers_.find(id);
        return it != receivers_.end() ? it->second.meter.Level01()
                                     : 0.0f;
    }
    // Any remote talker right now (HUD / music ducking).
    bool AnyoneSpeaking() const {
        if (LocalSpeaking()) return true;
        for (const auto& kv : receivers_)
            if (time_ < kv.second.speakingUntil) return true;
        return false;
    }

    // Decoded frames released by the jitter buffer, in order per
    // sender. The app pushes these into the mixer voice stream.
    std::vector<VoicePlaybackFrame> DrainPlayback() {
        std::vector<VoicePlaybackFrame> out;
        out.swap(playback_);
        return out;
    }

    const VoiceStats& Stats() const { return stats_; }
    void Reset() {
        outgoing_.clear();
        playback_.clear();
        receivers_.clear();
        mutedSenders_.clear();
        pttHeld_ = transmitting_ = false;
        frameAccumulator_ = 0.0f;
        meter_ = LevelMeter{};
        stats_ = VoiceStats{};
    }

private:
    struct Receiver {
        std::map<uint32_t, std::vector<float>> frames; // seq -> PCM
        uint32_t nextSeq = 0;
        bool haveSeq = false;
        bool started = false;  // jitter target reached, playing
        bool endSeen = false;
        float gapWait = 0.0f;
        double lastPacketAt = -1e9;
        double speakingUntil = -1e9;
        LevelMeter meter;
    };

    void UpdateReceivers(float dt) {
        for (auto& kv : receivers_) {
            Receiver& rx = kv.second;
            rx.meter.Decay(dt);
            if (!rx.started) {
                if (int(rx.frames.size()) >= cfg.jitterBufferFrames ||
                    rx.endSeen)
                    rx.started = true;
                else
                    continue;
            }
            // Release every contiguous frame; conceal a gap only
            // after waiting gapConcealSec for the missing packet.
            while (!rx.frames.empty()) {
                auto it = rx.frames.find(rx.nextSeq);
                if (it != rx.frames.end()) {
                    VoicePlaybackFrame frame;
                    frame.senderId = kv.first;
                    frame.samples = std::move(it->second);
                    rx.frames.erase(it);
                    rx.nextSeq++;
                    rx.gapWait = 0.0f;
                    playback_.push_back(std::move(frame));
                    stats_.framesPlayed++;
                    continue;
                }
                // Missing nextSeq but later frames exist: gap.
                rx.gapWait += dt;
                if (rx.gapWait >= cfg.gapConcealSec || rx.endSeen) {
                    VoicePlaybackFrame frame;
                    frame.senderId = kv.first;
                    frame.samples.assign(kVoiceFrameSamples, 0.0f);
                    frame.concealed = true;
                    playback_.push_back(std::move(frame));
                    stats_.framesConcealed++;
                    stats_.framesPlayed++;
                    rx.nextSeq++;
                    rx.gapWait = 0.0f;
                    continue;
                }
                break;
            }
            if (rx.frames.empty() && rx.endSeen) {
                rx.endSeen = false;
                rx.started = false;
                rx.haveSeq = false;
            }
        }
    }

    uint32_t localId_ = 0;
    uint32_t nextSeq_ = 1;
    bool pttHeld_ = false;
    bool transmitting_ = false;
    bool muted_ = false;
    bool deafened_ = false;
    float frameAccumulator_ = 0.0f;
    double time_ = 0.0;
    LevelMeter meter_;
    std::vector<VoicePacket> outgoing_;
    std::vector<VoicePlaybackFrame> playback_;
    std::map<uint32_t, Receiver> receivers_;
    std::map<uint32_t, bool> mutedSenders_;
    VoiceStats stats_;
};

} // namespace ne::audio
