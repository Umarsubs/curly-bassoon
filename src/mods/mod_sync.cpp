// mod_sync.cpp - see mod_sync.h.
#include "mod_sync.h"

#include "mods.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <filesystem>
#include <fstream>

namespace ne::mods {
namespace fs = std::filesystem;
namespace {

// Minimal SHA-256 (FIPS 180-4). No crypto dependency for a
// checksum whose job is "are these the same files", and the test
// suite pins it against the standard "abc" / empty vectors.
struct Sha256 {
    uint32_t h[8] = {0x6a09e667u, 0xbb67ae85u, 0x3c6ef372u,
                     0xa54ff53au, 0x510e527fu, 0x9b05688cu,
                     0x1f83d9abu, 0x5be0cd19u};
    uint64_t total = 0;
    uint8_t block[64] = {};
    size_t blockLen = 0;

    static uint32_t RotR(uint32_t x, int n) {
        return (x >> n) | (x << (32 - n));
    }
    void Compress(const uint8_t* p) {
        static const uint32_t k[64] = {
            0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u,
            0x3956c25bu, 0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u,
            0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u,
            0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u,
            0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu,
            0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
            0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u,
            0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u,
            0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u,
            0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
            0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u,
            0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
            0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u,
            0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
            0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u,
            0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u};
        uint32_t w[64];
        for (int i = 0; i < 16; ++i)
            w[i] = (uint32_t(p[i * 4]) << 24) |
                   (uint32_t(p[i * 4 + 1]) << 16) |
                   (uint32_t(p[i * 4 + 2]) << 8) | uint32_t(p[i * 4 + 3]);
        for (int i = 16; i < 64; ++i) {
            uint32_t s0 = RotR(w[i - 15], 7) ^ RotR(w[i - 15], 18) ^
                          (w[i - 15] >> 3);
            uint32_t s1 = RotR(w[i - 2], 17) ^ RotR(w[i - 2], 19) ^
                          (w[i - 2] >> 10);
            w[i] = w[i - 16] + s0 + w[i - 7] + s1;
        }
        uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4],
                 f = h[5], g = h[6], hh = h[7];
        for (int i = 0; i < 64; ++i) {
            uint32_t s1 = RotR(e, 6) ^ RotR(e, 11) ^ RotR(e, 25);
            uint32_t ch = (e & f) ^ (~e & g);
            uint32_t t1 = hh + s1 + ch + k[i] + w[i];
            uint32_t s0 = RotR(a, 2) ^ RotR(a, 13) ^ RotR(a, 22);
            uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
            uint32_t t2 = s0 + maj;
            hh = g; g = f; f = e; e = d + t1;
            d = c; c = b; b = a; a = t1 + t2;
        }
        h[0] += a; h[1] += b; h[2] += c; h[3] += d;
        h[4] += e; h[5] += f; h[6] += g; h[7] += hh;
    }
    void Update(const uint8_t* data, size_t size) {
        total += size;
        while (size > 0) {
            size_t take = std::min(size, sizeof(block) - blockLen);
            std::memcpy(block + blockLen, data, take);
            blockLen += take;
            data += take;
            size -= take;
            if (blockLen == sizeof(block)) {
                Compress(block);
                blockLen = 0;
            }
        }
    }
    void Update(const std::string& s) {
        Update(reinterpret_cast<const uint8_t*>(s.data()), s.size());
    }
    std::array<uint8_t, 32> Finish() {
        uint64_t bits = total * 8;
        uint8_t pad = 0x80;
        Update(&pad, 1);
        uint8_t zero = 0;
        while (blockLen != 56) Update(&zero, 1);
        uint8_t len[8];
        for (int i = 0; i < 8; ++i)
            len[i] = uint8_t(bits >> (56 - 8 * i));
        // Feed the length without counting it in total again:
        // Update() would bump total, but bits is already captured
        // and Finish is terminal, so it does not matter.
        Update(len, 8);
        std::array<uint8_t, 32> out{};
        for (int i = 0; i < 8; ++i)
            for (int j = 0; j < 4; ++j)
                out[size_t(i * 4 + j)] =
                    uint8_t(h[i] >> (24 - 8 * j));
        return out;
    }
};

std::string Hex(const std::array<uint8_t, 32>& digest) {
    static const char* kHex = "0123456789abcdef";
    std::string out;
    out.reserve(64);
    for (uint8_t b : digest) {
        out.push_back(kHex[b >> 4]);
        out.push_back(kHex[b & 0xF]);
    }
    return out;
}

std::string Join(const std::vector<std::string>& parts,
                 const char* sep) {
    std::string out;
    for (size_t i = 0; i < parts.size(); ++i) {
        if (i) out += sep;
        out += parts[i];
    }
    return out;
}

} // namespace

std::string Sha256Hex(const uint8_t* data, size_t size) {
    Sha256 sha;
    if (data && size) sha.Update(data, size);
    return Hex(sha.Finish());
}

const ModSyncEntry* ModSyncList::Find(const std::string& id) const {
    for (const ModSyncEntry& e : entries)
        if (e.id == id) return &e;
    return nullptr;
}

std::string ModSyncList::Fingerprint() const {
    if (entries.empty()) return "";
    Sha256 sha;
    for (const ModSyncEntry& e : entries) {
        sha.Update(e.id);
        sha.Update(std::string(1, '\0'));
        sha.Update(e.version);
        sha.Update(std::string(1, '\0'));
        sha.Update(e.checksum);
        sha.Update(std::string(1, '\0'));
    }
    return Hex(sha.Finish()).substr(0, 16);
}

std::string ModSyncList::Summary() const {
    std::vector<std::string> parts;
    for (const ModSyncEntry& e : entries)
        parts.push_back(e.id + " " + e.version);
    return Join(parts, ", ");
}

bool ModFolderChecksum(const std::string& rootPath,
                       std::string& checksumOut, std::string& error) {
    checksumOut.clear();
    error.clear();
    std::error_code ec;
    fs::path root(rootPath);
    if (!fs::is_directory(root, ec)) {
        error = "mod folder not found: " + rootPath;
        return false;
    }
    // Collect first, sort by relative path: directory iteration
    // order is filesystem-dependent and must not change the hash.
    struct FileEntry {
        std::string rel; // forward-slash relative path
        fs::path full;
        bool symlink = false;
    };
    std::vector<FileEntry> files;
    fs::recursive_directory_iterator it(
        root, fs::directory_options::skip_permission_denied, ec);
    if (ec) {
        error = "cannot read mod folder: " + rootPath;
        return false;
    }
    for (const fs::directory_entry& entry : it) {
        std::error_code entryEc;
        bool isLink = entry.is_symlink(entryEc);
        if (!isLink && !entry.is_regular_file(entryEc)) continue;
        fs::path rel = fs::relative(entry.path(), root, entryEc);
        if (entryEc) continue;
        files.push_back({rel.generic_string(), entry.path(), isLink});
        if (files.size() > kMaxModFiles) {
            error = "mod has too many files to checksum: " + rootPath;
            return false;
        }
    }
    std::sort(files.begin(), files.end(),
              [](const FileEntry& a, const FileEntry& b) {
                  return a.rel < b.rel;
              });

    Sha256 sha;
    std::vector<char> buffer(64 * 1024);
    for (const FileEntry& file : files) {
        sha.Update(file.rel);
        sha.Update(std::string(1, '\0'));
        if (file.symlink) {
            std::error_code linkEc;
            fs::path target = fs::read_symlink(file.full, linkEc);
            std::string text = "symlink:" + target.generic_string();
            sha.Update(std::to_string(text.size()));
            sha.Update(std::string(1, '\0'));
            sha.Update(text);
            sha.Update(std::string(1, '\0'));
            continue;
        }
        std::ifstream in(file.full, std::ios::binary);
        if (!in) {
            error = "cannot read mod file: " + file.full.string();
            return false;
        }
        std::error_code sizeEc;
        auto size = fs::file_size(file.full, sizeEc);
        if (sizeEc) {
            error = "cannot stat mod file: " + file.full.string();
            return false;
        }
        sha.Update(std::to_string(size));
        sha.Update(std::string(1, '\0'));
        while (in) {
            in.read(buffer.data(), std::streamsize(buffer.size()));
            std::streamsize got = in.gcount();
            if (got > 0)
                sha.Update(reinterpret_cast<const uint8_t*>(buffer.data()),
                           size_t(got));
        }
        sha.Update(std::string(1, '\0'));
    }
    checksumOut = Hex(sha.Finish());
    return true;
}

ModSyncList BuildModSyncList(const ModManager& manager,
                             std::vector<std::string>* warnings) {
    ModSyncList list;
    for (const ModInfo* mod : manager.loadOrder()) {
        ModSyncEntry entry;
        entry.id = mod->manifest.id;
        entry.version = mod->manifest.version.ToString();
        std::string error;
        if (!ModFolderChecksum(mod->rootPath, entry.checksum, error)) {
            entry.checksum.clear();
            if (warnings)
                warnings->push_back("mod '" + entry.id +
                                    "' checksum failed: " + error);
        }
        list.entries.push_back(std::move(entry));
    }
    return list;
}

ModSyncReport CompareModSync(const ModSyncList& host,
                             const ModSyncList& local) {
    ModSyncReport report;
    for (const ModSyncEntry& h : host.entries) {
        const ModSyncEntry* mine = local.Find(h.id);
        if (!mine) {
            report.missing.push_back(h.id + " " + h.version);
        } else if (mine->version != h.version) {
            report.mismatched.push_back(h.id + " (host " + h.version +
                                        ", you " + mine->version + ")");
        } else if (mine->checksum != h.checksum) {
            report.mismatched.push_back(h.id + " (files differ)");
        }
    }
    for (const ModSyncEntry& mine : local.entries)
        if (!host.Find(mine.id)) report.extra.push_back(mine.id);
    // Same set + same checksums but a different sequence still
    // changes who wins content conflicts and which catalog id a
    // mod weapon gets, so it is a mismatch worth warning about.
    if (report.missing.empty() && report.extra.empty() &&
        report.mismatched.empty() && host.entries != local.entries)
        report.orderDiffers = true;
    report.match = report.missing.empty() && report.extra.empty() &&
                   report.mismatched.empty() && !report.orderDiffers;
    return report;
}

std::string ModSyncReport::WarningText(const ModSyncList& host) const {
    if (match) return "";
    std::string out = "MOD MISMATCH: host runs " +
                      (host.empty() ? std::string("no mods")
                                    : host.Summary());
    std::vector<std::string> problems;
    if (!missing.empty())
        problems.push_back("you are missing " + Join(missing, ", "));
    if (!mismatched.empty())
        problems.push_back("different version/files: " +
                           Join(mismatched, ", "));
    if (!extra.empty())
        problems.push_back("extra local mod(s) enabled: " +
                           Join(extra, ", "));
    if (orderDiffers)
        problems.push_back("same mods but different load order");
    out += " - " + Join(problems, "; ") +
           ". Install/enable the same mods in the same order "
           "(Mods screen / .nemod import) or loot, maps and "
           "weapons may differ from the host.";
    return out;
}

} // namespace ne::mods
