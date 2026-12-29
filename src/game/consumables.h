// consumables.h - throwables (frag / smoke / flash / molotov),
// healing items (bandage / medkit / energy drink) and levelled
// vest + helmet gear. Header-only like airdrop.h / squad.h so the
// session, bots and tests all share one deterministic sim.
//
// Throwables are real simulated bodies: an arced throw (aim dir +
// upward bias + thrower velocity, charge scales the speed), gravity,
// segment raycasts against the physics world, restitution bounce
// with tangential friction and a sleep threshold, then a fuse (frag /
// smoke / flash) or impact ignition (molotov). Detonation produces
// an event the session resolves against characters (falloff + LOS);
// smoke and fire live on as volumes the session queries for bot LOS,
// player vision and burn damage. Flash blind is a pure function of
// distance / facing / LOS so player and bots share it.
//
// Healing is a timed channel (UseChannel): the item is only spent
// when the channel completes, cancelling (sprint / fire / jump /
// weapon switch) keeps it. The channel exposes an animation pose
// (hand raise / bob / tilt / drink tip) the viewmodel draw consumes,
// so "animation" is data, not renderer state. Energy drink adds a
// boost meter: HP regen + a small move-speed scale while it lasts.
//
// Gear: vest and helmet each come in levels 1..3 with their own
// damage-reduction fraction and durability pool. A hit routes to the
// helmet on a headshot, the vest otherwise; durability pays for the
// damage prevented, and a broken piece (durability 0) stops
// protecting until replaced. Zone / drowning damage bypasses gear
// (the session passes bypass=true), fire partially bypasses.
#pragma once
#include <core/math.h>
#include <physics/physics.h>
#include "vehicle_damage.h"
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

namespace ne::game {

// ---- throwables ---------------------------------------------------------

enum class ThrowableKind : uint8_t { Frag, Smoke, Flash, Molotov, Count };

struct ThrowableDef {
    const char* name = "";
    const char* shortName = "";
    float fuseSec = 3.0f;        // from release (molotov: impact instead)
    float throwSpeed = 17.0f;    // m/s at full charge
    float minThrowSpeed = 8.0f;  // m/s at a tap
    float arcBias = 0.22f;       // upward tilt added to the aim dir
    float gravity = 13.5f;
    float restitution = 0.42f;   // bounce energy kept (normal)
    float friction = 0.72f;      // tangential speed kept per bounce
    float radius = 0.055f;       // body radius for ground offset
    // Frag / flash blast.
    float blastRadius = 0.0f;    // metres, damage/blind reach
    float blastDamage = 0.0f;    // at the centre (frag)
    float innerRadius = 0.0f;    // full-damage core (frag)
    // Smoke volume.
    float smokeRadius = 0.0f;
    float smokeSec = 0.0f;
    // Flash blind.
    float blindMaxSec = 0.0f;
    // Molotov fire zone.
    float fireRadius = 0.0f;
    float fireSec = 0.0f;
    float fireDps = 0.0f;
    bool igniteOnImpact = false; // molotov breaks and burns at once
    bool cookable = false;       // holding LMB burns the fuse (frag)
    Color color{1, 1, 1, 1};     // body / HUD tint
};

inline const ThrowableDef& ThrowableDefFor(ThrowableKind kind) {
    static const ThrowableDef defs[size_t(ThrowableKind::Count)] = {
        // Frag: lethal core, wide falloff, cookable.
        {"FRAG GRENADE", "FRAG", 3.2f, 18.0f, 8.5f, 0.20f, 13.5f,
         0.42f, 0.70f, 0.055f, 9.0f, 120.0f, 2.2f, 0, 0, 0, 0, 0, 0,
         false, true, {0.30f, 0.38f, 0.20f, 1}},
        // Smoke: short fuse, big long-lived volume.
        {"SMOKE GRENADE", "SMOKE", 1.6f, 17.0f, 8.0f, 0.22f, 13.5f,
         0.38f, 0.68f, 0.055f, 0, 0, 0, 5.5f, 26.0f, 0, 0, 0, 0,
         false, false, {0.75f, 0.78f, 0.80f, 1}},
        // Flash: pops fast, blinds by facing + distance.
        {"FLASHBANG", "FLASH", 1.4f, 19.0f, 9.0f, 0.18f, 13.5f,
         0.45f, 0.72f, 0.05f, 16.0f, 0.0f, 0.0f, 0, 0, 4.5f, 0, 0, 0,
         false, false, {0.85f, 0.82f, 0.55f, 1}},
        // Molotov: no fuse, breaks on impact into a fire zone.
        {"MOLOTOV", "MOLOTOV", 0.0f, 15.0f, 7.5f, 0.26f, 13.5f,
         0.0f, 0.0f, 0.06f, 0, 0, 0, 0, 0, 0, 4.2f, 12.0f, 22.0f,
         true, false, {0.90f, 0.45f, 0.10f, 1}},
    };
    size_t i = size_t(kind);
    if (i >= size_t(ThrowableKind::Count)) i = 0;
    return defs[i];
}
inline const char* ThrowableName(ThrowableKind kind) {
    return ThrowableDefFor(kind).name;
}

// Explosion damage at a distance: full inside the core, smooth
// falloff to zero at the blast edge. los01 scales for cover
// (1 = clear line, ~0.15 = fully behind a wall; the session raycasts).
inline float ExplosionDamageAt(ThrowableKind kind, float distM,
                               float los01 = 1.0f) {
    const ThrowableDef& d = ThrowableDefFor(kind);
    if (d.blastDamage <= 0.0f || d.blastRadius <= 0.0f) return 0.0f;
    if (distM >= d.blastRadius) return 0.0f;
    float t = Clamp((distM - d.innerRadius) /
                        std::max(0.01f, d.blastRadius - d.innerRadius),
                    0.0f, 1.0f);
    float fall = 1.0f - t * t * (3.0f - 2.0f * t); // smoothstep out
    // Keep a floor of shrapnel damage inside the radius.
    fall = std::max(fall, distM < d.blastRadius ? 0.06f : 0.0f);
    return d.blastDamage * fall * Clamp(los01, 0.0f, 1.0f);
}

// Flash blind seconds for a viewer: distance falloff times facing
// (looking straight at it = full, turned away = a peripheral wash).
// No line of sight = no blind at all.
inline float FlashBlindSec(ThrowableKind kind, Vec3 blast, Vec3 eye,
                           Vec3 forward, bool lineOfSight) {
    const ThrowableDef& d = ThrowableDefFor(kind);
    if (d.blindMaxSec <= 0.0f || !lineOfSight) return 0.0f;
    Vec3 to = blast - eye;
    float dist = to.Length();
    if (dist >= d.blastRadius) return 0.0f;
    float distFall = 1.0f - dist / d.blastRadius;
    distFall = 0.25f + 0.75f * distFall * distFall;
    float facing = dist > 0.01f
                       ? Clamp(forward.Normalized().Dot(to / dist),
                               -1.0f, 1.0f)
                       : 1.0f;
    // cos 1 -> 1, cos 0 (side) -> 0.45, cos -1 (away) -> 0.12.
    float faceFall = facing >= 0.0f ? 0.45f + 0.55f * facing
                                    : 0.45f + 0.33f * facing;
    return d.blindMaxSec * distFall * faceFall;
}

// Blind state for one character: full white at the pop, easing out.
// Intensity is what the HUD overlay / bot aim error reads.
struct BlindState {
    float remaining = 0.0f;
    float total = 0.0f;
    void Apply(float seconds) {
        if (seconds <= remaining) return; // never shorten a blind
        remaining = total = seconds;
    }
    void Tick(float dt) { remaining = std::max(0.0f, remaining - dt); }
    bool Blinded() const { return remaining > 0.05f; }
    float Intensity01() const {
        if (total <= 0.0f || remaining <= 0.0f) return 0.0f;
        float t = Clamp(remaining / total, 0.0f, 1.0f);
        // Hold near-full for the first half, then clear.
        return Clamp(t * 1.8f, 0.0f, 1.0f);
    }
    void Clear() { remaining = total = 0.0f; }
};

// ---- healing / boost ----------------------------------------------------

enum class HealKind : uint8_t { Bandage, Medkit, EnergyDrink, Count };

struct HealDef {
    const char* name = "";
    const char* shortName = "";
    float useSec = 4.0f;      // channel time
    float healAmount = 0.0f;  // HP on completion (bandage/medkit)
    float healCap = 100.0f;   // cannot heal past this (bandage 75)
    float boostAmount = 0.0f; // boost meter points (drink)
    Color color{1, 1, 1, 1};
};

inline const HealDef& HealDefFor(HealKind kind) {
    static const HealDef defs[size_t(HealKind::Count)] = {
        {"BANDAGE", "BANDAGE", 4.0f, 15.0f, 75.0f, 0.0f,
         {0.88f, 0.84f, 0.72f, 1}},
        {"MEDKIT", "MEDKIT", 8.0f, 100.0f, 100.0f, 0.0f,
         {0.90f, 0.90f, 0.90f, 1}},
        {"ENERGY DRINK", "DRINK", 3.0f, 0.0f, 100.0f, 40.0f,
         {0.15f, 0.65f, 0.95f, 1}},
    };
    size_t i = size_t(kind);
    if (i >= size_t(HealKind::Count)) i = 0;
    return defs[i];
}
inline const char* HealName(HealKind kind) { return HealDefFor(kind).name; }

// Boost meter (energy drink): drains over time, regens HP while it
// holds points and gives a small move-speed scale. PUBG-shaped:
// the drink is for the run + topping past the bandage cap.
struct BoostMeter {
    float points = 0.0f; // 0..100
    static constexpr float kMax = 100.0f;
    static constexpr float kDrainPerSec = 1.6f;
    static constexpr float kRegenPerSec = 1.1f; // HP/s at any points
    void Add(float amount) {
        points = Clamp(points + amount, 0.0f, kMax);
    }
    // Returns HP to regen this tick.
    float Tick(float dt, float health, float maxHealth) {
        if (points <= 0.0f || dt <= 0.0f) return 0.0f;
        points = std::max(0.0f, points - kDrainPerSec * dt);
        if (health >= maxHealth) return 0.0f;
        return std::min(kRegenPerSec * dt, maxHealth - health);
    }
    float SpeedScale() const {
        return points > 60.0f ? 1.06f : points > 0.0f ? 1.03f : 1.0f;
    }
    float Fraction01() const { return Clamp(points / kMax, 0.0f, 1.0f); }
    void Clear() { points = 0.0f; }
};

// Timed use channel (heal / drink) + the animation pose it drives.
// The session owns cancelling rules; this owns timing and pose.
enum class UsePhase : uint8_t { Idle, Raise, Apply, Lower, Done };
struct UsePose {
    float handRaise01 = 0.0f; // hands come up into view
    float bob = 0.0f;         // metres of working bob (wrap / shake)
    float tiltDeg = 0.0f;     // item tilt (drink tips back)
    float swayDeg = 0.0f;     // side sway while applying
};
struct UseChannel {
    bool active = false;
    HealKind kind = HealKind::Bandage;
    float elapsed = 0.0f;
    float duration = 0.0f;

    bool Start(HealKind k) {
        if (active) return false;
        kind = k;
        elapsed = 0.0f;
        duration = HealDefFor(k).useSec;
        active = true;
        return true;
    }
    void Cancel() { active = false; elapsed = 0.0f; }
    // True on the tick the channel completes (item is spent then).
    bool Tick(float dt) {
        if (!active) return false;
        elapsed += dt;
        if (elapsed >= duration) {
            active = false;
            return true;
        }
        return false;
    }
    float Progress01() const {
        return duration > 0.0f
                   ? Clamp(elapsed / duration, 0.0f, 1.0f)
                   : 1.0f;
    }
    float Remaining() const {
        return active ? std::max(0.0f, duration - elapsed) : 0.0f;
    }
    UsePhase Phase() const {
        if (!active) return UsePhase::Idle;
        float p = Progress01();
        if (p < 0.15f) return UsePhase::Raise;
        if (p > 0.88f) return UsePhase::Lower;
        return UsePhase::Apply;
    }
    // Animation pose for the viewmodel: raise in, work the item
    // (bandage wrap bob, medkit two-hand sway, drink tip-back),
    // lower out. Pure function of progress: testable, no renderer.
    UsePose Pose() const {
        UsePose pose;
        if (!active) return pose;
        float p = Progress01();
        float raise = Smoothstep(0.0f, 0.15f, p) *
                      (1.0f - Smoothstep(0.88f, 1.0f, p));
        pose.handRaise01 = raise;
        float work = Smoothstep(0.15f, 0.30f, p) *
                     (1.0f - Smoothstep(0.80f, 0.92f, p));
        switch (kind) {
            case HealKind::Bandage:
                // Wrapping: quick circular bob.
                pose.bob = std::sin(elapsed * 9.0f) * 0.018f * work;
                pose.swayDeg = std::cos(elapsed * 9.0f) * 7.0f * work;
                pose.tiltDeg = -12.0f * raise;
                break;
            case HealKind::Medkit:
                // Two-hand work: slower, deeper sway.
                pose.bob = std::sin(elapsed * 4.5f) * 0.026f * work;
                pose.swayDeg = std::sin(elapsed * 4.5f) * 10.0f * work;
                pose.tiltDeg = -18.0f * raise;
                break;
            case HealKind::EnergyDrink:
                // Raise to the mouth and tip back, hold, lower.
                pose.tiltDeg =
                    (18.0f * raise +
                     55.0f * Smoothstep(0.25f, 0.45f, p) *
                         (1.0f - Smoothstep(0.75f, 0.90f, p)));
                pose.bob = std::sin(elapsed * 6.0f) * 0.006f * work;
                break;
            case HealKind::Count:
                break;
        }
        return pose;
    }
};

// Throw windup pose (holding LMB in throwable mode): arm pulls back
// with charge, release snaps forward. Session feeds charge01.
inline UsePose ThrowPose(float charge01, float release01) {
    UsePose pose;
    float c = Clamp(charge01, 0.0f, 1.0f);
    float r = Clamp(release01, 0.0f, 1.0f);
    pose.handRaise01 = 0.35f + 0.65f * c;
    pose.tiltDeg = -35.0f * c + 70.0f * r; // cock back, snap over
    pose.bob = -0.05f * c + 0.09f * r;
    pose.swayDeg = 10.0f * c * (1.0f - r);
    return pose;
}

// ---- gear: vest + helmet levels -----------------------------------------

enum class GearSlot : uint8_t { Vest, Helmet, Count };

struct GearDef {
    const char* name = "";
    float reduction = 0.0f;   // fraction of damage prevented
    float durability = 0.0f;  // pool that pays for prevented damage
    int lootTier = 0;         // 0 common .. 3 legendary (HUD colour)
};
inline const GearDef& GearDefFor(GearSlot slot, int level) {
    // Level 0 = nothing worn.
    static const GearDef vest[4] = {
        {"NO VEST", 0.0f, 0.0f, 0},
        {"VEST LV1", 0.30f, 80.0f, 0},
        {"VEST LV2", 0.40f, 140.0f, 1},
        {"VEST LV3", 0.55f, 220.0f, 3},
    };
    static const GearDef helmet[4] = {
        {"NO HELMET", 0.0f, 0.0f, 0},
        {"HELMET LV1", 0.30f, 60.0f, 0},
        {"HELMET LV2", 0.40f, 110.0f, 1},
        {"HELMET LV3", 0.55f, 180.0f, 3},
    };
    int lv = std::clamp(level, 0, 3);
    return slot == GearSlot::Helmet ? helmet[lv] : vest[lv];
}

struct GearPiece {
    GearSlot slot = GearSlot::Vest;
    int level = 0;            // 0 = none, 1..3
    float durability = 0.0f;  // remaining; 0 = broken / none

    bool Worn() const { return level > 0; }
    bool Protecting() const { return level > 0 && durability > 0.0f; }
    const GearDef& Def() const { return GearDefFor(slot, level); }
    float MaxDurability() const { return Def().durability; }
    float Durability01() const {
        float maxD = MaxDurability();
        return maxD > 0.0f ? Clamp(durability / maxD, 0.0f, 1.0f) : 0.0f;
    }
    // Effective protection right now (0 when broken). Used to decide
    // whether a ground piece is an upgrade worth swapping for.
    float Score() const {
        return Protecting() ? Def().reduction * (0.35f + 0.65f *
                                                  Durability01())
                            : 0.0f;
    }
    std::string Label() const {
        if (!Worn()) return Def().name;
        char buf[48];
        std::snprintf(buf, sizeof(buf), "%s %d/%d%s", Def().name,
                      int(std::ceil(durability)),
                      int(MaxDurability()),
                      durability <= 0.0f ? " BROKEN" : "");
        return buf;
    }
};
inline GearPiece MakeGear(GearSlot slot, int level,
                          float durability = -1.0f) {
    GearPiece piece;
    piece.slot = slot;
    piece.level = std::clamp(level, 0, 3);
    piece.durability = durability >= 0.0f
                           ? std::min(durability, piece.MaxDurability())
                           : piece.MaxDurability();
    if (piece.level == 0) piece.durability = 0.0f;
    return piece;
}

struct DamageResult {
    float healthDamage = 0.0f; // what reaches HP
    float absorbed = 0.0f;     // what gear prevented (durability paid)
    bool brokePiece = false;   // a piece hit 0 durability on this hit
    GearSlot hitSlot = GearSlot::Vest;
};

// One character's vest + helmet.
struct ArmorSet {
    GearPiece vest = MakeGear(GearSlot::Vest, 0);
    GearPiece helmet = MakeGear(GearSlot::Helmet, 0);

    GearPiece& Piece(GearSlot slot) {
        return slot == GearSlot::Helmet ? helmet : vest;
    }
    const GearPiece& Piece(GearSlot slot) const {
        return slot == GearSlot::Helmet ? helmet : vest;
    }
    void Clear() {
        vest = MakeGear(GearSlot::Vest, 0);
        helmet = MakeGear(GearSlot::Helmet, 0);
    }
    // Total remaining durability (legacy HUD / squad bar points).
    float TotalDurability() const {
        return vest.durability + helmet.durability;
    }
    float MaxDurability() const {
        return vest.MaxDurability() + helmet.MaxDurability();
    }
    // Route a hit: headshot -> helmet, else vest. bypass01 is the
    // fraction that ignores gear (1 = zone/drowning, 0.5 = fire).
    // Durability pays 1:1 for prevented damage; if the pool cannot
    // cover the full reduction, protection scales down with it.
    DamageResult ApplyDamage(float damage, bool headshot,
                             float bypass01 = 0.0f) {
        DamageResult result;
        result.healthDamage = std::max(0.0f, damage);
        result.hitSlot = headshot ? GearSlot::Helmet : GearSlot::Vest;
        if (damage <= 0.0f) return result;
        GearPiece& piece = Piece(result.hitSlot);
        float bypass = Clamp(bypass01, 0.0f, 1.0f);
        if (!piece.Protecting() || bypass >= 1.0f) return result;
        float want = damage * (1.0f - bypass) * piece.Def().reduction;
        float absorbed = std::min(want, piece.durability);
        piece.durability -= absorbed;
        if (piece.durability <= 0.0f) {
            piece.durability = 0.0f;
            result.brokePiece = absorbed > 0.0f;
        }
        result.absorbed = absorbed;
        result.healthDamage = damage - absorbed;
        return result;
    }
    // Equip a ground piece. Only swaps when it is actually better
    // (Score), unless force. Returns the piece taken off (level 0 =
    // nothing to drop) and whether the swap happened.
    bool Equip(const GearPiece& incoming, GearPiece& takenOff,
               bool force = false) {
        GearPiece& current = Piece(incoming.slot);
        takenOff = MakeGear(incoming.slot, 0);
        if (!incoming.Worn()) return false;
        if (!force && incoming.Score() <= current.Score() + 1e-4f)
            return false;
        takenOff = current;
        current = incoming;
        return true;
    }
};

// ---- carried consumables ------------------------------------------------

struct ConsumableInventory {
    int throwables[size_t(ThrowableKind::Count)] = {};
    int heals[size_t(HealKind::Count)] = {};
    int repairKits = 0; // vehicle repair kits (vehicle_damage.h)
    // Caps keep one crate from filling the bag (PUBG-ish stack sizes).
    static constexpr int kThrowableCap = 6;  // per kind
    static constexpr int kBandageCap = 20;
    static constexpr int kMedkitCap = 5;
    static constexpr int kDrinkCap = 8;

    static int HealCap(HealKind kind) {
        switch (kind) {
            case HealKind::Bandage: return kBandageCap;
            case HealKind::Medkit: return kMedkitCap;
            case HealKind::EnergyDrink: return kDrinkCap;
            case HealKind::Count: return 0;
        }
        return 0;
    }
    int ThrowableCount(ThrowableKind kind) const {
        return throwables[size_t(kind)];
    }
    int HealCount(HealKind kind) const { return heals[size_t(kind)]; }
    int TotalThrowables() const {
        int total = 0;
        for (int n : throwables) total += n;
        return total;
    }
    // Returns how many were actually taken (cap-aware).
    int AddThrowable(ThrowableKind kind, int count) {
        int& slot = throwables[size_t(kind)];
        int take = std::clamp(count, 0, kThrowableCap - slot);
        slot += take;
        return take;
    }
    int AddHeal(HealKind kind, int count) {
        int& slot = heals[size_t(kind)];
        int take = std::clamp(count, 0, HealCap(kind) - slot);
        slot += take;
        return take;
    }
    bool SpendThrowable(ThrowableKind kind) {
        int& slot = throwables[size_t(kind)];
        if (slot <= 0) return false;
        --slot;
        return true;
    }
    int RepairKitCount() const { return repairKits; }
    int AddRepairKit(int count) {
        int take = std::clamp(count, 0,
                              RepairKit().carryCap - repairKits);
        repairKits += take;
        return take;
    }
    bool SpendRepairKit() {
        if (repairKits <= 0) return false;
        --repairKits;
        return true;
    }
    bool SpendHeal(HealKind kind) {
        int& slot = heals[size_t(kind)];
        if (slot <= 0) return false;
        --slot;
        return true;
    }
    void Clear() {
        for (int& n : throwables) n = 0;
        for (int& n : heals) n = 0;
        repairKits = 0;
    }
    // Next kind with stock, cycling from `from` (key 4 behaviour).
    // Returns `from` when nothing is carried.
    ThrowableKind NextThrowable(ThrowableKind from) const {
        for (int i = 1; i <= int(ThrowableKind::Count); ++i) {
            auto kind = ThrowableKind(
                (int(from) + i) % int(ThrowableKind::Count));
            if (ThrowableCount(kind) > 0) return kind;
        }
        return from;
    }
    // Smart heal pick for key 5: medkit when badly hurt (or when it
    // is all you have), bandage for a top-up under its cap. False =
    // nothing usable at this health.
    bool PickHeal(float health, float maxHealth, HealKind& out) const {
        bool haveBandage = HealCount(HealKind::Bandage) > 0 &&
                           health < HealDefFor(HealKind::Bandage).healCap;
        bool haveMedkit = HealCount(HealKind::Medkit) > 0 &&
                          health < maxHealth - 1.0f;
        if (haveMedkit && (health <= 50.0f || !haveBandage)) {
            out = HealKind::Medkit;
            return true;
        }
        if (haveBandage) {
            out = HealKind::Bandage;
            return true;
        }
        if (haveMedkit) {
            out = HealKind::Medkit;
            return true;
        }
        return false;
    }
};

// ---- simulated throwables + effect volumes ------------------------------

struct ThrownItem {
    uint32_t id = 0;
    ThrowableKind kind = ThrowableKind::Frag;
    Vec3 position;
    Vec3 velocity;
    float fuseRemaining = 0.0f;
    float age = 0.0f;
    int bounces = 0;
    bool resting = false;
    bool detonated = false;
    uint32_t ownerId = 0;   // gamemode id (0 = local player)
    float spinDeg = 0.0f;   // visual tumble
    float spinRate = 540.0f;
};

struct SmokeVolume {
    uint32_t id = 0;
    Vec3 center;            // base centre (ground)
    float radius = 0.0f;    // current, grows to maxRadius
    float maxRadius = 0.0f;
    float height = 3.2f;
    float remaining = 0.0f;
    float total = 0.0f;
    uint32_t ownerId = 0;

    float Density01() const {
        if (remaining <= 0.0f || total <= 0.0f) return 0.0f;
        float grow = Clamp(radius / std::max(0.01f, maxRadius), 0.0f, 1.0f);
        float fade = Clamp(remaining / 4.0f, 0.0f, 1.0f); // last 4 s thin out
        return grow * fade;
    }
    bool Contains(Vec3 p) const {
        Vec3 d = p - center;
        float horiz = std::sqrt(d.x * d.x + d.y * d.y);
        return horiz <= radius && d.z >= -0.5f && d.z <= height;
    }
    // How much of segment a->b passes through the volume, 0..1
    // (sampled; volumes are fat and few, this is cheap and stable).
    float SegmentOcclusion01(Vec3 a, Vec3 b) const {
        if (Density01() <= 0.0f) return 0.0f;
        float segLen = (b - a).Length();
        // Sample finely enough that a long sight line cannot step
        // over the volume between samples.
        int samples = int(Clamp(segLen / 0.75f, 12.0f, 96.0f));
        int inside = 0;
        for (int i = 0; i <= samples; ++i) {
            Vec3 p = a + (b - a) * (float(i) / float(samples));
            if (Contains(p)) ++inside;
        }
        // Occlusion follows metres of path inside the smoke, not
        // the fraction of the whole line: crossing the full volume
        // blocks sight at any range, clipping the edge does not.
        float insideLen = segLen * float(inside) / float(samples + 1);
        return Clamp(insideLen / 3.5f, 0.0f, 1.0f) * Density01();
    }
};

struct FireZone {
    uint32_t id = 0;
    Vec3 center;            // ground centre
    float radius = 0.0f;
    float remaining = 0.0f;
    float total = 0.0f;
    float dps = 0.0f;
    uint32_t ownerId = 0;

    bool Contains(Vec3 p) const {
        Vec3 d = p - center;
        float horiz = std::sqrt(d.x * d.x + d.y * d.y);
        return horiz <= radius && d.z >= -0.6f && d.z <= 2.2f;
    }
    float Intensity01() const {
        if (remaining <= 0.0f || total <= 0.0f) return 0.0f;
        return Clamp(remaining / 2.5f, 0.15f, 1.0f);
    }
    // Burn damage for standing at p for dt (edge = half rate).
    float DamageAt(Vec3 p, float dt) const {
        if (remaining <= 0.0f || !Contains(p)) return 0.0f;
        Vec3 d = p - center;
        float horiz = std::sqrt(d.x * d.x + d.y * d.y);
        float edge = horiz > radius * 0.75f ? 0.55f : 1.0f;
        return dps * edge * Intensity01() * dt;
    }
};

enum class ThrowableEventKind : uint8_t {
    Bounced,     // body hit a surface (sound / spark)
    Detonated,   // frag / flash popped at position
    SmokeStarted,
    FireStarted, // molotov broke
    SmokeEnded,
    FireEnded,
};
struct ThrowableEvent {
    ThrowableEventKind kind = ThrowableEventKind::Detonated;
    ThrowableKind throwable = ThrowableKind::Frag;
    uint32_t id = 0;
    uint32_t ownerId = 0;
    Vec3 position;
    float strength = 1.0f; // bounce impact speed / blast scale
};

// Launch velocity for a throw: aim dir tilted up by the arc bias
// (so a level aim still lobs), speed by charge, plus most of the
// thrower's own velocity. underhand = short soft toss (RMB in PUBG).
inline Vec3 ThrowVelocity(ThrowableKind kind, Vec3 aimDir,
                          Vec3 throwerVelocity, float charge01,
                          bool underhand = false) {
    const ThrowableDef& d = ThrowableDefFor(kind);
    Vec3 dir = aimDir.Normalized();
    if (dir.Length() < 0.5f) dir = {1, 0, 0};
    float bias = underhand ? 0.35f : d.arcBias;
    dir = (dir + Vec3{0, 0, bias}).Normalized();
    float speed = underhand
                      ? 5.5f
                      : Lerp(d.minThrowSpeed, d.throwSpeed,
                             Clamp(charge01, 0.0f, 1.0f));
    return dir * speed + throwerVelocity * 0.75f;
}

// Owns every live thrown body + smoke/fire volume. Update steps
// bodies against the physics world (world may be null: flat z=0
// floor, for tests) and returns events for the session to resolve.
class ThrowableSystem {
public:
    std::vector<ThrownItem> thrown;
    std::vector<SmokeVolume> smokes;
    std::vector<FireZone> fires;

    void Clear() {
        thrown.clear();
        smokes.clear();
        fires.clear();
    }
    bool Empty() const {
        return thrown.empty() && smokes.empty() && fires.empty();
    }

    // Release a throwable. cookSec burns fuse before release (frag
    // held in hand); the fuse never goes below a hair so a cooked
    // grenade still leaves the hand before it pops.
    uint32_t Throw(ThrowableKind kind, Vec3 origin, Vec3 velocity,
                   uint32_t ownerId, float cookSec = 0.0f) {
        ThrownItem item;
        item.id = nextId_++;
        item.kind = kind;
        item.position = origin;
        item.velocity = velocity;
        item.ownerId = ownerId;
        const ThrowableDef& d = ThrowableDefFor(kind);
        item.fuseRemaining =
            d.igniteOnImpact
                ? 0.0f
                : std::max(0.05f, d.fuseSec - std::max(0.0f, cookSec));
        item.spinRate = 420.0f + float(item.id % 5) * 90.0f;
        thrown.push_back(item);
        return item.id;
    }

    std::vector<ThrowableEvent> Update(float dt,
                                       const physics::World* world,
                                       Vec3 wind = {}) {
        std::vector<ThrowableEvent> events;
        if (dt <= 0.0f) return events;
        // Volumes age + drift with the wind (smoke only).
        for (auto& smoke : smokes) {
            smoke.remaining -= dt;
            smoke.radius = std::min(smoke.maxRadius,
                                    smoke.radius + dt * 1.8f);
            smoke.center.x += wind.x * 0.35f * dt;
            smoke.center.y += wind.y * 0.35f * dt;
            if (smoke.remaining <= 0.0f)
                events.push_back({ThrowableEventKind::SmokeEnded,
                                  ThrowableKind::Smoke, smoke.id,
                                  smoke.ownerId, smoke.center, 1.0f});
        }
        smokes.erase(std::remove_if(smokes.begin(), smokes.end(),
                                    [](const SmokeVolume& s) {
                                        return s.remaining <= 0.0f;
                                    }),
                     smokes.end());
        for (auto& fire : fires) {
            fire.remaining -= dt;
            if (fire.remaining <= 0.0f)
                events.push_back({ThrowableEventKind::FireEnded,
                                  ThrowableKind::Molotov, fire.id,
                                  fire.ownerId, fire.center, 1.0f});
        }
        fires.erase(std::remove_if(fires.begin(), fires.end(),
                                   [](const FireZone& f) {
                                       return f.remaining <= 0.0f;
                                   }),
                    fires.end());

        // Bodies, substepped so a fast throw cannot tunnel a wall.
        for (auto& item : thrown) {
            if (item.detonated) continue;
            const ThrowableDef& d = ThrowableDefFor(item.kind);
            float remaining = dt;
            while (remaining > 0.0f && !item.detonated) {
                float step = std::min(remaining, 1.0f / 120.0f);
                remaining -= step;
                item.age += step;
                item.spinDeg += item.spinRate * step;
                if (!d.igniteOnImpact) {
                    item.fuseRemaining -= step;
                    if (item.fuseRemaining <= 0.0f) {
                        Detonate(item, events);
                        break;
                    }
                }
                if (item.resting) continue;
                item.velocity.z -= d.gravity * step;
                // Light drag + wind push, like a real light body.
                item.velocity =
                    item.velocity + (wind - item.velocity) * (0.06f * step);
                Vec3 from = item.position;
                Vec3 to = from + item.velocity * step;
                Vec3 seg = to - from;
                float segLen = seg.Length();
                bool hitSurface = false;
                Vec3 hitPoint = to, hitNormal{0, 0, 1};
                if (world && segLen > 1e-5f) {
                    physics::Hit hit = world->Raycast(
                        {from, seg / segLen, segLen + d.radius},
                        physics::Layer::World);
                    if (hit.hit) {
                        hitSurface = true;
                        hitPoint = hit.point + hit.normal * d.radius;
                        hitNormal = hit.normal.Normalized();
                        if (hitNormal.Length() < 0.5f)
                            hitNormal = {0, 0, 1};
                    }
                } else if (to.z < d.radius) {
                    hitSurface = true;
                    hitPoint = {to.x, to.y, d.radius};
                    hitNormal = {0, 0, 1};
                }
                if (!hitSurface) {
                    item.position = to;
                    continue;
                }
                float impactSpeed = item.velocity.Length();
                item.position = hitPoint;
                ++item.bounces;
                events.push_back({ThrowableEventKind::Bounced, item.kind,
                                  item.id, item.ownerId, hitPoint,
                                  impactSpeed});
                if (d.igniteOnImpact) {
                    // Molotov shatters where it lands. A gentle
                    // underhand onto soft ground still breaks: it
                    // is a glass bottle of fuel.
                    Detonate(item, events);
                    break;
                }
                // Reflect: normal part flips with restitution, the
                // tangential part keeps friction of its speed.
                float vn = item.velocity.Dot(hitNormal);
                Vec3 tangent = item.velocity - hitNormal * vn;
                // Ground contact scrubs extra speed (rolling
                // friction) so grenades settle instead of skating
                // across the room; wall bounces stay lively.
                float friction = d.friction *
                                 (hitNormal.z > 0.7f ? 0.62f : 1.0f);
                Vec3 reflected =
                    tangent * friction - hitNormal * (vn * d.restitution);
                item.velocity = reflected;
                item.spinRate *= 0.55f;
                // Sleep: slow + mostly-flat contact = roll to rest.
                if (reflected.Length() < 1.1f && hitNormal.z > 0.55f) {
                    item.velocity = {};
                    item.resting = true;
                } else {
                    // Nudge off the surface so the next substep's
                    // ray does not instantly re-hit it.
                    item.position =
                        item.position + hitNormal * (d.radius * 0.6f);
                }
            }
        }
        thrown.erase(std::remove_if(thrown.begin(), thrown.end(),
                                    [](const ThrownItem& t) {
                                        return t.detonated;
                                    }),
                     thrown.end());
        return events;
    }

    // Strongest smoke occlusion along a sight line, 0..1. Bots treat
    // >0.55 as no line of sight; the HUD fades vision by it.
    float SmokeOcclusion01(Vec3 a, Vec3 b) const {
        float best = 0.0f;
        for (const auto& smoke : smokes)
            best = std::max(best, smoke.SegmentOcclusion01(a, b));
        return best;
    }
    float SmokeDensityAt(Vec3 p) const {
        float best = 0.0f;
        for (const auto& smoke : smokes)
            if (smoke.Contains(p))
                best = std::max(best, smoke.Density01());
        return best;
    }
    // Total burn damage at a point this tick + who lit it (kill
    // credit goes to the strongest zone's owner).
    float FireDamageAt(Vec3 p, float dt, uint32_t* ownerOut = nullptr) const {
        float total = 0.0f;
        float best = 0.0f;
        uint32_t owner = 0xFFFFFFFFu;
        for (const auto& fire : fires) {
            float dmg = fire.DamageAt(p, dt);
            total += dmg;
            if (dmg > best) { best = dmg; owner = fire.ownerId; }
        }
        if (ownerOut) *ownerOut = owner;
        return total;
    }

private:
    void Detonate(ThrownItem& item,
                  std::vector<ThrowableEvent>& events) {
        item.detonated = true;
        const ThrowableDef& d = ThrowableDefFor(item.kind);
        switch (item.kind) {
            case ThrowableKind::Frag:
            case ThrowableKind::Flash:
                events.push_back({ThrowableEventKind::Detonated,
                                  item.kind, item.id, item.ownerId,
                                  item.position, 1.0f});
                break;
            case ThrowableKind::Smoke: {
                SmokeVolume smoke;
                smoke.id = item.id;
                smoke.center = item.position;
                smoke.center.z -= d.radius; // base on the ground
                smoke.radius = 0.6f;
                smoke.maxRadius = d.smokeRadius;
                smoke.remaining = smoke.total = d.smokeSec;
                smoke.ownerId = item.ownerId;
                smokes.push_back(smoke);
                events.push_back({ThrowableEventKind::SmokeStarted,
                                  item.kind, item.id, item.ownerId,
                                  item.position, 1.0f});
                break;
            }
            case ThrowableKind::Molotov: {
                FireZone fire;
                fire.id = item.id;
                fire.center = item.position;
                fire.center.z -= d.radius;
                fire.radius = d.fireRadius;
                fire.remaining = fire.total = d.fireSec;
                fire.dps = d.fireDps;
                fire.ownerId = item.ownerId;
                fires.push_back(fire);
                events.push_back({ThrowableEventKind::FireStarted,
                                  item.kind, item.id, item.ownerId,
                                  item.position, 1.0f});
                break;
            }
            case ThrowableKind::Count:
                break;
        }
    }
    uint32_t nextId_ = 1;
};

// Deterministic effect puffs for the renderer (smoke billboards,
// fire flames): same trick as AirdropSmokePuffs, seeded per volume.
struct EffectPuff {
    Vec3 position;
    float radius = 0.5f;
    float alpha01 = 0.5f;
    float heat01 = 0.0f; // fire: 1 = white-hot core, 0 = ember edge
};
inline std::vector<EffectPuff> SmokePuffsFor(const SmokeVolume& smoke,
                                             float timeSec, Vec3 wind,
                                             int count = 26) {
    std::vector<EffectPuff> out;
    float density = smoke.Density01();
    if (density <= 0.0f || count <= 0) return out;
    for (int i = 0; i < count; ++i) {
        float seed = float(smoke.id * 37u + uint32_t(i) * 101u);
        float phase = std::fmod(timeSec * 0.10f + seed * 0.618f, 1.0f);
        float ang = seed * 2.399f + timeSec * 0.05f; // golden-angle fill
        float rr = smoke.radius * std::sqrt(
                       std::fmod(seed * 0.754877f, 1.0f)) * 0.92f;
        EffectPuff puff;
        puff.position = smoke.center +
                        Vec3{std::cos(ang) * rr + wind.x * phase * 1.2f,
                             std::sin(ang) * rr + wind.y * phase * 1.2f,
                             0.35f + phase * (smoke.height - 0.5f)};
        puff.radius = Lerp(0.9f, 2.1f, phase) *
                      Clamp(smoke.radius / 3.0f, 0.4f, 1.4f);
        puff.alpha01 = (1.0f - phase * 0.55f) * 0.34f * density;
        out.push_back(puff);
    }
    return out;
}
inline std::vector<EffectPuff> FirePuffsFor(const FireZone& fire,
                                            float timeSec, int count = 30) {
    std::vector<EffectPuff> out;
    float intensity = fire.Intensity01();
    if (intensity <= 0.0f || count <= 0) return out;
    for (int i = 0; i < count; ++i) {
        float seed = float(fire.id * 53u + uint32_t(i) * 71u);
        float phase = std::fmod(timeSec * 1.6f + seed * 0.618f, 1.0f);
        float ang = seed * 2.399f;
        float rr = fire.radius *
                   std::sqrt(std::fmod(seed * 0.754877f, 1.0f)) * 0.95f;
        EffectPuff puff;
        puff.position = fire.center +
                        Vec3{std::cos(ang) * rr, std::sin(ang) * rr,
                             0.15f + phase * 1.5f};
        puff.radius = Lerp(0.55f, 0.22f, phase);
        puff.alpha01 = (1.0f - phase) * 0.75f * intensity;
        puff.heat01 = (1.0f - phase) *
                      (1.0f - rr / std::max(0.01f, fire.radius));
        out.push_back(puff);
    }
    return out;
}

} // namespace ne::game
