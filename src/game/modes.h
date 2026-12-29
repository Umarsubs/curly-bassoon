// modes.h - arcade game modes: Team Deathmatch, Domination
// (capture points), Gun Game, Infection (zombie). Pure state
// machine like postmatch.h / training.h: the session (app/map_app)
// owns bodies, weapons and rendering; this layer owns teams,
// score, win conditions, respawn scheduling, capture progress,
// the gun ladder and infection spread. Header-only, headless
// testable, deterministic (seeded first-infected pick).
//
// Flow: Init(kind, cfg, roster, capturePoints) -> Start() ->
// per tick SetPosition() for everyone + Tick(dt) (capture, score
// ticks, respawn-ready + first-infected + time-limit events) and
// OnKill(killer, victim, melee) from the damage layer. Events
// come back as ModeEvent lists; the session applies respawns,
// weapon swaps and conversions to the actual bodies. HUD and
// results text are built here (plain ASCII for the in-map font).
#pragma once
#include <core/math.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace ne::game {

enum class ModeKind : uint8_t {
    BattleRoyale,    // the original mode (gamemode.h); not arcade
    TeamDeathmatch,  // 6v6, first team to the score limit
    Domination,      // 6v6, capture + hold A/B/C for score
    GunGame,         // free-for-all weapon ladder, knife finish
    Infection,       // survivors vs infected (zombie), melee spread
    Horde,           // endless waves + shop (game/horde.h, own run)
};

inline bool IsArcadeMode(ModeKind kind) {
    // Horde is not a ModeMatch arcade mode: HordeRun (horde.h)
    // owns it, so arcade roster/respawn wiring must not claim it.
    return kind != ModeKind::BattleRoyale &&
           kind != ModeKind::Horde;
}
inline bool IsHordeMode(ModeKind kind) {
    return kind == ModeKind::Horde;
}
inline bool IsTeamMode(ModeKind kind) {
    return kind == ModeKind::TeamDeathmatch ||
           kind == ModeKind::Domination;
}
inline const char* ModeKindName(ModeKind kind) {
    switch (kind) {
        case ModeKind::TeamDeathmatch: return "Team Deathmatch";
        case ModeKind::Domination: return "Domination";
        case ModeKind::GunGame: return "Gun Game";
        case ModeKind::Infection: return "Infection";
        case ModeKind::Horde: return "Horde";
        default: return "Battle Royale";
    }
}
inline const char* ModeKindShort(ModeKind kind) {
    switch (kind) {
        case ModeKind::TeamDeathmatch: return "TDM";
        case ModeKind::Domination: return "DOM";
        case ModeKind::GunGame: return "GUN GAME";
        case ModeKind::Infection: return "INFECTION";
        case ModeKind::Horde: return "HORDE";
        default: return "BR";
    }
}
// PLAY-select rules line (also the in-match objective reminder).
inline const char* ModeDescription(ModeKind kind) {
    switch (kind) {
        case ModeKind::TeamDeathmatch:
            return "6v6. First team to the score limit wins. "
                   "Respawns on.";
        case ModeKind::Domination:
            return "6v6. Capture and hold A, B and C - held points "
                   "score every second.";
        case ModeKind::GunGame:
            return "Free-for-all. Every kill upgrades your gun. "
                   "Knife kill demotes. Knife finish wins.";
        case ModeKind::Infection:
            return "Survive the infected. Their melee converts you. "
                   "Last survivors standing win.";
        case ModeKind::Horde:
            return "Endless escalating waves. Earn cash per kill, "
                   "buy guns/armor/upgrades between waves, revive "
                   "teammates. How long can the party hold?";
        default:
            return "Last squad standing inside the shrinking zone.";
    }
}
// Config-file / replay-meta spelling ("game.mode tdm" etc.).
inline bool ParseModeKind(const std::string& text, ModeKind& out) {
    std::string t;
    for (char c : text)
        t += char(std::tolower((unsigned char)c));
    if (t == "br" || t == "battle_royale" || t == "battleroyale")
        out = ModeKind::BattleRoyale;
    else if (t == "tdm" || t == "team_deathmatch" ||
             t == "teamdeathmatch")
        out = ModeKind::TeamDeathmatch;
    else if (t == "dom" || t == "domination")
        out = ModeKind::Domination;
    else if (t == "gungame" || t == "gun_game")
        out = ModeKind::GunGame;
    else if (t == "infection" || t == "zombie" || t == "infected")
        out = ModeKind::Infection;
    else if (t == "horde" || t == "waves" || t == "survival")
        out = ModeKind::Horde;
    else
        return false;
    return true;
}

// One Gun Game ladder rung. catalogId indexes the session weapon
// catalog (app/map_app.h: 0 AR, 1 SMG, 2 sniper, 3 shotgun,
// 4 pistol); -1 = knife (melee only, the winning rung).
struct GunStage {
    int catalogId = 0;
    const char* name = "AR-416";
};
inline const std::vector<GunStage>& DefaultGunLadder() {
    static const std::vector<GunStage> ladder = {
        {4, "P9 PISTOL"},  {1, "SMG-9"},      {3, "SG-12 SHOTGUN"},
        {0, "AR-416"},     {2, "SR-98 SNIPER"}, {3, "SG-12 SHOTGUN"},
        {1, "SMG-9"},      {0, "AR-416"},     {-1, "KNIFE"},
    };
    return ladder;
}

struct ModeConfig {
    int teamSize = 6;          // TDM / Domination, per team
    int freeForAllPlayers = 9; // Gun Game roster (incl. local)
    int infectionPlayers = 12; // Infection roster (incl. local)
    int scoreLimit = 50;       // TDM kills / Domination points
    float timeLimitSec = 600.0f;
    float respawnDelaySec = 3.0f;
    float spawnProtectionSec = 2.0f;
    // Domination.
    float captureTimeSec = 8.0f;  // solo capture, neutral -> owned
    float captureRadius = 6.0f;   // metres (session scales to map)
    float scorePerPointSec = 1.0f; // per held point
    int captureScore = 150;        // personal score, capture
    int neutralizeScore = 75;      // personal score, neutralize
    // Gun Game.
    std::vector<GunStage> gunLadder = DefaultGunLadder();
    bool knifeDemotes = true;
    // Infection.
    float infectionDelaySec = 8.0f; // countdown to first infected
    int initialInfected = 1;
    float infectedHealth = 150.0f;
    float infectedSpeedScale = 1.22f;
    float survivorSpeedScale = 1.0f;
    // Shared.
    bool friendlyFire = false;
    uint32_t seed = 0xA11CEu; // first-infected pick

    void ClampAll() {
        teamSize = std::clamp(teamSize, 1, 16);
        freeForAllPlayers = std::clamp(freeForAllPlayers, 2, 32);
        infectionPlayers = std::clamp(infectionPlayers, 2, 32);
        scoreLimit = std::clamp(scoreLimit, 1, 100000);
        timeLimitSec = Clamp(timeLimitSec, 10.0f, 7200.0f);
        respawnDelaySec = Clamp(respawnDelaySec, 0.0f, 30.0f);
        spawnProtectionSec = Clamp(spawnProtectionSec, 0.0f, 10.0f);
        captureTimeSec = Clamp(captureTimeSec, 1.0f, 60.0f);
        captureRadius = Clamp(captureRadius, 1.0f, 40.0f);
        scorePerPointSec = Clamp(scorePerPointSec, 0.0f, 100.0f);
        if (gunLadder.empty()) gunLadder = DefaultGunLadder();
        infectionDelaySec = Clamp(infectionDelaySec, 0.0f, 120.0f);
        initialInfected = std::clamp(initialInfected, 1, 8);
        infectedHealth = Clamp(infectedHealth, 1.0f, 1000.0f);
        infectedSpeedScale = Clamp(infectedSpeedScale, 0.5f, 2.0f);
    }
    // Roster size the session should build (incl. the local player).
    int RosterSize(ModeKind kind) const {
        switch (kind) {
            case ModeKind::TeamDeathmatch:
            case ModeKind::Domination: return teamSize * 2;
            case ModeKind::GunGame: return freeForAllPlayers;
            case ModeKind::Infection: return infectionPlayers;
            case ModeKind::Horde: return 4; // party cap, bots are waves
            default: return 1;
        }
    }
    std::string Summary(ModeKind kind) const {
        char buf[160];
        int mins = int(timeLimitSec + 0.5f) / 60;
        int secs = int(timeLimitSec + 0.5f) % 60;
        switch (kind) {
            case ModeKind::TeamDeathmatch:
                std::snprintf(buf, sizeof(buf),
                              "%dv%d - first to %d - %d:%02d",
                              teamSize, teamSize, scoreLimit, mins,
                              secs);
                break;
            case ModeKind::Domination:
                std::snprintf(buf, sizeof(buf),
                              "%dv%d - A/B/C - first to %d - %d:%02d",
                              teamSize, teamSize, scoreLimit, mins,
                              secs);
                break;
            case ModeKind::GunGame:
                std::snprintf(buf, sizeof(buf),
                              "%d players - %zu guns + knife - %d:%02d",
                              freeForAllPlayers,
                              gunLadder.size() ? gunLadder.size() - 1
                                               : 0,
                              mins, secs);
                break;
            case ModeKind::Infection:
                std::snprintf(buf, sizeof(buf),
                              "%d players - infected in %.0fs - %d:%02d",
                              infectionPlayers,
                              double(infectionDelaySec), mins, secs);
                break;
            case ModeKind::Horde:
                std::snprintf(buf, sizeof(buf),
                              "Endless waves - shop between waves - "
                              "party of 4");
                break;
            default:
                std::snprintf(buf, sizeof(buf), "Battle Royale");
                break;
        }
        return buf;
    }
};

inline ModeConfig DefaultModeConfig(ModeKind kind) {
    ModeConfig cfg;
    switch (kind) {
        case ModeKind::TeamDeathmatch:
            cfg.scoreLimit = 50;
            cfg.timeLimitSec = 600.0f;
            break;
        case ModeKind::Domination:
            cfg.scoreLimit = 200;
            cfg.timeLimitSec = 600.0f;
            break;
        case ModeKind::GunGame:
            cfg.timeLimitSec = 600.0f;
            break;
        case ModeKind::Infection:
            cfg.timeLimitSec = 300.0f;
            cfg.respawnDelaySec = 4.0f; // infected respawn only
            break;
        default:
            break;
    }
    cfg.ClampAll();
    return cfg;
}

enum class ModePhase : uint8_t {
    Idle,      // not started (BR / lobby)
    Countdown, // Infection: survivors scatter, nobody infected yet
    Playing,
    Ended,
};

struct ModePlayer {
    uint32_t id = 0;
    std::string name;
    int team = 0; // TDM/Dom 0|1; Infection 0 survivor, 1 infected;
                  // Gun Game: unique per player (FFA)
    bool alive = true;
    bool infected = false;
    int kills = 0, deaths = 0;
    int score = 0;      // personal score (kills/captures/infects)
    int captures = 0;   // Domination captures credited
    int infections = 0; // Infection conversions credited
    int stage = 0;      // Gun Game ladder rung
    float respawnAt = -1.0f;      // match time, -1 = not waiting
    float protectedUntil = -1.0f; // spawn protection expiry
    Vec3 position;
    float survivalScoreBank = 0.0f; // Infection survivor tick bank
};

struct CapturePoint {
    char label = 'A';
    Vec3 position;
    float radius = 6.0f;
    int owner = -1; // -1 neutral, 0 / 1 team
    // Signed capture meter: +1 fully team 0, -1 fully team 1,
    // 0 neutral. Crossing 0 neutralizes; reaching +-1 captures.
    float progress = 0.0f;
    bool contested = false;   // both teams inside right now
    int occupants[2] = {0, 0}; // living players inside, per team
    int capturingTeam = -1;    // team moving the meter, -1 none
    float Progress01() const { return std::fabs(progress); }
};

struct ModeEvent {
    enum class Type : uint8_t {
        Kill,          // actor killed victim (score applied)
        RespawnReady,  // actor may respawn now
        StageUp,       // Gun Game: actor advanced (stage = new rung)
        Demoted,       // Gun Game: victim knifed down a rung
        Neutralized,   // Domination: pointIndex lost its owner
        Captured,      // Domination: team took pointIndex
        Infected,      // Infection: victim converted by actor
        FirstInfected, // Infection: actor is a starting infected
        MatchEnded,    // winner fields on ModeMatch are final
    };
    Type type = Type::Kill;
    uint32_t actor = 0xFFFFFFFFu;
    uint32_t victim = 0xFFFFFFFFu;
    int team = -1;
    int pointIndex = -1;
    int stage = -1;
    std::string text; // killfeed-ready line ("" = silent)
};

inline std::string FormatModeClock(float seconds) {
    int total = std::max(0, int(std::ceil(seconds)));
    char buf[16];
    std::snprintf(buf, sizeof(buf), "%d:%02d", total / 60,
                  total % 60);
    return buf;
}

class ModeMatch {
public:
    ModeKind kind = ModeKind::BattleRoyale;
    ModeConfig cfg;
    ModePhase phase = ModePhase::Idle;
    std::vector<ModePlayer> players;
    std::vector<CapturePoint> points;
    float teamScore[2] = {0.0f, 0.0f}; // Domination keeps fractions
    float time = 0.0f;                 // match clock
    int winnerTeam = -2;  // -2 undecided, -1 draw, else 0/1
    uint32_t winnerId = 0xFFFFFFFFu; // Gun Game winner
    std::string endReason;          // "SCORE LIMIT" / "TIME" / ...

    bool Active() const {
        return IsArcadeMode(kind) && phase != ModePhase::Idle;
    }
    bool Ended() const { return phase == ModePhase::Ended; }
    float TimeRemaining() const {
        return std::max(0.0f, cfg.timeLimitSec - time);
    }
    int TeamScoreInt(int team) const {
        return team == 0 || team == 1 ? int(teamScore[team]) : 0;
    }

    // roster: (id, name, team). Domination capturePositions are
    // labelled A, B, C... in order. Safe to call again (new match).
    void Init(ModeKind modeKind, ModeConfig config,
              const std::vector<ModePlayer>& roster,
              const std::vector<Vec3>& capturePositions = {}) {
        kind = modeKind;
        cfg = std::move(config);
        cfg.ClampAll();
        players = roster;
        for (ModePlayer& p : players) {
            p.alive = true;
            p.infected = false;
            p.kills = p.deaths = p.score = 0;
            p.captures = p.infections = p.stage = 0;
            p.respawnAt = -1.0f;
            p.protectedUntil = -1.0f;
            p.survivalScoreBank = 0.0f;
            if (kind == ModeKind::Infection) p.team = 0;
        }
        points.clear();
        if (kind == ModeKind::Domination) {
            for (size_t i = 0; i < capturePositions.size(); ++i) {
                CapturePoint cp;
                cp.label = char('A' + int(i % 26));
                cp.position = capturePositions[i];
                cp.radius = cfg.captureRadius;
                points.push_back(cp);
            }
        }
        teamScore[0] = teamScore[1] = 0.0f;
        time = 0.0f;
        winnerTeam = -2;
        winnerId = 0xFFFFFFFFu;
        endReason.clear();
        rngState_ = cfg.seed ? cfg.seed : 0x9E3779B9u;
        phase = ModePhase::Idle;
    }

    std::vector<ModeEvent> Start() {
        std::vector<ModeEvent> events;
        if (!IsArcadeMode(kind) || players.empty()) return events;
        time = 0.0f;
        if (kind == ModeKind::Infection &&
            cfg.infectionDelaySec > 0.0f) {
            phase = ModePhase::Countdown;
        } else {
            phase = ModePhase::Playing;
            if (kind == ModeKind::Infection)
                PickFirstInfected(events);
        }
        return events;
    }

    ModePlayer* Player(uint32_t id) {
        for (ModePlayer& p : players)
            if (p.id == id) return &p;
        return nullptr;
    }
    const ModePlayer* Player(uint32_t id) const {
        for (const ModePlayer& p : players)
            if (p.id == id) return &p;
        return nullptr;
    }
    int TeamOf(uint32_t id) const {
        const ModePlayer* p = Player(id);
        return p ? p->team : -1;
    }
    bool IsInfected(uint32_t id) const {
        const ModePlayer* p = Player(id);
        return p && p->infected;
    }
    // Gun Game rung for a player (knife stage = catalogId -1).
    GunStage StageOf(uint32_t id) const {
        const ModePlayer* p = Player(id);
        int stage = p ? p->stage : 0;
        stage = std::clamp(stage, 0,
                           int(cfg.gunLadder.size()) - 1);
        return cfg.gunLadder[size_t(stage)];
    }
    bool MeleeOnly(uint32_t id) const {
        if (kind == ModeKind::Infection) return IsInfected(id);
        if (kind == ModeKind::GunGame)
            return StageOf(id).catalogId < 0;
        return false;
    }
    int AliveCount() const {
        int n = 0;
        for (const ModePlayer& p : players)
            if (p.alive) ++n;
        return n;
    }
    int TeamAliveCount(int team) const {
        int n = 0;
        for (const ModePlayer& p : players)
            if (p.alive && p.team == team) ++n;
        return n;
    }
    int SurvivorCount() const {
        int n = 0;
        for (const ModePlayer& p : players)
            if (!p.infected) ++n;
        return n;
    }
    int InfectedCount() const {
        return int(players.size()) - SurvivorCount();
    }
    int PointsHeld(int team) const {
        int n = 0;
        for (const CapturePoint& cp : points)
            if (cp.owner == team) ++n;
        return n;
    }
    // Highest Gun Game rung (ties: most kills), for HUD/results.
    const ModePlayer* GunGameLeader() const {
        const ModePlayer* best = nullptr;
        for (const ModePlayer& p : players) {
            if (!best || p.stage > best->stage ||
                (p.stage == best->stage && p.kills > best->kills))
                best = &p;
        }
        return best;
    }

    // Damage gate for the session: friendly fire, spawn
    // protection, same-side Infection, pre/post-match. World
    // damage (attacker = 0xFFFFFFFF) always lands except through
    // spawn protection.
    bool CanDamage(uint32_t attackerId, uint32_t victimId) const {
        if (!Active() || Ended()) return false;
        const ModePlayer* victim = Player(victimId);
        if (!victim || !victim->alive) return false;
        if (time < victim->protectedUntil) return false;
        if (attackerId == 0xFFFFFFFFu) return true;
        if (attackerId == victimId) return true; // self (falls etc.)
        const ModePlayer* attacker = Player(attackerId);
        if (!attacker || !attacker->alive) return false;
        if (cfg.friendlyFire) return true;
        // Gun Game is FFA (unique teams); team modes and Infection
        // (survivor/infected sides) share the team check.
        return attacker->team != victim->team;
    }

    void SetPosition(uint32_t id, Vec3 pos, bool alive) {
        if (ModePlayer* p = Player(id)) {
            p->position = pos;
            p->alive = alive;
        }
    }

    // Session applied the respawn: body is back in the world.
    void MarkRespawned(uint32_t id) {
        if (ModePlayer* p = Player(id)) {
            p->alive = true;
            p->respawnAt = -1.0f;
            p->protectedUntil = time + cfg.spawnProtectionSec;
        }
    }

    // Infection conversion without a death (melee touch). The
    // session intercepts lethal infected hits and calls this
    // instead of killing the victim.
    std::vector<ModeEvent> ConvertToInfected(uint32_t victimId,
                                             uint32_t attackerId) {
        std::vector<ModeEvent> events;
        if (kind != ModeKind::Infection || Ended()) return events;
        ModePlayer* victim = Player(victimId);
        if (!victim || victim->infected) return events;
        victim->infected = true;
        victim->team = 1;
        victim->alive = true;
        victim->respawnAt = -1.0f;
        victim->deaths++;
        if (ModePlayer* attacker = Player(attackerId)) {
            attacker->infections++;
            attacker->kills++;
            attacker->score += 200;
        }
        ModeEvent ev;
        ev.type = ModeEvent::Type::Infected;
        ev.actor = attackerId;
        ev.victim = victimId;
        ev.team = 1;
        ev.text = victim->name + " INFECTED";
        events.push_back(ev);
        CheckInfectionEnd(events);
        return events;
    }

    // A death the damage layer already applied to the body.
    // melee = knife (Gun Game demotion / win) or infected touch
    // that the session let kill instead of converting.
    std::vector<ModeEvent> OnKill(uint32_t killerId,
                                  uint32_t victimId, bool melee) {
        std::vector<ModeEvent> events;
        if (!Active() || Ended()) return events;
        ModePlayer* victim = Player(victimId);
        if (!victim) return events;
        ModePlayer* killer =
            killerId != 0xFFFFFFFFu ? Player(killerId) : nullptr;
        const bool suicide = !killer || killerId == victimId;
        const bool teamKill = killer && !suicide &&
                              killer->team == victim->team &&
                              kind != ModeKind::GunGame;

        // Infection: a survivor death by any hand converts (no
        // escaping by falling off the map); an infected death is
        // a normal respawn-as-infected.
        if (kind == ModeKind::Infection && !victim->infected) {
            return ConvertToInfected(victimId, killerId);
        }

        victim->alive = false;
        victim->deaths++;
        victim->respawnAt = time + cfg.respawnDelaySec;

        if (killer && !suicide && !teamKill) {
            killer->kills++;
            killer->score += 100;
        }
        ModeEvent kill;
        kill.type = ModeEvent::Type::Kill;
        kill.actor = killerId;
        kill.victim = victimId;
        if (killer && !suicide)
            kill.text = killer->name + (melee ? " KNIFED " : " KILLED ") +
                        victim->name;
        events.push_back(kill);

        switch (kind) {
            case ModeKind::TeamDeathmatch: {
                if (suicide || teamKill) {
                    // Suicide / teamkill costs your team a point.
                    int t = victim->team;
                    if (t == 0 || t == 1)
                        teamScore[t] =
                            std::max(0.0f, teamScore[t] - 1.0f);
                } else if (killer &&
                           (killer->team == 0 || killer->team == 1)) {
                    teamScore[killer->team] += 1.0f;
                }
                CheckScoreLimit(events);
                break;
            }
            case ModeKind::Domination:
                // Kills pay personal score only; points win it.
                break;
            case ModeKind::GunGame: {
                if (killer && !suicide) {
                    const int last =
                        int(cfg.gunLadder.size()) - 1;
                    if (melee && cfg.knifeDemotes &&
                        victim->stage > 0) {
                        victim->stage--;
                        ModeEvent dem;
                        dem.type = ModeEvent::Type::Demoted;
                        dem.actor = killerId;
                        dem.victim = victimId;
                        dem.stage = victim->stage;
                        dem.text = victim->name + " DEMOTED TO " +
                                   cfg.gunLadder[size_t(victim->stage)]
                                       .name;
                        events.push_back(dem);
                    }
                    if (killer->stage >= last) {
                        // Knife-rung kill: match winner.
                        winnerId = killerId;
                        winnerTeam = killer->team;
                        EndMatch(events, "KNIFE FINISH");
                    } else {
                        killer->stage++;
                        killer->score += 50;
                        ModeEvent up;
                        up.type = ModeEvent::Type::StageUp;
                        up.actor = killerId;
                        up.victim = victimId;
                        up.stage = killer->stage;
                        up.text = killer->name + " -> " +
                                  cfg.gunLadder[size_t(killer->stage)]
                                      .name;
                        events.push_back(up);
                    }
                }
                break;
            }
            case ModeKind::Infection:
                // Infected victim respawns as infected (above);
                // survivor killer already paid. No score limit.
                break;
            default:
                break;
        }
        return events;
    }

    // Advance capture meters, score ticks, respawn timers, the
    // infection countdown and the match clock.
    std::vector<ModeEvent> Tick(float dt) {
        std::vector<ModeEvent> events;
        if (!Active() || Ended() || dt <= 0.0f) return events;
        time += dt;

        if (phase == ModePhase::Countdown) {
            if (time >= cfg.infectionDelaySec) {
                phase = ModePhase::Playing;
                PickFirstInfected(events);
            }
        } else if (kind == ModeKind::Domination) {
            TickDomination(dt, events);
        } else if (kind == ModeKind::Infection) {
            // Survivor score trickle: +10 per 10 s survived.
            for (ModePlayer& p : players) {
                if (p.infected || !p.alive) continue;
                p.survivalScoreBank += dt;
                if (p.survivalScoreBank >= 10.0f) {
                    p.survivalScoreBank -= 10.0f;
                    p.score += 10;
                }
            }
        }

        // Respawn timers (session bodies follow RespawnReady).
        for (ModePlayer& p : players) {
            if (!p.alive && p.respawnAt >= 0.0f &&
                time >= p.respawnAt) {
                p.respawnAt = -1.0f;
                ModeEvent ev;
                ev.type = ModeEvent::Type::RespawnReady;
                ev.actor = p.id;
                ev.team = p.team;
                events.push_back(ev);
            }
        }

        if (!Ended() && time >= cfg.timeLimitSec)
            EndByTime(events);
        return events;
    }

    // ---- results ---------------------------------------------------
    bool LocalWon(uint32_t localId) const {
        const ModePlayer* local = Player(localId);
        if (!local || !Ended() || winnerTeam < 0) return false;
        if (kind == ModeKind::GunGame) return winnerId == localId;
        return local->team == winnerTeam;
    }
    // 1 = won. Team modes / Infection: 1 or 2 (draw = 1 for both,
    // Headline says DRAW). Gun Game: ladder rank.
    int LocalPlacement(uint32_t localId) const {
        const ModePlayer* local = Player(localId);
        if (!local) return 1;
        if (kind == ModeKind::GunGame) {
            int rank = 1;
            for (const ModePlayer& p : players) {
                if (p.id == localId) continue;
                if (p.stage > local->stage ||
                    (p.stage == local->stage &&
                     (p.kills > local->kills ||
                      (p.kills == local->kills &&
                       p.deaths < local->deaths))))
                    ++rank;
            }
            return rank;
        }
        if (winnerTeam < 0) return 1; // draw / undecided (quit)
        return local->team == winnerTeam ? 1 : 2;
    }
    int TotalPlacements() const {
        return kind == ModeKind::GunGame
                   ? std::max(1, int(players.size()))
                   : 2;
    }
    std::string Headline(uint32_t localId,
                         bool quitEarly = false) const {
        char buf[128];
        const ModePlayer* local = Player(localId);
        const char* name = ModeKindName(kind);
        if (quitEarly && !Ended()) {
            std::snprintf(buf, sizeof(buf), "%s - LEFT EARLY", name);
            return buf;
        }
        if (!Ended()) {
            std::snprintf(buf, sizeof(buf), "%s", name);
            return buf;
        }
        if (winnerTeam < 0) {
            std::snprintf(buf, sizeof(buf), "DRAW - %s", name);
            return buf;
        }
        const bool won = LocalWon(localId);
        switch (kind) {
            case ModeKind::TeamDeathmatch:
            case ModeKind::Domination:
                std::snprintf(buf, sizeof(buf), "%s - %s %d - %d",
                              won ? "VICTORY" : "DEFEAT", name,
                              TeamScoreInt(local ? local->team : 0),
                              TeamScoreInt(local && local->team == 0
                                               ? 1
                                               : 0));
                break;
            case ModeKind::GunGame: {
                const ModePlayer* winner = Player(winnerId);
                std::snprintf(buf, sizeof(buf), "%s - %s WINS",
                              won ? "VICTORY" : "DEFEAT",
                              winner ? winner->name.c_str() : "?");
                break;
            }
            case ModeKind::Infection:
                std::snprintf(buf, sizeof(buf), "%s - %s",
                              won ? "VICTORY" : "DEFEAT",
                              winnerTeam == 0
                                  ? "SURVIVORS HELD OUT"
                                  : "EVERYONE INFECTED");
                break;
            default:
                std::snprintf(buf, sizeof(buf), "%s", name);
                break;
        }
        return buf;
    }
    // Score/objective lines for the results card.
    std::vector<std::string> SummaryLines(uint32_t localId) const {
        std::vector<std::string> out;
        char buf[160];
        const ModePlayer* local = Player(localId);
        switch (kind) {
            case ModeKind::TeamDeathmatch:
                std::snprintf(buf, sizeof(buf),
                              "YOUR TEAM %d - ENEMY %d (FIRST TO %d)",
                              TeamScoreInt(local ? local->team : 0),
                              TeamScoreInt(local && local->team == 0
                                               ? 1
                                               : 0),
                              cfg.scoreLimit);
                out.push_back(buf);
                break;
            case ModeKind::Domination:
                std::snprintf(buf, sizeof(buf),
                              "YOUR TEAM %d - ENEMY %d (FIRST TO %d)  "
                              "POINTS HELD %d - %d",
                              TeamScoreInt(local ? local->team : 0),
                              TeamScoreInt(local && local->team == 0
                                               ? 1
                                               : 0),
                              cfg.scoreLimit,
                              PointsHeld(local ? local->team : 0),
                              PointsHeld(local && local->team == 0
                                             ? 1
                                             : 0));
                out.push_back(buf);
                break;
            case ModeKind::GunGame:
                if (local) {
                    std::snprintf(buf, sizeof(buf),
                                  "STAGE %d/%zu - %s",
                                  local->stage + 1,
                                  cfg.gunLadder.size(),
                                  StageOf(localId).name);
                    out.push_back(buf);
                }
                break;
            case ModeKind::Infection:
                std::snprintf(buf, sizeof(buf),
                              "SURVIVORS %d - INFECTED %d",
                              SurvivorCount(), InfectedCount());
                out.push_back(buf);
                if (local) {
                    std::snprintf(buf, sizeof(buf), "%s",
                                  local->infected
                                      ? "YOU WERE INFECTED"
                                      : "YOU SURVIVED");
                    out.push_back(buf);
                }
                break;
            default:
                break;
        }
        if (!endReason.empty() && Ended())
            out.push_back(endReason);
        return out;
    }
    // Full scoreboard, best first (team modes group by team).
    std::vector<std::string> ScoreboardLines(
        uint32_t localId) const {
        std::vector<const ModePlayer*> rows;
        for (const ModePlayer& p : players) rows.push_back(&p);
        std::stable_sort(rows.begin(), rows.end(),
                         [this](const ModePlayer* a,
                                const ModePlayer* b) {
                             if (IsTeamMode(kind) &&
                                 a->team != b->team)
                                 return a->team < b->team;
                             if (kind == ModeKind::GunGame &&
                                 a->stage != b->stage)
                                 return a->stage > b->stage;
                             if (a->score != b->score)
                                 return a->score > b->score;
                             if (a->kills != b->kills)
                                 return a->kills > b->kills;
                             return a->deaths < b->deaths;
                         });
        std::vector<std::string> out;
        char buf[192];
        int lastTeam = -99;
        for (const ModePlayer* p : rows) {
            if (IsTeamMode(kind) && p->team != lastTeam) {
                lastTeam = p->team;
                const ModePlayer* local = Player(localId);
                std::snprintf(buf, sizeof(buf), "%s - %d",
                              local && p->team == local->team
                                  ? "YOUR TEAM"
                                  : "ENEMY TEAM",
                              TeamScoreInt(p->team));
                out.push_back(buf);
            }
            const char* you = p->id == localId ? " (YOU)" : "";
            switch (kind) {
                case ModeKind::Domination:
                    std::snprintf(buf, sizeof(buf),
                                  "%s%s  %d K / %d D  %d CAP  %d PTS",
                                  p->name.c_str(), you, p->kills,
                                  p->deaths, p->captures, p->score);
                    break;
                case ModeKind::GunGame:
                    std::snprintf(buf, sizeof(buf),
                                  "%s%s  STAGE %d %s  %d K / %d D",
                                  p->name.c_str(), you, p->stage + 1,
                                  cfg.gunLadder[size_t(std::clamp(
                                                    p->stage, 0,
                                                    int(cfg.gunLadder
                                                            .size()) -
                                                        1))]
                                      .name,
                                  p->kills, p->deaths);
                    break;
                case ModeKind::Infection:
                    std::snprintf(buf, sizeof(buf),
                                  "%s%s  %s  %d K  %d INFECTED  %d PTS",
                                  p->name.c_str(), you,
                                  p->infected ? "INFECTED" : "SURVIVOR",
                                  p->kills, p->infections, p->score);
                    break;
                default:
                    std::snprintf(buf, sizeof(buf),
                                  "%s%s  %d K / %d D  %d PTS",
                                  p->name.c_str(), you, p->kills,
                                  p->deaths, p->score);
                    break;
            }
            out.push_back(buf);
        }
        return out;
    }

    // ---- HUD ---------------------------------------------------------
    // Top-centre lines for the in-match HUD (session draws them).
    std::vector<std::string> HudLines(uint32_t localId) const {
        std::vector<std::string> out;
        if (!Active()) return out;
        char buf[192];
        const ModePlayer* local = Player(localId);
        const std::string clock = FormatModeClock(TimeRemaining());
        switch (kind) {
            case ModeKind::TeamDeathmatch: {
                int mine = TeamScoreInt(local ? local->team : 0);
                int theirs = TeamScoreInt(
                    local && local->team == 0 ? 1 : 0);
                std::snprintf(buf, sizeof(buf),
                              "TDM  YOU %d - %d ENEMY  (FIRST TO %d)  %s",
                              mine, theirs, cfg.scoreLimit,
                              clock.c_str());
                out.push_back(buf);
                break;
            }
            case ModeKind::Domination: {
                int mine = TeamScoreInt(local ? local->team : 0);
                int theirs = TeamScoreInt(
                    local && local->team == 0 ? 1 : 0);
                std::string flags;
                for (const CapturePoint& cp : points) {
                    if (!flags.empty()) flags += "  ";
                    flags += cp.label;
                    flags += ":";
                    if (cp.contested)
                        flags += "FIGHT";
                    else if (cp.owner < 0)
                        flags += cp.capturingTeam >= 0 ? "..." : "-";
                    else
                        flags +=
                            (local && cp.owner == local->team)
                                ? "YOURS"
                                : "ENEMY";
                    if (cp.capturingTeam >= 0 && !cp.contested) {
                        char pct[16];
                        std::snprintf(pct, sizeof(pct), " %d%%",
                                      int(cp.Progress01() * 100.0f));
                        flags += pct;
                    }
                }
                std::snprintf(buf, sizeof(buf),
                              "DOMINATION  YOU %d - %d ENEMY  "
                              "(FIRST TO %d)  %s",
                              mine, theirs, cfg.scoreLimit,
                              clock.c_str());
                out.push_back(buf);
                out.push_back(flags);
                break;
            }
            case ModeKind::GunGame: {
                const ModePlayer* leader = GunGameLeader();
                std::snprintf(buf, sizeof(buf),
                              "GUN GAME  STAGE %d/%zu %s  LEADER %s  %s",
                              local ? local->stage + 1 : 1,
                              cfg.gunLadder.size(),
                              StageOf(localId).name,
                              leader ? leader->name.c_str() : "-",
                              clock.c_str());
                out.push_back(buf);
                if (local && MeleeOnly(localId))
                    out.push_back("KNIFE OUT - ONE KILL WINS");
                break;
            }
            case ModeKind::Infection: {
                if (phase == ModePhase::Countdown) {
                    std::snprintf(
                        buf, sizeof(buf),
                        "INFECTION IN %s - FIND A SPOT TO HOLD",
                        FormatModeClock(cfg.infectionDelaySec - time)
                            .c_str());
                    out.push_back(buf);
                } else {
                    std::snprintf(buf, sizeof(buf),
                                  "INFECTION  SURVIVORS %d  INFECTED %d"
                                  "  %s",
                                  SurvivorCount(), InfectedCount(),
                                  clock.c_str());
                    out.push_back(buf);
                    out.push_back(local && local->infected
                                      ? "YOU ARE INFECTED - HUNT THE "
                                        "SURVIVORS (MELEE)"
                                      : "SURVIVE UNTIL THE CLOCK RUNS "
                                        "OUT");
                }
                break;
            }
            default:
                break;
        }
        if (local) {
            if (!local->alive && local->respawnAt >= 0.0f &&
                !Ended()) {
                std::snprintf(buf, sizeof(buf), "RESPAWN IN %.0f",
                              double(std::ceil(local->respawnAt -
                                               time)));
                out.push_back(buf);
            } else if (time < local->protectedUntil) {
                out.push_back("SPAWN PROTECTION");
            }
            std::snprintf(buf, sizeof(buf), "%d K / %d D  %d PTS",
                          local->kills, local->deaths, local->score);
            out.push_back(buf);
        }
        if (Ended()) out.push_back(Headline(localId));
        return out;
    }

private:
    uint32_t rngState_ = 0x9E3779B9u;
    float Rand01() {
        uint32_t x = rngState_;
        x ^= x << 13;
        x ^= x >> 17;
        x ^= x << 5;
        rngState_ = x;
        return float(x >> 8) * (1.0f / 16777216.0f);
    }

    void EndMatch(std::vector<ModeEvent>& events,
                  const std::string& reason) {
        if (Ended()) return;
        phase = ModePhase::Ended;
        endReason = reason;
        ModeEvent ev;
        ev.type = ModeEvent::Type::MatchEnded;
        ev.team = winnerTeam;
        ev.actor = winnerId;
        ev.text = reason;
        events.push_back(ev);
    }
    void CheckScoreLimit(std::vector<ModeEvent>& events) {
        for (int t = 0; t < 2; ++t) {
            if (teamScore[t] >= float(cfg.scoreLimit)) {
                winnerTeam = t;
                EndMatch(events, "SCORE LIMIT REACHED");
                return;
            }
        }
    }
    void CheckInfectionEnd(std::vector<ModeEvent>& events) {
        if (kind != ModeKind::Infection || Ended()) return;
        if (SurvivorCount() <= 0 && !players.empty()) {
            winnerTeam = 1;
            EndMatch(events, "EVERYONE INFECTED");
        }
    }
    void EndByTime(std::vector<ModeEvent>& events) {
        switch (kind) {
            case ModeKind::TeamDeathmatch:
            case ModeKind::Domination:
                winnerTeam = teamScore[0] > teamScore[1]   ? 0
                             : teamScore[1] > teamScore[0] ? 1
                                                           : -1;
                break;
            case ModeKind::GunGame: {
                const ModePlayer* leader = GunGameLeader();
                // Tie on stage + kills at the top = draw.
                int tied = 0;
                if (leader)
                    for (const ModePlayer& p : players)
                        if (p.stage == leader->stage &&
                            p.kills == leader->kills)
                            ++tied;
                if (leader && tied == 1) {
                    winnerId = leader->id;
                    winnerTeam = leader->team;
                } else {
                    winnerTeam = -1;
                }
                break;
            }
            case ModeKind::Infection:
                // Clock ran out with survivors up: they held.
                winnerTeam = SurvivorCount() > 0 ? 0 : 1;
                break;
            default:
                winnerTeam = -1;
                break;
        }
        EndMatch(events, "TIME LIMIT");
    }

    void PickFirstInfected(std::vector<ModeEvent>& events) {
        std::vector<ModePlayer*> alive;
        for (ModePlayer& p : players)
            if (p.alive && !p.infected) alive.push_back(&p);
        int want = std::min(cfg.initialInfected,
                            std::max(0, int(alive.size()) - 1));
        for (int i = 0; i < want && !alive.empty(); ++i) {
            size_t idx = size_t(Rand01() * float(alive.size())) %
                         alive.size();
            ModePlayer* pick = alive[idx];
            alive.erase(alive.begin() + int(idx));
            pick->infected = true;
            pick->team = 1;
            ModeEvent ev;
            ev.type = ModeEvent::Type::FirstInfected;
            ev.actor = pick->id;
            ev.victim = pick->id;
            ev.team = 1;
            ev.text = pick->name + " IS INFECTED";
            events.push_back(ev);
        }
        CheckInfectionEnd(events);
    }

    void TickDomination(float dt, std::vector<ModeEvent>& events) {
        for (size_t i = 0; i < points.size(); ++i) {
            CapturePoint& cp = points[i];
            cp.occupants[0] = cp.occupants[1] = 0;
            for (const ModePlayer& p : players) {
                if (!p.alive || (p.team != 0 && p.team != 1))
                    continue;
                Vec3 d = p.position - cp.position;
                d.z = 0.0f;
                if (d.Length() <= cp.radius)
                    cp.occupants[p.team]++;
            }
            cp.contested =
                cp.occupants[0] > 0 && cp.occupants[1] > 0;
            cp.capturingTeam = -1;
            if (!cp.contested) {
                int team = cp.occupants[0] > 0   ? 0
                           : cp.occupants[1] > 0 ? 1
                                                 : -1;
                if (team >= 0 && cp.owner != team) {
                    cp.capturingTeam = team;
                    // More bodies capture faster (diminishing).
                    float rate = (1.0f / cfg.captureTimeSec) *
                                 (1.0f + 0.5f * float(std::min(
                                                     cp.occupants[team],
                                                     4) -
                                                 1));
                    float dir = team == 0 ? 1.0f : -1.0f;
                    float before = cp.progress;
                    cp.progress =
                        Clamp(cp.progress + dir * rate * dt, -1.0f,
                              1.0f);
                    // Neutralize on crossing zero.
                    if (cp.owner >= 0 &&
                        ((before > 0.0f && cp.progress <= 0.0f) ||
                         (before < 0.0f && cp.progress >= 0.0f))) {
                        cp.owner = -1;
                        CreditPointTeam(team, cfg.neutralizeScore,
                                        false, i);
                        ModeEvent ev;
                        ev.type = ModeEvent::Type::Neutralized;
                        ev.team = team;
                        ev.pointIndex = int(i);
                        ev.text = std::string("POINT ") + cp.label +
                                  " NEUTRALIZED";
                        events.push_back(ev);
                    }
                    if ((team == 0 && cp.progress >= 1.0f) ||
                        (team == 1 && cp.progress <= -1.0f)) {
                        cp.owner = team;
                        cp.capturingTeam = -1;
                        CreditPointTeam(team, cfg.captureScore, true, i);
                        ModeEvent ev;
                        ev.type = ModeEvent::Type::Captured;
                        ev.team = team;
                        ev.pointIndex = int(i);
                        ev.text = std::string("POINT ") + cp.label +
                                  " CAPTURED";
                        events.push_back(ev);
                    }
                } else if (team >= 0 && cp.owner == team) {
                    // Owners standing on their point repair the
                    // meter back to full.
                    float dir = team == 0 ? 1.0f : -1.0f;
                    cp.progress = Clamp(
                        cp.progress + dir * dt / cfg.captureTimeSec,
                        -1.0f, 1.0f);
                }
            }
            if (cp.owner == 0 || cp.owner == 1)
                teamScore[cp.owner] +=
                    cfg.scorePerPointSec * dt;
        }
        CheckScoreLimit(events);
    }
    // Personal score (+ capture credit) to the team members
    // standing on the point when it flipped.
    void CreditPointTeam(int team, int score, bool capture,
                         size_t pointIndex) {
        const CapturePoint& cp = points[pointIndex];
        for (ModePlayer& p : players) {
            if (!p.alive || p.team != team) continue;
            Vec3 d = p.position - cp.position;
            d.z = 0.0f;
            if (d.Length() <= cp.radius) {
                p.score += score;
                if (capture) p.captures++;
            }
        }
    }
};

} // namespace ne::game
