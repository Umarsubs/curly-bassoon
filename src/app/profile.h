// profile.h - lobby profile persistence: character, inventory,
// currencies and equipped loadout in one human-editable text file.
//
// Format (version 1), one key=value per line, '#' comments:
//
//   # NewEngine profile - edit freely; unknown lines are ignored.
//   version=1
//   name=PLAYER%20ONE            strings are percent-encoded (%20 = space)
//   level=42                     so names/titles with spaces survive
//   xp=640
//   xpForNextLevel=1000
//   title=Ace%20Pilot            may be empty
//   body=body_mp_usmc_assault
//   head=head_mp_usmc_tactical_mich
//   idle=casual_stand_idle
//   currency.bp=12500
//   currency.gcoin=450
//   item=uid:12 def:head_tactical_mich count:1 favorite:1 new:0 acquired:1700000000
//   equip.Head=head_tactical_mich
//   equip.Primary=weapon_m416    slot names are slotName() values
//   activePreset=0
//   preset=idx:0 name:Preset%201 Head:head_x Torso:torso_y Emote:emote_wave
//   season.id=3                  ranked/seasons/missions/pass
//   season.prevId=2              (lobby/progression.h; additive keys,
//   season.prevPoints=4200        older builds ignore them)
//   ranked.points=2350           league/division derive from points
//   ranked.best=2600
//   ranked.seasonBest=2350
//   ranked.matches=40
//   ranked.wins=3
//   ranked.top10s=12
//   ranked.kills=180
//   ranked.lastDelta=24
//   pass.xp=1250                 tier = xp / 100, capped at 50
//   pass.premium=1
//   pass.claimedFree=4095        bit (tier-1) per claimed tier
//   pass.claimedPremium=255
//   missions.dailyPeriod=20819   UTC day / Monday-week indices; an
//   missions.weeklyPeriod=2974   expired board resets on load
//   mission=daily_kills progress:3 claimed:0
//   progression.lastMatchId=12345  dedupes match rewards on reload
//   campaign.difficulty=1        selected story difficulty 0..3
//   campaign=c1_first_drop best:1 time:312 score:5200 completions:2 claimed:3
//
// Load policy: a missing/unreadable file (or one with no recognised
// profile data at all) returns false and leaves the lobby untouched.
// Otherwise the file wins: inventory contents, currencies and the
// equipped loadout are replaced wholesale, profile fields present in
// the file overwrite the lobby's (absent fields keep current values),
// the party's local member is synced, and showcase models refresh.
// Progression keys, when present, replace the lobby's progression
// wholesale (absent fields default) and refresh against the lobby
// clock on load, so an expired daily/weekly board or a finished
// season rolls over (season BP reward paid) instead of resurrecting.
// A profile with no progression keys leaves progression untouched.
// Campaign keys likewise replace campaign progress wholesale
// (sanitized: unknown mission ids dropped); absent = untouched.
// Malformed lines and items whose def is no longer in the catalog are
// skipped and counted in the log, never fatal. Equipping is by defId,
// so a hand-edited or reordered file still equips the right item even
// if uids were reassigned.
#pragma once

#include <string>

#include "../lobby/lobby.h" // engine::lobby::Lobby

namespace ne::app {

// Default profile file, relative to the working directory (next to
// config.cfg). The app may pass any other path.
inline constexpr const char* kDefaultProfilePath = "profile.txt";

// Writes the lobby's profile/inventory/currencies/loadout to path.
// Atomic-ish: writes path + ".tmp" first, then renames over path; if
// the rename fails it falls back to writing path directly. Returns
// false (and logs) only when nothing could be written.
bool SaveProfile(const std::string& path, const engine::lobby::Lobby& lobby);

// Loads a profile file into the lobby (see load policy above). On
// failure returns false and, when error is non-null, stores a
// human-readable reason in *error; on success *error is cleared.
bool LoadProfile(const std::string& path, engine::lobby::Lobby& lobby,
                 std::string* error = nullptr);

} // namespace ne::app
