#pragma once

// Ranked / seasons / missions / season pass: the long-term
// progression layer over match results. Pure data + rules like
// inventory.h / cosmetics.h; the lobby owns the state, applies
// currency/item grants to the inventory, renders the screens, and
// profile.cpp persists it.
//
// Time is always injected as unix seconds (UTC) so resets are
// testable and deterministic:
//   * daily missions reset at UTC midnight,
//   * weekly missions reset Monday 00:00 UTC,
//   * a season lasts kSeasonLengthDays from kSeasonAnchor; crossing
//     into a new season soft-resets ranked points, resets the pass,
//     and pays a season-end BP reward for the best league reached.
// Nothing here reads the wall clock; the host feeds `now` in.

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <map>
#include <string>
#include <vector>

#include "../game/postmatch.h" // ne::game::MatchResults

namespace engine::lobby {

// ---- ranked leagues ----------------------------------------------------
// PUBG-style ladder. Points are the single source of truth; league
// and division (V..I inside a league) derive from them.

enum class League {
    Bronze = 0, Silver, Gold, Platinum, Diamond, Crown, Ace, Conqueror,
};
inline constexpr int kLeagueCount = 8;

inline const char* leagueName(League league) {
    switch (league) {
        case League::Bronze: return "Bronze";
        case League::Silver: return "Silver";
        case League::Gold: return "Gold";
        case League::Platinum: return "Platinum";
        case League::Diamond: return "Diamond";
        case League::Crown: return "Crown";
        case League::Ace: return "Ace";
        case League::Conqueror: return "Conqueror";
    }
    return "Bronze";
}

// 0xRRGGBB badge colours for the lobby UI.
inline std::uint32_t leagueColor(League league) {
    switch (league) {
        case League::Bronze: return 0xb0793f;
        case League::Silver: return 0xc0c6ce;
        case League::Gold: return 0xe8c33d;
        case League::Platinum: return 0x4fd8c8;
        case League::Diamond: return 0x4a90d9;
        case League::Crown: return 0x9b59d0;
        case League::Ace: return 0xe5484d;
        case League::Conqueror: return 0xf2a007;
    }
    return 0xb0793f;
}

// Points where each league starts (index = (int)League).
inline constexpr int kLeagueThresholds[kLeagueCount] = {
    0, 1000, 2000, 3000, 4000, 5000, 6000, 7500,
};
inline constexpr int kMaxRankedPoints = 12000;

inline League leagueForPoints(int points) {
    League league = League::Bronze;
    for (int i = 0; i < kLeagueCount; ++i)
        if (points >= kLeagueThresholds[i]) league = League(i);
    return league;
}

struct LeagueInfo {
    League league = League::Bronze;
    int division = 5;      // 5..1 (V..I); 0 = no divisions (Conqueror)
    int points = 0;
    int pointsIntoLeague = 0;
    int pointsToNextLeague = 0; // 0 at Conqueror
    float fractionToNext = 1.0f;
    bool hasNext = false;
    League nextLeague = League::Silver;
};

inline LeagueInfo leagueInfo(int points) {
    points = std::clamp(points, 0, kMaxRankedPoints);
    LeagueInfo info;
    info.points = points;
    info.league = leagueForPoints(points);
    const int idx = (int)info.league;
    const int floorPts = kLeagueThresholds[idx];
    info.pointsIntoLeague = points - floorPts;
    if (idx + 1 < kLeagueCount) {
        const int span = kLeagueThresholds[idx + 1] - floorPts;
        info.hasNext = true;
        info.nextLeague = League(idx + 1);
        info.pointsToNextLeague = kLeagueThresholds[idx + 1] - points;
        info.fractionToNext =
            span > 0 ? float(info.pointsIntoLeague) / float(span) : 1.0f;
        // Five divisions across the league span, V at the bottom.
        const int step = std::max(1, span / 5);
        info.division =
            std::clamp(5 - info.pointsIntoLeague / step, 1, 5);
    } else {
        info.division = 0; // Conqueror: points are the rank
        info.fractionToNext = 1.0f;
    }
    return info;
}

inline const char* divisionRoman(int division) {
    switch (division) {
        case 1: return "I";
        case 2: return "II";
        case 3: return "III";
        case 4: return "IV";
        case 5: return "V";
        default: return "";
    }
}

// "Gold III", "Ace II", "Conqueror".
inline std::string leagueLabel(int points) {
    LeagueInfo info = leagueInfo(points);
    std::string out = leagueName(info.league);
    if (info.division > 0) {
        out += " ";
        out += divisionRoman(info.division);
    }
    return out;
}

// Season-end BP payout for the best league reached that season.
inline int seasonRewardBp(League league) {
    static constexpr int kRewards[kLeagueCount] = {
        500, 1000, 2000, 3500, 5500, 8000, 12000, 20000,
    };
    return kRewards[std::clamp((int)league, 0, kLeagueCount - 1)];
}

// ---- ranked points from one match --------------------------------------
// Placement is the spine (+45 for a win decaying to -25 for last),
// kills/damage add on top, quitting early is penalised. A good
// top-10 game always gains; a scoreless last place always loses
// (points floor at 0, so Bronze V cannot go negative).

struct RankedDelta {
    int placement = 0;
    int kills = 0;
    int damage = 0;
    int quitPenalty = 0; // <= 0
    int total = 0;
    int pointsBefore = 0;
    int pointsAfter = 0;
    bool promoted = false; // league went up
    bool demoted = false;  // league went down
};

inline RankedDelta computeRankedDelta(int placement, int totalSquads,
                                      int kills, float damageDealt,
                                      bool won, bool quitEarly) {
    RankedDelta d;
    placement = std::max(1, placement);
    totalSquads = std::max(placement, totalSquads);
    float frac = 1.0f; // 1 = winner, 0 = last
    if (totalSquads > 1)
        frac = 1.0f - float(placement - 1) / float(totalSquads - 1);
    if (won) frac = 1.0f;
    // Curve so the top placements pay disproportionately, like the
    // BP/XP placement curve in postmatch.h.
    float curve = std::pow(std::clamp(frac, 0.0f, 1.0f), 1.4f);
    d.placement = int(std::lround(-25.0f + 70.0f * curve));
    if (placement <= 10) d.placement = std::max(d.placement, 5);
    d.kills = std::min(std::max(0, kills), 10) * 4;
    d.damage = std::min(int(std::max(0.0f, damageDealt) / 100.0f), 10);
    if (quitEarly) d.quitPenalty = -15;
    d.total = d.placement + d.kills + d.damage + d.quitPenalty;
    return d;
}

struct RankedState {
    int points = 0;
    int bestPoints = 0;       // lifetime best
    int seasonBestPoints = 0; // best this season (season reward)
    int matches = 0;          // ranked matches, lifetime
    int wins = 0;
    int top10s = 0;
    int kills = 0;
    int lastDelta = 0;        // most recent ranked match, for the UI
};

// ---- seasons -----------------------------------------------------------
// Fixed 60-day seasons from a UTC anchor; season ids are 1-based.

inline constexpr std::int64_t kSeasonAnchor = 1767225600; // 2026-01-01 UTC
inline constexpr std::int64_t kSeasonLengthDays = 60;
inline constexpr std::int64_t kSecondsPerDay = 86400;

struct SeasonInfo {
    int id = 1;
    std::int64_t start = kSeasonAnchor; // unix seconds, inclusive
    std::int64_t end = kSeasonAnchor;   // unix seconds, exclusive
    std::string name() const { return "Season " + std::to_string(id); }
    int daysRemaining(std::int64_t now) const {
        if (now >= end) return 0;
        return int((end - now + kSecondsPerDay - 1) / kSecondsPerDay);
    }
};

inline SeasonInfo seasonForId(int id) {
    id = std::max(1, id);
    SeasonInfo s;
    s.id = id;
    s.start = kSeasonAnchor + std::int64_t(id - 1) * kSeasonLengthDays *
                                  kSecondsPerDay;
    s.end = s.start + kSeasonLengthDays * kSecondsPerDay;
    return s;
}

inline SeasonInfo seasonAt(std::int64_t now) {
    if (now < kSeasonAnchor) return seasonForId(1);
    std::int64_t idx = (now - kSeasonAnchor) /
                       (kSeasonLengthDays * kSecondsPerDay);
    return seasonForId(int(idx) + 1);
}

// Soft reset applied at season rollover: drop roughly a league and
// a half, halving instead near the bottom so nobody resets to 0
// from Silver. Conqueror (7500+) lands back in Ace.
inline int seasonSoftResetPoints(int points) {
    points = std::clamp(points, 0, kMaxRankedPoints);
    if (points < 1500) return points / 2;
    return points - 1500;
}

// ---- missions ----------------------------------------------------------
// Daily + weekly, one mission per kind each period. Targets rotate
// through three variants by period so the board is not identical
// every day; ids are stable ("daily_kills") because progress is
// cleared when the period rolls.

enum class MissionKind { Kills, Damage, Top10, Revives, Loot };
enum class MissionCadence { Daily, Weekly };

inline const char* missionKindName(MissionKind kind) {
    switch (kind) {
        case MissionKind::Kills: return "kills";
        case MissionKind::Damage: return "damage";
        case MissionKind::Top10: return "top10";
        case MissionKind::Revives: return "revives";
        case MissionKind::Loot: return "loot";
    }
    return "kills";
}

struct MissionDef {
    std::string id; // "daily_kills" / "weekly_loot"
    MissionCadence cadence = MissionCadence::Daily;
    MissionKind kind = MissionKind::Kills;
    std::string title; // "Eliminate 5 enemies"
    int target = 1;
    int rewardBp = 0;
    int rewardPassXp = 0;
};

struct MissionState {
    int progress = 0;
    bool claimed = false;
    bool complete(const MissionDef& def) const {
        return progress >= def.target;
    }
    bool claimable(const MissionDef& def) const {
        return complete(def) && !claimed;
    }
};

// UTC period indices. Day 0 = 1970-01-01 (a Thursday); weeks start
// Monday, so week boundaries fall on day numbers 4, 11, 18, ...
inline std::int64_t dayPeriod(std::int64_t now) {
    return now >= 0 ? now / kSecondsPerDay
                    : -((-now + kSecondsPerDay - 1) / kSecondsPerDay);
}
inline std::int64_t weekPeriod(std::int64_t now) {
    std::int64_t shifted = dayPeriod(now) - 4; // Monday 1970-01-05 = day 4
    return shifted >= 0 ? shifted / 7 : -((-shifted + 6) / 7);
}
inline std::int64_t secondsUntilDailyReset(std::int64_t now) {
    return (dayPeriod(now) + 1) * kSecondsPerDay - now;
}
inline std::int64_t secondsUntilWeeklyReset(std::int64_t now) {
    std::int64_t nextMondayDay = (weekPeriod(now) + 1) * 7 + 4;
    return nextMondayDay * kSecondsPerDay - now;
}

inline std::vector<MissionDef> missionsFor(MissionCadence cadence,
                                           std::int64_t period) {
    // [kind][variant] targets; variant rotates with the period.
    static constexpr int kDailyTargets[5][3] = {
        {5, 8, 3},     // kills
        {500, 800, 350}, // damage
        {1, 2, 1},     // top10 finishes
        {2, 1, 3},     // revives
        {15, 25, 10},  // loot picked up
    };
    static constexpr int kWeeklyTargets[5][3] = {
        {30, 40, 25}, {3000, 4000, 2500}, {5, 8, 3},
        {10, 6, 15},  {80, 120, 60},
    };
    const bool daily = cadence == MissionCadence::Daily;
    const int variant = int(((period % 3) + 3) % 3);
    std::vector<MissionDef> out;
    for (int k = 0; k < 5; ++k) {
        MissionDef def;
        def.cadence = cadence;
        def.kind = MissionKind(k);
        def.id = std::string(daily ? "daily_" : "weekly_") +
                 missionKindName(def.kind);
        def.target = daily ? kDailyTargets[k][variant]
                           : kWeeklyTargets[k][variant];
        char buf[96];
        switch (def.kind) {
            case MissionKind::Kills:
                std::snprintf(buf, sizeof(buf), "Eliminate %d enemies",
                              def.target);
                break;
            case MissionKind::Damage:
                std::snprintf(buf, sizeof(buf), "Deal %d damage",
                              def.target);
                break;
            case MissionKind::Top10:
                std::snprintf(buf, sizeof(buf),
                              def.target == 1
                                  ? "Finish in the top 10"
                                  : "Finish in the top 10 %d times",
                              def.target);
                break;
            case MissionKind::Revives:
                std::snprintf(buf, sizeof(buf),
                              def.target == 1 ? "Revive a teammate"
                                              : "Revive %d teammates",
                              def.target);
                break;
            case MissionKind::Loot:
                std::snprintf(buf, sizeof(buf), "Pick up %d loot items",
                              def.target);
                break;
        }
        def.title = buf;
        // Rewards scale with the variant's effort; weekly pays ~5x.
        if (daily) {
            def.rewardBp = 200 + variant * 100;
            def.rewardPassXp = def.kind == MissionKind::Top10 ? 30 : 20;
        } else {
            def.rewardBp = 1000 + variant * 400;
            def.rewardPassXp = 100;
        }
        out.push_back(std::move(def));
    }
    return out;
}

// ---- season pass -------------------------------------------------------
// 50 tiers, 100 pass XP each. Free track for everyone, premium
// track unlocked with G-coin for the season. Milestone tiers grant
// catalog cosmetics; the rest pay BP (premium also G-coin). Claimed
// tiers are bitmasks (bit tier-1), persisted in the profile.

inline constexpr int kPassTiers = 50;
inline constexpr int kPassXpPerTier = 100;
inline constexpr int kPassPremiumPriceGcoin = 600;
// BP paid instead when a milestone cosmetic is already owned (or
// missing from the catalog), so a claim is never a dead button.
inline constexpr int kPassItemFallbackBp = 800;

struct PassReward {
    bool isItem = false;
    std::string currency = "bp"; // when !isItem
    int amount = 0;              // when !isItem
    std::string itemDefId;       // when isItem (catalog id)
    std::string label;           // "500 BP" / "30 G" / item name-ish
};

inline PassReward passReward(int tier, bool premium) {
    tier = std::clamp(tier, 1, kPassTiers);
    PassReward r;
    // Milestone cosmetics (ids from the lobby catalog seed).
    struct Milestone { int tier; const char* defId; const char* label; };
    static constexpr Milestone kFreeItems[] = {
        {5, "backpack_desert", "Desert Rucksack"},
        {15, "head_desert_hood", "Desert Hood"},
        {25, "feet_sneakers", "Street Sneakers"},
        {35, "legs_arctic", "Arctic Pants"},
        {50, "torso_arctic", "Arctic Parka"},
    };
    static constexpr Milestone kPremiumItems[] = {
        {10, "emote_sit", "Sit Down emote"},
        {20, "head_arctic_mich", "Arctic MICH"},
        {30, "backpack_medic", "Medic Pack"},
        {40, "head_spetsnaz", "Spetsnaz Helmet"},
        {50, "torso_crimson_coat", "Crimson Long Coat"},
    };
    const Milestone* items = premium ? kPremiumItems : kFreeItems;
    const size_t count = premium ? 5 : 5;
    for (size_t i = 0; i < count; ++i) {
        if (items[i].tier == tier) {
            r.isItem = true;
            r.itemDefId = items[i].defId;
            r.label = items[i].label;
            return r;
        }
    }
    if (premium && tier % 5 == 0) {
        r.currency = "gcoin";
        r.amount = 30;
        r.label = "30 G";
        return r;
    }
    r.currency = "bp";
    r.amount = premium ? 250 + tier * 25 : 100 + tier * 10;
    r.label = std::to_string(r.amount) + " BP";
    return r;
}

struct PassState {
    int xp = 0; // total pass XP this season
    bool premium = false;
    std::uint64_t claimedFree = 0;    // bit (tier-1)
    std::uint64_t claimedPremium = 0; // bit (tier-1)

    int tier() const {
        return std::clamp(xp / kPassXpPerTier, 0, kPassTiers);
    }
    int xpIntoTier() const {
        return tier() >= kPassTiers ? kPassXpPerTier
                                    : xp % kPassXpPerTier;
    }
    bool claimed(int tier, bool premiumTrack) const {
        if (tier < 1 || tier > kPassTiers) return false;
        std::uint64_t mask = premiumTrack ? claimedPremium : claimedFree;
        return (mask >> (tier - 1)) & 1ull;
    }
    bool claimable(int tier, bool premiumTrack) const {
        if (tier < 1 || tier > this->tier()) return false;
        if (premiumTrack && !premium) return false;
        return !claimed(tier, premiumTrack);
    }
    int claimableCount() const {
        int n = 0;
        for (int t = 1; t <= tier(); ++t) {
            if (claimable(t, false)) ++n;
            if (claimable(t, true)) ++n;
        }
        return n;
    }
};

// ---- aggregate state ---------------------------------------------------

struct RefreshResult {
    bool initialized = false;    // first refresh: periods/season set
    bool dailyReset = false;
    bool weeklyReset = false;
    bool seasonRolled = false;
    int seasonRewardBp = 0;      // owed to the player on rollover
    League prevSeasonLeague = League::Bronze;
    int prevSeasonId = 0;
};

struct ProgressionUpdate {
    bool applied = false;        // false = duplicate matchId / invalid
    bool ranked = false;
    RankedDelta rankedDelta;
    std::vector<std::string> missionsCompleted; // ids, newly complete
    int passXpGained = 0;
    int passTiersGained = 0;
    RefreshResult refresh;       // resets that happened first
};

struct ProgressionState {
    int seasonId = 0; // 0 = never initialised (fresh profile)
    int prevSeasonId = 0;
    int prevSeasonPoints = 0; // season-best points last season
    RankedState ranked;
    PassState pass;
    std::int64_t dailyPeriod = -1;
    std::int64_t weeklyPeriod = -1;
    std::map<std::string, MissionState> missions; // by mission id
    std::uint64_t lastMatchId = 0; // dedupe across save/load

    SeasonInfo season() const {
        return seasonForId(seasonId > 0 ? seasonId : 1);
    }
    std::vector<MissionDef> missionDefs() const {
        std::vector<MissionDef> out;
        if (dailyPeriod >= 0) {
            auto daily = missionsFor(MissionCadence::Daily, dailyPeriod);
            out.insert(out.end(), daily.begin(), daily.end());
        }
        if (weeklyPeriod >= 0) {
            auto weekly = missionsFor(MissionCadence::Weekly, weeklyPeriod);
            out.insert(out.end(), weekly.begin(), weekly.end());
        }
        return out;
    }
    MissionState missionState(const std::string& id) const {
        auto it = missions.find(id);
        return it == missions.end() ? MissionState{} : it->second;
    }
    int claimableMissions() const {
        int n = 0;
        for (const MissionDef& def : missionDefs())
            if (missionState(def.id).claimable(def)) ++n;
        return n;
    }
    // Total claimable things (missions + pass tiers) for menu badges.
    int claimableCount() const {
        return claimableMissions() + pass.claimableCount();
    }

    // Clamp hand-edited / future-version values into sane ranges.
    void sanitize() {
        seasonId = std::clamp(seasonId, 0, 100000);
        prevSeasonId = std::clamp(prevSeasonId, 0, 100000);
        prevSeasonPoints = std::clamp(prevSeasonPoints, 0, kMaxRankedPoints);
        ranked.points = std::clamp(ranked.points, 0, kMaxRankedPoints);
        ranked.bestPoints =
            std::clamp(std::max(ranked.bestPoints, ranked.points), 0,
                       kMaxRankedPoints);
        ranked.seasonBestPoints =
            std::clamp(std::max(ranked.seasonBestPoints, ranked.points),
                       0, kMaxRankedPoints);
        ranked.matches = std::max(0, ranked.matches);
        ranked.wins = std::clamp(ranked.wins, 0, ranked.matches);
        ranked.top10s = std::clamp(ranked.top10s, 0, ranked.matches);
        ranked.kills = std::max(0, ranked.kills);
        pass.xp = std::clamp(pass.xp, 0, kPassTiers * kPassXpPerTier);
        const std::uint64_t tierMask =
            kPassTiers >= 64 ? ~0ull : ((1ull << kPassTiers) - 1ull);
        pass.claimedFree &= tierMask;
        pass.claimedPremium &= tierMask;
        for (auto& [id, state] : missions)
            state.progress = std::clamp(state.progress, 0, 1000000);
    }

    // Advance time: initialise on first call, reset daily/weekly
    // boards whose period has passed, roll the season over (soft
    // ranked reset + pass reset + season reward owed). A clock set
    // backwards never resurrects an old board or season.
    RefreshResult refresh(std::int64_t now) {
        RefreshResult result;
        const SeasonInfo current = seasonAt(now);
        if (seasonId <= 0) {
            seasonId = current.id;
            if (dailyPeriod < 0) dailyPeriod = dayPeriod(now);
            if (weeklyPeriod < 0) weeklyPeriod = weekPeriod(now);
            ranked.seasonBestPoints =
                std::max(ranked.seasonBestPoints, ranked.points);
            result.initialized = true;
            sanitize();
            return result;
        }
        if (current.id > seasonId) {
            result.seasonRolled = true;
            result.prevSeasonId = seasonId;
            result.prevSeasonLeague =
                leagueForPoints(ranked.seasonBestPoints);
            result.seasonRewardBp =
                seasonRewardBp(result.prevSeasonLeague);
            prevSeasonId = seasonId;
            prevSeasonPoints = ranked.seasonBestPoints;
            ranked.points = seasonSoftResetPoints(ranked.points);
            ranked.seasonBestPoints = ranked.points;
            ranked.lastDelta = 0;
            pass = PassState{}; // premium is per-season
            missions.clear();
            seasonId = current.id;
            dailyPeriod = dayPeriod(now);
            weeklyPeriod = weekPeriod(now);
            result.dailyReset = result.weeklyReset = true;
            sanitize();
            return result;
        }
        const std::int64_t today = dayPeriod(now);
        if (today > dailyPeriod) {
            eraseCadence("daily_");
            dailyPeriod = today;
            result.dailyReset = true;
        }
        const std::int64_t thisWeek = weekPeriod(now);
        if (thisWeek > weeklyPeriod) {
            eraseCadence("weekly_");
            weeklyPeriod = thisWeek;
            result.weeklyReset = true;
        }
        sanitize();
        return result;
    }

    // Add pass XP; returns tiers gained (for UI fanfare).
    int addPassXp(int amount) {
        if (amount <= 0) return 0;
        const int before = pass.tier();
        pass.xp = std::min(pass.xp + amount,
                           kPassTiers * kPassXpPerTier);
        return pass.tier() - before;
    }

    // Feed one finished match in. rankedMatch moves ranked points;
    // countMissions=false (training/custom) skips missions + pass
    // XP. Duplicate matchIds (re-delivered results, reload) apply
    // nothing. Refresh runs first so a match after midnight counts
    // toward the new board.
    ProgressionUpdate applyMatch(const ne::game::MatchResults& results,
                                 bool rankedMatch, bool countMissions,
                                 std::int64_t now) {
        ProgressionUpdate update;
        update.refresh = refresh(now);
        if (!results.valid) return update;
        if (results.matchId != 0 && results.matchId == lastMatchId)
            return update;
        if (results.matchId != 0) lastMatchId = results.matchId;
        update.applied = true;

        const auto& local = results.local;
        const bool top10 = results.placement >= 1 &&
                           results.placement <= 10;

        if (countMissions) {
            const int contribution[5] = {
                std::max(0, local.kills),
                int(std::lround(std::max(0.0f, local.damageDealt))),
                top10 ? 1 : 0,
                std::max(0, local.revives),
                std::max(0, local.lootPickedUp),
            };
            for (const MissionDef& def : missionDefs()) {
                MissionState& state = missions[def.id];
                const bool wasComplete = state.complete(def);
                state.progress = std::min(
                    def.target,
                    state.progress + contribution[(int)def.kind]);
                if (!wasComplete && state.complete(def))
                    update.missionsCompleted.push_back(def.id);
            }
            int passXp = results.quitEarly
                             ? 5
                             : 10 + std::min(std::max(0, local.kills), 10) * 2 +
                                   (top10 ? 10 : 0) +
                                   (results.won ? 20 : 0);
            update.passXpGained = passXp;
            update.passTiersGained = addPassXp(passXp);
        }

        if (rankedMatch) {
            update.ranked = true;
            RankedDelta delta = computeRankedDelta(
                results.placement, results.totalSquads, local.kills,
                local.damageDealt, results.won, results.quitEarly);
            delta.pointsBefore = ranked.points;
            ranked.points = std::clamp(ranked.points + delta.total, 0,
                                       kMaxRankedPoints);
            delta.pointsAfter = ranked.points;
            delta.promoted = leagueForPoints(delta.pointsAfter) >
                             leagueForPoints(delta.pointsBefore);
            delta.demoted = leagueForPoints(delta.pointsAfter) <
                            leagueForPoints(delta.pointsBefore);
            ranked.lastDelta = delta.pointsAfter - delta.pointsBefore;
            ranked.bestPoints =
                std::max(ranked.bestPoints, ranked.points);
            ranked.seasonBestPoints =
                std::max(ranked.seasonBestPoints, ranked.points);
            ++ranked.matches;
            if (results.won) ++ranked.wins;
            if (top10) ++ranked.top10s;
            ranked.kills += std::max(0, local.kills);
            update.rankedDelta = delta;
        }
        sanitize();
        return update;
    }

    // Claim a completed mission: marks it claimed and banks its
    // pass XP here; the caller grants rewardBp to the inventory.
    // Returns false (nothing changes) when not claimable.
    bool claimMission(const std::string& id, MissionDef& defOut,
                      int& passTiersGained) {
        passTiersGained = 0;
        for (const MissionDef& def : missionDefs()) {
            if (def.id != id) continue;
            MissionState& state = missions[def.id];
            if (!state.claimable(def)) return false;
            state.claimed = true;
            defOut = def;
            passTiersGained = addPassXp(def.rewardPassXp);
            return true;
        }
        return false;
    }

    // Claim one pass tier reward; caller grants it (currency/item).
    bool claimPassTier(int tier, bool premiumTrack, PassReward& out) {
        if (!pass.claimable(tier, premiumTrack)) return false;
        if (premiumTrack)
            pass.claimedPremium |= (1ull << (tier - 1));
        else
            pass.claimedFree |= (1ull << (tier - 1));
        out = passReward(tier, premiumTrack);
        return true;
    }

private:
    void eraseCadence(const char* prefix) {
        for (auto it = missions.begin(); it != missions.end();) {
            if (it->first.rfind(prefix, 0) == 0)
                it = missions.erase(it);
            else
                ++it;
        }
    }
};

} // namespace engine::lobby
