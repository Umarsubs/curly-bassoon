// map_app.h - playable map scene: Radiant .map -> collision world +
// render surfaces + first-person player. This is where PLAY lands.
//
// Portable core (always compiled, headless-testable):
//   LoadMapFile / LoadMapText  cook a .map via assets::map_import
//   LoadedMap                  MapData + per-material surface meshes
//                              + physics::World + chosen spawn
//   MapSession                 PlayerController stepped at fixed dt
//                              against the collision world, mouse look
// Units are metres, Z-up (map_import converts CoD inches). The lobby
// showcase is centimetres; the renderer is unit-agnostic and the map
// draw path sets its own fog/light ranges, restoring lobby values
// afterwards.
//
// Weapons: the session owns a 3-slot carried loadout (keys 1/2/3)
// drawn from a 5-gun catalog (AR / SMG / sniper / shotgun /
// pistol, game/weapon.h). Ground weapons are loot: F or E swaps
// the held gun for the one on the ground (mag, reserve and
// attachments travel with each gun; the old gun drops in place).
// Attachments (red dot / 2x / 4x, suppressor, compensator, grip,
// extended mag, laser) are loot too: E picks one into the
// backpack, Tab opens the in-match inventory to attach/swap/
// detach (arrows or W/S + Enter, G drops, 1/2/3 picks the gun).
// Attachment stat effects live in game/weapon.h; the viewmodel is
// procedural geometry per catalog gun plus an overlay mesh per
// equipped attachment, posed from the eye each frame with
// bob/sway/recoil/reload/draw offsets. AR + sniper fire simulated
// projectiles, SMG/shotgun/pistol are hitscan.
//
// Vehicles + parachute drop (game/vehicle.h, game/drop.h): buggies
// spawn with the match (config game.vehicles, F enter/exit, WASD
// drive, Space handbrake/drift, chase camera, bots ignore the
// driver); on large maps the match starts with a plane ride +
// freefall + canopy drop (config game.drop, F jump/deploy).
// Aircraft + vehicle damage/repair (game/aircraft.h,
// game/vehicle_damage.h): a helicopter and a light plane spawn
// with the match (config game.aircraft, F enter/exit, heli
// Space/Ctrl collective + WASD tilt + Q/E pedals, plane W/S
// throttle + A/D bank + Space/Ctrl elevator + R brake, Shift
// boost; F at altitude bails out into the parachute drop).
// Every rideable (buggy/boat/aircraft) has damage states -
// scuffed, light/heavy smoke, burning (power loss, occupant
// burn, hull burns to a wreck) - drawn as smoke/fire puffs, and
// repair-kit loot (key 7 at a damaged hull, 6 s channel, +60%
// hull, wrecks stay dead).
// Swimming + boats (game/water.h) on terrain maps: wade slowdown,
// surface swim / dive (Ctrl), oxygen + drowning, shore exit and
// Space mantle-out, weapon stowed while swimming; speedboats at
// shoreline spawns (config game.boats, F enter/exit, WASD drive,
// wake ribbon, beach landing). Dirt roads + bridges between
// towns come from game/roads.h (minimap lines in MatchConfig).
//
// Battle royale layer (game/gamemode.h): Spawn() starts a match -
// N bots (placeholder mannequins, wander/strafe AI, LOS acquire,
// inaccurate fire), a shrinking zone scaled to the map bounds
// (translucent wall + outside damage + HUD timer/minimap), and loot
// loot (ground weapons, attachments, ammo/health/armor crates,
// E to pick up, F/E to swap weapons). Player + bots register
// dynamic hitbox capsules in the physics world each tick, so
// hitscan and simulated rounds both land on characters (head =
// bone 1, damage scaled). MatchConfig tunes it (config game.bots /
// game.zone / game.loot); botCount 0 + zone off = free-roam range.
//
// Post-match + airdrops (game/postmatch.h, game/replay.h,
// game/airdrop.h): every character is recorded at 10 Hz for the
// whole match; death plays a killcam replay from the killer's
// eyes, then a death recap and a results card (placement/kills/
// damage/survival/XP+BP/squad table) before ESC/Enter returns to
// the lobby, which applies the rewards to profile/currency once.
//
// Spectate + replay theater (game/spectate.h, game/theater.h):
// dying with squadmates up spectates them instead (LMB/E cycle
// next, Q prev, C first/third person, F free-cam WASD+Space/Ctrl)
// until the squad wipes or wins, then killcam/recap/results run
// with the squad's final placement. At match end the full-match
// recording is saved as a .nereplay file (MatchConfig::replayDir,
// set from config game.replayDir by the host); the lobby Theater
// screen lists them and WATCH re-enters this scene in theater
// mode: Space pause, Left/Right +-5 s, hold A/D scrub (or click
// the HUD timeline), Z/X speed, C camera (first/third/free),
// Q/E cycle player, N next death. Airdrop
// planes fly over the zone on a schedule and drop a crate under
// canopy; it lands with red smoke and high-tier loot (kitted
// SR-98, armor, medkit, ammo) as ground pickups around it.
//
// Squad (game/squad.h, audio/voice_chat.h): party of 4 - in solo
// 3 bot squadmates fill the seats (config game.squadBots), on LAN
// the squad is the human players in your net squad. Bot squadmates
// follow in formation, fight enemies (never squadmates), revive
// downed teammates and obey Go/Enemy pings. Downed instead of dead
// while a squadmate is up: bleedout clock, hold E to revive (bots
// do it for you). Middle mouse places a context ping (enemy/loot/
// vehicle/go) visible to the squad in world + HUD + minimap; hold
// V for push-to-talk voice (stub capture, mu-law packets relayed
// by the net session to squadmates, mic level meter in the HUD).
//
// Training + custom matches + bot difficulty (game/training.h):
// PLAY Training lands on a firing range (static / moving / pop-up
// aim-trainer targets with bullseye headshot capsules, score /
// accuracy / streak HUD, ammo refill, no zone/bots); PLAY Custom
// applies bot count + skill (Recruit..Elite/Mixed presets driving
// reaction/aim/burst/damage), zone speed, loot density,
// map/terrain preset and time/weather from the lobby selection.
// Floating damage numbers stack per target on local hits
// (config game.damageNumbers).
//
// Consumables + gear (game/consumables.h): frag / smoke / flash /
// molotov throwables (key 4 enters throwable mode, press again to
// cycle, hold LMB to charge + cook a frag, release to throw, RMB
// underhand toss; arced flight, bounce, blast falloff + LOS, smoke
// volume that blocks bot LOS, flash blind by facing, molotov fire
// zone), bandage / medkit / energy drink (key 5 smart heal, key 6
// drink; timed channel with a viewmodel animation pose, sprint /
// fire / jump cancels and keeps the item, drink boost regens HP +
// move speed), and levelled vest + helmet loot (Lv1-3 reduction +
// durability, headshots route to the helmet, zone bypasses gear).
// All three are ground loot, bot-death drops and airdrop items;
// the HUD shows counts, gear levels/durability, use progress,
// throw charge/arc, boost and blind/smoke overlays.
//
// Arcade modes (game/modes.h): PLAY Team Deathmatch / Domination /
// Gun Game / Infection set MatchConfig::mode (+ modeConfig score/
// time/roster). StartMatch then builds team/FFA/infection rosters
// from bots (teammates are not formation squadmates - they play
// the objective), disables zone/loot/drop/vehicles/airdrops, and
// TickMatch runs the ModeMatch state machine: score + win
// conditions, respawns with spawn protection at team spawns,
// Domination A/B/C capture points (HUD + minimap + world pillars),
// Gun Game weapon ladder (knife finish, knife demotion), Infection
// countdown + melee conversion. Deaths respawn instead of
// spectate/killcam; match end goes straight to the results card
// with the mode headline + full scoreboard.
//
// Co-op campaign (game/coop.h) + horde (game/horde.h): with
// config game.coop 1 + net.mode host, START MISSION runs the
// mission host-authoritatively for the LAN party - joiners spawn
// in at the shared checkpoint (net mode-state snapshot, protocol
// v6), objectives/checkpoints are shared, downed players are
// revived by teammates, a team wipe rolls everyone back to the
// checkpoint. PLAY Horde (or game.mode horde) runs endless waves
// with a between-wave shop (arrows select, Enter buys, B ready);
// solo or LAN host, joiners buy/ready via mode actions the host
// validates. Joiners render the shared objective/wave/shop HUD
// from the host snapshot (mirror state below); enemy bots are
// host-side bodies, as with every LAN mode today.
//
// Story campaign host (game/campaign.h): lobby START MISSION loads
// the mission mapId/seed island, then StartCampaign() drives a
// CampaignRun in this session - guard/wave bots (difficulty-scaled
// health/damage/aim/reaction, elites), an escort entity (medic
// truck / signal officer mannequin) and defend point that hostile
// bots shoot at, collect items as tagged loot, hold-E interact,
// objective HUD data + world marker, checkpoint respawn (bots and
// objective items reset with the snapshot) and a one-shot outcome
// the lobby consumes to pay rewards / show the failure and return
// to the Campaign screen. No zone/squad/drop/airdrops/post-match
// in a mission; ESC abandons with no rewards.
//
// Day/night + weather + editor (game/environment.h, game/editor.h):
// the session owns an Environment clock (config game.timeOfDay /
// game.dayLength / game.weather) ticked every frame in-map - sun
// angle/colour, sky, fog and town/building night lights in the
// draw path, rain particles + loop, wind on parachute/projectiles.
// F1 toggles the editor: fly camera, place/delete props, buildings
// (hollow, door opening), vehicles and loot; F5/F9 save/load the
// layout file (config game.editorLayout), auto-loaded on spawn so
// a saved layout is part of the next match. F2 cycles weather,
// F3 advances the clock an hour (also outside the editor).
//
// Windows-only GPU half (under _WIN32): MapGpuScene uploads one mesh +
// flat-colour material per map surface into the shared SceneRenderer
// registry and draws the session (sky + sun + map omni lights +
// shadow map + bots/loot/zone wall + viewmodel/impacts/tracers +
// crosshair/ammo/zone HUD quads). Real map materials/textures land
// with the material pipeline; colours are derived from material
// names so brick/metal/wood/grass read differently meanwhile.
#pragma once

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "../assets/map_import.h"
#include "../core/math.h"
#include "../game/buildings.h"
#include "../game/campaign.h"
#include "../game/coop.h"
#include "../game/horde.h"
#include "../game/consumables.h"
#include "../game/editor.h"
#include "../game/environment.h"
#include "../game/drop.h"
#include "../audio/voice_chat.h"
#include "../game/airdrop.h"
#include "../game/gamemode.h"
#include "../game/modes.h"
#include "../game/postmatch.h"
#include "../game/spectate.h"
#include "../game/squad.h"
#include "../game/theater.h"
#include "../game/training.h"
#include "../game/vehicle.h"
#include "../game/aircraft.h"
#include "../game/roads.h"
#include "../game/water.h"
#include "../game/player.h"
#include "../game/weapon.h"
#include "../lobby/cosmetics.h" // outfit look + emotes (lobby/match shared)
#include "../physics/physics.h"
#include "a11y_wiring.h" // localization/accessibility host glue

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include "../render/scene_renderer.h"
#include "../scene/scene.h"
#endif

namespace ne::app {

// Default map (config game.map). Relative to the game folder, which
// is the working directory when launched the documented way.
inline constexpr const char* kDefaultMapPath = "map_source/mp_lobby.map";

// One material's render geometry, world-space metres, Z-up.
// Indices are local to this surface (rebased from MapData).
struct MapRenderVertex {
    float pos[3] = {0, 0, 0};
    float normal[3] = {0, 0, 1};
    float uv[2] = {0, 0};
    float tangent[4] = {1, 0, 0, 1};
};
struct MapSurfaceMesh {
    std::string materialName;
    std::vector<MapRenderVertex> vertices;
    std::vector<uint32_t> indices;
    Bounds bounds{};
    Color color{0.6f, 0.6f, 0.6f, 1.0f}; // flat colour from the name
};

// LOD1..3 variant meshes for one surface (variants[lod-1];
// has[] false = no variant, renderer falls back to nearest lower).
struct MapSurfaceLods {
    MapSurfaceMesh variants[3];
    bool has[3] = {false, false, false};
    int VariantCount() const {
        return (has[0] ? 1 : 0) + (has[1] ? 1 : 0) + (has[2] ? 1 : 0);
    }
};

struct LoadedMap {
    std::shared_ptr<assets::MapData> data;
    std::vector<MapSurfaceMesh> surfaces;
    // Parallel to surfaces (same size when surfaces non-empty):
    // terrain chunk lodStep 2/4/8 rebuilds and prop/building
    // decimation variants, uploaded via SceneRenderer::addMeshLod.
    std::vector<MapSurfaceLods> surfaceLods;
    physics::World world;
    assets::MapData::Spawn spawn{};
    bool hasSpawn = false;
    std::string path; // resolved path / source name, for logging

    bool valid() const { return data != nullptr; }
};

// Flat colour for a Radiant material name: keyword palette first
// (brick/concrete/metal/wood/grass/sky...), deterministic hash tint
// otherwise so neighbouring materials never merge visually.
Color MapMaterialColor(const std::string& materialName);

// --- CoD4 asset name selection (portable, headless-testable) ------
// Retail MP viewmodel xmodels carry the _mp suffix (zone inventory
// on Charles's PC: viewmodel_beretta_mp, viewmodel_usp_mp,
// viewmodel_desert_eagle, ...), so exact candidates try the _mp
// name first, then the bare name. Catalog ids match game/weapon.h:
// 0 AR, 1 SMG, 2 sniper, 3 shotgun, 4 pistol.
inline std::vector<std::string> CodViewModelCandidates(int catalogId) {
    static const char* kCandidates[5][9] = {
        {"viewmodel_m4_mp", "viewmodel_m4", "viewmodel_m16a4_mp",
         "viewmodel_m16a4", "viewmodel_ak47_mp", "viewmodel_ak47",
         "viewmodel_g3_mp", "viewmodel_g3", nullptr},
        {"viewmodel_mp5_mp", "viewmodel_mp5", "viewmodel_p90_mp",
         "viewmodel_p90", "viewmodel_uzi_mp", "viewmodel_uzi",
         "viewmodel_ak74u_mp", "viewmodel_ak74u", nullptr},
        {"viewmodel_m40a3_mp", "viewmodel_m40a3",
         "viewmodel_remington700_mp", "viewmodel_remington700",
         "viewmodel_dragunov_mp", "viewmodel_dragunov",
         "viewmodel_barrett_mp", "viewmodel_barrett", nullptr},
        {"viewmodel_m1014_mp", "viewmodel_m1014",
         "viewmodel_winchester1200_mp", "viewmodel_winchester1200",
         "viewmodel_w1200_mp", "viewmodel_w1200", nullptr, nullptr,
         nullptr},
        {"viewmodel_beretta_mp", "viewmodel_beretta",
         "viewmodel_usp_mp", "viewmodel_usp", "viewmodel_colt1911_mp",
         "viewmodel_colt1911", "viewmodel_desert_eagle_mp",
         "viewmodel_desert_eagle", "viewmodel_deserteagle"},
    };
    std::vector<std::string> out;
    if (catalogId < 0 || catalogId >= 5) return out;
    for (const char* n : kCandidates[catalogId])
        if (n) out.emplace_back(n);
    return out;
}

// Gun keywords for the substring fallback, in preference order.
inline std::vector<std::string> CodViewModelKeywords(int catalogId) {
    static const char* kKeywords[5][5] = {
        {"m4", "m16a4", "ak47", "g3", nullptr},
        {"mp5", "p90", "uzi", "ak74u", nullptr},
        {"m40a3", "remington700", "dragunov", "barrett", nullptr},
        {"m1014", "winchester1200", "w1200", nullptr, nullptr},
        {"beretta", "usp", "colt1911", "desert_eagle", "deserteagle"},
    };
    std::vector<std::string> out;
    if (catalogId < 0 || catalogId >= 5) return out;
    for (const char* n : kKeywords[catalogId])
        if (n) out.emplace_back(n);
    return out;
}

namespace cod_name_detail {
inline std::string LowerName(std::string s) {
    for (char& c : s) c = (char)std::tolower((unsigned char)c);
    return s;
}
// Keyword as a whole name token: bounded by '_' or string ends, so
// "m4" does not match viewmodel_m40a3_mp and "wood" does not match
// woodland. Both arguments must already be lowercase.
inline bool HasToken(const std::string& name, const std::string& token) {
    if (token.empty()) return false;
    for (size_t pos = name.find(token); pos != std::string::npos;
         pos = name.find(token, pos + 1)) {
        bool leftOk = pos == 0 || name[pos - 1] == '_' ||
                      name[pos - 1] == '/';
        size_t end = pos + token.size();
        bool rightOk = end == name.size() || name[end] == '_' ||
                       name[end] == '/';
        if (leftOk && rightOk) return true;
    }
    return false;
}
} // namespace cod_name_detail

// Ordered viewmodel names to try for a catalog gun: exact retail
// candidates first, then variants actually present in the zones
// (availableNames = xmodel asset names) whose name carries a gun
// keyword token. Variants rank by keyword preference, plain before
// attachment/gold variants, _mp before bare, shorter before longer.
inline std::vector<std::string> RankCodViewModelNames(
    int catalogId, const std::vector<std::string>& availableNames) {
    std::vector<std::string> out = CodViewModelCandidates(catalogId);
    std::vector<std::string> keywords = CodViewModelKeywords(catalogId);
    struct Variant {
        std::string name;
        int keyword = 99;
        int penalty = 0;
        int notMp = 0;
    };
    std::vector<Variant> variants;
    for (const std::string& raw : availableNames) {
        std::string ln = cod_name_detail::LowerName(raw);
        if (ln.find("viewmodel") == std::string::npos &&
            ln.find("viewhands") == std::string::npos)
            continue;
        if (std::find(out.begin(), out.end(), raw) != out.end())
            continue;
        bool dup = false;
        for (const Variant& v : variants)
            if (v.name == raw) dup = true;
        if (dup) continue;
        int kw = 99;
        for (size_t i = 0; i < keywords.size(); ++i)
            if (cod_name_detail::HasToken(ln, keywords[i])) {
                kw = (int)i;
                break;
            }
        if (kw == 99) continue;
        Variant v;
        v.name = raw;
        v.keyword = kw;
        // Attachment/cosmetic variants only after the plain gun.
        for (const char* tag : {"silencer", "acog", "reflex", "gold",
                                "grenade", "grip", "camo"})
            if (ln.find(tag) != std::string::npos) v.penalty += 1;
        v.notMp = (ln.size() >= 3 &&
                   ln.compare(ln.size() - 3, 3, "_mp") == 0)
                      ? 0
                      : 1;
        variants.push_back(std::move(v));
    }
    std::sort(variants.begin(), variants.end(),
              [](const Variant& a, const Variant& b) {
                  if (a.keyword != b.keyword) return a.keyword < b.keyword;
                  if (a.penalty != b.penalty) return a.penalty < b.penalty;
                  if (a.notMp != b.notMp) return a.notMp < b.notMp;
                  if (a.name.size() != b.name.size())
                      return a.name.size() < b.name.size();
                  return a.name < b.name;
              });
    for (Variant& v : variants) out.push_back(std::move(v.name));
    return out;
}

// Ranked CoD4 material names for a procedural map keyword
// (terrain/grass, props/trunk -> "grass"/"wood"): zone materials
// carrying the keyword, with effect/decal materials excluded
// (gfx_*, bullethit, impact - those are bullet-hit decals, not
// surfaces) and mc/ world materials preferred. Whole-token keyword
// matches beat substring matches (wood over woodland), and
// character body/head materials are deprioritised for map use.
inline std::vector<std::string> CodMapMaterialFallbackCandidates(
    const std::string& keyword,
    const std::vector<std::string>& availableNames) {
    std::string kw = cod_name_detail::LowerName(keyword);
    struct Cand {
        std::string name;
        int token = 1;    // 0 = whole-token keyword match
        int mc = 1;       // 0 = mc/ world material
        int penalty = 0;  // character/decal-ish materials
    };
    std::vector<Cand> cands;
    if (kw.size() < 3) return {};
    for (const std::string& raw : availableNames) {
        std::string ln = cod_name_detail::LowerName(raw);
        if (ln.find(kw) == std::string::npos) continue;
        if (ln.find("gfx_") != std::string::npos ||
            ln.find("bullethit") != std::string::npos ||
            ln.find("impact") != std::string::npos)
            continue;
        bool dup = false;
        for (const Cand& c : cands)
            if (c.name == raw) dup = true;
        if (dup) continue;
        Cand c;
        c.name = raw;
        c.token = cod_name_detail::HasToken(ln, kw) ? 0 : 1;
        c.mc = ln.rfind("mc/", 0) == 0 ? 0 : 1;
        for (const char* tag : {"body", "head", "usmc", "sas_",
                                "opforce", "arab", "decal", "hud",
                                "viewmodel", "viewhands"})
            if (ln.find(tag) != std::string::npos) c.penalty += 1;
        cands.push_back(std::move(c));
    }
    std::sort(cands.begin(), cands.end(),
              [](const Cand& a, const Cand& b) {
                  if (a.token != b.token) return a.token < b.token;
                  if (a.mc != b.mc) return a.mc < b.mc;
                  if (a.penalty != b.penalty) return a.penalty < b.penalty;
                  if (a.name.size() != b.name.size())
                      return a.name.size() < b.name.size();
                  return a.name < b.name;
              });
    std::vector<std::string> out;
    for (Cand& c : cands) out.push_back(std::move(c.name));
    return out;
}

// Split cooked MapData into per-material meshes (sky brushes dropped:
// the renderer sky pass replaces them) + collision world + spawn.
// Spawn preference: mp_dm_spawn, mp_tdm_spawn*, info_player_*,
// anything with "spawn" in the classname, else map centre dropped
// onto the ground. Spawn height is snapped to the floor below it.
LoadedMap BuildLoadedMap(std::shared_ptr<assets::MapData> data,
                         std::string path);

// Cook .map text directly (tests, editor preview).
bool LoadMapText(const std::string& name, const std::string& text,
                 LoadedMap& out, std::string& error);

// Load from disk. Search order: path as given (cwd = game folder),
// exe dir, exe dir parent. Config game.map overrides the default.
bool LoadMapFile(const std::string& path, LoadedMap& out,
                 std::string& error);

// Per-frame input for the map session, already abstracted from
// platform::Input actions by the caller.
struct MapInput {
    float moveForward = 0.0f; // -1..1 (W/S + pad left Y)
    float moveRight = 0.0f;   // -1..1 (D/A + pad left X)
    float lookDX = 0.0f;      // raw mouse counts this frame
    float lookDY = 0.0f;
    float padLookX = 0.0f;    // -1..1 right stick, + = right
    float padLookY = 0.0f;    // -1..1 right stick, + = down (mouse DY sense)
    // Gamepad aim assist (accessibility.h): host sets usingGamepad
    // when a pad is connected and padAds while the left trigger is
    // the ADS source, so mouse ADS never snaps and mouse look
    // frames get no assist at all.
    bool usingGamepad = false;
    bool padAds = false;
    bool jump = false, sprint = false, crouch = false, prone = false;
    bool slide = false, leanLeft = false, leanRight = false;
    bool fire = false, ads = false, reload = false, interact = false;
    // Weapon edges. firePressed/reload are also edge-detected inside
    // the session from the held flags, so callers may leave them.
    bool firePressed = false;
    int weaponSlot = -1;       // 0/1/2 = keys 1/2/3, -1 = no switch
    bool cycleFireMode = false; // B: auto/semi/burst per def
    // Consumables (edge, caller-detected like weaponSlot):
    // 0 = key 4 throwable mode/cycle, 1 = key 5 heal, 2 = key 6
    // drink, 3 = key 7 repair kit (at a damaged vehicle).
    int consumableKey = -1;
    // In-match inventory (Tab): held flags, edges detected inside
    // the session. While open, movement/fire/look are suppressed
    // (the match keeps running around the player).
    bool inventoryToggle = false;  // Tab
    bool inventoryUp = false;      // Up / W
    bool inventoryDown = false;    // Down / S
    bool inventoryConfirm = false; // Enter / E: attach/swap/detach
    bool inventoryDrop = false;    // G: drop selected attachment
    bool vehicleToggle = false; // F: enter/exit vehicle, jump/deploy
    bool handbrake = false;     // Space while driving (drift)
    // Editor (F1) + environment keys. Edges are detected inside
    // the session from these held flags, like fire/reload.
    bool editorToggle = false;  // F1
    bool editorPlace = false;   // LMB while editing
    bool editorDelete = false;  // RMB / Delete while editing
    bool editorCycleKind = false;    // Tab
    int editorCycleVariant = 0;      // Q = -1, E = +1 (edge by caller)
    int editorRotate = 0;            // R = +1, Shift+R = -1 (edge)
    int editorScale = 0;             // X = +1, Z = -1 (edge)
    bool editorSave = false;    // F5
    bool editorLoad = false;    // F9
    bool editorBrush = false;   // Shift+LMB held: brush place
    bool editorUndo = false;    // Ctrl+Z
    bool editorRedo = false;    // Ctrl+Y
    bool editorDuplicate = false; // G: duplicate at aim
    bool editorPick = false;    // F: eyedropper nearest
    bool editorSnapCycle = false;      // B: grid snap cycle
    bool editorAngleSnapCycle = false; // N: angle snap cycle
    bool editorClear = false;   // Shift+Delete: clear all
    bool editorUp = false;      // Space while editing (fly up)
    bool editorDown = false;    // Ctrl while editing (fly down)
    bool weatherCycle = false;  // F2: clear/overcast/rain/storm/fog
    bool timeAdvance = false;   // F3: +1 hour
    bool emoteToggle = false;   // T: play/stop equipped emote (3rd person)
    bool pingPressed = false;   // middle mouse: context squad ping
    bool voicePushToTalk = false; // hold V: squad voice chat
    // Post-match flow (killcam/recap/results): held flags, edges
    // detected inside. Skip = ESC/click, confirm = Enter/click.
    bool postMatchSkip = false;
    bool postMatchConfirm = false;
    // Spectate (dead, squadmates up): held flags, edges detected
    // inside. Next = LMB/E, prev = Q, free-cam = F, view = C.
    // Free-cam flies with moveForward/moveRight/look + jump/crouch
    // (up/down) and sprint (boost).
    bool spectateNext = false;
    bool spectatePrev = false;
    bool spectateFreeCam = false;
    bool spectateView = false;
    // Replay theater playback: held flags, edges detected inside.
    // Pause = Space, seek = Left/Right, speed = Z/X, camera = C,
    // player cycle = Q/E, next death = N. Hold A/D (moveRight)
    // scrubs the timeline; in free-cam WASD flies instead.
    bool theaterPause = false;
    bool theaterSeekBack = false;
    bool theaterSeekForward = false;
    bool theaterSpeedDown = false;
    bool theaterSpeedUp = false;
    bool theaterCamera = false;
    bool theaterNextPlayer = false;
    bool theaterPrevPlayer = false;
    bool theaterNextDeath = false;
};

// Theater HUD timeline geometry (pixels from the viewport edges),
// shared by the draw path and the host's click-to-scrub handling.
inline constexpr float kTheaterTimelineMarginX = 80.0f;
inline constexpr float kTheaterTimelineBottom = 64.0f; // bar top from bottom
inline constexpr float kTheaterTimelineHeight = 10.0f;

// ---- weapons ---------------------------------------------------------------

inline constexpr int kWeaponSlots = 3; // carried guns (keys 1/2/3)
// Ground-loot catalog: 0 AR, 1 SMG, 2 sniper, 3 shotgun, 4 pistol,
// then mod weapons (SetMapModWeapons) from id 5 up. The cap keeps
// catalog ids inside the 6-bit weaponId field of the LAN input
// packet (net protocol v5). MapWeaponDef keeps the old slot
// meaning (the starting loadout is catalog 0/1/2 in slots 0/1/2).
inline constexpr int kWeaponCatalogCount = 5; // base guns only
inline constexpr int kMaxWeaponCatalogCount = 64;
int MapWeaponCatalogCount(); // base + registered mod guns
const game::WeaponDef& MapCatalogWeaponDef(int catalogId);
// Mod weapon override (mods/mods.h replaces=base.ar416 etc.):
// replaces the catalog def for the next match (stats/name; the
// procedural viewmodel stays the catalog gun's). Pass nullptr to
// clear. Host applies from the lobby Mods screen state; never
// call mid-match (held Weapon instances point at these defs).
void SetMapCatalogWeaponOverride(int catalogId,
                                 const game::WeaponDef* def);
void ClearMapCatalogWeaponOverrides();
// New mod guns (a .weapondef without replaces=base.*): registered
// in the order given (mod load order, so every LAN peer with the
// same mods assigns the same catalog ids - see mods/mod_sync.h),
// appended to the ground-loot pool ahead of the base guns so a
// mod gun actually shows up in a match, and drawn with a
// procedural viewmodel generated from their stats
// (BuildViewModelForDef). Melee/throwable defs are skipped (no
// fire model to loot); ids past the catalog cap are dropped.
// Returns how many registered. Replaces any previous set; call
// between matches only, like the overrides above.
struct ModCatalogWeapon {
    std::string id; // namespaced content id, e.g. "alpha.railgun"
    game::WeaponDef def;
};
int SetMapModWeapons(std::vector<ModCatalogWeapon> weapons);
void ClearMapModWeapons();
bool IsMapModWeapon(int catalogId);
// Catalog id for a mod content id, -1 when not registered.
int MapCatalogWeaponIdForModId(const std::string& modWeaponId);
// Mod content id for a catalog id, "" for base/out-of-range.
std::string MapCatalogWeaponModId(int catalogId);
// Ground-loot weapon order for a match: mod guns first (rotated
// by seed so a small loot count still rotates through a big mod
// list across matches), then the base catalog. StartMatch cycles
// this list for its weapon loot slots.
std::vector<int> MapLootWeaponPool(uint32_t seed);
int MapCatalogReserveAmmo(int catalogId);
// Base-catalog gunshot sound id (audio PlayGunshot 0..4) matching
// a catalog gun's class, so mod guns sound like their class.
int MapCatalogGunshotSoundId(int catalogId);
const game::WeaponDef& MapWeaponDef(int slot);
int MapWeaponReserveAmmo(int slot);

// One bullet impact: decal quad on the surface + fade-out.
struct ImpactMark {
    Vec3 point, normal{0, 0, 1};
    physics::Surface surface = physics::Surface::Concrete;
    float size = 0.09f;  // decal diameter, metres
    float age = 0.0f, life = 15.0f;
    float damage = 0.0f; // damage the round carried at the hit
};

// Procedural viewmodel geometry, gun-local space: +X forward,
// +Y left, +Z up, origin at the receiver. Parts are merged per
// material kind so the GPU draw is a handful of calls.
enum class ViewModelMaterial : uint8_t {
    Gunmetal, Polymer, Accent, Lens, Wood, Count
};
struct ViewModelPart {
    ViewModelMaterial material = ViewModelMaterial::Gunmetal;
    MapSurfaceMesh mesh;
};
struct ViewModel {
    std::vector<ViewModelPart> parts;
    Vec3 muzzleLocal{}; // barrel tip (flash light / flash mesh)
    Vec3 sightLocal{};  // sight line point (ADS alignment)
};
// Base gun by catalog id (iron sights, plain muzzle: optics and
// muzzle devices are attachment overlays, not baked in). Mod
// catalog ids build from their def's stats instead.
ViewModel BuildViewModel(int catalogId);
// Procedural viewmodel generated from a weapon def's stats, for
// mod guns with no authored model: class picks the archetype,
// rangeFull/muzzleVelocity stretch the barrel, magSize drops the
// magazine (box mag + bipod at LMG sizes), pellets/damage fatten
// the bore, adsZoom raises the sight line (a scope tube at 3x+),
// bolt/pump modes add their hardware, recoil bulks the stock.
// Deterministic: same def, same geometry, on every peer.
struct ViewModelMetrics {
    float muzzleX = 0.62f; // barrel tip, gun-local +X
    float sightZ = 0.115f; // sight line height
    float boreZ = 0.02f;   // barrel centre height
};
ViewModelMetrics ViewModelMetricsForDef(const game::WeaponDef& def);
// Sight/muzzle/bore for any catalog id (authored for base guns,
// stats-derived for mod guns); session pose + flash use these.
ViewModelMetrics MapCatalogViewModelMetrics(int catalogId);
ViewModel BuildViewModelForDef(const game::WeaponDef& def);
// Overlay geometry for one attachment on one catalog gun, same
// gun-local space; drawn over the base viewmodel / ground gun.
ViewModel BuildAttachmentModel(int catalogId, int attachmentId);
// Unit quad in XY facing +Z (impact decals), unit box (tracers).
MapSurfaceMesh BuildUnitQuad();
MapSurfaceMesh BuildUnitBox();
// Muzzle-flash star: cone + crossed fins along +X from the origin.
MapSurfaceMesh BuildMuzzleFlashMesh();

// ---- battle royale: bots / zone / loot -------------------------------------

struct MatchConfig {
    int botCount = 12;        // config game.bots (enemy bots)
    // Squad: bot squadmates filling the party of 4 in solo
    // (config game.squadBots, 0..3). LAN sets this 0 - the squad
    // is the human players in your net squad instead.
    int squadBotCount = 3;
    game::Formation squadFormation = game::Formation::Wedge;
    float squadSpacing = 4.5f; // formation scale, metres
    std::string playerName = "PLAYER"; // squad HUD / net name
    bool voiceTestTone = false; // config voice.testTone (stub mic)
    bool zoneEnabled = true;  // config game.zone
    int lootCount = 30;       // config game.loot (0 = no loot)
    int vehicleCount = 4;     // config game.vehicles (0 = none)
    int aircraftCount = 2;    // config game.aircraft (heli, plane,
                              // alternating; 0 = none)
    bool dropEnabled = true;  // config game.drop (large maps only)
    bool airdropsEnabled = true; // config game.airdrops
    float airdropFirstSec = 90.0f;   // config game.airdropFirst
    float airdropIntervalSec = 150.0f; // config game.airdropInterval
    bool killcamEnabled = true;  // config game.killcam
    // Spectate teammates after death (config game.spectate).
    bool spectateEnabled = true;
    // Replay theater: full-match recording saved at match end to
    // this folder (config game.replayDir; empty = host has not
    // enabled saving, e.g. headless tests). replayKeep prunes the
    // library to the newest N. Map/mode names stamp the file meta
    // (host fills them in EnterMap).
    std::string replayDir;
    int replayKeep = game::kReplayKeepDefault;
    std::string replayMapName;
    std::string replayMapPath; // .map to reload for theater ("" terrain)
    std::string replayModeName;
    float dropAltitude = 0.0f; // 0 = auto from zone radius
    float zoneWaitSec = 25.0f;    // first wait; decays per phase
    float zoneShrinkSec = 35.0f;  // first shrink; decays per phase
    int zonePhases = 5;
    uint32_t seed = 0xB07B07u;    // deterministic spawns/AI rolls
    // Terrain large-map overrides (game/terrain.h): when set, zone
    // centre/radius and bot/loot placement come from the island
    // layout instead of map bounds / RandomGroundPoint.
    bool hasZoneSeed = false;
    Vec3 zoneCenter{};
    float zoneRadius = 0.0f;
    std::vector<Vec3> spawnPoints; // bot spawns (land, spread)
    std::vector<Vec3> lootPoints;  // outdoor crate positions
    // Procedural towns (game/buildings.h, config game.buildings):
    // indoor crate positions (StartMatch puts ~60% of loot here,
    // spread across buildings) + minimap town/building markers.
    std::vector<Vec3> buildingLootPoints;
    std::vector<game::MinimapMarker> minimapMarkers;
    // Roads/bridges (game/roads.h) + water (game/water.h):
    // minimap road lines, shoreline boat spawns, water level for
    // swimming/boats. hasWater = terrain island (authored .map
    // rooms stay dry unless a config sets it up).
    std::vector<game::MinimapLine> minimapRoadLines;
    std::vector<game::BoatSpawn> boatSpawns;
    bool hasWater = false;
    float waterLevel = 0.0f;
    int boatCount = 4; // config game.boats (0 = none)
    // Day/night + weather + editor layout (config game.timeOfDay /
    // game.dayLength / game.weather / game.editorLayout).
    float timeOfDay = 10.5f;     // start hour 0..24
    float dayLengthSec = 1200.0f; // seconds per 24 h (0 = frozen)
    game::WeatherKind weather = game::WeatherKind::Clear;
    // Bot difficulty + training range + damage numbers
    // (game/training.h; config game.botSkill / game.training /
    // game.damageNumbers, or the lobby PLAY selection).
    game::BotSkill botSkill = game::BotSkill::Regular;
    bool damageNumbers = true;
    // Arcade mode (PLAY TDM/Domination/Gun Game/Infection, or
    // config game.mode). BattleRoyale = the original match;
    // anything else runs game/modes.h instead of zone/loot/drop
    // and builds its roster from modeConfig (botCount and
    // squadBotCount are ignored, loot/vehicles/drop forced off).
    game::ModeKind mode = game::ModeKind::BattleRoyale;
    game::ModeConfig modeConfig;
    // Horde (mode == Horde): wave/shop tuning (config game.horde*).
    game::HordeConfig hordeConfig;
    // Co-op campaign (config game.coop): host runs the mission
    // for the LAN party instead of solo.
    bool coopCampaign = false;
    game::CoopConfig coopConfig;
    game::TrainingConfig training; // enabled = firing-range match
    std::string editorLayoutPath = "editor_layout.txt";
    bool editorAutoLoad = true; // apply saved layout on Spawn
    // Terrain identity of the loaded island (host fills from the
    // PLAY map preset + seed): stamped into editor layouts so a
    // layout saved on Vikendi seed 1917 says so, and loading it
    // on another island warns instead of silently misplacing.
    std::string mapPresetId;    // erangel/miramar/vikendi/...
    std::string biomeName;      // temperate/snow/desert, "" map
    uint32_t terrainSeed = 0;   // effective island seed
};

enum class BotState : uint8_t {
    Patrol, Combat, Dead,
    Follow, // squad bot: formation follow
    Revive, // going to / channeling a revive
    Downed, // bleeding out, waiting for a teammate
};

struct Bot {
    uint32_t id = 0;     // gamemode player id (player is 0)
    uint32_t entity = 0; // physics entity (player is 1, bots 100+)
    std::string name;
    Vec3 position;       // feet
    Vec3 velocity;
    float yawDeg = 0.0f;
    float health = 100.0f, armor = 0.0f; // armor = gear durability total
    game::ArmorSet gear;        // vest + helmet levels (consumables.h)
    game::BlindState blind;     // flashbang blind timer
    Vec3 knockback;             // explosion impulse, decays in TickBot
    float burnAccum = 0.0f;     // molotov damage banked toward a chunk
    float burnRemaining = 0.0f; // still burning after leaving the fire
    uint32_t burnOwnerId = 0xFFFFFFFFu;
    bool alive = true;
    BotState state = BotState::Patrol;
    // Squad: player squad is 0 (player slot 0, squad bots 1..3);
    // enemy bots group into squads of 4 (1, 2, ...). Downed bots
    // bleed out and can be revived by a squadmate.
    int squadId = -1;
    int squadSlot = -1;
    bool isSquadmate = false; // in the player's squad
    // Arcade modes: team mirrors ModeMatch (TDM/Dom 0|1, Gun Game
    // unique, Infection 0 survivor / 1 infected). Teammates are
    // NOT isSquadmate (no formation follow - they play objective).
    int team = -1;
    bool infected = false;
    // Story campaign hostile (guard / wave / ambush): own squad id
    // (dies outright, no downed/revive), hunts the player or the
    // escort/defend entity, never other campaign bots.
    bool campaign = false;
    bool elite = false;      // tougher campaign bot (wave elites)
    Vec3 campaignAnchor{};   // guard post / wave spawn anchor
    bool campaignLeashed = false; // objective guards hold the anchor
    float spawnGraceTimer = 0.0f; // no acquire/fire right after spawn
    // Horde wave bot (also campaign=true so AI treats it as a
    // hostile that never fights its own wave).
    bool horde = false;
    game::HordeEnemyKind hordeKind = game::HordeEnemyKind::Grunt;
    float hordeDamageMul = 1.0f; // kind x wave scaling
    float maxHealth = 100.0f; // health-bar denominator
    float meleeCooldown = 0.0f; // infected / knife-bot swing gate
    bool downed = false;
    float bleedoutRemaining = 0.0f;
    uint32_t downedById = 0xFFFFFFFFu; // kill credit on bleedout
    uint32_t reviveTargetId = 0xFFFFFFFFu; // enemy-bot revive AI
    float reviveProgress = 0.0f;
    Vec3 squadOrderTarget;   // ping order destination
    float squadOrderTimer = 0.0f; // >0 = obeying a ping order
    game::Weapon weapon; // AR-416 def, own mag/reserve
    game::BotSkill skill = game::BotSkill::Regular; // difficulty
    // AI timers / memory.
    Vec3 moveTarget;
    float repathTimer = 0.0f, strafeTimer = 0.0f, strafeDir = 1.0f;
    float reactionTimer = 0.0f;  // delay before first shot on acquire
    float loseTimer = 0.0f;      // time since last LOS on the player
    Vec3 lastKnownPlayer;
    uint32_t targetId = 0xFFFFFFFFu; // 0 = player, else bot id
    float burstTimer = 0.0f;     // >0 = trigger held this burst
    float pauseTimer = 0.0f;     // between bursts
    float muzzleFlash = 0.0f;    // seconds of flash remaining
    float hitFlash = 0.0f;       // red flash after taking damage
    float walkPhase = 0.0f;      // mannequin bob/swing phase
    // Cosmetics: deterministic outfit + signature emote (played
    // after a kill and on patrol pauses; combat cancels it).
    engine::lobby::CosmeticLook look;
    engine::lobby::EmoteState emote;
    float emoteCooldown = 0.0f;
    float deathTime = 0.0f;      // seconds since death (fall + sink)
    uint32_t shotsFired = 0;
    bool grounded = false;
    float vehicleHitCooldown = 0.0f; // run-over damage gate

    Vec3 Eye() const { return position + Vec3{0, 0, 1.62f}; }
    Vec3 Chest() const { return position + Vec3{0, 0, 1.25f}; }
    physics::Capsule BodyCapsule() const {
        return {position + Vec3{0, 0, 0.35f},
                position + Vec3{0, 0, 1.43f}, 0.35f};
    }
    physics::Capsule HeadCapsule() const {
        return {position + Vec3{0, 0, 1.58f},
                position + Vec3{0, 0, 1.68f}, 0.21f};
    }
};

enum class LootKind : uint8_t {
    Ammo, Health, Armor, Weapon, Attachment, // Health/Armor: legacy
    Throwable, HealItem, Gear,               // consumables.h items
    RepairKit                                // vehicle_damage.h kit
};

struct LootPickup {
    uint32_t id = 0;
    LootKind kind = LootKind::Ammo;
    game::AmmoType ammo = game::AmmoType::Medium; // Ammo/Weapon kind
    int amount = 30;      // rounds / health points / armor points
    Vec3 position;        // crate centre base (ground)
    bool taken = false;
    bool fromAirdrop = false; // crate loot (HUD/minimap highlight)
    uint32_t editorId = 0; // editor-placed loot (0 = match loot)
    float bobPhase = 0.0f;
    std::string label;    // "AMMO 5.56 x60" style, for the prompt
    // Weapon kind: the dropped gun exactly as it was carried.
    int weaponId = -1;    // catalog id
    int mag = 0, reserve = 0;
    int attachments[size_t(game::AttachSlot::Count)];
    float yawDeg = 0.0f;  // ground gun heading
    // Attachment kind: catalog attachment id.
    int attachmentId = -1;
    // Throwable / HealItem kinds: game::ThrowableKind / HealKind
    // value; amount = stack count.
    int throwableKind = -1;
    int healKind = -1;
    // Gear kind: game::GearSlot value + level 1..3 + durability.
    int gearSlot = -1;
    int gearLevel = 0;
    float gearDurability = 0.0f;
    // Story campaign collect item (recorder / charges / caches):
    // pickup feeds CampaignRun::NotifyCollect scoped to main or
    // optional, tagged with the objective it belongs to so a
    // checkpoint respawn can respawn exactly that set.
    bool campaignItem = false;
    bool campaignOptional = false;
    std::string campaignObjectiveId;
    LootPickup() {
        for (int& a : attachments) a = -1;
    }
};

// One row of the Tab inventory list: a backpack attachment, or an
// attachment equipped on the held gun (Enter detaches it).
struct InventoryEntry {
    int attachmentId = -1;
    int backpackIndex = -1; // >=0: backpack row
    int attachSlot = -1;    // >=0: equipped on held gun, this slot
    std::string label;
};

// Procedural mannequin (boxes: legs/torso/vest/arms+rifle/head/
// helmet/backpack), feet at origin, facing +X, ~1.78 m tall.
// Parts merged per material kind like the viewmodel.
enum class BotMaterial : uint8_t {
    Uniform, Vest, Skin, Helmet, Gun, HitFlash,
    Legs, Backpack, Accent, Count
};
// Articulated mannequin pieces: arms/legs rotate about their pivot
// (shoulder/hip) for walk swing and emotes; the gun hides while
// emoting. Geometry for pivoted parts is relative to the pivot.
enum class BotPartKind : uint8_t {
    Body, ArmL, ArmR, Legs, Gun, Outfit, Helmet, Backpack
};
struct BotPart {
    BotMaterial material = BotMaterial::Uniform;
    BotPartKind kind = BotPartKind::Body;
    Vec3 pivot{}; // shoulder/hip point in mannequin space
    MapSurfaceMesh mesh;
};
// Procedural mannequin in the given outfit: helmet/backpack/outfit
// style variants change the parts, colours are applied at draw time
// from the look (one mesh set serves every outfit; styles are baked
// per style index, so the GPU side uploads each style once).
std::vector<BotPart> BuildBotMesh(const engine::lobby::CosmeticLook& look);
std::vector<BotPart> BuildBotMesh(); // default olive outfit
// Open unit cylinder (radius 1, height 1, base at origin): zone wall.
MapSurfaceMesh BuildZoneCylinder(int segments = 64);
// Loot crate box (0.55 m) with lid + stripe, base at origin.
MapSurfaceMesh BuildLootCrate();

// Procedural buggy/jeep (tub, hood, roll cage, seats, dash,
// lights, spare), origin at chassis centre (ride height above
// ground), nose +X. Wheels are separate so they steer/spin.
enum class VehicleMaterial : uint8_t {
    Body, Frame, Tire, Seat, Glass, Light, Accent, Count
};
struct VehiclePart {
    VehicleMaterial material = VehicleMaterial::Body;
    MapSurfaceMesh mesh;
};
std::vector<VehiclePart> BuildBuggyMesh();
// One wheel (tire + hub + spokes), axle along Y, centre origin.
MapSurfaceMesh BuildWheelMesh();
// Procedural speedboat (tapered V hull, console, seats, outboard),
// origin at the waterline centre, bow +X. Reuses VehicleMaterial.
std::vector<VehiclePart> BuildBoatMesh();
// Parachute canopy (orange/white panels) + lines converging to a
// harness point at the origin; canopy rim ~3.1 m above origin.
enum class ChuteMaterial : uint8_t { CanopyA, CanopyB, Lines, Count };
struct ChutePart {
    ChuteMaterial material = ChuteMaterial::CanopyA;
    MapSurfaceMesh mesh;
};
std::vector<ChutePart> BuildParachuteMesh();
// Cargo plane for the drop (fuselage/wings/tail/props), nose +X,
// origin at fuselage centre. ~26 m long, 30 m span.
enum class PlaneMaterial : uint8_t { Body, Accent, Dark, Count };
struct PlanePart {
    PlaneMaterial material = PlaneMaterial::Body;
    MapSurfaceMesh mesh;
};
std::vector<PlanePart> BuildPlaneMesh();
// Flyable helicopter (fuselage, tail boom, skids, glass) and
// light plane (fuselage, high wing, tail, gear), nose +X, origin
// at hull centre (clearance above ground parked). Rotors/props
// are separate meshes so they spin: main rotor disc + blades in
// the XY plane at origin, tail rotor in the XZ plane, plane prop
// in the YZ plane. Reuse VehicleMaterial.
std::vector<VehiclePart> BuildHelicopterMesh();
std::vector<VehiclePart> BuildLightPlaneMesh();
MapSurfaceMesh BuildMainRotorMesh(float radius);
MapSurfaceMesh BuildTailRotorMesh();
MapSurfaceMesh BuildPropMesh(float radius);

// One-shot sound cues emitted by the simulation; the app drains
// them each frame into the audio engine (synth bank + mixer). The
// session itself stays audio-free and headless-testable.
enum class SoundEventType : uint8_t {
    Gunshot,     // weaponSlot = catalog id; local = held gun
    Reload,
    DryFire,
    WeaponSwitch,
    Hitmarker,   // local player's round landed on a character
    Hurt,        // local player took damage
    Footstep,    // local player stride (position = feet)
    BotFootstep, // positional, quieter
    ZoneWarning, // zone started shrinking / player outside tick
    Pickup,
    Death,       // a character died at position
    VehicleEnter,
    VehicleExit,
    VehicleCrash,
    PlaneJump,
    ChuteDeploy,
    Landing,
    Thunder,     // storm lightning strike (position = player)
    Ping,        // squad ping placed (local or teammate)
    Downed,      // a squad member went down
    Revive,      // a squad member got back up
    Airdrop,     // plane inbound (quiet) / crate landed (loud)
    Explosion,   // frag detonation (positional, loud)
    FlashPop,    // flashbang pop
    SmokePop,    // smoke grenade starts venting
    FireIgnite,  // molotov breaks / fire zone starts
    ThrowItem,   // throwable leaves the hand (whoosh)
    Bounce,      // throwable body hits a surface (quiet tick)
    HealUse,     // heal channel starts / completes (pitch differs)
    DrinkUse,    // energy drink channel
    VehicleFire, // a hull caught fire (positional crackle cue)
    RepairUse,   // repair channel starts / completes
};
struct SoundEvent {
    SoundEventType type = SoundEventType::Gunshot;
    Vec3 position;
    int weaponSlot = 0;
    bool local = true; // local player (non-positional, full volume)
    float volume = 1.0f;
    float pitch = 1.0f;
};

// LAN remote player (net/session.h EntityState, app-converted):
// rendered as a mannequin like bots, hitbox entity 10000+id.
struct RemotePlayer {
    uint32_t id = 0;
    std::string name;
    Vec3 position; // feet
    float yawDeg = 0.0f, pitchDeg = 0.0f;
    float health = 100.0f;
    bool alive = true;
    bool downed = false;
    int squadId = -1;   // net squad; == local squad = teammate
    int squadSlot = 7;  // 0..3 in-squad number/colour
    uint16_t weaponId = 0;
    float walkPhase = 0.0f; // advanced by SetRemotePlayers movement
    // Outfit/emote: deterministic from id until the net layer
    // replicates real cosmetics.
    engine::lobby::CosmeticLook look;
    engine::lobby::EmoteState emote;
};

// Attacker-id space for LAN remote players in DamageBot/KillBot
// (0 = local player, 1.. = local bot ids, this + net player id =
// a joiner). StatsFor treats >= 100000 as untracked, so remote
// kill credit never resizes the local stats table; horde/co-op
// payout resolves the net id back out of the sentinel.
inline constexpr uint32_t kRemoteAttackerBase = 100000u;
inline bool IsRemoteAttacker(uint32_t id) {
    return id >= kRemoteAttackerBase && id < kRemoteAttackerBase + 4096u;
}

// One host bot body for LAN replication (protocol v7): the lobby
// converts these to net::EntityState (kind=Bot) for
// NetServer::SetBotEntities. `key` is the stable host bot id;
// the server maps it to a wire id. Dead bots are exported for a
// few seconds so joiners see the death fall, then dropped.
struct BotBody {
    uint32_t key = 0;
    Vec3 position; // feet
    Vec3 velocity;
    float yawDeg = 0.0f, pitchDeg = 0.0f;
    float health = 100.0f, maxHealth = 100.0f;
    bool alive = true;
    bool downed = false;
    uint16_t weaponId = 0;
    int squadId = 0, squadSlot = 7;
    uint8_t subKind = 0; // HordeEnemyKind for horde bots
    uint8_t flags = 0;   // net kEntityFlag* bits
};

// LAN replicated bot body on a joiner (interpolated snapshot
// state, app-converted): rendered like a local bot (mannequin,
// health bar, death fall + sink), hitbox entity 30000+id, local
// rounds forward to the host via onRemoteBotHit. No AI here:
// the host simulates the real bot.
struct RemoteBot {
    uint32_t id = 0; // bot wire id (>= net kBotEntityIdBase)
    Vec3 position;   // feet
    float yawDeg = 0.0f, pitchDeg = 0.0f;
    float health = 100.0f, maxHealth = 100.0f;
    bool alive = true;
    bool downed = false;
    uint16_t weaponId = 0;
    int squadId = -1, squadSlot = 7;
    uint8_t subKind = 0;
    uint8_t flags = 0;
    float walkPhase = 0.0f;  // advanced by SetRemoteBots movement
    float deathTime = 0.0f;  // seconds since alive flipped false
    float hitFlash = 0.0f;   // health dropped since last update
    engine::lobby::CosmeticLook look;
    bool Elite() const { return (flags & 1) != 0; }
    bool Squadmate() const { return (flags & 2) != 0; }
    float HealthFrac01() const {
        return maxHealth > 0.0f
                   ? Clamp(health / maxHealth, 0.0f, 1.0f)
                   : 0.0f;
    }
};

class MapSession {
public:
    LoadedMap map;
    game::PlayerController player;
    MatchConfig match;
    float fovYDeg = 75.0f; // hip-fire vertical FOV
    float mouseSensitivityDeg = 0.11f; // degrees per raw count
    bool invertMouseX = false;         // input.invertX
    bool invertMouseY = false;         // input.invertY
    float padSensitivityDeg = 140.0f;  // degrees/sec at full stick
    // Localization/accessibility mirror (host owns the master in
    // lobby_app; ApplyAccessibility copies settings/language/remap
    // in, preserving the live subtitle queue). HUD strings, the
    // colorblind palette, sound captions and pad aim assist all
    // read from here.
    A11yHost a11y;
    void ApplyAccessibility(const A11yHost& host) {
        a11y.settings = host.settings;
        a11y.loc = host.loc;
        a11y.remap = host.remap;
        a11y.ApplySettings(); // sync language + subtitle options
    }
    const Localizer& Loc() const { return a11y.loc; }
    accessibility::HudPalette Palette() const { return a11y.Palette(); }
    // Caption one drained sound-event batch (the same batch the
    // host plays through the mixer). Listener = camera eye/yaw.
    int CaptionSoundEvents(const std::vector<SoundEvent>& events) {
        return a11y.CaptionEvents(events, CameraEye(),
                                  CameraYawDeg());
    }
    std::vector<std::string> SubtitleLines() const {
        return a11y.SubtitleLines();
    }
    // Last frame's aim-assist result (tests / HUD debug).
    const accessibility::AimAssistResult& LastAimAssist() const {
        return lastAimAssist_;
    }

    MapSession() { ResetLoadout(); }

    bool loaded() const { return map.valid(); }
    // (Re)spawn at the map spawn point, fresh loadout/ammo. No-op
    // without a map.
    void Spawn();
    // Advance: mouse/pad look, fixed-step (60 Hz) player movement
    // against the collision world, then weapons (ADS blend, switch,
    // reload, fire, projectile stepping, impact ageing). dt is
    // clamped so a hitch never tunnels the capsule through a wall.
    void Tick(const MapInput& input, float dt);

    Vec3 Eye() const { return player.s.Eye(player.cfg); }
    float YawDeg() const { return player.s.yawDeg; }
    float PitchDeg() const { return player.s.pitchDeg; }

    // ---- weapons ----------------------------------------------------
    const game::Weapon& CurrentWeapon() const {
        return weapons_[weaponIndex_];
    }
    int WeaponIndex() const { return weaponIndex_; }
    void SwitchWeapon(int slot);
    const game::Weapon& WeaponAt(int slot) const {
        return weapons_[slot < 0 ? 0
                        : slot >= kWeaponSlots ? kWeaponSlots - 1 : slot];
    }
    int WeaponIdAt(int slot) const {
        return weaponIds_[slot < 0 ? 0
                          : slot >= kWeaponSlots ? kWeaponSlots - 1 : slot];
    }
    int CurrentWeaponId() const { return weaponIds_[weaponIndex_]; }
    // ---- attachments + Tab inventory --------------------------------
    bool InventoryOpen() const { return inventoryOpen_; }
    void CloseInventory() { inventoryOpen_ = false; }
    const std::vector<int>& Backpack() const { return backpack_; }
    int InventoryCursor() const { return inventoryCursor_; }
    std::vector<InventoryEntry> InventoryEntries() const;
    int AmmoPool(game::AmmoType type) const {
        return ammoPool_[size_t(type)];
    }
    // Attach backpack item to a carried gun (swap: the replaced
    // attachment takes its backpack place). False = does not fit.
    bool AttachFromBackpack(int backpackIndex, int weaponSlot);
    bool DetachToBackpack(int weaponSlot, game::AttachSlot slot);
    bool DropBackpackAttachment(int backpackIndex); // to the ground
    bool GiveAttachment(int attachmentId); // into backpack (loot)
    // Ground loot spawns (match setup, bot deaths, tests/tools).
    void DropGroundWeapon(Vec3 at, int catalogId, int mag, int reserve,
                          const int* attachments = nullptr);
    void DropGroundAttachment(Vec3 at, int attachmentId);
    // Pick up / swap with the nearest loot (E, and F for weapons).
    bool PickupNearbyLoot();
    float AdsBlend() const { return adsBlend_; } // 0 hip .. 1 ADS
    // FOV after ADS zoom (sniper scope divides by def adsZoom).
    float CurrentFovYDeg() const;
    float SpreadDeg() const;
    float MuzzleFlash01() const; // 1 at the shot, decays to 0
    float ViewKick() const { return viewKick_; }
    float HitmarkerTimer() const { return hitmarker_; }
    float ReloadProgress01() const; // 0 just started .. 1 done
    float DrawProgress01() const;   // weapon raise after switch/spawn
    const std::vector<ImpactMark>& Impacts() const { return impacts_; }
    const std::vector<game::Projectile>& Projectiles() const {
        return projectiles_;
    }
    uint32_t ShotsFired() const { return shotsFired_; }
    uint32_t HitsLanded() const { return hitsLanded_; }
    float LastHitDamage() const { return lastHitDamage_; }
    // Viewmodel pose (Z-up world matrix, row-vector) + muzzle point.
    Mat4 ViewModelWorld() const;
    Vec3 MuzzleWorld() const;

    // ---- battle royale ------------------------------------------------
    const std::vector<Bot>& Bots() const { return bots_; }
    std::vector<Bot>& Bots() { return bots_; } // host/tests
    const std::vector<LootPickup>& Loot() const { return loot_; }
    // Firing range + floating damage numbers (game/training.h).
    const game::TrainingRange& Training() const { return training_; }
    game::TrainingRange& Training() { return training_; }
    bool TrainingActive() const { return training_.Enabled(); }
    const game::DamageNumberSystem& DamageNumbers() const {
        return damageNumbers_;
    }
    // Town/building markers for the minimap HUD.
    const std::vector<game::MinimapMarker>& MinimapMarkers() const {
        return match.minimapMarkers;
    }
    const game::BattleRoyale& Match() const { return br_; }
    // Arcade mode state (game/modes.h); inactive in BR/training.
    bool ModeActive() const { return mode_.Active(); }
    const game::ModeMatch& Mode() const { return mode_; }
    std::vector<std::string> ModeHudLines() const {
        return mode_.HudLines(0);
    }
    std::vector<std::string> ModeScoreboardLines() const {
        return mode_.ScoreboardLines(0);
    }
    // Local player has no gun right now (infected / Gun Game
    // knife rung): LMB is a melee swing, viewmodel hidden.
    bool PlayerMeleeOnly() const {
        return mode_.Active() && mode_.MeleeOnly(0);
    }
    int PlayersAlive() const { return br_.playersAlive; }
    int Kills() const { return kills_; }
    float PlayerArmor() const { return playerGear_.TotalDurability(); }
    // ---- consumables + gear (game/consumables.h) -------------------
    const game::ConsumableInventory& Consumables() const {
        return consumables_;
    }
    const game::ArmorSet& PlayerGear() const { return playerGear_; }
    const game::ThrowableSystem& Throwables() const {
        return throwables_;
    }
    bool ThrowableMode() const { return throwableMode_; }
    game::ThrowableKind SelectedThrowable() const {
        return selectedThrowable_;
    }
    float ThrowCharge01() const { return throwCharge_; }
    float ThrowCookSec() const { return throwCook_; }
    // Ballistic preview points for the HUD arc (throwable mode).
    std::vector<Vec3> ThrowArcPoints() const;
    bool UsingConsumable() const { return useChannel_.active; }
    game::HealKind UsingKind() const { return useChannel_.kind; }
    float UseProgress01() const { return useChannel_.Progress01(); }
    float UseRemaining() const { return useChannel_.Remaining(); }
    game::UsePose ConsumablePose() const;
    float BoostPoints() const { return boost_.points; }
    float Boost01() const { return boost_.Fraction01(); }
    float PlayerBlind01() const { return playerBlind_.Intensity01(); }
    float PlayerSmokeDensity01() const {
        return throwables_.SmokeDensityAt(Eye());
    }
    // Test/tool + loot entry points.
    int GiveThrowable(game::ThrowableKind kind, int count) {
        return consumables_.AddThrowable(kind, count);
    }
    int GiveHeal(game::HealKind kind, int count) {
        return consumables_.AddHeal(kind, count);
    }
    int GiveRepairKit(int count) {
        return consumables_.AddRepairKit(count);
    }
    void DropGroundRepairKit(Vec3 at, int count);
    // Key 7: start repairing the nearest damaged rideable in
    // range (buggy/boat/aircraft). False = nothing to repair /
    // no kit. Channel cancels on move/fire/damage/range loss.
    bool PressRepairKey();
    bool Repairing() const { return repairChannel_.active; }
    float RepairProgress01() const {
        return repairChannel_.Progress01();
    }
    void CancelRepair(const char* why = "");
    bool EquipGear(const game::GearPiece& piece, bool force = false);
    void DropGroundThrowable(Vec3 at, game::ThrowableKind kind,
                             int count);
    void DropGroundHeal(Vec3 at, game::HealKind kind, int count);
    void DropGroundGear(Vec3 at, const game::GearPiece& piece);
    // Key 4 / 5 / 6 actions (also driven from MapInput in Tick).
    bool PressThrowableKey();
    bool PressHealKey();
    bool PressDrinkKey();
    bool StartHealUse(game::HealKind kind);
    void CancelConsumableUse(const char* why = "");
    // Throw the selected throwable now (LMB release / RMB underhand).
    bool ThrowSelected(float charge01, bool underhand = false);
    bool MatchOver() const { return matchOver_; }
    int Placement() const { return placement_; } // 0 = still playing
    float MatchTime() const { return matchTime_; }
    // ---- post-match: killcam / recap / results --------------------
    const game::PostMatchFlow& PostMatch() const { return postMatch_; }
    const game::MatchResults& Results() const {
        return postMatch_.results;
    }
    const game::ReplayRecorder& Replay() const { return replay_; }
    // ---- spectate (dead, squadmates up) ----------------------------
    bool Spectating() const { return spectate_.Active(); }
    const game::SpectateController& Spectate() const { return spectate_; }
    // Name/health of the teammate being watched ("" in free-cam).
    std::string SpectateTargetName() const;
    // ---- replay theater playback -----------------------------------
    bool TheaterActive() const { return theaterActive_; }
    const game::TheaterPlayer& Theater() const { return theater_; }
    // Enter theater mode on the loaded map: bots/player are posed
    // from the recording, match simulation pauses. ESC (host) or
    // EndTheater() leaves; the next Spawn() starts a fresh match.
    void BeginTheater(game::ReplayFile file);
    void EndTheater();
    // Click-to-scrub on the HUD timeline (0..1 across the bar).
    void TheaterSeek01(float frac) {
        if (theaterActive_) {
            theater_.Seek01(frac);
            PoseTheaterFrame();
        }
    }
    // Path of the replay saved for this match ("" = none yet).
    const std::string& SavedReplayPath() const {
        return savedReplayPath_;
    }
    // ---- story campaign host (game/campaign.h) --------------------
    // The escortee as a world entity (truck or person). Position
    // is ground-snapped; healthFrac/waiting mirror the run state.
    struct CampaignEscortEntity {
        bool active = false;
        bool vehicle = false; // medic truck (buggy mesh) vs person
        bool waiting = false; // player too far: holding position
        Vec3 position{};
        float yawDeg = 0.0f;
        float healthFrac = 1.0f;
        float walkPhase = 0.0f;
        std::string label;
    };
    // One-shot mission result for the lobby: success pays through
    // Lobby::completeCampaignMission(missionId, difficulty, stats,
    // optionalBonusBp); failure just shows message. Consumed once.
    struct CampaignOutcome {
        bool success = false;
        std::string missionId;
        std::string message; // failure reason / completion line
        game::Difficulty difficulty = game::Difficulty::Regular;
        game::MissionStats stats;
        int optionalBonusBp = 0;
    };
    // Begin a mission in the loaded map (call after Spawn, with a
    // campaign MatchConfig: no BR bots/squad/zone/drop). Objective
    // positions are ground/land-snapped, the player starts facing
    // the first objective, guards/collect items/escort/defend
    // entities spawn as objectives start, waves spawn from
    // CampaignRun events. False = no map / empty mission.
    bool StartCampaign(const game::MissionDef& def,
                       game::Difficulty difficulty);
    // ESC quit: fail the run as abandoned (outcome ready, no pay).
    void AbandonCampaign();
    bool CampaignActive() const { return campaignActive_; }
    bool CampaignFinished() const { return campaignOutcomeReady_; }
    // Take the finished outcome exactly once (lobby reward path).
    bool ConsumeCampaignOutcome(CampaignOutcome& out);
    const game::CampaignRun& Campaign() const { return campaignRun_; }
    game::HudState CampaignHud() const {
        return campaignRun_.BuildHud(player.s.position);
    }
    const CampaignEscortEntity& CampaignEscort() const {
        return campaignEscort_;
    }
    bool CampaignDefendActive() const { return campaignDefendActive_; }
    Vec3 CampaignDefendPos() const { return campaignDefendPos_; }
    // Centre-screen banner (objective/wave/checkpoint), "" = none.
    std::string CampaignBanner() const {
        return campaignBannerTimer_ > 0.0f ? campaignBanner_
                                           : std::string();
    }
    // Player is in hold-E range of an Interact objective.
    bool CampaignInteractPrompt() const;
    // Seconds of post-respawn spawn protection left (0 = none);
    // hostile damage is ignored while this is > 0.
    float CampaignSpawnProtection() const {
        return campaignSpawnProtectionTimer_;
    }
    // Host/test damage into the escort/defend entity (bot fire
    // routes here through ApplyHit; friendly fire is ignored).
    void DamageCampaignEscort(float amount) {
        if (campaignActive_) {
            if (coopActive_) coopRun_.DamageEscort(amount);
            else campaignRun_.DamageEscort(amount);
        }
    }
    void DamageCampaignDefend(float amount) {
        if (campaignActive_) {
            if (coopActive_) coopRun_.DamageDefendPoint(amount);
            else campaignRun_.DamageDefendPoint(amount);
        }
    }
    // ---- co-op campaign (game/coop.h, host-authoritative) -------
    // Like StartCampaign, but the mission is shared with the LAN
    // party: CoopCampaign owns the run (campaignRun_ mirrors it
    // for HUD/bot code), joiners spawn in via CoopJoin(), and
    // SerializeCoopSnapshot() is broadcast as net mode state.
    bool StartCoopCampaign(const game::MissionDef& def,
                           game::Difficulty difficulty,
                           uint32_t hostId);
    bool CoopActive() const { return coopActive_; }
    const game::CoopCampaign& Coop() const { return coopRun_; }
    uint32_t CoopLocalId() const { return coopLocalId_; }
    game::CoopJoinResult CoopJoin(uint32_t id,
                                  const std::string& name);
    void CoopLeave(uint32_t id);
    std::string SerializeCoopSnapshot() const {
        return coopActive_ ? coopRun_.SerializeSnapshot()
                           : std::string();
    }
    // Joiner mirror: host snapshot text -> shared objective HUD.
    bool ApplyCoopSnapshotText(const std::string& text);
    bool CoopMirrorActive() const { return coopMirrorActive_; }
    const game::CoopSnapshot& CoopMirror() const {
        return coopMirror_;
    }
    // ---- horde (game/horde.h) ------------------------------------
    // Start endless waves in the loaded map (call after Spawn
    // with a horde MatchConfig). localId = net id on a LAN host,
    // 0 solo. Shop: arrows select, Enter buys, B readies (also
    // HordeBuy/HordeReady for tests + joiner mode actions).
    bool StartHorde(uint32_t localId = 0);
    bool HordeActive() const { return hordeActive_; }
    const game::HordeRun& Horde() const { return hordeRun_; }
    uint32_t HordeLocalId() const { return hordeLocalId_; }
    std::string HordeBanner() const {
        return hordeBannerTimer_ > 0.0f ? hordeBanner_
                                        : std::string();
    }
    game::HordeBuyResult HordeBuy(const std::string& itemId);
    // Host applies a joiner's validated purchase/ready action.
    game::HordeBuyResult HordeBuyFor(uint32_t playerId,
                                     const std::string& itemId);
    void HordeReady();
    void HordeReadyFor(uint32_t playerId);
    bool HordeJoin(uint32_t id, const std::string& name,
                   std::string* reason = nullptr);
    void HordeLeave(uint32_t id);
    std::string SerializeHordeSnapshot() const {
        return hordeActive_ ? hordeRun_.SerializeSnapshot()
                            : std::string();
    }
    // Joiner mirror: host snapshot -> HUD + own-row shop stacks
    // applied to the local body (localId = own net player id;
    // 0 = HUD only, no purchase application). Stack diffs apply
    // exactly once; a fresh mirror (join/reconnect/respawn)
    // re-applies the full owned stack set to the fresh body.
    bool ApplyHordeSnapshotText(const std::string& text,
                                uint32_t localId = 0);
    bool HordeMirrorActive() const { return hordeMirrorActive_; }
    // Joiner horde body stats from the mirror row (1 = none).
    float HordeMirrorDamageMul() const {
        return hordeMirrorDamageMul_;
    }
    float HordeMirrorSpeedMul() const {
        return hordeMirrorSpeedMul_;
    }
    int HordeMirrorReviveTokens() const {
        return hordeMirrorReviveTokens_;
    }
    const game::HordeSnapshot& HordeMirror() const {
        return hordeMirror_;
    }
    // HUD lines for horde/coop (host run or joiner mirror).
    std::vector<std::string> HordeHudLines() const;
    std::vector<std::string> CoopHudLines() const;
    // Local player match line (kills/damage/survival so far).
    game::PlayerMatchStats LocalStats() const;
    // Build (or return the already-built) results for leaving the
    // match: death/win results if the flow already ran, else a
    // quit-early card at the current squad placement. Invalid
    // when no real match ran (free-roam / editor). The lobby
    // applies rewards from this exactly once (matchId dedupe).
    game::MatchResults FinalizeResults(bool quitEarly);
    // ---- airdrops --------------------------------------------------
    const game::AirdropSystem& Airdrops() const { return airdrops_; }
    // Test/tool entry: send a drop plane at a target right now.
    uint32_t LaunchAirdropAt(Vec3 target, float headingDeg = 0.0f);
    // Nearest untaken crate in pickup range, else nullptr (HUD prompt).
    const LootPickup* NearbyLoot() const;
    std::string PickupMessage() const {
        return pickupTimer_ > 0.0f ? pickupMessage_ : std::string();
    }
    std::string KillFeed() const {
        return killFeedTimer_ > 0.0f ? killFeed_ : std::string();
    }
    // ---- vehicles + parachute drop ---------------------------------
    const std::vector<game::Vehicle>& Vehicles() const {
        return vehicles_;
    }
    // Mutable access for tests/tools (teleport, flip, damage).
    game::Vehicle* VehicleAt(int index) {
        return index >= 0 && index < (int)vehicles_.size()
                   ? &vehicles_[(size_t)index]
                   : nullptr;
    }
    bool Driving() const { return drivingIndex_ >= 0; }
    const game::Vehicle* DrivingVehicle() const {
        return Driving() ? &vehicles_[(size_t)drivingIndex_] : nullptr;
    }
    // Nearest enterable buggy in F range, else nullptr.
    const game::Vehicle* NearbyVehicle() const;
    // ---- swimming + boats (game/water.h) -------------------------
    const game::SwimController& Swim() const { return swim_; }
    bool Swimming() const { return swim_.Swimming(); }
    const std::vector<game::Boat>& Boats() const { return boats_; }
    game::Boat* BoatAt(int index) {
        return index >= 0 && index < (int)boats_.size()
                   ? &boats_[(size_t)index]
                   : nullptr;
    }
    bool Boating() const { return boatingIndex_ >= 0; }
    const game::Boat* DrivingBoat() const {
        return Boating() ? &boats_[(size_t)boatingIndex_] : nullptr;
    }
    const game::Boat* NearbyBoat() const;
    // ---- aircraft (game/aircraft.h) ------------------------------
    const std::vector<game::Aircraft>& Aircraft() const {
        return aircraft_;
    }
    game::Aircraft* AircraftAt(int index) {
        return index >= 0 && index < (int)aircraft_.size()
                   ? &aircraft_[(size_t)index]
                   : nullptr;
    }
    bool Flying() const { return flyingIndex_ >= 0; }
    const game::Aircraft* FlyingAircraft() const {
        return Flying() ? &aircraft_[(size_t)flyingIndex_] : nullptr;
    }
    const game::Aircraft* NearbyAircraft() const;
    const game::ParachuteDrop& Drop() const { return drop_; }
    bool Dropping() const { return drop_.Active(); }
    // HUD prompt for the current vehicle/drop state ("" = none).
    std::string VehiclePrompt() const;
    // Render camera: chase cam while driving / in the plane,
    // third-person while falling, first-person otherwise.
    Vec3 CameraEye() const;
    float CameraYawDeg() const;
    float CameraPitchDeg() const;
    bool WeaponVisible() const {
        return !Driving() && !Boating() && !Flying() && !Swimming() &&
               !Dropping() && player.s.alive &&
               !player.s.downed && !RevivingTeammate() &&
               !editor_.active && !inventoryOpen_ && !PlayerEmoting() &&
               !throwableMode_ && !useChannel_.active &&
               !postMatch_.Active() && !spectate_.Active() &&
               !theaterActive_ && !PlayerMeleeOnly();
    }
    // ---- day/night + weather + editor ------------------------------
    const game::EnvironmentState& Environment() const {
        return environment_.State();
    }
    game::Environment& EnvironmentClock() { return environment_; }
    const game::RainSystem& Rain() const { return rain_; }
    bool EditorActive() const { return editor_.active; }
    const game::Editor& Editor() const { return editor_; }
    // Aim point for the placement ghost (ground-snapped), valid
    // while editing. Drawn by the GPU scene + used by tests.
    Vec3 EditorAimPoint() const { return editorAim_; }
    // Save/load the editor layout file (F5/F9 do this in Tick).
    // True when a loaded layout set the clock/weather (the lobby
    // then keeps the layout mood instead of its own clock).
    bool LayoutEnvironmentApplied() const {
        return layoutEnvApplied_;
    }
    bool SaveEditorLayout(std::string& error);
    bool LoadEditorLayout(std::string& error);
    // Sound cues since last drain (gunfire, reload, footsteps...).
    std::vector<SoundEvent> DrainSoundEvents() {
        std::vector<SoundEvent> out;
        out.swap(soundEvents_);
        return out;
    }
    size_t PendingSoundEvents() const { return soundEvents_.size(); }
    bool PlayerOutsideZone() const {
        return match.zoneEnabled && matchStarted_ &&
               !br_.zone.s.Inside(player.s.position);
    }
    // ---- LAN multiplayer -------------------------------------------
    // Replace the remote-player set (interpolated states from the
    // net client, or authoritative states on the host). Walk phase
    // is carried over by id so the mannequin bob stays continuous.
    void SetRemotePlayers(std::vector<RemotePlayer> remotes);
    const std::vector<RemotePlayer>& RemotePlayers() const {
        return remotes_;
    }
    // ---- LAN bot body replication (protocol v7) ------------------
    // Host: current bot bodies for NetServer::SetBotEntities
    // (alive + downed + dead within the death window).
    std::vector<BotBody> ExportBotBodies() const;
    // Host: a joiner's validated bot hit. botKey is the host bot
    // id (BotBody::key), shooterNetId the joiner's net player id
    // (kill credit / horde payout), shooterPos for range sanity
    // (<= 0 = unknown, skip the check). False = refused (bot
    // gone/dead, damage out of range, shooter too far).
    bool DamageBotByKey(uint32_t botKey, float damage,
                        uint32_t shooterNetId, Vec3 shooterPos,
                        bool headshot, uint16_t weaponId);
    // Joiner: replace the replicated bot set (interpolated
    // states from the net client). Walk phase / death time /
    // hit flash carry over by id; alive->dead starts the fall.
    void SetRemoteBots(std::vector<RemoteBot> bots);
    const std::vector<RemoteBot>& RemoteBots() const {
        return remoteBots_;
    }
    // Local round hit a replicated bot: (botWireId, damage,
    // headshot, weaponId). Joiner forwards to the host
    // (NetClient::SendBotHit); host/solo leave it unset.
    std::function<void(uint32_t, float, bool, uint16_t)>
        onRemoteBotHit;
    // ---- squad -----------------------------------------------------
    const game::SquadParty& Squad() const { return squad_; }
    std::vector<game::SquadHudRow> SquadHudRows() const {
        return squad_.HudRows(LocalSquadId());
    }
    uint32_t LocalSquadId() const {
        return lanSquadActive_ ? lanLocalId_ : 0u;
    }
    bool PlayerDowned() const {
        return player.s.alive && player.s.downed;
    }
    float PlayerBleedoutRemaining() const {
        return bleedoutRemaining_;
    }
    // Revive channel the local player is running / receiving.
    float ReviveProgress01() const {
        return squad_.ReviveProgress01();
    }
    bool RevivingTeammate() const {
        return squad_.ReviveActive() &&
               squad_.ReviveReviverId() == LocalSquadId();
    }
    // Nearest downed teammate in revive range (HUD prompt), or
    // nullptr. Name via Squad().Member(id).
    const game::SquadMember* RevivePromptTarget() const;
    const std::vector<game::SquadPing>& SquadPings() const {
        return squad_.Pings();
    }
    // Middle-mouse context ping from the current aim. Also the
    // test/tool entry point; returns false when rate-limited.
    bool PlacePingFromAim();
    bool PlaceSquadPing(game::PingKind kind, Vec3 position);
    // Pings placed locally since last drain (lobby relays to LAN).
    std::vector<game::SquadPing> DrainLocalPings() {
        std::vector<game::SquadPing> out;
        out.swap(localPings_);
        return out;
    }
    // Ping relayed from a LAN squadmate.
    void OnSquadPing(const game::SquadPing& ping);
    // LAN squad roster sync (lobby, per frame): local net identity
    // + same-squad members. Solo squad bots are replaced by the
    // human party. Members: (id, name, slot).
    struct LanSquadMember {
        uint32_t id = 0;
        std::string name;
        int slot = 7;
    };
    void SetLanSquad(uint32_t localId, int squadId,
                     std::vector<LanSquadMember> members);
    // ---- squad voice chat -------------------------------------------
    const audio::VoiceChat& Voice() const { return voice_; }
    bool VoiceTransmitting() const { return voice_.Transmitting(); }
    float VoiceLevel01() const { return voice_.LocalLevel01(); }
    // Outgoing voice frames (lobby relays over the UDP session).
    std::vector<audio::VoicePacket> DrainVoicePackets() {
        return voice_.DrainOutgoing();
    }
    // Incoming relayed voice frame from a squadmate.
    void OnVoicePacket(const audio::VoicePacket& packet) {
        voice_.OnPacket(packet);
        squad_.SetSpeaking(packet.senderId,
                           voice_.IsSpeaking(packet.senderId),
                           voice_.SpeakingLevel(packet.senderId));
    }
    // Decoded playback frames for the audio mixer voice stream.
    std::vector<audio::VoicePlaybackFrame> DrainVoicePlayback() {
        return voice_.DrainPlayback();
    }
    // ---- cosmetics + emotes ------------------------------------------
    // Lobby hands over the equipped outfit/emote before PLAY; the
    // local mannequin (emote 3rd-person, driver, drop) wears it.
    void SetPlayerCosmetics(const engine::lobby::CosmeticLook& look,
                            engine::lobby::EmoteKind emote) {
        playerLook_ = look;
        playerEmoteKind_ = emote;
    }
    const engine::lobby::CosmeticLook& PlayerLook() const {
        return playerLook_;
    }
    engine::lobby::EmoteKind PlayerEmoteKind() const {
        return playerEmoteKind_;
    }
    const engine::lobby::EmoteState& PlayerEmote() const {
        return playerEmote_;
    }
    bool PlayerEmoting() const { return playerEmote_.active(); }
    // T key path (also tests): toggle the equipped emote. Movement,
    // fire, jump, driving, dropping or death cancel it in Tick.
    bool TogglePlayerEmote();
    // Last fixed-step input the local player simulated (send this
    // to the server / SetLocalInput on the host).
    const game::PlayerInput& LastPlayerInput() const {
        return lastInput_;
    }
    // Soft reconciliation: if the authoritative position is far
    // from the predicted one, snap (returns correction distance).
    float ApplyAuthoritative(Vec3 position, Vec3 velocity,
                             float health, bool alive,
                             bool downed = false);
    // Local round hit a remote player: (remoteId, damage). Host
    // forwards to NetServer::DamagePlayer; clients ignore (server
    // owns damage) - hitmarker still plays locally.
    std::function<void(uint32_t, float)> onRemoteHit;
    // Authoritative damage entry (host/tests): downed instead of
    // dead while a squadmate is up, bleedout rules in squad.h.
    // weapon/headshot feed the death recap + stats; empty weapon
    // falls back to the attacker's current gun / the cause.
    // gearBypass01: fraction ignoring vest/helmet (1 = zone /
    // drowning, 0.5 = molotov fire, 0 = bullets / frag).
    void DamagePlayer(float damage, uint32_t attackerId,
                      const char* cause = "shot",
                      const char* weapon = "", bool headshot = false,
                      float gearBypass01 = 0.0f);
    void DamageBot(Bot& bot, float damage, uint32_t attackerId,
                   const char* weapon = "", bool headshot = false);

private:
    void EmitSound(SoundEventType type, Vec3 pos, bool local = true,
                   int weaponSlot = 0, float volume = 1.0f,
                   float pitch = 1.0f) {
        if (soundEvents_.size() >= 256) return; // never grow unbounded
        soundEvents_.push_back({type, pos, weaponSlot, local, volume, pitch});
    }
    void ResetLoadout();
    void TickWeapons(const MapInput& input, float dt, bool sprinting);
    void AddImpact(const physics::Hit& hit, float damage);
    static float Rand01(void* ctx);
    float RandRange(float lo, float hi) {
        return lo + (hi - lo) * Rand01(this);
    }
    // Match setup + per-tick simulation (bots, zone, loot, damage).
    void StartMatch();
    void TickMatch(const MapInput& input, float dt);
    // Story campaign host wiring (game/campaign.h): per-tick run
    // drive + event consumption (wave/guard spawns, banners,
    // checkpoint respawn, outcome), entity spawns per objective.
    void TickCampaign(const MapInput& input, float dt);
    void HandleCampaignEvents();
    // Co-op host drive (frames from local + remotes) + event
    // translation into bodies/banners; horde drive + wave spawns
    // + shop purchases applied to the local body.
    void TickCoop(const MapInput& input, float dt);
    void HandleCoopEvents();
    void SyncCampaignMirror();
    void TickHorde(const MapInput& input, float dt);
    void HandleHordeEvents();
    void SpawnHordeBots(const game::HordeEvent& ev);
    void ApplyHordePurchase(uint32_t playerId,
                            const std::string& itemId);
    // Apply one shop item to the LOCAL body (host local player
    // or joiner mirror): heal to healthAfter, armor to
    // armorLevel, consumables/ammo/weapon granted. Damage/speed/
    // token stacks live in HordeRun / the mirror multipliers.
    void ApplyHordeItemToLocalBody(const game::HordeShopItem& item,
                                   int armorLevel,
                                   float healthAfter);
    // Joiner: diff own mirror row stacks vs applied, apply each
    // new purchase once. Called from ApplyHordeSnapshotText.
    void ApplyHordeMirrorPurchases(
        const game::HordeSnapshot::Row& row);
    void SpawnCampaignObjectiveEntities(int objectiveIndex);
    void SpawnCampaignBots(int count, int elites, Vec3 anchor,
                           float ringMin, float ringMax,
                           bool leashed = false);
    // Safe checkpoint respawn point: well away from the current
    // objective / surviving guards, on the player's approach side.
    Vec3 CampaignSafeRespawnPos(Vec3 checkpoint,
                                const game::ObjectiveDef* cur) const;
    // Drop all campaign-bot aggro (respawn / team wipe): back to
    // patrol at their anchors with a fresh spawn grace.
    void ResetCampaignAggro();
    void SpawnCampaignCollectItems(const game::ObjectiveDef& def,
                                   bool optional, Vec3 anchor);
    void DespawnCampaignBots();
    void ClearCampaignItems(const std::string& objectiveId);
    void FinishCampaignOutcome();
    void SetCampaignBanner(std::string text, float seconds = 3.5f) {
        campaignBanner_ = std::move(text);
        campaignBannerTimer_ = seconds;
    }
    // Ground-snap, nudging toward the map centre until the point
    // is on land (terrain water) / has a floor (.map).
    Vec3 CampaignGroundSnap(Vec3 pos) const;
    // Where campaign bots head when not in combat: escort/defend
    // entity for half of them, else the player / objective.
    Vec3 CampaignBotObjective(const Bot& bot) const;
    // Arcade modes wiring (game/modes.h).
    void SetupModeMatch(Vec3 center, float mapRadius);
    void TickModes(const MapInput& input, float dt);
    void ProcessModeEvents(
        const std::vector<game::ModeEvent>& events);
    void ApplyModeLoadout(uint32_t id); // player 0 / bot id
    void RespawnModePlayer(uint32_t id);
    void ConvertBotToInfected(Bot& bot, uint32_t attackerId);
    void ConvertPlayerToInfected(uint32_t attackerId);
    void FinishModeMatchIfEnded();
    int TeamOfId(uint32_t id) const; // mode team, else squad id
    bool BotMeleeOnly(const Bot& bot) const;
    Vec3 ModeSpawnPoint(int team, uint32_t id);
    void TickBot(Bot& bot, float dt);
    // Squad simulation: sync members, bleedout, revive channels
    // (player + bot AI), ping orders, voice tick.
    void TickSquad(const MapInput& input, float dt);
    void SyncSquadState();
    bool HasLivingSquadmate() const; // for the local player
    void DownPlayer(uint32_t attackerId, const char* cause);
    void DownBot(Bot& bot, uint32_t attackerId);
    void ReviveBot(Bot& bot);
    void CheckSquadWipes(); // all-downed squads die
    Bot* BotById(uint32_t id);
    void RebuildHitboxes();
    // Round landed: entity 1 = player, 100+ = bot, else world.
    void ApplyHit(const physics::Hit& hit, float damage, uint32_t owner);
    void KillBot(Bot& bot, uint32_t killerId, const char* cause);
    // Post-match / stats / replay / airdrop wiring.
    game::PlayerMatchStats& StatsFor(uint32_t id);
    std::string NameForId(uint32_t id) const;
    Vec3 PositionForId(uint32_t id, bool* found = nullptr) const;
    void RecordDamage(uint32_t attackerId, uint32_t victimId,
                      float amount, const std::string& weapon,
                      bool headshot);
    void RecordReplayFrame(bool force = false);
    void TickPostMatch(const MapInput& input, float dt);
    void BeginPostMatchDeath(uint32_t killerId, const char* cause,
                             bool won = false);
    // Spectate: live teammate snapshots, per-tick camera/input,
    // and the deferred post-match when the squad ends.
    std::vector<game::SpectateTarget> SpectateTargets() const;
    bool HasSpectateTarget() const;
    void TickSpectate(const MapInput& input, float dt);
    void EndSpectate(bool won);
    // Theater: input -> TheaterPlayer, pose bots/player/zone.
    void TickTheater(const MapInput& input, float dt);
    void PoseTheaterFrame();
    // Save the full-match replay once (match end / quit). No-op
    // without replayDir, in training, or when already saved.
    void MaybeSaveReplay(int placement, bool won);
    game::MatchResults BuildCurrentResults(bool won, bool quitEarly,
                                           int placement);
    void TickAirdrops(float dt);
    void SpawnAirdropLoot(const game::AirdropCrate& crate);
    void KillPlayer(uint32_t killerId, const char* cause);
    Vec3 RandomGroundPoint(float minPlayerDist);
    void DropLoot(Vec3 at, LootKind kind, int amount);
    // Consumables wiring: keys/channel/boost/blind per tick,
    // throwable bodies + blast/flash/smoke/fire resolution.
    void TickConsumables(const MapInput& input, float dt,
                         bool sprinting);
    void TickThrowables(float dt);
    void ResolveThrowableEvent(const game::ThrowableEvent& event);
    void ApplyExplosion(Vec3 at, game::ThrowableKind kind,
                        uint32_t ownerId);
    void ApplyFlash(Vec3 at, uint32_t ownerId);
    void CompleteConsumableUse();
    void ExitThrowableMode(bool drawGun = true);
    bool PickupLoot(LootPickup& loot); // apply one loot item
    void TickInventory(const MapInput& input); // Tab screen keys
    void SetPickupMessage(std::string msg, float seconds = 2.5f) {
        pickupMessage_ = std::move(msg);
        pickupTimer_ = seconds;
    }
    // Vehicles + drop wiring (spawn, per-tick, enter/exit).
    void SpawnVehicles();
    void BeginDropIfEnabled();
    void TickVehicles(const MapInput& input, float dt);
    // Environment clock + rain + thunder, ticked in every state.
    void TickEnvironment(float dt);
    // Editor frame: fly camera + place/delete/save/load. The
    // match (bots/zone/weapons) pauses while editing.
    void TickEditor(const MapInput& input, float dt);
    Vec3 ComputeEditorAimPoint() const;
    // Apply one placed object to the live match (collision brush /
    // vehicle / loot entry) or remove its live entities.
    void ApplyEditorObject(const game::EditorObject& object);
    void RemoveEditorObjectEntities(uint32_t editorId);
    void ReapplyEditorLayout(); // clear + apply every object
    // Undo/redo/clear/load: drop entities for oldIds, apply the
    // current layout wholesale (ids may have vanished/returned).
    void RefreshEditorEntities(
        const std::vector<uint32_t>& oldIds);
    void TickDrop(const MapInput& input, float dt, bool jumpEdge,
                  bool deployEdge);
    bool TryEnterVehicle();
    void ExitVehicle(bool eject = false);
    void SyncDriverToVehicle();
    // Swimming + boats wiring (spawn, per-tick, enter/exit).
    void SpawnBoats();
    void TickBoats(const MapInput& input, float dt);
    bool TryEnterBoat();
    void ExitBoat(bool eject = false);
    void SyncDriverToBoat();
    // Aircraft wiring (spawn, per-tick, enter/exit/bailout).
    void SpawnAircraft();
    void TickAircraft(const MapInput& input, float dt);
    bool TryEnterAircraft();
    void ExitAircraft(bool eject = false);
    void SyncDriverToAircraft();
    // Repair channel per-tick + nearest damaged hull lookup.
    // Target key: kind*100000 + index (0 buggy, 1 boat, 2 aircraft).
    void TickRepair(const MapInput& input, float dt);
    int NearestRepairable(float* distOut = nullptr) const;
    bool RepairTarget(int key, float& health, float& maxHealth,
                      Vec3& pos) const;
    bool ApplyRepairTo(int key, float amount);
    // Shared damage-state fallout: fire cue + occupant burn.
    void ConsumeDamageEvents(const game::VehicleDamageEvents& ev,
                             Vec3 at, bool occupied,
                             float occupantDamage);
    // Seabed height under a point (small search-up: bridge decks
    // overhead are not the bottom). -1e6 = void.
    float SeabedHeight(Vec3 p) const;

    float accumulator_ = 0.0f;
    uint32_t tick_ = 0;

    game::Weapon weapons_[kWeaponSlots];
    int weaponIds_[kWeaponSlots] = {0, 1, 2}; // catalog id per slot
    int weaponIndex_ = 0;
    std::vector<int> backpack_; // attachment ids, cap 12
    int ammoPool_[size_t(game::AmmoType::None) + 1] = {};
    bool inventoryOpen_ = false;
    int inventoryCursor_ = 0;
    bool prevInventoryToggle_ = false, prevInventoryUp_ = false;
    bool prevInventoryDown_ = false, prevInventoryConfirm_ = false;
    bool prevInventoryDrop_ = false;
    float adsBlend_ = 0.0f;
    float drawTimer_ = 0.0f;    // seconds until the gun is up
    float muzzleFlash_ = 0.0f;  // seconds of flash remaining
    float muzzleFlashLife_ = 0.045f;
    float viewKick_ = 0.0f;     // 0..1 recoil pose amount
    float hitmarker_ = 0.0f;
    float bobPhase_ = 0.0f, bobAmount_ = 0.0f;
    float swayYawDeg_ = 0.0f, swayPitchDeg_ = 0.0f;
    bool prevFire_ = false, prevReload_ = false, prevInteract_ = false;
    bool prevPadAds_ = false; // ADS-press edge for aim-assist snap
    accessibility::AimAssistResult lastAimAssist_;
    bool prevVehicleToggle_ = false, prevJump_ = false;
    uint32_t rngState_ = 0x9E3779B9u;
    uint32_t shotsFired_ = 0, hitsLanded_ = 0;
    float lastHitDamage_ = 0.0f;
    std::vector<game::Projectile> projectiles_;
    std::vector<ImpactMark> impacts_;

    // Battle royale state.
    game::BattleRoyale br_;
    // Arcade mode state + team spawn bases (team 0 = player spawn,
    // team 1 = far side; FFA/infection use both lists spread out).
    game::ModeMatch mode_;
    std::vector<Vec3> modeSpawns_[2];
    uint32_t modeSpawnCursor_ = 0;
    bool prevModeMeleeFire_ = false;
    float modeMeleeCooldown_ = 0.0f;
    game::TrainingRange training_;
    game::DamageNumberSystem damageNumbers_;
    float trainingRefillTimer_ = 0.0f; // range ammo/health refill
    std::vector<Bot> bots_;
    std::vector<LootPickup> loot_;
    bool matchStarted_ = false, matchOver_ = false;
    int kills_ = 0, placement_ = 0;
    game::ConsumableInventory consumables_;
    game::ArmorSet playerGear_;
    game::ThrowableSystem throwables_;
    game::UseChannel useChannel_;
    game::BoostMeter boost_;
    game::BlindState playerBlind_;
    bool throwableMode_ = false;
    game::ThrowableKind selectedThrowable_ = game::ThrowableKind::Frag;
    float throwCharge_ = 0.0f;   // 0 tap .. 1 full-power throw
    float throwCook_ = 0.0f;     // frag fuse burned while holding LMB
    float throwRelease_ = 0.0f;  // release animation timer (pose)
    bool prevThrowFire_ = false, prevThrowAds_ = false;
    float playerBurnAccum_ = 0.0f, playerBurnRemaining_ = 0.0f;
    uint32_t playerBurnOwnerId_ = 0xFFFFFFFFu;
    float matchTime_ = 0.0f;
    std::string pickupMessage_, killFeed_;
    float pickupTimer_ = 0.0f, killFeedTimer_ = 0.0f;
    std::vector<SoundEvent> soundEvents_;
    float footstepDist_ = 0.0f;   // metres since last local stride
    bool zoneWasShrinking_ = false;
    float zoneWarnTimer_ = 0.0f;  // outside-zone warning repeat
    uint32_t nextLootId_ = 1;
    std::vector<RemotePlayer> remotes_;
    std::vector<RemoteBot> remoteBots_; // joiner replicated bots
    game::SquadParty squad_;
    audio::VoiceChat voice_;
    audio::StubVoiceCapture voiceCapture_;
    std::vector<game::SquadPing> localPings_;
    float bleedoutRemaining_ = 0.0f; // local player, while downed
    uint32_t downedById_ = 0xFFFFFFFFu;
    bool prevPingPressed_ = false;
    bool lanSquadActive_ = false;
    uint32_t lanLocalId_ = 0;
    int lanSquadId_ = -1;
    bool squadDropPending_ = false; // teleport squad on landing
    game::PlayerInput lastInput_{};
    std::vector<game::Vehicle> vehicles_;
    int drivingIndex_ = -1;
    game::SwimController swim_;
    std::vector<game::Boat> boats_;
    int boatingIndex_ = -1;
    std::vector<game::Aircraft> aircraft_;
    int flyingIndex_ = -1;
    game::RepairChannel repairChannel_;
    float repairStartHealth_ = 0.0f; // cancel if hull takes damage
    float vehicleBurnAccum_ = 0.0f;  // occupant burn, chunked
    game::Environment environment_;
    game::RainSystem rain_;
    game::Editor editor_;
    Vec3 editorAim_{};
    bool prevEditorToggle_ = false, prevEditorPlace_ = false;
    bool prevEditorDelete_ = false, prevEditorCycleKind_ = false;
    bool prevEditorSave_ = false, prevEditorLoad_ = false;
    bool prevEditorUndo_ = false, prevEditorRedo_ = false;
    bool prevEditorDuplicate_ = false, prevEditorPick_ = false;
    bool prevEditorSnap_ = false, prevEditorAngleSnap_ = false;
    bool prevEditorClear_ = false;
    bool prevWeatherCycle_ = false, prevTimeAdvance_ = false;
    bool layoutLoadAttempted_ = false; // auto-load once per session
    bool layoutEnvApplied_ = false;
    game::ParachuteDrop drop_;
    float chaseYawDeg_ = 0.0f, chasePitchDeg_ = 0.0f; // smoothed cam
    engine::lobby::CosmeticLook playerLook_;
    engine::lobby::EmoteKind playerEmoteKind_ =
        engine::lobby::EmoteKind::Wave;
    engine::lobby::EmoteState playerEmote_;
    bool prevEmoteToggle_ = false;
    // Post-match + replay + airdrops.
    game::ReplayRecorder replay_;
    // Story campaign host state (cleared by every StartMatch).
    game::CampaignRun campaignRun_;
    bool campaignActive_ = false;       // hosting a mission
    bool campaignOutcomeReady_ = false; // finished, unconsumed
    CampaignOutcome campaignOutcome_;
    CampaignEscortEntity campaignEscort_;
    bool campaignDefendActive_ = false;
    Vec3 campaignDefendPos_{};
    std::string campaignBanner_;
    float campaignBannerTimer_ = 0.0f;
    float campaignSpawnProtectionTimer_ = 0.0f;
    uint32_t campaignShotsBase_ = 0, campaignHitsBase_ = 0;
    uint32_t hordeShotsBase_ = 0, hordeHitsBase_ = 0;
    // Co-op campaign host + joiner mirror; horde run + mirror.
    game::CoopCampaign coopRun_;
    bool coopActive_ = false;
    uint32_t coopLocalId_ = 0;
    game::CoopSnapshot coopMirror_;
    bool coopMirrorActive_ = false;
    game::HordeRun hordeRun_;
    bool hordeActive_ = false;
    uint32_t hordeLocalId_ = 0;
    std::string hordeBanner_;
    float hordeBannerTimer_ = 0.0f;
    int hordeShopCursor_ = 0;
    bool prevShopUp_ = false, prevShopDown_ = false;
    bool prevShopConfirm_ = false, prevShopReady_ = false;
    game::HordeSnapshot hordeMirror_;
    bool hordeMirrorActive_ = false;
    // Joiner purchase application: stacks already granted to the
    // local body (parallel to HordeShopCatalog) + mirror stats.
    std::vector<int> hordeAppliedStacks_;
    float hordeMirrorDamageMul_ = 1.0f;
    float hordeMirrorSpeedMul_ = 1.0f;
    int hordeMirrorReviveTokens_ = 0;
    game::PostMatchFlow postMatch_;
    game::AirdropSystem airdrops_;
    std::vector<game::PlayerMatchStats> matchStats_; // by player id
    std::vector<game::DamageRecord> damageTakenLog_; // local player
    struct DamageLogEntry {
        float t = 0.0f;
        uint32_t attacker = 0xFFFFFFFFu, victim = 0xFFFFFFFFu;
        float amount = 0.0f;
    };
    std::vector<DamageLogEntry> damageLog_; // assists + recap
    struct LastHitInfo {
        uint32_t attacker = 0xFFFFFFFFu;
        std::string weapon;
        bool headshot = false;
        float distanceM = 0.0f;
        float t = -1.0f;
    };
    std::vector<LastHitInfo> lastHitByVictim_; // indexed by victim id
    uint64_t matchCounter_ = 0;
    float localSurvivalSec_ = 0.0f; // frozen at death/win/quit
    bool prevPostSkip_ = false, prevPostConfirm_ = false;
    // Spectate + deferred death (killcam/recap run when the squad
    // ends, anchored at the original death time).
    game::SpectateController spectate_;
    uint32_t pendingKillerId_ = 0xFFFFFFFFu;
    std::string pendingDeathCause_;
    float pendingDeathTime_ = -1.0f; // match time of local death
    bool prevSpectateNext_ = false, prevSpectatePrev_ = false;
    bool prevSpectateFreeCam_ = false, prevSpectateView_ = false;
    // Replay theater playback + save bookkeeping.
    game::TheaterPlayer theater_;
    bool theaterActive_ = false;
    bool replaySaved_ = false;
    std::string savedReplayPath_;
    float zoneRecordTimer_ = 0.0f; // 1 Hz zone track for theater
    bool prevTheaterPause_ = false, prevTheaterSeekBack_ = false;
    bool prevTheaterSeekForward_ = false;
    bool prevTheaterSpeedDown_ = false, prevTheaterSpeedUp_ = false;
    bool prevTheaterCamera_ = false, prevTheaterNext_ = false;
    bool prevTheaterPrev_ = false, prevTheaterDeath_ = false;

};

#ifdef _WIN32
// GPU side of a LoadedMap inside the shared SceneRenderer. Upload
// once (registry is append-only); Draw every frame while in-map.
class MapGpuScene {
public:
    bool Upload(render::RenderDevice& device, render::SceneRenderer& renderer,
                const LoadedMap& map, std::string& error);
    bool uploaded() const { return uploaded_; }
    // Drop the uploaded map scene (custom match changed the
    // map/terrain preset): next Draw re-uploads. Renderer
    // registry is append-only, old meshes just go unreferenced.
    void Reset();
    // Sky + sun + nearest map lights + shadow map + scene + HUD.
    // Saves/restores the renderer's lighting + sky constants so the
    // centimetre lobby showcase is unaffected on return.
    void Draw(render::SceneRenderer& renderer, const MapSession& session,
              float aspect, float timeSeconds,
              uint32_t viewportW, uint32_t viewportH);

private:
    Scene scene_;
    bool uploaded_ = false;
    // Viewmodel parts per catalog gun + attachment overlays:
    // (meshId, materialId) pairs.
    struct GpuPart { uint32_t meshId = 0, materialId = 0; };
    std::vector<GpuPart> viewModelParts_[kMaxWeaponCatalogCount];
    std::vector<GpuPart> attachmentParts_[kMaxWeaponCatalogCount]
                                         [size_t(game::AttachmentId::Count)];
    uint32_t laserMaterialId_ = 0;
    uint32_t impactMeshId_ = 0, impactMaterialId_ = 0;
    uint32_t flashMeshId_ = 0, flashMaterialId_ = 0;
    uint32_t tracerMeshId_ = 0, tracerMaterialId_ = 0;
    // Battle royale: mannequin parts per outfit style combo
    // (outfit x helmet x backpack), loot crate, zone wall. Colours
    // are written into the shared materials per draw from the look.
    struct BotGpuPart {
        uint32_t meshId = 0, materialId = 0;
        BotMaterial material = BotMaterial::Uniform;
        BotPartKind kind = BotPartKind::Body;
        Vec3 pivot{};
    };
    std::vector<BotGpuPart> botBaseParts_;
    std::vector<BotGpuPart> botOutfitParts_[4];
    std::vector<BotGpuPart> botHelmetParts_[5];
    std::vector<BotGpuPart> botBackpackParts_[4];
    uint32_t botFlashMaterialId_ = 0;
    // Decoded CoD4 body/head (lobby_assets/common_mp via
    // character_loader, metres) shared by every bot + third-person
    // player: one skinned mesh + surface materials, per-draw pose
    // and transform only. codBots_ false = procedural mannequin
    // fallback (fastfile missing/undecodable; logged at upload).
    bool codBots_ = false;
    bool codBotsTried_ = false; // load once; registry is append-only
    Character codChar_;
    AnimClip codIdle_, codRun_;
    bool codHasRun_ = false;
    float codTime_ = 0.0f; // Draw() clock for idle sampling
    // Draw one mannequin (player/bot/remote/driver) in its outfit,
    // posed by walk phase + emote. world = feet transform.
    void DrawMannequin(render::SceneRenderer& renderer,
                       const engine::lobby::CosmeticLook& look,
                       const Mat4& world,
                       const engine::lobby::EmoteState& emote,
                       float walkPhase, bool hitFlash, bool showGun);
    uint32_t crateMeshId_ = 0;
    uint32_t crateMaterialIds_[9] = {}; // by LootKind
    uint32_t throwableMaterialIds_[4] = {}; // by ThrowableKind
    uint32_t smokeMaterialId_ = 0, fireMaterialId_ = 0,
             flashCoreMaterialId_ = 0;
    // Training targets: board / bullseye / stand / hit-flash.
    uint32_t targetMaterialIds_[4] = {};
    uint32_t zoneMeshId_ = 0, zoneMaterialId_ = 0, zoneTargetMaterialId_ = 0;
    uint32_t healthBarMeshId_ = 0, healthBarMaterialId_ = 0;
    // Vehicles + drop: buggy/wheel/chute/plane parts.
    std::vector<GpuPart> buggyParts_, chuteParts_, planeParts_;
    std::vector<GpuPart> boatParts_;
    std::vector<GpuPart> heliParts_, lightPlaneParts_;
    uint32_t mainRotorMeshId_ = 0, tailRotorMeshId_ = 0,
             propMeshId_ = 0, rotorMaterialId_ = 0;
    uint32_t vehicleSmokeMaterialId_ = 0,
             vehicleFireMaterialId_ = 0;
    uint32_t wakeMaterialId_ = 0;
    uint32_t wheelMeshId_ = 0, wheelMaterialId_ = 0;
    uint32_t vehicleWreckMaterialId_ = 0;
    // Weather + editor: rain streaks, night-light glow billboards,
    // placed-object materials (prop kinds, building wall/roof/trim/
    // lit window), translucent placement ghost.
    uint32_t rainMaterialId_ = 0, glowMaterialId_ = 0;
    // Airdrop crate (red/white) + red smoke + canopy materials.
    uint32_t airdropCrateMaterialId_ = 0, airdropSmokeMaterialId_ = 0,
             airdropChuteMaterialId_ = 0;
    uint32_t editorMaterialIds_[11] = {}; // +10 cactus green // see map_app.cpp Upload
    uint32_t ghostMaterialId_ = 0;
};
#endif // _WIN32

} // namespace ne::app
