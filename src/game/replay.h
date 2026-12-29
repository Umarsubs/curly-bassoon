// replay.h - recorded-position replay for killcam / spectate / theater.
//
// The match records every character (local player, bots, LAN remotes)
// at a fixed sample rate (default 10 Hz). Two retention modes share
// the recorder: a rolling ring buffer (last 30 s, killcam only) and
// full-match (ReplayConfig::fullMatch, the session default), which
// keeps the whole match so it can be saved to a replay file at match
// end and watched later in the lobby theater (game/theater.h). On
// death the session extracts a clip around the fatal moment and the
// killcam plays it back from the killer's eyes: positions, facing,
// health and weapon are interpolated between samples, so playback is
// smooth even though recording is cheap. The zone circle is recorded
// alongside (1 Hz) so theater playback shows the wall where it was.
//
// Header-only like drop.h / player.h. Times are match seconds
// (monotonic, caller-owned clock); positions are feet, metres, Z-up.
#pragma once
#include <core/math.h>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <unordered_map>
#include <vector>

namespace ne::game {

struct ReplaySample {
    float t = 0.0f;          // match time, seconds
    uint32_t id = 0;         // gamemode player id (0 = local player)
    Vec3 position;           // feet
    float yawDeg = 0.0f;     // look yaw (killcam camera)
    float pitchDeg = 0.0f;   // look pitch
    float health = 100.0f;
    bool alive = true;
    bool downed = false;
    int weaponId = -1;       // catalog id, -1 = unknown/none
    bool firing = false;     // muzzle flash / tracer cue in playback
};

enum class ReplayEventKind : uint8_t { Shot, Hit, Downed, Death, Revive };

struct ReplayEvent {
    float t = 0.0f;
    ReplayEventKind kind = ReplayEventKind::Shot;
    uint32_t actor = 0xFFFFFFFFu;  // shooter / reviver
    uint32_t target = 0xFFFFFFFFu; // victim (Hit/Downed/Death/Revive)
    Vec3 position;                 // actor position (muzzle origin)
    float amount = 0.0f;           // damage for Hit
    bool headshot = false;
};

// Zone circle at a match instant (theater wall / minimap playback).
struct ReplayZoneSample {
    float t = 0.0f;
    Vec3 center;          // z ignored
    float radius = 0.0f;
    Vec3 targetCenter;
    float targetRadius = 0.0f;
};

// A frozen slice of the recording, [start, end] in match seconds.
// Samples stay sorted by (t, id) as recorded; SampleAt interpolates.
struct ReplayClip {
    std::vector<ReplaySample> samples;
    std::vector<ReplayEvent> events;
    std::vector<ReplayZoneSample> zone;
    float start = 0.0f, end = 0.0f;

    bool Empty() const { return samples.empty(); }
    float Duration() const { return std::max(0.0f, end - start); }

    bool Has(uint32_t id) const {
        for (const auto& s : samples)
            if (s.id == id) return true;
        return false;
    }
    std::vector<uint32_t> Entities() const {
        std::vector<uint32_t> out;
        for (const auto& s : samples)
            if (std::find(out.begin(), out.end(), s.id) == out.end())
                out.push_back(s.id);
        return out;
    }

    // Interpolated state of one entity at match time t (clamped to
    // the clip). False when the entity was never recorded.
    // Per-entity sample index for long (full-match) clips: theater
    // playback samples every entity every frame, and a linear scan
    // over a whole match would be millions of steps per frame.
    // Rebuilt lazily whenever the sample count changes.
    void BuildIndex() const {
        index_.clear();
        for (size_t i = 0; i < samples.size(); ++i)
            index_[samples[i].id].push_back(i);
        indexedCount_ = samples.size();
    }

    bool SampleAt(uint32_t id, float t, ReplaySample& out) const {
        const ReplaySample* prev = nullptr;
        const ReplaySample* next = nullptr;
        if (samples.size() > 4096) {
            if (indexedCount_ != samples.size()) BuildIndex();
            auto it = index_.find(id);
            if (it == index_.end()) return false;
            const std::vector<size_t>& rows = it->second;
            // Binary search this entity's rows by time.
            size_t lo = 0, hi = rows.size();
            while (lo < hi) {
                size_t mid = (lo + hi) / 2;
                if (samples[rows[mid]].t <= t) lo = mid + 1;
                else hi = mid;
            }
            if (lo > 0) prev = &samples[rows[lo - 1]];
            if (lo < rows.size()) next = &samples[rows[lo]];
            // Exact-time sample: prev is that sample, next is later;
            // the lerp below lands on prev (f = 0). Match the
            // linear path, which pairs it with itself.
            if (prev && prev->t == t) next = prev;
        } else {
            for (const auto& s : samples) {
                if (s.id != id) continue;
                if (s.t <= t) prev = &s;
                if (s.t >= t && !next) next = &s;
            }
        }
        if (!prev && !next) return false;
        if (!prev) { out = *next; return true; }
        if (!next || next == prev || next->t <= prev->t) {
            out = *prev;
            return true;
        }
        float f = Clamp((t - prev->t) / (next->t - prev->t), 0.0f, 1.0f);
        out = *prev;
        out.t = t;
        out.position = prev->position +
                       (next->position - prev->position) * f;
        out.yawDeg = prev->yawDeg + WrapDeg(next->yawDeg - prev->yawDeg) * f;
        out.pitchDeg = Lerp(prev->pitchDeg, next->pitchDeg, f);
        out.health = Lerp(prev->health, next->health, f);
        // Discrete state flips at the later sample, not mid-lerp:
        // the victim reads alive right up to the recorded death.
        if (f >= 0.999f) {
            out.alive = next->alive;
            out.downed = next->downed;
        }
        out.firing = prev->firing || next->firing;
        if (next->weaponId >= 0) out.weaponId = next->weaponId;
        return true;
    }

    // Events in [t0, t1], in recorded order (killcam shot markers).
    std::vector<ReplayEvent> EventsBetween(float t0, float t1) const {
        std::vector<ReplayEvent> out;
        for (const auto& e : events)
            if (e.t >= t0 && e.t <= t1) out.push_back(e);
        return out;
    }

    // Interpolated zone circle at match time t. False when the
    // recording carries no zone track (zone off / old clip).
    bool ZoneAt(float t, ReplayZoneSample& out) const {
        if (zone.empty()) return false;
        const ReplayZoneSample* prev = &zone.front();
        const ReplayZoneSample* next = nullptr;
        for (const auto& z : zone) {
            if (z.t <= t) prev = &z;
            if (z.t >= t && !next) next = &z;
        }
        if (!next || next == prev || next->t <= prev->t) {
            out = *prev;
            return true;
        }
        float f = Clamp((t - prev->t) / (next->t - prev->t), 0.0f, 1.0f);
        out = *prev;
        out.t = t;
        out.center = prev->center + (next->center - prev->center) * f;
        out.radius = Lerp(prev->radius, next->radius, f);
        out.targetCenter =
            prev->targetCenter + (next->targetCenter - prev->targetCenter) * f;
        out.targetRadius = Lerp(prev->targetRadius, next->targetRadius, f);
        return true;
    }

    static float WrapDeg(float d) {
        while (d > 180.0f) d -= 360.0f;
        while (d < -180.0f) d += 360.0f;
        return d;
    }

private:
    mutable std::unordered_map<uint32_t, std::vector<size_t>> index_;
    mutable size_t indexedCount_ = size_t(-1);
};

struct ReplayConfig {
    float sampleIntervalSec = 0.1f; // 10 Hz
    float retainSec = 30.0f;        // ring-buffer depth (not fullMatch)
    size_t maxEvents = 512;
    // Full-match recording for the replay theater: retainSec is
    // ignored and the whole match is kept (bounded by maxSamples /
    // maxEvents safety caps, oldest dropped first). 10 Hz x ~17
    // characters x 30 min is ~300k samples, a few MB on disk.
    bool fullMatch = false;
    size_t maxSamples = 2000000;
};

class ReplayRecorder {
public:
    ReplayConfig cfg;

    void Begin(float now) {
        samples_.clear();
        events_.clear();
        zone_.clear();
        nextSampleAt_ = now;
        begun_ = true;
    }
    void Clear() {
        samples_.clear();
        events_.clear();
        zone_.clear();
        begun_ = false;
    }
    bool Recording() const { return begun_; }

    // True when a frame is due; the caller then AddSample()s every
    // character once and calls CommitFrame(now) to prune + reschedule.
    bool Due(float now) const { return begun_ && now >= nextSampleAt_; }

    void AddSample(const ReplaySample& s) {
        if (!begun_) return;
        samples_.push_back(s);
    }
    void CommitFrame(float now) {
        if (!begun_) return;
        // Catch up without bursting: next frame is one interval out
        // even after a hitch, never a stack of back-filled frames.
        nextSampleAt_ = now + std::max(0.01f, cfg.sampleIntervalSec);
        Prune(now);
    }
    // Zone circle, recorded at a lower rate than characters
    // (caller throttles to ~1 Hz; duplicates at the same t replace).
    void AddZoneSample(const ReplayZoneSample& z) {
        if (!begun_) return;
        if (!zone_.empty() && zone_.back().t == z.t) zone_.back() = z;
        else zone_.push_back(z);
    }
    void AddEvent(const ReplayEvent& e) {
        if (!begun_) return;
        events_.push_back(e);
        if (events_.size() > cfg.maxEvents)
            events_.erase(events_.begin(),
                          events_.begin() +
                              (events_.size() - cfg.maxEvents));
    }

    // Freeze [t0, t1] into a clip (killcam window around a death).
    ReplayClip Extract(float t0, float t1) const {
        ReplayClip clip;
        clip.start = t0;
        clip.end = std::max(t0, t1);
        for (const auto& s : samples_)
            if (s.t >= t0 && s.t <= t1) clip.samples.push_back(s);
        for (const auto& e : events_)
            if (e.t >= t0 && e.t <= t1) clip.events.push_back(e);
        for (const auto& z : zone_)
            if (z.t >= t0 && z.t <= t1) clip.zone.push_back(z);
        return clip;
    }

    // The whole recording as one clip (theater save at match end).
    // endTime clamps the tail (results-screen seconds after the
    // match actually ended are not part of the replay).
    ReplayClip ExtractAll(float endTime) const {
        float t0 = samples_.empty() ? 0.0f : samples_.front().t;
        return Extract(t0, std::max(t0, endTime));
    }

    size_t SampleCount() const { return samples_.size(); }
    size_t EventCount() const { return events_.size(); }
    size_t ZoneSampleCount() const { return zone_.size(); }
    float OldestTime() const {
        return samples_.empty() ? 0.0f : samples_.front().t;
    }
    float NewestTime() const {
        return samples_.empty() ? 0.0f : samples_.back().t;
    }

private:
    void Prune(float now) {
        if (cfg.fullMatch) {
            // Keep everything; only the safety caps bite.
            if (samples_.size() > cfg.maxSamples)
                samples_.erase(samples_.begin(),
                               samples_.begin() +
                                   (samples_.size() - cfg.maxSamples));
            return;
        }
        float cutoff = now - std::max(1.0f, cfg.retainSec);
        size_t drop = 0;
        while (drop < samples_.size() && samples_[drop].t < cutoff)
            ++drop;
        if (drop) samples_.erase(samples_.begin(), samples_.begin() + drop);
        size_t dropEv = 0;
        while (dropEv < events_.size() && events_[dropEv].t < cutoff)
            ++dropEv;
        if (dropEv)
            events_.erase(events_.begin(), events_.begin() + dropEv);
        size_t dropZone = 0;
        while (dropZone < zone_.size() && zone_[dropZone].t < cutoff)
            ++dropZone;
        if (dropZone)
            zone_.erase(zone_.begin(), zone_.begin() + dropZone);
    }

    std::vector<ReplaySample> samples_;
    std::vector<ReplayEvent> events_;
    std::vector<ReplayZoneSample> zone_;
    float nextSampleAt_ = 0.0f;
    bool begun_ = false;
};

} // namespace ne::game
