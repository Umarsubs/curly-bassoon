// airdrop.h - care-package airdrops: plane flyover, crate under a
// parachute, red smoke on the ground, high-tier loot inside.
//
// Schedule: first drop at firstDropSec into the match, then every
// intervalSec, capped at maxDrops. Each drop is announced when its
// plane spawns (HUD banner + minimap marker), flies a straight path
// over a random point inside the current zone, releases the crate
// overhead, and flies off. The crate descends under canopy with
// sway + wind drift, lands, and burns red smoke for smokeSec so
// every squad can contest it. Loot is rolled at landing (crate gun
// = bolt sniper with 4x + suppressor, full armor, medkit, ammo) and
// handed to the session, which spawns it as ground loot around the
// crate; opening the crate is just looting those pickups.
//
// Header-only like drop.h. Ground height is a caller callback so
// terrain and .map worlds both work; RNG is the caller's rand01.
#pragma once
#include <core/math.h>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace ne::game {

enum class AirdropPhase : uint8_t {
    PlaneInbound, // plane flying to the drop point (announced)
    Falling,      // crate released, under canopy
    Landed,       // on the ground, red smoke burning
    Done,         // smoke out / looted; crate prop remains
};

struct AirdropConfig {
    bool enabled = true;
    float firstDropSec = 90.0f;
    float intervalSec = 150.0f;
    int maxDrops = 4;
    float planeSpeed = 55.0f;    // m/s
    float planeAltitude = 130.0f; // above the drop point's ground
    float warnDistance = 420.0f; // plane spawn distance from target
    float crateFallSpeed = 6.5f; // under canopy, m/s
    float smokeSec = 180.0f;
    float zoneFraction = 0.72f;  // drop point within this of zone r
};

struct AirdropCrate {
    uint32_t id = 0;
    AirdropPhase phase = AirdropPhase::PlaneInbound;
    Vec3 target;        // intended landing point (ground)
    Vec3 position;      // crate centre base (plane pos until release)
    Vec3 planePos, planeStart, planeEnd;
    float planeYawDeg = 0.0f;
    float swayDeg = 0.0f;      // canopy pendulum, visual
    float fallTime = 0.0f;
    float smokeRemaining = 0.0f;
    bool lootSpawned = false;  // session already put the loot out
    bool announced = false;

    bool PlaneVisible() const {
        return phase == AirdropPhase::PlaneInbound ||
               (phase == AirdropPhase::Falling &&
                (planeEnd - planePos).Length() > 1.0f);
    }
    bool Smoking() const {
        return phase == AirdropPhase::Landed && smokeRemaining > 0.0f;
    }
    // 1 at touchdown, easing out as the smoke burns down.
    float SmokeIntensity01() const {
        if (!Smoking()) return 0.0f;
        return Clamp(smokeRemaining / 30.0f, 0.15f, 1.0f);
    }
};

enum class AirdropEventKind : uint8_t {
    Announced, // plane inbound (banner + marker)
    Released,  // crate away from the plane
    Landed,    // touchdown: spawn loot, start smoke
    SmokeOut,  // smoke finished
};

struct AirdropEvent {
    AirdropEventKind kind = AirdropEventKind::Announced;
    uint32_t crateId = 0;
    Vec3 position; // target (Announced) / crate (others)
};

// One item out of the crate, in session loot terms. weaponId is the
// map catalog id (2 = SR-98 sniper); attachments ride on the gun.
struct AirdropLootItem {
    enum class Kind : uint8_t {
        Weapon, Attachment, Ammo, Heal, Armor, Throwable, Gear
    };
    Kind kind = Kind::Ammo;
    int weaponId = -1;
    int attachmentId = -1;
    std::vector<int> gunAttachments; // AttachmentId values on the gun
    int amount = 1;                  // rounds / hp / armor points / stack
    // Consumables (game/consumables.h values): Armor = vest of
    // gearLevel, Heal = medkit, Throwable/Gear use these directly.
    int throwableKind = -1; // ThrowableKind (0 frag)
    int gearSlot = -1;      // GearSlot (0 vest, 1 helmet)
    int gearLevel = 0;      // 1..3
    std::string label;
};

// High-tier roll: always the crate sniper kitted with 4x + suppressor
// (AttachmentId Scope4x=2, Suppressor=3), full armor, a medkit and
// sniper ammo; sometimes an extended mag / grip for the squad.
inline std::vector<AirdropLootItem> RollAirdropLoot(
    float (*rand01)(void*), void* ctx) {
    std::vector<AirdropLootItem> out;
    AirdropLootItem gun;
    gun.kind = AirdropLootItem::Kind::Weapon;
    gun.weaponId = 2; // SR-98
    gun.gunAttachments = {2, 3}; // 4X SCOPE + SUPPRESSOR
    gun.amount = 25;             // reserve rounds with the gun
    gun.label = "SR-98 (AIRDROP)";
    out.push_back(gun);

    AirdropLootItem armor;
    armor.kind = AirdropLootItem::Kind::Armor;
    armor.amount = 100;
    armor.gearSlot = 0; // vest
    armor.gearLevel = 3;
    armor.label = "VEST LV3";
    out.push_back(armor);

    AirdropLootItem helmet;
    helmet.kind = AirdropLootItem::Kind::Gear;
    helmet.gearSlot = 1; // helmet
    helmet.gearLevel = 3;
    helmet.label = "HELMET LV3";
    out.push_back(helmet);

    AirdropLootItem frags;
    frags.kind = AirdropLootItem::Kind::Throwable;
    frags.throwableKind = 0; // frag
    frags.amount = 2;
    frags.label = "FRAG GRENADE X2";
    out.push_back(frags);

    AirdropLootItem heal;
    heal.kind = AirdropLootItem::Kind::Heal;
    heal.amount = 100;
    heal.label = "MEDKIT";
    out.push_back(heal);

    AirdropLootItem ammo;
    ammo.kind = AirdropLootItem::Kind::Ammo;
    ammo.amount = 25;
    ammo.label = "AMMO .300";
    out.push_back(ammo);

    float roll = rand01 ? rand01(ctx) : 0.0f;
    if (roll < 0.6f) {
        AirdropLootItem att;
        att.kind = AirdropLootItem::Kind::Attachment;
        att.attachmentId = roll < 0.3f ? 6 : 5; // ExtendedMag / Grip
        att.label = roll < 0.3f ? "EXTENDED MAG" : "VERTICAL GRIP";
        out.push_back(att);
    }
    return out;
}

// Deterministic red-smoke puffs for the renderer: a rising column
// that expands and drifts with the wind. timeSec is any monotonic
// clock; puff i loops with its own phase.
struct SmokePuff {
    Vec3 position;
    float radius = 0.5f;
    float alpha01 = 0.5f;
};
inline std::vector<SmokePuff> AirdropSmokePuffs(const AirdropCrate& crate,
                                               float timeSec, Vec3 wind,
                                               int count = 14) {
    std::vector<SmokePuff> out;
    if (!crate.Smoking() || count <= 0) return out;
    const float intensity = crate.SmokeIntensity01();
    for (int i = 0; i < count; ++i) {
        float phase = std::fmod(timeSec * 0.22f + float(i) / float(count),
                                1.0f);
        SmokePuff p;
        float rise = phase * 9.0f; // column ~9 m tall
        float wobble = std::sin(timeSec * 1.3f + float(i) * 2.1f) * 0.35f;
        p.position = crate.position +
                     Vec3{wobble + wind.x * phase * 1.6f,
                          std::cos(timeSec * 1.1f + float(i) * 1.7f) *
                                  0.35f +
                              wind.y * phase * 1.6f,
                          0.6f + rise};
        p.radius = Lerp(0.45f, 1.9f, phase);
        p.alpha01 = (1.0f - phase) * 0.55f * intensity;
        out.push_back(p);
    }
    return out;
}

class AirdropSystem {
public:
    AirdropConfig cfg;
    std::vector<AirdropCrate> crates;
    int dropsLaunched = 0;
    float nextDropIn = 0.0f; // seconds to the next plane (HUD/debug)

    void Begin() {
        crates.clear();
        dropsLaunched = 0;
        nextDropIn = cfg.firstDropSec;
        nextId_ = 1;
        begun_ = true;
    }
    void Clear() {
        crates.clear();
        dropsLaunched = 0;
        begun_ = false;
    }
    // Begun = crates tick; cfg.enabled only gates the schedule
    // (manual LaunchAt drops still fly when disabled).
    bool Active() const { return begun_; }

    const AirdropCrate* Find(uint32_t id) const {
        for (const auto& c : crates)
            if (c.id == id) return &c;
        return nullptr;
    }
    // Nearest smoking/falling crate (minimap marker, bot interest).
    const AirdropCrate* Latest() const {
        return crates.empty() ? nullptr : &crates.back();
    }

    // Advance. zoneCenter/zoneRadius bound the drop point;
    // groundHeight(p) returns ground z under p (or a very negative
    // value for void/water, in which case the target is re-rolled
    // a few times). matchLive=false pauses the schedule (drop
    // phase / match over) but lets airborne crates finish.
    std::vector<AirdropEvent> Update(
        float dt, Vec3 zoneCenter, float zoneRadius, Vec3 wind,
        bool matchLive, const std::function<float(Vec3)>& groundHeight,
        float (*rand01)(void*), void* randCtx) {
        std::vector<AirdropEvent> events;
        if (!begun_ || dt <= 0.0f) return events;

        if (cfg.enabled && matchLive && dropsLaunched < cfg.maxDrops) {
            nextDropIn -= dt;
            if (nextDropIn <= 0.0f) {
                Launch(zoneCenter, zoneRadius, groundHeight, rand01,
                       randCtx, events);
                nextDropIn = cfg.intervalSec;
            }
        }

        for (auto& crate : crates) {
            switch (crate.phase) {
                case AirdropPhase::PlaneInbound: {
                    Vec3 dir = PlaneDir(crate);
                    crate.planePos =
                        crate.planePos + dir * (cfg.planeSpeed * dt);
                    crate.position = crate.planePos;
                    // Release when the plane passes over the target.
                    Vec3 toTarget = crate.target - crate.planePos;
                    toTarget.z = 0.0f;
                    if (toTarget.Dot(dir) <= 0.0f) {
                        crate.phase = AirdropPhase::Falling;
                        crate.position = {crate.planePos.x,
                                          crate.planePos.y,
                                          crate.planePos.z - 3.0f};
                        crate.fallTime = 0.0f;
                        events.push_back({AirdropEventKind::Released,
                                          crate.id, crate.position});
                    }
                    break;
                }
                case AirdropPhase::Falling: {
                    // Plane flies off on its own line.
                    if ((crate.planeEnd - crate.planePos).Length() > 1.0f)
                        crate.planePos =
                            crate.planePos +
                            PlaneDir(crate) * (cfg.planeSpeed * dt);
                    crate.fallTime += dt;
                    crate.swayDeg =
                        std::sin(crate.fallTime * 1.4f) * 7.0f;
                    // Canopy: steady descent, wind drift, sway wobble.
                    float swayX =
                        std::sin(crate.fallTime * 1.4f) * 0.8f;
                    crate.position.x += (wind.x * 0.7f + swayX) * dt;
                    crate.position.y += wind.y * 0.7f * dt;
                    crate.position.z -= cfg.crateFallSpeed * dt;
                    float ground = groundHeight
                                       ? groundHeight(crate.position)
                                       : crate.target.z;
                    if (ground < -1e5f) ground = crate.target.z;
                    if (crate.position.z <= ground + 0.05f) {
                        crate.position.z = ground + 0.05f;
                        crate.phase = AirdropPhase::Landed;
                        crate.smokeRemaining = cfg.smokeSec;
                        crate.swayDeg = 0.0f;
                        events.push_back({AirdropEventKind::Landed,
                                          crate.id, crate.position});
                    }
                    break;
                }
                case AirdropPhase::Landed: {
                    if (crate.smokeRemaining > 0.0f) {
                        crate.smokeRemaining -= dt;
                        if (crate.smokeRemaining <= 0.0f) {
                            crate.smokeRemaining = 0.0f;
                            crate.phase = AirdropPhase::Done;
                            events.push_back(
                                {AirdropEventKind::SmokeOut, crate.id,
                                 crate.position});
                        }
                    }
                    break;
                }
                case AirdropPhase::Done:
                    break;
            }
        }
        return events;
    }

    // Test/tool entry: launch a drop at an exact target now.
    uint32_t LaunchAt(Vec3 target, float headingDeg,
                      std::vector<AirdropEvent>* events = nullptr) {
        AirdropCrate crate;
        crate.id = nextId_++;
        crate.target = target;
        float yaw = DegToRad(headingDeg);
        Vec3 dir{std::cos(yaw), std::sin(yaw), 0};
        float alt = target.z + cfg.planeAltitude;
        crate.planeStart = target - dir * cfg.warnDistance;
        crate.planeEnd = target + dir * cfg.warnDistance;
        crate.planeStart.z = crate.planeEnd.z = alt;
        crate.planePos = crate.planeStart;
        crate.position = crate.planePos;
        crate.planeYawDeg = headingDeg;
        crate.announced = true;
        crates.push_back(crate);
        ++dropsLaunched;
        if (events)
            events->push_back(
                {AirdropEventKind::Announced, crate.id, target});
        return crate.id;
    }

private:
    static Vec3 PlaneDir(const AirdropCrate& crate) {
        float yaw = DegToRad(crate.planeYawDeg);
        return {std::cos(yaw), std::sin(yaw), 0};
    }

    void Launch(Vec3 zoneCenter, float zoneRadius,
                const std::function<float(Vec3)>& groundHeight,
                float (*rand01)(void*), void* randCtx,
                std::vector<AirdropEvent>& events) {
        auto rnd = [&]() { return rand01 ? rand01(randCtx) : 0.5f; };
        Vec3 target = zoneCenter;
        // Re-roll a few times for land (not water/void/roof edge).
        for (int attempt = 0; attempt < 8; ++attempt) {
            float ang = rnd() * 2.0f * kPi;
            float dist = std::sqrt(rnd()) * zoneRadius *
                         Clamp(cfg.zoneFraction, 0.05f, 1.0f);
            Vec3 p{zoneCenter.x + std::cos(ang) * dist,
                   zoneCenter.y + std::sin(ang) * dist, zoneCenter.z};
            float ground = groundHeight ? groundHeight(p) : p.z;
            if (ground < -1e5f) continue; // void/water: re-roll
            p.z = ground;
            target = p;
            break;
        }
        float heading = rnd() * 360.0f - 180.0f;
        LaunchAt(target, heading, &events);
    }

    uint32_t nextId_ = 1;
    bool begun_ = false;
};

} // namespace ne::game
