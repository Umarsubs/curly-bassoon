// vehicle.h - arcade buggy/jeep: suspension raycasts, drift,
// flip recovery. Header-only, deterministic fixed-step friendly,
// same style as player.h. Z-up, metres, degrees at the edges.
//
// Model: a point-mass chassis with yaw/pitch/roll. Four suspension
// rays (one per wheel mount, straight down in world space) find the
// ground; their average height drives a spring that holds the
// chassis at ride height, and front/rear + left/right height
// differences give pitch/roll targets the body springs toward.
// Driving forces act in the flat yaw frame: engine/brake along the
// nose, and a lateral grip force that kills sideways velocity.
// Handbrake drops the grip and boosts yaw rate, so the velocity
// vector lags the nose - that lag is the drift. Walls/props are a
// forward ray + slide (steep normals only, so slopes never block).
// A flipped, slow chassis auto-recovers upright after a short
// delay (PUBG-style flip recovery, no button needed).
#pragma once
#include <core/math.h>
#include <physics/physics.h>
#include "vehicle_damage.h"
#include <algorithm>
#include <cmath>
#include <cstdint>

namespace ne::game {

struct VehicleConfig {
    // Geometry (buggy ~3.6 m long, 1.9 m wide, wheels r=0.38).
    float wheelBase = 2.7f;    // front/rear axle distance
    float track = 1.7f;        // left/right wheel distance
    float wheelRadius = 0.38f;
    float rideHeight = 0.55f;  // chassis origin above ground at rest
    float length = 3.6f, width = 1.9f, height = 1.55f;
    // Driving.
    float engineAccel = 11.0f;     // m/s^2 at low speed
    float maxSpeed = 34.0f;        // m/s forward (~122 km/h)
    float maxReverse = 10.0f;      // m/s
    float brakeDecel = 20.0f;
    float dragK = 0.012f;          // quadratic-ish top-end taper
    float rollingDrag = 0.35f;     // m/s^2 coast-down
    float maxSteerDeg = 34.0f;     // at a standstill, less at speed
    float steerRateDeg = 160.0f;   // wheel turn speed
    float gripRate = 9.0f;         // lateral velocity kill, 1/s
    float driftGripRate = 1.6f;    // handbrake grip
    float handbrakeDecel = 9.0f;
    float gravity = 16.5f;         // arcade-heavy, snappy landings
    // Suspension spring (per chassis, from averaged wheel rays).
    float springK = 55.0f;         // 1/s^2 per metre of compression
    float springDamping = 9.0f;
    float suspensionTravel = 0.55f; // ray reach below rest contact
    float maxHealth = 100.0f;
};

struct VehicleInput {
    float throttle = 0.0f; // -1 reverse/brake .. 1 accelerate (W/S)
    float steer = 0.0f;    // -1 left .. 1 right (A/D: right = +)
    bool handbrake = false;
};

class Vehicle {
public:
    VehicleConfig cfg;
    uint32_t id = 0;
    uint32_t editorId = 0; // editor-placed (game/editor.h), 0 = match
    Vec3 position;          // chassis origin (rideHeight above ground)
    Vec3 velocity;
    float yawDeg = 0.0f;    // nose direction, CCW from +X
    float pitchDeg = 0.0f;  // + = nose up
    float rollDeg = 0.0f;   // + = left side up (roll toward right)
    float yawRateDeg = 0.0f;
    float health = 100.0f;
    VehicleDamage damage; // smoke/fire/power-loss states
    // Burn damage owed to a seated driver + state-entry events,
    // accumulated per step and consumed by the session.
    float pendingOccupantDamage = 0.0f;
    VehicleDamageEvents pendingDamageEvents;
    bool occupied = false;
    // Per-wheel state, order FL FR RL RR (left = +Y local).
    float wheelCompression[4] = {0, 0, 0, 0}; // 0..1 visual travel
    bool wheelGrounded[4] = {false, false, false, false};
    float steerDeg = 0.0f;  // current front-wheel angle (+ = right)
    float wheelSpinDeg = 0.0f;
    float lastImpactSpeed = 0.0f; // m/s into a wall, consumed by caller
    float flipTimer = 0.0f;
    bool flipped = false;
    float engineRpm01 = 0.0f; // HUD/audio flavour

    bool Destroyed() const { return health <= 0.0f; }
    Vec3 ForwardFlat() const {
        float y = DegToRad(yawDeg);
        return {std::cos(y), std::sin(y), 0};
    }
    Vec3 RightFlat() const { Vec3 f = ForwardFlat(); return {f.y, -f.x, 0}; }
    // Full basis (yaw -> pitch -> roll), local +X nose, +Y left, +Z up.
    Vec3 Forward() const {
        float y = DegToRad(yawDeg), p = DegToRad(pitchDeg);
        return {std::cos(p) * std::cos(y), std::cos(p) * std::sin(y),
                std::sin(p)};
    }
    Vec3 Left() const {
        Vec3 f = Forward();
        Vec3 leftFlat{-std::sin(DegToRad(yawDeg)),
                      std::cos(DegToRad(yawDeg)), 0};
        Vec3 up0 = f.Cross(leftFlat).Normalized();
        float r = DegToRad(rollDeg);
        return leftFlat * std::cos(r) + up0 * std::sin(r);
    }
    Vec3 Up() const { return Forward().Cross(Left()).Normalized(); }
    Vec3 LocalToWorld(Vec3 local) const {
        return position + Forward() * local.x + Left() * local.y +
               Up() * local.z;
    }
    // Wheel centre in world space (visual + suspension mount).
    Vec3 WheelWorld(int i) const {
        const float hx = cfg.wheelBase * 0.5f, hy = cfg.track * 0.5f;
        const Vec3 local[4] = {{hx, hy, -0.17f}, {hx, -hy, -0.17f},
                               {-hx, hy, -0.17f}, {-hx, -hy, -0.17f}};
        return LocalToWorld(local[i & 3]);
    }
    float ForwardSpeed() const { return velocity.Dot(ForwardFlat()); }
    float LateralSpeed() const { return velocity.Dot(RightFlat()); }
    float Speed() const {
        return Vec3{velocity.x, velocity.y, 0}.Length();
    }
    float SpeedKmh() const { return Speed() * 3.6f; }
    int GroundedWheels() const {
        int n = 0;
        for (bool g : wheelGrounded) n += g ? 1 : 0;
        return n;
    }
    bool Airborne() const { return GroundedWheels() == 0; }

    void Reset(Vec3 pos, float yaw) {
        position = pos;
        velocity = {};
        yawDeg = yaw;
        pitchDeg = rollDeg = yawRateDeg = steerDeg = 0.0f;
        health = cfg.maxHealth;
        damage.Reset();
        pendingOccupantDamage = 0.0f;
        pendingDamageEvents = VehicleDamageEvents{};
        occupied = false;
        flipTimer = 0.0f;
        flipped = false;
        lastImpactSpeed = 0.0f;
        for (int i = 0; i < 4; ++i) {
            wheelCompression[i] = 0.35f;
            wheelGrounded[i] = false;
        }
    }
    void ApplyDamage(float amount) {
        if (amount > 0.0f) health = std::max(0.0f, health - amount);
    }
    float Repair(float amount) {
        return damage.Repair(health, cfg.maxHealth, amount);
    }
    Vec3 EngineWorld() const { return LocalToWorld({1.15f, 0, 0.35f}); }

    // One fixed step. world may be null (flat z=0 test ground).
    void Step(const VehicleInput& in, float dt,
              const physics::World* world) {
        if (dt <= 0.0f) return;
        {
            VehicleDamageEvents ev =
                damage.Tick(health, cfg.maxHealth, occupied, dt);
            pendingOccupantDamage += ev.occupantDamage;
            pendingDamageEvents.enteredSmoke |= ev.enteredSmoke;
            pendingDamageEvents.enteredFire |= ev.enteredFire;
            pendingDamageEvents.becameWreck |= ev.becameWreck;
        }
        const float throttle = Clamp(in.throttle, -1.0f, 1.0f);
        const float steerIn = Clamp(in.steer, -1.0f, 1.0f);
        const bool driving = occupied && !Destroyed() && !flipped;
        const float fwdSpeed = ForwardSpeed();
        const float speed = Speed();

        // --- steering: less lock at speed, wheels chase the target --
        const float lock = cfg.maxSteerDeg /
                           (1.0f + speed * 0.055f);
        const float steerTarget = driving ? steerIn * lock : 0.0f;
        const float maxDelta = cfg.steerRateDeg * dt;
        steerDeg += Clamp(steerTarget - steerDeg, -maxDelta, maxDelta);

        // --- yaw: bicycle model, handbrake flicks the tail out -----
        // steerDeg + = wheels right; yaw is CCW, so right turn is -.
        if (GroundedWheels() > 0) {
            float rate = -std::tan(DegToRad(steerDeg)) * fwdSpeed /
                         cfg.wheelBase; // rad/s
            if (in.handbrake && driving)
                rate *= 1.9f; // drift: nose rotates, velocity lags
            yawRateDeg = Lerp(yawRateDeg, RadToDeg(rate),
                              Clamp(dt * 10.0f, 0.0f, 1.0f));
        } else {
            yawRateDeg *= std::max(0.0f, 1.0f - dt * 0.6f);
        }
        yawDeg += yawRateDeg * dt;
        while (yawDeg > 180.0f) yawDeg -= 360.0f;
        while (yawDeg < -180.0f) yawDeg += 360.0f;

        // --- longitudinal forces --------------------------------------
        Vec3 fwd = ForwardFlat();
        Vec3 right = RightFlat();
        float vF = velocity.Dot(fwd);
        float vL = velocity.Dot(right);
        const bool grounded = GroundedWheels() > 0;
        if (driving && grounded) {
            if (throttle > 0.01f) {
                if (vF < -0.5f) { // braking out of reverse
                    vF += cfg.brakeDecel * throttle * dt;
                } else {
                    float taper = Clamp(1.0f - vF / cfg.maxSpeed, 0.0f, 1.0f);
                    vF += cfg.engineAccel * damage.PowerScale() *
                          (0.35f + 0.65f * taper) *
                          throttle * dt;
                }
            } else if (throttle < -0.01f) {
                if (vF > 0.5f) { // brake pedal
                    vF += cfg.brakeDecel * throttle * dt;
                } else {
                    float taper =
                        Clamp(1.0f + vF / cfg.maxReverse, 0.0f, 1.0f);
                    vF += cfg.engineAccel * 0.7f * damage.PowerScale() *
                          (0.35f + 0.65f * taper) *
                          throttle * dt;
                }
            }
            if (in.handbrake) {
                float dec = cfg.handbrakeDecel * dt;
                vF -= Clamp(vF, -dec, dec);
            }
        }
        if (grounded) {
            // Coast-down + aero taper; driverless cars park themselves.
            float drag = cfg.rollingDrag + (occupied ? 0.0f : 2.2f) +
                         cfg.dragK * std::fabs(vF) * std::fabs(vF) * 0.1f;
            float dec = drag * dt;
            if (std::fabs(throttle) < 0.01f || !driving)
                vF -= Clamp(vF, -dec, dec);
            // Lateral grip: the drift knob.
            float grip = (in.handbrake && driving) ? cfg.driftGripRate
                                                   : cfg.gripRate;
            vL *= std::exp(-grip * dt);
            // Slope pull: gravity along the chassis pitch.
            vF -= cfg.gravity * std::sin(DegToRad(pitchDeg)) * dt * 0.55f;
        }
        vF = Clamp(vF, -cfg.maxReverse - 4.0f, cfg.maxSpeed + 6.0f);
        velocity.x = fwd.x * vF + right.x * vL;
        velocity.y = fwd.y * vF + right.y * vL;
        engineRpm01 = driving
            ? Clamp(0.25f + std::fabs(throttle) * 0.45f +
                        std::fabs(vF) / cfg.maxSpeed * 0.45f, 0.0f, 1.0f)
            : 0.0f;

        // --- wall / prop collision: forward ray, slide on steep hits -
        if (world && speed > 0.5f) {
            Vec3 dir{velocity.x, velocity.y, 0};
            float hSpeed = dir.Length();
            dir = dir / hSpeed;
            float reach = cfg.length * 0.5f + hSpeed * dt + 0.05f;
            physics::Hit hit = world->Raycast(
                {position + Vec3{0, 0, 0.15f}, dir, reach},
                physics::Layer::World);
            if (hit.hit && hit.normal.z < 0.45f &&
                hit.dist < reach) {
                Vec3 n{hit.normal.x, hit.normal.y, 0};
                if (n.Length() > 0.1f) {
                    n = n.Normalized();
                    float into = -velocity.Dot(n);
                    if (into > 0.0f) {
                        if (into > 3.0f) {
                            lastImpactSpeed =
                                std::max(lastImpactSpeed, into);
                            ApplyDamage((into - 3.0f) * 2.2f);
                        }
                        velocity = velocity + n * into; // slide
                        velocity.x *= 0.82f;
                        velocity.y *= 0.82f;
                        // Stop just short of the surface.
                        float back = reach - hit.dist;
                        if (back > 0.0f)
                            position = position - dir * back;
                    }
                }
            }
        }

        // --- vertical: gravity, then suspension rays -----------------
        velocity.z -= cfg.gravity * dt;
        position = position + velocity * dt;

        float groundZ[4];
        int contacts = 0;
        float avgGround = 0.0f;
        for (int i = 0; i < 4; ++i) {
            Vec3 mount = WheelWorld(i) + Vec3{0, 0, 0.45f};
            float rayLen = 0.45f + cfg.wheelRadius + cfg.suspensionTravel;
            float gz = -1e6f;
            if (world) {
                physics::Hit hit = world->Raycast(
                    {mount, {0, 0, -1}, rayLen}, physics::Layer::World);
                if (hit.hit) gz = hit.point.z;
            } else if (mount.z - rayLen <= 0.0f) {
                gz = 0.0f;
            }
            groundZ[i] = gz;
            wheelGrounded[i] = gz > -1e5f;
            if (wheelGrounded[i]) {
                ++contacts;
                avgGround += gz;
                float rest = gz + cfg.rideHeight;
                wheelCompression[i] = Clamp(
                    0.35f + (rest - position.z) / cfg.suspensionTravel,
                    0.0f, 1.0f);
            } else {
                wheelCompression[i] =
                    std::max(0.0f, wheelCompression[i] - dt * 3.0f);
            }
        }
        if (contacts > 0) {
            avgGround /= (float)contacts;
            float targetZ = avgGround + cfg.rideHeight;
            // Spring toward ride height; hard clamp so a crest or a
            // landing never sinks the tub through the ground.
            // +gravity: spring holds ride height, not a sagged
            // equilibrium below it.
            float accel = (targetZ - position.z) * cfg.springK -
                          velocity.z * cfg.springDamping + cfg.gravity;
            velocity.z += accel * dt;
            float minZ = avgGround + cfg.rideHeight - 0.34f;
            if (position.z < minZ) {
                float impact = -velocity.z;
                position.z = minZ;
                if (velocity.z < 0.0f) velocity.z = 0.0f;
                if (impact > 7.0f) { // slammed landing
                    lastImpactSpeed = std::max(lastImpactSpeed, impact);
                    ApplyDamage((impact - 7.0f) * 1.6f);
                }
            }
            // Pitch/roll targets from wheel ground heights.
            auto gzOr = [&](int i) {
                return wheelGrounded[i] ? groundZ[i] : avgGround;
            };
            float front = (gzOr(0) + gzOr(1)) * 0.5f;
            float rear = (gzOr(2) + gzOr(3)) * 0.5f;
            float left = (gzOr(0) + gzOr(2)) * 0.5f;
            float rightG = (gzOr(1) + gzOr(3)) * 0.5f;
            float pitchTarget = RadToDeg(std::atan2(front - rear,
                                                    cfg.wheelBase));
            float rollTarget = RadToDeg(std::atan2(left - rightG,
                                                   cfg.track));
            if (!flipped) {
                pitchTarget = Clamp(pitchTarget, -48.0f, 48.0f);
                rollTarget = Clamp(rollTarget, -52.0f, 52.0f);
                float k = Clamp(dt * 7.0f, 0.0f, 1.0f);
                pitchDeg = Lerp(pitchDeg, pitchTarget, k);
                rollDeg = Lerp(rollDeg, rollTarget, k);
            }
        } else {
            // Airborne: gently self-level, keep some attitude.
            float k = Clamp(dt * 1.1f, 0.0f, 1.0f);
            if (!flipped) {
                pitchDeg = Lerp(pitchDeg, 0.0f, k);
                rollDeg = Lerp(rollDeg, 0.0f, k);
            }
        }

        // --- flip detection + auto recovery ---------------------------
        const bool upsideDown =
            std::fabs(rollDeg) > 68.0f || std::fabs(pitchDeg) > 72.0f;
        if (upsideDown && Speed() < 2.5f) {
            flipped = true;
            flipTimer += dt;
            if (flipTimer > 1.2f) {
                // Right it: level body, small hop, keep heading.
                rollDeg = 0.0f;
                pitchDeg = 0.0f;
                yawRateDeg = 0.0f;
                velocity.x *= 0.25f;
                velocity.y *= 0.25f;
                velocity.z = 2.4f;
                position.z += 0.55f;
                flipped = false;
                flipTimer = 0.0f;
            }
        } else if (!upsideDown) {
            flipped = false;
            flipTimer = 0.0f;
        }

        wheelSpinDeg += RadToDeg(vF / cfg.wheelRadius) * dt;
        while (wheelSpinDeg > 360.0f) wheelSpinDeg -= 360.0f;
        while (wheelSpinDeg < -360.0f) wheelSpinDeg += 360.0f;
    }
};

} // namespace ne::game
