// net.h - authoritative client/server: UDP-style unreliable+reliable
// channels (transport-agnostic), delta snapshots, client prediction
// with reconciliation, entity interpolation, lag compensation.
// Tick model: server 60Hz sim, snapshots 20-60Hz, input per tick.
#pragma once
#include <core/math.h>
#include <game/player.h>
#include <cstdint>
#include <cstring>
#include <vector>
#include <deque>
#include <algorithm>

namespace ne::net {

// --- Wire primitives ------------------------------------------------------
struct BitWriter {
    std::vector<uint8_t> data;
    uint32_t bitPos = 0;
    void Bits(uint32_t value, int bits) {
        for (int i = 0; i < bits; ++i) {
            size_t byte = bitPos / 8;
            if (byte >= data.size()) data.push_back(0);
            if ((value >> i) & 1u) data[byte] |= uint8_t(1u << (bitPos % 8));
            bitPos++;
        }
    }
    void Bool(bool b) { Bits(b ? 1 : 0, 1); }
    void U32(uint32_t v) { Bits(v, 32); }
    void F32(float f) { uint32_t u; std::memcpy(&u, &f, 4); Bits(u, 32); }
    // Quantized float in [lo,hi] with N bits (positions, angles).
    void Quant(float v, float lo, float hi, int bits) {
        float t = Clamp((v - lo) / (hi - lo), 0.0f, 1.0f);
        Bits(uint32_t(t * float((1u << bits) - 1) + 0.5f), bits);
    }
    void Vec3Q(Vec3 v, float range, int bitsPerAxis) {
        Quant(v.x, -range, range, bitsPerAxis);
        Quant(v.y, -range, range, bitsPerAxis);
        Quant(v.z, -range, range, bitsPerAxis);
    }
};
struct BitReader {
    const uint8_t* data; size_t size; uint32_t bitPos = 0; bool ok = true;
    uint32_t Bits(int bits) {
        uint32_t v = 0;
        for (int i = 0; i < bits; ++i) {
            size_t byte = bitPos / 8;
            if (byte >= size) { ok = false; return v; }
            if (data[byte] & (1u << (bitPos % 8))) v |= 1u << i;
            bitPos++;
        }
        return v;
    }
    bool Bool() { return Bits(1) != 0; }
    uint32_t U32() { return Bits(32); }
    float F32() { uint32_t u = Bits(32); float f; std::memcpy(&f, &u, 4); return f; }
    float Quant(float lo, float hi, int bits) {
        return lo + (hi - lo) * float(Bits(bits)) / float((1u << bits) - 1);
    }
    Vec3 Vec3Q(float range, int bitsPerAxis) {
        return {Quant(-range, range, bitsPerAxis),
                Quant(-range, range, bitsPerAxis),
                Quant(-range, range, bitsPerAxis)};
    }
};

enum class Msg : uint8_t {
    Connect, ConnectAccept, Disconnect, Input, Snapshot, Event,
    Chat, Ping, Pong,
    SquadPing, // squad mark, relayed to squadmates only
    Voice,     // squad voice frame, relayed to squadmates only
    ReliableAck,
    MapChange,    // v4: server -> client, load this map/seed
    MapChangeAck, // v4: client -> server, map generation loaded
    ModList,      // v5: server -> client, host mod list + checksums
    ModeState,    // v6: server -> client, co-op/horde snapshot text
    ModeAction,   // v6: client -> server, shop buy / ready / etc.
    BotHit        // v7: client -> server, joiner round hit a bot
};
struct PacketHeader {
    uint32_t sequence = 0;      // sender packet sequence
    uint32_t ack = 0;           // last received sequence
    uint32_t ackBits = 0;       // bitfield of previous 32
    Msg type = Msg::Ping;
};

// --- Entity snapshot ------------------------------------------------------
// v7: snapshots carry bot bodies next to players. `kind` says
// which; bot wire ids live in [kBotEntityIdBase, 4095] and player
// ids in [1, kBotEntityIdBase) so the two never collide in the
// 12-bit wire id (the server maps host bot keys to wire ids).
enum class EntityKind : uint8_t { Player = 0, Bot = 1 };
inline constexpr uint32_t kBotEntityIdBase = 2048;
// EntityState.flags bits (bots; players send 0).
inline constexpr uint8_t kEntityFlagElite = 1;     // elite/brute tier
inline constexpr uint8_t kEntityFlagSquadmate = 2; // friendly bot
inline constexpr uint8_t kEntityFlagCampaign = 4;  // campaign/horde hostile
struct EntityState {
    uint32_t id = 0;
    Vec3 position, velocity;
    float yawDeg = 0, pitchDeg = 0;
    uint8_t stance = 0, moveState = 0; // moveState 9 = Downed
    float health = 100.0f;
    // Health-bar denominator: 100 for players, kind/wave-scaled
    // for bots (a late-wave brute is thousands of HP).
    float maxHealth = 100.0f;
    bool alive = true;
    uint16_t weaponId = 0;
    EntityKind kind = EntityKind::Player;
    // Bot sub-kind: game::HordeEnemyKind for horde bots, else 0.
    uint8_t subKind = 0;
    uint8_t flags = 0; // kEntityFlag* bits
    // Squad assignment (party of 4): squadId groups players,
    // squadSlot 0..3 is the stable in-squad number/colour.
    // squadSlot 7 = no squad (should not happen for players).
    uint8_t squadId = 0;
    uint8_t squadSlot = 7;
    bool IsBot() const { return kind == EntityKind::Bot; }
    float HealthFrac01() const {
        return maxHealth > 0.0f
                   ? Clamp(health / maxHealth, 0.0f, 1.0f)
                   : 0.0f;
    }
    bool Downed() const {
        return alive && moveState == uint8_t(game::MoveState::Downed);
    }
    bool operator==(const EntityState& o) const {
        return id == o.id && position.x == o.position.x && position.y == o.position.y &&
               position.z == o.position.z && yawDeg == o.yawDeg &&
               pitchDeg == o.pitchDeg && health == o.health &&
               maxHealth == o.maxHealth && kind == o.kind &&
               subKind == o.subKind && flags == o.flags &&
               alive == o.alive && weaponId == o.weaponId && stance == o.stance &&
               moveState == o.moveState && squadId == o.squadId &&
               squadSlot == o.squadSlot;
    }
};
struct Snapshot {
    uint32_t tick = 0;
    uint32_t lastInputTick = 0; // per-client: ack for reconciliation
    std::vector<EntityState> entities;
};

// Delta encode vs baseline (previous acked snapshot); full if baseline null.
inline void WriteSnapshot(BitWriter& w, const Snapshot& snap, const Snapshot* baseline) {
    w.U32(snap.tick); w.U32(snap.lastInputTick);
    w.Bool(baseline != nullptr);
    if (baseline) w.U32(baseline->tick);
    w.Bits(uint32_t(snap.entities.size()), 10);
    for (const auto& e : snap.entities) {
        const EntityState* base = nullptr;
        if (baseline) for (const auto& b : baseline->entities)
            if (b.id == e.id) { base = &b; break; }
        w.Bits(e.id, 12);
        bool changed = !base || !(*base == e);
        w.Bool(changed);
        if (!changed) continue;
        w.Vec3Q(e.position, 4096.0f, 18);          // ~3cm precision
        w.Quant(e.yawDeg, -180.0f, 180.0f, 12);
        w.Quant(e.pitchDeg, -90.0f, 90.0f, 10);
        w.Bits(e.stance, 2); w.Bits(e.moveState, 4);
        // v7: health/maxHealth widened for bot HP pools (brute
        // ~800 base, wave-scaled into the thousands), ~1 HP steps.
        w.Quant(e.health, 0.0f, 8192.0f, 13);
        w.Quant(e.maxHealth, 0.0f, 8192.0f, 13);
        w.Bool(e.alive); w.Bits(e.weaponId, 10);
        w.Bits(e.squadId, 6); w.Bits(e.squadSlot, 3);
        w.Bits(uint32_t(e.kind), 2); w.Bits(e.subKind, 3);
        w.Bits(e.flags, 3);
    }
}
inline bool ReadSnapshot(BitReader& r, Snapshot& snap, const Snapshot* baseline) {
    snap.tick = r.U32(); snap.lastInputTick = r.U32();
    bool hasBase = r.Bool();
    if (hasBase) { uint32_t bt = r.U32(); if (!baseline || baseline->tick != bt) return false; }
    uint32_t count = r.Bits(10);
    snap.entities.clear(); snap.entities.reserve(count);
    for (uint32_t i = 0; i < count; ++i) {
        EntityState e; e.id = r.Bits(12);
        bool changed = r.Bool();
        const EntityState* base = nullptr;
        if (baseline) for (const auto& b : baseline->entities)
            if (b.id == e.id) { base = &b; break; }
        if (!changed) { if (!base) return false; snap.entities.push_back(*base); continue; }
        e.position = r.Vec3Q(4096.0f, 18);
        e.yawDeg = r.Quant(-180.0f, 180.0f, 12);
        e.pitchDeg = r.Quant(-90.0f, 90.0f, 10);
        e.stance = uint8_t(r.Bits(2)); e.moveState = uint8_t(r.Bits(4));
        e.health = r.Quant(0.0f, 8192.0f, 13);
        e.maxHealth = r.Quant(0.0f, 8192.0f, 13);
        e.alive = r.Bool(); e.weaponId = uint16_t(r.Bits(10));
        e.squadId = uint8_t(r.Bits(6));
        e.squadSlot = uint8_t(r.Bits(3));
        uint32_t kind = r.Bits(2);
        e.kind = kind == uint32_t(EntityKind::Bot)
                     ? EntityKind::Bot
                     : EntityKind::Player;
        e.subKind = uint8_t(r.Bits(3));
        e.flags = uint8_t(r.Bits(3));
        snap.entities.push_back(e);
    }
    return r.ok;
}

// --- Input command ---------------------------------------------------------
inline void WriteInput(BitWriter& w, const game::PlayerInput& in) {
    w.U32(in.tick);
    w.Quant(in.moveForward, -1, 1, 8); w.Quant(in.moveRight, -1, 1, 8);
    w.Quant(in.yawDeg, -180, 180, 16); w.Quant(in.pitchDeg, -90, 90, 14);
    uint32_t buttons = (in.jump ? 1 : 0) | (in.sprint ? 2 : 0) | (in.crouch ? 4 : 0) |
                       (in.prone ? 8 : 0) | (in.slide ? 16 : 0) | (in.fire ? 32 : 0) |
                       (in.ads ? 64 : 0) | (in.reload ? 128 : 0) | (in.interact ? 256 : 0) |
                       (in.leanLeft ? 512 : 0) | (in.leanRight ? 1024 : 0);
    w.Bits(buttons, 11);
    w.Bits(in.weaponId, 6); // catalog id (base + mod guns), v5
}
inline game::PlayerInput ReadInput(BitReader& r) {
    game::PlayerInput in;
    in.tick = r.U32();
    in.moveForward = r.Quant(-1, 1, 8); in.moveRight = r.Quant(-1, 1, 8);
    in.yawDeg = r.Quant(-180, 180, 16); in.pitchDeg = r.Quant(-90, 90, 14);
    uint32_t b = r.Bits(11);
    in.jump = b & 1; in.sprint = b & 2; in.crouch = b & 4; in.prone = b & 8;
    in.slide = b & 16; in.fire = b & 32; in.ads = b & 64; in.reload = b & 128;
    in.interact = b & 256; in.leanLeft = b & 512; in.leanRight = b & 1024;
    in.weaponId = uint16_t(r.Bits(6));
    return in;
}

// --- Client prediction + reconciliation ------------------------------------
// Client simulates locally with the same PlayerController; on snapshot,
// rewind to authoritative state and replay unacked inputs.
struct PredictedClient {
    game::PlayerController controller;
    std::deque<game::PlayerInput> pending;
    void ApplyInput(const game::PlayerInput& in, float dt, const physics::World* world) {
        pending.push_back(in);
        controller.Step(in, dt, world);
    }
    // Returns correction distance (for smoothing/debug).
    float Reconcile(const EntityState& auth, uint32_t ackedTick,
                    float dt, const physics::World* world) {
        while (!pending.empty() && pending.front().tick <= ackedTick) pending.pop_front();
        Vec3 before = controller.s.position;
        controller.s.position = auth.position;
        controller.s.velocity = auth.velocity;
        controller.s.health = auth.health;
        for (const auto& in : pending) controller.Step(in, dt, world);
        return (controller.s.position - before).Length();
    }
};

// --- Interpolation (remote entities render in the past) --------------------
struct Interpolator {
    std::deque<Snapshot> buffer;
    float renderDelaySec = 0.1f; // 100ms
    void Push(Snapshot snap) {
        buffer.push_back(std::move(snap));
        while (buffer.size() > 32) buffer.pop_front();
    }
    // Sample entity at serverTimeSec (tick / tickRate). False if absent.
    bool Sample(uint32_t id, float serverTimeSec, float tickRate, EntityState& out) const {
        float targetTick = (serverTimeSec - renderDelaySec) * tickRate;
        const Snapshot* a = nullptr; const Snapshot* b = nullptr;
        for (size_t i = 0; i + 1 < buffer.size(); ++i) {
            if (buffer[i].tick <= targetTick && buffer[i + 1].tick >= targetTick) {
                a = &buffer[i]; b = &buffer[i + 1]; break;
            }
        }
        if (!a) { if (buffer.empty()) return false; a = b = &buffer.back(); }
        const EntityState *ea = nullptr, *eb = nullptr;
        for (auto& e : a->entities) if (e.id == id) ea = &e;
        for (auto& e : b->entities) if (e.id == id) eb = &e;
        if (!ea && !eb) return false;
        if (!ea) { out = *eb; return true; }
        // Gone from the newer snapshot = despawned / death window
        // over / out of relevance: stop sampling it instead of
        // freezing the last alive body forever. (Death itself is
        // replicated as alive=false for a few seconds first.)
        if (!eb) return false;
        if (a == b) { out = *ea; return true; }
        float span = float(b->tick - a->tick);
        float t = span > 0 ? Clamp((targetTick - float(a->tick)) / span, 0.0f, 1.0f) : 1.0f;
        out = *eb; // alive/downed/kind/health ceiling: newest wins
        out.position = ea->position + (eb->position - ea->position) * t;
        // Shortest-arc yaw: a bot turning through +/-180 must not
        // spin the long way round between snapshots.
        float yawDelta = eb->yawDeg - ea->yawDeg;
        while (yawDelta > 180.0f) yawDelta -= 360.0f;
        while (yawDelta < -180.0f) yawDelta += 360.0f;
        out.yawDeg = ea->yawDeg + yawDelta * t;
        while (out.yawDeg > 180.0f) out.yawDeg -= 360.0f;
        while (out.yawDeg < -180.0f) out.yawDeg += 360.0f;
        out.pitchDeg = Lerp(ea->pitchDeg, eb->pitchDeg, t);
        if (ea->alive && eb->alive)
            out.health = Lerp(ea->health, eb->health, t);
        return true;
    }
};

// --- Lag compensation --------------------------------------------------------
// Server keeps a ring of past entity states; hitscan rewinds targets to
// the shooter's view time (clamped to maxRewindMs).
struct LagCompensator {
    struct Frame { uint32_t tick; std::vector<EntityState> entities; };
    std::deque<Frame> history;
    float tickRate = 60.0f, maxRewindMs = 250.0f;
    void Record(uint32_t tick, const std::vector<EntityState>& entities) {
        history.push_back({tick, entities});
        size_t keep = size_t(tickRate * (maxRewindMs / 1000.0f)) + 2;
        while (history.size() > keep) history.pop_front();
    }
    // Entity state as the shooter saw it (their tick - interp delay).
    bool Rewind(uint32_t id, uint32_t shooterTick, float interpDelayMs,
                EntityState& out) const {
        float rewindTicks = Clamp(interpDelayMs, 0.0f, maxRewindMs) / 1000.0f * tickRate;
        uint32_t target = shooterTick > uint32_t(rewindTicks)
                              ? shooterTick - uint32_t(rewindTicks) : 0;
        const Frame* best = nullptr;
        for (const auto& f : history)
            if (f.tick <= target && (!best || f.tick > best->tick)) best = &f;
        if (!best) return false;
        for (const auto& e : best->entities) if (e.id == id) { out = e; return true; }
        return false;
    }
};

// --- Connection stats / reliable channel -------------------------------------
struct Connection {
    uint32_t sequence = 0, remoteSequence = 0, ackBits = 0;
    float rttMs = 0, jitterMs = 0, lossPercent = 0;
    double lastPacketTime = 0;
    struct ReliableMsg { uint32_t id; std::vector<uint8_t> payload; double sentAt; int retries; };
    std::vector<ReliableMsg> unacked;
    uint32_t nextReliableId = 1;
    void QueueReliable(std::vector<uint8_t> payload, double now) {
        unacked.push_back({nextReliableId++, std::move(payload), now, 0});
    }
    void OnAck(uint32_t reliableId) {
        unacked.erase(std::remove_if(unacked.begin(), unacked.end(),
                      [&](const ReliableMsg& m) { return m.id <= reliableId; }),
                      unacked.end());
    }
    // Messages due for resend (caller retransmits).
    std::vector<ReliableMsg*> DueResends(double now, double timeoutSec = 0.25) {
        std::vector<ReliableMsg*> due;
        for (auto& m : unacked)
            if (now - m.sentAt > timeoutSec) { m.sentAt = now; m.retries++; due.push_back(&m); }
        return due;
    }
    void OnPacketReceived(uint32_t seq, double now) {
        if (seq > remoteSequence) {
            uint32_t shift = seq - remoteSequence;
            ackBits = shift >= 32 ? 0 : (ackBits << shift) | (1u << (shift - 1));
            remoteSequence = seq;
        } else if (remoteSequence - seq < 32) {
            ackBits |= 1u << (remoteSequence - seq - 1);
        }
        lastPacketTime = now;
    }
};

} // namespace ne::net
