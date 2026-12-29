// spectate.h - spectate teammates after death + free-cam.
//
// When the local player dies but squadmates are still up, the match
// keeps running and the camera rides a teammate instead of jumping
// straight to the killcam/results (the session defers post-match
// until the squad is wiped or wins). This controller owns only the
// camera logic; the session feeds it the live teammate list each
// tick and reads Camera() for rendering:
//
//   Teammate  first-person (or third-person, view toggle) on the
//             selected teammate. Cycle next/prev walks the living
//             teammates in slot order; when the watched teammate
//             dies the camera auto-advances to the next one up.
//   FreeCam   detached fly camera (WASD + Space/Ctrl, mouse look,
//             Shift boost), seeded from the current camera so the
//             toggle never jumps. Toggling back re-attaches to the
//             last teammate watched (or the nearest one up).
//
// Downed teammates are spectatable (they are still in the match);
// dead ones are skipped. When no teammate is left the controller
// reports Exhausted() and the session ends spectate into the
// killcam/recap/results flow. Header-only like replay.h; positions
// are feet, metres, Z-up; yaw is CCW from +X, pitch + = up.
#pragma once
#include <core/math.h>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <string>
#include <vector>

namespace ne::game {

// One spectatable teammate, snapshot by the session each tick.
struct SpectateTarget {
    uint32_t id = 0;
    std::string name;
    int slot = -1;        // in-squad slot/colour, -1 unknown
    Vec3 position;        // feet
    float yawDeg = 0.0f;  // look yaw (bots: heading)
    float pitchDeg = 0.0f;
    float health = 100.0f;
    bool alive = true;
    bool downed = false;
    int weaponId = -1;
};

enum class SpectateMode : uint8_t { Off, Teammate, FreeCam };
enum class SpectateView : uint8_t { FirstPerson, ThirdPerson };

// Render camera pose produced by spectate (and reused by theater).
struct SpectateCamera {
    Vec3 eye;
    float yawDeg = 0.0f, pitchDeg = 0.0f;
    bool valid = false;
    uint32_t targetId = 0xFFFFFFFFu; // teammate watched, if any
};

// Per-frame spectate input, abstracted by the session from MapInput.
// cycle/toggle fields are edges; move/look are held/analog.
struct SpectateInput {
    bool cycleNext = false;
    bool cyclePrev = false;
    bool toggleFreeCam = false;
    bool toggleView = false; // first <-> third person (teammate mode)
    float moveForward = 0.0f, moveRight = 0.0f, moveUp = 0.0f;
    float lookDX = 0.0f, lookDY = 0.0f; // raw mouse counts
    float padLookX = 0.0f, padLookY = 0.0f; // -1..1, +Y = down
    bool fast = false; // Shift: free-cam boost
};

struct SpectateConfig {
    float eyeHeight = 1.62f;
    float thirdPersonDist = 4.2f;
    float thirdPersonHeight = 1.9f;
    float freeCamSpeed = 14.0f;      // m/s
    float freeCamBoost = 3.5f;       // Shift multiplier
    float mouseSensDeg = 0.11f;      // matches MapSession default
    float padSensDeg = 140.0f;       // deg/sec at full stick
};

class SpectateController {
public:
    SpectateConfig cfg;

    // Enter spectate on the first living teammate (slot order).
    // anchor* is the death camera, used to seed free-cam and as the
    // fallback pose before the first Tick. False when nobody is up
    // (caller goes straight to post-match instead).
    bool Begin(const std::vector<SpectateTarget>& targets, Vec3 anchorPos,
               float anchorYawDeg, float anchorPitchDeg) {
        Stop();
        freePos_ = anchorPos + Vec3{0, 0, cfg.eyeHeight};
        freeYawDeg_ = anchorYawDeg;
        freePitchDeg_ = Clamp(anchorPitchDeg, -85.0f, 85.0f);
        const SpectateTarget* first = FirstLiving(targets);
        if (!first) return false;
        mode_ = SpectateMode::Teammate;
        view_ = SpectateView::FirstPerson;
        targetId_ = first->id;
        orbitYawDeg_ = first->yawDeg;
        orbitPitchDeg_ = 12.0f;
        exhausted_ = false;
        UpdateCamera(targets);
        return true;
    }
    void Stop() {
        mode_ = SpectateMode::Off;
        targetId_ = 0xFFFFFFFFu;
        exhausted_ = false;
        camera_ = SpectateCamera{};
        freeVel_ = Vec3{};
    }
    bool Active() const { return mode_ != SpectateMode::Off; }
    SpectateMode Mode() const { return mode_; }
    SpectateView View() const { return view_; }
    bool FreeCam() const { return mode_ == SpectateMode::FreeCam; }
    uint32_t TargetId() const { return targetId_; }
    // No living teammate remains: the session should end spectate.
    // (Free-cam alone does not keep a wiped squad spectating.)
    bool Exhausted() const { return exhausted_; }
    const SpectateCamera& Camera() const { return camera_; }
    // The teammate currently watched, or nullptr in free-cam / when
    // they just died. HUD name/health comes from here.
    const SpectateTarget* Current(
        const std::vector<SpectateTarget>& targets) const {
        if (mode_ != SpectateMode::Teammate) return nullptr;
        for (const auto& t : targets)
            if (t.id == targetId_ && t.alive) return &t;
        return nullptr;
    }
    static int LivingCount(const std::vector<SpectateTarget>& targets) {
        int n = 0;
        for (const auto& t : targets)
            if (t.alive) ++n;
        return n;
    }

    // Advance one frame. Returns true when the watched teammate
    // changed this tick (cycle key or auto-advance after a death),
    // so the session can log / play a UI tick.
    bool Tick(float dt, const SpectateInput& in,
              const std::vector<SpectateTarget>& targets) {
        if (!Active()) return false;
        if (dt < 0.0f) dt = 0.0f;
        bool changed = false;

        // Squad gone: signal exhaustion whatever the mode. The
        // camera keeps its last pose until the session reacts.
        if (LivingCount(targets) == 0) {
            exhausted_ = true;
            return false;
        }
        exhausted_ = false;

        if (in.toggleView && mode_ == SpectateMode::Teammate)
            view_ = view_ == SpectateView::FirstPerson
                        ? SpectateView::ThirdPerson
                        : SpectateView::FirstPerson;

        if (in.toggleFreeCam) {
            if (mode_ == SpectateMode::Teammate) {
                // Seed from the current pose: no visual jump.
                freePos_ = camera_.eye;
                freeYawDeg_ = camera_.yawDeg;
                freePitchDeg_ = camera_.pitchDeg;
                freeVel_ = Vec3{};
                mode_ = SpectateMode::FreeCam;
            } else {
                mode_ = SpectateMode::Teammate;
                if (!Current(targets)) {
                    const SpectateTarget* nearEq =
                        NearestLiving(targets, freePos_);
                    if (nearEq) targetId_ = nearEq->id;
                }
                changed = true;
            }
        }

        if (mode_ == SpectateMode::Teammate) {
            if (in.cycleNext) changed |= Cycle(targets, +1);
            if (in.cyclePrev) changed |= Cycle(targets, -1);
            if (!Current(targets)) {
                // Watched teammate died (or left): auto-advance to
                // the next living one in slot order after them.
                changed |= Cycle(targets, +1);
                if (!Current(targets)) {
                    const SpectateTarget* first = FirstLiving(targets);
                    if (first) {
                        targetId_ = first->id;
                        changed = true;
                    }
                }
            }
            // Third-person orbit: mouse swings around the teammate.
            if (view_ == SpectateView::ThirdPerson) {
                orbitYawDeg_ -= in.lookDX * cfg.mouseSensDeg;
                orbitPitchDeg_ = Clamp(
                    orbitPitchDeg_ - in.lookDY * cfg.mouseSensDeg,
                    -55.0f, 70.0f);
                orbitYawDeg_ -= in.padLookX * cfg.padSensDeg * dt;
                orbitPitchDeg_ = Clamp(
                    orbitPitchDeg_ - in.padLookY * cfg.padSensDeg * dt,
                    -55.0f, 70.0f);
            }
        } else { // FreeCam fly
            freeYawDeg_ -= in.lookDX * cfg.mouseSensDeg;
            freePitchDeg_ = Clamp(
                freePitchDeg_ - in.lookDY * cfg.mouseSensDeg, -88.0f,
                88.0f);
            freeYawDeg_ -= in.padLookX * cfg.padSensDeg * dt;
            freePitchDeg_ = Clamp(
                freePitchDeg_ - in.padLookY * cfg.padSensDeg * dt,
                -88.0f, 88.0f);
            float yaw = DegToRad(freeYawDeg_);
            float pitch = DegToRad(freePitchDeg_);
            Vec3 fwd{std::cos(pitch) * std::cos(yaw),
                     std::cos(pitch) * std::sin(yaw), std::sin(pitch)};
            Vec3 right{std::sin(yaw), -std::cos(yaw), 0};
            Vec3 wish = fwd * Clamp(in.moveForward, -1.0f, 1.0f) +
                        right * Clamp(in.moveRight, -1.0f, 1.0f) +
                        Vec3{0, 0, Clamp(in.moveUp, -1.0f, 1.0f)};
            float speed = cfg.freeCamSpeed * (in.fast ? cfg.freeCamBoost : 1.0f);
            Vec3 targetVel = wish * speed;
            // Exponential approach: smooth start/stop, no drift.
            float blend = dt > 0.0f ? 1.0f - std::exp(-8.0f * dt) : 0.0f;
            freeVel_ = freeVel_ + (targetVel - freeVel_) * blend;
            freePos_ = freePos_ + freeVel_ * dt;
            if (freePos_.z < 0.3f) freePos_.z = 0.3f; // stay above ground plane
            // Cycling in free-cam re-attaches to that teammate.
            if (in.cycleNext || in.cyclePrev) {
                mode_ = SpectateMode::Teammate;
                changed |= Cycle(targets, in.cycleNext ? +1 : -1);
                if (!Current(targets)) {
                    const SpectateTarget* first = FirstLiving(targets);
                    if (first) targetId_ = first->id;
                }
                changed = true;
            }
        }
        UpdateCamera(targets);
        return changed;
    }

    // Directly watch a teammate (HUD click / tests). False when
    // that id is not a living teammate.
    bool Watch(uint32_t id, const std::vector<SpectateTarget>& targets) {
        for (const auto& t : targets) {
            if (t.id == id && t.alive) {
                mode_ = SpectateMode::Teammate;
                targetId_ = id;
                exhausted_ = false;
                UpdateCamera(targets);
                return true;
            }
        }
        return false;
    }

private:
    // Living teammates in slot order (unknown slots last, id tiebreak).
    static std::vector<const SpectateTarget*> LivingSorted(
        const std::vector<SpectateTarget>& targets) {
        std::vector<const SpectateTarget*> out;
        for (const auto& t : targets)
            if (t.alive) out.push_back(&t);
        std::stable_sort(out.begin(), out.end(),
                         [](const SpectateTarget* a,
                            const SpectateTarget* b) {
                             int sa = a->slot < 0 ? 99 : a->slot;
                             int sb = b->slot < 0 ? 99 : b->slot;
                             if (sa != sb) return sa < sb;
                             return a->id < b->id;
                         });
        return out;
    }
    static const SpectateTarget* FirstLiving(
        const std::vector<SpectateTarget>& targets) {
        auto living = LivingSorted(targets);
        return living.empty() ? nullptr : living.front();
    }
    static const SpectateTarget* NearestLiving(
        const std::vector<SpectateTarget>& targets, Vec3 from) {
        const SpectateTarget* best = nullptr;
        float bestD = 1e18f;
        for (const auto& t : targets) {
            if (!t.alive) continue;
            float d = (t.position - from).Dot(t.position - from);
            if (d < bestD) { bestD = d; best = &t; }
        }
        return best;
    }
    // Move selection dir steps through the living list, wrapping.
    // When the current target is dead/absent, selection starts from
    // their slot position so auto-advance goes to the next one up.
    bool Cycle(const std::vector<SpectateTarget>& targets, int dir) {
        auto living = LivingSorted(targets);
        if (living.empty()) return false;
        int idx = -1;
        for (int i = 0; i < int(living.size()); ++i)
            if (living[size_t(i)]->id == targetId_) idx = i;
        if (idx < 0) {
            // Current target gone: pick the first living teammate
            // whose slot is after the dead one's (dir > 0), else
            // the last one before it. Unknown slot: just wrap.
            int deadSlot = -1;
            for (const auto& t : targets)
                if (t.id == targetId_) deadSlot = t.slot;
            if (deadSlot >= 0) {
                if (dir > 0) {
                    for (int i = 0; i < int(living.size()); ++i)
                        if (living[size_t(i)]->slot > deadSlot) {
                            idx = i - 1; // step lands on i
                            break;
                        }
                    if (idx < 0) idx = int(living.size()) - 1;
                } else {
                    idx = 0;
                    for (int i = 0; i < int(living.size()); ++i)
                        if (living[size_t(i)]->slot < deadSlot) idx = i + 1;
                    if (idx >= int(living.size())) idx = 0;
                }
            } else {
                idx = dir > 0 ? -1 : 0;
            }
        }
        int n = int(living.size());
        int next = ((idx + dir) % n + n) % n;
        uint32_t nextId = living[size_t(next)]->id;
        bool changed = nextId != targetId_;
        targetId_ = nextId;
        if (changed) { // fresh orbit behind the new teammate
            orbitYawDeg_ = living[size_t(next)]->yawDeg;
            orbitPitchDeg_ = 12.0f;
        }
        return changed;
    }
    void UpdateCamera(const std::vector<SpectateTarget>& targets) {
        camera_ = SpectateCamera{};
        if (mode_ == SpectateMode::FreeCam) {
            camera_.eye = freePos_;
            camera_.yawDeg = freeYawDeg_;
            camera_.pitchDeg = freePitchDeg_;
            camera_.valid = true;
            return;
        }
        const SpectateTarget* t = Current(targets);
        if (!t) return;
        camera_.targetId = t->id;
        camera_.valid = true;
        if (view_ == SpectateView::FirstPerson) {
            float eyeH = t->downed ? 0.55f : cfg.eyeHeight;
            camera_.eye = t->position + Vec3{0, 0, eyeH};
            camera_.yawDeg = t->yawDeg;
            camera_.pitchDeg = t->downed ? 0.0f : t->pitchDeg;
        } else {
            // Orbit behind/above; look at the teammate's chest.
            float yaw = DegToRad(orbitYawDeg_);
            float pitch = DegToRad(orbitPitchDeg_);
            Vec3 chest = t->position + Vec3{0, 0, 1.25f};
            Vec3 back{std::cos(pitch) * std::cos(yaw),
                      std::cos(pitch) * std::sin(yaw), std::sin(pitch)};
            camera_.eye = chest - back * cfg.thirdPersonDist +
                          Vec3{0, 0, cfg.thirdPersonHeight - 1.25f};
            if (camera_.eye.z < t->position.z + 0.4f)
                camera_.eye.z = t->position.z + 0.4f;
            Vec3 to = chest - camera_.eye;
            camera_.yawDeg = RadToDeg(std::atan2(to.y, to.x));
            float flat = std::sqrt(to.x * to.x + to.y * to.y);
            camera_.pitchDeg = RadToDeg(std::atan2(to.z, std::max(flat, 0.01f)));
        }
    }

    SpectateMode mode_ = SpectateMode::Off;
    SpectateView view_ = SpectateView::FirstPerson;
    uint32_t targetId_ = 0xFFFFFFFFu;
    bool exhausted_ = false;
    SpectateCamera camera_;
    Vec3 freePos_{};
    Vec3 freeVel_{};
    float freeYawDeg_ = 0.0f, freePitchDeg_ = 0.0f;
    float orbitYawDeg_ = 0.0f, orbitPitchDeg_ = 12.0f;
};

inline const char* SpectateModeName(SpectateMode m) {
    switch (m) {
        case SpectateMode::Teammate: return "TEAMMATE";
        case SpectateMode::FreeCam: return "FREE CAM";
        default: return "OFF";
    }
}

} // namespace ne::game
