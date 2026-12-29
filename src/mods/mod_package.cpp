// mod_package.cpp - see mod_package.h. Hand-rolled ZIP reader/
// writer (stored + raw deflate via zlib when linked, same seam as
// assets/fastfile.cpp) so packaging has no new dependency.
#include "mod_package.h"

#include "mods.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>

#if defined(__has_include)
#  if __has_include(<zlib.h>)
#    define NE_MODPKG_HAVE_ZLIB 1
#    include <zlib.h>
#  endif
#endif

namespace ne::mods {
namespace fs = std::filesystem;
namespace {

// ---- CRC32 (IEEE, the zip flavour) ----------------------------------
uint32_t Crc32(const uint8_t* data, size_t size) {
    static const std::array<uint32_t, 256> table = [] {
        std::array<uint32_t, 256> t{};
        for (uint32_t i = 0; i < 256; ++i) {
            uint32_t c = i;
            for (int k = 0; k < 8; ++k)
                c = (c & 1) ? (0xEDB88320u ^ (c >> 1)) : (c >> 1);
            t[i] = c;
        }
        return t;
    }();
    uint32_t crc = 0xFFFFFFFFu;
    for (size_t i = 0; i < size; ++i)
        crc = table[(crc ^ data[i]) & 0xFF] ^ (crc >> 8);
    return crc ^ 0xFFFFFFFFu;
}

std::string Lower(std::string s) {
    for (char& c : s) c = char(std::tolower((unsigned char)c));
    return s;
}
std::string Trim(const std::string& s) {
    size_t first = s.find_first_not_of(" \t\r\n");
    if (first == std::string::npos) return "";
    size_t last = s.find_last_not_of(" \t\r\n");
    return s.substr(first, last - first + 1);
}

bool ReadWholeFile(const fs::path& path, std::vector<uint8_t>& out,
                   std::string& error) {
    std::ifstream in(path, std::ios::binary | std::ios::ate);
    if (!in) {
        error = "cannot open: " + path.string();
        return false;
    }
    std::streamoff size = in.tellg();
    if (size < 0) {
        error = "cannot stat: " + path.string();
        return false;
    }
    out.resize(size_t(size));
    in.seekg(0);
    if (size > 0 &&
        !in.read(reinterpret_cast<char*>(out.data()), size)) {
        error = "cannot read: " + path.string();
        return false;
    }
    return true;
}

// Minimal manifest read for packaging (full validation happens in
// ModManager::Scan once installed). Keys are case-insensitive,
// '#' comment lines, key=value - same grammar as mods.cpp.
bool ParseManifestText(const std::string& text, ModPackageInfo& info,
                       std::string& error) {
    std::map<std::string, std::string> kv;
    size_t pos = 0;
    while (pos <= text.size()) {
        size_t eol = text.find('\n', pos);
        std::string line = Trim(text.substr(
            pos, eol == std::string::npos ? std::string::npos
                                          : eol - pos));
        pos = eol == std::string::npos ? text.size() + 1 : eol + 1;
        if (line.empty() || line[0] == '#') continue;
        size_t eq = line.find('=');
        if (eq == std::string::npos) {
            error = "mod.txt: malformed line '" + line + "'";
            return false;
        }
        kv[Lower(Trim(line.substr(0, eq)))] = Trim(line.substr(eq + 1));
    }
    auto get = [&](const char* key) {
        auto it = kv.find(key);
        return it == kv.end() ? std::string() : it->second;
    };
    info.id = get("id");
    if (!IsValidModId(info.id)) {
        error = "mod.txt: missing or invalid id '" + info.id + "'";
        return false;
    }
    info.name = get("name");
    if (info.name.empty()) info.name = info.id;
    info.version = get("version");
    if (info.version.empty()) info.version = "1.0.0";
    Version parsed;
    if (!Version::Parse(info.version, parsed)) {
        error = "mod.txt: invalid version '" + info.version + "'";
        return false;
    }
    info.version = parsed.ToString();
    info.author = get("author");
    info.description = get("description");
    std::string api = get("api");
    if (api.empty() ||
        api.find_first_not_of("0123456789") != std::string::npos) {
        error = "mod.txt: missing or invalid api '" + api + "'";
        return false;
    }
    info.api = std::stoi(api);
    if (info.api != kModApiVersion) {
        error = "mod '" + info.id + "' needs mod api " + api +
                ", this engine supports api " +
                std::to_string(kModApiVersion);
        return false;
    }
    return true;
}

// One validated archive entry, bytes already extracted + CRC'd.
struct PackageEntry {
    std::string path; // archive-relative, forward slashes, no prefix
    std::vector<uint8_t> bytes;
};

// Shared tail of inspect/import: given extracted entries (paths
// already prefix-stripped), validate sandbox rules + manifest and
// fill info. Entries are sorted by path on return.
bool ValidateEntries(std::vector<PackageEntry>& entries,
                     ModPackageInfo& info, std::string& error) {
    if (entries.empty()) {
        error = "package is empty";
        return false;
    }
    if (entries.size() > kMaxModFiles) {
        error = "package has too many files (" +
                std::to_string(entries.size()) + " > " +
                std::to_string(kMaxModFiles) + ")";
        return false;
    }
    std::sort(entries.begin(), entries.end(),
              [](const PackageEntry& a, const PackageEntry& b) {
                  return a.path < b.path;
              });
    std::set<std::string> seen;
    std::uintmax_t total = 0;
    const PackageEntry* manifest = nullptr;
    for (const PackageEntry& entry : entries) {
        if (!IsSafeRelativePath(entry.path)) {
            error = "unsafe path in package: '" + entry.path + "'";
            return false;
        }
        if (!seen.insert(Lower(entry.path)).second) {
            error = "duplicate file in package: '" + entry.path + "'";
            return false;
        }
        std::string fileName =
            entry.path.substr(entry.path.find_last_of('/') + 1);
        if (IsExecutableFileName(fileName)) {
            error = "executable/script file in package: '" +
                    entry.path + "' (mods are data only)";
            return false;
        }
        total += entry.bytes.size();
        if (total > kMaxModTotalBytes) {
            error = "package uncompressed size exceeds the mod cap (" +
                    std::to_string(kMaxModTotalBytes / (1024 * 1024)) +
                    " MiB)";
            return false;
        }
        if (entry.path == kManifestFileName) manifest = &entry;
    }
    if (!manifest) {
        error = "package has no mod.txt manifest at its root";
        return false;
    }
    if (manifest->bytes.size() > kMaxManifestBytes) {
        error = "mod.txt is too large";
        return false;
    }
    std::string text(manifest->bytes.begin(), manifest->bytes.end());
    if (!ParseManifestText(text, info, error)) return false;
    info.files.clear();
    for (const PackageEntry& entry : entries)
        info.files.push_back(entry.path);
    info.totalBytes = total;
    return true;
}

// ---- zip reading ------------------------------------------------------

uint16_t Get16(const uint8_t* p) {
    return uint16_t(p[0]) | uint16_t(uint16_t(p[1]) << 8);
}
uint32_t Get32(const uint8_t* p) {
    return uint32_t(p[0]) | (uint32_t(p[1]) << 8) |
           (uint32_t(p[2]) << 16) | (uint32_t(p[3]) << 24);
}

bool InflateRaw(const uint8_t* data, size_t size, size_t expected,
                std::vector<uint8_t>& out, std::string& error) {
#ifdef NE_MODPKG_HAVE_ZLIB
    out.assign(expected, 0);
    z_stream zs{};
    zs.next_in = const_cast<Bytef*>(data);
    zs.avail_in = uInt(size);
    zs.next_out = out.data();
    zs.avail_out = uInt(expected);
    if (inflateInit2(&zs, -15) != Z_OK) {
        error = "zlib inflateInit failed";
        return false;
    }
    int rc = inflate(&zs, Z_FINISH);
    size_t produced = zs.total_out;
    inflateEnd(&zs);
    if ((rc != Z_STREAM_END && rc != Z_OK && rc != Z_BUF_ERROR) ||
        produced != expected) {
        error = "corrupt deflate stream in package";
        return false;
    }
    return true;
#else
    (void)data; (void)size; (void)expected; (void)out;
    error = "package uses deflate compression but zlib is not "
            "linked in this build (re-export as stored zip)";
    return false;
#endif
}

// Parse + extract a whole package in memory (caps bound this to
// the mod sandbox size). Paths come back prefix-stripped: a
// single wrapping folder is removed, mod.txt ends up at the root.
bool ReadPackage(const std::string& packagePath,
                 std::vector<PackageEntry>& entries,
                 ModPackageInfo& info, std::string& error) {
    entries.clear();
    std::error_code ec;
    auto fileSize = fs::file_size(packagePath, ec);
    if (ec) {
        error = "package not found: " + packagePath;
        return false;
    }
    if (fileSize > kMaxModPackageBytes) {
        error = "package file too large: " + packagePath;
        return false;
    }
    std::vector<uint8_t> zip;
    if (!ReadWholeFile(packagePath, zip, error)) return false;
    if (zip.size() < 22) {
        error = "not a .nemod (zip) package: " + packagePath;
        return false;
    }
    // End of central directory: scan the tail (comment <= 64 KiB).
    size_t eocd = std::string::npos;
    size_t scan = std::min(zip.size(), size_t(22 + 65535));
    for (size_t i = zip.size() - 22 + 1; i-- > zip.size() - scan;) {
        if (Get32(&zip[i]) != 0x06054b50u) continue;
        if (i + 22 + Get16(&zip[i + 20]) == zip.size()) {
            eocd = i;
            break;
        }
    }
    if (eocd == std::string::npos) {
        error = "not a .nemod (zip) package: " + packagePath;
        return false;
    }
    const uint8_t* tail = &zip[eocd];
    uint16_t disk = Get16(tail + 4), cdDisk = Get16(tail + 6);
    uint16_t countHere = Get16(tail + 8), count = Get16(tail + 10);
    uint32_t cdSize = Get32(tail + 12), cdOffset = Get32(tail + 16);
    if (disk != 0 || cdDisk != 0 || countHere != count) {
        error = "multi-disk packages are not supported";
        return false;
    }
    if (count == 0xFFFF || cdSize == 0xFFFFFFFFu ||
        cdOffset == 0xFFFFFFFFu) {
        error = "zip64 packages are not supported";
        return false;
    }
    if (count > kMaxModFiles + 64) { // + directory entries
        error = "package has too many entries";
        return false;
    }
    if (uint64_t(cdOffset) + cdSize > eocd) {
        error = "corrupt package (central directory out of bounds)";
        return false;
    }

    struct Central {
        std::string name;
        uint16_t flags = 0, method = 0;
        uint32_t crc = 0, compSize = 0, size = 0, localOffset = 0;
        uint32_t externalAttrs = 0;
    };
    std::vector<Central> centrals;
    size_t pos = cdOffset;
    for (uint16_t i = 0; i < count; ++i) {
        if (pos + 46 > zip.size() ||
            Get32(&zip[pos]) != 0x02014b50u) {
            error = "corrupt package (bad central directory)";
            return false;
        }
        const uint8_t* c = &zip[pos];
        Central entry;
        entry.flags = Get16(c + 8);
        entry.method = Get16(c + 10);
        entry.crc = Get32(c + 16);
        entry.compSize = Get32(c + 20);
        entry.size = Get32(c + 24);
        uint16_t nameLen = Get16(c + 28);
        uint16_t extraLen = Get16(c + 30);
        uint16_t commentLen = Get16(c + 32);
        entry.externalAttrs = Get32(c + 38);
        entry.localOffset = Get32(c + 42);
        if (pos + 46 + nameLen + extraLen + commentLen > zip.size()) {
            error = "corrupt package (truncated central directory)";
            return false;
        }
        entry.name.assign(reinterpret_cast<const char*>(c + 46),
                          nameLen);
        pos += 46 + nameLen + extraLen + commentLen;
        centrals.push_back(std::move(entry));
    }

    // Extract files (directory entries carry no data).
    std::vector<PackageEntry> raw;
    std::uintmax_t totalUncompressed = 0;
    for (const Central& entry : centrals) {
        std::string name = entry.name;
        std::replace(name.begin(), name.end(), '\\', '/');
        if (!name.empty() && name.back() == '/') continue; // dir
        if (entry.flags & 0x1) {
            error = "encrypted packages are not supported";
            return false;
        }
        // Unix symlink entries must never materialise on disk.
        uint32_t unixMode = entry.externalAttrs >> 16;
        if ((unixMode & 0170000u) == 0120000u) {
            error = "symlink in package: '" + name + "'";
            return false;
        }
        if (entry.compSize == 0xFFFFFFFFu ||
            entry.size == 0xFFFFFFFFu ||
            entry.localOffset == 0xFFFFFFFFu) {
            error = "zip64 packages are not supported";
            return false;
        }
        totalUncompressed += entry.size;
        if (totalUncompressed > kMaxModTotalBytes) {
            error = "package uncompressed size exceeds the mod cap";
            return false;
        }
        // Local header must agree with the central directory.
        size_t local = entry.localOffset;
        if (local + 30 > zip.size() ||
            Get32(&zip[local]) != 0x04034b50u) {
            error = "corrupt package (bad local header for '" + name +
                    "')";
            return false;
        }
        uint16_t localNameLen = Get16(&zip[local + 26]);
        uint16_t localExtraLen = Get16(&zip[local + 28]);
        size_t dataPos = local + 30 + localNameLen + localExtraLen;
        if (dataPos + entry.compSize > zip.size()) {
            error = "corrupt package (truncated data for '" + name +
                    "')";
            return false;
        }
        PackageEntry out;
        out.path = name;
        const uint8_t* data = &zip[dataPos];
        if (entry.method == 0) { // stored
            if (entry.compSize != entry.size) {
                error = "corrupt package (stored size mismatch for '" +
                        name + "')";
                return false;
            }
            out.bytes.assign(data, data + entry.size);
        } else if (entry.method == 8) { // deflate
            if (!InflateRaw(data, entry.compSize, entry.size,
                            out.bytes, error)) {
                error += " ('" + name + "')";
                return false;
            }
        } else {
            error = "unsupported compression method " +
                    std::to_string(entry.method) + " for '" + name +
                    "' (stored/deflate only)";
            return false;
        }
        if (Crc32(out.bytes.data(), out.bytes.size()) != entry.crc) {
            error = "CRC mismatch in package: '" + name + "'";
            return false;
        }
        raw.push_back(std::move(out));
    }

    // Unwrap a single top folder ("my_mod/mod.txt" -> "mod.txt")
    // when there is no manifest at the root.
    bool rootManifest = false;
    for (const PackageEntry& e : raw)
        if (e.path == kManifestFileName) rootManifest = true;
    if (!rootManifest && !raw.empty()) {
        std::string prefix;
        bool single = true;
        for (const PackageEntry& e : raw) {
            size_t slash = e.path.find('/');
            if (slash == std::string::npos) { single = false; break; }
            std::string top = e.path.substr(0, slash + 1);
            if (prefix.empty()) prefix = top;
            else if (prefix != top) { single = false; break; }
        }
        if (single) {
            for (PackageEntry& e : raw)
                e.path = e.path.substr(prefix.size());
        }
    }
    entries = std::move(raw);
    return ValidateEntries(entries, info, error);
}

// ---- zip writing ------------------------------------------------------

void Put16(std::vector<uint8_t>& out, uint16_t v) {
    out.push_back(uint8_t(v & 0xFF));
    out.push_back(uint8_t((v >> 8) & 0xFF));
}
void Put32(std::vector<uint8_t>& out, uint32_t v) {
    for (int i = 0; i < 4; ++i)
        out.push_back(uint8_t((v >> (8 * i)) & 0xFF));
}

bool DeflateRaw(const uint8_t* data, size_t size,
                std::vector<uint8_t>& out) {
#ifdef NE_MODPKG_HAVE_ZLIB
    uLongf bound = compressBound(uLong(size));
    out.assign(bound, 0);
    z_stream zs{};
    zs.next_in = const_cast<Bytef*>(data);
    zs.avail_in = uInt(size);
    zs.next_out = out.data();
    zs.avail_out = uInt(bound);
    if (deflateInit2(&zs, 9, Z_DEFLATED, -15, 8,
                     Z_DEFAULT_STRATEGY) != Z_OK)
        return false;
    int rc = deflate(&zs, Z_FINISH);
    size_t produced = zs.total_out;
    deflateEnd(&zs);
    if (rc != Z_STREAM_END) return false;
    out.resize(produced);
    return true;
#else
    (void)data; (void)size; (void)out;
    return false; // caller falls back to stored
#endif
}

} // namespace

bool IsModPackageFileName(const std::string& fileName) {
    std::string lower = Lower(fileName);
    std::string ext = kModPackageExtension;
    return lower.size() > ext.size() &&
           lower.compare(lower.size() - ext.size(), ext.size(), ext) ==
               0;
}

bool InspectModPackage(const std::string& packagePath,
                       ModPackageInfo& info, std::string& error) {
    std::vector<PackageEntry> entries;
    info = ModPackageInfo{};
    return ReadPackage(packagePath, entries, info, error);
}

bool ExportModPackage(const std::string& modFolder,
                      const std::string& outPath,
                      ModPackageInfo* info, std::string& error) {
    error.clear();
    std::error_code ec;
    fs::path root(modFolder);
    if (!fs::is_directory(root, ec)) {
        error = "mod folder not found: " + modFolder;
        return false;
    }
    // Collect + validate exactly like an import would, so an
    // exported package always re-imports.
    std::vector<PackageEntry> entries;
    fs::recursive_directory_iterator it(
        root, fs::directory_options::skip_permission_denied, ec);
    if (ec) {
        error = "cannot read mod folder: " + modFolder;
        return false;
    }
    for (const fs::directory_entry& entry : it) {
        std::error_code entryEc;
        if (entry.is_symlink(entryEc)) {
            error = "symlink in mod folder (not packaged): " +
                    entry.path().string();
            return false;
        }
        if (!entry.is_regular_file(entryEc)) continue;
        fs::path rel = fs::relative(entry.path(), root, entryEc);
        if (entryEc) continue;
        PackageEntry out;
        out.path = rel.generic_string();
        if (!ReadWholeFile(entry.path(), out.bytes, error))
            return false;
        entries.push_back(std::move(out));
    }
    ModPackageInfo parsed;
    if (!ValidateEntries(entries, parsed, error)) return false;

    // Deterministic zip: sorted entries (ValidateEntries sorted),
    // fixed DOS date 1980-01-01, no extra fields/comments besides
    // the workshop-style archive comment naming the mod.
    std::vector<uint8_t> zip;
    struct CentralRecord {
        std::string name;
        uint16_t method = 0;
        uint32_t crc = 0, compSize = 0, size = 0, offset = 0;
    };
    std::vector<CentralRecord> centrals;
    for (const PackageEntry& entry : entries) {
        std::vector<uint8_t> compressed;
        uint16_t method = 0;
        const uint8_t* payload = entry.bytes.data();
        size_t payloadSize = entry.bytes.size();
        if (!entry.bytes.empty() &&
            DeflateRaw(entry.bytes.data(), entry.bytes.size(),
                       compressed) &&
            compressed.size() < entry.bytes.size()) {
            method = 8;
            payload = compressed.data();
            payloadSize = compressed.size();
        }
        CentralRecord record;
        record.name = entry.path;
        record.method = method;
        record.crc = Crc32(entry.bytes.data(), entry.bytes.size());
        record.compSize = uint32_t(payloadSize);
        record.size = uint32_t(entry.bytes.size());
        record.offset = uint32_t(zip.size());
        Put32(zip, 0x04034b50u);      // local header
        Put16(zip, 20);               // version needed
        Put16(zip, 0x0800);           // UTF-8 names
        Put16(zip, method);
        Put16(zip, 0);                // mod time
        Put16(zip, 0x21);             // mod date 1980-01-01
        Put32(zip, record.crc);
        Put32(zip, record.compSize);
        Put32(zip, record.size);
        Put16(zip, uint16_t(record.name.size()));
        Put16(zip, 0);                // extra length
        zip.insert(zip.end(), record.name.begin(), record.name.end());
        zip.insert(zip.end(), payload, payload + payloadSize);
        centrals.push_back(std::move(record));
    }
    uint32_t cdOffset = uint32_t(zip.size());
    for (const CentralRecord& record : centrals) {
        Put32(zip, 0x02014b50u);      // central directory
        Put16(zip, 20);               // version made by
        Put16(zip, 20);               // version needed
        Put16(zip, 0x0800);
        Put16(zip, record.method);
        Put16(zip, 0);
        Put16(zip, 0x21);
        Put32(zip, record.crc);
        Put32(zip, record.compSize);
        Put32(zip, record.size);
        Put16(zip, uint16_t(record.name.size()));
        Put16(zip, 0);                // extra
        Put16(zip, 0);                // comment
        Put16(zip, 0);                // disk
        Put16(zip, 0);                // internal attrs
        Put32(zip, 0100644u << 16);   // regular file 0644
        Put32(zip, record.offset);
        zip.insert(zip.end(), record.name.begin(), record.name.end());
    }
    uint32_t cdSize = uint32_t(zip.size()) - cdOffset;
    std::string comment = "NewEngine mod package: " + parsed.id +
                          " " + parsed.version + " (api " +
                          std::to_string(parsed.api) + ")";
    Put32(zip, 0x06054b50u);          // end of central directory
    Put16(zip, 0);
    Put16(zip, 0);
    Put16(zip, uint16_t(centrals.size()));
    Put16(zip, uint16_t(centrals.size()));
    Put32(zip, cdSize);
    Put32(zip, cdOffset);
    Put16(zip, uint16_t(comment.size()));
    zip.insert(zip.end(), comment.begin(), comment.end());

    fs::path out(outPath);
    if (out.has_parent_path())
        fs::create_directories(out.parent_path(), ec);
    std::ofstream stream(out, std::ios::binary | std::ios::trunc);
    if (!stream ||
        !stream.write(reinterpret_cast<const char*>(zip.data()),
                      std::streamsize(zip.size()))) {
        error = "cannot write package: " + outPath;
        return false;
    }
    if (info) *info = parsed;
    return true;
}

bool ImportModPackage(const std::string& packagePath,
                      const std::string& modsDir, bool overwrite,
                      ModPackageInfo* info, std::string& error) {
    error.clear();
    std::vector<PackageEntry> entries;
    ModPackageInfo parsed;
    if (!ReadPackage(packagePath, entries, parsed, error))
        return false;

    std::error_code ec;
    fs::path modsRoot(modsDir);
    fs::create_directories(modsRoot, ec);
    fs::path dest = modsRoot / parsed.id;
    bool destExists = fs::exists(dest, ec);
    if (destExists && !overwrite) {
        error = "mod '" + parsed.id + "' is already installed at " +
                dest.string() +
                " (enable overwrite to update it)";
        return false;
    }
    // Extract to staging, then rename into place: a crash or a
    // bad entry mid-write never leaves a half-installed mod, and
    // an update keeps the old install until the new one is whole.
    fs::path staging = modsRoot / (".nemod-staging-" + parsed.id);
    fs::path backup = modsRoot / (".nemod-backup-" + parsed.id);
    fs::remove_all(staging, ec);
    fs::remove_all(backup, ec);
    for (const PackageEntry& entry : entries) {
        fs::path target = staging / entry.path;
        fs::create_directories(target.parent_path(), ec);
        std::ofstream stream(target,
                             std::ios::binary | std::ios::trunc);
        if (!stream ||
            (!entry.bytes.empty() &&
             !stream.write(
                 reinterpret_cast<const char*>(entry.bytes.data()),
                 std::streamsize(entry.bytes.size())))) {
            error = "cannot extract '" + entry.path + "' to " +
                    target.string();
            fs::remove_all(staging, ec);
            return false;
        }
    }
    if (destExists) {
        fs::rename(dest, backup, ec);
        if (ec) {
            error = "cannot move existing mod aside: " + dest.string();
            fs::remove_all(staging, ec);
            return false;
        }
    }
    fs::rename(staging, dest, ec);
    if (ec) {
        // Roll the old install back before giving up.
        std::error_code rollbackEc;
        if (destExists) fs::rename(backup, dest, rollbackEc);
        fs::remove_all(staging, rollbackEc);
        error = "cannot install mod to " + dest.string();
        return false;
    }
    fs::remove_all(backup, ec);
    parsed.installedPath = dest.string();
    if (info) *info = parsed;
    return true;
}

std::vector<std::string> ListModPackages(const std::string& folder) {
    std::vector<std::string> out;
    std::error_code ec;
    for (const fs::directory_entry& entry :
         fs::directory_iterator(folder, ec)) {
        std::error_code entryEc;
        if (!entry.is_regular_file(entryEc)) continue;
        if (IsModPackageFileName(entry.path().filename().string()))
            out.push_back(entry.path().string());
    }
    std::sort(out.begin(), out.end());
    return out;
}

} // namespace ne::mods
