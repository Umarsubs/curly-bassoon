// weapon.h - firearms: fire modes, ballistics, recoil, attachments.
// Data-driven defs (load from assets), runtime state per instance.
// Hitscan for close range, simulated projectiles beyond (BR ranges).
#pragma once
#include <core/math.h>
#include <physics/physics.h>
#include <cstdint>
#include <string>
#include <vector>
#include <array>
#include <cmath>
#include <algorithm>

namespace ne::game {

enum class FireMode : uint8_t { Safe, Semi, Burst, Auto, Bolt, Pump };
enum class WeaponClass : uint8_t { Pistol, SMG, AR, LMG, DMR, Sniper, Shotgun, Melee, Throwable };
enum class AmmoType : uint8_t { Light, Medium, Heavy, Shells, Sniper, Energy, None };
enum class AttachSlot : uint8_t { Optic, Muzzle, Grip, Stock, Mag, Laser, Barrel, Count };

// Lootable attachment catalog ids (AttachmentCatalog below).
enum class AttachmentId : int {
    None = -1, RedDot, Scope2x, Scope4x, Suppressor, Compensator,
    Grip, ExtendedMag, Laser, Count
};

struct AttachmentDef {
    std::string name;        // "RED DOT"
    std::string description; // inventory stat line
    AttachmentId id = AttachmentId::None;
    AttachSlot slot = AttachSlot::Optic;
    float recoilScale = 1.0f, adsTimeScale = 1.0f, hipSpreadScale = 1.0f;
    float adsSpreadScale = 1.0f, spreadPerShotScale = 1.0f;
    float reloadTimeScale = 1.0f;
    float velocityScale = 1.0f, adsZoom = 1.0f; // optic magnification
    float soundScale = 1.0f, flashScale = 1.0f; // muzzle devices
    int magBonus = 0;
    bool suppressor = false;
};

// The 8 lootable attachments: red dot / 2x / 4x optics, suppressor,
// compensator, grip, extended mag, laser. Static storage; Weapon
// instances point at these defs.
inline const AttachmentDef& AttachmentCatalogDef(AttachmentId id) {
    static const std::array<AttachmentDef, size_t(AttachmentId::Count)> defs = [] {
        std::array<AttachmentDef, size_t(AttachmentId::Count)> d;
        auto set = [&](AttachmentId i, const char* name, const char* desc,
                       AttachSlot slot) {
            AttachmentDef& a = d[size_t(i)];
            a.id = i; a.name = name; a.description = desc; a.slot = slot;
        };
        set(AttachmentId::RedDot, "RED DOT", "1X OPTIC - FAST ADS",
            AttachSlot::Optic);
        d[size_t(AttachmentId::RedDot)].adsZoom = 1.25f;
        d[size_t(AttachmentId::RedDot)].adsTimeScale = 0.85f;
        d[size_t(AttachmentId::RedDot)].adsSpreadScale = 0.90f;
        set(AttachmentId::Scope2x, "2X SCOPE", "2X OPTIC - MID RANGE",
            AttachSlot::Optic);
        d[size_t(AttachmentId::Scope2x)].adsZoom = 2.0f;
        d[size_t(AttachmentId::Scope2x)].adsTimeScale = 1.10f;
        d[size_t(AttachmentId::Scope2x)].adsSpreadScale = 0.75f;
        set(AttachmentId::Scope4x, "4X SCOPE", "4X OPTIC - LONG RANGE",
            AttachSlot::Optic);
        d[size_t(AttachmentId::Scope4x)].adsZoom = 4.0f;
        d[size_t(AttachmentId::Scope4x)].adsTimeScale = 1.35f;
        d[size_t(AttachmentId::Scope4x)].adsSpreadScale = 0.60f;
        set(AttachmentId::Suppressor, "SUPPRESSOR",
            "QUIET - SMALL FLASH - SLOWER ROUND", AttachSlot::Muzzle);
        d[size_t(AttachmentId::Suppressor)].suppressor = true;
        d[size_t(AttachmentId::Suppressor)].recoilScale = 0.92f;
        d[size_t(AttachmentId::Suppressor)].velocityScale = 0.92f;
        d[size_t(AttachmentId::Suppressor)].soundScale = 0.35f;
        d[size_t(AttachmentId::Suppressor)].flashScale = 0.15f;
        set(AttachmentId::Compensator, "COMPENSATOR",
            "RECOIL -32 PCT - LOUDER", AttachSlot::Muzzle);
        d[size_t(AttachmentId::Compensator)].recoilScale = 0.68f;
        d[size_t(AttachmentId::Compensator)].soundScale = 1.15f;
        d[size_t(AttachmentId::Compensator)].flashScale = 1.25f;
        set(AttachmentId::Grip, "VERTICAL GRIP",
            "RECOIL -18 PCT - TIGHTER HIP", AttachSlot::Grip);
        d[size_t(AttachmentId::Grip)].recoilScale = 0.82f;
        d[size_t(AttachmentId::Grip)].hipSpreadScale = 0.90f;
        d[size_t(AttachmentId::Grip)].adsTimeScale = 0.95f;
        d[size_t(AttachmentId::Grip)].spreadPerShotScale = 0.85f;
        set(AttachmentId::ExtendedMag, "EXTENDED MAG",
            "BIGGER MAG - SLOWER RELOAD", AttachSlot::Mag);
        d[size_t(AttachmentId::ExtendedMag)].magBonus = 10;
        d[size_t(AttachmentId::ExtendedMag)].reloadTimeScale = 1.15f;
        d[size_t(AttachmentId::ExtendedMag)].adsTimeScale = 1.05f;
        set(AttachmentId::Laser, "LASER SIGHT",
            "HIP SPREAD -45 PCT - VISIBLE BEAM", AttachSlot::Laser);
        d[size_t(AttachmentId::Laser)].hipSpreadScale = 0.55f;
        d[size_t(AttachmentId::Laser)].adsTimeScale = 0.98f;
        return d;
    }();
    int i = int(id);
    if (i < 0 || i >= int(AttachmentId::Count)) i = 0;
    return defs[size_t(i)];
}
inline const AttachmentDef* AttachmentCatalogPtr(int id) {
    return id >= 0 && id < int(AttachmentId::Count)
               ? &AttachmentCatalogDef(AttachmentId(id))
               : nullptr;
}
inline const char* AttachSlotName(AttachSlot slot) {
    switch (slot) {
        case AttachSlot::Optic: return "OPTIC";
        case AttachSlot::Muzzle: return "MUZZLE";
        case AttachSlot::Grip: return "GRIP";
        case AttachSlot::Stock: return "STOCK";
        case AttachSlot::Mag: return "MAG";
        case AttachSlot::Laser: return "LASER";
        case AttachSlot::Barrel: return "BARREL";
        default: return "-";
    }
}
// Which guns an attachment fits (inventory attach rule).
inline bool AttachmentFits(WeaponClass cls, AttachmentId id) {
    const bool gun = cls != WeaponClass::Melee &&
                     cls != WeaponClass::Throwable;
    if (!gun) return false;
    switch (id) {
        case AttachmentId::RedDot:
        case AttachmentId::ExtendedMag: return true;
        case AttachmentId::Scope2x:
            return cls == WeaponClass::AR || cls == WeaponClass::SMG ||
                   cls == WeaponClass::DMR || cls == WeaponClass::Sniper;
        case AttachmentId::Scope4x:
            return cls == WeaponClass::AR || cls == WeaponClass::DMR ||
                   cls == WeaponClass::Sniper;
        case AttachmentId::Suppressor: return cls != WeaponClass::Shotgun;
        case AttachmentId::Compensator:
            return cls == WeaponClass::AR || cls == WeaponClass::SMG ||
                   cls == WeaponClass::LMG || cls == WeaponClass::DMR ||
                   cls == WeaponClass::Sniper;
        case AttachmentId::Grip: return cls != WeaponClass::Pistol;
        case AttachmentId::Laser: return cls != WeaponClass::Sniper;
        default: return false;
    }
}

struct WeaponDef {
    std::string name;
    WeaponClass cls = WeaponClass::AR;
    AmmoType ammo = AmmoType::Medium;
    std::vector<FireMode> modes{FireMode::Auto, FireMode::Semi};
    int burstCount = 3;
    float rpm = 700.0f;
    float damage = 18.0f;          // per pellet, close range
    float headshotScale = 2.0f, limbScale = 0.75f;
    int pellets = 1;
    float rangeFull = 40.0f;       // full damage to here (m)
    float rangeMin = 120.0f;       // min damage from here
    float damageMinScale = 0.45f;
    float muzzleVelocity = 800.0f; // m/s, projectile sim
    float dragK = 0.00035f;
    bool hitscan = false;          // true: instant ray, no projectile
    float adsZoom = 1.35f;         // FOV divisor at full ADS (scope: 4+)
    float penetration = 0.0f;      // meters of material it can wallbang
    int magSize = 30;
    float reloadTime = 2.1f, tacticalReloadTime = 1.7f;
    float adsTime = 0.28f, drawTime = 0.45f, holsterTime = 0.35f;
    float hipSpreadDeg = 2.2f, adsSpreadDeg = 0.08f;
    float spreadPerShotDeg = 0.14f, spreadRecoverPerSec = 2.5f;
    // Recoil: per-shot kick (deg) + recovery; pattern is deterministic.
    float recoilPitch = 0.55f, recoilYaw = 0.18f, recoilRecoverPerSec = 6.0f;
    float recoilFirstShotScale = 1.6f;
    float moveSpeedScale = 0.96f, adsMoveSpeedScale = 0.5f;
    std::string fireSound, suppressedSound, reloadSound, drySound;
    std::string viewModel, worldModel;
};

// Effective fire rate (shots/min) including the bolt/pump cycle
// floors TryFire applies. Net validation and HUD read this so a
// mod gun's real rate is what gets enforced/displayed.
inline float EffectiveRpm(const WeaponDef& def) {
    float cycle = def.rpm > 1.0f ? 60.0f / def.rpm : 60.0f;
    for (FireMode mode : def.modes) {
        if (mode == FireMode::Bolt) cycle = std::max(cycle, 0.9f);
        if (mode == FireMode::Pump) cycle = std::max(cycle, 0.75f);
    }
    return cycle > 0.0f ? 60.0f / cycle : def.rpm;
}

struct Projectile {
    Vec3 pos, vel;
    float damage = 0, traveled = 0;
    uint32_t owner = 0;
    const WeaponDef* def = nullptr;
    bool alive = true;
};

struct ShotResult {
    bool fired = false;
    std::vector<physics::Hit> hits;       // hitscan hits
    std::vector<Projectile> projectiles;  // spawned (simulated) rounds
    float recoilPitchDeg = 0, recoilYawDeg = 0;
};

class Weapon {
public:
    const WeaponDef* def = nullptr;
    FireMode mode = FireMode::Auto;
    int mag = 0, reserve = 0;
    const AttachmentDef* attachments[size_t(AttachSlot::Count)] = {};

    void Init(const WeaponDef* d, int reserveAmmo) {
        def = d; mag = d->magSize; reserve = reserveAmmo;
        for (auto*& a : attachments) a = nullptr;
        mode = d->modes.empty() ? FireMode::Semi : d->modes[0];
        cooldown_ = reloadTimer_ = spread_ = recoilPitch_ = recoilYaw_ = 0;
        burstLeft_ = 0; shotsInBurst_ = 0;
    }
    const AttachmentDef* Attachment(AttachSlot slot) const {
        return attachments[size_t(slot)];
    }
    // Attach (returns the replaced def, or nullptr). Caller checks
    // AttachmentFits; detach returns the removed def.
    const AttachmentDef* Attach(const AttachmentDef* a) {
        if (!a) return nullptr;
        const AttachmentDef* prev = attachments[size_t(a->slot)];
        attachments[size_t(a->slot)] = a;
        return prev;
    }
    const AttachmentDef* Detach(AttachSlot slot) {
        const AttachmentDef* prev = attachments[size_t(slot)];
        attachments[size_t(slot)] = nullptr;
        // Extended mag off: rounds past the base mag go to reserve.
        if (def && mag > MagCapacity()) {
            reserve += mag - MagCapacity();
            mag = MagCapacity();
        }
        return prev;
    }
    int MagCapacity() const {
        int cap = def->magSize;
        if (auto* m = attachments[size_t(AttachSlot::Mag)]) {
            // +10 rifle/SMG, less where the mag is small (tube/bolt).
            int bonus = def->cls == WeaponClass::Shotgun ||
                                def->cls == WeaponClass::Sniper
                            ? 2
                        : def->cls == WeaponClass::Pistol ? 5
                                                          : m->magBonus;
            cap += bonus;
        }
        return cap;
    }
    // Effective ADS magnification: an attached optic replaces the
    // def's iron-sight zoom (it does not multiply it).
    float AdsZoom() const {
        auto* o = attachments[size_t(AttachSlot::Optic)];
        return o ? o->adsZoom : def->adsZoom;
    }
    float AdsTime() const {
        float t = def->adsTime;
        for (auto* a : attachments)
            if (a) t *= a->adsTimeScale;
        return t;
    }
    float ReloadTime() const {
        float t = mag > 0 ? def->tacticalReloadTime : def->reloadTime;
        if (auto* m = attachments[size_t(AttachSlot::Mag)])
            t *= m->reloadTimeScale;
        return t;
    }
    float RecoilScale() const {
        float s = 1.0f;
        for (auto* a : attachments)
            if (a) s *= a->recoilScale;
        return s;
    }
    float SoundScale() const {
        auto* m = attachments[size_t(AttachSlot::Muzzle)];
        return m ? m->soundScale : 1.0f;
    }
    float FlashScale() const {
        auto* m = attachments[size_t(AttachSlot::Muzzle)];
        return m ? m->flashScale : 1.0f;
    }
    bool HasLaser() const {
        return attachments[size_t(AttachSlot::Laser)] != nullptr;
    }
    bool Suppressed() const {
        auto* m = attachments[size_t(AttachSlot::Muzzle)];
        return m && m->suppressor;
    }
    void CycleMode() {
        if (!def || def->modes.size() < 2) return;
        auto it = std::find(def->modes.begin(), def->modes.end(), mode);
        mode = def->modes[(size_t(it - def->modes.begin()) + 1) % def->modes.size()];
    }
    bool Reloading() const { return reloadTimer_ > 0; }
    float ReloadRemaining() const { return std::max(0.0f, reloadTimer_); }
    float CooldownRemaining() const { return std::max(0.0f, cooldown_); }
    void CancelReload() { reloadTimer_ = 0.0f; }
    // Current spread cone (deg) for crosshair/HUD, mirrors TryFire.
    float CurrentSpreadDeg(float ads, float spreadScale) const {
        if (!def) return 0.0f;
        float base = Lerp(def->hipSpreadDeg, def->adsSpreadDeg, ads);
        for (auto* a : attachments)
            if (a)
                base *= Lerp(a->hipSpreadScale, a->adsSpreadScale, ads);
        return (base + spread_) * spreadScale;
    }
    bool StartReload() {
        if (!def || Reloading() || mag >= MagCapacity() || reserve <= 0) return false;
        reloadTimer_ = ReloadTime();
        return true;
    }

    // Damage at distance with falloff.
    static float DamageFor(const WeaponDef& d, float dist,
                           float hitScale = 1.0f) {
        float t = Clamp((dist - d.rangeFull) /
                        std::max(1.0f, d.rangeMin - d.rangeFull), 0.0f, 1.0f);
        return d.damage * Lerp(1.0f, d.damageMinScale, t) * hitScale;
    }
    float DamageAt(float dist, float hitScale = 1.0f) const {
        return DamageFor(*def, dist, hitScale);
    }

    // Try to fire. triggerHeld/triggerPressed from input; ads 0..1 blend;
    // spreadScale from movement (PlayerController::MoveSpreadScale).
    // rand01: caller RNG for spread cone (deterministic on server).
    ShotResult TryFire(bool triggerHeld, bool triggerPressed, float ads,
                       float spreadScale, Vec3 eye, Vec3 forward,
                       const physics::World* world, uint32_t owner,
                       float (*rand01)(void*), void* randCtx) {
        ShotResult r;
        if (!def || Reloading() || cooldown_ > 0 || mode == FireMode::Safe) return r;
        bool want = false;
        switch (mode) {
            case FireMode::Auto: want = triggerHeld; break;
            case FireMode::Semi: case FireMode::Bolt: case FireMode::Pump:
                want = triggerPressed; break;
            case FireMode::Burst:
                if (triggerPressed && burstLeft_ <= 0) burstLeft_ = def->burstCount;
                want = burstLeft_ > 0;
                break;
            default: break;
        }
        if (!want) return r;
        if (mag <= 0) { StartReload(); return r; }

        mag--; r.fired = true;
        if (mode == FireMode::Burst) burstLeft_--;
        cooldown_ = 60.0f / def->rpm;
        if (mode == FireMode::Bolt) cooldown_ = std::max(cooldown_, 0.9f);
        if (mode == FireMode::Pump) cooldown_ = std::max(cooldown_, 0.75f);

        // Recoil (deterministic pattern + recovery in Update).
        float firstScale = shotsInBurst_ == 0 ? def->recoilFirstShotScale : 1.0f;
        float recoilScale = RecoilScale();
        float kickP = def->recoilPitch * firstScale * recoilScale * Lerp(1.0f, 0.8f, ads);
        float kickY = def->recoilYaw * recoilScale *
                      (shotsInBurst_ % 2 == 0 ? 1.0f : -0.7f); // alternating pattern
        recoilPitch_ += kickP; recoilYaw_ += kickY;
        r.recoilPitchDeg = kickP; r.recoilYawDeg = kickY;
        shotsInBurst_++;

        // Spread cone.
        float baseSpread = Lerp(def->hipSpreadDeg, def->adsSpreadDeg, ads);
        float spreadPerShot = def->spreadPerShotDeg;
        for (auto* a : attachments)
            if (a) {
                baseSpread *= Lerp(a->hipSpreadScale, a->adsSpreadScale, ads);
                spreadPerShot *= a->spreadPerShotScale;
            }
        float spreadDeg = (baseSpread + spread_) * spreadScale;
        spread_ += spreadPerShot;

        float velScale = 1.0f;
        for (auto* a : attachments)
            if (a) velScale *= a->velocityScale;

        for (int pellet = 0; pellet < def->pellets; ++pellet) {
            Vec3 dir = ApplySpread(forward, spreadDeg, rand01, randCtx);
            bool simulated = !def->hitscan && def->muzzleVelocity < 1500.0f &&
                             def->cls != WeaponClass::Shotgun;
            if (simulated) {
                Projectile p;
                p.pos = eye; p.vel = dir * (def->muzzleVelocity * velScale);
                p.damage = def->damage; p.owner = owner; p.def = def;
                r.projectiles.push_back(p);
            } else if (world) {
                physics::Ray ray{eye, dir, def->rangeMin * 2.0f};
                auto hit = world->Raycast(ray, physics::Layer::All, owner);
                if (hit.hit) { hit.owner = owner; r.hits.push_back(hit); }
            }
        }
        return r;
    }

    void Update(float dt, bool triggerHeld) {
        if (!def) return;
        cooldown_ = std::max(0.0f, cooldown_ - dt);
        if (reloadTimer_ > 0) {
            reloadTimer_ -= dt;
            if (reloadTimer_ <= 0) {
                int need = MagCapacity() - mag;
                int take = std::min(need, reserve);
                mag += take; reserve -= take;
            }
        }
        spread_ = std::max(0.0f, spread_ - def->spreadRecoverPerSec * dt);
        float rec = def->recoilRecoverPerSec * dt;
        recoilPitch_ = std::max(0.0f, recoilPitch_ - rec);
        recoilYaw_ -= Clamp(recoilYaw_, -rec, rec);
        if (!triggerHeld) shotsInBurst_ = 0;
    }
    float RecoilPitch() const { return recoilPitch_; }
    float RecoilYaw() const { return recoilYaw_; }

    static Vec3 ApplySpread(Vec3 forward, float spreadDeg,
                            float (*rand01)(void*), void* ctx) {
        if (spreadDeg <= 0.001f) return forward;
        Vec3 up = std::fabs(forward.z) > 0.99f ? Vec3{1, 0, 0} : Vec3{0, 0, 1};
        Vec3 right = forward.Cross(up).Normalized();
        Vec3 trueUp = right.Cross(forward);
        float angle = rand01(ctx) * 2.0f * kPi;
        float radius = std::sqrt(rand01(ctx)) * std::tan(DegToRad(spreadDeg));
        Vec3 dir = forward + right * (std::cos(angle) * radius)
                           + trueUp * (std::sin(angle) * radius);
        return dir.Normalized();
    }

private:
    float cooldown_ = 0, reloadTimer_ = 0, spread_ = 0;
    float recoilPitch_ = 0, recoilYaw_ = 0;
    int burstLeft_ = 0, shotsInBurst_ = 0;
};

// Step simulated rounds; appends hits (with damage falloff applied by
// caller via Weapon::DamageAt on hit.dist + traveled). wind is the
// weather wind (m/s, horizontal): crosswind drifts long shots.
inline void StepProjectiles(std::vector<Projectile>& rounds, float dt,
                            const physics::World& world,
                            std::vector<physics::Hit>& hitsOut,
                            Vec3 wind = {}) {
    for (auto& p : rounds) {
        if (!p.alive) continue;
        Vec3 prev = p.pos;
        physics::IntegrateProjectile(p.pos, p.vel, dt, 9.81f,
                                     p.def ? p.def->dragK : 0.0f, wind);
        Vec3 seg = p.pos - prev;
        float len = seg.Length();
        p.traveled += len;
        if (len > 1e-6f) {
            physics::Ray ray{prev, seg / len, len};
            auto hit = world.Raycast(ray, physics::Layer::All, p.owner);
            if (hit.hit) {
                hit.dist += p.traveled - len;
                hit.damage = p.def ? Weapon::DamageFor(*p.def, hit.dist,
                                                       hit.damageScale)
                                   : p.damage;
                hit.owner = p.owner;
                hitsOut.push_back(hit);
                p.alive = false;
            }
        }
        if (p.traveled > 3000.0f) p.alive = false;
    }
    rounds.erase(std::remove_if(rounds.begin(), rounds.end(),
                                 [](const Projectile& p) { return !p.alive; }),
                 rounds.end());
}

} // namespace ne::game
