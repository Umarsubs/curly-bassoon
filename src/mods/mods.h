// mods.h - data-only mod support.
//
// A mod is a folder under mods/ (config mods.dir) containing a
// mod.txt manifest plus optional data files:
//
//   mods/<folder>/mod.txt                 manifest (key=value)
//   mods/<folder>/maps/*.mapdef           custom maps
//   mods/<folder>/weapons/*.weapondef     custom weapons
//   mods/<folder>/cosmetics/*.cosmeticdef custom cosmetics
//   mods/<folder>/maps/*.map              authored map for a .mapdef
//
// Mods are DATA ONLY. Nothing in a mod folder is ever executed,
// loaded as code, or handed to a shell/script interpreter: the
// sandbox validation below rejects executable/script files,
// path traversal (../, absolute paths, symlinks escaping the mod
// folder), oversized files, out-of-range stats and un-namespaced
// content ids. See docs/MODS.md for the full format.
//
// Load order: mods apply in load order and later mods win content
// conflicts. The default order is manifest priority (low first,
// so high priority overrides) then id; the player can reorder in
// the lobby Mods screen, which persists to mods/mods_state.txt
// together with the enabled/disabled set. Dependencies always
// load before their dependents, whatever the chosen order.
//
// Content ids must be namespaced "<modid>.<name>". To override
// base-game or another mod's content, a def sets
// replaces=<target id> explicitly; the def then registers under
// the target id and wins/loses by load order like any conflict.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "../game/biome.h"     // BiomeKind (custom maps)
#include "../game/weapon.h"    // WeaponDef (custom weapons)
#include "../lobby/cosmetics.h" // ItemDef/Slot/Rarity/EmoteKind

namespace ne::mods {

// Manifest "api=" must equal this. A higher api is a mod built
// for a newer engine (IncompatibleApi, never partially loaded).
inline constexpr int kModApiVersion = 1;
inline constexpr const char* kManifestFileName = "mod.txt";
inline constexpr const char* kStateFileName = "mods_state.txt";
inline constexpr const char* kDefaultModsDir = "mods";

// Sandbox caps (per mod unless noted).
inline constexpr std::uintmax_t kMaxManifestBytes = 64 * 1024;
inline constexpr std::uintmax_t kMaxDefBytes = 64 * 1024;
inline constexpr std::uintmax_t kMaxModTotalBytes = 64 * 1024 * 1024;
inline constexpr size_t kMaxModFiles = 512;
inline constexpr size_t kMaxDefsPerKind = 128;
inline constexpr size_t kMaxMods = 256;

struct Version {
    int major = 0, minor = 0, patch = 0;
    // "1", "1.2", "1.2.3" (non-negative ints). False = malformed.
    static bool Parse(const std::string& text, Version& out);
    std::string ToString() const;
    int Compare(const Version& other) const; // <0, 0, >0
    bool operator==(const Version& o) const { return Compare(o) == 0; }
    bool operator<(const Version& o) const { return Compare(o) < 0; }
};

enum class Severity { Warning, Error };

struct Diagnostic {
    Severity severity = Severity::Warning;
    std::string modId; // empty = manager-level (state file, folder)
    std::string path;  // file the problem is in, may be empty
    std::string message;
};

struct Dependency {
    std::string id;
    std::string op; // "", ">=", "<=", ">", "<", "="
    Version version{};
    bool SatisfiedBy(const Version& have) const;
    std::string ToString() const;
};

struct ModManifest {
    std::string id;          // [a-z0-9_-], 2..64 chars
    std::string name;        // display name (defaults to id)
    Version version{1, 0, 0};
    std::string author;
    std::string description;
    int api = 0;             // must == kModApiVersion to load
    int priority = 0;        // load-order tiebreak, -1000..1000
    std::vector<Dependency> depends;
    std::vector<std::string> conflicts; // mod ids
};

enum class ModStatus {
    Ready,             // enabled, valid, content applied
    Disabled,          // turned off by the player
    Invalid,           // manifest/sandbox violation, never loaded
    IncompatibleApi,   // api= newer than this engine
    DuplicateId,       // another folder claimed the same id first
    MissingDependency, // dependency absent/disabled/invalid/version
    DependencyCycle,   // depends (transitively) on itself
    Conflict,          // conflicts with an earlier-loaded mod
};
const char* ModStatusName(ModStatus status);

// One discovered mod folder, in display (candidate load) order.
struct ModInfo {
    ModManifest manifest;
    std::string folder;    // folder name under the mods dir
    std::string rootPath;  // modsDir/folder as given to Scan
    bool enabled = true;   // player's toggle (persisted)
    ModStatus status = ModStatus::Invalid;
    int loadIndex = -1;    // position in final load order, -1 = not loaded
    int mapCount = 0, weaponCount = 0, cosmeticCount = 0; // valid defs
    std::vector<Diagnostic> diagnostics;
    bool Loaded() const { return status == ModStatus::Ready; }
    bool HasErrors() const {
        for (const Diagnostic& d : diagnostics)
            if (d.severity == Severity::Error) return true;
        return false;
    }
    // First error (else first warning) for the list row; "" = clean.
    std::string FirstProblem() const;
};

// ---- content defs ----------------------------------------------------

struct ModMapDef {
    std::string id;       // effective id (replaces target or own id)
    std::string ownId;    // namespaced id from the file
    std::string sourceMod;
    std::string name;
    std::string description;
    std::string image;    // UI image identifier, may be empty
    game::BiomeKind biome = game::BiomeKind::Temperate;
    std::uint32_t seed = 1337;
    float sizeMeters = 800.0f;
    int towns = -1;             // -1 auto, 0 none
    int recommendedPlayers = 32;
    bool authored = false;      // true = load mapFile, no terrain
    std::string mapFile;        // path inside the mod (authored only)
    std::string resolvedMapPath; // rootPath/mapFile, host loads this
};

struct ModWeaponDef {
    std::string id;       // effective id
    std::string ownId;
    std::string sourceMod;
    game::WeaponDef def;  // def.name is the display name
};

struct ModCosmeticDef {
    std::string id;       // effective id (== item.id)
    std::string ownId;
    std::string sourceMod;
    engine::lobby::ItemDef item; // free (price 0), granted on enable
};

// Merged content of every loaded mod, in load order. On an id
// clash the later mod's def replaces the earlier one in place
// (position kept) and the clash is listed in overrides.
struct ModContent {
    std::vector<ModMapDef> maps;
    std::vector<ModWeaponDef> weapons;
    std::vector<ModCosmeticDef> cosmetics;
    std::vector<std::string> overrides; // human-readable clash notes
    const ModMapDef* FindMap(const std::string& id) const;
    const ModWeaponDef* FindWeapon(const std::string& id) const;
    const ModCosmeticDef* FindCosmetic(const std::string& id) const;
};

// Base-game weapon ids a .weapondef may replaces=, mapped to the
// map loot catalog (app/map_app.h MapCatalogWeaponDef ids).
// -1 = not a base weapon id.
int BaseWeaponCatalogId(const std::string& effectiveId);
const char* BaseWeaponId(int catalogId); // "" when out of range

// Sandbox helpers, exposed for tests + tooling. IsSafeRelativePath
// rejects absolute paths, drive letters, ".." segments, empty
// segments and control characters (backslashes are normalised
// first). IsExecutableFileName covers native code + scripts.
bool IsSafeRelativePath(const std::string& path);
bool IsExecutableFileName(const std::string& fileName);
bool IsValidModId(const std::string& id);
// "<modid>.<name>" with name in [a-z0-9_-] (dots allowed inside).
bool IsNamespacedId(const std::string& id, const std::string& modId);

// ---- manager -----------------------------------------------------------

class ModManager {
public:
    // Discover + validate + resolve every mod under modsDir.
    // The folder is created when missing (first run). A missing /
    // unreadable folder is not fatal: zero mods + a diagnostic.
    // Re-scanning keeps nothing in memory: enabled/order state is
    // re-read from mods_state.txt, so Refresh picks up edits.
    void Scan(const std::string& modsDir);
    void Refresh() { Scan(modsDir_); }
    const std::string& modsDir() const { return modsDir_; }

    const std::vector<ModInfo>& mods() const { return mods_; }
    const ModInfo* Find(const std::string& id) const;
    // Final application order (dependencies first). Only Ready mods.
    std::vector<const ModInfo*> loadOrder() const;
    const ModContent& content() const { return content_; }
    const std::vector<Diagnostic>& diagnostics() const {
        return diagnostics_;
    }
    int loadedCount() const;
    // One-line summary for the lobby screen / log.
    std::string StatusLine() const;

    // Player controls. Each persists state (mods_state.txt) and
    // re-resolves content immediately; false = unknown id / no-op.
    bool SetEnabled(const std::string& id, bool enabled);
    bool ToggleEnabled(const std::string& id);
    // Move one step in candidate load order (dir -1 earlier,
    // +1 later = wins more conflicts). Dependencies still load
    // first regardless; the move only reorders the rest.
    bool MoveInLoadOrder(const std::string& id, int dir);

private:
    std::string modsDir_;
    std::vector<ModInfo> mods_; // display / candidate load order
    ModContent content_;
    std::vector<Diagnostic> diagnostics_; // manager-level only
    // Parsed defs per mod id, kept so re-resolving after a toggle
    // or reorder does not re-read the disk. Scan rebuilds these.
    struct ParsedDefs {
        bool loadable = false; // manifest + sandbox checks passed
        ModStatus blocked = ModStatus::Invalid; // when !loadable
        std::vector<ModMapDef> maps;
        std::vector<ModWeaponDef> weapons;
        std::vector<ModCosmeticDef> cosmetics;
    };
    std::vector<ParsedDefs> defs_; // parallel to mods_
    std::vector<std::string> disabledIds_;
    std::vector<std::string> orderIds_;

    void LoadState();
    void SaveState() const;
    void Resolve(); // statuses + load order + merged content
};

} // namespace ne::mods
