// mod_sync.h - modded-LAN checksum sync.
//
// The host advertises the exact set of loaded mods it is running
// (id + version + SHA-256 over every file in the mod folder, in
// load order). A joiner compares that list against its own loaded
// mods and warns about anything missing, extra, different or in a
// different load order BEFORE the match starts desyncing (mod
// weapons occupy catalog ids in load order, mod maps/cosmetics
// override by load order, so order is part of the identity).
//
// This header is deliberately dependency-light (strings/vectors
// only) so net/session.h can carry a ModSyncList on the wire
// without pulling in the whole mod manager. Building a list from a
// ModManager lives in mod_sync.cpp.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace ne::mods {

class ModManager;

// One loaded mod as the host sees it. checksum is lowercase hex
// SHA-256 (64 chars) over the mod's files; see ModFolderChecksum.
struct ModSyncEntry {
    std::string id;
    std::string version; // manifest version, "1.2.3"
    std::string checksum;
    bool operator==(const ModSyncEntry& o) const {
        return id == o.id && version == o.version &&
               checksum == o.checksum;
    }
    bool operator!=(const ModSyncEntry& o) const { return !(*this == o); }
};

// Loaded mods in load order (dependencies first, later wins).
struct ModSyncList {
    std::vector<ModSyncEntry> entries;
    bool empty() const { return entries.empty(); }
    size_t size() const { return entries.size(); }
    const ModSyncEntry* Find(const std::string& id) const;
    bool operator==(const ModSyncList& o) const {
        return entries == o.entries;
    }
    bool operator!=(const ModSyncList& o) const { return !(*this == o); }
    // Short fingerprint of the whole list (first 16 hex chars of
    // its SHA-256): small enough for LAN discovery packets and
    // server-browser rows. "" for an empty list (unmodded host).
    std::string Fingerprint() const;
    // "alpha 1.2.0, beta 1.0.0" for logs / UI. "" when empty.
    std::string Summary() const;
};

// SHA-256 of raw bytes, lowercase hex. Exposed for tests/tooling.
std::string Sha256Hex(const uint8_t* data, size_t size);
inline std::string Sha256Hex(const std::string& text) {
    return Sha256Hex(reinterpret_cast<const uint8_t*>(text.data()),
                     text.size());
}

// Checksum of one mod folder: SHA-256 over, for every regular file
// under rootPath in sorted relative-path order,
//   relpath '\0' decimal-size '\0' file-bytes '\0'
// Folder name, timestamps and file order on disk do not matter, so
// the same mod exported to .nemod and imported elsewhere (or
// copied by hand) checksums identically. Symlinks are not followed
// (the mod sandbox rejects escaping ones anyway); a symlink entry
// hashes as its link-target text so swapping one still shows up.
// False + error when the folder cannot be read.
bool ModFolderChecksum(const std::string& rootPath,
                       std::string& checksumOut, std::string& error);

// The sync list for every Ready (loaded) mod in load order.
// Disabled/invalid mods do not affect gameplay and are excluded.
// A mod whose folder cannot be hashed gets an empty checksum (it
// will read as "different" on joiners, which is the safe side);
// the reason is appended to *warnings when given.
ModSyncList BuildModSyncList(const ModManager& manager,
                             std::vector<std::string>* warnings = nullptr);

// Result of comparing the host's list against the joiner's own.
struct ModSyncReport {
    bool match = true;       // identical ids, versions, checksums, order
    bool orderDiffers = false; // same mods, different load order
    std::vector<std::string> missing;    // host has, joiner lacks
    std::vector<std::string> extra;      // joiner has, host lacks
    // "alpha (host 1.2.0, you 1.1.0)" / "alpha (files differ)".
    std::vector<std::string> mismatched;
    bool HasProblems() const { return !match; }
    // One-line joiner warning, e.g.
    // "MOD MISMATCH: host runs alpha 1.2.0, beta 1.0.0 - you are
    //  missing beta; extra local mod gamma. Install/enable the
    //  same mods (Mods screen, .nemod import) or loot/maps may
    //  differ."
    // Empty string when match (nothing to warn about).
    std::string WarningText(const ModSyncList& host) const;
};

ModSyncReport CompareModSync(const ModSyncList& host,
                             const ModSyncList& local);

} // namespace ne::mods
