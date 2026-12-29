// gamemode.h - battle royale: shrinking zone, loot economy, squads,
// match phases. Server-side state machine; clients get snapshots.
#pragma once
#include <core/math.h>
#include <game/weapon.h>
#include <cstdint>
#include <string>
#include <vector>
#include <algorithm>
#include <cmath>

namespace ne::game {

enum class MatchPhase : uint8_t {
    Lobby,      // waiting for players, warmup island
    Drop,       // plane / drop phase
    Playing,    // zone shrinking
    FinalZone,
    Ended
};

struct ZoneConfig {
    float startRadius = 4000.0f;     // meters (map scale)
    float finalRadius = 60.0f;
    int phases = 8;
    float waitTime = 90.0f;          // before first shrink, decays per phase
    float shrinkTime = 120.0f;
    float damagePerSecStart = 1.0f, damagePerSecEnd = 18.0f;
};

struct ZoneState {
    Vec3 center;          // current circle center (z ignored)
    float radius = 0;
    Vec3 targetCenter;
    float targetRadius = 0;
    int phase = 0;
    float timer = 0;      // time left in wait/shrink
    bool shrinking = false;
    float damagePerSec = 0;

    bool Inside(Vec3 p) const {
        float dx = p.x - center.x, dy = p.y - center.y;
        return dx * dx + dy * dy <= radius * radius;
    }
    float DistanceOutside(Vec3 p) const {
        float dx = p.x - center.x, dy = p.y - center.y;
        return std::max(0.0f, std::sqrt(dx * dx + dy * dy) - radius);
    }
};

// Deterministic-ish zone: caller RNG picks next centers inside current.
class Zone {
public:
    ZoneConfig cfg;
    ZoneState s;
    void Init(Vec3 mapCenter, float mapRadius) {
        s.center = s.targetCenter = mapCenter;
        s.radius = s.targetRadius = std::min(cfg.startRadius, mapRadius);
        s.phase = 0; s.shrinking = false;
        s.timer = cfg.waitTime;
        s.damagePerSec = cfg.damagePerSecStart;
    }
    // rand01 in [0,1). Returns true when a new phase began.
    bool Update(float dt, float (*rand01)(void*), void* ctx) {
        if (s.phase >= cfg.phases) return false;
        s.timer -= dt;
        if (s.shrinking) {
            float total = ShrinkTime();
            float t = Clamp(1.0f - s.timer / total, 0.0f, 1.0f);
            s.center = fromCenter_ + (s.targetCenter - fromCenter_) * t;
            s.radius = Lerp(fromRadius_, s.targetRadius, t);
            if (s.timer <= 0) {
                s.shrinking = false; s.phase++;
                s.timer = WaitTime();
                PickNext(rand01, ctx);
                return true;
            }
        } else if (s.timer <= 0) {
            s.shrinking = true;
            s.timer = ShrinkTime();
            fromCenter_ = s.center; fromRadius_ = s.radius;
            float f = cfg.phases > 1 ? float(s.phase) / float(cfg.phases - 1) : 1.0f;
            s.damagePerSec = Lerp(cfg.damagePerSecStart, cfg.damagePerSecEnd, f);
            return true;
        }
        return false;
    }
    float WaitTime() const { return cfg.waitTime * std::pow(0.78f, float(s.phase)); }
    float ShrinkTime() const { return cfg.shrinkTime * std::pow(0.82f, float(s.phase)); }
private:
    Vec3 fromCenter_; float fromRadius_ = 0;
    void PickNext(float (*rand01)(void*), void* ctx) {
        float f = cfg.phases > 0 ? float(s.phase + 1) / float(cfg.phases) : 1.0f;
        s.targetRadius = std::max(cfg.finalRadius,
            cfg.startRadius * std::pow(cfg.finalRadius / cfg.startRadius, f));
        float maxOffset = std::max(0.0f, s.radius - s.targetRadius);
        float ang = rand01(ctx) * 2.0f * kPi;
        float off = std::sqrt(rand01(ctx)) * maxOffset * 0.85f;
        s.targetCenter = {s.center.x + std::cos(ang) * off,
                          s.center.y + std::sin(ang) * off, s.center.z};
    }
};

// --- Loot ---------------------------------------------------------------
enum class LootTier : uint8_t { Common, Rare, Epic, Legendary };
enum class ItemKind : uint8_t { Weapon, Attachment, Ammo, Heal, Boost, Armor, Helmet, Backpack, Scope, Throwable, Currency };
struct ItemDef {
    std::string name;
    ItemKind kind = ItemKind::Ammo;
    LootTier tier = LootTier::Common;
    const WeaponDef* weapon = nullptr;
    const AttachmentDef* attachment = nullptr;
    AmmoType ammo = AmmoType::None;
    int amount = 1;            // ammo count / heal amount
    float weight = 1.0f;       // spawn weight within tier
};
struct LootSpawn {
    Vec3 position;
    const ItemDef* item = nullptr;
    int amount = 1;
    bool taken = false;
    uint32_t id = 0;
};
struct LootTable {
    std::vector<const ItemDef*> items;
    // Weighted pick; tierBias 0..1 shifts toward high tiers (hot zones).
    const ItemDef* Pick(float tierBias, float (*rand01)(void*), void* ctx) const {
        if (items.empty()) return nullptr;
        float total = 0;
        for (auto* i : items) total += Weight(i, tierBias);
        float roll = rand01(ctx) * total;
        for (auto* i : items) {
            roll -= Weight(i, tierBias);
            if (roll <= 0) return i;
        }
        return items.back();
    }
    static float Weight(const ItemDef* i, float tierBias) {
        float tierW = std::pow(0.22f, float(i->tier));       // rare = scarce
        float bias = std::pow(6.0f, tierBias * float(i->tier));
        return i->weight * tierW * bias;
    }
};

// --- Squads / players ----------------------------------------------------
struct PlayerRecord {
    uint32_t id = 0;
    std::string name;
    int squad = -1;
    bool alive = true, downed = false, connected = true;
    int kills = 0, damageDealt = 0, placement = 0;
    Vec3 position;
    float health = 100.0f;
};
struct Squad {
    int id = 0;
    std::vector<uint32_t> members;
    int placement = 0;
    bool Wiped(const std::vector<PlayerRecord>& players) const {
        for (uint32_t m : members)
            for (const auto& p : players)
                if (p.id == m && p.alive) return false;
        return true;
    }
};

class BattleRoyale {
public:
    MatchPhase phase = MatchPhase::Lobby;
    Zone zone;
    std::vector<PlayerRecord> players;
    std::vector<Squad> squads;
    std::vector<LootSpawn> loot;
    float matchTime = 0;
    int playersAlive = 0, squadsAlive = 0;

    void AddPlayer(uint32_t id, const std::string& name, int squadId) {
        players.push_back({id, name, squadId});
        auto it = std::find_if(squads.begin(), squads.end(),
                               [&](const Squad& s) { return s.id == squadId; });
        if (it == squads.end()) { squads.push_back({squadId, {id}, 0}); }
        else it->members.push_back(id);
    }
    void StartMatch(Vec3 mapCenter, float mapRadius) {
        phase = MatchPhase::Drop;
        zone.Init(mapCenter, mapRadius);
        matchTime = 0;
        Recount();
    }
    // Returns winning squad id when match ends, else -1.
    int Update(float dt, float (*rand01)(void*), void* ctx) {
        if (phase == MatchPhase::Lobby || phase == MatchPhase::Ended) return -1;
        matchTime += dt;
        if (phase == MatchPhase::Drop && matchTime > 45.0f) phase = MatchPhase::Playing;
        if (phase == MatchPhase::Playing) {
            zone.Update(dt, rand01, ctx);
            if (zone.s.phase >= zone.cfg.phases - 1) phase = MatchPhase::FinalZone;
            ApplyZoneDamage(dt);
        }
        Recount();
        if (squadsAlive <= 1 && phase != MatchPhase::Drop) {
            phase = MatchPhase::Ended;
            for (auto& sq : squads) if (!sq.Wiped(players)) { sq.placement = 1; return sq.id; }
            return -1;
        }
        return -1;
    }
    // Kill credit + placement bookkeeping. Returns squad placement if wiped.
    int OnPlayerKilled(uint32_t victim, uint32_t killer) {
        for (auto& p : players) {
            if (p.id == killer) p.kills++;
            if (p.id == victim) { p.alive = false; p.downed = false; p.health = 0; }
        }
        Recount();
        for (auto& sq : squads) {
            bool hasVictim = std::find(sq.members.begin(), sq.members.end(), victim) != sq.members.end();
            if (hasVictim && sq.Wiped(players) && sq.placement == 0) {
                sq.placement = squadsAlive + 1;
                for (auto& p : players) if (p.squad == sq.id) p.placement = sq.placement;
                return sq.placement;
            }
        }
        return 0;
    }
    void Recount() {
        playersAlive = 0;
        for (auto& p : players) if (p.alive) playersAlive++;
        squadsAlive = 0;
        for (auto& sq : squads) if (!sq.Wiped(players)) squadsAlive++;
    }
private:
    void ApplyZoneDamage(float dt) {
        for (auto& p : players) {
            // Downed players bleed out faster outside (handled by
            // the squad layer), zone does not execute them here.
            if (!p.alive || p.downed || zone.s.Inside(p.position))
                continue;
            p.health -= zone.s.damagePerSec * dt;
            if (p.health <= 0) OnPlayerKilled(p.id, 0);
        }
    }
};

} // namespace ne::game
