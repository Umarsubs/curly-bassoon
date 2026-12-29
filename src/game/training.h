// training.h - firing range / aim trainer, floating damage numbers,
// bot difficulty presets and custom-match options.
//
// Header-only like gamemode.h / weapon.h: the lobby PLAY select edits
// CustomMatchOptions / TrainingOptions, app/lobby_app applies them to
// the MapSession MatchConfig, and app/map_app runs the TrainingRange
// (targets are dynamic hitbox capsules, entity 200000+index) and the
// DamageNumberSystem (HUD-projected in the map draw path).
//
// Config (wired in lobby_app / engine defaults):
//   game.botSkill       recruit|regular|veteran|elite|mixed
//   game.damageNumbers  1/0 floating damage numbers on local hits
//   game.training       1 = startInMap lands on the firing range
//   game.trainingDrill  mixed|static|moving|popup
//   game.trainingTargets  target count on the range (4..24)
#pragma once
#include <core/math.h>
#include <game/biome.h>       // map presets / biomes / seed parsing
#include <game/environment.h> // WeatherKind for custom matches

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

namespace ne::game {

// ---- bot difficulty -------------------------------------------------------
// One preset drives every combat knob TickBot used to hard-code:
// reaction delay, aim error, burst/pause rhythm, damage dealt,
// weapon spread, acquire range/FOV and combat movement. Regular
// reproduces the old tuning (0.55 s reaction, 0.55+0.025/m aim
// error, 0.35-0.8 s bursts, 0.55x damage) so default matches feel
// unchanged; Recruit is a practice dummy that shoots back slowly,
// Elite is near-aimbot but still bounded by burst pauses.
enum class BotSkill : uint8_t {
    Recruit, Regular, Veteran, Elite, Mixed
};

inline const char* BotSkillName(BotSkill skill) {
    switch (skill) {
        case BotSkill::Recruit: return "Recruit";
        case BotSkill::Veteran: return "Veteran";
        case BotSkill::Elite:   return "Elite";
        case BotSkill::Mixed:   return "Mixed";
        default:                return "Regular";
    }
}
inline const char* BotSkillConfigName(BotSkill skill) {
    switch (skill) {
        case BotSkill::Recruit: return "recruit";
        case BotSkill::Veteran: return "veteran";
        case BotSkill::Elite:   return "elite";
        case BotSkill::Mixed:   return "mixed";
        default:                return "regular";
    }
}
// "recruit|regular|veteran|elite|mixed" (+ easy/normal/hard/pro
// aliases, case-insensitive). Unknown text keeps the fallback.
inline BotSkill ParseBotSkill(const std::string& text,
                              BotSkill fallback = BotSkill::Regular) {
    std::string t;
    for (char c : text)
        t += (char)std::tolower((unsigned char)c);
    if (t == "recruit" || t == "easy" || t == "0")
        return BotSkill::Recruit;
    if (t == "regular" || t == "normal" || t == "medium" || t == "1")
        return BotSkill::Regular;
    if (t == "veteran" || t == "hard" || t == "2")
        return BotSkill::Veteran;
    if (t == "elite" || t == "pro" || t == "3")
        return BotSkill::Elite;
    if (t == "mixed" || t == "4") return BotSkill::Mixed;
    return fallback;
}
// PLAY-select cycle order (Mixed last: a lobby of varied skill).
inline BotSkill NextBotSkill(BotSkill skill) {
    switch (skill) {
        case BotSkill::Recruit: return BotSkill::Regular;
        case BotSkill::Regular: return BotSkill::Veteran;
        case BotSkill::Veteran: return BotSkill::Elite;
        case BotSkill::Elite:   return BotSkill::Mixed;
        default:                return BotSkill::Recruit;
    }
}

struct BotSkillConfig {
    float reactionSec = 0.55f;     // acquire -> first shot
    float hurtReactionSec = 0.25f; // shot from unseen -> return fire
    float aimErrorBase = 0.55f;    // metres of aim jitter at 0 m
    float aimErrorPerMeter = 0.025f;
    float burstMinSec = 0.35f, burstMaxSec = 0.80f;
    float pauseMinSec = 0.70f, pauseMaxSec = 1.60f;
    float damageScale = 0.55f;     // bot rounds vs player/bots
    float spreadScale = 2.2f;      // weapon spread multiplier
    float adsBlend = 0.35f;        // how "aimed" bot fire is
    float acquireRange = 50.0f;    // metres
    float fovHalfDeg = 60.0f;      // acquire cone half-angle
    float engageRange = 55.0f;     // stop firing past this
    float turnRateDeg = 420.0f;    // combat yaw snap
    float strafeSpeed = 3.4f;      // combat move speed m/s
    float loseTargetSec = 4.0f;    // memory after losing LOS
};

inline BotSkillConfig BotSkillPreset(BotSkill skill) {
    BotSkillConfig c; // Regular = the historical tuning
    switch (skill) {
        case BotSkill::Recruit:
            c.reactionSec = 1.10f; c.hurtReactionSec = 0.60f;
            c.aimErrorBase = 1.15f; c.aimErrorPerMeter = 0.045f;
            c.burstMinSec = 0.25f; c.burstMaxSec = 0.50f;
            c.pauseMinSec = 1.40f; c.pauseMaxSec = 2.60f;
            c.damageScale = 0.35f; c.spreadScale = 3.2f;
            c.adsBlend = 0.15f; c.acquireRange = 38.0f;
            c.fovHalfDeg = 45.0f; c.engageRange = 42.0f;
            c.turnRateDeg = 240.0f; c.strafeSpeed = 2.6f;
            c.loseTargetSec = 2.5f;
            break;
        case BotSkill::Veteran:
            c.reactionSec = 0.35f; c.hurtReactionSec = 0.16f;
            c.aimErrorBase = 0.34f; c.aimErrorPerMeter = 0.016f;
            c.burstMinSec = 0.45f; c.burstMaxSec = 1.00f;
            c.pauseMinSec = 0.45f; c.pauseMaxSec = 1.00f;
            c.damageScale = 0.75f; c.spreadScale = 1.6f;
            c.adsBlend = 0.55f; c.acquireRange = 62.0f;
            c.fovHalfDeg = 72.0f; c.engageRange = 68.0f;
            c.turnRateDeg = 560.0f; c.strafeSpeed = 3.9f;
            c.loseTargetSec = 5.5f;
            break;
        case BotSkill::Elite:
            c.reactionSec = 0.20f; c.hurtReactionSec = 0.10f;
            c.aimErrorBase = 0.20f; c.aimErrorPerMeter = 0.010f;
            c.burstMinSec = 0.55f; c.burstMaxSec = 1.20f;
            c.pauseMinSec = 0.30f; c.pauseMaxSec = 0.70f;
            c.damageScale = 0.95f; c.spreadScale = 1.15f;
            c.adsBlend = 0.75f; c.acquireRange = 75.0f;
            c.fovHalfDeg = 85.0f; c.engageRange = 82.0f;
            c.turnRateDeg = 720.0f; c.strafeSpeed = 4.4f;
            c.loseTargetSec = 7.0f;
            break;
        default: break; // Regular / Mixed fallback
    }
    return c;
}

// Per-bot skill: a fixed preset applies to everyone; Mixed rolls a
// deterministic spread (mostly Regular, some Recruit/Veteran, the
// odd Elite) from seed+index so a lobby reads varied but replays
// identically. Squadmates never roll below Regular in Mixed - they
// are on your team.
inline BotSkill ResolveBotSkill(BotSkill matchSkill, int botIndex,
                                uint32_t seed, bool squadmate) {
    if (matchSkill != BotSkill::Mixed) return matchSkill;
    uint32_t x = seed ^ (uint32_t)(botIndex + 1) * 0x9E3779B9u;
    x ^= x >> 16; x *= 0x85EBCA6Bu; x ^= x >> 13;
    const int roll = int(x % 100u);
    BotSkill skill = roll < 20   ? BotSkill::Recruit
                     : roll < 65 ? BotSkill::Regular
                     : roll < 90 ? BotSkill::Veteran
                                 : BotSkill::Elite;
    if (squadmate && skill == BotSkill::Recruit)
        skill = BotSkill::Regular;
    return skill;
}

// ---- floating damage numbers ----------------------------------------------
// Local player's hits spawn a number at the hit point that rises,
// drifts sideways a touch, pops in scale and fades. Rapid hits on
// the same target stack into one growing number (shotgun pellets /
// SMG spray read as a total) instead of a confetti of digits.
struct DamageNumber {
    Vec3 position;          // world anchor (hit point)
    float amount = 0.0f;    // stacked damage total
    bool headshot = false;  // any stacked hit was a headshot
    bool kill = false;      // stacked hit finished the target
    uint32_t targetId = 0;  // stacking key (entity id)
    float age = 0.0f;
    float life = 0.85f;
    float drift = 0.0f;     // lateral drift direction, -1..1

    float Alpha() const {
        const float t = life > 0.0f ? age / life : 1.0f;
        if (t < 0.12f) return Clamp(t / 0.12f, 0.0f, 1.0f);
        return Clamp(1.0f - (t - 0.55f) / 0.45f, 0.0f, 1.0f);
    }
    // World-space rise + drift at the current age (HUD adds this).
    Vec3 Offset() const {
        return {drift * age * 0.35f, 0.0f, 0.25f + age * 0.85f};
    }
    // Pop-in scale: overshoot then settle; kills/headshots bigger.
    float Scale() const {
        const float t = Clamp(age / 0.16f, 0.0f, 1.0f);
        float s = 0.7f + 0.55f * t - 0.25f * t * t;
        if (headshot) s *= 1.25f;
        if (kill) s *= 1.45f;
        return s;
    }
    std::string Text() const {
        return std::to_string(
            std::max(1, int(std::lround(amount))));
    }
};

class DamageNumberSystem {
public:
    bool enabled = true;
    static constexpr size_t kMaxNumbers = 48;
    static constexpr float kStackWindowSec = 0.35f;

    void Clear() { numbers_.clear(); }
    const std::vector<DamageNumber>& Numbers() const {
        return numbers_;
    }

    // Returns true when a number was spawned/stacked.
    bool Add(Vec3 at, float amount, bool headshot, bool kill,
             uint32_t targetId) {
        if (!enabled || amount <= 0.0f) return false;
        for (DamageNumber& n : numbers_) {
            if (n.targetId == targetId && targetId != 0 &&
                n.age <= kStackWindowSec) {
                n.amount += amount;
                n.headshot = n.headshot || headshot;
                n.kill = n.kill || kill;
                n.position = at;
                n.age = 0.0f; // refresh the pop
                if (kill) n.life = 1.15f;
                return true;
            }
        }
        DamageNumber n;
        n.position = at;
        n.amount = amount;
        n.headshot = headshot;
        n.kill = kill;
        n.targetId = targetId;
        n.life = kill ? 1.15f : 0.85f;
        // Deterministic drift from the target so replays match.
        n.drift = float(int((targetId * 2654435761u >> 8) % 200u) -
                        100) /
                  100.0f;
        numbers_.push_back(n);
        if (numbers_.size() > kMaxNumbers)
            numbers_.erase(numbers_.begin(),
                           numbers_.begin() +
                               (numbers_.size() - kMaxNumbers));
        return true;
    }

    void Tick(float dt) {
        if (dt <= 0.0f) return;
        for (DamageNumber& n : numbers_) n.age += dt;
        numbers_.erase(
            std::remove_if(numbers_.begin(), numbers_.end(),
                           [](const DamageNumber& n) {
                               return n.age >= n.life;
                           }),
            numbers_.end());
    }

private:
    std::vector<DamageNumber> numbers_;
};

// ---- aim trainer / firing range -------------------------------------------
enum class TrainingDrill : uint8_t { Mixed, Static, Moving, PopUp };

inline const char* TrainingDrillName(TrainingDrill drill) {
    switch (drill) {
        case TrainingDrill::Static: return "Static";
        case TrainingDrill::Moving: return "Moving";
        case TrainingDrill::PopUp:  return "Pop-up";
        default:                    return "Mixed";
    }
}
inline const char* TrainingDrillConfigName(TrainingDrill drill) {
    switch (drill) {
        case TrainingDrill::Static: return "static";
        case TrainingDrill::Moving: return "moving";
        case TrainingDrill::PopUp:  return "popup";
        default:                    return "mixed";
    }
}
inline TrainingDrill ParseTrainingDrill(
    const std::string& text,
    TrainingDrill fallback = TrainingDrill::Mixed) {
    std::string t;
    for (char c : text)
        t += (char)std::tolower((unsigned char)c);
    if (t == "static") return TrainingDrill::Static;
    if (t == "moving" || t == "strafe") return TrainingDrill::Moving;
    if (t == "popup" || t == "pop-up" || t == "pop_up")
        return TrainingDrill::PopUp;
    if (t == "mixed") return TrainingDrill::Mixed;
    return fallback;
}
inline TrainingDrill NextTrainingDrill(TrainingDrill drill) {
    switch (drill) {
        case TrainingDrill::Mixed:  return TrainingDrill::Static;
        case TrainingDrill::Static: return TrainingDrill::Moving;
        case TrainingDrill::Moving: return TrainingDrill::PopUp;
        default:                    return TrainingDrill::Mixed;
    }
}

struct TrainingOptions {
    TrainingDrill drill = TrainingDrill::Mixed;
    int targetCount = 12;      // 4..24
    bool damageNumbers = true; // range feedback (also custom/BR)
    void ClampAll() {
        targetCount = std::clamp(targetCount, 4, 24);
    }
};

enum class TargetKind : uint8_t { Static, Moving, PopUp };
inline const char* TargetKindName(TargetKind kind) {
    switch (kind) {
        case TargetKind::Moving: return "Moving";
        case TargetKind::PopUp:  return "Pop-up";
        default:                 return "Static";
    }
}

// Physics entity ids for range targets (bots 100+, remotes 10000+,
// vehicles 50000+, editor 900000+ - targets sit clear of all).
inline constexpr uint32_t kTrainingEntityBase = 200000u;

struct TrainingTarget {
    uint32_t id = 0;             // index in the range
    TargetKind kind = TargetKind::Static;
    Vec3 anchor;                 // ground point (feet of the stand)
    Vec3 position;               // current centre (animated)
    float yawDeg = 0.0f;         // facing back at the shooter
    float radius = 0.34f;        // body capsule radius
    float health = 100.0f, maxHealth = 100.0f;
    bool alive = true;
    float respawnTimer = 0.0f;   // >0 while down
    float phase = 0.0f;          // animation clock (per target)
    float speed = 1.0f;          // moving: rad/s; popup: cycles/s
    float amplitude = 2.0f;      // moving: lateral travel, metres
    float visible01 = 1.0f;      // pop-up raise amount 0..1
    float hitFlash = 0.0f;       // seconds of flash remaining
    float distance = 0.0f;       // metres from the firing line

    uint32_t Entity() const { return kTrainingEntityBase + id; }
    // Shootable right now: up (pop-ups only near full raise, so a
    // half-raised target behind its berm cannot be farmed).
    bool Active() const { return alive && visible01 > 0.55f; }
    Vec3 BodyBottom() const {
        return position + Vec3{0, 0, -0.42f * visible01};
    }
    Vec3 BodyTop() const {
        return position + Vec3{0, 0, 0.30f * visible01};
    }
    // Bullseye capsule above the body: headshot scale + bonus.
    Vec3 Bullseye() const {
        return position + Vec3{0, 0, 0.52f * visible01};
    }
    float Health01() const {
        return maxHealth > 0.0f
                   ? Clamp(health / maxHealth, 0.0f, 1.0f)
                   : 0.0f;
    }
};

struct TrainingStats {
    int shots = 0, hits = 0, headshots = 0, kills = 0;
    int score = 0, streak = 0, bestStreak = 0;
    float elapsed = 0.0f;
    float Accuracy() const {
        return shots > 0 ? float(hits) / float(shots) : 0.0f;
    }
    // Score per minute once the drill has run a little.
    float ScorePerMinute() const {
        return elapsed > 5.0f ? score * 60.0f / elapsed : 0.0f;
    }
};

struct TrainingHitResult {
    bool hit = false;
    bool killed = false;
    bool headshot = false;
    int scoreGained = 0;
};

struct TrainingConfig {
    bool enabled = false;
    TrainingDrill drill = TrainingDrill::Mixed;
    int targetCount = 12;
    float respawnSec = 1.4f;
    float targetHealth = 100.0f;
    float laneScale = 1.0f; // shrink lanes to fit a small map
    uint32_t seed = 0x7A9E57u;
    void ClampAll() {
        targetCount = std::clamp(targetCount, 4, 24);
        respawnSec = Clamp(respawnSec, 0.2f, 10.0f);
        laneScale = std::isfinite(laneScale)
                        ? Clamp(laneScale, 0.25f, 1.5f)
                        : 1.0f;
        targetHealth = Clamp(targetHealth, 10.0f, 1000.0f);
    }
};

// The range: lanes of targets fanned in front of the firing line
// (origin + facing yaw). Static boards at set distances, movers
// strafing laterally on rails, pop-ups raising/lowering on a
// cycle. Deterministic from the seed: same drill, same layout.
class TrainingRange {
public:
    TrainingConfig cfg;
    TrainingStats stats;

    bool Enabled() const { return cfg.enabled; }
    const std::vector<TrainingTarget>& Targets() const {
        return targets_;
    }
    std::vector<TrainingTarget>& Targets() { return targets_; }
    int ActiveCount() const {
        int n = 0;
        for (const TrainingTarget& t : targets_)
            if (t.Active()) ++n;
        return n;
    }
    const TrainingTarget* ByEntity(uint32_t entity) const {
        if (entity < kTrainingEntityBase) return nullptr;
        const size_t i = entity - kTrainingEntityBase;
        return i < targets_.size() ? &targets_[i] : nullptr;
    }

    // Lay out the range. groundZ snaps anchors to the floor under
    // each lane (host passes a height sampler; flat default keeps
    // the range usable on the authored map and in tests).
    void Reset(Vec3 origin, float yawDeg,
               float (*groundZ)(void*, Vec3) = nullptr,
               void* groundCtx = nullptr) {
        cfg.ClampAll();
        targets_.clear();
        stats = TrainingStats{};
        origin_ = origin;
        yawDeg_ = yawDeg;
        if (!cfg.enabled) return;
        const float yaw = DegToRad(yawDeg);
        const Vec3 fwd{std::cos(yaw), std::sin(yaw), 0};
        const Vec3 right{-fwd.y, fwd.x, 0};
        uint32_t rng = cfg.seed ? cfg.seed : 0x7A9E57u;
        auto rand01 = [&]() {
            rng ^= rng << 13; rng ^= rng >> 17; rng ^= rng << 5;
            return float(rng >> 8) * (1.0f / 16777216.0f);
        };
        // Lanes at growing distances; nearer lanes sit lower/wider
        // so the whole fan reads from the firing line.
        static const float kLaneDist[] = {10.0f, 16.0f, 24.0f,
                                          35.0f, 50.0f, 70.0f};
        for (int i = 0; i < cfg.targetCount; ++i) {
            TrainingTarget t;
            t.id = (uint32_t)i;
            t.kind = KindFor(i);
            const int lane = i % 6;
            const float dist = (kLaneDist[lane] +
                                (i / 6) * 4.0f) *
                               cfg.laneScale; // 2nd rank deeper
            // Spread across the lane, alternating sides, wider
            // with distance so angles stay shootable.
            const float side =
                ((i / 6) % 2 == 0 ? 1.0f : -1.0f) *
                (0.18f + 0.16f * float(lane)) * dist *
                (0.6f + 0.4f * rand01());
            t.distance = dist;
            t.anchor = origin + fwd * dist + right * side;
            if (groundZ) {
                const float g = groundZ(groundCtx, t.anchor);
                if (g > -1e5f) t.anchor.z = g;
            }
            t.yawDeg = yawDeg + 180.0f; // face the shooter
            t.maxHealth = t.health = cfg.targetHealth;
            t.phase = rand01() * 6.2831853f;
            t.radius = t.kind == TargetKind::PopUp ? 0.30f : 0.34f;
            if (t.kind == TargetKind::Moving) {
                t.amplitude =
                    (1.6f + rand01() * 2.4f) * cfg.laneScale;
                t.speed = 0.55f + rand01() * 0.75f; // rad/s
            } else if (t.kind == TargetKind::PopUp) {
                t.speed = 0.22f + rand01() * 0.20f; // cycles/s
                t.amplitude = 0.0f;
            }
            t.visible01 = t.kind == TargetKind::PopUp ? 0.0f : 1.0f;
            targets_.push_back(t);
        }
        UpdatePositions(0.0f);
    }

    void Clear() {
        targets_.clear();
        stats = TrainingStats{};
    }

    // One trigger pull from the local player (accuracy denominator;
    // shotgun pellets count once, hits count per pellet landed).
    void RecordShot() {
        if (cfg.enabled) ++stats.shots;
    }
    // A shot that hit nothing breaks the streak (host calls this
    // when a fired round lands on world geometry).
    void RecordMiss() { stats.streak = 0; }

    TrainingHitResult OnHit(uint32_t entity, float damage,
                            bool headshot) {
        TrainingHitResult result;
        if (!cfg.enabled || damage <= 0.0f) return result;
        if (entity < kTrainingEntityBase) return result;
        const size_t i = entity - kTrainingEntityBase;
        if (i >= targets_.size()) return result;
        TrainingTarget& t = targets_[i];
        if (!t.Active()) return result;
        result.hit = true;
        result.headshot = headshot;
        t.health -= damage;
        t.hitFlash = 0.15f;
        ++stats.hits;
        if (headshot) ++stats.headshots;
        ++stats.streak;
        stats.bestStreak = std::max(stats.bestStreak, stats.streak);
        int score = 10;
        if (headshot) score += 15;
        if (t.kind == TargetKind::Moving) score += 10;
        if (t.kind == TargetKind::PopUp) score += 10;
        // Distance bonus: long lanes pay more.
        score += int(t.distance / 10.0f) * 2;
        if (t.health <= 0.0f) {
            result.killed = true;
            t.alive = false;
            t.health = 0.0f;
            t.respawnTimer = cfg.respawnSec;
            ++stats.kills;
            score += 50;
            if (headshot) score += 25; // bullseye finish
        }
        result.scoreGained = score;
        stats.score += score;
        return result;
    }

    void Tick(float dt) {
        if (!cfg.enabled || dt <= 0.0f) return;
        stats.elapsed += dt;
        for (TrainingTarget& t : targets_) {
            t.hitFlash = std::max(0.0f, t.hitFlash - dt);
            if (!t.alive) {
                t.visible01 = std::max(0.0f, t.visible01 - dt * 4.0f);
                t.respawnTimer -= dt;
                if (t.respawnTimer <= 0.0f) {
                    t.alive = true;
                    t.health = t.maxHealth;
                    // Re-phase so the drill does not loop in sync.
                    t.phase += 2.399963f; // golden angle
                }
                continue;
            }
            t.phase += dt * (t.kind == TargetKind::PopUp
                                 ? t.speed * 6.2831853f
                                 : t.speed);
        }
        UpdatePositions(dt);
    }

    std::string HudLine() const {
        char buf[160];
        std::snprintf(buf, sizeof(buf),
                      "RANGE %s  SCORE %d  HITS %d/%d (%.0f%%)  "
                      "DOWN %d  STREAK %d",
                      TrainingDrillName(cfg.drill), stats.score,
                      stats.hits, stats.shots,
                      double(stats.Accuracy() * 100.0f), stats.kills,
                      stats.streak);
        return buf;
    }

private:
    std::vector<TrainingTarget> targets_;
    Vec3 origin_{};
    float yawDeg_ = 0.0f;

    TargetKind KindFor(int index) const {
        switch (cfg.drill) {
            case TrainingDrill::Static: return TargetKind::Static;
            case TrainingDrill::Moving: return TargetKind::Moving;
            case TrainingDrill::PopUp:  return TargetKind::PopUp;
            default: // Mixed: rotate so every lane has all three
                return index % 3 == 0   ? TargetKind::Static
                       : index % 3 == 1 ? TargetKind::Moving
                                        : TargetKind::PopUp;
        }
    }

    void UpdatePositions(float /*dt*/) {
        const float yaw = DegToRad(yawDeg_);
        const Vec3 right{-std::sin(yaw), std::cos(yaw), 0};
        for (TrainingTarget& t : targets_) {
            Vec3 pos = t.anchor + Vec3{0, 0, 1.25f};
            if (t.kind == TargetKind::Moving && t.alive) {
                // Rail strafe: smooth sinusoid, pauses at the ends.
                pos = pos + right * (std::sin(t.phase) *
                                     t.amplitude);
                t.visible01 = 1.0f;
            } else if (t.kind == TargetKind::PopUp) {
                // Raise fast, hold, drop: shaped cycle 0..1.
                const float cycle =
                    0.5f + 0.5f * std::sin(t.phase);
                const float shaped =
                    Smoothstep(0.25f, 0.55f, cycle);
                t.visible01 = t.alive ? shaped : t.visible01;
                pos.z -= (1.0f - t.visible01) * 1.05f;
            } else if (t.alive) {
                t.visible01 = 1.0f;
            }
            if (!t.alive) pos.z -= (1.0f - t.visible01) * 0.9f;
            t.position = pos;
        }
    }
};

// ---- custom match options -------------------------------------------------
// What the PLAY select edits in Custom mode; lobby_app translates
// these into MatchConfig + terrain/environment setup at PLAY.
enum class MapTerrainKind : uint8_t {
    AuthoredMap, // config game.map (.map file)
    Island,      // procedural island, 800 m (Erangel preset)
    Hills,       // procedural, taller relief, 800 m
    IslandXL,    // procedural island, 1600 m
    FlatRange,   // small flat island: custom firing-range matches
    SnowIsland,  // snow map (Vikendi preset), 800 m
    DesertIsland,// desert map (Miramar preset), 1000 m
};

inline const char* MapTerrainName(MapTerrainKind kind) {
    switch (kind) {
        case MapTerrainKind::Island:   return "Island";
        case MapTerrainKind::Hills:    return "Hills";
        case MapTerrainKind::IslandXL: return "Island XL";
        case MapTerrainKind::FlatRange: return "Flat Range";
        case MapTerrainKind::SnowIsland: return "Snow Island";
        case MapTerrainKind::DesertIsland: return "Desert Island";
        default:                       return "Lobby Map";
    }
}
inline MapTerrainKind NextMapTerrain(MapTerrainKind kind) {
    switch (kind) {
        case MapTerrainKind::AuthoredMap:
            return MapTerrainKind::Island;
        case MapTerrainKind::Island: return MapTerrainKind::Hills;
        case MapTerrainKind::Hills:  return MapTerrainKind::IslandXL;
        case MapTerrainKind::IslandXL:
            return MapTerrainKind::FlatRange;
        case MapTerrainKind::FlatRange:
            return MapTerrainKind::SnowIsland;
        case MapTerrainKind::SnowIsland:
            return MapTerrainKind::DesertIsland;
        default: return MapTerrainKind::AuthoredMap;
    }
}
// PLAY map card -> custom terrain kind, so picking Vikendi /
// Miramar on the cards and then opening Custom keeps the same
// island family instead of silently reverting to the lobby map.
inline MapTerrainKind MapTerrainKindForMapId(const std::string& mapId) {
    const MapPreset* preset = FindMapPreset(mapId);
    if (!preset || preset->authored) return MapTerrainKind::AuthoredMap;
    switch (preset->biome) {
        case BiomeKind::Snow: return MapTerrainKind::SnowIsland;
        case BiomeKind::Desert: return MapTerrainKind::DesertIsland;
        default: return MapTerrainKind::Island;
    }
}

// Everything lobby_app needs to build one island: the full
// preset shape (not just seed/size/height) so snow/desert
// variants keep their noise, dunes and palette. Convert to
// generator params with game::TerrainParamsForPreset via
// ToMapPreset(), or field-by-field in lobby_app.
struct TerrainPreset {
    bool enabled = false;   // false = authored .map
    std::string mapId;      // catalog id when from a map card
    BiomeKind biome = BiomeKind::Temperate;
    uint32_t seed = 1337;
    float sizeMeters = 800.0f;
    float maxHeight = 60.0f;
    float noiseFeatures = 5.0f;
    int octaves = 5;
    float falloffStart = 0.45f;
    float falloffPower = 2.0f;
    float ridgeMix = 0.35f;
    float seaFloorDepth = 10.0f;
    float elevationPower = 1.7f;
    float duneAmplitude = 0.0f;
    float duneWavelength = 46.0f;
    float centrePlateauRadius = 0.0f;
    int buildingTowns = -1; // -1 auto, 0 off
    // Cache key: a changed preset (incl. biome/custom seed) must
    // rebuild the island (and re-upload its GPU scene) instead
    // of reusing the last match.
    std::string Key() const {
        if (!enabled) return "map";
        char buf[192];
        std::snprintf(buf, sizeof(buf),
                      "terrain:%s:%s:%u:%.0f:%.0f:%.2f:%.2f:%.1f:%d",
                      mapId.empty() ? "-" : mapId.c_str(),
                      BiomeConfigName(biome), seed,
                      double(sizeMeters), double(maxHeight),
                      double(noiseFeatures), double(ridgeMix),
                      double(duneAmplitude), buildingTowns);
        return buf;
    }
    // Back to a catalog-shaped preset for TerrainParamsForPreset.
    // mapId/name/description only matter for logs + previews.
    MapPreset ToMapPreset() const {
        MapPreset preset;
        preset.id = "custom"; // overwritten below when catalogued
        preset.biome = biome;
        preset.authored = !enabled;
        preset.seed = seed;
        preset.sizeMeters = sizeMeters;
        preset.maxHeight = maxHeight;
        preset.noiseFeatures = noiseFeatures;
        preset.octaves = octaves;
        preset.falloffStart = falloffStart;
        preset.falloffPower = falloffPower;
        preset.ridgeMix = ridgeMix;
        preset.seaFloorDepth = seaFloorDepth;
        preset.elevationPower = elevationPower;
        preset.duneAmplitude = duneAmplitude;
        preset.duneWavelength = duneWavelength;
        preset.centrePlateauRadius = centrePlateauRadius;
        preset.buildingTowns = buildingTowns;
        return preset;
    }
};

inline TerrainPreset TerrainPresetFromMapPreset(
    const MapPreset& preset, uint32_t seedOverride = 0) {
    TerrainPreset p;
    p.enabled = !preset.authored;
    p.mapId = preset.id;
    p.biome = preset.biome;
    p.seed = preset.EffectiveSeed(seedOverride);
    p.sizeMeters = preset.sizeMeters;
    p.maxHeight = preset.maxHeight;
    p.noiseFeatures = preset.noiseFeatures;
    p.octaves = preset.octaves;
    p.falloffStart = preset.falloffStart;
    p.falloffPower = preset.falloffPower;
    p.ridgeMix = preset.ridgeMix;
    p.seaFloorDepth = preset.seaFloorDepth;
    p.elevationPower = preset.elevationPower;
    p.duneAmplitude = preset.duneAmplitude;
    p.duneWavelength = preset.duneWavelength;
    p.centrePlateauRadius = preset.centrePlateauRadius;
    p.buildingTowns = preset.buildingTowns;
    return p;
}
// PLAY map selection (erangel/miramar/sanhok/vikendi/training)
// + optional custom seed. Unknown id = authored map.
inline TerrainPreset TerrainPresetForMapId(
    const std::string& mapId, uint32_t seedOverride = 0) {
    const MapPreset* preset = FindMapPreset(mapId);
    if (!preset) return TerrainPreset{};
    return TerrainPresetFromMapPreset(*preset, seedOverride);
}

inline TerrainPreset TerrainPresetFor(MapTerrainKind kind,
                                      uint32_t seedOverride = 0) {
    TerrainPreset p;
    switch (kind) {
        case MapTerrainKind::Island:
            p = TerrainPresetForMapId("erangel", seedOverride);
            break;
        case MapTerrainKind::Hills:
            p.enabled = true; p.seed = 4242; p.sizeMeters = 800.0f;
            p.maxHeight = 110.0f; p.buildingTowns = -1;
            p.noiseFeatures = 5.5f; p.ridgeMix = 0.55f;
            p.elevationPower = 1.9f;
            break;
        case MapTerrainKind::IslandXL:
            p.enabled = true; p.seed = 9001; p.sizeMeters = 1600.0f;
            p.maxHeight = 75.0f; p.buildingTowns = -1;
            break;
        case MapTerrainKind::FlatRange:
            p.enabled = true; p.seed = 777; p.sizeMeters = 400.0f;
            p.maxHeight = 14.0f; p.buildingTowns = 0;
            p.noiseFeatures = 3.0f; p.octaves = 3;
            p.falloffStart = 0.55f; p.falloffPower = 1.6f;
            p.ridgeMix = 0.10f; p.seaFloorDepth = 6.0f;
            p.centrePlateauRadius = 60.0f;
            break;
        case MapTerrainKind::SnowIsland:
            p = TerrainPresetForMapId("vikendi", seedOverride);
            break;
        case MapTerrainKind::DesertIsland:
            p = TerrainPresetForMapId("miramar", seedOverride);
            break;
        default: break; // AuthoredMap
    }
    if (seedOverride && p.enabled &&
        kind != MapTerrainKind::Island &&
        kind != MapTerrainKind::SnowIsland &&
        kind != MapTerrainKind::DesertIsland)
        p.seed = seedOverride;
    return p;
}

struct CustomMatchOptions {
    int botCount = 12;                    // 0..99 enemy bots
    BotSkill botSkill = BotSkill::Regular;
    float zoneSpeed = 1.0f;  // 0 = zone off, else wait/shrink scale
    float lootDensity = 1.0f; // multiplier on the base loot count
    MapTerrainKind mapTerrain = MapTerrainKind::AuthoredMap;
    uint32_t terrainSeed = 0; // 0 = preset seed; PLAY seed box
    float timeOfDay = 10.5f;  // start hour 0..24
    WeatherKind weather = WeatherKind::Clear;
    bool damageNumbers = true;

    void ClampAll() {
        botCount = std::clamp(botCount, 0, 99);
        if (!std::isfinite(zoneSpeed)) zoneSpeed = 1.0f;
        zoneSpeed = Clamp(zoneSpeed, 0.0f, 4.0f);
        if (!std::isfinite(lootDensity)) lootDensity = 1.0f;
        lootDensity = Clamp(lootDensity, 0.0f, 4.0f);
        if (!std::isfinite(timeOfDay)) timeOfDay = 10.5f;
        timeOfDay = std::fmod(timeOfDay, 24.0f);
        if (timeOfDay < 0.0f) timeOfDay += 24.0f;
    }
    bool ZoneEnabled() const { return zoneSpeed > 0.01f; }
    // Zone clock scaled by speed: 2x = half the wait and shrink.
    float ZoneWaitSec(float base) const {
        return ZoneEnabled() ? base / zoneSpeed : base;
    }
    float ZoneShrinkSec(float base) const {
        return ZoneEnabled() ? base / zoneSpeed : base;
    }
    int EffectiveLootCount(int base) const {
        return std::clamp(int(std::lround(base * lootDensity)), 0,
                          256);
    }
    std::string ZoneSpeedLabel() const {
        if (!ZoneEnabled()) return "Off";
        char buf[24];
        std::snprintf(buf, sizeof(buf), "%.2gx", double(zoneSpeed));
        return buf;
    }
    std::string LootDensityLabel() const {
        if (lootDensity <= 0.01f) return "Off";
        char buf[24];
        std::snprintf(buf, sizeof(buf), "%.2gx",
                      double(lootDensity));
        return buf;
    }
    std::string TimeLabel() const {
        const int hh = int(timeOfDay) % 24;
        const int mm = int((timeOfDay - int(timeOfDay)) * 60.0f) % 60;
        char buf[16];
        std::snprintf(buf, sizeof(buf), "%02d:%02d", hh, mm);
        return buf;
    }
    // One-line summary for the queue screen / logs.
    std::string Summary() const {
        char buf[256];
        std::snprintf(buf, sizeof(buf),
                      "%d bots (%s), zone %s, loot %s, %s, %s %s",
                      botCount, BotSkillName(botSkill),
                      ZoneSpeedLabel().c_str(),
                      LootDensityLabel().c_str(),
                      MapTerrainName(mapTerrain), TimeLabel().c_str(),
                      WeatherName(weather));
        std::string out = buf;
        if (terrainSeed)
            out += " seed " + std::to_string(terrainSeed);
        return out;
    }
};

// PLAY-select steppers: discrete stops so one click = one notch.
inline int StepBotCount(int count, int dir) {
    static const int kStops[] = {0, 4, 8, 12, 19, 23, 31, 47, 63, 99};
    int idx = 0;
    for (int i = 0; i < 10; ++i)
        if (kStops[i] <= count) idx = i;
    idx = std::clamp(idx + (dir >= 0 ? 1 : -1), 0, 9);
    return kStops[idx];
}
inline float StepZoneSpeed(float speed, int dir) {
    static const float kStops[] = {0.0f, 0.5f, 1.0f, 1.5f, 2.0f,
                                   3.0f};
    int idx = 0;
    for (int i = 0; i < 6; ++i)
        if (kStops[i] <= speed + 0.001f) idx = i;
    idx = std::clamp(idx + (dir >= 0 ? 1 : -1), 0, 5);
    return kStops[idx];
}
inline float StepLootDensity(float density, int dir) {
    static const float kStops[] = {0.0f, 0.5f, 1.0f, 1.5f, 2.0f,
                                   3.0f};
    int idx = 0;
    for (int i = 0; i < 6; ++i)
        if (kStops[i] <= density + 0.001f) idx = i;
    idx = std::clamp(idx + (dir >= 0 ? 1 : -1), 0, 5);
    return kStops[idx];
}
// Time presets around the clock: dawn, morning, noon, afternoon,
// dusk, night.
inline float StepTimeOfDay(float hour, int dir) {
    static const float kStops[] = {6.5f, 10.5f, 13.0f, 17.5f,
                                   19.5f, 23.0f};
    int idx = 0;
    float best = 1e9f;
    for (int i = 0; i < 6; ++i) {
        const float d = std::fabs(kStops[i] - hour);
        if (d < best) { best = d; idx = i; }
    }
    idx = (idx + (dir >= 0 ? 1 : 5)) % 6;
    return kStops[idx];
}
inline WeatherKind NextWeather(WeatherKind kind) {
    switch (kind) {
        case WeatherKind::Clear:    return WeatherKind::Overcast;
        case WeatherKind::Overcast: return WeatherKind::Rain;
        case WeatherKind::Rain:     return WeatherKind::Storm;
        case WeatherKind::Storm:    return WeatherKind::Fog;
        default:                    return WeatherKind::Clear;
    }
}

} // namespace ne::game
