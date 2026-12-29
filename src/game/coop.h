// coop.h - co-op campaign over LAN: the host runs one shared
// CampaignRun (game/campaign.h) for a party of up to 4, joiners
// spawn in mid-mission at the party's checkpoint, objectives and
// checkpoints are shared (anyone reaching / collecting / killing
// counts for everyone), and downed players are revived by a
// teammate channel (game/squad.h) instead of respawning solo.
//
// Authority model: CoopCampaign lives on the host only. The host
// feeds it every player's frame (position / interact / revive
// held) each tick, reports kills/collects/downs from its damage
// layer, and consumes CoopEvents (spawn this joiner here, teleport
// the party to the checkpoint, banner text, wave spawns passed
// through from CampaignRun). Joiners never run this: they receive
// CoopSnapshot text over the net mode-state channel
// (net/session.h Msg::ModeState) and render the shared
// objective HUD from it; their inputs already reach the host
// through the normal LAN input path, the host's NetServer
// squad layer replicates downed/revive body state in snapshots,
// and enemy bot bodies replicate in snapshots too (v7) with
// joiner hits returning as BotHit messages.
// This layer owns the mission rules on top of that transport.
//
// Death rules (CoD/PUBG co-op): lethal damage downs you while a
// teammate is up; a teammate holding interact next to you revives
// you (cfg.reviveTimeSec). Bleeding out (or being finished) makes
// you Dead: you spectate until the party reaches the next
// checkpoint/objective, which respawns you at the party. If the
// whole party is down/dead that is a team wipe: the shared
// checkpoint rollback runs (CampaignRun::PlayerDied, so difficulty
// respawn limits apply to wipes) and everyone respawns together
// at the checkpoint. A solo party of 1 wipes on death, exactly
// like the single-player campaign.
//
// Enemy scaling: each extra connected player grows wave sizes /
// eliminate targets (CampaignRun::SetEnemyCountScale) and the
// host multiplies bot health/damage by EnemyScale(). Joining or
// leaving mid-mission rescales future waves only.
//
// Header-only, headless-testable, deterministic. Spawns nothing,
// renders nothing, opens no sockets.
#pragma once
#include <core/math.h>
#include <game/campaign.h>
#include <game/squad.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <string>
#include <utility>
#include <vector>

namespace ne::game {

inline constexpr int kCoopMaxPlayers = 4;

struct CoopConfig {
    int maxPlayers = kCoopMaxPlayers; // party cap, clamped 1..4
    bool joinInProgress = true;       // late joiners spawn in
    float reviveTimeSec = 5.0f;       // co-op revive is faster
    float reviveRange = 2.6f;         // metres
    float reviveHealth = 40.0f;
    float bleedoutSec = 45.0f;        // downed -> dead
    float spawnProtectionSec = 3.0f;  // after (re)spawn
    float spawnRingRadius = 2.0f;     // party spawn ring (m)
    // Per extra connected player past the first.
    float enemyCountPerPlayer = 0.6f;  // +60% wave size each
    float enemyHealthPerPlayer = 0.25f;
    float enemyDamagePerPlayer = 0.10f;
    bool friendlyFire = false;
    void ClampAll() {
        maxPlayers = std::clamp(maxPlayers, 1, kCoopMaxPlayers);
        reviveTimeSec = Clamp(reviveTimeSec, 0.5f, 30.0f);
        reviveRange = Clamp(reviveRange, 0.5f, 10.0f);
        reviveHealth = Clamp(reviveHealth, 1.0f, 100.0f);
        bleedoutSec = Clamp(bleedoutSec, 5.0f, 300.0f);
        spawnProtectionSec = Clamp(spawnProtectionSec, 0.0f, 15.0f);
        spawnRingRadius = Clamp(spawnRingRadius, 0.0f, 10.0f);
        enemyCountPerPlayer = Clamp(enemyCountPerPlayer, 0.0f, 2.0f);
        enemyHealthPerPlayer = Clamp(enemyHealthPerPlayer, 0.0f, 2.0f);
        enemyDamagePerPlayer = Clamp(enemyDamagePerPlayer, 0.0f, 2.0f);
    }
};

enum class CoopPlayerState : uint8_t { Alive, Downed, Dead };
inline const char* CoopPlayerStateName(CoopPlayerState s) {
    switch (s) {
        case CoopPlayerState::Downed: return "downed";
        case CoopPlayerState::Dead: return "dead";
        default: return "alive";
    }
}

struct CoopPlayer {
    uint32_t id = 0;          // net player id (host local included)
    std::string name;
    int slot = -1;            // 0..3, stable while in the party
    bool isHost = false;
    bool connected = true;
    CoopPlayerState state = CoopPlayerState::Alive;
    Vec3 position{};
    float health = 100.0f;
    float bleedoutRemaining = 0.0f; // while Downed
    float spawnProtection = 0.0f;   // seconds left
    int kills = 0, deaths = 0, downs = 0, revives = 0, collects = 0;
    int joinedAtObjective = 0;
    bool Alive() const {
        return connected && state == CoopPlayerState::Alive;
    }
};

// One player's host-side frame: authoritative position plus the
// held buttons the mission rules read. The host builds these from
// NetServer entities + inputs (local player included).
struct CoopFrame {
    uint32_t id = 0;
    Vec3 position{};
    float health = 100.0f;
    bool interactHeld = false; // objective interact (in range: host)
    bool reviveHeld = false;   // hold-to-revive a downed teammate
    float speed = 0.0f;        // m/s, revive cancels while moving
};

struct CoopEvent {
    enum class Kind : uint8_t {
        PlayerJoined,    // spawn them at position
        PlayerLeft,
        PlayerDowned,
        PlayerRevived,   // otherId = reviver
        PlayerDied,      // bled out / finished; spectate now
        PlayerRespawned, // dead player back at the party/checkpoint
        TeamWiped,       // checkpoint rollback; respawn everyone
        CheckpointReached,
        ObjectiveStarted,
        ObjectiveCompleted,
        OptionalCompleted,
        WaveStarted,
        WaveCleared,
        SpawnBatch,      // host spawns spawnCount bots at position
        Banner,          // text only
        MissionComplete,
        MissionFailed,
    };
    Kind kind = Kind::Banner;
    uint32_t playerId = 0;
    uint32_t otherId = 0;
    int objectiveIndex = -1;
    int waveIndex = -1;
    int spawnCount = 0;
    int spawnElites = 0;
    Vec3 position{};
    std::string text;
};

struct CoopJoinResult {
    bool accepted = false;
    std::string reason;      // why not, when refused
    int slot = -1;
    Vec3 spawnPos{};         // checkpoint ring / next to the party
    int objectiveIndex = 0;  // shared objective they join into
    std::string objectiveTitle;
    bool rejoined = false;   // same id reclaiming its seat
};

struct CoopEnemyScale {
    float countMul = 1.0f;   // already inside CampaignRun
    float healthMul = 1.0f;  // host applies to spawned bots
    float damageMul = 1.0f;
};

// Joiner-side mirror of the shared mission, parsed from the host's
// mode-state text. Enough to load the right mission, show the
// shared objective/checkpoint and the party table; bodies come
// from normal LAN snapshots.
struct CoopSnapshot {
    bool valid = false;
    std::string missionId;
    std::string missionTitle;
    Difficulty difficulty = Difficulty::Regular;
    RunState runState = RunState::Idle;
    int objectiveIndex = 0;
    int objectiveCount = 0;
    std::string objectiveId;
    std::string objectiveTitle;
    std::string objectiveText; // "3 / 6", wave line, ...
    int checkpointObjective = 0;
    Vec3 checkpointPos{};
    int kills = 0, deaths = 0, respawnsLeft = -1;
    float timeSec = 0.0f;
    std::string banner;
    struct Row {
        uint32_t id = 0;
        int slot = -1;
        std::string name;
        CoopPlayerState state = CoopPlayerState::Alive;
        bool connected = true;
        float health = 100.0f;
        int kills = 0, revives = 0;
    };
    std::vector<Row> players;
    std::string HudLine() const {
        if (!valid) return "";
        char buf[256];
        std::snprintf(buf, sizeof(buf), "CO-OP %s (%s) - %s%s%s",
                      missionTitle.c_str(),
                      DifficultyName(difficulty),
                      objectiveTitle.c_str(),
                      objectiveText.empty() ? "" : "  ",
                      objectiveText.c_str());
        return buf;
    }
};

class CoopCampaign {
public:
    CoopConfig cfg;

    // Host starts the mission; the host player is party slot 0.
    bool Start(const MissionDef& def, Difficulty difficulty,
               uint32_t hostId, const std::string& hostName,
               Vec3 hostPos, CoopConfig config = CoopConfig{}) {
        cfg = config;
        cfg.ClampAll();
        players_.clear();
        events_.clear();
        banner_.clear();
        bannerTimer_ = 0.0f;
        squad_.Reset();
        squad_.cfg.reviveTimeSec = cfg.reviveTimeSec;
        squad_.cfg.reviveRange = cfg.reviveRange;
        squad_.cfg.reviveHealth = cfg.reviveHealth;
        squad_.cfg.bleedoutSec = cfg.bleedoutSec;
        if (!run_.Start(def, difficulty)) return false;
        CoopPlayer host;
        host.id = hostId;
        host.name = hostName.empty() ? "HOST" : hostName;
        host.slot = 0;
        host.isHost = true;
        host.position = hostPos;
        host.spawnProtection = cfg.spawnProtectionSec;
        players_.push_back(host);
        squad_.AddMember(hostId, host.name, MemberKind::Local, 0);
        SyncSquadMember(host);
        RescaleEnemies();
        DrainRunEvents(); // ObjectiveStarted -> CoopEvent
        SetBanner(def.title + " - CO-OP (" +
                  DifficultyName(difficulty) + ")");
        return true;
    }

    bool Active() const { return run_.state() == RunState::Active; }
    bool Finished() const {
        return run_.state() == RunState::Complete ||
               run_.state() == RunState::Failed;
    }
    const CampaignRun& run() const { return run_; }
    const std::vector<CoopPlayer>& players() const { return players_; }
    const CoopPlayer* Player(uint32_t id) const {
        for (const CoopPlayer& p : players_)
            if (p.id == id) return &p;
        return nullptr;
    }
    int ConnectedCount() const {
        int n = 0;
        for (const CoopPlayer& p : players_)
            if (p.connected) ++n;
        return n;
    }
    int AliveCount() const {
        int n = 0;
        for (const CoopPlayer& p : players_)
            if (p.Alive()) ++n;
        return n;
    }
    CoopEnemyScale EnemyScale() const {
        const float extra =
            float(std::max(0, ConnectedCount() - 1));
        CoopEnemyScale s;
        s.countMul = 1.0f + cfg.enemyCountPerPlayer * extra;
        s.healthMul = 1.0f + cfg.enemyHealthPerPlayer * extra;
        s.damageMul = 1.0f + cfg.enemyDamagePerPlayer * extra;
        return s;
    }
    std::string Banner() const {
        return bannerTimer_ > 0.0f ? banner_ : std::string();
    }
    float ReviveProgress01() const {
        return squad_.ReviveProgress01();
    }
    uint32_t ReviveTargetId() const { return squad_.ReviveTargetId(); }
    uint32_t ReviveReviverId() const {
        return squad_.ReviveReviverId();
    }

    // A LAN player joins (or rejoins with the same id after a
    // drop). Accepted joiners spawn at the shared checkpoint ring,
    // or next to a living teammate when the party has pushed past
    // the checkpoint objective, so they land in the action rather
    // than replaying cleared ground. Refused when the party is
    // full, the mission is over, or join-in-progress is off and
    // the first objective is already done.
    CoopJoinResult Join(uint32_t id, const std::string& name) {
        CoopJoinResult out;
        if (run_.state() == RunState::Idle) {
            out.reason = "no mission running";
            return out;
        }
        if (Finished()) {
            out.reason = "mission already finished";
            return out;
        }
        if (CoopPlayer* existing = MutablePlayer(id)) {
            if (!existing->connected &&
                ConnectedCount() >= cfg.maxPlayers) {
                out.reason = "co-op party is full (" +
                             std::to_string(cfg.maxPlayers) + ")";
                return out;
            }
            existing->connected = true;
            existing->name = name.empty() ? existing->name : name;
            if (existing->state == CoopPlayerState::Dead)
                RespawnAtParty(*existing, "rejoined");
            existing->spawnProtection = cfg.spawnProtectionSec;
            squad_.AddMember(id, existing->name, MemberKind::Lan,
                             existing->slot);
            SyncSquadMember(*existing);
            out.accepted = true;
            out.rejoined = true;
            out.slot = existing->slot;
            out.spawnPos = existing->position;
            FillJoinObjective(out);
            RescaleEnemies();
            PushEvent({CoopEvent::Kind::PlayerJoined, id, 0,
                       run_.objectiveIndex(), -1, 0, 0,
                       existing->position,
                       existing->name + " rejoined the mission"});
            SetBanner(existing->name + " rejoined");
            return out;
        }
        if (ConnectedCount() >= cfg.maxPlayers) {
            out.reason = "co-op party is full (" +
                         std::to_string(cfg.maxPlayers) + ")";
            return out;
        }
        if (!cfg.joinInProgress && run_.objectiveIndex() > 0) {
            out.reason = "join in progress is off for this mission";
            return out;
        }
        int slot = -1;
        for (int s = 0; s < cfg.maxPlayers; ++s) {
            bool taken = false;
            for (const CoopPlayer& p : players_)
                if (p.connected && p.slot == s) taken = true;
            if (!taken) { slot = s; break; }
        }
        if (slot < 0) {
            out.reason = "co-op party is full";
            return out;
        }
        CoopPlayer p;
        p.id = id;
        p.name = name.empty() ? "PLAYER" : name;
        p.slot = slot;
        p.position = JoinSpawnPos(slot);
        p.spawnProtection = cfg.spawnProtectionSec;
        p.joinedAtObjective = run_.objectiveIndex();
        players_.push_back(p);
        squad_.AddMember(id, p.name, MemberKind::Lan, slot);
        SyncSquadMember(players_.back());
        out.accepted = true;
        out.slot = slot;
        out.spawnPos = p.position;
        FillJoinObjective(out);
        RescaleEnemies();
        PushEvent({CoopEvent::Kind::PlayerJoined, id, 0,
                   run_.objectiveIndex(), -1, 0, 0, p.position,
                   p.name + " joined the mission"});
        SetBanner(p.name + " joined - " + out.objectiveTitle);
        return out;
    }

    // Disconnect: the seat (slot/stats) is kept for a same-id
    // rejoin; the body stops counting for objectives/revives. If
    // that leaves nobody up, the wipe rules run.
    void Leave(uint32_t id) {
        CoopPlayer* p = MutablePlayer(id);
        if (!p || !p->connected) return;
        p->connected = false;
        if (squad_.ReviveActive() &&
            (squad_.ReviveReviverId() == id ||
             squad_.ReviveTargetId() == id))
            squad_.CancelRevive(squad_.ReviveReviverId());
        squad_.RemoveMember(id);
        PushEvent({CoopEvent::Kind::PlayerLeft, id, 0,
                   run_.objectiveIndex(), -1, 0, 0, p->position,
                   p->name + " left the mission"});
        SetBanner(p->name + " left");
        RescaleEnemies();
        CheckWipe();
    }

    // ---- host gameplay reports ------------------------------------
    void NotifyKill(uint32_t killerId, bool headshot = false) {
        if (!Active()) return;
        if (CoopPlayer* p = MutablePlayer(killerId)) p->kills += 1;
        run_.NotifyKill(headshot);
        DrainRunEvents();
    }
    void NotifyCollect(uint32_t playerId, int amount = 1,
                       bool countMain = true,
                       bool countOptional = true) {
        if (!Active()) return;
        if (CoopPlayer* p = MutablePlayer(playerId))
            p->collects += std::max(0, amount);
        run_.NotifyCollect(amount, countMain, countOptional);
        DrainRunEvents();
    }
    void NotifyShots(int fired, int hit) { run_.NotifyShots(fired, hit); }
    void DamageEscort(float amount) {
        run_.DamageEscort(amount);
        DrainRunEvents();
    }
    void DamageDefendPoint(float amount) {
        run_.DamageDefendPoint(amount);
        DrainRunEvents();
    }
    void Abandon() {
        run_.Abandon();
        DrainRunEvents();
    }

    // Lethal damage to a player (host damage layer decided it was
    // lethal and friendly-fire rules already applied). Downs them
    // while a teammate is up, kills them otherwise; a wipe rolls
    // the party back to the shared checkpoint.
    void PlayerLethalDamage(uint32_t id) {
        CoopPlayer* p = MutablePlayer(id);
        if (!p || !p->connected || !Active()) return;
        if (p->state != CoopPlayerState::Alive) {
            // Finished while downed.
            if (p->state == CoopPlayerState::Downed) KillPlayer(*p);
            return;
        }
        if (p->spawnProtection > 0.0f) return;
        bool teammateUp = false;
        for (const CoopPlayer& o : players_)
            if (o.id != id && o.Alive()) teammateUp = true;
        p->health = 0.0f;
        if (teammateUp) {
            p->state = CoopPlayerState::Downed;
            p->bleedoutRemaining = cfg.bleedoutSec;
            p->downs += 1;
            SyncSquadMember(*p);
            PushEvent({CoopEvent::Kind::PlayerDowned, id, 0,
                       run_.objectiveIndex(), -1, 0, 0, p->position,
                       p->name + " is down - revive them!"});
            SetBanner(p->name + " DOWN - hold interact to revive");
        } else {
            KillPlayer(*p);
        }
        CheckWipe();
    }

    // ---- per-frame (host) ------------------------------------------
    void Tick(float dt, const std::vector<CoopFrame>& frames) {
        if (dt <= 0.0f) return;
        bannerTimer_ = std::max(0.0f, bannerTimer_ - dt);
        if (!Active()) return;
        // Sync authoritative bodies into the party table.
        for (const CoopFrame& f : frames) {
            CoopPlayer* p = MutablePlayer(f.id);
            if (!p || !p->connected) continue;
            p->position = f.position;
            if (p->state == CoopPlayerState::Alive)
                p->health = Clamp(f.health, 0.0f, 100.0f);
            SyncSquadMember(*p);
        }
        for (CoopPlayer& p : players_)
            p.spawnProtection =
                std::max(0.0f, p.spawnProtection - dt);
        // Bleedout.
        for (CoopPlayer& p : players_) {
            if (!p.connected || p.state != CoopPlayerState::Downed)
                continue;
            p.bleedoutRemaining -= dt;
            if (p.bleedoutRemaining <= 0.0f) {
                p.bleedoutRemaining = 0.0f;
                KillPlayer(p);
            }
        }
        if (CheckWipe()) return; // rollback consumed this tick
        // Revive channel: a living player holding revive next to a
        // downed teammate. One channel at a time (squad.h rules:
        // movement / distance / state change interrupts).
        TickRevive(dt, frames);
        // Shared objective interact: holders in range add progress;
        // extra hands help with diminishing returns (sqrt), so a
        // 4-stack is ~2x, not 4x.
        int holders = 0;
        for (const CoopFrame& f : frames) {
            const CoopPlayer* p = Player(f.id);
            if (p && p->Alive() && f.interactHeld) holders += 1;
        }
        if (holders > 0)
            run_.AddInteractProgress(
                dt * std::sqrt(float(holders)), true);
        // Shared objectives from every alive player's position.
        std::vector<Vec3> positions;
        for (const CoopPlayer& p : players_)
            if (p.Alive()) positions.push_back(p.position);
        run_.TickMulti(dt, positions);
        DrainRunEvents();
    }

    std::vector<CoopEvent> DrainEvents() {
        std::vector<CoopEvent> out;
        out.swap(events_);
        return out;
    }

    HudState BuildHud(uint32_t localId) const {
        const CoopPlayer* p = Player(localId);
        return run_.BuildHud(p ? p->position : run_.checkpointPos());
    }
    // Party + objective lines for the host HUD / results.
    std::vector<std::string> HudLines(uint32_t localId) const {
        std::vector<std::string> lines;
        CoopSnapshot snap = Snapshot();
        lines.push_back(snap.HudLine());
        for (const CoopPlayer& p : players_) {
            char buf[160];
            std::snprintf(
                buf, sizeof(buf), "%d %s%s - %s %.0f HP, %d kills, "
                "%d revives",
                p.slot + 1, p.name.c_str(),
                p.id == localId ? " (you)" : "",
                p.connected ? CoopPlayerStateName(p.state)
                            : "disconnected",
                double(p.health), p.kills, p.revives);
            lines.push_back(buf);
        }
        return lines;
    }
    // End-of-mission party scoreboard (shared stats + per player).
    std::string ResultsText() const {
        std::string out = run_.def().title + " - " +
            (run_.state() == RunState::Complete ? "COMPLETE"
             : run_.state() == RunState::Failed ? "FAILED"
                                                : "IN PROGRESS") +
            " (" + DifficultyName(run_.difficulty()) + ")\n";
        char buf[192];
        std::snprintf(buf, sizeof(buf),
                      "Team: %d kills, %d wipes/deaths, %.0f s\n",
                      run_.stats().kills, run_.stats().deaths,
                      double(run_.stats().timeSec));
        out += buf;
        for (const CoopPlayer& p : players_) {
            std::snprintf(buf, sizeof(buf),
                          "%s: %d kills, %d revives, %d downs, "
                          "%d deaths\n",
                          p.name.c_str(), p.kills, p.revives, p.downs,
                          p.deaths);
            out += buf;
        }
        return out;
    }

    CoopSnapshot Snapshot() const {
        CoopSnapshot snap;
        if (run_.state() == RunState::Idle) return snap;
        snap.valid = true;
        snap.missionId = run_.def().id;
        snap.missionTitle = run_.def().title;
        snap.difficulty = run_.difficulty();
        snap.runState = run_.state();
        snap.objectiveIndex = run_.objectiveIndex();
        snap.objectiveCount = int(run_.def().objectives.size());
        if (const ObjectiveDef* cur = run_.currentObjective()) {
            snap.objectiveId = cur->id;
            snap.objectiveTitle = cur->title;
        }
        Vec3 at = run_.checkpointPos();
        for (const CoopPlayer& p : players_)
            if (p.Alive()) { at = p.position; break; }
        HudState hud = run_.BuildHud(at);
        snap.objectiveText = hud.waveText.empty()
                                 ? hud.objectiveText
                                 : hud.objectiveText + "  " +
                                       hud.waveText;
        snap.checkpointObjective = run_.checkpointObjective();
        snap.checkpointPos = run_.checkpointPos();
        snap.kills = run_.stats().kills;
        snap.deaths = run_.stats().deaths;
        snap.respawnsLeft = run_.respawnsLeft();
        snap.timeSec = run_.stats().timeSec;
        snap.banner = Banner();
        for (const CoopPlayer& p : players_) {
            CoopSnapshot::Row row;
            row.id = p.id;
            row.slot = p.slot;
            row.name = p.name;
            row.state = p.state;
            row.connected = p.connected;
            row.health = p.health;
            row.kills = p.kills;
            row.revives = p.revives;
            snap.players.push_back(row);
        }
        return snap;
    }

    // Mode-state wire text (one line, '|'-separated, names/titles
    // sanitised of separators). Kept under the session's 900-byte
    // mode-state cap for a full party.
    std::string SerializeSnapshot() const {
        CoopSnapshot s = Snapshot();
        if (!s.valid) return "";
        char buf[512];
        std::snprintf(
            buf, sizeof(buf),
            "coop|1|%s|%d|%d|%d|%d|%d|%.1f,%.1f,%.1f|%d|%d|%d|%.0f|"
            "%s|%s|%s|%s",
            Clean(s.missionId).c_str(), int(s.difficulty),
            int(s.runState), s.objectiveIndex, s.objectiveCount,
            s.checkpointObjective, double(s.checkpointPos.x),
            double(s.checkpointPos.y), double(s.checkpointPos.z),
            s.kills, s.deaths, s.respawnsLeft, double(s.timeSec),
            Clean(s.missionTitle).c_str(),
            Clean(s.objectiveTitle).c_str(),
            Clean(s.objectiveText).c_str(), Clean(s.banner).c_str());
        std::string out = buf;
        for (const CoopSnapshot::Row& r : s.players) {
            std::snprintf(buf, sizeof(buf), "|p:%u,%d,%d,%d,%.0f,%d,%d,%s",
                          r.id, r.slot, int(r.state),
                          r.connected ? 1 : 0, double(r.health),
                          r.kills, r.revives, Clean(r.name).c_str());
            out += buf;
        }
        return out;
    }
    static bool ParseSnapshot(const std::string& text,
                              CoopSnapshot& out) {
        out = CoopSnapshot{};
        std::vector<std::string> f = Split(text, '|');
        if (f.size() < 17 || f[0] != "coop" || f[1] != "1")
            return false;
        out.missionId = f[2];
        out.difficulty = ClampDifficulty(std::atoi(f[3].c_str()));
        int rs = std::atoi(f[4].c_str());
        if (rs < 0 || rs > int(RunState::Failed)) return false;
        out.runState = RunState(rs);
        out.objectiveIndex = std::atoi(f[5].c_str());
        out.objectiveCount = std::atoi(f[6].c_str());
        out.checkpointObjective = std::atoi(f[7].c_str());
        std::vector<std::string> pos = Split(f[8], ',');
        if (pos.size() != 3) return false;
        out.checkpointPos = {float(std::atof(pos[0].c_str())),
                             float(std::atof(pos[1].c_str())),
                             float(std::atof(pos[2].c_str()))};
        out.kills = std::atoi(f[9].c_str());
        out.deaths = std::atoi(f[10].c_str());
        out.respawnsLeft = std::atoi(f[11].c_str());
        out.timeSec = float(std::atof(f[12].c_str()));
        out.missionTitle = f[13];
        out.objectiveTitle = f[14];
        out.objectiveText = f[15];
        out.banner = f[16];
        for (size_t i = 17; i < f.size(); ++i) {
            if (f[i].rfind("p:", 0) != 0) continue;
            std::vector<std::string> r = Split(f[i].substr(2), ',');
            if (r.size() < 8) continue;
            CoopSnapshot::Row row;
            row.id = uint32_t(std::strtoul(r[0].c_str(), nullptr, 10));
            row.slot = std::atoi(r[1].c_str());
            int st = std::atoi(r[2].c_str());
            row.state = st == 1 ? CoopPlayerState::Downed
                        : st == 2 ? CoopPlayerState::Dead
                                  : CoopPlayerState::Alive;
            row.connected = r[3] != "0";
            row.health = float(std::atof(r[4].c_str()));
            row.kills = std::atoi(r[5].c_str());
            row.revives = std::atoi(r[6].c_str());
            row.name = r[7];
            out.players.push_back(row);
        }
        out.valid = !out.missionId.empty();
        return out.valid;
    }

private:
    CampaignRun run_;
    SquadParty squad_;
    std::vector<CoopPlayer> players_;
    std::vector<CoopEvent> events_;
    std::string banner_;
    float bannerTimer_ = 0.0f;

    static std::string Clean(const std::string& in) {
        std::string out;
        for (char c : in) {
            if (c == '|' || c == ',' || c == '\n' || c == '\r')
                out += ' ';
            else if ((unsigned char)c >= 32 && (unsigned char)c < 127)
                out += c;
            if (out.size() >= 64) break;
        }
        return out;
    }
    static std::vector<std::string> Split(const std::string& text,
                                          char sep) {
        std::vector<std::string> out;
        size_t at = 0;
        while (true) {
            size_t next = text.find(sep, at);
            out.push_back(text.substr(
                at, next == std::string::npos ? next : next - at));
            if (next == std::string::npos) break;
            at = next + 1;
        }
        return out;
    }
    CoopPlayer* MutablePlayer(uint32_t id) {
        for (CoopPlayer& p : players_)
            if (p.id == id) return &p;
        return nullptr;
    }
    void PushEvent(CoopEvent ev) {
        if (events_.size() >= 256) events_.erase(events_.begin());
        events_.push_back(std::move(ev));
    }
    void SetBanner(std::string text, float seconds = 3.5f) {
        banner_ = std::move(text);
        bannerTimer_ = seconds;
    }
    void FillJoinObjective(CoopJoinResult& out) const {
        out.objectiveIndex = run_.objectiveIndex();
        if (const ObjectiveDef* cur = run_.currentObjective())
            out.objectiveTitle = cur->title;
    }
    void RescaleEnemies() {
        run_.SetEnemyCountScale(EnemyScale().countMul);
    }
    Vec3 RingPos(Vec3 centre, int slot) const {
        float ang = float(slot) * (kPi * 0.5f);
        return centre + Vec3{std::cos(ang) * cfg.spawnRingRadius,
                             std::sin(ang) * cfg.spawnRingRadius, 0};
    }
    Vec3 JoinSpawnPos(int slot) const {
        // Past the checkpoint objective: drop in next to a living
        // teammate. Otherwise the shared checkpoint ring.
        if (run_.objectiveIndex() > run_.checkpointObjective())
            for (const CoopPlayer& p : players_)
                if (p.Alive()) return RingPos(p.position, slot);
        return RingPos(run_.checkpointPos(), slot);
    }
    void SyncSquadMember(const CoopPlayer& p) {
        MemberState state = p.state == CoopPlayerState::Downed
                                ? MemberState::Downed
                            : p.state == CoopPlayerState::Dead
                                ? MemberState::Dead
                                : MemberState::Alive;
        squad_.SyncMember(p.id, p.position, p.health, 100.0f, 0.0f,
                          state, p.connected,
                          p.state == CoopPlayerState::Downed
                              ? p.bleedoutRemaining
                              : -1.0f);
    }
    void KillPlayer(CoopPlayer& p) {
        if (p.state == CoopPlayerState::Dead) return;
        p.state = CoopPlayerState::Dead;
        p.health = 0.0f;
        p.bleedoutRemaining = 0.0f;
        p.deaths += 1;
        if (squad_.ReviveActive() &&
            squad_.ReviveTargetId() == p.id)
            squad_.CancelRevive(squad_.ReviveReviverId());
        SyncSquadMember(p);
        PushEvent({CoopEvent::Kind::PlayerDied, p.id, 0,
                   run_.objectiveIndex(), -1, 0, 0, p.position,
                   p.name + " died - back at the next checkpoint"});
        SetBanner(p.name + " died");
    }
    // Dead (not downed) players return when the party makes
    // progress: checkpoint reached or objective completed.
    void RespawnDeadAtParty(const char* why) {
        for (CoopPlayer& p : players_)
            if (p.connected && p.state == CoopPlayerState::Dead)
                RespawnAtParty(p, why);
    }
    void RespawnAtParty(CoopPlayer& p, const char* why) {
        p.state = CoopPlayerState::Alive;
        p.health = 100.0f * run_.params().checkpointHealFrac;
        p.bleedoutRemaining = 0.0f;
        p.spawnProtection = cfg.spawnProtectionSec;
        p.position = JoinSpawnPos(p.slot);
        SyncSquadMember(p);
        PushEvent({CoopEvent::Kind::PlayerRespawned, p.id, 0,
                   run_.objectiveIndex(), -1, 0, 0, p.position,
                   p.name + " respawned (" + why + ")"});
    }
    // Nobody up (all downed/dead/disconnected) with at least one
    // connected player: team wipe -> shared checkpoint rollback.
    // Returns true when a wipe was consumed.
    bool CheckWipe() {
        if (!Active() || ConnectedCount() == 0 || AliveCount() > 0)
            return false;
        // A lone downed player with disconnected teammates still
        // wipes: nobody can revive them.
        run_.PlayerDied(); // rollback + difficulty respawn budget
        PushEvent({CoopEvent::Kind::TeamWiped, 0, 0,
                   run_.objectiveIndex(), -1, 0, 0,
                   run_.checkpointPos(),
                   run_.state() == RunState::Failed
                       ? "Team wiped - no respawns left"
                       : "Team wiped - back to the checkpoint"});
        SetBanner(run_.state() == RunState::Failed
                      ? "TEAM WIPED - MISSION FAILED"
                      : "TEAM WIPED - CHECKPOINT",
                  4.5f);
        if (run_.state() == RunState::Active) {
            for (CoopPlayer& p : players_) {
                if (!p.connected) continue;
                p.state = CoopPlayerState::Alive;
                p.health =
                    100.0f * run_.params().checkpointHealFrac;
                p.bleedoutRemaining = 0.0f;
                p.spawnProtection = cfg.spawnProtectionSec;
                p.position = RingPos(run_.checkpointPos(), p.slot);
                SyncSquadMember(p);
                PushEvent({CoopEvent::Kind::PlayerRespawned, p.id, 0,
                           run_.objectiveIndex(), -1, 0, 0,
                           p.position,
                           p.name + " respawned at checkpoint"});
            }
        }
        DrainRunEvents();
        return true;
    }
    void TickRevive(float dt, const std::vector<CoopFrame>& frames) {
        if (!squad_.ReviveActive()) {
            for (const CoopFrame& f : frames) {
                if (!f.reviveHeld) continue;
                const CoopPlayer* reviver = Player(f.id);
                if (!reviver || !reviver->Alive()) continue;
                const SquadMember* target =
                    squad_.NearestDownedTeammate(f.id, cfg.reviveRange);
                if (target) {
                    squad_.StartRevive(f.id, target->id);
                    break;
                }
            }
        }
        if (!squad_.ReviveActive()) return;
        float speed = 0.0f;
        for (const CoopFrame& f : frames)
            if (f.id == squad_.ReviveReviverId()) speed = f.speed;
        const uint32_t targetId = squad_.ReviveTargetId();
        const uint32_t reviverId = squad_.ReviveReviverId();
        if (squad_.UpdateRevive(dt, speed) ==
            ReviveResult::Completed) {
            if (CoopPlayer* p = MutablePlayer(targetId)) {
                p->state = CoopPlayerState::Alive;
                p->health = cfg.reviveHealth;
                p->bleedoutRemaining = 0.0f;
                p->spawnProtection = cfg.spawnProtectionSec * 0.5f;
                SyncSquadMember(*p);
                if (CoopPlayer* r = MutablePlayer(reviverId))
                    r->revives += 1;
                PushEvent({CoopEvent::Kind::PlayerRevived, targetId,
                           reviverId, run_.objectiveIndex(), -1, 0, 0,
                           p->position,
                           p->name + " revived"});
                SetBanner(p->name + " is back up");
            }
        }
        squad_.DrainEvents(); // mirrored by CoopEvents above
    }
    // CampaignRun events -> CoopEvents (+ dead-player respawn on
    // party progress, banners).
    void DrainRunEvents() {
        for (const RunEvent& e : run_.DrainEvents()) {
            CoopEvent out;
            out.objectiveIndex = e.objectiveIndex;
            out.waveIndex = e.waveIndex;
            out.spawnCount = e.spawnCount;
            out.spawnElites = e.spawnElites;
            out.position = e.position;
            out.text = e.text;
            using K = RunEvent::Kind;
            switch (e.kind) {
                case K::ObjectiveStarted:
                    out.kind = CoopEvent::Kind::ObjectiveStarted;
                    SetBanner(e.text);
                    break;
                case K::ObjectiveCompleted:
                    out.kind = CoopEvent::Kind::ObjectiveCompleted;
                    SetBanner(e.text);
                    RespawnDeadAtParty("objective complete");
                    break;
                case K::OptionalCompleted:
                    out.kind = CoopEvent::Kind::OptionalCompleted;
                    break;
                case K::CheckpointReached:
                    out.kind = CoopEvent::Kind::CheckpointReached;
                    SetBanner("CHECKPOINT REACHED");
                    RespawnDeadAtParty("checkpoint");
                    break;
                case K::WaveStarted:
                    out.kind = CoopEvent::Kind::WaveStarted;
                    SetBanner(e.text + " INCOMING");
                    break;
                case K::WaveCleared:
                    out.kind = CoopEvent::Kind::WaveCleared;
                    break;
                case K::SpawnBatch:
                    out.kind = CoopEvent::Kind::SpawnBatch;
                    break;
                case K::MissionComplete:
                    out.kind = CoopEvent::Kind::MissionComplete;
                    SetBanner(e.text, 6.0f);
                    break;
                case K::MissionFailed:
                    out.kind = CoopEvent::Kind::MissionFailed;
                    SetBanner("MISSION FAILED - " + e.text, 6.0f);
                    break;
                case K::PlayerRespawned:
                    continue; // CheckWipe emits per-player respawns
                case K::EscortWaiting:
                case K::EscortMoving:
                    out.kind = CoopEvent::Kind::Banner;
                    break;
            }
            PushEvent(out);
        }
    }
};

} // namespace ne::game
