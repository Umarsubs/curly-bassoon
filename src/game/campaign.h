// campaign.h - single-player story campaign: a chain of missions
// with sequential + optional objectives (reach / eliminate /
// collect / interact / escort / defend / survive-waves / extract),
// checkpoints with respawn rollback, difficulty tiers that scale
// enemies and rewards, and first-clear / higher-difficulty /
// repeat reward rules.
//
// Co-op (game/coop.h) drives the same run on the LAN host with
// TickMulti(): every alive player's position feeds the shared
// objective (anyone reaching/extracting counts, the escort follows
// whoever is close), and SetEnemyCountScale() grows wave sizes /
// eliminate targets with party size. Solo Tick() is TickMulti with
// one position, behaviour unchanged.
//
// Header-only like gamemode.h / modes.h / training.h. The lobby
// owns the mission-select screen and CampaignProgress (persisted
// in profile.txt, app/profile.h); the host (app/map_app) runs a
// mission by driving CampaignRun: Tick() each frame with the
// player position, NotifyKill()/NotifyCollect()/... as gameplay
// happens, and consuming RunEvents (spawn this wave, checkpoint
// reached, objective complete...) to spawn bots / show banners.
// CampaignRun itself spawns nothing and renders nothing.
#pragma once
#include <core/math.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <map>
#include <string>
#include <vector>

namespace ne::game {

// ---- difficulty -----------------------------------------------------------
// CoD-style tiers. One preset scales every combat/reward knob so
// the host never hard-codes per-difficulty numbers.
enum class Difficulty : uint8_t { Recruit, Regular, Hardened, Veteran };
inline constexpr int kDifficultyCount = 4;

inline const char* DifficultyName(Difficulty d) {
    switch (d) {
        case Difficulty::Recruit: return "Recruit";
        case Difficulty::Hardened: return "Hardened";
        case Difficulty::Veteran: return "Veteran";
        default: return "Regular";
    }
}
inline const char* DifficultyConfigName(Difficulty d) {
    switch (d) {
        case Difficulty::Recruit: return "recruit";
        case Difficulty::Hardened: return "hardened";
        case Difficulty::Veteran: return "veteran";
        default: return "regular";
    }
}
// "recruit|regular|hardened|veteran" (+ easy/normal/hard aliases,
// case-insensitive). Unknown text keeps the fallback.
inline Difficulty ParseDifficulty(const std::string& text,
                                  Difficulty fallback = Difficulty::Regular) {
    std::string t;
    for (char c : text) t += (char)std::tolower((unsigned char)c);
    if (t == "recruit" || t == "easy" || t == "0") return Difficulty::Recruit;
    if (t == "regular" || t == "normal" || t == "1") return Difficulty::Regular;
    if (t == "hardened" || t == "hard" || t == "2") return Difficulty::Hardened;
    if (t == "veteran" || t == "3") return Difficulty::Veteran;
    return fallback;
}
inline Difficulty NextDifficulty(Difficulty d) {
    return Difficulty((int(d) + 1) % kDifficultyCount);
}
inline Difficulty ClampDifficulty(int v) {
    return Difficulty(std::clamp(v, 0, kDifficultyCount - 1));
}

struct DifficultyParams {
    float enemyHealthMul = 1.0f;
    float enemyDamageMul = 1.0f;   // damage dealt to player/escort/defend
    float enemyAccuracyMul = 1.0f; // host bot aim error divides by this
    float enemyReactionMul = 1.0f; // host bot reaction delay divides by this
    float enemyCountMul = 1.0f;    // wave sizes / eliminate targets
    float rewardMul = 1.0f;        // BP / XP / G-coin payout
    float scoreMul = 1.0f;
    int maxRespawns = -1;          // -1 = unlimited checkpoint respawns
    float checkpointHealFrac = 1.0f; // player health restored on respawn
};
inline DifficultyParams ParamsFor(Difficulty d) {
    switch (d) {
        case Difficulty::Recruit:
            return {0.7f, 0.5f, 0.6f, 0.6f, 0.8f, 0.7f, 0.7f, -1, 1.0f};
        case Difficulty::Hardened:
            return {1.35f, 1.5f, 1.3f, 1.3f, 1.25f, 1.6f, 1.6f, 5, 0.75f};
        case Difficulty::Veteran:
            return {1.8f, 2.2f, 1.6f, 1.6f, 1.5f, 2.5f, 2.5f, 3, 0.5f};
        default: // Regular: the authored tuning
            return {1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f, -1, 1.0f};
    }
}

// ---- mission definitions --------------------------------------------------
enum class ObjectiveKind : uint8_t {
    Reach,        // get within radius of position
    Eliminate,    // kill targetCount enemies
    Collect,      // pick up targetCount items (host reports each)
    Interact,     // hold interact at position for durationSec
    Escort,       // escortee walks waypoints; keep it alive
    Defend,       // hold position for durationSec against waves
    SurviveWaves, // clear every wave in waves[]
    Extract,      // reach the extraction point (final objective)
};
inline const char* ObjectiveKindName(ObjectiveKind k) {
    switch (k) {
        case ObjectiveKind::Reach: return "Reach";
        case ObjectiveKind::Eliminate: return "Eliminate";
        case ObjectiveKind::Collect: return "Collect";
        case ObjectiveKind::Interact: return "Interact";
        case ObjectiveKind::Escort: return "Escort";
        case ObjectiveKind::Defend: return "Defend";
        case ObjectiveKind::SurviveWaves: return "Survive";
        case ObjectiveKind::Extract: return "Extract";
    }
    return "Objective";
}

// One enemy wave for Defend / SurviveWaves / escort ambushes.
// Counts are authored at Regular and scaled by enemyCountMul.
struct WaveDef {
    int enemies = 4;
    int elites = 0;          // of enemies, how many are elite bots
    float spawnIntervalSec = 1.5f; // pacing between spawn batches
    int spawnBatch = 2;      // enemies per batch
    float delayBeforeSec = 3.0f;   // intermission before this wave
};

struct ObjectiveDef {
    std::string id;
    std::string title;       // HUD line, e.g. "Reach the relay tower"
    std::string description; // briefing / detail line
    ObjectiveKind kind = ObjectiveKind::Reach;
    Vec3 position{};         // marker / defend point / interact spot
    float radius = 8.0f;     // reach/extract/interact trigger radius (m)
    int targetCount = 1;     // Eliminate / Collect
    float durationSec = 0.0f; // Interact hold / Defend hold time
    float timeLimitSec = 0.0f; // 0 = no limit; expiry fails the mission
    bool checkpointAfter = false; // completing saves a respawn point
    // Escort: path the escortee walks (position = start). It only
    // advances while the player is within escortFollowRadius, so
    // the player cannot run ahead and leave it to die off-screen.
    std::vector<Vec3> waypoints;
    float escortSpeed = 3.2f;       // m/s
    float escortHealth = 600.0f;
    float escortFollowRadius = 30.0f;
    // Defend: health of the thing being defended.
    float defendHealth = 1000.0f;
    // Defend / SurviveWaves / Escort ambush waves. For Escort the
    // waves trigger at evenly spaced path fractions.
    std::vector<WaveDef> waves;
    int bonusBp = 0; // optional objectives: extra BP on completion
};

struct MissionRewards {
    int bp = 1000;
    int xp = 300;
    int gcoin = 0;
    std::string itemDefId; // first-clear cosmetic (catalog id), may be ""
    std::string title;     // first-clear profile title, may be ""
};

struct MissionDef {
    std::string id;
    int chapter = 1;
    std::string title;
    std::string briefing;
    std::string mapId = "erangel"; // lobby MapInfo id
    std::uint32_t seed = 1337;     // terrain seed for the mission map
    int recommendedLevel = 1;
    float parTimeSec = 600.0f;     // star/score benchmark
    std::string unlockAfter;       // previous mission id, "" = always open
    std::vector<ObjectiveDef> objectives;         // sequential, all required
    std::vector<ObjectiveDef> optionalObjectives; // parallel, bonus only
    MissionRewards rewards;
};

// The shipped campaign: six missions, one chain. Positions are
// map-local meters around the drop area; the host snaps markers
// to terrain height. Every objective kind appears at least once.
inline const std::vector<MissionDef>& CampaignCatalog() {
    static const std::vector<MissionDef> catalog = [] {
        std::vector<MissionDef> out;
        auto obj = [](const char* id, const char* title, ObjectiveKind kind) {
            ObjectiveDef o;
            o.id = id; o.title = title; o.kind = kind;
            return o;
        };
        {   // 1 - tutorial-flavoured opener
            MissionDef m;
            m.id = "c1_first_drop"; m.chapter = 1;
            m.title = "First Drop";
            m.briefing = "You dropped alone behind the line. Reach the "
                         "relay tower, clear its guards and pull the "
                         "flight recorder before extraction.";
            m.mapId = "erangel"; m.seed = 101; m.recommendedLevel = 1;
            m.parTimeSec = 420; m.rewards = {800, 250, 0, "", ""};
            auto a = obj("reach_tower", "Reach the relay tower",
                         ObjectiveKind::Reach);
            a.position = {120, 40, 0}; a.radius = 12;
            a.description = "Move to the marked relay tower.";
            // Checkpoint before the guards: dying on objective 2
            // must not replay Reach at the tower (which instantly
            // re-spawned the guard ring on top of the player).
            a.checkpointAfter = true;
            auto b = obj("clear_guards", "Clear the tower guards",
                         ObjectiveKind::Eliminate);
            b.position = {120, 40, 0}; b.targetCount = 6;
            b.checkpointAfter = true;
            auto c = obj("recorder", "Recover the flight recorder",
                         ObjectiveKind::Collect);
            c.position = {126, 34, 0}; c.targetCount = 1;
            auto d = obj("extract", "Reach the extraction point",
                         ObjectiveKind::Extract);
            d.position = {-60, -80, 0}; d.radius = 10;
            d.timeLimitSec = 180;
            d.description = "Extraction window closes in 3:00.";
            m.objectives = {a, b, c, d};
            auto opt = obj("opt_caches", "Loot supply caches",
                           ObjectiveKind::Collect);
            opt.targetCount = 3; opt.bonusBp = 300;
            m.optionalObjectives = {opt};
            out.push_back(m);
        }
        {   // 2 - interact under pressure
            MissionDef m;
            m.id = "c2_dead_air"; m.chapter = 2;
            m.title = "Dead Air";
            m.briefing = "The desert relay is dark. Restore power, "
                         "hold the uplink while it syncs, then get out "
                         "before the patrols converge.";
            m.mapId = "miramar"; m.seed = 202; m.recommendedLevel = 3;
            m.parTimeSec = 540; m.unlockAfter = "c1_first_drop";
            m.rewards = {1200, 400, 0, "head_desert_hood", ""};
            auto a = obj("reach_relay", "Reach the desert relay",
                         ObjectiveKind::Reach);
            a.position = {200, -60, 0}; a.radius = 14;
            auto b = obj("restore_power", "Restore relay power",
                         ObjectiveKind::Interact);
            b.position = {200, -60, 0}; b.radius = 6; b.durationSec = 8;
            b.checkpointAfter = true;
            b.description = "Hold interact on the generator.";
            auto c = obj("hold_uplink", "Defend the uplink",
                         ObjectiveKind::Defend);
            c.position = {200, -60, 0}; c.durationSec = 90;
            c.defendHealth = 800;
            c.waves = {{5, 0, 2.0f, 2, 5.0f}, {7, 1, 1.8f, 2, 8.0f}};
            c.checkpointAfter = true;
            auto d = obj("extract", "Reach the extraction point",
                         ObjectiveKind::Extract);
            d.position = {40, 160, 0}; d.radius = 10;
            m.objectives = {a, b, c, d};
            auto opt = obj("opt_patrol", "Eliminate patrols",
                           ObjectiveKind::Eliminate);
            opt.targetCount = 12; opt.bonusBp = 400;
            m.optionalObjectives = {opt};
            out.push_back(m);
        }
        {   // 3 - escort
            MissionDef m;
            m.id = "c3_slow_convoy"; m.chapter = 3;
            m.title = "Slow Convoy";
            m.briefing = "A medic truck is crawling through the jungle "
                         "with wounded aboard. Walk it to the field "
                         "hospital and keep it rolling.";
            m.mapId = "sanhok"; m.seed = 303; m.recommendedLevel = 5;
            m.parTimeSec = 660; m.unlockAfter = "c2_dead_air";
            m.rewards = {1600, 550, 10, "backpack_medic", ""};
            auto a = obj("meet_convoy", "Meet the medic truck",
                         ObjectiveKind::Reach);
            a.position = {-140, 0, 0}; a.radius = 12;
            a.checkpointAfter = true;
            auto b = obj("escort_truck", "Escort the medic truck",
                         ObjectiveKind::Escort);
            b.position = {-140, 0, 0};
            b.waypoints = {{-40, 30, 0}, {60, -20, 0}, {170, 40, 0}};
            b.escortSpeed = 3.0f; b.escortHealth = 900;
            b.waves = {{4, 0, 2.0f, 2, 0.0f}, {6, 1, 1.8f, 2, 0.0f}};
            b.checkpointAfter = true;
            b.description = "The truck only moves while you stay close.";
            auto c = obj("clear_hospital", "Clear the field hospital",
                         ObjectiveKind::Eliminate);
            c.position = {170, 40, 0}; c.targetCount = 8;
            auto d = obj("extract", "Reach the extraction point",
                         ObjectiveKind::Extract);
            d.position = {230, -60, 0}; d.radius = 10;
            m.objectives = {a, b, c, d};
            auto opt = obj("opt_supplies", "Collect medical supplies",
                           ObjectiveKind::Collect);
            opt.targetCount = 4; opt.bonusBp = 500;
            m.optionalObjectives = {opt};
            out.push_back(m);
        }
        {   // 4 - waves
            MissionDef m;
            m.id = "c4_whiteout"; m.chapter = 4;
            m.title = "Whiteout";
            m.briefing = "Snowed in at the weather station with the "
                         "only working radio. Survive the night waves "
                         "until the storm breaks.";
            m.mapId = "vikendi"; m.seed = 404; m.recommendedLevel = 8;
            m.parTimeSec = 600; m.unlockAfter = "c3_slow_convoy";
            m.rewards = {2000, 700, 15, "torso_arctic", ""};
            auto a = obj("reach_station", "Reach the weather station",
                         ObjectiveKind::Reach);
            a.position = {0, 120, 0}; a.radius = 14;
            a.checkpointAfter = true;
            auto b = obj("survive", "Survive the night",
                         ObjectiveKind::SurviveWaves);
            b.position = {0, 120, 0};
            b.waves = {{5, 0, 2.0f, 2, 6.0f},
                       {7, 1, 1.8f, 2, 10.0f},
                       {9, 2, 1.5f, 3, 10.0f}};
            b.checkpointAfter = true;
            auto c = obj("extract", "Reach the extraction point",
                         ObjectiveKind::Extract);
            c.position = {-160, -40, 0}; c.radius = 10;
            c.timeLimitSec = 240;
            m.objectives = {a, b, c};
            auto opt = obj("opt_no_death", "Eliminate attackers",
                           ObjectiveKind::Eliminate);
            opt.targetCount = 25; opt.bonusBp = 600;
            m.optionalObjectives = {opt};
            out.push_back(m);
        }
        {   // 5 - defend + collect chain
            MissionDef m;
            m.id = "c5_broken_bridge"; m.chapter = 5;
            m.title = "Broken Bridge";
            m.briefing = "Engineers are rigging the bridge for "
                         "demolition. Gather the charges, then hold "
                         "the span until the fuse is lit.";
            m.mapId = "erangel"; m.seed = 505; m.recommendedLevel = 11;
            m.parTimeSec = 720; m.unlockAfter = "c4_whiteout";
            m.rewards = {2600, 900, 20, "head_spetsnaz", ""};
            auto a = obj("charges", "Collect demolition charges",
                         ObjectiveKind::Collect);
            a.position = {-80, 80, 0}; a.targetCount = 4;
            a.checkpointAfter = true;
            auto b = obj("plant", "Plant the charges",
                         ObjectiveKind::Interact);
            b.position = {0, 0, 0}; b.radius = 8; b.durationSec = 12;
            auto c = obj("hold_bridge", "Defend the bridge",
                         ObjectiveKind::Defend);
            c.position = {0, 0, 0}; c.durationSec = 120;
            c.defendHealth = 1200;
            c.waves = {{6, 1, 1.8f, 2, 5.0f},
                       {8, 2, 1.6f, 3, 8.0f},
                       {8, 2, 1.5f, 3, 8.0f}};
            c.checkpointAfter = true;
            auto d = obj("extract", "Cross the bridge and extract",
                         ObjectiveKind::Extract);
            d.position = {180, 0, 0}; d.radius = 10; d.timeLimitSec = 120;
            m.objectives = {a, b, c, d};
            auto opt = obj("opt_snipers", "Eliminate bridge snipers",
                           ObjectiveKind::Eliminate);
            opt.targetCount = 6; opt.bonusBp = 700;
            m.optionalObjectives = {opt};
            out.push_back(m);
        }
        {   // 6 - finale: escort into a last stand
            MissionDef m;
            m.id = "c6_last_light"; m.chapter = 6;
            m.title = "Last Light";
            m.briefing = "Walk the signal officer to the lighthouse, "
                         "light the beacon and hold it until the "
                         "fleet answers. This ends tonight.";
            m.mapId = "miramar"; m.seed = 606; m.recommendedLevel = 14;
            m.parTimeSec = 780; m.unlockAfter = "c5_broken_bridge";
            m.rewards = {4000, 1500, 50, "torso_crimson_coat",
                         "Last Light"};
            auto a = obj("escort_officer", "Escort the signal officer",
                         ObjectiveKind::Escort);
            a.position = {-200, -100, 0};
            a.waypoints = {{-80, -40, 0}, {40, 30, 0}, {150, 90, 0}};
            a.escortSpeed = 3.4f; a.escortHealth = 700;
            a.waves = {{5, 1, 1.8f, 2, 0.0f}, {7, 2, 1.6f, 3, 0.0f}};
            a.checkpointAfter = true;
            auto b = obj("light_beacon", "Light the beacon",
                         ObjectiveKind::Interact);
            b.position = {150, 90, 0}; b.radius = 6; b.durationSec = 10;
            auto c = obj("hold_beacon", "Defend the beacon",
                         ObjectiveKind::Defend);
            c.position = {150, 90, 0}; c.durationSec = 150;
            c.defendHealth = 1000;
            c.waves = {{7, 2, 1.6f, 3, 5.0f},
                       {9, 3, 1.4f, 3, 8.0f},
                       {11, 4, 1.2f, 4, 8.0f}};
            c.checkpointAfter = true;
            auto d = obj("extract", "Reach the extraction point",
                         ObjectiveKind::Extract);
            d.position = {240, 160, 0}; d.radius = 10;
            m.objectives = {a, b, c, d};
            auto opt = obj("opt_caches", "Loot supply caches",
                           ObjectiveKind::Collect);
            opt.targetCount = 5; opt.bonusBp = 1000;
            m.optionalObjectives = {opt};
            out.push_back(m);
        }
        return out;
    }();
    return catalog;
}
inline const MissionDef* FindMission(const std::string& id) {
    for (const MissionDef& m : CampaignCatalog())
        if (m.id == id) return &m;
    return nullptr;
}
// Structural sanity for authored/modded catalogs. Returns false
// and fills errors (one line each) on any problem.
inline bool ValidateCampaign(const std::vector<MissionDef>& catalog,
                             std::vector<std::string>* errors = nullptr) {
    auto fail = [&](const std::string& msg) {
        if (errors) errors->push_back(msg);
    };
    bool ok = true;
    for (size_t i = 0; i < catalog.size(); ++i) {
        const MissionDef& m = catalog[i];
        if (m.id.empty() || m.title.empty()) { fail("mission missing id/title"); ok = false; }
        for (size_t j = i + 1; j < catalog.size(); ++j)
            if (catalog[j].id == m.id) { fail("duplicate mission id " + m.id); ok = false; }
        if (!m.unlockAfter.empty()) {
            bool found = false;
            for (const MissionDef& o : catalog)
                if (o.id == m.unlockAfter) found = true;
            if (!found || m.unlockAfter == m.id) {
                fail(m.id + ": unlockAfter points nowhere"); ok = false;
            }
        }
        if (m.objectives.empty()) { fail(m.id + ": no objectives"); ok = false; }
        auto checkObj = [&](const ObjectiveDef& o, bool optional) {
            if (o.id.empty() || o.title.empty()) {
                fail(m.id + ": objective missing id/title"); ok = false;
            }
            if ((o.kind == ObjectiveKind::Eliminate ||
                 o.kind == ObjectiveKind::Collect) && o.targetCount <= 0) {
                fail(m.id + "/" + o.id + ": targetCount <= 0"); ok = false;
            }
            if ((o.kind == ObjectiveKind::Interact ||
                 o.kind == ObjectiveKind::Defend) && o.durationSec <= 0) {
                fail(m.id + "/" + o.id + ": durationSec <= 0"); ok = false;
            }
            if (o.kind == ObjectiveKind::Escort && o.waypoints.empty()) {
                fail(m.id + "/" + o.id + ": escort has no waypoints"); ok = false;
            }
            if (o.kind == ObjectiveKind::SurviveWaves && o.waves.empty()) {
                fail(m.id + "/" + o.id + ": survive has no waves"); ok = false;
            }
            if (optional && (o.kind == ObjectiveKind::Escort ||
                             o.kind == ObjectiveKind::Defend ||
                             o.kind == ObjectiveKind::SurviveWaves ||
                             o.kind == ObjectiveKind::Extract)) {
                fail(m.id + "/" + o.id + ": kind cannot be optional");
                ok = false;
            }
            for (const WaveDef& w : o.waves)
                if (w.enemies <= 0 || w.elites < 0 || w.elites > w.enemies) {
                    fail(m.id + "/" + o.id + ": bad wave counts"); ok = false;
                }
        };
        for (const ObjectiveDef& o : m.objectives) checkObj(o, false);
        for (const ObjectiveDef& o : m.optionalObjectives) checkObj(o, true);
        if (m.rewards.bp < 0 || m.rewards.xp < 0 || m.rewards.gcoin < 0) {
            fail(m.id + ": negative reward"); ok = false;
        }
    }
    return ok;
}

// ---- persistent progress --------------------------------------------------
struct MissionRecord {
    int bestDifficulty = -1;   // highest Difficulty completed, -1 = never
    float bestTimeSec = 0.0f;  // 0 = no completion yet
    int bestScore = 0;
    int completions = 0;
    // Bit per Difficulty whose full reward was already paid, so a
    // repeat at the same/lower tier pays the reduced rate while a
    // first clear on a harder tier pays full again.
    std::uint32_t rewardClaimedMask = 0;
    bool completed() const { return bestDifficulty >= 0; }
    bool claimedAt(Difficulty d) const {
        return (rewardClaimedMask >> int(d)) & 1u;
    }
    int stars(const MissionDef& def) const; // defined after scoring
};

struct CampaignProgress {
    std::map<std::string, MissionRecord> records; // by mission id
    Difficulty selectedDifficulty = Difficulty::Regular;

    const MissionRecord* record(const std::string& id) const {
        auto it = records.find(id);
        return it == records.end() ? nullptr : &it->second;
    }
    MissionRecord& recordFor(const std::string& id) { return records[id]; }
    bool isCompleted(const std::string& id) const {
        const MissionRecord* r = record(id);
        return r && r->completed();
    }
    // Chain rule: a mission opens when its unlockAfter mission has
    // been completed on any difficulty.
    bool isUnlocked(const MissionDef& def) const {
        return def.unlockAfter.empty() || isCompleted(def.unlockAfter);
    }
    int completedCount() const {
        int n = 0;
        for (const MissionDef& m : CampaignCatalog())
            if (isCompleted(m.id)) ++n;
        return n;
    }
    float completionFraction() const {
        const auto& cat = CampaignCatalog();
        return cat.empty() ? 0.0f
                           : float(completedCount()) / float(cat.size());
    }
    bool campaignComplete() const {
        return completedCount() == (int)CampaignCatalog().size();
    }
    // First unlocked-but-unfinished mission (the CONTINUE target),
    // or the last mission when the campaign is done; -1 if empty.
    int continueIndex() const {
        const auto& cat = CampaignCatalog();
        for (int i = 0; i < (int)cat.size(); ++i)
            if (isUnlocked(cat[size_t(i)]) && !isCompleted(cat[size_t(i)].id))
                return i;
        return cat.empty() ? -1 : (int)cat.size() - 1;
    }
    // Drop records for missions no longer in the catalog and clamp
    // hand-edited values (profile load).
    void sanitize() {
        for (auto it = records.begin(); it != records.end();) {
            if (!FindMission(it->first)) { it = records.erase(it); continue; }
            MissionRecord& r = it->second;
            r.bestDifficulty = std::clamp(r.bestDifficulty, -1,
                                          kDifficultyCount - 1);
            r.bestTimeSec = std::isfinite(r.bestTimeSec)
                                ? std::max(0.0f, r.bestTimeSec) : 0.0f;
            r.bestScore = std::max(0, r.bestScore);
            r.completions = std::max(0, r.completions);
            r.rewardClaimedMask &= (1u << kDifficultyCount) - 1u;
            if (r.completions == 0) { // inconsistent hand edit
                r.bestDifficulty = -1; r.bestTimeSec = 0; r.bestScore = 0;
                r.rewardClaimedMask = 0;
            }
            ++it;
        }
        selectedDifficulty = ClampDifficulty(int(selectedDifficulty));
    }
};

// ---- scoring + rewards ----------------------------------------------------
struct MissionStats {
    int kills = 0;
    int deaths = 0;        // checkpoint respawns used
    int headshots = 0;
    int shotsFired = 0;
    int shotsHit = 0;
    float timeSec = 0.0f;
    int objectivesDone = 0;
    int optionalDone = 0;
    float accuracy() const {
        return shotsFired > 0 ? float(shotsHit) / float(shotsFired) : 0.0f;
    }
};

// Score: objectives + kills + accuracy, time bonus under par,
// death penalty, all scaled by difficulty. Never negative.
inline int ComputeScore(const MissionDef& def, Difficulty diff,
                        const MissionStats& s) {
    float score = 1000.0f * float(s.objectivesDone) +
                  500.0f * float(s.optionalDone) +
                  100.0f * float(s.kills) +
                  50.0f * float(s.headshots) +
                  1000.0f * s.accuracy();
    if (def.parTimeSec > 0 && s.timeSec > 0 && s.timeSec < def.parTimeSec)
        score += 2000.0f * (1.0f - s.timeSec / def.parTimeSec);
    score -= 750.0f * float(s.deaths);
    score *= ParamsFor(diff).scoreMul;
    return std::max(0, (int)std::lround(score));
}
// 1 = completed, 2 = under par or no deaths, 3 = both (and the
// optional objective done when the mission has one).
inline int ComputeStars(const MissionDef& def, const MissionStats& s) {
    int stars = 1;
    const bool underPar = def.parTimeSec > 0 && s.timeSec > 0 &&
                          s.timeSec <= def.parTimeSec;
    const bool clean = s.deaths == 0;
    if (underPar || clean) stars = 2;
    if (underPar && clean &&
        (def.optionalObjectives.empty() ||
         s.optionalDone >= (int)def.optionalObjectives.size()))
        stars = 3;
    return stars;
}
inline const char* ScoreGrade(int score, const MissionDef& def) {
    // Rough per-mission scale: par score ~ objectives*1000 + 2000.
    float par = 1000.0f * float(def.objectives.size()) + 2000.0f;
    float f = par > 0 ? float(score) / par : 0.0f;
    if (f >= 1.4f) return "S";
    if (f >= 1.1f) return "A";
    if (f >= 0.8f) return "B";
    if (f >= 0.5f) return "C";
    return "D";
}
inline int MissionRecord::stars(const MissionDef& def) const {
    if (!completed()) return 0;
    MissionStats s;
    s.timeSec = bestTimeSec;
    s.objectivesDone = (int)def.objectives.size();
    // Best-run deaths/optionals are not stored; stars from the
    // record are the floor (time-based), the results screen shows
    // the exact stars of the run just finished.
    s.deaths = 1; // unknown: do not claim the clean-run star
    return ComputeStars(def, s);
}

struct RewardGrant {
    int bp = 0, xp = 0, gcoin = 0;
    std::string itemDefId; // first clear only
    std::string title;     // first clear only
    bool firstClear = false;
    bool newBestDifficulty = false;
    bool repeatRate = false; // reduced payout (already claimed here)
    int score = 0;
    int stars = 0;
    std::string summary() const {
        char buf[192];
        std::snprintf(buf, sizeof(buf), "+%d BP  +%d XP%s  Score %d (%s)",
                      bp, xp,
                      gcoin > 0 ? ("  +" + std::to_string(gcoin) + " G").c_str()
                                : "",
                      score, firstClear ? "first clear" : "repeat");
        return buf;
    }
};

// What completing `def` on `diff` pays given the record BEFORE
// this completion. Full (difficulty-scaled) payout the first
// time each difficulty tier is cleared; 25% BP/XP and no
// G-coin/item/title on repeats. Optional-objective bonus BP is
// added by the caller (it is per-run, not per-clear).
inline RewardGrant ComputeReward(const MissionDef& def, Difficulty diff,
                                 const MissionRecord& before,
                                 const MissionStats& stats) {
    RewardGrant g;
    const DifficultyParams p = ParamsFor(diff);
    g.firstClear = !before.completed();
    g.newBestDifficulty = int(diff) > before.bestDifficulty;
    g.repeatRate = before.claimedAt(diff);
    const float rate = g.repeatRate ? 0.25f : 1.0f;
    g.bp = (int)std::lround(def.rewards.bp * p.rewardMul * rate);
    g.xp = (int)std::lround(def.rewards.xp * p.rewardMul * rate);
    g.gcoin = g.repeatRate
                  ? 0
                  : (int)std::lround(def.rewards.gcoin * p.rewardMul);
    if (g.firstClear) {
        g.itemDefId = def.rewards.itemDefId;
        g.title = def.rewards.title;
    }
    g.score = ComputeScore(def, diff, stats);
    g.stars = ComputeStars(def, stats);
    return g;
}
// Fold a finished run into the record (after ComputeReward).
inline void ApplyCompletion(MissionRecord& record, Difficulty diff,
                            const MissionStats& stats, int score) {
    record.bestDifficulty = std::max(record.bestDifficulty, int(diff));
    if (record.bestTimeSec <= 0 || stats.timeSec < record.bestTimeSec)
        record.bestTimeSec = stats.timeSec;
    record.bestScore = std::max(record.bestScore, score);
    record.completions += 1;
    record.rewardClaimedMask |= 1u << int(diff);
}

// ---- runtime --------------------------------------------------------------
enum class RunState : uint8_t { Idle, Active, Paused, Complete, Failed };
enum class FailReason : uint8_t {
    None, EscortDied, DefendDestroyed, ObjectiveTimeout,
    OutOfRespawns, Abandoned
};
inline const char* FailReasonText(FailReason r) {
    switch (r) {
        case FailReason::EscortDied: return "The escort did not survive";
        case FailReason::DefendDestroyed: return "The objective was destroyed";
        case FailReason::ObjectiveTimeout: return "Objective failed - out of time";
        case FailReason::OutOfRespawns: return "No respawns left on this difficulty";
        case FailReason::Abandoned: return "Mission abandoned";
        default: return "";
    }
}

struct RunEvent {
    enum class Kind : uint8_t {
        ObjectiveStarted, ObjectiveCompleted, OptionalCompleted,
        CheckpointReached, WaveStarted, WaveCleared, SpawnBatch,
        EscortWaiting,   // player too far: escortee holding position
        EscortMoving,
        PlayerRespawned, // host teleports player to checkpointPos
        MissionComplete, MissionFailed
    };
    Kind kind = Kind::ObjectiveStarted;
    int objectiveIndex = -1; // main objective, -1 for optional/none
    std::string objectiveId;
    std::string text;        // banner text for the HUD
    int waveIndex = -1;
    int spawnCount = 0;      // SpawnBatch: bots for the host to spawn
    int spawnElites = 0;
    Vec3 position{};         // marker / spawn anchor / respawn point
};

// Runtime state of one objective (main or optional).
struct ObjectiveState {
    bool started = false;
    bool complete = false;
    int count = 0;            // Eliminate / Collect progress
    float progressSec = 0.0f; // Interact hold / Defend elapsed
    float elapsedSec = 0.0f;  // since objective start (time limit)
    // Waves (Defend / SurviveWaves / Escort ambushes)
    int waveIndex = -1;       // current wave, -1 = intermission/none yet
    int wavesCleared = 0;
    int waveAlive = 0;        // spawned and not yet killed
    int waveToSpawn = 0;      // queued spawns for the current wave
    int waveElitesToSpawn = 0;
    float waveTimer = 0.0f;   // intermission / spawn pacing countdown
    // Escort / defend vitals
    Vec3 escortPos{};
    int escortWaypoint = 0;
    float escortHealth = 0.0f;
    float escortPathDone = 0.0f;  // meters walked
    float escortPathTotal = 0.0f;
    bool escortWaiting = false;
    float defendHealth = 0.0f;
};

struct HudState {
    std::string objectiveTitle;
    std::string objectiveText;  // "3 / 6" style progress line
    std::string optionalText;   // first unfinished optional, may be ""
    Vec3 markerPos{};
    float markerDistance = -1.0f; // meters, -1 = no marker
    bool hasMarker = false;
    float timerSec = -1.0f;     // objective time limit remaining
    float escortHealthFrac = -1.0f;
    float defendHealthFrac = -1.0f;
    std::string waveText;       // "Wave 2/3 - 4 hostiles left"
    float objectiveFraction = 0.0f; // 0..1 progress of current objective
};

class CampaignRun {
public:
    // Begin a mission. The mission start is the first checkpoint.
    bool Start(const MissionDef& def, Difficulty difficulty) {
        if (def.objectives.empty()) return false;
        def_ = def;
        difficulty_ = difficulty;
        params_ = ParamsFor(difficulty);
        state_ = RunState::Active;
        failReason_ = FailReason::None;
        stats_ = MissionStats{};
        objectiveIndex_ = 0;
        states_.assign(def_.objectives.size(), ObjectiveState{});
        optionalStates_.assign(def_.optionalObjectives.size(),
                               ObjectiveState{});
        for (size_t i = 0; i < optionalStates_.size(); ++i)
            InitObjective(def_.optionalObjectives[i], optionalStates_[i]);
        InitObjective(def_.objectives[0], states_[0]);
        checkpointObjective_ = 0;
        checkpointPos_ = def_.objectives[0].position;
        SaveCheckpoint();
        pending_.clear();
        interactHeld_ = false;
        enemyCountScale_ = 1.0f;
        Emit(RunEvent::Kind::ObjectiveStarted, 0,
             def_.objectives[0].title);
        return true;
    }
    void Pause() { if (state_ == RunState::Active) state_ = RunState::Paused; }
    void Resume() { if (state_ == RunState::Paused) state_ = RunState::Active; }
    void Abandon() {
        if (state_ == RunState::Active || state_ == RunState::Paused)
            Fail(FailReason::Abandoned);
    }

    RunState state() const { return state_; }
    FailReason failReason() const { return failReason_; }
    const MissionDef& def() const { return def_; }
    Difficulty difficulty() const { return difficulty_; }
    const DifficultyParams& params() const { return params_; }
    const MissionStats& stats() const { return stats_; }
    int objectiveIndex() const { return objectiveIndex_; }
    const ObjectiveDef* currentObjective() const {
        if (objectiveIndex_ < 0 ||
            objectiveIndex_ >= (int)def_.objectives.size())
            return nullptr;
        return &def_.objectives[size_t(objectiveIndex_)];
    }
    const ObjectiveState* currentState() const {
        if (objectiveIndex_ < 0 ||
            objectiveIndex_ >= (int)states_.size())
            return nullptr;
        return &states_[size_t(objectiveIndex_)];
    }
    Vec3 checkpointPos() const { return checkpointPos_; }
    // Objective a checkpoint respawn restarts at (co-op joiners
    // spawn here; the shared checkpoint for the whole party).
    int checkpointObjective() const { return checkpointObjective_; }
    const std::vector<ObjectiveState>& objectiveStates() const {
        return states_;
    }
    const std::vector<ObjectiveState>& optionalStates() const {
        return optionalStates_;
    }
    // Co-op party scaling: multiplies wave sizes and Eliminate
    // targets on top of the difficulty params (1 = solo tuning).
    // Applies to waves/objectives started after the change; a wave
    // already spawning keeps its authored size so join/leave
    // mid-wave never strands the alive count.
    void SetEnemyCountScale(float scale) {
        enemyCountScale_ =
            std::isfinite(scale) ? Clamp(scale, 0.25f, 4.0f) : 1.0f;
    }
    float enemyCountScale() const { return enemyCountScale_; }
    int respawnsLeft() const {
        return params_.maxRespawns < 0
                   ? -1
                   : std::max(0, params_.maxRespawns - stats_.deaths);
    }
    // Optional-objective bonus BP earned this run (paid on success).
    int optionalBonusBp() const {
        int bp = 0;
        for (size_t i = 0; i < optionalStates_.size(); ++i)
            if (optionalStates_[i].complete)
                bp += def_.optionalObjectives[i].bonusBp;
        return (int)std::lround(bp * params_.rewardMul);
    }

    // Events since the last call (Start/Tick/Notify... queue them).
    std::vector<RunEvent> DrainEvents() {
        std::vector<RunEvent> out;
        out.swap(pending_);
        return out;
    }

    // ---- host gameplay reports -------------------------------------
    // One enemy died (any cause). Feeds Eliminate objectives,
    // optionals and the current wave's alive count.
    void NotifyKill(bool headshot = false) {
        if (state_ != RunState::Active) return;
        stats_.kills += 1;
        if (headshot) stats_.headshots += 1;
        if (ObjectiveState* s = CurrentMutable())
            if (s->waveAlive > 0) s->waveAlive -= 1;
        const ObjectiveDef* cur = currentObjective();
        if (cur && cur->kind == ObjectiveKind::Eliminate)
            AddCount(*cur, states_[size_t(objectiveIndex_)], false);
        for (size_t i = 0; i < def_.optionalObjectives.size(); ++i)
            if (def_.optionalObjectives[i].kind ==
                ObjectiveKind::Eliminate)
                AddCount(def_.optionalObjectives[i], optionalStates_[i],
                         true, (int)i);
        CheckWaveCleared();
    }
    // countMain/countOptional let the host tag physical items:
    // a supply cache (optional) must not also count as the flight
    // recorder (main), and vice versa. Defaults count both.
    void NotifyCollect(int amount = 1, bool countMain = true,
                       bool countOptional = true) {
        if (state_ != RunState::Active || amount <= 0) return;
        const ObjectiveDef* cur = currentObjective();
        if (countMain && cur && cur->kind == ObjectiveKind::Collect)
            AddCount(*cur, states_[size_t(objectiveIndex_)], false, amount);
        if (!countOptional) return;
        for (size_t i = 0; i < def_.optionalObjectives.size(); ++i)
            if (def_.optionalObjectives[i].kind == ObjectiveKind::Collect)
                AddCount(def_.optionalObjectives[i], optionalStates_[i],
                         true, (int)i, amount);
    }
    void NotifyShots(int fired, int hit) {
        stats_.shotsFired += std::max(0, fired);
        stats_.shotsHit += std::clamp(hit, 0, std::max(0, fired));
    }
    // Player is holding interact on the current Interact objective
    // (host checks range/input; dt is this frame's hold time).
    // suppressDecay: the host calls this in the same frame it
    // Ticks, so that Tick must not decay the frame just held.
    void AddInteractProgress(float dt, bool suppressDecay = false) {
        if (state_ != RunState::Active || dt <= 0) return;
        const ObjectiveDef* cur = currentObjective();
        if (!cur || cur->kind != ObjectiveKind::Interact) return;
        ObjectiveState& s = states_[size_t(objectiveIndex_)];
        if (suppressDecay) interactHeld_ = true;
        s.progressSec = std::min(cur->durationSec, s.progressSec + dt);
        if (s.progressSec >= cur->durationSec) CompleteCurrent();
    }
    // Damage to the escortee / defended point (already scaled by
    // the host with params().enemyDamageMul if it wants that).
    void DamageEscort(float amount) {
        if (state_ != RunState::Active || amount <= 0) return;
        const ObjectiveDef* cur = currentObjective();
        if (!cur || cur->kind != ObjectiveKind::Escort) return;
        ObjectiveState& s = states_[size_t(objectiveIndex_)];
        s.escortHealth -= amount;
        if (s.escortHealth <= 0) { s.escortHealth = 0; Fail(FailReason::EscortDied); }
    }
    void DamageDefendPoint(float amount) {
        if (state_ != RunState::Active || amount <= 0) return;
        const ObjectiveDef* cur = currentObjective();
        if (!cur || cur->kind != ObjectiveKind::Defend) return;
        ObjectiveState& s = states_[size_t(objectiveIndex_)];
        s.defendHealth -= amount;
        if (s.defendHealth <= 0) {
            s.defendHealth = 0;
            Fail(FailReason::DefendDestroyed);
        }
    }
    // Player died: respawn at the last checkpoint, rolling the
    // current objective back to its checkpoint snapshot (wave
    // alive counts reset; the host despawns leftover bots on the
    // PlayerRespawned event). Stats (kills/time/deaths) keep
    // accumulating. Out of respawns = mission failed.
    void PlayerDied() {
        if (state_ != RunState::Active) return;
        stats_.deaths += 1;
        if (params_.maxRespawns >= 0 &&
            stats_.deaths > params_.maxRespawns) {
            Fail(FailReason::OutOfRespawns);
            return;
        }
        objectiveIndex_ = checkpointObjective_;
        states_ = checkpointStates_;
        optionalStates_ = checkpointOptionalStates_;
        // Objective counters roll back with the snapshot (kills /
        // time / deaths above do not), so re-completing an
        // objective after respawn never double-counts it.
        stats_.objectivesDone = 0;
        for (const ObjectiveState& os : states_)
            if (os.complete) stats_.objectivesDone += 1;
        stats_.optionalDone = 0;
        for (const ObjectiveState& os : optionalStates_)
            if (os.complete) stats_.optionalDone += 1;
        // The checkpoint objective restarts fresh from its snapshot;
        // re-emit its start so the HUD/banner refresh.
        Emit(RunEvent::Kind::PlayerRespawned, objectiveIndex_,
             "Checkpoint reached", checkpointPos_);
        if (const ObjectiveDef* cur = currentObjective())
            Emit(RunEvent::Kind::ObjectiveStarted, objectiveIndex_,
                 cur->title);
    }

    // ---- per-frame ---------------------------------------------------
    void Tick(float dt, Vec3 playerPos) {
        TickMulti(dt, &playerPos, 1);
    }
    // Co-op shared objectives: `positions` = every alive, connected
    // player's position. Reach/Extract/optional-Reach complete when
    // ANY player is in radius; the escort moves while ANY player is
    // within its follow radius (nearest player drives it). Timers,
    // waves and defend progress advance once, not per player. An
    // empty list still advances timers/waves (whole party downed:
    // the mission clock and waves do not pause for a wipe).
    void TickMulti(float dt, const Vec3* positions, int count) {
        if (state_ != RunState::Active || dt <= 0) return;
        if (!positions || count < 0) count = 0;
        stats_.timeSec += dt;
        const ObjectiveDef* cur = currentObjective();
        if (!cur) return;
        ObjectiveState& s = states_[size_t(objectiveIndex_)];
        s.elapsedSec += dt;
        if (cur->timeLimitSec > 0 && s.elapsedSec > cur->timeLimitSec) {
            Fail(FailReason::ObjectiveTimeout);
            return;
        }
        auto anyWithin = [&](Vec3 at, float radius) {
            for (int i = 0; i < count; ++i)
                if (Distance2D(positions[i], at) <= radius) return true;
            return false;
        };
        // Optional Reach objectives complete in parallel.
        for (size_t i = 0; i < def_.optionalObjectives.size(); ++i) {
            const ObjectiveDef& o = def_.optionalObjectives[i];
            ObjectiveState& os = optionalStates_[i];
            if (!os.complete && o.kind == ObjectiveKind::Reach &&
                anyWithin(o.position, o.radius))
                CompleteOptional((int)i);
        }
        switch (cur->kind) {
            case ObjectiveKind::Reach:
            case ObjectiveKind::Extract:
                if (anyWithin(cur->position, cur->radius))
                    CompleteCurrent();
                break;
            case ObjectiveKind::Interact:
                // Hold progress decays when not being held.
                if (!interactHeld_)
                    s.progressSec =
                        std::max(0.0f, s.progressSec - dt * 0.5f);
                interactHeld_ = false;
                break;
            case ObjectiveKind::Escort: {
                // Nearest alive player drives the escort; nobody
                // alive = escort holds (far-away sentinel).
                Vec3 nearest{1e6f, 1e6f, 0.0f};
                float best = 1e18f;
                for (int i = 0; i < count; ++i) {
                    float d = Distance2D(positions[i], s.escortPos);
                    if (d < best) { best = d; nearest = positions[i]; }
                }
                TickEscort(dt, nearest);
                break;
            }
            case ObjectiveKind::Defend:
                s.progressSec = std::min(cur->durationSec,
                                         s.progressSec + dt);
                TickWaves(dt);
                if (state_ == RunState::Active &&
                    s.progressSec >= cur->durationSec &&
                    s.waveAlive == 0 && s.waveToSpawn == 0)
                    CompleteCurrent();
                break;
            case ObjectiveKind::SurviveWaves:
                TickWaves(dt);
                break;
            case ObjectiveKind::Eliminate:
            case ObjectiveKind::Collect:
                break; // driven by Notify*
        }
    }
    void TickMulti(float dt, const std::vector<Vec3>& positions) {
        TickMulti(dt, positions.data(), int(positions.size()));
    }

    HudState BuildHud(Vec3 playerPos) const {
        HudState hud;
        const ObjectiveDef* cur = currentObjective();
        const ObjectiveState* s = currentState();
        if (!cur || !s || state_ == RunState::Idle) return hud;
        hud.objectiveTitle = cur->title;
        hud.markerPos = cur->kind == ObjectiveKind::Escort
                            ? s->escortPos : cur->position;
        hud.hasMarker = cur->kind != ObjectiveKind::Eliminate &&
                        cur->kind != ObjectiveKind::Collect;
        if (hud.hasMarker)
            hud.markerDistance = Distance2D(playerPos, hud.markerPos);
        if (cur->timeLimitSec > 0)
            hud.timerSec = std::max(0.0f, cur->timeLimitSec - s->elapsedSec);
        char buf[128];
        switch (cur->kind) {
            case ObjectiveKind::Eliminate:
            case ObjectiveKind::Collect: {
                int target = ScaledTarget(*cur);
                std::snprintf(buf, sizeof(buf), "%d / %d",
                              std::min(s->count, target), target);
                hud.objectiveText = buf;
                hud.objectiveFraction =
                    target > 0 ? float(s->count) / float(target) : 1.0f;
                break;
            }
            case ObjectiveKind::Interact:
            case ObjectiveKind::Defend:
                std::snprintf(buf, sizeof(buf), "%.0f / %.0f s",
                              s->progressSec, cur->durationSec);
                hud.objectiveText = buf;
                hud.objectiveFraction = cur->durationSec > 0
                    ? s->progressSec / cur->durationSec : 1.0f;
                break;
            case ObjectiveKind::Escort:
                hud.objectiveFraction = s->escortPathTotal > 0
                    ? s->escortPathDone / s->escortPathTotal : 1.0f;
                std::snprintf(buf, sizeof(buf), "%.0f%%  %s",
                              hud.objectiveFraction * 100.0f,
                              s->escortWaiting ? "- stay close!" : "");
                hud.objectiveText = buf;
                hud.escortHealthFrac = cur->escortHealth > 0
                    ? s->escortHealth / cur->escortHealth : 0.0f;
                break;
            case ObjectiveKind::SurviveWaves:
                hud.objectiveFraction = cur->waves.empty() ? 1.0f
                    : float(s->wavesCleared) / float(cur->waves.size());
                break;
            case ObjectiveKind::Reach:
            case ObjectiveKind::Extract:
                if (hud.markerDistance >= 0) {
                    std::snprintf(buf, sizeof(buf), "%.0f m",
                                  hud.markerDistance);
                    hud.objectiveText = buf;
                }
                break;
        }
        if (cur->kind == ObjectiveKind::Defend)
            hud.defendHealthFrac = cur->defendHealth > 0
                ? s->defendHealth / cur->defendHealth : 0.0f;
        if (!cur->waves.empty() &&
            (cur->kind == ObjectiveKind::Defend ||
             cur->kind == ObjectiveKind::SurviveWaves ||
             cur->kind == ObjectiveKind::Escort)) {
            int wave = std::clamp(s->waveIndex + 1, 1,
                                  (int)cur->waves.size());
            std::snprintf(buf, sizeof(buf), "Wave %d/%d - %d hostiles left",
                          wave, (int)cur->waves.size(),
                          s->waveAlive + s->waveToSpawn);
            hud.waveText = buf;
        }
        for (size_t i = 0; i < def_.optionalObjectives.size(); ++i) {
            if (optionalStates_[i].complete) continue;
            const ObjectiveDef& o = def_.optionalObjectives[i];
            hud.optionalText = "Optional: " + o.title;
            if (o.kind == ObjectiveKind::Eliminate ||
                o.kind == ObjectiveKind::Collect)
                hud.optionalText += " (" +
                    std::to_string(optionalStates_[i].count) + "/" +
                    std::to_string(ScaledTarget(o)) + ")";
            break;
        }
        hud.objectiveFraction = Clamp(hud.objectiveFraction, 0.0f, 1.0f);
        return hud;
    }

private:
    MissionDef def_;
    Difficulty difficulty_ = Difficulty::Regular;
    DifficultyParams params_;
    RunState state_ = RunState::Idle;
    FailReason failReason_ = FailReason::None;
    MissionStats stats_;
    int objectiveIndex_ = -1;
    std::vector<ObjectiveState> states_;
    std::vector<ObjectiveState> optionalStates_;
    // Checkpoint snapshot: objective to restart + full objective
    // states as they were when the checkpoint was reached.
    int checkpointObjective_ = 0;
    Vec3 checkpointPos_{};
    std::vector<ObjectiveState> checkpointStates_;
    std::vector<ObjectiveState> checkpointOptionalStates_;
    std::vector<RunEvent> pending_;
    bool interactHeld_ = false; // AddInteractProgress since last Tick
    float enemyCountScale_ = 1.0f; // co-op party size (see setter)

    static float Distance2D(Vec3 a, Vec3 b) {
        float dx = a.x - b.x, dy = a.y - b.y;
        return std::sqrt(dx * dx + dy * dy);
    }
    int ScaledTarget(const ObjectiveDef& o) const {
        // Eliminate counts scale with difficulty; Collect is
        // authored items in the world, so it does not.
        if (o.kind != ObjectiveKind::Eliminate) return o.targetCount;
        return std::max(1, (int)std::lround(o.targetCount *
                                            params_.enemyCountMul *
                                            enemyCountScale_));
    }
    ObjectiveState* CurrentMutable() {
        if (objectiveIndex_ < 0 ||
            objectiveIndex_ >= (int)states_.size())
            return nullptr;
        return &states_[size_t(objectiveIndex_)];
    }
    void Emit(RunEvent::Kind kind, int objectiveIndex,
              const std::string& text, Vec3 pos = {}) {
        RunEvent e;
        e.kind = kind;
        e.objectiveIndex = objectiveIndex;
        if (objectiveIndex >= 0 &&
            objectiveIndex < (int)def_.objectives.size())
            e.objectiveId = def_.objectives[size_t(objectiveIndex)].id;
        e.text = text;
        e.position = pos;
        pending_.push_back(std::move(e));
    }
    void InitObjective(const ObjectiveDef& o, ObjectiveState& s) {
        s = ObjectiveState{};
        s.started = true;
        s.escortPos = o.position;
        s.escortHealth = o.escortHealth;
        s.defendHealth = o.defendHealth;
        Vec3 prev = o.position;
        for (const Vec3& wp : o.waypoints) {
            s.escortPathTotal += Distance2D(prev, wp);
            prev = wp;
        }
        // First wave waits out its intermission, then spawns.
        if ((o.kind == ObjectiveKind::Defend ||
             o.kind == ObjectiveKind::SurviveWaves) && !o.waves.empty())
            s.waveTimer = o.waves[0].delayBeforeSec;
    }
    void SaveCheckpoint() {
        checkpointStates_ = states_;
        checkpointOptionalStates_ = optionalStates_;
    }
    void AddCount(const ObjectiveDef& o, ObjectiveState& s, bool optional,
                  int optionalIndex = -1, int amount = 1) {
        if (s.complete) return;
        s.count += amount;
        if (s.count < ScaledTarget(o)) return;
        if (optional) CompleteOptional(optionalIndex);
        else CompleteCurrent();
    }
    void CompleteOptional(int index) {
        if (index < 0 || index >= (int)optionalStates_.size()) return;
        ObjectiveState& s = optionalStates_[size_t(index)];
        if (s.complete) return;
        s.complete = true;
        stats_.optionalDone += 1;
        RunEvent e;
        e.kind = RunEvent::Kind::OptionalCompleted;
        e.objectiveId = def_.optionalObjectives[size_t(index)].id;
        e.text = "Optional complete: " +
                 def_.optionalObjectives[size_t(index)].title;
        pending_.push_back(std::move(e));
    }
    void CompleteCurrent() {
        if (state_ != RunState::Active) return;
        const ObjectiveDef& cur = def_.objectives[size_t(objectiveIndex_)];
        states_[size_t(objectiveIndex_)].complete = true;
        stats_.objectivesDone += 1;
        Emit(RunEvent::Kind::ObjectiveCompleted, objectiveIndex_,
             cur.title + " - complete", cur.position);
        if (objectiveIndex_ + 1 >= (int)def_.objectives.size()) {
            state_ = RunState::Complete;
            Emit(RunEvent::Kind::MissionComplete, objectiveIndex_,
                 def_.title + " complete");
            return;
        }
        objectiveIndex_ += 1;
        const ObjectiveDef& next = def_.objectives[size_t(objectiveIndex_)];
        InitObjective(next, states_[size_t(objectiveIndex_)]);
        Emit(RunEvent::Kind::ObjectiveStarted, objectiveIndex_, next.title,
             next.position);
        if (cur.checkpointAfter) {
            checkpointObjective_ = objectiveIndex_;
            checkpointPos_ = next.position;
            SaveCheckpoint();
            Emit(RunEvent::Kind::CheckpointReached, objectiveIndex_,
                 "Checkpoint reached", checkpointPos_);
        }
    }
    void Fail(FailReason reason) {
        if (state_ == RunState::Complete || state_ == RunState::Failed)
            return;
        state_ = RunState::Failed;
        failReason_ = reason;
        Emit(RunEvent::Kind::MissionFailed, objectiveIndex_,
             FailReasonText(reason));
    }
    // ---- waves -------------------------------------------------------
    void StartWave(int index) {
        const ObjectiveDef& cur = def_.objectives[size_t(objectiveIndex_)];
        ObjectiveState& s = states_[size_t(objectiveIndex_)];
        const WaveDef& w = cur.waves[size_t(index)];
        s.waveIndex = index;
        int total = std::max(1, (int)std::lround(w.enemies *
                                                 params_.enemyCountMul *
                                                 enemyCountScale_));
        s.waveToSpawn = total;
        s.waveElitesToSpawn = std::clamp(
            (int)std::lround(w.elites * params_.enemyCountMul *
                             enemyCountScale_),
            0, total);
        s.waveTimer = 0.0f; // first batch spawns immediately
        RunEvent e;
        e.kind = RunEvent::Kind::WaveStarted;
        e.objectiveIndex = objectiveIndex_;
        e.objectiveId = cur.id;
        e.waveIndex = index;
        e.position = cur.kind == ObjectiveKind::Escort
                         ? s.escortPos : cur.position;
        e.text = "Wave " + std::to_string(index + 1) + " of " +
                 std::to_string(cur.waves.size());
        pending_.push_back(std::move(e));
    }
    void TickWaves(float dt) {
        const ObjectiveDef& cur = def_.objectives[size_t(objectiveIndex_)];
        ObjectiveState& s = states_[size_t(objectiveIndex_)];
        if (cur.waves.empty()) return;
        if (s.waveIndex < 0) { // intermission before the next wave
            if (s.wavesCleared >= (int)cur.waves.size()) return;
            s.waveTimer -= dt;
            if (s.waveTimer <= 0) StartWave(s.wavesCleared);
            return;
        }
        if (s.waveToSpawn <= 0) return;
        s.waveTimer -= dt;
        if (s.waveTimer > 0) return;
        const WaveDef& w = cur.waves[size_t(s.waveIndex)];
        int batch = std::min(std::max(1, w.spawnBatch), s.waveToSpawn);
        int elites = std::min(batch, s.waveElitesToSpawn);
        s.waveToSpawn -= batch;
        s.waveElitesToSpawn -= elites;
        s.waveAlive += batch;
        s.waveTimer = w.spawnIntervalSec;
        RunEvent e;
        e.kind = RunEvent::Kind::SpawnBatch;
        e.objectiveIndex = objectiveIndex_;
        e.objectiveId = cur.id;
        e.waveIndex = s.waveIndex;
        e.spawnCount = batch;
        e.spawnElites = elites;
        e.position = cur.kind == ObjectiveKind::Escort
                         ? s.escortPos : cur.position;
        pending_.push_back(std::move(e));
    }
    void CheckWaveCleared() {
        if (state_ != RunState::Active) return;
        const ObjectiveDef* cur = currentObjective();
        ObjectiveState* s = CurrentMutable();
        if (!cur || !s || s->waveIndex < 0) return;
        if (s->waveAlive > 0 || s->waveToSpawn > 0) return;
        RunEvent e;
        e.kind = RunEvent::Kind::WaveCleared;
        e.objectiveIndex = objectiveIndex_;
        e.objectiveId = cur->id;
        e.waveIndex = s->waveIndex;
        e.text = "Wave cleared";
        pending_.push_back(std::move(e));
        s->wavesCleared = s->waveIndex + 1;
        s->waveIndex = -1;
        if (cur->kind == ObjectiveKind::SurviveWaves &&
            s->wavesCleared >= (int)cur->waves.size()) {
            CompleteCurrent();
            return;
        }
        if (s->wavesCleared < (int)cur->waves.size() &&
            cur->kind != ObjectiveKind::Escort)
            s->waveTimer = cur->waves[size_t(s->wavesCleared)].delayBeforeSec;
    }
    // ---- escort --------------------------------------------------------
    void TickEscort(float dt, Vec3 playerPos) {
        const ObjectiveDef& cur = def_.objectives[size_t(objectiveIndex_)];
        ObjectiveState& s = states_[size_t(objectiveIndex_)];
        TickWaves(dt); // ambush waves, once triggered below
        if (s.escortWaypoint >= (int)cur.waypoints.size()) {
            CompleteCurrent();
            return;
        }
        const bool nearPtr = Distance2D(playerPos, s.escortPos) <=
                          cur.escortFollowRadius;
        if (!nearPtr) {
            if (!s.escortWaiting) {
                s.escortWaiting = true;
                Emit(RunEvent::Kind::EscortWaiting, objectiveIndex_,
                     "Stay close to the escort", s.escortPos);
            }
            return;
        }
        if (s.escortWaiting) {
            s.escortWaiting = false;
            Emit(RunEvent::Kind::EscortMoving, objectiveIndex_, "",
                 s.escortPos);
        }
        Vec3 target = cur.waypoints[size_t(s.escortWaypoint)];
        float dist = Distance2D(s.escortPos, target);
        float step = cur.escortSpeed * dt;
        if (dist <= step) {
            s.escortPathDone += dist;
            s.escortPos = target;
            s.escortWaypoint += 1;
        } else {
            Vec3 dir = (target - s.escortPos) / dist;
            s.escortPos = s.escortPos + dir * step;
            s.escortPathDone += step;
        }
        // Ambush waves at evenly spaced path fractions.
        if (!cur.waves.empty() && s.waveIndex < 0 &&
            s.wavesCleared < (int)cur.waves.size() &&
            s.escortPathTotal > 0) {
            float frac = s.escortPathDone / s.escortPathTotal;
            float trigger = float(s.wavesCleared + 1) /
                            float(cur.waves.size() + 1);
            if (frac >= trigger) StartWave(s.wavesCleared);
        }
        if (s.escortWaypoint >= (int)cur.waypoints.size())
            CompleteCurrent();
    }
};

} // namespace ne::game
