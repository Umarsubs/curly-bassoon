// profile.cpp - see profile.h for the file format and load policy.
#include "profile.h"

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <limits>
#include <map>
#include <optional>
#include <sstream>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "../core/engine.h" // Log

namespace ne::app {
namespace {

using engine::lobby::Inventory;
using engine::lobby::ItemInstance;
using engine::lobby::Slot;

constexpr int kProfileVersion = 1;
constexpr int kMaxLevel = 9999;

// ------------------------------------------------------------------ text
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

bool StartsWith(const std::string& s, const char* prefix) {
    return s.rfind(prefix, 0) == 0;
}

// Percent-encoding keeps the file one-token-per-value while letting
// names/titles carry spaces and punctuation. Unreserved characters
// [A-Za-z0-9._~-] pass through, so ids and model names stay readable.
std::string PercentEncode(const std::string& s) {
    static constexpr char kHex[] = "0123456789ABCDEF";
    std::string out;
    out.reserve(s.size());
    for (unsigned char c : s) {
        if (std::isalnum(c) || c == '.' || c == '_' || c == '-' || c == '~') {
            out += (char)c;
        } else {
            out += '%';
            out += kHex[c >> 4];
            out += kHex[c & 0xF];
        }
    }
    return out;
}

int HexValue(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

// A '%' not followed by two hex digits is kept literally, so a
// hand-typed "100%" still loads as written.
std::string PercentDecode(const std::string& s) {
    std::string out;
    out.reserve(s.size());
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '%' && i + 2 < s.size()) {
            int hi = HexValue(s[i + 1]), lo = HexValue(s[i + 2]);
            if (hi >= 0 && lo >= 0) {
                out += (char)(hi * 16 + lo);
                i += 2;
                continue;
            }
        }
        out += s[i];
    }
    return out;
}

// String value as written in the file: trimmed, optionally "quoted"
// (for hand edits like name="John Doe"), then percent-decoded.
std::string DecodeStringValue(const std::string& raw) {
    std::string s = Trim(raw);
    if (s.size() >= 2 && s.front() == '"' && s.back() == '"')
        s = s.substr(1, s.size() - 2);
    return PercentDecode(s);
}

// Strict integer: the whole (trimmed) string must be one number.
bool ParseInt64(const std::string& raw, std::int64_t& out) {
    std::string s = Trim(raw);
    if (s.empty()) return false;
    errno = 0;
    char* end = nullptr;
    long long v = std::strtoll(s.c_str(), &end, 10);
    if (errno == ERANGE || end == s.c_str() || *end != '\0') return false;
    out = (std::int64_t)v;
    return true;
}

// Unsigned variant for bitmasks / match ids, which can exceed int64.
bool ParseUInt64(const std::string& raw, std::uint64_t& out) {
    std::string s = Trim(raw);
    if (s.empty() || s[0] == '-') return false;
    errno = 0;
    char* end = nullptr;
    unsigned long long v = std::strtoull(s.c_str(), &end, 10);
    if (errno == ERANGE || end == s.c_str() || *end != '\0') return false;
    out = (std::uint64_t)v;
    return true;
}

bool ParseBool(const std::string& raw, bool& out) {
    std::string s = Lower(Trim(raw));
    if (s == "1" || s == "true" || s == "yes" || s == "on") {
        out = true;
        return true;
    }
    if (s == "0" || s == "false" || s == "no" || s == "off") {
        out = false;
        return true;
    }
    return false;
}

int ClampToInt(std::int64_t v, int lo, int hi) {
    return (int)std::clamp<std::int64_t>(v, lo, hi);
}

// Slot lookup by slotName() text ("Head", "Primary", "Weapon Skin"),
// case-insensitive, plus the enum-style aliases a hand editor might
// guess ("PrimaryWeapon", "WeaponSkin", ...).
bool SlotFromName(const std::string& raw, Slot& out) {
    static constexpr Slot kSlots[] = {
        Slot::Head, Slot::Face, Slot::Torso, Slot::Legs, Slot::Feet,
        Slot::Hands, Slot::Backpack, Slot::PrimaryWeapon,
        Slot::SecondaryWeapon, Slot::Melee, Slot::Throwable,
        Slot::WeaponSkin, Slot::VehicleSkin, Slot::Emote, Slot::Spray,
        Slot::Banner, Slot::Title,
    };
    std::string name = Lower(Trim(raw));
    for (Slot slot : kSlots) {
        if (name == Lower(engine::lobby::slotName(slot))) {
            out = slot;
            return true;
        }
    }
    if (name == "primaryweapon") out = Slot::PrimaryWeapon;
    else if (name == "secondaryweapon") out = Slot::SecondaryWeapon;
    else if (name == "weaponskin") out = Slot::WeaponSkin;
    else if (name == "vehicleskin") out = Slot::VehicleSkin;
    else return false;
    return true;
}

// ------------------------------------------------------------------ save
bool WriteFile(const std::string& path, const std::string& text) {
    std::ofstream out(path, std::ios::trunc | std::ios::binary);
    if (!out) return false;
    out << text;
    out.flush();
    out.close();
    return (bool)out;
}

// Write path + ".tmp", then rename over path so a crash mid-save cannot
// truncate the previous profile. Falls back to a direct write when the
// rename (or the tmp file itself) is not possible.
bool WriteAtomically(const std::string& path, const std::string& text) {
    std::string tmp = path + ".tmp";
    std::error_code ec;
    if (WriteFile(tmp, text)) {
        std::filesystem::rename(tmp, path, ec);
        if (ec) { // some platforms refuse to rename over an existing file
            std::error_code ignored;
            std::filesystem::remove(path, ignored);
            ec.clear();
            std::filesystem::rename(tmp, path, ec);
        }
        if (!ec) return true;
        Log(LogLevel::Warning,
            "profile: rename %s -> %s failed (%s), writing directly",
            tmp.c_str(), path.c_str(), ec.message().c_str());
        std::error_code ignored;
        std::filesystem::remove(tmp, ignored);
    } else {
        Log(LogLevel::Warning, "profile: cannot write %s, writing %s directly",
            tmp.c_str(), path.c_str());
    }
    return WriteFile(path, text);
}

// ------------------------------------------------------------------ load
struct ParsedProfile {
    std::optional<std::string> name, title, body, head, idle;
    std::optional<std::int64_t> level, xp, xpForNextLevel;
    std::map<std::string, int> currencies;
    std::vector<ItemInstance> items;
    std::map<Slot, std::string> equip; // slot -> defId
    std::vector<engine::lobby::CharacterPreset> presets;
    int activePreset = -1;
    // Present iff any progression key was seen; absent fields keep
    // ProgressionState defaults (sanitized on apply).
    std::optional<engine::lobby::ProgressionState> progression;
    // Present iff any campaign key was seen (story progress).
    std::optional<ne::game::CampaignProgress> campaign;
    bool sawVersion = false;
    int recognized = 0; // lines that carried usable profile data
    int malformed = 0;  // lines/tokens skipped as unreadable
    int unknownKeys = 0;
};

// One item= line: space-separated key:value tokens, any order.
//   item=uid:12 def:head_cap count:1 favorite:1 new:0 acquired:1700000000
// Returns false (item unusable) only when there is no def or the count
// is invalid; other bad tokens are counted malformed and defaulted.
bool ParseItemLine(const std::string& value, ItemInstance& item,
                   int& malformed) {
    item = ItemInstance{};
    bool haveDef = false;
    std::istringstream tokens(value);
    std::string token;
    while (tokens >> token) {
        size_t split = token.find_first_of(":=");
        if (split == std::string::npos || split == 0) {
            ++malformed;
            continue;
        }
        std::string key = Lower(token.substr(0, split));
        std::string val = token.substr(split + 1);
        std::int64_t number = 0;
        bool flag = false;
        if (key == "def") {
            item.defId = PercentDecode(val);
            haveDef = !item.defId.empty();
        } else if (key == "uid") {
            // uid 0 / unreadable is fine: a fresh uid is assigned on load.
            if (ParseInt64(val, number) && number > 0)
                item.uid = (std::uint64_t)number;
            else if (Trim(val) != "0")
                ++malformed;
        } else if (key == "count") {
            if (!ParseInt64(val, number) || number < 1) {
                ++malformed;
                return false;
            }
            item.count = ClampToInt(number, 1,
                                    std::numeric_limits<int>::max());
        } else if (key == "favorite" || key == "fav") {
            if (ParseBool(val, flag)) item.favorite = flag;
            else ++malformed;
        } else if (key == "new" || key == "isnew") {
            if (ParseBool(val, flag)) item.isNew = flag;
            else ++malformed;
        } else if (key == "acquired" || key == "acquiredat") {
            if (ParseInt64(val, number)) item.acquiredAt = number;
            else ++malformed;
        } else {
            ++malformed; // unknown token: skip it, keep the item
        }
    }
    if (!haveDef) ++malformed;
    return haveDef;
}

ParsedProfile ParseProfile(std::ifstream& in, const std::string& path) {
    ParsedProfile parsed;
    std::string line;
    bool firstLine = true;
    while (std::getline(in, line)) {
        if (firstLine) { // tolerate a UTF-8 BOM from a text editor
            firstLine = false;
            if (line.rfind("\xEF\xBB\xBF", 0) == 0) line.erase(0, 3);
        }
        std::string s = Trim(line);
        if (s.empty() || s[0] == '#' || StartsWith(s, "//")) continue;

        size_t eq = s.find('=');
        if (eq == std::string::npos) {
            ++parsed.malformed;
            continue;
        }
        std::string key = Trim(s.substr(0, eq));
        std::string value = Trim(s.substr(eq + 1));
        std::int64_t number = 0;

        if (key == "version") {
            parsed.sawVersion = true;
            if (!ParseInt64(value, number) || number < 1) {
                ++parsed.malformed;
            } else if (number > kProfileVersion) {
                Log(LogLevel::Warning,
                    "profile: %s is version %lld, this build reads %d; "
                    "loading known keys only",
                    path.c_str(), (long long)number, kProfileVersion);
            }
        } else if (key == "name" || key == "body" || key == "head" ||
                   key == "idle") {
            std::string decoded = DecodeStringValue(value);
            if (decoded.empty()) {
                ++parsed.malformed; // never blank out identity/showcase
                continue;
            }
            if (key == "name") parsed.name = decoded;
            else if (key == "body") parsed.body = decoded;
            else if (key == "head") parsed.head = decoded;
            else parsed.idle = decoded;
            ++parsed.recognized;
        } else if (key == "title") {
            parsed.title = DecodeStringValue(value); // may legitimately clear
            ++parsed.recognized;
        } else if (key == "level" || key == "xp" ||
                   key == "xpForNextLevel") {
            if (!ParseInt64(value, number)) {
                ++parsed.malformed;
                continue;
            }
            if (key == "level") parsed.level = number;
            else if (key == "xp") parsed.xp = number;
            else parsed.xpForNextLevel = number;
            ++parsed.recognized;
        } else if (StartsWith(key, "currency.")) {
            std::string id = PercentDecode(Trim(key.substr(9)));
            if (id.empty() || !ParseInt64(value, number)) {
                ++parsed.malformed;
                continue;
            }
            parsed.currencies[id] =
                ClampToInt(number, 0, std::numeric_limits<int>::max());
            ++parsed.recognized;
        } else if (key == "item") {
            ItemInstance item;
            if (ParseItemLine(value, item, parsed.malformed)) {
                parsed.items.push_back(std::move(item));
                ++parsed.recognized;
            }
        } else if (StartsWith(key, "equip.")) {
            Slot slot = Slot::None;
            std::string defId = DecodeStringValue(value);
            if (!SlotFromName(key.substr(6), slot) || defId.empty()) {
                ++parsed.malformed;
                Log(LogLevel::Warning, "profile: skipping '%s' in %s",
                    s.c_str(), path.c_str());
                continue;
            }
            parsed.equip[slot] = defId;
            ++parsed.recognized;
        } else if (key == "activePreset") {
            if (!ParseInt64(value, number)) ++parsed.malformed;
            else {
                parsed.activePreset = (int)number;
                ++parsed.recognized;
            }
        } else if (key == "preset") {
            // preset=idx:0 name:Preset%201 Head:head_x Torso:torso_y
            engine::lobby::CharacterPreset preset;
            int idx = -1;
            std::istringstream tokens(value);
            std::string token;
            while (tokens >> token) {
                size_t split = token.find_first_of(":=");
                if (split == std::string::npos || split == 0) {
                    ++parsed.malformed;
                    continue;
                }
                std::string k = token.substr(0, split);
                std::string v = PercentDecode(token.substr(split + 1));
                if (Lower(k) == "idx") {
                    std::int64_t n = 0;
                    if (ParseInt64(v, n)) idx = (int)n;
                    else ++parsed.malformed;
                } else if (Lower(k) == "name") {
                    preset.name = v;
                } else {
                    Slot slot = Slot::None;
                    if (SlotFromName(k, slot) && !v.empty())
                        preset.items[slot] = v;
                    else
                        ++parsed.malformed;
                }
            }
            if (idx < 0 || idx >= engine::lobby::kPresetSlots ||
                preset.items.empty()) {
                ++parsed.malformed;
            } else {
                if ((int)parsed.presets.size() <= idx)
                    parsed.presets.resize((size_t)idx + 1);
                parsed.presets[(size_t)idx] = std::move(preset);
                ++parsed.recognized;
            }
        } else if (StartsWith(key, "season.") || StartsWith(key, "ranked.") ||
                   StartsWith(key, "pass.") ||
                   StartsWith(key, "missions.") ||
                   key == "progression.lastMatchId") {
            if (!parsed.progression)
                parsed.progression = engine::lobby::ProgressionState{};
            auto& prog = *parsed.progression;
            bool flag = false;
            std::uint64_t mask = 0;
            auto intField = [&](int& field) {
                if (!ParseInt64(value, number)) { ++parsed.malformed; return; }
                field = ClampToInt(number, -100000000, 100000000);
                ++parsed.recognized;
            };
            if (key == "season.id") intField(prog.seasonId);
            else if (key == "season.prevId") intField(prog.prevSeasonId);
            else if (key == "season.prevPoints")
                intField(prog.prevSeasonPoints);
            else if (key == "ranked.points") intField(prog.ranked.points);
            else if (key == "ranked.best") intField(prog.ranked.bestPoints);
            else if (key == "ranked.seasonBest")
                intField(prog.ranked.seasonBestPoints);
            else if (key == "ranked.matches") intField(prog.ranked.matches);
            else if (key == "ranked.wins") intField(prog.ranked.wins);
            else if (key == "ranked.top10s") intField(prog.ranked.top10s);
            else if (key == "ranked.kills") intField(prog.ranked.kills);
            else if (key == "ranked.lastDelta")
                intField(prog.ranked.lastDelta);
            else if (key == "pass.xp") intField(prog.pass.xp);
            else if (key == "pass.premium") {
                if (ParseBool(value, flag)) {
                    prog.pass.premium = flag;
                    ++parsed.recognized;
                } else ++parsed.malformed;
            } else if (key == "pass.claimedFree" ||
                       key == "pass.claimedPremium") {
                if (ParseUInt64(value, mask)) {
                    if (key == "pass.claimedFree") prog.pass.claimedFree = mask;
                    else prog.pass.claimedPremium = mask;
                    ++parsed.recognized;
                } else ++parsed.malformed;
            } else if (key == "missions.dailyPeriod" ||
                       key == "missions.weeklyPeriod") {
                if (!ParseInt64(value, number)) ++parsed.malformed;
                else {
                    if (key == "missions.dailyPeriod")
                        prog.dailyPeriod = number;
                    else
                        prog.weeklyPeriod = number;
                    ++parsed.recognized;
                }
            } else if (key == "progression.lastMatchId") {
                if (ParseUInt64(value, mask)) {
                    prog.lastMatchId = mask;
                    ++parsed.recognized;
                } else ++parsed.malformed;
            } else {
                ++parsed.unknownKeys; // future progression key
            }
        } else if (key == "mission") {
            // mission=daily_kills progress:3 claimed:0
            std::istringstream tokens(value);
            std::string id;
            if (!(tokens >> id) || id.find(':') != std::string::npos) {
                ++parsed.malformed;
            } else {
                if (!parsed.progression)
                    parsed.progression = engine::lobby::ProgressionState{};
                engine::lobby::MissionState state;
                std::string token;
                while (tokens >> token) {
                    size_t split = token.find_first_of(":=");
                    if (split == std::string::npos || split == 0) {
                        ++parsed.malformed;
                        continue;
                    }
                    std::string k = Lower(token.substr(0, split));
                    std::string v = token.substr(split + 1);
                    std::int64_t n = 0;
                    bool flag = false;
                    if (k == "progress") {
                        if (ParseInt64(v, n))
                            state.progress = ClampToInt(n, 0, 1000000);
                        else ++parsed.malformed;
                    } else if (k == "claimed") {
                        if (ParseBool(v, flag)) state.claimed = flag;
                        else ++parsed.malformed;
                    } else {
                        ++parsed.malformed;
                    }
                }
                parsed.progression->missions[PercentDecode(id)] = state;
                ++parsed.recognized;
            }
        } else if (key == "campaign.difficulty") {
            if (!parsed.campaign)
                parsed.campaign = ne::game::CampaignProgress{};
            if (ParseInt64(value, number)) {
                parsed.campaign->selectedDifficulty =
                    ne::game::ClampDifficulty((int)number);
                ++parsed.recognized;
            } else ++parsed.malformed;
        } else if (key == "campaign") {
            // campaign=c1_first_drop best:1 time:312 score:5200
            //          completions:2 claimed:3
            std::istringstream tokens(value);
            std::string id;
            if (!(tokens >> id) || id.find(':') != std::string::npos) {
                ++parsed.malformed;
            } else {
                if (!parsed.campaign)
                    parsed.campaign = ne::game::CampaignProgress{};
                ne::game::MissionRecord record;
                std::string token;
                while (tokens >> token) {
                    size_t split = token.find_first_of(":=");
                    if (split == std::string::npos || split == 0) {
                        ++parsed.malformed;
                        continue;
                    }
                    std::string k = Lower(token.substr(0, split));
                    std::string v = token.substr(split + 1);
                    std::int64_t n = 0;
                    if (!ParseInt64(v, n)) { ++parsed.malformed; continue; }
                    if (k == "best")
                        record.bestDifficulty = ClampToInt(
                            n, -1, ne::game::kDifficultyCount - 1);
                    else if (k == "time")
                        record.bestTimeSec = (float)ClampToInt(n, 0, 86400);
                    else if (k == "score")
                        record.bestScore = ClampToInt(n, 0, 100000000);
                    else if (k == "completions")
                        record.completions = ClampToInt(n, 0, 1000000);
                    else if (k == "claimed")
                        record.rewardClaimedMask =
                            (std::uint32_t)ClampToInt(n, 0, 15);
                    else
                        ++parsed.malformed;
                }
                parsed.campaign->records[PercentDecode(id)] = record;
                ++parsed.recognized;
            }
        } else {
            ++parsed.unknownKeys; // forward compatibility, not an error
        }
    }
    return parsed;
}

} // namespace

bool SaveProfile(const std::string& path, const engine::lobby::Lobby& lobby) {
    if (path.empty()) {
        Log(LogLevel::Error, "profile: save path is empty");
        return false;
    }
    const auto& profile = lobby.profile();
    const Inventory& inventory = lobby.inventory();

    std::string text;
    text += "# NewEngine profile - edit freely; unknown lines are ignored "
            "on load.\n";
    text += "version=" + std::to_string(kProfileVersion) + "\n\n";

    text += "# character (strings are percent-encoded, %20 = space)\n";
    text += "name=" + PercentEncode(profile.name) + "\n";
    text += "level=" + std::to_string(std::max(1, profile.level)) + "\n";
    text += "xp=" + std::to_string(std::max(0, profile.xp)) + "\n";
    text += "xpForNextLevel=" +
            std::to_string(std::max(1, profile.xpForNextLevel)) + "\n";
    text += "title=" + PercentEncode(profile.title) + "\n";
    text += "body=" + PercentEncode(profile.bodyModel) + "\n";
    text += "head=" + PercentEncode(profile.headModel) + "\n";
    text += "idle=" + PercentEncode(profile.idleAnim) + "\n\n";

    text += "# currencies\n";
    for (const auto& [id, amount] : inventory.currencies())
        text += "currency." + PercentEncode(id) + "=" +
                std::to_string(std::max(0, amount)) + "\n";

    text += "\n# items (acquired = unix seconds)\n";
    for (const ItemInstance& item : inventory.all()) {
        text += "item=uid:" + std::to_string(item.uid) +
                " def:" + PercentEncode(item.defId) +
                " count:" + std::to_string(item.count) +
                " favorite:" + (item.favorite ? "1" : "0") +
                " new:" + (item.isNew ? "1" : "0") +
                " acquired:" + std::to_string((long long)item.acquiredAt) +
                "\n";
    }

    text += "\n# equipped (slot = item def id)\n";
    int equipped = 0;
    for (const auto& [slot, uid] : inventory.loadout().equipped) {
        const ItemInstance* item = inventory.find(uid);
        if (!item) continue; // loadout pointing at a removed item
        text += "equip.";
        text += engine::lobby::slotName(slot);
        text += "=" + PercentEncode(item->defId) + "\n";
        ++equipped;
    }

    text += "\n# character presets (slot = item def id)\n";
    if (lobby.activePreset() >= 0)
        text += "activePreset=" + std::to_string(lobby.activePreset()) + "\n";
    for (int i = 0; i < (int)lobby.presets().size(); ++i) {
        const auto& preset = lobby.presets()[(size_t)i];
        if (preset.empty()) continue;
        text += "preset=idx:" + std::to_string(i);
        if (!preset.name.empty())
            text += " name:" + PercentEncode(preset.name);
        for (const auto& [slot, defId] : preset.items) {
            std::string key = engine::lobby::slotName(slot);
            key.erase(std::remove(key.begin(), key.end(), ' '), key.end());
            text += " " + key + ":" + PercentEncode(defId);
        }
        text += "\n";
    }

    text += "\n# ranked / season / missions / season pass\n";
    {
        const auto& prog = lobby.progression();
        auto line = [&](const char* key, long long value) {
            text += key;
            text += "=" + std::to_string(value) + "\n";
        };
        line("season.id", prog.seasonId);
        line("season.prevId", prog.prevSeasonId);
        line("season.prevPoints", prog.prevSeasonPoints);
        line("ranked.points", prog.ranked.points);
        line("ranked.best", prog.ranked.bestPoints);
        line("ranked.seasonBest", prog.ranked.seasonBestPoints);
        line("ranked.matches", prog.ranked.matches);
        line("ranked.wins", prog.ranked.wins);
        line("ranked.top10s", prog.ranked.top10s);
        line("ranked.kills", prog.ranked.kills);
        line("ranked.lastDelta", prog.ranked.lastDelta);
        line("pass.xp", prog.pass.xp);
        line("pass.premium", prog.pass.premium ? 1 : 0);
        text += "pass.claimedFree=" +
                std::to_string(prog.pass.claimedFree) + "\n";
        text += "pass.claimedPremium=" +
                std::to_string(prog.pass.claimedPremium) + "\n";
        line("missions.dailyPeriod", (long long)prog.dailyPeriod);
        line("missions.weeklyPeriod", (long long)prog.weeklyPeriod);
        for (const auto& [id, state] : prog.missions) {
            if (state.progress <= 0 && !state.claimed) continue;
            text += "mission=" + PercentEncode(id) +
                    " progress:" + std::to_string(state.progress) +
                    " claimed:" + (state.claimed ? "1" : "0") + "\n";
        }
        text += "progression.lastMatchId=" +
                std::to_string(prog.lastMatchId) + "\n";
    }

    text += "\n# story campaign (best = difficulty 0..3, -1 never; "
            "claimed = reward bitmask)\n";
    {
        const auto& camp = lobby.campaign();
        text += "campaign.difficulty=" +
                std::to_string((int)camp.selectedDifficulty) + "\n";
        for (const auto& [id, record] : camp.records) {
            if (record.completions <= 0) continue;
            text += "campaign=" + PercentEncode(id) +
                    " best:" + std::to_string(record.bestDifficulty) +
                    " time:" + std::to_string((int)record.bestTimeSec) +
                    " score:" + std::to_string(record.bestScore) +
                    " completions:" + std::to_string(record.completions) +
                    " claimed:" +
                    std::to_string(record.rewardClaimedMask) + "\n";
        }
    }

    if (!WriteAtomically(path, text)) {
        Log(LogLevel::Error, "profile: cannot write %s", path.c_str());
        return false;
    }
    Log(LogLevel::Info,
        "profile: saved %s (%zu items, %zu currencies, %d equipped)",
        path.c_str(), inventory.all().size(), inventory.currencies().size(),
        equipped);
    return true;
}

bool LoadProfile(const std::string& path, engine::lobby::Lobby& lobby,
                 std::string* error) {
    auto fail = [&](const std::string& reason) {
        if (error) *error = reason;
        Log(LogLevel::Info, "profile: not loaded: %s", reason.c_str());
        return false;
    };
    if (path.empty()) return fail("profile path is empty");

    std::ifstream in(path, std::ios::binary);
    if (!in) return fail("cannot open profile file '" + path + "'");

    // Parse fully before touching the lobby, so a missing/corrupt file
    // can never half-apply.
    ParsedProfile parsed = ParseProfile(in, path);
    if (!parsed.sawVersion)
        Log(LogLevel::Warning, "profile: %s has no version line, "
                               "assuming version %d",
            path.c_str(), kProfileVersion);
    if (parsed.recognized == 0)
        return fail("no profile data in '" + path + "' (" +
                    std::to_string(parsed.malformed) + " malformed lines)");

    // ---- character -----------------------------------------------------
    auto& profile = lobby.profile();
    if (parsed.name) profile.name = *parsed.name;
    if (parsed.title) profile.title = *parsed.title;
    if (parsed.body) profile.bodyModel = *parsed.body;
    if (parsed.head) profile.headModel = *parsed.head;
    if (parsed.idle) profile.idleAnim = *parsed.idle;
    if (parsed.level) profile.level = ClampToInt(*parsed.level, 1, kMaxLevel);
    if (parsed.xp)
        profile.xp = ClampToInt(*parsed.xp, 0,
                                std::numeric_limits<int>::max());
    if (parsed.xpForNextLevel)
        profile.xpForNextLevel =
            ClampToInt(*parsed.xpForNextLevel, 1,
                       std::numeric_limits<int>::max());

    // ---- inventory + currencies (replaced wholesale) -------------------
    Inventory& inventory = lobby.inventory();
    // A profile saved with a larger bag must not lose items to this
    // lobby's smaller capacity.
    if ((int)parsed.items.size() > inventory.capacity())
        inventory.setCapacity((int)parsed.items.size());
    inventory.clear();
    for (const auto& [id, amount] : parsed.currencies)
        inventory.setCurrency(id, amount);

    std::unordered_set<std::uint64_t> usedUids;
    std::uint64_t nextFreeUid = 1;
    for (const ItemInstance& item : parsed.items)
        if (item.uid >= nextFreeUid && item.uid !=
                std::numeric_limits<std::uint64_t>::max())
            nextFreeUid = item.uid + 1;

    int restored = 0, unknownDefs = 0, skippedItems = 0, reassignedUids = 0;
    std::unordered_map<std::uint64_t, bool> restoredIsNew;
    for (ItemInstance item : parsed.items) {
        if (item.uid == 0 || usedUids.count(item.uid)) {
            item.uid = nextFreeUid++;
            ++reassignedUids;
        }
        if (!inventory.catalog().find(item.defId)) {
            ++unknownDefs;
            Log(LogLevel::Warning,
                "profile: skipping item with unknown def '%s' in %s",
                item.defId.c_str(), path.c_str());
            continue;
        }
        if (!inventory.restore(item)) {
            ++skippedItems;
            Log(LogLevel::Warning,
                "profile: skipping item '%s' (uid %llu) in %s",
                item.defId.c_str(), (unsigned long long)item.uid,
                path.c_str());
            continue;
        }
        usedUids.insert(item.uid);
        restoredIsNew[item.uid] = item.isNew;
        ++restored;
    }

    // ---- equipped loadout (by defId, after items exist) ----------------
    int equipped = 0, skippedEquip = 0;
    for (const auto& [slot, defId] : parsed.equip) {
        const auto* def = inventory.catalog().find(defId);
        std::uint64_t uid = 0;
        if (def && def->slot == slot)
            for (const ItemInstance& item : inventory.all())
                if (item.defId == defId) {
                    uid = item.uid;
                    break;
                }
        if (!uid || !inventory.equipSlot(slot, uid)) {
            ++skippedEquip;
            Log(LogLevel::Warning,
                "profile: cannot equip '%s' in slot %s from %s",
                defId.c_str(), engine::lobby::slotName(slot), path.c_str());
            continue;
        }
        // equipSlot marks the item seen; put the saved flag back.
        inventory.setNew(uid, restoredIsNew[uid]);
        ++equipped;
    }

    // ---- character presets (replaced wholesale, like inventory) -------
    lobby.setPresets(parsed.presets, parsed.activePreset);

    // ---- progression (only when the file carries it) -------------------
    // setProgression refreshes against the lobby clock: expired
    // mission boards reset, a finished season soft-resets ranked,
    // resets the pass and pays the season BP reward into the
    // just-restored inventory.
    if (parsed.progression) lobby.setProgression(*parsed.progression);

    // ---- story campaign (only when the file carries it) ----------------
    if (parsed.campaign) lobby.setCampaign(*parsed.campaign);

    // ---- party + showcase ----------------------------------------------
    if (auto* local = lobby.party().local()) {
        local->name = profile.name;
        local->level = profile.level;
        local->bodyModel = profile.bodyModel;
        local->headModel = profile.headModel;
    }
    lobby.refreshShowcaseModels();

    if (error) error->clear();
    Log(LogLevel::Info,
        "profile: loaded %s (%s, level %d, %d items, %zu currencies, "
        "%d equipped)",
        path.c_str(), profile.name.c_str(), profile.level, restored,
        parsed.currencies.size(), equipped);
    if (parsed.malformed || unknownDefs || skippedItems || skippedEquip ||
        reassignedUids || parsed.unknownKeys)
        Log(LogLevel::Warning,
            "profile: %s: %d malformed lines, %d unknown item defs, "
            "%d items skipped, %d equip lines skipped, %d uids "
            "reassigned, %d unknown keys ignored",
            path.c_str(), parsed.malformed, unknownDefs, skippedItems,
            skippedEquip, reassignedUids, parsed.unknownKeys);
    return true;
}

} // namespace ne::app
