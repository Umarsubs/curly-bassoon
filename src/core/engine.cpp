// engine.cpp - logging, config vars, main loop. See engine.h.
#include "engine.h"
#include "../platform/timer.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <mutex>
#include <sstream>
#include <thread>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace ne {

// ------------------------------------------------------------------ log
namespace {

const char* LevelTag(LogLevel level) {
    switch (level) {
        case LogLevel::Debug:   return "DBG";
        case LogLevel::Info:    return "INF";
        case LogLevel::Warning: return "WRN";
        case LogLevel::Error:   return "ERR";
    }
    return "???";
}

std::mutex& LogMutex() { static std::mutex m; return m; }

FILE* LogFile() {
    static FILE* f = []() -> FILE* {
        const char* path = std::getenv("NE_LOG_FILE");
        return path && *path ? std::fopen(path, "a") : nullptr;
    }();
    return f;
}

double LogSeconds() {
    static const auto start = std::chrono::steady_clock::now();
    return std::chrono::duration<double>(
               std::chrono::steady_clock::now() - start).count();
}

std::string Trim(const std::string& s) {
    size_t b = 0, e = s.size();
    while (b < e && std::isspace((unsigned char)s[b])) ++b;
    while (e > b && std::isspace((unsigned char)s[e - 1])) --e;
    return s.substr(b, e - b);
}

std::string Unquote(std::string s) {
    s = Trim(s);
    if (s.size() >= 2 && s.front() == '"' && s.back() == '"')
        s = s.substr(1, s.size() - 2);
    return s;
}

} // namespace

void Log(LogLevel level, const char* fmt, ...) {
    char msg[2048];
    va_list args;
    va_start(args, fmt);
    std::vsnprintf(msg, sizeof(msg), fmt, args);
    va_end(args);

    char line[2176];
    std::snprintf(line, sizeof(line), "[%8.3f] [%s] %s\n",
                  LogSeconds(), LevelTag(level), msg);

    std::lock_guard<std::mutex> lock(LogMutex());
    std::fputs(line, level == LogLevel::Error ? stderr : stdout);
    if (FILE* f = LogFile()) { std::fputs(line, f); std::fflush(f); }
#ifdef _WIN32
    OutputDebugStringA(line);
#endif
}

// --------------------------------------------------------------- config
void Config::Set(const std::string& name, const std::string& value, bool archived) {
    for (auto& v : vars_) {
        if (v.name == name) {
            v.value = value;
            v.archived = v.archived || archived;
            return;
        }
    }
    vars_.push_back({name, value, "", archived});
}

std::string Config::Get(const std::string& name, const std::string& fallback) const {
    for (auto& v : vars_)
        if (v.name == name) return v.value;
    return fallback;
}

float Config::GetFloat(const std::string& name, float fallback) const {
    std::string s = Get(name, "");
    if (s.empty()) return fallback;
    char* end = nullptr;
    float v = std::strtof(s.c_str(), &end);
    return end != s.c_str() && std::isfinite(v) ? v : fallback;
}

int Config::GetInt(const std::string& name, int fallback) const {
    std::string s = Get(name, "");
    if (s.empty()) return fallback;
    char* end = nullptr;
    long v = std::strtol(s.c_str(), &end, 0);
    return end != s.c_str() ? (int)v : fallback;
}

bool Config::GetBool(const std::string& name, bool fallback) const {
    std::string s = Trim(Get(name, ""));
    if (s.empty()) return fallback;
    std::transform(s.begin(), s.end(), s.begin(),
                   [](unsigned char c) { return (char)std::tolower(c); });
    if (s == "1" || s == "true" || s == "yes" || s == "on") return true;
    if (s == "0" || s == "false" || s == "no" || s == "off") return false;
    return fallback;
}

// File format, one var per line (CoD-config friendly):
//   // comment          # comment
//   name value          name = value        name "quoted value"
//   set name value      seta name value     (seta = archived)
bool Config::LoadFile(const std::string& path) {
    std::ifstream in(path);
    if (!in) return false;
    std::string line;
    int loaded = 0;
    while (std::getline(in, line)) {
        std::string s = Trim(line);
        if (s.empty() || s.rfind("//", 0) == 0 || s[0] == '#') continue;
        bool archived = false;
        if (s.rfind("seta ", 0) == 0) { archived = true; s = Trim(s.substr(5)); }
        else if (s.rfind("set ", 0) == 0) { s = Trim(s.substr(4)); }

        size_t split = s.find_first_of("= \t");
        if (split == std::string::npos) continue;
        std::string name = Trim(s.substr(0, split));
        std::string value = Trim(s.substr(split));
        if (!value.empty() && value[0] == '=') value = Trim(value.substr(1));
        // Strip trailing comment outside quotes.
        if (value.empty() || value[0] != '"') {
            size_t c = value.find("//");
            if (c != std::string::npos) value = Trim(value.substr(0, c));
        }
        if (name.empty()) continue;
        Set(name, Unquote(value), archived);
        ++loaded;
    }
    Log(LogLevel::Info, "config: loaded %d vars from %s", loaded, path.c_str());
    return true;
}

bool Config::SaveArchived(const std::string& path) const {
    std::ofstream out(path, std::ios::trunc);
    if (!out) {
        Log(LogLevel::Warning, "config: cannot write %s", path.c_str());
        return false;
    }
    out << "// NewEngine archived config - generated, edit freely.\n";
    int saved = 0;
    for (auto& v : vars_) {
        if (!v.archived) continue;
        out << "seta " << v.name << " \"" << v.value << "\"\n";
        ++saved;
    }
    Log(LogLevel::Info, "config: saved %d archived vars to %s",
        saved, path.c_str());
    return true;
}

// --------------------------------------------------------------- engine
namespace {
std::string& ConfigPath() { static std::string p = "config.cfg"; return p; }
} // namespace

bool Engine::Init(int argc, char** argv) {
    // Defaults first; config file and command line override.
    config_.Set("window.width", "1600", true);
    config_.Set("window.height", "900", true);
    config_.Set("window.fullscreen", "0", true);
    config_.Set("render.vsync", "1", true);
    config_.Set("render.msaa", "1", true);
    config_.Set("engine.maxFps", "0", true); // 0 = uncapped
    config_.Set("jobs.workers", "0", true);  // 0 = auto
    config_.Set("lobby.assets", "zone/english/lobby_assets.ff", true);
    config_.Set("lobby.body", "body_mp_usmc_assault", true);
    config_.Set("lobby.head", "head_mp_usmc_tactical_mich", true);
    config_.Set("lobby.idle", "casual_stand_idle", true);
    config_.Set("game.map", "map_source/mp_lobby.map", true);
    // Retail CoD4 install root (zone/english/*.ff under it); asset
    // searches use it even when the exe runs from Downloads/build.
    config_.Set("game.cod4Path", "D:/Games/Call of Duty 4", true);
    config_.Set("game.startInMap", "0", true); // 1 = skip lobby, test map
    config_.Set("game.fov", "75", true);
    config_.Set("game.bots", "12", true);  // enemy BR bots in map
    // Squad: bot squadmates filling the party of 4 in solo
    // (0..3; LAN squads are the human players instead).
    config_.Set("game.squadBots", "3", true);
    config_.Set("game.squadFormation", "wedge", true);
    config_.Set("game.squadSpacing", "4.5", true);
    // Voice chat: hold V. No mic API yet - stub capture is silent
    // unless voice.testTone 1 feeds a test tone to the meter.
    config_.Set("voice.testTone", "0", true);
    config_.Set("game.zone", "1", true);   // shrinking zone on/off
    config_.Set("game.loot", "30", true);  // weapons/attachments/crates
    config_.Set("game.airdrops", "1", true); // care-package drops
    config_.Set("game.airdropFirst", "90", true); // sec to 1st plane
    config_.Set("game.airdropInterval", "150", true); // sec between
    config_.Set("game.killcam", "1", true); // death replay on/off
    config_.Set("game.spectate", "1", true); // spectate squad after death
    // Replay theater: full-match replays saved at match end to
    // game.replayDir (Lobby > Theater), newest game.replayKeep kept.
    config_.Set("game.replayDir", "replays", true);
    config_.Set("game.replayKeep", "20", true);
    config_.Set("input.mouseSensitivity", "0.11", true); // deg per count
    config_.Set("input.invertX", "0", true);
    config_.Set("input.invertY", "0", true);
    config_.Set("render.quality", "2", true); // 0 Low .. 3 Ultra, 4 Custom
    // Individual graphics fields (render.shadowQuality/ssao/bloom/
    // motionBlur/resolutionScale/showFrameStats) are deliberately
    // NOT defaulted here: Settings::Load seeds them from the
    // preset, so a config naming only render.quality gets that
    // preset's table. Settings::Store writes them all out.
    config_.Set("audio.masterVolume", "0.9", true);
    config_.Set("audio.musicVolume", "0.7", true);
    config_.Set("audio.sfxVolume", "0.9", true);
    config_.Set("audio.weaponsVolume", "1.0", true);
    config_.Set("audio.uiVolume", "0.8", true);
    config_.Set("profile.path", "profile.txt", true);
    // LAN multiplayer: net.mode off|host|join. Host runs the
    // authoritative server (+ local player); join connects to
    // net.host:net.port. PLAY then goes straight into the match.
    config_.Set("net.mode", "off", true);
    config_.Set("net.host", "127.0.0.1", true);
    config_.Set("net.port", "27960", true);
    config_.Set("net.name", "PLAYER", true);
    config_.Set("net.maxPlayers", "16", true);
    // LAN discovery / server browser (net/discovery.h): host
    // announces on net.discoveryPort, lobby Servers screen lists
    // map/players/ping and joins from the list.
    config_.Set("net.serverName", "", true); // empty = "<net.name>'s game"
    config_.Set("net.discovery", "1", true);
    config_.Set("net.announce", "1", true); // host announces itself
    config_.Set("net.discoveryPort", "27961", true);
    // Server anti-cheat validation (net/validation.h): input
    // sanity, fire-rate, speed/teleport, packet-rate, name filter.
    config_.Set("net.validation", "1", true);
    config_.Set("net.nameFilter", "1", true);
    config_.Set("net.chatFilter", "1", true);
    config_.Set("net.validationKickScore", "100", true);
    config_.Set("net.maxPacketsPerSec", "240", true);
    config_.Set("net.maxInputPacketsPerSec", "120", true);
    config_.Set("net.maxSpeed", "12", true); // m/s horizontal cap
    config_.Set("net.blockedWords", "", true); // comma list, extra
    // Dedicated server (server/dedicated_server.h, --dedicated):
    // headless host, stdin admin console, map rotation, stats log.
    // Empty server.* values fall back to the net.*/game.* vars.
    config_.Set("server.name", "", true); // empty = net.serverName
    config_.Set("server.port", "0", true); // 0 = net.port
    config_.Set("server.maxPlayers", "0", true); // 0 = net.maxPlayers
    config_.Set("server.mapRotation", "", true); // empty = game.map
    config_.Set("server.mapDuration", "1800", true); // sec/map, 0=stay
    config_.Set("server.mode", "", true); // empty = game.mode
    config_.Set("server.motd", "", true); // broadcast on join
    config_.Set("server.statsInterval", "30", true); // sec, 0=off
    config_.Set("server.statsLog", "server_stats.log", true);
    config_.Set("server.banFile", "bans.txt", true);
    // Terrain large-map mode: game.terrain 1 replaces the .map with
    // a procedural island (heightmap + props) for BR. PLAY map
    // cards pick the catalog island (Erangel/Miramar desert/
    // Sanhok/Vikendi snow); game.mapPreset seeds that choice for
    // startInMap/editor, game.terrainBiome recolours the legacy
    // island, and game.terrainSeed is seed-box text (number, 0x
    // hex, or a word; empty = the preset's own seed).
    config_.Set("game.terrain", "0", true);
    config_.Set("game.mapPreset", "", true); // erangel|miramar|sanhok|vikendi|snow|desert
    config_.Set("game.terrainBiome", "temperate", true); // temperate|snow|desert
    config_.Set("game.terrainSeed", "", true);
    config_.Set("game.terrainSize", "800", true); // metres, square
    // Procedural towns on the terrain (game/buildings.h):
    // -1 = auto town count scaled by map size, 0 = off, N = towns.
    config_.Set("game.buildings", "-1", true);
    // Dirt roads + bridges between towns (game/roads.h) and
    // shoreline speedboats (game/water.h; swimming is always on
    // terrain maps).
    config_.Set("game.roads", "1", true);
    config_.Set("game.boats", "4", true); // 0 = no boats
    // Flyable helicopter + light plane (game/aircraft.h),
    // alternating spawns; 0 = none.
    config_.Set("game.aircraft", "2", true);
    // Day/night + weather + editor (game/environment.h,
    // game/editor.h): start hour, seconds per full day cycle
    // (0 = frozen), weather preset, editor layout file.
    config_.Set("game.timeOfDay", "10.5", true); // 0..24
    config_.Set("game.dayLength", "1200", true); // sec per 24 h
    config_.Set("game.weather", "clear", true);  // clear|overcast|rain|storm|fog
    config_.Set("game.editorLayout", "editor_layout.txt", true);
    config_.Set("game.editorAutoLoad", "1", true);
    // Bot difficulty (game/training.h presets) + floating damage
    // numbers + firing range (game.training 1 with startInMap, or
    // PLAY Training; drill/targets seed the PLAY select).
    config_.Set("game.botSkill", "regular", true); // recruit|regular|veteran|elite|mixed
    config_.Set("game.damageNumbers", "1", true);
    config_.Set("game.training", "0", true);
    config_.Set("game.trainingDrill", "mixed", true); // mixed|static|moving|popup
    config_.Set("game.trainingTargets", "12", true);

    std::vector<std::pair<std::string, std::string>> overrides;
    for (int i = 1; i < argc; ++i) {
        std::string a = argv[i];
        if ((a == "--config" || a == "-config") && i + 1 < argc) {
            ConfigPath() = argv[++i];
        } else if ((a == "-set" || a == "--set") && i + 2 < argc) {
            overrides.emplace_back(argv[i + 1], argv[i + 2]);
            i += 2;
        } else if (a == "--help" || a == "-h") {
            std::printf("NewEngine\n  --config <path>     config file "
                        "(default config.cfg)\n  -set <name> <value> "
                        "override a config var\n");
            return false;
        } else {
            Log(LogLevel::Warning, "engine: unknown argument '%s'", a.c_str());
        }
    }

    config_.LoadFile(ConfigPath()); // missing file is fine
    for (auto& [name, value] : overrides) config_.Set(name, value);

    Log(LogLevel::Info, "engine: init (window %dx%d, vsync %d, msaa %d)",
        config_.GetInt("window.width", 1600),
        config_.GetInt("window.height", 900),
        config_.GetBool("render.vsync", true) ? 1 : 0,
        config_.GetInt("render.msaa", 1));
    return true;
}

void Engine::Run() {
    platform::Timer timer;
    timer.Tick(); // prime so first dt is one frame, not startup time
    Log(LogLevel::Info, "engine: main loop start (%zu tick callbacks)",
        ticks_.size());

    while (!quit_) {
        float dt = timer.Tick(0.1f); // clamp hitches (alt-tab, breakpoint)
        stats_.dt = dt;
        stats_.fps = timer.Fps();
        for (auto& tick : ticks_) tick(dt);

        int maxFps = config_.GetInt("engine.maxFps", 0);
        if (maxFps > 0) {
            double target = 1.0 / maxFps;
            double spent = timer.RawDelta();
            if (spent < target)
                std::this_thread::sleep_for(
                    std::chrono::duration<double>(target - spent));
        }
    }
    Log(LogLevel::Info, "engine: main loop end (%.1f fps avg)",
        (double)stats_.fps);
}

void Engine::Shutdown() {
    config_.SaveArchived(ConfigPath());
    Log(LogLevel::Info, "engine: shutdown");
}

} // namespace ne
