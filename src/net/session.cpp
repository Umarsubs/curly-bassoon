// session.cpp - see session.h.
//
// Wire format (one UDP datagram per packet, no fragmentation by us):
//   bytes 0..2   'N' 'E' kProtocolVersion   (foreign-packet filter)
//   then a BitWriter stream (LSB-first, as in net.h):
//     header     sequence U32, ack U32, ackBits U32, type Bits(5)
//                ack = highest packet sequence received from the peer,
//                ackBits bit i = sequence (ack-1-i) also received.
//                Sequences start at 1; 0 means "nothing received yet".
//     Connect        nonce U32, name string, resumeToken U32
//                    (0 = fresh join), resumePlayerId Bits(12)
//     ConnectAccept  playerId Bits(12), nonce U32, serverTick U32,
//                    tickRate Bits(8), snapshotRate Bits(8),
//                    maxPlayers Bits(8), squadId Bits(6),
//                    squadSlot Bits(3), spawnPos Vec3Q(4096,18),
//                    spawnYaw Quant(-180,180,12), serverName string,
//                    resumed Bool, resumeToken U32 (rotated on
//                    resume; present it on the next reconnect),
//                    hasMap Bool, [mapInfo], modSyncList (v5)
//     ModList        modSyncList (server -> client; host mods
//                    changed live, also carried in ConnectAccept)
//     modSyncList    count Bits(8), count x { id string,
//                    version string, checksum string (SHA-256 hex) }
//     MapChange      mapInfo (server -> client; resent every
//                    0.5 s until MapChangeAck of that generation)
//     MapChangeAck   generation U32 (client -> server)
//     mapInfo        generation U32, name string, terrain Bool,
//                    terrainSeed U32, biome Bits(3), sizeMeters F32
//     Disconnect     reason string
//     Input          count Bits(4) [1..8], count x WriteInput()
//                    (client sends newest + previous 2; server dedupes
//                    by input tick, so redundancy is free insurance)
//     Snapshot       WriteSnapshot() (delta vs acked baseline or full),
//                    then hasRoster Bool; if set: count Bits(7),
//                    count x { playerId Bits(12), squadId Bits(6),
//                    squadSlot Bits(3), name string }
//                    (roster rides ~1 snapshot/sec + each client's
//                    first, so names survive lost join events)
//     Event          eventType Bits(8), playerId Bits(12),
//                    name string, text string
//     Chat           text string   (client -> server; rebroadcast as
//                    an Event of type Chat to everyone, sender incl.)
//     SquadPing      cleared Bool, kind Bits(3), slot Bits(3),
//                    ownerId Bits(12) (server-stamped on relay),
//                    pos Vec3Q(4096,18). Client->server ownerId is
//                    ignored; server relays to squadmates only.
//     Voice          seq U32, timestampMs U32, flags Bits(8),
//                    senderId Bits(12) (server-stamped on relay),
//                    payloadLen Bits(10), payload bytes. One 20 ms
//                    mu-law frame; relayed to squadmates only.
//     Ping / Pong    pingId U32, senderTimeMs U32 (echoed verbatim;
//                    each side measures RTT on its own clock)
//     ModeState      longstring snapshot (server -> client, v6:
//                    co-op/horde shared state; on change + join +
//                    1 Hz resend, unchanged resends deduped client-
//                    side; empty string clears it)
//     ModeAction     longstring request (client -> server, v6:
//                    "horde_buy:<item>" / "horde_ready"; identity
//                    server-stamped, rate-limited, host validates)
//     Snapshot v7    entities carry kind Bits(2) / subKind Bits(3)
//                    / flags Bits(3) and health+maxHealth as
//                    Quant(0,8192,13); bot wire ids >= 2048,
//                    player ids < 2048, bots relevance-capped
//                    per client (kMaxSnapshotEntities total)
//     BotHit         botWireId Bits(12), damage Quant(0,1000,12),
//                    headshot Bool, weaponId Bits(6) (v7,
//                    client -> server; identity server-stamped,
//                    rate-limited, host validates + applies)
//     longstring = length Bits(10) + that many Bits(8) chars
//     ReliableAck    reserved, not sent; ignored if received.
//   string = length Bits(8) (<=200) + that many Bits(8) chars.
// Malformed or foreign packets (bad magic/version/type, truncated
// payload, unknown sender) are dropped silently and counted in
// NetStats::packetsDropped. A snapshot whose delta baseline the client
// no longer holds is dropped WITHOUT acking it, so the server keeps
// delta-encoding against an older baseline the client actually has.
#include "session.h"

#include <core/engine.h>
#include <mods/mods.h> // IsValidModId / Version (mod list validation)

#include <algorithm>
#include <chrono>
#include <cmath>

namespace ne::net {
namespace {

constexpr float kStepSec = 1.0f / float(kTickRate);
constexpr size_t kRecvBufferBytes = 2048;
constexpr int kMaxPacketsPerTick = 512;
constexpr size_t kMaxQueuedEvents = 256;
constexpr uint32_t kFullSnapshotEvery = 10;  // 0.5 s at 20 Hz
constexpr uint32_t kRosterEvery = 20;        // 1 s at 20 Hz
constexpr uint32_t kBaselineMaxAgeTicks = 180; // 3 s, then full
constexpr int kStaleInputSteps = 30;         // repeat input 0.5 s max

float ClampDt(float dt) { return Clamp(dt, 0.0f, 0.25f); }
bool SeqNewer(uint32_t a, uint32_t b) { return int32_t(a - b) > 0; }

std::string Sanitize(const std::string& in, size_t cap, const char* fallback) {
    std::string out;
    for (char ch : in) {
        unsigned char c = static_cast<unsigned char>(ch);
        if (c < 32 || c > 126) continue;
        if (out.empty() && c == ' ') continue;
        out.push_back(char(c));
        if (out.size() >= cap) break;
    }
    while (!out.empty() && out.back() == ' ') out.pop_back();
    return out.empty() ? std::string(fallback) : out;
}
std::string SanitizeName(const std::string& in) { return Sanitize(in, 24, "PLAYER"); }
std::string SanitizeChat(const std::string& in) { return Sanitize(in, 160, ""); }

void WriteString(BitWriter& w, const std::string& s) {
    size_t len = std::min(s.size(), size_t(200));
    w.Bits(uint32_t(len), 8);
    for (size_t i = 0; i < len; ++i) w.Bits(uint8_t(s[i]), 8);
}
bool ReadString(BitReader& r, std::string& out) {
    uint32_t len = r.Bits(8);
    if (!r.ok || len > 200) { r.ok = false; return false; }
    out.clear();
    out.reserve(len);
    for (uint32_t i = 0; i < len; ++i) out.push_back(char(r.Bits(8)));
    return r.ok;
}

// v6 mode-channel strings: longer than the 200-char WriteString.
void WriteLongString(BitWriter& w, const std::string& s, size_t cap) {
    size_t len = std::min(s.size(), cap);
    w.Bits(uint32_t(len), 10);
    for (size_t i = 0; i < len; ++i) w.Bits(uint8_t(s[i]), 8);
}
bool ReadLongString(BitReader& r, std::string& out, size_t cap) {
    uint32_t len = r.Bits(10);
    if (!r.ok || len > cap) { r.ok = false; return false; }
    out.clear();
    out.reserve(len);
    for (uint32_t i = 0; i < len; ++i) out.push_back(char(r.Bits(8)));
    return r.ok;
}
// Mode text is machine-generated (coop|... / horde|... / actions):
// printable ASCII only, no control bytes into parsers/logs.
std::string SanitizeModeText(const std::string& in, size_t cap) {
    std::string out;
    for (char ch : in) {
        unsigned char c = static_cast<unsigned char>(ch);
        if (c < 32 || c > 126) continue;
        out.push_back(char(c));
        if (out.size() >= cap) break;
    }
    return out;
}

} // namespace

void WriteMapInfo(BitWriter& w, const MapInfo& info) {
    w.U32(info.generation);
    WriteString(w, info.name);
    w.Bool(info.terrain);
    w.U32(info.terrainSeed);
    w.Bits(info.biome, 3);
    w.F32(info.sizeMeters);
}
bool ReadMapInfo(BitReader& r, MapInfo& info) {
    info.generation = r.U32();
    if (!ReadString(r, info.name)) return false;
    info.terrain = r.Bool();
    info.terrainSeed = r.U32();
    info.biome = uint8_t(r.Bits(3));
    info.sizeMeters = r.F32();
    if (!r.ok || info.generation == 0 || info.name.empty())
        return false;
    info.name = Sanitize(info.name, 128, "");
    if (info.name.empty()) return false;
    if (info.biome > 2) info.biome = 0;
    if (!(info.sizeMeters >= 0.0f) || info.sizeMeters > 10000.0f)
        info.sizeMeters = 0.0f;
    if (!info.terrain) info.terrainSeed = 0;
    return true;
}

void WriteModSyncList(BitWriter& w, const mods::ModSyncList& list) {
    size_t count = std::min(list.entries.size(), kMaxModSyncEntries);
    w.Bits(uint32_t(count), 8);
    for (size_t i = 0; i < count; ++i) {
        WriteString(w, list.entries[i].id);
        WriteString(w, list.entries[i].version);
        WriteString(w, list.entries[i].checksum);
    }
}
bool ReadModSyncList(BitReader& r, mods::ModSyncList& list) {
    uint32_t count = r.Bits(8);
    if (!r.ok || count > kMaxModSyncEntries) return false;
    list.entries.clear();
    for (uint32_t i = 0; i < count; ++i) {
        mods::ModSyncEntry entry;
        if (!ReadString(r, entry.id) ||
            !ReadString(r, entry.version) ||
            !ReadString(r, entry.checksum))
            return false;
        // A hostile/buggy host must not inject nonsense ids or
        // checksums into the joiner's warning UI.
        mods::Version version;
        bool checksumOk = entry.checksum.empty() ||
                          entry.checksum.size() == 64;
        if (checksumOk)
            for (char c : entry.checksum)
                if (!((c >= '0' && c <= '9') ||
                      (c >= 'a' && c <= 'f')))
                    checksumOk = false;
        if (!mods::IsValidModId(entry.id) ||
            !mods::Version::Parse(entry.version, version) ||
            !checksumOk)
            return false;
        entry.version = version.ToString();
        list.entries.push_back(std::move(entry));
    }
    return r.ok;
}

namespace {

// Quantise exactly as WriteInput/ReadInput do, so the input the client
// predicts with is bit-identical to the one the server applies.
float Quantized(float v, float lo, float hi, int bits) {
    float t = Clamp((v - lo) / (hi - lo), 0.0f, 1.0f);
    uint32_t q = uint32_t(t * float((1u << bits) - 1) + 0.5f);
    return lo + (hi - lo) * float(q) / float((1u << bits) - 1);
}
float NormalizeYaw(float yaw) {
    yaw = std::fmod(yaw + 180.0f, 360.0f);
    if (yaw < 0) yaw += 360.0f;
    return yaw - 180.0f;
}
game::PlayerInput PrepareInput(game::PlayerInput in) {
    in.moveForward = Quantized(Clamp(in.moveForward, -1.0f, 1.0f), -1, 1, 8);
    in.moveRight = Quantized(Clamp(in.moveRight, -1.0f, 1.0f), -1, 1, 8);
    in.yawDeg = Quantized(NormalizeYaw(in.yawDeg), -180, 180, 16);
    in.pitchDeg = Quantized(Clamp(in.pitchDeg, -89.0f, 89.0f), -90, 90, 14);
    return in;
}

// Connection::OnPacketReceived shifts by (remoteSequence - seq - 1),
// which is UB for a duplicate of the newest packet; guard that here.
void RecordReceived(Connection& conn, uint32_t seq, double now) {
    if (seq == 0) return;
    if (seq == conn.remoteSequence) { conn.lastPacketTime = now; return; }
    conn.OnPacketReceived(seq, now);
}

uint32_t BuildAndSend(UdpSocket& socket, const Address& to, Connection& conn,
                      Msg type, const std::function<void(BitWriter&)>& writePayload,
                      NetStats& stats) {
    if (conn.sequence == 0) conn.sequence = 1;
    uint32_t seq = conn.sequence++;
    if (conn.sequence == 0) conn.sequence = 1; // wrapped; skip 0
    BitWriter w;
    w.U32(seq);
    w.U32(conn.remoteSequence);
    w.U32(conn.ackBits);
    w.Bits(uint32_t(type), 5);
    if (writePayload) writePayload(w);
    std::vector<uint8_t> packet;
    packet.reserve(w.data.size() + 3);
    packet.push_back(uint8_t('N'));
    packet.push_back(uint8_t('E'));
    packet.push_back(kProtocolVersion);
    packet.insert(packet.end(), w.data.begin(), w.data.end());
    if (!socket.Send(to, packet.data(), packet.size())) return 0;
    stats.packetsSent++;
    stats.bytesSent += packet.size();
    return seq;
}

// Validates magic/version/header; payload reader starts after header.
bool ParsePacket(const uint8_t* data, size_t size, PacketHeader& hdr, BitReader& payload) {
    if (!data || size < 16) return false; // 3 magic + 13 header bytes
    if (data[0] != uint8_t('N') || data[1] != uint8_t('E') ||
        data[2] != kProtocolVersion)
        return false;
    BitReader r{data + 3, size - 3};
    hdr.sequence = r.U32();
    hdr.ack = r.U32();
    hdr.ackBits = r.U32();
    uint32_t type = r.Bits(5);
    if (!r.ok || hdr.sequence == 0 || type > uint32_t(Msg::ModeAction)) return false;
    hdr.type = Msg(type);
    payload = r;
    return true;
}

void WriteEventPayload(BitWriter& w, const NetEvent& ev) {
    w.Bits(uint32_t(ev.type), 8);
    w.Bits(ev.playerId, 12);
    WriteString(w, ev.name);
    WriteString(w, ev.text);
}

void WritePingPayload(BitWriter& w, const game::SquadPing& ping) {
    w.Bool(ping.cleared);
    w.Bits(uint32_t(ping.kind), 3);
    w.Bits(uint32_t(ping.slot < 0 ? 7 : ping.slot), 3);
    w.Bits(ping.ownerId, 12);
    w.Vec3Q(ping.position, 4096.0f, 18);
}
bool ReadPingPayload(BitReader& r, game::SquadPing& ping) {
    ping.cleared = r.Bool();
    uint32_t kind = r.Bits(3);
    if (kind > uint32_t(game::PingKind::Help)) return false;
    ping.kind = game::PingKind(kind);
    ping.slot = int(r.Bits(3));
    ping.ownerId = r.Bits(12);
    ping.position = r.Vec3Q(4096.0f, 18);
    ping.age = 0.0f;
    return r.ok;
}
void WriteVoicePayload(BitWriter& w, const audio::VoicePacket& packet) {
    w.U32(packet.seq);
    w.U32(packet.timestampMs);
    w.Bits(packet.flags, 8);
    w.Bits(packet.senderId, 12);
    size_t len = std::min(packet.payload.size(),
                          audio::kVoiceMaxPayload);
    w.Bits(uint32_t(len), 10);
    for (size_t i = 0; i < len; ++i) w.Bits(packet.payload[i], 8);
}
bool ReadVoicePayload(BitReader& r, audio::VoicePacket& packet) {
    packet.seq = r.U32();
    packet.timestampMs = r.U32();
    packet.flags = uint8_t(r.Bits(8));
    packet.senderId = r.Bits(12);
    uint32_t len = r.Bits(10);
    if (!r.ok || len > audio::kVoiceMaxPayload) return false;
    packet.payload.clear();
    packet.payload.reserve(len);
    for (uint32_t i = 0; i < len; ++i)
        packet.payload.push_back(uint8_t(r.Bits(8)));
    return r.ok;
}

void UpdateRtt(Connection& conn, uint32_t echoedTimeMs, double now) {
    double sampleMs = now * 1000.0 - double(echoedTimeMs);
    if (sampleMs < 0 || sampleMs > 10000) return;
    conn.rttMs = conn.rttMs <= 0 ? float(sampleMs)
                                 : conn.rttMs + (float(sampleMs) - conn.rttMs) * 0.2f;
}

uint32_t MakeNonce(uint16_t localPort) {
    static uint32_t counter = 0;
    uint64_t t = uint64_t(std::chrono::steady_clock::now()
                              .time_since_epoch().count());
    uint64_t x = t ^ (uint64_t(localPort) << 32) ^ (++counter * 0x9E3779B97F4A7C15ull);
    x ^= x >> 33; x *= 0xFF51AFD7ED558CCDull; x ^= x >> 33;
    uint32_t nonce = uint32_t(x);
    return nonce ? nonce : 1;
}

} // namespace

// ================================================================ server
struct NetServer::Client {
    bool active = false;
    bool isLocal = false;
    int slot = 0;
    Address address;
    uint32_t nonce = 0;
    uint32_t resumeToken = 0;      // v4, rotated on resume
    uint32_t ackedMapGeneration = 0;
    double lastMapSentAt = -1e9;
    bool lastConnectResumed = false; // replayed on handshake retry
    uint32_t playerId = 0;
    std::string name;
    game::PlayerController controller;
    uint16_t weaponId = 0;
    Connection conn;
    double lastPacketAt = 0;
    double lastPingAt = 0;
    uint32_t pingId = 0;
    double lastChatAt = -1e9;
    double lastModeActionAt = -1e9; // v6 rate limit
    float speedScale = 1.0f;       // v7 horde SpeedUp (host-set)
    float damageScale = 1.0f;      // v7 horde armor (host-set)
    double botHitWindowStart = 0.0; // v7 bot-hit rate limit
    int botHitWindowCount = 0;
    // Squad (party of 4) + downed/revive state.
    int squadId = 0;
    int squadSlot = 7;
    float bleedoutRemaining = 0.0f; // while controller downed
    uint32_t reviveTargetId = 0;    // channel this client is running
    float reviveProgress = 0.0f;
    bool hasPing = false;
    game::SquadPing ping;
    double lastSquadPingAt = -1e9;
    double voiceWindowStart = 0.0; // voice rate limit window
    int voiceWindowCount = 0;
    ClientValidator validator; // anti-cheat (net/validation.h)
    bool validationWarned = false;
    bool movementExemptNextStep = false; // spawn/respawn step
    std::deque<game::PlayerInput> inputQueue;
    game::PlayerInput lastInput;
    bool hasInput = false;
    uint32_t lastAppliedInputTick = 0;
    int staleSteps = 0;
    uint32_t nextLocalInputTick = 1;
    struct SentSnapshot { uint32_t seq; Snapshot snap; };
    std::deque<SentSnapshot> sentSnapshots;
    bool hasAckedBaseline = false;
    Snapshot ackedBaseline;
    uint32_t ackedBaselineSeq = 0;
    uint32_t snapshotsSentToClient = 0;
};

// A timed-out player kept for resume (see SetResumeGraceSec):
// identity + body survive, socket/input/baseline state does not.
struct NetServer::Detached {
    uint32_t playerId = 0;
    uint32_t resumeToken = 0;
    std::string name;
    game::PlayerController controller;
    uint16_t weaponId = 0;
    int squadId = 0;
    int squadSlot = 7;
    double expiresAt = 0;
};

NetServer::NetServer() = default;
NetServer::~NetServer() { Stop(); }

bool NetServer::Start(uint16_t port, int maxPlayers, std::string& error) {
    if (running_) { error = "server already running"; return false; }
    maxPlayers_ = std::max(1, std::min(maxPlayers, kMaxPlayersCap));
    if (!socket_.Open(port, error)) return false;
    socket_.SetBuffers(256 * 1024, 256 * 1024);
    clients_.clear();
    for (int i = 0; i < maxPlayers_; ++i) {
        clients_.push_back(std::make_unique<Client>());
        clients_.back()->slot = i;
    }
    time_ = 0; accumulator_ = 0; snapshotAccumulator_ = 0;
    tick_ = 0; nextEntityId_ = 1; spawnCounter_ = 0; snapshotCounter_ = 0;
    localPlayerId_ = 0; hasLocalInput_ = false; localInputAt_ = -1e9;
    events_.clear();
    detached_.clear();
    squadPings_.clear();
    voicePackets_.clear();
    modeActions_.clear();
    botEntities_.clear();
    botWireSlots_.clear();
    botHits_.clear();
    nextBotWireId_ = kBotEntityIdBase;
    lastModeStateSentAt_ = -1e9;
    stats_ = NetStats{};
    validationStats_ = ValidationStats{};
    unknownSources_.clear();
    rejectConn_ = Connection{};
    rejectConn_.sequence = 1;
    running_ = true;
    Log(LogLevel::Info, "[net] server '%s' listening on UDP %u (max %d players)",
        serverName_.c_str(), unsigned(socket_.LocalPort()), maxPlayers_);
    return true;
}

void NetServer::Stop() {
    if (running_) {
        for (auto& c : clients_) {
            if (c->active && !c->isLocal)
                SendTo(*c, Msg::Disconnect,
                       [](BitWriter& w) { WriteString(w, "Server shutting down"); });
        }
        Log(LogLevel::Info, "[net] server stopped (tick %u)", tick_);
    }
    running_ = false;
    clients_.clear();
    detached_.clear();
    botEntities_.clear();
    botWireSlots_.clear();
    botHits_.clear();
    localPlayerId_ = 0;
    socket_.Close();
}

int NetServer::PlayerCount() const {
    int n = 0;
    for (const auto& c : clients_) if (c->active) ++n;
    return n;
}

NetServer::Client* NetServer::FindByAddress(const Address& addr) {
    for (auto& c : clients_)
        if (c->active && !c->isLocal && c->address == addr) return c.get();
    return nullptr;
}
NetServer::Client* NetServer::FindById(uint32_t playerId) {
    for (auto& c : clients_)
        if (c->active && c->playerId == playerId) return c.get();
    return nullptr;
}
const NetServer::Client* NetServer::FindById(uint32_t playerId) const {
    for (const auto& c : clients_)
        if (c->active && c->playerId == playerId) return c.get();
    return nullptr;
}
NetServer::Client* NetServer::AllocSlot() {
    for (auto& c : clients_) if (!c->active) return c.get();
    return nullptr;
}
uint32_t NetServer::AllocEntityId() {
    // Player ids stay below kBotEntityIdBase (v7 bot wire ids).
    for (int tries = 0; tries < int(kBotEntityIdBase); ++tries) {
        uint32_t id = nextEntityId_;
        nextEntityId_ =
            nextEntityId_ + 1 >= kBotEntityIdBase
                ? 1
                : nextEntityId_ + 1;
        bool detached = false;
        for (const auto& d : detached_)
            if (d.playerId == id) detached = true;
        if (!detached && !FindById(id)) return id;
    }
    return 1; // unreachable with <=64 players
}
SpawnPoint NetServer::NextSpawn(int slot, uint32_t playerId) {
    uint32_t index = spawnCounter_++;
    if (spawnFn_) return spawnFn_(slot, playerId);
    if (!spawnPoints_.empty()) return spawnPoints_[index % spawnPoints_.size()];
    float angleDeg = float(index % 8) * 45.0f;
    float a = DegToRad(angleDeg);
    return {{std::cos(a) * 3.0f, std::sin(a) * 3.0f, 0.0f},
            NormalizeYaw(angleDeg + 180.0f)};
}

void NetServer::AddPlayer(Client& c, const std::string& name, bool isLocal) {
    c.active = true;
    c.isLocal = isLocal;
    c.resumeToken = isLocal ? 0 : MakeNonce(uint16_t(time_ * 1000.0) ^
                                            uint16_t(c.slot + 1));
    c.ackedMapGeneration = 0;
    c.lastMapSentAt = -1e9;
    c.playerId = AllocEntityId();
    c.name = SanitizeName(name);
    c.weaponId = 0;
    c.conn = Connection{};
    c.conn.sequence = 1;
    c.lastPacketAt = time_;
    c.lastPingAt = time_;
    c.lastChatAt = -1e9;
    c.lastModeActionAt = -1e9;
    c.speedScale = 1.0f;
    c.damageScale = 1.0f;
    c.botHitWindowStart = time_;
    c.botHitWindowCount = 0;
    c.inputQueue.clear();
    c.hasInput = false;
    c.lastAppliedInputTick = 0;
    c.staleSteps = 0;
    c.nextLocalInputTick = 1;
    c.sentSnapshots.clear();
    c.hasAckedBaseline = false;
    c.ackedBaselineSeq = 0;
    c.snapshotsSentToClient = 0;
    c.bleedoutRemaining = 0.0f;
    c.reviveTargetId = 0;
    c.reviveProgress = 0.0f;
    c.hasPing = false;
    c.lastSquadPingAt = -1e9;
    c.voiceWindowStart = time_;
    c.voiceWindowCount = 0;
    c.validator.Configure(validationCfg_, time_);
    c.validator.Reset(time_);
    c.validationWarned = false;
    c.movementExemptNextStep = true; // spawn placement is not a teleport
    AssignSquad(c); // c.active already true; excludes itself below
    SpawnPoint spawn = NextSpawn(c.slot, c.playerId);
    c.controller.Spawn(spawn.position, spawn.yawDeg);
    c.controller.s.entity = c.playerId;
    Log(LogLevel::Info, "[net] player %u '%s' joined%s", c.playerId,
        c.name.c_str(), isLocal ? " (local)" : "");
    EmitEvent({NetEvent::Type::PlayerJoined, c.playerId, c.name, ""}, &c);
}

void NetServer::AssignSquad(Client& c) {
    // Fill squads of 4 in join order: lowest squad with a free
    // slot, lowest free slot inside it. A leaver's slot is reused
    // by the next joiner (slot colour/number stays meaningful).
    for (int squad = 0; squad < 16; ++squad) {
        bool slotUsed[game::kSquadSize] = {};
        int members = 0;
        for (const auto& other : clients_) {
            if (!other->active || other.get() == &c) continue;
            if (other->squadId != squad) continue;
            ++members;
            if (other->squadSlot >= 0 &&
                other->squadSlot < game::kSquadSize)
                slotUsed[other->squadSlot] = true;
        }
        if (members >= game::kSquadSize) continue;
        c.squadId = squad;
        c.squadSlot = 0;
        while (c.squadSlot < game::kSquadSize &&
               slotUsed[c.squadSlot])
            ++c.squadSlot;
        return;
    }
    c.squadId = 15;
    c.squadSlot = 7;
}

bool NetServer::HasLivingSquadmate(const Client& c) const {
    for (const auto& other : clients_) {
        if (!other->active || other.get() == &c) continue;
        if (other->squadId != c.squadId) continue;
        if (other->controller.s.alive &&
            !other->controller.s.downed)
            return true;
    }
    return false;
}

void NetServer::KillClient(Client& c) {
    c.controller.s.alive = false;
    c.controller.s.downed = false;
    c.controller.s.health = 0.0f;
    c.controller.s.move = game::MoveState::Dead;
    c.bleedoutRemaining = 0.0f;
    c.reviveTargetId = 0;
    c.reviveProgress = 0.0f;
    Log(LogLevel::Info, "[net] player %u '%s' died (squad %d slot %d)",
        c.playerId, c.name.c_str(), c.squadId, c.squadSlot);
}

void NetServer::TickSquads(float dt) {
    // Bleedout + all-downed death + revive channels. Revive input
    // is the interact button already in PlayerInput: hold it next
    // to a downed squadmate, standing still, for reviveTimeSec.
    for (auto& cp : clients_) {
        Client& c = *cp;
        if (!c.active || !c.controller.s.alive ||
            !c.controller.s.downed)
            continue;
        if (!HasLivingSquadmate(c)) {
            KillClient(c); // nobody can pick anyone up
            continue;
        }
        c.bleedoutRemaining -= dt;
        if (c.bleedoutRemaining <= 0.0f) KillClient(c);
    }
    for (auto& cp : clients_) {
        Client& c = *cp;
        if (!c.active || !c.controller.s.alive ||
            c.controller.s.downed) {
            c.reviveTargetId = 0;
            c.reviveProgress = 0.0f;
            continue;
        }
        const bool holding = c.hasInput && c.lastInput.interact;
        Client* target = nullptr;
        if (holding) {
            float best = squadCfg_.reviveRange;
            for (auto& other : clients_) {
                if (!other->active || other.get() == &c) continue;
                if (other->squadId != c.squadId) continue;
                if (!other->controller.s.alive ||
                    !other->controller.s.downed)
                    continue;
                float d = (other->controller.s.position -
                           c.controller.s.position)
                              .Length();
                if (d <= best) { best = d; target = other.get(); }
            }
        }
        Vec3 vel = c.controller.s.velocity;
        const float speed = Vec3{vel.x, vel.y, 0}.Length();
        if (!target || speed > 1.0f) {
            c.reviveTargetId = 0;
            c.reviveProgress = 0.0f;
            continue;
        }
        if (c.reviveTargetId != target->playerId) {
            c.reviveTargetId = target->playerId;
            c.reviveProgress = 0.0f;
        }
        c.reviveProgress += dt;
        if (c.reviveProgress >= squadCfg_.reviveTimeSec) {
            target->controller.Revive(squadCfg_.reviveHealth);
            target->bleedoutRemaining = 0.0f;
            Log(LogLevel::Info,
                "[net] player %u revived player %u", c.playerId,
                target->playerId);
            c.reviveTargetId = 0;
            c.reviveProgress = 0.0f;
        }
    }
}

void NetServer::RelayPing(const Client& from,
                          const game::SquadPing& ping) {
    for (auto& cp : clients_) {
        Client& c = *cp;
        if (!c.active || c.playerId == from.playerId) continue;
        if (c.squadId != from.squadId) continue;
        if (c.isLocal) {
            if (squadPings_.size() >= 64) squadPings_.pop_front();
            squadPings_.push_back(ping);
        } else {
            SendTo(c, Msg::SquadPing,
                   [&](BitWriter& w) { WritePingPayload(w, ping); });
        }
        stats_.squadPingsRelayed++;
    }
}

void NetServer::RelayVoice(const Client& from,
                           const audio::VoicePacket& packet) {
    for (auto& cp : clients_) {
        Client& c = *cp;
        if (!c.active || c.playerId == from.playerId) continue;
        if (c.squadId != from.squadId) continue;
        if (c.isLocal) {
            if (voicePackets_.size() >= 256)
                voicePackets_.pop_front();
            voicePackets_.push_back(packet);
        } else {
            SendTo(c, Msg::Voice, [&](BitWriter& w) {
                WriteVoicePayload(w, packet);
            });
        }
        stats_.voicePacketsRelayed++;
    }
}

void NetServer::RemovePlayer(Client& c, const std::string& reason, bool notifyClient) {
    if (!c.active) return;
    if (notifyClient && !c.isLocal)
        SendTo(c, Msg::Disconnect,
               [&](BitWriter& w) { WriteString(w, reason); });
    if (c.hasPing) {
        game::SquadPing cleared = c.ping;
        cleared.cleared = true;
        RelayPing(c, cleared);
        c.hasPing = false;
    }
    NetEvent ev{NetEvent::Type::PlayerLeft, c.playerId, c.name, reason};
    Log(LogLevel::Info, "[net] player %u '%s' left (%s)", c.playerId,
        c.name.c_str(), reason.c_str());
    if (localPlayerId_ == c.playerId) localPlayerId_ = 0;
    c.active = false;
    c.inputQueue.clear();
    c.sentSnapshots.clear();
    EmitEvent(ev, nullptr);
}

void NetServer::EmitEvent(const NetEvent& ev, const Client* except) {
    if (events_.size() >= kMaxQueuedEvents) events_.pop_front();
    events_.push_back(ev);
    if (onEvent) onEvent(ev);
    for (auto& c : clients_) {
        if (!c->active || c->isLocal || c.get() == except) continue;
        SendTo(*c, Msg::Event, [&](BitWriter& w) { WriteEventPayload(w, ev); });
    }
}

void NetServer::SetValidationConfig(const ValidationConfig& config) {
    validationCfg_ = config;
    validationCfg_.ClampAll();
    for (auto& c : clients_)
        if (c->active) c->validator.Configure(validationCfg_, time_);
}

void NetServer::NoteValidation(Client& c, Violation violation,
                               float scoreAdded) {
    // scoreAdded == 0 means the validator throttled scoring for a
    // continuous offence; logging those would be a log flood.
    if (violation == Violation::None || scoreAdded <= 0.0f) return;
    // Fold the client's counters into the cumulative server stats
    // by delta is overkill; count the headline numbers here and
    // read the rest from the validator while the client is present.
    if (scoreAdded > 0.0f) validationStats_.violations++;
    Log(LogLevel::Warning,
        "[net] validation: player %u '%s' %s (+%.0f, score %.0f/%.0f)",
        c.playerId, c.name.c_str(), ViolationName(violation),
        double(scoreAdded), double(c.validator.Score(time_)),
        double(validationCfg_.kickScore));
    if (!c.validationWarned && c.validator.ShouldWarn(time_) &&
        !c.validator.ShouldKick(time_)) {
        c.validationWarned = true;
        validationStats_.warnings++;
        if (!c.isLocal) {
            NetEvent ev{NetEvent::Type::Validation, c.playerId, c.name,
                        "Warning: suspicious input detected (" +
                            std::string(ViolationName(violation)) +
                            "). Continued violations will kick you."};
            SendTo(c, Msg::Event,
                   [&](BitWriter& w) { WriteEventPayload(w, ev); });
        }
        if (events_.size() >= kMaxQueuedEvents) events_.pop_front();
        events_.push_back({NetEvent::Type::Validation, c.playerId,
                           c.name,
                           std::string("warned: ") +
                               ViolationName(violation)});
    }
    if (c.validator.Score(time_) < validationCfg_.warnScore * 0.5f)
        c.validationWarned = false; // clean play re-arms the warning
}

bool NetServer::CheckValidationKick(Client& c) {
    if (!c.active || c.isLocal || !c.validator.ShouldKick(time_))
        return false;
    validationStats_.kicks++;
    std::string reason = std::string("Kicked: validation (") +
                         ViolationName(c.validator.LastViolation()) + ")";
    Log(LogLevel::Warning, "[net] validation kick: player %u '%s' %s",
        c.playerId, c.name.c_str(), reason.c_str());
    RemovePlayer(c, reason, true);
    return true;
}

bool NetServer::AllowUnknownPacket(const Address& from, bool isConnect) {
    if (!validationCfg_.enabled) return true;
    UnknownSource* entry = nullptr;
    for (auto& u : unknownSources_)
        if (u.address == from) { entry = &u; break; }
    if (!entry) {
        if (unknownSources_.size() >= 1024) {
            // Flood of distinct sources: drop rather than grow.
            stats_.packetsRateLimited++;
            return false;
        }
        unknownSources_.push_back(UnknownSource{});
        entry = &unknownSources_.back();
        entry->address = from;
        entry->overall.Configure(validationCfg_.maxUnknownPacketsPerSec,
                                 validationCfg_.unknownPacketBurst, time_);
        entry->connect.Configure(validationCfg_.maxConnectPerSec,
                                 validationCfg_.connectBurst, time_);
    }
    entry->lastSeen = time_;
    bool ok = entry->overall.TryConsume(time_);
    if (ok && isConnect) ok = entry->connect.TryConsume(time_);
    if (!ok) stats_.packetsRateLimited++;
    return ok;
}

uint32_t NetServer::SendRaw(const Address& to, Connection& conn, Msg type,
                            const std::function<void(BitWriter&)>& writePayload) {
    return BuildAndSend(socket_, to, conn, type, writePayload, stats_);
}
uint32_t NetServer::SendTo(Client& c, Msg type,
                           const std::function<void(BitWriter&)>& writePayload) {
    if (c.isLocal) return 0;
    return SendRaw(c.address, c.conn, type, writePayload);
}

void NetServer::ProcessAcks(Client& c, const PacketHeader& hdr) {
    if (hdr.ack == 0) return;
    // Rough loss estimate from the ack bitfield.
    int acked = 1;
    for (int i = 0; i < 32; ++i) if (hdr.ackBits & (1u << i)) ++acked;
    c.conn.lossPercent = 100.0f * float(33 - acked) / 33.0f;
    // Newest acked snapshot becomes the delta baseline.
    const Client::SentSnapshot* best = nullptr;
    auto consider = [&](uint32_t seq) {
        if (seq == 0 || !SeqNewer(seq, c.ackedBaselineSeq)) return;
        for (const auto& s : c.sentSnapshots)
            if (s.seq == seq && (!best || SeqNewer(s.seq, best->seq))) best = &s;
    };
    consider(hdr.ack);
    for (int i = 0; i < 32; ++i)
        if (hdr.ackBits & (1u << i)) consider(hdr.ack - 1 - uint32_t(i));
    if (!best) return;
    c.ackedBaseline = best->snap;
    c.ackedBaselineSeq = best->seq;
    c.hasAckedBaseline = true;
    while (!c.sentSnapshots.empty() &&
           !SeqNewer(c.sentSnapshots.front().seq, c.ackedBaselineSeq))
        c.sentSnapshots.pop_front();
}

void NetServer::HandlePacket(const Address& from, const uint8_t* data, size_t size) {
    stats_.packetsReceived++;
    stats_.bytesReceived += size;
    PacketHeader hdr;
    BitReader r{nullptr, 0};
    if (!ParsePacket(data, size, hdr, r)) { stats_.packetsDropped++; return; }

    if (hdr.type == Msg::Connect) {
        uint32_t nonce = r.U32();
        std::string name;
        if (!ReadString(r, name) || nonce == 0) {
            stats_.packetsDropped++;
            return;
        }
        uint32_t resumeToken = r.U32();
        uint32_t resumePlayerId = r.Bits(12);
        if (!r.ok) { stats_.packetsDropped++; return; }
        Client* existing = FindByAddress(from);
        bool handshakeRetry = existing && existing->nonce == nonce;
        // Resume (v4): token + player id identify a session this
        // server issued, active (client restarted / new port) or
        // detached (server timed it out, grace running). The token
        // is the credential - LAN scope, like the rest of session.
        Client* resumeActive = nullptr;
        int resumeDetached = -1;
        if (!handshakeRetry && resumeToken != 0 &&
            resumePlayerId != 0) {
            for (auto& cp : clients_)
                if (cp->active && !cp->isLocal &&
                    cp->playerId == resumePlayerId &&
                    cp->resumeToken == resumeToken)
                    resumeActive = cp.get();
            if (!resumeActive)
                for (size_t i = 0; i < detached_.size(); ++i)
                    if (detached_[i].playerId == resumePlayerId &&
                        detached_[i].resumeToken == resumeToken &&
                        time_ <= detached_[i].expiresAt)
                        resumeDetached = int(i);
        }
        bool resuming = resumeActive || resumeDetached >= 0;
        // Connect-flood gate (handshake retries exempt).
        if (!handshakeRetry && !AllowUnknownPacket(from, true))
            return;
        if (!handshakeRetry && !resuming) {
            // Name filter: reserved / blocked names are rejected
            // with a reason the client shows; duplicates suffix.
            std::vector<std::string> taken;
            for (const auto& other : clients_)
                if (other->active && other.get() != existing)
                    taken.push_back(other->name);
            NameVerdict verdict =
                ValidatePlayerName(name, validationCfg_, taken);
            if (!verdict.ok) {
                stats_.namesRejected++;
                validationStats_.namesRejected++;
                SendRaw(from, rejectConn_, Msg::Disconnect,
                        [&](BitWriter& w) {
                            WriteString(w, verdict.reason);
                        });
                Log(LogLevel::Warning,
                    "[net] rejected %s: name '%s' (%s)",
                    from.ToString().c_str(),
                    SanitizeName(name).c_str(),
                    verdict.reason.c_str());
                return;
            }
            name = verdict.name;
        }
        bool resumed = false;
        if (handshakeRetry) {
            // Same player, just re-send the accept.
            RecordReceived(existing->conn, hdr.sequence, time_);
            ProcessAcks(*existing, hdr);
            existing->lastPacketAt = time_;
            resumed = existing->lastConnectResumed;
        } else if (resuming) {
            if (existing && existing != resumeActive)
                RemovePlayer(*existing, "reconnected", false);
            Client* slot = resumeActive;
            if (!slot) {
                slot = AllocSlot();
                if (!slot) return; // full: no reply, client retries
                Detached d = detached_[size_t(resumeDetached)];
                detached_.erase(detached_.begin() +
                                resumeDetached);
                slot->address = from;
                slot->nonce = nonce;
                RestoreDetached(*slot, d);
            } else {
                // Rebind the live session to the new address; body,
                // squad and id are untouched, transport resets.
                slot->address = from;
                slot->nonce = nonce;
                slot->conn = Connection{};
                slot->conn.sequence = 1;
                slot->inputQueue.clear();
                slot->hasInput = false;
                slot->lastAppliedInputTick = 0;
                slot->sentSnapshots.clear();
                slot->hasAckedBaseline = false;
                slot->ackedBaselineSeq = 0;
                slot->snapshotsSentToClient = 0;
                slot->ackedMapGeneration = 0;
                slot->lastMapSentAt = -1e9;
                slot->validator.Configure(validationCfg_, time_);
                slot->validator.Reset(time_);
                slot->movementExemptNextStep = true;
            }
            // Rotate the token: the presented one is spent.
            slot->resumeToken =
                MakeNonce(uint16_t(slot->playerId) ^
                          uint16_t(tick_));
            slot->lastPacketAt = time_;
            RecordReceived(slot->conn, hdr.sequence, time_);
            existing = slot;
            resumed = true;
            slot->lastConnectResumed = true;
            stats_.resumes++;
            Log(LogLevel::Info,
                "[net] player %u '%s' resumed session",
                slot->playerId, slot->name.c_str());
            EmitEvent({NetEvent::Type::PlayerReconnected,
                       slot->playerId, slot->name, "reconnected"},
                      slot);
            // Roster for the resumer, as join events.
            for (auto& other : clients_) {
                if (!other->active || other.get() == existing)
                    continue;
                NetEvent ev{NetEvent::Type::PlayerJoined,
                            other->playerId, other->name, ""};
                SendTo(*existing, Msg::Event,
                       [&](BitWriter& w) {
                           WriteEventPayload(w, ev);
                       });
            }
        } else {
            if (existing)
                RemovePlayer(*existing, "reconnected", false);
            Client* slot = AllocSlot();
            if (!slot) {
                SendRaw(from, rejectConn_, Msg::Disconnect,
                        [](BitWriter& w) {
                            WriteString(w, "Server full");
                        });
                Log(LogLevel::Warning,
                    "[net] rejected %s: server full",
                    from.ToString().c_str());
                return;
            }
            slot->address = from;
            slot->nonce = nonce;
            AddPlayer(*slot, name, false);
            slot->lastConnectResumed = false;
            RecordReceived(slot->conn, hdr.sequence, time_);
            existing = slot;
            // Roster for the newcomer, as join events (existing
            // players already got a join event via AddPlayer).
            for (auto& other : clients_) {
                if (!other->active || other.get() == existing)
                    continue;
                NetEvent ev{NetEvent::Type::PlayerJoined,
                            other->playerId, other->name, ""};
                SendTo(*existing, Msg::Event,
                       [&](BitWriter& w) {
                           WriteEventPayload(w, ev);
                       });
            }
        }
        Client& c = *existing;
        SendTo(c, Msg::ConnectAccept, [&](BitWriter& w) {
            w.Bits(c.playerId, 12);
            w.U32(c.nonce);
            w.U32(tick_);
            w.Bits(uint32_t(kTickRate), 8);
            w.Bits(uint32_t(kSnapshotRate), 8);
            w.Bits(uint32_t(maxPlayers_), 8);
            w.Bits(uint32_t(c.squadId), 6);
            w.Bits(uint32_t(c.squadSlot), 3);
            w.Vec3Q(c.controller.s.position, 4096.0f, 18);
            w.Quant(c.controller.s.yawDeg, -180.0f, 180.0f, 12);
            WriteString(w, serverName_);
            w.Bool(resumed);
            w.U32(c.resumeToken);
            w.Bool(mapInfo_.Valid());
            if (mapInfo_.Valid()) WriteMapInfo(w, mapInfo_);
            WriteModSyncList(w, modSync_); // v5 host mods
        });
        // Existing squad pings so the newcomer sees current marks.
        for (auto& other : clients_) {
            if (!other->active || other.get() == &c) continue;
            if (other->squadId != c.squadId || !other->hasPing)
                continue;
            game::SquadPing ping = other->ping;
            SendTo(c, Msg::SquadPing,
                   [&](BitWriter& w) { WritePingPayload(w, ping); });
        }
        // Join-in-progress: current co-op/horde snapshot at once.
        if (!modeState_.empty()) SendModeState(c);
        return;
    }

    Client* c = FindByAddress(from);
    if (!c) {
        // Unknown sender: rate-limit before dropping so spoofed /
        // scanning sources cannot make us do unbounded work.
        AllowUnknownPacket(from, false);
        stats_.packetsDropped++;
        return;
    }
    // Per-client packet rate (overall + input). Excess is dropped
    // and scored; sustained flooding kicks via CheckValidationKick.
    {
        float scoreAdded = 0.0f;
        if (!c->validator.AllowPacket(time_, hdr.type == Msg::Input,
                                      &scoreAdded)) {
            stats_.packetsRateLimited++;
            validationStats_.packetsRateLimited++;
            NoteValidation(*c, Violation::PacketRate, scoreAdded);
            CheckValidationKick(*c);
            return;
        }
    }

    switch (hdr.type) {
    case Msg::Input: {
        uint32_t count = r.Bits(4);
        if (!r.ok || count < 1 || count > 8) { stats_.packetsDropped++; return; }
        std::vector<game::PlayerInput> inputs;
        inputs.reserve(count);
        for (uint32_t i = 0; i < count; ++i) inputs.push_back(ReadInput(r));
        if (!r.ok) { stats_.packetsDropped++; return; }
        RecordReceived(c->conn, hdr.sequence, time_);
        ProcessAcks(*c, hdr);
        c->lastPacketAt = time_;
        // Input ticks must advance at real-time rate (speedhack /
        // tick flooding). Redundant re-sends do not advance the
        // newest tick, so they never trip this.
        {
            uint32_t newest = 0;
            for (const auto& in : inputs)
                if (in.tick > newest &&
                    in.tick <= c->lastAppliedInputTick + 600)
                    newest = in.tick;
            float scoreAdded = 0.0f;
            if (newest != 0 &&
                !c->validator.NoteInputTicks(newest, time_,
                                             &scoreAdded)) {
                validationStats_.inputPacketsDropped++;
                NoteValidation(*c, Violation::InputRate, scoreAdded);
                if (CheckValidationKick(*c)) return;
                break; // drop this packet's inputs
            }
        }
        for (const auto& in : inputs) {
            if (in.tick == 0 || in.tick <= c->lastAppliedInputTick) continue;
            if (in.tick > c->lastAppliedInputTick + 600) continue; // bogus future
            bool dup = false;
            for (const auto& q : c->inputQueue) if (q.tick == in.tick) dup = true;
            if (!dup) c->inputQueue.push_back(in);
        }
        std::sort(c->inputQueue.begin(), c->inputQueue.end(),
                  [](const game::PlayerInput& a, const game::PlayerInput& b) {
                      return a.tick < b.tick;
                  });
        while (c->inputQueue.size() > 120) c->inputQueue.pop_front();
        break;
    }
    case Msg::Disconnect: {
        std::string reason;
        ReadString(r, reason); // tolerate truncation
        RemovePlayer(*c, reason.empty() ? "left" : Sanitize(reason, 64, "left"), false);
        break;
    }
    case Msg::Ping: {
        uint32_t id = r.U32();
        uint32_t timeMs = r.U32();
        if (!r.ok) { stats_.packetsDropped++; return; }
        RecordReceived(c->conn, hdr.sequence, time_);
        ProcessAcks(*c, hdr);
        c->lastPacketAt = time_;
        SendTo(*c, Msg::Pong, [&](BitWriter& w) { w.U32(id); w.U32(timeMs); });
        break;
    }
    case Msg::Pong: {
        (void)r.U32();
        uint32_t timeMs = r.U32();
        if (!r.ok) { stats_.packetsDropped++; return; }
        RecordReceived(c->conn, hdr.sequence, time_);
        ProcessAcks(*c, hdr);
        c->lastPacketAt = time_;
        UpdateRtt(c->conn, timeMs, time_);
        break;
    }
    case Msg::Chat: {
        std::string text;
        if (!ReadString(r, text)) { stats_.packetsDropped++; return; }
        RecordReceived(c->conn, hdr.sequence, time_);
        ProcessAcks(*c, hdr);
        c->lastPacketAt = time_;
        text = SanitizeChat(text);
        bool chatChanged = false;
        text = FilterChatText(text, validationCfg_, &chatChanged);
        if (chatChanged) validationStats_.chatFiltered++;
        if (text.empty() || time_ - c->lastChatAt < 0.25) break; // rate limit
        c->lastChatAt = time_;
        EmitEvent({NetEvent::Type::Chat, c->playerId, c->name, text}, nullptr);
        break;
    }
    case Msg::SquadPing: {
        game::SquadPing ping;
        if (!ReadPingPayload(r, ping)) {
            stats_.packetsDropped++;
            return;
        }
        RecordReceived(c->conn, hdr.sequence, time_);
        ProcessAcks(*c, hdr);
        c->lastPacketAt = time_;
        if (time_ - c->lastSquadPingAt < squadCfg_.pingRateLimitSec)
            break; // rate limit, same as chat
        c->lastSquadPingAt = time_;
        ping.ownerId = c->playerId; // server stamps identity
        ping.slot = c->squadSlot;
        ping.life = squadCfg_.pingLifeSec;
        if (ping.cleared) {
            c->hasPing = false;
        } else {
            c->hasPing = true;
            c->ping = ping;
        }
        RelayPing(*c, ping);
        break;
    }
    case Msg::Voice: {
        audio::VoicePacket packet;
        if (!ReadVoicePayload(r, packet)) {
            stats_.packetsDropped++;
            return;
        }
        RecordReceived(c->conn, hdr.sequence, time_);
        ProcessAcks(*c, hdr);
        c->lastPacketAt = time_;
        // Rate limit: 20 ms frames = 50/s; allow burst headroom.
        if (time_ - c->voiceWindowStart >= 1.0) {
            c->voiceWindowStart = time_;
            c->voiceWindowCount = 0;
        }
        if (++c->voiceWindowCount > 70) break;
        packet.senderId = c->playerId; // server stamps identity
        RelayVoice(*c, packet);
        break;
    }
    case Msg::MapChangeAck: {
        uint32_t generation = r.U32();
        if (!r.ok) { stats_.packetsDropped++; return; }
        RecordReceived(c->conn, hdr.sequence, time_);
        ProcessAcks(*c, hdr);
        c->lastPacketAt = time_;
        if (generation > c->ackedMapGeneration &&
            generation <= mapInfo_.generation)
            c->ackedMapGeneration = generation;
        break;
    }
    case Msg::ModeAction: {
        std::string text;
        if (!ReadLongString(r, text, kMaxModeActionBytes)) {
            stats_.packetsDropped++;
            return;
        }
        RecordReceived(c->conn, hdr.sequence, time_);
        ProcessAcks(*c, hdr);
        c->lastPacketAt = time_;
        text = SanitizeModeText(text, kMaxModeActionBytes);
        // Shop buys / ready-ups are human-rate; cap at ~7/s.
        if (text.empty() || time_ - c->lastModeActionAt < 0.15)
            break;
        c->lastModeActionAt = time_;
        if (modeActions_.size() >= kMaxQueuedEvents)
            modeActions_.pop_front();
        modeActions_.push_back({c->playerId, c->name, text});
        stats_.modeActionsReceived++;
        break;
    }
    case Msg::BotHit: {
        uint32_t botId = r.Bits(12);
        float damage = r.Quant(0.0f, 1000.0f, 12);
        bool headshot = r.Bool();
        uint16_t weaponId = uint16_t(r.Bits(6));
        if (!r.ok) { stats_.packetsDropped++; return; }
        RecordReceived(c->conn, hdr.sequence, time_);
        ProcessAcks(*c, hdr);
        c->lastPacketAt = time_;
        // Only bots we actually replicate, at a human fire rate
        // (SMG ~14/s, shotgun pellets burst: 60/s window).
        if (time_ - c->botHitWindowStart >= 1.0) {
            c->botHitWindowStart = time_;
            c->botHitWindowCount = 0;
        }
        bool known = false;
        for (const EntityState& b : botEntities_)
            if (b.id == botId && b.alive) known = true;
        if (!known || damage <= 0.0f ||
            ++c->botHitWindowCount > 60) {
            stats_.botHitsDropped++;
            break;
        }
        if (botHits_.size() >= kMaxQueuedEvents)
            botHits_.pop_front();
        botHits_.push_back({c->playerId, c->name, botId,
                            std::min(damage, 1000.0f), headshot,
                            weaponId});
        stats_.botHitsReceived++;
        break;
    }
    default: // ConnectAccept/Snapshot/Event/MapChange/ModList/ModeState
        stats_.packetsDropped++;
        break;
    }
}

void NetServer::SimStep(const physics::World* world) {
    ++tick_;
    for (auto& cp : clients_) {
        Client& c = *cp;
        if (!c.active) continue;
        game::PlayerInput in;
        in.yawDeg = c.controller.s.yawDeg;
        if (c.isLocal) {
            if (hasLocalInput_) {
                in = PrepareInput(localInput_);
                if (time_ - localInputAt_ > 0.5) { // host stopped feeding input
                    in.moveForward = 0; in.moveRight = 0;
                    in.jump = in.sprint = in.slide = in.fire = false;
                }
                in.tick = c.nextLocalInputTick++;
                c.lastAppliedInputTick = in.tick;
                c.lastInput = in;
                c.hasInput = true;
            }
        }
        bool freshInput = false;
        if (!c.isLocal) {
            while (!c.inputQueue.empty() &&
                   c.inputQueue.front().tick <= c.lastAppliedInputTick)
                c.inputQueue.pop_front();
            // Bound input latency: if a burst/jitter backlog builds up,
            // skip the oldest inputs (reconciliation absorbs the jump;
            // their ticks are acked implicitly by the newer applied tick).
            while (c.inputQueue.size() > 6) c.inputQueue.pop_front();
            if (!c.inputQueue.empty()) {
                in = c.inputQueue.front();
                c.inputQueue.pop_front();
                c.lastAppliedInputTick = in.tick;
                c.lastInput = in;
                c.hasInput = true;
                c.staleSteps = 0;
                freshInput = true;
            } else if (c.hasInput) {
                // Stale repeat: held movement/stance continues, one-shot
                // buttons do not re-fire; after 0.5 s movement zeroes so
                // a silent-but-pinging client doesn't run forever.
                in = c.lastInput;
                in.jump = in.slide = in.reload = in.interact = in.fire = false;
                if (++c.staleSteps > kStaleInputSteps) {
                    in.moveForward = 0; in.moveRight = 0; in.sprint = false;
                }
            }
        }
        // Anti-cheat: sanitize/check fresh remote input, then step,
        // then verify the resulting movement. The host local
        // player is trusted. Stale repeats were already validated
        // when fresh (and fire is stripped from them above).
        Vec3 prevPos = c.controller.s.position;
        if (!c.isLocal && freshInput) {
            bool downedOrDead = !c.controller.s.alive ||
                                c.controller.s.downed;
            if (in.weaponId > 63) in.weaponId = 0; // catalog clamp (v5)
            c.weaponId = in.weaponId;
            InputVerdict verdict = c.validator.ValidateInput(
                in, time_, WeaponRpmForCatalogId(c.weaponId),
                downedOrDead);
            if (verdict.clamped) validationStats_.inputsClamped++;
            if (verdict.fireStripped) validationStats_.fireStripped++;
            if (verdict.violation != Violation::None) {
                NoteValidation(c, verdict.violation,
                               verdict.scoreAdded);
                if (CheckValidationKick(c)) continue;
            }
            c.lastInput = in; // stale repeats use the legal version
        }
        // v7: horde SpeedUp (host-set, clamped) in the auth sim.
        c.controller.s.speedScale = c.speedScale;
        c.controller.Step(in, kStepSec, world);
        c.controller.s.entity = c.playerId;
        if (!c.isLocal) {
            MoveVerdict move = c.validator.ValidateMovement(
                prevPos, c.controller.s.position,
                c.controller.s.velocity, kStepSec, time_,
                c.movementExemptNextStep);
            if (move.reverted) validationStats_.teleportsReverted++;
            if (move.clamped) validationStats_.speedClamps++;
            if (move.violation != Violation::None) {
                NoteValidation(c, move.violation, move.scoreAdded);
                CheckValidationKick(c);
            }
        }
        c.movementExemptNextStep = false;
    }
    TickSquads(kStepSec);
}

void NetServer::SendSnapshots() {
    if (PlayerCount() == 0) return;
    ++snapshotCounter_;
    std::vector<EntityState> players;
    for (const auto& c : clients_)
        if (c->active) players.push_back(EntityFrom(*c));
    bool periodicFull = (snapshotCounter_ % kFullSnapshotEvery) == 0;
    bool rosterDue = (snapshotCounter_ % kRosterEvery) == 1;
    for (auto& cp : clients_) {
        Client& c = *cp;
        if (!c.active || c.isLocal) continue;
        Snapshot snap;
        snap.tick = tick_;
        snap.lastInputTick = c.lastAppliedInputTick;
        snap.entities = players;
        // v7 bot bodies: fill the entity budget nearest-first
        // for this client (dead bots in their death window count
        // too, so the fall replicates; far bots wait their turn).
        int botBudget = kMaxSnapshotEntities -
                        int(snap.entities.size());
        if (botBudget > 0 && !botEntities_.empty()) {
            Vec3 at = c.controller.s.position;
            std::vector<const EntityState*> bots;
            bots.reserve(botEntities_.size());
            for (const EntityState& b : botEntities_)
                bots.push_back(&b);
            std::sort(bots.begin(), bots.end(),
                      [&](const EntityState* a, const EntityState* b) {
                          Vec3 da = a->position - at;
                          Vec3 db = b->position - at;
                          return da.Length() < db.Length();
                      });
            int take = std::min(botBudget, int(bots.size()));
            for (int i = 0; i < take; ++i)
                snap.entities.push_back(*bots[size_t(i)]);
            stats_.botEntitiesSent += uint64_t(take);
        }
        const Snapshot* baseline = nullptr;
        if (!periodicFull && c.snapshotsSentToClient > 0 && c.hasAckedBaseline &&
            tick_ >= c.ackedBaseline.tick &&
            tick_ - c.ackedBaseline.tick <= kBaselineMaxAgeTicks)
            baseline = &c.ackedBaseline;
        bool roster = rosterDue || c.snapshotsSentToClient == 0;
        uint32_t seq = SendTo(c, Msg::Snapshot, [&](BitWriter& w) {
            WriteSnapshot(w, snap, baseline);
            w.Bool(roster);
            if (roster) {
                int count = 0;
                for (const auto& o : clients_) if (o->active) ++count;
                w.Bits(uint32_t(count), 7);
                for (const auto& o : clients_) {
                    if (!o->active) continue;
                    w.Bits(o->playerId, 12);
                    w.Bits(uint32_t(o->squadId), 6);
                    w.Bits(uint32_t(o->squadSlot), 3);
                    WriteString(w, o->name);
                }
            }
        });
        if (seq != 0) {
            c.sentSnapshots.push_back({seq, snap});
            while (c.sentSnapshots.size() > 64) c.sentSnapshots.pop_front();
            c.snapshotsSentToClient++;
            stats_.snapshotsSent++;
        }
    }
}

void NetServer::Tick(float dt, const physics::World* world) {
    if (!running_) return;
    dt = ClampDt(dt);
    time_ += dt;
    uint8_t buf[kRecvBufferBytes];
    for (int i = 0; i < kMaxPacketsPerTick; ++i) {
        Address from;
        int n = socket_.Recv(from, buf, sizeof(buf));
        if (n <= 0) break;
        HandlePacket(from, buf, size_t(n));
    }
    for (auto& c : clients_) {
        if (c->active && !c->isLocal &&
            time_ - c->lastPacketAt > timeoutSec_) {
            DetachPlayer(*c); // resumable for the grace period
            RemovePlayer(*c, "timed out", true);
        }
    }
    detached_.erase(
        std::remove_if(detached_.begin(), detached_.end(),
                       [&](const Detached& d) {
                           return time_ > d.expiresAt;
                       }),
        detached_.end());
    // MapChange is resent until acked (UDP; a rotation must not
    // strand a client on the old map).
    if (mapInfo_.Valid())
        for (auto& c : clients_)
            if (c->active && !c->isLocal &&
                c->ackedMapGeneration < mapInfo_.generation &&
                time_ - c->lastMapSentAt >= 0.5)
                SendMapChange(*c);
    // ModeState resend (1 Hz): a lost snapshot or a joiner whose
    // first copy raced the handshake heals within a second.
    if (!modeState_.empty() && time_ - lastModeStateSentAt_ >= 1.0) {
        lastModeStateSentAt_ = time_;
        for (auto& c : clients_)
            if (c->active && !c->isLocal) SendModeState(*c);
    }
    unknownSources_.erase(
        std::remove_if(unknownSources_.begin(), unknownSources_.end(),
                       [&](const UnknownSource& u) {
                           return time_ - u.lastSeen > 30.0;
                       }),
        unknownSources_.end());
    accumulator_ += dt;
    int steps = 0;
    while (accumulator_ >= kStepSec && steps < 5) {
        SimStep(world);
        accumulator_ -= kStepSec;
        ++steps;
    }
    if (accumulator_ >= kStepSec) accumulator_ = 0; // drop hitch backlog
    snapshotAccumulator_ += dt;
    const double snapshotInterval = 1.0 / double(kSnapshotRate);
    if (snapshotAccumulator_ >= snapshotInterval - 1e-9) {
        // Subtract, don't reset: resetting would degrade 20 Hz to
        // 15 Hz at a 30 fps frame rate. Cap the remainder so a hitch
        // doesn't burst catch-up snapshots on following frames.
        snapshotAccumulator_ = std::min(snapshotAccumulator_ - snapshotInterval,
                                        snapshotInterval * 0.5);
        SendSnapshots();
    }
    for (auto& c : clients_) {
        if (!c->active || c->isLocal) continue;
        if (time_ - c->lastPingAt >= 1.0) {
            c->lastPingAt = time_;
            uint32_t id = ++c->pingId;
            uint32_t timeMs = uint32_t(time_ * 1000.0);
            SendTo(*c, Msg::Ping, [&](BitWriter& w) { w.U32(id); w.U32(timeMs); });
        }
    }
}

EntityState NetServer::EntityFrom(const Client& c) const {
    EntityState e;
    e.id = c.playerId;
    e.position = c.controller.s.position;
    e.velocity = c.controller.s.velocity;
    e.yawDeg = c.controller.s.yawDeg;
    e.pitchDeg = c.controller.s.pitchDeg;
    e.stance = uint8_t(c.controller.s.stance);
    e.moveState = uint8_t(c.controller.s.move);
    e.health = c.controller.s.health;
    e.alive = c.controller.s.alive;
    e.weaponId = c.weaponId;
    e.squadId = uint8_t(c.squadId);
    e.squadSlot = uint8_t(c.squadSlot);
    return e;
}

std::vector<EntityState> NetServer::Entities() const {
    // Players + replicated bot bodies (wire ids), uncapped:
    // SendSnapshots applies the per-client relevance budget.
    std::vector<EntityState> out;
    for (const auto& c : clients_)
        if (c->active) out.push_back(EntityFrom(*c));
    out.insert(out.end(), botEntities_.begin(), botEntities_.end());
    return out;
}

void NetServer::SetBotEntities(std::vector<EntityState> bots) {
    if (bots.size() > kMaxBotEntities)
        bots.resize(kMaxBotEntities);
    for (BotWireSlot& slot : botWireSlots_) slot.present = false;
    botEntities_.clear();
    botEntities_.reserve(bots.size());
    for (EntityState& bot : bots) {
        uint32_t key = bot.id;
        if (key == 0) continue; // host key required
        BotWireSlot* slot = nullptr;
        for (BotWireSlot& cand : botWireSlots_)
            if (cand.key == key) { slot = &cand; break; }
        if (!slot) {
            // Allocate a wire id, recycling the stalest absent
            // slot when the 2048-id space is somehow exhausted.
            uint32_t wireId = 0;
            for (int tries = 0; tries < 4096 - int(kBotEntityIdBase);
                 ++tries) {
                uint32_t cand = nextBotWireId_;
                nextBotWireId_ = nextBotWireId_ >= 4095
                                     ? kBotEntityIdBase
                                     : nextBotWireId_ + 1;
                bool used = false;
                for (const BotWireSlot& o : botWireSlots_)
                    if (o.wireId == cand) used = true;
                if (!used) { wireId = cand; break; }
            }
            if (wireId == 0) {
                BotWireSlot* stalest = nullptr;
                for (BotWireSlot& cand : botWireSlots_)
                    if (!cand.present &&
                        (!stalest ||
                         cand.lastSeenAt < stalest->lastSeenAt))
                        stalest = &cand;
                if (!stalest) continue; // all ids live: drop bot
                slot = stalest;
                slot->key = key;
            } else {
                botWireSlots_.push_back(
                    {key, wireId, time_, true});
                slot = &botWireSlots_.back();
            }
        }
        slot->present = true;
        slot->lastSeenAt = time_;
        bot.id = slot->wireId;
        bot.kind = EntityKind::Bot;
        bot.health = std::max(0.0f, bot.health);
        bot.maxHealth = std::max(1.0f, bot.maxHealth);
        if (!bot.alive) bot.health = 0.0f;
        bot.squadId = uint8_t(std::min<int>(bot.squadId, 63));
        bot.squadSlot = uint8_t(std::min<int>(bot.squadSlot, 7));
        botEntities_.push_back(bot);
    }
    // Forget mappings absent for a while (id reuse is then safe:
    // no client still interpolates that body).
    botWireSlots_.erase(
        std::remove_if(botWireSlots_.begin(), botWireSlots_.end(),
                       [&](const BotWireSlot& slot) {
                           return !slot.present &&
                                  time_ - slot.lastSeenAt > 10.0;
                       }),
        botWireSlots_.end());
}
uint32_t NetServer::BotKeyForWireId(uint32_t wireId) const {
    for (const BotWireSlot& slot : botWireSlots_)
        if (slot.wireId == wireId && slot.present)
            return slot.key;
    return 0;
}
bool NetServer::PollBotHit(BotHitEvent& out) {
    if (botHits_.empty()) return false;
    out = botHits_.front();
    botHits_.pop_front();
    return true;
}
void NetServer::SetPlayerSpeedScale(uint32_t playerId, float scale) {
    if (Client* c = FindById(playerId))
        c->speedScale = Clamp(scale, 0.5f, 2.0f);
}
void NetServer::HealPlayer(uint32_t playerId, float amount) {
    Client* c = FindById(playerId);
    if (!c || amount <= 0.0f || !c->controller.s.alive ||
        c->controller.s.downed)
        return;
    c->controller.s.health =
        std::min(100.0f, c->controller.s.health + amount);
}
void NetServer::SetPlayerDamageScale(uint32_t playerId,
                                     float scale) {
    if (Client* c = FindById(playerId))
        c->damageScale = Clamp(scale, 0.1f, 1.0f);
}
std::vector<NetPlayerInfo> NetServer::Players() const {
    std::vector<NetPlayerInfo> out;
    for (const auto& c : clients_) {
        if (!c->active) continue;
        NetPlayerInfo info;
        info.id = c->playerId;
        info.name = c->name;
        info.address = c->address;
        info.rttMs = c->conn.rttMs;
        info.isLocal = c->isLocal;
        info.state = EntityFrom(*c);
        info.hasState = true;
        info.squadId = c->squadId;
        info.squadSlot = c->squadSlot;
        info.downed = c->controller.s.alive &&
                      c->controller.s.downed;
        info.validationScore = c->validator.Score(time_);
        info.violations = c->validator.Stats().violations;
        out.push_back(std::move(info));
    }
    return out;
}
bool NetServer::PlayerState(uint32_t playerId, EntityState& out) const {
    const Client* c = FindById(playerId);
    if (!c) return false;
    out = EntityFrom(*c);
    return true;
}
bool NetServer::PollEvent(NetEvent& out) {
    if (events_.empty()) return false;
    out = events_.front();
    events_.pop_front();
    return true;
}

uint32_t NetServer::AddLocalPlayer(const std::string& name) {
    if (!running_ || localPlayerId_ != 0) return 0;
    Client* slot = AllocSlot();
    if (!slot) return 0;
    std::vector<std::string> taken;
    for (const auto& other : clients_)
        if (other->active) taken.push_back(other->name);
    NameVerdict verdict =
        ValidatePlayerName(name, validationCfg_, taken);
    AddPlayer(*slot, verdict.ok ? verdict.name : "PLAYER", true);
    localPlayerId_ = slot->playerId;
    return localPlayerId_;
}
void NetServer::RemoveLocalPlayer() {
    Client* c = FindById(localPlayerId_);
    if (c && c->isLocal) RemovePlayer(*c, "left", false);
}
void NetServer::SetLocalInput(const game::PlayerInput& input) {
    localInput_ = input;
    hasLocalInput_ = true;
    localInputAt_ = time_;
}
void NetServer::KickPlayer(uint32_t playerId, const std::string& reason) {
    Client* c = FindById(playerId);
    if (c) RemovePlayer(*c, Sanitize(reason, 64, "kicked"), true);
}
void NetServer::RespawnPlayer(uint32_t playerId) {
    Client* c = FindById(playerId);
    if (!c) return;
    SpawnPoint spawn = NextSpawn(c->slot, c->playerId);
    c->controller.Spawn(spawn.position, spawn.yawDeg);
    c->controller.s.entity = c->playerId;
    c->validator.ResetMovementHistory();
    c->movementExemptNextStep = true;
    c->bleedoutRemaining = 0.0f;
    c->reviveTargetId = 0;
    c->reviveProgress = 0.0f;
}
void NetServer::DamagePlayer(uint32_t playerId, float amount) {
    Client* c = FindById(playerId);
    if (!c || amount <= 0.0f || !c->controller.s.alive) return;
    if (c->controller.s.downed) {
        // Finishing damage shortens the bleedout clock.
        c->bleedoutRemaining -= amount * 0.4f;
        if (c->bleedoutRemaining <= 0.0f) KillClient(*c);
        return;
    }
    c->controller.ApplyDamage(amount * c->damageScale);
    if (c->controller.s.health <= 0.0f) {
        if (HasLivingSquadmate(*c)) {
            c->controller.s.downed = true;
            c->controller.s.move = game::MoveState::Downed;
            c->bleedoutRemaining = squadCfg_.bleedoutSec;
            Log(LogLevel::Info,
                "[net] player %u '%s' downed (squad %d)",
                c->playerId, c->name.c_str(), c->squadId);
        } else {
            KillClient(*c);
        }
    }
}
void NetServer::SetPlayerWeapon(uint32_t playerId, uint16_t weaponId) {
    Client* c = FindById(playerId);
    if (c) c->weaponId = weaponId;
}
void NetServer::BroadcastChat(const std::string& text) {
    std::string clean = SanitizeChat(text);
    if (clean.empty() || !running_) return;
    EmitEvent({NetEvent::Type::ServerMessage, 0, "SERVER", clean}, nullptr);
}

int NetServer::DetachedCount() const {
    return int(detached_.size());
}
uint32_t NetServer::SetMapInfo(std::string name, bool terrain,
                               uint32_t terrainSeed, uint8_t biome,
                               float sizeMeters) {
    mapInfo_.name = Sanitize(name, 128, "mp_lobby");
    mapInfo_.terrain = terrain;
    mapInfo_.terrainSeed = terrain ? terrainSeed : 0;
    mapInfo_.biome = biome <= 2 ? biome : 0;
    mapInfo_.sizeMeters =
        sizeMeters >= 0.0f && sizeMeters <= 10000.0f ? sizeMeters
                                                     : 0.0f;
    if (++mapInfo_.generation == 0) mapInfo_.generation = 1;
    Log(LogLevel::Info, "[net] map generation %u: %s%s seed %u",
        mapInfo_.generation, mapInfo_.name.c_str(),
        terrain ? " (terrain)" : "", mapInfo_.terrainSeed);
    if (!running_) return mapInfo_.generation;
    for (auto& cp : clients_) {
        Client& c = *cp;
        if (!c.active) continue;
        // Old-map delta baselines are meaningless now; the next
        // snapshot to each client must be full.
        c.hasAckedBaseline = false;
        c.sentSnapshots.clear();
        if (!c.isLocal) SendMapChange(c);
    }
    NetEvent ev{NetEvent::Type::MapChanged, 0, "SERVER",
                mapInfo_.name};
    if (events_.size() >= kMaxQueuedEvents) events_.pop_front();
    events_.push_back(ev);
    if (onEvent) onEvent(ev);
    return mapInfo_.generation;
}
void NetServer::SendMapChange(Client& c) {
    if (!mapInfo_.Valid() || c.isLocal) return;
    c.lastMapSentAt = time_;
    if (SendTo(c, Msg::MapChange,
               [&](BitWriter& w) { WriteMapInfo(w, mapInfo_); }))
        stats_.mapChangesSent++;
}
void NetServer::SetModSyncList(mods::ModSyncList list) {
    if (list.entries.size() > kMaxModSyncEntries) {
        Log(LogLevel::Warning,
            "[net] host mod list truncated to %zu entries for the "
            "wire (%zu loaded)",
            kMaxModSyncEntries, list.entries.size());
        list.entries.resize(kMaxModSyncEntries);
    }
    bool changed = list != modSync_;
    modSync_ = std::move(list);
    if (!changed || !running_) return;
    Log(LogLevel::Info, "[net] host mods: %s",
        modSync_.empty() ? "none" : modSync_.Summary().c_str());
    for (auto& cp : clients_) {
        Client& c = *cp;
        if (!c.active || c.isLocal) continue;
        if (SendTo(c, Msg::ModList, [&](BitWriter& w) {
                WriteModSyncList(w, modSync_);
            }))
            stats_.modListsSent++;
    }
}
void NetServer::SendModeState(Client& c) {
    if (c.isLocal) return;
    std::string state = modeState_;
    if (SendTo(c, Msg::ModeState, [&](BitWriter& w) {
            WriteLongString(w, state, kMaxModeStateBytes);
        }))
        stats_.modeStatesSent++;
}
void NetServer::SetModeState(std::string state) {
    state = SanitizeModeText(state, kMaxModeStateBytes);
    if (state == modeState_) return; // 1 Hz resend covers loss
    modeState_ = std::move(state);
    lastModeStateSentAt_ = time_;
    if (!running_) return;
    for (auto& cp : clients_) {
        Client& c = *cp;
        if (c.active && !c.isLocal) SendModeState(c);
    }
}
bool NetServer::PollModeAction(ModeAction& out) {
    if (modeActions_.empty()) return false;
    out = modeActions_.front();
    modeActions_.pop_front();
    return true;
}
void NetServer::DetachPlayer(Client& c) {
    if (c.isLocal || c.resumeToken == 0 || resumeGraceSec_ <= 0.0f)
        return;
    Detached d;
    d.playerId = c.playerId;
    d.resumeToken = c.resumeToken;
    d.name = c.name;
    d.controller = c.controller;
    d.weaponId = c.weaponId;
    d.squadId = c.squadId;
    d.squadSlot = c.squadSlot;
    d.expiresAt = time_ + resumeGraceSec_;
    detached_.erase(
        std::remove_if(detached_.begin(), detached_.end(),
                       [&](const Detached& o) {
                           return o.playerId == d.playerId;
                       }),
        detached_.end());
    detached_.push_back(std::move(d));
    Log(LogLevel::Info,
        "[net] player %u '%s' detached, resumable for %.0f s",
        c.playerId, c.name.c_str(), double(resumeGraceSec_));
}
bool NetServer::RestoreDetached(Client& c, const Detached& d) {
    c.active = true;
    c.isLocal = false;
    c.playerId = d.playerId;
    c.name = d.name;
    c.controller = d.controller;
    c.controller.s.entity = c.playerId;
    c.weaponId = d.weaponId;
    c.squadId = d.squadId;
    c.squadSlot = d.squadSlot;
    c.conn = Connection{};
    c.conn.sequence = 1;
    c.lastPacketAt = time_;
    c.lastPingAt = time_;
    c.lastChatAt = -1e9;
    c.inputQueue.clear();
    c.hasInput = false;
    c.lastAppliedInputTick = 0; // client input ticks restart at 1
    c.staleSteps = 0;
    c.sentSnapshots.clear();
    c.hasAckedBaseline = false;
    c.ackedBaselineSeq = 0;
    c.snapshotsSentToClient = 0;
    c.ackedMapGeneration = 0;
    c.lastMapSentAt = -1e9;
    c.hasPing = false;
    c.validator.Configure(validationCfg_, time_);
    c.validator.Reset(time_);
    c.validationWarned = false;
    c.movementExemptNextStep = true;
    // Bleedout/revive channels do not survive a disconnect; a
    // downed body stays downed with a fresh bleedout clock.
    // The old squad slot may have been taken while detached.
    for (const auto& other : clients_)
        if (other->active && other.get() != &c &&
            other->squadId == c.squadId &&
            other->squadSlot == c.squadSlot) {
            AssignSquad(c);
            break;
        }
    c.bleedoutRemaining =
        c.controller.s.downed ? squadCfg_.bleedoutSec : 0.0f;
    c.reviveTargetId = 0;
    c.reviveProgress = 0.0f;
    return true;
}

void NetServer::PlaceLocalPing(game::PingKind kind, Vec3 position) {
    Client* c = FindById(localPlayerId_);
    if (!c || !c->isLocal) return;
    if (time_ - c->lastSquadPingAt < squadCfg_.pingRateLimitSec) return;
    c->lastSquadPingAt = time_;
    game::SquadPing ping;
    ping.ownerId = c->playerId;
    ping.slot = c->squadSlot;
    ping.kind = kind;
    ping.position = position;
    ping.life = squadCfg_.pingLifeSec;
    c->hasPing = true;
    c->ping = ping;
    RelayPing(*c, ping);
}
void NetServer::ClearLocalPing() {
    Client* c = FindById(localPlayerId_);
    if (!c || !c->isLocal || !c->hasPing) return;
    game::SquadPing ping = c->ping;
    ping.cleared = true;
    c->hasPing = false;
    RelayPing(*c, ping);
}
bool NetServer::PollSquadPing(game::SquadPing& out) {
    if (squadPings_.empty()) return false;
    out = squadPings_.front();
    squadPings_.pop_front();
    return true;
}
void NetServer::SendLocalVoice(const audio::VoicePacket& packet) {
    Client* c = FindById(localPlayerId_);
    if (!c || !c->isLocal) return;
    if (packet.payload.size() > audio::kVoiceMaxPayload) return;
    audio::VoicePacket stamped = packet;
    stamped.senderId = c->playerId;
    RelayVoice(*c, stamped);
}
bool NetServer::PollVoicePacket(audio::VoicePacket& out) {
    if (voicePackets_.empty()) return false;
    out = voicePackets_.front();
    voicePackets_.pop_front();
    return true;
}
int NetServer::LocalSquadId() const {
    const Client* c = FindById(localPlayerId_);
    return c ? c->squadId : 0;
}
int NetServer::LocalSquadSlot() const {
    const Client* c = FindById(localPlayerId_);
    return c ? c->squadSlot : 7;
}

// ================================================================ client
NetClient::NetClient() = default;
NetClient::~NetClient() { Disconnect(); }

bool NetClient::Connect(const std::string& host, uint16_t port,
                        const std::string& name, std::string& error) {
    // Rejoining the same server after a drop (not an explicit
    // Disconnect, which clears the token) resumes the old session.
    bool sameTarget = host_ == host && serverAddr_.port == port &&
                      name_ == SanitizeName(name);
    bool wasLive = state_ == ClientState::Connecting ||
                   state_ == ClientState::Connected;
    uint32_t savedToken = sameTarget && !wasLive ? resumeToken_ : 0;
    uint32_t savedId = savedToken ? resumePlayerId_ : 0;
    if (wasLive) Disconnect();
    error.clear();
    Address addr;
    if (!Address::Parse(host, port, addr) || addr.ipv4 == 0) {
        error = "could not resolve host '" + host + "'";
        state_ = ClientState::Failed;
        failReason_ = error;
        return false;
    }
    host_ = host;
    serverAddr_ = addr;
    name_ = SanitizeName(name);
    resumeToken_ = savedToken;
    resumePlayerId_ = savedId;
    reconnecting_ = savedToken != 0;
    stats_ = NetStats{};
    if (reconnecting_) stats_.reconnects++;
    return BeginConnect(error);
}

bool NetClient::Reconnect(std::string& error) {
    error.clear();
    if (state_ == ClientState::Connected) return true;
    if (state_ == ClientState::Connecting && reconnecting_)
        return true;
    if (host_.empty() || resumeToken_ == 0) {
        error = "nothing to resume (no server/token)";
        return false;
    }
    reconnecting_ = true;
    stats_.reconnects++;
    return BeginConnect(error);
}

bool NetClient::BeginConnect(std::string& error) {
    socket_.Close();
    if (!socket_.Open(0, error)) {
        state_ = ClientState::Failed;
        failReason_ = error;
        reconnecting_ = false;
        return false;
    }
    socket_.SetBuffers(256 * 1024, 256 * 1024);
    serverName_.clear();
    nonce_ = MakeNonce(socket_.LocalPort());
    localPlayerId_ = 0;
    conn_ = Connection{};
    conn_.sequence = 1;
    time_ = 0;
    connectStartedAt_ = 0;
    lastConnectSentAt_ = -1e9;
    lastPacketAt_ = 0;
    lastPingAt_ = -1e9;
    pingId_ = 0;
    inputAccumulator_ = 0;
    nextInputTick_ = 1; // server resets its input tick on resume
    inputHistory_.clear();
    sentInputs_.clear();
    hasSnapshot_ = false;
    hasPrevious_ = false;
    latest_ = Snapshot{};
    previous_ = Snapshot{};
    history_.clear();
    float renderDelay = interpolator_.renderDelaySec;
    interpolator_ = Interpolator{};
    interpolator_.renderDelaySec = renderDelay;
    roster_.clear();
    localSquadId_ = 0;
    localSquadSlot_ = 7;
    if (!reconnecting_) {
        events_.clear();
        mapInfo_ = MapInfo{};
        mapChanges_.clear();
    }
    squadPings_.clear();
    voicePackets_.clear();
    if (!reconnecting_) {
        modeState_.clear();
        modeStateChanges_.clear();
    }
    failReason_.clear();
    state_ = ClientState::Connecting;
    Log(LogLevel::Info, "[net] %sconnecting to %s as '%s'",
        reconnecting_ ? "re" : "",
        serverAddr_.ToString().c_str(), name_.c_str());
    return true;
}

void NetClient::Disconnect() {
    if (socket_.IsOpen() &&
        (state_ == ClientState::Connecting ||
         state_ == ClientState::Connected)) {
        // Two copies: UDP, and this is the last thing we send.
        for (int i = 0; i < 2; ++i)
            SendPacket(Msg::Disconnect,
                       [](BitWriter& w) { WriteString(w, "left"); });
    }
    socket_.Close();
    if (state_ != ClientState::Failed)
        state_ = ClientState::Disconnected;
    localPlayerId_ = 0;
    // Explicit leave: the session is not resumable (server drops
    // it on the Disconnect above, and we forget the token).
    resumeToken_ = 0;
    resumePlayerId_ = 0;
    reconnecting_ = false;
}

void NetClient::Fail(const std::string& reason) {
    state_ = ClientState::Failed;
    failReason_ = reason;
    reconnecting_ = false; // token kept: Reconnect() may still work
    socket_.Close();
    Log(LogLevel::Warning, "[net] connection failed: %s",
        reason.c_str());
}

void NetClient::OnMapInfo(const MapInfo& info) {
    if (!info.Valid()) return;
    // Always ack, even a duplicate: the ack is what stops the
    // server resending. Only a new generation queues a load.
    SendPacket(Msg::MapChangeAck,
               [&](BitWriter& w) { w.U32(info.generation); });
    if (mapInfo_.Valid() && info.generation <= mapInfo_.generation)
        return;
    mapInfo_ = info;
    mapChanges_.push_back(info);
    stats_.mapChangesReceived++;
    // Positions from the old map are meaningless on the new one.
    hasSnapshot_ = false;
    hasPrevious_ = false;
    history_.clear();
    float renderDelay = interpolator_.renderDelaySec;
    interpolator_ = Interpolator{};
    interpolator_.renderDelaySec = renderDelay;
    Log(LogLevel::Info, "[net] map change gen %u: %s%s seed %u",
        info.generation, info.name.c_str(),
        info.terrain ? " (terrain)" : "", info.terrainSeed);
    QueueEvent({NetEvent::Type::MapChanged, 0, serverName_,
                info.name});
}
bool NetClient::PollMapChange(MapInfo& out) {
    if (mapChanges_.empty()) return false;
    out = mapChanges_.front();
    mapChanges_.pop_front();
    return true;
}

void NetClient::OnModSyncList(const mods::ModSyncList& list) {
    if (hasHostMods_ && list == hostMods_) return; // duplicate
    hostMods_ = list;
    hasHostMods_ = true;
    modListChanges_.push_back(list);
    stats_.modListsReceived++;
    modSyncReport_ = mods::CompareModSync(hostMods_, localMods_);
    if (modSyncReport_.match) {
        Log(LogLevel::Info, "[net] mods in sync with host (%s)",
            hostMods_.empty() ? "unmodded"
                              : hostMods_.Summary().c_str());
        QueueEvent({NetEvent::Type::ModListReceived, 0, serverName_,
                    hostMods_.empty()
                        ? std::string("Host runs no mods")
                        : "Mods in sync: " + hostMods_.Summary()});
    } else {
        std::string warning = modSyncReport_.WarningText(hostMods_);
        Log(LogLevel::Warning, "[net] %s", warning.c_str());
        QueueEvent({NetEvent::Type::ModListReceived, 0, serverName_,
                    warning});
    }
}
bool NetClient::PollModList(mods::ModSyncList& out) {
    if (modListChanges_.empty()) return false;
    out = modListChanges_.front();
    modListChanges_.pop_front();
    return true;
}
void NetClient::OnModeState(std::string state) {
    if (state == modeState_) return; // 1 Hz resend dedupe
    modeState_ = state;
    if (modeStateChanges_.size() >= 64) modeStateChanges_.pop_front();
    modeStateChanges_.push_back(state);
    stats_.modeStatesReceived++;
    QueueEvent({NetEvent::Type::ModeStateReceived, 0, serverName_,
                state});
}
bool NetClient::PollModeState(std::string& out) {
    if (modeStateChanges_.empty()) return false;
    out = modeStateChanges_.front();
    modeStateChanges_.pop_front();
    return true;
}
void NetClient::SendModeAction(const std::string& text) {
    if (state_ != ClientState::Connected) return;
    std::string clean = SanitizeModeText(text, kMaxModeActionBytes);
    if (clean.empty()) return;
    SendPacket(Msg::ModeAction, [&](BitWriter& w) {
        WriteLongString(w, clean, kMaxModeActionBytes);
    });
    stats_.modeActionsSent++;
}

void NetClient::SendBotHit(uint32_t botId, float damage,
                           bool headshot, uint16_t weaponId) {
    if (state_ != ClientState::Connected) return;
    if (botId < kBotEntityIdBase || botId > 4095 ||
        damage <= 0.0f)
        return;
    float dmg = std::min(damage, 1000.0f);
    SendPacket(Msg::BotHit, [&](BitWriter& w) {
        w.Bits(botId, 12);
        w.Quant(dmg, 0.0f, 1000.0f, 12);
        w.Bool(headshot);
        w.Bits(weaponId, 6);
    });
    stats_.botHitsSent++;
}
std::vector<EntityState> NetClient::BotEntities() const {
    std::vector<EntityState> out;
    if (!hasSnapshot_) return out;
    for (const EntityState& e : latest_.entities)
        if (e.IsBot()) out.push_back(e);
    return out;
}

void NetClient::SendPacket(Msg type,
                           const std::function<void(BitWriter&)>& writePayload) {
    BuildAndSend(socket_, serverAddr_, conn_, type, writePayload, stats_);
}

void NetClient::QueueEvent(const NetEvent& ev) {
    if (events_.size() >= kMaxQueuedEvents) events_.pop_front();
    events_.push_back(ev);
    if (onEvent) onEvent(ev);
}
bool NetClient::PollEvent(NetEvent& out) {
    if (events_.empty()) return false;
    out = events_.front();
    events_.pop_front();
    return true;
}

void NetClient::EmitInput(const game::PlayerInput& sampled) {
    game::PlayerInput in = PrepareInput(sampled);
    in.tick = nextInputTick_++;
    inputHistory_.push_back(in);
    while (inputHistory_.size() > size_t(kInputRedundancy)) inputHistory_.pop_front();
    sentInputs_.push_back(in);
    while (sentInputs_.size() > 240) sentInputs_.pop_front();
    SendPacket(Msg::Input, [&](BitWriter& w) {
        w.Bits(uint32_t(inputHistory_.size()), 4);
        for (const auto& h : inputHistory_) WriteInput(w, h);
    });
}
std::vector<game::PlayerInput> NetClient::DrainSentInputs() {
    std::vector<game::PlayerInput> out(sentInputs_.begin(), sentInputs_.end());
    sentInputs_.clear();
    return out;
}
void NetClient::SendChat(const std::string& text) {
    if (state_ != ClientState::Connected) return;
    std::string clean = SanitizeChat(text);
    if (clean.empty()) return;
    SendPacket(Msg::Chat, [&](BitWriter& w) { WriteString(w, clean); });
}
void NetClient::SendSquadPing(game::PingKind kind, Vec3 position) {
    if (state_ != ClientState::Connected) return;
    game::SquadPing ping;
    ping.ownerId = localPlayerId_;
    ping.slot = localSquadSlot_;
    ping.kind = kind;
    ping.position = position;
    SendPacket(Msg::SquadPing,
               [&](BitWriter& w) { WritePingPayload(w, ping); });
}
void NetClient::ClearSquadPing() {
    if (state_ != ClientState::Connected) return;
    game::SquadPing ping;
    ping.ownerId = localPlayerId_;
    ping.slot = localSquadSlot_;
    ping.cleared = true;
    SendPacket(Msg::SquadPing,
               [&](BitWriter& w) { WritePingPayload(w, ping); });
}
bool NetClient::PollSquadPing(game::SquadPing& out) {
    if (squadPings_.empty()) return false;
    out = squadPings_.front();
    squadPings_.pop_front();
    return true;
}
void NetClient::SendVoicePacket(const audio::VoicePacket& packet) {
    if (state_ != ClientState::Connected) return;
    if (packet.payload.size() > audio::kVoiceMaxPayload) return;
    audio::VoicePacket stamped = packet;
    stamped.senderId = localPlayerId_;
    SendPacket(Msg::Voice, [&](BitWriter& w) {
        WriteVoicePayload(w, stamped);
    });
}
bool NetClient::PollVoicePacket(audio::VoicePacket& out) {
    if (voicePackets_.empty()) return false;
    out = voicePackets_.front();
    voicePackets_.pop_front();
    return true;
}

void NetClient::Tick(float dt) { TickInternal(dt, nullptr); }
void NetClient::Tick(float dt, const game::PlayerInput& input) {
    TickInternal(dt, &input);
}

void NetClient::TickInternal(float dt, const game::PlayerInput* input) {
    if (state_ == ClientState::Disconnected || state_ == ClientState::Failed)
        return;
    dt = ClampDt(dt);
    time_ += dt;
    uint8_t buf[kRecvBufferBytes];
    for (int i = 0; i < kMaxPacketsPerTick; ++i) {
        Address from;
        int n = socket_.Recv(from, buf, sizeof(buf));
        if (n <= 0) break;
        HandlePacket(from, buf, size_t(n));
        if (state_ == ClientState::Disconnected || state_ == ClientState::Failed)
            return;
    }
    if (state_ == ClientState::Connecting) {
        float timeout = reconnecting_ ? reconnectWindowSec_
                                      : handshakeTimeoutSec_;
        if (time_ - connectStartedAt_ > timeout) {
            Fail(reconnecting_
                     ? "reconnect timed out (server gone?)"
                     : "connection timed out (no reply from host)");
            return;
        }
        if (time_ - lastConnectSentAt_ >= 0.5) {
            lastConnectSentAt_ = time_;
            SendPacket(Msg::Connect, [&](BitWriter& w) {
                w.U32(nonce_);
                WriteString(w, name_);
                w.U32(resumeToken_);
                w.Bits(resumePlayerId_, 12);
            });
        }
        return;
    }
    // Connected.
    if (time_ - lastPacketAt_ > serverTimeoutSec_) {
        if (autoReconnect_ && resumeToken_ != 0) {
            Log(LogLevel::Warning,
                "[net] server silent for %.0f s, reconnecting "
                "(resume player %u)",
                double(serverTimeoutSec_), resumePlayerId_);
            reconnecting_ = true;
            stats_.reconnects++;
            std::string error;
            if (!BeginConnect(error)) Fail(error);
            return;
        }
        Fail("connection to server timed out");
        return;
    }
    if (input) {
        inputAccumulator_ += dt;
        int emitted = 0;
        while (inputAccumulator_ >= kStepSec && emitted < 4) {
            EmitInput(*input);
            inputAccumulator_ -= kStepSec;
            ++emitted;
        }
        if (inputAccumulator_ >= kStepSec) inputAccumulator_ = 0;
    }
    if (time_ - lastPingAt_ >= 1.0) {
        lastPingAt_ = time_;
        uint32_t id = ++pingId_;
        uint32_t timeMs = uint32_t(time_ * 1000.0);
        SendPacket(Msg::Ping, [&](BitWriter& w) { w.U32(id); w.U32(timeMs); });
    }
}

void NetClient::HandlePacket(const Address& from, const uint8_t* data, size_t size) {
    stats_.packetsReceived++;
    stats_.bytesReceived += size;
    PacketHeader hdr;
    BitReader r{nullptr, 0};
    if (!ParsePacket(data, size, hdr, r) || from != serverAddr_) {
        stats_.packetsDropped++;
        return;
    }
    switch (hdr.type) {
    case Msg::ConnectAccept: {
        uint32_t playerId = r.Bits(12);
        uint32_t nonce = r.U32();
        (void)r.U32();              // server tick
        (void)r.Bits(8);            // tick rate
        (void)r.Bits(8);            // snapshot rate
        (void)r.Bits(8);            // max players
        int squadId = int(r.Bits(6));
        int squadSlot = int(r.Bits(3));
        Vec3 spawnPos = r.Vec3Q(4096.0f, 18);
        float spawnYaw = r.Quant(-180.0f, 180.0f, 12);
        std::string serverName;
        if (!ReadString(r, serverName) || playerId == 0) {
            stats_.packetsDropped++;
            return;
        }
        bool resumed = r.Bool();
        uint32_t newToken = r.U32();
        bool hasMap = r.Bool();
        MapInfo map;
        if (hasMap && !ReadMapInfo(r, map)) {
            stats_.packetsDropped++;
            return;
        }
        mods::ModSyncList hostMods;
        if (!ReadModSyncList(r, hostMods)) {
            stats_.packetsDropped++;
            return;
        }
        if (!r.ok) { stats_.packetsDropped++; return; }
        if (nonce != nonce_) { stats_.packetsDropped++; return; } // stale attempt
        RecordReceived(conn_, hdr.sequence, time_);
        lastPacketAt_ = time_;
        if (state_ == ClientState::Connecting) {
            state_ = ClientState::Connected;
            localPlayerId_ = playerId;
            spawn_ = {spawnPos, spawnYaw};
            serverName_ = serverName;
            localSquadId_ = squadId;
            localSquadSlot_ = squadSlot;
            lastPingAt_ = -1e9; // ping immediately for an RTT reading
            roster_.push_back({playerId, name_, squadId, squadSlot});
            resumeToken_ = newToken;
            resumePlayerId_ = playerId;
            bool wasReconnecting = reconnecting_;
            reconnecting_ = false;
            // A fresh session (resume refused/expired, server
            // restarted) may carry a lower map generation than
            // the one we remember: forget it so the accept's map
            // always queues a load.
            if (!resumed) {
                mapInfo_ = MapInfo{};
                mapChanges_.clear();
                modeState_.clear();
                modeStateChanges_.clear();
            }
            Log(LogLevel::Info,
                "[net] %sconnected to '%s' as player %u%s",
                wasReconnecting ? "re" : "", serverName_.c_str(),
                playerId, resumed ? " (session resumed)" : "");
            QueueEvent({NetEvent::Type::ServerMessage, 0, serverName_,
                        std::string(resumed ? "Reconnected to "
                                            : "Connected to ") +
                            serverName_});
            if (hasMap) OnMapInfo(map);
            OnModSyncList(hostMods);
        } else if (state_ == ClientState::Connected && playerId != localPlayerId_) {
            // Server replaced our session (e.g. it restarted): adopt the
            // new identity, drop state tied to the old one.
            localPlayerId_ = playerId;
            spawn_ = {spawnPos, spawnYaw};
            serverName_ = serverName;
            localSquadId_ = squadId;
            localSquadSlot_ = squadSlot;
            hasSnapshot_ = false;
            hasPrevious_ = false;
            history_.clear();
            float renderDelay = interpolator_.renderDelaySec;
            interpolator_ = Interpolator{};
            interpolator_.renderDelaySec = renderDelay;
            roster_.clear();
            roster_.push_back({playerId, name_, squadId, squadSlot});
            resumeToken_ = newToken;
            resumePlayerId_ = playerId;
            mapInfo_ = MapInfo{};
            mapChanges_.clear();
            modeState_.clear();
            modeStateChanges_.clear();
            hasHostMods_ = false; // new session: re-warn if needed
            if (hasMap) OnMapInfo(map);
            OnModSyncList(hostMods);
        }
        break;
    }
    case Msg::ModList: {
        mods::ModSyncList hostMods;
        if (!ReadModSyncList(r, hostMods)) {
            stats_.packetsDropped++;
            return;
        }
        RecordReceived(conn_, hdr.sequence, time_);
        lastPacketAt_ = time_;
        if (state_ == ClientState::Connected) OnModSyncList(hostMods);
        break;
    }
    case Msg::MapChange: {
        MapInfo map;
        if (!ReadMapInfo(r, map)) {
            stats_.packetsDropped++;
            return;
        }
        RecordReceived(conn_, hdr.sequence, time_);
        lastPacketAt_ = time_;
        if (state_ == ClientState::Connected) OnMapInfo(map);
        break;
    }
    case Msg::ModeState: {
        std::string state;
        if (!ReadLongString(r, state, kMaxModeStateBytes)) {
            stats_.packetsDropped++;
            return;
        }
        RecordReceived(conn_, hdr.sequence, time_);
        lastPacketAt_ = time_;
        if (state_ == ClientState::Connected)
            OnModeState(SanitizeModeText(state, kMaxModeStateBytes));
        break;
    }
    case Msg::Disconnect: {
        std::string reason;
        ReadString(r, reason);
        reason = Sanitize(reason, 96, "disconnected by server");
        resumeToken_ = 0;
        resumePlayerId_ = 0;
        reconnecting_ = false;
        if (state_ == ClientState::Connecting) {
            Fail(reason);
        } else {
            state_ = ClientState::Disconnected;
            failReason_ = reason;
            socket_.Close();
            Log(LogLevel::Info, "[net] disconnected: %s", reason.c_str());
            QueueEvent({NetEvent::Type::ServerMessage, 0, serverName_, reason});
        }
        break;
    }
    case Msg::Snapshot: {
        if (state_ != ClientState::Connected) { stats_.packetsDropped++; return; }
        // Peek at the baseline tick so ReadSnapshot gets the right one.
        BitReader peek = r;
        (void)peek.U32(); // snapshot tick
        (void)peek.U32(); // lastInputTick
        bool hasBase = peek.Bool();
        uint32_t baseTick = hasBase ? peek.U32() : 0;
        if (!peek.ok) { stats_.packetsDropped++; return; }
        const Snapshot* baseline = nullptr;
        if (hasBase) {
            for (const auto& s : history_)
                if (s.tick == baseTick) { baseline = &s; break; }
            if (!baseline) { stats_.packetsDropped++; return; } // don't ack
        }
        Snapshot snap;
        if (!ReadSnapshot(r, snap, baseline)) { stats_.packetsDropped++; return; }
        // Optional roster tail; a malformed tail doesn't invalidate the
        // snapshot itself.
        std::vector<RosterEntry> roster;
        bool rosterOk = false;
        if (r.ok && r.Bool()) {
            uint32_t count = r.Bits(7);
            rosterOk = r.ok && count <= uint32_t(kMaxPlayersCap);
            for (uint32_t i = 0; rosterOk && i < count; ++i) {
                uint32_t id = r.Bits(12);
                int squadId = int(r.Bits(6));
                int squadSlot = int(r.Bits(3));
                std::string name;
                rosterOk = ReadString(r, name);
                if (rosterOk)
                    roster.push_back(
                        {id, SanitizeName(name), squadId, squadSlot});
            }
            if (!rosterOk) stats_.packetsDropped++;
        }
        RecordReceived(conn_, hdr.sequence, time_);
        lastPacketAt_ = time_;
        bool known = false;
        for (const auto& s : history_) if (s.tick == snap.tick) known = true;
        if (!known) {
            auto pos = std::find_if(history_.begin(), history_.end(),
                                    [&](const Snapshot& s) {
                                        return SeqNewer(s.tick, snap.tick);
                                    });
            history_.insert(pos, snap);
            while (history_.size() > 64) history_.pop_front();
        }
        if (!hasSnapshot_ || SeqNewer(snap.tick, latest_.tick)) {
            if (hasSnapshot_) { previous_ = latest_; hasPrevious_ = true; }
            latest_ = snap;
            hasSnapshot_ = true;
            latestReceivedAt_ = time_;
            interpolator_.Push(snap);
            stats_.snapshotsReceived++;
        }
        if (rosterOk) {
            roster_ = roster;
            bool selfKnown = false;
            for (const auto& p : roster_)
                if (p.id == localPlayerId_) {
                    selfKnown = true;
                    localSquadId_ = p.squadId;
                    localSquadSlot_ = p.squadSlot;
                }
            if (!selfKnown)
                roster_.push_back({localPlayerId_, name_,
                                   localSquadId_, localSquadSlot_});
        }
        break;
    }
    case Msg::Event: {
        uint32_t type = r.Bits(8);
        NetEvent ev;
        ev.playerId = r.Bits(12);
        if (!ReadString(r, ev.name) || !ReadString(r, ev.text) ||
            type < 1 || type > 8) {
            stats_.packetsDropped++;
            return;
        }
        ev.type = NetEvent::Type(type);
        ev.name = Sanitize(ev.name, 24, "");
        ev.text = Sanitize(ev.text, 160, "");
        RecordReceived(conn_, hdr.sequence, time_);
        lastPacketAt_ = time_;
        if (ev.type == NetEvent::Type::PlayerJoined && ev.playerId != 0) {
            bool known = false;
            for (auto& p : roster_)
                if (p.id == ev.playerId) { p.name = ev.name; known = true; }
            if (!known)
                roster_.push_back({ev.playerId, ev.name, 0, 7});
        } else if (ev.type == NetEvent::Type::PlayerLeft) {
            roster_.erase(std::remove_if(roster_.begin(), roster_.end(),
                                         [&](const auto& p) {
                                             return p.id == ev.playerId;
                                         }),
                          roster_.end());
        }
        QueueEvent(ev);
        break;
    }
    case Msg::Ping: {
        uint32_t id = r.U32();
        uint32_t timeMs = r.U32();
        if (!r.ok) { stats_.packetsDropped++; return; }
        RecordReceived(conn_, hdr.sequence, time_);
        lastPacketAt_ = time_;
        SendPacket(Msg::Pong, [&](BitWriter& w) { w.U32(id); w.U32(timeMs); });
        break;
    }
    case Msg::Pong: {
        (void)r.U32();
        uint32_t timeMs = r.U32();
        if (!r.ok) { stats_.packetsDropped++; return; }
        RecordReceived(conn_, hdr.sequence, time_);
        lastPacketAt_ = time_;
        UpdateRtt(conn_, timeMs, time_);
        break;
    }
    case Msg::SquadPing: {
        game::SquadPing ping;
        if (!ReadPingPayload(r, ping)) {
            stats_.packetsDropped++;
            return;
        }
        RecordReceived(conn_, hdr.sequence, time_);
        lastPacketAt_ = time_;
        if (squadPings_.size() >= 64) squadPings_.pop_front();
        squadPings_.push_back(ping);
        break;
    }
    case Msg::Voice: {
        audio::VoicePacket packet;
        if (!ReadVoicePayload(r, packet)) {
            stats_.packetsDropped++;
            return;
        }
        RecordReceived(conn_, hdr.sequence, time_);
        lastPacketAt_ = time_;
        if (voicePackets_.size() >= 256) voicePackets_.pop_front();
        voicePackets_.push_back(std::move(packet));
        break;
    }
    default:
        stats_.packetsDropped++;
        break;
    }
}

float NetClient::ServerTimeSec() const {
    if (!hasSnapshot_) return 0.0f;
    return float(latest_.tick) / float(kTickRate) +
           float(time_ - latestReceivedAt_);
}
bool NetClient::SampleRemoteAt(uint32_t playerId, float serverTimeSec,
                               EntityState& out) const {
    return interpolator_.Sample(playerId, serverTimeSec, float(kTickRate), out);
}
bool NetClient::SampleRemote(uint32_t playerId, EntityState& out) const {
    return SampleRemoteAt(playerId, ServerTimeSec(), out);
}
bool NetClient::LocalAuthoritative(EntityState& out) const {
    if (!hasSnapshot_) return false;
    const EntityState* self = nullptr;
    for (const auto& e : latest_.entities)
        if (e.id == localPlayerId_) self = &e;
    if (!self) return false;
    out = *self;
    out.velocity = Vec3{};
    if (hasPrevious_ && latest_.tick > previous_.tick) {
        for (const auto& e : previous_.entities) {
            if (e.id != localPlayerId_) continue;
            float dtSec = float(latest_.tick - previous_.tick) / float(kTickRate);
            out.velocity = (self->position - e.position) / dtSec;
        }
    }
    return true;
}
std::vector<NetPlayerInfo> NetClient::Players() const {
    std::vector<NetPlayerInfo> out;
    auto rosterFor = [&](uint32_t id) -> const RosterEntry* {
        for (const auto& p : roster_)
            if (p.id == id) return &p;
        return nullptr;
    };
    if (hasSnapshot_) {
        for (const auto& e : latest_.entities) {
            if (e.IsBot()) continue; // v7: bots are not players
            NetPlayerInfo info;
            info.id = e.id;
            const RosterEntry* entry = rosterFor(e.id);
            info.name = entry ? entry->name : "PLAYER";
            info.isLocal = e.id == localPlayerId_;
            info.rttMs = info.isLocal ? conn_.rttMs : 0.0f;
            info.state = e;
            info.hasState = true;
            info.squadId = e.squadId;
            info.squadSlot = e.squadSlot;
            info.downed = e.Downed();
            out.push_back(std::move(info));
        }
    } else {
        for (const auto& p : roster_) {
            NetPlayerInfo info;
            info.id = p.id;
            info.name = p.name;
            info.isLocal = p.id == localPlayerId_;
            info.squadId = p.squadId;
            info.squadSlot = p.squadSlot;
            out.push_back(std::move(info));
        }
    }
    return out;
}

} // namespace ne::net
