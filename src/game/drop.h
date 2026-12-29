// drop.h - match-start parachute drop: plane ride over the map,
// freefall, canopy deploy, steering, landing. Header-only like
// player.h / vehicle.h. Z-up, metres.
//
// Flow: Begin() lays a straight plane path across the play area
// (through/near the zone centre, random heading + lateral offset).
// The player rides the plane (position = plane) until they jump
// (F) or the path ends (forced jump). Freefall: gravity to a
// terminal velocity, W dives (faster + more forward glide), S
// flares; steering follows the look yaw. The canopy auto-deploys
// at deployAltitude above the ground (F deploys early); under
// canopy descent is slow, W surges forward/down, S flares.
// Landing snaps to the ground and reports the touchdown speed so
// the session can apply fall damage for a no-chute impact (the
// auto-deploy makes that rare by design).
#pragma once
#include <core/math.h>
#include <physics/physics.h>
#include <algorithm>
#include <cmath>

namespace ne::game {

enum class DropPhase : uint8_t {
    None,     // no drop this match (disabled / small map)
    Plane,    // riding the plane, F to jump
    Freefall, // falling, F to deploy early
    Chute,    // canopy open
    Landed,   // touchdown done, normal play
};

struct DropConfig {
    float planeSpeed = 58.0f;      // m/s along the path
    float altitude = 0.0f;         // 0 = auto from play radius
    float deployAltitude = 78.0f;  // auto-deploy height above ground
    float freefallTerminal = 54.0f;
    float diveTerminal = 69.0f;    // W held
    float flareTerminal = 37.0f;   // S held
    float chuteDescent = 5.6f;
    float chuteSurgeDescent = 8.6f;  // W under canopy
    float chuteFlareDescent = 3.6f;  // S under canopy
    float gravity = 16.5f;
};

struct DropInput {
    float moveForward = 0.0f; // W/S: dive/flare, surge/flare
    float moveRight = 0.0f;   // A/D: strafe/turn under canopy
    float lookYawDeg = 0.0f;  // steering heading (mouse)
    bool jumpPressed = false;   // F edge: jump from plane
    bool deployPressed = false; // F/Space edge: deploy early
    Vec3 wind{}; // weather wind m/s: canopy drifts with it most
};

// Events from one Step, for sound/HUD/zone phase wiring.
struct DropEvents {
    bool jumped = false;       // left the plane (manual or forced)
    bool forcedJump = false;
    bool deployed = false;     // canopy opened (manual or auto)
    bool autoDeployed = false;
    bool landed = false;
    float landingSpeed = 0.0f; // downward m/s at touchdown
};

class ParachuteDrop {
public:
    DropConfig cfg;
    DropPhase phase = DropPhase::None;
    Vec3 position;       // player feet (plane pos while riding)
    Vec3 velocity;
    float yawDeg = 0.0f; // body heading (steers toward look yaw)
    float swayDeg = 0.0f; // canopy pendulum roll, visual
    // Plane path (world): start -> end at altitude, constant speed.
    Vec3 planeStart, planeEnd, planePos;
    float planeYawDeg = 0.0f;
    float planeProgress01 = 0.0f;
    float altitudeAboveGround = 0.0f;
    float timeInPhase = 0.0f;

    bool Active() const {
        return phase == DropPhase::Plane ||
               phase == DropPhase::Freefall ||
               phase == DropPhase::Chute;
    }
    bool InPlane() const { return phase == DropPhase::Plane; }

    // Lay the path across the play area. center/radius describe the
    // zone (terrain) or map bounds; groundZ is a reference ground
    // height near the centre; headingDeg/offset01 come from the
    // caller's RNG so the session stays deterministic per seed.
    void Begin(Vec3 center, float radius, float groundZ,
               float headingDeg, float offset01) {
        radius = std::max(radius, 30.0f);
        float alt = cfg.altitude > 10.0f
                        ? cfg.altitude
                        : Clamp(radius * 0.62f, 70.0f, 240.0f);
        float y = DegToRad(headingDeg);
        Vec3 dir{std::cos(y), std::sin(y), 0};
        Vec3 side{-dir.y, dir.x, 0};
        float offset = (Clamp(offset01, 0.0f, 1.0f) - 0.5f) * radius * 0.9f;
        Vec3 mid = center + side * offset;
        float halfLen = radius * 1.25f + 40.0f;
        planeStart = mid - dir * halfLen;
        planeEnd = mid + dir * halfLen;
        planeStart.z = planeEnd.z = groundZ + alt;
        planePos = planeStart;
        planeYawDeg = headingDeg;
        planeProgress01 = 0.0f;
        position = planePos;
        velocity = dir * cfg.planeSpeed;
        yawDeg = headingDeg;
        swayDeg = 0.0f;
        phase = DropPhase::Plane;
        timeInPhase = 0.0f;
        altitudeAboveGround = alt;
    }

    void Cancel() { phase = DropPhase::None; }

    // Bail out of a flyable aircraft (game/aircraft.h) mid-flight:
    // inherit its velocity, step clear sideways, then freefall -
    // or straight under canopy when already low, so a low heli
    // exit is a chute ride, not a death sentence. groundZ is the
    // surface below the exit point.
    void BeginBailout(Vec3 exitPos, Vec3 exitVelocity,
                      float headingDeg, float groundZ) {
        planeStart = planeEnd = planePos = exitPos;
        planeYawDeg = headingDeg;
        planeProgress01 = 1.0f; // no cargo plane to draw
        position = exitPos;
        velocity = exitVelocity * 0.92f;
        if (velocity.z > 1.0f) velocity.z = 1.0f;
        yawDeg = headingDeg;
        swayDeg = 0.0f;
        altitudeAboveGround = std::max(0.0f, exitPos.z - groundZ);
        timeInPhase = 0.0f;
        if (altitudeAboveGround <= 26.0f) {
            phase = DropPhase::Chute;
            velocity.z = std::max(velocity.z, -cfg.chuteDescent);
        } else {
            phase = DropPhase::Freefall;
        }
    }

    DropEvents Step(const DropInput& in, float dt,
                    const physics::World* world) {
        DropEvents ev;
        if (!Active() || dt <= 0.0f) return ev;
        timeInPhase += dt;
        Vec3 pathDir = (planeEnd - planeStart);
        float pathLen = Vec3{pathDir.x, pathDir.y, 0}.Length();
        pathDir = pathLen > 0.01f ? pathDir / pathLen : Vec3{1, 0, 0};

        // The plane keeps flying after the jump (drawn receding).
        if (phase == DropPhase::Plane || planeProgress01 < 1.0f) {
            planePos = planePos + pathDir * (cfg.planeSpeed * dt);
            float flown = (planePos - planeStart).Dot(pathDir);
            planeProgress01 =
                pathLen > 0.01f ? Clamp(flown / pathLen, 0.0f, 1.0f) : 1.0f;
        }

        if (phase == DropPhase::Plane) {
            position = planePos;
            velocity = pathDir * cfg.planeSpeed;
            yawDeg = planeYawDeg;
            altitudeAboveGround =
                position.z - GroundBelow(world, position);
            if (in.jumpPressed || planeProgress01 >= 1.0f) {
                ev.jumped = true;
                ev.forcedJump = !in.jumpPressed;
                phase = DropPhase::Freefall;
                timeInPhase = 0.0f;
                // Exit velocity: plane speed, slight downward push.
                velocity = pathDir * (cfg.planeSpeed * 0.82f);
                velocity.z = -2.0f;
                yawDeg = in.lookYawDeg;
            }
            return ev;
        }

        const float ground = GroundBelow(world, position);
        altitudeAboveGround = position.z - ground;

        if (phase == DropPhase::Freefall &&
            (in.deployPressed ||
             altitudeAboveGround <= cfg.deployAltitude)) {
            ev.deployed = true;
            ev.autoDeployed = !in.deployPressed;
            phase = DropPhase::Chute;
            timeInPhase = 0.0f;
        }

        // Steering: body yaw chases look yaw (slower under canopy).
        float dyaw = in.lookYawDeg - yawDeg;
        while (dyaw > 180.0f) dyaw -= 360.0f;
        while (dyaw < -180.0f) dyaw += 360.0f;
        float turnRate = phase == DropPhase::Chute ? 55.0f : 130.0f;
        yawDeg += Clamp(dyaw, -turnRate * dt, turnRate * dt);
        // A/D adds a direct turn under canopy (riser steering).
        if (phase == DropPhase::Chute)
            yawDeg -= Clamp(in.moveRight, -1.0f, 1.0f) * 38.0f * dt;
        while (yawDeg > 180.0f) yawDeg -= 360.0f;
        while (yawDeg < -180.0f) yawDeg += 360.0f;
        swayDeg = Lerp(swayDeg,
                       Clamp(-dyaw * 0.35f, -16.0f, 16.0f) +
                           std::sin(timeInPhase * 1.7f) * 3.0f,
                       Clamp(dt * 2.5f, 0.0f, 1.0f));

        float y = DegToRad(yawDeg);
        Vec3 fwd{std::cos(y), std::sin(y), 0};
        Vec3 right{fwd.y, -fwd.x, 0};
        const float mf = Clamp(in.moveForward, -1.0f, 1.0f);
        const float mr = Clamp(in.moveRight, -1.0f, 1.0f);

        float wantDescent, wantForward, accel;
        if (phase == DropPhase::Freefall) {
            wantDescent = mf > 0.1f ? cfg.diveTerminal
                        : mf < -0.1f ? cfg.flareTerminal
                                     : cfg.freefallTerminal;
            wantForward = mf > 0.1f ? 30.0f : mf < -0.1f ? 5.0f : 15.0f;
            accel = 14.0f;
        } else { // Chute
            wantDescent = mf > 0.1f ? cfg.chuteSurgeDescent
                        : mf < -0.1f ? cfg.chuteFlareDescent
                                     : cfg.chuteDescent;
            wantForward = mf > 0.1f ? 11.5f : mf < -0.1f ? 3.0f : 7.0f;
            accel = 7.0f;
        }
        // Horizontal velocity chases the wish velocity (glide).
        // Weather wind carries the canopy (85% of wind speed) and
        // nudges freefall (35%): storm drops land downwind unless
        // the player steers into it, PUBG-style.
        const float windCarry =
            phase == DropPhase::Chute ? 0.85f : 0.35f;
        Vec3 wish = fwd * wantForward +
                    (phase == DropPhase::Freefall ? right * (mr * 9.0f)
                                                  : Vec3{}) +
                    Vec3{in.wind.x, in.wind.y, 0} * windCarry;
        Vec3 horiz{velocity.x, velocity.y, 0};
        Vec3 diff = wish - horiz;
        float maxDelta = accel * dt;
        if (diff.Length() > maxDelta)
            diff = diff.Normalized() * maxDelta;
        velocity.x += diff.x;
        velocity.y += diff.y;
        // Vertical: gravity toward terminal / canopy descent. The
        // canopy opening shock is a fast but not instant decel.
        float vzTarget = -wantDescent;
        float vzRate = phase == DropPhase::Chute ? 44.0f : cfg.gravity;
        if (velocity.z > vzTarget)
            velocity.z = std::max(vzTarget, velocity.z - vzRate * dt);
        else
            velocity.z = std::min(vzTarget, velocity.z + vzRate * dt);

        position = position + velocity * dt;

        // Landing: feet reach the ground below.
        const float groundNow = GroundBelow(world, position);
        altitudeAboveGround = position.z - groundNow;
        if (position.z <= groundNow + 0.05f) {
            ev.landed = true;
            ev.landingSpeed = -velocity.z;
            position.z = groundNow + 0.05f;
            velocity = {};
            phase = DropPhase::Landed;
            timeInPhase = 0.0f;
            altitudeAboveGround = 0.0f;
        }
        return ev;
    }

private:
    static float GroundBelow(const physics::World* world, Vec3 p) {
        if (!world) return 0.0f;
        float g = world->GroundHeight(p, 0.5f, 4000.0f);
        return g > -1e5f ? g : 0.0f;
    }
};

} // namespace ne::game
