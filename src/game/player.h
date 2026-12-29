// player.h - character controller: movement, stance, stamina, health.
// Server-authoritative friendly: pure function of (state, input, dt),
// same code runs for client prediction and server simulation.
#pragma once
#include <core/math.h>
#include <physics/physics.h>
#include <cstdint>
#include <cmath>

namespace ne::game {

enum class Stance : uint8_t { Stand, Crouch, Prone };
enum class MoveState : uint8_t { Idle, Walk, Sprint, TacticalSprint, Slide, Jump, Fall, Swim, Climb, Downed, Dead };

struct PlayerInput {
    float moveForward = 0, moveRight = 0; // -1..1
    float yawDeg = 0, pitchDeg = 0;
    bool jump = false, sprint = false, crouch = false, prone = false;
    bool slide = false, leanLeft = false, leanRight = false;
    bool fire = false, ads = false, reload = false, interact = false;
    uint32_t tick = 0;
    // Held weapon catalog id (app/map_app.h kWeaponCatalogCount).
    // Sent with input so the server can snapshot it and validate
    // fire rate against the right weapon. Client-reported: the
    // server clamps it to the catalog and caps edge rate anyway.
    uint16_t weaponId = 0;
};

struct PlayerConfig {
    float walkSpeed = 4.6f, sprintSpeed = 7.2f, tacSprintSpeed = 8.6f;
    float crouchSpeed = 2.4f, proneSpeed = 1.1f, adsSpeedScale = 0.55f;
    float accel = 60.0f, airAccel = 12.0f, friction = 10.0f;
    float jumpVel = 4.8f, gravity = 14.5f; // snappier than 9.81
    float standHeight = 1.78f, crouchHeight = 1.25f, proneHeight = 0.55f;
    float radius = 0.35f, eyeStand = 1.62f, eyeCrouch = 1.12f, eyeProne = 0.42f;
    float slideTime = 0.85f, slideBoost = 9.0f, slideCooldown = 1.2f;
    float staminaMax = 100.0f, tacSprintDrain = 22.0f, staminaRegen = 16.0f;
    float maxHealth = 100.0f, healthRegenDelay = 5.0f, healthRegenRate = 22.0f;
    float leanAngle = 18.0f, leanOffset = 0.32f;
};

struct PlayerState {
    Vec3 position;            // feet
    Vec3 velocity;
    float yawDeg = 0, pitchDeg = 0;
    Stance stance = Stance::Stand;
    MoveState move = MoveState::Idle;
    bool grounded = false;
    float height = 1.78f;     // current capsule height (lerps on stance)
    float stamina = 100.0f, health = 100.0f;
    float slideTimer = 0, slideCooldown = 0, sinceDamage = 99.0f;
    float lean = 0;           // -1..1 smoothed
    float speedScale = 1.0f;  // boost drink / heal channel (session-set)
    uint32_t entity = 0;
    bool alive = true, downed = false;

    Vec3 Eye(const PlayerConfig& c) const {
        float eye = stance == Stance::Stand ? c.eyeStand
                  : stance == Stance::Crouch ? c.eyeCrouch : c.eyeProne;
        return position + Vec3{0, 0, eye};
    }
    Vec3 Forward() const {
        float y = DegToRad(yawDeg), p = DegToRad(pitchDeg);
        return {std::cos(p) * std::cos(y), std::cos(p) * std::sin(y), std::sin(p)};
    }
    Vec3 ForwardFlat() const {
        float y = DegToRad(yawDeg);
        return {std::cos(y), std::sin(y), 0};
    }
    Vec3 RightFlat() const { Vec3 f = ForwardFlat(); return {f.y, -f.x, 0}; }
    physics::Capsule Capsule(const PlayerConfig& c) const {
        return {position + Vec3{0, 0, c.radius},
                position + Vec3{0, 0, height - c.radius}, c.radius};
    }
};

class PlayerController {
public:
    PlayerConfig cfg;
    PlayerState s;

    void Spawn(Vec3 pos, float yawDeg) {
        s = PlayerState{}; s.position = pos; s.yawDeg = yawDeg;
        s.health = cfg.maxHealth; s.stamina = cfg.staminaMax; s.height = cfg.standHeight;
    }

    void ApplyDamage(float amount) {
        if (!s.alive) return;
        s.health -= amount; s.sinceDamage = 0;
        if (s.health <= 0) { s.health = 0; s.downed = true; s.move = MoveState::Downed; }
    }
    void Revive(float health = 30.0f) { s.downed = false; s.health = health; }

    // One fixed step. world may be null (free movement, tests).
    void Step(const PlayerInput& in, float dt, const physics::World* world) {
        if (!s.alive) return;
        s.yawDeg = in.yawDeg;
        s.pitchDeg = Clamp(in.pitchDeg, -89.0f, 89.0f);
        s.sinceDamage += dt;
        if (!s.downed && s.sinceDamage > cfg.healthRegenDelay)
            s.health = std::min(cfg.maxHealth, s.health + cfg.healthRegenRate * dt);

        // --- stance -------------------------------------------------
        Stance want = in.prone ? Stance::Prone : in.crouch ? Stance::Crouch : Stance::Stand;
        if (s.downed) want = Stance::Prone;
        s.stance = want;
        float targetH = want == Stance::Stand ? cfg.standHeight
                      : want == Stance::Crouch ? cfg.crouchHeight : cfg.proneHeight;
        s.height = Lerp(s.height, targetH, Clamp(dt * 10.0f, 0.0f, 1.0f));

        // --- lean ---------------------------------------------------
        float leanWant = (in.leanRight ? 1.0f : 0.0f) - (in.leanLeft ? 1.0f : 0.0f);
        s.lean = Lerp(s.lean, leanWant, Clamp(dt * 12.0f, 0.0f, 1.0f));

        // --- desired horizontal velocity ----------------------------
        Vec3 wish = s.ForwardFlat() * in.moveForward + s.RightFlat() * in.moveRight;
        float wishLen = wish.Length();
        if (wishLen > 1.0f) wish = wish / wishLen;

        bool wantSprint = in.sprint && in.moveForward > 0.5f && want == Stance::Stand && !in.ads;
        bool tacSprint = wantSprint && s.stamina > 1.0f && in.moveForward > 0.9f;
        float speed = want == Stance::Prone ? cfg.proneSpeed
                    : want == Stance::Crouch ? cfg.crouchSpeed
                    : tacSprint ? cfg.tacSprintSpeed
                    : wantSprint ? cfg.sprintSpeed : cfg.walkSpeed;
        if (in.ads) speed *= cfg.adsSpeedScale;
        speed *= s.speedScale;
        if (s.downed) speed = cfg.proneSpeed * 0.6f;
        if (tacSprint) s.stamina = std::max(0.0f, s.stamina - cfg.tacSprintDrain * dt);
        else s.stamina = std::min(cfg.staminaMax, s.stamina + cfg.staminaRegen * dt);

        // --- slide --------------------------------------------------
        s.slideCooldown = std::max(0.0f, s.slideCooldown - dt);
        if (in.slide && s.grounded && s.slideCooldown <= 0 && wishLen > 0.1f &&
            s.velocity.Length() > cfg.walkSpeed) {
            s.slideTimer = cfg.slideTime; s.slideCooldown = cfg.slideCooldown;
            Vec3 dir = wish.Normalized();
            s.velocity.x = dir.x * cfg.slideBoost;
            s.velocity.y = dir.y * cfg.slideBoost;
            s.stance = Stance::Crouch;
        }
        bool sliding = s.slideTimer > 0;
        if (sliding) {
            s.slideTimer -= dt;
            float decay = 1.0f - Clamp(dt * 1.8f, 0.0f, 1.0f);
            s.velocity.x *= decay; s.velocity.y *= decay;
        } else {
            // Accelerate toward wish*speed (ground) / air-control.
            Vec3 target = wish * speed;
            float a = s.grounded ? cfg.accel : cfg.airAccel;
            Vec3 horiz{s.velocity.x, s.velocity.y, 0};
            Vec3 diff = target - horiz;
            float maxDelta = a * dt;
            if (diff.Length() > maxDelta) diff = diff.Normalized() * maxDelta;
            if (s.grounded && wishLen < 0.01f) { // friction stop
                float f = std::max(0.0f, 1.0f - cfg.friction * dt);
                s.velocity.x *= f; s.velocity.y *= f;
            } else {
                s.velocity.x += diff.x; s.velocity.y += diff.y;
            }
        }

        // --- vertical -----------------------------------------------
        if (s.grounded && in.jump && !s.downed) {
            s.velocity.z = cfg.jumpVel; s.grounded = false;
        }
        if (!s.grounded) s.velocity.z -= cfg.gravity * dt;
        else if (s.velocity.z < 0) s.velocity.z = -1.0f; // stick to ground

        // --- integrate + collide ------------------------------------
        if (world) {
            auto r = world->MoveCapsule(s.Capsule(cfg), s.velocity, dt);
            s.position = r.position; s.velocity = r.velocity;
            s.grounded = r.grounded || world->GroundHeight(s.position) >= s.position.z - 0.05f;
            if (s.grounded && s.velocity.z < 0) {
                float gh = world->GroundHeight(s.position);
                if (gh > -1e5f) s.position.z = std::max(s.position.z, gh);
            }
        } else {
            s.position = s.position + s.velocity * dt;
            if (s.position.z <= 0) { s.position.z = 0; s.grounded = true; s.velocity.z = 0; }
        }

        // --- move state (animation / sound / spread) ----------------
        float hSpeed = Vec3{s.velocity.x, s.velocity.y, 0}.Length();
        s.move = s.downed ? MoveState::Downed
               : sliding ? MoveState::Slide
               : !s.grounded ? (s.velocity.z > 0 ? MoveState::Jump : MoveState::Fall)
               : hSpeed < 0.3f ? MoveState::Idle
               : tacSprint ? MoveState::TacticalSprint
               : wantSprint && hSpeed > cfg.walkSpeed + 0.5f ? MoveState::Sprint
               : MoveState::Walk;
    }

    // Weapon spread / sway multiplier from movement.
    float MoveSpreadScale() const {
        switch (s.move) {
            case MoveState::Idle: return 1.0f;
            case MoveState::Walk: return 1.6f;
            case MoveState::Sprint: case MoveState::TacticalSprint: return 3.5f;
            case MoveState::Slide: return 2.5f;
            case MoveState::Jump: case MoveState::Fall: return 4.0f;
            default: return 1.2f;
        }
    }
};

} // namespace ne::game
