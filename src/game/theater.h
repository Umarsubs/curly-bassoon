// theater.h - replay theater: saved match replays + playback.
//
// At match end the session saves the full-match recording
// (game/replay.h, ReplayConfig::fullMatch) to a .nereplay file in
// the replay library folder (config game.replayDir, default
// "replays"). The lobby Theater screen lists the library
// (ListReplays reads only each file's header) and WATCH loads one
// into the map scene, where TheaterPlayer drives playback:
//
//   timeline   play/pause, scrub (seek keys, hold A/D, click the
//              HUD timeline), step +-5 s, death markers on the bar
//   speed      0.25x / 0.5x / 1x / 2x / 4x / 8x
//   cameras    first-person (target's eyes), third-person orbit,
//              free-cam fly; cycle the watched player through the
//              whole roster (not just teammates)
//
// File format: little-endian binary, magic "NERP", versioned,
// FNV-1a checksum trailer; counts/strings are capped on load so a
// corrupt or truncated file fails cleanly instead of allocating
// gigabytes. Saves are atomic (write .tmp, rename) and the library
// prunes to the newest N replays. Header-only like replay.h.
#pragma once
#include <core/math.h>
#include <game/replay.h>
#include <game/spectate.h> // SpectateCamera pose type
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <string>
#include <utility>
#include <vector>

namespace ne::game {

inline constexpr const char* kReplayExtension = ".nereplay";
inline constexpr int kReplayKeepDefault = 20;

// ---- replay file ------------------------------------------------------

struct ReplayRosterEntry {
    uint32_t id = 0;
    std::string name;
    int squad = -1;
    int slot = -1;
    bool isLocal = false;
};

struct ReplayMeta {
    uint64_t matchId = 0;
    int64_t recordedAtUnix = 0; // wall clock at save, for the list
    std::string mapName;        // display name ("mp_lobby", "Island")
    std::string mapPath;        // .map path to reload ("" = terrain)
    std::string modeName;       // "Squad", "Solo", "LAN", ...
    std::string playerName;     // local player
    int placement = 0;          // squad placement, 0 = unknown
    int totalSquads = 0;
    int totalPlayers = 0;
    int kills = 0;              // local kills
    bool won = false;
    float durationSec = 0.0f;
    float sampleIntervalSec = 0.1f;
    uint32_t localId = 0;

    // "#3 / 25 - 4 KILLS - 12:34" style list subtitle.
    std::string SummaryLine() const {
        char buf[160];
        int total = std::max(0, int(durationSec));
        if (placement > 0)
            std::snprintf(buf, sizeof(buf), "#%d / %d   %d KILLS   %d:%02d%s",
                          placement, std::max(placement, totalSquads),
                          kills, total / 60, total % 60,
                          won ? "   WINNER" : "");
        else
            std::snprintf(buf, sizeof(buf), "%d KILLS   %d:%02d", kills,
                          total / 60, total % 60);
        return buf;
    }
};

struct ReplayFile {
    ReplayMeta meta;
    std::vector<ReplayRosterEntry> roster;
    ReplayClip clip; // full match, start ~0

    const ReplayRosterEntry* Roster(uint32_t id) const {
        for (const auto& r : roster)
            if (r.id == id) return &r;
        return nullptr;
    }
    std::string NameFor(uint32_t id) const {
        const ReplayRosterEntry* r = Roster(id);
        return r ? r->name : "PLAYER " + std::to_string(id);
    }
};

namespace replayio {

inline uint32_t Fnv1a(const uint8_t* data, size_t n) {
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < n; ++i) {
        h ^= data[i];
        h *= 16777619u;
    }
    return h;
}

struct Writer {
    std::vector<uint8_t> buf;
    void Raw(const void* p, size_t n) {
        const uint8_t* b = static_cast<const uint8_t*>(p);
        buf.insert(buf.end(), b, b + n);
    }
    void U8(uint8_t v) { buf.push_back(v); }
    void U32(uint32_t v) {
        for (int i = 0; i < 4; ++i) buf.push_back(uint8_t(v >> (8 * i)));
    }
    void U64(uint64_t v) {
        for (int i = 0; i < 8; ++i) buf.push_back(uint8_t(v >> (8 * i)));
    }
    void I32(int32_t v) { U32(uint32_t(v)); }
    void I64(int64_t v) { U64(uint64_t(v)); }
    void F32(float v) {
        uint32_t bits;
        std::memcpy(&bits, &v, 4);
        U32(bits);
    }
    void Str(const std::string& s) {
        uint32_t n = uint32_t(std::min<size_t>(s.size(), 1024));
        U32(n);
        Raw(s.data(), n);
    }
    void Vec(Vec3 v) { F32(v.x); F32(v.y); F32(v.z); }
};

struct Reader {
    const uint8_t* p = nullptr;
    size_t n = 0, at = 0;
    bool ok = true;
    bool Need(size_t k) {
        if (at + k > n) { ok = false; return false; }
        return true;
    }
    uint8_t U8() { return Need(1) ? p[at++] : 0; }
    uint32_t U32() {
        if (!Need(4)) return 0;
        uint32_t v = 0;
        for (int i = 0; i < 4; ++i) v |= uint32_t(p[at++]) << (8 * i);
        return v;
    }
    uint64_t U64() {
        if (!Need(8)) return 0;
        uint64_t v = 0;
        for (int i = 0; i < 8; ++i) v |= uint64_t(p[at++]) << (8 * i);
        return v;
    }
    int32_t I32() { return int32_t(U32()); }
    int64_t I64() { return int64_t(U64()); }
    float F32() {
        uint32_t bits = U32();
        float v;
        std::memcpy(&v, &bits, 4);
        return v;
    }
    std::string Str() {
        uint32_t len = U32();
        if (len > 1024 || !Need(len)) { ok = false; return {}; }
        std::string s(reinterpret_cast<const char*>(p + at), len);
        at += len;
        return s;
    }
    Vec3 Vec() { float x = F32(), y = F32(), z = F32(); return {x, y, z}; }
    // Count field with a sanity cap (corrupt file guard).
    uint32_t Count(uint32_t cap) {
        uint32_t c = U32();
        if (c > cap) ok = false;
        return std::min(c, cap);
    }
};

inline void WriteMeta(Writer& w, const ReplayMeta& m) {
    w.U64(m.matchId);
    w.I64(m.recordedAtUnix);
    w.F32(m.durationSec);
    w.F32(m.sampleIntervalSec);
    w.I32(m.placement);
    w.I32(m.totalSquads);
    w.I32(m.totalPlayers);
    w.I32(m.kills);
    w.U8(m.won ? 1 : 0);
    w.U32(m.localId);
    w.Str(m.mapName);
    w.Str(m.mapPath);
    w.Str(m.modeName);
    w.Str(m.playerName);
}
inline bool ReadMeta(Reader& r, ReplayMeta& m) {
    m.matchId = r.U64();
    m.recordedAtUnix = r.I64();
    m.durationSec = r.F32();
    m.sampleIntervalSec = r.F32();
    m.placement = r.I32();
    m.totalSquads = r.I32();
    m.totalPlayers = r.I32();
    m.kills = r.I32();
    m.won = r.U8() != 0;
    m.localId = r.U32();
    m.mapName = r.Str();
    m.mapPath = r.Str();
    m.modeName = r.Str();
    m.playerName = r.Str();
    return r.ok;
}

} // namespace replayio

// Serialize + write atomically (path + ".tmp", then rename).
inline bool SaveReplayFile(const std::string& path, const ReplayFile& file,
                           std::string& error) {
    using namespace replayio;
    Writer w;
    w.Raw("NERP", 4);
    w.U32(1); // version
    WriteMeta(w, file.meta);
    w.U32(uint32_t(file.roster.size()));
    for (const auto& r : file.roster) {
        w.U32(r.id);
        w.I32(r.squad);
        w.I32(r.slot);
        w.U8(r.isLocal ? 1 : 0);
        w.Str(r.name);
    }
    w.F32(file.clip.start);
    w.F32(file.clip.end);
    w.U32(uint32_t(file.clip.samples.size()));
    for (const auto& s : file.clip.samples) {
        w.F32(s.t);
        w.U32(s.id);
        w.Vec(s.position);
        w.F32(s.yawDeg);
        w.F32(s.pitchDeg);
        w.F32(s.health);
        w.U8(s.alive ? 1 : 0);
        w.U8(s.downed ? 1 : 0);
        w.U8(s.firing ? 1 : 0);
        w.I32(s.weaponId);
    }
    w.U32(uint32_t(file.clip.events.size()));
    for (const auto& e : file.clip.events) {
        w.F32(e.t);
        w.U8(uint8_t(e.kind));
        w.U32(e.actor);
        w.U32(e.target);
        w.Vec(e.position);
        w.F32(e.amount);
        w.U8(e.headshot ? 1 : 0);
    }
    w.U32(uint32_t(file.clip.zone.size()));
    for (const auto& z : file.clip.zone) {
        w.F32(z.t);
        w.Vec(z.center);
        w.F32(z.radius);
        w.Vec(z.targetCenter);
        w.F32(z.targetRadius);
    }
    w.U32(Fnv1a(w.buf.data(), w.buf.size()));

    std::string tmp = path + ".tmp";
    {
        std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
        if (!out) {
            error = "cannot open " + tmp;
            return false;
        }
        out.write(reinterpret_cast<const char*>(w.buf.data()),
                  std::streamsize(w.buf.size()));
        if (!out) {
            error = "write failed: " + tmp;
            return false;
        }
    }
    std::error_code ec;
    std::filesystem::remove(path, ec); // Windows rename won't replace
    std::filesystem::rename(tmp, path, ec);
    if (ec) {
        error = "rename to " + path + " failed";
        std::filesystem::remove(tmp, ec);
        return false;
    }
    return true;
}

inline bool LoadReplayFile(const std::string& path, ReplayFile& out,
                           std::string& error) {
    using namespace replayio;
    std::ifstream in(path, std::ios::binary | std::ios::ate);
    if (!in) {
        error = "cannot open " + path;
        return false;
    }
    std::streamsize size = in.tellg();
    if (size < 16 || size > 512 * 1024 * 1024) {
        error = "bad replay size: " + path;
        return false;
    }
    std::vector<uint8_t> buf;
    buf.resize(size_t(size));
    in.seekg(0);
    if (!in.read(reinterpret_cast<char*>(buf.data()), size)) {
        error = "read failed: " + path;
        return false;
    }
    uint32_t stored = 0;
    for (int i = 0; i < 4; ++i)
        stored |= uint32_t(buf[buf.size() - 4 + i]) << (8 * i);
    if (stored != Fnv1a(buf.data(), buf.size() - 4)) {
        error = "replay checksum mismatch: " + path;
        return false;
    }
    Reader r{buf.data(), buf.size() - 4, 0, true};
    char magic[4] = {};
    if (r.Need(4)) {
        std::memcpy(magic, r.p + r.at, 4);
        r.at += 4;
    }
    if (std::memcmp(magic, "NERP", 4) != 0) {
        error = "not a replay file: " + path;
        return false;
    }
    uint32_t version = r.U32();
    if (version != 1) {
        error = "unsupported replay version " + std::to_string(version);
        return false;
    }
    ReplayFile file;
    if (!ReadMeta(r, file.meta)) {
        error = "truncated replay header: " + path;
        return false;
    }
    uint32_t rosterCount = r.Count(512);
    for (uint32_t i = 0; i < rosterCount && r.ok; ++i) {
        ReplayRosterEntry e;
        e.id = r.U32();
        e.squad = r.I32();
        e.slot = r.I32();
        e.isLocal = r.U8() != 0;
        e.name = r.Str();
        file.roster.push_back(std::move(e));
    }
    file.clip.start = r.F32();
    file.clip.end = r.F32();
    uint32_t sampleCount = r.Count(4000000);
    file.clip.samples.reserve(sampleCount);
    for (uint32_t i = 0; i < sampleCount && r.ok; ++i) {
        ReplaySample s;
        s.t = r.F32();
        s.id = r.U32();
        s.position = r.Vec();
        s.yawDeg = r.F32();
        s.pitchDeg = r.F32();
        s.health = r.F32();
        s.alive = r.U8() != 0;
        s.downed = r.U8() != 0;
        s.firing = r.U8() != 0;
        s.weaponId = r.I32();
        file.clip.samples.push_back(s);
    }
    uint32_t eventCount = r.Count(200000);
    for (uint32_t i = 0; i < eventCount && r.ok; ++i) {
        ReplayEvent e;
        e.t = r.F32();
        uint8_t kind = r.U8();
        e.kind = kind <= uint8_t(ReplayEventKind::Revive)
                     ? ReplayEventKind(kind)
                     : ReplayEventKind::Shot;
        e.actor = r.U32();
        e.target = r.U32();
        e.position = r.Vec();
        e.amount = r.F32();
        e.headshot = r.U8() != 0;
        file.clip.events.push_back(e);
    }
    uint32_t zoneCount = r.Count(100000);
    for (uint32_t i = 0; i < zoneCount && r.ok; ++i) {
        ReplayZoneSample z;
        z.t = r.F32();
        z.center = r.Vec();
        z.radius = r.F32();
        z.targetCenter = r.Vec();
        z.targetRadius = r.F32();
        file.clip.zone.push_back(z);
    }
    if (!r.ok) {
        error = "truncated replay: " + path;
        return false;
    }
    if (file.clip.end < file.clip.start)
        file.clip.end = file.clip.start;
    file.clip.BuildIndex();
    out = std::move(file);
    return true;
}

// Header-only read for the theater list (no checksum verify; a
// corrupt body still lists, WATCH then fails with the real error).
inline bool ReadReplayMeta(const std::string& path, ReplayMeta& out) {
    using namespace replayio;
    std::ifstream in(path, std::ios::binary);
    if (!in) return false;
    std::vector<uint8_t> buf(8192);
    in.read(reinterpret_cast<char*>(buf.data()),
            std::streamsize(buf.size()));
    buf.resize(size_t(in.gcount()));
    if (buf.size() < 16) return false;
    Reader r{buf.data(), buf.size(), 0, true};
    char magic[4] = {};
    std::memcpy(magic, r.p, 4);
    r.at += 4;
    if (std::memcmp(magic, "NERP", 4) != 0) return false;
    if (r.U32() != 1) return false;
    return ReadMeta(r, out);
}

// ---- replay library ---------------------------------------------------

struct ReplayLibraryEntry {
    std::string path;
    ReplayMeta meta;
    uint64_t fileSize = 0;
};

// All readable .nereplay files in dir, newest first. Missing dir =
// empty list (first run, nothing saved yet).
inline std::vector<ReplayLibraryEntry> ListReplays(const std::string& dir) {
    std::vector<ReplayLibraryEntry> out;
    std::error_code ec;
    if (dir.empty() || !std::filesystem::is_directory(dir, ec))
        return out;
    for (const auto& de : std::filesystem::directory_iterator(dir, ec)) {
        if (ec) break;
        if (!de.is_regular_file(ec)) continue;
        std::string path = de.path().string();
        if (de.path().extension().string() != kReplayExtension) continue;
        ReplayMeta meta;
        if (!ReadReplayMeta(path, meta)) continue;
        ReplayLibraryEntry entry;
        entry.path = path;
        entry.meta = std::move(meta);
        entry.fileSize = de.file_size(ec);
        out.push_back(std::move(entry));
    }
    std::sort(out.begin(), out.end(),
              [](const ReplayLibraryEntry& a, const ReplayLibraryEntry& b) {
                  if (a.meta.recordedAtUnix != b.meta.recordedAtUnix)
                      return a.meta.recordedAtUnix > b.meta.recordedAtUnix;
                  return a.path > b.path;
              });
    return out;
}

inline bool DeleteReplayFile(const std::string& path) {
    std::error_code ec;
    return std::filesystem::remove(path, ec) && !ec;
}

// Save into the library folder (created if needed) under a
// timestamped name, then prune to the newest maxKeep replays.
// Returns the saved path, or "" with error set.
inline std::string SaveReplayToLibrary(const std::string& dir,
                                       const ReplayFile& file, int maxKeep,
                                       std::string& error) {
    if (dir.empty()) {
        error = "no replay directory configured";
        return {};
    }
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    if (ec) {
        error = "cannot create replay dir " + dir;
        return {};
    }
    char name[96];
    std::snprintf(name, sizeof(name), "replay_%lld_%llx%s",
                  (long long)file.meta.recordedAtUnix,
                  (unsigned long long)file.meta.matchId,
                  kReplayExtension);
    std::string path = (std::filesystem::path(dir) / name).string();
    if (!SaveReplayFile(path, file, error)) return {};
    if (maxKeep > 0) {
        auto entries = ListReplays(dir); // newest first
        for (size_t i = size_t(maxKeep); i < entries.size(); ++i)
            DeleteReplayFile(entries[i].path);
    }
    return path;
}

// "2026-12-28 04:16" in local time, for theater rows.
inline std::string ReplayDateText(int64_t unixSec) {
    if (unixSec <= 0) return "unknown date";
    std::time_t t = std::time_t(unixSec);
    std::tm tm{};
#if defined(_WIN32)
    if (localtime_s(&tm, &t) != 0) return "unknown date";
#else
    if (!localtime_r(&t, &tm)) return "unknown date";
#endif
    char buf[64];
    std::snprintf(buf, sizeof(buf), "%04d-%02d-%02d %02d:%02d",
                  tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday, tm.tm_hour,
                  tm.tm_min);
    return buf;
}

// ---- playback ---------------------------------------------------------

enum class TheaterCameraMode : uint8_t {
    FirstPerson,  // watched player's eyes
    ThirdPerson,  // orbit around the watched player (mouse)
    FreeCam,      // detached fly camera
};

inline const char* TheaterCameraName(TheaterCameraMode m) {
    switch (m) {
        case TheaterCameraMode::FirstPerson: return "FIRST PERSON";
        case TheaterCameraMode::ThirdPerson: return "THIRD PERSON";
        case TheaterCameraMode::FreeCam: return "FREE CAM";
    }
    return "FIRST PERSON";
}

// Per-frame theater input; toggles/seeks are edges, scrub/move/look
// are held/analog. The session maps MapInput keys onto this.
struct TheaterInput {
    bool pauseToggle = false;   // Space
    bool seekBack = false;      // Left arrow: -seekStepSec
    bool seekForward = false;   // Right arrow: +seekStepSec
    float seekStepSec = 5.0f;
    float scrubAxis = 0.0f;     // A/D held: continuous scrub
    bool speedUp = false;       // ] / X
    bool speedDown = false;     // [ / Z
    bool cameraCycle = false;   // C
    bool cycleNext = false;     // E / LMB: next player
    bool cyclePrev = false;     // Q: previous player
    bool nextDeath = false;     // N: jump to next death marker
    float moveForward = 0.0f, moveRight = 0.0f, moveUp = 0.0f;
    float lookDX = 0.0f, lookDY = 0.0f;
    float padLookX = 0.0f, padLookY = 0.0f;
    bool fast = false;          // Shift: free-cam boost / fast scrub
};

struct TheaterTickEvents {
    std::vector<ReplayEvent> crossed; // events the playhead passed
    bool ended = false;               // reached the end this tick
    bool targetChanged = false;
};

class TheaterPlayer {
public:
    // Take ownership of a loaded replay; starts playing from 0
    // watching the local player in first person.
    void Load(ReplayFile file) {
        file_ = std::move(file);
        time_ = file_.clip.start;
        playing_ = true;
        speedIndex_ = 2; // 1x
        cameraMode_ = TheaterCameraMode::FirstPerson;
        targetId_ = file_.meta.localId;
        if (!file_.Roster(targetId_) && !file_.roster.empty())
            targetId_ = file_.roster.front().id;
        ReplaySample s;
        if (TargetState(s)) {
            orbitYawDeg_ = s.yawDeg;
            freePos_ = s.position + Vec3{0, 0, 1.62f};
            freeYawDeg_ = s.yawDeg;
            freePitchDeg_ = s.pitchDeg;
        }
        freeVel_ = Vec3{};
        orbitPitchDeg_ = 12.0f;
        loaded_ = true;
    }
    void Clear() {
        file_ = ReplayFile{};
        loaded_ = false;
        playing_ = false;
    }
    bool Loaded() const { return loaded_; }
    const ReplayFile& File() const { return file_; }
    const ReplayMeta& Meta() const { return file_.meta; }
    float Time() const { return time_; }
    float Start() const { return file_.clip.start; }
    float End() const { return file_.clip.end; }
    float Duration() const { return file_.clip.Duration(); }
    float Progress01() const {
        return Duration() > 0.0f
                   ? Clamp((time_ - Start()) / Duration(), 0.0f, 1.0f)
                   : 1.0f;
    }
    bool Playing() const { return playing_; }
    void Play() {
        if (time_ >= End()) time_ = Start(); // replay from the top
        playing_ = true;
    }
    void Pause() { playing_ = false; }
    void TogglePlay() { playing_ ? Pause() : Play(); }
    float Speed() const { return kSpeeds[speedIndex_]; }
    void CycleSpeed(int dir) {
        speedIndex_ = std::clamp(speedIndex_ + dir, 0, 5);
    }
    void SetSpeed(float speed) {
        int best = 2;
        for (int i = 0; i < 6; ++i)
            if (std::fabs(kSpeeds[i] - speed) <
                std::fabs(kSpeeds[best] - speed))
                best = i;
        speedIndex_ = best;
    }
    // Timeline scrub: absolute time, 0..1 fraction (HUD click), or
    // a relative step. Scrubbing never changes play/pause state.
    void Seek(float t) { time_ = Clamp(t, Start(), End()); }
    void Seek01(float frac) {
        Seek(Start() + Clamp(frac, 0.0f, 1.0f) * Duration());
    }
    void Step(float sec) { Seek(time_ + sec); }

    TheaterCameraMode CameraMode() const { return cameraMode_; }
    void SetCameraMode(TheaterCameraMode mode) {
        if (mode == cameraMode_) return;
        if (mode == TheaterCameraMode::FreeCam) {
            SpectateCamera cam = Camera(); // seed: no visual jump
            if (cam.valid) {
                freePos_ = cam.eye;
                freeYawDeg_ = cam.yawDeg;
                freePitchDeg_ = cam.pitchDeg;
            }
            freeVel_ = Vec3{};
        }
        if (mode == TheaterCameraMode::ThirdPerson) {
            ReplaySample s;
            if (TargetState(s)) orbitYawDeg_ = s.yawDeg;
            orbitPitchDeg_ = 12.0f;
        }
        cameraMode_ = mode;
    }
    void CycleCameraMode() {
        SetCameraMode(TheaterCameraMode(
            (int(cameraMode_) + 1) % 3));
    }

    uint32_t TargetId() const { return targetId_; }
    std::string TargetName() const { return file_.NameFor(targetId_); }
    bool SetTarget(uint32_t id) {
        if (!file_.Roster(id)) return false;
        targetId_ = id;
        ReplaySample s;
        if (TargetState(s)) orbitYawDeg_ = s.yawDeg;
        return true;
    }
    // Cycle the watched player through the roster (wrap).
    bool CycleTarget(int dir) {
        if (file_.roster.empty()) return false;
        int idx = 0;
        for (int i = 0; i < int(file_.roster.size()); ++i)
            if (file_.roster[size_t(i)].id == targetId_) idx = i;
        int n = int(file_.roster.size());
        int next = ((idx + dir) % n + n) % n;
        return SetTarget(file_.roster[size_t(next)].id);
    }
    // Jump the playhead to the next death after now (wraps to the
    // first), landing a couple of seconds before it. False when
    // the replay has no deaths.
    bool JumpToNextDeath(float leadSec = 2.0f) {
        float best = -1.0f, first = -1.0f;
        for (const auto& e : file_.clip.events) {
            if (e.kind != ReplayEventKind::Death) continue;
            if (first < 0.0f) first = e.t;
            if (e.t > time_ + 0.05f && (best < 0.0f || e.t < best))
                best = e.t;
        }
        float at = best >= 0.0f ? best : first;
        if (at < 0.0f) return false;
        Seek(at - leadSec);
        return true;
    }
    // Death times for timeline markers, in order.
    std::vector<float> DeathMarkers() const {
        std::vector<float> out;
        for (const auto& e : file_.clip.events)
            if (e.kind == ReplayEventKind::Death) out.push_back(e.t);
        return out;
    }

    bool TargetState(ReplaySample& out) const {
        return file_.clip.SampleAt(targetId_, time_, out);
    }
    bool StateAt(uint32_t id, ReplaySample& out) const {
        return file_.clip.SampleAt(id, time_, out);
    }
    // Every roster player's interpolated state at the playhead
    // (the session poses mannequins from this).
    std::vector<ReplaySample> States() const {
        std::vector<ReplaySample> out;
        for (const auto& r : file_.roster) {
            ReplaySample s;
            if (file_.clip.SampleAt(r.id, time_, s)) out.push_back(s);
        }
        return out;
    }
    bool ZoneState(ReplayZoneSample& out) const {
        return file_.clip.ZoneAt(time_, out);
    }

    SpectateCamera Camera() const {
        SpectateCamera cam;
        if (!loaded_) return cam;
        cam.targetId = targetId_;
        if (cameraMode_ == TheaterCameraMode::FreeCam) {
            cam.eye = freePos_;
            cam.yawDeg = freeYawDeg_;
            cam.pitchDeg = freePitchDeg_;
            cam.valid = true;
            return cam;
        }
        ReplaySample s;
        if (!TargetState(s)) return cam;
        cam.valid = true;
        if (cameraMode_ == TheaterCameraMode::FirstPerson) {
            cam.eye = s.position + Vec3{0, 0, s.downed ? 0.55f : 1.62f};
            cam.yawDeg = s.yawDeg;
            cam.pitchDeg = s.downed ? 0.0f : s.pitchDeg;
        } else {
            float yaw = DegToRad(orbitYawDeg_);
            float pitch = DegToRad(orbitPitchDeg_);
            Vec3 chest = s.position + Vec3{0, 0, 1.25f};
            Vec3 back{std::cos(pitch) * std::cos(yaw),
                      std::cos(pitch) * std::sin(yaw), std::sin(pitch)};
            cam.eye = chest - back * 4.2f + Vec3{0, 0, 0.65f};
            if (cam.eye.z < s.position.z + 0.4f)
                cam.eye.z = s.position.z + 0.4f;
            Vec3 to = chest - cam.eye;
            cam.yawDeg = RadToDeg(std::atan2(to.y, to.x));
            float flat = std::sqrt(to.x * to.x + to.y * to.y);
            cam.pitchDeg =
                RadToDeg(std::atan2(to.z, std::max(flat, 0.01f)));
        }
        return cam;
    }

    TheaterTickEvents Tick(float dt, const TheaterInput& in) {
        TheaterTickEvents ev;
        if (!loaded_ || dt < 0.0f) return ev;
        float before = time_;

        if (in.pauseToggle) TogglePlay();
        if (in.speedUp) CycleSpeed(+1);
        if (in.speedDown) CycleSpeed(-1);
        if (in.cameraCycle) CycleCameraMode();
        if (in.cycleNext) ev.targetChanged |= CycleTarget(+1);
        if (in.cyclePrev) ev.targetChanged |= CycleTarget(-1);
        if (in.nextDeath) JumpToNextDeath();
        if (in.seekBack) Step(-std::fabs(in.seekStepSec));
        if (in.seekForward) Step(std::fabs(in.seekStepSec));
        if (in.scrubAxis != 0.0f) {
            // Hold-to-scrub: full timeline in ~20 s (5 s boosted).
            float rate = std::max(5.0f, Duration() / 20.0f) *
                         (in.fast ? 4.0f : 1.0f);
            Step(Clamp(in.scrubAxis, -1.0f, 1.0f) * rate * dt);
        }

        // Camera look/move per mode.
        if (cameraMode_ == TheaterCameraMode::ThirdPerson) {
            orbitYawDeg_ -= in.lookDX * 0.11f;
            orbitPitchDeg_ = Clamp(orbitPitchDeg_ - in.lookDY * 0.11f,
                                   -55.0f, 70.0f);
            orbitYawDeg_ -= in.padLookX * 140.0f * dt;
            orbitPitchDeg_ = Clamp(
                orbitPitchDeg_ - in.padLookY * 140.0f * dt, -55.0f, 70.0f);
        } else if (cameraMode_ == TheaterCameraMode::FreeCam) {
            freeYawDeg_ -= in.lookDX * 0.11f;
            freePitchDeg_ = Clamp(freePitchDeg_ - in.lookDY * 0.11f,
                                  -88.0f, 88.0f);
            freeYawDeg_ -= in.padLookX * 140.0f * dt;
            freePitchDeg_ = Clamp(
                freePitchDeg_ - in.padLookY * 140.0f * dt, -88.0f, 88.0f);
            float yaw = DegToRad(freeYawDeg_);
            float pitch = DegToRad(freePitchDeg_);
            Vec3 fwd{std::cos(pitch) * std::cos(yaw),
                     std::cos(pitch) * std::sin(yaw), std::sin(pitch)};
            Vec3 right{std::sin(yaw), -std::cos(yaw), 0};
            Vec3 wish = fwd * Clamp(in.moveForward, -1.0f, 1.0f) +
                        right * Clamp(in.moveRight, -1.0f, 1.0f) +
                        Vec3{0, 0, Clamp(in.moveUp, -1.0f, 1.0f)};
            Vec3 targetVel = wish * (14.0f * (in.fast ? 3.5f : 1.0f));
            float blend = dt > 0.0f ? 1.0f - std::exp(-8.0f * dt) : 0.0f;
            freeVel_ = freeVel_ + (targetVel - freeVel_) * blend;
            freePos_ = freePos_ + freeVel_ * dt;
            if (freePos_.z < 0.3f) freePos_.z = 0.3f;
        }

        if (playing_) {
            time_ += dt * Speed();
            if (time_ >= End()) {
                time_ = End();
                playing_ = false;
                ev.ended = true;
            }
        }
        // Events crossed by forward playback (not by scrubbing
        // backwards): shot/death cues for the host.
        if (time_ > before)
            ev.crossed = file_.clip.EventsBetween(before, time_);
        return ev;
    }

    // "4:05 / 12:34  2x  PAUSED" HUD line.
    std::string HudLine() const {
        char buf[96];
        int t = std::max(0, int(time_ - Start()));
        int d = std::max(0, int(Duration()));
        std::snprintf(buf, sizeof(buf), "%d:%02d / %d:%02d   %gx%s",
                      t / 60, t % 60, d / 60, d % 60, double(Speed()),
                      playing_ ? "" : "   PAUSED");
        return buf;
    }

private:
    static constexpr float kSpeeds[6] = {0.25f, 0.5f, 1.0f,
                                         2.0f,  4.0f, 8.0f};
    ReplayFile file_;
    bool loaded_ = false;
    bool playing_ = false;
    float time_ = 0.0f;
    int speedIndex_ = 2;
    TheaterCameraMode cameraMode_ = TheaterCameraMode::FirstPerson;
    uint32_t targetId_ = 0;
    float orbitYawDeg_ = 0.0f, orbitPitchDeg_ = 12.0f;
    Vec3 freePos_{};
    Vec3 freeVel_{};
    float freeYawDeg_ = 0.0f, freePitchDeg_ = 0.0f;
};

} // namespace ne::game
