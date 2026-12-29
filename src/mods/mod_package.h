// mod_package.h - workshop-style mod packaging (.nemod).
//
// A .nemod is a plain ZIP archive of one mod folder: mod.txt at
// the archive root plus maps/ weapons/ cosmetics/ data files,
// exactly the layout docs/MODS.md describes for mods/<folder>/.
// Any zip tool can open one; the engine writes stored/deflate
// entries with a fixed 1980 timestamp so exporting the same folder
// twice produces byte-identical packages (diff/checksum friendly).
//
// Import is the workshop flow without the workshop: drop a .nemod
// into the mods folder (or hand its path to ImportModPackage) and
// it installs as mods/<modid>/, ready for the next Mods refresh.
// A single wrapping top folder ("my_mod/mod.txt", the shape most
// zip tools produce) is unwrapped automatically.
//
// Safety: packages are untrusted input. Import validates the whole
// archive before writing anything - entry paths must be safe
// relative paths (no ../, absolute, drive letters: no zip-slip),
// no executable/script entries, no symlinks, no encryption, no
// zip64/multi-disk, entry count and uncompressed size under the
// same caps the mod sandbox enforces (mods.h), CRC32 verified per
// entry, manifest id/api checked. Extraction goes to a staging
// folder and is renamed into place, so a failed import never
// leaves a half-installed mod; overwriting an installed mod keeps
// the old folder until the new one is fully in place.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace ne::mods {

inline constexpr const char* kModPackageExtension = ".nemod";
// Compressed package cap on disk (uncompressed cap is the mod
// sandbox's kMaxModTotalBytes). Generous for authored .map files,
// closed to decompression bombs.
inline constexpr std::uintmax_t kMaxModPackageBytes = 128ull * 1024 * 1024;

struct ModPackageInfo {
    std::string id;          // manifest id (install folder name)
    std::string name;        // display name (defaults to id)
    std::string version;     // manifest version text, "1.2.3"
    std::string author;
    std::string description;
    int api = 0;
    std::vector<std::string> files; // archive-relative, sorted
    std::uintmax_t totalBytes = 0;  // uncompressed
    std::string installedPath;      // set by ImportModPackage
};

// True for "*.nemod" (case-insensitive extension).
bool IsModPackageFileName(const std::string& fileName);

// Read + fully validate a package without installing it (the
// "workshop page" view: who/what/version, file list). False +
// error for anything ImportModPackage would reject.
bool InspectModPackage(const std::string& packagePath,
                       ModPackageInfo& info, std::string& error);

// Package a mod folder (must contain mod.txt) into outPath, which
// should end in .nemod. The folder is validated like an import
// (no symlinks, no executables, sandbox caps) so an exported
// package always re-imports cleanly. Parent folders of outPath
// are created. Deterministic bytes for identical input.
bool ExportModPackage(const std::string& modFolder,
                      const std::string& outPath,
                      ModPackageInfo* info, std::string& error);

// Install a package as <modsDir>/<manifest id>/. Fails when that
// folder already exists unless overwrite is set (update flow:
// the old install is replaced only after the new one extracted
// and verified). The caller rescans mods afterwards (lobby
// Refresh / ModManager::Scan) to load the new content.
bool ImportModPackage(const std::string& packagePath,
                      const std::string& modsDir, bool overwrite,
                      ModPackageInfo* info, std::string& error);

// Every *.nemod file directly inside a folder (the drop zone the
// lobby Mods screen imports from), sorted by file name.
std::vector<std::string> ListModPackages(const std::string& folder);

} // namespace ne::mods
