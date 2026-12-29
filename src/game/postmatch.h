// postmatch.h - killcam/death recap, post-match results, rewards.
//
// Flow after the local player dies (or wins / quits):
//
//   death --> Killcam (replay of the last seconds from the killer's
//             eyes, skippable) --> Recap (who killed you, with what,
//             from how far, damage timeline) --> Results (placement,
//             kills, damage, survival, XP/BP earned, squad table)
//             --> back to lobby (rewards applied to profile/currency
//             exactly once by the lobby, see Lobby::showResults).
//
// A win skips the killcam/recap and goes straight to Results.
// Header-only like drop.h; the session feeds it stats, the lobby
// consumes MatchResults. All text lines are plain ASCII for the
// in-map HUD font and the lobby UI alike.
#pragma once
#include <core/math.h>
#include <game/replay.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdint>
#include <string>
#include <vector>

namespace ne::game {

// One hit taken by the local player (death-recap damage timeline).
struct DamageRecord {
    float t = 0.0f;                 // match time of the hit
    uint32_t attackerId = 0xFFFFFFFFu;
    std::string attackerName;
    std::string weapon;             // "AR-416", "ZONE", "FALL", ...
    float amount = 0.0f;            // damage applied (post-armor)
    float distanceM = 0.0f;         // attacker -> victim at the hit
    bool headshot = false;
    bool killingBlow = false;
};

struct DeathRecap {
    bool valid = false;
    uint32_t victimId = 0;
    uint32_t killerId = 0xFFFFFFFFu; // 0xFFFFFFFF = zone/world
    std::string killerName;          // "VIPER" / "THE ZONE"
    std::string weapon;              // killing weapon / cause
    std::string cause;               // "shot", "zone", "finished", ...
    float distanceM = 0.0f;          // killer -> victim at death
    float killerHealth = -1.0f;      // -1 = unknown (zone/LAN)
    float killerArmor = -1.0f;
    bool headshot = false;           // killing blow was a headshot
    int placement = 0;
    float survivalSec = 0.0f;
    float timeOfDeath = 0.0f;        // match time (replay anchor)
    // Hits taken in the last seconds, oldest first, killing blow last.
    std::vector<DamageRecord> hits;
    float damageFromKiller = 0.0f;   // sum of hits[] from the killer

    std::string Headline() const {
        if (!valid) return "";
        if (killerId == 0xFFFFFFFFu) return "KILLED BY " + killerName;
        return "KILLED BY " + killerName;
    }
    std::vector<std::string> Lines() const {
        std::vector<std::string> out;
        if (!valid) return out;
        char buf[160];
        out.push_back(Headline());
        if (!weapon.empty()) {
            if (distanceM > 0.5f)
                std::snprintf(buf, sizeof(buf), "%s - %.0f M%s",
                              weapon.c_str(), (double)distanceM,
                              headshot ? " - HEADSHOT" : "");
            else
                std::snprintf(buf, sizeof(buf), "%s%s", weapon.c_str(),
                              headshot ? " - HEADSHOT" : "");
            out.push_back(buf);
        }
        if (killerHealth >= 0.0f) {
            std::snprintf(buf, sizeof(buf), "KILLER HP %.0f%s",
                          (double)killerHealth,
                          killerArmor > 0.5f ? " + ARMOR" : "");
            out.push_back(buf);
        }
        if (damageFromKiller > 0.5f && hits.size() > 1) {
            std::snprintf(buf, sizeof(buf),
                          "TOOK %.0f DMG FROM %s (%zu HITS)",
                          (double)damageFromKiller, killerName.c_str(),
                          hits.size());
            out.push_back(buf);
        }
        return out;
    }
};

// Per-player match line for the results screen (local + squad rows).
struct PlayerMatchStats {
    uint32_t id = 0;
    std::string name;
    int squad = -1;
    int slot = -1;              // in-squad slot/colour, -1 unknown
    bool isLocal = false;
    bool alive = false;         // still up when the match ended for us
    int placement = 0;          // squad placement, 0 = unknown
    int kills = 0;
    int deaths = 0;             // arcade modes (respawns)
    int score = 0;              // arcade personal score, 0 in BR
    int assists = 0;
    int downs = 0;              // enemies knocked down
    int revives = 0;            // teammates picked back up
    int lootPickedUp = 0;       // ground loot taken (missions)
    float damageDealt = 0.0f;
    float damageTaken = 0.0f;
    int headshots = 0;          // killing headshots
    float longestKillM = 0.0f;
    float survivalSec = 0.0f;
};

// XP/BP payout, itemised for the results screen.
struct RewardBreakdown {
    int placementBp = 0, placementXp = 0;
    int killBp = 0, killXp = 0;
    int damageBp = 0, damageXp = 0;
    int survivalBp = 0, survivalXp = 0;
    int winBonusBp = 0, winBonusXp = 0;
    int totalBp = 0, totalXp = 0;

    std::vector<std::string> Lines() const {
        std::vector<std::string> out;
        char buf[96];
        auto add = [&](const char* label, int bp, int xp) {
            if (bp == 0 && xp == 0) return;
            std::snprintf(buf, sizeof(buf), "%s  +%d BP  +%d XP", label,
                          bp, xp);
            out.push_back(buf);
        };
        add("PLACEMENT", placementBp, placementXp);
        add("KILLS", killBp, killXp);
        add("DAMAGE", damageBp, damageXp);
        add("SURVIVAL", survivalBp, survivalXp);
        add("WINNER BONUS", winBonusBp, winBonusXp);
        std::snprintf(buf, sizeof(buf), "TOTAL  +%d BP  +%d XP", totalBp,
                      totalXp);
        out.push_back(buf);
        return out;
    }
};

struct RewardConfig {
    int placementBpMax = 400;   // #1 of many; decays with placement
    int placementBpMin = 20;    // last place still pays a little
    int placementXpMax = 600;
    int placementXpMin = 60;
    int bpPerKill = 60, xpPerKill = 50;
    float bpPerDamage = 0.15f, xpPerDamage = 0.20f;
    float bpPerSurvivalMin = 4.0f, xpPerSurvivalMin = 12.0f;
    int winBonusBp = 200, winBonusXp = 300;
};

// Placement curve: fraction 1 at #1 -> 0 at last, pow() so the top
// placements pay disproportionately (PUBG-style). Solo/small lobbies
// (totalSquads <= 1) pay the max: there was nobody to out-place.
inline RewardBreakdown ComputeRewards(const PlayerMatchStats& local,
                                      int placement, int totalSquads,
                                      bool won,
                                      const RewardConfig& cfg = {}) {
    RewardBreakdown r;
    placement = std::max(1, placement);
    float frac = 1.0f;
    if (totalSquads > 1)
        frac = 1.0f - float(std::min(placement, totalSquads) - 1) /
                          float(totalSquads - 1);
    float curve = std::pow(Clamp(frac, 0.0f, 1.0f), 1.6f);
    r.placementBp = int(std::lround(
        Lerp(float(cfg.placementBpMin), float(cfg.placementBpMax), curve)));
    r.placementXp = int(std::lround(
        Lerp(float(cfg.placementXpMin), float(cfg.placementXpMax), curve)));
    r.killBp = local.kills * cfg.bpPerKill;
    r.killXp = local.kills * cfg.xpPerKill;
    r.damageBp = int(std::lround(local.damageDealt * cfg.bpPerDamage));
    r.damageXp = int(std::lround(local.damageDealt * cfg.xpPerDamage));
    float mins = std::max(0.0f, local.survivalSec) / 60.0f;
    r.survivalBp = int(std::lround(mins * cfg.bpPerSurvivalMin));
    r.survivalXp = int(std::lround(mins * cfg.xpPerSurvivalMin));
    if (won) {
        r.winBonusBp = cfg.winBonusBp;
        r.winBonusXp = cfg.winBonusXp;
    }
    r.totalBp = r.placementBp + r.killBp + r.damageBp + r.survivalBp +
                r.winBonusBp;
    r.totalXp = r.placementXp + r.killXp + r.damageXp + r.survivalXp +
                r.winBonusXp;
    return r;
}

// Apply XP to a profile level triple; returns levels gained.
// xpForNextLevel grows with level so later levels take longer;
// a stored threshold larger than the curve is kept (hand-edited
// profiles / future tuning never shrink the bar mid-level).
inline int ApplyXp(int& level, int& xp, int& xpForNextLevel, int gain) {
    if (gain <= 0) return 0;
    if (level < 1) level = 1;
    if (xpForNextLevel <= 0) xpForNextLevel = 1000;
    xp += gain;
    int gained = 0;
    while (xp >= xpForNextLevel) {
        xp -= xpForNextLevel;
        ++level;
        ++gained;
        int curve = 1000 + (level - 1) * 200;
        xpForNextLevel = std::max(curve, xpForNextLevel);
    }
    return gained;
}

inline std::string FormatSurvival(float seconds) {
    int total = std::max(0, int(seconds));
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%d:%02d", total / 60, total % 60);
    return buf;
}

// Everything the results screen (in-map overlay + lobby) renders.
struct MatchResults {
    uint64_t matchId = 0;       // dedupes reward application
    bool valid = false;
    bool won = false;
    bool quitEarly = false;     // ESC out while still alive
    bool ranked = false;        // ranked queue (lobby stamps this)
    int placement = 0;          // squad placement (#1 = winner)
    int totalSquads = 0;
    int totalPlayers = 0;
    PlayerMatchStats local;
    std::vector<PlayerMatchStats> squad; // incl. local, best first
    DeathRecap recap;                    // valid=false on a win
    // Arcade modes (game/modes.h): mode name, headline override
    // ("VICTORY - TEAM DEATHMATCH 50 - 32") and score lines.
    // Empty in battle royale, where Headline() is placement-based.
    std::string modeName;
    std::string modeHeadline;
    std::vector<std::string> scoreLines;
    RewardBreakdown rewards;
    bool rewardsApplied = false; // lobby flips this when paid out
    int levelsGained = 0;        // filled by the lobby on payout

    std::string Headline() const {
        if (!modeHeadline.empty()) return modeHeadline;
        if (won) return "WINNER WINNER CHICKEN DINNER";
        char buf[64];
        std::snprintf(buf, sizeof(buf), "#%d / %d SQUADS", placement,
                      std::max(placement, totalSquads));
        return buf;
    }
    // Stat lines shared by the in-map overlay and the lobby screen.
    std::vector<std::string> StatLines() const {
        std::vector<std::string> out;
        char buf[192];
        out.push_back(Headline());
        std::snprintf(buf, sizeof(buf),
                      "KILLS %d   DAMAGE %.0f   SURVIVED %s", local.kills,
                      (double)local.damageDealt,
                      FormatSurvival(local.survivalSec).c_str());
        out.push_back(buf);
        for (const std::string& line : scoreLines) out.push_back(line);
        if (local.headshots > 0 || local.longestKillM > 1.0f) {
            std::snprintf(buf, sizeof(buf),
                          "HEADSHOT KILLS %d   LONGEST KILL %.0f M",
                          local.headshots, (double)local.longestKillM);
            out.push_back(buf);
        }
        if (local.assists > 0 || local.revives > 0) {
            std::snprintf(buf, sizeof(buf), "ASSISTS %d   REVIVES %d",
                          local.assists, local.revives);
            out.push_back(buf);
        }
        return out;
    }
    std::vector<std::string> SquadLines() const {
        std::vector<std::string> out;
        char buf[192];
        for (const auto& s : squad) {
            if (s.score > 0 || s.deaths > 0)
                std::snprintf(buf, sizeof(buf),
                              "%s%s  %d K / %d D  %d PTS  %.0f DMG",
                              s.name.c_str(),
                              s.isLocal ? " (YOU)" : "", s.kills,
                              s.deaths, s.score,
                              (double)s.damageDealt);
            else
                std::snprintf(buf, sizeof(buf),
                              "%s%s  %d KILLS  %.0f DMG  %s",
                              s.name.c_str(),
                              s.isLocal ? " (YOU)" : "", s.kills,
                              (double)s.damageDealt,
                              s.alive ? "ALIVE" : "DEAD");
            out.push_back(buf);
        }
        return out;
    }
};

// Assemble results: sorts the squad table (kills, then damage, local
// pinned first on ties) and prices the rewards.
inline MatchResults BuildResults(uint64_t matchId, int placement,
                                 int totalSquads, int totalPlayers,
                                 bool won, bool quitEarly,
                                 PlayerMatchStats local,
                                 std::vector<PlayerMatchStats> squad,
                                 DeathRecap recap,
                                 const RewardConfig& cfg = {}) {
    MatchResults r;
    r.matchId = matchId;
    r.valid = true;
    r.won = won;
    r.quitEarly = quitEarly;
    r.placement = std::max(1, placement);
    r.totalSquads = std::max(r.placement, totalSquads);
    r.totalPlayers = std::max(1, totalPlayers);
    local.placement = r.placement;
    r.local = local;
    if (squad.empty()) squad.push_back(local);
    for (auto& s : squad)
        if (s.placement == 0) s.placement = r.placement;
    std::stable_sort(squad.begin(), squad.end(),
                     [](const PlayerMatchStats& a,
                        const PlayerMatchStats& b) {
                         if (a.kills != b.kills) return a.kills > b.kills;
                         if (a.damageDealt != b.damageDealt)
                             return a.damageDealt > b.damageDealt;
                         return a.isLocal && !b.isLocal;
                     });
    r.squad = std::move(squad);
    r.recap = std::move(recap);
    r.rewards = ComputeRewards(r.local, r.placement, r.totalSquads, won,
                               cfg);
    return r;
}

// ---- Killcam + screen flow -------------------------------------------

enum class PostMatchPhase : uint8_t {
    None,    // match running (or no results yet)
    Killcam, // replaying the death from the killer's eyes
    Recap,   // death recap card
    Results, // placement / stats / rewards card
    Done,    // confirmed: host returns to the lobby
};

struct PostMatchConfig {
    float killcamLeadSec = 5.0f;  // replay seconds before the death
    float killcamTailSec = 1.0f;  // ...and after it (body drop)
    float killcamSpeed = 1.0f;    // playback rate
    float recapAutoSec = 0.0f;    // 0 = wait for confirm
};

struct PostMatchEvents {
    bool enteredRecap = false;
    bool enteredResults = false;
    bool backToLobby = false; // confirm pressed on Results
};

struct KillcamCamera {
    Vec3 eye;
    float yawDeg = 0.0f, pitchDeg = 0.0f;
    bool valid = false;
    bool fromKiller = false; // false = orbit fallback (zone death)
};

class PostMatchFlow {
public:
    PostMatchConfig cfg;
    PostMatchPhase phase = PostMatchPhase::None;
    MatchResults results;
    ReplayClip clip; // killcam window (empty on a win)

    // Death: clip should cover [death-lead, death+tail]; playback
    // starts at clip.start. Without a usable clip (no killer sample
    // and no victim sample) the killcam is skipped to the recap.
    void BeginDeath(MatchResults r, ReplayClip c) {
        results = std::move(r);
        clip = std::move(c);
        playbackT_ = clip.start;
        phaseTimer_ = 0.0f;
        phase = (!clip.Empty() &&
                 (clip.Has(results.recap.killerId) ||
                  clip.Has(results.recap.victimId)))
                    ? PostMatchPhase::Killcam
                    : PostMatchPhase::Recap;
    }
    // Win / quit-early: no killcam, straight to the results card.
    void BeginResults(MatchResults r) {
        results = std::move(r);
        clip = ReplayClip{};
        playbackT_ = 0.0f;
        phaseTimer_ = 0.0f;
        phase = PostMatchPhase::Results;
    }
    void Reset() {
        phase = PostMatchPhase::None;
        results = MatchResults{};
        clip = ReplayClip{};
        playbackT_ = 0.0f;
        phaseTimer_ = 0.0f;
    }

    bool Active() const {
        return phase == PostMatchPhase::Killcam ||
               phase == PostMatchPhase::Recap ||
               phase == PostMatchPhase::Results;
    }
    float PlaybackTime() const { return playbackT_; }
    float KillcamProgress01() const {
        if (clip.Duration() <= 0.0f) return 1.0f;
        return Clamp((playbackT_ - clip.start) / clip.Duration(), 0.0f,
                     1.0f);
    }
    // Seconds until the fatal moment in playback (<0 = already past).
    float SecondsToDeath() const {
        return results.recap.timeOfDeath - playbackT_;
    }

    // Camera for this frame of the killcam: the killer's recorded
    // eyes. Zone/world deaths (no killer track) orbit the victim.
    KillcamCamera Camera() const {
        KillcamCamera cam;
        if (phase != PostMatchPhase::Killcam) return cam;
        ReplaySample s;
        if (results.recap.killerId != 0xFFFFFFFFu &&
            clip.SampleAt(results.recap.killerId, playbackT_, s)) {
            cam.eye = s.position + Vec3{0, 0, 1.62f};
            cam.yawDeg = s.yawDeg;
            cam.pitchDeg = s.pitchDeg;
            cam.valid = true;
            cam.fromKiller = true;
            return cam;
        }
        if (clip.SampleAt(results.recap.victimId, playbackT_, s)) {
            // Slow orbit around the body so the zone death still
            // reads as a replay, not a frozen frame.
            float ang = DegToRad(s.yawDeg + 140.0f +
                                 KillcamProgress01() * 70.0f);
            cam.eye = s.position +
                      Vec3{std::cos(ang) * 4.5f, std::sin(ang) * 4.5f,
                           2.2f};
            Vec3 to = (s.position + Vec3{0, 0, 1.0f}) - cam.eye;
            cam.yawDeg = RadToDeg(std::atan2(to.y, to.x));
            float flat = std::sqrt(to.x * to.x + to.y * to.y);
            cam.pitchDeg = RadToDeg(std::atan2(to.z, flat));
            cam.valid = true;
        }
        return cam;
    }

    // Recorded state of an entity at the playback instant (the
    // renderer poses replay mannequins from this).
    bool ReplayState(uint32_t id, ReplaySample& out) const {
        return clip.SampleAt(id, playbackT_, out);
    }

    // skip = ESC/click during killcam or recap; confirm = Enter/
    // click/ESC on results. Both are edges supplied by the host.
    PostMatchEvents Tick(float dt, bool skipPressed,
                         bool confirmPressed) {
        PostMatchEvents ev;
        if (dt < 0.0f) dt = 0.0f;
        switch (phase) {
            case PostMatchPhase::Killcam: {
                playbackT_ += dt * std::max(0.05f, cfg.killcamSpeed);
                if (skipPressed || playbackT_ >= clip.end) {
                    playbackT_ = std::min(playbackT_, clip.end);
                    phase = PostMatchPhase::Recap;
                    phaseTimer_ = 0.0f;
                    ev.enteredRecap = true;
                }
                break;
            }
            case PostMatchPhase::Recap: {
                phaseTimer_ += dt;
                bool autoAdvance = cfg.recapAutoSec > 0.0f &&
                                   phaseTimer_ >= cfg.recapAutoSec;
                if (skipPressed || confirmPressed || autoAdvance) {
                    phase = PostMatchPhase::Results;
                    phaseTimer_ = 0.0f;
                    ev.enteredResults = true;
                }
                break;
            }
            case PostMatchPhase::Results: {
                if (confirmPressed || skipPressed) {
                    phase = PostMatchPhase::Done;
                    ev.backToLobby = true;
                }
                break;
            }
            default:
                break;
        }
        return ev;
    }

private:
    float playbackT_ = 0.0f;
    float phaseTimer_ = 0.0f;
};

} // namespace ne::game
