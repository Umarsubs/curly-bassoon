// mods.cpp - discovery, manifest/def parsing, sandbox validation,
// load-order resolution and content merging. Data only: nothing
// found under the mods folder is executed or loaded as code.
#include "mods.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <set>
#include <unordered_map>
#include <utility>

namespace ne::mods {
namespace {

namespace fs = std::filesystem;
using engine::lobby::ItemDef;
using engine::lobby::Rarity;
using engine::lobby::Slot;

// ---- small text helpers ------------------------------------------------

std::string Trim(const std::string& s) {
    size_t b = 0, e = s.size();
    while (b < e && std::isspace((unsigned char)s[b])) ++b;
    while (e > b && std::isspace((unsigned char)s[e - 1])) --e;
    return s.substr(b, e - b);
}
std::string Lower(std::string s) {
    for (char& c : s) c = char(std::tolower((unsigned char)c));
    return s;
}
std::vector<std::string> Split(const std::string& s, char sep) {
    std::vector<std::string> out;
    size_t start = 0;
    while (start <= s.size()) {
        size_t pos = s.find(sep, start);
        if (pos == std::string::npos) pos = s.size();
        std::string part = Trim(s.substr(start, pos - start));
        if (!part.empty()) out.push_back(part);
        if (pos == s.size()) break;
        start = pos + 1;
    }
    return out;
}
bool ParseIntStrict(const std::string& s, long long& out) {
    if (s.empty()) return false;
    size_t i = (s[0] == '-' || s[0] == '+') ? 1 : 0;
    if (i == s.size()) return false;
    long long v = 0;
    for (; i < s.size(); ++i) {
        if (!std::isdigit((unsigned char)s[i])) return false;
        v = v * 10 + (s[i] - '0');
        if (v > 4000000000LL) return false;
    }
    out = s[0] == '-' ? -v : v;
    return true;
}
bool ParseFloatStrict(const std::string& s, float& out) {
    if (s.empty()) return false;
    try {
        size_t used = 0;
        float v = std::stof(s, &used);
        if (used != s.size() || !std::isfinite(v)) return false;
        out = v;
        return true;
    } catch (...) {
        return false;
    }
}
bool ParseBool(const std::string& s, bool& out) {
    std::string t = Lower(s);
    if (t == "1" || t == "true" || t == "yes" || t == "on") {
        out = true; return true;
    }
    if (t == "0" || t == "false" || t == "no" || t == "off") {
        out = false; return true;
    }
    return false;
}
// Asset/sound/model identifiers: a bare name, never a path.
bool IsIdentifier(const std::string& s) {
    if (s.empty() || s.size() > 96) return false;
    if (s.find("..") != std::string::npos) return false;
    for (char c : s)
        if (!std::isalnum((unsigned char)c) && c != '_' && c != '-' &&
            c != '.')
            return false;
    return true;
}
bool HasControlChars(const std::string& s) {
    for (unsigned char c : s)
        if (c < 0x20 && c != '\t') return true;
    return false;
}

std::ifstream OpenIn(const fs::path& p) {
#ifdef _WIN32
    return std::ifstream(p, std::ios::binary | std::ios::ate);
#else
    return std::ifstream(p, std::ios::binary | std::ios::ate);
#endif
}
std::ofstream OpenOut(const fs::path& p) {
#ifdef _WIN32
    return std::ofstream(p, std::ios::binary | std::ios::trunc);
#else
    return std::ofstream(p, std::ios::binary | std::ios::trunc);
#endif
}
// Read a text file under a size cap. Error text on failure.
bool ReadTextCapped(const fs::path& p, std::uintmax_t cap,
                    std::string& out, std::string& error) {
    std::ifstream in = OpenIn(p);
    if (!in) { error = "unreadable"; return false; }
    std::streamoff size = in.tellg();
    if (size < 0) { error = "unreadable"; return false; }
    if (std::uintmax_t(size) > cap) {
        error = "file too large (" + std::to_string(size) + " bytes, cap " +
                std::to_string(cap) + ")";
        return false;
    }
    out.resize(size_t(size));
    in.seekg(0);
    if (size > 0)
        in.read(out.data(), std::streamsize(out.size()));
    if (!in && size > 0) { error = "unreadable"; return false; }
    if (out.find('\0') != std::string::npos) {
        error = "binary content in a text data file";
        return false;
    }
    return true;
}
bool IsWithin(const fs::path& parent, const fs::path& child) {
    std::error_code ec;
    fs::path rel = fs::relative(child, parent, ec);
    if (ec || rel.empty()) return false;
    for (const fs::path& part : rel)
        if (part == "..") return false;
    return true;
}

// key=value file: '#' full-line comments, blank lines ignored.
// Duplicate keys and malformed lines are errors (with line no).
struct KeyValues {
    std::map<std::string, std::string> values;
    std::vector<std::string> errors;
    bool Has(const std::string& k) const { return values.count(k) != 0; }
    std::string Get(const std::string& k,
                    const std::string& fallback = "") const {
        auto it = values.find(k);
        return it == values.end() ? fallback : it->second;
    }
};
KeyValues ParseKeyValues(const std::string& text) {
    KeyValues kv;
    int lineNo = 0;
    size_t start = 0;
    while (start <= text.size()) {
        size_t pos = text.find('\n', start);
        if (pos == std::string::npos) pos = text.size();
        std::string line = Trim(text.substr(start, pos - start));
        ++lineNo;
        start = pos + 1;
        if (line.empty() || line[0] == '#') {
            if (pos == text.size()) break;
            continue;
        }
        size_t eq = line.find('=');
        if (eq == std::string::npos) {
            kv.errors.push_back("line " + std::to_string(lineNo) +
                                ": expected key=value");
        } else {
            std::string key = Lower(Trim(line.substr(0, eq)));
            std::string value = Trim(line.substr(eq + 1));
            if (key.empty())
                kv.errors.push_back("line " + std::to_string(lineNo) +
                                    ": empty key");
            else if (kv.values.count(key))
                kv.errors.push_back("line " + std::to_string(lineNo) +
                                    ": duplicate key '" + key + "'");
            else if (HasControlChars(value))
                kv.errors.push_back("line " + std::to_string(lineNo) +
                                    ": control characters in value");
            else
                kv.values[key] = value;
        }
        if (pos == text.size()) break;
    }
    return kv;
}
void WarnUnknownKeys(const KeyValues& kv,
                     const std::set<std::string>& known,
                     std::vector<Diagnostic>& diags,
                     const std::string& modId, const std::string& path) {
    for (const auto& [key, value] : kv.values)
        if (!known.count(key))
            diags.push_back({Severity::Warning, modId, path,
                             "unknown key '" + key + "' ignored"});
}
bool CheckLength(const std::string& value, size_t cap, const char* field,
                 std::string& error) {
    if (value.size() > cap) {
        error = std::string(field) + " too long (cap " +
                std::to_string(cap) + " chars)";
        return false;
    }
    return true;
}
// Numeric field with range; absent = keep current. Error = present
// but malformed / out of range (sandbox: reject, never clamp a
// weapon into a different weapon silently).
bool FloatField(const KeyValues& kv, const char* key, float lo, float hi,
                float& target, std::string& error) {
    if (!kv.Has(key)) return true;
    float v = 0;
    if (!ParseFloatStrict(kv.Get(key), v) || v < lo || v > hi) {
        error = std::string(key) + " must be a number in [" +
                std::to_string(lo) + ", " + std::to_string(hi) + "], got '" +
                kv.Get(key) + "'";
        return false;
    }
    target = v;
    return true;
}
bool IntField(const KeyValues& kv, const char* key, long long lo,
              long long hi, int& target, std::string& error) {
    if (!kv.Has(key)) return true;
    long long v = 0;
    if (!ParseIntStrict(kv.Get(key), v) || v < lo || v > hi) {
        error = std::string(key) + " must be an integer in [" +
                std::to_string(lo) + ", " + std::to_string(hi) +
                "], got '" + kv.Get(key) + "'";
        return false;
    }
    target = int(v);
    return true;
}

} // namespace

// ---- Version -------------------------------------------------------------

bool Version::Parse(const std::string& text, Version& out) {
    std::vector<std::string> parts = Split(text, '.');
    if (parts.empty() || parts.size() > 3) return false;
    int nums[3] = {0, 0, 0};
    for (size_t i = 0; i < parts.size(); ++i) {
        long long v = 0;
        if (!ParseIntStrict(parts[i], v) || v < 0 || v > 99999)
            return false;
        nums[i] = int(v);
    }
    out = {nums[0], nums[1], nums[2]};
    return true;
}
std::string Version::ToString() const {
    return std::to_string(major) + "." + std::to_string(minor) + "." +
           std::to_string(patch);
}
int Version::Compare(const Version& o) const {
    if (major != o.major) return major < o.major ? -1 : 1;
    if (minor != o.minor) return minor < o.minor ? -1 : 1;
    if (patch != o.patch) return patch < o.patch ? -1 : 1;
    return 0;
}
bool Dependency::SatisfiedBy(const Version& have) const {
    int c = have.Compare(version);
    if (op.empty()) return true;
    if (op == ">=") return c >= 0;
    if (op == "<=") return c <= 0;
    if (op == ">") return c > 0;
    if (op == "<") return c < 0;
    if (op == "=") return c == 0;
    return false;
}
std::string Dependency::ToString() const {
    return op.empty() ? id : id + op + version.ToString();
}
const char* ModStatusName(ModStatus status) {
    switch (status) {
        case ModStatus::Ready: return "Loaded";
        case ModStatus::Disabled: return "Disabled";
        case ModStatus::Invalid: return "Invalid";
        case ModStatus::IncompatibleApi: return "Needs newer engine";
        case ModStatus::DuplicateId: return "Duplicate id";
        case ModStatus::MissingDependency: return "Missing dependency";
        case ModStatus::DependencyCycle: return "Dependency cycle";
        case ModStatus::Conflict: return "Conflict";
    }
    return "Invalid";
}
std::string ModInfo::FirstProblem() const {
    for (const Diagnostic& d : diagnostics)
        if (d.severity == Severity::Error) return d.message;
    for (const Diagnostic& d : diagnostics)
        if (d.severity == Severity::Warning) return d.message;
    return "";
}
const ModMapDef* ModContent::FindMap(const std::string& id) const {
    for (const ModMapDef& m : maps)
        if (m.id == id) return &m;
    return nullptr;
}
const ModWeaponDef* ModContent::FindWeapon(const std::string& id) const {
    for (const ModWeaponDef& w : weapons)
        if (w.id == id) return &w;
    return nullptr;
}
const ModCosmeticDef* ModContent::FindCosmetic(
    const std::string& id) const {
    for (const ModCosmeticDef& c : cosmetics)
        if (c.id == id) return &c;
    return nullptr;
}
int BaseWeaponCatalogId(const std::string& effectiveId) {
    static const char* kIds[] = {"base.ar416", "base.smg9", "base.sr98",
                                 "base.sg12", "base.p9"};
    for (int i = 0; i < 5; ++i)
        if (effectiveId == kIds[i]) return i;
    return -1;
}
const char* BaseWeaponId(int catalogId) {
    static const char* kIds[] = {"base.ar416", "base.smg9", "base.sr98",
                                 "base.sg12", "base.p9"};
    return catalogId >= 0 && catalogId < 5 ? kIds[catalogId] : "";
}

// ---- sandbox predicates ----------------------------------------------------

bool IsValidModId(const std::string& id) {
    if (id.size() < 2 || id.size() > 64) return false;
    if (!std::isalnum((unsigned char)id.front())) return false;
    for (char c : id)
        if (!std::islower((unsigned char)c) &&
            !std::isdigit((unsigned char)c) && c != '_' && c != '-')
            return false;
    return true;
}
bool IsNamespacedId(const std::string& id, const std::string& modId) {
    std::string prefix = modId + ".";
    if (id.size() <= prefix.size() || id.size() > 96) return false;
    if (id.compare(0, prefix.size(), prefix) != 0) return false;
    for (size_t i = prefix.size(); i < id.size(); ++i) {
        char c = id[i];
        if (!std::islower((unsigned char)c) &&
            !std::isdigit((unsigned char)c) && c != '_' && c != '-' &&
            c != '.')
            return false;
    }
    return id.back() != '.' && id.find("..") == std::string::npos;
}
bool IsSafeRelativePath(const std::string& path) {
    if (path.empty() || path.size() > 260) return false;
    if (HasControlChars(path)) return false;
    std::string p = path;
    for (char& c : p)
        if (c == '\\') c = '/';
    if (p.front() == '/' || p.back() == '/') return false;
    if (p.size() >= 2 && std::isalpha((unsigned char)p[0]) && p[1] == ':')
        return false; // drive letter
    for (const std::string& seg : Split(p, '/'))
        if (seg == ".." || seg == ".") return false;
    // Split drops empty segments; "//" must not sneak through.
    if (p.find("//") != std::string::npos) return false;
    return true;
}
bool IsExecutableFileName(const std::string& fileName) {
    std::string ext = Lower(fs::path(fileName).extension().string());
    static const std::set<std::string> kBlocked = {
        ".exe", ".dll", ".so", ".dylib", ".com", ".scr", ".msi",
        ".bat", ".cmd", ".ps1", ".sh", ".bash", ".zsh", ".vbs",
        ".wsf", ".hta", ".js", ".mjs", ".cjs", ".lua", ".py",
        ".rb", ".pl", ".php", ".jar", ".lnk", ".elf", ".ocx",
        ".sys", ".cpl", ".gadget", ".application", ".xbap",
    };
    return kBlocked.count(ext) != 0;
}

namespace {

// Shared id/replaces/name handling for the three def kinds.
// Returns false + error when the def must be skipped.
bool ParseDefHeader(const KeyValues& kv, const std::string& modId,
                    std::string& ownId, std::string& effectiveId,
                    std::string& name, std::string& error) {
    ownId = Lower(kv.Get("id"));
    if (!IsNamespacedId(ownId, modId)) {
        error = "id '" + kv.Get("id") + "' must be namespaced as '" +
                modId + ".<name>'";
        return false;
    }
    effectiveId = ownId;
    std::string replaces = Lower(kv.Get("replaces"));
    if (!replaces.empty()) {
        bool ok = replaces.size() <= 96 &&
                  replaces.find("..") == std::string::npos;
        for (char c : replaces)
            if (!std::islower((unsigned char)c) &&
                !std::isdigit((unsigned char)c) && c != '_' &&
                c != '-' && c != '.')
                ok = false;
        if (!ok) {
            error = "replaces '" + kv.Get("replaces") +
                    "' is not a valid content id";
            return false;
        }
        effectiveId = replaces;
    }
    name = kv.Get("name");
    if (name.empty()) {
        error = "name is required";
        return false;
    }
    return CheckLength(name, 64, "name", error) &&
           CheckLength(kv.Get("description"), 256, "description", error);
}

bool ParseMapDef(const KeyValues& kv, const std::string& modId,
                 const fs::path& modRoot, ModMapDef& out,
                 std::string& error) {
    static const std::set<std::string> kKnown = {
        "id", "replaces", "name", "description", "image", "biome",
        "seed", "sizemeters", "towns", "recommendedplayers",
        "authored", "mapfile"};
    (void)kKnown; // unknown-key warnings handled by caller
    out.sourceMod = modId;
    if (!ParseDefHeader(kv, modId, out.ownId, out.id, out.name, error))
        return false;
    out.description = kv.Get("description");
    out.image = kv.Get("image");
    if (!out.image.empty() && !IsIdentifier(out.image)) {
        error = "image must be a bare asset name, not a path";
        return false;
    }
    std::string biome = Lower(kv.Get("biome", "temperate"));
    static const std::set<std::string> kBiomes = {
        "temperate", "green", "grass", "island", "snow", "arctic",
        "winter", "ice", "desert", "sand", "arid", "dune"};
    if (!kBiomes.count(biome)) {
        error = "biome must be temperate, snow or desert, got '" +
                kv.Get("biome") + "'";
        return false;
    }
    out.biome = game::ParseBiome(biome);
    if (kv.Has("seed")) {
        long long seed = 0;
        if (ParseIntStrict(kv.Get("seed"), seed)) {
            if (seed < 0 || seed > 4294967295LL) {
                error = "seed out of range";
                return false;
            }
            out.seed = std::uint32_t(seed);
        } else {
            // A word seed hashes deterministically, like the
            // PLAY seed box (game/biome.h).
            out.seed = game::HashSeedText(kv.Get("seed"));
        }
    }
    if (!FloatField(kv, "sizemeters", 100.0f, 4000.0f, out.sizeMeters,
                    error) ||
        !IntField(kv, "towns", -1, 64, out.towns, error) ||
        !IntField(kv, "recommendedplayers", 1, 128,
                  out.recommendedPlayers, error))
        return false;
    bool authored = false;
    if (kv.Has("authored") && !ParseBool(kv.Get("authored"), authored)) {
        error = "authored must be 0 or 1";
        return false;
    }
    out.authored = authored;
    out.mapFile = kv.Get("mapfile");
    if (authored) {
        if (!IsSafeRelativePath(out.mapFile) ||
            Lower(fs::path(out.mapFile).extension().string()) != ".map") {
            error = "authored map needs mapFile=<relative .map path "
                    "inside the mod>";
            return false;
        }
        std::error_code ec;
        fs::path rootCanon = fs::canonical(modRoot, ec);
        fs::path fileCanon = fs::canonical(modRoot / out.mapFile, ec);
        if (ec || !fs::is_regular_file(fileCanon, ec) ||
            !IsWithin(rootCanon, fileCanon)) {
            error = "mapFile '" + out.mapFile +
                    "' does not exist inside the mod folder";
            return false;
        }
        out.resolvedMapPath = (modRoot / out.mapFile).generic_string();
    } else if (!out.mapFile.empty()) {
        error = "mapFile is only for authored=1 maps";
        return false;
    }
    return true;
}

bool ParseWeaponDef(const KeyValues& kv, const std::string& modId,
                    ModWeaponDef& out, std::string& error) {
    out.sourceMod = modId;
    std::string name;
    if (!ParseDefHeader(kv, modId, out.ownId, out.id, name, error))
        return false;
    game::WeaponDef& d = out.def;
    d.name = name;
    std::string cls = Lower(kv.Get("class", "ar"));
    using game::WeaponClass;
    if (cls == "pistol") d.cls = WeaponClass::Pistol;
    else if (cls == "smg") d.cls = WeaponClass::SMG;
    else if (cls == "ar") d.cls = WeaponClass::AR;
    else if (cls == "lmg") d.cls = WeaponClass::LMG;
    else if (cls == "dmr") d.cls = WeaponClass::DMR;
    else if (cls == "sniper") d.cls = WeaponClass::Sniper;
    else if (cls == "shotgun") d.cls = WeaponClass::Shotgun;
    else if (cls == "melee") d.cls = WeaponClass::Melee;
    else if (cls == "throwable") d.cls = WeaponClass::Throwable;
    else {
        error = "class must be pistol/smg/ar/lmg/dmr/sniper/shotgun/"
                "melee/throwable";
        return false;
    }
    std::string ammo = Lower(kv.Get("ammo", "medium"));
    using game::AmmoType;
    if (ammo == "light") d.ammo = AmmoType::Light;
    else if (ammo == "medium") d.ammo = AmmoType::Medium;
    else if (ammo == "heavy") d.ammo = AmmoType::Heavy;
    else if (ammo == "shells") d.ammo = AmmoType::Shells;
    else if (ammo == "sniper") d.ammo = AmmoType::Sniper;
    else if (ammo == "energy") d.ammo = AmmoType::Energy;
    else if (ammo == "none") d.ammo = AmmoType::None;
    else {
        error = "ammo must be light/medium/heavy/shells/sniper/"
                "energy/none";
        return false;
    }
    if (kv.Has("modes")) {
        d.modes.clear();
        for (const std::string& mode : Split(Lower(kv.Get("modes")), ',')) {
            using game::FireMode;
            if (mode == "safe") d.modes.push_back(FireMode::Safe);
            else if (mode == "semi") d.modes.push_back(FireMode::Semi);
            else if (mode == "burst") d.modes.push_back(FireMode::Burst);
            else if (mode == "auto") d.modes.push_back(FireMode::Auto);
            else if (mode == "bolt") d.modes.push_back(FireMode::Bolt);
            else if (mode == "pump") d.modes.push_back(FireMode::Pump);
            else {
                error = "unknown fire mode '" + mode + "'";
                return false;
            }
        }
        if (d.modes.empty() ||
            (d.modes.size() == 1 && d.modes[0] == game::FireMode::Safe)) {
            error = "modes must list at least one firing mode";
            return false;
        }
    }
    bool hitscan = d.hitscan;
    if (kv.Has("hitscan") && !ParseBool(kv.Get("hitscan"), hitscan)) {
        error = "hitscan must be 0 or 1";
        return false;
    }
    d.hitscan = hitscan;
    // Sandbox stat ranges: generous for fun mods, closed to
    // crash/cheat values (inf, negative mags, 1e9 damage).
    if (!IntField(kv, "burstcount", 1, 10, d.burstCount, error) ||
        !FloatField(kv, "rpm", 1, 2000, d.rpm, error) ||
        !FloatField(kv, "damage", 0, 500, d.damage, error) ||
        !FloatField(kv, "headshotscale", 0.1f, 5, d.headshotScale,
                    error) ||
        !FloatField(kv, "limbscale", 0.1f, 2, d.limbScale, error) ||
        !IntField(kv, "pellets", 1, 32, d.pellets, error) ||
        !FloatField(kv, "rangefull", 0, 2000, d.rangeFull, error) ||
        !FloatField(kv, "rangemin", 0, 4000, d.rangeMin, error) ||
        !FloatField(kv, "damageminscale", 0, 1, d.damageMinScale,
                    error) ||
        !FloatField(kv, "muzzlevelocity", 10, 3000, d.muzzleVelocity,
                    error) ||
        !FloatField(kv, "dragk", 0, 0.01f, d.dragK, error) ||
        !FloatField(kv, "adszoom", 1, 16, d.adsZoom, error) ||
        !FloatField(kv, "penetration", 0, 5, d.penetration, error) ||
        !IntField(kv, "magsize", 1, 200, d.magSize, error) ||
        !FloatField(kv, "reloadtime", 0.1f, 15, d.reloadTime, error) ||
        !FloatField(kv, "tacticalreloadtime", 0.1f, 15,
                    d.tacticalReloadTime, error) ||
        !FloatField(kv, "adstime", 0.01f, 3, d.adsTime, error) ||
        !FloatField(kv, "drawtime", 0.01f, 3, d.drawTime, error) ||
        !FloatField(kv, "holstertime", 0.01f, 3, d.holsterTime, error) ||
        !FloatField(kv, "hipspreaddeg", 0, 30, d.hipSpreadDeg, error) ||
        !FloatField(kv, "adsspreaddeg", 0, 30, d.adsSpreadDeg, error) ||
        !FloatField(kv, "spreadpershotdeg", 0, 5, d.spreadPerShotDeg,
                    error) ||
        !FloatField(kv, "spreadrecoverpersec", 0, 50,
                    d.spreadRecoverPerSec, error) ||
        !FloatField(kv, "recoilpitch", 0, 10, d.recoilPitch, error) ||
        !FloatField(kv, "recoilyaw", 0, 10, d.recoilYaw, error) ||
        !FloatField(kv, "recoilrecoverpersec", 0, 50,
                    d.recoilRecoverPerSec, error) ||
        !FloatField(kv, "recoilfirstshotscale", 0, 5,
                    d.recoilFirstShotScale, error) ||
        !FloatField(kv, "movespeedscale", 0.1f, 1.5f, d.moveSpeedScale,
                    error) ||
        !FloatField(kv, "adsmovespeedscale", 0.05f, 1.5f,
                    d.adsMoveSpeedScale, error))
        return false;
    if (d.rangeMin < d.rangeFull) {
        error = "rangeMin must be >= rangeFull";
        return false;
    }
    auto identField = [&](const char* key, std::string& target) {
        if (!kv.Has(key)) return true;
        target = kv.Get(key);
        if (!target.empty() && !IsIdentifier(target)) {
            error = std::string(key) +
                    " must be a bare asset name, not a path";
            return false;
        }
        return true;
    };
    return identField("firesound", d.fireSound) &&
           identField("suppressedsound", d.suppressedSound) &&
           identField("reloadsound", d.reloadSound) &&
           identField("drysound", d.drySound) &&
           identField("viewmodel", d.viewModel) &&
           identField("worldmodel", d.worldModel);
}

bool ParseColor(const std::string& text, std::uint32_t& out) {
    std::string t = Trim(text);
    if (!t.empty() && t[0] == '#') t = t.substr(1);
    if (t.size() > 2 && (t.compare(0, 2, "0x") == 0 ||
                         t.compare(0, 2, "0X") == 0))
        t = t.substr(2);
    if (t.size() != 6) return false;
    std::uint32_t v = 0;
    for (char c : t) {
        v <<= 4;
        if (c >= '0' && c <= '9') v |= std::uint32_t(c - '0');
        else if (c >= 'a' && c <= 'f') v |= std::uint32_t(c - 'a' + 10);
        else if (c >= 'A' && c <= 'F') v |= std::uint32_t(c - 'A' + 10);
        else return false;
    }
    out = v;
    return true;
}

bool ParseCosmeticDef(const KeyValues& kv, const std::string& modId,
                      ModCosmeticDef& out, std::string& error) {
    out.sourceMod = modId;
    std::string name;
    if (!ParseDefHeader(kv, modId, out.ownId, out.id, name, error))
        return false;
    ItemDef& item = out.item;
    item.id = out.id;
    item.name = name;
    item.description = kv.Get("description");
    item.kind = engine::lobby::ItemKind::Cosmetic;
    std::string slot = Lower(kv.Get("slot"));
    if (slot == "head") item.slot = Slot::Head;
    else if (slot == "face") item.slot = Slot::Face;
    else if (slot == "torso") item.slot = Slot::Torso;
    else if (slot == "legs") item.slot = Slot::Legs;
    else if (slot == "feet") item.slot = Slot::Feet;
    else if (slot == "hands") item.slot = Slot::Hands;
    else if (slot == "backpack") item.slot = Slot::Backpack;
    else if (slot == "weapon_skin") item.slot = Slot::WeaponSkin;
    else if (slot == "vehicle_skin") item.slot = Slot::VehicleSkin;
    else if (slot == "emote") item.slot = Slot::Emote;
    else if (slot == "spray") item.slot = Slot::Spray;
    else if (slot == "banner") item.slot = Slot::Banner;
    else if (slot == "title") item.slot = Slot::Title;
    else {
        error = "slot must be head/face/torso/legs/feet/hands/"
                "backpack/weapon_skin/vehicle_skin/emote/spray/"
                "banner/title";
        return false;
    }
    std::string rarity = Lower(kv.Get("rarity", "common"));
    if (rarity == "common") item.rarity = Rarity::Common;
    else if (rarity == "uncommon") item.rarity = Rarity::Uncommon;
    else if (rarity == "rare") item.rarity = Rarity::Rare;
    else if (rarity == "epic") item.rarity = Rarity::Epic;
    else if (rarity == "legendary") item.rarity = Rarity::Legendary;
    else if (rarity == "mythic") item.rarity = Rarity::Mythic;
    else {
        error = "rarity must be common/uncommon/rare/epic/legendary/"
                "mythic";
        return false;
    }
    item.model = kv.Get("model", out.ownId);
    item.icon = kv.Get("icon");
    if (!IsIdentifier(item.model) ||
        (!item.icon.empty() && !IsIdentifier(item.icon))) {
        error = "model/icon must be bare asset names, not paths";
        return false;
    }
    if (kv.Has("color") && !ParseColor(kv.Get("color"), item.color)) {
        error = "color must be RRGGBB hex";
        return false;
    }
    if (kv.Has("accentcolor") &&
        !ParseColor(kv.Get("accentcolor"), item.accentColor)) {
        error = "accentColor must be RRGGBB hex";
        return false;
    }
    if (!IntField(kv, "style", 0, 8, item.style, error)) return false;
    std::string emote = Lower(kv.Get("emote"));
    if (item.slot == Slot::Emote) {
        engine::lobby::EmoteKind kind =
            engine::lobby::emoteFromName(emote);
        if (kind == engine::lobby::EmoteKind::None) {
            error = "emote slot needs emote=wave, dance or sit";
            return false;
        }
        item.emote = int(kind);
    } else if (!emote.empty() && emote != "none") {
        error = "emote= is only for slot=emote";
        return false;
    }
    // Sandbox: mod cosmetics are free and granted on enable. A mod
    // must never be able to charge BP/G-coin or mint currency.
    long long price = 0;
    if (kv.Has("price") &&
        (!ParseIntStrict(kv.Get("price"), price) || price != 0)) {
        error = "mod cosmetics are free: price must be 0";
        return false;
    }
    std::string currency = Lower(kv.Get("currency", "bp"));
    if (currency != "bp") {
        error = "mod cosmetics cannot use premium currency";
        return false;
    }
    item.price = 0;
    item.currency = "bp";
    item.stackMax = 1;
    item.sellValue = 0;
    item.tradable = false;
    return true;
}

const std::set<std::string>& KnownKeys(const std::string& kind) {
    static const std::set<std::string> kManifest = {
        "id", "name", "version", "author", "description", "api",
        "priority", "depends", "conflicts"};
    static const std::set<std::string> kMap = {
        "id", "replaces", "name", "description", "image", "biome",
        "seed", "sizemeters", "towns", "recommendedplayers",
        "authored", "mapfile"};
    static const std::set<std::string> kWeapon = {
        "id", "replaces", "name", "description", "class", "ammo",
        "modes", "burstcount", "rpm", "damage", "headshotscale",
        "limbscale", "pellets", "rangefull", "rangemin",
        "damageminscale", "muzzlevelocity", "dragk", "hitscan",
        "adszoom", "penetration", "magsize", "reloadtime",
        "tacticalreloadtime", "adstime", "drawtime", "holstertime",
        "hipspreaddeg", "adsspreaddeg", "spreadpershotdeg",
        "spreadrecoverpersec", "recoilpitch", "recoilyaw",
        "recoilrecoverpersec", "recoilfirstshotscale",
        "movespeedscale", "adsmovespeedscale", "firesound",
        "suppressedsound", "reloadsound", "drysound", "viewmodel",
        "worldmodel"};
    static const std::set<std::string> kCosmetic = {
        "id", "replaces", "name", "description", "slot", "rarity",
        "model", "icon", "color", "accentcolor", "style", "emote",
        "price", "currency"};
    if (kind == "map") return kMap;
    if (kind == "weapon") return kWeapon;
    if (kind == "cosmetic") return kCosmetic;
    return kManifest;
}

bool ParseManifest(const KeyValues& kv, ModManifest& out,
                   std::string& error, ModStatus& blocked) {
    blocked = ModStatus::Invalid;
    out.id = Lower(kv.Get("id"));
    if (!IsValidModId(out.id)) {
        error = "manifest id '" + kv.Get("id") +
                "' must be 2-64 chars of [a-z0-9_-]";
        return false;
    }
    out.name = kv.Get("name", out.id);
    if (!CheckLength(out.name, 64, "name", error) ||
        !CheckLength(kv.Get("author"), 64, "author", error) ||
        !CheckLength(kv.Get("description"), 256, "description", error))
        return false;
    out.author = kv.Get("author");
    out.description = kv.Get("description");
    if (kv.Has("version") &&
        !Version::Parse(kv.Get("version"), out.version)) {
        error = "version '" + kv.Get("version") +
                "' must look like 1.2.3";
        return false;
    }
    long long api = 0;
    if (!kv.Has("api") || !ParseIntStrict(kv.Get("api"), api)) {
        error = "manifest needs api=" + std::to_string(kModApiVersion);
        return false;
    }
    out.api = int(api);
    if (api > kModApiVersion) {
        blocked = ModStatus::IncompatibleApi;
        error = "mod needs mod api " + std::to_string(api) +
                ", this engine supports " +
                std::to_string(kModApiVersion);
        return false;
    }
    if (api < 1) {
        error = "api must be " + std::to_string(kModApiVersion);
        return false;
    }
    if (!IntField(kv, "priority", -1000, 1000, out.priority, error))
        return false;
    for (const std::string& depText : Split(kv.Get("depends"), ',')) {
        Dependency dep;
        size_t opPos = depText.find_first_of("<>=");
        std::string idPart = Lower(Trim(depText.substr(0, opPos)));
        if (!IsValidModId(idPart)) {
            error = "bad dependency '" + depText + "'";
            return false;
        }
        dep.id = idPart;
        if (opPos != std::string::npos) {
            size_t opLen = 1;
            if (opPos + 1 < depText.size() && depText[opPos + 1] == '=')
                opLen = 2;
            dep.op = depText.substr(opPos, opLen);
            if (!Version::Parse(Trim(depText.substr(opPos + opLen)),
                                dep.version)) {
                error = "bad dependency version in '" + depText + "'";
                return false;
            }
        }
        if (dep.id == out.id) {
            error = "mod cannot depend on itself";
            return false;
        }
        bool dup = false;
        for (const Dependency& d : out.depends)
            if (d.id == dep.id) dup = true;
        if (!dup) out.depends.push_back(dep);
    }
    for (const std::string& conflict : Split(kv.Get("conflicts"), ',')) {
        std::string id = Lower(conflict);
        if (!IsValidModId(id) || id == out.id) {
            error = "bad conflicts entry '" + conflict + "'";
            return false;
        }
        if (std::find(out.conflicts.begin(), out.conflicts.end(), id) ==
            out.conflicts.end())
            out.conflicts.push_back(id);
    }
    return true;
}

} // namespace

// ---- manager: state file ---------------------------------------------------

void ModManager::LoadState() {
    disabledIds_.clear();
    orderIds_.clear();
    std::string text, error;
    if (!ReadTextCapped(fs::path(modsDir_) / kStateFileName,
                        kMaxManifestBytes, text, error))
        return; // first run: everything enabled, priority order
    for (const std::string& line : Split(text, '\n')) {
        std::string t = Trim(line);
        if (t.empty() || t[0] == '#') continue;
        size_t eq = t.find('=');
        if (eq == std::string::npos) continue;
        std::string key = Lower(Trim(t.substr(0, eq)));
        std::string value = Lower(Trim(t.substr(eq + 1)));
        if (!IsValidModId(value)) continue;
        if (key == "disabled") disabledIds_.push_back(value);
        else if (key == "order") orderIds_.push_back(value);
    }
}
void ModManager::SaveState() const {
    if (modsDir_.empty()) return;
    std::error_code ec;
    fs::create_directories(modsDir_, ec);
    std::ofstream out = OpenOut(fs::path(modsDir_) / kStateFileName);
    if (!out) return;
    out << "# NewEngine mod state - managed by the lobby Mods screen.\n"
           "# order= lines are the candidate load order (later wins\n"
           "# content conflicts); disabled= mods stay installed but off.\n";
    for (const ModInfo& mod : mods_)
        out << "order=" << mod.manifest.id << "\n";
    for (const std::string& id : disabledIds_)
        out << "disabled=" << id << "\n";
}

// ---- manager: scan -----------------------------------------------------------

void ModManager::Scan(const std::string& modsDir) {
    modsDir_ = modsDir.empty() ? std::string(kDefaultModsDir) : modsDir;
    mods_.clear();
    defs_.clear();
    content_ = ModContent{};
    diagnostics_.clear();
    std::error_code ec;
    fs::create_directories(modsDir_, ec);
    if (!fs::is_directory(modsDir_, ec)) {
        diagnostics_.push_back(
            {Severity::Error, "", modsDir_,
             "mods folder is missing or unreadable"});
        return;
    }
    LoadState();
    fs::path modsCanon = fs::canonical(modsDir_, ec);

    std::vector<fs::path> folders;
    for (const auto& entry : fs::directory_iterator(modsDir_, ec)) {
        std::string name = entry.path().filename().string();
        if (name.empty() || name[0] == '.') continue;
        std::error_code ec2;
        if (entry.is_directory(ec2)) folders.push_back(entry.path());
    }
    std::sort(folders.begin(), folders.end());
    if (folders.size() > kMaxMods) {
        diagnostics_.push_back(
            {Severity::Warning, "", modsDir_,
             "more than " + std::to_string(kMaxMods) +
                 " mod folders; extras ignored"});
        folders.resize(kMaxMods);
    }

    static const std::set<std::string> kKnownExt = {
        ".txt", ".mapdef", ".weapondef", ".cosmeticdef", ".map",
        ".png", ".jpg", ".jpeg", ".tga", ".dds", ".iwi", ".wav",
        ".ogg", ".mp3", ".obj", ".mtl", ".nepack", ".md"};
    for (const fs::path& folderPath : folders) {
        ModInfo info;
        info.folder = folderPath.filename().string();
        info.rootPath = folderPath.generic_string();
        info.manifest.id = Lower(info.folder);
        info.manifest.name = info.folder;
        ParsedDefs defs;
        auto diag = [&](Severity sev, const std::string& path,
                        const std::string& msg) {
            info.diagnostics.push_back(
                {sev, info.manifest.id, path, msg});
        };
        // A symlinked mod folder must stay inside mods/.
        fs::path folderCanon = fs::canonical(folderPath, ec);
        if (ec || (!modsCanon.empty() &&
                   !IsWithin(modsCanon, folderCanon))) {
            diag(Severity::Error, info.rootPath,
                 "mod folder resolves outside the mods folder");
            mods_.push_back(std::move(info));
            defs_.push_back(std::move(defs));
            continue;
        }
        // Sandbox walk: file count/size caps, no code or scripts,
        // no symlink escapes. Unknown data files only warn.
        std::uintmax_t totalBytes = 0;
        size_t fileCount = 0;
        bool sandboxOk = true;
        std::vector<fs::path> defFiles; // maps/weapons/cosmetics defs
        for (const auto& entry :
             fs::recursive_directory_iterator(folderPath, ec)) {
            std::error_code ec2;
            if (entry.is_directory(ec2)) continue;
            if (!entry.is_regular_file(ec2)) {
                diag(Severity::Error, entry.path().generic_string(),
                     "not a regular file (device/fifo/socket)");
                sandboxOk = false;
                continue;
            }
            ++fileCount;
            std::uintmax_t size = entry.file_size(ec2);
            totalBytes += ec2 ? 0 : size;
            fs::path rel = fs::relative(entry.path(), folderPath, ec2);
            std::string relText = rel.generic_string();
            if (entry.is_symlink(ec2)) {
                fs::path target = fs::canonical(entry.path(), ec2);
                if (ec2 || !IsWithin(folderCanon, target)) {
                    diag(Severity::Error, relText,
                         "symlink escapes the mod folder");
                    sandboxOk = false;
                    continue;
                }
            }
            std::string fileName = entry.path().filename().string();
            if (IsExecutableFileName(fileName)) {
                diag(Severity::Error, relText,
                     "executable/script files are not allowed in "
                     "mods (data only)");
                sandboxOk = false;
                continue;
            }
            std::string ext =
                Lower(entry.path().extension().string());
            if (!kKnownExt.count(ext))
                diag(Severity::Warning, relText,
                     "unknown file type ignored");
            std::string parent = rel.parent_path().generic_string();
            if ((parent == "maps" && ext == ".mapdef") ||
                (parent == "weapons" && ext == ".weapondef") ||
                (parent == "cosmetics" && ext == ".cosmeticdef"))
                defFiles.push_back(entry.path());
        }
        if (fileCount > kMaxModFiles) {
            diag(Severity::Error, info.rootPath,
                 "too many files (" + std::to_string(fileCount) +
                     ", cap " + std::to_string(kMaxModFiles) + ")");
            sandboxOk = false;
        }
        if (totalBytes > kMaxModTotalBytes) {
            diag(Severity::Error, info.rootPath,
                 "mod is too large (" + std::to_string(totalBytes) +
                     " bytes, cap " +
                     std::to_string(kMaxModTotalBytes) + ")");
            sandboxOk = false;
        }
        // Manifest.
        std::string manifestText, readError;
        fs::path manifestPath = folderPath / kManifestFileName;
        if (!fs::is_regular_file(manifestPath, ec)) {
            diag(Severity::Error, kManifestFileName,
                 "missing mod.txt manifest");
            sandboxOk = false;
        } else if (!ReadTextCapped(manifestPath, kMaxManifestBytes,
                                   manifestText, readError)) {
            diag(Severity::Error, kManifestFileName, readError);
            sandboxOk = false;
        } else {
            KeyValues kv = ParseKeyValues(manifestText);
            for (const std::string& e : kv.errors)
                diag(Severity::Error, kManifestFileName, e);
            ModManifest manifest;
            std::string error;
            ModStatus blocked = ModStatus::Invalid;
            if (!kv.errors.empty() ||
                !ParseManifest(kv, manifest, error, blocked)) {
                if (!error.empty())
                    diag(Severity::Error, kManifestFileName, error);
                defs.blocked = blocked;
                if (IsValidModId(Lower(kv.Get("id"))))
                    info.manifest.id = Lower(kv.Get("id"));
                sandboxOk = false;
            } else {
                info.manifest = manifest;
                WarnUnknownKeys(kv, KnownKeys("manifest"),
                                info.diagnostics, info.manifest.id,
                                kManifestFileName);
                if (Lower(info.folder) != info.manifest.id)
                    diag(Severity::Warning, kManifestFileName,
                         "folder name differs from mod id '" +
                             info.manifest.id + "'");
            }
        }
        defs.loadable = sandboxOk;
        if (!sandboxOk && defs.blocked == ModStatus::Invalid &&
            info.HasErrors())
            defs.blocked = ModStatus::Invalid;
        // Content defs (only for loadable mods; a broken def is
        // skipped with an error, the rest of the mod still loads).
        if (defs.loadable) {
            std::sort(defFiles.begin(), defFiles.end());
            std::set<std::string> seenOwnIds;
            for (const fs::path& defPath : defFiles) {
                std::string parent =
                    defPath.parent_path().filename().string();
                std::string kind = parent == "maps" ? "map"
                                   : parent == "weapons" ? "weapon"
                                                         : "cosmetic";
                std::string rel =
                    fs::relative(defPath, folderPath, ec)
                        .generic_string();
                size_t existing = kind == "map" ? defs.maps.size()
                                  : kind == "weapon"
                                      ? defs.weapons.size()
                                      : defs.cosmetics.size();
                if (existing >= kMaxDefsPerKind) {
                    diag(Severity::Error, rel,
                         "too many " + kind + " defs (cap " +
                             std::to_string(kMaxDefsPerKind) + ")");
                    continue;
                }
                std::string text, error;
                if (!ReadTextCapped(defPath, kMaxDefBytes, text,
                                    error)) {
                    diag(Severity::Error, rel, error);
                    continue;
                }
                KeyValues kv = ParseKeyValues(text);
                if (!kv.errors.empty()) {
                    for (const std::string& e : kv.errors)
                        diag(Severity::Error, rel, e);
                    continue;
                }
                WarnUnknownKeys(kv, KnownKeys(kind), info.diagnostics,
                                info.manifest.id, rel);
                bool ok = false;
                std::string ownId;
                if (kind == "map") {
                    ModMapDef def;
                    ok = ParseMapDef(kv, info.manifest.id, folderPath,
                                     def, error);
                    ownId = def.ownId;
                    if (ok) defs.maps.push_back(std::move(def));
                } else if (kind == "weapon") {
                    ModWeaponDef def;
                    ok = ParseWeaponDef(kv, info.manifest.id, def,
                                        error);
                    ownId = def.ownId;
                    if (ok) defs.weapons.push_back(std::move(def));
                } else {
                    ModCosmeticDef def;
                    ok = ParseCosmeticDef(kv, info.manifest.id, def,
                                          error);
                    ownId = def.ownId;
                    if (ok) defs.cosmetics.push_back(std::move(def));
                }
                if (!ok) {
                    diag(Severity::Error, rel, error);
                    continue;
                }
                if (!seenOwnIds.insert(ownId).second) {
                    diag(Severity::Error, rel,
                         "duplicate content id '" + ownId +
                             "' in this mod; later def dropped");
                    if (kind == "map") defs.maps.pop_back();
                    else if (kind == "weapon") defs.weapons.pop_back();
                    else defs.cosmetics.pop_back();
                }
            }
        }
        info.mapCount = int(defs.maps.size());
        info.weaponCount = int(defs.weapons.size());
        info.cosmeticCount = int(defs.cosmetics.size());
        info.enabled =
            std::find(disabledIds_.begin(), disabledIds_.end(),
                      info.manifest.id) == disabledIds_.end();
        mods_.push_back(std::move(info));
        defs_.push_back(std::move(defs));
    }
    // Candidate load order: player's saved order first, then
    // priority (low loads first), then id for determinism.
    std::vector<size_t> order(mods_.size());
    for (size_t i = 0; i < order.size(); ++i) order[i] = i;
    auto orderRank = [&](const std::string& id) {
        auto it = std::find(orderIds_.begin(), orderIds_.end(), id);
        return it == orderIds_.end()
                   ? int(orderIds_.size()) + 1000
                   : int(it - orderIds_.begin());
    };
    std::stable_sort(order.begin(), order.end(),
                     [&](size_t a, size_t b) {
                         int ra = orderRank(mods_[a].manifest.id);
                         int rb = orderRank(mods_[b].manifest.id);
                         if (ra != rb) return ra < rb;
                         if (mods_[a].manifest.priority !=
                             mods_[b].manifest.priority)
                             return mods_[a].manifest.priority <
                                    mods_[b].manifest.priority;
                         return mods_[a].manifest.id <
                                mods_[b].manifest.id;
                     });
    std::vector<ModInfo> sortedMods;
    std::vector<ParsedDefs> sortedDefs;
    for (size_t i : order) {
        sortedMods.push_back(std::move(mods_[i]));
        sortedDefs.push_back(std::move(defs_[i]));
    }
    mods_ = std::move(sortedMods);
    defs_ = std::move(sortedDefs);
    Resolve();
}

// ---- manager: resolve --------------------------------------------------------
//
// Statuses are recomputed from scratch on every toggle/reorder.
// Diagnostics added here (dependency/conflict reasons) are tagged
// with a "[resolve] " prefix and stripped before recomputing, so
// repeated resolves never accumulate duplicates.
void ModManager::Resolve() {
    content_ = ModContent{};
    for (ModInfo& mod : mods_) {
        mod.loadIndex = -1;
        mod.diagnostics.erase(
            std::remove_if(mod.diagnostics.begin(),
                           mod.diagnostics.end(),
                           [](const Diagnostic& d) {
                               return d.message.rfind("[resolve] ", 0) ==
                                      0;
                           }),
            mod.diagnostics.end());
    }
    auto resolveDiag = [&](size_t i, const std::string& msg) {
        mods_[i].diagnostics.push_back(
            {Severity::Error, mods_[i].manifest.id, "",
             "[resolve] " + msg});
    };
    std::unordered_map<std::string, size_t> byId;
    for (size_t i = 0; i < mods_.size(); ++i) {
        if (!defs_[i].loadable) {
            mods_[i].status = defs_[i].blocked;
            continue;
        }
        if (byId.count(mods_[i].manifest.id)) {
            mods_[i].status = ModStatus::DuplicateId;
            resolveDiag(i, "another mod folder already uses id '" +
                               mods_[i].manifest.id + "'");
            continue;
        }
        byId[mods_[i].manifest.id] = i;
        mods_[i].status = mods_[i].enabled ? ModStatus::Ready
                                           : ModStatus::Disabled;
    }
    auto candidate = [&](size_t i) {
        return defs_[i].loadable && mods_[i].enabled &&
               mods_[i].status != ModStatus::DuplicateId;
    };
    // Dependency cycles among candidates (DFS colouring).
    std::vector<int> colour(mods_.size(), 0); // 0 white 1 grey 2 black
    std::vector<size_t> stack;
    std::set<size_t> inCycle;
    std::function<void(size_t)> visit = [&](size_t i) {
        colour[i] = 1;
        stack.push_back(i);
        for (const Dependency& dep : mods_[i].manifest.depends) {
            auto it = byId.find(dep.id);
            if (it == byId.end() || !candidate(it->second)) continue;
            size_t j = it->second;
            if (colour[j] == 1) {
                bool onPath = false;
                for (size_t s : stack) {
                    if (s == j) onPath = true;
                    if (onPath) inCycle.insert(s);
                }
            } else if (colour[j] == 0) {
                visit(j);
            }
        }
        stack.pop_back();
        colour[i] = 2;
    };
    for (size_t i = 0; i < mods_.size(); ++i)
        if (candidate(i) && colour[i] == 0) visit(i);
    for (size_t i : inCycle) {
        mods_[i].status = ModStatus::DependencyCycle;
        resolveDiag(i, "dependency cycle involving '" +
                           mods_[i].manifest.id + "'");
    }
    // Accept in candidate order, dependencies first (post-order).
    // A mod is rejected when a dependency is missing/disabled/
    // invalid/version-mismatched/rejected, or when it conflicts
    // with an already accepted mod (earlier load order wins).
    // Rejection can cascade to dependents accepted earlier in the
    // walk, so iterate until stable (bounded by mod count).
    std::vector<size_t> accepted;
    for (size_t pass = 0; pass <= mods_.size(); ++pass) {
        accepted.clear();
        std::set<size_t> acceptedSet;
        std::set<size_t> rejected;
        for (size_t i = 0; i < mods_.size(); ++i)
            if (!candidate(i) ||
                mods_[i].status == ModStatus::DependencyCycle)
                rejected.insert(i);
        bool changed = false;
        std::function<bool(size_t)> accept = [&](size_t i) -> bool {
            if (acceptedSet.count(i)) return true;
            if (rejected.count(i)) return false;
            for (const Dependency& dep : mods_[i].manifest.depends) {
                auto it = byId.find(dep.id);
                if (it == byId.end() || !candidate(it->second) ||
                    !dep.SatisfiedBy(
                        mods_[it->second].manifest.version) ||
                    !accept(it->second)) {
                    if (mods_[i].status !=
                        ModStatus::MissingDependency) {
                        mods_[i].status =
                            ModStatus::MissingDependency;
                        resolveDiag(
                            i, "needs " + dep.ToString() +
                                   " (missing, disabled, invalid "
                                   "or wrong version)");
                        changed = true;
                    }
                    rejected.insert(i);
                    return false;
                }
            }
            for (size_t other : accepted) {
                const auto& mine = mods_[i].manifest.conflicts;
                const auto& theirs = mods_[other].manifest.conflicts;
                if (std::find(mine.begin(), mine.end(),
                              mods_[other].manifest.id) != mine.end() ||
                    std::find(theirs.begin(), theirs.end(),
                              mods_[i].manifest.id) != theirs.end()) {
                    if (mods_[i].status != ModStatus::Conflict) {
                        mods_[i].status = ModStatus::Conflict;
                        resolveDiag(i, "conflicts with '" +
                                           mods_[other].manifest.id +
                                           "', which loads earlier");
                        changed = true;
                    }
                    rejected.insert(i);
                    return false;
                }
            }
            if (mods_[i].status != ModStatus::Ready) {
                mods_[i].status = ModStatus::Ready;
                changed = true;
            }
            accepted.push_back(i);
            acceptedSet.insert(i);
            return true;
        };
        for (size_t i = 0; i < mods_.size(); ++i)
            if (candidate(i) &&
                mods_[i].status != ModStatus::DependencyCycle)
                accept(i);
        if (!changed) break;
    }
    for (size_t n = 0; n < accepted.size(); ++n)
        mods_[accepted[n]].loadIndex = int(n);
    // Merge content in load order; later defs override earlier
    // ones with the same effective id, in place.
    auto mergeNote = [&](const std::string& kind, const std::string& id,
                         const std::string& winner,
                         const std::string& loser) {
        content_.overrides.push_back(kind + " '" + id + "' from '" +
                                     winner + "' overrides '" + loser +
                                     "' (load order)");
    };
    for (size_t i : accepted) {
        for (const ModMapDef& def : defs_[i].maps) {
            auto it = std::find_if(content_.maps.begin(),
                                   content_.maps.end(),
                                   [&](const ModMapDef& m) {
                                       return m.id == def.id;
                                   });
            if (it == content_.maps.end()) content_.maps.push_back(def);
            else {
                mergeNote("map", def.id, def.sourceMod, it->sourceMod);
                *it = def;
            }
        }
        for (const ModWeaponDef& def : defs_[i].weapons) {
            auto it = std::find_if(content_.weapons.begin(),
                                   content_.weapons.end(),
                                   [&](const ModWeaponDef& w) {
                                       return w.id == def.id;
                                   });
            if (it == content_.weapons.end())
                content_.weapons.push_back(def);
            else {
                mergeNote("weapon", def.id, def.sourceMod,
                          it->sourceMod);
                *it = def;
            }
        }
        for (const ModCosmeticDef& def : defs_[i].cosmetics) {
            auto it = std::find_if(content_.cosmetics.begin(),
                                   content_.cosmetics.end(),
                                   [&](const ModCosmeticDef& c) {
                                       return c.id == def.id;
                                   });
            if (it == content_.cosmetics.end())
                content_.cosmetics.push_back(def);
            else {
                mergeNote("cosmetic", def.id, def.sourceMod,
                          it->sourceMod);
                *it = def;
            }
        }
    }
}

const ModInfo* ModManager::Find(const std::string& id) const {
    for (const ModInfo& mod : mods_)
        if (mod.manifest.id == id) return &mod;
    return nullptr;
}
std::vector<const ModInfo*> ModManager::loadOrder() const {
    std::vector<const ModInfo*> out;
    for (const ModInfo& mod : mods_)
        if (mod.loadIndex >= 0) out.push_back(&mod);
    std::sort(out.begin(), out.end(),
              [](const ModInfo* a, const ModInfo* b) {
                  return a->loadIndex < b->loadIndex;
              });
    return out;
}
int ModManager::loadedCount() const {
    int n = 0;
    for (const ModInfo& mod : mods_) n += mod.Loaded() ? 1 : 0;
    return n;
}
std::string ModManager::StatusLine() const {
    if (mods_.empty())
        return "No mods found in " + modsDir_ +
               "/ - drop a mod folder there and Refresh";
    int problems = 0;
    for (const ModInfo& mod : mods_)
        if (!mod.Loaded() && mod.status != ModStatus::Disabled)
            ++problems;
    std::string line = std::to_string(loadedCount()) + " of " +
                       std::to_string(mods_.size()) +
                       " mod(s) loaded - " +
                       std::to_string(content_.maps.size()) +
                       " map(s), " +
                       std::to_string(content_.weapons.size()) +
                       " weapon(s), " +
                       std::to_string(content_.cosmetics.size()) +
                       " cosmetic(s)";
    if (problems > 0)
        line += " - " + std::to_string(problems) + " problem(s)";
    return line;
}
bool ModManager::SetEnabled(const std::string& id, bool enabled) {
    for (ModInfo& mod : mods_) {
        if (mod.manifest.id != id) continue;
        if (mod.enabled == enabled) return false;
        mod.enabled = enabled;
        disabledIds_.erase(
            std::remove(disabledIds_.begin(), disabledIds_.end(), id),
            disabledIds_.end());
        if (!enabled) disabledIds_.push_back(id);
        SaveState();
        Resolve();
        return true;
    }
    return false;
}
bool ModManager::ToggleEnabled(const std::string& id) {
    const ModInfo* mod = Find(id);
    return mod && SetEnabled(id, !mod->enabled);
}
bool ModManager::MoveInLoadOrder(const std::string& id, int dir) {
    if (dir == 0) return false;
    for (size_t i = 0; i < mods_.size(); ++i) {
        if (mods_[i].manifest.id != id) continue;
        size_t j = dir < 0 ? (i == 0 ? i : i - 1)
                           : (i + 1 < mods_.size() ? i + 1 : i);
        if (j == i) return false;
        std::swap(mods_[i], mods_[j]);
        std::swap(defs_[i], defs_[j]);
        orderIds_.clear();
        for (const ModInfo& mod : mods_)
            orderIds_.push_back(mod.manifest.id);
        SaveState();
        Resolve();
        return true;
    }
    return false;
}

} // namespace ne::mods
