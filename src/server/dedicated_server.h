// dedicated_server.h - headless dedicated server mode.
//
//   NewEngine --dedicated [--config server.cfg]
//             [-set server.port 27960] [--port N] [--map <name>]
//             [--run-seconds N]
//
// No window, no renderer, no local player: just the authoritative
// net::NetServer (60 Hz sim, 20 Hz snapshots) + LAN announcer,
// ticked from a plain sleep-paced loop, with an admin console on
// stdin. This is the host you leave running on a spare box / VPS
// for friends to join by IP or from the lobby server browser.
//
// Config file (same set/seta format as config.cfg; see server.cfg
// in the repo root for a commented sample). Keys, all optional:
//   server.name          display name (fallback net.serverName)
//   server.port          UDP game port (0/unset = net.port, 27960)
//   server.maxPlayers    1..64 (fallback net.maxPlayers, 16)
//   server.mapRotation   comma/semicolon list, e.g.
//                        "mp_lobby, erangel, miramar@4242"
//                        (fallback: game.map alone). A terrain
//                        entry may carry "@seed" (number or word,
//                        game::ParseTerrainSeed) to rotate onto a
//                        custom island seed.
//   server.resumeGrace   seconds a timed-out player stays
//                        resumable (reconnect with token, same
//                        id/squad/body; default 30, 0 = off)
//   server.mapDuration   seconds per map before rotating to the
//                        next entry; 0 = stay until `map`/`restart`
//                        (default 1800)
//   server.mode          browser display mode (fallback game.mode)
//   server.motd          broadcast to everyone when a player joins
//   server.statsInterval seconds between stats log lines; 0 = off
//                        (default 30)
//   server.statsLog      append stats lines here (default
//                        server_stats.log; empty = log only)
//   server.banFile       persisted ban list (default bans.txt;
//                        empty = bans live in memory only)
//   net.discovery / net.announce / net.discoveryPort,
//   net.validation / net.nameFilter / ...   as in the lobby host
//
// Map rotation entries are names, not just files: an entry ending
// in .map (or containing a path separator) is loaded from disk -
// its collision world becomes the server sim world and its spawn
// entities become the spawn points. A bare catalog name
// (erangel/miramar/sanhok/vikendi) is a terrain island: the
// server sim still runs the flat fallback world, but protocol v4
// tells every client to auto-load that island at the entry's
// seed (MapChange, resent until acked; also in ConnectAccept, so
// joiners and resumers land on the right map). Changing map /
// restarting bumps the map generation, broadcasts it, and
// respawns everyone. Clients that drop can reconnect/resume
// (token in ConnectAccept) within server.resumeGrace.
//
// Admin console (stdin, one command per line; also scriptable by
// piping a file in - EOF just closes the console, the server keeps
// running until quit/SIGINT/SIGTERM):
//   help                     this list
//   status                   name/map/players/uptime/rotation
//   players | list           id, name, address, ping, squad
//   kick <id|name> [reason]  name may be a unique substring
//   ban <id|name|ip> [reason]  kick + persist; rejoin auto-kicked
//   unban <name|ip>          remove a ban
//   bans                     list bans
//   say <text...>            broadcast chat as SERVER
//   map [name|next]          show / change map (next = rotate)
//   restart                  reload current map, respawn all,
//                            reset the rotation timer
//   stats                    one stats line, now
//   quit | exit | shutdown   stop cleanly (clients notified)
//
// Bans match on IP and/or player name (case-insensitive). A banned
// joiner is kicked as soon as the join event is drained (within a
// tick or two of connecting), and a periodic sweep re-checks the
// roster in case an event was ever missed.
//
// Stats logging: every server.statsInterval seconds one
// key=value line goes to the log and is appended to
// server.statsLog - uptime, map, players/peak, joins/leaves,
// kicks/bans, map changes/restarts, sim tick, packet/byte totals
// and per-second rates, snapshots, dropped/rate-limited packets,
// validation violations, and tick cost (avg/max ms since the last
// sample). Grep/awk friendly, no header needed.
#pragma once

#include <app/map_app.h> // LoadedMap (collision world + spawns)
#include <core/engine.h> // Config
#include <net/discovery.h>
#include <net/session.h>
#include <net/validation.h>

#include <cstdint>
#include <deque>
#include <functional>
#include <mutex>
#include <string>
#include <vector>

namespace ne::server {

struct DedicatedConfig {
    std::string name = "NewEngine Dedicated";
    uint16_t port = net::kDefaultPort; // 0 = ephemeral (tests)
    int maxPlayers = 16;
    std::vector<std::string> mapRotation{"mp_lobby"};
    double mapDurationSec = 1800.0; // 0 = never auto-rotate
    double resumeGraceSec = 30.0;   // reconnect/resume window
    std::string mode = "LAN";
    std::string motd;
    double statsIntervalSec = 30.0; // 0 = no periodic stats
    std::string statsLogPath = "server_stats.log"; // "" = log only
    std::string banFilePath = "bans.txt";          // "" = memory only
    net::DiscoveryConfig discovery;
    net::ValidationConfig validation;

    void ClampAll();
    // server.* keys with net.*/game.* fallbacks (see header).
    static DedicatedConfig FromConfig(const Config& config);
};

// "mp_lobby, erangel; miramar" -> {"mp_lobby","erangel","miramar"}.
// Whitespace trimmed, empties dropped, duplicates kept (a rotation
// may legitimately revisit a map).
std::vector<std::string> ParseMapRotation(const std::string& text);
// "miramar@4242" -> name "miramar", seedOverride 4242;
// "erangel" -> seedOverride 0 (preset seed). A '@' whose suffix
// is not a usable seed stays part of the name.
void ParseMapEntry(const std::string& entry, std::string& name,
                   uint32_t& seedOverride);

struct BanEntry {
    std::string ip;     // dotted quad, "" = name-only ban
    std::string name;   // player name, "" = ip-only ban
    std::string reason;
    bool Matches(const std::string& playerName,
                 const std::string& playerIp) const;
};

// One stats sample; FormatStatsLine renders it as the log line.
struct ServerStatsSnapshot {
    double uptimeSec = 0;
    std::string map;
    int players = 0, maxPlayers = 0, peakPlayers = 0;
    uint64_t totalJoins = 0, totalLeaves = 0;
    uint64_t kicks = 0, bansIssued = 0, bannedJoinsRejected = 0;
    uint64_t mapChanges = 0, restarts = 0, consoleCommands = 0;
    uint32_t simTick = 0;
    net::NetStats net;
    uint64_t validationViolations = 0;
    double bytesSentPerSec = 0, bytesReceivedPerSec = 0;
    double tickAvgMs = 0, tickMaxMs = 0; // since previous sample
};
std::string FormatStatsLine(const ServerStatsSnapshot& s);

class DedicatedServer {
public:
    DedicatedServer() = default;
    ~DedicatedServer();
    DedicatedServer(const DedicatedServer&) = delete;
    DedicatedServer& operator=(const DedicatedServer&) = delete;

    // Loads the ban file, loads rotation[0], binds the game socket
    // and (best effort) the LAN announcer. False + error only when
    // the game socket cannot bind; a missing .map file or a failed
    // announcer degrades to flat world / join-by-IP with a warning.
    bool Start(const DedicatedConfig& config, std::string& error);
    void Stop(); // notifies clients, closes sockets; safe when stopped
    bool IsRunning() const { return running_; }
    uint16_t Port() const { return netServer_.Port(); }
    const DedicatedConfig& Config() const { return config_; }
    net::NetServer& Net() { return netServer_; } // tests / embedding

    // One frame: drain console queue, poll+sim+snapshots, drain
    // net events (join/leave/chat, ban enforcement), announcer,
    // map-rotation timer, periodic stats. dt is real elapsed time;
    // the sim inside NetServer fixed-steps at 60 Hz. Deterministic
    // under a fixed dt, which is how the tests drive it.
    void Tick(float dt);

    // --- admin console -------------------------------------------
    // Queue a line for the next Tick (stdin thread / scripts).
    void FeedConsoleLine(std::string line);
    // Run one command now. Returns false on a usage/lookup error;
    // `output` always gets a human-readable result (may be
    // multi-line, no trailing newline). `quit` sets QuitRequested.
    bool ExecuteCommand(const std::string& line, std::string& output);
    bool QuitRequested() const { return quitRequested_; }
    // Console output sink for queued lines + join/leave notices.
    // Default: ne::Log. The CLI installs a stdout printer.
    std::function<void(const std::string&)> onConsoleOutput;

    // --- map rotation ---------------------------------------------
    const std::string& CurrentMap() const { return currentMap_; }
    // Effective terrain seed of the current map (0 = authored).
    uint32_t CurrentSeed() const {
        return netServer_.CurrentMap().terrainSeed;
    }
    const net::MapInfo& CurrentMapInfo() const {
        return netServer_.CurrentMap();
    }
    int MapIndex() const { return mapIndex_; }
    double MapElapsedSec() const { return mapElapsed_; }
    double MapRemainingSec() const; // -1 = no auto-rotate
    std::string NextMap() const;
    // Change to a rotation entry or any name/.map path. False +
    // error when a .map path cannot be loaded (current map kept).
    bool ChangeMap(const std::string& name, std::string& error);
    bool RotateToNextMap(std::string& error);
    // Reload current map file, respawn everyone, reset timer.
    bool RestartMap(std::string& error);

    // --- bans -------------------------------------------------------
    const std::vector<BanEntry>& Bans() const { return bans_; }
    bool IsBanned(const std::string& name, const std::string& ip,
                  const BanEntry** hit = nullptr) const;
    // Add (or refresh) a ban and persist. Does not kick by itself;
    // the console `ban` command kicks the matched player first.
    void AddBan(BanEntry ban);
    bool RemoveBan(const std::string& nameOrIp); // false = no match
    bool LoadBans(std::string& error); // missing file = empty, ok
    bool SaveBans(std::string& error) const;

    // --- stats --------------------------------------------------------
    double UptimeSec() const { return uptime_; }
    ServerStatsSnapshot StatsSnapshot() const;
    // Sample now: log line + append to statsLogPath. Returns line.
    std::string LogStatsNow();

private:
    void Emit(const std::string& text); // console sink / Log
    void DrainEvents();
    void EnforceBans(); // sweep roster, kick banned
    bool ApplyMap(const std::string& name, std::string& error);
    void PublishMap(); // v4 MapChange for currentMap_/seed
    void RespawnAll(const char* why);
    net::ServerInfo AnnouncerInfo() const;
    // Resolve an admin selector: numeric id, exact name, else
    // unique case-insensitive substring. False + error otherwise.
    bool FindPlayer(const std::string& selector,
                    net::NetPlayerInfo& out, std::string& error) const;

    DedicatedConfig config_;
    net::NetServer netServer_;
    net::LanAnnouncer announcer_;
    app::LoadedMap loadedMap_; // valid only for .map entries
    bool running_ = false;
    bool quitRequested_ = false;

    std::string currentMap_;
    uint32_t currentSeedOverride_ = 0;
    int mapIndex_ = 0;
    double mapElapsed_ = 0;
    double uptime_ = 0;
    double statsAccumulator_ = 0;
    double banSweepAccumulator_ = 0;

    std::vector<BanEntry> bans_;

    std::mutex consoleMutex_;
    std::deque<std::string> consoleQueue_;

    // Lifetime counters for stats (NetStats covers wire level).
    int peakPlayers_ = 0;
    uint64_t totalJoins_ = 0, totalLeaves_ = 0;
    uint64_t kicks_ = 0, bansIssued_ = 0, bannedJoinsRejected_ = 0;
    uint64_t mapChanges_ = 0, restarts_ = 0, consoleCommands_ = 0;
    // Rate/tick-cost sampling window, reset by LogStatsNow.
    double sampleWindowSec_ = 0;
    uint64_t lastBytesSent_ = 0, lastBytesReceived_ = 0;
    double tickCostSumMs_ = 0, tickCostMaxMs_ = 0;
    uint64_t tickCostSamples_ = 0;
    bool statsFileHeaderChecked_ = false;
};

// argv contains --dedicated / --server.
bool WantsDedicatedServer(int argc, char** argv);
// Headless main loop: config file + stdin console + signals.
// --run-seconds N exits cleanly after N seconds (smoke tests /
// CI); 0 (default) runs until quit/SIGINT/SIGTERM. Returns the
// process exit code.
int RunDedicatedServerCli(int argc, char** argv);

} // namespace ne::server
