// character_loader.h - load the lobby showcase character from a CoD4
// fastfile (lobby_assets.ff: body + head xmodels, idle xanim) and
// convert it to engine types: Skeleton, AnimClip, skinned geometry.
//
// Failure policy: the lobby must always show a character. Any hard
// failure (file missing, zone unreadable, body asset missing/invalid)
// logs a warning and falls back to the procedural placeholder
// (MakePlaceholderCharacter). Missing head/idle is partial success:
// body still loads, idle falls back to the procedural sway clip.
//
// Head handling is the retail DObj construction: head is a second
// submodel (boneName=J_Spine4 modelParent) with its own bones
// appended to the skeleton; surfaces merge into one skinned mesh
// with bone indices offset to the head bones. The placeholder path
// instead keeps its rigid head geometry in LoadedCharacter::head.
//
// Units: CoD assets are inches; the lobby scene is centimetres, so
// positions/bounds/anim translations are scaled by unitScale (2.54).
#pragma once

#include <string>
#include <vector>

#include "cod4_paths.h" // game.cod4Path + common install search roots
#include "lobby_app.h" // GeoMesh, SkinnedGeoVertex, placeholder builders
#include "../anim/character.h"
#include "../assets/material_decode.h" // DecodedMaterial + textures
#include "../assets/xmodel_import.h" // AnimData
#include "../core/engine.h" // Config, Log

namespace ne::app {

struct CharacterLoadDesc {
    // Retail CoD4 install root (game.cod4Path). Searched first,
    // then common install paths, then cwd/exe ancestors, so running
    // from Downloads still finds zone/english/lobby_assets.ff.
    std::string cod4Path = kDefaultCod4Path;
    // Fastfile path, relative to each search root above.
    std::string fastfilePath = "zone/english/lobby_assets.ff";
    // Bare asset names as stored in the zone (no xmodel/ prefix).
    std::string bodyName = "body_mp_usmc_assault";
    std::string headName = "head_mp_usmc_tactical_mich";
    std::string idleName = "casual_stand_idle";
    // Locomotion clip for in-game bots/player; any *_run* xanim in
    // the zone stands in when this exact name is absent.
    std::string runName = "mp_run_forward";
    float unitScale = 2.54f; // inches -> cm (0.0254 = metres, in game)
    // External .iwi search roots (game/mod dirs) for images without
    // embedded pixels. Empty = derive from the fastfile path
    // (zone/english/x.ff -> game root), cwd, and the exe directory.
    assets::ImageSearchRoots imageRoots;
};

// One material's index range in the merged body mesh (LOD0 surfaces,
// body first then head). materialIndex points into
// LoadedCharacter::materials (-1 = material not decoded; renderer
// falls back to its default material for that range).
struct CharacterSurfaceRange {
    std::string materialName;
    uint32_t materialOffset = 0; // inline Material in zone stream
    uint32_t materialHandleFixup = 0;
    uint32_t firstIndex = 0;
    uint32_t indexCount = 0;
    int materialIndex = -1;
};

struct LoadedCharacter {
    bool fromFastfile = false; // false = procedural placeholder
    bool hasHead = false;      // merged into body, or rigid head geo
    bool hasWeapon = false;    // world weapon submodel on tag_weapon_right
    std::string weaponName;    // decoded world model name, if any
    bool hasIdleAnim = false;  // false = procedural sway clip
    bool hasRunAnim = false;   // false = procedural bob/sway in game
    Skeleton skeleton;
    AnimClip idle;
    AnimClip run;              // empty when hasRunAnim is false
    GeoMesh<SkinnedGeoVertex> body; // body (+ merged head) geometry
    GeoMesh<GeoVertex> head;        // rigid head (placeholder only)
    Bounds bounds{};                // body bounds, centimetres
    std::vector<CharacterSurfaceRange> surfaces;
    // Decoded materials (with resolved textures) for the surface
    // ranges above, deduplicated by name. Empty for the placeholder.
    std::vector<std::shared_ptr<assets::DecodedMaterial>> materials;
    std::string sourcePath;         // fastfile actually opened
    std::string error;              // why the fastfile path failed
};

// Height sanity in whatever units unitScale produced (cm for the
// lobby at 2.54, metres in game at 0.0254): 10..400 cm equivalent.
inline bool CharacterHeightPlausible(float heightUnits, float unitScale) {
    if (!(unitScale > 0.0f) || !(heightUnits > 0.0f)) return false;
    float heightCm = heightUnits * (2.54f / unitScale);
    return heightCm >= 10.0f && heightCm <= 400.0f;
}

// CoD xanim -> AnimClip with raw retail tracks/categories;
// SampleClip evaluates via DObjCalcAnim + DObjCalcSkel port.
AnimClip ConvertCodAnim(const assets::AnimData& anim,
                        const Skeleton& skeleton, float scale);

// Per-bone retail formula log (mapped/category/anim quat+trans/
// CalcSkel world) at t=0/0.5/0.99. Diagnostic only, never a gate.
std::string CodRetailPoseReport(const AnimClip& clip,
                                const Skeleton& skeleton);

// Procedural mannequin + rigid head + sway idle. Always succeeds.
LoadedCharacter MakePlaceholderCharacter();

// Try the fastfile; on hard failure log + return placeholder.
// Partial failures (head/idle) log and still return the real body.
LoadedCharacter LoadLobbyCharacter(const CharacterLoadDesc& desc);

// Same, with desc from config vars:
//   game.cod4Path, lobby.assets (path), lobby.body/head/idle
LoadedCharacter LoadLobbyCharacter(const Config& config);

} // namespace ne::app
