// cod4_paths.h - where to find the retail CoD4 install.
//
// The exe often runs from Downloads/build while the game lives
// elsewhere (Charles: D:\Games\Call of Duty 4), so cwd/exe-relative
// zone searches miss lobby_assets.ff/common_mp.ff. Every CoD4 asset
// search therefore starts from game.cod4Path (config, default
// D:/Games/Call of Duty 4) plus common install locations, then
// falls back to cwd/exe ancestors at the call site.
#pragma once

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <string>
#include <vector>

#include "../core/engine.h" // Config, Log

namespace ne::app {

inline constexpr const char* kDefaultCod4Path = "D:/Games/Call of Duty 4";
inline constexpr const char* kCod4PathConfigKey = "game.cod4Path";

// Accept a game root, a zone dir, or a .ff file path; return the
// game root (the folder containing zone/english/*.ff).
inline std::filesystem::path NormalizeCod4Root(std::filesystem::path p) {
    if (p.empty()) return p;
    std::string ext = p.extension().string();
    std::transform(ext.begin(), ext.end(), ext.begin(),
                   [](unsigned char c) { return (char)std::tolower(c); });
    if (ext == ".ff") p = p.parent_path(); // .../zone/english/x.ff
    if (p.filename() == "english" && p.parent_path().filename() == "zone")
        p = p.parent_path().parent_path();
    else if (p.filename() == "zone")
        p = p.parent_path();
    return p.lexically_normal();
}

inline std::vector<std::filesystem::path> CommonCod4InstallPaths() {
    return {
        "D:/Games/Call of Duty 4",
        "C:/Games/Call of Duty 4",
        "D:/Call of Duty 4",
        "C:/Call of Duty 4",
        "C:/Program Files (x86)/Activision/Call of Duty 4 - Modern Warfare",
        "C:/Program Files/Activision/Call of Duty 4 - Modern Warfare",
        "D:/Program Files (x86)/Activision/Call of Duty 4 - Modern Warfare",
        "C:/Program Files (x86)/Steam/steamapps/common/Call of Duty 4",
        "C:/Program Files/Steam/steamapps/common/Call of Duty 4",
        "D:/SteamLibrary/steamapps/common/Call of Duty 4",
        "C:/SteamLibrary/steamapps/common/Call of Duty 4",
        "E:/Games/Call of Duty 4",
        "E:/SteamLibrary/steamapps/common/Call of Duty 4",
    };
}

// Configured path first, then common installs, deduplicated.
inline std::vector<std::filesystem::path> Cod4SearchRoots(
        const std::string& configuredPath) {
    std::vector<std::filesystem::path> roots;
    auto add = [&](std::filesystem::path p) {
        p = NormalizeCod4Root(std::move(p));
        if (p.empty()) return;
        if (std::find(roots.begin(), roots.end(), p) == roots.end())
            roots.push_back(std::move(p));
    };
    add(configuredPath.empty() ? std::filesystem::path(kDefaultCod4Path)
                               : std::filesystem::path(configuredPath));
    for (auto& p : CommonCod4InstallPaths()) add(std::move(p));
    return roots;
}

inline std::string Cod4PathFromConfig(const Config& config) {
    std::string path = config.Get(kCod4PathConfigKey, kDefaultCod4Path);
    return path.empty() ? std::string(kDefaultCod4Path) : path;
}

// Process-wide configured path for call sites without Config access
// (map materials cache). LobbyApp sets it from config at startup;
// character loading sets it too, so both searches agree.
inline std::string& ConfiguredCod4PathStorage() {
    static std::string path;
    return path;
}
inline void SetConfiguredCod4Path(const std::string& path) {
    std::string value = path.empty() ? std::string(kDefaultCod4Path) : path;
    std::string& storage = ConfiguredCod4PathStorage();
    if (storage == value) return;
    storage = value;
    Log(LogLevel::Info, "cod4: %s = %s", kCod4PathConfigKey,
        storage.c_str());
}
inline std::string ConfiguredCod4Path() {
    const std::string& storage = ConfiguredCod4PathStorage();
    return storage.empty() ? std::string(kDefaultCod4Path) : storage;
}

} // namespace ne::app
