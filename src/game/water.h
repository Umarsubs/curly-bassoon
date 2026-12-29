// water.h - swimming + speedboat. Header-only, deterministic
// fixed-step friendly, same style as player.h / vehicle.h.
// Z-up, metres, degrees at the edges.
//
// Swimming (PUBG rules): wading slows you, chest-deep water puts
// you into a surface swim (weapon stowed/disabled, prone stroke
// pose), Ctrl / look-down-and-forward dives, Space surfaces and
// mantles out onto a low bank, sprint-swim drains stamina, a
// submerged head drains oxygen and an empty lung drowns you.
// Walking into shallowing water exits onto the shore by itself
// (depth hysteresis, so the shoreline never flickers).
//
// Boat: arcade speedboat point-mass like the buggy - throttle /
// rudder steering that needs way on, planing lift + bow-up trim
// at speed, heel in turns, bobbing at rest, a fading V-wake
// ribbon the renderer draws as flat quads, and beach landing:
// run it at a shore and the hull grounds, scrapes, and can only
// reverse back off into deep enough water.
#pragma once
#include <core/math.h>
#include <physics/physics.h>
#include "player.h"
#include "vehicle_damage.h"
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <vector>

namespace ne::game {

// ---- swimming ---------------------------------------------------------------

enum class SwimMode : uint8_t { Dry, Wading, Surface, Diving };

struct SwimConfig {
    float enterDepth = 1.05f;  // chest deep: start swimming
    float exitDepth = 0.72f;   // shallower than this: stand up
    float wadeDepth = 0.22f;   // ankle deep: wading slowdown starts
    float floatDepth = 1.30f;  // feet below surface while floating
    float surfaceSpeed = 2.6f; // m/s freestyle
    float sprintSpeed = 3.7f;  // m/s, drains stamina
    float diveSpeed = 2.3f;    // m/s underwater
    float accel = 7.0f;        // m/s^2 toward wish velocity
    float verticalSpeed = 1.9f;// m/s dive/surface rate (keys)
    float staminaDrain = 13.0f;// sprint-swim, per second
    float staminaRegen = 9.0f; // surface, not sprinting
    float oxygenMax = 100.0f;
    float oxygenDrain = 100.0f / 22.0f; // ~22 s underwater
    float oxygenRegen = 55.0f;          // fast refill at surface
    float drownDps = 8.0f;              // health/s at zero oxygen
    float mantleMaxBank = 1.15f; // bank height above water you can
                                 // climb out onto with Space
};

struct SwimInput {
    float moveForward = 0, moveRight = 0; // -1..1
    float yawDeg = 0, pitchDeg = 0;
    bool jump = false;   // Space: surface / mantle out
    bool crouch = false; // Ctrl: dive
    bool sprint = false;
};

// Animation pose for the swimmer (renderer / net replication).
struct SwimPose {
    float bodyPitchDeg = 0;  // 0 upright .. -75 prone freestyle
    float strokePhase = 0;   // radians, advances with speed
    float armSwingDeg = 0;   // freestyle arm cycle amplitude sign
    float legKickDeg = 0;
    bool headAboveWater = true;
};

struct SwimEvents {
    bool enteredWater = false; // Dry/Wading -> Surface this step
    bool exitedShore = false;  // Surface/Diving -> Dry (walked out)
    bool mantledOut = false;   // Space climb onto the bank
    bool surfaced = false;     // head broke the surface
    bool submerged = false;    // head went under
    float drownDamage = 0.0f;  // health to apply this step
};

class SwimController {
public:
    SwimConfig cfg;
    SwimMode mode = SwimMode::Dry;
    float oxygen = 100.0f;
    float depth = 0.0f;        // water depth at the player, m
    float timeInWater = 0.0f;
    SwimPose pose;

    bool Swimming() const {
        return mode == SwimMode::Surface || mode == SwimMode::Diving;
    }
    // PUBG: no shooting / ADS / reload while swimming.
    bool WeaponDisabled() const { return Swimming(); }
    float Oxygen01() const {
        return Clamp(oxygen / cfg.oxygenMax, 0.0f, 1.0f);
    }
    // Movement scale for the on-foot controller while wading.
    float WadeSpeedScale() const {
        if (mode != SwimMode::Wading) return 1.0f;
        float t = Clamp((depth - cfg.wadeDepth) /
                            std::max(0.01f, cfg.enterDepth - cfg.wadeDepth),
                        0.0f, 1.0f);
        return Lerp(0.88f, 0.45f, t);
    }
    void Reset() {
        mode = SwimMode::Dry;
        oxygen = cfg.oxygenMax;
        depth = 0.0f;
        timeInWater = 0.0f;
        pose = SwimPose{};
    }

    // Depth of water over groundZ. Callers pass the seabed height
    // under the player (world ground with a small search-up so a
    // bridge deck overhead is not mistaken for the bottom).
    static float DepthAt(float groundZ, float waterLevel) {
        return std::max(0.0f, waterLevel - groundZ);
    }
    // True when standing here would start a swim.
    bool ShouldSwim(float groundZ, float waterLevel) const {
        return DepthAt(groundZ, waterLevel) > cfg.enterDepth;
    }

    // One fixed step while swimming (or about to enter). Returns
    // false when the player is dry/wading and the normal on-foot
    // controller should run instead - call UpdateDry() then so
    // mode/depth/oxygen stay current. shoreGround/shorePoint
    // describe the bank 1 m ahead in the facing direction
    // (groundZ there + the point to mantle onto); pass
    // shoreGround = -1e6 when unknown.
    SwimEvents Step(PlayerState& s, const SwimInput& in, float groundZ,
                    float waterLevel, float dt,
                    float shoreGround = -1e6f,
                    Vec3 shorePoint = {}) {
        SwimEvents ev;
        if (dt <= 0.0f) return ev;
        depth = DepthAt(groundZ, waterLevel);
        s.yawDeg = in.yawDeg;
        s.pitchDeg = Clamp(in.pitchDeg, -89.0f, 89.0f);

        if (!Swimming()) {
            if (!ShouldSwim(groundZ, waterLevel) || s.downed ||
                s.position.z > waterLevel + 0.15f) { // still falling in
                UpdateDry(s, groundZ, waterLevel, dt);
                return ev;
            }
            mode = SwimMode::Surface;
            ev.enteredWater = true;
            timeInWater = 0.0f;
            // Splash entry kills most fall speed, keeps the glide.
            s.velocity.z = std::max(s.velocity.z, -1.5f);
            s.grounded = false;
            s.stance = Stance::Stand;
        }
        timeInWater += dt;

        // --- exit onto shore -------------------------------------
        // Mantle: Space next to a low bank climbs out (PUBG).
        if (in.jump && shoreGround > waterLevel - 0.25f &&
            shoreGround < waterLevel + cfg.mantleMaxBank &&
            depth < cfg.enterDepth + 0.7f) {
            s.position = {shorePoint.x, shorePoint.y,
                          shoreGround + 0.05f};
            s.velocity = s.ForwardFlat() * 1.2f;
            s.grounded = true;
            mode = SwimMode::Dry;
            ev.mantledOut = true;
            ev.exitedShore = true;
            pose = SwimPose{};
            return ev;
        }
        // Walk-out: bottom rises to wading depth -> stand up.
        if (depth < cfg.exitDepth &&
            s.position.z < waterLevel - 0.35f + 0.65f) {
            // Only when actually near the bottom/surface shelf,
            // not when diving past a ledge into a shallow pocket
            // far below the surface (depth is shallow there too,
            // but the head is under: surface first).
            if (HeadZ(s) > waterLevel - 0.55f) {
                s.position.z = groundZ + 0.02f;
                s.velocity.z = 0.0f;
                s.velocity.x *= 0.55f;
                s.velocity.y *= 0.55f;
                s.grounded = true;
                mode = depth > cfg.wadeDepth ? SwimMode::Wading
                                             : SwimMode::Dry;
                ev.exitedShore = true;
                pose = SwimPose{};
                return ev;
            }
        }

        // --- wish velocity ----------------------------------------
        Vec3 fwd = s.ForwardFlat();
        Vec3 right = s.RightFlat();
        Vec3 wish = fwd * in.moveForward + right * in.moveRight;
        float wishLen = wish.Length();
        if (wishLen > 1.0f) wish = wish / wishLen;

        const bool wantDive = in.crouch ||
            (in.pitchDeg < -28.0f && in.moveForward > 0.4f &&
             !in.jump);
        const bool sprinting = in.sprint && in.moveForward > 0.5f &&
                               s.stamina > 1.0f && !wantDive;
        float speed = wantDive || mode == SwimMode::Diving
                          ? cfg.diveSpeed
                          : sprinting ? cfg.sprintSpeed
                                      : cfg.surfaceSpeed;
        if (sprinting)
            s.stamina = std::max(0.0f, s.stamina - cfg.staminaDrain * dt);
        else if (mode == SwimMode::Surface)
            s.stamina = std::min(100.0f, s.stamina + cfg.staminaRegen * dt);

        // Underwater the look pitch steers the swim direction.
        Vec3 target = wish * speed;
        if (mode == SwimMode::Diving || wantDive) {
            Vec3 look = s.Forward();
            target = (look * in.moveForward + right * in.moveRight) *
                     speed;
            if (in.jump) target.z += cfg.verticalSpeed;
            if (in.crouch) target.z -= cfg.verticalSpeed;
        }
        Vec3 diff = target - s.velocity;
        float maxDelta = cfg.accel * dt;
        if (diff.Length() > maxDelta)
            diff = diff.Normalized() * maxDelta;
        s.velocity = s.velocity + diff;

        // Buoyancy: at the surface the body floats feet-down at
        // floatDepth; diving holds depth (neutral) unless keyed.
        const float floatZ = waterLevel - cfg.floatDepth;
        if (!wantDive && mode == SwimMode::Surface) {
            float vz = Clamp((floatZ - s.position.z) * 3.2f,
                             -cfg.verticalSpeed, cfg.verticalSpeed);
            if (in.jump) vz = cfg.verticalSpeed; // porpoise / mantle try
            s.velocity.z = Lerp(s.velocity.z, vz, Clamp(dt * 8.0f, 0.0f, 1.0f));
        }
        s.position = s.position + s.velocity * dt;

        // Seabed clamp: never swim through the bottom.
        const float minZ = groundZ + 0.35f;
        if (s.position.z < minZ) {
            s.position.z = minZ;
            if (s.velocity.z < 0.0f) s.velocity.z = 0.0f;
        }
        // Surface clamp: no launching out of the water.
        const float maxZ = waterLevel - cfg.floatDepth + 0.35f;
        if (!wantDive && s.position.z > maxZ) {
            s.position.z = maxZ;
            if (s.velocity.z > 0.0f) s.velocity.z = 0.0f;
        }

        // --- mode / oxygen ----------------------------------------
        const bool headUnder = HeadZ(s) < waterLevel - 0.04f;
        SwimMode newMode = headUnder ? SwimMode::Diving
                                     : SwimMode::Surface;
        if (newMode != mode) {
            if (newMode == SwimMode::Diving) ev.submerged = true;
            else ev.surfaced = true;
            mode = newMode;
        }
        if (headUnder) {
            oxygen = std::max(0.0f, oxygen - cfg.oxygenDrain * dt);
            if (oxygen <= 0.0f) ev.drownDamage = cfg.drownDps * dt;
        } else {
            oxygen = std::min(cfg.oxygenMax,
                              oxygen + cfg.oxygenRegen * dt);
        }

        // --- pose --------------------------------------------------
        float hSpeed = Vec3{s.velocity.x, s.velocity.y, 0}.Length();
        pose.strokePhase += dt * (2.2f + hSpeed * 2.6f);
        pose.armSwingDeg = std::sin(pose.strokePhase) * 58.0f;
        pose.legKickDeg = std::sin(pose.strokePhase * 2.0f) * 22.0f;
        float targetPitch = mode == SwimMode::Diving
                                ? Clamp(-s.pitchDeg - 55.0f, -85.0f, 10.0f)
                                : (hSpeed > 0.4f ? -72.0f : -38.0f);
        pose.bodyPitchDeg = Lerp(pose.bodyPitchDeg, targetPitch,
                                 Clamp(dt * 5.0f, 0.0f, 1.0f));
        pose.headAboveWater = !headUnder;
        s.move = MoveState::Swim;
        s.grounded = false;
        s.height = Lerp(s.height, 0.85f, Clamp(dt * 6.0f, 0.0f, 1.0f));
        return ev;
    }

    // Per-step bookkeeping while on foot (dry or wading): tracks
    // depth for the wade slowdown and refills oxygen.
    void UpdateDry(PlayerState& s, float groundZ, float waterLevel,
                   float dt) {
        depth = DepthAt(groundZ, waterLevel);
        // Feet must actually be in the water to count as wading
        // (standing on a bridge over deep water is dry).
        const bool feetWet = s.position.z < waterLevel + 0.05f;
        if (Swimming()) return; // Step() owns the exit transition
        mode = (feetWet && depth > cfg.wadeDepth) ? SwimMode::Wading
                                                  : SwimMode::Dry;
        oxygen = std::min(cfg.oxygenMax, oxygen + cfg.oxygenRegen * dt);
        if (mode == SwimMode::Dry) timeInWater = 0.0f;
        pose = SwimPose{};
    }

    // Head height: prone body, head rides above the feet line.
    float HeadZ(const PlayerState& s) const {
        return s.position.z + (Swimming() ? 1.42f : 1.70f);
    }

private:
    // (kept header-only; no hidden state beyond the public fields)
};

// ---- speedboat --------------------------------------------------------------

struct BoatConfig {
    float length = 6.4f, width = 2.45f, height = 1.35f;
    float draft = 0.42f;       // hull depth below the waterline
    float maxSpeed = 19.0f;    // m/s forward (~68 km/h)
    float maxReverse = 4.5f;
    float engineAccel = 5.2f;  // m/s^2 at low speed
    float brakeDecel = 7.0f;
    float dragK = 0.055f;      // 1/s linear water drag
    float maxYawRateDeg = 34.0f; // at planing speed, less at rest
    float gravity = 14.5f;
    float maxHealth = 160.0f;
};

struct BoatInput {
    float throttle = 0.0f; // -1 reverse/brake .. 1 accelerate
    float steer = 0.0f;    // -1 left .. 1 right (A/D: right = +)
};

// One wake ribbon point: emitted at the stern, expands + fades.
// Renderer draws a flat quad per point (width = spread).
struct WakePoint {
    Vec3 position;   // on the water surface
    Vec3 dir;        // boat heading when emitted (flat, unit)
    float age = 0.0f;
    float life = 3.2f;
    float strength = 1.0f; // 0..1 by speed at emission
    float Width() const { return 1.1f + age * 2.6f * strength; }
    float Alpha() const {
        return strength * Clamp(1.0f - age / life, 0.0f, 1.0f) * 0.55f;
    }
};

class Boat {
public:
    BoatConfig cfg;
    uint32_t id = 0;
    Vec3 position;   // waterline origin (hull centre at water level)
    Vec3 velocity;
    float yawDeg = 0.0f;
    float pitchDeg = 0.0f; // + = bow up
    float rollDeg = 0.0f;  // + = heel to port (left side up)
    float yawRateDeg = 0.0f;
    float health = 160.0f;
    VehicleDamage damage; // smoke/fire/power-loss states
    float pendingOccupantDamage = 0.0f; // burn, session-consumed
    VehicleDamageEvents pendingDamageEvents;
    bool occupied = false;
    bool beached = false;  // hull grounded on shore / shallows
    bool afloat = true;
    float engineRpm01 = 0.0f;
    float lastImpactSpeed = 0.0f; // grounding scrape, consumed by caller
    std::vector<WakePoint> wake;

    bool Destroyed() const { return health <= 0.0f; }
    Vec3 ForwardFlat() const {
        float y = DegToRad(yawDeg);
        return {std::cos(y), std::sin(y), 0};
    }
    Vec3 RightFlat() const { Vec3 f = ForwardFlat(); return {f.y, -f.x, 0}; }
    Vec3 LeftFlat() const { Vec3 f = ForwardFlat(); return {-f.y, f.x, 0}; }
    Vec3 Forward() const {
        float y = DegToRad(yawDeg), p = DegToRad(pitchDeg);
        return {std::cos(p) * std::cos(y), std::cos(p) * std::sin(y),
                std::sin(p)};
    }
    Vec3 Left() const {
        Vec3 f = Forward();
        Vec3 leftFlat = LeftFlat();
        Vec3 up0 = f.Cross(leftFlat).Normalized();
        float r = DegToRad(rollDeg);
        return leftFlat * std::cos(r) + up0 * std::sin(r);
    }
    Vec3 Up() const { return Forward().Cross(Left()).Normalized(); }
    Vec3 LocalToWorld(Vec3 local) const {
        return position + Forward() * local.x + Left() * local.y +
               Up() * local.z;
    }
    float ForwardSpeed() const { return velocity.Dot(ForwardFlat()); }
    float Speed() const { return Vec3{velocity.x, velocity.y, 0}.Length(); }
    float SpeedKmh() const { return Speed() * 3.6f; }
    // Driver seat (feet) + exit points beside the hull.
    Vec3 SeatWorld() const { return LocalToWorld({-0.55f, 0.42f, 0.05f}); }
    Vec3 ExitWorld(int side) const { // side 0 = port, 1 = starboard, 2 = stern
        const Vec3 local[3] = {{-0.4f, 1.85f, 0.0f},
                               {-0.4f, -1.85f, 0.0f},
                               {-3.9f, 0.0f, 0.0f}};
        return LocalToWorld(local[side < 0 ? 0 : side > 2 ? 2 : side]);
    }
    bool CanEnter(Vec3 playerPos, float range = 4.2f) const {
        if (occupied || Destroyed()) return false;
        Vec3 d = position - playerPos;
        d.z = 0.0f;
        return d.Length() < range &&
               std::fabs(playerPos.z - position.z) < 2.6f;
    }

    void Reset(Vec3 pos, float yaw) {
        position = pos;
        velocity = {};
        yawDeg = yaw;
        pitchDeg = rollDeg = yawRateDeg = 0.0f;
        health = cfg.maxHealth;
        damage.Reset();
        pendingOccupantDamage = 0.0f;
        pendingDamageEvents = VehicleDamageEvents{};
        occupied = false;
        beached = false;
        afloat = true;
        lastImpactSpeed = 0.0f;
        wake.clear();
        wakeTimer_ = 0.0f;
        bobPhase_ = float(id % 7) * 1.37f;
    }
    void ApplyDamage(float amount) {
        if (amount > 0.0f) health = std::max(0.0f, health - amount);
    }
    float Repair(float amount) {
        return damage.Repair(health, cfg.maxHealth, amount);
    }
    Vec3 EngineWorld() const { return LocalToWorld({-3.35f, 0, 0.75f}); }

    // One fixed step. world may be null (open water, seabed far
    // below waterLevel). Ground samples use a small search-up so
    // bridge decks overhead never read as the bottom.
    void Step(const BoatInput& in, float dt,
              const physics::World* world, float waterLevel) {
        if (dt <= 0.0f) return;
        {
            VehicleDamageEvents ev =
                damage.Tick(health, cfg.maxHealth, occupied, dt);
            pendingOccupantDamage += ev.occupantDamage;
            pendingDamageEvents.enteredSmoke |= ev.enteredSmoke;
            pendingDamageEvents.enteredFire |= ev.enteredFire;
            pendingDamageEvents.becameWreck |= ev.becameWreck;
        }
        time_ += dt;
        const float throttle = Clamp(in.throttle, -1.0f, 1.0f);
        const float steer = Clamp(in.steer, -1.0f, 1.0f);
        const bool driving = occupied && !Destroyed();

        // Hull ground samples: bow / stern / centre.
        auto groundAt = [&](Vec3 p) {
            if (!world) return waterLevel - 6.0f;
            float g = world->GroundHeight(
                {p.x, p.y, waterLevel + 0.6f}, 0.6f, 80.0f);
            return g < -1e5f ? waterLevel - 6.0f : g;
        };
        Vec3 fwd = ForwardFlat();
        Vec3 right = RightFlat();
        const float bowGround =
            groundAt(position + fwd * (cfg.length * 0.42f));
        const float sternGround =
            groundAt(position - fwd * (cfg.length * 0.42f));
        const float centreGround = groundAt(position);
        const float hullGround =
            std::max(centreGround,
                     std::max(bowGround, sternGround) - 0.25f);
        const float depthUnderHull = waterLevel - hullGround;
        const bool grounded = depthUnderHull < cfg.draft;
        const bool bowDeep =
            (waterLevel - bowGround) > cfg.draft;
        const bool sternDeep =
            (waterLevel - sternGround) > cfg.draft;

        float vF = velocity.Dot(fwd);
        float vL = velocity.Dot(right);

        // --- steering: rudder needs way on -------------------------
        float steerAuthority =
            Clamp(std::fabs(vF) / 6.0f, 0.0f, 1.0f) *
            (grounded ? 0.15f : 1.0f);
        float yawTarget = driving
            ? -steer * cfg.maxYawRateDeg * steerAuthority *
                  (vF < -0.3f ? -0.6f : 1.0f)
            : 0.0f;
        yawRateDeg = Lerp(yawRateDeg, yawTarget,
                          Clamp(dt * 3.5f, 0.0f, 1.0f));
        yawDeg += yawRateDeg * dt;
        while (yawDeg > 180.0f) yawDeg -= 360.0f;
        while (yawDeg < -180.0f) yawDeg += 360.0f;
        fwd = ForwardFlat();
        right = RightFlat();
        // Re-express velocity in the new frame (keeps the slide).
        vF = velocity.Dot(fwd);
        vL = velocity.Dot(right);

        // --- longitudinal forces -----------------------------------
        // Grounded hull: the engine still works toward whichever
        // end floats (bow deep = drive off a stern grounding at a
        // shoreline spawn; stern deep = reverse off a beach).
        // Toward dry land it only crawls, then churns.
        if (driving) {
            const float groundFactor = grounded ? 0.62f : 1.0f;
            if (throttle > 0.01f) {
                if (vF < -0.4f) vF += cfg.brakeDecel * throttle * dt;
                else if (bowDeep || !grounded) {
                    float taper =
                        Clamp(1.0f - vF / cfg.maxSpeed, 0.0f, 1.0f);
                    vF += cfg.engineAccel * damage.PowerScale() *
                          (0.4f + 0.6f * taper) *
                          throttle * groundFactor * dt;
                } else if (vF < 1.1f &&
                           hullGround < waterLevel + 0.30f)
                    vF += 0.9f * throttle * dt; // crawl up the beach
            } else if (throttle < -0.01f) {
                if (vF > 0.4f) vF += cfg.brakeDecel * throttle * dt;
                else if (sternDeep || !grounded) {
                    float taper =
                        Clamp(1.0f + vF / cfg.maxReverse, 0.0f, 1.0f);
                    vF += cfg.engineAccel * 0.55f * damage.PowerScale() *
                          (0.4f + 0.6f * taper) * throttle *
                          groundFactor * dt;
                }
            }
        }
        // Water drag + lateral keel grip (hull slides a little).
        float drag = grounded ? 1.6f : cfg.dragK +
                         0.004f * std::fabs(vF);
        if (!driving || std::fabs(throttle) < 0.01f || grounded)
            vF -= vF * Clamp(drag * dt, 0.0f, 1.0f);
        vL *= std::exp(-(grounded ? 4.0f : 1.9f) * dt);
        vF = Clamp(vF, -cfg.maxReverse - 2.0f, cfg.maxSpeed + 3.0f);
        velocity.x = fwd.x * vF + right.x * vL;
        velocity.y = fwd.y * vF + right.y * vL;
        engineRpm01 = driving
            ? Clamp(0.22f + std::fabs(throttle) * 0.5f +
                        std::fabs(vF) / cfg.maxSpeed * 0.4f, 0.0f, 1.0f)
            : 0.0f;

        // --- integrate + beach landing -----------------------------
        Vec3 before = position;
        position.x += velocity.x * dt;
        position.y += velocity.y * dt;
        // Re-sample at the new spot: running into a rising bottom
        // stops the hull instead of letting it climb the beach at
        // speed (slow crawl above handles deliberate beaching).
        const float newBow =
            groundAt(position + fwd * (cfg.length * 0.42f));
        const float newCentre = groundAt(position);
        if (vF > 1.2f && newBow > waterLevel + 0.55f) {
            // Bow hit dry land: stop short, scrape damage.
            position = before;
            lastImpactSpeed = std::max(lastImpactSpeed, vF);
            if (vF > 5.0f) ApplyDamage((vF - 5.0f) * 2.4f);
            velocity.x *= 0.15f;
            velocity.y *= 0.15f;
            vF *= 0.15f;
        }
        const float restZ = std::max(waterLevel, newCentre + cfg.draft);
        beached = newCentre > waterLevel - cfg.draft + 0.05f &&
                  std::fabs(vF) < 1.6f;
        afloat = newCentre < waterLevel - cfg.draft + 0.05f;

        // --- buoyancy / trim ---------------------------------------
        bobPhase_ += dt * 1.35f;
        float planing = Clamp(vF / cfg.maxSpeed, 0.0f, 1.0f);
        float bob = afloat ? std::sin(bobPhase_) * 0.055f *
                                 (1.0f - planing * 0.8f)
                           : 0.0f;
        float targetZ = restZ + bob + planing * 0.16f;
        position.z = Lerp(position.z, targetZ, Clamp(dt * 5.0f, 0.0f, 1.0f));
        velocity.z = 0.0f;

        float groundPitch = RadToDeg(std::atan2(
            bowGround - sternGround, cfg.length * 0.84f));
        float pitchTarget = grounded
            ? Clamp(groundPitch, -14.0f, 18.0f)
            : planing * 5.5f - Clamp(throttle, 0.0f, 1.0f) *
                                    (1.0f - planing) * 3.0f +
                  std::sin(bobPhase_ * 0.8f) * 0.7f * (1.0f - planing);
        pitchDeg = Lerp(pitchDeg, pitchTarget, Clamp(dt * 3.2f, 0.0f, 1.0f));
        // Heel out of the turn + resting bob roll.
        float rollTarget = Clamp(yawRateDeg * 0.42f, -13.0f, 13.0f) *
                               planing +
                           (afloat ? std::sin(bobPhase_ * 0.63f) * 1.1f *
                                         (1.0f - planing)
                                   : 0.0f);
        rollDeg = Lerp(rollDeg, rollTarget, Clamp(dt * 3.0f, 0.0f, 1.0f));

        // --- wake ----------------------------------------------------
        for (WakePoint& w : wake) w.age += dt;
        wake.erase(std::remove_if(wake.begin(), wake.end(),
                                  [](const WakePoint& w) {
                                      return w.age >= w.life;
                                  }),
                   wake.end());
        wakeTimer_ -= dt;
        float speed = Speed();
        if (afloat && speed > 2.0f && wakeTimer_ <= 0.0f) {
            wakeTimer_ = 0.09f;
            WakePoint w;
            w.position = position - fwd * (cfg.length * 0.48f);
            w.position.z = waterLevel + 0.04f;
            w.dir = fwd;
            w.strength = Clamp(speed / cfg.maxSpeed, 0.15f, 1.0f);
            wake.push_back(w);
            if (wake.size() > 140)
                wake.erase(wake.begin(),
                           wake.begin() + (wake.size() - 140));
        }
    }

private:
    float wakeTimer_ = 0.0f;
    float bobPhase_ = 0.0f;
    float time_ = 0.0f;
};

} // namespace ne::game
