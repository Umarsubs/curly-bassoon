// squad.h - party of 4 (SquadParty; gamemode.h Squad is the
// BR placement record): members, downed/revive channel, ping/mark
// system, formation follow math, squad HUD rows, screen/minimap
// projection for markers.
//
// Authority model: this is the shared state machine, not the health
// owner. MapSession (solo/host) and NetServer (LAN) own the actual
// player/bot health and call SyncMember() every tick; transitions
// (downed / revived / died) come back as SquadEvents. A revive
// channel started here completes here (progress, interruption by
// movement / distance / state change), and the authority applies
// the result to the real character. LAN clients run the same object
// as a mirror: snapshot state syncs in, HUD rows / pings read out.
//
// Slots are 0..3 and stable for the match (slot colour + number is
// how PUBG players call targets: "2 pinged enemy"). One active ping
// per member; placing a new one replaces the old.
#pragma once
#include <core/math.h>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace ne::game {

inline constexpr int kSquadSize = 4;

enum class MemberKind : uint8_t { Local, Bot, Lan };
enum class MemberState : uint8_t { Alive, Downed, Dead };

struct SquadConfig {
    float reviveTimeSec = 8.0f;   // channel time, hold interact
    float reviveRange = 2.4f;     // metres, reviver to downed
    float reviveHealth = 30.0f;   // health on getting up
    float bleedoutSec = 60.0f;    // downed -> dead without revive
    float pingLifeSec = 12.0f;    // marker lifetime
    float pingRateLimitSec = 0.4f;
};

// Slot colours (HUD chip, minimap dot, ping marker, nameplate):
// 1 yellow, 2 cyan, 3 pink, 4 green - distinct at a glance and
// none of them is the enemy red / zone blue.
inline Color SquadSlotColor(int slot) {
    switch (slot & 3) {
        case 0: return {1.00f, 0.85f, 0.20f, 1.0f};
        case 1: return {0.25f, 0.85f, 1.00f, 1.0f};
        case 2: return {1.00f, 0.45f, 0.85f, 1.0f};
        default: return {0.45f, 1.00f, 0.45f, 1.0f};
    }
}

struct SquadMember {
    uint32_t id = 0; // gamemode id (solo) / net player id (LAN)
    std::string name;
    MemberKind kind = MemberKind::Bot;
    int slot = -1; // 0..3
    MemberState state = MemberState::Alive;
    bool connected = true;
    Vec3 position;
    float health = 100.0f, maxHealth = 100.0f, armor = 0.0f;
    float bleedoutRemaining = 0.0f; // valid while Downed
    bool speaking = false;          // voice chat (PTT / relayed)
    float voiceLevel = 0.0f;        // 0..1 meter for the HUD row

    bool Alive() const { return state == MemberState::Alive; }
    bool Downed() const { return state == MemberState::Downed; }
    bool Dead() const { return state == MemberState::Dead; }
    float Health01() const {
        return maxHealth > 0.0f ? Clamp(health / maxHealth, 0.0f, 1.0f)
                                : 0.0f;
    }
};

// --- pings ---------------------------------------------------------------
enum class PingKind : uint8_t { Go, Enemy, Loot, Vehicle, Danger, Help };

inline const char* PingKindLabel(PingKind kind) {
    switch (kind) {
        case PingKind::Go: return "GO";
        case PingKind::Enemy: return "ENEMY";
        case PingKind::Loot: return "LOOT";
        case PingKind::Vehicle: return "VEHICLE";
        case PingKind::Danger: return "DANGER";
        case PingKind::Help: return "HELP";
    }
    return "GO";
}
inline Color PingKindColor(PingKind kind, int slot) {
    // Enemy/danger read red regardless of owner; the rest wear the
    // owner's slot colour so "who pinged" is obvious.
    if (kind == PingKind::Enemy || kind == PingKind::Danger)
        return {1.0f, 0.25f, 0.20f, 1.0f};
    if (kind == PingKind::Help) return {1.0f, 1.0f, 1.0f, 1.0f};
    return SquadSlotColor(slot);
}

struct SquadPing {
    uint32_t ownerId = 0;
    int slot = -1;
    PingKind kind = PingKind::Go;
    Vec3 position;
    float age = 0.0f;
    float life = 12.0f;
    bool cleared = false; // wire form: owner removed their ping
    float Remaining01() const {
        return life > 0.0f ? Clamp(1.0f - age / life, 0.0f, 1.0f) : 0.0f;
    }
};

struct SquadEvent {
    enum class Type : uint8_t {
        MemberJoined, MemberLeft, MemberDowned, MemberRevived,
        MemberDied, BleedoutExpired, ReviveStarted,
        ReviveInterrupted, ReviveCompleted, PingPlaced, PingCleared,
    };
    Type type = Type::MemberJoined;
    uint32_t memberId = 0; // subject
    uint32_t otherId = 0;  // reviver, when relevant
    SquadPing ping;        // PingPlaced / PingCleared
};

// One HUD row (left-side squad panel), precomputed for the draw code.
struct SquadHudRow {
    int slot = -1;
    uint32_t id = 0;
    std::string name;
    MemberKind kind = MemberKind::Bot;
    MemberState state = MemberState::Alive;
    bool isLocal = false;
    bool connected = true;
    float health01 = 1.0f, armor01 = 0.0f;
    float bleedout01 = 0.0f; // Downed: fraction of bleedout left
    float distance = 0.0f;   // metres from local player
    bool speaking = false;
    float voiceLevel = 0.0f;
    Color color{1, 1, 1, 1};
};

enum class ReviveResult : uint8_t {
    Idle, Channeling, Completed, Interrupted
};

class SquadParty {
public:
    SquadConfig cfg;

    void Reset() {
        members_.clear();
        pings_.clear();
        events_.clear();
        revive_ = ReviveChannel{};
        time_ = 0.0f;
        lastPingAt_.clear();
    }

    // Add a member at the lowest free slot. Returns the slot, the
    // existing slot if the id is already in, or -1 when full.
    // `wantSlot` >= 0 requests that slot (LAN roster sync).
    int AddMember(uint32_t id, const std::string& name, MemberKind kind,
                  int wantSlot = -1) {
        if (SquadMember* existing = Member(id)) {
            existing->name = name;
            existing->kind = kind;
            existing->connected = true;
            return existing->slot;
        }
        if (int(members_.size()) >= kSquadSize) return -1;
        int slot = -1;
        if (wantSlot >= 0 && wantSlot < kSquadSize &&
            !MemberBySlot(wantSlot))
            slot = wantSlot;
        else
            for (int s = 0; s < kSquadSize; ++s)
                if (!MemberBySlot(s)) { slot = s; break; }
        if (slot < 0) return -1;
        SquadMember m;
        m.id = id;
        m.name = name.empty() ? "PLAYER" : name;
        m.kind = kind;
        m.slot = slot;
        members_.push_back(std::move(m));
        std::sort(members_.begin(), members_.end(),
                  [](const SquadMember& a, const SquadMember& b) {
                      return a.slot < b.slot;
                  });
        PushEvent({SquadEvent::Type::MemberJoined, id, 0, {}});
        return slot;
    }

    // Solo fill: bot squadmates take the empty seats (party of 4).
    // `bots` is (id, name) pairs; returns how many were added.
    int FillWithBots(
        const std::vector<std::pair<uint32_t, std::string>>& bots) {
        int added = 0;
        for (const auto& bot : bots) {
            if (int(members_.size()) >= kSquadSize) break;
            if (AddMember(bot.first, bot.second, MemberKind::Bot) >= 0)
                ++added;
        }
        return added;
    }

    bool RemoveMember(uint32_t id) {
        auto it = std::find_if(members_.begin(), members_.end(),
                               [&](const SquadMember& m) {
                                   return m.id == id;
                               });
        if (it == members_.end()) return false;
        ClearPing(id);
        if (revive_.active &&
            (revive_.reviverId == id || revive_.targetId == id))
            InterruptRevive();
        members_.erase(it);
        PushEvent({SquadEvent::Type::MemberLeft, id, 0, {}});
        return true;
    }

    const std::vector<SquadMember>& Members() const { return members_; }
    int Size() const { return int(members_.size()); }
    bool IsFull() const { return Size() >= kSquadSize; }
    bool IsMember(uint32_t id) const { return Member(id) != nullptr; }
    SquadMember* Member(uint32_t id) {
        for (auto& m : members_)
            if (m.id == id) return &m;
        return nullptr;
    }
    const SquadMember* Member(uint32_t id) const {
        for (const auto& m : members_)
            if (m.id == id) return &m;
        return nullptr;
    }
    SquadMember* MemberBySlot(int slot) {
        for (auto& m : members_)
            if (m.slot == slot) return &m;
        return nullptr;
    }
    const SquadMember* MemberBySlot(int slot) const {
        for (const auto& m : members_)
            if (m.slot == slot) return &m;
        return nullptr;
    }
    // Leader = lowest occupied slot (slot 0 in a full party).
    const SquadMember* Leader() const {
        return members_.empty() ? nullptr : &members_.front();
    }
    int AliveCount() const {
        int n = 0;
        for (const auto& m : members_)
            if (m.Alive() && m.connected) ++n;
        return n;
    }
    int DownedCount() const {
        int n = 0;
        for (const auto& m : members_)
            if (m.Downed()) ++n;
        return n;
    }
    // Wiped = nobody left who can still fight or be revived.
    bool Wiped() const {
        for (const auto& m : members_)
            if (!m.Dead()) return false;
        return !members_.empty();
    }
    // True when `id` going down should down (not kill) them: at
    // least one other member is up and could revive.
    bool HasLivingTeammate(uint32_t id) const {
        for (const auto& m : members_)
            if (m.id != id && m.Alive() && m.connected) return true;
        return false;
    }

    // Authority -> mirror sync. Detects state transitions and
    // queues events; entering Downed (re)arms the bleedout timer
    // unless the caller passes its own remaining time (>= 0).
    void SyncMember(uint32_t id, Vec3 position, float health,
                    float maxHealth, float armor, MemberState state,
                    bool connected = true,
                    float bleedoutRemaining = -1.0f) {
        SquadMember* m = Member(id);
        if (!m) return;
        const MemberState before = m->state;
        m->position = position;
        m->health = health;
        m->maxHealth = maxHealth > 0.0f ? maxHealth : 100.0f;
        m->armor = armor;
        m->connected = connected;
        m->state = state;
        if (state == MemberState::Downed) {
            m->bleedoutRemaining =
                bleedoutRemaining >= 0.0f ? bleedoutRemaining
                : before == MemberState::Downed
                    ? m->bleedoutRemaining
                    : cfg.bleedoutSec;
        } else {
            m->bleedoutRemaining = 0.0f;
        }
        if (before != state) {
            if (state == MemberState::Downed)
                PushEvent({SquadEvent::Type::MemberDowned, id, 0, {}});
            else if (state == MemberState::Alive &&
                     before == MemberState::Downed)
                PushEvent({SquadEvent::Type::MemberRevived, id, 0, {}});
            else if (state == MemberState::Dead)
                PushEvent({SquadEvent::Type::MemberDied, id, 0, {}});
            if (revive_.active &&
                (revive_.targetId == id || revive_.reviverId == id) &&
                !(m->Downed() && revive_.targetId == id))
                InterruptRevive();
        }
    }

    void SetSpeaking(uint32_t id, bool speaking, float level01) {
        if (SquadMember* m = Member(id)) {
            m->speaking = speaking;
            m->voiceLevel = Clamp(level01, 0.0f, 1.0f);
        }
    }

    // --- revive channel ---------------------------------------------
    bool CanRevive(uint32_t reviverId, uint32_t targetId) const {
        const SquadMember* r = Member(reviverId);
        const SquadMember* t = Member(targetId);
        if (!r || !t || reviverId == targetId) return false;
        if (!r->Alive() || !r->connected || !t->Downed()) return false;
        return (r->position - t->position).Length() <= cfg.reviveRange;
    }
    // Nearest downed teammate `fromId` could revive (prompt + AI).
    const SquadMember* NearestDownedTeammate(uint32_t fromId,
                                             float maxDist) const {
        const SquadMember* from = Member(fromId);
        if (!from) return nullptr;
        const SquadMember* best = nullptr;
        float bestDist = maxDist;
        for (const auto& m : members_) {
            if (m.id == fromId || !m.Downed()) continue;
            float d = (m.position - from->position).Length();
            if (d < bestDist) { bestDist = d; best = &m; }
        }
        return best;
    }
    bool StartRevive(uint32_t reviverId, uint32_t targetId) {
        if (revive_.active && revive_.reviverId == reviverId &&
            revive_.targetId == targetId)
            return true; // already channeling this revive
        if (!CanRevive(reviverId, targetId)) return false;
        revive_ = ReviveChannel{true, reviverId, targetId, 0.0f};
        PushEvent({SquadEvent::Type::ReviveStarted, targetId,
                   reviverId, {}});
        return true;
    }
    void CancelRevive(uint32_t reviverId) {
        if (revive_.active && revive_.reviverId == reviverId)
            InterruptRevive();
    }
    bool ReviveActive() const { return revive_.active; }
    uint32_t ReviveReviverId() const {
        return revive_.active ? revive_.reviverId : 0;
    }
    uint32_t ReviveTargetId() const {
        return revive_.active ? revive_.targetId : 0;
    }
    float ReviveProgress01() const {
        return revive_.active && cfg.reviveTimeSec > 0.0f
                   ? Clamp(revive_.progress / cfg.reviveTimeSec, 0.0f,
                           1.0f)
                   : 0.0f;
    }
    // Advance the channel. `reviverSpeed` is the reviver's current
    // horizontal speed: moving cancels (PUBG). On Completed the
    // target is flipped to Alive/reviveHealth here; the authority
    // applies the same to the real character and syncs back.
    ReviveResult UpdateRevive(float dt, float reviverSpeed = 0.0f) {
        if (!revive_.active) return ReviveResult::Idle;
        const SquadMember* r = Member(revive_.reviverId);
        const SquadMember* t = Member(revive_.targetId);
        const bool valid = r && t && r->Alive() && r->connected &&
                           t->Downed() && reviverSpeed <= 1.0f &&
                           (r->position - t->position).Length() <=
                               cfg.reviveRange + 0.6f; // hysteresis
        if (!valid) {
            InterruptRevive();
            return ReviveResult::Interrupted;
        }
        revive_.progress += dt;
        if (revive_.progress >= cfg.reviveTimeSec) {
            const uint32_t targetId = revive_.targetId;
            const uint32_t reviverId = revive_.reviverId;
            revive_ = ReviveChannel{};
            if (SquadMember* m = Member(targetId)) {
                m->state = MemberState::Alive;
                m->health = cfg.reviveHealth;
                m->bleedoutRemaining = 0.0f;
            }
            PushEvent({SquadEvent::Type::ReviveCompleted, targetId,
                       reviverId, {}});
            PushEvent({SquadEvent::Type::MemberRevived, targetId,
                       reviverId, {}});
            return ReviveResult::Completed;
        }
        return ReviveResult::Channeling;
    }

    // --- pings --------------------------------------------------------
    // Place/replace the owner's ping. Rate-limited per owner unless
    // `force` (relayed LAN pings were already limited by the server).
    bool PlacePing(uint32_t ownerId, PingKind kind, Vec3 position,
                   bool force = false) {
        const SquadMember* owner = Member(ownerId);
        if (!owner) return false;
        if (!force) {
            for (const auto& last : lastPingAt_)
                if (last.first == ownerId &&
                    time_ - last.second < cfg.pingRateLimitSec)
                    return false;
        }
        bool noted = false;
        for (auto& last : lastPingAt_)
            if (last.first == ownerId) {
                last.second = time_;
                noted = true;
            }
        if (!noted) lastPingAt_.push_back({ownerId, time_});
        SquadPing ping;
        ping.ownerId = ownerId;
        ping.slot = owner->slot;
        ping.kind = kind;
        ping.position = position;
        ping.life = cfg.pingLifeSec;
        pings_.erase(std::remove_if(pings_.begin(), pings_.end(),
                                    [&](const SquadPing& p) {
                                        return p.ownerId == ownerId;
                                    }),
                     pings_.end());
        pings_.push_back(ping);
        PushEvent({SquadEvent::Type::PingPlaced, ownerId, 0, ping});
        return true;
    }
    bool ClearPing(uint32_t ownerId) {
        auto it = std::find_if(pings_.begin(), pings_.end(),
                               [&](const SquadPing& p) {
                                   return p.ownerId == ownerId;
                               });
        if (it == pings_.end()) return false;
        SquadPing gone = *it;
        gone.cleared = true;
        pings_.erase(it);
        PushEvent({SquadEvent::Type::PingCleared, ownerId, 0, gone});
        return true;
    }
    const std::vector<SquadPing>& Pings() const { return pings_; }
    const SquadPing* PingFor(uint32_t ownerId) const {
        for (const auto& p : pings_)
            if (p.ownerId == ownerId) return &p;
        return nullptr;
    }

    // Tick timers: ping expiry + bleedout countdown. Bleedout
    // expiry is reported (event + returned ids) but the member is
    // NOT flipped to Dead here - the authority kills the character
    // and syncs Dead back, so LAN mirrors never invent deaths.
    std::vector<uint32_t> Update(float dt) {
        time_ += dt;
        for (auto& p : pings_) p.age += dt;
        pings_.erase(std::remove_if(pings_.begin(), pings_.end(),
                                    [](const SquadPing& p) {
                                        return p.age >= p.life;
                                    }),
                     pings_.end());
        std::vector<uint32_t> expired;
        for (auto& m : members_) {
            if (!m.Downed()) continue;
            m.bleedoutRemaining -= dt;
            if (m.bleedoutRemaining <= 0.0f) {
                m.bleedoutRemaining = 0.0f;
                expired.push_back(m.id);
                PushEvent({SquadEvent::Type::BleedoutExpired, m.id, 0,
                           {}});
            }
        }
        return expired;
    }
    float Time() const { return time_; }

    std::vector<SquadEvent> DrainEvents() {
        std::vector<SquadEvent> out;
        out.swap(events_);
        return out;
    }

    // HUD rows in slot order, distances from the local member.
    std::vector<SquadHudRow> HudRows(uint32_t localId) const {
        const SquadMember* local = Member(localId);
        std::vector<SquadHudRow> rows;
        for (const auto& m : members_) {
            SquadHudRow row;
            row.slot = m.slot;
            row.id = m.id;
            row.name = m.name;
            row.kind = m.kind;
            row.state = m.state;
            row.isLocal = m.id == localId;
            row.connected = m.connected;
            row.health01 = m.Health01();
            row.armor01 = Clamp(m.armor / 100.0f, 0.0f, 1.0f);
            row.bleedout01 =
                m.Downed() && cfg.bleedoutSec > 0.0f
                    ? Clamp(m.bleedoutRemaining / cfg.bleedoutSec, 0.0f,
                            1.0f)
                    : 0.0f;
            row.distance = local && !row.isLocal
                               ? (m.position - local->position).Length()
                               : 0.0f;
            row.speaking = m.speaking;
            row.voiceLevel = m.voiceLevel;
            row.color = SquadSlotColor(m.slot);
            rows.push_back(std::move(row));
        }
        return rows;
    }

private:
    struct ReviveChannel {
        bool active = false;
        uint32_t reviverId = 0, targetId = 0;
        float progress = 0.0f;
    };
    void PushEvent(SquadEvent ev) {
        if (events_.size() >= 128) events_.erase(events_.begin());
        events_.push_back(std::move(ev));
    }
    void InterruptRevive() {
        if (!revive_.active) return;
        PushEvent({SquadEvent::Type::ReviveInterrupted,
                   revive_.targetId, revive_.reviverId, {}});
        revive_ = ReviveChannel{};
    }

    std::vector<SquadMember> members_; // slot order
    std::vector<SquadPing> pings_;     // <= 1 per member
    std::vector<SquadEvent> events_;
    std::vector<std::pair<uint32_t, float>> lastPingAt_;
    ReviveChannel revive_;
    float time_ = 0.0f;
};

// --- formation / follow AI (bot squadmates) ------------------------------
enum class Formation : uint8_t { Wedge, Line, Column, Diamond };

inline const char* FormationName(Formation f) {
    switch (f) {
        case Formation::Wedge: return "wedge";
        case Formation::Line: return "line";
        case Formation::Column: return "column";
        case Formation::Diamond: return "diamond";
    }
    return "wedge";
}
inline Formation ParseFormation(const std::string& s) {
    if (s == "line") return Formation::Line;
    if (s == "column") return Formation::Column;
    if (s == "diamond") return Formation::Diamond;
    return Formation::Wedge;
}

// Offset in leader space: +x forward, +y left, metres at spacing 1
// scaled by `spacing`. Slot 0 is the leader (the player).
inline Vec3 FormationOffset(int slot, Formation formation,
                            float spacing) {
    Vec3 o{};
    switch (formation) {
        case Formation::Wedge:
            o = slot == 1 ? Vec3{-1.0f, 0.85f, 0}
              : slot == 2 ? Vec3{-1.0f, -0.85f, 0}
              : slot == 3 ? Vec3{-2.0f, 0.0f, 0}
                          : Vec3{};
            break;
        case Formation::Line: // abreast, leader centre-left
            o = slot == 1 ? Vec3{0.0f, 1.4f, 0}
              : slot == 2 ? Vec3{0.0f, -1.4f, 0}
              : slot == 3 ? Vec3{0.0f, 2.8f, 0}
                          : Vec3{};
            break;
        case Formation::Column: // single file behind the leader
            o = slot >= 1 && slot <= 3
                    ? Vec3{-1.3f * float(slot), 0.0f, 0}
                    : Vec3{};
            break;
        case Formation::Diamond:
            o = slot == 1 ? Vec3{-1.2f, 1.2f, 0}
              : slot == 2 ? Vec3{-1.2f, -1.2f, 0}
              : slot == 3 ? Vec3{-2.4f, 0.0f, 0}
                          : Vec3{};
            break;
    }
    return o * spacing;
}

inline Vec3 FormationTarget(Vec3 leaderPos, float leaderYawDeg, int slot,
                            Formation formation, float spacing) {
    const float yaw = DegToRad(leaderYawDeg);
    const Vec3 fwd{std::cos(yaw), std::sin(yaw), 0};
    const Vec3 left{-fwd.y, fwd.x, 0};
    const Vec3 o = FormationOffset(slot, formation, spacing);
    Vec3 target = leaderPos + fwd * o.x + left * o.y;
    target.z = leaderPos.z;
    return target;
}

struct FollowConfig {
    Formation formation = Formation::Wedge;
    float spacing = 4.5f;        // formation scale, metres
    float arriveRadius = 1.4f;   // inside: hold position
    float sprintDistance = 14.0f; // farther than this: sprint
    float catchUpDistance = 30.0f; // farther: full catch-up speed
    float teleportDistance = 75.0f; // farther: caller may teleport
    float walkSpeed = 3.2f;
    float runSpeed = 5.6f;
    float sprintSpeed = 7.4f;
    float catchUpSpeed = 9.5f;
};

struct FollowCommand {
    Vec3 target;          // formation point (world)
    Vec3 moveDir;         // normalised horizontal, zero when holding
    float speed = 0.0f;   // desired speed toward target
    float desiredYawDeg = 0.0f;
    float distanceToSlot = 0.0f;
    float distanceToLeader = 0.0f;
    bool holdPosition = false;
    bool sprinting = false;
    bool teleportSuggested = false; // hopelessly behind (vehicle/drop)
};

// Pure follow steering: where a bot squadmate should go this tick.
// Speed ramps with distance to its slot (arrive slowdown near the
// point so bots settle instead of orbiting), and matches a moving
// leader so the formation travels instead of rubber-banding.
inline FollowCommand ComputeFollow(Vec3 memberPos, Vec3 leaderPos,
                                   float leaderYawDeg, Vec3 leaderVel,
                                   int slot, const FollowConfig& cfg) {
    FollowCommand cmd;
    cmd.target = FormationTarget(leaderPos, leaderYawDeg, slot,
                                 cfg.formation, cfg.spacing);
    Vec3 toSlot = cmd.target - memberPos;
    toSlot.z = 0.0f;
    Vec3 toLeader = leaderPos - memberPos;
    toLeader.z = 0.0f;
    cmd.distanceToSlot = toSlot.Length();
    cmd.distanceToLeader = toLeader.Length();
    cmd.teleportSuggested =
        cmd.distanceToLeader > cfg.teleportDistance;
    const float leaderSpeed =
        Vec3{leaderVel.x, leaderVel.y, 0}.Length();
    if (cmd.distanceToSlot <= cfg.arriveRadius &&
        leaderSpeed < 1.0f) {
        cmd.holdPosition = true;
        cmd.speed = 0.0f;
        cmd.desiredYawDeg = leaderYawDeg; // watch leader's arc
        return cmd;
    }
    cmd.moveDir = cmd.distanceToSlot > 0.01f
                      ? toSlot / cmd.distanceToSlot
                      : Vec3{};
    float speed = cfg.walkSpeed;
    if (cmd.distanceToSlot > cfg.catchUpDistance)
        speed = cfg.catchUpSpeed;
    else if (cmd.distanceToSlot > cfg.sprintDistance)
        speed = cfg.sprintSpeed;
    else if (cmd.distanceToSlot > 5.0f)
        speed = cfg.runSpeed;
    // Keep up with a sprinting/driving leader even inside the band.
    speed = std::max(speed, std::min(leaderSpeed * 1.15f,
                                     cfg.catchUpSpeed));
    // Arrive: ease off inside 3 m unless the leader is moving.
    if (cmd.distanceToSlot < 3.0f && leaderSpeed < 1.0f)
        speed = std::min(speed, std::max(0.8f,
                                         cmd.distanceToSlot * 1.2f));
    cmd.speed = speed;
    cmd.sprinting = speed > cfg.runSpeed + 0.1f;
    cmd.desiredYawDeg = cmd.moveDir.Length() > 0.01f
                            ? RadToDeg(std::atan2(cmd.moveDir.y,
                                                  cmd.moveDir.x))
                            : leaderYawDeg;
    return cmd;
}

// Push apart from nearby squadmates so formation bots don't stack
// in doorways. Returns a steering offset to add to moveDir.
inline Vec3 SeparationOffset(Vec3 pos, const std::vector<Vec3>& others,
                             float radius = 1.6f) {
    Vec3 push{};
    for (const Vec3& other : others) {
        Vec3 away = pos - other;
        away.z = 0.0f;
        const float d = away.Length();
        if (d > 0.01f && d < radius)
            push = push + away / d * (1.0f - d / radius);
    }
    return push;
}

// --- marker projection (HUD) ---------------------------------------------
struct ScreenMarker {
    float x = 0, y = 0;      // pixels, clamped to the viewport margin
    float distance = 0;      // metres from eye
    bool behind = false;     // behind the camera (clamped to edge)
    bool onScreen = false;   // inside the viewport unclamped
};

// Project a world point for a HUD marker. Z-up, yaw CCW from +X,
// pitch up positive (player convention). Off-screen/behind points
// clamp to the viewport edge so pings/downed teammates always show
// a direction cue.
inline ScreenMarker ProjectWorldToScreen(Vec3 world, Vec3 eye,
                                         float yawDeg, float pitchDeg,
                                         float fovYDeg, float aspect,
                                         float viewportW,
                                         float viewportH,
                                         float margin = 42.0f) {
    ScreenMarker out;
    const Vec3 to = world - eye;
    out.distance = to.Length();
    const float yaw = DegToRad(yawDeg), pitch = DegToRad(pitchDeg);
    const Vec3 fwd{std::cos(pitch) * std::cos(yaw),
                   std::cos(pitch) * std::sin(yaw), std::sin(pitch)};
    const Vec3 right{std::sin(yaw), -std::cos(yaw), 0};
    const Vec3 up = right.Cross(fwd).Normalized();
    const float camX = to.Dot(right);
    const float camY = to.Dot(up);
    const float camZ = to.Dot(fwd); // forward depth
    out.behind = camZ <= 0.1f;
    const float tanY = std::tan(DegToRad(fovYDeg) * 0.5f);
    const float tanX = tanY * (aspect > 0.01f ? aspect : 1.0f);
    float ndcX = 0.0f, ndcY = 0.0f;
    if (!out.behind) {
        ndcX = (camX / camZ) / tanX;
        ndcY = (camY / camZ) / tanY;
    } else {
        // Behind: point at the edge on the side the target is on.
        ndcX = camX >= 0.0f ? 1.2f : -1.2f;
        ndcY = -0.85f;
    }
    out.onScreen = !out.behind && std::fabs(ndcX) <= 1.0f &&
                   std::fabs(ndcY) <= 1.0f;
    const float px = (ndcX * 0.5f + 0.5f) * viewportW;
    const float py = (0.5f - ndcY * 0.5f) * viewportH;
    out.x = Clamp(px, margin, std::max(margin, viewportW - margin));
    out.y = Clamp(py, margin, std::max(margin, viewportH - margin));
    return out;
}

// World -> minimap pixels. Map +X right, +Y up on the minimap
// (matches the existing HUD minimap). `clamped` = outside the map
// rect, drawn on the edge.
struct MinimapPoint {
    float x = 0, y = 0;
    bool clamped = false;
};
inline MinimapPoint WorldToMinimap(Vec3 world, Vec3 boundsMins,
                                   Vec3 boundsMaxs, float mapX,
                                   float mapY, float mapSize) {
    const float fx = (world.x - boundsMins.x) /
                     std::max(1.0f, boundsMaxs.x - boundsMins.x);
    const float fy = (world.y - boundsMins.y) /
                     std::max(1.0f, boundsMaxs.y - boundsMins.y);
    MinimapPoint out;
    out.clamped = fx < 0.0f || fx > 1.0f || fy < 0.0f || fy > 1.0f;
    out.x = mapX + Clamp(fx, 0.0f, 1.0f) * mapSize;
    out.y = mapY + (1.0f - Clamp(fy, 0.0f, 1.0f)) * mapSize;
    return out;
}

} // namespace ne::game
