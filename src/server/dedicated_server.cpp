// dedicated_server.cpp - see dedicated_server.h.
#include "dedicated_server.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstdarg>
#include <chrono>
#include <cmath>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iostream>
#include <thread>

namespace ne::server {
namespace {

std::string Trim(const std::string& s) {
    size_t b = 0, e = s.size();
    while (b < e && std::isspace((unsigned char)s[b])) ++b;
    while (e > b && std::isspace((unsigned char)s[e - 1])) --e;
    return s.substr(b, e - b);
}
std::string Lower(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(),
                   [](unsigned char c) { return (char)std::tolower(c); });
    return s;
}
// First whitespace-delimited word + the trimmed remainder.
std::string SplitFirst(const std::string& s, std::string& rest) {
    std::string t = Trim(s);
    size_t split = t.find_first_of(" \t");
    if (split == std::string::npos) { rest.clear(); return t; }
    rest = Trim(t.substr(split));
    return t.substr(0, split);
}
bool EndsWithMap(const std::string& s) {
    std::string l = Lower(s);
    return l.size() > 4 && l.compare(l.size() - 4, 4, ".map") == 0;
}
bool LooksLikePath(const std::string& s) {
    return EndsWithMap(s) ||
           s.find('/') != std::string::npos ||
           s.find('\\') != std::string::npos;
}
// "192.168.1.5:27960" -> "192.168.1.5"; bare ip passes through.
std::string IpOnly(const std::string& addr) {
    size_t colon = addr.rfind(':');
    return colon == std::string::npos ? addr : addr.substr(0, colon);
}
bool LooksLikeIp(const std::string& s) {
    int dots = 0;
    for (char c : s) {
        if (c == '.') ++dots;
        else if (!std::isdigit((unsigned char)c)) return false;
    }
    return dots == 3;
}
std::string Fmt(const char* fmt, ...) {
    char buf[1024];
    va_list args;
    va_start(args, fmt);
    std::vsnprintf(buf, sizeof(buf), fmt, args);
    va_end(args);
    return buf;
}
std::string DurationText(double sec) {
    long s = long(sec);
    if (s < 60) return Fmt("%lds", s);
    if (s < 3600) return Fmt("%ldm%02lds", s / 60, s % 60);
    return Fmt("%ldh%02ldm", s / 3600, (s % 3600) / 60);
}

} // namespace

// ------------------------------------------------------------ config
void DedicatedConfig::ClampAll() {
    maxPlayers = std::clamp(maxPlayers, 1, net::kMaxPlayersCap);
    if (name.empty()) name = "NewEngine Dedicated";
    if (name.size() > 48) name.resize(48); // discovery wire cap
    if (mode.empty()) mode = "LAN";
    if (mode.size() > 24) mode.resize(24);
    std::vector<std::string> rotation;
    for (auto& m : mapRotation) {
        std::string t = Trim(m);
        if (!t.empty()) rotation.push_back(t);
    }
    mapRotation = rotation.empty()
                      ? std::vector<std::string>{"mp_lobby"}
                      : rotation;
    if (!std::isfinite(mapDurationSec) || mapDurationSec < 0)
        mapDurationSec = 0;
    if (!std::isfinite(resumeGraceSec) || resumeGraceSec < 0)
        resumeGraceSec = 0;
    if (resumeGraceSec > 3600) resumeGraceSec = 3600;
    if (!std::isfinite(statsIntervalSec) || statsIntervalSec < 0)
        statsIntervalSec = 0;
    discovery.ClampAll();
}

std::vector<std::string> ParseMapRotation(const std::string& text) {
    std::vector<std::string> out;
    std::string cur;
    auto flush = [&] {
        std::string t = Trim(cur);
        if (!t.empty()) out.push_back(t);
        cur.clear();
    };
    for (char c : text) {
        if (c == ',' || c == ';') flush();
        else cur += c;
    }
    flush();
    return out;
}

void ParseMapEntry(const std::string& entry, std::string& name,
                   uint32_t& seedOverride) {
    name = Trim(entry);
    seedOverride = 0;
    size_t at = name.rfind('@');
    if (at == std::string::npos || at == 0 ||
        at + 1 >= name.size())
        return;
    uint32_t seed = 0;
    if (!game::ParseTerrainSeed(name.substr(at + 1), seed) ||
        seed == 0)
        return; // not a seed suffix; '@' is part of the name
    seedOverride = seed;
    name = Trim(name.substr(0, at));
}

DedicatedConfig DedicatedConfig::FromConfig(const Config& config) {
    DedicatedConfig cfg;
    cfg.name = config.Get("server.name", "");
    if (cfg.name.empty()) cfg.name = config.Get("net.serverName", "");
    int port = config.GetInt("server.port", 0);
    if (port <= 0) port = config.GetInt("net.port", net::kDefaultPort);
    cfg.port = uint16_t(std::clamp(port, 0, 65535));
    cfg.maxPlayers = config.GetInt("server.maxPlayers", 0);
    if (cfg.maxPlayers <= 0)
        cfg.maxPlayers = config.GetInt("net.maxPlayers", 16);
    std::string rotation = config.Get("server.mapRotation", "");
    if (!rotation.empty()) {
        cfg.mapRotation = ParseMapRotation(rotation);
    } else {
        std::string map = config.Get("game.map", "mp_lobby");
        cfg.mapRotation = {map.empty() ? "mp_lobby" : map};
    }
    cfg.mapDurationSec = config.GetFloat("server.mapDuration", 1800.0f);
    cfg.resumeGraceSec = config.GetFloat("server.resumeGrace", 30.0f);
    cfg.mode = config.Get("server.mode", "");
    if (cfg.mode.empty()) cfg.mode = config.Get("game.mode", "LAN");
    cfg.motd = config.Get("server.motd", "");
    cfg.statsIntervalSec =
        config.GetFloat("server.statsInterval", 30.0f);
    cfg.statsLogPath =
        config.Get("server.statsLog", "server_stats.log");
    cfg.banFilePath = config.Get("server.banFile", "bans.txt");
    cfg.discovery = net::DiscoveryConfig::FromConfig(config);
    cfg.validation = net::ValidationConfig::FromConfig(config);
    cfg.ClampAll();
    return cfg;
}

// ------------------------------------------------------------ bans
bool BanEntry::Matches(const std::string& playerName,
                       const std::string& playerIp) const {
    if (!ip.empty() && ip == IpOnly(playerIp)) return true;
    if (!name.empty() && Lower(name) == Lower(playerName)) return true;
    return false;
}

bool DedicatedServer::IsBanned(const std::string& name,
                               const std::string& ip,
                               const BanEntry** hit) const {
    for (const auto& ban : bans_) {
        if (ban.Matches(name, ip)) {
            if (hit) *hit = &ban;
            return true;
        }
    }
    return false;
}

void DedicatedServer::AddBan(BanEntry ban) {
    ban.ip = IpOnly(Trim(ban.ip));
    ban.name = Trim(ban.name);
    if (ban.ip.empty() && ban.name.empty()) return;
    for (auto& existing : bans_) {
        if (Lower(existing.name) == Lower(ban.name) &&
            existing.ip == ban.ip) {
            existing.reason = ban.reason; // refresh, no duplicate
            std::string error;
            SaveBans(error);
            return;
        }
    }
    bans_.push_back(std::move(ban));
    ++bansIssued_;
    std::string error;
    if (!SaveBans(error))
        Log(LogLevel::Warning, "server: ban not persisted: %s",
            error.c_str());
}

bool DedicatedServer::RemoveBan(const std::string& nameOrIp) {
    std::string want = Lower(Trim(nameOrIp));
    size_t before = bans_.size();
    bans_.erase(std::remove_if(bans_.begin(), bans_.end(),
                               [&](const BanEntry& b) {
                                   return Lower(b.name) == want ||
                                          Lower(b.ip) == want;
                               }),
                bans_.end());
    if (bans_.size() == before) return false;
    std::string error;
    SaveBans(error);
    return true;
}

// Ban file: one ban per line, tab-separated ip / name / reason
// (either of ip/name may be empty). '#' comments. Hand-editable.
bool DedicatedServer::LoadBans(std::string& error) {
    bans_.clear();
    if (config_.banFilePath.empty()) return true;
    std::ifstream in(config_.banFilePath);
    if (!in) return true; // first run: no bans yet
    std::string line;
    while (std::getline(in, line)) {
        std::string t = Trim(line);
        if (t.empty() || t[0] == '#') continue;
        BanEntry ban;
        size_t p1 = t.find('\t');
        size_t p2 = p1 == std::string::npos
                        ? std::string::npos
                        : t.find('\t', p1 + 1);
        if (p1 == std::string::npos) {
            // Bare token: ip if it looks like one, else a name.
            if (LooksLikeIp(t)) ban.ip = t; else ban.name = t;
        } else {
            ban.ip = Trim(t.substr(0, p1));
            ban.name = Trim(t.substr(p1 + 1, p2 == std::string::npos
                                                 ? std::string::npos
                                                 : p2 - p1 - 1));
            if (p2 != std::string::npos)
                ban.reason = Trim(t.substr(p2 + 1));
        }
        if (!ban.ip.empty() || !ban.name.empty())
            bans_.push_back(std::move(ban));
    }
    Log(LogLevel::Info, "server: loaded %zu ban(s) from %s",
        bans_.size(), config_.banFilePath.c_str());
    (void)error;
    return true;
}

bool DedicatedServer::SaveBans(std::string& error) const {
    if (config_.banFilePath.empty()) return true;
    std::ofstream out(config_.banFilePath, std::ios::trunc);
    if (!out) {
        error = "cannot write " + config_.banFilePath;
        return false;
    }
    out << "# NewEngine dedicated server bans: ip<TAB>name<TAB>reason\n";
    for (const auto& ban : bans_)
        out << ban.ip << '\t' << ban.name << '\t' << ban.reason
            << '\n';
    return bool(out);
}

// ------------------------------------------------------------ stats
std::string FormatStatsLine(const ServerStatsSnapshot& s) {
    return Fmt(
        "stats uptime=%.0fs map=%s players=%d/%d peak=%d joins=%llu "
        "leaves=%llu kicks=%llu bans=%llu banned_rejected=%llu "
        "map_changes=%llu restarts=%llu commands=%llu tick=%u "
        "pkt_in=%llu pkt_out=%llu bytes_in=%llu bytes_out=%llu "
        "in_Bps=%.0f out_Bps=%.0f snapshots=%llu dropped=%llu "
        "rate_limited=%llu names_rejected=%llu resumes=%llu "
        "violations=%llu "
        "tick_ms_avg=%.3f tick_ms_max=%.3f",
        s.uptimeSec, s.map.c_str(), s.players, s.maxPlayers,
        s.peakPlayers,
        (unsigned long long)s.totalJoins,
        (unsigned long long)s.totalLeaves,
        (unsigned long long)s.kicks,
        (unsigned long long)s.bansIssued,
        (unsigned long long)s.bannedJoinsRejected,
        (unsigned long long)s.mapChanges,
        (unsigned long long)s.restarts,
        (unsigned long long)s.consoleCommands, s.simTick,
        (unsigned long long)s.net.packetsReceived,
        (unsigned long long)s.net.packetsSent,
        (unsigned long long)s.net.bytesReceived,
        (unsigned long long)s.net.bytesSent, s.bytesReceivedPerSec,
        s.bytesSentPerSec,
        (unsigned long long)s.net.snapshotsSent,
        (unsigned long long)s.net.packetsDropped,
        (unsigned long long)s.net.packetsRateLimited,
        (unsigned long long)s.net.namesRejected,
        (unsigned long long)s.net.resumes,
        (unsigned long long)s.validationViolations, s.tickAvgMs,
        s.tickMaxMs);
}

ServerStatsSnapshot DedicatedServer::StatsSnapshot() const {
    ServerStatsSnapshot s;
    s.uptimeSec = uptime_;
    s.map = currentMap_;
    s.players = netServer_.PlayerCount();
    s.maxPlayers = config_.maxPlayers;
    s.peakPlayers = peakPlayers_;
    s.totalJoins = totalJoins_;
    s.totalLeaves = totalLeaves_;
    s.kicks = kicks_;
    s.bansIssued = bansIssued_;
    s.bannedJoinsRejected = bannedJoinsRejected_;
    s.mapChanges = mapChanges_;
    s.restarts = restarts_;
    s.consoleCommands = consoleCommands_;
    s.simTick = netServer_.TickCount();
    s.net = netServer_.Stats();
    s.validationViolations =
        netServer_.GetValidationStats().violations;
    if (sampleWindowSec_ > 0.01) {
        s.bytesSentPerSec = double(s.net.bytesSent - lastBytesSent_) /
                            sampleWindowSec_;
        s.bytesReceivedPerSec =
            double(s.net.bytesReceived - lastBytesReceived_) /
            sampleWindowSec_;
    }
    if (tickCostSamples_ > 0)
        s.tickAvgMs = tickCostSumMs_ / double(tickCostSamples_);
    s.tickMaxMs = tickCostMaxMs_;
    return s;
}

std::string DedicatedServer::LogStatsNow() {
    ServerStatsSnapshot snap = StatsSnapshot();
    std::string line = FormatStatsLine(snap);
    Log(LogLevel::Info, "server: %s", line.c_str());
    if (!config_.statsLogPath.empty()) {
        bool writeHeader = false;
        if (!statsFileHeaderChecked_) {
            statsFileHeaderChecked_ = true;
            std::ifstream existing(config_.statsLogPath);
            writeHeader = !existing ||
                          existing.peek() == std::ifstream::traits_type::eof();
        }
        std::ofstream out(config_.statsLogPath, std::ios::app);
        if (out) {
            if (writeHeader)
                out << "# NewEngine dedicated server stats "
                       "(key=value, one sample per line)\n";
            out << line << '\n';
        } else {
            Log(LogLevel::Warning,
                "server: cannot append stats to %s",
                config_.statsLogPath.c_str());
        }
    }
    // Reset the rate / tick-cost window.
    sampleWindowSec_ = 0;
    lastBytesSent_ = snap.net.bytesSent;
    lastBytesReceived_ = snap.net.bytesReceived;
    tickCostSumMs_ = tickCostMaxMs_ = 0;
    tickCostSamples_ = 0;
    return line;
}

// ------------------------------------------------------------ lifecycle
DedicatedServer::~DedicatedServer() { Stop(); }

void DedicatedServer::Emit(const std::string& text) {
    if (onConsoleOutput) onConsoleOutput(text);
    else Log(LogLevel::Info, "server: %s", text.c_str());
}

bool DedicatedServer::Start(const DedicatedConfig& config,
                            std::string& error) {
    if (running_) { error = "already running"; return false; }
    config_ = config;
    config_.ClampAll();
    quitRequested_ = false;
    uptime_ = mapElapsed_ = statsAccumulator_ = 0;
    banSweepAccumulator_ = sampleWindowSec_ = 0;
    peakPlayers_ = 0;
    totalJoins_ = totalLeaves_ = kicks_ = bansIssued_ = 0;
    bannedJoinsRejected_ = mapChanges_ = restarts_ = 0;
    consoleCommands_ = 0;
    lastBytesSent_ = lastBytesReceived_ = 0;
    tickCostSumMs_ = tickCostMaxMs_ = 0;
    tickCostSamples_ = 0;
    statsFileHeaderChecked_ = false;
    {
        std::lock_guard<std::mutex> lock(consoleMutex_);
        consoleQueue_.clear();
    }

    std::string banError;
    LoadBans(banError);

    // First rotation entry. A .map that fails to load at boot is a
    // warning, not fatal: serve the flat world under that name so
    // the operator can fix the path with `map` without a restart.
    mapIndex_ = 0;
    std::string firstMap;
    ParseMapEntry(config_.mapRotation[0], firstMap,
                  currentSeedOverride_);
    std::string mapError;
    if (!ApplyMap(firstMap, mapError))
        Log(LogLevel::Warning,
            "server: %s - serving flat world as '%s'",
            mapError.c_str(), firstMap.c_str());
    currentMap_ = firstMap;

    netServer_.SetServerName(config_.name);
    netServer_.SetResumeGraceSec(float(config_.resumeGraceSec));
    PublishMap(); // generation for ConnectAccept / MapChange
    netServer_.SetValidationConfig(config_.validation);
    if (!netServer_.Start(config_.port, config_.maxPlayers, error))
        return false;
    running_ = true;

    if (config_.discovery.enabled && config_.discovery.announce) {
        std::string annError;
        if (!announcer_.Start(config_.discovery, AnnouncerInfo(),
                              annError))
            Log(LogLevel::Warning,
                "server: LAN announcer not started (%s); "
                "join by IP still works",
                annError.c_str());
    }

    Log(LogLevel::Info,
        "server: '%s' dedicated on UDP %u, max %d players, map %s "
        "(rotation %zu, %s), mode %s, %zu ban(s) loaded",
        config_.name.c_str(), unsigned(netServer_.Port()),
        config_.maxPlayers, currentMap_.c_str(),
        config_.mapRotation.size(),
        config_.mapDurationSec > 0
            ? Fmt("rotate every %s",
                  DurationText(config_.mapDurationSec).c_str())
                  .c_str()
            : "no auto-rotate",
        config_.mode.c_str(), bans_.size());
    Emit(Fmt("dedicated server '%s' on port %u, map %s - "
             "type 'help' for admin commands",
             config_.name.c_str(), unsigned(netServer_.Port()),
             currentMap_.c_str()));
    return true;
}

void DedicatedServer::Stop() {
    if (!running_) return;
    LogStatsNow(); // final sample before the counters vanish
    announcer_.Stop();
    netServer_.Stop(); // notifies clients
    running_ = false;
    Log(LogLevel::Info, "server: stopped after %s, %llu join(s), "
                        "peak %d player(s)",
        DurationText(uptime_).c_str(),
        (unsigned long long)totalJoins_, peakPlayers_);
}

net::ServerInfo DedicatedServer::AnnouncerInfo() const {
    net::ServerInfo info;
    info.name = config_.name;
    info.map = currentMap_;
    if (info.map.size() > 48) info.map.resize(48);
    info.mode = config_.mode;
    info.address = {0, netServer_.Port()};
    info.players = netServer_.PlayerCount();
    info.maxPlayers = config_.maxPlayers;
    info.protocolVersion = net::kProtocolVersion;
    return info;
}

// Load (or clear) the sim world for a map name. Bare names run on
// the flat fallback world; .map paths must load or this fails and
// the previous world is kept.
bool DedicatedServer::ApplyMap(const std::string& name,
                               std::string& error) {
    if (!LooksLikePath(name)) {
        loadedMap_ = app::LoadedMap{};
        netServer_.SetSpawnPoints({}); // ring around origin
        return true;
    }
    app::LoadedMap loaded;
    if (!app::LoadMapFile(name, loaded, error)) {
        error = "cannot load map '" + name + "': " + error;
        return false;
    }
    std::vector<net::SpawnPoint> spawns;
    if (loaded.data)
        for (const auto& sp : loaded.data->spawns)
            spawns.push_back({sp.origin, sp.yaw});
    loadedMap_ = std::move(loaded);
    netServer_.SetSpawnPoints(std::move(spawns));
    Log(LogLevel::Info, "server: map '%s' loaded (%zu spawn(s))",
        name.c_str(),
        loadedMap_.data ? loadedMap_.data->spawns.size() : 0);
    return true;
}

void DedicatedServer::PublishMap() {
    if (const game::MapPreset* preset =
            game::FindMapPreset(currentMap_)) {
        if (!preset->authored) {
            netServer_.SetMapInfo(
                preset->id, true,
                preset->EffectiveSeed(currentSeedOverride_),
                uint8_t(preset->biome), preset->sizeMeters);
            return;
        }
        netServer_.SetMapInfo(preset->id, false, 0);
        return;
    }
    netServer_.SetMapInfo(currentMap_, false, 0);
}

void DedicatedServer::RespawnAll(const char* why) {
    for (const auto& p : netServer_.Players())
        netServer_.RespawnPlayer(p.id);
    if (netServer_.PlayerCount() > 0)
        netServer_.BroadcastChat(why);
}

bool DedicatedServer::ChangeMap(const std::string& name,
                                std::string& error) {
    std::string entry = Trim(name);
    if (entry.empty()) { error = "no map name given"; return false; }
    std::string target;
    uint32_t seedOverride = 0;
    ParseMapEntry(entry, target, seedOverride);
    if (!ApplyMap(target, error)) return false;
    currentMap_ = target;
    currentSeedOverride_ = seedOverride;
    // Keep the rotation cursor in sync when the target is an entry.
    for (size_t i = 0; i < config_.mapRotation.size(); ++i)
        if (Lower(config_.mapRotation[i]) == Lower(entry) ||
            Lower(config_.mapRotation[i]) == Lower(target)) {
            mapIndex_ = int(i);
            break;
        }
    mapElapsed_ = 0;
    ++mapChanges_;
    PublishMap(); // v4: clients auto-load before respawn snapshots
    RespawnAll(Fmt("map changed to %s", target.c_str()).c_str());
    if (announcer_.IsRunning()) announcer_.SetInfo(AnnouncerInfo());
    Log(LogLevel::Info, "server: map changed to %s (next: %s)",
        target.c_str(), NextMap().c_str());
    return true;
}

std::string DedicatedServer::NextMap() const {
    if (config_.mapRotation.empty()) return currentMap_;
    size_t next = (size_t(mapIndex_) + 1) % config_.mapRotation.size();
    return config_.mapRotation[next];
}

bool DedicatedServer::RotateToNextMap(std::string& error) {
    return ChangeMap(NextMap(), error);
}

bool DedicatedServer::RestartMap(std::string& error) {
    if (!ApplyMap(currentMap_, error)) return false;
    mapElapsed_ = 0;
    ++restarts_;
    PublishMap(); // new generation: clients reload the same map
    RespawnAll(Fmt("map restarted: %s", currentMap_.c_str()).c_str());
    Log(LogLevel::Info, "server: map restarted: %s",
        currentMap_.c_str());
    return true;
}

double DedicatedServer::MapRemainingSec() const {
    if (config_.mapDurationSec <= 0) return -1;
    return std::max(0.0, config_.mapDurationSec - mapElapsed_);
}

// ------------------------------------------------------------ tick
void DedicatedServer::FeedConsoleLine(std::string line) {
    std::lock_guard<std::mutex> lock(consoleMutex_);
    if (consoleQueue_.size() < 256) // a runaway pipe can't OOM us
        consoleQueue_.push_back(std::move(line));
}

void DedicatedServer::DrainEvents() {
    net::NetEvent ev;
    while (netServer_.PollEvent(ev)) {
        using Type = net::NetEvent::Type;
        if (ev.type == Type::PlayerJoined ||
            ev.type == Type::PlayerReconnected) {
            bool resumed = ev.type == Type::PlayerReconnected;
            if (!resumed) {
                ++totalJoins_;
                peakPlayers_ = std::max(
                    peakPlayers_, netServer_.PlayerCount());
            }
            Emit(Fmt("player %s: %s (id %u, %d/%d online)",
                     resumed ? "reconnected" : "joined",
                     ev.name.c_str(), ev.playerId,
                     netServer_.PlayerCount(), config_.maxPlayers));
            if (!resumed && !config_.motd.empty())
                netServer_.BroadcastChat(config_.motd);
            // Ban check needs the address: look the player up.
            for (const auto& p : netServer_.Players()) {
                if (p.id != ev.playerId) continue;
                const BanEntry* hit = nullptr;
                if (IsBanned(p.name, p.address.ToString(), &hit)) {
                    ++bannedJoinsRejected_;
                    Emit(Fmt("banned player rejected: %s (%s)%s%s",
                             p.name.c_str(),
                             p.address.ToString().c_str(),
                             hit->reason.empty() ? "" : " - ",
                             hit->reason.c_str()));
                    netServer_.KickPlayer(
                        p.id, hit->reason.empty()
                                  ? "banned"
                                  : "banned: " + hit->reason);
                }
                break;
            }
        } else if (ev.type == Type::PlayerLeft) {
            ++totalLeaves_;
            Emit(Fmt("player left: %s (%s)", ev.name.c_str(),
                     ev.text.c_str()));
        } else if (ev.type == Type::Chat) {
            Emit(Fmt("chat <%s> %s", ev.name.c_str(),
                     ev.text.c_str()));
        } else if (ev.type == Type::Validation) {
            Log(LogLevel::Warning, "server: validation: %s %s",
                ev.name.c_str(), ev.text.c_str());
        }
        // ServerMessage = our own BroadcastChat (say/motd/map
        // notices), already logged at the source; don't echo it.
    }
}

void DedicatedServer::EnforceBans() {
    for (const auto& p : netServer_.Players()) {
        const BanEntry* hit = nullptr;
        if (IsBanned(p.name, p.address.ToString(), &hit)) {
            ++bannedJoinsRejected_;
            netServer_.KickPlayer(
                p.id, hit->reason.empty() ? "banned"
                                          : "banned: " + hit->reason);
        }
    }
}

void DedicatedServer::Tick(float dt) {
    if (!running_) return;
    auto tickStart = std::chrono::steady_clock::now();
    dt = std::clamp(dt, 0.0f, 0.25f);
    uptime_ += dt;
    mapElapsed_ += dt;
    sampleWindowSec_ += dt;

    // Admin console first, so kick/map/quit land before this
    // frame's snapshots go out.
    {
        std::deque<std::string> lines;
        {
            std::lock_guard<std::mutex> lock(consoleMutex_);
            lines.swap(consoleQueue_);
        }
        for (const auto& line : lines) {
            std::string output;
            ExecuteCommand(line, output);
            if (!output.empty()) Emit(output);
        }
    }

    netServer_.Tick(dt, loadedMap_.valid() ? &loadedMap_.world
                                           : nullptr);
    DrainEvents();

    banSweepAccumulator_ += dt;
    if (banSweepAccumulator_ >= 0.5) {
        banSweepAccumulator_ = 0;
        EnforceBans();
    }

    if (announcer_.IsRunning()) {
        announcer_.SetInfo(AnnouncerInfo());
        announcer_.Tick(dt);
    }

    if (config_.mapDurationSec > 0 &&
        mapElapsed_ >= config_.mapDurationSec &&
        config_.mapRotation.size() > 1) {
        std::string error;
        Emit(Fmt("map time up, rotating %s -> %s",
                 currentMap_.c_str(), NextMap().c_str()));
        if (!RotateToNextMap(error)) {
            Emit("rotation failed: " + error +
                 " (staying on " + currentMap_ + ")");
            mapElapsed_ = 0; // retry after another full duration
        }
    } else if (config_.mapDurationSec > 0 &&
               mapElapsed_ >= config_.mapDurationSec) {
        mapElapsed_ = 0; // single-map rotation: just reset
    }

    if (config_.statsIntervalSec > 0) {
        statsAccumulator_ += dt;
        if (statsAccumulator_ >= config_.statsIntervalSec) {
            statsAccumulator_ = 0;
            LogStatsNow();
        }
    }

    double costMs = std::chrono::duration<double, std::milli>(
                        std::chrono::steady_clock::now() - tickStart)
                        .count();
    tickCostSumMs_ += costMs;
    tickCostMaxMs_ = std::max(tickCostMaxMs_, costMs);
    ++tickCostSamples_;
}

// ------------------------------------------------------------ console
bool DedicatedServer::FindPlayer(const std::string& selector,
                                 net::NetPlayerInfo& out,
                                 std::string& error) const {
    auto players = netServer_.Players();
    if (players.empty()) { error = "no players connected"; return false; }
    // Numeric selector = entity id.
    bool numeric = !selector.empty() &&
                   std::all_of(selector.begin(), selector.end(),
                               [](unsigned char c) {
                                   return std::isdigit(c);
                               });
    if (numeric) {
        uint32_t id = uint32_t(std::strtoul(selector.c_str(),
                                            nullptr, 10));
        for (const auto& p : players)
            if (p.id == id) { out = p; return true; }
        error = "no player with id " + selector;
        return false;
    }
    std::string want = Lower(selector);
    for (const auto& p : players)
        if (Lower(p.name) == want) { out = p; return true; }
    std::vector<net::NetPlayerInfo> partial;
    for (const auto& p : players)
        if (Lower(p.name).find(want) != std::string::npos)
            partial.push_back(p);
    if (partial.size() == 1) { out = partial[0]; return true; }
    if (partial.empty()) {
        error = "no player matching '" + selector + "'";
        return false;
    }
    error = "'" + selector + "' is ambiguous:";
    for (const auto& p : partial)
        error += Fmt(" %s(id %u)", p.name.c_str(), p.id);
    return false;
}

bool DedicatedServer::ExecuteCommand(const std::string& line,
                                     std::string& output) {
    std::string rest;
    std::string cmd = Lower(SplitFirst(line, rest));
    if (cmd.empty()) { output.clear(); return true; }
    ++consoleCommands_;

    if (cmd == "help" || cmd == "?") {
        output =
            "admin commands:\n"
            "  status                 server / map / rotation\n"
            "  players                list connected players\n"
            "  kick <id|name> [reason]\n"
            "  ban <id|name|ip> [reason]   kick + persist ban\n"
            "  unban <name|ip>        remove a ban\n"
            "  bans                   list bans\n"
            "  say <text...>          broadcast as SERVER\n"
            "  map [name|next]        show / change map\n"
            "  restart                reload map, respawn all\n"
            "  stats                  log a stats sample now\n"
            "  quit                   stop the server";
        return true;
    }
    if (cmd == "status") {
        double remaining = MapRemainingSec();
        output = Fmt(
            "'%s' port %u map %s (rotation %d/%zu, next %s, %s) "
            "players %d/%d peak %d uptime %s bans %zu",
            config_.name.c_str(), unsigned(netServer_.Port()),
            currentMap_.c_str(), mapIndex_ + 1,
            config_.mapRotation.size(), NextMap().c_str(),
            remaining < 0
                ? "no auto-rotate"
                : Fmt("rotates in %s",
                      DurationText(remaining).c_str()).c_str(),
            netServer_.PlayerCount(), config_.maxPlayers,
            peakPlayers_, DurationText(uptime_).c_str(),
            bans_.size());
        return true;
    }
    if (cmd == "players" || cmd == "list") {
        auto players = netServer_.Players();
        if (players.empty()) { output = "no players connected"; return true; }
        output = Fmt("%zu player(s):", players.size());
        for (const auto& p : players)
            output += Fmt("\n  id %u  %s  %s  ping %.0fms  "
                          "squad %d/%d%s",
                          p.id, p.name.c_str(),
                          p.address.ToString().c_str(),
                          double(p.rttMs), p.squadId, p.squadSlot,
                          p.downed ? "  DOWNED" : "");
        return true;
    }
    if (cmd == "kick") {
        std::string reason;
        std::string selector = SplitFirst(rest, reason);
        if (selector.empty()) {
            output = "usage: kick <id|name> [reason]";
            return false;
        }
        net::NetPlayerInfo player;
        std::string error;
        if (!FindPlayer(selector, player, error)) {
            output = "kick: " + error;
            return false;
        }
        netServer_.KickPlayer(player.id,
                              reason.empty() ? "kicked by admin"
                                             : reason);
        ++kicks_;
        output = Fmt("kicked %s (id %u)%s%s", player.name.c_str(),
                     player.id, reason.empty() ? "" : ": ",
                     reason.c_str());
        return true;
    }
    if (cmd == "ban") {
        std::string reason;
        std::string selector = SplitFirst(rest, reason);
        if (selector.empty()) {
            output = "usage: ban <id|name|ip> [reason]";
            return false;
        }
        BanEntry ban;
        ban.reason = reason;
        net::NetPlayerInfo player;
        std::string error;
        if (FindPlayer(selector, player, error)) {
            ban.name = player.name;
            ban.ip = IpOnly(player.address.ToString());
            netServer_.KickPlayer(player.id,
                                  reason.empty() ? "banned by admin"
                                                 : "banned: " + reason);
            ++kicks_;
            AddBan(ban);
            output = Fmt("banned %s (%s)%s%s", ban.name.c_str(),
                         ban.ip.c_str(), reason.empty() ? "" : ": ",
                         reason.c_str());
            return true;
        }
        // Not connected: ban by raw ip or name for when they show up.
        if (LooksLikeIp(selector)) ban.ip = selector;
        else ban.name = selector;
        AddBan(ban);
        output = Fmt("banned %s%s%s (not currently connected)",
                     selector.c_str(), reason.empty() ? "" : ": ",
                     reason.c_str());
        return true;
    }
    if (cmd == "unban") {
        if (rest.empty()) {
            output = "usage: unban <name|ip>";
            return false;
        }
        if (!RemoveBan(rest)) {
            output = "unban: no ban matching '" + rest + "'";
            return false;
        }
        output = "unbanned " + rest;
        return true;
    }
    if (cmd == "bans") {
        if (bans_.empty()) { output = "no bans"; return true; }
        output = Fmt("%zu ban(s):", bans_.size());
        for (const auto& ban : bans_)
            output += Fmt("\n  ip=%s name=%s%s%s",
                          ban.ip.empty() ? "-" : ban.ip.c_str(),
                          ban.name.empty() ? "-" : ban.name.c_str(),
                          ban.reason.empty() ? "" : "  ",
                          ban.reason.c_str());
        return true;
    }
    if (cmd == "say") {
        if (rest.empty()) { output = "usage: say <text...>"; return false; }
        netServer_.BroadcastChat(rest);
        output = "SERVER: " + rest;
        return true;
    }
    if (cmd == "map") {
        if (rest.empty()) {
            std::string rotation;
            for (size_t i = 0; i < config_.mapRotation.size(); ++i)
                rotation += (i ? ", " : "") +
                            config_.mapRotation[i] +
                            (int(i) == mapIndex_ ? " (current)" : "");
            output = "map " + currentMap_ + " | rotation: " +
                     rotation;
            return true;
        }
        std::string error;
        bool ok = Lower(rest) == "next" ? RotateToNextMap(error)
                                        : ChangeMap(rest, error);
        output = ok ? "map changed to " + currentMap_
                    : "map: " + error;
        return ok;
    }
    if (cmd == "restart") {
        std::string error;
        bool ok = RestartMap(error);
        output = ok ? "map restarted: " + currentMap_
                    : "restart: " + error;
        return ok;
    }
    if (cmd == "stats") {
        output = LogStatsNow();
        return true;
    }
    if (cmd == "quit" || cmd == "exit" || cmd == "shutdown") {
        quitRequested_ = true;
        output = "shutting down";
        return true;
    }
    output = "unknown command '" + cmd + "' - try 'help'";
    return false;
}

// ------------------------------------------------------------ CLI
bool WantsDedicatedServer(int argc, char** argv) {
    for (int i = 1; i < argc; ++i)
        if (std::strcmp(argv[i], "--dedicated") == 0 ||
            std::strcmp(argv[i], "--server") == 0)
            return true;
    return false;
}

namespace {
std::atomic<bool> gSignalQuit{false};
void OnSignal(int) { gSignalQuit.store(true); }
bool FileExists(const std::string& path) {
    std::ifstream in(path);
    return bool(in);
}
} // namespace

int RunDedicatedServerCli(int argc, char** argv) {
    std::string configPath;
    std::vector<std::pair<std::string, std::string>> overrides;
    double runSeconds = 0;
    for (int i = 1; i < argc; ++i) {
        std::string arg = argv[i];
        auto next = [&](const char* what) -> std::string {
            if (i + 1 >= argc) {
                std::fprintf(stderr, "server: %s needs a value\n",
                             what);
                return {};
            }
            return argv[++i];
        };
        if (arg == "--dedicated" || arg == "--server") continue;
        else if (arg == "--config" || arg == "-config")
            configPath = next("--config");
        else if (arg == "-set" || arg == "--set") {
            std::string name = next("-set");
            overrides.emplace_back(name, next("-set value"));
        } else if (arg == "--port")
            overrides.emplace_back("server.port", next("--port"));
        else if (arg == "--map")
            overrides.emplace_back("server.mapRotation",
                                   next("--map"));
        else if (arg == "--name")
            overrides.emplace_back("server.name", next("--name"));
        else if (arg == "--max-players")
            overrides.emplace_back("server.maxPlayers",
                                   next("--max-players"));
        else if (arg == "--run-seconds")
            runSeconds = std::atof(next("--run-seconds").c_str());
        else if (arg == "--help" || arg == "-h") {
            std::printf(
                "NewEngine dedicated server (headless, no window)\n"
                "  --dedicated            run as dedicated server\n"
                "  --config <path>        config file (default: "
                "server.cfg if present, else config.cfg)\n"
                "  -set <name> <value>    override a config var\n"
                "  --port N  --map <name>  --name <text>  "
                "--max-players N\n"
                "  --run-seconds N        exit cleanly after N "
                "seconds (smoke tests)\n"
                "Admin console on stdin: help/status/players/kick/"
                "ban/unban/bans/say/map/restart/stats/quit\n");
            return 0;
        } else {
            std::fprintf(stderr, "server: unknown argument '%s'\n",
                         arg.c_str());
            return 2;
        }
    }
    if (configPath.empty())
        configPath = FileExists("server.cfg") ? "server.cfg"
                                              : "config.cfg";

    Config config;
    if (!config.LoadFile(configPath))
        Log(LogLevel::Warning,
            "server: no config at %s, using defaults",
            configPath.c_str());
    for (auto& [name, value] : overrides) config.Set(name, value);
    DedicatedConfig serverCfg = DedicatedConfig::FromConfig(config);

    DedicatedServer server;
    server.onConsoleOutput = [](const std::string& text) {
        std::printf("%s\n", text.c_str());
        std::fflush(stdout);
    };
    std::string error;
    if (!server.Start(serverCfg, error)) {
        std::fprintf(stderr, "server: failed to start: %s\n",
                     error.c_str());
        return 1;
    }

    // stdin admin console on a detached reader thread: getline
    // blocks, and a quit from signal/run-seconds must not wait on
    // it. Lines land in the server's queue and execute on the main
    // thread in Tick, so all game state stays single-threaded.
    std::thread consoleThread([&server] {
        std::string line;
        while (std::getline(std::cin, line))
            server.FeedConsoleLine(line);
    });
    consoleThread.detach();

    gSignalQuit.store(false);
    std::signal(SIGINT, OnSignal);
    std::signal(SIGTERM, OnSignal);

    auto last = std::chrono::steady_clock::now();
    auto started = last;
    while (!server.QuitRequested() && !gSignalQuit.load()) {
        auto now = std::chrono::steady_clock::now();
        float dt = std::chrono::duration<float>(now - last).count();
        last = now;
        server.Tick(dt);
        if (runSeconds > 0 &&
            std::chrono::duration<double>(now - started).count() >=
                runSeconds)
            break;
        // ~250 Hz wakeups: NetServer fixed-steps the 60 Hz sim and
        // polls the socket each Tick, so input latency stays low
        // without busy-spinning a core.
        std::this_thread::sleep_for(std::chrono::milliseconds(4));
    }
    server.Stop();
    return 0;
}

} // namespace ne::server
