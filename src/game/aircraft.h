// aircraft.h - flyable helicopter + light plane. Header-only,
// deterministic fixed-step friendly, same style as vehicle.h /
// water.h. Z-up, metres, degrees at the edges.
//
// One Aircraft class, two flight models sharing hull/damage/seat
// plumbing (vehicle_damage.h):
//   Helicopter: collective (Space/Ctrl) climbs/descends with a
//     hover hold, W/S + A/D tilt the rotor disc to translate
//     (velocity chases the tilt, drag caps it), Q/E pedal yaw,
//     Shift boost. Engine/rotor spool up before lift. A dead
//     engine (wreck/fire power loss) means autorotation descent:
//     fall, flare is all you have.
//   Plane: W/S set a persistent throttle, A/D bank to turn
//     (yaw follows bank), Space/Ctrl elevator pitch, R brakes on
//     the ground roll. Lift needs airspeed: below stall speed
//     the nose drops and the plane sinks until speed builds.
//     Rotate at rotateSpeed with elevator up to take off; land
//     by flaring onto the gear - hard touchdowns bend the hull.
// Both: ground/water contact + slope attitude, wall/building
// collision ray with slide + impact damage, service ceiling,
// damage states (smoke/fire/power loss/burn-out) and a bailout
// exit point the session turns into a parachute drop (drop.h).
#pragma once
#include <core/math.h>
#include <physics/physics.h>
#include "vehicle_damage.h"
#include <algorithm>
#include <cmath>
#include <cstdint>

namespace ne::game {

enum class AircraftKind : uint8_t { Helicopter, Plane };

inline const char* AircraftKindName(AircraftKind kind) {
    return kind == AircraftKind::Helicopter ? "HELICOPTER" : "PLANE";
}

struct AircraftConfig {
    float length = 11.0f, width = 2.6f, height = 3.2f;
    float rotorRadius = 5.4f;   // heli main rotor / plane prop disc
    float clearance = 1.25f;    // origin height above ground parked
    float radius = 2.2f;        // collision ray reach base
    float maxHealth = 260.0f;
    float maxSpeed = 48.0f;     // m/s level (heli) / cruise (plane)
    float boostSpeed = 60.0f;
    float engineAccel = 9.0f;   // plane thrust / heli tilt accel
    float climbRate = 9.0f;     // heli collective climb m/s
    float descendRate = 7.0f;
    float yawRateDeg = 55.0f;   // heli pedals
    float maxBankDeg = 52.0f;   // plane roll limit
    float stallSpeed = 17.0f;   // plane: below = sink + nose drop
    float rotateSpeed = 21.0f;  // plane: elevator lifts off here
    float gravity = 16.5f;
    float ceilingAgl = 240.0f;  // soft service ceiling above ground
};

inline AircraftConfig AircraftConfigFor(AircraftKind kind) {
    AircraftConfig cfg;
    if (kind == AircraftKind::Plane) {
        cfg.length = 9.6f;
        cfg.width = 11.8f;      // wingspan
        cfg.height = 2.9f;
        cfg.rotorRadius = 1.15f; // prop disc
        cfg.clearance = 1.15f;
        cfg.radius = 2.6f;
        cfg.maxHealth = 220.0f;
        cfg.maxSpeed = 62.0f;
        cfg.boostSpeed = 74.0f;
        cfg.engineAccel = 7.5f;
        cfg.climbRate = 13.0f;
        cfg.descendRate = 16.0f;
        cfg.yawRateDeg = 22.0f; // rudder only; bank does the turning
    }
    return cfg;
}

// Pilot inputs, -1..1 axes. Session maps keys per kind:
//   heli:  pitchAxis W/S, rollAxis A/D, yawAxis Q/E,
//          collective Space/Ctrl, boost Shift
//   plane: throttleAxis W/S (sets throttle), rollAxis A/D,
//          pitchAxis Space/Ctrl (elevator), yawAxis Q/E rudder,
//          brake R, boost Shift
struct AircraftInput {
    float pitchAxis = 0.0f;    // + = nose-up demand (plane) /
                               //     forward tilt is -pitchAxis
                               //     for heli via session mapping
    float rollAxis = 0.0f;     // + = bank/strafe right (D)
    float yawAxis = 0.0f;      // + = nose right (E)
    float collective = 0.0f;   // heli: + climb, - descend
    float throttleAxis = 0.0f; // plane: + spool throttle up
    bool boost = false;
    bool brake = false;
    Vec3 wind{};               // weather wind m/s
};

struct AircraftEvents {
    bool tookOff = false;
    bool landed = false;
    float touchdownSink = 0.0f; // downward m/s at landing
    bool hardLanding = false;
    bool stalled = false;       // entered stall this step (plane)
    float occupantDamage = 0.0f; // burn + crash, session applies
    VehicleDamageEvents damage;
};

class Aircraft {
public:
    AircraftKind kind = AircraftKind::Helicopter;
    AircraftConfig cfg = AircraftConfigFor(AircraftKind::Helicopter);
    uint32_t id = 0;
    Vec3 position; // hull centre (clearance above ground parked)
    Vec3 velocity;
    float yawDeg = 0.0f;   // nose, CCW from +X
    float pitchDeg = 0.0f; // + = nose up
    float rollDeg = 0.0f;  // + = left side up (bank right)
    float yawRateDeg = 0.0f;
    float health = 260.0f;
    VehicleDamage damage;
    bool occupied = false;
    bool grounded = true;
    float throttle01 = 0.0f; // plane throttle / heli collective load
    float spool01 = 0.0f;    // engine+rotor/prop spool 0..1
    float rotorDeg = 0.0f;   // main rotor / prop angle (visual)
    float tailRotorDeg = 0.0f;
    float altitudeAgl = 0.0f; // origin height above surface below
    float lastImpactSpeed = 0.0f; // wall/ground hit, consumed
    bool stalled = false;         // plane below stall speed airborne

    bool Destroyed() const { return health <= 0.0f; }
    bool Airborne() const { return !grounded; }
    Vec3 ForwardFlat() const {
        float y = DegToRad(yawDeg);
        return {std::cos(y), std::sin(y), 0};
    }
    Vec3 RightFlat() const {
        Vec3 f = ForwardFlat();
        return {f.y, -f.x, 0};
    }
    Vec3 LeftFlat() const {
        Vec3 f = ForwardFlat();
        return {-f.y, f.x, 0};
    }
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
    float Speed() const { return velocity.Length(); }
    float SpeedKmh() const { return Speed() * 3.6f; }
    // Pilot seat (feet) + bailout/exit point beside the hull.
    Vec3 SeatWorld() const {
        return LocalToWorld(kind == AircraftKind::Helicopter
                                ? Vec3{1.55f, 0.45f, -0.85f}
                                : Vec3{0.55f, 0.42f, -0.55f});
    }
    Vec3 ExitWorld(int side = 0) const { // 0 left, 1 right, 2 rear
        const float out = kind == AircraftKind::Helicopter ? 2.6f
                                                           : 3.4f;
        const Vec3 local[3] = {{0.6f, out, -0.4f},
                               {0.6f, -out, -0.4f},
                               {-cfg.length * 0.55f, 0, -0.4f}};
        return LocalToWorld(local[side < 0 ? 0 : side > 2 ? 2 : side]);
    }
    // Engine bay: smoke/fire emitter origin.
    Vec3 EngineWorld() const {
        return LocalToWorld(kind == AircraftKind::Helicopter
                                ? Vec3{0.2f, 0, 1.35f}
                                : Vec3{3.4f, 0, 0.35f});
    }
    bool CanEnter(Vec3 playerPos, float range = 5.2f) const {
        if (occupied || Destroyed() || !grounded) return false;
        Vec3 d = position - playerPos;
        d.z = 0.0f;
        return d.Length() < range &&
               std::fabs(playerPos.z - position.z) < 3.2f;
    }
    // Bailout is worthwhile (parachute) above this height; below
    // it a normal exit onto the ground/water is safer.
    bool BailoutHeight() const { return altitudeAgl > 14.0f; }

    void Reset(AircraftKind k, Vec3 pos, float yaw) {
        kind = k;
        cfg = AircraftConfigFor(k);
        position = pos;
        velocity = {};
        yawDeg = yaw;
        pitchDeg = rollDeg = yawRateDeg = 0.0f;
        health = cfg.maxHealth;
        damage.Reset();
        occupied = false;
        grounded = true;
        throttle01 = spool01 = 0.0f;
        rotorDeg = tailRotorDeg = 0.0f;
        altitudeAgl = cfg.clearance;
        lastImpactSpeed = 0.0f;
        stalled = false;
    }
    void ApplyDamage(float amount) {
        if (amount > 0.0f) health = std::max(0.0f, health - amount);
    }
    float Repair(float amount) {
        return damage.Repair(health, cfg.maxHealth, amount);
    }

    // One fixed step. world may be null (flat z=0 test ground).
    // waterLevel: ditch surface on terrain maps (-1e6 = dry map).
    AircraftEvents Step(const AircraftInput& in, float dt,
                        const physics::World* world,
                        float waterLevel = -1e6f) {
        AircraftEvents ev;
        if (dt <= 0.0f) return ev;
        const bool flying = occupied && !Destroyed();
        const float power = damage.PowerScale();

        // Damage states first: burning hulls burn down (and burn
        // the pilot) even parked; power loss applies below.
        ev.damage = damage.Tick(health, cfg.maxHealth, occupied, dt);
        ev.occupantDamage += ev.damage.occupantDamage;
        const float powerNow = damage.PowerScale();
        (void)power;

        float surface = SurfaceBelow(world, position, waterLevel);
        altitudeAgl = position.z - surface;
        const bool wasGrounded = grounded;
        if (position.z <= surface + cfg.clearance + 0.06f &&
            velocity.z <= 0.5f)
            grounded = true;

        // --- engine spool -----------------------------------------
        const bool wantEngine =
            flying &&
            (kind == AircraftKind::Helicopter
                 ? (in.collective > 0.05f || Airborne() ||
                    spool01 > 0.02f)
                 : (throttle01 > 0.02f || in.throttleAxis > 0.05f ||
                    Airborne()));
        const float spoolRate = wantEngine ? 0.38f : -0.30f;
        spool01 = Clamp(spool01 + spoolRate * dt * powerNow, 0.0f,
                        1.0f);
        if (Destroyed()) spool01 = std::max(0.0f, spool01 - dt * 0.8f);
        rotorDeg += spool01 *
                    (kind == AircraftKind::Helicopter ? 780.0f
                                                      : 2100.0f) *
                    dt;
        tailRotorDeg += spool01 * 3200.0f * dt;
        while (rotorDeg > 360.0f) rotorDeg -= 360.0f;
        while (tailRotorDeg > 360.0f) tailRotorDeg -= 360.0f;

        if (kind == AircraftKind::Helicopter)
            StepHelicopter(in, dt, flying, powerNow, surface, ev);
        else
            StepPlane(in, dt, flying, powerNow, surface, ev);

        // --- integrate ---------------------------------------------
        position = position + velocity * dt;

        // Wall / building collision: ray along velocity, slide on
        // steep faces (ground clamp handles shallow ones).
        const float speed = Speed();
        if (world && speed > 1.0f) {
            Vec3 dir = velocity / speed;
            float reach = cfg.radius + speed * dt + 0.05f;
            physics::Hit hit = world->Raycast(
                {position, dir, reach}, physics::Layer::World);
            if (hit.hit && hit.normal.z < 0.45f) {
                float into = -velocity.Dot(hit.normal);
                if (into > 0.0f) {
                    if (into > 4.0f) {
                        lastImpactSpeed =
                            std::max(lastImpactSpeed, into);
                        ApplyDamage((into - 4.0f) * 3.0f);
                        if (occupied && into > 9.0f)
                            ev.occupantDamage +=
                                (into - 9.0f) * 1.8f;
                    }
                    velocity = velocity + hit.normal * into;
                    velocity = velocity * 0.55f;
                    float back = reach - hit.dist;
                    if (back > 0.0f) position = position - dir * back;
                }
            }
        }

        // --- ground / water contact --------------------------------
        surface = SurfaceBelow(world, position, waterLevel);
        const float restZ = surface + cfg.clearance;
        altitudeAgl = position.z - surface;
        if (position.z <= restZ) {
            const float sink = -velocity.z;
            if (!wasGrounded && Airborne()) {
                ev.landed = true;
                ev.touchdownSink = std::max(0.0f, sink);
                const float softSink =
                    kind == AircraftKind::Helicopter ? 5.5f : 4.5f;
                const float attitude =
                    std::max(std::fabs(pitchDeg),
                             std::fabs(rollDeg));
                if (sink > softSink || attitude > 34.0f) {
                    ev.hardLanding = true;
                    lastImpactSpeed =
                        std::max(lastImpactSpeed, sink);
                    ApplyDamage(std::max(0.0f, sink - softSink) *
                                    7.0f +
                                std::max(0.0f, attitude - 34.0f) *
                                    1.2f);
                    if (occupied && sink > softSink + 3.0f)
                        ev.occupantDamage +=
                            (sink - softSink - 3.0f) * 4.0f;
                }
                // Plane arriving too fast sideways / heli sliding
                // fast into the deck scrapes the hull.
                const float lat =
                    std::fabs(velocity.Dot(RightFlat()));
                if (lat > 9.0f) ApplyDamage((lat - 9.0f) * 2.0f);
            }
            position.z = restZ;
            if (velocity.z < 0.0f) velocity.z = 0.0f;
            grounded = true;
            altitudeAgl = cfg.clearance;
            stalled = false;
        } else if (position.z > restZ + 0.25f) {
            grounded = false;
        }
        if (wasGrounded && Airborne() && !ev.landed)
            ev.tookOff = true;
        if (grounded && !occupied)
            GroundAttitude(world, dt);
        // Soft ceiling: no climbing past it, no hard wall.
        if (altitudeAgl > cfg.ceilingAgl && velocity.z > 0.0f)
            velocity.z = std::max(
                0.0f, velocity.z -
                          (altitudeAgl - cfg.ceilingAgl) * dt * 2.0f);

        // Classify impact damage taken this step right away so
        // smoke/fire starts the same tick it was earned.
        VehicleDamageEvents post =
            damage.Tick(health, cfg.maxHealth, occupied, 0.0001f);
        ev.damage.enteredSmoke =
            ev.damage.enteredSmoke || post.enteredSmoke;
        ev.damage.enteredFire =
            ev.damage.enteredFire || post.enteredFire;
        ev.damage.becameWreck =
            ev.damage.becameWreck || post.becameWreck;
        return ev;
    }

private:
    static float SurfaceBelow(const physics::World* world, Vec3 p,
                              float waterLevel) {
        float ground = 0.0f;
        if (world) {
            float g = world->GroundHeight(p, 1.0f, 4000.0f);
            ground = g > -1e5f ? g : 0.0f;
        }
        return std::max(ground, waterLevel);
    }
    void WrapYaw() {
        while (yawDeg > 180.0f) yawDeg -= 360.0f;
        while (yawDeg < -180.0f) yawDeg += 360.0f;
    }
    // Slope attitude while parked/rolling (sampled like the buggy).
    void GroundAttitude(const physics::World* world, float dt) {
        if (!world) {
            pitchDeg = Lerp(pitchDeg, 0.0f, Clamp(dt * 5, 0, 1));
            rollDeg = Lerp(rollDeg, 0.0f, Clamp(dt * 5, 0, 1));
            return;
        }
        Vec3 fwd = ForwardFlat(), left = LeftFlat();
        auto g = [&](Vec3 p) {
            float h = world->GroundHeight(
                {p.x, p.y, position.z}, 2.5f, 30.0f);
            return h > -1e5f ? h : position.z - cfg.clearance;
        };
        float front = g(position + fwd * 2.2f);
        float rear = g(position - fwd * 2.2f);
        float l = g(position + left * 1.4f);
        float r = g(position - left * 1.4f);
        float pitchT = Clamp(
            RadToDeg(std::atan2(front - rear, 4.4f)), -22.0f, 22.0f);
        float rollT = Clamp(
            RadToDeg(std::atan2(l - r, 2.8f)), -22.0f, 22.0f);
        float k = Clamp(dt * 5.0f, 0.0f, 1.0f);
        pitchDeg = Lerp(pitchDeg, pitchT, k);
        rollDeg = Lerp(rollDeg, rollT, k);
    }

    void StepHelicopter(const AircraftInput& in, float dt,
                        bool flying, float power, float surface,
                        AircraftEvents& ev) {
        (void)ev;
        const float collective =
            flying ? Clamp(in.collective, -1.0f, 1.0f) : 0.0f;
        throttle01 = flying ? Clamp(0.45f + collective * 0.55f, 0, 1)
                            : 0.0f;
        const bool liftReady = spool01 > 0.55f && power > 0.05f;

        // Pedal yaw (Q/E); a wrecked tail spins slowly as it falls.
        float yawTarget = 0.0f;
        if (flying && liftReady)
            yawTarget = -Clamp(in.yawAxis, -1.0f, 1.0f) *
                        cfg.yawRateDeg * (grounded ? 0.35f : 1.0f);
        else if (Destroyed() && Airborne())
            yawTarget = 38.0f; // torque spin, no tail rotor
        yawRateDeg = Lerp(yawRateDeg, yawTarget,
                          Clamp(dt * 4.0f, 0.0f, 1.0f));
        yawDeg += yawRateDeg * dt;
        WrapYaw();

        // Cyclic tilt: pitchAxis + = nose up (session sends W as
        // negative), rollAxis + = bank right / strafe right.
        const float pitchT =
            flying && Airborne()
                ? Clamp(in.pitchAxis, -1.0f, 1.0f) * 21.0f
                : 0.0f;
        const float rollT =
            flying && Airborne()
                ? Clamp(in.rollAxis, -1.0f, 1.0f) * 19.0f
                : 0.0f;
        const float k = Clamp(dt * 3.2f, 0.0f, 1.0f);
        if (grounded && !flying) {
            // Parked: settle level (slope handled by caller world
            // in StepPlane; heli skids level enough for arcade).
            pitchDeg = Lerp(pitchDeg, 0.0f, k);
            rollDeg = Lerp(rollDeg, 0.0f, k);
        } else {
            pitchDeg = Lerp(pitchDeg, pitchT, k);
            rollDeg = Lerp(rollDeg, rollT, k);
        }

        Vec3 fwd = ForwardFlat(), right = RightFlat();
        float vF = velocity.Dot(fwd);
        float vR = velocity.Dot(right);
        if (grounded) {
            // Skids grip: bleed horizontal speed, no translation
            // until the collective lifts her off.
            float grip = std::exp(-6.0f * dt);
            vF *= grip;
            vR *= grip;
            if (flying && liftReady && collective > 0.12f) {
                velocity.z = collective * cfg.climbRate * power *
                             spool01;
                grounded = false;
            } else {
                velocity.z = std::min(velocity.z, 0.0f);
            }
        } else {
            // Tilt accelerates, drag caps: nose-down tilt drives
            // forward, bank strafes. Boost raises the cap.
            const float maxV =
                (in.boost && flying ? cfg.boostSpeed : cfg.maxSpeed) *
                (0.45f + 0.55f * power);
            const float accel = cfg.engineAccel * power * spool01;
            vF += -std::sin(DegToRad(pitchDeg)) * accel * 2.1f * dt;
            vR += std::sin(DegToRad(rollDeg)) * accel * 1.9f * dt;
            // Quadratic-ish drag toward the cap + hover damping
            // when the disc is level (hands-off = station-keeping).
            float dragK = 0.16f + 0.55f / std::max(8.0f, maxV);
            vF -= vF * dragK * dt * (std::fabs(vF) / maxV + 0.35f);
            vR -= vR * dragK * dt * (std::fabs(vR) / maxV + 0.35f);
            vF = Clamp(vF, -maxV * 0.45f, maxV);
            vR = Clamp(vR, -maxV * 0.55f, maxV * 0.55f);
            // Collective vertical: climb/descend demand, else
            // hover hold (vz decays to 0). Power loss / dead
            // engine = autorotation sink you can only soften.
            float vzTarget;
            if (!flying || !liftReady)
                vzTarget = Destroyed() ? -13.0f : -6.5f;
            else if (collective > 0.05f)
                vzTarget = collective * cfg.climbRate * power;
            else if (collective < -0.05f)
                vzTarget = collective * cfg.descendRate;
            else
                vzTarget = 0.0f;
            const float vzRate = liftReady ? 16.0f : 4.5f;
            velocity.z += Clamp(vzTarget - velocity.z,
                                -vzRate * dt, vzRate * dt);
            // Wind drift: the disc weathervanes a little.
            vF += in.wind.Dot(fwd) * 0.10f * dt;
            vR += in.wind.Dot(right) * 0.10f * dt;
        }
        velocity.x = fwd.x * vF + right.x * vR;
        velocity.y = fwd.y * vF + right.y * vR;
        (void)surface;
    }

    void StepPlane(const AircraftInput& in, float dt, bool flying,
                   float power, float surface, AircraftEvents& ev) {
        // Persistent throttle (W/S nudges it, it stays set).
        if (flying)
            throttle01 = Clamp(
                throttle01 + Clamp(in.throttleAxis, -1.0f, 1.0f) *
                                 0.55f * dt,
                0.0f, 1.0f);
        else if (grounded)
            throttle01 = std::max(0.0f, throttle01 - dt * 0.8f);
        const float thrust = flying ? throttle01 * power * spool01
                                    : 0.0f;
        const float airspeed = ForwardSpeed();
        const bool wasStalled = stalled;
        stalled = Airborne() && airspeed < cfg.stallSpeed;
        if (stalled && !wasStalled) ev.stalled = true;

        // Bank to turn: A/D sets roll, yaw follows the bank.
        const float rollT =
            flying ? Clamp(in.rollAxis, -1.0f, 1.0f) *
                         cfg.maxBankDeg * (grounded ? 0.12f : 1.0f)
                   : 0.0f;
        rollDeg = Lerp(rollDeg, rollT, Clamp(dt * 2.6f, 0, 1));
        float yawTarget = 0.0f;
        if (Airborne()) {
            const float turn = Clamp(
                -rollDeg * 0.62f, -34.0f, 34.0f); // bank right = -yaw
            yawTarget = turn *
                        Clamp(airspeed / 30.0f, 0.25f, 1.15f);
            if (flying)
                yawTarget += -Clamp(in.yawAxis, -1.0f, 1.0f) *
                             cfg.yawRateDeg * 0.5f;
        } else if (flying && airspeed > 2.0f) {
            // Ground steering: rudder/nosewheel, needs way on.
            yawTarget = -Clamp(in.yawAxis + in.rollAxis * 0.7f,
                               -1.0f, 1.0f) *
                        26.0f *
                        Clamp(airspeed / 14.0f, 0.0f, 1.0f) *
                        (airspeed < 0 ? -0.6f : 1.0f);
        }
        yawRateDeg = Lerp(yawRateDeg, yawTarget,
                          Clamp(dt * 3.0f, 0.0f, 1.0f));
        yawDeg += yawRateDeg * dt;
        WrapYaw();

        // Elevator pitch; stall drops the nose on its own.
        float pitchT = 0.0f;
        if (flying)
            pitchT = Clamp(in.pitchAxis, -1.0f, 1.0f) * 24.0f;
        if (stalled) pitchT = std::min(pitchT, -16.0f);
        if (grounded && airspeed < cfg.rotateSpeed)
            pitchT = std::min(pitchT, 2.0f); // gear holds the nose
        pitchDeg = Lerp(pitchDeg, pitchT,
                        Clamp(dt * (grounded ? 5.0f : 2.2f), 0, 1));

        Vec3 fwd = ForwardFlat(), right = RightFlat();
        float vF = velocity.Dot(fwd);
        float vR = velocity.Dot(right);
        if (grounded) {
            // Ground roll: thrust vs rolling drag + brakes.
            if (thrust > 0.01f) {
                float taper =
                    Clamp(1.0f - vF / cfg.maxSpeed, 0.0f, 1.0f);
                vF += cfg.engineAccel * thrust *
                      (0.45f + 0.55f * taper) * dt;
            }
            float drag = 0.55f + (in.brake && flying ? 7.5f : 0.0f) +
                         (occupied ? 0.0f : 2.0f);
            vF -= Clamp(vF, -drag * dt, drag * dt);
            vR *= std::exp(-7.0f * dt); // gear grip
            velocity.z = 0.0f;
            // Rotate: elevator up past rotate speed lifts off;
            // very fast with no elevator still unsticks gently.
            const bool rotate =
                flying && vF > cfg.rotateSpeed &&
                in.pitchAxis > 0.15f;
            const bool unstick = vF > cfg.stallSpeed + 13.0f;
            if (rotate || unstick) {
                grounded = false;
                velocity.z = rotate ? 3.2f : 1.2f;
                pitchDeg = std::max(pitchDeg, 9.0f);
            }
        } else {
            // Airborne: thrust along the nose, velocity chases the
            // nose direction (lift), gravity sinks a slow wing.
            const float maxV =
                (in.boost && flying ? cfg.boostSpeed : cfg.maxSpeed);
            vF += cfg.engineAccel * thrust * dt;
            vF -= vF * (0.10f + 0.35f * std::fabs(vF) / maxV) * dt *
                  0.55f;
            // Climbing trades speed, diving gains it.
            vF -= cfg.gravity * std::sin(DegToRad(pitchDeg)) * dt *
                  0.62f;
            vF = Clamp(vF, -6.0f, maxV + 10.0f);
            vR *= std::exp(-2.4f * dt); // coordinated-ish flight
            // Vertical: flight path follows pitch when the wing
            // flies; below stall it mushes downward.
            const float lift01 =
                Clamp((airspeed - cfg.stallSpeed * 0.55f) /
                          (cfg.stallSpeed * 0.75f),
                      0.0f, 1.0f);
            float vzTarget =
                std::sin(DegToRad(pitchDeg)) * std::max(0.0f, vF) *
                    lift01 -
                (1.0f - lift01) * 11.0f;
            if (Destroyed()) vzTarget = std::min(vzTarget, -7.0f);
            velocity.z += Clamp(vzTarget - velocity.z, -13.0f * dt,
                                13.0f * dt);
            vF += in.wind.Dot(fwd) * 0.05f * dt;
            vR += in.wind.Dot(right) * 0.05f * dt;
        }
        velocity.x = fwd.x * vF + right.x * vR;
        velocity.y = fwd.y * vF + right.y * vR;
        (void)surface;
    }
};

} // namespace ne::game
