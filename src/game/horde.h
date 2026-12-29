// horde.h - horde mode: endless escalating waves against a party
// of 1-4 (solo, or LAN host-authoritative like game/coop.h), team
// + per-player score, kill currency, and a between-wave shop
// (heal / ammo / armor / guns / upgrades / revive token) with a
// ready-up timer. The run ends when the whole party is down/dead;
// dead players return at the shop phase, downed players can be
// revived mid-wave (game/squad.h channel).
//
// Flow: Start() -> Shop phase (cfg.firstShopSec, buy + ready up)
// -> Wave phase (spawn batches from the wave plan until the plan
// is exhausted and every spawned enemy is dead) -> wave-clear
// bonus -> Shop (cfg.shopSec) -> next wave, forever. Wave plans
// are a pure function of (wave, party size, seed): composition
// shifts from grunts to runners/spitters/brutes/elites, a brute
// "boss" anchors every 5th wave, and health/damage/speed scale
// with soft caps so wave 40 is brutal but not a stat wall.
// Score: kills (kind + headshot + combo multiplier), wave-clear
// and flawless-wave bonuses; currency is score's spendable twin
// (earned per kill, banked per player, shop prices inflate for
// repeatable upgrades).
//
// Authority: HordeRun lives on the host (or solo). The host feeds
// player frames, reports kills/downs, consumes HordeEvents
// (spawn batches, shop opened, purchases to apply to real bodies,
// game over) and broadcasts HordeSnapshot text to LAN joiners via
// the net mode-state channel; joiner shop buys / ready-ups come
// back as mode actions and are validated here (phase, funds,
// stock) before anything is applied - a client can never buy
// mid-wave or spend currency it does not have. The snapshot
// carries each player's shop stacks / armor level / damage+speed
// multipliers / revive tokens, so a joiner applies its own
// validated purchases to its local body by diffing stacks
// against what it already applied (exactly once per purchase,
// and a reconnected joiner re-applies the full stack set to its
// fresh body).
//
// Header-only, headless-testable, deterministic. Spawns nothing,
// renders nothing, opens no sockets.
#pragma once
#include <core/math.h>
#include <game/squad.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <string>
#include <utility>
#include <vector>

namespace ne::game {

inline constexpr int kHordeMaxPlayers = 4;

enum class HordeEnemyKind : uint8_t {
    Grunt,   // baseline rifle hostile
    Runner,  // fast, fragile, closes to melee range
    Spitter, // slow, tough, heavy damage (marksman bot)
    Brute,   // huge health, boss anchor every 5th wave
    Elite,   // elite bot: better aim/gear, bonus payout
};
inline constexpr int kHordeEnemyKindCount = 5;
inline const char* HordeEnemyName(HordeEnemyKind k) {
    switch (k) {
        case HordeEnemyKind::Runner: return "Runner";
        case HordeEnemyKind::Spitter: return "Spitter";
        case HordeEnemyKind::Brute: return "Brute";
        case HordeEnemyKind::Elite: return "Elite";
        default: return "Grunt";
    }
}
struct HordeEnemyStats {
    float healthMul = 1.0f; // x 100 HP baseline bot
    float damageMul = 1.0f;
    float speedMul = 1.0f;
    int score = 100;
    int currency = 10;
    bool elite = false; // host spawns with elite gear/skill
};
inline HordeEnemyStats HordeStatsFor(HordeEnemyKind k) {
    switch (k) {
        case HordeEnemyKind::Runner:
            return {0.55f, 0.8f, 1.45f, 120, 12, false};
        case HordeEnemyKind::Spitter:
            return {1.1f, 1.6f, 0.8f, 180, 18, false};
        case HordeEnemyKind::Brute:
            return {8.0f, 2.0f, 0.65f, 1000, 120, true};
        case HordeEnemyKind::Elite:
            return {2.2f, 1.4f, 1.05f, 350, 40, true};
        default:
            return {1.0f, 1.0f, 1.0f, 100, 10, false};
    }
}

struct HordeConfig {
    int maxPlayers = kHordeMaxPlayers;
    float firstShopSec = 20.0f;  // buy/ready before wave 1
    float shopSec = 30.0f;       // between waves
    float reviveTimeSec = 5.0f;
    float reviveRange = 2.6f;
    float reviveHealth = 40.0f;
    float bleedoutSec = 40.0f;
    int startCurrency = 150;
    int maxAliveCap = 24;        // concurrent enemies, perf guard
    float comboWindowSec = 4.0f; // kill-chain window
    uint32_t seed = 0x1107DEu;
    void ClampAll() {
        maxPlayers = std::clamp(maxPlayers, 1, kHordeMaxPlayers);
        firstShopSec = Clamp(firstShopSec, 0.0f, 300.0f);
        shopSec = Clamp(shopSec, 5.0f, 300.0f);
        reviveTimeSec = Clamp(reviveTimeSec, 0.5f, 30.0f);
        reviveRange = Clamp(reviveRange, 0.5f, 10.0f);
        reviveHealth = Clamp(reviveHealth, 1.0f, 100.0f);
        bleedoutSec = Clamp(bleedoutSec, 5.0f, 300.0f);
        startCurrency = std::clamp(startCurrency, 0, 100000);
        maxAliveCap = std::clamp(maxAliveCap, 4, 64);
        comboWindowSec = Clamp(comboWindowSec, 1.0f, 15.0f);
    }
};

// One wave's full spawn plan. Pure: same (wave, players, seed)
// always yields the same plan on host and in tests.
struct HordeWavePlan {
    int wave = 1;
    int counts[kHordeEnemyKindCount] = {0, 0, 0, 0, 0};
    int total = 0;
    float healthMul = 1.0f;  // wave scaling (x kind health)
    float damageMul = 1.0f;
    float speedMul = 1.0f;
    float spawnIntervalSec = 2.0f;
    int spawnBatch = 3;
    int maxAlive = 12;
    bool bossWave = false;
    int clearBonusScore = 500;
    int clearBonusCurrency = 50; // per player
    int Count(HordeEnemyKind k) const { return counts[int(k)]; }
};
inline HordeWavePlan HordePlanForWave(int wave, int playerCount,
                                      const HordeConfig& cfg) {
    wave = std::max(1, wave);
    playerCount = std::clamp(playerCount, 1, kHordeMaxPlayers);
    HordeWavePlan plan;
    plan.wave = wave;
    plan.bossWave = wave % 5 == 0;
    // Total grows ~linearly early, then bends (sqrt) so endless
    // stays playable; party size adds bodies, not just health.
    float base = 6.0f + 3.2f * float(wave) +
                 14.0f * std::sqrt(float(std::max(0, wave - 8)));
    float party = 1.0f + 0.55f * float(playerCount - 1);
    int total = std::max(4, int(std::lround(base * party)));
    // Composition by wave tier (fractions, remainder = grunts).
    float runner = wave >= 2 ? std::min(0.30f, 0.08f + 0.02f * wave)
                             : 0.0f;
    float spitter = wave >= 3 ? std::min(0.18f, 0.04f + 0.012f * wave)
                              : 0.0f;
    float elite = wave >= 4 ? std::min(0.16f, 0.02f + 0.01f * wave)
                            : 0.0f;
    int brutes = plan.bossWave ? 1 + wave / 15 : 0;
    auto take = [&](float frac) {
        return std::max(0, int(std::lround(total * frac)));
    };
    plan.counts[int(HordeEnemyKind::Runner)] = take(runner);
    plan.counts[int(HordeEnemyKind::Spitter)] = take(spitter);
    plan.counts[int(HordeEnemyKind::Elite)] = take(elite);
    plan.counts[int(HordeEnemyKind::Brute)] = brutes;
    int special = plan.counts[1] + plan.counts[2] + plan.counts[3] +
                  plan.counts[4];
    if (special >= total) { // tiny waves: trim elites first
        int over = special - (total - 1);
        int cut = std::min(over, plan.counts[int(HordeEnemyKind::Elite)]);
        plan.counts[int(HordeEnemyKind::Elite)] -= cut;
        over -= cut;
        cut = std::min(over, plan.counts[int(HordeEnemyKind::Spitter)]);
        plan.counts[int(HordeEnemyKind::Spitter)] -= cut;
        special = plan.counts[1] + plan.counts[2] + plan.counts[3] +
                  plan.counts[4];
    }
    plan.counts[int(HordeEnemyKind::Grunt)] =
        std::max(1, total - special);
    plan.total = 0;
    for (int c : plan.counts) plan.total += c;
    // Soft-capped scaling: +7% health/wave compounding to a cap,
    // damage and speed gentler (aim, not sponge, ends runs).
    plan.healthMul = std::min(
        6.0f, std::pow(1.07f, float(wave - 1)) *
                  (1.0f + 0.15f * float(playerCount - 1)));
    plan.damageMul =
        std::min(2.5f, 1.0f + 0.045f * float(wave - 1));
    plan.speedMul = std::min(1.35f, 1.0f + 0.012f * float(wave - 1));
    plan.spawnIntervalSec =
        Clamp(2.4f - 0.06f * float(wave), 0.7f, 2.4f);
    plan.spawnBatch = std::clamp(2 + wave / 3, 2, 6);
    plan.maxAlive = std::clamp(8 + wave / 2 + 3 * (playerCount - 1),
                               8, cfg.maxAliveCap);
    plan.clearBonusScore = 400 + 100 * wave;
    plan.clearBonusCurrency = 40 + 10 * wave;
    return plan;
}

// ---- shop -----------------------------------------------------------
enum class HordeShopKind : uint8_t {
    Heal,        // instant +amount HP (host applies)
    Medkit,      // +1 medkit consumable
    Ammo,        // reserve ammo refill (amount rounds)
    Armor,       // vest+helmet level up / repair (amount = level)
    Weapon,      // catalogId gun (host gives it)
    DamageUp,    // +amount% damage, stacks, price inflates
    SpeedUp,     // +amount% move speed, stacks, price inflates
    Grenade,     // +amount frags
    ReviveToken, // auto-revive once when downed solo / bled out
};
struct HordeShopItem {
    std::string id;
    std::string name;
    std::string description;
    HordeShopKind kind = HordeShopKind::Heal;
    int baseCost = 50;
    int maxStacks = 1;    // per player per run (99 = repeatable)
    float amount = 0.0f;  // heal HP / rounds / percent / count
    int catalogId = -1;   // Weapon: session weapon catalog id
    bool priceInflates = false; // +50% per stack already owned
};
inline const std::vector<HordeShopItem>& HordeShopCatalog() {
    static const std::vector<HordeShopItem> catalog = {
        {"heal", "Field Dressing", "Restore 50 HP now",
         HordeShopKind::Heal, 60, 99, 50.0f, -1, false},
        {"medkit", "Medkit", "+1 medkit (key 5)",
         HordeShopKind::Medkit, 90, 99, 1.0f, -1, false},
        {"ammo", "Ammo Crate", "+240 reserve rounds, all guns",
         HordeShopKind::Ammo, 70, 99, 240.0f, -1, false},
        {"armor", "Armor Upgrade", "Vest + helmet up a level, repaired",
         HordeShopKind::Armor, 220, 3, 1.0f, -1, true},
        {"gun_smg", "SMG-9", "Fast close-range gun",
         HordeShopKind::Weapon, 300, 1, 0.0f, 1, false},
        {"gun_shotgun", "SG-12 Shotgun", "Room-clearing pump gun",
         HordeShopKind::Weapon, 350, 1, 0.0f, 3, false},
        {"gun_ar", "AR-416", "All-round assault rifle",
         HordeShopKind::Weapon, 450, 1, 0.0f, 0, false},
        {"gun_sniper", "SR-98 Sniper", "One-shot long-range rifle",
         HordeShopKind::Weapon, 600, 1, 0.0f, 2, false},
        {"damage", "Damage +10%", "Permanent for this run, stacks",
         HordeShopKind::DamageUp, 250, 10, 10.0f, -1, true},
        {"speed", "Speed +5%", "Permanent for this run, stacks",
         HordeShopKind::SpeedUp, 180, 6, 5.0f, -1, true},
        {"grenade", "Frag Grenades x2", "+2 frags (key 4)",
         HordeShopKind::Grenade, 80, 99, 2.0f, -1, false},
        {"revive_token", "Revive Token",
         "Auto-revive once instead of dying",
         HordeShopKind::ReviveToken, 400, 1, 1.0f, -1, false},
    };
    return catalog;
}
inline const HordeShopItem* FindHordeShopItem(const std::string& id) {
    for (const HordeShopItem& item : HordeShopCatalog())
        if (item.id == id) return &item;
    return nullptr;
}

enum class HordePhase : uint8_t { Idle, Shop, Wave, GameOver };
inline const char* HordePhaseName(HordePhase p) {
    switch (p) {
        case HordePhase::Shop: return "shop";
        case HordePhase::Wave: return "wave";
        case HordePhase::GameOver: return "gameover";
        default: return "idle";
    }
}
enum class HordePlayerState : uint8_t { Alive, Downed, Dead };

struct HordePlayer {
    uint32_t id = 0;
    std::string name;
    int slot = -1;
    bool isHost = false;
    bool connected = true;
    HordePlayerState state = HordePlayerState::Alive;
    Vec3 position{};
    float health = 100.0f;
    float bleedoutRemaining = 0.0f;
    bool ready = false; // shop ready-up
    int currency = 0;
    int score = 0;
    int kills = 0, headshots = 0, deaths = 0, downs = 0, revives = 0;
    int shotsFired = 0, shotsHit = 0;
    int combo = 0;            // current kill chain
    float comboTimer = 0.0f;  // seconds left in the chain window
    int bestCombo = 0;
    bool downedThisWave = false; // flawless-wave bonus tracking
    // Shop ownership, parallel to HordeShopCatalog().
    std::vector<int> stacks;
    int reviveTokens = 0;
    float damageMul = 1.0f; // from DamageUp stacks
    float speedMul = 1.0f;  // from SpeedUp stacks
    int armorLevel = 0;     // 0..3 from Armor stacks
    bool Alive() const {
        return connected && state == HordePlayerState::Alive;
    }
    float Accuracy() const {
        return shotsFired > 0 ? float(shotsHit) / float(shotsFired)
                              : 0.0f;
    }
};

struct HordeFrame {
    uint32_t id = 0;
    Vec3 position{};
    float health = 100.0f;
    bool reviveHeld = false;
    float speed = 0.0f;
};

struct HordeEvent {
    enum class Kind : uint8_t {
        ShopOpened,     // wave = upcoming wave
        WaveStarted,
        SpawnBatch,     // spawnCounts per kind; host spawns them
        WaveCleared,
        PlayerJoined,
        PlayerLeft,
        PlayerDowned,
        PlayerRevived,  // otherId = reviver (0 = token)
        PlayerDied,
        PlayerRespawned, // dead player back for the shop phase
        Purchase,        // host applies itemId to playerId's body
        Banner,
        GameOver,
    };
    Kind kind = Kind::Banner;
    uint32_t playerId = 0;
    uint32_t otherId = 0;
    int wave = 0;
    int spawnCounts[kHordeEnemyKindCount] = {0, 0, 0, 0, 0};
    std::string itemId; // Purchase
    std::string text;
    int SpawnTotal() const {
        int n = 0;
        for (int c : spawnCounts) n += c;
        return n;
    }
};

struct HordeBuyResult {
    bool ok = false;
    std::string reason; // why not / what was bought
    int cost = 0;
    const HordeShopItem* item = nullptr;
};

struct HordeSnapshot {
    bool valid = false;
    HordePhase phase = HordePhase::Idle;
    int wave = 0;          // current (Wave) or upcoming (Shop)
    int enemiesAlive = 0;
    int enemiesLeft = 0;   // alive + still to spawn
    float phaseTimer = 0.0f; // shop countdown
    int teamScore = 0;
    int bestWave = 0;
    std::string banner;
    struct Row {
        uint32_t id = 0;
        int slot = -1;
        std::string name;
        HordePlayerState state = HordePlayerState::Alive;
        bool connected = true;
        bool ready = false;
        float health = 100.0f;
        int currency = 0, score = 0, kills = 0;
        // Shop ownership (parallel to HordeShopCatalog()) + the
        // derived body stats, so the owning joiner can apply
        // purchases to its local body (see header note).
        std::vector<int> stacks;
        int armorLevel = 0;
        float damageMul = 1.0f;
        float speedMul = 1.0f;
        int reviveTokens = 0;
    };
    std::vector<Row> players;
    std::string HudLine() const {
        if (!valid) return "";
        char buf[224];
        if (phase == HordePhase::Shop)
            std::snprintf(buf, sizeof(buf),
                          "HORDE - WAVE %d IN %.0f s - SHOP OPEN - "
                          "SCORE %d",
                          wave, double(phaseTimer), teamScore);
        else if (phase == HordePhase::GameOver)
            std::snprintf(buf, sizeof(buf),
                          "HORDE - GAME OVER - WAVE %d - SCORE %d",
                          wave, teamScore);
        else
            std::snprintf(buf, sizeof(buf),
                          "HORDE - WAVE %d - %d HOSTILES LEFT - "
                          "SCORE %d",
                          wave, enemiesLeft, teamScore);
        return buf;
    }
};

class HordeRun {
public:
    HordeConfig cfg;

    bool Start(uint32_t hostId, const std::string& hostName,
               Vec3 hostPos, HordeConfig config = HordeConfig{}) {
        cfg = config;
        cfg.ClampAll();
        players_.clear();
        events_.clear();
        squad_.Reset();
        squad_.cfg.reviveTimeSec = cfg.reviveTimeSec;
        squad_.cfg.reviveRange = cfg.reviveRange;
        squad_.cfg.reviveHealth = cfg.reviveHealth;
        squad_.cfg.bleedoutSec = cfg.bleedoutSec;
        phase_ = HordePhase::Shop;
        wave_ = 1;
        plan_ = HordeWavePlan{};
        toSpawn_.assign(kHordeEnemyKindCount, 0);
        enemiesAlive_ = 0;
        spawnedThisWave_ = 0;
        killedThisWave_ = 0;
        phaseTimer_ = cfg.firstShopSec;
        spawnTimer_ = 0.0f;
        runTime_ = 0.0f;
        teamScore_ = 0;
        banner_.clear();
        bannerTimer_ = 0.0f;
        rngState_ = cfg.seed ? cfg.seed : 0x1107DEu;
        HordePlayer host = MakePlayer(hostId, hostName, 0, true);
        host.position = hostPos;
        players_.push_back(std::move(host));
        squad_.AddMember(hostId, players_.back().name,
                         MemberKind::Local, 0);
        SyncSquadMember(players_.back());
        PushEvent({HordeEvent::Kind::ShopOpened, 0, 0, wave_, {},
                   "", "Horde - shop open, wave 1 incoming"});
        SetBanner("HORDE - BUY UP, WAVE 1 INCOMING", 4.5f);
        if (cfg.firstShopSec <= 0.0f) BeginWave();
        return true;
    }

    HordePhase phase() const { return phase_; }
    int wave() const { return wave_; }
    int enemiesAlive() const { return enemiesAlive_; }
    int enemiesLeft() const {
        int left = enemiesAlive_;
        for (int c : toSpawn_) left += c;
        return left;
    }
    float phaseTimer() const { return phaseTimer_; }
    float runTime() const { return runTime_; }
    int teamScore() const { return teamScore_; }
    const HordeWavePlan& plan() const { return plan_; }
    const std::vector<HordePlayer>& players() const { return players_; }
    const HordePlayer* Player(uint32_t id) const {
        for (const HordePlayer& p : players_)
            if (p.id == id) return &p;
        return nullptr;
    }
    int ConnectedCount() const {
        int n = 0;
        for (const HordePlayer& p : players_)
            if (p.connected) ++n;
        return n;
    }
    int AliveCount() const {
        int n = 0;
        for (const HordePlayer& p : players_)
            if (p.Alive()) ++n;
        return n;
    }
    std::string Banner() const {
        return bannerTimer_ > 0.0f ? banner_ : std::string();
    }
    float ReviveProgress01() const { return squad_.ReviveProgress01(); }

    // Join mid-run: during Shop you spawn straight in; during a
    // Wave you spectate as Dead and respawn at the next shop (no
    // dropping into a live wave at full health for free). Same-id
    // rejoin reclaims seat/currency/score.
    bool Join(uint32_t id, const std::string& name,
              std::string* reason = nullptr) {
        auto refuse = [&](const char* why) {
            if (reason) *reason = why;
            return false;
        };
        if (phase_ == HordePhase::Idle) return refuse("no horde run");
        if (phase_ == HordePhase::GameOver)
            return refuse("horde run is over");
        if (HordePlayer* existing = MutablePlayer(id)) {
            if (!existing->connected &&
                ConnectedCount() >= cfg.maxPlayers)
                return refuse("horde party is full");
            existing->connected = true;
            existing->name = name.empty() ? existing->name : name;
            squad_.AddMember(id, existing->name, MemberKind::Lan,
                             existing->slot);
            SyncSquadMember(*existing);
            PushEvent({HordeEvent::Kind::PlayerJoined, id, 0, wave_,
                       {}, "", existing->name + " rejoined"});
            SetBanner(existing->name + " rejoined");
            return true;
        }
        if (ConnectedCount() >= cfg.maxPlayers)
            return refuse("horde party is full");
        int slot = -1;
        for (int s = 0; s < cfg.maxPlayers; ++s) {
            bool taken = false;
            for (const HordePlayer& p : players_)
                if (p.connected && p.slot == s) taken = true;
            if (!taken) { slot = s; break; }
        }
        if (slot < 0) return refuse("horde party is full");
        HordePlayer p = MakePlayer(id, name, slot, false);
        if (phase_ == HordePhase::Wave) {
            p.state = HordePlayerState::Dead;
            p.health = 0.0f;
        }
        players_.push_back(std::move(p));
        squad_.AddMember(id, players_.back().name, MemberKind::Lan,
                         slot);
        SyncSquadMember(players_.back());
        PushEvent({HordeEvent::Kind::PlayerJoined, id, 0, wave_, {},
                   "",
                   players_.back().name +
                       (phase_ == HordePhase::Wave
                            ? " joined - in at the next shop"
                            : " joined the horde")});
        SetBanner(players_.back().name + " joined");
        return true;
    }
    void Leave(uint32_t id) {
        HordePlayer* p = MutablePlayer(id);
        if (!p || !p->connected) return;
        p->connected = false;
        p->ready = false;
        if (squad_.ReviveActive() &&
            (squad_.ReviveReviverId() == id ||
             squad_.ReviveTargetId() == id))
            squad_.CancelRevive(squad_.ReviveReviverId());
        squad_.RemoveMember(id);
        PushEvent({HordeEvent::Kind::PlayerLeft, id, 0, wave_, {},
                   "", p->name + " left"});
        CheckGameOver();
    }

    // ---- shop -------------------------------------------------------
    int PriceFor(uint32_t playerId, const HordeShopItem& item) const {
        const HordePlayer* p = Player(playerId);
        int owned = 0;
        if (p) {
            const auto& catalog = HordeShopCatalog();
            for (size_t i = 0; i < catalog.size(); ++i)
                if (catalog[i].id == item.id && i < p->stacks.size())
                    owned = p->stacks[i];
        }
        if (!item.priceInflates) return item.baseCost;
        return int(std::lround(item.baseCost *
                               std::pow(1.5f, float(owned))));
    }
    // Validated purchase: shop phase only, alive, funds, stack cap.
    // On success currency is deducted here and a Purchase event
    // tells the host to apply the effect to the real body.
    HordeBuyResult Buy(uint32_t playerId, const std::string& itemId) {
        HordeBuyResult out;
        const HordeShopItem* item = FindHordeShopItem(itemId);
        out.item = item;
        if (!item) { out.reason = "unknown item"; return out; }
        HordePlayer* p = MutablePlayer(playerId);
        if (!p || !p->connected) { out.reason = "not in the party"; return out; }
        if (phase_ != HordePhase::Shop) {
            out.reason = "shop is only open between waves";
            return out;
        }
        if (p->state != HordePlayerState::Alive) {
            out.reason = "dead players cannot shop";
            return out;
        }
        const auto& catalog = HordeShopCatalog();
        size_t index = 0;
        for (size_t i = 0; i < catalog.size(); ++i)
            if (catalog[i].id == itemId) index = i;
        if (p->stacks[index] >= item->maxStacks) {
            out.reason = item->name + " is maxed out";
            return out;
        }
        if (item->kind == HordeShopKind::Heal && p->health >= 100.0f) {
            out.reason = "already at full health";
            return out;
        }
        out.cost = PriceFor(playerId, *item);
        if (p->currency < out.cost) {
            out.reason = "not enough currency (" +
                         std::to_string(p->currency) + " / " +
                         std::to_string(out.cost) + ")";
            return out;
        }
        p->currency -= out.cost;
        p->stacks[index] += 1;
        switch (item->kind) {
            case HordeShopKind::Heal:
                p->health = std::min(100.0f, p->health + item->amount);
                SyncSquadMember(*p);
                break;
            case HordeShopKind::Armor:
                p->armorLevel = std::min(3, p->armorLevel + 1);
                break;
            case HordeShopKind::DamageUp:
                p->damageMul += item->amount / 100.0f;
                break;
            case HordeShopKind::SpeedUp:
                p->speedMul += item->amount / 100.0f;
                break;
            case HordeShopKind::ReviveToken:
                p->reviveTokens += 1;
                break;
            default:
                break; // host applies via Purchase event
        }
        out.ok = true;
        out.reason = "bought " + item->name;
        PushEvent({HordeEvent::Kind::Purchase, playerId, 0, wave_,
                   {}, item->id,
                   p->name + " bought " + item->name});
        return out;
    }
    // Shop listing for one player (HUD / joiner mirror).
    std::vector<std::string> ShopLines(uint32_t playerId) const {
        std::vector<std::string> lines;
        const HordePlayer* p = Player(playerId);
        char buf[192];
        std::snprintf(buf, sizeof(buf),
                      "SHOP - wave %d in %.0f s - you have %d",
                      wave_, double(phaseTimer_),
                      p ? p->currency : 0);
        lines.push_back(buf);
        const auto& catalog = HordeShopCatalog();
        for (size_t i = 0; i < catalog.size(); ++i) {
            const HordeShopItem& item = catalog[i];
            int owned = p && i < p->stacks.size() ? p->stacks[i] : 0;
            std::snprintf(buf, sizeof(buf), "%zu. %s - %d%s%s",
                          i + 1, item.name.c_str(),
                          PriceFor(playerId, item),
                          owned >= item.maxStacks ? " [MAX]" : "",
                          owned > 0 && item.maxStacks < 99
                              ? (" (owned " + std::to_string(owned) +
                                 ")").c_str()
                              : "");
            lines.push_back(buf);
        }
        lines.push_back("Ready up to start the wave early");
        return lines;
    }
    // Ready-up: when every connected living player is ready the
    // wave starts now instead of at the timer.
    void SetReady(uint32_t playerId, bool ready = true) {
        HordePlayer* p = MutablePlayer(playerId);
        if (!p || phase_ != HordePhase::Shop) return;
        p->ready = ready;
        bool allReady = ConnectedCount() > 0;
        for (const HordePlayer& o : players_)
            if (o.connected && o.state == HordePlayerState::Alive &&
                !o.ready)
                allReady = false;
        if (allReady) BeginWave();
    }

    // ---- host gameplay reports ---------------------------------------
    // Enemy died. killerId 0/unknown = environment (no payout, but
    // the wave still progresses). Combo: kills inside the window
    // chain a multiplier up to x3 score/currency.
    void NotifyKill(uint32_t killerId, HordeEnemyKind kind,
                    bool headshot = false) {
        if (phase_ != HordePhase::Wave) return;
        if (enemiesAlive_ > 0) enemiesAlive_ -= 1;
        killedThisWave_ += 1;
        HordeEnemyStats stats = HordeStatsFor(kind);
        if (HordePlayer* p = MutablePlayer(killerId)) {
            if (p->connected) {
                p->kills += 1;
                if (headshot) p->headshots += 1;
                p->combo += 1;
                p->comboTimer = cfg.comboWindowSec;
                p->bestCombo = std::max(p->bestCombo, p->combo);
                float comboMul =
                    1.0f + std::min(2.0f, 0.1f * float(p->combo - 1));
                int score = int(std::lround(
                    stats.score * comboMul *
                    (headshot ? 1.5f : 1.0f)));
                int currency = int(std::lround(
                    stats.currency * comboMul *
                    (headshot ? 1.5f : 1.0f)));
                p->score += score;
                p->currency += currency;
                teamScore_ += score;
            }
        }
        CheckWaveCleared();
    }
    void NotifyShots(uint32_t playerId, int fired, int hit) {
        if (HordePlayer* p = MutablePlayer(playerId)) {
            p->shotsFired += std::max(0, fired);
            p->shotsHit += std::clamp(hit, 0, std::max(0, fired));
        }
    }
    // Lethal damage: down while a teammate is up, token auto-
    // revive when nobody can, else dead until the shop phase.
    void PlayerLethalDamage(uint32_t id) {
        HordePlayer* p = MutablePlayer(id);
        if (!p || !p->connected ||
            phase_ == HordePhase::Idle ||
            phase_ == HordePhase::GameOver)
            return;
        if (p->state == HordePlayerState::Downed) {
            KillPlayer(*p); // finished while down
            CheckGameOver();
            return;
        }
        if (p->state != HordePlayerState::Alive) return;
        p->health = 0.0f;
        p->downedThisWave = true;
        bool teammateUp = false;
        for (const HordePlayer& o : players_)
            if (o.id != id && o.Alive()) teammateUp = true;
        if (teammateUp && phase_ == HordePhase::Wave) {
            p->state = HordePlayerState::Downed;
            p->bleedoutRemaining = cfg.bleedoutSec;
            p->downs += 1;
            SyncSquadMember(*p);
            PushEvent({HordeEvent::Kind::PlayerDowned, id, 0, wave_,
                       {}, "", p->name + " is down - revive them!"});
            SetBanner(p->name + " DOWN");
        } else if (p->reviveTokens > 0) {
            p->reviveTokens -= 1;
            p->state = HordePlayerState::Alive;
            p->health = cfg.reviveHealth;
            SyncSquadMember(*p);
            PushEvent({HordeEvent::Kind::PlayerRevived, id, 0, wave_,
                       {}, "", p->name + " used a revive token"});
            SetBanner(p->name + " - REVIVE TOKEN");
        } else {
            KillPlayer(*p);
        }
        CheckGameOver();
    }

    // ---- per-frame (host) ---------------------------------------------
    void Tick(float dt, const std::vector<HordeFrame>& frames) {
        if (dt <= 0.0f || phase_ == HordePhase::Idle) return;
        bannerTimer_ = std::max(0.0f, bannerTimer_ - dt);
        if (phase_ == HordePhase::GameOver) return;
        runTime_ += dt;
        for (const HordeFrame& f : frames) {
            HordePlayer* p = MutablePlayer(f.id);
            if (!p || !p->connected) continue;
            p->position = f.position;
            if (p->state == HordePlayerState::Alive)
                p->health = Clamp(f.health, 0.0f, 100.0f);
            SyncSquadMember(*p);
        }
        for (HordePlayer& p : players_) {
            if (p.comboTimer > 0.0f) {
                p.comboTimer -= dt;
                if (p.comboTimer <= 0.0f) p.combo = 0;
            }
            if (p.connected &&
                p.state == HordePlayerState::Downed) {
                p.bleedoutRemaining -= dt;
                if (p.bleedoutRemaining <= 0.0f) {
                    p.bleedoutRemaining = 0.0f;
                    if (p.reviveTokens > 0) {
                        p.reviveTokens -= 1;
                        p.state = HordePlayerState::Alive;
                        p.health = cfg.reviveHealth;
                        SyncSquadMember(p);
                        PushEvent({HordeEvent::Kind::PlayerRevived,
                                   p.id, 0, wave_, {}, "",
                                   p.name + " used a revive token"});
                    } else {
                        KillPlayer(p);
                    }
                }
            }
        }
        if (CheckGameOver()) return;
        TickRevive(dt, frames);
        if (phase_ == HordePhase::Shop) {
            phaseTimer_ -= dt;
            if (phaseTimer_ <= 0.0f) BeginWave();
        } else if (phase_ == HordePhase::Wave) {
            TickSpawning(dt);
        }
    }

    std::vector<HordeEvent> DrainEvents() {
        std::vector<HordeEvent> out;
        out.swap(events_);
        return out;
    }
    std::vector<std::string> HudLines(uint32_t localId) const {
        std::vector<std::string> lines;
        lines.push_back(Snapshot().HudLine());
        for (const HordePlayer& p : players_) {
            char buf[176];
            std::snprintf(buf, sizeof(buf),
                          "%d %s%s - %s %.0f HP, %d score, %d cash, "
                          "%d kills%s",
                          p.slot + 1, p.name.c_str(),
                          p.id == localId ? " (you)" : "",
                          !p.connected ? "disconnected"
                          : p.state == HordePlayerState::Downed
                              ? "downed"
                          : p.state == HordePlayerState::Dead ? "dead"
                                                              : "alive",
                          double(p.health), p.score, p.currency,
                          p.kills,
                          phase_ == HordePhase::Shop && p.ready
                              ? " [READY]"
                              : "");
            lines.push_back(buf);
        }
        if (phase_ == HordePhase::Shop) {
            std::vector<std::string> shop = ShopLines(localId);
            lines.insert(lines.end(), shop.begin(), shop.end());
        }
        return lines;
    }
    std::string ResultsText() const {
        char buf[256];
        std::snprintf(buf, sizeof(buf),
                      "HORDE - reached wave %d, team score %d, "
                      "%.0f s survived\n",
                      wave_, teamScore_, double(runTime_));
        std::string out = buf;
        for (const HordePlayer& p : players_) {
            std::snprintf(buf, sizeof(buf),
                          "%s: %d score, %d kills (%d headshots), "
                          "best combo x%d, %d revives, %.0f%% acc\n",
                          p.name.c_str(), p.score, p.kills,
                          p.headshots, p.bestCombo, p.revives,
                          double(p.Accuracy() * 100.0f));
            out += buf;
        }
        return out;
    }
    // Profile persistence line: best wave/score across runs.
    static std::string FormatBest(int bestWave, int bestScore) {
        return "horde_best=" + std::to_string(std::max(0, bestWave)) +
               "," + std::to_string(std::max(0, bestScore));
    }
    static bool ParseBest(const std::string& line, int& bestWave,
                          int& bestScore) {
        const std::string prefix = "horde_best=";
        if (line.rfind(prefix, 0) != 0) return false;
        std::string rest = line.substr(prefix.size());
        size_t comma = rest.find(',');
        if (comma == std::string::npos) return false;
        bestWave = std::max(0, std::atoi(rest.c_str()));
        bestScore =
            std::max(0, std::atoi(rest.c_str() + comma + 1));
        return true;
    }
    // Fold this run into stored bests; true when either improved.
    bool UpdateBest(int& bestWave, int& bestScore) const {
        bool improved = wave_ > bestWave || teamScore_ > bestScore;
        bestWave = std::max(bestWave, wave_);
        bestScore = std::max(bestScore, teamScore_);
        return improved;
    }

    HordeSnapshot Snapshot() const {
        HordeSnapshot snap;
        if (phase_ == HordePhase::Idle) return snap;
        snap.valid = true;
        snap.phase = phase_;
        snap.wave = wave_;
        snap.enemiesAlive = enemiesAlive_;
        snap.enemiesLeft = enemiesLeft();
        snap.phaseTimer = std::max(0.0f, phaseTimer_);
        snap.teamScore = teamScore_;
        snap.banner = Banner();
        for (const HordePlayer& p : players_) {
            HordeSnapshot::Row row;
            row.id = p.id;
            row.slot = p.slot;
            row.name = p.name;
            row.state = p.state;
            row.connected = p.connected;
            row.ready = p.ready;
            row.health = p.health;
            row.currency = p.currency;
            row.score = p.score;
            row.kills = p.kills;
            row.stacks = p.stacks;
            row.armorLevel = p.armorLevel;
            row.damageMul = p.damageMul;
            row.speedMul = p.speedMul;
            row.reviveTokens = p.reviveTokens;
            snap.players.push_back(row);
        }
        return snap;
    }
    std::string SerializeSnapshot() const {
        HordeSnapshot s = Snapshot();
        if (!s.valid) return "";
        char buf[384];
        std::snprintf(buf, sizeof(buf),
                      "horde|2|%d|%d|%d|%d|%.1f|%d|%s",
                      int(s.phase), s.wave, s.enemiesAlive,
                      s.enemiesLeft, double(s.phaseTimer),
                      s.teamScore, Clean(s.banner).c_str());
        std::string out = buf;
        for (const HordeSnapshot::Row& r : s.players) {
            std::snprintf(buf, sizeof(buf),
                          "|p:%u,%d,%d,%d,%d,%.0f,%d,%d,%d,%s", r.id,
                          r.slot, int(r.state), r.connected ? 1 : 0,
                          r.ready ? 1 : 0, double(r.health),
                          r.currency, r.score, r.kills,
                          Clean(r.name).c_str());
            out += buf;
            // Shop state segment: b:<id>,<armor>,<dmgMilli>,
            // <spdMilli>,<tokens>,<stack0>.<stack1>... (catalog
            // order). Separate from the p: row so names stay last
            // in their segment and v1 parsers can skip it.
            std::snprintf(buf, sizeof(buf), "|b:%u,%d,%d,%d,%d,",
                          r.id, r.armorLevel,
                          int(std::lround(r.damageMul * 1000.0f)),
                          int(std::lround(r.speedMul * 1000.0f)),
                          r.reviveTokens);
            out += buf;
            for (size_t i = 0; i < r.stacks.size(); ++i) {
                if (i) out += '.';
                out += std::to_string(std::max(0, r.stacks[i]));
            }
        }
        return out;
    }
    static bool ParseSnapshot(const std::string& text,
                              HordeSnapshot& out) {
        out = HordeSnapshot{};
        std::vector<std::string> f = Split(text, '|');
        if (f.size() < 9 || f[0] != "horde" ||
            (f[1] != "1" && f[1] != "2"))
            return false;
        int phase = std::atoi(f[2].c_str());
        if (phase < 0 || phase > int(HordePhase::GameOver))
            return false;
        out.phase = HordePhase(phase);
        out.wave = std::atoi(f[3].c_str());
        out.enemiesAlive = std::atoi(f[4].c_str());
        out.enemiesLeft = std::atoi(f[5].c_str());
        out.phaseTimer = float(std::atof(f[6].c_str()));
        out.teamScore = std::atoi(f[7].c_str());
        out.banner = f[8];
        for (size_t i = 9; i < f.size(); ++i) {
            if (f[i].rfind("b:", 0) == 0) {
                // Shop state for an already-parsed player row.
                std::vector<std::string> r =
                    Split(f[i].substr(2), ',');
                if (r.size() < 6) continue;
                uint32_t id = uint32_t(
                    std::strtoul(r[0].c_str(), nullptr, 10));
                for (auto& row : out.players) {
                    if (row.id != id) continue;
                    row.armorLevel =
                        std::clamp(std::atoi(r[1].c_str()), 0, 3);
                    row.damageMul = Clamp(
                        float(std::atoi(r[2].c_str())) / 1000.0f,
                        0.1f, 10.0f);
                    row.speedMul = Clamp(
                        float(std::atoi(r[3].c_str())) / 1000.0f,
                        0.1f, 10.0f);
                    row.reviveTokens =
                        std::max(0, std::atoi(r[4].c_str()));
                    row.stacks.clear();
                    for (const std::string& n : Split(r[5], '.'))
                        row.stacks.push_back(
                            std::clamp(std::atoi(n.c_str()), 0, 999));
                }
                continue;
            }
            if (f[i].rfind("p:", 0) != 0) continue;
            std::vector<std::string> r = Split(f[i].substr(2), ',');
            if (r.size() < 10) continue;
            HordeSnapshot::Row row;
            row.id = uint32_t(std::strtoul(r[0].c_str(), nullptr, 10));
            row.slot = std::atoi(r[1].c_str());
            int st = std::atoi(r[2].c_str());
            row.state = st == 1 ? HordePlayerState::Downed
                        : st == 2 ? HordePlayerState::Dead
                                  : HordePlayerState::Alive;
            row.connected = r[3] != "0";
            row.ready = r[4] != "0";
            row.health = float(std::atof(r[5].c_str()));
            row.currency = std::atoi(r[6].c_str());
            row.score = std::atoi(r[7].c_str());
            row.kills = std::atoi(r[8].c_str());
            row.name = r[9];
            out.players.push_back(row);
        }
        out.valid = out.wave >= 1;
        return out.valid;
    }

private:
    HordePhase phase_ = HordePhase::Idle;
    int wave_ = 0;
    HordeWavePlan plan_;
    std::vector<int> toSpawn_; // per kind, current wave
    int enemiesAlive_ = 0;
    int spawnedThisWave_ = 0;
    int killedThisWave_ = 0;
    float phaseTimer_ = 0.0f;
    float spawnTimer_ = 0.0f;
    float runTime_ = 0.0f;
    int teamScore_ = 0;
    std::vector<HordePlayer> players_;
    SquadParty squad_;
    std::vector<HordeEvent> events_;
    std::string banner_;
    float bannerTimer_ = 0.0f;
    uint32_t rngState_ = 0x1107DEu;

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
    float Rand01() { // xorshift, spawn-kind shuffle only
        rngState_ ^= rngState_ << 13;
        rngState_ ^= rngState_ >> 17;
        rngState_ ^= rngState_ << 5;
        return float(rngState_ & 0xFFFFFFu) / float(0x1000000u);
    }
    HordePlayer MakePlayer(uint32_t id, const std::string& name,
                           int slot, bool isHost) const {
        HordePlayer p;
        p.id = id;
        p.name = name.empty() ? "PLAYER" : name;
        p.slot = slot;
        p.isHost = isHost;
        p.currency = cfg.startCurrency;
        p.stacks.assign(HordeShopCatalog().size(), 0);
        return p;
    }
    HordePlayer* MutablePlayer(uint32_t id) {
        for (HordePlayer& p : players_)
            if (p.id == id) return &p;
        return nullptr;
    }
    void PushEvent(HordeEvent ev) {
        if (events_.size() >= 256) events_.erase(events_.begin());
        events_.push_back(std::move(ev));
    }
    void SetBanner(std::string text, float seconds = 3.5f) {
        banner_ = std::move(text);
        bannerTimer_ = seconds;
    }
    void SyncSquadMember(const HordePlayer& p) {
        MemberState state = p.state == HordePlayerState::Downed
                                ? MemberState::Downed
                            : p.state == HordePlayerState::Dead
                                ? MemberState::Dead
                                : MemberState::Alive;
        squad_.SyncMember(p.id, p.position, p.health, 100.0f, 0.0f,
                          state, p.connected,
                          p.state == HordePlayerState::Downed
                              ? p.bleedoutRemaining
                              : -1.0f);
    }
    void KillPlayer(HordePlayer& p) {
        if (p.state == HordePlayerState::Dead) return;
        p.state = HordePlayerState::Dead;
        p.health = 0.0f;
        p.bleedoutRemaining = 0.0f;
        p.deaths += 1;
        p.combo = 0;
        p.comboTimer = 0.0f;
        if (squad_.ReviveActive() && squad_.ReviveTargetId() == p.id)
            squad_.CancelRevive(squad_.ReviveReviverId());
        SyncSquadMember(p);
        PushEvent({HordeEvent::Kind::PlayerDied, p.id, 0, wave_, {},
                   "", p.name + " died - back at the shop"});
        SetBanner(p.name + " died");
    }
    bool CheckGameOver() {
        if (phase_ != HordePhase::Wave && phase_ != HordePhase::Shop)
            return false;
        if (ConnectedCount() == 0 || AliveCount() > 0) return false;
        // Downed players with a revive token already spent it in
        // PlayerLethalDamage/bleedout; nobody up = run over.
        phase_ = HordePhase::GameOver;
        PushEvent({HordeEvent::Kind::GameOver, 0, 0, wave_, {}, "",
                   "Game over - reached wave " +
                       std::to_string(wave_) + ", score " +
                       std::to_string(teamScore_)});
        SetBanner("GAME OVER - WAVE " + std::to_string(wave_), 8.0f);
        return true;
    }
    void BeginWave() {
        if (phase_ != HordePhase::Shop) return;
        plan_ = HordePlanForWave(wave_, ConnectedCount(), cfg);
        toSpawn_.assign(kHordeEnemyKindCount, 0);
        for (int k = 0; k < kHordeEnemyKindCount; ++k)
            toSpawn_[size_t(k)] = plan_.counts[k];
        enemiesAlive_ = 0;
        spawnedThisWave_ = 0;
        killedThisWave_ = 0;
        spawnTimer_ = 0.0f; // first batch immediately
        phase_ = HordePhase::Wave;
        for (HordePlayer& p : players_) {
            p.ready = false;
            p.downedThisWave = false;
        }
        PushEvent({HordeEvent::Kind::WaveStarted, 0, 0, wave_, {},
                   "",
                   "Wave " + std::to_string(wave_) + " - " +
                       std::to_string(plan_.total) + " hostiles" +
                       (plan_.bossWave ? " - BRUTE INCOMING" : "")});
        SetBanner("WAVE " + std::to_string(wave_) +
                      (plan_.bossWave ? " - BRUTE INCOMING" : ""),
                  4.0f);
    }
    void TickSpawning(float dt) {
        int queued = 0;
        for (int c : toSpawn_) queued += c;
        if (queued <= 0) return;
        spawnTimer_ -= dt;
        if (spawnTimer_ > 0.0f) return;
        int room = plan_.maxAlive - enemiesAlive_;
        if (room <= 0) {
            spawnTimer_ = 0.25f; // wait for kills to free slots
            return;
        }
        int batch = std::min({plan_.spawnBatch, queued, room});
        HordeEvent ev;
        ev.kind = HordeEvent::Kind::SpawnBatch;
        ev.wave = wave_;
        // Weighted pick from what remains, so specials trickle in
        // through the wave instead of all arriving first.
        for (int i = 0; i < batch; ++i) {
            int left = 0;
            for (int c : toSpawn_) left += c;
            if (left <= 0) break;
            int roll = int(Rand01() * float(left));
            int kind = 0;
            for (int k = 0; k < kHordeEnemyKindCount; ++k) {
                if (roll < toSpawn_[size_t(k)]) { kind = k; break; }
                roll -= toSpawn_[size_t(k)];
                kind = k;
            }
            while (kind > 0 && toSpawn_[size_t(kind)] <= 0) kind -= 1;
            if (toSpawn_[size_t(kind)] <= 0) break;
            toSpawn_[size_t(kind)] -= 1;
            ev.spawnCounts[kind] += 1;
            enemiesAlive_ += 1;
            spawnedThisWave_ += 1;
        }
        spawnTimer_ = plan_.spawnIntervalSec;
        if (ev.SpawnTotal() > 0) PushEvent(ev);
    }
    void CheckWaveCleared() {
        if (phase_ != HordePhase::Wave) return;
        int queued = 0;
        for (int c : toSpawn_) queued += c;
        if (queued > 0 || enemiesAlive_ > 0) return;
        bool flawless = true;
        for (const HordePlayer& p : players_)
            if (p.connected && p.downedThisWave) flawless = false;
        int bonusScore = plan_.clearBonusScore +
                         (flawless ? 250 * wave_ : 0);
        teamScore_ += bonusScore;
        for (HordePlayer& p : players_) {
            if (!p.connected) continue;
            p.score += bonusScore / std::max(1, ConnectedCount());
            p.currency += plan_.clearBonusCurrency;
            p.combo = 0;
            p.comboTimer = 0.0f;
        }
        PushEvent({HordeEvent::Kind::WaveCleared, 0, 0, wave_, {},
                   "",
                   "Wave " + std::to_string(wave_) + " cleared" +
                       (flawless ? " - FLAWLESS" : "") + " (+" +
                       std::to_string(bonusScore) + " score)"});
        wave_ += 1;
        phase_ = HordePhase::Shop;
        phaseTimer_ = cfg.shopSec;
        // Dead players return for the shop at half health; downed
        // players are picked up (wave over = safe).
        for (HordePlayer& p : players_) {
            p.ready = false;
            if (!p.connected) continue;
            if (p.state == HordePlayerState::Dead) {
                p.state = HordePlayerState::Alive;
                p.health = 50.0f;
                SyncSquadMember(p);
                PushEvent({HordeEvent::Kind::PlayerRespawned, p.id, 0,
                           wave_, {}, "",
                           p.name + " is back for the shop"});
            } else if (p.state == HordePlayerState::Downed) {
                p.state = HordePlayerState::Alive;
                p.health = cfg.reviveHealth;
                p.bleedoutRemaining = 0.0f;
                SyncSquadMember(p);
                PushEvent({HordeEvent::Kind::PlayerRevived, p.id, 0,
                           wave_, {}, "",
                           p.name + " picked up after the wave"});
            }
        }
        PushEvent({HordeEvent::Kind::ShopOpened, 0, 0, wave_, {},
                   "",
                   "Shop open - wave " + std::to_string(wave_) +
                       " in " + std::to_string(int(cfg.shopSec)) +
                       " s"});
        SetBanner("WAVE CLEARED - SHOP OPEN", 4.0f);
    }
    void TickRevive(float dt, const std::vector<HordeFrame>& frames) {
        if (!squad_.ReviveActive()) {
            for (const HordeFrame& f : frames) {
                if (!f.reviveHeld) continue;
                const HordePlayer* reviver = Player(f.id);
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
        for (const HordeFrame& f : frames)
            if (f.id == squad_.ReviveReviverId()) speed = f.speed;
        const uint32_t targetId = squad_.ReviveTargetId();
        const uint32_t reviverId = squad_.ReviveReviverId();
        if (squad_.UpdateRevive(dt, speed) ==
            ReviveResult::Completed) {
            if (HordePlayer* p = MutablePlayer(targetId)) {
                p->state = HordePlayerState::Alive;
                p->health = cfg.reviveHealth;
                p->bleedoutRemaining = 0.0f;
                SyncSquadMember(*p);
                if (HordePlayer* r = MutablePlayer(reviverId))
                    r->revives += 1;
                PushEvent({HordeEvent::Kind::PlayerRevived, targetId,
                           reviverId, wave_, {}, "",
                           p->name + " revived"});
                SetBanner(p->name + " is back up");
            }
        }
        squad_.DrainEvents();
    }
};

} // namespace ne::game
