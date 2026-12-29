// session.h - LAN multiplayer session layer on top of net.h + socket.h.
//
// Authoritative server (NetServer) + client (NetClient), UDP, no
// threads: call Tick(dt) every frame from the app loop. All timers run
// on accumulated Tick dt (not wall clock), so stepping both sides with
// a fixed dt is deterministic - that's also how the loopback test works.
//
// Model:
//  - Server simulates one game::PlayerController per player at a fixed
//    60 Hz, applying the latest client input per tick (stale input is
//    repeated briefly, then movement zeroes). Snapshots go out at
//    20 Hz, delta-encoded against each client's last acked snapshot,
//    with a periodic full snapshot as fallback/refresh.
//  - Client samples the app's current input at 60 Hz, sends each input
//    with the previous 2 piggybacked (loss redundancy), feeds received
//    snapshots into net::Interpolator for remote players, and exposes
//    its authoritative state + acked input tick for reconciliation
//    (pair with net::PredictedClient + DrainSentInputs()).
//  - Host mode, two options: (a) NetServer + NetClient to 127.0.0.1
//    (identical code path to a remote joiner, incl. prediction), or
//    (b) NetServer::AddLocalPlayer + SetLocalInput (no socket, no
//    latency; read the local state from Players()/Entities()).
//
// Protocol v7 adds bot body replication: host bot entities
// (enemy/squadmate/campaign/horde) ride in the same delta
// snapshots as players (EntityKind::Bot, wire ids >=
// kBotEntityIdBase, health/maxHealth/alive/downed/subKind/flags),
// relevance-capped per client so a snapshot stays in the MTU
// budget, and joiners interpolate them exactly like remote
// players. A joiner round that hits a replicated bot comes back
// as Msg::BotHit; the host validates + applies it to the real
// bot (kill credit, horde payout to the shooter).
//
// Protocol v6 adds the mode-state channel for co-op campaign +
// horde (game/coop.h, game/horde.h): the host broadcasts a compact
// snapshot text (shared objective / wave / shop / party table) as
// Msg::ModeState - on change, to each joiner, and resent 1x/s so
// UDP loss and late joins self-heal - and joiners send validated
// requests (horde shop buy, ready-up) as Msg::ModeAction, which
// the host applies through the authoritative mode logic. The
// packet type field widens to 5 bits for the two new messages.
//
// Protocol v5 adds modded-LAN checksum sync: the host's loaded
// mod list (id + version + SHA-256 per mod, load order) rides in
// ConnectAccept and in ModList updates; the joiner compares it
// against its own mods and surfaces a warning on any mismatch
// (mods/mod_sync.h). The input weaponId also widens to 6 bits so
// mod guns (catalog ids 5+) replicate like base guns.
//
// Protocol v4 adds the map-change message (server rotation tells
// every client which map / terrain seed to load, resent until
// acked, also carried in ConnectAccept) and reconnect/resume: the
// server issues a resume token in ConnectAccept; a client that
// loses the server auto-reconnects with it and reclaims its player
// id / squad / body, and a player the server timed out is kept
// detached for a grace period so a restarted client can resume.
// Kicks/bans/explicit disconnects are never resumable.
//
// Entity ids are assigned monotonically from 1 (wrapping within the
// 12-bit wire id, skipping ids in use) - NOT 1+slot - so a new joiner
// never inherits a departed player's id and interpolation never blends
// two different people. Id 0 is never a player.
//
// Limits: maxPlayers is clamped to kMaxPlayersCap (64). A changed
// entity is ~18.6 B on the wire (v7), so snapshots are capped at
// kMaxSnapshotEntities: every player always rides, bots fill the
// remaining slots nearest-first per client (a bot beyond the cap
// simply is not in that client's snapshot until it gets closer).
// WriteSnapshot's 10-bit entity count would allow 1023, but one
// UDP datagram that large fragments; the cap keeps us in budget.
// LAN scope only: no auth, no encryption, source address is identity.
// Server-side anti-cheat validation (net/validation.h) is on by
// default: input sanity, fire-rate, speed/teleport, packet-rate
// and name filtering, with warn -> kick violation scoring. The
// host local player is trusted and exempt.
#pragma once
#include <audio/voice_chat.h>
#include <core/math.h>
#include <game/player.h>
#include <game/squad.h>
#include <net/net.h>
#include <net/socket.h>
#include <mods/mod_sync.h>
#include <net/validation.h>

#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace ne::net {

inline constexpr uint16_t kDefaultPort = 27960;   // config net.port
// v2: squad fields in snapshots/roster, SquadPing + Voice messages.
// v3: weaponId in input (fire-rate validation + snapshot weapon).
// v4: MapChange/MapChangeAck, map + resume token in ConnectAccept,
//     resume token in Connect (reconnect/resume).
// v5: host mod list in ConnectAccept + ModList updates, 6-bit
//     weaponId in input (mod guns in the loot catalog).
// v6: ModeState/ModeAction (co-op + horde), 5-bit packet type.
// v7: bot entities in snapshots (kind/subKind/flags/maxHealth,
//     widened health), BotHit message, player ids < 2048.
inline constexpr uint8_t kProtocolVersion = 7;
// Snapshot entity budget (players + nearest bots, see above).
inline constexpr int kMaxSnapshotEntities = 56;
// Host bot bodies the server will track/replicate at once.
inline constexpr size_t kMaxBotEntities = 128;
// Wire caps for the mode channel (one datagram, MTU budget).
inline constexpr size_t kMaxModeStateBytes = 900;
inline constexpr size_t kMaxModeActionBytes = 256;
// Wire cap for one ModList packet; a host running more loaded
// mods than this truncates the tail (and logs it).
inline constexpr size_t kMaxModSyncEntries = 64;
inline constexpr int kTickRate = 60;              // server sim + input
inline constexpr int kSnapshotRate = 20;          // snapshots per second
inline constexpr int kMaxPlayersCap = 64;
inline constexpr int kInputRedundancy = 3;        // inputs per packet
inline constexpr size_t kMtuBudgetBytes = 1200;

struct SpawnPoint {
    Vec3 position;
    float yawDeg = 0;
};

// The map the server is running (protocol v4). `name` is a catalog
// id ("erangel", terrain=true, terrainSeed = effective island seed,
// biome = game::BiomeKind, sizeMeters = island size) or an authored
// map (terrain=false, name = .map path or bare map name, seed 0).
// `generation` increases on every server map change/restart; a
// client loads each generation once and acks it, the server resends
// MapChange until acked. Generation 0 = server never set a map.
struct MapInfo {
    uint32_t generation = 0;
    std::string name;
    bool terrain = false;
    uint32_t terrainSeed = 0;
    uint8_t biome = 0; // game::BiomeKind when terrain
    float sizeMeters = 0.0f;
    bool Valid() const { return generation != 0 && !name.empty(); }
    bool operator==(const MapInfo& o) const {
        return generation == o.generation && name == o.name &&
               terrain == o.terrain && terrainSeed == o.terrainSeed &&
               biome == o.biome && sizeMeters == o.sizeMeters;
    }
    bool operator!=(const MapInfo& o) const { return !(*this == o); }
};

// MapInfo wire form (MapChange payload / ConnectAccept tail).
void WriteMapInfo(BitWriter& w, const MapInfo& info);
bool ReadMapInfo(BitReader& r, MapInfo& info);

// ModSyncList wire form (ModList payload / ConnectAccept tail):
// count Bits(8), then per entry id/version/checksum strings.
void WriteModSyncList(BitWriter& w, const mods::ModSyncList& list);
bool ReadModSyncList(BitReader& r, mods::ModSyncList& list);

struct NetEvent {
    enum class Type : uint8_t {
        PlayerJoined = 1,
        PlayerLeft = 2,
        Chat = 3,
        ServerMessage = 4,
        Validation = 5, // anti-cheat warning to the offending client
        MapChanged = 6, // v4: text = map name (see PollMapChange)
        PlayerReconnected = 7, // v4: resumed, same player id
        ModListReceived = 8,   // v5: text = sync result / warning
        ModeStateReceived = 9, // v6: text = snapshot (PollModeState)
    };
    Type type = Type::ServerMessage;
    uint32_t playerId = 0; // 0 = server / none
    std::string name;      // player name when known
    std::string text;      // chat text / leave reason / message
};

struct NetStats {
    uint64_t packetsSent = 0, packetsReceived = 0;
    uint64_t bytesSent = 0, bytesReceived = 0;
    uint64_t packetsDropped = 0; // malformed / foreign / undecodable
    uint64_t snapshotsSent = 0;  // server
    uint64_t snapshotsReceived = 0; // client (decoded, in order)
    uint64_t squadPingsRelayed = 0; // server
    uint64_t voicePacketsRelayed = 0; // server
    uint64_t packetsRateLimited = 0; // server: validation drop
    uint64_t namesRejected = 0;      // server: name filter
    uint64_t mapChangesSent = 0;     // server: MapChange datagrams
    uint64_t mapChangesReceived = 0; // client: new generations
    uint64_t modListsSent = 0;       // server: ModList datagrams
    uint64_t modListsReceived = 0;   // client: new host mod lists
    uint64_t resumes = 0;            // server: resumed sessions
    uint64_t reconnects = 0;         // client: auto/manual resumes
    uint64_t modeStatesSent = 0;     // server: ModeState datagrams
    uint64_t modeStatesReceived = 0; // client: new snapshots
    uint64_t modeActionsSent = 0;    // client
    uint64_t modeActionsReceived = 0; // server: queued for the host
    uint64_t botEntitiesSent = 0;     // server: bot rows in snapshots
    uint64_t botHitsSent = 0;         // client
    uint64_t botHitsReceived = 0;     // server: queued for the host
    uint64_t botHitsDropped = 0;      // server: unknown/rate-limited
};

// One joiner -> host bot hit (v7), identity server-stamped.
// botId is the bot's wire id; resolve it to the host bot key
// with NetServer::BotKeyForWireId before applying damage.
struct BotHitEvent {
    uint32_t playerId = 0; // shooter (server-stamped)
    std::string name;      // shooter name
    uint32_t botId = 0;    // bot wire id (>= kBotEntityIdBase)
    float damage = 0.0f;   // as claimed; host clamps/validates
    bool headshot = false;
    uint16_t weaponId = 0;
};

// One client -> host mode request (v6), identity server-stamped.
struct ModeAction {
    uint32_t playerId = 0;
    std::string name;
    std::string text; // e.g. "horde_buy:heal", "horde_ready"
};

struct NetPlayerInfo {
    uint32_t id = 0;
    std::string name;
    Address address; // server-side; client-side only local is meaningful
    float rttMs = 0; // server: per client; client: own RTT for local
    bool isLocal = false;
    EntityState state; // latest authoritative state (zero if unknown)
    bool hasState = false;
    // Squad assignment: players fill squads of 4 in join order
    // (first 4 = squad 0 slots 0..3, next 4 = squad 1, ...).
    int squadId = 0;
    int squadSlot = 7; // 0..3, 7 = unknown/none
    bool downed = false;
    float validationScore = 0; // server: anti-cheat score (decayed)
    uint64_t violations = 0;   // server: lifetime violation count
};

// ---------------------------------------------------------------- server
class NetServer {
public:
    NetServer();
    ~NetServer();
    NetServer(const NetServer&) = delete;
    NetServer& operator=(const NetServer&) = delete;

    // port 0 = ephemeral (tests). maxPlayers clamped to [1, 64].
    bool Start(uint16_t port, int maxPlayers, std::string& error);
    void Stop(); // notifies clients, closes socket; safe when stopped
    bool IsRunning() const { return running_; }
    uint16_t Port() const { return socket_.LocalPort(); }
    int MaxPlayers() const { return maxPlayers_; }
    int PlayerCount() const;
    uint32_t TickCount() const { return tick_; } // 60 Hz sim ticks
    const NetStats& Stats() const { return stats_; }

    void SetServerName(std::string name) { serverName_ = std::move(name); }
    const std::string& ServerName() const { return serverName_; }
    // Anti-cheat validation (net/validation.h). Call before Start
    // or live; live changes apply to connected clients too.
    void SetValidationConfig(const ValidationConfig& config);
    const ValidationConfig& GetValidationConfig() const {
        return validationCfg_;
    }
    const ValidationStats& GetValidationStats() const {
        return validationStats_;
    }
    void SetTimeoutSec(float sec) { timeoutSec_ = sec > 1.0f ? sec : 1.0f; }
    // --- map change (protocol v4) ---------------------------------
    // Set the map every client should load. Bumps the generation,
    // broadcasts MapChange to connected clients (resent every
    // 0.5 s per client until it acks that generation), drops delta
    // baselines so the next snapshot is full, and is carried in
    // ConnectAccept for joiners/resumers. Call before Start to set
    // the opening map, live on rotation/restart. Returns the new
    // generation. The caller still respawns players / swaps the
    // sim world (dedicated server does both).
    uint32_t SetMapInfo(std::string name, bool terrain,
                        uint32_t terrainSeed, uint8_t biome = 0,
                        float sizeMeters = 0.0f);
    const MapInfo& CurrentMap() const { return mapInfo_; }
    // --- mod sync (protocol v5) -----------------------------------
    // The loaded mods this host is running (BuildModSyncList).
    // Carried in ConnectAccept for joiners/resumers; changing it
    // live broadcasts a ModList update to connected clients.
    // Call before Start with the opening set.
    void SetModSyncList(mods::ModSyncList list);
    const mods::ModSyncList& ModSyncList() const { return modSync_; }
    // --- mode state (protocol v6: co-op / horde) -------------------
    // Host-authoritative snapshot text broadcast to every client:
    // sent immediately when it changes, to each joiner/resumer,
    // and resent once a second while non-empty (UDP loss / late
    // join self-heal). Empty clears it. Oversize text is truncated
    // to kMaxModeStateBytes (callers keep snapshots compact).
    void SetModeState(std::string state);
    const std::string& ModeState() const { return modeState_; }
    // Client mode requests (shop buy / ready), FIFO, rate-limited
    // per client. The host validates + applies them; identity is
    // server-stamped, never client-claimed.
    bool PollModeAction(ModeAction& out);
    // How long a timed-out player's session stays resumable
    // (player id/squad/body kept detached). 0 = no grace.
    void SetResumeGraceSec(float sec) {
        resumeGraceSec_ = sec > 0.0f ? sec : 0.0f;
    }
    int DetachedCount() const;
    // Spawn selection, in priority order: spawnFn, spawnPoints list
    // (round-robin by join order), else a 3 m ring around the origin.
    void SetSpawnPoints(std::vector<SpawnPoint> points) { spawnPoints_ = std::move(points); }
    void SetSpawnFunction(std::function<SpawnPoint(int slot, uint32_t playerId)> fn) {
        spawnFn_ = std::move(fn);
    }

    // Host's own player without a socket (option (b) above).
    // Returns the entity id, or 0 if full / not running / already added.
    uint32_t AddLocalPlayer(const std::string& name);
    void RemoveLocalPlayer();
    uint32_t LocalPlayerId() const { return localPlayerId_; }
    // Call every frame with the host's current input; sampled like a
    // remote client's (one input consumed per sim tick).
    void SetLocalInput(const game::PlayerInput& input);

    // Poll socket, step simulation (fixed 60 Hz accumulator, max 5
    // steps per Tick, excess time dropped), send snapshots/pings,
    // drop timed-out clients. `world` may be null (flat ground z=0).
    void Tick(float dt, const physics::World* world);

    std::vector<NetPlayerInfo> Players() const;
    std::vector<EntityState> Entities() const;
    bool PlayerState(uint32_t playerId, EntityState& out) const;
    bool PollEvent(NetEvent& out); // joined/left/chat queue, FIFO
    std::function<void(const NetEvent&)> onEvent; // optional, in addition to queue

    // --- bot body replication (protocol v7) ------------------------
    // Host feeds the current bot bodies every frame (alive bots
    // plus recently-dead ones for the death fall; the app decides
    // the window). EntityState.id here is the host's stable bot
    // KEY (any uint32, e.g. MapSession bot id), NOT a wire id:
    // the server maps keys to wire ids in [kBotEntityIdBase,
    // 4095], stable while the bot is present (and for a grace
    // period after, so a relevance flicker keeps its id). Bots
    // ride in snapshots nearest-first up to kMaxSnapshotEntities.
    // Empty list = no bots (dedicated server, training, ...).
    void SetBotEntities(std::vector<EntityState> bots);
    // Current replicated bots (wire ids), as clients see them.
    std::vector<EntityState> BotEntities() const { return botEntities_; }
    // Wire id -> host bot key from SetBotEntities (0 = unknown).
    uint32_t BotKeyForWireId(uint32_t wireId) const;
    // Joiner bot hits, FIFO, rate-limited per client. The host
    // validates (bot alive, range) and applies the damage.
    bool PollBotHit(BotHitEvent& out);
    // Authoritative move-speed scale for one player (horde
    // SpeedUp stacks): the server sim applies it so a sped-up
    // joiner is not rubber-banded by reconciliation. Clamped
    // [0.5, 2]; default 1. Host local player included.
    void SetPlayerSpeedScale(uint32_t playerId, float scale);
    // Authoritative heal (horde Field Dressing bought by a
    // joiner): without this the next snapshot's health would
    // overwrite the joiner's locally-applied heal. No-op on
    // dead/downed players; clamps at 100.
    void HealPlayer(uint32_t playerId, float amount);
    // Authoritative incoming-damage scale (horde armor level):
    // DamagePlayer multiplies by it (downed bleedout exempt).
    // Clamped [0.1, 1]; default 1.
    void SetPlayerDamageScale(uint32_t playerId, float scale);

    void KickPlayer(uint32_t playerId, const std::string& reason);
    void RespawnPlayer(uint32_t playerId);
    // Damage downs (not kills) a player with a living squadmate:
    // bleedout runs, a squadmate holding interact nearby revives,
    // damage while downed shortens bleedout, all-downed = death.
    void DamagePlayer(uint32_t playerId, float amount);
    void SetPlayerWeapon(uint32_t playerId, uint16_t weaponId);
    void BroadcastChat(const std::string& text); // as SERVER

    // --- squad ping + voice (relayed to squadmates only) ----------
    // Host local player places/clears a ping; remote clients use
    // NetClient::SendSquadPing. Incoming squad pings (for the host
    // player) queue for PollSquadPing.
    void PlaceLocalPing(game::PingKind kind, Vec3 position);
    void ClearLocalPing();
    bool PollSquadPing(game::SquadPing& out);
    // Host local voice frame -> squad clients. Incoming voice for
    // the host queues for PollVoicePacket.
    void SendLocalVoice(const audio::VoicePacket& packet);
    bool PollVoicePacket(audio::VoicePacket& out);
    int LocalSquadId() const;
    int LocalSquadSlot() const;

private:
    struct Client;
    EntityState EntityFrom(const Client& c) const;
    Client* FindByAddress(const Address& addr);
    Client* FindById(uint32_t playerId);
    const Client* FindById(uint32_t playerId) const;
    Client* AllocSlot();
    uint32_t AllocEntityId();
    SpawnPoint NextSpawn(int slot, uint32_t playerId);
    void AddPlayer(Client& c, const std::string& name, bool isLocal);
    void RemovePlayer(Client& c, const std::string& reason, bool notifyClient);
    void EmitEvent(const NetEvent& ev, const Client* except);
    // Squad assignment + downed/revive simulation (session.cpp).
    void AssignSquad(Client& c);
    bool HasLivingSquadmate(const Client& c) const;
    void KillClient(Client& c); // downed -> dead, no respawn here
    void TickSquads(float dt);  // bleedout + revive channels
    void RelayPing(const Client& from, const game::SquadPing& ping);
    // Anti-cheat helpers (session.cpp): warn/kick on score, and
    // per-unknown-address packet/connect rate buckets.
    void NoteValidation(Client& c, Violation violation,
                        float scoreAdded);
    bool CheckValidationKick(Client& c); // true if kicked
    bool AllowUnknownPacket(const Address& from, bool isConnect);
    void RelayVoice(const Client& from, const audio::VoicePacket& packet);
    void HandlePacket(const Address& from, const uint8_t* data, size_t size);
    void ProcessAcks(Client& c, const PacketHeader& hdr);
    void SendMapChange(Client& c); // current mapInfo_ to one client
    void SendModeState(Client& c); // current modeState_ to one client
    struct Detached;               // timed-out, resumable session
    void DetachPlayer(Client& c);  // timeout -> detached_ (grace)
    bool RestoreDetached(Client& c, const Detached& d);
    void SimStep(const physics::World* world);
    void SendSnapshots();
    uint32_t SendTo(Client& c, Msg type, const std::function<void(BitWriter&)>& writePayload);
    uint32_t SendRaw(const Address& to, Connection& conn, Msg type,
                 const std::function<void(BitWriter&)>& writePayload);

    UdpSocket socket_;
    bool running_ = false;
    int maxPlayers_ = 16;
    std::string serverName_ = "NewEngine";
    float timeoutSec_ = 5.0f;
    double time_ = 0;         // accumulated Tick dt
    double accumulator_ = 0;  // fixed-step remainder
    uint32_t tick_ = 0;
    uint32_t nextEntityId_ = 1;
    uint32_t spawnCounter_ = 0;
    uint32_t snapshotCounter_ = 0;
    uint32_t localPlayerId_ = 0;
    game::PlayerInput localInput_{};
    bool hasLocalInput_ = false;
    double localInputAt_ = -1e9;
    double snapshotAccumulator_ = 0;
    std::vector<std::unique_ptr<Client>> clients_; // fixed slots, may be empty
    std::vector<SpawnPoint> spawnPoints_;
    std::function<SpawnPoint(int, uint32_t)> spawnFn_;
    std::deque<NetEvent> events_;
    std::deque<game::SquadPing> squadPings_;   // for host player
    std::deque<audio::VoicePacket> voicePackets_; // for host player
    game::SquadConfig squadCfg_;
    ValidationConfig validationCfg_;
    ValidationStats validationStats_; // cumulative, incl. departed
    struct UnknownSource {
        Address address;
        TokenBucket overall;
        TokenBucket connect;
        double lastSeen = 0;
    };
    std::vector<UnknownSource> unknownSources_;
    MapInfo mapInfo_; // v4 current map (generation 0 = unset)
    mods::ModSyncList modSync_; // v5 host mods (empty = unmodded)
    std::string modeState_;     // v6 co-op/horde snapshot text
    double lastModeStateSentAt_ = -1e9; // 1 Hz resend clock
    std::deque<ModeAction> modeActions_;
    // v7 bot replication: current bodies (wire ids) + key map.
    std::vector<EntityState> botEntities_;
    struct BotWireSlot {
        uint32_t key = 0;      // host bot key
        uint32_t wireId = 0;
        double lastSeenAt = -1e9;
        bool present = false;  // in the latest SetBotEntities
    };
    std::vector<BotWireSlot> botWireSlots_;
    uint32_t nextBotWireId_ = kBotEntityIdBase;
    std::deque<BotHitEvent> botHits_;
    float resumeGraceSec_ = 30.0f;
    std::vector<Detached> detached_;
    NetStats stats_;
    Connection rejectConn_; // sequence source for full-server rejects
};

// ---------------------------------------------------------------- client
enum class ClientState { Disconnected, Connecting, Connected, Failed };

class NetClient {
public:
    NetClient();
    ~NetClient();
    NetClient(const NetClient&) = delete;
    NetClient& operator=(const NetClient&) = delete;

    // Resolves host (DNS may block briefly), opens an ephemeral socket
    // and starts the handshake; completion is observed via State()
    // while calling Tick(). Retries every 0.5 s, fails after 5 s.
    bool Connect(const std::string& host, uint16_t port,
                 const std::string& name, std::string& error);
    // Reconnect to the last server with the resume token it issued
    // (same player id/squad/body if still held). False when there
    // is nothing to resume. Also automatic: a Connected client
    // that stops hearing from the server re-enters Connecting and
    // retries with the token for the reconnect window instead of
    // failing (SetAutoReconnect). A server Disconnect (kick/ban/
    // shutdown) and an explicit Disconnect() never auto-reconnect
    // and clear the token.
    bool Reconnect(std::string& error);
    bool IsReconnecting() const { return reconnecting_; }
    uint32_t ResumeToken() const { return resumeToken_; }
    void SetAutoReconnect(bool enabled, float windowSec = 30.0f) {
        autoReconnect_ = enabled;
        reconnectWindowSec_ = windowSec > 1.0f ? windowSec : 1.0f;
    }
    void Disconnect(); // best-effort notify, then close
    ClientState State() const { return state_; }
    const std::string& FailReason() const { return failReason_; }
    uint32_t LocalPlayerId() const { return localPlayerId_; }
    const std::string& Name() const { return name_; }
    const std::string& ServerName() const { return serverName_; }
    Address ServerAddress() const { return serverAddr_; }
    float RttMs() const { return conn_.rttMs; }
    const NetStats& Stats() const { return stats_; }
    void SetHandshakeTimeoutSec(float sec) { handshakeTimeoutSec_ = sec > 0.5f ? sec : 0.5f; }
    void SetServerTimeoutSec(float sec) { serverTimeoutSec_ = sec > 1.0f ? sec : 1.0f; }
    void SetRenderDelaySec(float sec) { interpolator_.renderDelaySec = sec; }

    // Network-only tick (menus, connecting). Also drives handshake
    // retries, pings and timeouts.
    void Tick(float dt);
    // As above, plus samples `input` at 60 Hz and sends it (with the
    // previous 2 inputs piggybacked). The input's tick field is owned
    // by the client and overwritten; yaw is normalised and values are
    // quantised exactly as on the wire, so DrainSentInputs() returns
    // precisely what the server will apply - feed those to
    // PredictedClient::ApplyInput for prediction. Inputs are only
    // sampled/sent while Connected (ignored while Connecting).
    void Tick(float dt, const game::PlayerInput& input);
    std::vector<game::PlayerInput> DrainSentInputs();
    uint32_t LastSentInputTick() const { return nextInputTick_ - 1; }

    bool HasSnapshot() const { return hasSnapshot_; }
    const Snapshot& LatestSnapshot() const { return latest_; }
    uint32_t LatestServerTick() const { return latest_.tick; }
    // Server clock estimate: latest snapshot tick + time since it arrived.
    float ServerTimeSec() const;
    // Interpolated remote entity (render-delayed). False if unknown.
    bool SampleRemote(uint32_t playerId, EntityState& out) const;
    bool SampleRemoteAt(uint32_t playerId, float serverTimeSec, EntityState& out) const;
    const Interpolator& Interpolation() const { return interpolator_; }
    // Own authoritative state from the latest snapshot (velocity is
    // estimated from the last two snapshots; it is not on the wire).
    bool LocalAuthoritative(EntityState& out) const;
    uint32_t LastInputTickAck() const { return latest_.lastInputTick; }
    SpawnPoint Spawn() const { return spawn_; } // from ConnectAccept

    std::vector<NetPlayerInfo> Players() const; // snapshot + roster names
    bool PollEvent(NetEvent& out);
    // --- map change (protocol v4) ---------------------------------
    // Latest map the server told us to load (Valid() once known).
    const MapInfo& CurrentMap() const { return mapInfo_; }
    // Each new generation once, FIFO: the app auto-loads it (the
    // initial map arrives with ConnectAccept, rotation/restart
    // arrive as MapChange). Snapshot/interpolation state from the
    // old map is already dropped when this returns true.
    bool PollMapChange(MapInfo& out);
    // --- mod sync (protocol v5) -----------------------------------
    // The joiner's own loaded mods, set by the app before Connect
    // (and whenever they change): the yardstick the host list is
    // compared against for the join warning.
    void SetLocalMods(mods::ModSyncList list) {
        localMods_ = std::move(list);
    }
    const mods::ModSyncList& LocalMods() const { return localMods_; }
    // Latest host mod list (empty until ConnectAccept / ModList).
    const mods::ModSyncList& HostMods() const { return hostMods_; }
    bool HasHostMods() const { return hasHostMods_; }
    // Comparison from the last host list received; match=true
    // until one arrives. A mismatch also queues a
    // ModListReceived event whose text is the warning to show.
    const mods::ModSyncReport& LastModSyncReport() const {
        return modSyncReport_;
    }
    // Each new host list once, FIFO (initial list arrives with
    // ConnectAccept, live changes as ModList).
    bool PollModList(mods::ModSyncList& out);
    // --- mode state (protocol v6: co-op / horde) -------------------
    // Latest host snapshot text ("" until one arrives / cleared).
    const std::string& ModeState() const { return modeState_; }
    // Each distinct snapshot once, FIFO (the 1 Hz resend of an
    // unchanged snapshot does not re-queue).
    bool PollModeState(std::string& out);
    // Send a mode request to the host ("horde_buy:heal",
    // "horde_ready", ...). Host validates; no local effect.
    void SendModeAction(const std::string& text);
    // --- bot bodies (protocol v7) ----------------------------------
    // Replicated bots in the latest snapshot (wire ids, latest
    // authoritative state; SampleBot interpolates like
    // SampleRemote). Players() never includes bots.
    std::vector<EntityState> BotEntities() const;
    bool SampleBot(uint32_t botId, EntityState& out) const {
        return SampleRemote(botId, out);
    }
    // A local round hit a replicated bot: tell the host, which
    // validates and applies it to the real bot. No local effect
    // beyond the hitmarker (health/death arrive in snapshots).
    void SendBotHit(uint32_t botId, float damage, bool headshot,
                    uint16_t weaponId = 0);
    std::function<void(const NetEvent&)> onEvent;
    void SendChat(const std::string& text);

    // --- squad ping + voice -----------------------------------------
    // Middle-mouse mark: server relays to squadmates only.
    void SendSquadPing(game::PingKind kind, Vec3 position);
    void ClearSquadPing();
    bool PollSquadPing(game::SquadPing& out);
    // One voice frame (push-to-talk); server stamps the sender id
    // and relays to squadmates only.
    void SendVoicePacket(const audio::VoicePacket& packet);
    bool PollVoicePacket(audio::VoicePacket& out);
    int LocalSquadId() const { return localSquadId_; }
    int LocalSquadSlot() const { return localSquadSlot_; }

private:
    void TickInternal(float dt, const game::PlayerInput* input);
    void HandlePacket(const Address& from, const uint8_t* data, size_t size);
    void SendPacket(Msg type, const std::function<void(BitWriter&)>& writePayload);
    void EmitInput(const game::PlayerInput& sampled);
    void QueueEvent(const NetEvent& ev);
    void Fail(const std::string& reason);
    bool BeginConnect(std::string& error); // shared Connect/Reconnect
    void OnMapInfo(const MapInfo& info);   // dedupe/queue/ack state
    void OnModSyncList(const mods::ModSyncList& list); // compare+warn
    void OnModeState(std::string state); // dedupe/queue

    UdpSocket socket_;
    ClientState state_ = ClientState::Disconnected;
    std::string failReason_;
    std::string name_;
    std::string serverName_;
    std::string host_; // as passed to Connect, for Reconnect()
    Address serverAddr_{};
    uint32_t nonce_ = 0;
    uint32_t resumeToken_ = 0;   // issued by server, 0 = none
    uint32_t resumePlayerId_ = 0;
    bool reconnecting_ = false;  // Connecting with a resume token
    bool autoReconnect_ = true;
    float reconnectWindowSec_ = 30.0f;
    MapInfo mapInfo_;            // v4 current server map
    std::deque<MapInfo> mapChanges_; // unpolled generations
    mods::ModSyncList localMods_;  // v5 own mods (app-set)
    mods::ModSyncList hostMods_;   // v5 host mods (last received)
    bool hasHostMods_ = false;
    mods::ModSyncReport modSyncReport_;
    std::deque<mods::ModSyncList> modListChanges_;
    std::string modeState_; // v6 latest host snapshot
    std::deque<std::string> modeStateChanges_;
    uint32_t localPlayerId_ = 0;
    SpawnPoint spawn_{};
    Connection conn_{};
    NetStats stats_;

    double time_ = 0;
    double connectStartedAt_ = 0;
    double lastConnectSentAt_ = -1e9;
    double lastPacketAt_ = 0;
    double lastPingAt_ = -1e9;
    uint32_t pingId_ = 0;
    float handshakeTimeoutSec_ = 5.0f;
    float serverTimeoutSec_ = 10.0f;

    double inputAccumulator_ = 0;
    uint32_t nextInputTick_ = 1;
    std::deque<game::PlayerInput> inputHistory_; // last kInputRedundancy
    std::deque<game::PlayerInput> sentInputs_;   // for DrainSentInputs

    bool hasSnapshot_ = false;
    Snapshot latest_{};
    Snapshot previous_{}; // for local velocity estimate
    bool hasPrevious_ = false;
    double latestReceivedAt_ = 0;
    std::deque<Snapshot> history_; // received, for delta baselines
    Interpolator interpolator_;
    struct RosterEntry {
        uint32_t id = 0;
        std::string name;
        int squadId = 0;
        int squadSlot = 7;
    };
    std::vector<RosterEntry> roster_;
    int localSquadId_ = 0;
    int localSquadSlot_ = 7;
    std::deque<NetEvent> events_;
    std::deque<game::SquadPing> squadPings_;
    std::deque<audio::VoicePacket> voicePackets_;
};

} // namespace ne::net
