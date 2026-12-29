// vehicle_damage.h - shared vehicle damage states, smoke/fire
// effect puffs and the repair kit. Header-only, deterministic,
// same style as vehicle.h / water.h. Z-up, metres.
//
// Every rideable (buggy, boat, helicopter, plane) carries a
// VehicleDamage tracker next to its health pool. The owning class
// keeps `health` (existing HUD/net code reads it directly) and
// calls damage.Tick(health, maxHealth, dt) once per step; Tick
// classifies the hull, burns a flaming hull down toward wreck,
// and reports state-entry events + occupant burn so the session
// can play sounds / hurt the driver. Repair is a timed channel
// (RepairChannel) fed by repair-kit loot: it restores a chunk of
// hull, clears smoke/fire, and cannot raise a wreck (0 HP stays
// dead - no zombie vehicles).
#pragma once
#include <core/math.h>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <vector>

namespace ne::game {

// Hull condition ladder, worst last. Thresholds are fractions of
// max health (see VehicleDamageStateFor).
enum class VehicleDamageState : uint8_t {
    Intact,      // > 75%: no visible damage
    Scuffed,     // > 50%: paint/dents only (HUD colour shifts)
    LightSmoke,  // > 30%: thin grey smoke, engine down on power
    HeavySmoke,  // > 15%: thick black smoke, power badly down
    Burning,     // > 0%:  flames + smoke, hull burns to wreck,
                 //        occupant takes burn damage
    Wreck,       // 0%: burnt-out hulk, not enterable/repairable
};

inline VehicleDamageState VehicleDamageStateFor(float health,
                                                float maxHealth) {
    if (maxHealth <= 0.0f || health <= 0.0f)
        return VehicleDamageState::Wreck;
    const float f = health / maxHealth;
    if (f > 0.75f) return VehicleDamageState::Intact;
    if (f > 0.50f) return VehicleDamageState::Scuffed;
    if (f > 0.30f) return VehicleDamageState::LightSmoke;
    if (f > 0.15f) return VehicleDamageState::HeavySmoke;
    return VehicleDamageState::Burning;
}

inline const char* VehicleDamageStateName(VehicleDamageState s) {
    switch (s) {
        case VehicleDamageState::Intact: return "INTACT";
        case VehicleDamageState::Scuffed: return "DAMAGED";
        case VehicleDamageState::LightSmoke: return "SMOKING";
        case VehicleDamageState::HeavySmoke: return "HEAVY SMOKE";
        case VehicleDamageState::Burning: return "ON FIRE";
        case VehicleDamageState::Wreck: return "WRECK";
    }
    return "?";
}

// Events from one VehicleDamage::Tick, for sound/HUD wiring.
struct VehicleDamageEvents {
    bool enteredSmoke = false;  // crossed into Light/HeavySmoke
    bool enteredFire = false;   // crossed into Burning
    bool becameWreck = false;   // hull hit 0 (incl. burn-out)
    bool repaired = false;      // state improved via Repair()
    float burnDamage = 0.0f;    // hull HP burned away this tick
    float occupantDamage = 0.0f; // HP to apply to a seated driver
};

class VehicleDamage {
public:
    VehicleDamageState state = VehicleDamageState::Intact;
    float timeInState = 0.0f;
    // Burn tuning: a flaming hull loses this fraction of max HP
    // per second (so ~15% hull burns out in ~5 s), and a seated
    // occupant takes flat burn DPS - get out or repair fast.
    float burnFractionPerSec = 0.03f;
    float occupantBurnDps = 6.0f;

    void Reset() {
        state = VehicleDamageState::Intact;
        timeInState = 0.0f;
    }
    bool Smoking() const {
        return state == VehicleDamageState::LightSmoke ||
               state == VehicleDamageState::HeavySmoke ||
               state == VehicleDamageState::Burning;
    }
    bool Burning() const {
        return state == VehicleDamageState::Burning;
    }
    // 0 = no smoke .. 1 = thickest (burning). Drives puff count,
    // alpha and darkness in the renderer.
    float Smoke01() const {
        switch (state) {
            case VehicleDamageState::LightSmoke: return 0.35f;
            case VehicleDamageState::HeavySmoke: return 0.75f;
            case VehicleDamageState::Burning: return 1.0f;
            case VehicleDamageState::Wreck: return 0.25f; // smoulder
            default: return 0.0f;
        }
    }
    float Fire01() const { return Burning() ? 1.0f : 0.0f; }
    // Engine output scale: a smoking engine limps, a burning one
    // barely pulls. Applied by buggy/boat/aircraft drive forces.
    float PowerScale() const {
        switch (state) {
            case VehicleDamageState::LightSmoke: return 0.85f;
            case VehicleDamageState::HeavySmoke: return 0.62f;
            case VehicleDamageState::Burning: return 0.40f;
            case VehicleDamageState::Wreck: return 0.0f;
            default: return 1.0f;
        }
    }
    // HUD bar colour for a health fraction (green->amber->red).
    static Color HealthColor(float health, float maxHealth) {
        const float f = maxHealth > 0.0f
                            ? Clamp(health / maxHealth, 0.0f, 1.0f)
                            : 0.0f;
        if (f > 0.5f)
            return {Lerp(0.95f, 0.25f, (f - 0.5f) * 2.0f), 0.85f,
                    0.25f, 1.0f};
        return {0.95f, Lerp(0.15f, 0.85f, f * 2.0f), 0.15f, 1.0f};
    }

    // Advance one step. `health` is the owner's pool (burn damage
    // is subtracted in place); `occupied` gates occupant burn.
    // Call every step even when parked: a burning hulk left alone
    // still burns out to a wreck.
    VehicleDamageEvents Tick(float& health, float maxHealth,
                             bool occupied, float dt) {
        VehicleDamageEvents ev;
        if (dt <= 0.0f || maxHealth <= 0.0f) return ev;
        // Classify first so a hull shot straight into Burning
        // starts burning this same tick.
        Classify(health, maxHealth, ev);
        if (state == VehicleDamageState::Burning && health > 0.0f) {
            ev.burnDamage =
                std::min(health, maxHealth * burnFractionPerSec * dt);
            health -= ev.burnDamage;
            if (occupied)
                ev.occupantDamage = occupantBurnDps * dt;
            Classify(health, maxHealth, ev);
        }
        timeInState += dt;
        return ev;
    }

    // Repair-kit application: restore `amount` HP, capped at max.
    // A wreck (health <= 0) cannot be repaired. Returns HP gained.
    float Repair(float& health, float maxHealth, float amount) {
        if (health <= 0.0f || amount <= 0.0f || maxHealth <= 0.0f)
            return 0.0f;
        const float before = health;
        health = std::min(maxHealth, health + amount);
        VehicleDamageEvents ignored;
        Classify(health, maxHealth, ignored);
        return health - before;
    }
    bool CanRepair(float health, float maxHealth) const {
        return health > 0.0f && health < maxHealth - 0.5f;
    }

private:
    void Classify(float health, float maxHealth,
                  VehicleDamageEvents& ev) {
        const VehicleDamageState next =
            VehicleDamageStateFor(health, maxHealth);
        if (next == state) return;
        const bool wasSmoking = Smoking();
        const bool wasBurning = Burning();
        if (int(next) < int(state)) ev.repaired = true;
        state = next;
        timeInState = 0.0f;
        if (Smoking() && !wasSmoking) ev.enteredSmoke = true;
        if (Burning() && !wasBurning) ev.enteredFire = true;
        if (state == VehicleDamageState::Wreck) ev.becameWreck = true;
    }
};

// ---- repair kit -----------------------------------------------------------

struct RepairKitDef {
    const char* name = "REPAIR KIT";
    float useSec = 6.0f;         // channel time standing at the hull
    float repairFraction = 0.60f; // of max HP restored per kit
    float range = 4.5f;          // metres from hull centre to use
    int carryCap = 3;
};
inline const RepairKitDef& RepairKit() {
    static const RepairKitDef def;
    return def;
}

// Timed repair channel. The session owns start/cancel rules
// (range, movement, taking fire, vehicle moving off); this owns
// timing + progress so HUD/tests share one source of truth.
// The kit is spent on completion, not on start (cancel = kept),
// matching the heal channel in consumables.h.
struct RepairChannel {
    bool active = false;
    float elapsed = 0.0f;
    float duration = 0.0f;
    // Which hull is being repaired, session-defined key
    // (kind-tagged index; -1 = none). Opaque to this struct.
    int targetKey = -1;

    bool Start(int key) {
        if (active) return false;
        targetKey = key;
        elapsed = 0.0f;
        duration = RepairKit().useSec;
        active = true;
        return true;
    }
    void Cancel() {
        active = false;
        elapsed = 0.0f;
        targetKey = -1;
    }
    // True on the tick the channel completes.
    bool Tick(float dt) {
        if (!active || dt <= 0.0f) return false;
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
    // HP one kit restores on a hull with this max health.
    static float RepairAmount(float maxHealth) {
        return maxHealth * RepairKit().repairFraction;
    }
};

// ---- smoke / fire puffs (renderer) ---------------------------------------

// One billboard puff. kind: 0 = smoke (grey, alpha = density),
// 1 = flame (heat01 drives yellow-white core -> orange edge).
struct VehiclePuff {
    Vec3 position;
    float radius = 0.5f;
    float alpha01 = 0.5f;
    float heat01 = 0.0f;
    uint8_t kind = 0;
};

// Deterministic puffs for a damaged hull, seeded per vehicle id
// (same trick as SmokePuffsFor / AirdropSmokePuffs): smoke rises
// and trails behind a moving hull, flames lick at the engine bay.
// `origin` = engine bay world point, `velocity` = hull velocity,
// `scale` = hull size factor (buggy 1, boat 1.2, aircraft 1.6).
inline std::vector<VehiclePuff> VehicleDamagePuffs(
    const VehicleDamage& damage, Vec3 origin, Vec3 velocity,
    float timeSec, uint32_t seedId, float scale = 1.0f) {
    std::vector<VehiclePuff> out;
    const float smoke = damage.Smoke01();
    const float fire = damage.Fire01();
    if (smoke <= 0.0f && fire <= 0.0f) return out;
    const int smokeCount = int(6.0f + smoke * 20.0f);
    for (int i = 0; i < smokeCount; ++i) {
        const float seed = float(seedId * 131u + uint32_t(i) * 57u);
        const float phase =
            std::fmod(timeSec * 0.45f + seed * 0.618f, 1.0f);
        const float ang = seed * 2.399f + timeSec * 0.3f;
        const float rr = 0.35f * scale * (0.4f + phase);
        VehiclePuff puff;
        // Rise + drift back along the hull's motion (trail).
        puff.position =
            origin + Vec3{std::cos(ang) * rr, std::sin(ang) * rr,
                          phase * 2.6f * scale} -
            velocity * (phase * 0.55f);
        puff.radius = Lerp(0.35f, 1.35f, phase) * scale *
                      (0.6f + smoke * 0.6f);
        puff.alpha01 =
            (1.0f - phase * 0.75f) * 0.42f * smoke;
        puff.kind = 0;
        out.push_back(puff);
    }
    if (fire > 0.0f) {
        const int fireCount = 16;
        for (int i = 0; i < fireCount; ++i) {
            const float seed =
                float(seedId * 71u + uint32_t(i) * 113u);
            const float phase =
                std::fmod(timeSec * 1.9f + seed * 0.618f, 1.0f);
            const float ang = seed * 2.399f;
            const float rr = 0.55f * scale *
                             std::sqrt(std::fmod(seed * 0.754877f,
                                                 1.0f));
            VehiclePuff puff;
            puff.position =
                origin + Vec3{std::cos(ang) * rr,
                              std::sin(ang) * rr,
                              0.10f + phase * 1.35f * scale} -
                velocity * (phase * 0.18f);
            puff.radius = Lerp(0.55f, 0.20f, phase) * scale;
            puff.alpha01 = (1.0f - phase) * 0.85f * fire;
            puff.heat01 = (1.0f - phase) *
                          (1.0f - rr / (0.6f * scale));
            puff.kind = 1;
            out.push_back(puff);
        }
    }
    return out;
}

} // namespace ne::game
