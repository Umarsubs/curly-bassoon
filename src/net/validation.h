// validation.h - server-side anti-cheat / input validation.
//
// The server is already authoritative (clients only send input, the
// server simulates), so a modified client cannot teleport itself by
// sending positions - there is no position on the wire. What it CAN
// do is abuse the input channel, and that is what this layer checks,
// per connected client, before / while the server applies input:
//
//   input sanity   non-finite or out-of-range axes/angles are
//                  clamped or zeroed; diagonal move magnitude is
//                  capped; contradictory buttons are normalised
//                  (lean L+R cancel, sprint stripped while prone /
//                  crouched / ADS, fire stripped while downed).
//   angle snap     yaw/pitch change per applied tick is capped
//                  (aimbot-style instant 180s get clamped + scored;
//                  the cap is generous: 120 deg/tick = 7200 deg/s).
//   fire rate      rising edges of the fire button are counted in a
//                  1 s window against the held weapon's effective
//                  RPM (rapid-fire macros / semi-auto spam faster
//                  than the gun can cycle get their fire stripped).
//                  Holding fire on full-auto is one edge - legal.
//   input rate     input ticks may not advance faster than real
//                  time (speedhack / tick flooding): token bucket
//                  at ~75 ticks/s with a burst allowance for jitter.
//   speed/teleport after each sim step the authoritative position /
//                  velocity is checked: horizontal speed cap,
//                  per-step displacement cap (teleport), world
//                  bounds, non-finite state. Violations revert to
//                  the pre-step position and zero velocity.
//   packet rate    token buckets per client (overall + input
//                  packets) and per unknown address (connect
//                  floods / spoofed-source spam) in session.cpp.
//   name filter    printable-ASCII sanitize, length cap, reserved
//                  names (SERVER/ADMIN/...), profanity blocklist
//                  with leetspeak/separator folding (f.u.c.k, sh1t),
//                  duplicate names get a " (2)" suffix. Chat text
//                  gets the same blocklist censored, not rejected.
//
// Every violation adds score; score decays over time so lag spikes
// and one-off glitches never kick anyone. Crossing warnScore sends
// the client a warning, crossing kickScore kicks (session.cpp).
// The host's local player is trusted and exempt.
//
// This is sanity/rate validation, not a kernel anti-cheat: it does
// not detect aimbots that stay inside human limits, wallhacks, or
// DMA cheats. It stops the cheap stuff a LAN server actually sees.
//
// All timers take an injected `now` (seconds, server Tick clock) so
// tests are deterministic and socket-free.
#pragma once

#include <core/math.h>
#include <game/player.h>

#include <cstdint>
#include <deque>
#include <string>
#include <vector>

namespace ne {
class Config;
} // namespace ne

namespace ne::net {

enum class Violation : uint8_t {
    None = 0,
    BadInput,      // non-finite / out-of-range input values
    MoveMagnitude, // move axes beyond the diagonal cap
    AngleSnap,     // yaw/pitch delta over the per-tick cap
    FireRate,      // fire edges faster than the weapon cycles
    InputRate,     // input ticks advancing faster than real time
    Speed,         // horizontal velocity over the cap
    Teleport,      // per-step displacement / bounds / NaN state
    PacketRate,    // packet token bucket exhausted
    NameRejected,  // reserved / blocked player name
};

const char* ViolationName(Violation v);

struct ValidationConfig {
    bool enabled = true;
    bool nameFilter = true;
    bool chatFilter = true;

    // Violation scoring: warn at warnScore, kick at kickScore,
    // decay scoreDecayPerSec points/sec of clean play.
    float warnScore = 40.0f;
    float kickScore = 100.0f;
    float scoreDecayPerSec = 2.0f;

    // Movement caps. Foot speeds: walk 4.6, sprint 7.2, tac 8.6,
    // slide boost 9.0, boost drink scales a bit past that; 12
    // leaves knockback slack without letting speedhacks run.
    float maxHorizontalSpeed = 12.0f;  // m/s
    float maxVerticalSpeed = 55.0f;    // m/s, falls / parachute
    float teleportSlackMeters = 0.75f; // per-step extra allowance
    float worldBound = 4096.0f;        // |x|,|y| cap (wire range)
    float minZ = -256.0f;
    float maxZ = 1024.0f;

    // Aim: max yaw/pitch change per applied input tick (60 Hz).
    float maxTurnDegPerTick = 120.0f;
    float maxPitchDeg = 89.0f;

    // Fire edges allowed = rpm/60 * tolerance + burst, per second.
    float fireRateTolerance = 1.35f;
    int fireBurstAllowance = 3;

    // Input tick advance: clients send 60/s; allow jitter bursts.
    double maxInputTicksPerSec = 75.0;
    int inputTickBurst = 30;

    // Packet token buckets. A legit client sends ~60 input + up to
    // ~50 voice + 1 ping/pong per second.
    double maxPacketsPerSec = 240.0;
    int packetBurst = 120;
    double maxInputPacketsPerSec = 120.0;
    int inputPacketBurst = 60;
    // Unknown addresses (not connected): connect retries are 2/s.
    double maxUnknownPacketsPerSec = 20.0;
    int unknownPacketBurst = 10;
    double maxConnectPerSec = 2.0;
    int connectBurst = 4;

    // Extra blocked words (config net.blockedWords, comma list),
    // matched the same way as the built-in list.
    std::vector<std::string> extraBlockedWords;

    void ClampAll();
    // net.validation / net.nameFilter / net.chatFilter /
    // net.validationKickScore / net.maxPacketsPerSec /
    // net.maxInputPacketsPerSec / net.maxSpeed / net.blockedWords
    static ValidationConfig FromConfig(const Config& config);
};

struct ValidationStats {
    uint64_t violations = 0;
    uint64_t inputsClamped = 0;
    uint64_t fireStripped = 0;
    uint64_t packetsRateLimited = 0;
    uint64_t inputPacketsDropped = 0; // input-rate bucket
    uint64_t teleportsReverted = 0;
    uint64_t speedClamps = 0;
    uint64_t namesRejected = 0;
    uint64_t chatFiltered = 0;
    uint64_t warnings = 0;
    uint64_t kicks = 0;
};

// Classic token bucket on an injected clock. rate <= 0 = unlimited.
struct TokenBucket {
    double ratePerSec = 0.0;
    double burst = 0.0;
    double tokens = 0.0;
    double lastRefill = 0.0;
    bool primed = false;

    void Configure(double rate, double burstCap, double now) {
        ratePerSec = rate;
        burst = burstCap;
        tokens = burstCap;
        lastRefill = now;
        primed = true;
    }
    void Reset(double now) {
        tokens = burst;
        lastRefill = now;
        primed = true;
    }
    bool TryConsume(double now, double cost = 1.0) {
        if (ratePerSec <= 0.0) return true;
        if (!primed) {
            tokens = burst;
            lastRefill = now;
            primed = true;
        }
        double elapsed = now - lastRefill;
        if (elapsed > 0.0) {
            tokens += elapsed * ratePerSec;
            if (tokens > burst) tokens = burst;
            lastRefill = now;
        }
        if (tokens < cost) return false;
        tokens -= cost;
        return true;
    }
};

// Effective fire rate (shots/min) for a weapon catalog id, mirroring
// app/map_app.cpp's catalog incl. bolt/pump cycle floors. Unknown
// ids get a generous cap so future weapons are not false-flagged.
float WeaponRpmForCatalogId(int catalogId);
// Register effective RPMs for the full catalog (base + mod guns,
// index = catalog id) so fire-rate validation enforces a mod
// gun's real rate instead of the generous unknown-id cap. The
// host app calls this whenever mods are (re)applied; empty
// restores the built-in base table.
void SetCatalogWeaponRpms(std::vector<float> rpms);

struct InputVerdict {
    bool clamped = false;       // input was modified
    bool fireStripped = false;  // fire button removed this tick
    Violation violation = Violation::None; // worst violation seen
    float scoreAdded = 0.0f;
};

struct MoveVerdict {
    bool reverted = false; // position restored to pre-step
    bool clamped = false;  // velocity clamped
    Violation violation = Violation::None;
    float scoreAdded = 0.0f;
    float horizontalSpeed = 0.0f;
    float displacement = 0.0f;
};

// Per-client validator state. One per NetServer client slot.
class ClientValidator {
public:
    ClientValidator() { Configure(ValidationConfig{}, 0.0); }
    explicit ClientValidator(ValidationConfig config) { Configure(config, 0.0); }

    // (Re)configure; keeps score/history, refills rate buckets.
    void Configure(const ValidationConfig& config, double now);
    const ValidationConfig& Config() const { return config_; }
    // Fresh connection: clear score, history and buckets.
    void Reset(double now);
    // Respawn / host teleport: forget angle+fire history only.
    // Score survives - respawning must not launder violations.
    void ResetMovementHistory();

    // Sanitize + check one input about to be applied by the sim
    // (one per server tick). Mutates `in` into the legal version.
    // weaponRpm <= 0 disables the fire-rate check (no weapon).
    // downed/dead strips fire silently (client lag, not cheating).
    InputVerdict ValidateInput(game::PlayerInput& in, double now,
                               float weaponRpm, bool downedOrDead);

    // Input ticks newly queued from a packet: newestTick is the
    // highest tick in the packet. False = tick advance is faster
    // than real time; caller drops the packet's inputs.
    bool NoteInputTicks(uint32_t newestTick, double now,
                        float* scoreAdded = nullptr);

    // Packet rate gate for a connected client. False = drop packet.
    bool AllowPacket(double now, bool isInputPacket,
                     float* scoreAdded = nullptr);

    // Post-step movement check. Mutates pos/vel back inside the
    // caps. exempt = host-driven move (respawn, vehicle, chute)
    // the foot controller did not produce - skip checks.
    MoveVerdict ValidateMovement(Vec3 prevPos, Vec3& pos, Vec3& vel,
                                 float dt, double now, bool exempt = false);

    float AddScore(Violation violation, float points, double now);
    float Score(double now) const; // decayed score at `now`
    bool ShouldWarn(double now) const {
        return config_.enabled && Score(now) >= config_.warnScore;
    }
    bool ShouldKick(double now) const {
        return config_.enabled && config_.kickScore > 0.0f &&
               Score(now) >= config_.kickScore;
    }
    Violation LastViolation() const { return lastViolation_; }
    const ValidationStats& Stats() const { return stats_; }

private:
    float ScoreThrottled(Violation v, float points, double now,
                         double minIntervalSec, double& lastScoredAt);

    ValidationConfig config_;
    ValidationStats stats_;
    float score_ = 0.0f;
    double scoreUpdatedAt_ = 0.0;
    Violation lastViolation_ = Violation::None;

    bool hasPrevAngles_ = false;
    float prevYawDeg_ = 0.0f;
    float prevPitchDeg_ = 0.0f;
    bool prevFire_ = false;
    std::deque<double> fireEdges_; // rising-edge times, 1 s window

    bool hasInputTick_ = false;
    uint32_t lastInputTick_ = 0;
    TokenBucket inputTickBucket_;
    TokenBucket packetBucket_;
    TokenBucket inputPacketBucket_;

    double lastInputScoreAt_ = -1e9;
    double lastSpeedScoreAt_ = -1e9;
    double lastRateScoreAt_ = -1e9;
    double lastInputRateScoreAt_ = -1e9;
};

// ---- names + chat ---------------------------------------------------

// Printable ASCII, collapsed spaces, 24-char cap, "PLAYER" fallback.
std::string SanitizePlayerName(const std::string& raw);

// True if the text contains a blocked word after case / leetspeak /
// separator folding. Short words match whole tokens only, so
// "assassin" and "class" stay legal.
bool ContainsBlockedWord(const std::string& text,
                         const ValidationConfig& config);

struct NameVerdict {
    bool ok = false;
    std::string name;   // sanitized + de-duplicated when ok
    std::string reason; // rejection reason when !ok
};

// Full connect-time name check. takenNames are the other players'
// current names (case-insensitive duplicate -> " (2)", " (3)", ...).
NameVerdict ValidatePlayerName(const std::string& raw,
                               const ValidationConfig& config,
                               const std::vector<std::string>& takenNames);

// Censor blocked words in chat with "***" (word kept readable
// length-ish). Sets *changed when anything was censored.
std::string FilterChatText(const std::string& text,
                           const ValidationConfig& config,
                           bool* changed = nullptr);

} // namespace ne::net
