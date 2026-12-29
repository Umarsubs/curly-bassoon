// discovery.h - LAN server discovery + server browser.
//
// Two roles, both UDP broadcast on a dedicated discovery port
// (default 27961, one above the game port 27960 so discovery
// traffic never touches the game socket):
//
//   LanAnnouncer (host): binds the discovery port, answers browser
//   queries with a unicast reply, and broadcasts an unsolicited
//   announce every announceIntervalSec so an already-open browser
//   sees the server appear without waiting for its next query.
//   Query replies are rate-limited per source address and globally
//   (a discovery responder must not be a UDP amplifier: replies are
//   small, ~100 B, and capped).
//
//   ServerBrowser (lobby): sends a broadcast query every
//   queryIntervalSec from an ephemeral socket (replies come back
//   unicast to it, so round-trip time = ping), and also listens on
//   the discovery port for unsolicited announces. Entries are
//   de-duplicated by game endpoint (IP:gamePort), expire after
//   serverTimeoutSec without a reply/announce, and are sorted
//   compatible-first, then lowest ping. Joining is just handing
//   the entry's host/port to NetClient::Connect.
//
// Wire format (all integers little-endian, strings length-prefixed
// and capped; total packet < 256 B):
//   'N' 'E' 'D' '1'                      magic
//   u8  type                             1=Query 2=Reply 3=Announce
//   u32 nonce                            echoed in Reply (ping)
//   Reply/Announce only:
//   u8  protocolVersion                  session kProtocolVersion
//   u16 gamePort                         connect here
//   u8  players, u8 maxPlayers
//   u8  flags                            bit0 = password (reserved)
//                                        bit1 = host runs mods
//   str serverName (<=48), str map (<=48), str mode (<=24)
//   u8  modCount, str modChecksum (<=16)  v5 tail: loaded-mod
//       count + ModSyncList fingerprint, so the browser can warn
//       "modded host" before joining; absent in old packets
//
// The server IP is taken from the datagram source, never from the
// payload, so a reply cannot redirect joiners to a third party.
// Malformed / oversized / foreign packets are dropped and counted.
//
// No threads; call Tick(dt) from the app loop. Timers run on
// accumulated Tick dt (deterministic, testable socket-free via
// ProcessDatagram). Broadcast is 255.255.255.255: it reaches the
// local subnet only, which is exactly the LAN scope of session.h.
#pragma once

#include <net/socket.h>

#include <cstdint>
#include <string>
#include <vector>

namespace ne {
class Config;
} // namespace ne

namespace ne::net {

inline constexpr uint16_t kDiscoveryPort = 27961;

struct ServerInfo {
    std::string name = "NewEngine";
    std::string map;  // display map name, e.g. "mp_lobby" / "Island"
    std::string mode; // display mode, e.g. "Squad" / "LAN"
    Address address;  // game endpoint: source IP + advertised port
    int players = 0;
    int maxPlayers = 16;
    int protocolVersion = 0;
    bool password = false;   // reserved; no password join yet
    int modCount = -1;       // loaded host mods, -1 = unknown (old)
    std::string modChecksum; // ModSyncList fingerprint (16 hex)
    bool compatible = true;  // protocolVersion == ours
    float pingMs = -1.0f;    // -1 = unknown (announce only so far)
    double lastSeen = 0.0;   // browser clock, seconds

    bool Full() const { return maxPlayers > 0 && players >= maxPlayers; }
    std::string HostString() const; // "192.168.1.5" (no port)
    std::string AddressString() const { return address.ToString(); }
};

struct DiscoveryConfig {
    bool enabled = true;   // master switch (browser + announcer)
    bool announce = true;  // host announces itself
    uint16_t discoveryPort = kDiscoveryPort;
    double announceIntervalSec = 2.0;
    double queryIntervalSec = 1.0;
    double serverTimeoutSec = 6.0; // browser expiry
    int maxServers = 128;          // browser list cap
    // Announcer reply rate limits (anti-amplification).
    double maxRepliesPerSecPerAddress = 4.0;
    double maxRepliesPerSec = 200.0;

    void ClampAll();
    // net.discovery / net.announce / net.discoveryPort
    static DiscoveryConfig FromConfig(const Config& config);
};

enum class DiscoveryMsg : uint8_t { Query = 1, Reply = 2, Announce = 3 };

struct DiscoveryPacket {
    DiscoveryMsg type = DiscoveryMsg::Query;
    uint32_t nonce = 0;
    ServerInfo info; // Reply/Announce only; address IP = source
};

std::vector<uint8_t> EncodeDiscoveryQuery(uint32_t nonce);
std::vector<uint8_t> EncodeDiscoveryReply(const ServerInfo& info,
                                          uint32_t nonce, bool announce);
// Validates magic/type/lengths/field ranges. False = drop.
bool DecodeDiscoveryPacket(const uint8_t* data, size_t size,
                           const Address& from, DiscoveryPacket& out);

// ---------------------------------------------------------------- host
struct AnnouncerStats {
    uint64_t queriesReceived = 0;
    uint64_t repliesSent = 0;
    uint64_t announcesSent = 0;
    uint64_t packetsDropped = 0;  // malformed / foreign / not a query
    uint64_t repliesRateLimited = 0;
};

class LanAnnouncer {
public:
    LanAnnouncer() = default;
    ~LanAnnouncer();
    LanAnnouncer(const LanAnnouncer&) = delete;
    LanAnnouncer& operator=(const LanAnnouncer&) = delete;

    // Binds the discovery port (0 = ephemeral, tests; no broadcast
    // announces then). info is what browsers will list; keep it
    // current with SetInfo() (player count changes).
    bool Start(const DiscoveryConfig& config, ServerInfo info,
               std::string& error);
    void Stop();
    bool IsRunning() const { return running_; }
    uint16_t Port() const { return socket_.LocalPort(); }
    void SetInfo(ServerInfo info) { info_ = std::move(info); }
    const ServerInfo& Info() const { return info_; }
    const AnnouncerStats& Stats() const { return stats_; }

    // Poll queries, send replies + periodic broadcast announce.
    void Tick(float dt);

    // Socket-free core of Tick's receive path (also used by tests):
    // if `data` is a valid query and rate limits allow, fills
    // replyOut with the encoded reply and returns true.
    bool ProcessDatagram(const uint8_t* data, size_t size,
                         const Address& from, double now,
                         std::vector<uint8_t>& replyOut);

private:
    struct SourceLimit {
        Address address;
        double tokens = 0.0;
        double lastRefill = 0.0;
        double lastSeen = 0.0;
    };
    bool AllowReply(const Address& from, double now);

    UdpSocket socket_;
    bool running_ = false;
    DiscoveryConfig config_;
    ServerInfo info_;
    double time_ = 0.0;
    double announceAccumulator_ = 0.0;
    uint32_t announceNonce_ = 0;
    std::vector<SourceLimit> sources_;
    double globalTokens_ = 200.0; // refilled in Start
    double globalLastRefill_ = 0.0;
    AnnouncerStats stats_;
};

// ------------------------------------------------------------- browser
struct BrowserStats {
    uint64_t queriesSent = 0;
    uint64_t repliesReceived = 0;
    uint64_t announcesReceived = 0;
    uint64_t packetsDropped = 0; // malformed / foreign / queries
    uint64_t serversExpired = 0;
};

class ServerBrowser {
public:
    ServerBrowser() = default;
    ~ServerBrowser();
    ServerBrowser(const ServerBrowser&) = delete;
    ServerBrowser& operator=(const ServerBrowser&) = delete;

    // Opens the ephemeral query socket and (best effort) the
    // discovery-port listen socket for unsolicited announces. If
    // the listen bind fails (another browser/host owns it
    // exclusively) query/reply still works. False only when even
    // the query socket cannot open.
    bool Start(const DiscoveryConfig& config, std::string& error);
    void Stop(); // clears the list
    bool IsRunning() const { return running_; }
    bool ListeningForAnnounces() const { return listenSocket_.IsOpen(); }

    // Send a broadcast query now (Refresh button / screen open).
    void Refresh();
    // Unicast query to one discovery endpoint (known host / tests).
    void QueryAddress(const Address& discoveryEndpoint);
    // Poll replies/announces, re-query on interval, expire stale.
    void Tick(float dt);

    // Sorted: compatible, not full, lowest ping, most players.
    std::vector<ServerInfo> Servers() const;
    size_t ServerCount() const { return servers_.size(); }
    const BrowserStats& Stats() const { return stats_; }
    double Time() const { return time_; }

    // Socket-free core of Tick's receive path (also used by tests):
    // folds one datagram into the list. True if it was a valid
    // reply/announce.
    bool ProcessDatagram(const uint8_t* data, size_t size,
                         const Address& from, double now);

private:
    void SendQuery(const Address& to);
    void ExpireStale();

    UdpSocket querySocket_;  // ephemeral, broadcast-enabled
    UdpSocket listenSocket_; // discovery port, announces
    bool running_ = false;
    DiscoveryConfig config_;
    double time_ = 0.0;
    double queryAccumulator_ = 0.0;
    uint32_t nonceCounter_ = 0;
    uint32_t lastNonce_ = 0;
    double lastQuerySentAt_ = -1e9;
    std::vector<ServerInfo> servers_;
    BrowserStats stats_;
};

} // namespace ne::net
