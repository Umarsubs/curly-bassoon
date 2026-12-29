// discovery.cpp - see discovery.h.
#include "discovery.h"

#include <core/engine.h>  // Config, Log
#include <net/session.h>  // kProtocolVersion

#include <algorithm>
#include <cstdio>
#include <cstring>

namespace ne::net {
namespace {

constexpr size_t kMaxDiscoveryPacket = 256;
constexpr size_t kMaxNameLen = 48;
constexpr size_t kMaxMapLen = 48;
constexpr size_t kMaxModeLen = 24;
constexpr int kMaxPacketsPerTick = 256;

std::string CleanField(const std::string& in, size_t cap,
                       const char* fallback) {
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

void PutU8(std::vector<uint8_t>& out, uint8_t v) { out.push_back(v); }
void PutU16(std::vector<uint8_t>& out, uint16_t v) {
    out.push_back(uint8_t(v & 0xFF));
    out.push_back(uint8_t((v >> 8) & 0xFF));
}
void PutU32(std::vector<uint8_t>& out, uint32_t v) {
    for (int i = 0; i < 4; ++i) out.push_back(uint8_t((v >> (8 * i)) & 0xFF));
}
void PutStr(std::vector<uint8_t>& out, const std::string& s, size_t cap) {
    std::string clean = CleanField(s, cap, "");
    PutU8(out, uint8_t(clean.size()));
    out.insert(out.end(), clean.begin(), clean.end());
}

struct Reader {
    const uint8_t* data;
    size_t size;
    size_t pos = 0;
    bool U8(uint8_t& v) {
        if (pos + 1 > size) return false;
        v = data[pos++];
        return true;
    }
    bool U16(uint16_t& v) {
        if (pos + 2 > size) return false;
        v = uint16_t(data[pos]) | uint16_t(uint16_t(data[pos + 1]) << 8);
        pos += 2;
        return true;
    }
    bool U32(uint32_t& v) {
        if (pos + 4 > size) return false;
        v = 0;
        for (int i = 0; i < 4; ++i) v |= uint32_t(data[pos + i]) << (8 * i);
        pos += 4;
        return true;
    }
    bool Str(std::string& out, size_t cap) {
        uint8_t len = 0;
        if (!U8(len) || len > cap || pos + len > size) return false;
        out.assign(reinterpret_cast<const char*>(data + pos), len);
        pos += len;
        return true;
    }
};

} // namespace

std::string ServerInfo::HostString() const {
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%u.%u.%u.%u",
                  (address.ipv4 >> 24) & 0xFF, (address.ipv4 >> 16) & 0xFF,
                  (address.ipv4 >> 8) & 0xFF, address.ipv4 & 0xFF);
    return buf;
}

void DiscoveryConfig::ClampAll() {
    announceIntervalSec = std::clamp(announceIntervalSec, 0.25, 60.0);
    queryIntervalSec = std::clamp(queryIntervalSec, 0.25, 60.0);
    serverTimeoutSec = std::clamp(serverTimeoutSec, 1.0, 120.0);
    if (serverTimeoutSec < queryIntervalSec * 2.0)
        serverTimeoutSec = queryIntervalSec * 2.0;
    maxServers = std::clamp(maxServers, 1, 1024);
    maxRepliesPerSecPerAddress =
        std::clamp(maxRepliesPerSecPerAddress, 0.1, 1000.0);
    maxRepliesPerSec = std::clamp(maxRepliesPerSec, 1.0, 100000.0);
}

DiscoveryConfig DiscoveryConfig::FromConfig(const Config& config) {
    DiscoveryConfig cfg;
    cfg.enabled = config.GetBool("net.discovery", true);
    cfg.announce = config.GetBool("net.announce", true);
    int port = config.GetInt("net.discoveryPort", kDiscoveryPort);
    cfg.discoveryPort =
        uint16_t(std::clamp(port, 0, 65535));
    cfg.ClampAll();
    return cfg;
}

std::vector<uint8_t> EncodeDiscoveryQuery(uint32_t nonce) {
    std::vector<uint8_t> out = {'N', 'E', 'D', '1'};
    PutU8(out, uint8_t(DiscoveryMsg::Query));
    PutU32(out, nonce);
    return out;
}

std::vector<uint8_t> EncodeDiscoveryReply(const ServerInfo& info,
                                          uint32_t nonce, bool announce) {
    std::vector<uint8_t> out = {'N', 'E', 'D', '1'};
    PutU8(out, uint8_t(announce ? DiscoveryMsg::Announce
                                : DiscoveryMsg::Reply));
    PutU32(out, nonce);
    PutU8(out, uint8_t(std::clamp(info.protocolVersion, 0, 255)));
    PutU16(out, info.address.port);
    int maxPlayers = std::clamp(info.maxPlayers, 1, 64);
    PutU8(out, uint8_t(std::clamp(info.players, 0, maxPlayers)));
    PutU8(out, uint8_t(maxPlayers));
    PutU8(out, uint8_t((info.password ? 1 : 0) |
                       (info.modCount > 0 ? 2 : 0)));
    PutStr(out, info.name, kMaxNameLen);
    PutStr(out, info.map, kMaxMapLen);
    PutStr(out, info.mode, kMaxModeLen);
    // v5 tail (modded-LAN sync): count + fingerprint.
    PutU8(out, uint8_t(std::clamp(info.modCount, 0, 255)));
    PutStr(out, info.modChecksum, 16);
    return out;
}

bool DecodeDiscoveryPacket(const uint8_t* data, size_t size,
                           const Address& from, DiscoveryPacket& out) {
    if (!data || size < 9 || size > kMaxDiscoveryPacket) return false;
    if (data[0] != 'N' || data[1] != 'E' || data[2] != 'D' ||
        data[3] != '1')
        return false;
    Reader r{data, size, 4};
    uint8_t type = 0;
    if (!r.U8(type) || type < 1 || type > 3) return false;
    out = DiscoveryPacket{};
    out.type = DiscoveryMsg(type);
    if (!r.U32(out.nonce)) return false;
    if (out.type == DiscoveryMsg::Query) return true;

    uint8_t protocol = 0, players = 0, maxPlayers = 0, flags = 0;
    uint16_t gamePort = 0;
    std::string name, map, mode;
    if (!r.U8(protocol) || !r.U16(gamePort) || !r.U8(players) ||
        !r.U8(maxPlayers) || !r.U8(flags) ||
        !r.Str(name, kMaxNameLen) || !r.Str(map, kMaxMapLen) ||
        !r.Str(mode, kMaxModeLen))
        return false;
    if (gamePort == 0 || maxPlayers == 0 || maxPlayers > 64 ||
        players > maxPlayers)
        return false;
    if (from.ipv4 == 0) return false; // need a real source to join
    out.info.name = CleanField(name, kMaxNameLen, "NewEngine");
    out.info.map = CleanField(map, kMaxMapLen, "");
    out.info.mode = CleanField(mode, kMaxModeLen, "");
    // IP from the datagram source, port from the payload: a reply
    // can only advertise a game server on its own machine.
    out.info.address = {from.ipv4, gamePort};
    out.info.players = players;
    out.info.maxPlayers = maxPlayers;
    out.info.protocolVersion = protocol;
    out.info.password = (flags & 1) != 0;
    // Optional v5 tail; old hosts simply end the packet here.
    if (r.pos < r.size) {
        uint8_t modCount = 0;
        std::string modChecksum;
        if (!r.U8(modCount) || !r.Str(modChecksum, 16))
            return false;
        out.info.modCount = modCount;
        out.info.modChecksum = CleanField(modChecksum, 16, "");
    } else if (flags & 2) {
        out.info.modCount = 1; // modded, count unknown
    }
    out.info.compatible = protocol == kProtocolVersion;
    out.info.pingMs = -1.0f;
    out.info.lastSeen = 0.0;
    return true;
}

// ------------------------------------------------------------- announcer

LanAnnouncer::~LanAnnouncer() { Stop(); }

bool LanAnnouncer::Start(const DiscoveryConfig& config, ServerInfo info,
                         std::string& error) {
    Stop();
    config_ = config;
    config_.ClampAll();
    info_ = std::move(info);
    info_.name = CleanField(info_.name, kMaxNameLen, "NewEngine");
    info_.map = CleanField(info_.map, kMaxMapLen, "");
    info_.mode = CleanField(info_.mode, kMaxModeLen, "");
    if (!socket_.Open(config_.discoveryPort, error,
                      /*enableBroadcast=*/true))
        return false;
    time_ = 0.0;
    announceAccumulator_ = config_.announceIntervalSec; // announce now
    sources_.clear();
    globalTokens_ = config_.maxRepliesPerSec;
    globalLastRefill_ = 0.0;
    stats_ = AnnouncerStats{};
    running_ = true;
    Log(LogLevel::Info,
        "[net] LAN announcer on UDP %u: '%s' map %s players %d/%d "
        "game port %u",
        unsigned(socket_.LocalPort()), info_.name.c_str(),
        info_.map.c_str(), info_.players, info_.maxPlayers,
        unsigned(info_.address.port));
    return true;
}

void LanAnnouncer::Stop() {
    running_ = false;
    socket_.Close();
    sources_.clear();
}

bool LanAnnouncer::AllowReply(const Address& from, double now) {
    // Global bucket first (cheap), then per-source.
    double elapsed = now - globalLastRefill_;
    if (elapsed > 0.0) {
        globalTokens_ = std::min(config_.maxRepliesPerSec,
                                 globalTokens_ +
                                     elapsed * config_.maxRepliesPerSec);
        globalLastRefill_ = now;
    }
    if (globalTokens_ < 1.0) return false;

    SourceLimit* entry = nullptr;
    for (auto& s : sources_)
        if (s.address == from) { entry = &s; break; }
    if (!entry) {
        if (sources_.size() >= 512) {
            // Evict the stalest source rather than grow unbounded
            // under spoofed-source floods.
            auto stalest = std::min_element(
                sources_.begin(), sources_.end(),
                [](const SourceLimit& a, const SourceLimit& b) {
                    return a.lastSeen < b.lastSeen;
                });
            sources_.erase(stalest);
        }
        sources_.push_back({from, config_.maxRepliesPerSecPerAddress,
                            now, now});
        entry = &sources_.back();
    }
    double since = now - entry->lastRefill;
    if (since > 0.0) {
        entry->tokens = std::min(
            config_.maxRepliesPerSecPerAddress,
            entry->tokens + since * config_.maxRepliesPerSecPerAddress);
        entry->lastRefill = now;
    }
    entry->lastSeen = now;
    if (entry->tokens < 1.0) return false;
    entry->tokens -= 1.0;
    globalTokens_ -= 1.0;
    return true;
}

bool LanAnnouncer::ProcessDatagram(const uint8_t* data, size_t size,
                                   const Address& from, double now,
                                   std::vector<uint8_t>& replyOut) {
    replyOut.clear();
    DiscoveryPacket packet;
    if (!DecodeDiscoveryPacket(data, size, from, packet) ||
        packet.type != DiscoveryMsg::Query) {
        stats_.packetsDropped++;
        return false;
    }
    stats_.queriesReceived++;
    if (!AllowReply(from, now)) {
        stats_.repliesRateLimited++;
        return false;
    }
    ServerInfo info = info_;
    info.protocolVersion = kProtocolVersion;
    replyOut = EncodeDiscoveryReply(info, packet.nonce, false);
    stats_.repliesSent++;
    return true;
}

void LanAnnouncer::Tick(float dt) {
    if (!running_) return;
    if (dt < 0.0f) dt = 0.0f;
    if (dt > 0.25f) dt = 0.25f;
    time_ += dt;
    uint8_t buf[kMaxDiscoveryPacket + 64];
    for (int i = 0; i < kMaxPacketsPerTick; ++i) {
        Address from;
        int n = socket_.Recv(from, buf, sizeof(buf));
        if (n <= 0) break;
        std::vector<uint8_t> reply;
        if (ProcessDatagram(buf, size_t(n), from, time_, reply) &&
            !reply.empty())
            socket_.Send(from, reply.data(), reply.size());
    }
    // Prune idle rate-limit entries.
    sources_.erase(
        std::remove_if(sources_.begin(), sources_.end(),
                       [&](const SourceLimit& s) {
                           return time_ - s.lastSeen > 30.0;
                       }),
        sources_.end());

    if (config_.discoveryPort == 0) return; // ephemeral: no broadcast
    announceAccumulator_ += dt;
    if (announceAccumulator_ >= config_.announceIntervalSec) {
        announceAccumulator_ = 0.0;
        ServerInfo info = info_;
        info.protocolVersion = kProtocolVersion;
        std::vector<uint8_t> packet = EncodeDiscoveryReply(
            info, ++announceNonce_, true);
        if (socket_.Send(Address::Broadcast(config_.discoveryPort),
                         packet.data(), packet.size()))
            stats_.announcesSent++;
    }
}

// --------------------------------------------------------------- browser

ServerBrowser::~ServerBrowser() { Stop(); }

bool ServerBrowser::Start(const DiscoveryConfig& config,
                          std::string& error) {
    Stop();
    config_ = config;
    config_.ClampAll();
    if (!querySocket_.Open(0, error, /*enableBroadcast=*/true))
        return false;
    // Best effort: hear unsolicited announces. Another process may
    // own the port exclusively; query/reply still works without it.
    std::string listenError;
    if (config_.discoveryPort != 0)
        listenSocket_.Open(config_.discoveryPort, listenError,
                           /*enableBroadcast=*/true);
    time_ = 0.0;
    queryAccumulator_ = config_.queryIntervalSec; // query on first Tick
    servers_.clear();
    stats_ = BrowserStats{};
    running_ = true;
    return true;
}

void ServerBrowser::Stop() {
    running_ = false;
    querySocket_.Close();
    listenSocket_.Close();
    servers_.clear();
}

void ServerBrowser::SendQuery(const Address& to) {
    lastNonce_ = ++nonceCounter_;
    if (lastNonce_ == 0) lastNonce_ = ++nonceCounter_;
    std::vector<uint8_t> packet = EncodeDiscoveryQuery(lastNonce_);
    // Stamp the round before sending: a reply echoing this nonce
    // proves the query arrived, whenever the send itself reported.
    lastQuerySentAt_ = time_;
    if (querySocket_.Send(to, packet.data(), packet.size()))
        stats_.queriesSent++;
}

void ServerBrowser::Refresh() {
    if (!running_ || config_.discoveryPort == 0) return;
    queryAccumulator_ = 0.0;
    SendQuery(Address::Broadcast(config_.discoveryPort));
}

void ServerBrowser::QueryAddress(const Address& discoveryEndpoint) {
    if (!running_) return;
    SendQuery(discoveryEndpoint);
}

bool ServerBrowser::ProcessDatagram(const uint8_t* data, size_t size,
                                    const Address& from, double now) {
    DiscoveryPacket packet;
    if (!DecodeDiscoveryPacket(data, size, from, packet) ||
        packet.type == DiscoveryMsg::Query) {
        stats_.packetsDropped++;
        return false;
    }
    if (packet.type == DiscoveryMsg::Reply) stats_.repliesReceived++;
    else stats_.announcesReceived++;

    ServerInfo& info = packet.info;
    info.lastSeen = now;
    // Ping only from a reply to our latest query (nonce match);
    // announces carry no timing. EMA smooths jitter.
    float samplePing = -1.0f;
    if (packet.type == DiscoveryMsg::Reply &&
        packet.nonce == lastNonce_ && lastQuerySentAt_ >= 0.0 &&
        now >= lastQuerySentAt_)
        samplePing = float((now - lastQuerySentAt_) * 1000.0);

    for (auto& existing : servers_) {
        if (existing.address == info.address) {
            float oldPing = existing.pingMs;
            existing = info;
            existing.pingMs =
                samplePing < 0.0f ? oldPing
                : oldPing < 0.0f  ? samplePing
                                  : oldPing + (samplePing - oldPing) * 0.4f;
            return true;
        }
    }
    if (int(servers_.size()) >= config_.maxServers) {
        // List full: only replace the stalest entry if it is
        // already past half the timeout, else ignore the newcomer
        // (a flood of fake announces must not evict real servers).
        auto stalest = std::min_element(
            servers_.begin(), servers_.end(),
            [](const ServerInfo& a, const ServerInfo& b) {
                return a.lastSeen < b.lastSeen;
            });
        if (stalest == servers_.end() ||
            now - stalest->lastSeen < config_.serverTimeoutSec * 0.5)
            return true;
        servers_.erase(stalest);
    }
    info.pingMs = samplePing;
    servers_.push_back(std::move(info));
    return true;
}

void ServerBrowser::ExpireStale() {
    size_t before = servers_.size();
    servers_.erase(
        std::remove_if(servers_.begin(), servers_.end(),
                       [&](const ServerInfo& s) {
                           return time_ - s.lastSeen >
                                  config_.serverTimeoutSec;
                       }),
        servers_.end());
    stats_.serversExpired += before - servers_.size();
}

void ServerBrowser::Tick(float dt) {
    if (!running_) return;
    if (dt < 0.0f) dt = 0.0f;
    if (dt > 0.25f) dt = 0.25f;
    time_ += dt;
    uint8_t buf[kMaxDiscoveryPacket + 64];
    for (UdpSocket* socket : {&querySocket_, &listenSocket_}) {
        if (!socket->IsOpen()) continue;
        for (int i = 0; i < kMaxPacketsPerTick; ++i) {
            Address from;
            int n = socket->Recv(from, buf, sizeof(buf));
            if (n <= 0) break;
            ProcessDatagram(buf, size_t(n), from, time_);
        }
    }
    queryAccumulator_ += dt;
    if (queryAccumulator_ >= config_.queryIntervalSec &&
        config_.discoveryPort != 0) {
        queryAccumulator_ = 0.0;
        SendQuery(Address::Broadcast(config_.discoveryPort));
    }
    ExpireStale();
}

std::vector<ServerInfo> ServerBrowser::Servers() const {
    std::vector<ServerInfo> out = servers_;
    std::sort(out.begin(), out.end(),
              [](const ServerInfo& a, const ServerInfo& b) {
                  if (a.compatible != b.compatible) return a.compatible;
                  if (a.Full() != b.Full()) return !a.Full();
                  float pa = a.pingMs < 0.0f ? 1e9f : a.pingMs;
                  float pb = b.pingMs < 0.0f ? 1e9f : b.pingMs;
                  if (pa != pb) return pa < pb;
                  if (a.players != b.players) return a.players > b.players;
                  return a.name < b.name;
              });
    return out;
}

} // namespace ne::net
