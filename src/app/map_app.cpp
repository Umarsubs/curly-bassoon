// map_app.cpp - see map_app.h.
#include "map_app.h"
#include "cod4_paths.h" // game.cod4Path + common install search roots

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <map>
#include <optional>

#include "../core/engine.h"
#include "../game/terrain.h" // MakeBoxBrush (editor collision)
#include "../platform/filesystem.h"
#include "../render/perf_plan.h" // ClassifySurface (headless)
#include "../scene/mesh_lod.h"   // tile split + decimation LODs
#include "../assets/fastfile.h"
#include "../assets/material_decode.h"
#include "../assets/xmodel_decode.h"
#ifdef _WIN32
#include "../render/texture_gpu.h"
#include "character_loader.h" // CoD4 body/head for bots + player
#endif

namespace ne::app {
namespace {

std::string Lower(std::string s) {
    for (char& c : s) c = (char)std::tolower((unsigned char)c);
    return s;
}
bool Contains(const std::string& hay, const char* needle) {
    return hay.find(needle) != std::string::npos;
}

} // namespace

Color MapMaterialColor(const std::string& materialName) {
    const std::string n = Lower(materialName);
    auto has = [&](const char* k) { return Contains(n, k); };
    if (has("sky")) return {0.45f, 0.62f, 0.85f, 1.0f};
    if (has("brick")) return {0.55f, 0.28f, 0.20f, 1.0f};
    if (has("concrete") || has("cement") || has("plaster") || has("stucco"))
        return {0.58f, 0.58f, 0.56f, 1.0f};
    if (has("metal") || has("steel") || has("iron") || has("aluminium") ||
        has("aluminum"))
        return {0.42f, 0.46f, 0.52f, 1.0f};
    if (has("wood") || has("plank") || has("timber"))
        return {0.48f, 0.34f, 0.20f, 1.0f};
    if (has("cactus")) return {0.22f, 0.46f, 0.26f, 1.0f};
    if (has("deadwood")) return {0.55f, 0.48f, 0.40f, 1.0f};
    if (has("pine") || has("canopy")) return {0.15f, 0.32f, 0.18f, 1.0f};
    if (has("grass") || has("foliage") || has("leaf") || has("leaves"))
        return {0.25f, 0.45f, 0.20f, 1.0f};
    if (has("dirt") || has("mud") || has("soil"))
        return {0.38f, 0.28f, 0.18f, 1.0f};
    if (has("sand")) return {0.76f, 0.68f, 0.48f, 1.0f};
    if (has("snow")) return {0.90f, 0.92f, 0.95f, 1.0f};
    if (has("water")) return {0.15f, 0.35f, 0.55f, 1.0f};
    if (has("glass")) return {0.55f, 0.75f, 0.85f, 1.0f};
    if (has("asphalt") || has("road") || has("tarmac"))
        return {0.16f, 0.16f, 0.17f, 1.0f};
    if (has("rock") || has("stone") || has("cliff"))
        return {0.45f, 0.42f, 0.38f, 1.0f};
    if (has("tile") || has("marble")) return {0.72f, 0.70f, 0.66f, 1.0f};
    if (has("carpet")) return {0.35f, 0.18f, 0.22f, 1.0f};
    if (has("caulk") || has("clip") || has("trigger"))
        return {0.9f, 0.2f, 0.8f, 1.0f}; // should never render; loud if it does
    // Deterministic hash tint in a muted range.
    uint32_t h = 2166136261u;
    for (char c : n) { h ^= (uint32_t)(unsigned char)c; h *= 16777619u; }
    float r = 0.35f + ((h >> 0) & 0xFF) / 255.0f * 0.4f;
    float g = 0.35f + ((h >> 8) & 0xFF) / 255.0f * 0.4f;
    float b = 0.35f + ((h >> 16) & 0xFF) / 255.0f * 0.4f;
    return {r, g, b, 1.0f};
}

LoadedMap BuildLoadedMap(std::shared_ptr<assets::MapData> data,
                         std::string path) {
    LoadedMap out;
    out.data = data;
    out.path = std::move(path);
    if (!data) return out;

    for (const physics::Brush& brush : data->collision)
        out.world.AddBrush(brush);

    for (const assets::MapSurface& surf : data->surfaces) {
        if (surf.indexCount == 0) continue;
        // Skybox brushes: the renderer sky pass replaces them, and a
        // solid sky box would hide the sun/shadows' backdrop.
        if (Contains(Lower(surf.materialName), "sky")) continue;
        MapSurfaceMesh mesh;
        mesh.materialName = surf.materialName;
        mesh.bounds = surf.bounds;
        mesh.color = MapMaterialColor(surf.materialName);
        mesh.vertices.reserve(surf.vertexCount);
        for (uint32_t i = 0; i < surf.vertexCount; ++i) {
            const assets::MapVertex& v = data->vertices[surf.firstVertex + i];
            MapRenderVertex rv;
            rv.pos[0] = v.pos.x; rv.pos[1] = v.pos.y; rv.pos[2] = v.pos.z;
            Vec3 n = v.normal.Normalized();
            rv.normal[0] = n.x; rv.normal[1] = n.y; rv.normal[2] = n.z;
            rv.uv[0] = v.uv.x; rv.uv[1] = v.uv.y;
            Vec3 t = v.tangent.Normalized();
            if (t.Length() < 0.5f) t = {1, 0, 0};
            rv.tangent[0] = t.x; rv.tangent[1] = t.y; rv.tangent[2] = t.z;
            rv.tangent[3] = 1.0f;
            mesh.vertices.push_back(rv);
        }
        mesh.indices.reserve(surf.indexCount);
        for (uint32_t i = 0; i < surf.indexCount; ++i) {
            uint32_t idx = data->indices[surf.firstIndex + i];
            mesh.indices.push_back(idx - surf.firstVertex);
        }
        // Tile-split the merged per-material mesh (128 m tiles:
        // per-tile bounds for frustum/LOD/shadow culling) and
        // build decimation LOD1..3 variants per tile. Small maps
        // stay one tile per material, exactly as before.
        std::vector<lod::MeshData<MapRenderVertex>> tiles =
            lod::SplitMeshTiles(mesh.vertices, mesh.indices, 128.0f);
        if (tiles.empty()) {
            out.surfaces.push_back(std::move(mesh));
            out.surfaceLods.push_back(MapSurfaceLods{});
            continue;
        }
        for (auto& tile : tiles) {
            MapSurfaceMesh tileMesh;
            tileMesh.materialName = mesh.materialName;
            tileMesh.color = mesh.color;
            tileMesh.vertices = std::move(tile.vertices);
            tileMesh.indices = std::move(tile.indices);
            tileMesh.bounds = tile.bounds;
            MapSurfaceLods lods;
            lod::LodSet<MapRenderVertex> decimated =
                lod::BuildDecimatedLods(
                    tileMesh.vertices, tileMesh.indices,
                    render::perfplan::ClassifySurface(
                        tileMesh.materialName));
            for (int lod = 0; lod < 3; ++lod) {
                if (!decimated.has[lod]) continue;
                MapSurfaceMesh& variant = lods.variants[lod];
                variant.materialName = tileMesh.materialName;
                variant.color = tileMesh.color;
                variant.vertices =
                    std::move(decimated.variants[lod].vertices);
                variant.indices =
                    std::move(decimated.variants[lod].indices);
                variant.bounds = decimated.variants[lod].bounds;
                lods.has[lod] = true;
            }
            out.surfaces.push_back(std::move(tileMesh));
            out.surfaceLods.push_back(std::move(lods));
        }
    }

    // --- spawn selection -------------------------------------------------
    auto score = [](const std::string& classname) {
        const std::string cn = Lower(classname);
        if (cn == "mp_dm_spawn") return 100;
        if (cn.rfind("mp_tdm_spawn", 0) == 0) return 90;
        if (cn.rfind("info_player", 0) == 0) return 80;
        if (Contains(cn, "spawn")) return 50;
        return 0;
    };
    int bestScore = 0;
    for (const auto& spawn : data->spawns) {
        int s = score(spawn.classname);
        if (s > bestScore) {
            bestScore = s;
            out.spawn = spawn;
            out.hasSpawn = true;
        }
    }
    if (!out.hasSpawn) {
        Vec3 c = data->bounds.Center();
        out.spawn.origin = {c.x, c.y, data->bounds.maxs.z};
        out.spawn.yaw = 0.0f;
        out.spawn.classname = "(map centre)";
        out.hasSpawn = true;
    }
    // Snap feet to the floor below (spawn origins float a little in
    // Radiant; dropping from metres up reads as a bug, not a spawn).
    float ground = out.world.GroundHeight(out.spawn.origin);
    if (ground > -1e5f && out.spawn.origin.z - ground < 3.0f)
        out.spawn.origin.z = ground + 0.05f;
    return out;
}

bool LoadMapText(const std::string& name, const std::string& text,
                 LoadedMap& out, std::string& error) {
    platform::FileData file;
    file.bytes.assign(text.begin(), text.end());
    assets::MapImportOptions options; // inches -> metres
    auto data = assets::ImportMap(name, file, options, error);
    if (!data) return false;
    out = BuildLoadedMap(std::move(data), name);
    return true;
}

bool LoadMapFile(const std::string& path, LoadedMap& out,
                 std::string& error) {
    const std::string want = path.empty() ? kDefaultMapPath : path;
    platform::FileSystem fs;
    fs.AddRoot(std::filesystem::current_path());
    fs.AddRoot(platform::FileSystem::ExeDir());
    fs.AddRoot(platform::FileSystem::ExeDir().parent_path());
    std::filesystem::path resolved = fs.Resolve(want);
    if (resolved.empty()) {
        error = "map file not found: " + want +
                " (cwd, exe dir and parent searched; set game.map)";
        return false;
    }
    platform::FileData file = fs.Read(want);
    if (!file.Ok()) {
        error = "map file unreadable: " + resolved.string();
        return false;
    }
    assets::MapImportOptions options;
    auto data = assets::ImportMap(want, file, options, error);
    if (!data) return false;
    out = BuildLoadedMap(std::move(data), resolved.string());
    Log(LogLevel::Info,
        "map: loaded '%s' (%zu surfaces, %zu collision brushes, "
        "%zu spawns, %zu lights, spawn %s at %.1f %.1f %.1f yaw %.0f)",
        out.path.c_str(), out.surfaces.size(), out.world.BrushCount(),
        out.data->spawns.size(), out.data->lights.size(),
        out.spawn.classname.c_str(), out.spawn.origin.x,
        out.spawn.origin.y, out.spawn.origin.z, out.spawn.yaw);
    return true;
}

// ---- weapon defs ------------------------------------------------------------

namespace {
// Mod overrides per base catalog id (SetMapCatalogWeaponOverride)
// and the registered new mod guns (SetMapModWeapons, ids 5+).
// Static storage: held Weapon instances point at these defs, so
// they are only replaced between matches.
std::array<std::optional<game::WeaponDef>, kWeaponCatalogCount>&
WeaponOverrides() {
    static std::array<std::optional<game::WeaponDef>,
                      kWeaponCatalogCount>
        overrides;
    return overrides;
}
std::vector<ModCatalogWeapon>& ModWeapons() {
    static std::vector<ModCatalogWeapon> weapons;
    return weapons;
}
int ClampCatalogId(int catalogId) {
    return std::clamp(catalogId, 0, MapWeaponCatalogCount() - 1);
}
} // namespace

int MapWeaponCatalogCount() {
    return kWeaponCatalogCount + int(ModWeapons().size());
}

void SetMapCatalogWeaponOverride(int catalogId,
                                 const game::WeaponDef* def) {
    if (catalogId < 0 || catalogId >= kWeaponCatalogCount) return;
    if (def) WeaponOverrides()[size_t(catalogId)] = *def;
    else WeaponOverrides()[size_t(catalogId)].reset();
}
void ClearMapCatalogWeaponOverrides() {
    for (auto& o : WeaponOverrides()) o.reset();
}

int SetMapModWeapons(std::vector<ModCatalogWeapon> weapons) {
    std::vector<ModCatalogWeapon> kept;
    for (ModCatalogWeapon& weapon : weapons) {
        if (int(kept.size()) >=
            kMaxWeaponCatalogCount - kWeaponCatalogCount)
            break;
        // Only firearms join the loot pool: melee/throwable defs
        // have no fire model, mag or viewmodel to loot.
        if (weapon.def.cls == game::WeaponClass::Melee ||
            weapon.def.cls == game::WeaponClass::Throwable)
            continue;
        if (weapon.id.empty()) continue;
        bool duplicate = false;
        for (const ModCatalogWeapon& existing : kept)
            if (existing.id == weapon.id) duplicate = true;
        if (!duplicate) kept.push_back(std::move(weapon));
    }
    ModWeapons() = std::move(kept);
    return int(ModWeapons().size());
}
void ClearMapModWeapons() { ModWeapons().clear(); }
bool IsMapModWeapon(int catalogId) {
    return catalogId >= kWeaponCatalogCount &&
           catalogId < MapWeaponCatalogCount();
}
int MapCatalogWeaponIdForModId(const std::string& modWeaponId) {
    for (size_t i = 0; i < ModWeapons().size(); ++i)
        if (ModWeapons()[i].id == modWeaponId)
            return kWeaponCatalogCount + int(i);
    return -1;
}
std::string MapCatalogWeaponModId(int catalogId) {
    if (!IsMapModWeapon(catalogId)) return "";
    return ModWeapons()[size_t(catalogId - kWeaponCatalogCount)].id;
}
std::vector<int> MapLootWeaponPool(uint32_t seed) {
    std::vector<int> pool;
    const int modCount = int(ModWeapons().size());
    // Mod guns first so they are discoverable in a normal loot
    // count; the seed rotation spreads which ones lead when the
    // list is longer than the match has weapon slots.
    const int modStart =
        modCount > 0 ? int(seed % uint32_t(modCount)) : 0;
    for (int i = 0; i < modCount; ++i)
        pool.push_back(kWeaponCatalogCount +
                       (modStart + i) % modCount);
    const int baseStart = int(seed % uint32_t(kWeaponCatalogCount));
    for (int i = 0; i < kWeaponCatalogCount; ++i)
        pool.push_back((baseStart + i) % kWeaponCatalogCount);
    return pool;
}

const game::WeaponDef& MapCatalogWeaponDef(int catalogId) {
    int clamped = ClampCatalogId(catalogId);
    if (clamped >= kWeaponCatalogCount)
        return ModWeapons()[size_t(clamped - kWeaponCatalogCount)]
            .def;
    if (WeaponOverrides()[size_t(clamped)])
        return *WeaponOverrides()[size_t(clamped)];
    static const std::array<game::WeaponDef, kWeaponCatalogCount> defs = [] {
        std::array<game::WeaponDef, kWeaponCatalogCount> d;
        // 0: AR-416 - auto/semi, simulated projectiles.
        game::WeaponDef& ar = d[0];
        ar.name = "AR-416";
        ar.cls = game::WeaponClass::AR;
        ar.ammo = game::AmmoType::Medium;
        ar.modes = {game::FireMode::Auto, game::FireMode::Semi};
        ar.rpm = 750.0f; ar.damage = 19.0f;
        ar.rangeFull = 45.0f; ar.rangeMin = 140.0f;
        ar.muzzleVelocity = 880.0f; ar.dragK = 0.00030f;
        ar.magSize = 30; ar.reloadTime = 2.1f; ar.tacticalReloadTime = 1.7f;
        ar.adsTime = 0.25f; ar.drawTime = 0.45f; ar.adsZoom = 1.35f;
        ar.hipSpreadDeg = 2.0f; ar.adsSpreadDeg = 0.06f;
        ar.spreadPerShotDeg = 0.13f; ar.spreadRecoverPerSec = 2.6f;
        ar.recoilPitch = 0.50f; ar.recoilYaw = 0.16f;
        ar.viewModel = "view_ar416"; ar.worldModel = "world_ar416";
        // 1: SMG-9 - fast, close range, hitscan.
        game::WeaponDef& smg = d[1];
        smg.name = "SMG-9";
        smg.cls = game::WeaponClass::SMG;
        smg.ammo = game::AmmoType::Light;
        smg.modes = {game::FireMode::Auto, game::FireMode::Semi,
                     game::FireMode::Burst};
        smg.burstCount = 3;
        smg.rpm = 950.0f; smg.damage = 13.0f;
        smg.rangeFull = 22.0f; smg.rangeMin = 70.0f;
        smg.damageMinScale = 0.40f;
        smg.muzzleVelocity = 400.0f; smg.hitscan = true;
        smg.magSize = 32; smg.reloadTime = 1.9f; smg.tacticalReloadTime = 1.5f;
        smg.adsTime = 0.18f; smg.drawTime = 0.35f; smg.adsZoom = 1.25f;
        smg.hipSpreadDeg = 2.6f; smg.adsSpreadDeg = 0.12f;
        smg.spreadPerShotDeg = 0.16f; smg.spreadRecoverPerSec = 3.2f;
        smg.recoilPitch = 0.32f; smg.recoilYaw = 0.12f;
        smg.viewModel = "view_smg9"; smg.worldModel = "world_smg9";
        // 2: SR-98 - bolt sniper, long-range projectiles. Iron zoom
        // is nominal; the 4x comes from its starting scope loot.
        game::WeaponDef& sr = d[2];
        sr.name = "SR-98";
        sr.cls = game::WeaponClass::Sniper;
        sr.ammo = game::AmmoType::Sniper;
        sr.modes = {game::FireMode::Bolt};
        sr.rpm = 42.0f; sr.damage = 95.0f; sr.headshotScale = 2.5f;
        sr.rangeFull = 300.0f; sr.rangeMin = 600.0f;
        sr.damageMinScale = 0.90f;
        sr.muzzleVelocity = 950.0f; sr.dragK = 0.00015f;
        sr.magSize = 5; sr.reloadTime = 3.4f; sr.tacticalReloadTime = 2.8f;
        sr.adsTime = 0.45f; sr.drawTime = 0.60f; sr.adsZoom = 1.35f;
        sr.hipSpreadDeg = 6.5f; sr.adsSpreadDeg = 0.01f;
        sr.spreadPerShotDeg = 0.50f; sr.spreadRecoverPerSec = 1.2f;
        sr.recoilPitch = 2.40f; sr.recoilYaw = 0.30f;
        sr.recoilRecoverPerSec = 3.5f;
        sr.viewModel = "view_sr98"; sr.worldModel = "world_sr98";
        // 3: SG-12 - pump shotgun, 8-pellet hitscan cone.
        game::WeaponDef& sg = d[3];
        sg.name = "SG-12";
        sg.cls = game::WeaponClass::Shotgun;
        sg.ammo = game::AmmoType::Shells;
        sg.modes = {game::FireMode::Pump};
        sg.rpm = 70.0f; sg.damage = 9.0f; sg.pellets = 8;
        sg.headshotScale = 1.5f;
        sg.rangeFull = 12.0f; sg.rangeMin = 38.0f;
        sg.damageMinScale = 0.25f;
        sg.muzzleVelocity = 380.0f; sg.hitscan = true;
        sg.magSize = 6; sg.reloadTime = 3.0f; sg.tacticalReloadTime = 2.4f;
        sg.adsTime = 0.30f; sg.drawTime = 0.50f; sg.adsZoom = 1.20f;
        sg.hipSpreadDeg = 3.4f; sg.adsSpreadDeg = 2.2f;
        sg.spreadPerShotDeg = 0.60f; sg.spreadRecoverPerSec = 2.0f;
        sg.recoilPitch = 1.90f; sg.recoilYaw = 0.35f;
        sg.recoilRecoverPerSec = 4.0f;
        sg.viewModel = "view_sg12"; sg.worldModel = "world_sg12";
        // 4: P9 - semi pistol, hitscan, fast draw.
        game::WeaponDef& p9 = d[4];
        p9.name = "P9";
        p9.cls = game::WeaponClass::Pistol;
        p9.ammo = game::AmmoType::Light;
        p9.modes = {game::FireMode::Semi};
        p9.rpm = 450.0f; p9.damage = 16.0f;
        p9.rangeFull = 18.0f; p9.rangeMin = 60.0f;
        p9.damageMinScale = 0.45f;
        p9.muzzleVelocity = 380.0f; p9.hitscan = true;
        p9.magSize = 15; p9.reloadTime = 1.6f; p9.tacticalReloadTime = 1.3f;
        p9.adsTime = 0.16f; p9.drawTime = 0.30f; p9.adsZoom = 1.20f;
        p9.hipSpreadDeg = 2.4f; p9.adsSpreadDeg = 0.15f;
        p9.spreadPerShotDeg = 0.22f; p9.spreadRecoverPerSec = 3.5f;
        p9.recoilPitch = 0.85f; p9.recoilYaw = 0.20f;
        p9.viewModel = "view_p9"; p9.worldModel = "world_p9";
        return d;
    }();
    return defs[size_t(clamped)];
}

int MapCatalogReserveAmmo(int catalogId) {
    int clamped = ClampCatalogId(catalogId);
    if (clamped >= kWeaponCatalogCount) {
        // ~6 magazines of reserve, like the base catalog, bounded
        // so a 200-round drum does not flood the ammo economy.
        const game::WeaponDef& def = MapCatalogWeaponDef(clamped);
        return std::clamp(def.magSize * 6, 12, 600);
    }
    static const int kReserve[kWeaponCatalogCount] = {180, 224, 35, 36, 90};
    return kReserve[size_t(clamped)];
}

int MapCatalogGunshotSoundId(int catalogId) {
    switch (MapCatalogWeaponDef(catalogId).cls) {
        case game::WeaponClass::SMG: return 1;
        case game::WeaponClass::Sniper:
        case game::WeaponClass::DMR: return 2;
        case game::WeaponClass::Shotgun: return 3;
        case game::WeaponClass::Pistol: return 4;
        default: return 0; // AR / LMG / anything else
    }
}

const game::WeaponDef& MapWeaponDef(int slot) {
    return MapCatalogWeaponDef(std::clamp(slot, 0, kWeaponSlots - 1));
}

int MapWeaponReserveAmmo(int slot) {
    return MapCatalogReserveAmmo(std::clamp(slot, 0, kWeaponSlots - 1));
}

namespace {

// Sight-line height / muzzle X per slot; BuildViewModel geometry is
// authored to match (session pose maths uses these without building).
constexpr float kSightZ[kWeaponCatalogCount] = {0.115f, 0.085f, 0.120f,
                                                 0.100f, 0.075f};
constexpr float kMuzzleX[kWeaponCatalogCount] = {0.62f, 0.50f, 0.78f,
                                                  0.68f, 0.28f};
constexpr float kBoreZ = 0.02f;

void ExpandBounds(Bounds& b, Vec3 p) {
    if (b.mins.x > b.maxs.x) { b.mins = p; b.maxs = p; return; }
    b.mins.x = std::min(b.mins.x, p.x); b.mins.y = std::min(b.mins.y, p.y);
    b.mins.z = std::min(b.mins.z, p.z);
    b.maxs.x = std::max(b.maxs.x, p.x); b.maxs.y = std::max(b.maxs.y, p.y);
    b.maxs.z = std::max(b.maxs.z, p.z);
}

void PushVert(MapSurfaceMesh& mesh, Vec3 pos, Vec3 normal, float u, float v) {
    MapRenderVertex vert;
    vert.pos[0] = pos.x; vert.pos[1] = pos.y; vert.pos[2] = pos.z;
    Vec3 n = normal.Normalized();
    vert.normal[0] = n.x; vert.normal[1] = n.y; vert.normal[2] = n.z;
    vert.uv[0] = u; vert.uv[1] = v;
    mesh.vertices.push_back(vert);
    ExpandBounds(mesh.bounds, pos);
}

// Box at centre with half extents; pitchDeg tilts the +X end up
// (mag/grip rake) in the XZ plane.
void AddBox(MapSurfaceMesh& mesh, Vec3 center, Vec3 half,
            float pitchDeg = 0.0f) {
    const float c = std::cos(DegToRad(pitchDeg));
    const float s = std::sin(DegToRad(pitchDeg));
    auto rot = [&](Vec3 p) {
        return Vec3{center.x + p.x * c - p.z * s, center.y + p.y,
                    center.z + p.x * s + p.z * c};
    };
    auto rotN = [&](Vec3 n) {
        return Vec3{n.x * c - n.z * s, n.y, n.x * s + n.z * c};
    };
    const Vec3 corners[8] = {
        {-half.x, -half.y, -half.z}, {half.x, -half.y, -half.z},
        {half.x, half.y, -half.z},   {-half.x, half.y, -half.z},
        {-half.x, -half.y, half.z},  {half.x, -half.y, half.z},
        {half.x, half.y, half.z},    {-half.x, half.y, half.z}};
    const int faces[6][4] = {{0, 1, 2, 3}, {4, 7, 6, 5}, {0, 4, 5, 1},
                             {1, 5, 6, 2}, {2, 6, 7, 3}, {3, 7, 4, 0}};
    const Vec3 normals[6] = {{0, 0, -1}, {0, 0, 1}, {0, -1, 0},
                             {1, 0, 0},  {0, 1, 0}, {-1, 0, 0}};
    for (int f = 0; f < 6; ++f) {
        uint32_t base = (uint32_t)mesh.vertices.size();
        for (int i = 0; i < 4; ++i)
            PushVert(mesh, rot(corners[faces[f][i]]), rotN(normals[f]),
                     (i == 1 || i == 2) ? 1.0f : 0.0f, i >= 2 ? 1.0f : 0.0f);
        mesh.indices.insert(mesh.indices.end(),
                            {base, base + 1, base + 2, base, base + 2, base + 3});
    }
}

// Cylinder along +X from x0 to x1 (barrel, suppressor, optic tube).
void AddCylinderX(MapSurfaceMesh& mesh, float x0, float x1, float cy,
                  float cz, float r0, float r1, bool capEnd = true) {
    constexpr int kSides = 12;
    uint32_t base = (uint32_t)mesh.vertices.size();
    for (int ring = 0; ring < 2; ++ring) {
        float x = ring == 0 ? x0 : x1;
        float r = ring == 0 ? r0 : r1;
        for (int i = 0; i <= kSides; ++i) {
            float ang = (float)i / kSides * 2.0f * kPi;
            Vec3 dir{0, std::cos(ang), std::sin(ang)};
            PushVert(mesh, {x, cy + dir.y * r, cz + dir.z * r}, dir,
                     (float)i / kSides, (float)ring);
        }
    }
    for (int i = 0; i < kSides; ++i) {
        uint32_t a0 = base + i, a1 = base + i + 1;
        uint32_t b0 = base + (kSides + 1) + i, b1 = b0 + 1;
        mesh.indices.insert(mesh.indices.end(), {a0, b0, a1, a1, b0, b1});
    }
    if (capEnd) {
        uint32_t centre = (uint32_t)mesh.vertices.size();
        PushVert(mesh, {x1, cy, cz}, {1, 0, 0}, 0.5f, 0.5f);
        for (int i = 0; i < kSides; ++i) {
            uint32_t a = base + (kSides + 1) + i;
            mesh.indices.insert(mesh.indices.end(), {centre, a + 1, a});
        }
    }
}

void AddQuad(MapSurfaceMesh& mesh, Vec3 a, Vec3 b, Vec3 c, Vec3 d,
             Vec3 normal) {
    uint32_t base = (uint32_t)mesh.vertices.size();
    PushVert(mesh, a, normal, 0, 0);
    PushVert(mesh, b, normal, 1, 0);
    PushVert(mesh, c, normal, 1, 1);
    PushVert(mesh, d, normal, 0, 1);
    mesh.indices.insert(mesh.indices.end(),
                        {base, base + 1, base + 2, base, base + 2, base + 3});
}

// Tube between two points (roll cage, chute lines, fuselage).
void AddTube(MapSurfaceMesh& mesh, Vec3 a, Vec3 b, float r0, float r1,
             int sides = 10, bool capEnds = true) {
    Vec3 axis = (b - a).Normalized();
    if (axis.Length() < 0.5f) return;
    Vec3 ref = std::fabs(axis.z) > 0.9f ? Vec3{1, 0, 0} : Vec3{0, 0, 1};
    Vec3 u = ref.Cross(axis).Normalized();
    Vec3 v = axis.Cross(u).Normalized();
    uint32_t base = (uint32_t)mesh.vertices.size();
    for (int ring = 0; ring < 2; ++ring) {
        Vec3 c = ring == 0 ? a : b;
        float r = ring == 0 ? r0 : r1;
        for (int i = 0; i <= sides; ++i) {
            float ang = (float)i / (float)sides * 2.0f * kPi;
            Vec3 dir = u * std::cos(ang) + v * std::sin(ang);
            PushVert(mesh, c + dir * r, dir, (float)i / (float)sides,
                     (float)ring);
        }
    }
    for (int i = 0; i < sides; ++i) {
        uint32_t a0 = base + i, a1 = a0 + 1;
        uint32_t b0 = base + (sides + 1) + i, b1 = b0 + 1;
        mesh.indices.insert(mesh.indices.end(), {a0, b0, a1, a1, b0, b1});
    }
    if (capEnds) {
        for (int ring = 0; ring < 2; ++ring) {
            Vec3 c = ring == 0 ? a : b;
            Vec3 n = ring == 0 ? axis * -1.0f : axis;
            uint32_t centre = (uint32_t)mesh.vertices.size();
            PushVert(mesh, c, n, 0.5f, 0.5f);
            uint32_t ringBase = base + ring * (sides + 1);
            for (int i = 0; i < sides; ++i) {
                if (ring == 0)
                    mesh.indices.insert(mesh.indices.end(),
                        {centre, ringBase + i, ringBase + i + 1});
                else
                    mesh.indices.insert(mesh.indices.end(),
                        {centre, ringBase + i + 1, ringBase + i});
            }
        }
    }
}

struct PartBuilder {
    MapSurfaceMesh meshes[(size_t)ViewModelMaterial::Count];
    PartBuilder() {
        for (auto& m : meshes) {
            m.bounds.mins = {1e30f, 1e30f, 1e30f};
            m.bounds.maxs = {-1e30f, -1e30f, -1e30f};
        }
    }
    MapSurfaceMesh& Of(ViewModelMaterial kind) {
        return meshes[(size_t)kind];
    }
    void Box(ViewModelMaterial kind, Vec3 center, Vec3 half,
             float pitchDeg = 0.0f) {
        AddBox(Of(kind), center, half, pitchDeg);
    }
    void Cyl(ViewModelMaterial kind, float x0, float x1, float cy, float cz,
             float r0, float r1, bool cap = true) {
        AddCylinderX(Of(kind), x0, x1, cy, cz, r0, r1, cap);
    }
};

} // namespace

// ---- procedural viewmodel from stats (mod guns) -----------------------
// A mod .weapondef carries stats, not a model, so the gun's shape
// is derived from those stats: two mod guns with different stats
// look different, and the same def builds identical geometry on
// every peer. See map_app.h for the mapping.
ViewModelMetrics ViewModelMetricsForDef(const game::WeaponDef& def) {
    using C = game::WeaponClass;
    float baseMuzzle = 0.62f, baseSight = 0.115f, bore = kBoreZ;
    float rangeRef = 45.0f; // rangeFull that reads as "standard"
    switch (def.cls) {
        case C::Pistol:
            baseMuzzle = 0.28f; baseSight = 0.075f; bore = 0.035f;
            rangeRef = 18.0f; break;
        case C::SMG:
            baseMuzzle = 0.50f; baseSight = 0.085f;
            rangeRef = 22.0f; break;
        case C::AR: break;
        case C::LMG:
            baseMuzzle = 0.70f; rangeRef = 60.0f; break;
        case C::DMR:
            baseMuzzle = 0.74f; baseSight = 0.120f;
            rangeRef = 120.0f; break;
        case C::Sniper:
            baseMuzzle = 0.78f; baseSight = 0.120f;
            rangeRef = 300.0f; break;
        case C::Shotgun:
            baseMuzzle = 0.68f; baseSight = 0.100f;
            rangeRef = 12.0f; break;
        default: break; // melee/throwable: AR-sized fallback
    }
    // Longer effective range / faster muzzle = longer barrel.
    float rangeT = Clamp(def.rangeFull / std::max(1.0f, rangeRef),
                         0.0f, 2.0f);
    float velocityT = Clamp((def.muzzleVelocity - 350.0f) / 650.0f,
                            0.0f, 1.0f);
    float lengthScale = 0.82f + 0.14f * rangeT + 0.08f * velocityT;
    ViewModelMetrics metrics;
    metrics.muzzleX = Clamp(baseMuzzle * lengthScale, 0.18f, 1.05f);
    // A high-zoom gun carries its sight line higher (scope tube).
    metrics.sightZ = baseSight +
                     Clamp((def.adsZoom - 1.35f) * 0.012f, 0.0f, 0.045f);
    metrics.boreZ = bore;
    return metrics;
}

ViewModelMetrics MapCatalogViewModelMetrics(int catalogId) {
    int clamped = ClampCatalogId(catalogId);
    if (clamped >= kWeaponCatalogCount)
        return ViewModelMetricsForDef(MapCatalogWeaponDef(clamped));
    return {kMuzzleX[clamped], kSightZ[clamped],
            clamped == 4 ? 0.035f : kBoreZ};
}

ViewModel BuildViewModelForDef(const game::WeaponDef& def) {
    using M = ViewModelMaterial;
    using C = game::WeaponClass;
    const ViewModelMetrics metrics = ViewModelMetricsForDef(def);
    const float muzzleX = metrics.muzzleX;
    const float sightZ = metrics.sightZ;
    const float boreZ = metrics.boreZ;
    const bool pistol = def.cls == C::Pistol;
    const bool shotgun = def.cls == C::Shotgun;
    const bool sniper = def.cls == C::Sniper || def.cls == C::DMR;
    const bool lmg = def.cls == C::LMG;
    bool bolt = false, pump = false;
    for (game::FireMode mode : def.modes) {
        bolt |= mode == game::FireMode::Bolt;
        pump |= mode == game::FireMode::Pump;
    }
    // Bore fattens with pellet count and per-shot damage.
    const float boreR = Clamp(0.009f + 0.0012f * float(def.pellets - 1) +
                                  def.damage * 0.00006f,
                              0.009f, 0.024f);
    // Magazine drop grows (log-ish) with capacity.
    const float magDrop =
        Clamp(0.10f + 0.055f * std::log2(std::max(1.0f,
                                                 float(def.magSize) /
                                                     5.0f) +
                                         1.0f),
              0.10f, 0.34f);
    const bool boxMag = lmg || def.magSize >= 50;
    // Furniture: wood on classic long guns, polymer elsewhere; a
    // very hard-kicking gun gets a bulkier stock.
    const M furniture = (shotgun || sniper) ? M::Wood : M::Polymer;
    const float stockBulk =
        Clamp(0.036f + def.recoilPitch * 0.010f, 0.036f, 0.075f);

    PartBuilder b;
    if (pistol) {
        const float slide = muzzleX; // whole gun is the slide
        b.Box(M::Gunmetal, {slide * 0.42f, 0, boreZ},
              {slide * 0.46f, 0.020f + boreR * 0.3f, 0.032f});
        b.Box(M::Gunmetal, {slide * 0.40f, 0, boreZ - 0.040f},
              {slide * 0.42f, 0.018f, 0.020f});
        b.Box(M::Accent, {slide * 0.62f, -0.021f, boreZ},
              {slide * 0.18f, 0.003f, 0.014f});
        b.Cyl(M::Gunmetal, slide * 0.82f, muzzleX, 0, boreZ, boreR,
              boreR);
        // Grip length follows magazine capacity.
        b.Box(M::Polymer, {-0.015f, 0, -0.045f - magDrop * 0.30f},
              {0.032f, 0.021f, 0.045f + magDrop * 0.30f}, -14.0f);
        b.Box(M::Gunmetal, {0.055f, 0, -0.045f},
              {0.045f, 0.007f, 0.028f}); // trigger guard
        b.Box(M::Gunmetal, {-0.02f, 0, sightZ - 0.012f},
              {0.012f, 0.016f, 0.012f}); // rear sight
        b.Box(M::Gunmetal, {slide * 0.78f, 0, sightZ - 0.010f},
              {0.006f, 0.005f, 0.010f}); // front post
    } else {
        const float handguardEnd = muzzleX - 0.16f;
        const float handguardLen =
            std::max(0.10f, handguardEnd - 0.18f);
        // Receiver thickness grows with damage (heavier action).
        const float receiverHalfY =
            Clamp(0.022f + def.damage * 0.00008f, 0.022f, 0.036f);
        b.Box(M::Gunmetal, {0.02f, 0, 0},
              {0.16f, receiverHalfY, 0.045f});
        b.Box(M::Gunmetal, {0.04f, 0, 0.055f},
              {0.17f, 0.014f, 0.012f}); // top rail
        b.Box(M::Accent, {0.05f, -receiverHalfY - 0.001f, 0.01f},
              {0.05f, 0.003f, 0.018f}); // ejection-port accent
        b.Box(M::Gunmetal, {-0.16f, 0, 0.03f},
              {0.02f, 0.012f, 0.02f}); // charging handle
        // Handguard + barrel + muzzle device sized by bore.
        b.Box(furniture, {0.18f + handguardLen * 0.5f, 0, 0.005f},
              {handguardLen * 0.5f, 0.030f, 0.038f});
        // Cooling slots on fast-firing guns.
        if (def.rpm >= 800.0f)
            for (int i = 0; i < 3; ++i)
                b.Box(M::Accent,
                      {0.24f + float(i) * handguardLen * 0.28f,
                       -0.031f, 0.005f},
                      {0.018f, 0.002f, 0.010f});
        b.Cyl(M::Gunmetal, handguardEnd - 0.03f, muzzleX - 0.04f, 0,
              boreZ, boreR, boreR, false);
        b.Cyl(M::Gunmetal, muzzleX - 0.04f, muzzleX, 0, boreZ,
              boreR + 0.004f, boreR + 0.004f);
        if (shotgun || pump) { // tube magazine + pump grip
            b.Cyl(M::Gunmetal, 0.16f, muzzleX - 0.06f, 0, -0.035f,
                  boreR + 0.003f, boreR + 0.003f, false);
            b.Box(furniture, {0.36f, 0, -0.035f},
                  {0.09f, 0.032f, 0.030f});
        } else if (def.cls != C::SMG) { // gas block
            b.Box(M::Gunmetal, {handguardEnd - 0.02f, 0, 0.045f},
                  {0.015f, 0.010f, 0.025f});
        }
        // Stock + butt plate (bulk from recoil).
        const float stockLen = def.cls == C::SMG ? 0.16f : 0.22f;
        b.Box(furniture, {-0.18f - stockLen * 0.5f, 0, -0.012f},
              {stockLen * 0.5f, 0.020f, stockBulk});
        b.Box(M::Polymer, {-0.18f - stockLen, 0, -0.02f},
              {0.014f, 0.024f, stockBulk + 0.030f});
        if (sniper) // cheek riser
            b.Box(M::Polymer, {-0.30f, 0, 0.045f},
                  {0.09f, 0.022f, 0.018f});
        // Grip, trigger guard, magazine.
        b.Box(M::Polymer, {-0.09f, 0, -0.10f},
              {0.028f, 0.020f, 0.075f}, -18.0f);
        b.Box(M::Gunmetal, {0.0f, 0, -0.062f},
              {0.07f, 0.008f, 0.010f});
        if (!shotgun && !pump) {
            if (boxMag) { // belt box / drum under the receiver
                b.Box(M::Gunmetal, {0.07f, 0, -0.045f - magDrop * 0.45f},
                      {0.075f, 0.045f, magDrop * 0.48f});
                b.Box(M::Accent,
                      {0.07f, -0.046f, -0.045f - magDrop * 0.45f},
                      {0.05f, 0.002f, 0.03f});
            } else {
                const float magRake = def.cls == C::SMG ? 4.0f : 14.0f;
                b.Box(M::Gunmetal,
                      {0.07f, 0, -0.045f - magDrop * 0.35f},
                      {0.032f, 0.018f, magDrop * 0.38f},
                      magRake * 0.5f);
                b.Box(M::Gunmetal,
                      {0.07f + magDrop * 0.16f, 0,
                       -0.045f - magDrop * 0.82f},
                      {0.030f, 0.017f, magDrop * 0.30f}, magRake);
                b.Box(M::Accent,
                      {0.07f + magDrop * 0.22f, 0,
                       -0.045f - magDrop * 1.08f},
                      {0.034f, 0.019f, 0.012f}, magRake);
            }
        }
        if (bolt) // bolt handle
            b.Box(M::Gunmetal, {-0.06f, -0.045f, 0.01f},
                  {0.012f, 0.03f, 0.012f});
        if (lmg || sniper) { // folded bipod legs
            float bipodX = std::min(0.34f, handguardEnd - 0.05f);
            b.Cyl(M::Gunmetal, bipodX, bipodX + 0.18f, -0.035f,
                  -0.03f, 0.007f, 0.007f);
            b.Cyl(M::Gunmetal, bipodX, bipodX + 0.18f, 0.035f,
                  -0.03f, 0.007f, 0.007f);
        }
        if (def.adsZoom >= 3.0f) {
            // Baked scope tube for high-zoom defs (the optic
            // attachment overlay can still replace the zoom).
            float tubeR = Clamp(0.016f + def.adsZoom * 0.002f,
                                0.020f, 0.034f);
            b.Box(M::Gunmetal, {-0.02f, 0, sightZ - 0.035f},
                  {0.018f, 0.013f, 0.018f});
            b.Box(M::Gunmetal, {0.08f, 0, sightZ - 0.035f},
                  {0.018f, 0.013f, 0.018f});
            b.Cyl(M::Gunmetal, -0.09f, 0.15f, 0, sightZ, tubeR,
                  tubeR, false);
            b.Cyl(M::Lens, 0.148f, 0.153f, 0, sightZ, tubeR * 0.85f,
                  tubeR * 0.85f);
            b.Cyl(M::Lens, -0.093f, -0.088f, 0, sightZ,
                  tubeR * 0.8f, tubeR * 0.8f);
            b.Box(M::Gunmetal, {0.03f, 0, sightZ + tubeR + 0.008f},
                  {0.022f, 0.022f, 0.016f}); // turret
        } else { // iron sights
            b.Box(M::Gunmetal, {-0.10f, 0, sightZ - 0.014f},
                  {0.014f, 0.016f, 0.014f});
            b.Box(M::Gunmetal, {handguardEnd - 0.02f, 0,
                                sightZ - 0.016f},
                  {0.008f, 0.006f, 0.016f});
        }
    }

    ViewModel vm;
    vm.muzzleLocal = {muzzleX, 0, boreZ};
    vm.sightLocal = {0.02f, 0, sightZ};
    for (size_t i = 0; i < (size_t)M::Count; ++i) {
        if (b.meshes[i].indices.empty()) continue;
        ViewModelPart part;
        part.material = (M)i;
        part.mesh = std::move(b.meshes[i]);
        vm.parts.push_back(std::move(part));
    }
    return vm;
}

ViewModel BuildViewModel(int catalogId) {
    if (IsMapModWeapon(catalogId))
        return BuildViewModelForDef(MapCatalogWeaponDef(catalogId));
    const int slot = std::clamp(catalogId, 0, kWeaponCatalogCount - 1);
    using M = ViewModelMaterial;
    PartBuilder b;
    const bool smg = slot == 1, sniper = slot == 2;
    const bool shotgun = slot == 3, pistol = slot == 4;
    const float sightZ = kSightZ[slot];
    const float muzzleX = kMuzzleX[slot];

    if (pistol) {
        // Slide + frame + raked grip (mag inside), iron sights.
        b.Box(M::Gunmetal, {0.10f, 0, 0.035f}, {0.13f, 0.020f, 0.032f});
        b.Box(M::Gunmetal, {0.09f, 0, -0.005f}, {0.12f, 0.018f, 0.020f});
        b.Box(M::Accent, {0.16f, -0.021f, 0.035f}, {0.05f, 0.003f, 0.014f});
        b.Cyl(M::Gunmetal, 0.20f, muzzleX, 0, 0.035f, 0.011f, 0.011f);
        b.Box(M::Polymer, {-0.015f, 0, -0.095f}, {0.032f, 0.021f, 0.085f},
              -14.0f); // grip
        b.Box(M::Gunmetal, {0.055f, 0, -0.045f}, {0.045f, 0.007f, 0.028f});
        b.Box(M::Gunmetal, {-0.045f, 0, 0.030f}, {0.018f, 0.014f, 0.026f});
        b.Box(M::Gunmetal, {-0.02f, 0, sightZ - 0.012f},
              {0.012f, 0.016f, 0.012f}); // rear sight
        b.Box(M::Gunmetal, {0.20f, 0, sightZ - 0.010f},
              {0.006f, 0.005f, 0.010f}); // front post
        ViewModel vm;
        vm.muzzleLocal = {muzzleX, 0, 0.035f};
        vm.sightLocal = {0.02f, 0, sightZ};
        for (size_t i = 0; i < (size_t)M::Count; ++i) {
            if (b.meshes[i].indices.empty()) continue;
            ViewModelPart part;
            part.material = (M)i;
            part.mesh = std::move(b.meshes[i]);
            vm.parts.push_back(std::move(part));
        }
        return vm;
    }

    const float handguardLen = smg ? 0.16f : sniper ? 0.30f
                               : shotgun ? 0.26f : 0.24f;
    const float handguardEnd = 0.18f + handguardLen;

    // Receiver + top rail + ejection-port accent (right side, -Y).
    b.Box(M::Gunmetal, {0.02f, 0, 0}, {0.16f, 0.026f, 0.045f});
    b.Box(M::Gunmetal, {0.04f, 0, 0.055f}, {0.17f, 0.014f, 0.012f});
    b.Box(M::Accent, {0.05f, -0.027f, 0.01f}, {0.05f, 0.003f, 0.018f});
    b.Box(M::Gunmetal, {-0.16f, 0, 0.03f}, {0.02f, 0.012f, 0.02f}); // charging hdl
    // Handguard + barrel + plain muzzle (devices are overlays).
    b.Box(sniper || shotgun ? M::Wood : M::Polymer,
          {0.18f + handguardLen * 0.5f, 0, 0.005f},
          {handguardLen * 0.5f, 0.030f, 0.038f});
    b.Cyl(M::Gunmetal, handguardEnd - 0.03f, muzzleX - 0.04f, 0, kBoreZ,
          shotgun ? 0.016f : 0.011f, shotgun ? 0.016f : 0.011f, false);
    b.Cyl(M::Gunmetal, muzzleX - 0.04f, muzzleX, 0, kBoreZ,
          shotgun ? 0.020f : 0.015f, shotgun ? 0.020f : 0.015f);
    if (shotgun) { // tube magazine + pump under the barrel
        b.Cyl(M::Gunmetal, 0.16f, muzzleX - 0.06f, 0, -0.035f, 0.014f,
              0.014f, false);
        b.Box(M::Wood, {0.36f, 0, -0.035f}, {0.09f, 0.032f, 0.030f});
    } else if (!smg) { // gas block
        b.Box(M::Gunmetal, {handguardEnd - 0.02f, 0, 0.045f},
              {0.015f, 0.010f, 0.025f});
    }
    // Stock + butt plate.
    const float stockLen = smg ? 0.16f : 0.22f;
    b.Box(sniper || shotgun ? M::Wood : M::Polymer,
          {-0.18f - stockLen * 0.5f, 0, -0.012f},
          {stockLen * 0.5f, 0.020f, 0.042f});
    b.Box(M::Polymer, {-0.18f - stockLen, 0, -0.02f},
          {0.014f, 0.024f, 0.072f});
    if (sniper) // cheek riser
        b.Box(M::Polymer, {-0.30f, 0, 0.045f}, {0.09f, 0.022f, 0.018f});
    // Grip, trigger guard, magazine (two raked boxes = curve).
    b.Box(M::Polymer, {-0.09f, 0, -0.10f}, {0.028f, 0.020f, 0.075f}, -18.0f);
    b.Box(M::Gunmetal, {0.0f, 0, -0.062f}, {0.07f, 0.008f, 0.010f});
    if (!shotgun) {
        const float magDrop = smg ? 0.24f : sniper ? 0.13f : 0.20f;
        const float magRake = smg ? 4.0f : sniper ? 6.0f : 14.0f;
        b.Box(M::Gunmetal, {0.07f, 0, -0.045f - magDrop * 0.35f},
              {0.032f, 0.018f, magDrop * 0.38f}, magRake * 0.5f);
        b.Box(M::Gunmetal,
              {0.07f + magDrop * 0.16f, 0, -0.045f - magDrop * 0.82f},
              {0.030f, 0.017f, magDrop * 0.30f}, magRake);
        b.Box(M::Accent,
              {0.07f + magDrop * 0.22f, 0, -0.045f - magDrop * 1.08f},
              {0.034f, 0.019f, 0.012f}, magRake); // baseplate
    }
    if (sniper) { // bolt handle + folded bipod legs
        b.Box(M::Gunmetal, {-0.06f, -0.045f, 0.01f}, {0.012f, 0.03f, 0.012f});
        b.Cyl(M::Gunmetal, 0.34f, 0.52f, -0.035f, -0.03f, 0.007f, 0.007f);
        b.Cyl(M::Gunmetal, 0.34f, 0.52f, 0.035f, -0.03f, 0.007f, 0.007f);
    }
    // Iron sights on every base gun; optics are overlays.
    b.Box(M::Gunmetal, {-0.10f, 0, sightZ - 0.014f},
          {0.014f, 0.016f, 0.014f});
    b.Box(M::Gunmetal, {handguardEnd - 0.02f, 0, sightZ - 0.016f},
          {0.008f, 0.006f, 0.016f});

    ViewModel vm;
    vm.muzzleLocal = {muzzleX, 0, kBoreZ};
    vm.sightLocal = {0.02f, 0, sightZ};
    for (size_t i = 0; i < (size_t)M::Count; ++i) {
        if (b.meshes[i].indices.empty()) continue;
        ViewModelPart part;
        part.material = (M)i;
        part.mesh = std::move(b.meshes[i]);
        vm.parts.push_back(std::move(part));
    }
    return vm;
}

ViewModel BuildAttachmentModel(int catalogId, int attachmentId) {
    const int slot = ClampCatalogId(catalogId);
    using M = ViewModelMaterial;
    using A = game::AttachmentId;
    PartBuilder b;
    const ViewModelMetrics metrics = MapCatalogViewModelMetrics(slot);
    const float sightZ = metrics.sightZ;
    const float muzzleX = metrics.muzzleX;
    const float boreZ = metrics.boreZ;
    switch (A(attachmentId)) {
        case A::RedDot: // short tube + lenses on a riser
            b.Box(M::Gunmetal, {0.02f, 0, sightZ - 0.033f},
                  {0.030f, 0.012f, 0.018f});
            b.Cyl(M::Gunmetal, -0.03f, 0.07f, 0, sightZ, 0.026f, 0.026f,
                  false);
            b.Cyl(M::Lens, 0.068f, 0.073f, 0, sightZ, 0.022f, 0.022f);
            b.Cyl(M::Lens, -0.033f, -0.028f, 0, sightZ, 0.022f, 0.022f);
            b.Box(M::Accent, {0.02f, -0.027f, sightZ},
                  {0.020f, 0.003f, 0.008f}); // battery cap stripe
            break;
        case A::Scope2x: // medium tube, small bells, turret
            b.Box(M::Gunmetal, {-0.02f, 0, sightZ - 0.035f},
                  {0.018f, 0.013f, 0.018f});
            b.Box(M::Gunmetal, {0.08f, 0, sightZ - 0.035f},
                  {0.018f, 0.013f, 0.018f});
            b.Cyl(M::Gunmetal, -0.07f, 0.13f, 0, sightZ, 0.021f, 0.021f,
                  false);
            b.Cyl(M::Gunmetal, 0.10f, 0.14f, 0, sightZ, 0.021f, 0.028f,
                  false);
            b.Cyl(M::Lens, 0.138f, 0.143f, 0, sightZ, 0.024f, 0.024f);
            b.Cyl(M::Lens, -0.073f, -0.068f, 0, sightZ, 0.018f, 0.018f);
            b.Box(M::Gunmetal, {0.03f, 0, sightZ + 0.028f},
                  {0.022f, 0.022f, 0.016f});
            break;
        case A::Scope4x: // long tube, big bells, turret
            b.Box(M::Gunmetal, {-0.02f, 0, sightZ - 0.038f},
                  {0.02f, 0.014f, 0.02f});
            b.Box(M::Gunmetal, {0.10f, 0, sightZ - 0.038f},
                  {0.02f, 0.014f, 0.02f});
            b.Cyl(M::Gunmetal, -0.10f, 0.16f, 0, sightZ, 0.024f, 0.024f,
                  false);
            b.Cyl(M::Gunmetal, 0.13f, 0.17f, 0, sightZ, 0.024f, 0.035f,
                  false);
            b.Cyl(M::Gunmetal, -0.13f, -0.09f, 0, sightZ, 0.032f, 0.024f,
                  false);
            b.Cyl(M::Lens, 0.168f, 0.173f, 0, sightZ, 0.031f, 0.031f);
            b.Cyl(M::Lens, -0.133f, -0.128f, 0, sightZ, 0.028f, 0.028f);
            b.Box(M::Gunmetal, {0.03f, 0, sightZ + 0.035f},
                  {0.026f, 0.026f, 0.020f});
            break;
        case A::Suppressor: // fat can past the muzzle
            b.Cyl(M::Gunmetal, muzzleX - 0.02f, muzzleX + 0.16f, 0, boreZ,
                  0.024f, 0.024f);
            b.Cyl(M::Accent, muzzleX + 0.10f, muzzleX + 0.115f, 0, boreZ,
                  0.025f, 0.025f, false); // heat ring
            break;
        case A::Compensator: // slotted brake past the muzzle
            b.Cyl(M::Gunmetal, muzzleX - 0.01f, muzzleX + 0.07f, 0, boreZ,
                  0.020f, 0.018f);
            for (int i = 0; i < 3; ++i)
                b.Box(M::Accent,
                      {muzzleX + 0.015f + i * 0.02f, 0, boreZ + 0.018f},
                      {0.006f, 0.014f, 0.006f}); // top ports
            break;
        case A::Grip: // vertical foregrip under the handguard
            b.Box(M::Polymer, {slot == 3 ? 0.24f : 0.30f, 0, -0.085f},
                  {0.024f, 0.018f, 0.055f}, -10.0f);
            b.Box(M::Accent, {slot == 3 ? 0.235f : 0.295f, 0, -0.135f},
                  {0.026f, 0.019f, 0.008f}, -10.0f);
            break;
        case A::ExtendedMag: // mag extension below the base mag
            if (slot == 4) { // pistol: longer grip base
                b.Box(M::Gunmetal, {-0.035f, 0, -0.185f},
                      {0.030f, 0.019f, 0.035f}, -14.0f);
                b.Box(M::Accent, {-0.045f, 0, -0.215f},
                      {0.034f, 0.021f, 0.010f}, -14.0f);
            } else if (slot == 3) { // shotgun: longer tube
                b.Cyl(M::Gunmetal, muzzleX - 0.10f, muzzleX + 0.02f, 0,
                      -0.035f, 0.016f, 0.016f);
            } else {
                const float drop = slot == 1 ? 0.24f : slot == 2 ? 0.13f
                                                                 : 0.20f;
                const float rake = slot == 1 ? 4.0f : slot == 2 ? 6.0f
                                                                 : 14.0f;
                b.Box(M::Gunmetal,
                      {0.07f + drop * 0.30f, 0, -0.045f - drop * 1.22f},
                      {0.029f, 0.016f, drop * 0.28f}, rake);
                b.Box(M::Accent,
                      {0.07f + drop * 0.38f, 0, -0.045f - drop * 1.48f},
                      {0.033f, 0.018f, 0.012f}, rake);
            }
            break;
        case A::Laser: // side box + emissive lens at the front
            b.Box(M::Gunmetal, {slot == 4 ? 0.14f : 0.34f, -0.038f, 0.01f},
                  {0.045f, 0.016f, 0.022f});
            b.Cyl(M::Lens, slot == 4 ? 0.185f : 0.385f,
                  slot == 4 ? 0.192f : 0.392f, -0.038f, 0.01f, 0.009f,
                  0.009f);
            break;
        default: break;
    }
    ViewModel vm;
    vm.muzzleLocal = {muzzleX, 0, boreZ};
    vm.sightLocal = {0.02f, 0, sightZ};
    for (size_t i = 0; i < (size_t)M::Count; ++i) {
        if (b.meshes[i].indices.empty()) continue;
        ViewModelPart part;
        part.material = (M)i;
        part.mesh = std::move(b.meshes[i]);
        vm.parts.push_back(std::move(part));
    }
    return vm;
}

MapSurfaceMesh BuildUnitQuad() {
    MapSurfaceMesh mesh;
    mesh.bounds.mins = {1e30f, 1e30f, 1e30f};
    mesh.bounds.maxs = {-1e30f, -1e30f, -1e30f};
    AddQuad(mesh, {-0.5f, -0.5f, 0}, {0.5f, -0.5f, 0}, {0.5f, 0.5f, 0},
            {-0.5f, 0.5f, 0}, {0, 0, 1});
    return mesh;
}

MapSurfaceMesh BuildUnitBox() {
    MapSurfaceMesh mesh;
    mesh.bounds.mins = {1e30f, 1e30f, 1e30f};
    mesh.bounds.maxs = {-1e30f, -1e30f, -1e30f};
    AddBox(mesh, {0, 0, 0}, {0.5f, 0.5f, 0.5f});
    return mesh;
}

MapSurfaceMesh BuildMuzzleFlashMesh() {
    MapSurfaceMesh mesh;
    mesh.bounds.mins = {1e30f, 1e30f, 1e30f};
    mesh.bounds.maxs = {-1e30f, -1e30f, -1e30f};
    // Core cone + two crossed fins, +X from the muzzle.
    AddCylinderX(mesh, 0.0f, 0.30f, 0, 0, 0.045f, 0.004f);
    AddQuad(mesh, {0, 0, -0.09f}, {0.34f, 0, 0}, {0, 0, 0.09f}, {0, 0, 0},
            {0, 1, 0});
    AddQuad(mesh, {0, -0.09f, 0}, {0.34f, 0, 0}, {0, 0.09f, 0}, {0, 0, 0},
            {0, 0, 1});
    return mesh;
}

std::vector<BotPart> BuildBotMesh(
    const engine::lobby::CosmeticLook& look) {
    using M = BotMaterial;
    using K = BotPartKind;
    std::vector<BotPart> parts;
    auto meshFor = [&](K kind, M mat, Vec3 pivot) -> MapSurfaceMesh& {
        for (BotPart& part : parts)
            if (part.kind == kind && part.material == mat)
                return part.mesh;
        BotPart part;
        part.kind = kind;
        part.material = mat;
        part.pivot = pivot;
        part.mesh.bounds.mins = {1e30f, 1e30f, 1e30f};
        part.mesh.bounds.maxs = {-1e30f, -1e30f, -1e30f};
        parts.push_back(std::move(part));
        return parts.back().mesh;
    };
    // Box in mannequin space; stored relative to the part pivot.
    auto box = [&](K kind, M mat, Vec3 pivot, Vec3 center, Vec3 half,
                   float pitch = 0.0f) {
        AddBox(meshFor(kind, mat, pivot), center - pivot, half, pitch);
    };
    auto body = [&](M mat, Vec3 c, Vec3 h, float pitch = 0.0f) {
        box(K::Body, mat, {}, c, h, pitch);
    };
    // Component kinds let the GPU upload each style once and mix
    // outfit/helmet/backpack freely at draw time.
    auto outfit = [&](M mat, Vec3 c, Vec3 h, float pitch = 0.0f) {
        box(K::Outfit, mat, {}, c, h, pitch);
    };
    auto pack = [&](M mat, Vec3 c, Vec3 h, float pitch = 0.0f) {
        box(K::Backpack, mat, {}, c, h, pitch);
    };
    auto helm = [&](M mat, Vec3 c, Vec3 h, float pitch = 0.0f) {
        box(K::Helmet, mat, {}, c, h, pitch);
    };

    // Legs (hip pivot so Sit can swing them forward) + boots/pads.
    const Vec3 hip{0, 0, 0.92f};
    for (float side : {-0.11f, 0.11f}) {
        box(K::Legs, M::Legs, hip, {0, side, 0.42f}, {0.085f, 0.075f, 0.42f});
        box(K::Legs, M::Vest, hip, {0.04f, side, 0.045f},
            {0.14f, 0.075f, 0.045f}); // boot
        box(K::Legs, M::Accent, hip, {0.085f, side, 0.86f},
            {0.02f, 0.07f, 0.07f}); // knee pad
    }
    // Pelvis + torso; outfit style changes the silhouette.
    body(M::Legs, {0, 0, 0.92f}, {0.13f, 0.17f, 0.10f});
    body(M::Uniform, {0, 0, 1.22f}, {0.14f, 0.20f, 0.24f});
    body(M::Uniform, {0, 0, 1.47f}, {0.12f, 0.23f, 0.06f}); // shoulders
    switch (std::clamp(look.outfitStyle, 0, 3)) {
        case 0: // jacket: collar, zipper stripe, belt
            outfit(M::Uniform, {-0.02f, 0, 1.50f}, {0.11f, 0.13f, 0.07f});
            outfit(M::Accent, {0.145f, 0, 1.22f}, {0.012f, 0.025f, 0.22f});
            outfit(M::Vest, {0, 0, 1.00f}, {0.145f, 0.205f, 0.035f});
            break;
        case 2: // long coat: skirt panels + high collar + trim
            outfit(M::Uniform, {-0.10f, 0, 0.82f}, {0.05f, 0.19f, 0.24f});
            for (float side : {-0.19f, 0.19f})
                outfit(M::Uniform, {0, side, 0.82f}, {0.13f, 0.035f, 0.24f});
            outfit(M::Uniform, {-0.03f, 0, 1.54f}, {0.10f, 0.14f, 0.09f});
            outfit(M::Accent, {0.145f, 0, 1.24f}, {0.012f, 0.03f, 0.20f});
            outfit(M::Accent, {0, 0, 1.02f}, {0.15f, 0.21f, 0.025f});
            break;
        case 3: // neon rig: slim carrier + glowing accent strips
            outfit(M::Vest, {0.04f, 0, 1.24f}, {0.13f, 0.19f, 0.19f});
            for (float z : {1.36f, 1.24f, 1.12f})
                outfit(M::Accent, {0.175f, 0, z}, {0.012f, 0.16f, 0.018f});
            for (float side : {-0.24f, 0.24f})
                outfit(M::Accent, {0, side, 1.50f}, {0.10f, 0.05f, 0.035f});
            break;
        default: // 1: plate carrier + pouches
            outfit(M::Vest, {0.03f, 0, 1.24f}, {0.15f, 0.21f, 0.20f});
            for (float side : {-0.11f, 0.0f, 0.11f})
                outfit(M::Vest, {0.19f, side, 1.13f}, {0.035f, 0.045f, 0.07f});
            outfit(M::Accent, {0.185f, 0, 1.38f}, {0.012f, 0.09f, 0.03f});
            break;
    }
    // Backpack variants on the back (-X).
    if (look.hasBackpack) {
        switch (std::clamp(look.backpackStyle, 0, 3)) {
            case 1: // medic: white-cross pack
                pack(M::Backpack, {-0.20f, 0, 1.26f}, {0.09f, 0.16f, 0.24f});
                pack(M::Accent, {-0.295f, 0, 1.30f}, {0.012f, 0.035f, 0.11f});
                pack(M::Accent, {-0.295f, 0, 1.30f}, {0.012f, 0.11f, 0.035f});
                break;
            case 2: // dragon: pack + swept wings + spine spikes
                pack(M::Backpack, {-0.20f, 0, 1.24f}, {0.09f, 0.15f, 0.22f});
                for (float side : {-1.0f, 1.0f}) {
                    pack(M::Backpack, {-0.30f, side * 0.30f, 1.42f},
                         {0.16f, 0.20f, 0.025f}, 24.0f);
                    pack(M::Accent, {-0.38f, side * 0.46f, 1.56f},
                         {0.03f, 0.03f, 0.09f});
                }
                for (float z : {1.44f, 1.30f, 1.16f})
                    pack(M::Accent, {-0.30f, 0, z}, {0.04f, 0.025f, 0.05f});
                break;
            case 3: // neon: slim pack, glowing vertical strips
                pack(M::Backpack, {-0.19f, 0, 1.26f}, {0.07f, 0.14f, 0.23f});
                for (float side : {-0.07f, 0.07f})
                    pack(M::Accent, {-0.265f, side, 1.26f},
                         {0.012f, 0.02f, 0.20f});
                break;
            default: // field pack + flap + bedroll
                pack(M::Backpack, {-0.20f, 0, 1.26f}, {0.09f, 0.16f, 0.24f});
                pack(M::Backpack, {-0.20f, 0, 1.52f}, {0.10f, 0.17f, 0.05f});
                pack(M::Accent, {-0.20f, 0, 1.40f}, {0.10f, 0.17f, 0.02f});
                break;
        }
    }
    // Arms angled forward holding the rifle (shoulder pivots).
    const Vec3 shoulderR{0, -0.24f, 1.42f}, shoulderL{0, 0.24f, 1.42f};
    box(K::ArmR, M::Uniform, shoulderR, {0.16f, -0.24f, 1.28f},
        {0.20f, 0.060f, 0.060f}, -18.0f);
    box(K::ArmR, M::Skin, shoulderR, {0.34f, -0.22f, 1.20f},
        {0.05f, 0.045f, 0.045f});
    box(K::ArmL, M::Uniform, shoulderL, {0.22f, 0.22f, 1.22f},
        {0.22f, 0.060f, 0.060f}, -8.0f);
    box(K::ArmL, M::Skin, shoulderL, {0.42f, 0.18f, 1.18f},
        {0.05f, 0.045f, 0.045f});
    // Rifle across the chest, muzzle +X (hidden while emoting).
    box(K::Gun, M::Gun, {}, {0.30f, 0.02f, 1.22f}, {0.34f, 0.028f, 0.045f});
    box(K::Gun, M::Gun, {}, {0.30f, 0.02f, 1.10f},
        {0.035f, 0.022f, 0.09f}, 12.0f);
    AddCylinderX(meshFor(K::Gun, M::Gun, {}), 0.62f, 0.82f, 0.02f, 1.25f,
                 0.014f, 0.014f);
    // Neck + head, then the helmet/hat variant.
    body(M::Skin, {0, 0, 1.55f}, {0.055f, 0.055f, 0.06f});
    body(M::Skin, {0.01f, 0, 1.67f}, {0.095f, 0.085f, 0.11f});
    if (look.hasHelmet) {
        switch (std::clamp(look.helmetStyle, 0, 4)) {
            case 0: // field cap + brim
                helm(M::Helmet, {0, 0, 1.775f}, {0.105f, 0.095f, 0.045f});
                helm(M::Accent, {0.14f, 0, 1.745f}, {0.07f, 0.085f, 0.014f});
                break;
            case 2: // spetsnaz full helmet + visor slit
                helm(M::Helmet, {-0.01f, 0, 1.70f}, {0.125f, 0.11f, 0.135f});
                helm(M::Gun, {0.105f, 0, 1.70f}, {0.02f, 0.075f, 0.028f});
                helm(M::Accent, {0, 0, 1.825f}, {0.10f, 0.03f, 0.02f});
                break;
            case 3: // crown: band + spikes
                helm(M::Helmet, {0, 0, 1.775f}, {0.11f, 0.10f, 0.04f});
                for (int i = -2; i <= 2; ++i)
                    helm(M::Accent,
                         {0.02f - std::fabs((float)i) * 0.03f, i * 0.045f,
                          1.875f},
                         {0.025f, 0.018f, 0.065f});
                break;
            case 4: // hood: shell behind/above the face
                helm(M::Helmet, {-0.045f, 0, 1.70f}, {0.085f, 0.115f, 0.14f});
                helm(M::Helmet, {0.02f, 0, 1.80f}, {0.11f, 0.11f, 0.045f});
                for (float side : {-0.105f, 0.105f})
                    helm(M::Helmet, {0.02f, side, 1.66f},
                         {0.09f, 0.025f, 0.11f});
                helm(M::Accent, {0.10f, 0, 1.78f}, {0.02f, 0.10f, 0.02f});
                break;
            default: // 1: MICH helmet + rails + goggles
                helm(M::Helmet, {0, 0, 1.76f}, {0.115f, 0.105f, 0.07f});
                helm(M::Helmet, {0.02f, 0, 1.70f}, {0.105f, 0.10f, 0.035f});
                for (float side : {-0.11f, 0.11f})
                    helm(M::Accent, {0.02f, side, 1.72f},
                         {0.07f, 0.014f, 0.025f});
                helm(M::Gun, {0.105f, 0, 1.68f}, {0.012f, 0.075f, 0.028f});
                break;
        }
    }
    return parts;
}

std::vector<BotPart> BuildBotMesh() {
    return BuildBotMesh(engine::lobby::CosmeticLook{});
}

MapSurfaceMesh BuildZoneCylinder(int segments) {
    MapSurfaceMesh mesh;
    mesh.bounds.mins = {-1, -1, 0};
    mesh.bounds.maxs = {1, 1, 1};
    segments = std::max(segments, 8);
    for (int i = 0; i <= segments; ++i) {
        float ang = (float)i / (float)segments * 2.0f * kPi;
        Vec3 dir{std::cos(ang), std::sin(ang), 0};
        PushVert(mesh, {dir.x, dir.y, 0}, dir, (float)i / segments, 0);
        PushVert(mesh, {dir.x, dir.y, 1}, dir, (float)i / segments, 1);
    }
    for (int i = 0; i < segments; ++i) {
        uint32_t a = (uint32_t)i * 2;
        mesh.indices.insert(mesh.indices.end(),
                            {a, a + 2, a + 1, a + 1, a + 2, a + 3});
    }
    return mesh;
}

MapSurfaceMesh BuildLootCrate() {
    MapSurfaceMesh mesh;
    mesh.bounds.mins = {1e30f, 1e30f, 1e30f};
    mesh.bounds.maxs = {-1e30f, -1e30f, -1e30f};
    AddBox(mesh, {0, 0, 0.20f}, {0.28f, 0.28f, 0.20f});       // body
    AddBox(mesh, {0, 0, 0.44f}, {0.30f, 0.30f, 0.045f});      // lid
    AddBox(mesh, {0, 0, 0.20f}, {0.295f, 0.10f, 0.06f});      // stripe
    AddBox(mesh, {0, 0, 0.20f}, {0.10f, 0.295f, 0.06f});      // cross stripe
    return mesh;
}


namespace {
template <typename M>
struct KindBuilder {
    MapSurfaceMesh meshes[(size_t)M::Count];
    KindBuilder() {
        for (auto& m : meshes) {
            m.bounds.mins = {1e30f, 1e30f, 1e30f};
            m.bounds.maxs = {-1e30f, -1e30f, -1e30f};
        }
    }
    MapSurfaceMesh& Of(M kind) { return meshes[(size_t)kind]; }
    void Box(M kind, Vec3 c, Vec3 half, float pitch = 0.0f) {
        AddBox(Of(kind), c, half, pitch);
    }
    void Tube(M kind, Vec3 a, Vec3 b, float r0, float r1,
              int sides = 10) {
        AddTube(Of(kind), a, b, r0, r1, sides);
    }
};
template <typename M, typename Part>
std::vector<Part> CollectParts(KindBuilder<M>& b) {
    std::vector<Part> parts;
    for (size_t i = 0; i < (size_t)M::Count; ++i) {
        if (b.meshes[i].indices.empty()) continue;
        Part part;
        part.material = (M)i;
        part.mesh = std::move(b.meshes[i]);
        parts.push_back(std::move(part));
    }
    return parts;
}
} // namespace

std::vector<VehiclePart> BuildBuggyMesh() {
    using M = VehicleMaterial;
    KindBuilder<M> b;
    // Tub, hood, nose, rear, fenders (nose +X, origin ride height).
    b.Box(M::Body, {-0.10f, 0, -0.20f}, {1.55f, 0.78f, 0.16f});
    for (float side : {-0.74f, 0.74f}) {
        b.Box(M::Body, {-0.35f, side, 0.10f}, {1.05f, 0.07f, 0.30f});
        b.Box(M::Accent, {-0.35f, side * 1.02f, 0.22f},
              {1.00f, 0.02f, 0.07f}); // side stripe
        b.Box(M::Frame, {-0.10f, side * 1.18f, -0.34f},
              {0.85f, 0.14f, 0.05f}); // side step
    }
    b.Box(M::Body, {1.16f, 0, 0.18f}, {0.64f, 0.70f, 0.13f}, -11.0f);
    b.Box(M::Body, {1.72f, 0, -0.02f}, {0.10f, 0.66f, 0.28f});
    b.Box(M::Frame, {1.83f, 0, -0.06f}, {0.05f, 0.52f, 0.16f}); // grille
    b.Box(M::Body, {-1.62f, 0, 0.06f}, {0.10f, 0.74f, 0.34f});
    b.Box(M::Body, {0.62f, 0, 0.40f}, {0.14f, 0.70f, 0.16f}); // dash
    for (float x : {1.35f, -1.35f})
        for (float side : {-0.85f, 0.85f})
            b.Box(M::Body, {x, side, 0.30f}, {0.54f, 0.17f, 0.07f},
                  x > 0 ? -6.0f : 6.0f); // fenders
    // Roll cage.
    for (float side : {-0.68f, 0.68f}) {
        b.Tube(M::Frame, {0.58f, side * 1.06f, 0.22f},
               {0.16f, side, 1.04f}, 0.045f, 0.045f);
        b.Tube(M::Frame, {0.16f, side, 1.04f}, {-0.95f, side, 1.04f},
               0.045f, 0.045f);
        b.Tube(M::Frame, {-0.95f, side, 1.04f},
               {-1.28f, side * 1.09f, 0.08f}, 0.045f, 0.045f);
        b.Tube(M::Frame, {-0.95f, side, 1.04f},
               {-1.68f, side * 0.88f, 0.30f}, 0.04f, 0.04f);
        b.Tube(M::Frame, {0.58f, side * 1.06f, 0.22f},
               {1.55f, side * 0.95f, 0.05f}, 0.04f, 0.04f);
    }
    for (float x : {0.16f, -0.40f, -0.95f})
        b.Tube(M::Frame, {x, -0.68f, 1.04f}, {x, 0.68f, 1.04f},
               0.04f, 0.04f);
    // Bumpers + bull bar.
    b.Tube(M::Frame, {1.92f, -0.72f, -0.10f}, {1.92f, 0.72f, -0.10f},
           0.055f, 0.055f);
    b.Tube(M::Frame, {1.92f, -0.72f, 0.28f}, {1.92f, 0.72f, 0.28f},
           0.045f, 0.045f);
    for (float side : {-0.72f, 0.72f}) {
        b.Tube(M::Frame, {1.92f, side, -0.10f}, {1.92f, side, 0.28f},
               0.045f, 0.045f);
        b.Tube(M::Frame, {1.92f, side, -0.10f}, {1.70f, side, -0.18f},
               0.04f, 0.04f);
    }
    b.Tube(M::Frame, {-1.86f, -0.72f, -0.08f}, {-1.86f, 0.72f, -0.08f},
           0.055f, 0.055f);
    // Seats (driver left = +Y) + rear bench.
    for (float side : {-0.38f, 0.38f}) {
        b.Box(M::Seat, {-0.15f, side, 0.02f}, {0.30f, 0.30f, 0.10f});
        b.Box(M::Seat, {-0.48f, side, 0.40f}, {0.10f, 0.30f, 0.38f},
              12.0f);
        b.Box(M::Seat, {-0.56f, side, 0.82f}, {0.09f, 0.16f, 0.11f},
              12.0f); // headrest
    }
    b.Box(M::Seat, {-1.08f, 0, 0.04f}, {0.26f, 0.62f, 0.10f});
    b.Box(M::Seat, {-1.36f, 0, 0.38f}, {0.09f, 0.62f, 0.34f}, 10.0f);
    // Steering wheel (torus of tubes) + column, driver side.
    {
        Vec3 c{0.42f, 0.38f, 0.52f};
        b.Tube(M::Frame, {0.58f, 0.38f, 0.40f}, c, 0.03f, 0.03f);
        for (int i = 0; i < 12; ++i) {
            float a0 = (float)i / 12.0f * 2.0f * kPi;
            float a1 = (float)(i + 1) / 12.0f * 2.0f * kPi;
            auto pt = [&](float a) {
                return Vec3{c.x + std::sin(a) * 0.05f,
                            c.y + std::cos(a) * 0.19f,
                            c.z + std::sin(a) * 0.19f};
            };
            b.Tube(M::Frame, pt(a0), pt(a1), 0.022f, 0.022f, 6);
        }
    }
    // Windshield, mirrors, lights, spare, exhaust, jerry can.
    b.Box(M::Glass, {0.40f, 0, 0.68f}, {0.025f, 0.62f, 0.33f}, 24.0f);
    for (float side : {-0.86f, 0.86f}) {
        b.Box(M::Frame, {0.52f, side, 0.62f}, {0.04f, 0.03f, 0.10f});
        b.Tube(M::Light, {1.78f, side * 0.58f, 0.14f},
               {1.90f, side * 0.58f, 0.14f}, 0.095f, 0.095f, 12);
        b.Box(M::Accent, {-1.74f, side * 0.62f, 0.16f},
              {0.04f, 0.16f, 0.08f}); // tail lights
        // Suspension arms to the hubs.
        for (float x : {1.35f, -1.35f})
            b.Tube(M::Frame, {x * 0.72f, side * 0.62f, -0.28f},
                   {x, side, -0.17f}, 0.035f, 0.035f, 6);
    }
    b.Tube(M::Tire, {-1.86f, 0, 0.48f}, {-1.68f, 0, 0.48f}, 0.37f,
           0.37f, 16); // spare wheel
    b.Tube(M::Frame, {-1.88f, 0, 0.48f}, {-1.66f, 0, 0.48f}, 0.16f,
           0.16f, 10);
    b.Tube(M::Frame, {-1.30f, -0.55f, -0.30f}, {-1.92f, -0.62f, -0.22f},
           0.05f, 0.06f, 8); // exhaust
    b.Box(M::Accent, {-1.45f, 0.55f, 0.42f}, {0.16f, 0.07f, 0.24f});
    b.Box(M::Frame, {0.95f, 0, 0.34f}, {0.30f, 0.34f, 0.05f}, -11.0f);
    return CollectParts<M, VehiclePart>(b);
}


std::vector<VehiclePart> BuildBoatMesh() {
    using M = VehicleMaterial;
    KindBuilder<M> b;
    // Tapered V hull from stations (bow +X, origin at waterline):
    // gunwale half-width, chine half-width, keel depth per station.
    struct Station { float x, gun, chine, keelZ, deckZ; };
    const Station st[] = {
        {-3.20f, 1.12f, 0.98f, -0.34f, 0.52f}, // transom
        {-2.00f, 1.22f, 1.05f, -0.44f, 0.50f},
        {-0.40f, 1.22f, 1.02f, -0.46f, 0.52f},
        { 1.20f, 1.10f, 0.82f, -0.38f, 0.58f},
        { 2.30f, 0.78f, 0.48f, -0.18f, 0.68f},
        { 3.20f, 0.10f, 0.06f,  0.34f, 0.78f}, // bow point
    };
    const int ns = 6;
    auto quad = [&](M kind, Vec3 a, Vec3 bb, Vec3 c, Vec3 d) {
        Vec3 n = (bb - a).Cross(c - a);
        AddQuad(b.Of(kind), a, bb, c, d,
                n.Length() > 1e-6f ? n.Normalized() : Vec3{0, 0, 1});
    };
    for (int i = 0; i + 1 < ns; ++i) {
        const Station& A = st[i];
        const Station& B = st[i + 1];
        for (float sgn : {1.0f, -1.0f}) {
            // Topsides (gunwale -> chine) + V bottom (chine -> keel).
            quad(M::Body, {A.x, sgn * A.gun, A.deckZ},
                 {B.x, sgn * B.gun, B.deckZ},
                 {B.x, sgn * B.chine, -0.10f},
                 {A.x, sgn * A.chine, -0.10f});
            quad(M::Frame, {A.x, sgn * A.chine, -0.10f},
                 {B.x, sgn * B.chine, -0.10f}, {B.x, 0, B.keelZ},
                 {A.x, 0, A.keelZ});
            // Accent stripe along the topsides.
            quad(M::Accent, {A.x, sgn * (A.gun + 0.012f), A.deckZ - 0.13f},
                 {B.x, sgn * (B.gun + 0.012f), B.deckZ - 0.13f},
                 {B.x, sgn * (B.gun + 0.012f), B.deckZ - 0.24f},
                 {A.x, sgn * (A.gun + 0.012f), A.deckZ - 0.24f});
        }
        // Foredeck ahead of the console, open cockpit behind it.
        if (A.x > 0.4f)
            quad(M::Body, {A.x, -A.gun, A.deckZ}, {B.x, -B.gun, B.deckZ},
                 {B.x, B.gun, B.deckZ}, {A.x, A.gun, A.deckZ});
    }
    // Transom + cockpit floor / inner walls / gunwale caps.
    quad(M::Body, {-3.20f, -1.12f, 0.52f}, {-3.20f, 1.12f, 0.52f},
         {-3.20f, 0.98f, -0.10f}, {-3.20f, -0.98f, -0.10f});
    b.Box(M::Frame, {-0.85f, 0, -0.06f}, {2.25f, 1.02f, 0.05f}); // floor
    for (float sgn : {-1.0f, 1.0f}) {
        b.Box(M::Body, {-0.85f, sgn * 1.10f, 0.50f},
              {2.30f, 0.13f, 0.045f}); // gunwale cap
        b.Box(M::Seat, {-0.85f, sgn * 0.98f, 0.22f},
              {2.20f, 0.06f, 0.26f}); // inner wall / side bench
    }
    b.Box(M::Body, {1.42f, 0, 0.52f}, {0.10f, 1.02f, 0.30f}); // bulkhead
    // Console + windshield + wheel (driver left = +Y).
    b.Box(M::Frame, {0.55f, 0.42f, 0.42f}, {0.34f, 0.44f, 0.42f});
    b.Box(M::Glass, {0.82f, 0.10f, 0.86f}, {0.025f, 0.92f, 0.26f}, 26.0f);
    b.Tube(M::Frame, {0.62f, 0.42f, 0.72f}, {0.38f, 0.42f, 0.86f},
           0.03f, 0.03f);
    for (int i = 0; i < 12; ++i) {
        float a0 = (float)i / 12.0f * 2.0f * kPi;
        float a1 = (float)(i + 1) / 12.0f * 2.0f * kPi;
        auto pt = [&](float a) {
            return Vec3{0.36f + std::sin(a) * 0.04f,
                        0.42f + std::cos(a) * 0.17f,
                        0.88f + std::sin(a) * 0.17f};
        };
        b.Tube(M::Frame, pt(a0), pt(a1), 0.02f, 0.02f, 6);
    }
    // Seats: two buckets + rear bench.
    for (float side : {-0.42f, 0.42f}) {
        b.Box(M::Seat, {-0.55f, side, 0.22f}, {0.30f, 0.30f, 0.10f});
        b.Box(M::Seat, {-0.90f, side, 0.58f}, {0.10f, 0.30f, 0.40f},
              12.0f);
        b.Box(M::Frame, {-0.55f, side, 0.02f}, {0.22f, 0.22f, 0.12f});
    }
    b.Box(M::Seat, {-2.45f, 0, 0.24f}, {0.34f, 0.95f, 0.11f});
    b.Box(M::Seat, {-2.82f, 0, 0.58f}, {0.10f, 0.95f, 0.38f}, 10.0f);
    // Outboard motor on the transom + bow rail + cleats + light.
    b.Box(M::Frame, {-3.42f, 0, 0.42f}, {0.20f, 0.24f, 0.42f});
    b.Box(M::Accent, {-3.42f, 0, 0.78f}, {0.22f, 0.26f, 0.10f});
    b.Box(M::Frame, {-3.40f, 0, -0.28f}, {0.07f, 0.05f, 0.34f});
    b.Tube(M::Frame, {-3.52f, -0.16f, -0.52f}, {-3.52f, 0.16f, -0.52f},
           0.03f, 0.03f, 8); // prop shaft bar
    for (float sgn : {-1.0f, 1.0f}) {
        b.Tube(M::Frame, {1.55f, sgn * 0.92f, 0.62f},
               {2.45f, sgn * 0.62f, 0.92f}, 0.028f, 0.028f, 8);
        b.Tube(M::Frame, {2.45f, sgn * 0.62f, 0.92f},
               {3.05f, sgn * 0.16f, 0.94f}, 0.028f, 0.028f, 8);
        b.Tube(M::Frame, {2.45f, sgn * 0.62f, 0.72f},
               {2.45f, sgn * 0.62f, 0.92f}, 0.024f, 0.024f, 8);
    }
    b.Tube(M::Light, {3.02f, 0, 0.82f}, {3.14f, 0, 0.82f}, 0.05f, 0.05f,
           10);
    return CollectParts<M, VehiclePart>(b);
}

MapSurfaceMesh BuildWheelMesh() {
    MapSurfaceMesh mesh;
    mesh.bounds.mins = {1e30f, 1e30f, 1e30f};
    mesh.bounds.maxs = {-1e30f, -1e30f, -1e30f};
    AddTube(mesh, {0, -0.15f, 0}, {0, 0.15f, 0}, 0.38f, 0.38f, 20);
    AddTube(mesh, {0, -0.17f, 0}, {0, 0.17f, 0}, 0.185f, 0.185f, 14);
    for (int i = 0; i < 3; ++i) // spoke diameters
        AddBox(mesh, {0, 0, 0}, {0.34f, 0.175f, 0.055f},
               (float)i * 60.0f);
    for (int i = 0; i < 14; ++i) { // tread blocks
        float a = (float)i / 14.0f * 360.0f;
        float r = DegToRad(a);
        AddBox(mesh, {std::cos(r) * 0.385f, 0, std::sin(r) * 0.385f},
               {0.085f, 0.16f, 0.045f}, a);
    }
    return mesh;
}

std::vector<ChutePart> BuildParachuteMesh() {
    using M = ChuteMaterial;
    KindBuilder<M> b;
    // Spherical cap canopy, alternating panels.
    const float R = 3.4f;
    const Vec3 centre{0, 0, 1.15f};
    const int kSeg = 16, kRings = 6;
    const float phiMax = DegToRad(74.0f);
    auto point = [&](int ring, int seg) {
        float phi = phiMax * (float)ring / (float)kRings;
        float th = (float)seg / (float)kSeg * 2.0f * kPi;
        return centre + Vec3{R * std::sin(phi) * std::cos(th),
                             R * std::sin(phi) * std::sin(th),
                             R * std::cos(phi)};
    };
    for (int seg = 0; seg < kSeg; ++seg) {
        MapSurfaceMesh& mesh = b.Of(seg % 2 ? M::CanopyB : M::CanopyA);
        for (int ring = 0; ring < kRings; ++ring) {
            Vec3 p00 = point(ring, seg), p01 = point(ring, seg + 1);
            Vec3 p10 = point(ring + 1, seg), p11 = point(ring + 1, seg + 1);
            auto nrm = [&](Vec3 p) { return (p - centre).Normalized(); };
            uint32_t base = (uint32_t)mesh.vertices.size();
            PushVert(mesh, p00, nrm(p00), 0, 0);
            PushVert(mesh, p01, nrm(p01), 1, 0);
            PushVert(mesh, p11, nrm(p11), 1, 1);
            PushVert(mesh, p10, nrm(p10), 0, 1);
            mesh.indices.insert(mesh.indices.end(),
                                {base, base + 2, base + 1, base, base + 3,
                                 base + 2});
        }
        // Suspension lines rim -> harness (every other segment).
        if (seg % 2 == 0) {
            Vec3 rim = point(kRings, seg);
            Vec3 harness{(rim.x > 0 ? 0.22f : -0.22f),
                         (rim.y > 0 ? 0.14f : -0.14f), 0.05f};
            b.Tube(M::Lines, rim, harness, 0.012f, 0.012f, 4);
        }
    }
    b.Box(M::Lines, {0, 0, 0.02f}, {0.24f, 0.16f, 0.05f}); // harness bar
    return CollectParts<M, ChutePart>(b);
}

std::vector<PlanePart> BuildPlaneMesh() {
    using M = PlaneMaterial;
    KindBuilder<M> b;
    // Fuselage (nose +X), upswept tail, cockpit glass.
    b.Tube(M::Body, {-13.0f, 0, 1.2f}, {-6.0f, 0, 0.2f}, 1.15f, 2.05f, 14);
    b.Tube(M::Body, {-6.0f, 0, 0.2f}, {7.0f, 0, 0.2f}, 2.05f, 2.05f, 14);
    b.Tube(M::Body, {7.0f, 0, 0.2f}, {11.6f, 0, 0.0f}, 2.05f, 0.65f, 14);
    b.Box(M::Dark, {9.3f, 0, 1.35f}, {1.15f, 1.05f, 0.55f}, -16.0f);
    for (float side : {-1.0f, 1.0f}) {
        b.Box(M::Accent, {0.5f, side * 2.02f, 0.75f},
              {6.5f, 0.06f, 0.34f}); // cheatline stripe
        b.Box(M::Dark, {1.0f, side * 2.04f, 1.05f},
              {5.2f, 0.05f, 0.26f}); // window band
    }
    // High wing + 4 turboprops with prop discs.
    b.Box(M::Body, {0.6f, 0, 2.15f}, {2.3f, 15.0f, 0.24f});
    b.Box(M::Accent, {0.6f, -14.6f, 2.15f}, {2.0f, 0.5f, 0.26f});
    b.Box(M::Accent, {0.6f, 14.6f, 2.15f}, {2.0f, 0.5f, 0.26f});
    for (float y : {-9.6f, -4.8f, 4.8f, 9.6f}) {
        b.Tube(M::Body, {-0.6f, y, 1.15f}, {3.1f, y, 1.15f}, 0.72f,
               0.62f, 10);
        b.Tube(M::Dark, {3.15f, y, 1.15f}, {3.30f, y, 1.15f}, 1.75f,
               1.75f, 18); // prop disc
        b.Tube(M::Accent, {3.30f, y, 1.15f}, {3.85f, y, 1.15f}, 0.30f,
               0.05f, 8); // spinner
    }
    // Tail fin + stabilizer + rear ramp.
    b.Box(M::Body, {-12.1f, 0, 3.6f}, {1.9f, 0.20f, 2.3f}, -20.0f);
    b.Box(M::Accent, {-12.9f, 0, 5.2f}, {1.15f, 0.22f, 0.75f}, -20.0f);
    b.Box(M::Body, {-12.3f, 0, 1.9f}, {1.45f, 5.4f, 0.18f});
    b.Box(M::Dark, {-11.8f, 0, -0.1f}, {1.7f, 1.35f, 0.16f}, 24.0f);
    return CollectParts<M, PlanePart>(b);
}


std::vector<VehiclePart> BuildHelicopterMesh() {
    using M = VehicleMaterial;
    KindBuilder<M> b;
    // Fuselage: cabin tube tapering to the tail boom, nose +X,
    // origin at hull centre (skids ~1.25 m below).
    b.Tube(M::Body, {-1.6f, 0, 0.15f}, {1.9f, 0, 0.05f}, 1.02f, 0.92f, 14);
    b.Tube(M::Body, {1.9f, 0, 0.05f}, {3.1f, 0, -0.15f}, 0.92f, 0.45f, 12);
    b.Tube(M::Body, {-5.6f, 0, 0.55f}, {-1.6f, 0, 0.15f}, 0.30f, 0.95f, 12);
    // Cockpit glass + side windows + accent stripe.
    b.Box(M::Glass, {2.35f, 0, 0.42f}, {0.55f, 0.78f, 0.52f}, -18.0f);
    for (float side : {-1.0f, 1.0f}) {
        b.Box(M::Glass, {0.9f, side * 0.98f, 0.45f},
              {0.85f, 0.05f, 0.38f});
        b.Box(M::Accent, {-0.4f, side * 1.01f, -0.18f},
              {1.7f, 0.04f, 0.16f});
        b.Box(M::Frame, {0.2f, side * 1.02f, -0.62f},
              {1.15f, 0.06f, 0.10f}); // cabin step
    }
    // Engine deck + exhausts + rotor mast (rotor mesh separate).
    b.Box(M::Frame, {-0.1f, 0, 1.08f}, {1.15f, 0.62f, 0.30f});
    b.Box(M::Accent, {-0.1f, 0, 1.34f}, {0.80f, 0.40f, 0.10f});
    for (float side : {-0.55f, 0.55f})
        b.Tube(M::Frame, {-0.9f, side, 1.05f}, {-1.75f, side * 1.15f, 0.95f},
               0.13f, 0.16f, 8);
    b.Tube(M::Frame, {0.1f, 0, 1.25f}, {0.1f, 0, 1.78f}, 0.11f, 0.11f, 8);
    // Tail fin + stabilizer (tail rotor mesh separate, left side).
    b.Box(M::Body, {-5.55f, 0, 0.95f}, {0.42f, 0.07f, 0.85f}, -14.0f);
    b.Box(M::Accent, {-5.75f, 0, 1.55f}, {0.30f, 0.08f, 0.30f}, -14.0f);
    b.Box(M::Body, {-4.55f, 0, 0.62f}, {0.42f, 1.05f, 0.07f});
    b.Box(M::Frame, {-5.35f, 0, -0.05f}, {0.55f, 0.07f, 0.42f}, 18.0f);
    // Skids + struts.
    for (float side : {-0.95f, 0.95f}) {
        b.Tube(M::Frame, {-1.9f, side, -1.22f}, {2.35f, side, -1.22f},
               0.055f, 0.055f, 8);
        b.Tube(M::Frame, {2.35f, side, -1.22f}, {2.95f, side, -0.92f},
               0.055f, 0.045f, 8);
        for (float x : {-1.25f, 1.35f})
            b.Tube(M::Frame, {x, side, -1.20f},
                   {x * 0.82f, side * 0.62f, -0.72f}, 0.045f, 0.045f, 6);
    }
    // Seats visible through glass, searchlight, wire cutters.
    for (float side : {-0.45f, 0.45f}) {
        b.Box(M::Seat, {1.45f, side, -0.35f}, {0.32f, 0.32f, 0.12f});
        b.Box(M::Seat, {1.08f, side, 0.05f}, {0.11f, 0.32f, 0.42f}, 10.0f);
    }
    b.Tube(M::Light, {2.95f, 0, -0.55f}, {3.15f, 0, -0.55f}, 0.14f, 0.14f, 10);
    b.Box(M::Frame, {2.55f, 0, 1.02f}, {0.30f, 0.04f, 0.22f}, -24.0f);
    return CollectParts<M, VehiclePart>(b);
}

std::vector<VehiclePart> BuildLightPlaneMesh() {
    using M = VehicleMaterial;
    KindBuilder<M> b;
    // Fuselage + engine cowling, nose +X, origin hull centre
    // (gear ~1.15 m below), high wing.
    b.Tube(M::Body, {-4.3f, 0, 0.35f}, {1.2f, 0, 0.05f}, 0.38f, 0.88f, 14);
    b.Tube(M::Body, {1.2f, 0, 0.05f}, {3.35f, 0, 0.0f}, 0.88f, 0.72f, 14);
    b.Tube(M::Accent, {3.35f, 0, 0.0f}, {4.05f, 0, 0.0f}, 0.72f, 0.58f, 12);
    // Cabin glass + windows + stripe.
    b.Box(M::Glass, {1.55f, 0, 0.62f}, {0.85f, 0.72f, 0.42f}, -12.0f);
    for (float side : {-1.0f, 1.0f}) {
        b.Box(M::Glass, {0.15f, side * 0.86f, 0.48f},
              {0.70f, 0.05f, 0.32f});
        b.Box(M::Accent, {-0.9f, side * 0.80f, -0.08f},
              {2.3f, 0.04f, 0.15f});
        b.Box(M::Frame, {0.5f, side * 0.92f, -0.55f},
              {0.55f, 0.06f, 0.08f}); // step
    }
    // High wing + struts + tips.
    b.Box(M::Body, {0.75f, 0, 1.02f}, {0.85f, 5.9f, 0.09f});
    for (float side : {-1.0f, 1.0f}) {
        b.Box(M::Accent, {0.75f, side * 5.75f, 1.02f},
              {0.80f, 0.28f, 0.10f});
        b.Tube(M::Frame, {0.95f, side * 0.72f, -0.45f},
               {0.85f, side * 2.55f, 0.94f}, 0.045f, 0.045f, 6);
        b.Tube(M::Frame, {0.15f, side * 0.72f, -0.45f},
               {0.45f, side * 2.55f, 0.94f}, 0.045f, 0.045f, 6);
    }
    // Tail fin + stabilizer.
    b.Box(M::Body, {-4.15f, 0, 0.95f}, {0.55f, 0.07f, 0.72f}, -16.0f);
    b.Box(M::Accent, {-4.38f, 0, 1.42f}, {0.36f, 0.08f, 0.28f}, -16.0f);
    b.Box(M::Body, {-4.25f, 0, 0.42f}, {0.50f, 1.85f, 0.07f});
    // Fixed tricycle gear + wheel pants.
    for (float side : {-0.95f, 0.95f}) {
        b.Tube(M::Frame, {0.75f, side * 0.55f, -0.55f},
               {0.75f, side, -1.02f}, 0.05f, 0.05f, 6);
        b.Tube(M::Tire, {0.75f, side - 0.11f, -1.02f},
               {0.75f, side + 0.11f, -1.02f}, 0.30f, 0.30f, 14);
        b.Box(M::Body, {0.75f, side, -0.82f}, {0.42f, 0.15f, 0.16f});
    }
    b.Tube(M::Frame, {3.05f, 0, -0.45f}, {3.05f, 0, -1.05f},
           0.045f, 0.045f, 6);
    b.Tube(M::Tire, {3.05f, -0.09f, -1.05f}, {3.05f, 0.09f, -1.05f},
           0.24f, 0.24f, 12);
    // Seats + spinner base (prop mesh separate).
    for (float side : {-0.42f, 0.42f}) {
        b.Box(M::Seat, {0.95f, side, -0.30f}, {0.32f, 0.32f, 0.12f});
        b.Box(M::Seat, {0.58f, side, 0.08f}, {0.11f, 0.32f, 0.42f}, 10.0f);
    }
    b.Tube(M::Frame, {4.05f, 0, 0}, {4.38f, 0, 0}, 0.20f, 0.06f, 10);
    b.Tube(M::Light, {0.75f, -5.9f, 1.02f}, {0.75f, -6.02f, 1.02f},
           0.07f, 0.07f, 8); // nav light
    return CollectParts<M, VehiclePart>(b);
}

MapSurfaceMesh BuildMainRotorMesh(float radius) {
    MapSurfaceMesh mesh;
    mesh.bounds.mins = {1e30f, 1e30f, 1e30f};
    mesh.bounds.maxs = {-1e30f, -1e30f, -1e30f};
    // Hub + 4 blades in the XY plane + faint disc (alpha material
    // at draw time sells the blur when spooled).
    AddTube(mesh, {0, 0, -0.09f}, {0, 0, 0.09f}, 0.22f, 0.22f, 10);
    for (int i = 0; i < 4; ++i) {
        float a = (float)i * kPi * 0.5f + 0.4f;
        Vec3 dir{std::cos(a), std::sin(a), 0};
        Vec3 mid = dir * (radius * 0.52f);
        // Blade as a long thin box rotated in-plane via two tubes
        // would be round; use AddBox with yaw through basis trick:
        // approximate with a flattened tube (reads fine spinning).
        AddTube(mesh, dir * 0.25f, dir * radius, 0.085f, 0.055f, 6);
        (void)mid;
    }
    AddTube(mesh, {0, 0, -0.015f}, {0, 0, 0.015f}, radius, radius, 28);
    return mesh;
}

MapSurfaceMesh BuildTailRotorMesh() {
    MapSurfaceMesh mesh;
    mesh.bounds.mins = {1e30f, 1e30f, 1e30f};
    mesh.bounds.maxs = {-1e30f, -1e30f, -1e30f};
    // 2 blades in the XZ plane (axle along Y) + hub.
    AddTube(mesh, {0, -0.07f, 0}, {0, 0.07f, 0}, 0.09f, 0.09f, 8);
    AddTube(mesh, {0, 0, -0.85f}, {0, 0, 0.85f}, 0.055f, 0.055f, 6);
    AddTube(mesh, {-0.85f, 0, 0}, {0.85f, 0, 0}, 0.055f, 0.055f, 6);
    return mesh;
}

MapSurfaceMesh BuildPropMesh(float radius) {
    MapSurfaceMesh mesh;
    mesh.bounds.mins = {1e30f, 1e30f, 1e30f};
    mesh.bounds.maxs = {-1e30f, -1e30f, -1e30f};
    // 2 blades in the YZ plane (axle along X) + blur disc.
    AddTube(mesh, {0, 0, -radius}, {0, 0, radius}, 0.075f, 0.075f, 6);
    AddTube(mesh, {0, -radius * 0.92f, 0}, {0, radius * 0.92f, 0},
            0.06f, 0.06f, 6);
    AddTube(mesh, {-0.015f, 0, 0}, {0.015f, 0, 0}, radius, radius, 24);
    return mesh;
}

// ---- session --------------------------------------------------------------

void MapSession::ResetLoadout() {
    // Starting guns carry one signature attachment each so the Tab
    // screen has something to swap from the first minute.
    static const int kStartAttach[kWeaponSlots] = {
        int(game::AttachmentId::RedDot), int(game::AttachmentId::Laser),
        int(game::AttachmentId::Scope4x)};
    for (int i = 0; i < kWeaponSlots; ++i) {
        weaponIds_[i] = i;
        weapons_[i].Init(&MapCatalogWeaponDef(i),
                         MapCatalogReserveAmmo(i));
        weapons_[i].Attach(
            game::AttachmentCatalogPtr(kStartAttach[i]));
    }
    weaponIndex_ = 0;
    // Starter consumables so keys 4/5 work from the first minute;
    // everything else is looted. No vest/helmet at spawn.
    consumables_.Clear();
    consumables_.AddThrowable(game::ThrowableKind::Frag, 1);
    consumables_.AddHeal(game::HealKind::Bandage, 2);
    consumables_.AddRepairKit(1); // one kit to learn key 7 with
    playerGear_.Clear();
    useChannel_.Cancel();
    boost_.Clear();
    playerBlind_.Clear();
    throwableMode_ = false;
    selectedThrowable_ = game::ThrowableKind::Frag;
    throwCharge_ = throwCook_ = throwRelease_ = 0.0f;
    prevThrowFire_ = prevThrowAds_ = false;
    playerBurnAccum_ = playerBurnRemaining_ = 0.0f;
    playerBurnOwnerId_ = 0xFFFFFFFFu;
    backpack_.clear();
    for (int& pool : ammoPool_) pool = 0;
    inventoryOpen_ = false;
    inventoryCursor_ = 0;
}

void MapSession::Spawn() {
    if (!loaded()) return;
    player.Spawn(map.spawn.origin, map.spawn.yaw);
    player.cfg.healthRegenRate = 0.0f; // BR: bandage/medkit/boost only
    player.s.speedScale = 1.0f;
    player.s.entity = 1; // 0 is worldspawn; shots must ignore the shooter
    ResetLoadout();
    drawTimer_ = MapWeaponDef(0).drawTime;
    adsBlend_ = viewKick_ = muzzleFlash_ = hitmarker_ = 0.0f;
    bobPhase_ = bobAmount_ = swayYawDeg_ = swayPitchDeg_ = 0.0f;
    prevFire_ = prevReload_ = prevInteract_ = false;
    prevVehicleToggle_ = prevJump_ = false;
    prevInventoryToggle_ = prevInventoryUp_ = prevInventoryDown_ =
        prevInventoryConfirm_ = prevInventoryDrop_ = false;
    playerEmote_.stop();
    prevEmoteToggle_ = false;
    squad_.Reset();
    voice_.Reset();
    voice_.SetLocalId(0);
    voiceCapture_.mode = match.voiceTestTone
        ? audio::StubVoiceCapture::Mode::TestTone
        : audio::StubVoiceCapture::Mode::Silence;
    localPings_.clear();
    a11y.subtitles.Clear(); // captions restart with the match
    prevPadAds_ = false;
    lastAimAssist_ = {};
    bleedoutRemaining_ = 0.0f;
    downedById_ = 0xFFFFFFFFu;
    prevPingPressed_ = false;
    lanSquadActive_ = false;
    lanLocalId_ = 0;
    lanSquadId_ = -1;
    squadDropPending_ = false;
    drivingIndex_ = -1;
    vehicles_.clear();
    boatingIndex_ = -1;
    boats_.clear();
    flyingIndex_ = -1;
    aircraft_.clear();
    repairChannel_.Cancel();
    swim_.Reset();
    drop_.Cancel();
    shotsFired_ = hitsLanded_ = 0;
    lastHitDamage_ = 0.0f;
    damageNumbers_.Clear();
    damageNumbers_.enabled = match.damageNumbers;
    trainingRefillTimer_ = 0.0f;
    projectiles_.clear();
    impacts_.clear();
    soundEvents_.clear();
    footstepDist_ = 0.0f;
    zoneWasShrinking_ = false;
    zoneWarnTimer_ = 0.0f;
    accumulator_ = 0.0f;
    tick_ = 0;
    // Day/night + weather clock for this match (config
    // game.timeOfDay / game.dayLength / game.weather).
    game::EnvironmentConfig envCfg;
    envCfg.timeOfDay = match.timeOfDay;
    envCfg.dayLengthSec = match.dayLengthSec;
    envCfg.weather = match.weather;
    envCfg.seed = match.seed ^ 0xE17A11u;
    environment_.Reset(envCfg);
    rain_.Reset(match.seed ^ 0x9A17u);
    editor_.Exit();
    prevEditorToggle_ = prevEditorPlace_ = prevEditorDelete_ = false;
    prevEditorCycleKind_ = prevEditorSave_ = prevEditorLoad_ = false;
    prevEditorUndo_ = prevEditorRedo_ = prevEditorDuplicate_ = false;
    prevEditorPick_ = prevEditorSnap_ = prevEditorAngleSnap_ = false;
    prevEditorClear_ = false;
    editor_.EndBrush();
    prevWeatherCycle_ = prevTimeAdvance_ = false;
    layoutEnvApplied_ = false;
    StartMatch();
    // Editor layout: re-apply the in-memory placements (they
    // survive lobby trips), else auto-load the saved file once so
    // F5 in a previous session is part of this match.
    if (!editor_.layout.objects.empty()) {
        ReapplyEditorLayout();
    } else if (match.editorAutoLoad && !layoutLoadAttempted_) {
        layoutLoadAttempted_ = true;
        std::error_code ec;
        if (std::filesystem::exists(match.editorLayoutPath, ec)) {
            std::string error;
            if (LoadEditorLayout(error))
                Log(LogLevel::Info,
                    "editor: layout %s applied (%zu objects)",
                    match.editorLayoutPath.c_str(),
                    editor_.layout.objects.size());
            else
                Log(LogLevel::Warning, "editor: layout load: %s",
                    error.c_str());
        }
    }
    Log(LogLevel::Info,
        "environment: %s %s, day length %.0f s, wind %.1f m/s",
        environment_.ClockText().c_str(),
        game::WeatherName(environment_.Weather()),
        double(match.dayLengthSec),
        double(environment_.State().windSpeed));
}

bool MapSession::TogglePlayerEmote() {
    if (playerEmote_.active()) {
        playerEmote_.stop();
        return false;
    }
    if (!player.s.alive || player.s.downed || Driving() ||
        Dropping() || inventoryOpen_ ||
        editor_.active || playerEmoteKind_ ==
                              engine::lobby::EmoteKind::None)
        return false;
    playerEmote_.play(playerEmoteKind_);
    SetPickupMessage(std::string(engine::lobby::emoteName(playerEmoteKind_)) +
                         "  (move/fire to cancel)",
                     1.6f);
    return true;
}

void MapSession::SetRemotePlayers(std::vector<RemotePlayer> remotes) {
    for (RemotePlayer& r : remotes) {
        // Deterministic outfit until cosmetics replicate over net.
        r.look = engine::lobby::lookForSeed(r.id * 7919u + 13u);
        for (const RemotePlayer& old : remotes_) {
            if (old.id != r.id) continue;
            Vec3 moved = r.position - old.position;
            moved.z = 0.0f;
            r.walkPhase = old.walkPhase + moved.Length() * 2.6f;
            r.emote = old.emote; // keep a playing emote continuous
            break;
        }
    }
    remotes_ = std::move(remotes);
    RebuildHitboxes();
}

std::vector<BotBody> MapSession::ExportBotBodies() const {
    std::vector<BotBody> out;
    out.reserve(bots_.size());
    for (const Bot& bot : bots_) {
        // Alive/downed always; dead only through the fall window
        // so joiners see the death, then the body despawns.
        if (!bot.alive && bot.deathTime > 4.0f) continue;
        BotBody body;
        body.key = bot.id;
        body.position = bot.position;
        body.velocity = bot.velocity;
        body.yawDeg = bot.yawDeg;
        body.health = bot.alive ? std::max(0.0f, bot.health) : 0.0f;
        body.maxHealth = std::max(1.0f, bot.maxHealth);
        body.alive = bot.alive;
        body.downed = bot.alive && bot.downed;
        body.weaponId = 0;
        if (bot.weapon.def) {
            for (int i = 0; i < MapWeaponCatalogCount(); ++i)
                if (&MapCatalogWeaponDef(i) == bot.weapon.def) {
                    body.weaponId = uint16_t(i);
                    break;
                }
        }
        body.squadId = std::clamp(bot.squadId, 0, 63);
        body.squadSlot = std::clamp(bot.squadSlot, 0, 7);
        body.subKind = bot.horde ? uint8_t(bot.hordeKind) : 0;
        body.flags = uint8_t((bot.elite ? 1 : 0) |
                             (bot.isSquadmate ? 2 : 0) |
                             (bot.campaign ? 4 : 0));
        out.push_back(body);
    }
    return out;
}

bool MapSession::DamageBotByKey(uint32_t botKey, float damage,
                                uint32_t shooterNetId,
                                Vec3 shooterPos, bool headshot,
                                uint16_t weaponId) {
    Bot* bot = BotById(botKey);
    if (!bot || !bot->alive || damage <= 0.0f || damage > 1000.0f)
        return false;
    // Range sanity (LAN trust, but a hit from across the map
    // through every wall is still refused): shooter must be a
    // known remote (or position supplied) within weapon range.
    Vec3 from = shooterPos;
    bool haveFrom = from.x != 0.0f || from.y != 0.0f ||
                    from.z != 0.0f;
    if (!haveFrom)
        for (const RemotePlayer& r : remotes_)
            if (r.id == shooterNetId) {
                from = r.position;
                haveFrom = true;
            }
    if (haveFrom &&
        (from - bot->position).Length() > 450.0f)
        return false;
    const char* weaponName = "";
    if (int(weaponId) < MapWeaponCatalogCount())
        weaponName = MapCatalogWeaponDef(int(weaponId)).name.c_str();
    DamageBot(*bot, damage, kRemoteAttackerBase + shooterNetId,
              weaponName, headshot);
    return true;
}

void MapSession::SetRemoteBots(std::vector<RemoteBot> bots) {
    for (RemoteBot& rb : bots) {
        rb.look = engine::lobby::lookForSeed(rb.id * 104729u + 7u);
        for (const RemoteBot& old : remoteBots_) {
            if (old.id != rb.id) continue;
            Vec3 moved = rb.position - old.position;
            moved.z = 0.0f;
            rb.walkPhase = old.walkPhase + moved.Length() * 2.6f;
            if (old.alive && !rb.alive) {
                rb.deathTime = 0.0f; // fall starts now
                rb.hitFlash = 0.2f;
            } else if (!rb.alive) {
                rb.deathTime = old.deathTime;
            }
            if (rb.alive && rb.health < old.health - 0.5f)
                rb.hitFlash = 0.15f;
            else if (rb.alive)
                rb.hitFlash = old.hitFlash;
            break;
        }
    }
    remoteBots_ = std::move(bots);
    RebuildHitboxes();
}

float MapSession::ApplyAuthoritative(Vec3 position, Vec3 velocity,
                                     float health, bool alive,
                                     bool downed) {
    // Driving/dropping positions re-sync from the vehicle/drop
    // state next tick; health still applies.
    float correction = (position - player.s.position).Length();
    if (correction > 0.75f) { // prediction drifted: snap to server
        player.s.position = position;
        player.s.velocity = velocity;
    }
    if (alive) {
        if (spectate_.Active()) spectate_.Stop(); // server revived us
        player.s.alive = true;
        player.s.health = health;
        if (downed && !player.s.downed) {
            player.s.downed = true;
            player.s.move = game::MoveState::Downed;
            bleedoutRemaining_ = squad_.cfg.bleedoutSec;
            EmitSound(SoundEventType::Downed, player.s.position,
                      true, 0, 1.0f);
        } else if (!downed && player.s.downed && health > 0.0f) {
            player.s.downed = false; // a squadmate revived us
            bleedoutRemaining_ = 0.0f;
            EmitSound(SoundEventType::Revive, player.s.position,
                      true, 0, 1.0f);
            SetPickupMessage("REVIVED BY SQUAD", 2.5f);
        }
    } else if (player.s.alive) {
        player.s.alive = false;
        player.s.downed = false;
        player.s.move = game::MoveState::Dead;
        // LAN client death: server owns the kill, but the local
        // killcam/recap/results still run (killer from the last
        // locally recorded hit, else unknown).
        if (matchStarted_ && br_.players.size() > 1 &&
            !postMatch_.Active() && !spectate_.Active()) {
            localSurvivalSec_ = matchTime_;
            uint32_t killer = 0xFFFFFFFFu;
            if (!lastHitByVictim_.empty() &&
                matchTime_ - lastHitByVictim_[0].t < 20.0f)
                killer = lastHitByVictim_[0].attacker;
            pendingKillerId_ = killer;
            pendingDeathCause_ = "lan";
            pendingDeathTime_ = matchTime_;
            if (match.spectateEnabled && HasSpectateTarget() &&
                spectate_.Begin(SpectateTargets(), player.s.position,
                                player.s.yawDeg, player.s.pitchDeg)) {
                spectate_.cfg.mouseSensDeg = mouseSensitivityDeg;
                spectate_.cfg.padSensDeg = padSensitivityDeg;
                placement_ = 0;
                matchOver_ = false;
                killFeed_ = "YOU DIED - SPECTATING " +
                            SpectateTargetName();
                killFeedTimer_ = 8.0f;
                Log(LogLevel::Info,
                    "match: LAN death, spectating %s",
                    SpectateTargetName().c_str());
            } else {
                matchOver_ = true;
                br_.Recount();
                placement_ = std::max(1, br_.squadsAlive);
                BeginPostMatchDeath(killer, "lan");
                MaybeSaveReplay(placement_, false);
            }
        }
    }
    return correction;
}

void MapSession::Tick(const MapInput& input, float dt) {
    if (!loaded() || dt <= 0.0f) return;
    dt = std::min(dt, 0.1f);
    // Replicated bot bodies age locally between snapshots
    // (death fall/sink + hit flash); positions are snapshot-fed.
    for (RemoteBot& rb : remoteBots_) {
        if (!rb.alive) rb.deathTime += dt;
        rb.hitFlash = std::max(0.0f, rb.hitFlash - dt);
    }
    a11y.TickSubtitles(dt); // caption expiry, every state

    // Environment keys work in and out of the editor: F2 cycles
    // weather, F3 jumps the clock an hour (sunset/night on demand).
    if (input.weatherCycle && !prevWeatherCycle_) {
        static const game::WeatherKind kOrder[] = {
            game::WeatherKind::Clear, game::WeatherKind::Overcast,
            game::WeatherKind::Rain, game::WeatherKind::Storm,
            game::WeatherKind::Fog};
        int next = 0;
        for (int i = 0; i < 5; ++i)
            if (kOrder[i] == environment_.Weather()) next = (i + 1) % 5;
        environment_.SetWeather(kOrder[next]);
        editor_.status =
            std::string("WEATHER ") +
            game::WeatherName(environment_.Weather());
        for (char& c : editor_.status)
            c = (char)std::toupper((unsigned char)c);
        Log(LogLevel::Info, "environment: weather %s",
            game::WeatherName(environment_.Weather()));
    }
    prevWeatherCycle_ = input.weatherCycle;
    if (input.timeAdvance && !prevTimeAdvance_) {
        environment_.SetTimeOfDay(environment_.TimeOfDay() + 1.0f);
        Log(LogLevel::Info, "environment: time %s",
            environment_.ClockText().c_str());
    }
    prevTimeAdvance_ = input.timeAdvance;

    // F1 editor toggle. Entering flies from the current camera;
    // leaving returns to the untouched player body.
    if (input.editorToggle && !prevEditorToggle_) {
        if (editor_.active) {
            editor_.Exit();
            Log(LogLevel::Info, "editor: off (%zu objects placed)",
                editor_.layout.objects.size());
        } else {
            inventoryOpen_ = false;
            editor_.Enter(CameraEye(), CameraYawDeg(),
                          CameraPitchDeg());
            editorAim_ = ComputeEditorAimPoint();
            Log(LogLevel::Info,
                "editor: on - Tab kind, Q/E variant, LMB place, "
                "RMB delete, R rotate, F5 save, F9 load, F1 exit");
        }
    }
    prevEditorToggle_ = input.editorToggle;

    TickEnvironment(dt);
    if (editor_.active) {
        TickEditor(input, dt);
        return; // match pauses while editing
    }
    if (theaterActive_) {
        // Replay playback: pose from the recording, no simulation.
        TickTheater(input, dt);
        return;
    }

    // Tab inventory: toggle + keys. While open the match keeps
    // running (bots/zone) but the player cannot move/fire/look;
    // a suppressed copy of the input drives the rest of the tick.
    MapInput suppressed;
    const MapInput* activeInput = &input;
    if (input.inventoryToggle && !prevInventoryToggle_ &&
        player.s.alive && !Driving() && !Flying() && !Dropping()) {
        inventoryOpen_ = !inventoryOpen_;
        inventoryCursor_ = 0;
        adsBlend_ = 0.0f;
        EmitSound(SoundEventType::WeaponSwitch, Eye(), true,
                  CurrentWeaponId(), 0.5f, inventoryOpen_ ? 1.2f : 0.9f);
        Log(LogLevel::Info, "inventory: %s (%zu in backpack)",
            inventoryOpen_ ? "open" : "closed", backpack_.size());
    }
    prevInventoryToggle_ = input.inventoryToggle;
    if (inventoryOpen_) {
        if (!player.s.alive) inventoryOpen_ = false;
        else TickInventory(input);
    } else {
        prevInventoryUp_ = input.inventoryUp;
        prevInventoryDown_ = input.inventoryDown;
        prevInventoryConfirm_ = input.inventoryConfirm;
        prevInventoryDrop_ = input.inventoryDrop;
    }
    if (inventoryOpen_ || postMatch_.Active() || spectate_.Active()) {
        suppressed = input;
        suppressed.moveForward = suppressed.moveRight = 0.0f;
        suppressed.lookDX = suppressed.lookDY = 0.0f;
        suppressed.padLookX = suppressed.padLookY = 0.0f;
        suppressed.padAds = false; // no aim-assist snap from menus
        suppressed.jump = suppressed.sprint = suppressed.crouch = false;
        suppressed.prone = suppressed.slide = false;
        suppressed.leanLeft = suppressed.leanRight = false;
        suppressed.fire = suppressed.ads = suppressed.reload = false;
        suppressed.firePressed = false;
        suppressed.interact = false;
        suppressed.vehicleToggle = false;
        if (postMatch_.Active()) {
            // Killcam/recap/results own the screen; the world keeps
            // simulating behind them (TickMatch ticks the flow).
            suppressed.emoteToggle = false;
            suppressed.pingPressed = false;
            suppressed.voicePushToTalk = false;
            suppressed.inventoryToggle = false;
        }
        if (spectate_.Active()) {
            // Dead: no emote/ping/inventory, but squad voice stays
            // live. Move/look in the original input drive the
            // spectate free-cam via TickSpectate.
            suppressed.emoteToggle = false;
            suppressed.pingPressed = false;
            suppressed.inventoryToggle = false;
        }
        suppressed.weaponSlot = -1;
        suppressed.cycleFireMode = false;
        suppressed.consumableKey = -1;
        activeInput = &suppressed;
    }
    const MapInput& in2 = *activeInput;

    // Emote (T): third-person showcase in-match. Any real action
    // cancels it; looking around does not (orbit your own dance).
    if (in2.emoteToggle && !prevEmoteToggle_) TogglePlayerEmote();
    prevEmoteToggle_ = in2.emoteToggle;
    if (playerEmote_.active()) {
        const bool cancel =
            !player.s.alive || Driving() || Flying() || Dropping() ||
            inventoryOpen_ ||
            std::fabs(in2.moveForward) > 0.3f ||
            std::fabs(in2.moveRight) > 0.3f || in2.fire || in2.ads ||
            in2.jump || in2.sprint || in2.crouch || in2.prone ||
            in2.reload || in2.vehicleToggle || in2.weaponSlot >= 0 ||
            in2.consumableKey >= 0;
        if (cancel) playerEmote_.stop();
        else playerEmote_.tick(dt);
    }

    // Sprint overrides ADS (PUBG): gun down, full speed, no fire.
    const bool sprinting = in2.sprint && in2.moveForward > 0.5f &&
                           !in2.crouch && !in2.prone;
    const bool effectiveAds = in2.ads && !sprinting;

    // Look: raw mouse counts are +right/+down. In the rendered
    // view, mouse right must increase MapSession yaw (the old
    // subtraction turned the view left on Charles's build); mouse
    // down decreases pitch. Optional inversion flips each axis.
    // Sensitivity scales down with ADS zoom so scoped aim stays
    // controllable.
    const float zoom = Lerp(1.0f, CurrentWeapon().AdsZoom(), adsBlend_);
    const float sens = mouseSensitivityDeg / zoom;
    const float padSens = padSensitivityDeg / zoom;
    // Gamepad aim assist (accessibility.h): pad only, and only on
    // frames the mouse did not move, so mouse/keyboard aim is
    // never assisted. Friction scales this frame's stick look;
    // snap (ADS-press edge) and magnetism add yaw/pitch deltas.
    // Targets are hostile, alive, non-downed bots/remotes with
    // line of sight to the chest; teammates never attract aim.
    float padLookX = in2.padLookX, padLookY = in2.padLookY;
    float assistYaw = 0.0f, assistPitch = 0.0f;
    lastAimAssist_ = {};
    const bool mouseLook = std::fabs(in2.lookDX) > 0.01f ||
                           std::fabs(in2.lookDY) > 0.01f;
    if (in2.usingGamepad && !mouseLook && player.s.alive &&
        !player.s.downed && !Driving() && !Boating() && !Flying() &&
        !Dropping() &&
        !inventoryOpen_ && !editor_.active && !postMatch_.Active() &&
        !spectate_.Active() && !theaterActive_) {
        std::vector<accessibility::AimTarget> targets;
        const Vec3 eye = Eye();
        for (const Bot& bot : bots_) {
            if (!bot.alive || bot.downed || bot.isSquadmate) continue;
            if (mode_.Active() && TeamOfId(bot.id) == TeamOfId(0))
                continue; // arcade teammate
            accessibility::AimTarget t;
            t.position = bot.Chest();
            t.velocity = bot.velocity;
            t.visible = map.world.LineOfSight(eye, t.position);
            t.hostile = true;
            targets.push_back(t);
        }
        for (const RemotePlayer& r : remotes_) {
            if (!r.alive || r.downed) continue;
            if (lanSquadActive_ && r.squadId >= 0 &&
                r.squadId == lanSquadId_)
                continue; // LAN squadmate
            accessibility::AimTarget t;
            t.position = r.position + Vec3{0, 0, 1.25f};
            t.visible = map.world.LineOfSight(eye, t.position);
            t.hostile = true;
            targets.push_back(t);
        }
        for (const RemoteBot& rb : remoteBots_) {
            if (!rb.alive || rb.downed || rb.Squadmate()) continue;
            accessibility::AimTarget t;
            t.position = rb.position + Vec3{0, 0, 1.25f};
            t.visible = map.world.LineOfSight(eye, t.position);
            t.hostile = true;
            targets.push_back(t);
        }
        accessibility::AimAssistSettings assist =
            a11y.settings.aimAssist;
        // Lead only for simulated rounds; hitscan guns aim true.
        const game::WeaponDef* def = CurrentWeapon().def;
        assist.projectileSpeed =
            def && !def->hitscan ? def->muzzleVelocity : 0.0f;
        lastAimAssist_ = accessibility::ComputeAimAssist(
            accessibility::InputDevice::Gamepad, eye, player.s.yawDeg,
            player.s.pitchDeg, in2.padLookX, -in2.padLookY,
            effectiveAds && in2.padAds,
            effectiveAds && in2.padAds && !prevPadAds_, dt, targets,
            assist);
        padLookX *= lastAimAssist_.stickScale;
        padLookY *= lastAimAssist_.stickScale;
        assistYaw = lastAimAssist_.yawDeltaDeg;
        assistPitch = lastAimAssist_.pitchDeltaDeg;
    }
    prevPadAds_ = in2.padAds;
    const float mouseYawDelta =
        (invertMouseX ? -in2.lookDX : in2.lookDX) * sens;
    const float mousePitchDelta =
        (invertMouseY ? in2.lookDY : -in2.lookDY) * sens;
    float yaw = player.s.yawDeg + mouseYawDelta
              - padLookX * padSens * dt + assistYaw;
    float pitch = player.s.pitchDeg + mousePitchDelta
                - padLookY * padSens * dt + assistPitch;
    pitch = Clamp(pitch, -89.0f, 89.0f);
    while (yaw > 180.0f) yaw -= 360.0f;
    while (yaw < -180.0f) yaw += 360.0f;

    const bool vehicleEdge =
        in2.vehicleToggle && !prevVehicleToggle_;
    prevVehicleToggle_ = in2.vehicleToggle;
    const bool jumpEdge = in2.jump && !prevJump_;
    prevJump_ = in2.jump;
    // Weapons-down input for driving/dropping ticks (timers and
    // projectiles still advance, firing/ADS/switch do not).
    MapInput passiveInput = input;
    passiveInput.fire = passiveInput.ads = passiveInput.reload = false;
    passiveInput.firePressed = false;
    passiveInput.weaponSlot = -1;
    passiveInput.cycleFireMode = false;
    passiveInput.consumableKey = -1;

    if (Dropping()) {
        CancelConsumableUse();
        throwableMode_ = false;
        player.s.yawDeg = yaw;
        player.s.pitchDeg = pitch;
        TickDrop(input, dt, vehicleEdge, vehicleEdge || jumpEdge);
        TickVehicles(input, dt);
        TickBoats(input, dt);
        TickAircraft(input, dt); // bailed-from heli flies on
        RebuildHitboxes();
        TickWeapons(passiveInput, dt, false);
        TickMatch(input, dt);
        return;
    }
    const bool wasDriving = Driving();
    const bool wasBoating = Boating();
    const bool wasFlying = Flying();
    // F swaps with a ground weapon when no ride is in reach
    // (E does the same in TickMatch; F keeps driving priority).
    if (!wasDriving && !wasBoating && !wasFlying && vehicleEdge &&
        player.s.alive && !NearbyVehicle() && !NearbyBoat() &&
        !NearbyAircraft()) {
        if (const LootPickup* nearPtr = NearbyLoot();
            nearPtr && nearPtr->kind == LootKind::Weapon)
            PickupNearbyLoot();
    }
    if (!wasDriving && !wasBoating && !wasFlying && vehicleEdge &&
        player.s.alive) {
        // Nearest ride wins when several are in reach.
        const game::Vehicle* nv = NearbyVehicle();
        const game::Boat* nb = NearbyBoat();
        const game::Aircraft* na = NearbyAircraft();
        float dv = nv ? (nv->position - player.s.position).Length()
                      : 1e9f;
        float db = nb ? (nb->position - player.s.position).Length()
                      : 1e9f;
        float da = na ? (na->position - player.s.position).Length()
                      : 1e9f;
        if (da < dv && da < db) TryEnterAircraft();
        else if (db < dv) TryEnterBoat();
        else TryEnterVehicle();
    }
    if (wasFlying && vehicleEdge) {
        ExitAircraft(); // ground exit, or bailout -> parachute
        if (Dropping()) {
            TickAircraft(input, dt);
            RebuildHitboxes();
            TickWeapons(passiveInput, dt, false);
            TickMatch(input, dt);
            return;
        }
        // Fall through to on-foot movement this tick.
    } else if (Flying()) {
        CancelConsumableUse();
        CancelRepair();
        throwableMode_ = false;
        player.s.yawDeg = yaw;
        player.s.pitchDeg = pitch;
        const game::Aircraft& flown = aircraft_[(size_t)flyingIndex_];
        if (std::fabs(in2.lookDX) < 0.5f && flown.Speed() > 5.0f) {
            float dyaw = flown.yawDeg - player.s.yawDeg;
            while (dyaw > 180.0f) dyaw -= 360.0f;
            while (dyaw < -180.0f) dyaw += 360.0f;
            player.s.yawDeg += dyaw * Clamp(dt * 0.9f, 0.0f, 1.0f);
        }
        TickAircraft(input, dt);
        TickVehicles(input, dt);
        TickBoats(input, dt);
        if (Flying()) SyncDriverToAircraft();
        RebuildHitboxes();
        TickWeapons(passiveInput, dt, false);
        TickMatch(input, dt);
        return;
    }
    if (wasBoating && vehicleEdge) {
        ExitBoat();
        // Fall through to swim/on-foot movement this tick.
    } else if (Boating()) {
        CancelConsumableUse();
        throwableMode_ = false;
        player.s.yawDeg = yaw;
        player.s.pitchDeg = pitch;
        const game::Boat& driven = boats_[(size_t)boatingIndex_];
        if (std::fabs(in2.lookDX) < 0.5f &&
            driven.ForwardSpeed() > 4.0f) {
            float dyaw = driven.yawDeg - player.s.yawDeg;
            while (dyaw > 180.0f) dyaw -= 360.0f;
            while (dyaw < -180.0f) dyaw += 360.0f;
            player.s.yawDeg += dyaw * Clamp(dt * 0.9f, 0.0f, 1.0f);
        }
        TickBoats(input, dt);
        TickVehicles(input, dt);
        TickAircraft(input, dt);
        if (Boating()) SyncDriverToBoat();
        RebuildHitboxes();
        TickWeapons(passiveInput, dt, false);
        TickMatch(input, dt);
        return;
    }
    if (wasDriving && vehicleEdge) {
        ExitVehicle();
        // Fall through to on-foot movement this tick.
    } else if (Driving()) {
        CancelConsumableUse();
        throwableMode_ = false;
        player.s.yawDeg = yaw;
        player.s.pitchDeg = pitch;
        // Chase camera slowly auto-aligns behind the buggy when
        // driving forward hands-off the mouse (free look otherwise).
        const game::Vehicle& driven = vehicles_[(size_t)drivingIndex_];
        if (std::fabs(in2.lookDX) < 0.5f &&
            driven.ForwardSpeed() > 4.0f) {
            float dyaw = driven.yawDeg - player.s.yawDeg;
            while (dyaw > 180.0f) dyaw -= 360.0f;
            while (dyaw < -180.0f) dyaw += 360.0f;
            player.s.yawDeg += dyaw * Clamp(dt * 0.9f, 0.0f, 1.0f);
        }
        TickVehicles(input, dt);
        TickBoats(input, dt);
        TickAircraft(input, dt);
        if (Driving()) SyncDriverToVehicle();
        RebuildHitboxes();
        TickWeapons(passiveInput, dt, false);
        TickMatch(input, dt);
        return;
    }

    game::PlayerInput in;
    in.moveForward = Clamp(in2.moveForward, -1.0f, 1.0f);
    in.moveRight = Clamp(in2.moveRight, -1.0f, 1.0f);
    in.yawDeg = yaw;
    in.pitchDeg = pitch;
    in.jump = in2.jump;
    in.sprint = in2.sprint;
    in.crouch = in2.crouch;
    in.prone = in2.prone;
    in.slide = in2.slide;
    in.leanLeft = in2.leanLeft;
    in.leanRight = in2.leanRight;
    in.fire = in2.fire;
    in.ads = effectiveAds;
    in.reload = in2.reload;
    in.interact = in2.interact;

    // Consumables: keys 4/5/6, throw charge/cook, heal channel,
    // boost + blind timers. Runs before movement so the heal
    // slowdown and boost speed scale apply this tick, and before
    // TickWeapons so 1/2/3 exits throwable mode in time to switch.
    TickConsumables(in2, dt, sprinting);
    if (useChannel_.active || repairChannel_.active) {
        in.moveForward *= 0.45f;
        in.moveRight *= 0.45f;
        in.sprint = false;
        in.slide = false;
    }
    player.s.speedScale = boost_.SpeedScale();
    if (hordeActive_) {
        if (const game::HordePlayer* hp =
                hordeRun_.Player(hordeLocalId_))
            player.s.speedScale *= hp->speedMul;
    } else if (hordeMirrorActive_) {
        // Joiner SpeedUp stacks (host sim matches via
        // NetServer::SetPlayerSpeedScale).
        player.s.speedScale *= hordeMirrorSpeedMul_;
    }

    // Fixed-step movement: same step client prediction and server
    // simulation will use; render dt only feeds the accumulator.
    const Vec3 posBefore = player.s.position;
    constexpr float kStep = 1.0f / 60.0f;
    accumulator_ += dt;
    int steps = 0;
    float drownDamage = 0.0f;
    while (accumulator_ >= kStep && steps < 8) {
        in.tick = ++tick_;
        in.weaponId = uint16_t(CurrentWeaponId());
        lastInput_ = in;
        // Swimming (terrain water): chest-deep starts a swim, the
        // swim controller owns movement until the shore exit.
        float seabed = match.hasWater ? SeabedHeight(player.s.position)
                                      : -1e6f;
        bool swimStep = match.hasWater && player.s.alive &&
                        !player.s.downed &&
                        (swim_.Swimming() ||
                         (swim_.ShouldSwim(seabed, match.waterLevel) &&
                          player.s.position.z <
                              match.waterLevel + 0.15f));
        if (swimStep) {
            game::SwimInput sin;
            sin.moveForward = in.moveForward;
            sin.moveRight = in.moveRight;
            sin.yawDeg = yaw;
            sin.pitchDeg = pitch;
            sin.jump = in2.jump;
            sin.crouch = in2.crouch || in2.prone;
            sin.sprint = in2.sprint;
            Vec3 fwd = player.s.ForwardFlat();
            Vec3 shorePt = player.s.position + fwd * 1.15f;
            float shoreGround = SeabedHeight(shorePt);
            game::SwimEvents ev = swim_.Step(
                player.s, sin, seabed, match.waterLevel, kStep,
                shoreGround, shorePt);
            drownDamage += ev.drownDamage;
            if (ev.enteredWater) {
                adsBlend_ = 0.0f;
                Log(LogLevel::Info,
                    "swim: entered water (weapon stowed, Ctrl dive, "
                    "Space surface/mantle)");
            }
            if (ev.exitedShore)
                Log(LogLevel::Info, "swim: exited onto shore%s",
                    ev.mantledOut ? " (mantle)" : "");
        } else {
            if (match.hasWater)
                swim_.UpdateDry(player.s, seabed, match.waterLevel,
                                kStep);
            // Wading drag: scale the wish input by depth.
            game::PlayerInput pin = in;
            float wade = swim_.WadeSpeedScale();
            pin.moveForward *= wade;
            pin.moveRight *= wade;
            player.Step(pin, kStep, &map.world);
        }
        accumulator_ -= kStep;
        ++steps;
    }
    if (drownDamage > 0.0f && player.s.alive)
        DamagePlayer(drownDamage, 0xFFFFFFFFu, "drowning", "", false, 1.0f);
    if (steps == 8) accumulator_ = 0.0f; // drop backlog, no spiral
    // Look stays responsive even between movement steps.
    player.s.yawDeg = yaw;
    player.s.pitchDeg = pitch;

    // Footsteps by distance travelled (stride length by stance).
    if (player.s.alive && player.s.grounded && !Swimming()) {
        Vec3 moved = player.s.position - posBefore;
        moved.z = 0.0f;
        footstepDist_ += moved.Length();
        const float stride = sprinting ? 2.9f : in2.crouch ? 1.6f : 2.2f;
        while (footstepDist_ >= stride) {
            footstepDist_ -= stride;
            EmitSound(SoundEventType::Footstep, player.s.position, true, 0,
                      sprinting ? 1.0f : in2.crouch ? 0.35f : 0.7f,
                      RandRange(0.92f, 1.08f));
        }
    }
    RebuildHitboxes(); // characters are raycastable this tick
    if (Swimming()) {
        CancelConsumableUse();
        throwableMode_ = false;
        TickWeapons(passiveInput, dt, false);
    }
    else TickWeapons(input, dt, sprinting);
    TickMatch(input, dt);
    TickVehicles(input, dt); // parked buggies settle / coast
    TickBoats(input, dt);    // parked boats bob / wake fades
    TickAircraft(input, dt); // parked aircraft spool down / burn
    RebuildHitboxes();
}

// ---- weapons ----------------------------------------------------------------

float MapSession::Rand01(void* ctx) {
    auto* self = static_cast<MapSession*>(ctx);
    uint32_t x = self->rngState_;
    x ^= x << 13; x ^= x >> 17; x ^= x << 5; // xorshift32
    self->rngState_ = x;
    return (float)(x >> 8) * (1.0f / 16777216.0f);
}

void MapSession::SwitchWeapon(int slot) {
    if (slot < 0 || slot >= kWeaponSlots || slot == weaponIndex_) return;
    // Gun Game carries exactly the ladder gun; infected have none.
    if (mode_.Active() &&
        (mode_.kind == game::ModeKind::GunGame || PlayerMeleeOnly()))
        return;
    weapons_[weaponIndex_].CancelReload();
    weaponIndex_ = slot;
    EmitSound(SoundEventType::WeaponSwitch, Eye(), true,
              weaponIds_[slot], 0.8f);
    drawTimer_ = weapons_[slot].def->drawTime;
    adsBlend_ = 0.0f;
    const game::Weapon& w = CurrentWeapon();
    Log(LogLevel::Info, "weapon: %s (%d/%d)", w.def->name.c_str(), w.mag,
        w.reserve);
}

float MapSession::CurrentFovYDeg() const {
    if (Driving()) {
        float kick = Clamp(DrivingVehicle()->Speed() / 34.0f, 0.0f, 1.0f);
        return fovYDeg + kick * 7.0f;
    }
    if (Boating()) {
        float kick = Clamp(DrivingBoat()->Speed() / 19.0f, 0.0f, 1.0f);
        return fovYDeg + kick * 6.0f;
    }
    if (Flying()) {
        float kick =
            Clamp(FlyingAircraft()->Speed() / 62.0f, 0.0f, 1.0f);
        return fovYDeg + kick * 8.0f;
    }
    if (drop_.phase == game::DropPhase::Freefall) return fovYDeg + 7.0f;
    if (drop_.phase == game::DropPhase::Chute) return fovYDeg + 3.0f;
    float zoom = CurrentWeapon().AdsZoom();
    return Lerp(fovYDeg, fovYDeg / std::max(zoom, 1.0f), adsBlend_);
}

float MapSession::SpreadDeg() const {
    float scale = Lerp(player.MoveSpreadScale(), 1.0f, adsBlend_ * 0.6f);
    return CurrentWeapon().CurrentSpreadDeg(adsBlend_, scale);
}

float MapSession::MuzzleFlash01() const {
    return muzzleFlashLife_ > 0.0f
               ? Clamp(muzzleFlash_ / muzzleFlashLife_, 0.0f, 1.0f)
               : 0.0f;
}

float MapSession::ReloadProgress01() const {
    const game::Weapon& w = CurrentWeapon();
    if (!w.Reloading()) return 1.0f;
    float total = w.ReloadTime();
    return Clamp(1.0f - w.ReloadRemaining() / std::max(total, 0.01f),
                 0.0f, 1.0f);
}

float MapSession::DrawProgress01() const {
    float total = CurrentWeapon().def->drawTime;
    return Clamp(1.0f - drawTimer_ / std::max(total, 0.01f), 0.0f, 1.0f);
}

void MapSession::AddImpact(const physics::Hit& hit, float damage) {
    ImpactMark mark;
    mark.point = hit.point;
    mark.normal = hit.normal.Length() > 0.5f ? hit.normal.Normalized()
                                             : Vec3{0, 0, 1};
    mark.surface = hit.surface;
    mark.damage = damage;
    mark.size = hit.surface == physics::Surface::Metal ? 0.06f
              : hit.surface == physics::Surface::Glass ? 0.13f
              : hit.surface == physics::Surface::Flesh ? 0.10f
                                                       : 0.09f;
    impacts_.push_back(mark);
    if (impacts_.size() > 160)
        impacts_.erase(impacts_.begin(),
                       impacts_.begin() + (impacts_.size() - 160));
    ++hitsLanded_;
    lastHitDamage_ = damage;
    hitmarker_ = 0.12f;
}

void MapSession::TickWeapons(const MapInput& input, float dt,
                             bool sprinting) {
    if (input.weaponSlot >= 0 && WeaponVisible())
        SwitchWeapon(input.weaponSlot);
    if (input.cycleFireMode && WeaponVisible())
        weapons_[weaponIndex_].CycleMode();
    game::Weapon& weapon = weapons_[weaponIndex_];
    const game::WeaponDef& def = *weapon.def;

    // ADS blend (sprint / weapon draw force the gun down).
    const bool wantAds = input.ads && !sprinting && drawTimer_ <= 0.0f &&
                         WeaponVisible();
    const float adsRate = dt / std::max(weapon.AdsTime(), 0.01f);
    adsBlend_ = Clamp(adsBlend_ + (wantAds ? adsRate : -adsRate), 0.0f, 1.0f);
    drawTimer_ = std::max(0.0f, drawTimer_ - dt);

    // Viewmodel bob (grounded movement) + look sway (gun lags).
    const float hSpeed = Vec3{player.s.velocity.x, player.s.velocity.y, 0}
                             .Length();
    const float bobTarget = player.s.grounded
                                ? Clamp(hSpeed / player.cfg.walkSpeed, 0.0f,
                                        1.4f)
                                : 0.0f;
    bobAmount_ = Lerp(bobAmount_, bobTarget, Clamp(dt * 6.0f, 0.0f, 1.0f));
    if (player.s.grounded) bobPhase_ += hSpeed * dt * 1.9f;
    const float swayK = Clamp(dt * 10.0f, 0.0f, 1.0f);
    swayYawDeg_ = Lerp(swayYawDeg_,
                       Clamp(input.lookDX * 0.03f, -3.0f, 3.0f), swayK);
    swayPitchDeg_ = Lerp(swayPitchDeg_,
                         Clamp(input.lookDY * 0.03f, -2.5f, 2.5f), swayK);

    // Cooldowns/reload progress for the whole loadout.
    for (int i = 0; i < kWeaponSlots; ++i)
        weapons_[i].Update(dt, input.fire && i == weaponIndex_);

    const bool reloadPressed = input.reload && !prevReload_;
    prevReload_ = input.reload;
    if (reloadPressed && WeaponVisible() && weapon.StartReload()) {
        Log(LogLevel::Info, "weapon: reloading %s", def.name.c_str());
        EmitSound(SoundEventType::Reload, Eye(), true, CurrentWeaponId());
    }

    // Fire. Recoil kick applies to the real aim (pull down to
    // compensate); viewKick_ is the viewmodel-only pose amount.
    const bool firePressed =
        input.firePressed || (input.fire && !prevFire_);
    prevFire_ = input.fire;
    const bool canFire = drawTimer_ <= 0.0f && !sprinting &&
                         player.s.alive && !player.s.downed &&
                         WeaponVisible();
    if (canFire && firePressed && weapon.mag <= 0 && !weapon.Reloading())
        EmitSound(SoundEventType::DryFire, Eye(), true, CurrentWeaponId());
    if (canFire && (input.fire || firePressed)) {
        const float spreadScale =
            Lerp(player.MoveSpreadScale(), 1.0f, adsBlend_ * 0.6f);
        game::ShotResult shot = weapon.TryFire(
            input.fire, firePressed, adsBlend_, spreadScale, Eye(),
            player.s.Forward(), &map.world, player.s.entity, &Rand01, this);
        if (shot.fired) {
            ++shotsFired_;
            training_.RecordShot();
            // Hitscan round that touched no target = streak break
            // (projectiles judge on impact in ApplyHit instead).
            if (training_.Enabled() && shot.projectiles.empty()) {
                bool hitTarget = false;
                for (const auto& hit : shot.hits)
                    if (hit.entity >= game::kTrainingEntityBase)
                        hitTarget = true;
                if (!hitTarget) training_.RecordMiss();
            }
            EmitSound(SoundEventType::Gunshot, Eye(), true,
                      CurrentWeaponId(), weapon.SoundScale(),
                      RandRange(0.97f, 1.03f));
            muzzleFlashLife_ =
                (def.cls == game::WeaponClass::Sniper ||
                         def.cls == game::WeaponClass::Shotgun
                     ? 0.09f
                     : 0.045f) *
                weapon.FlashScale();
            muzzleFlash_ = muzzleFlashLife_;
            const float kick = def.cls == game::WeaponClass::Sniper ? 0.95f
                             : def.cls == game::WeaponClass::Shotgun ? 0.85f
                             : def.cls == game::WeaponClass::SMG ? 0.22f
                             : def.cls == game::WeaponClass::Pistol ? 0.30f
                                                                     : 0.35f;
            viewKick_ = std::min(1.0f, viewKick_ + kick);
            player.s.pitchDeg =
                Clamp(player.s.pitchDeg + shot.recoilPitchDeg, -89.0f, 89.0f);
            player.s.yawDeg += shot.recoilYawDeg;
            while (player.s.yawDeg > 180.0f) player.s.yawDeg -= 360.0f;
            while (player.s.yawDeg < -180.0f) player.s.yawDeg += 360.0f;
            for (auto& p : shot.projectiles) projectiles_.push_back(p);
            for (const auto& hit : shot.hits) // hitscan (SMG)
                ApplyHit(hit, weapon.DamageAt(hit.dist, hit.damageScale),
                         player.s.entity);
        }
    }

    // Simulated rounds, substepped so gravity/drag stay accurate
    // and fast rounds register the first wall they cross.
    float remaining = dt;
    std::vector<physics::Hit> hits;
    while (remaining > 0.0f && !projectiles_.empty()) {
        const float step = std::min(remaining, 1.0f / 240.0f);
        hits.clear();
        game::StepProjectiles(projectiles_, step, map.world, hits,
                              environment_.State().wind);
        for (const auto& hit : hits) ApplyHit(hit, hit.damage, hit.owner);
        remaining -= step;
    }

    muzzleFlash_ = std::max(0.0f, muzzleFlash_ - dt);
    viewKick_ = std::max(0.0f, viewKick_ - dt * 5.5f);
    hitmarker_ = std::max(0.0f, hitmarker_ - dt);
    damageNumbers_.Tick(dt);
    for (auto& mark : impacts_) mark.age += dt;
    impacts_.erase(std::remove_if(impacts_.begin(), impacts_.end(),
                                  [](const ImpactMark& m) {
                                      return m.age >= m.life;
                                  }),
                   impacts_.end());
}

// ---- consumables + gear -------------------------------------------------
//
// Keys: 4 = throwable mode (press again cycles frag/smoke/flash/
// molotov), hold LMB to charge (a frag cooks while held), release
// to throw, RMB = underhand toss, 1/2/3 back to a gun. 5 = smart
// heal (medkit when badly hurt, else bandage), 6 = energy drink.
// Healing is a channel: move slow, sprint/fire/jump/switch cancels
// and keeps the item; completion spends it. Throwables simulate in
// game::ThrowableSystem; this layer resolves their events against
// characters (blast falloff + cover LOS, flash blind by facing,
// smoke blocking bot sight, molotov burn chunks).

void MapSession::ExitThrowableMode(bool drawGun) {
    if (!throwableMode_) return;
    throwableMode_ = false;
    throwCharge_ = throwCook_ = 0.0f;
    if (drawGun) drawTimer_ = CurrentWeapon().def->drawTime * 0.7f;
}

void MapSession::CancelConsumableUse(const char* why) {
    if (!useChannel_.active) return;
    useChannel_.Cancel();
    drawTimer_ = CurrentWeapon().def->drawTime * 0.6f;
    if (why && why[0])
        SetPickupMessage(std::string("HEAL CANCELLED - ") + why, 1.4f);
    Log(LogLevel::Info, "consumable: use cancelled (%s)",
        why ? why : "");
}

bool MapSession::PressThrowableKey() {
    if (!player.s.alive || player.s.downed || Driving() || Boating() ||
        Flying() || Dropping() || Swimming() || inventoryOpen_)
        return false;
    CancelConsumableUse();
    CancelRepair();
    if (consumables_.TotalThrowables() <= 0) {
        SetPickupMessage("NO THROWABLES - LOOT SOME (KEY 4)", 1.8f);
        EmitSound(SoundEventType::DryFire, Eye(), true,
                  CurrentWeaponId(), 0.6f, 1.3f);
        return false;
    }
    if (!throwableMode_) {
        throwableMode_ = true;
        if (consumables_.ThrowableCount(selectedThrowable_) <= 0)
            selectedThrowable_ =
                consumables_.NextThrowable(selectedThrowable_);
        adsBlend_ = 0.0f;
        weapons_[weaponIndex_].CancelReload();
    } else {
        // Cycle to the next stocked kind.
        selectedThrowable_ =
            consumables_.NextThrowable(selectedThrowable_);
    }
    throwCharge_ = throwCook_ = 0.0f;
    SetPickupMessage(
        std::string(game::ThrowableName(selectedThrowable_)) + " X" +
            std::to_string(
                consumables_.ThrowableCount(selectedThrowable_)) +
            " - HOLD LMB THROW, 4 CYCLE, 1 GUN",
        2.2f);
    EmitSound(SoundEventType::WeaponSwitch, Eye(), true,
              CurrentWeaponId(), 0.6f, 1.4f);
    return true;
}

bool MapSession::StartHealUse(game::HealKind kind) {
    if (!player.s.alive || player.s.downed || Driving() || Boating() ||
        Flying() || Dropping() || Swimming() || inventoryOpen_ ||
        useChannel_.active)
        return false;
    CancelRepair();
    if (consumables_.HealCount(kind) <= 0) {
        SetPickupMessage(std::string("NO ") + game::HealName(kind),
                         1.8f);
        return false;
    }
    const game::HealDef& def = game::HealDefFor(kind);
    if (kind == game::HealKind::EnergyDrink) {
        if (boost_.points >= game::BoostMeter::kMax - 1.0f) {
            SetPickupMessage("BOOST FULL", 1.6f);
            return false;
        }
    } else if (player.s.health >=
               std::min(def.healCap, player.cfg.maxHealth) - 0.5f) {
        SetPickupMessage(kind == game::HealKind::Bandage
                             ? "BANDAGE CAPS AT 75 HP"
                             : "HEALTH FULL",
                         1.8f);
        return false;
    }
    ExitThrowableMode(false);
    weapons_[weaponIndex_].CancelReload();
    adsBlend_ = 0.0f;
    if (!useChannel_.Start(kind)) return false;
    SetPickupMessage(std::string("USING ") + def.name + "...", 1.6f);
    EmitSound(kind == game::HealKind::EnergyDrink
                  ? SoundEventType::DrinkUse
                  : SoundEventType::HealUse,
              Eye(), true, 0, 0.8f, 1.0f);
    Log(LogLevel::Info, "consumable: using %s (%.1f s)", def.name,
        double(def.useSec));
    return true;
}

bool MapSession::PressHealKey() {
    game::HealKind kind;
    if (!consumables_.PickHeal(player.s.health, player.cfg.maxHealth,
                               kind)) {
        bool any = consumables_.HealCount(game::HealKind::Bandage) +
                       consumables_.HealCount(game::HealKind::Medkit) >
                   0;
        SetPickupMessage(any ? "HEALTH TOO HIGH TO HEAL"
                             : "NO BANDAGE / MEDKIT - LOOT SOME (KEY 5)",
                         1.8f);
        return false;
    }
    return StartHealUse(kind);
}

bool MapSession::PressDrinkKey() {
    return StartHealUse(game::HealKind::EnergyDrink);
}

void MapSession::CompleteConsumableUse() {
    const game::HealKind kind = useChannel_.kind;
    const game::HealDef& def = game::HealDefFor(kind);
    if (!consumables_.SpendHeal(kind)) return; // spent elsewhere
    if (kind == game::HealKind::EnergyDrink) {
        boost_.Add(def.boostAmount);
        SetPickupMessage("ENERGY DRINK - BOOST " +
                         std::to_string(int(boost_.points)));
    } else {
        float before = player.s.health;
        player.s.health =
            std::min({player.cfg.maxHealth, def.healCap,
                      player.s.health + def.healAmount});
        player.s.sinceDamage = 99.0f;
        SetPickupMessage(std::string(def.name) + " +" +
                         std::to_string(
                             int(player.s.health - before)) +
                         " HP (" + std::to_string(int(player.s.health)) +
                         ")");
    }
    drawTimer_ = CurrentWeapon().def->drawTime * 0.7f;
    EmitSound(kind == game::HealKind::EnergyDrink
                  ? SoundEventType::DrinkUse
                  : SoundEventType::HealUse,
              Eye(), true, 0, 0.9f, 1.35f);
    Log(LogLevel::Info, "consumable: %s done, hp %.0f boost %.0f",
        def.name, double(player.s.health), double(boost_.points));
}

bool MapSession::ThrowSelected(float charge01, bool underhand) {
    if (!player.s.alive || player.s.downed) return false;
    const game::ThrowableKind kind = selectedThrowable_;
    if (!consumables_.SpendThrowable(kind)) {
        SetPickupMessage(std::string("NO ") +
                             game::ThrowableName(kind),
                         1.6f);
        ExitThrowableMode();
        return false;
    }
    Vec3 origin = Eye() + player.s.Forward() * 0.40f +
                  Vec3{0, 0, 0.08f};
    if (map.world.PointInBrush(origin)) origin = Eye(); // face to wall
    Vec3 velocity = game::ThrowVelocity(
        kind, player.s.Forward(), player.s.velocity, charge01,
        underhand);
    float cook = game::ThrowableDefFor(kind).cookable ? throwCook_
                                                      : 0.0f;
    throwables_.Throw(kind, origin, velocity, 0, cook);
    throwRelease_ = 0.28f;
    throwCharge_ = throwCook_ = 0.0f;
    EmitSound(SoundEventType::ThrowItem, origin, true, 0, 0.8f,
              underhand ? 0.8f : 1.0f + charge01 * 0.25f);
    Log(LogLevel::Info, "throwable: %s thrown (charge %.2f%s%s)",
        game::ThrowableName(kind), double(charge01),
        underhand ? ", underhand" : "",
        cook > 0.05f ? ", cooked" : "");
    if (consumables_.ThrowableCount(kind) <= 0) {
        if (consumables_.TotalThrowables() > 0) {
            selectedThrowable_ = consumables_.NextThrowable(kind);
            SetPickupMessage(
                std::string(game::ThrowableName(selectedThrowable_)) +
                    " X" +
                    std::to_string(consumables_.ThrowableCount(
                        selectedThrowable_)),
                1.8f);
        } else {
            ExitThrowableMode();
        }
    }
    return true;
}

std::vector<Vec3> MapSession::ThrowArcPoints() const {
    std::vector<Vec3> points;
    if (!throwableMode_ || !player.s.alive) return points;
    Vec3 pos = Eye() + player.s.Forward() * 0.45f + Vec3{0, 0, 0.08f};
    Vec3 vel = game::ThrowVelocity(selectedThrowable_,
                                   player.s.Forward(),
                                   player.s.velocity, throwCharge_);
    const float gravity =
        game::ThrowableDefFor(selectedThrowable_).gravity;
    const float step = 0.09f;
    for (int i = 0; i < 28; ++i) {
        Vec3 next = pos + vel * step;
        vel.z -= gravity * step;
        Vec3 seg = next - pos;
        float len = seg.Length();
        if (len > 1e-4f) {
            physics::Hit hit = map.world.Raycast(
                {pos, seg / len, len}, physics::Layer::World);
            if (hit.hit) {
                points.push_back(hit.point);
                break;
            }
        }
        pos = next;
        points.push_back(pos);
        if (pos.z < player.s.position.z - 6.0f) break;
    }
    return points;
}

game::UsePose MapSession::ConsumablePose() const {
    if (useChannel_.active) return useChannel_.Pose();
    if (throwableMode_)
        return game::ThrowPose(
            throwCharge_,
            throwRelease_ > 0.0f
                ? 1.0f - throwRelease_ / 0.28f
                : 0.0f);
    if (throwRelease_ > 0.0f)
        return game::ThrowPose(0.0f, 1.0f - throwRelease_ / 0.28f);
    return {};
}

void MapSession::TickConsumables(const MapInput& input, float dt,
                                 bool sprinting) {
    throwRelease_ = std::max(0.0f, throwRelease_ - dt);
    playerBlind_.Tick(dt);
    // Boost: HP regen + speed scale (read in Tick movement).
    if (player.s.alive && !player.s.downed) {
        float regen = boost_.Tick(dt, player.s.health,
                                  player.cfg.maxHealth);
        if (regen > 0.0f) player.s.health += regen;
    } else {
        boost_.Tick(dt, player.cfg.maxHealth, player.cfg.maxHealth);
    }

    const bool handsFree = player.s.alive && !player.s.downed &&
                           !inventoryOpen_ && !postMatch_.Active();
    // Weapon keys leave throwable mode / cancel a heal, then
    // TickWeapons performs the actual switch.
    if (input.weaponSlot >= 0 && handsFree) {
        CancelConsumableUse();
        CancelRepair();
        ExitThrowableMode(false);
    }
    TickRepair(input, dt);
    if (handsFree && input.consumableKey >= 0) {
        if (input.consumableKey == 0) PressThrowableKey();
        else if (input.consumableKey == 1) PressHealKey();
        else if (input.consumableKey == 2) PressDrinkKey();
        else if (input.consumableKey == 3) PressRepairKey();
    }

    // Heal channel: cancels keep the item.
    if (useChannel_.active) {
        const bool cancel = !handsFree || input.jump ||
                            (sprinting &&
                             std::fabs(input.moveForward) > 0.3f) ||
                            (input.fire && !prevThrowFire_) ||
                            input.reload;
        if (cancel) {
            CancelConsumableUse(input.jump     ? "jump"
                                : sprinting    ? "sprint"
                                : input.fire   ? "fire"
                                               : "");
        } else if (useChannel_.Tick(dt)) {
            CompleteConsumableUse();
        }
    }

    // Throwable mode: hold LMB charges (frag cooks), release throws,
    // RMB underhand-tosses. Overcooking pops it in your hand.
    if (throwableMode_ && handsFree) {
        const game::ThrowableDef& def =
            game::ThrowableDefFor(selectedThrowable_);
        const bool adsEdge = input.ads && !prevThrowAds_;
        if (adsEdge && !input.fire) {
            ThrowSelected(0.0f, true);
        } else if (input.fire) {
            throwCharge_ = Clamp(throwCharge_ + dt / 0.85f, 0.0f, 1.0f);
            if (def.cookable) {
                throwCook_ += dt;
                if (throwCook_ >= def.fuseSec - 0.05f) {
                    // Cooked too long: it goes off at the hand.
                    SetPickupMessage("COOKED TOO LONG!", 2.0f);
                    ThrowSelected(0.0f, true);
                }
            }
        } else if (prevThrowFire_ && throwCharge_ > 0.0f) {
            ThrowSelected(throwCharge_, false);
        }
    } else if (throwableMode_ && !handsFree) {
        ExitThrowableMode(false);
    }
    prevThrowFire_ = input.fire;
    prevThrowAds_ = input.ads;
}

void MapSession::TickThrowables(float dt) {
    if (throwables_.Empty() && playerBurnRemaining_ <= 0.0f) {
        // Still age bot burn timers below via the cheap path.
        bool anyBurn = false;
        for (const Bot& bot : bots_)
            if (bot.burnRemaining > 0.0f) anyBurn = true;
        if (!anyBurn) return;
    }
    auto events = throwables_.Update(dt, &map.world,
                                     environment_.State().wind);
    for (const auto& event : events) ResolveThrowableEvent(event);

    // Molotov burn: standing in fire (or just left it, still
    // alight) banks damage into 0.5 s chunks so hurt sounds, kill
    // credit and the recap stay readable instead of per-tick spam.
    auto burnTick = [&](Vec3 feet, float& accum, float& remaining,
                        uint32_t& owner, auto&& apply) {
        uint32_t fireOwner = 0xFFFFFFFFu;
        float dmg = throwables_.FireDamageAt(feet, dt, &fireOwner);
        if (dmg > 0.0f) {
            remaining = 2.0f; // alight: keeps burning after exit
            owner = fireOwner;
            accum += dmg;
        } else if (remaining > 0.0f) {
            remaining -= dt;
            accum += 6.0f * dt; // afterburn, half rate-ish
        }
        if (accum >= 6.0f || (remaining <= 0.0f && accum > 0.5f)) {
            float chunk = accum;
            accum = 0.0f;
            apply(chunk, owner);
        }
    };
    if (player.s.alive && !Driving() && !Dropping())
        burnTick(player.s.position, playerBurnAccum_,
                 playerBurnRemaining_, playerBurnOwnerId_,
                 [&](float chunk, uint32_t owner) {
                     DamagePlayer(chunk, owner, "molotov", "MOLOTOV",
                                  false, 0.5f);
                 });
    for (Bot& bot : bots_) {
        if (!bot.alive) continue;
        burnTick(bot.position, bot.burnAccum, bot.burnRemaining,
                 bot.burnOwnerId,
                 [&](float chunk, uint32_t owner) {
                     DamageBot(bot, chunk, owner, "MOLOTOV", false);
                 });
    }
}

void MapSession::ResolveThrowableEvent(
    const game::ThrowableEvent& event) {
    using Kind = game::ThrowableEventKind;
    const float distToPlayer =
        (event.position - player.s.position).Length();
    switch (event.kind) {
        case Kind::Bounced:
            if (distToPlayer < 30.0f)
                EmitSound(SoundEventType::Bounce, event.position,
                          false, 0,
                          Clamp(event.strength / 14.0f, 0.15f, 0.9f),
                          event.throwable ==
                                  game::ThrowableKind::Molotov
                              ? 0.7f
                              : 1.1f);
            break;
        case Kind::Detonated:
            if (event.throwable == game::ThrowableKind::Flash) {
                EmitSound(SoundEventType::FlashPop, event.position,
                          false, 0, 1.0f, 1.0f);
                ApplyFlash(event.position, event.ownerId);
            } else {
                EmitSound(SoundEventType::Explosion, event.position,
                          false, 0, 1.0f, 1.0f);
                ApplyExplosion(event.position, event.throwable,
                               event.ownerId);
            }
            break;
        case Kind::SmokeStarted:
            EmitSound(SoundEventType::SmokePop, event.position, false,
                      0, 0.9f, 1.0f);
            Log(LogLevel::Info, "throwable: smoke up at %.0f %.0f",
                double(event.position.x), double(event.position.y));
            break;
        case Kind::FireStarted:
            EmitSound(SoundEventType::FireIgnite, event.position,
                      false, 0, 1.0f, 1.0f);
            Log(LogLevel::Info, "throwable: molotov fire at %.0f %.0f",
                double(event.position.x), double(event.position.y));
            break;
        case Kind::SmokeEnded:
        case Kind::FireEnded:
            break;
    }
}

void MapSession::ApplyExplosion(Vec3 at, game::ThrowableKind kind,
                                uint32_t ownerId) {
    const game::ThrowableDef& def = game::ThrowableDefFor(kind);
    const char* weaponName = def.name;
    auto cover01 = [&](Vec3 chest) {
        Vec3 to = chest - at;
        float dist = to.Length();
        if (dist < 0.6f) return 1.0f;
        // Behind a wall = shrapnel only; the ray starts a hair off
        // the blast so the floor it rests on does not self-block.
        Vec3 from = at + to.Normalized() * 0.25f;
        bool clear = map.world.LineOfSight(from, chest);
        return clear ? 1.0f : 0.12f;
    };
    auto knock = [&](Vec3 chest, float scale) {
        Vec3 dir = chest - at;
        dir.z = std::max(dir.z, 0.0f);
        float dist = std::max(0.5f, (chest - at).Length());
        float fall = Clamp(1.0f - dist / def.blastRadius, 0.0f, 1.0f);
        return dir.Normalized() * (scale * fall) +
               Vec3{0, 0, 2.6f * fall};
    };
    bool localHit = false;
    // Local player (self-damage counts: cooked frags are dangerous).
    if (player.s.alive && !Dropping()) {
        Vec3 chest = player.s.position + Vec3{0, 0, 1.1f};
        float dmg = game::ExplosionDamageAt(
            kind, (chest - at).Length(), cover01(chest));
        if (dmg > 0.5f) {
            player.s.velocity =
                player.s.velocity + knock(chest, 5.5f);
            player.s.grounded = false;
            DamagePlayer(dmg, ownerId, "explosion", weaponName, false);
        }
    }
    for (Bot& bot : bots_) {
        if (!bot.alive) continue;
        Vec3 chest = bot.Chest();
        float dmg = game::ExplosionDamageAt(
            kind, (chest - at).Length(), cover01(chest));
        if (dmg <= 0.5f) continue;
        bot.knockback = bot.knockback + knock(chest, 6.5f);
        if (ownerId == 0) {
            localHit = true;
            damageNumbers_.Add(
                chest, dmg, false,
                dmg >= bot.health + bot.armor,
                bot.entity);
        }
        DamageBot(bot, dmg, ownerId, weaponName, false);
    }
    // Remote players: host forwards damage like a bullet hit.
    if (ownerId == 0 && onRemoteHit) {
        for (const RemotePlayer& remote : remotes_) {
            if (!remote.alive) continue;
            Vec3 chest = remote.position + Vec3{0, 0, 1.1f};
            float dmg = game::ExplosionDamageAt(
                kind, (chest - at).Length(), cover01(chest));
            if (dmg > 0.5f) {
                onRemoteHit(remote.id, dmg);
                localHit = true;
            }
        }
    }
    // Vehicles in the blast take it too.
    for (game::Vehicle& vehicle : vehicles_) {
        float dist = (vehicle.position - at).Length();
        float dmg = game::ExplosionDamageAt(kind, dist, 1.0f);
        if (dmg > 1.0f) vehicle.ApplyDamage(dmg * 0.8f);
    }
    for (game::Boat& boat : boats_) {
        float dmg = game::ExplosionDamageAt(
            kind, (boat.position - at).Length(), 1.0f);
        if (dmg > 1.0f) boat.ApplyDamage(dmg * 0.8f);
    }
    for (game::Aircraft& craft : aircraft_) {
        float dmg = game::ExplosionDamageAt(
            kind, (craft.position - at).Length(), 1.0f);
        if (dmg > 1.0f) craft.ApplyDamage(dmg * 0.8f);
    }
    if (localHit) {
        hitmarker_ = 0.14f;
        EmitSound(SoundEventType::Hitmarker, at, true,
                  CurrentWeaponId(), 0.9f, 0.85f);
    }
    Log(LogLevel::Info, "throwable: %s detonated at %.0f %.0f %.0f",
        def.name, double(at.x), double(at.y), double(at.z));
}

void MapSession::ApplyFlash(Vec3 at, uint32_t ownerId) {
    (void)ownerId;
    auto los = [&](Vec3 eye) {
        Vec3 to = eye - at;
        if (to.Length() < 0.6f) return true;
        return map.world.LineOfSight(at + to.Normalized() * 0.25f, eye);
    };
    if (player.s.alive && !Dropping()) {
        float blind = game::FlashBlindSec(game::ThrowableKind::Flash,
                                          at, Eye(),
                                          player.s.Forward(),
                                          los(Eye()));
        if (blind > 0.05f) {
            playerBlind_.Apply(blind);
            SetPickupMessage("FLASHED!", 1.6f);
        }
    }
    for (Bot& bot : bots_) {
        if (!bot.alive || bot.downed) continue;
        float yaw = DegToRad(bot.yawDeg);
        Vec3 forward{std::cos(yaw), std::sin(yaw), 0};
        float blind = game::FlashBlindSec(game::ThrowableKind::Flash,
                                          at, bot.Eye(), forward,
                                          los(bot.Eye()));
        if (blind > 0.05f) {
            bot.blind.Apply(blind);
            bot.burstTimer = 0.0f;
            bot.reactionTimer =
                std::max(bot.reactionTimer, blind * 0.7f);
        }
    }
    Log(LogLevel::Info, "throwable: flash popped at %.0f %.0f",
        double(at.x), double(at.y));
}


// ---- battle royale ----------------------------------------------------------

namespace {

const char* const kBotNames[] = {
    "VIPER", "GHOST", "HAVOC", "RAVEN", "JACKAL", "ONYX", "FALCON",
    "SABLE", "COBRA", "WRAITH", "NOMAD", "TITAN", "ECHO", "RONIN",
    "VANDAL", "PIKE", "HAVEN", "ORION", "LOTUS", "BRICK"};

float AngleDiffDeg(float a, float b) {
    float d = a - b;
    while (d > 180.0f) d -= 360.0f;
    while (d < -180.0f) d += 360.0f;
    return d;
}
float YawOf(Vec3 dir) { return RadToDeg(std::atan2(dir.y, dir.x)); }

// Loot table (gamemode ItemDefs): ammo for each catalog gun plus
// consumables/gear tags. The session maps ItemKind + name to a
// concrete throwable/heal/gear piece when it places a crate.
struct LootDefs {
    game::ItemDef ammoMedium, ammoLight, ammoSniper, ammoShells, heal,
        armor, throwable, boost;
    game::LootTable table;
    LootDefs() {
        ammoMedium = {"AMMO 5.56", game::ItemKind::Ammo,
                      game::LootTier::Common, nullptr, nullptr,
                      game::AmmoType::Medium, 60, 3.0f};
        ammoLight = {"AMMO 9MM", game::ItemKind::Ammo,
                     game::LootTier::Common, nullptr, nullptr,
                     game::AmmoType::Light, 64, 2.5f};
        ammoSniper = {"AMMO .300", game::ItemKind::Ammo,
                      game::LootTier::Rare, nullptr, nullptr,
                      game::AmmoType::Sniper, 15, 1.2f};
        ammoShells = {"AMMO 12GA", game::ItemKind::Ammo,
                      game::LootTier::Common, nullptr, nullptr,
                      game::AmmoType::Shells, 24, 2.0f};
        heal = {"MEDKIT", game::ItemKind::Heal, game::LootTier::Rare,
                nullptr, nullptr, game::AmmoType::None, 1, 1.4f};
        armor = {"VEST", game::ItemKind::Armor,
                 game::LootTier::Rare, nullptr, nullptr,
                 game::AmmoType::None, 1, 1.2f};
        throwable = {"THROWABLE", game::ItemKind::Throwable,
                     game::LootTier::Common, nullptr, nullptr,
                     game::AmmoType::None, 1, 1.8f};
        boost = {"ENERGY DRINK", game::ItemKind::Boost,
                 game::LootTier::Common, nullptr, nullptr,
                 game::AmmoType::None, 1, 1.2f};
        table.items = {&ammoMedium, &ammoLight, &ammoSniper,
                       &ammoShells, &heal, &armor, &throwable, &boost};
    }
};
const LootDefs& GetLootDefs() {
    static const LootDefs defs;
    return defs;
}

} // namespace

Vec3 MapSession::RandomGroundPoint(float minPlayerDist) {
    const Bounds& b = map.data->bounds;
    const float inset = 1.0f;
    Vec3 best = b.Center();
    float bestScore = -1.0f;
    for (int attempt = 0; attempt < 32; ++attempt) {
        Vec3 p{RandRange(b.mins.x + inset, b.maxs.x - inset),
               RandRange(b.mins.y + inset, b.maxs.y - inset),
               player.s.position.z + 2.2f};
        float ground;
        if (match.hasZoneSeed) {
            // Terrain: sample the heightfield from above; reject
            // water (below the zone centre's waterline reference).
            p.z = b.maxs.z + 10.0f;
            ground = map.world.GroundHeight(p, 0.0f,
                                            b.maxs.z - b.mins.z + 20.0f);
            if (ground < -1e5f || ground < 0.4f) continue; // underwater
        } else {
            // Ground nearPtr the player's level, not a roof/ceiling
            // top, and not inside a wall brush.
            ground = map.world.GroundHeight(p, 0.0f, 8.0f);
            if (ground < -1e5f) continue;
            if (ground > player.s.position.z + 1.6f ||
                ground < player.s.position.z - 3.0f)
                continue;
        }
        p.z = ground + 0.05f;
        if (map.world.PointInBrush(p + Vec3{0, 0, 0.6f}) ||
            map.world.PointInBrush(p + Vec3{0, 0, 1.5f}))
            continue;
        float dPlayer = (p - player.s.position).Length();
        float score = std::min(dPlayer, minPlayerDist * 2.0f);
        if (score > bestScore) { bestScore = score; best = p; }
        if (dPlayer >= minPlayerDist) return p;
    }
    return best;
}

void MapSession::DropLoot(Vec3 at, LootKind kind, int amount) {
    // Legacy kinds land as real consumables/gear: Health = a medkit
    // in the bag (not instant HP), Armor = a vest whose level
    // follows the old plate amount (100 = Lv3, 50 = Lv2).
    if (kind == LootKind::Health) {
        DropGroundHeal(at, game::HealKind::Medkit, 1);
        return;
    }
    if (kind == LootKind::Armor) {
        int level = amount >= 100 ? 3 : amount >= 50 ? 2 : 1;
        DropGroundGear(at, game::MakeGear(game::GearSlot::Vest, level));
        return;
    }
    LootPickup loot;
    loot.id = nextLootId_++;
    loot.kind = kind;
    loot.amount = amount;
    loot.position = at;
    loot.bobPhase = RandRange(0.0f, 6.28f);
    loot.label = "AMMO";
    loot_.push_back(std::move(loot));
    // Mirror into the gamemode loot list (server bookkeeping).
    game::LootSpawn spawn;
    spawn.position = at;
    spawn.amount = amount;
    spawn.id = loot_.back().id;
    br_.loot.push_back(spawn);
}

void MapSession::DropGroundWeapon(Vec3 at, int catalogId, int mag,
                                  int reserve, const int* attachments) {
    catalogId = ClampCatalogId(catalogId);
    LootPickup loot;
    loot.id = nextLootId_++;
    loot.kind = LootKind::Weapon;
    loot.weaponId = catalogId;
    loot.ammo = MapCatalogWeaponDef(catalogId).ammo;
    loot.mag = std::max(0, mag);
    loot.reserve = std::max(0, reserve);
    loot.amount = loot.reserve;
    if (attachments)
        for (size_t i = 0; i < size_t(game::AttachSlot::Count); ++i)
            loot.attachments[i] = attachments[i];
    loot.position = at;
    loot.yawDeg = RandRange(-180.0f, 180.0f);
    loot.bobPhase = RandRange(0.0f, 6.28f);
    loot.label = MapCatalogWeaponDef(catalogId).name + " " +
                 std::to_string(loot.mag) + "+" +
                 std::to_string(loot.reserve);
    loot_.push_back(std::move(loot));
    game::LootSpawn spawn;
    spawn.position = at;
    spawn.amount = loot_.back().reserve;
    spawn.id = loot_.back().id;
    br_.loot.push_back(spawn);
}

void MapSession::DropGroundAttachment(Vec3 at, int attachmentId) {
    const game::AttachmentDef* def =
        game::AttachmentCatalogPtr(attachmentId);
    if (!def) return;
    LootPickup loot;
    loot.id = nextLootId_++;
    loot.kind = LootKind::Attachment;
    loot.attachmentId = attachmentId;
    loot.amount = 1;
    loot.position = at;
    loot.bobPhase = RandRange(0.0f, 6.28f);
    loot.label = def->name;
    loot_.push_back(std::move(loot));
    game::LootSpawn spawn;
    spawn.position = at;
    spawn.amount = 1;
    spawn.id = loot_.back().id;
    br_.loot.push_back(spawn);
}

void MapSession::DropGroundThrowable(Vec3 at, game::ThrowableKind kind,
                                     int count) {
    LootPickup loot;
    loot.id = nextLootId_++;
    loot.kind = LootKind::Throwable;
    loot.throwableKind = int(kind);
    loot.amount = std::max(1, count);
    loot.position = at;
    loot.bobPhase = RandRange(0.0f, 6.28f);
    loot.label = std::string(game::ThrowableName(kind)) + " X" +
                 std::to_string(loot.amount);
    loot_.push_back(std::move(loot));
    game::LootSpawn spawn;
    spawn.position = at;
    spawn.amount = loot_.back().amount;
    spawn.id = loot_.back().id;
    br_.loot.push_back(spawn);
}

void MapSession::DropGroundHeal(Vec3 at, game::HealKind kind, int count) {
    LootPickup loot;
    loot.id = nextLootId_++;
    loot.kind = LootKind::HealItem;
    loot.healKind = int(kind);
    loot.amount = std::max(1, count);
    loot.position = at;
    loot.bobPhase = RandRange(0.0f, 6.28f);
    loot.label = std::string(game::HealName(kind)) + " X" +
                 std::to_string(loot.amount);
    loot_.push_back(std::move(loot));
    game::LootSpawn spawn;
    spawn.position = at;
    spawn.amount = loot_.back().amount;
    spawn.id = loot_.back().id;
    br_.loot.push_back(spawn);
}

void MapSession::DropGroundGear(Vec3 at, const game::GearPiece& piece) {
    if (!piece.Worn()) return;
    LootPickup loot;
    loot.id = nextLootId_++;
    loot.kind = LootKind::Gear;
    loot.gearSlot = int(piece.slot);
    loot.gearLevel = piece.level;
    loot.gearDurability = piece.durability;
    loot.amount = 1;
    loot.position = at;
    loot.bobPhase = RandRange(0.0f, 6.28f);
    loot.label = piece.Label();
    loot_.push_back(std::move(loot));
    game::LootSpawn spawn;
    spawn.position = at;
    spawn.amount = 1;
    spawn.id = loot_.back().id;
    br_.loot.push_back(spawn);
}

void MapSession::DropGroundRepairKit(Vec3 at, int count) {
    LootPickup loot;
    loot.id = nextLootId_++;
    loot.kind = LootKind::RepairKit;
    loot.amount = std::max(1, count);
    loot.position = at;
    loot.bobPhase = RandRange(0.0f, 6.28f);
    loot.label = "REPAIR KIT X" + std::to_string(loot.amount);
    loot_.push_back(std::move(loot));
    game::LootSpawn spawn;
    spawn.position = at;
    spawn.amount = loot_.back().amount;
    spawn.id = loot_.back().id;
    br_.loot.push_back(spawn);
}

bool MapSession::EquipGear(const game::GearPiece& piece, bool force) {
    game::GearPiece takenOff;
    if (!playerGear_.Equip(piece, takenOff, force)) return false;
    SetPickupMessage("EQUIPPED " + piece.Label());
    EmitSound(SoundEventType::Pickup, player.s.position, true, 0, 0.9f,
              0.8f);
    Log(LogLevel::Info, "gear: equipped %s", piece.Label().c_str());
    return true;
}

bool MapSession::GiveAttachment(int attachmentId) {
    if (!game::AttachmentCatalogPtr(attachmentId)) return false;
    if ((int)backpack_.size() >= 12) return false;
    backpack_.push_back(attachmentId);
    return true;
}

bool MapSession::AttachFromBackpack(int backpackIndex, int weaponSlot) {
    if (backpackIndex < 0 || backpackIndex >= (int)backpack_.size() ||
        weaponSlot < 0 || weaponSlot >= kWeaponSlots)
        return false;
    const int id = backpack_[(size_t)backpackIndex];
    const game::AttachmentDef* def = game::AttachmentCatalogPtr(id);
    game::Weapon& weapon = weapons_[weaponSlot];
    if (!def || !game::AttachmentFits(weapon.def->cls, def->id)) {
        SetPickupMessage(def ? def->name + " DOES NOT FIT " +
                                   weapon.def->name
                             : "BAD ATTACHMENT",
                         1.8f);
        return false;
    }
    weapon.CancelReload();
    const game::AttachmentDef* prev = weapon.Attach(def);
    if (prev) backpack_[(size_t)backpackIndex] = int(prev->id);
    else backpack_.erase(backpack_.begin() + backpackIndex);
    SetPickupMessage("ATTACHED " + def->name + " - " + weapon.def->name);
    EmitSound(SoundEventType::WeaponSwitch, Eye(), true,
              weaponIds_[weaponSlot], 0.7f, 1.3f);
    Log(LogLevel::Info, "inventory: %s on %s%s", def->name.c_str(),
        weapon.def->name.c_str(), prev ? " (swapped)" : "");
    return true;
}

bool MapSession::DetachToBackpack(int weaponSlot, game::AttachSlot slot) {
    if (weaponSlot < 0 || weaponSlot >= kWeaponSlots) return false;
    game::Weapon& weapon = weapons_[weaponSlot];
    const game::AttachmentDef* def = weapon.Attachment(slot);
    if (!def) return false;
    if ((int)backpack_.size() >= 12) {
        SetPickupMessage("BACKPACK FULL", 1.8f);
        return false;
    }
    weapon.CancelReload();
    weapon.Detach(slot); // ext-mag excess rounds -> reserve
    backpack_.push_back(int(def->id));
    SetPickupMessage("DETACHED " + def->name + " - " + weapon.def->name);
    EmitSound(SoundEventType::WeaponSwitch, Eye(), true,
              weaponIds_[weaponSlot], 0.7f, 0.8f);
    return true;
}

bool MapSession::DropBackpackAttachment(int backpackIndex) {
    if (backpackIndex < 0 || backpackIndex >= (int)backpack_.size())
        return false;
    const int id = backpack_[(size_t)backpackIndex];
    backpack_.erase(backpack_.begin() + backpackIndex);
    Vec3 at = player.s.position + player.s.ForwardFlat() * 0.8f;
    DropGroundAttachment(at, id);
    SetPickupMessage("DROPPED " +
                     game::AttachmentCatalogDef(
                         game::AttachmentId(id))
                         .name);
    return true;
}

std::vector<InventoryEntry> MapSession::InventoryEntries() const {
    std::vector<InventoryEntry> out;
    for (size_t i = 0; i < backpack_.size(); ++i) {
        const game::AttachmentDef* def =
            game::AttachmentCatalogPtr(backpack_[i]);
        if (!def) continue;
        InventoryEntry e;
        e.attachmentId = backpack_[i];
        e.backpackIndex = (int)i;
        e.label = def->name + " - " + def->description;
        out.push_back(std::move(e));
    }
    const game::Weapon& weapon = CurrentWeapon();
    for (size_t i = 0; i < size_t(game::AttachSlot::Count); ++i) {
        const game::AttachmentDef* def =
            weapon.Attachment(game::AttachSlot(i));
        if (!def) continue;
        InventoryEntry e;
        e.attachmentId = int(def->id);
        e.attachSlot = (int)i;
        e.label = std::string("[ON ") + weapon.def->name + "] " +
                  def->name + " - ENTER DETACH";
        out.push_back(std::move(e));
    }
    return out;
}

void MapSession::TickInventory(const MapInput& input) {
    if (input.weaponSlot >= 0 && input.weaponSlot < kWeaponSlots &&
        input.weaponSlot != weaponIndex_) {
        weapons_[weaponIndex_].CancelReload();
        weaponIndex_ = input.weaponSlot; // target gun for attach
        adsBlend_ = 0.0f;
        EmitSound(SoundEventType::WeaponSwitch, Eye(), true,
                  CurrentWeaponId(), 0.6f);
    }
    std::vector<InventoryEntry> entries = InventoryEntries();
    const int count = (int)entries.size();
    if (count > 0) {
        if (input.inventoryDown && !prevInventoryDown_)
            inventoryCursor_ = (inventoryCursor_ + 1) % count;
        if (input.inventoryUp && !prevInventoryUp_)
            inventoryCursor_ = (inventoryCursor_ + count - 1) % count;
        inventoryCursor_ = std::clamp(inventoryCursor_, 0, count - 1);
        const InventoryEntry& sel = entries[(size_t)inventoryCursor_];
        if (input.inventoryConfirm && !prevInventoryConfirm_) {
            if (sel.backpackIndex >= 0)
                AttachFromBackpack(sel.backpackIndex, weaponIndex_);
            else if (sel.attachSlot >= 0)
                DetachToBackpack(weaponIndex_,
                                 game::AttachSlot(sel.attachSlot));
        } else if (input.inventoryDrop && !prevInventoryDrop_ &&
                   sel.backpackIndex >= 0) {
            DropBackpackAttachment(sel.backpackIndex);
        }
        const int after = (int)InventoryEntries().size();
        inventoryCursor_ =
            after > 0 ? std::clamp(inventoryCursor_, 0, after - 1) : 0;
    } else {
        inventoryCursor_ = 0;
    }
    prevInventoryUp_ = input.inventoryUp;
    prevInventoryDown_ = input.inventoryDown;
    prevInventoryConfirm_ = input.inventoryConfirm;
    prevInventoryDrop_ = input.inventoryDrop;
}

bool MapSession::PickupLoot(LootPickup& loot) {
    // Swap drops (weapon/gear) append to loot_ and can reallocate
    // it, dangling `loot`; remember identity by index/id/position.
    const size_t lootIndex = size_t(&loot - loot_.data());
    const uint32_t lootId = loot.id;
    const Vec3 lootPos = loot.position;
    bool took = false;
    std::string message;
    if (loot.campaignItem) {
        took = true;
        message = "RECOVERED: " + loot.label;
        if (campaignActive_) {
            if (coopActive_)
                coopRun_.NotifyCollect(coopLocalId_, 1,
                                       !loot.campaignOptional,
                                       loot.campaignOptional);
            else
                campaignRun_.NotifyCollect(1, !loot.campaignOptional,
                                           loot.campaignOptional);
        }
    } else if (loot.kind == LootKind::Throwable) {
        auto kind = game::ThrowableKind(
            std::clamp(loot.throwableKind, 0,
                       int(game::ThrowableKind::Count) - 1));
        int taken = consumables_.AddThrowable(kind, loot.amount);
        if (taken > 0) {
            took = true;
            message = "PICKED UP " +
                      std::string(game::ThrowableName(kind)) + " X" +
                      std::to_string(taken) + " - KEY 4";
            if (taken < loot.amount) {
                // Stack cap: the rest stays on the ground.
                loot.amount -= taken;
                loot.label = std::string(game::ThrowableName(kind)) +
                             " X" + std::to_string(loot.amount);
                SetPickupMessage(message + " (BAG FULL)");
                EmitSound(SoundEventType::Pickup, loot.position, true);
                StatsFor(0).lootPickedUp++;
                return true; // partial take, loot remains
            }
        } else message = std::string(game::ThrowableName(kind)) + " FULL";
    } else if (loot.kind == LootKind::HealItem ||
               loot.kind == LootKind::Health) {
        auto kind = loot.kind == LootKind::Health
                        ? game::HealKind::Medkit
                        : game::HealKind(std::clamp(
                              loot.healKind, 0,
                              int(game::HealKind::Count) - 1));
        int want = loot.kind == LootKind::Health ? 1 : loot.amount;
        int taken = consumables_.AddHeal(kind, want);
        if (taken > 0) {
            took = true;
            message = "PICKED UP " + std::string(game::HealName(kind)) +
                      " X" + std::to_string(taken) +
                      (kind == game::HealKind::EnergyDrink
                           ? " - KEY 6"
                           : " - KEY 5");
            if (taken < want) {
                loot.amount -= taken;
                loot.label = std::string(game::HealName(kind)) + " X" +
                             std::to_string(loot.amount);
                SetPickupMessage(message + " (BAG FULL)");
                EmitSound(SoundEventType::Pickup, loot.position, true);
                StatsFor(0).lootPickedUp++;
                return true;
            }
        } else message = std::string(game::HealName(kind)) + " FULL";
    } else if (loot.kind == LootKind::RepairKit) {
        int taken = consumables_.AddRepairKit(loot.amount);
        if (taken > 0) {
            took = true;
            message = "PICKED UP REPAIR KIT X" +
                      std::to_string(taken) +
                      " - KEY 7 AT A DAMAGED VEHICLE";
            if (taken < loot.amount) {
                loot.amount -= taken;
                loot.label = "REPAIR KIT X" +
                             std::to_string(loot.amount);
                SetPickupMessage(message + " (BAG FULL)");
                EmitSound(SoundEventType::Pickup, loot.position, true);
                StatsFor(0).lootPickedUp++;
                return true;
            }
        } else message = "REPAIR KITS FULL";
    } else if (loot.kind == LootKind::Gear ||
               loot.kind == LootKind::Armor) {
        game::GearPiece piece =
            loot.kind == LootKind::Armor
                ? game::MakeGear(game::GearSlot::Vest,
                                 loot.amount >= 100 ? 3
                                 : loot.amount >= 50 ? 2 : 1)
                : game::MakeGear(
                      game::GearSlot(std::clamp(loot.gearSlot, 0, 1)),
                      loot.gearLevel, loot.gearDurability);
        game::GearPiece takenOff;
        if (playerGear_.Equip(piece, takenOff)) {
            took = true;
            message = "EQUIPPED " + piece.Label();
            loot.taken = true; // before the swap drop appends loot
            if (takenOff.Worn() && takenOff.durability > 0.0f)
                DropGroundGear(loot.position, takenOff);
        } else {
            message = playerGear_.Piece(piece.slot).Label() +
                      " EQUIPPED - BETTER";
        }
    } else if (loot.kind == LootKind::Attachment) {
        const game::AttachmentDef* def =
            game::AttachmentCatalogPtr(loot.attachmentId);
        if (def && GiveAttachment(loot.attachmentId)) {
            took = true;
            message = "PICKED UP " + def->name + " - TAB TO ATTACH";
        } else if (def && game::AttachmentFits(CurrentWeapon().def->cls,
                                               def->id) &&
                   !CurrentWeapon().Attachment(def->slot)) {
            // Backpack full but the held gun has the slot free.
            weapons_[weaponIndex_].Attach(def);
            took = true;
            message = "ATTACHED " + def->name + " - " +
                      CurrentWeapon().def->name;
        } else message = "BACKPACK FULL";
    } else if (loot.kind == LootKind::Weapon) {
        // Swap held gun with the ground gun; the old gun drops
        // where the new one was, attachments/mag/reserve intact.
        game::Weapon& held = weapons_[weaponIndex_];
        const int oldId = weaponIds_[weaponIndex_];
        int oldAttach[size_t(game::AttachSlot::Count)];
        for (size_t i = 0; i < size_t(game::AttachSlot::Count); ++i) {
            const game::AttachmentDef* a =
                held.Attachment(game::AttachSlot(i));
            oldAttach[i] = a ? int(a->id) : -1;
        }
        const int oldMag = held.mag, oldReserve = held.reserve;
        const Vec3 at = loot.position;
        held.Init(&MapCatalogWeaponDef(loot.weaponId), loot.reserve);
        held.mag = std::min(loot.mag, held.MagCapacity());
        if (loot.mag > held.mag) held.reserve += loot.mag - held.mag;
        for (size_t i = 0; i < size_t(game::AttachSlot::Count); ++i)
            if (const game::AttachmentDef* a =
                    game::AttachmentCatalogPtr(loot.attachments[i]))
                held.Attach(a);
        // Banked ammo for this type joins the new gun's reserve.
        held.reserve += ammoPool_[size_t(held.def->ammo)];
        ammoPool_[size_t(held.def->ammo)] = 0;
        weaponIds_[weaponIndex_] = loot.weaponId;
        loot.taken = true;
        DropGroundWeapon(at, oldId, oldMag, oldReserve, oldAttach);
        drawTimer_ = held.def->drawTime;
        adsBlend_ = 0.0f;
        took = true;
        message = "SWAPPED TO " + held.def->name + " " +
                  std::to_string(held.mag) + "+" +
                  std::to_string(held.reserve);
        EmitSound(SoundEventType::WeaponSwitch, Eye(), true,
                  weaponIds_[weaponIndex_], 0.9f);
    } else { // Ammo: first carried gun of that type, else the pool.
        bool carried = false;
        for (int i = 0; i < kWeaponSlots; ++i) {
            if (weapons_[i].def->ammo != loot.ammo) continue;
            weapons_[i].reserve += loot.amount;
            carried = true;
            break;
        }
        if (!carried) ammoPool_[size_t(loot.ammo)] += loot.amount;
        took = true;
        message = "PICKED UP " + loot.label + " X" +
                  std::to_string(loot.amount);
    }
    if (took) {
        StatsFor(0).lootPickedUp++; // mission stat (lobby progression)
        if (lootIndex < loot_.size()) loot_[lootIndex].taken = true;
        for (auto& spawn : br_.loot)
            if (spawn.id == lootId) spawn.taken = true;
        SetPickupMessage(message);
        EmitSound(SoundEventType::Pickup, lootPos, true);
        Log(LogLevel::Info, "loot: %s", message.c_str());
    } else {
        SetPickupMessage(message, 1.5f);
    }
    return took;
}

bool MapSession::PickupNearbyLoot() {
    if (!player.s.alive || Driving() || Boating() || Flying() ||
        Dropping() || inventoryOpen_)
        return false;
    const LootPickup* nearPtr = NearbyLoot();
    if (!nearPtr) return false;
    return PickupLoot(loot_[(size_t)(nearPtr - loot_.data())]);
}

void MapSession::StartMatch() {
    // Any previous mission ends here; StartCampaign re-arms it.
    campaignActive_ = false;
    campaignOutcomeReady_ = false;
    campaignEscort_ = CampaignEscortEntity{};
    campaignDefendActive_ = false;
    campaignBanner_.clear();
    campaignBannerTimer_ = 0.0f;
    campaignSpawnProtectionTimer_ = 0.0f;
    coopActive_ = false;
    coopMirrorActive_ = false;
    hordeActive_ = false;
    hordeMirrorActive_ = false;
    hordeAppliedStacks_.clear();
    hordeMirrorDamageMul_ = 1.0f;
    hordeMirrorSpeedMul_ = 1.0f;
    hordeMirrorReviveTokens_ = 0;
    remoteBots_.clear();
    hordeBanner_.clear();
    hordeBannerTimer_ = 0.0f;
    bots_.clear();
    loot_.clear();
    vehicles_.clear();
    drivingIndex_ = -1;
    boats_.clear();
    boatingIndex_ = -1;
    aircraft_.clear();
    flyingIndex_ = -1;
    repairChannel_.Cancel();
    swim_.Reset();
    drop_.Cancel();
    br_ = game::BattleRoyale{};
    mode_ = game::ModeMatch{};
    modeSpawns_[0].clear();
    modeSpawns_[1].clear();
    matchStarted_ = false;
    matchOver_ = false;
    kills_ = 0;
    placement_ = 0;
    ++matchCounter_;
    replay_.Clear();
    postMatch_.Reset();
    spectate_.Stop();
    theater_.Clear();
    theaterActive_ = false;
    pendingKillerId_ = 0xFFFFFFFFu;
    pendingDeathCause_.clear();
    pendingDeathTime_ = -1.0f;
    replaySaved_ = false;
    savedReplayPath_.clear();
    zoneRecordTimer_ = 0.0f;
    prevSpectateNext_ = prevSpectatePrev_ = false;
    prevSpectateFreeCam_ = prevSpectateView_ = false;
    airdrops_.Clear();
    matchStats_.clear();
    damageTakenLog_.clear();
    damageLog_.clear();
    lastHitByVictim_.clear();
    localSurvivalSec_ = 0.0f;
    prevPostSkip_ = prevPostConfirm_ = false;
    throwables_.Clear();
    matchTime_ = 0.0f;
    pickupMessage_.clear();
    killFeed_.clear();
    pickupTimer_ = killFeedTimer_ = 0.0f;
    nextLootId_ = 1;
    rngState_ = match.seed ? match.seed : 0x9E3779B9u;
    if (!loaded()) return;
    matchStarted_ = true;

    const Bounds& b = map.data->bounds;
    Vec3 center = match.hasZoneSeed ? match.zoneCenter : b.Center();
    float mapRadius = match.hasZoneSeed && match.zoneRadius > 10.0f
        ? match.zoneRadius
        : std::max(10.0f,
              Vec3{b.maxs.x - b.mins.x, b.maxs.y - b.mins.y, 0}.Length() *
                  0.5f);

    // Gamemode records: player + bot squadmates are squad 0
    // (party of 4); enemy bots group into squads of 4 (1, 2, ...).
    // Bot ids stay index+1 in bots_ (enemies first, squad last).
    const bool arcadeMatch = game::IsArcadeMode(match.mode);
    const bool trainingMatch =
        match.training.enabled && !arcadeMatch;
    // Arcade rosters come from modeConfig: team modes spawn
    // teamSize enemies + teamSize-1 teammates (the last bots, in
    // the squadBotCount slots but not formation squadmates);
    // Gun Game / Infection spawn roster-1 free-for-all bots.
    game::ModeConfig modeCfg = match.modeConfig;
    modeCfg.ClampAll();
    int botCount =
        trainingMatch ? 0 : std::clamp(match.botCount, 0, 99);
    int squadBotCount =
        trainingMatch
            ? 0
            : std::clamp(match.squadBotCount, 0,
                         game::kSquadSize - 1);
    if (arcadeMatch) {
        if (game::IsTeamMode(match.mode)) {
            botCount = modeCfg.teamSize;
            squadBotCount = modeCfg.teamSize - 1;
        } else {
            botCount = modeCfg.RosterSize(match.mode) - 1;
            squadBotCount = 0;
        }
    }
    const int nameCount =
        int(sizeof(kBotNames) / sizeof(kBotNames[0]));
    br_.AddPlayer(0, match.playerName, 0);
    for (int i = 0; i < botCount; ++i) {
        // Arcade squad ids mirror mode teams so targeting /
        // revive checks keep working: team modes enemy = 1,
        // Gun Game unique, Infection all survivors (0) at start.
        int squad = 1 + i / game::kSquadSize;
        if (arcadeMatch)
            squad = game::IsTeamMode(match.mode) ? 1
                    : match.mode == game::ModeKind::GunGame
                        ? i + 1
                        : 0;
        br_.AddPlayer((uint32_t)(i + 1),
                      kBotNames[i % nameCount], squad);
    }
    for (int i = 0; i < squadBotCount; ++i)
        br_.AddPlayer((uint32_t)(botCount + i + 1),
                      kBotNames[(botCount + i) % nameCount], 0);

    // Zone scaled to the map (gamemode defaults are 8 km BR scale).
    br_.zone.cfg.startRadius = mapRadius;
    br_.zone.cfg.finalRadius = std::max(4.0f, mapRadius * 0.07f);
    br_.zone.cfg.phases = std::max(1, match.zonePhases);
    br_.zone.cfg.waitTime = match.zoneWaitSec;
    br_.zone.cfg.shrinkTime = match.zoneShrinkSec;
    br_.zone.cfg.damagePerSecStart = 1.0f;
    br_.zone.cfg.damagePerSecEnd = 10.0f;
    br_.StartMatch(center, mapRadius);
    br_.phase = game::MatchPhase::Playing; // no plane in the lobby map
    // First target circle (Zone::PickNext only runs after a shrink).
    {
        game::ZoneState& z = br_.zone.s;
        float f = 1.0f / (float)br_.zone.cfg.phases;
        z.targetRadius = std::max(
            br_.zone.cfg.finalRadius,
            br_.zone.cfg.startRadius *
                std::pow(br_.zone.cfg.finalRadius /
                             br_.zone.cfg.startRadius,
                         f));
        float maxOffset = std::max(0.0f, z.radius - z.targetRadius);
        float ang = RandRange(0.0f, 2.0f * kPi);
        float off = std::sqrt(Rand01(this)) * maxOffset * 0.7f;
        z.targetCenter = {z.center.x + std::cos(ang) * off,
                          z.center.y + std::sin(ang) * off, z.center.z};
    }
    if (!match.zoneEnabled || trainingMatch || arcadeMatch) {
        br_.zone.s.radius = br_.zone.s.targetRadius = 1e6f;
        br_.zone.s.damagePerSec = 0.0f;
    }

    // Bots: prefer authored spawns (spread out), else random ground
    // points away from the player.
    std::vector<Vec3> spawnPoints;
    for (const Vec3& p : match.spawnPoints)
        if ((p - player.s.position).Length() > 6.0f)
            spawnPoints.push_back(p);
    for (const auto& s : map.data->spawns) {
        Vec3 p = s.origin;
        float ground = map.world.GroundHeight(p + Vec3{0, 0, 1.0f});
        if (ground > -1e5f) p.z = ground + 0.05f;
        if ((p - player.s.position).Length() > 6.0f)
            spawnPoints.push_back(p);
    }
    const int totalBots = botCount + squadBotCount;
    for (int i = 0; i < totalBots; ++i) {
        Bot bot;
        bot.id = (uint32_t)(i + 1);
        bot.entity = 100u + (uint32_t)i;
        bot.name = br_.players[(size_t)i + 1].name;
        bot.isSquadmate = !arcadeMatch && i >= botCount;
        if (arcadeMatch) {
            // Team modes: enemies first (team 1), then teammates
            // (team 0, objective AI, no formation follow). Gun
            // Game: unique team. Infection: survivor (team 0).
            bot.team = game::IsTeamMode(match.mode)
                           ? (i >= botCount ? 0 : 1)
                       : match.mode == game::ModeKind::GunGame
                           ? i + 1
                           : 0;
            bot.squadId = bot.team;
            bot.squadSlot = i;
            bot.state = BotState::Patrol;
            bot.gear.Clear();
            bot.armor = 0.0f;
            // Provisional spot; SetupModeMatch loadouts follow,
            // spawn bases are computed there from the same data.
            bot.position = i < (int)spawnPoints.size()
                               ? spawnPoints[(size_t)i]
                               : RandomGroundPoint(8.0f);
            bot.yawDeg = RandRange(-180.0f, 180.0f);
        } else if (bot.isSquadmate) {
            // Squadmates spawn in formation around the player.
            bot.squadId = 0;
            bot.squadSlot = i - botCount + 1; // player is slot 0
            bot.state = BotState::Follow;
            Vec3 at = game::FormationTarget(
                player.s.position, player.s.yawDeg, bot.squadSlot,
                match.squadFormation, match.squadSpacing);
            float ground =
                map.world.GroundHeight(at + Vec3{0, 0, 2.0f});
            if (ground > -1e5f) at.z = ground + 0.05f;
            if (map.world.PointInBrush(at + Vec3{0, 0, 0.6f}))
                at = player.s.position +
                     Vec3{float(bot.squadSlot) * 1.5f, 0, 0};
            bot.position = at;
            bot.yawDeg = player.s.yawDeg;
            bot.gear.vest = game::MakeGear(game::GearSlot::Vest, 2);
            bot.gear.helmet = game::MakeGear(game::GearSlot::Helmet, 1);
            bot.armor = bot.gear.TotalDurability();
        } else {
            bot.squadId = 1 + i / game::kSquadSize;
            bot.squadSlot = i % game::kSquadSize;
            bot.position = i < (int)spawnPoints.size()
                               ? spawnPoints[(size_t)i]
                               : RandomGroundPoint(12.0f);
            bot.yawDeg = RandRange(-180.0f, 180.0f);
            // Deterministic gear spread: some bare, a few Lv2.
            bot.gear.vest = game::MakeGear(
                game::GearSlot::Vest, i % 3 == 0 ? 2 : i % 3 == 1 ? 1 : 0);
            bot.gear.helmet = game::MakeGear(
                game::GearSlot::Helmet,
                i % 4 == 0 ? 2 : i % 4 == 1 ? 1 : 0);
            bot.armor = bot.gear.TotalDurability();
        }
        bot.skill = game::ResolveBotSkill(match.botSkill, i,
                                          match.seed,
                                          bot.isSquadmate);
        bot.weapon.Init(&MapWeaponDef(0), 999);
        bot.moveTarget = bot.position;
        bot.repathTimer = RandRange(0.0f, 2.0f);
        bot.walkPhase = RandRange(0.0f, 6.28f);
        bot.look = engine::lobby::lookForSeed(match.seed +
                                              (uint32_t)i * 101u + 7u);
        bot.emoteCooldown = RandRange(6.0f, 22.0f);
        bots_.push_back(std::move(bot));
    }
    // Squad object: local player (slot 0) + bot squadmates.
    // LAN replaces this roster via SetLanSquad.
    squad_.Reset();
    squad_.AddMember(0, match.playerName, game::MemberKind::Local, 0);
    {
        std::vector<std::pair<uint32_t, std::string>> fill;
        for (const Bot& bot : bots_)
            if (bot.isSquadmate) fill.push_back({bot.id, bot.name});
        squad_.FillWithBots(fill);
    }
    SyncSquadState();

    if (arcadeMatch) {
        SetupModeMatch(center, mapRadius);
        // Place bots on their team bases (FFA/infection spread
        // across both), facing the map centre.
        for (Bot& bot : bots_) {
            bot.position = ModeSpawnPoint(bot.team, bot.id);
            Vec3 toCenter = center - bot.position;
            if (toCenter.Length() > 1.0f)
                bot.yawDeg = YawOf(toCenter);
            bot.moveTarget = bot.position;
            mode_.SetPosition(bot.id, bot.position, true);
            for (auto& rec : br_.players)
                if (rec.id == bot.id) rec.position = bot.position;
        }
    }

    // Loot crates via the gamemode loot table. With procedural
    // towns, ~60% of crates go on indoor building points (strided
    // across the list so they spread over towns/buildings/floors),
    // the rest outdoors; leftover indoor points fill any gap.
    const LootDefs& defs = GetLootDefs();
    const int lootCount =
        arcadeMatch ? 0 : std::clamp(match.lootCount, 0, 256);
    std::vector<Vec3> lootChosen;
    int indoorLoot = 0;
    {
        const std::vector<Vec3>& indoor = match.buildingLootPoints;
        int indoorWant = indoor.empty()
                             ? 0
                             : std::min(int(indoor.size()),
                                        (lootCount * 3 + 4) / 5);
        std::vector<char> indoorUsed(indoor.size(), 0);
        for (int i = 0; i < indoorWant; ++i) {
            size_t idx = size_t(i) * indoor.size() /
                         size_t(std::max(1, indoorWant));
            indoorUsed[idx] = 1;
            lootChosen.push_back(indoor[idx]);
            ++indoorLoot;
        }
        for (const Vec3& p : match.lootPoints) {
            if (int(lootChosen.size()) >= lootCount) break;
            lootChosen.push_back(p);
        }
        for (size_t i = 0; i < indoor.size() &&
                            int(lootChosen.size()) < lootCount;
             ++i) {
            if (indoorUsed[i]) continue;
            lootChosen.push_back(indoor[i]);
            ++indoorLoot;
        }
    }
    // Loot mix, rotating so every class shows up in a 7-slot
    // cycle: ground weapon, attachment, throwable, ammo crate,
    // healing item, gear (vest/helmet), repair kit. Ground guns cycle the
    // catalog with a signature attachment + spare ammo;
    // throwables cycle all four kinds, heals cycle
    // bandage/medkit/drink, gear level rolls mostly Lv1/Lv2 with
    // the odd Lv3. Ammo kind rolls on the gamemode loot table.
    {
        static const int kGroundAttach[kWeaponCatalogCount] = {
            int(game::AttachmentId::RedDot),
            int(game::AttachmentId::Laser),
            int(game::AttachmentId::Scope4x),
            int(game::AttachmentId::Grip),
            int(game::AttachmentId::Laser)};
        // Loot pool: registered mod guns first (seed-rotated),
        // then the base catalog - see MapLootWeaponPool. With no
        // mods this is the base cycle, seed-rotated like before.
        const std::vector<int> weaponPool =
            MapLootWeaponPool(match.seed);
        int weaponCycle = 0;
        int attachCycle = int(Rand01(this) *
                              int(game::AttachmentId::Count));
        int throwableCycle = int(Rand01(this) * 4.0f);
        int healCycle = 0;
        int gearCycle = 0;
        for (int i = 0; i < lootCount; ++i) {
            Vec3 at = i < (int)lootChosen.size()
                          ? lootChosen[(size_t)i]
                          : RandomGroundPoint(2.0f);
            switch (i % 7) {
                case 0: {
                    const int id = weaponPool[size_t(weaponCycle++) %
                                              weaponPool.size()];
                    int attach[size_t(game::AttachSlot::Count)];
                    for (int& a : attach) a = -1;
                    // Signature attachment: authored per base gun,
                    // by class for mod guns.
                    int sigId = id < kWeaponCatalogCount
                                    ? kGroundAttach[id]
                                    : int(game::AttachmentId::RedDot);
                    if (id >= kWeaponCatalogCount) {
                        using C = game::WeaponClass;
                        switch (MapCatalogWeaponDef(id).cls) {
                            case C::Sniper:
                                sigId = int(game::AttachmentId::Scope4x);
                                break;
                            case C::DMR:
                                sigId = int(game::AttachmentId::Scope2x);
                                break;
                            case C::Shotgun:
                                sigId = int(game::AttachmentId::Grip);
                                break;
                            case C::Pistol:
                            case C::SMG:
                                sigId = int(game::AttachmentId::Laser);
                                break;
                            default: break;
                        }
                    }
                    const game::AttachmentDef* sig =
                        game::AttachmentCatalogPtr(sigId);
                    if (sig &&
                        game::AttachmentFits(
                            MapCatalogWeaponDef(id).cls, sig->id))
                        attach[size_t(sig->slot)] = int(sig->id);
                    DropGroundWeapon(at, id,
                                     MapCatalogWeaponDef(id).magSize,
                                     MapCatalogReserveAmmo(id) / 2,
                                     attach);
                    break;
                }
                case 1:
                    DropGroundAttachment(
                        at, attachCycle++ %
                                int(game::AttachmentId::Count));
                    break;
                case 2: {
                    auto kind = game::ThrowableKind(
                        throwableCycle++ %
                        int(game::ThrowableKind::Count));
                    DropGroundThrowable(at, kind,
                                        kind == game::ThrowableKind::Frag
                                            ? 2
                                            : 1);
                    break;
                }
                case 3: {
                    // Ammo crate: weighted table, ammo entries only
                    // (re-roll the consumable tags into this slot's
                    // own classes so the mix stays balanced).
                    const game::ItemDef* item = nullptr;
                    for (int tries = 0; tries < 6 && !item; ++tries) {
                        const game::ItemDef* pick =
                            defs.table.Pick(0.25f, &Rand01, this);
                        if (pick &&
                            pick->kind == game::ItemKind::Ammo)
                            item = pick;
                    }
                    if (!item) item = &defs.ammoMedium;
                    LootPickup loot;
                    loot.id = nextLootId_++;
                    loot.kind = LootKind::Ammo;
                    loot.ammo = item->ammo;
                    loot.amount = item->amount;
                    loot.position = at;
                    loot.bobPhase = RandRange(0.0f, 6.28f);
                    loot.label = item->name;
                    loot_.push_back(loot);
                    game::LootSpawn spawn;
                    spawn.position = loot.position;
                    spawn.item = item;
                    spawn.amount = item->amount;
                    spawn.id = loot.id;
                    br_.loot.push_back(spawn);
                    break;
                }
                case 4: {
                    // Bandages come in threes, medkit single,
                    // drinks in twos.
                    static const game::HealKind kHealCycle[4] = {
                        game::HealKind::Bandage, game::HealKind::Medkit,
                        game::HealKind::Bandage,
                        game::HealKind::EnergyDrink};
                    game::HealKind kind = kHealCycle[healCycle++ % 4];
                    int count = kind == game::HealKind::Bandage ? 3
                                : kind == game::HealKind::EnergyDrink
                                    ? 2
                                    : 1;
                    DropGroundHeal(at, kind, count);
                    break;
                }
                case 6:
                    DropGroundRepairKit(at, 1);
                    break;
                default: {
                    auto slot = (gearCycle++ % 2 == 0)
                                    ? game::GearSlot::Vest
                                    : game::GearSlot::Helmet;
                    float roll = Rand01(this);
                    int level = roll < 0.50f ? 1 : roll < 0.85f ? 2 : 3;
                    DropGroundGear(at, game::MakeGear(slot, level));
                    break;
                }
            }
        }
    }
    // Firing range: lanes fanned in front of the spawn facing,
    // shrunk to fit a small authored map, anchors ground-snapped.
    training_.cfg = match.training;
    if (arcadeMatch) training_.cfg.enabled = false;
    training_.cfg.seed = match.seed ^ 0x7A9E57u;
    training_.cfg.laneScale =
        Clamp(mapRadius / 85.0f, 0.35f, 1.0f);
    damageNumbers_.enabled = match.damageNumbers;
    damageNumbers_.Clear();
    {
        auto groundZ = [](void* ctx, Vec3 at) -> float {
            auto* self = static_cast<MapSession*>(ctx);
            return self->map.world.GroundHeight(
                at + Vec3{0, 0, 2.0f});
        };
        training_.Reset(player.s.position, player.s.yawDeg, groundZ,
                        this);
    }
    if (training_.Enabled())
        Log(LogLevel::Info,
            "training: %s drill, %zu targets (%d up), lane scale "
            "%.2f - bullseye hits pay headshot bonus",
            game::TrainingDrillName(training_.cfg.drill),
            training_.Targets().size(), training_.ActiveCount(),
            double(training_.cfg.laneScale));

    // Replay recording + airdrop schedule for this match. Full-
    // match retention: the killcam extracts its window from the
    // same recording the theater file is saved from at match end.
    replay_.cfg.fullMatch = true;
    replay_.cfg.maxEvents = 20000;
    replay_.Begin(0.0f);
    RecordReplayFrame(true); // t=0 frame: theater opens on spawns
    airdrops_.cfg.enabled =
        match.airdropsEnabled && !trainingMatch && !arcadeMatch;
    airdrops_.cfg.firstDropSec = match.airdropFirstSec;
    airdrops_.cfg.intervalSec = match.airdropIntervalSec;
    // Plane geometry scales to the map: a 130 m flyover is right
    // for the island, absurd over a small .map room.
    airdrops_.cfg.planeAltitude =
        Clamp(mapRadius * 0.35f, 35.0f, 130.0f);
    airdrops_.cfg.warnDistance =
        Clamp(mapRadius * 1.2f, 120.0f, 420.0f);
    airdrops_.Begin();
    if (!trainingMatch && !arcadeMatch) {
        SpawnVehicles();
        SpawnBoats();
        SpawnAircraft();
        BeginDropIfEnabled();
    }
    squadDropPending_ = Dropping();
    br_.Recount();
    RebuildHitboxes();
    Log(LogLevel::Info,
        "match: %d enemy bots + %d squad bots (%s), %d loot "
        "(%d indoor), %zu buggies, "
        "zone radius %.0f m%s, %d players alive%s",
        botCount, squadBotCount,
        game::FormationName(match.squadFormation), lootCount,
        indoorLoot, vehicles_.size(),
        match.zoneEnabled ? br_.zone.s.radius : 0.0f,
        match.zoneEnabled ? "" : " (zone off)", br_.playersAlive,
        Dropping() ? ", drop phase (F jump)" : "");
}

// ---- story campaign host (game/campaign.h) --------------------------
// Lobby START MISSION -> EnterCampaign loads def.mapId at def.seed,
// Spawn()s with a campaign MatchConfig, then StartCampaign() here.
// CampaignRun owns objective logic; this layer owns bodies: guard
// and wave bots, the escort/defend entities bots shoot at, collect
// items as tagged loot, hold-E interact, banners, checkpoint
// respawn and the one-shot outcome the lobby pays rewards from.

namespace {
// Physics entity ids for the escort / defend point capsules
// (bots are 100+, remotes 10000+, training 200000+).
constexpr uint32_t kCampaignEscortEntity = 9500;
constexpr uint32_t kCampaignDefendEntity = 9501;
// Bot targetId sentinels for the same entities (not player ids).
constexpr uint32_t kCampaignEscortTarget = 0xFFFFFF00u;
// Respawn death-loop guards (Charles, 2026-12-28: died/respawned
// 79x, shot instantly at the checkpoint). Fresh guards hold fire
// briefly, the player is protected after respawn, respawn lands
// well away from the guard ring, and objective guards leash to
// their anchor instead of camping the checkpoint.
constexpr float kCampaignSpawnProtectionSec = 3.0f;
constexpr float kCampaignGuardGraceSec = 2.5f;
constexpr float kCampaignRespawnGuardDist = 40.0f; // from objective
constexpr float kCampaignLeashRadius = 45.0f;      // bot from anchor
constexpr float kCampaignLeashAggroRadius = 65.0f; // player from anchor
constexpr uint32_t kCampaignDefendTarget = 0xFFFFFF01u;
} // namespace

Vec3 MapSession::CampaignGroundSnap(Vec3 pos) const {
    // Authored objective positions are map-local XY with z = 0;
    // snap to the floor, walking toward the map centre until the
    // point is on land (a seed can put a marker in the sea or a
    // building) so objectives are always reachable on foot.
    Vec3 centre = match.hasZoneSeed ? match.zoneCenter
                  : map.data        ? map.data->bounds.Center()
                                    : Vec3{};
    centre.z = 0.0f;
    auto trySnap = [&](Vec3 q, Vec3& out) {
        float ground =
            map.world.GroundHeight(q + Vec3{0, 0, 60.0f}, 1.0f, 400.0f);
        const bool dry =
            !match.hasWater || ground > match.waterLevel + 0.25f;
        if (ground <= -1e5f || !dry ||
            map.world.PointInBrush(
                q + Vec3{0, 0, ground - q.z + 0.6f}))
            return false;
        out = q;
        out.z = ground + 0.05f;
        return true;
    };
    Vec3 snapped;
    if (trySnap(pos, snapped)) return snapped;
    // Walk toward the centre first (keeps the authored layout),
    // then spiral out (centre itself can be water on some seeds).
    Vec3 p = pos;
    for (int i = 0; i < 24; ++i) {
        Vec3 toCentre = centre - p;
        toCentre.z = 0.0f;
        if (toCentre.Length() < 4.0f) break;
        p = p + toCentre.Normalized() * 8.0f;
        if (trySnap(p, snapped)) return snapped;
    }
    for (float ring = 8.0f; ring <= 96.0f; ring += 8.0f)
        for (int i = 0; i < 8; ++i) {
            float ang = float(i) * kPi / 4.0f;
            Vec3 q = pos + Vec3{std::cos(ang) * ring,
                                std::sin(ang) * ring, 0};
            if (trySnap(q, snapped)) return snapped;
        }
    float ground =
        map.world.GroundHeight(p + Vec3{0, 0, 60.0f}, 1.0f, 400.0f);
    p.z = ground > -1e5f ? ground + 0.05f : pos.z;
    return p;
}

bool MapSession::StartCampaign(const game::MissionDef& def,
                               game::Difficulty difficulty) {
    if (!loaded() || def.objectives.empty()) return false;
    // A mission is solo PvE: no BR roster/zone/drop/post-match,
    // whatever the caller left in the MatchConfig.
    bots_.clear();
    br_ = game::BattleRoyale{};
    br_.AddPlayer(0, match.playerName, 0);
    br_.phase = game::MatchPhase::Playing;
    br_.zone.s.radius = br_.zone.s.targetRadius = 1e6f;
    br_.zone.s.damagePerSec = 0.0f;
    match.zoneEnabled = false;
    match.airdropsEnabled = false;
    airdrops_.cfg.enabled = false;
    airdrops_.Clear();
    mode_ = game::ModeMatch{};
    training_.cfg.enabled = false;
    postMatch_.Reset();
    spectate_.Stop();
    matchStarted_ = true;
    matchOver_ = false;
    placement_ = 0;
    kills_ = 0;
    squad_.Reset();
    squad_.AddMember(0, match.playerName, game::MemberKind::Local, 0);
    SyncSquadState();

    // Ground/land-snap every authored position once, so the run,
    // markers, bots and respawns all agree on where things are.
    game::MissionDef mission = def;
    for (game::ObjectiveDef& o : mission.objectives) {
        o.position = CampaignGroundSnap(o.position);
        for (Vec3& wp : o.waypoints) wp = CampaignGroundSnap(wp);
    }
    for (game::ObjectiveDef& o : mission.optionalObjectives)
        if (o.position.Length() > 0.01f)
            o.position = CampaignGroundSnap(o.position);

    coopActive_ = false;
    hordeActive_ = false;
    campaignActive_ = true;
    campaignOutcomeReady_ = false;
    campaignOutcome_ = CampaignOutcome{};
    campaignEscort_ = CampaignEscortEntity{};
    campaignDefendActive_ = false;
    campaignBanner_.clear();
    campaignBannerTimer_ = 0.0f;
    campaignSpawnProtectionTimer_ = 0.0f;
    campaignShotsBase_ = shotsFired_;
    campaignHitsBase_ = hitsLanded_;
    if (!campaignRun_.Start(mission, difficulty)) {
        campaignActive_ = false;
        return false;
    }
    // Player starts at the drop point (map centre) facing the
    // first objective; a far first objective (escort-first
    // chapters) pulls the start to 60 m out so the mission opens
    // with action, not a cross-island hike.
    Vec3 first = mission.objectives[0].position;
    Vec3 start = CampaignGroundSnap(
        match.hasZoneSeed ? match.zoneCenter : Vec3{});
    Vec3 toFirst = first - start;
    toFirst.z = 0.0f;
    if (toFirst.Length() > 120.0f)
        start = CampaignGroundSnap(first - toFirst.Normalized() * 60.0f);
    player.Spawn(start, YawOf(first - start));
    player.cfg.healthRegenRate = 0.0f;
    player.s.entity = 1;
    ResetLoadout();
    // Mission kit: extra heals so a solo run is sustainable.
    consumables_.AddHeal(game::HealKind::Bandage, 3);
    consumables_.AddHeal(game::HealKind::Medkit, 1);
    drawTimer_ = MapWeaponDef(0).drawTime;
    // Optional collect items exist from the start (caches around
    // the first objective when the def gives them no position).
    for (const game::ObjectiveDef& o : mission.optionalObjectives)
        if (o.kind == game::ObjectiveKind::Collect)
            SpawnCampaignCollectItems(
                o, true,
                o.position.Length() > 0.01f ? o.position : first);
    HandleCampaignEvents(); // ObjectiveStarted: guards/items/escort
    SetCampaignBanner(mission.title + " - " +
                          game::DifficultyName(difficulty),
                      4.5f);
    Log(LogLevel::Info,
        "campaign: %s (%s) on %s seed %u - %zu objectives, "
        "player at %.0f %.0f, first objective %.0f m away",
        mission.title.c_str(), game::DifficultyName(difficulty),
        mission.mapId.c_str(), mission.seed,
        mission.objectives.size(), double(start.x), double(start.y),
        double(toFirst.Length()));
    RebuildHitboxes();
    return true;
}

void MapSession::AbandonCampaign() {
    if (!campaignActive_ || campaignOutcomeReady_) return;
    if (coopActive_) {
        coopRun_.Abandon();
        SyncCampaignMirror();
        HandleCoopEvents();
    } else {
        campaignRun_.Abandon();
        HandleCampaignEvents();
    }
    FinishCampaignOutcome();
}

bool MapSession::ConsumeCampaignOutcome(CampaignOutcome& out) {
    if (!campaignOutcomeReady_) return false;
    out = campaignOutcome_;
    campaignOutcomeReady_ = false;
    campaignActive_ = false;
    return true;
}

bool MapSession::CampaignInteractPrompt() const {
    if (!campaignActive_ || !player.s.alive) return false;
    const game::ObjectiveDef* cur = campaignRun_.currentObjective();
    if (!cur || cur->kind != game::ObjectiveKind::Interact)
        return false;
    Vec3 d = player.s.position - cur->position;
    d.z = 0.0f;
    return d.Length() <= cur->radius;
}

void MapSession::SpawnCampaignBots(int count, int elites, Vec3 anchor,
                                   float ringMin, float ringMax,
                                   bool leashed) {
    const game::DifficultyParams& params = campaignRun_.params();
    for (int i = 0; i < count; ++i) {
        const bool elite = i < elites;
        Bot bot;
        bot.id = uint32_t(bots_.size() + 1);
        bot.entity = 100u + uint32_t(bots_.size());
        bot.name = elite ? "ELITE HOSTILE" : "HOSTILE";
        bot.campaign = true;
        bot.elite = elite;
        bot.campaignAnchor = anchor;
        bot.campaignLeashed = leashed;
        // Spawn un-aggroed with a hold-fire grace: guards used to
        // spawn in Combat already targeting the player and melted
        // him the frame the objective started / he respawned.
        bot.spawnGraceTimer = kCampaignGuardGraceSec;
        bot.isSquadmate = false;
        bot.squadId = 1000 + int(bot.id); // own squad: dies outright
        bot.squadSlot = 0;
        bot.state = BotState::Patrol;
        bot.targetId = 0xFFFFFFFFu;
        bot.lastKnownPlayer = anchor;
        // Difficulty picks the skill preset; elites bump a tier.
        int tier = int(campaignRun_.difficulty()) + (elite ? 1 : 0);
        bot.skill = tier <= 0   ? game::BotSkill::Recruit
                    : tier == 1 ? game::BotSkill::Regular
                    : tier == 2 ? game::BotSkill::Veteran
                                : game::BotSkill::Elite;
        bot.maxHealth = 100.0f * params.enemyHealthMul *
                        (elite ? 2.2f : 1.0f);
        bot.health = bot.maxHealth;
        bot.gear.vest =
            game::MakeGear(game::GearSlot::Vest, elite ? 2 : 1);
        bot.gear.helmet =
            game::MakeGear(game::GearSlot::Helmet, elite ? 2 : 0);
        bot.armor = bot.gear.TotalDurability();
        float ang = RandRange(0.0f, 2.0f * kPi);
        float ring = RandRange(ringMin, ringMax);
        Vec3 at = anchor + Vec3{std::cos(ang) * ring,
                                std::sin(ang) * ring, 0};
        bot.position = CampaignGroundSnap(at);
        bot.yawDeg = YawOf(anchor - bot.position);
        bot.moveTarget = anchor;
        bot.pauseTimer = kCampaignGuardGraceSec;
        bot.reactionTimer =
            std::max(kCampaignGuardGraceSec,
                     game::BotSkillPreset(bot.skill).reactionSec /
                         std::max(0.1f, params.enemyReactionMul));
        bot.weapon.Init(&MapWeaponDef(0), 999);
        bot.walkPhase = RandRange(0.0f, 6.28f);
        bot.look = engine::lobby::lookForSeed(match.seed +
                                              bot.id * 101u + 7u);
        bot.emoteCooldown = 1e9f; // hostiles do not dance
        br_.AddPlayer(bot.id, bot.name, bot.squadId);
        bots_.push_back(std::move(bot));
    }
    if (count > 0) RebuildHitboxes();
}

void MapSession::SpawnCampaignCollectItems(
    const game::ObjectiveDef& def, bool optional, Vec3 anchor) {
    for (int i = 0; i < def.targetCount; ++i) {
        Vec3 at = anchor;
        if (def.targetCount > 1) {
            float ang = 2.0f * kPi * float(i) / float(def.targetCount) +
                        RandRange(-0.3f, 0.3f);
            float ring = optional ? RandRange(18.0f, 42.0f)
                                  : RandRange(3.0f, 9.0f);
            at = anchor + Vec3{std::cos(ang) * ring,
                               std::sin(ang) * ring, 0};
        }
        LootPickup loot;
        loot.id = nextLootId_++;
        loot.kind = LootKind::Ammo; // crate visual; amount 0 = no ammo
        loot.amount = 0;
        loot.position = CampaignGroundSnap(at);
        loot.bobPhase = RandRange(0.0f, 6.28f);
        loot.label = def.title;
        for (char& c : loot.label)
            c = (char)std::toupper((unsigned char)c);
        loot.campaignItem = true;
        loot.campaignOptional = optional;
        loot.campaignObjectiveId = def.id;
        loot_.push_back(loot);
    }
}

void MapSession::SpawnCampaignObjectiveEntities(int objectiveIndex) {
    const game::MissionDef& def = campaignRun_.def();
    if (objectiveIndex < 0 ||
        objectiveIndex >= (int)def.objectives.size())
        return;
    const game::ObjectiveDef& o = def.objectives[size_t(objectiveIndex)];
    using game::ObjectiveKind;
    switch (o.kind) {
        case ObjectiveKind::Eliminate: {
            int target = std::max(
                1, int(std::lround(
                       o.targetCount *
                       campaignRun_.params().enemyCountMul)));
            // Wider, leashed guard ring (was 8-18 m pre-aggroed:
            // point-blank crossfire the instant Reach completed).
            SpawnCampaignBots(target, target / 6, o.position, 14.0f,
                              26.0f, true);
            break;
        }
        case ObjectiveKind::Collect:
            SpawnCampaignCollectItems(o, false, o.position);
            break;
        case ObjectiveKind::Escort: {
            campaignEscort_ = CampaignEscortEntity{};
            campaignEscort_.active = true;
            std::string title = Lower(o.title);
            campaignEscort_.vehicle =
                Contains(title, "truck") || Contains(title, "convoy");
            campaignEscort_.label = o.title;
            campaignEscort_.position = o.position;
            if (!o.waypoints.empty())
                campaignEscort_.yawDeg =
                    YawOf(o.waypoints[0] - o.position);
            break;
        }
        case ObjectiveKind::Defend:
            campaignDefendActive_ = true;
            campaignDefendPos_ = o.position;
            break;
        default:
            break;
    }
}

void MapSession::DespawnCampaignBots() {
    for (Bot& bot : bots_) {
        if (!bot.campaign || !bot.alive) continue;
        bot.alive = false; // silent despawn: no kill credit/loot
        bot.downed = false;
        bot.health = 0.0f;
        bot.state = BotState::Dead;
        bot.deathTime = 10.0f; // body already sunk/hidden
        bot.velocity = {};
        for (auto& rec : br_.players)
            if (rec.id == bot.id) rec.alive = false;
    }
    RebuildHitboxes();
}

Vec3 MapSession::CampaignSafeRespawnPos(
    Vec3 checkpoint, const game::ObjectiveDef* cur) const {
    // Anchor the safety distance on the objective the player is
    // about to retry (guards ring it), not just the checkpoint
    // marker, and approach from the side the player died on.
    const Vec3 anchor = cur ? cur->position : checkpoint;
    float minDist = 20.0f;
    if (cur) {
        minDist = std::max(minDist, cur->radius + 10.0f);
        if (cur->kind == game::ObjectiveKind::Eliminate)
            minDist = std::max(minDist, kCampaignRespawnGuardDist);
    }
    Vec3 dir = player.s.position - anchor;
    dir.z = 0.0f;
    if (dir.Length() < 1.0f) dir = {-1, 0, 0};
    dir = dir.Normalized();
    // Try the approach side first, then rotate around the anchor
    // until the snapped point is really clear of the objective
    // and of any surviving campaign bot (ground snap can pull a
    // candidate back toward the map centre / into the ring).
    Vec3 best = CampaignGroundSnap(anchor + dir * minDist);
    float bestScore = -1e9f;
    for (float deg : {0.0f, 35.0f, -35.0f, 70.0f, -70.0f, 110.0f,
                      -110.0f, 180.0f}) {
        const float rad = deg * kPi / 180.0f;
        const float cs = std::cos(rad), sn = std::sin(rad);
        const Vec3 d{dir.x * cs - dir.y * sn,
                     dir.x * sn + dir.y * cs, 0};
        Vec3 at = CampaignGroundSnap(anchor + d * minDist);
        Vec3 toAnchor = at - anchor;
        toAnchor.z = 0.0f;
        float nearestBot = 1e9f;
        for (const Bot& bot : bots_) {
            if (!bot.campaign || !bot.alive) continue;
            Vec3 toBot = at - bot.position;
            toBot.z = 0.0f;
            nearestBot = std::min(nearestBot, toBot.Length());
        }
        const float score =
            std::min(toAnchor.Length(), nearestBot) -
            std::fabs(deg) * 0.01f; // prefer the approach side
        if (score > bestScore) {
            bestScore = score;
            best = at;
        }
        if (toAnchor.Length() >= minDist - 2.0f &&
            nearestBot >= 25.0f)
            return at;
    }
    return best;
}

void MapSession::ResetCampaignAggro() {
    for (Bot& bot : bots_) {
        if (!bot.campaign || !bot.alive) continue;
        bot.state = BotState::Patrol;
        bot.targetId = 0xFFFFFFFFu;
        bot.lastKnownPlayer = bot.campaignAnchor;
        bot.moveTarget = bot.campaignAnchor;
        bot.loseTimer = 0.0f;
        bot.burstTimer = 0.0f;
        bot.pauseTimer =
            std::max(bot.pauseTimer, kCampaignGuardGraceSec);
        bot.reactionTimer =
            std::max(bot.reactionTimer, kCampaignGuardGraceSec);
        bot.spawnGraceTimer =
            std::max(bot.spawnGraceTimer, kCampaignGuardGraceSec);
    }
}

void MapSession::ClearCampaignItems(const std::string& objectiveId) {
    for (LootPickup& loot : loot_)
        if (loot.campaignItem &&
            loot.campaignObjectiveId == objectiveId)
            loot.taken = true;
}

Vec3 MapSession::CampaignBotObjective(const Bot& bot) const {
    // Half the wave pressures the escort/defend entity, the rest
    // hunts the player - the player must split attention.
    if (bot.id % 2 == 0) {
        if (campaignEscort_.active) return campaignEscort_.position;
        if (campaignDefendActive_) return campaignDefendPos_;
    }
    if (player.s.alive) return player.s.position;
    const game::ObjectiveDef* cur = campaignRun_.currentObjective();
    return cur ? cur->position : bot.position;
}

void MapSession::FinishCampaignOutcome() {
    if (campaignOutcomeReady_) return;
    const game::RunState state = campaignRun_.state();
    if (state != game::RunState::Complete &&
        state != game::RunState::Failed)
        return;
    campaignOutcome_.success = state == game::RunState::Complete;
    campaignOutcome_.missionId = campaignRun_.def().id;
    campaignOutcome_.difficulty = campaignRun_.difficulty();
    campaignOutcome_.stats = campaignRun_.stats();
    campaignOutcome_.optionalBonusBp =
        campaignOutcome_.success ? campaignRun_.optionalBonusBp() : 0;
    campaignOutcome_.message =
        campaignOutcome_.success
            ? campaignRun_.def().title + " complete"
            : game::FailReasonText(campaignRun_.failReason());
    campaignOutcomeReady_ = true;
    DespawnCampaignBots();
    SetCampaignBanner(campaignOutcome_.success
                          ? "MISSION COMPLETE"
                          : "MISSION FAILED",
                      5.0f);
    Log(LogLevel::Info, "campaign: %s (%s, %d kills, %d deaths, "
                        "%.0f s, optional bonus %d BP)",
        campaignOutcome_.message.c_str(),
        game::DifficultyName(campaignOutcome_.difficulty),
        campaignOutcome_.stats.kills, campaignOutcome_.stats.deaths,
        double(campaignOutcome_.stats.timeSec),
        campaignOutcome_.optionalBonusBp);
}

void MapSession::HandleCampaignEvents() {
    using Kind = game::RunEvent::Kind;
    for (const game::RunEvent& e : campaignRun_.DrainEvents()) {
        switch (e.kind) {
            case Kind::ObjectiveStarted:
                SpawnCampaignObjectiveEntities(e.objectiveIndex);
                SetCampaignBanner(e.text);
                Log(LogLevel::Info, "campaign: objective %d - %s",
                    e.objectiveIndex + 1, e.text.c_str());
                break;
            case Kind::ObjectiveCompleted:
                SetCampaignBanner(e.text);
                // Leftover ambush bots / entities do not follow
                // into the next objective.
                DespawnCampaignBots();
                campaignEscort_.active = false;
                campaignDefendActive_ = false;
                break;
            case Kind::OptionalCompleted:
                SetCampaignBanner(e.text);
                EmitSound(SoundEventType::Pickup, player.s.position,
                          true, 0, 1.0f, 1.3f);
                break;
            case Kind::CheckpointReached:
                SetCampaignBanner("CHECKPOINT REACHED");
                EmitSound(SoundEventType::Pickup, player.s.position,
                          true, 0, 0.9f, 1.1f);
                break;
            case Kind::WaveStarted:
                SetCampaignBanner(e.text + " INCOMING");
                EmitSound(SoundEventType::ZoneWarning,
                          player.s.position, true, 0, 0.8f, 1.2f);
                break;
            case Kind::WaveCleared:
                SetCampaignBanner(e.text);
                break;
            case Kind::SpawnBatch:
                SpawnCampaignBots(e.spawnCount, e.spawnElites,
                                  CampaignGroundSnap(e.position),
                                  20.0f, 34.0f);
                break;
            case Kind::EscortWaiting:
                SetCampaignBanner(e.text, 2.5f);
                break;
            case Kind::EscortMoving:
                break;
            case Kind::PlayerRespawned: {
                // Roll the world back with the objective snapshot:
                // leftover bots despawn, the checkpoint objective
                // gets fresh guards/items, player teleports in at
                // checkpoint health.
                DespawnCampaignBots();
                ResetCampaignAggro();
                campaignEscort_.active = false;
                campaignDefendActive_ = false;
                const game::ObjectiveDef* cur =
                    campaignRun_.currentObjective();
                // Safe respawn: >=40 m from a guard objective
                // (was radius+4 m, inside the guard ring), plus
                // 3 s spawn protection below. Fresh guards spawn
                // on the ObjectiveStarted event that follows,
                // un-aggroed with their own hold-fire grace.
                Vec3 at = CampaignSafeRespawnPos(e.position, cur);
                if (cur) ClearCampaignItems(cur->id);
                // Optional collect items roll back too.
                for (const game::ObjectiveDef& o :
                     campaignRun_.def().optionalObjectives)
                    if (o.kind == game::ObjectiveKind::Collect) {
                        ClearCampaignItems(o.id);
                        SpawnCampaignCollectItems(
                            o, true,
                            o.position.Length() > 0.01f
                                ? o.position
                                : campaignRun_.def()
                                      .objectives[0]
                                      .position);
                    }
                player.Spawn(at, cur ? YawOf(cur->position - at)
                                     : player.s.yawDeg);
                player.s.entity = 1;
                player.s.health =
                    player.cfg.maxHealth *
                    campaignRun_.params().checkpointHealFrac;
                campaignSpawnProtectionTimer_ =
                    kCampaignSpawnProtectionSec;
                bleedoutRemaining_ = 0.0f;
                adsBlend_ = 0.0f;
                inventoryOpen_ = false;
                CancelConsumableUse();
                throwableMode_ = false;
                SetCampaignBanner(
                    campaignRun_.respawnsLeft() < 0
                        ? "CHECKPOINT - SPAWN PROTECTION 3S"
                        : "CHECKPOINT - " +
                              std::to_string(
                                  campaignRun_.respawnsLeft()) +
                              " RESPAWNS LEFT - PROTECTION 3S");
                Log(LogLevel::Info,
                    "campaign: respawned at checkpoint objective %d "
                    "(deaths %d, respawns left %d, %.0f m from "
                    "objective, spawn protection %.0f s)",
                    e.objectiveIndex + 1,
                    campaignRun_.stats().deaths,
                    campaignRun_.respawnsLeft(),
                    cur ? double(Vec3{at.x - cur->position.x,
                                      at.y - cur->position.y, 0}
                                     .Length())
                        : 0.0,
                    double(kCampaignSpawnProtectionSec));
                break;
            }
            case Kind::MissionComplete:
            case Kind::MissionFailed:
                FinishCampaignOutcome();
                break;
        }
    }
}

void MapSession::TickCampaign(const MapInput& input, float dt) {
    if (!campaignActive_) return;
    campaignBannerTimer_ =
        std::max(0.0f, campaignBannerTimer_ - dt);
    campaignSpawnProtectionTimer_ =
        std::max(0.0f, campaignSpawnProtectionTimer_ - dt);
    if (coopActive_) {
        // Shared run drives; escort/defend sync + outcome below
        // read the mirror copy.
        TickCoop(input, dt);
    } else if (campaignRun_.state() == game::RunState::Active) {
        // Hold-E interact (range checked here; loot pickup on the
        // same key is suppressed in TickMatch while in range).
        if (input.interact && CampaignInteractPrompt())
            campaignRun_.AddInteractProgress(dt, true);
        campaignRun_.Tick(dt, player.s.position);
        // Accuracy stats from the session shot counters.
        if (shotsFired_ > campaignShotsBase_ ||
            hitsLanded_ > campaignHitsBase_) {
            campaignRun_.NotifyShots(
                int(shotsFired_ - campaignShotsBase_),
                int(hitsLanded_ - campaignHitsBase_));
            campaignShotsBase_ = shotsFired_;
            campaignHitsBase_ = hitsLanded_;
        }
    }
    // Sync escort/defend entities from the run state.
    if (const game::ObjectiveDef* cur =
            campaignRun_.currentObjective()) {
        const game::ObjectiveState* s = campaignRun_.currentState();
        if (s && cur->kind == game::ObjectiveKind::Escort &&
            campaignEscort_.active) {
            Vec3 pos = CampaignGroundSnap(s->escortPos);
            Vec3 moved = pos - campaignEscort_.position;
            moved.z = 0.0f;
            if (moved.Length() > 0.001f) {
                campaignEscort_.yawDeg = YawOf(moved);
                campaignEscort_.walkPhase += moved.Length() * 2.2f;
            }
            campaignEscort_.position = pos;
            campaignEscort_.waiting = s->escortWaiting;
            campaignEscort_.healthFrac =
                cur->escortHealth > 0
                    ? Clamp(s->escortHealth / cur->escortHealth,
                            0.0f, 1.0f)
                    : 0.0f;
        }
    }
    if (!coopActive_) HandleCampaignEvents();
    FinishCampaignOutcome();
}


// ---- co-op campaign host (game/coop.h) ---------------------------
// CoopCampaign owns the shared run; campaignRun_ is a per-tick
// mirror copy so all the solo campaign body/HUD code (objective
// entities, escort sync, outcome) keeps working unchanged. Remote
// players' interact/revive intent is inferred host-side from
// authoritative positions (in range of the objective / a downed
// teammate = holding), the same positions NetServer snapshots
// already replicate; the local player uses real input.

void MapSession::SyncCampaignMirror() {
    if (coopActive_) campaignRun_ = coopRun_.run();
}

bool MapSession::StartCoopCampaign(const game::MissionDef& def,
                                   game::Difficulty difficulty,
                                   uint32_t hostId) {
    if (!StartCampaign(def, difficulty)) return false;
    // StartCampaign ground-snapped the mission into campaignRun_;
    // the co-op run must share exactly those positions.
    if (!coopRun_.Start(campaignRun_.def(), difficulty, hostId,
                        match.playerName, player.s.position,
                        match.coopConfig)) {
        return false;
    }
    coopActive_ = true;
    coopLocalId_ = hostId;
    coopMirrorActive_ = false;
    // ObjectiveStarted already spawned entities via StartCampaign.
    (void)coopRun_.DrainEvents();
    SyncCampaignMirror();
    SetCampaignBanner(def.title + " - CO-OP (" +
                          game::DifficultyName(difficulty) +
                          ") - FRIENDS CAN JOIN IN",
                      5.0f);
    Log(LogLevel::Info,
        "coop: hosting %s (%s), host id %u, join-in-progress %s",
        def.title.c_str(), game::DifficultyName(difficulty), hostId,
        match.coopConfig.joinInProgress ? "on" : "off");
    return true;
}

game::CoopJoinResult MapSession::CoopJoin(uint32_t id,
                                          const std::string& name) {
    game::CoopJoinResult result = coopRun_.Join(id, name);
    if (result.accepted) {
        result.spawnPos = CampaignGroundSnap(result.spawnPos);
        HandleCoopEvents();
        Log(LogLevel::Info,
            "coop: %s (id %u) spawned in at objective %d (%s)",
            name.c_str(), id, result.objectiveIndex + 1,
            result.objectiveTitle.c_str());
    } else {
        Log(LogLevel::Warning, "coop: join refused for %s: %s",
            name.c_str(), result.reason.c_str());
    }
    return result;
}

void MapSession::CoopLeave(uint32_t id) {
    if (!coopActive_) return;
    coopRun_.Leave(id);
    SyncCampaignMirror();
    HandleCoopEvents();
}

bool MapSession::ApplyCoopSnapshotText(const std::string& text) {
    game::CoopSnapshot snap;
    if (!game::CoopCampaign::ParseSnapshot(text, snap)) return false;
    const bool first = !coopMirrorActive_;
    coopMirror_ = snap;
    coopMirrorActive_ = true;
    if (first)
        Log(LogLevel::Info,
            "coop: joined host mission %s - objective: %s",
            snap.missionTitle.c_str(), snap.objectiveTitle.c_str());
    return true;
}

void MapSession::TickCoop(const MapInput& input, float dt) {
    if (!coopActive_) return;
    std::vector<game::CoopFrame> frames;
    game::CoopFrame local;
    local.id = coopLocalId_;
    local.position = player.s.position;
    local.health = player.s.health;
    local.interactHeld = input.interact && CampaignInteractPrompt();
    local.reviveHeld = input.interact;
    local.speed =
        Vec3{player.s.velocity.x, player.s.velocity.y, 0}.Length();
    frames.push_back(local);
    const game::ObjectiveDef* cur = coopRun_.run().currentObjective();
    for (const RemotePlayer& r : remotes_) {
        game::CoopFrame frame;
        frame.id = r.id;
        frame.position = r.position;
        frame.health = r.health;
        if (r.alive && !r.downed && cur &&
            cur->kind == game::ObjectiveKind::Interact) {
            Vec3 d = r.position - cur->position;
            d.z = 0.0f;
            frame.interactHeld = d.Length() <= cur->radius;
        }
        // Revive intent: standing next to a downed teammate.
        frame.reviveHeld = r.alive && !r.downed;
        frames.push_back(frame);
    }
    coopRun_.Tick(dt, frames);
    if (shotsFired_ > campaignShotsBase_ ||
        hitsLanded_ > campaignHitsBase_) {
        coopRun_.NotifyShots(int(shotsFired_ - campaignShotsBase_),
                             int(hitsLanded_ - campaignHitsBase_));
        campaignShotsBase_ = shotsFired_;
        campaignHitsBase_ = hitsLanded_;
    }
    SyncCampaignMirror();
    HandleCoopEvents();
    // Local bleedout clock mirrors the co-op run (TickSquad also
    // counts it; keeping them equal avoids a double death).
    if (const game::CoopPlayer* me = coopRun_.Player(coopLocalId_))
        if (me->state == game::CoopPlayerState::Downed)
            bleedoutRemaining_ = me->bleedoutRemaining;
}

void MapSession::HandleCoopEvents() {
    using Kind = game::CoopEvent::Kind;
    for (const game::CoopEvent& e : coopRun_.DrainEvents()) {
        switch (e.kind) {
            case Kind::PlayerJoined:
            case Kind::PlayerLeft:
                SetCampaignBanner(e.text);
                Log(LogLevel::Info, "coop: %s", e.text.c_str());
                break;
            case Kind::PlayerDowned:
                SetCampaignBanner(e.text);
                if (e.playerId == coopLocalId_) {
                    player.s.alive = true;
                    player.s.downed = true;
                    player.s.health = 0.0f;
                    player.s.move = game::MoveState::Downed;
                    player.s.stance = game::Stance::Prone;
                    bleedoutRemaining_ = coopRun_.cfg.bleedoutSec;
                    EmitSound(SoundEventType::Downed,
                              player.s.position, true, 0, 1.0f);
                }
                break;
            case Kind::PlayerRevived:
                SetCampaignBanner(e.text);
                if (e.playerId == coopLocalId_) {
                    player.s.alive = true;
                    player.Revive(coopRun_.cfg.reviveHealth);
                    player.s.move = game::MoveState::Idle;
                    campaignSpawnProtectionTimer_ =
                        kCampaignSpawnProtectionSec;
                    bleedoutRemaining_ = 0.0f;
                    EmitSound(SoundEventType::Revive,
                              player.s.position, true, 0, 1.0f);
                }
                break;
            case Kind::PlayerDied:
                SetCampaignBanner(e.text);
                if (e.playerId == coopLocalId_) {
                    player.s.alive = false;
                    player.s.downed = false;
                    player.s.health = 0.0f;
                    player.s.move = game::MoveState::Dead;
                    bleedoutRemaining_ = 0.0f;
                }
                break;
            case Kind::TeamWiped: {
                // World rollback, like the solo checkpoint respawn:
                // leftover bots/entities despawn, checkpoint
                // objective gets fresh guards/items.
                SetCampaignBanner(e.text, 4.5f);
                DespawnCampaignBots();
                ResetCampaignAggro();
                campaignEscort_.active = false;
                campaignDefendActive_ = false;
                SyncCampaignMirror();
                if (const game::ObjectiveDef* cur =
                        campaignRun_.currentObjective()) {
                    ClearCampaignItems(cur->id);
                    SpawnCampaignObjectiveEntities(
                        campaignRun_.objectiveIndex());
                }
                Log(LogLevel::Info, "coop: %s", e.text.c_str());
                break;
            }
            case Kind::PlayerRespawned:
                if (e.playerId == coopLocalId_) {
                    const game::ObjectiveDef* cur =
                        campaignRun_.currentObjective();
                    Vec3 at =
                        CampaignSafeRespawnPos(e.position, cur);
                    ResetCampaignAggro();
                    player.Spawn(at, cur ? YawOf(cur->position - at)
                                         : player.s.yawDeg);
                    player.s.entity = 1;
                    player.s.health =
                        player.cfg.maxHealth *
                        campaignRun_.params().checkpointHealFrac;
                    campaignSpawnProtectionTimer_ =
                        kCampaignSpawnProtectionSec;
                    bleedoutRemaining_ = 0.0f;
                    adsBlend_ = 0.0f;
                    inventoryOpen_ = false;
                    CancelConsumableUse();
                    throwableMode_ = false;
                    SetCampaignBanner(e.text);
                }
                break;
            case Kind::ObjectiveStarted:
                SyncCampaignMirror();
                SpawnCampaignObjectiveEntities(e.objectiveIndex);
                SetCampaignBanner(e.text);
                Log(LogLevel::Info, "coop: objective %d - %s",
                    e.objectiveIndex + 1, e.text.c_str());
                break;
            case Kind::ObjectiveCompleted:
                SetCampaignBanner(e.text);
                DespawnCampaignBots();
                campaignEscort_.active = false;
                campaignDefendActive_ = false;
                break;
            case Kind::OptionalCompleted:
                SetCampaignBanner(e.text);
                EmitSound(SoundEventType::Pickup, player.s.position,
                          true, 0, 1.0f, 1.3f);
                break;
            case Kind::CheckpointReached:
                SetCampaignBanner("CHECKPOINT REACHED");
                EmitSound(SoundEventType::Pickup, player.s.position,
                          true, 0, 0.9f, 1.1f);
                break;
            case Kind::WaveStarted:
                SetCampaignBanner(e.text + " INCOMING");
                EmitSound(SoundEventType::ZoneWarning,
                          player.s.position, true, 0, 0.8f, 1.2f);
                break;
            case Kind::WaveCleared:
                SetCampaignBanner(e.text);
                break;
            case Kind::SpawnBatch: {
                const size_t before = bots_.size();
                SpawnCampaignBots(e.spawnCount, e.spawnElites,
                                  CampaignGroundSnap(e.position),
                                  20.0f, 34.0f);
                // Party-size health scaling on the new bodies.
                const float healthMul =
                    coopRun_.EnemyScale().healthMul;
                for (size_t i = before; i < bots_.size(); ++i) {
                    bots_[i].maxHealth *= healthMul;
                    bots_[i].health = bots_[i].maxHealth;
                }
                break;
            }
            case Kind::Banner:
                if (!e.text.empty()) SetCampaignBanner(e.text, 2.5f);
                break;
            case Kind::MissionComplete:
            case Kind::MissionFailed:
                SyncCampaignMirror();
                FinishCampaignOutcome();
                break;
        }
    }
}

std::vector<std::string> MapSession::CoopHudLines() const {
    if (coopActive_) return coopRun_.HudLines(coopLocalId_);
    std::vector<std::string> lines;
    if (coopMirrorActive_) {
        lines.push_back(coopMirror_.HudLine());
        for (const auto& row : coopMirror_.players) {
            char buf[160];
            std::snprintf(buf, sizeof(buf),
                          "%d %s - %s %.0f HP, %d kills, %d revives",
                          row.slot + 1, row.name.c_str(),
                          row.connected
                              ? game::CoopPlayerStateName(row.state)
                              : "disconnected",
                          double(row.health), row.kills, row.revives);
            lines.push_back(buf);
        }
        if (!coopMirror_.banner.empty())
            lines.push_back(coopMirror_.banner);
    }
    return lines;
}

// ---- horde host (game/horde.h) ------------------------------------
// HordeRun owns waves/score/shop; this layer owns bodies: wave
// bots (campaign-hostile AI, kind-scaled health/damage), the local
// player's downed/dead/respawn states, and shop purchases applied
// to the local loadout. LAN joiners buy/ready through mode
// actions validated by HordeRun on the host.

bool MapSession::StartHorde(uint32_t localId) {
    if (!loaded()) return false;
    bots_.clear();
    loot_.clear();
    br_ = game::BattleRoyale{};
    br_.AddPlayer(0, match.playerName, 0);
    br_.phase = game::MatchPhase::Playing;
    br_.zone.s.radius = br_.zone.s.targetRadius = 1e6f;
    br_.zone.s.damagePerSec = 0.0f;
    match.zoneEnabled = false;
    match.airdropsEnabled = false;
    airdrops_.cfg.enabled = false;
    airdrops_.Clear();
    mode_ = game::ModeMatch{};
    training_.cfg.enabled = false;
    campaignActive_ = false;
    coopActive_ = false;
    postMatch_.Reset();
    spectate_.Stop();
    matchStarted_ = true;
    matchOver_ = false;
    placement_ = 0;
    kills_ = 0;
    squad_.Reset();
    squad_.AddMember(0, match.playerName, game::MemberKind::Local, 0);
    SyncSquadState();
    hordeLocalId_ = localId;
    hordeShopCursor_ = 0;
    if (!hordeRun_.Start(localId, match.playerName,
                         player.s.position, match.hordeConfig))
        return false;
    hordeShotsBase_ = shotsFired_;
    hordeHitsBase_ = hitsLanded_;
    hordeActive_ = true;
    hordeMirrorActive_ = false;
    hordeAppliedStacks_.clear();
    hordeMirrorDamageMul_ = 1.0f;
    hordeMirrorSpeedMul_ = 1.0f;
    hordeMirrorReviveTokens_ = 0;
    player.cfg.healthRegenRate = 0.0f;
    ResetLoadout();
    consumables_.AddHeal(game::HealKind::Bandage, 2);
    HandleHordeEvents();
    Log(LogLevel::Info,
        "horde: endless waves, shop open %.0f s (arrows select, "
        "Enter buys, B ready), start cash %d",
        double(match.hordeConfig.firstShopSec),
        match.hordeConfig.startCurrency);
    RebuildHitboxes();
    return true;
}

bool MapSession::HordeJoin(uint32_t id, const std::string& name,
                           std::string* reason) {
    if (!hordeActive_) {
        if (reason) *reason = "no horde run";
        return false;
    }
    bool ok = hordeRun_.Join(id, name, reason);
    if (ok) HandleHordeEvents();
    return ok;
}

void MapSession::HordeLeave(uint32_t id) {
    if (!hordeActive_) return;
    hordeRun_.Leave(id);
    HandleHordeEvents();
}

game::HordeBuyResult MapSession::HordeBuy(const std::string& itemId) {
    return HordeBuyFor(hordeLocalId_, itemId);
}

game::HordeBuyResult MapSession::HordeBuyFor(
    uint32_t playerId, const std::string& itemId) {
    game::HordeBuyResult result = hordeRun_.Buy(playerId, itemId);
    HandleHordeEvents();
    if (!result.ok && playerId == hordeLocalId_)
        SetPickupMessage(result.reason, 2.0f);
    return result;
}

void MapSession::HordeReady() { HordeReadyFor(hordeLocalId_); }

void MapSession::HordeReadyFor(uint32_t playerId) {
    hordeRun_.SetReady(playerId, true);
    HandleHordeEvents();
}

bool MapSession::ApplyHordeSnapshotText(const std::string& text,
                                        uint32_t localId) {
    game::HordeSnapshot snap;
    if (!game::HordeRun::ParseSnapshot(text, snap)) return false;
    const bool first = !hordeMirrorActive_;
    hordeMirror_ = snap;
    hordeMirrorActive_ = true;
    if (first)
        Log(LogLevel::Info, "horde: joined host run - %s",
            snap.HudLine().c_str());
    // Own row: apply validated purchases to the local body.
    // The 1 Hz snapshot resend is deduped by the net layer, and
    // stack diffing makes re-applying the same snapshot a no-op
    // even when it is not.
    if (localId != 0)
        for (const auto& row : hordeMirror_.players)
            if (row.id == localId) {
                ApplyHordeMirrorPurchases(row);
                break;
            }
    return true;
}

void MapSession::ApplyHordeMirrorPurchases(
    const game::HordeSnapshot::Row& row) {
    hordeMirrorDamageMul_ = row.damageMul;
    hordeMirrorSpeedMul_ = row.speedMul;
    hordeMirrorReviveTokens_ = row.reviveTokens;
    const auto& catalog = game::HordeShopCatalog();
    if (hordeAppliedStacks_.size() != catalog.size())
        hordeAppliedStacks_.assign(catalog.size(), 0);
    for (size_t i = 0; i < catalog.size() && i < row.stacks.size();
         ++i) {
        int owned = std::max(0, row.stacks[i]);
        // Apply each not-yet-granted stack once. (Stacks never
        // decrease in a run; a lower count means a new run, and
        // StartMatch already reset the applied table.)
        while (hordeAppliedStacks_[i] < owned) {
            hordeAppliedStacks_[i] += 1;
            ApplyHordeItemToLocalBody(catalog[i], row.armorLevel,
                                      row.health);
            Log(LogLevel::Info,
                "horde: purchase applied locally: %s (x%d)",
                catalog[i].name.c_str(), hordeAppliedStacks_[i]);
        }
    }
}

void MapSession::TickHorde(const MapInput& input, float dt) {
    if (!hordeActive_) return;
    hordeBannerTimer_ = std::max(0.0f, hordeBannerTimer_ - dt);
    // Shop input: arrows/W-S select, Enter buys, B readies.
    if (hordeRun_.phase() == game::HordePhase::Shop &&
        !inventoryOpen_ && !editor_.active) {
        const int count = int(game::HordeShopCatalog().size());
        if (input.inventoryUp && !prevShopUp_)
            hordeShopCursor_ =
                (hordeShopCursor_ + count - 1) % count;
        if (input.inventoryDown && !prevShopDown_)
            hordeShopCursor_ = (hordeShopCursor_ + 1) % count;
        if (input.inventoryConfirm && !prevShopConfirm_)
            HordeBuy(game::HordeShopCatalog()
                         [size_t(hordeShopCursor_)]
                             .id);
        if (input.cycleFireMode && !prevShopReady_) HordeReady();
    }
    prevShopUp_ = input.inventoryUp;
    prevShopDown_ = input.inventoryDown;
    prevShopConfirm_ = input.inventoryConfirm;
    prevShopReady_ = input.cycleFireMode;
    std::vector<game::HordeFrame> frames;
    game::HordeFrame local;
    local.id = hordeLocalId_;
    local.position = player.s.position;
    local.health = player.s.health;
    local.reviveHeld = input.interact;
    local.speed =
        Vec3{player.s.velocity.x, player.s.velocity.y, 0}.Length();
    frames.push_back(local);
    for (const RemotePlayer& r : remotes_) {
        game::HordeFrame frame;
        frame.id = r.id;
        frame.position = r.position;
        frame.health = r.health;
        frame.reviveHeld = r.alive && !r.downed;
        frames.push_back(frame);
    }
    hordeRun_.Tick(dt, frames);
    if (shotsFired_ > hordeShotsBase_ ||
        hitsLanded_ > hordeHitsBase_) {
        hordeRun_.NotifyShots(hordeLocalId_,
                              int(shotsFired_ - hordeShotsBase_),
                              int(hitsLanded_ - hordeHitsBase_));
        hordeShotsBase_ = shotsFired_;
        hordeHitsBase_ = hitsLanded_;
    }
    HandleHordeEvents();
    if (const game::HordePlayer* me =
            hordeRun_.Player(hordeLocalId_))
        if (me->state == game::HordePlayerState::Downed)
            bleedoutRemaining_ = me->bleedoutRemaining;
}

void MapSession::SpawnHordeBots(const game::HordeEvent& ev) {
    // Spawn ring around the party centroid (alive players), far
    // enough to read as incoming, close enough to engage.
    Vec3 centre = player.s.position;
    int alive = 0;
    Vec3 sum{};
    for (const game::HordePlayer& p : hordeRun_.players())
        if (p.Alive()) { sum = sum + p.position; alive += 1; }
    if (alive > 0) centre = sum * (1.0f / float(alive));
    const game::HordeWavePlan& plan = hordeRun_.plan();
    for (int k = 0; k < game::kHordeEnemyKindCount; ++k) {
        const game::HordeEnemyKind kind = game::HordeEnemyKind(k);
        const game::HordeEnemyStats stats =
            game::HordeStatsFor(kind);
        for (int i = 0; i < ev.spawnCounts[k]; ++i) {
            Bot bot;
            bot.id = uint32_t(bots_.size() + 1);
            bot.entity = 100u + uint32_t(bots_.size());
            bot.name = game::HordeEnemyName(kind);
            bot.campaign = true; // hostile, never fights its wave
            bot.horde = true;
            bot.hordeKind = kind;
            bot.elite = stats.elite;
            bot.hordeDamageMul = stats.damageMul * plan.damageMul;
            bot.isSquadmate = false;
            bot.squadId = 1000 + int(bot.id); // dies outright
            bot.squadSlot = 0;
            bot.state = BotState::Combat;
            bot.targetId = 0;
            bot.lastKnownPlayer = centre;
            bot.skill = kind == game::HordeEnemyKind::Brute ||
                                kind == game::HordeEnemyKind::Elite
                            ? game::BotSkill::Veteran
                        : kind == game::HordeEnemyKind::Runner
                            ? game::BotSkill::Recruit
                            : game::BotSkill::Regular;
            bot.maxHealth =
                100.0f * stats.healthMul * plan.healthMul;
            bot.health = bot.maxHealth;
            const int vest = kind == game::HordeEnemyKind::Brute
                                 ? 3
                             : stats.elite ? 2 : 1;
            bot.gear.vest =
                game::MakeGear(game::GearSlot::Vest, vest);
            bot.gear.helmet = game::MakeGear(
                game::GearSlot::Helmet, stats.elite ? 2 : 0);
            bot.armor = bot.gear.TotalDurability();
            float ang = RandRange(0.0f, 2.0f * kPi);
            float ring = RandRange(24.0f, 38.0f);
            Vec3 at = centre + Vec3{std::cos(ang) * ring,
                                    std::sin(ang) * ring, 0};
            bot.position = CampaignGroundSnap(at);
            bot.yawDeg = YawOf(centre - bot.position);
            bot.moveTarget = centre;
            bot.reactionTimer =
                game::BotSkillPreset(bot.skill).reactionSec;
            bot.weapon.Init(&MapWeaponDef(
                                kind == game::HordeEnemyKind::Spitter
                                    ? 2
                                    : 0),
                            999);
            bot.walkPhase = RandRange(0.0f, 6.28f);
            bot.look = engine::lobby::lookForSeed(
                match.seed + bot.id * 101u + 7u);
            bot.emoteCooldown = 1e9f;
            br_.AddPlayer(bot.id, bot.name, bot.squadId);
            bots_.push_back(std::move(bot));
        }
    }
    if (ev.SpawnTotal() > 0) RebuildHitboxes();
}

void MapSession::ApplyHordeItemToLocalBody(
    const game::HordeShopItem& item, int armorLevel,
    float healthAfter) {
    switch (item.kind) {
        case game::HordeShopKind::Heal:
            // Host already validated + clamped; never resurrect.
            if (player.s.alive && !player.s.downed)
                player.s.health =
                    Clamp(healthAfter, 1.0f, 100.0f);
            break;
        case game::HordeShopKind::Medkit:
            consumables_.AddHeal(game::HealKind::Medkit, 1);
            break;
        case game::HordeShopKind::Ammo:
            for (int i = 0; i < kWeaponSlots; ++i)
                weapons_[i].reserve += int(item.amount);
            break;
        case game::HordeShopKind::Armor: {
            const int level = std::clamp(armorLevel, 1, 3);
            playerGear_.vest =
                game::MakeGear(game::GearSlot::Vest, level);
            playerGear_.helmet =
                game::MakeGear(game::GearSlot::Helmet, level);
            break;
        }
        case game::HordeShopKind::Weapon:
            if (item.catalogId >= 0 &&
                item.catalogId < MapWeaponCatalogCount()) {
                weaponIds_[weaponIndex_] = item.catalogId;
                weapons_[weaponIndex_].Init(
                    &MapCatalogWeaponDef(item.catalogId),
                    MapCatalogReserveAmmo(item.catalogId));
                drawTimer_ = weapons_[weaponIndex_].def->drawTime;
            }
            break;
        case game::HordeShopKind::Grenade:
            consumables_.AddThrowable(game::ThrowableKind::Frag,
                                      int(item.amount));
            break;
        case game::HordeShopKind::DamageUp:
        case game::HordeShopKind::SpeedUp:
        case game::HordeShopKind::ReviveToken:
            break; // multipliers/tokens: HordeRun / mirror row
    }
    SetPickupMessage("BOUGHT " + item.name, 2.0f);
    EmitSound(SoundEventType::Pickup, player.s.position, true, 0,
              1.0f, 1.2f);
}

void MapSession::ApplyHordePurchase(uint32_t playerId,
                                    const std::string& itemId) {
    const game::HordeShopItem* item =
        game::FindHordeShopItem(itemId);
    if (!item) return;
    if (playerId != hordeLocalId_) {
        // Joiner purchase: currency/stacks live in HordeRun on
        // the host; the snapshot shop segment carries the new
        // stack count and the joiner's client applies the body
        // effect locally (ApplyHordeMirrorPurchases). Log here.
        Log(LogLevel::Info, "horde: player %u bought %s", playerId,
            item->name.c_str());
        return;
    }
    const game::HordePlayer* me = hordeRun_.Player(hordeLocalId_);
    ApplyHordeItemToLocalBody(*item, me ? me->armorLevel : 1,
                              me ? me->health : player.s.health);
}

void MapSession::HandleHordeEvents() {
    using Kind = game::HordeEvent::Kind;
    auto banner = [&](const std::string& text, float sec = 3.5f) {
        hordeBanner_ = text;
        hordeBannerTimer_ = sec;
    };
    for (const game::HordeEvent& e : hordeRun_.DrainEvents()) {
        switch (e.kind) {
            case Kind::ShopOpened:
                banner(e.text, 4.0f);
                Log(LogLevel::Info, "horde: %s", e.text.c_str());
                break;
            case Kind::WaveStarted:
                banner(e.text, 4.0f);
                EmitSound(SoundEventType::ZoneWarning,
                          player.s.position, true, 0, 0.8f, 1.2f);
                Log(LogLevel::Info, "horde: %s", e.text.c_str());
                break;
            case Kind::SpawnBatch:
                SpawnHordeBots(e);
                break;
            case Kind::WaveCleared:
                banner(e.text, 4.0f);
                EmitSound(SoundEventType::Pickup, player.s.position,
                          true, 0, 1.0f, 1.3f);
                Log(LogLevel::Info, "horde: %s", e.text.c_str());
                break;
            case Kind::Purchase:
                ApplyHordePurchase(e.playerId, e.itemId);
                break;
            case Kind::PlayerJoined:
            case Kind::PlayerLeft:
                banner(e.text);
                Log(LogLevel::Info, "horde: %s", e.text.c_str());
                break;
            case Kind::PlayerDowned:
                banner(e.text);
                if (e.playerId == hordeLocalId_) {
                    player.s.alive = true;
                    player.s.downed = true;
                    player.s.health = 0.0f;
                    player.s.move = game::MoveState::Downed;
                    player.s.stance = game::Stance::Prone;
                    bleedoutRemaining_ = hordeRun_.cfg.bleedoutSec;
                    EmitSound(SoundEventType::Downed,
                              player.s.position, true, 0, 1.0f);
                }
                break;
            case Kind::PlayerRevived:
                banner(e.text);
                if (e.playerId == hordeLocalId_) {
                    player.s.alive = true;
                    player.Revive(hordeRun_.cfg.reviveHealth);
                    player.s.move = game::MoveState::Idle;
                    bleedoutRemaining_ = 0.0f;
                    EmitSound(SoundEventType::Revive,
                              player.s.position, true, 0, 1.0f);
                }
                break;
            case Kind::PlayerDied:
                banner(e.text);
                if (e.playerId == hordeLocalId_) {
                    player.s.alive = false;
                    player.s.downed = false;
                    player.s.health = 0.0f;
                    player.s.move = game::MoveState::Dead;
                    bleedoutRemaining_ = 0.0f;
                }
                break;
            case Kind::PlayerRespawned:
                banner(e.text);
                if (e.playerId == hordeLocalId_) {
                    // Back for the shop at half health, in place.
                    player.s.alive = true;
                    player.s.downed = false;
                    player.s.health = 50.0f;
                    player.s.move = game::MoveState::Idle;
                    bleedoutRemaining_ = 0.0f;
                }
                break;
            case Kind::Banner:
                if (!e.text.empty()) banner(e.text, 2.5f);
                break;
            case Kind::GameOver:
                banner(e.text, 8.0f);
                matchOver_ = true;
                placement_ = 1;
                Log(LogLevel::Info, "horde: %s\n%s", e.text.c_str(),
                    hordeRun_.ResultsText().c_str());
                break;
        }
    }
}

std::vector<std::string> MapSession::HordeHudLines() const {
    if (hordeActive_) {
        std::vector<std::string> lines =
            hordeRun_.HudLines(hordeLocalId_);
        if (hordeRun_.phase() == game::HordePhase::Shop &&
            hordeShopCursor_ >= 0) {
            // Mark the selected shop row (lines: HUD + party +
            // shop listing; shop rows start after the SHOP line).
            int shopRow = -1;
            for (size_t i = 0; i < lines.size(); ++i)
                if (lines[i].rfind("SHOP -", 0) == 0) {
                    shopRow = int(i) + 1 + hordeShopCursor_;
                    break;
                }
            if (shopRow >= 0 && shopRow < int(lines.size()))
                lines[size_t(shopRow)] =
                    "> " + lines[size_t(shopRow)] +
                    "  [Enter buy, B ready]";
        }
        return lines;
    }
    std::vector<std::string> lines;
    if (hordeMirrorActive_) {
        lines.push_back(hordeMirror_.HudLine());
        for (const auto& row : hordeMirror_.players) {
            char buf[160];
            std::snprintf(buf, sizeof(buf),
                          "%d %s - %.0f HP, %d score, %d cash, "
                          "%d kills%s",
                          row.slot + 1, row.name.c_str(),
                          double(row.health), row.score,
                          row.currency, row.kills,
                          row.ready ? " [READY]" : "");
            lines.push_back(buf);
        }
        if (hordeMirror_.phase == game::HordePhase::Shop)
            lines.push_back(
                "SHOP OPEN - host validates buys (mode actions)");
        if (!hordeMirror_.banner.empty())
            lines.push_back(hordeMirror_.banner);
    }
    return lines;
}


void MapSession::RebuildHitboxes() {
    map.world.ClearDynamicCapsules();
    // Driver is inside the buggy hitbox; plane rider is not a target.
    if (player.s.alive && !Driving() && !Flying() &&
        !drop_.InPlane()) {
        physics::DynamicCapsule c;
        c.body = player.s.Capsule(player.cfg);
        c.head = {player.s.position + Vec3{0, 0, player.s.height - 0.20f},
                  player.s.position + Vec3{0, 0, player.s.height - 0.10f},
                  0.21f};
        c.hasHead = player.s.stance == game::Stance::Stand;
        c.entity = player.s.entity;
        c.headDamageScale = MapWeaponDef(0).headshotScale;
        map.world.AddDynamicCapsule(c);
    }
    for (const RemotePlayer& r : remotes_) {
        if (!r.alive) continue;
        physics::DynamicCapsule c;
        if (r.downed) { // prone crawl capsule
            c.body = {r.position + Vec3{0, 0, 0.30f},
                      r.position + Vec3{0, 0, 0.45f}, 0.35f};
            c.hasHead = false;
        } else {
            c.body = {r.position + Vec3{0, 0, 0.35f},
                      r.position + Vec3{0, 0, 1.43f}, 0.35f};
            c.head = {r.position + Vec3{0, 0, 1.58f},
                      r.position + Vec3{0, 0, 1.68f}, 0.21f};
            c.hasHead = true;
        }
        c.entity = 10000u + r.id;
        c.headDamageScale = MapWeaponDef(0).headshotScale;
        map.world.AddDynamicCapsule(c);
    }
    // Replicated bot bodies (joiner): shootable, entity
    // 30000+wireId; hits forward to the host (ApplyHit).
    for (const RemoteBot& rb : remoteBots_) {
        if (!rb.alive) continue;
        physics::DynamicCapsule c;
        if (rb.downed) {
            c.body = {rb.position + Vec3{0, 0, 0.30f},
                      rb.position + Vec3{0, 0, 0.45f}, 0.35f};
            c.hasHead = false;
        } else {
            c.body = {rb.position + Vec3{0, 0, 0.35f},
                      rb.position + Vec3{0, 0, 1.43f}, 0.35f};
            c.head = {rb.position + Vec3{0, 0, 1.58f},
                      rb.position + Vec3{0, 0, 1.68f}, 0.21f};
            c.hasHead = true;
        }
        c.entity = 30000u + rb.id;
        c.headDamageScale = MapWeaponDef(0).headshotScale;
        map.world.AddDynamicCapsule(c);
    }
    for (const Bot& bot : bots_) {
        if (!bot.alive) continue;
        physics::DynamicCapsule c;
        if (bot.downed) {
            c.body = {bot.position + Vec3{0, 0, 0.30f},
                      bot.position + Vec3{0, 0, 0.45f}, 0.35f};
            c.hasHead = false;
        } else {
            c.body = bot.BodyCapsule();
            c.head = bot.HeadCapsule();
            c.hasHead = true;
        }
        c.entity = bot.entity;
        c.headDamageScale = MapWeaponDef(0).headshotScale;
        map.world.AddDynamicCapsule(c);
    }
    // Campaign escort / defend point capsules (hostile fire only;
    // ApplyHit ignores the player's rounds into them).
    if (campaignActive_ && campaignEscort_.active) {
        physics::DynamicCapsule c;
        const float r = campaignEscort_.vehicle ? 1.05f : 0.35f;
        const float top = campaignEscort_.vehicle ? 1.55f : 1.43f;
        c.body = {campaignEscort_.position + Vec3{0, 0, 0.35f},
                  campaignEscort_.position + Vec3{0, 0, top}, r};
        c.hasHead = false;
        c.entity = kCampaignEscortEntity;
        map.world.AddDynamicCapsule(c);
    }
    if (campaignActive_ && campaignDefendActive_) {
        physics::DynamicCapsule c;
        c.body = {campaignDefendPos_ + Vec3{0, 0, 0.30f},
                  campaignDefendPos_ + Vec3{0, 0, 1.60f}, 0.85f};
        c.hasHead = false;
        c.entity = kCampaignDefendEntity;
        map.world.AddDynamicCapsule(c);
    }
    // Aim-trainer targets (entity 200000+index): body capsule +
    // bullseye head capsule at headshot scale. Pop-ups only
    // register nearPtr full raise (TrainingTarget::Active).
    for (const game::TrainingTarget& target : training_.Targets()) {
        if (!target.Active()) continue;
        physics::DynamicCapsule c;
        c.body = {target.BodyBottom(), target.BodyTop(),
                  target.radius};
        c.head = {target.Bullseye() + Vec3{0, 0, -0.08f},
                  target.Bullseye() + Vec3{0, 0, 0.08f}, 0.17f};
        c.hasHead = true;
        c.entity = target.Entity();
        c.headDamageScale = MapWeaponDef(0).headshotScale;
        map.world.AddDynamicCapsule(c);
    }
    // Buggies are cover + targets (entity 50000+index), boats
    // 51000+, aircraft 52000+ (shootable hulls, damage states).
    for (size_t i = 0; i < vehicles_.size(); ++i) {
        const game::Vehicle& v = vehicles_[i];
        physics::DynamicCapsule c;
        c.body = {v.LocalToWorld({-1.05f, 0, 0.10f}),
                  v.LocalToWorld({1.05f, 0, 0.10f}), 0.88f};
        c.hasHead = false;
        c.entity = 50000u + (uint32_t)i;
        map.world.AddDynamicCapsule(c);
    }
    for (size_t i = 0; i < boats_.size(); ++i) {
        const game::Boat& b = boats_[i];
        physics::DynamicCapsule c;
        c.body = {b.LocalToWorld({-2.2f, 0, 0.25f}),
                  b.LocalToWorld({2.2f, 0, 0.25f}), 1.05f};
        c.hasHead = false;
        c.entity = 51000u + (uint32_t)i;
        map.world.AddDynamicCapsule(c);
    }
    for (size_t i = 0; i < aircraft_.size(); ++i) {
        const game::Aircraft& a = aircraft_[i];
        physics::DynamicCapsule c;
        const float half = a.kind == game::AircraftKind::Helicopter
                               ? 2.6f
                               : 3.0f;
        c.body = {a.LocalToWorld({-half, 0, 0}),
                  a.LocalToWorld({half, 0, 0}), 1.25f};
        c.hasHead = false;
        c.entity = 52000u + (uint32_t)i;
        map.world.AddDynamicCapsule(c);
    }
}

void MapSession::ApplyHit(const physics::Hit& hit, float damage,
                          uint32_t owner) {
    // Bot difficulty: damage dealt scales with the shooter's
    // skill preset (Regular = the old flat 0.55x).
    if (owner >= 100 && owner < 10000u &&
        owner - 100 < bots_.size()) {
        damage *= game::BotSkillPreset(bots_[owner - 100].skill)
                      .damageScale;
        if (bots_[owner - 100].campaign && campaignActive_)
            damage *= campaignRun_.params().enemyDamageMul *
                      (coopActive_ ? coopRun_.EnemyScale().damageMul
                                   : 1.0f);
        if (bots_[owner - 100].horde && hordeActive_)
            damage *= bots_[owner - 100].hordeDamageMul;
    }
    AddImpact(hit, damage);
    const bool localHit = owner == player.s.entity;
    // Aim-trainer target: score it, pop a damage number, done.
    // (Checked before vehicles: target ids sit above 50000.)
    if (hit.entity >= game::kTrainingEntityBase &&
        hit.entity < 900000u) {
        if (localHit) {
            const game::TrainingTarget* target =
                training_.ByEntity(hit.entity);
            const bool willKill =
                target && damage >= target->health;
            auto result = training_.OnHit(hit.entity, damage,
                                          hit.bone == 1);
            if (result.hit) {
                EmitSound(SoundEventType::Hitmarker, hit.point,
                          true, CurrentWeaponId(), 0.9f,
                          hit.bone == 1 ? 1.25f : 1.0f);
                damageNumbers_.Add(hit.point, damage,
                                   hit.bone == 1, willKill,
                                   hit.entity);
                if (result.killed)
                    SetPickupMessage(
                        "TARGET DOWN +" +
                            std::to_string(result.scoreGained) +
                            "  SCORE " +
                            std::to_string(training_.stats.score),
                        1.6f);
            }
        }
        return;
    }
    // Local round into world geometry on the range breaks the
    // streak (projectile misses land here; hitscan in TickWeapons).
    if (localHit && training_.Enabled() && hit.entity == 0)
        training_.RecordMiss();
    // Floating damage number for local character/vehicle hits.
    // Kill prediction for bots uses health+armor vs this round.
    if (localHit && hit.entity >= 100 && hit.entity < 900000u) {
        bool willKill = false;
        if (hit.entity >= 100 && hit.entity < 10000u &&
            hit.entity - 100 < bots_.size()) {
            const Bot& victim = bots_[hit.entity - 100];
            willKill = victim.alive && !victim.downed &&
                       damage >= victim.health + victim.armor;
        }
        damageNumbers_.Add(hit.point, damage, hit.bone == 1,
                           willKill, hit.entity);
    }
    // Replicated bot (joiner): hitmarker locally, damage to the
    // host which owns the real bot (health/death come back in
    // snapshots). Send unscaled round damage: the host applies
    // horde DamageUp stacks authoritatively.
    if (owner == player.s.entity && hit.entity >= 30000u &&
        hit.entity < 50000u) {
        EmitSound(SoundEventType::Hitmarker, hit.point, true,
                  CurrentWeaponId(),
                  0.9f, hit.bone == 1 ? 1.25f : 1.0f);
        StatsFor(0).damageDealt += damage;
        if (onRemoteBotHit)
            onRemoteBotHit(hit.entity - 30000u, damage,
                           hit.bone == 1,
                           uint16_t(CurrentWeaponId()));
        return;
    }
    if (owner == player.s.entity && hit.entity >= 10000u &&
        hit.entity < 30000u) {
        EmitSound(SoundEventType::Hitmarker, hit.point, true,
                  CurrentWeaponId(),
                  0.9f, hit.bone == 1 ? 1.25f : 1.0f);
        StatsFor(0).damageDealt += damage;
        if (onRemoteHit) onRemoteHit(hit.entity - 10000u, damage);
        return;
    }
    // Host bot round into a LAN joiner: forward to the server
    // body (bots can hurt joiners, not just the host player).
    if (owner >= 100 && owner < 10000u &&
        hit.entity >= 10000u && hit.entity < 30000u) {
        if (onRemoteHit) onRemoteHit(hit.entity - 10000u, damage);
        return;
    }
    if (owner == player.s.entity && hit.entity >= 100 &&
        hit.entity < 900000u)
        EmitSound(SoundEventType::Hitmarker, hit.point, true,
                  CurrentWeaponId(),
                  0.9f, hit.bone == 1 ? 1.25f : 1.0f); // headshot tick higher
    // Weapon name for the death recap / stats: local gun, bot gun.
    const char* weaponName = "";
    if (owner == player.s.entity)
        weaponName = CurrentWeapon().def->name.c_str();
    else if (owner >= 100 && owner - 100 < bots_.size() &&
             bots_[owner - 100].weapon.def)
        weaponName = bots_[owner - 100].weapon.def->name.c_str();
    const bool headshot = hit.bone == 1;
    if (hit.entity == player.s.entity) {
        DamagePlayer(damage, owner >= 100 ? owner - 99 : 0, "shot",
                     weaponName, headshot);
        return;
    }
    // Campaign escort / defend point: hostile fire damages them,
    // the player's own rounds are friendly-fire-safe.
    if (campaignActive_ &&
        (hit.entity == kCampaignEscortEntity ||
         hit.entity == kCampaignDefendEntity)) {
        if (owner >= 100 && owner < 10000u &&
            owner - 100 < bots_.size() &&
            bots_[owner - 100].campaign) {
            if (hit.entity == kCampaignEscortEntity)
                campaignRun_.DamageEscort(damage);
            else
                campaignRun_.DamageDefendPoint(damage);
        }
        return;
    }
    if (hit.entity >= 900000u) return; // editor prop/building: world
    if (hit.entity >= 50000u) {
        bool hitHull = false;
        if (hit.entity >= 52000u) {
            size_t idx = hit.entity - 52000u;
            if (idx < aircraft_.size()) {
                aircraft_[idx].ApplyDamage(damage);
                hitHull = true;
            }
        } else if (hit.entity >= 51000u) {
            size_t idx = hit.entity - 51000u;
            if (idx < boats_.size()) {
                boats_[idx].ApplyDamage(damage);
                hitHull = true;
            }
        } else {
            size_t idx = hit.entity - 50000u;
            if (idx < vehicles_.size()) {
                vehicles_[idx].ApplyDamage(damage);
                hitHull = true;
            }
        }
        if (hitHull && owner == player.s.entity)
            EmitSound(SoundEventType::Hitmarker, hit.point, true,
                      CurrentWeaponId(), 0.7f, 0.8f);
        return;
    }
    if (hit.entity >= 100 && hit.entity < 10000u) {
        size_t idx = hit.entity - 100;
        if (idx < bots_.size())
            DamageBot(bots_[idx], damage,
                      owner == player.s.entity ? 0 : owner - 99,
                      weaponName, headshot);
    }
}

Bot* MapSession::BotById(uint32_t id) {
    if (id >= 1 && id <= bots_.size() && bots_[id - 1].id == id)
        return &bots_[id - 1];
    for (Bot& bot : bots_)
        if (bot.id == id) return &bot;
    return nullptr;
}

bool MapSession::HasLivingSquadmate() const {
    for (const Bot& bot : bots_)
        if (bot.isSquadmate && bot.alive && !bot.downed) return true;
    if (lanSquadActive_)
        for (const RemotePlayer& r : remotes_)
            if (r.squadId == lanSquadId_ && r.alive && !r.downed)
                return true;
    return false;
}

void MapSession::DownPlayer(uint32_t attackerId, const char* cause) {
    if (Driving()) {
        vehicles_[(size_t)drivingIndex_].occupied = false;
        drivingIndex_ = -1;
    }
    if (Boating()) {
        boats_[(size_t)boatingIndex_].occupied = false;
        boatingIndex_ = -1;
    }
    if (Flying()) {
        aircraft_[(size_t)flyingIndex_].occupied = false;
        flyingIndex_ = -1;
    }
    CancelRepair();
    drop_.Cancel();
    player.s.health = 0.0f;
    player.s.downed = true;
    player.s.move = game::MoveState::Downed;
    player.s.stance = game::Stance::Prone;
    bleedoutRemaining_ = squad_.cfg.bleedoutSec;
    downedById_ = attackerId;
    adsBlend_ = 0.0f;
    CancelConsumableUse();
    throwableMode_ = false;
    inventoryOpen_ = false;
    playerEmote_.stop();
    EmitSound(SoundEventType::Downed, player.s.position, true, 0,
              1.0f);
    killFeed_ = "YOU ARE DOWNED - SQUAD CAN REVIVE";
    killFeedTimer_ = 4.0f;
    if (attackerId != 0xFFFFFFFFu) StatsFor(attackerId).downs++;
    replay_.AddEvent({matchTime_, game::ReplayEventKind::Downed,
                      attackerId, 0, player.s.position, 0.0f, false});
    Log(LogLevel::Info, "match: player downed (%s), bleedout %.0f s",
        cause, double(bleedoutRemaining_));
    SyncSquadState();
}

void MapSession::DownBot(Bot& bot, uint32_t attackerId) {
    bot.health = 0.0f;
    bot.downed = true;
    bot.state = BotState::Downed;
    bot.bleedoutRemaining = squad_.cfg.bleedoutSec;
    bot.downedById = attackerId;
    bot.velocity = {};
    bot.burstTimer = 0.0f;
    bot.emote.stop();
    EmitSound(SoundEventType::Downed, bot.position, false, 0, 0.9f);
    if (bot.isSquadmate) {
        killFeed_ = bot.name + " DOWNED - HOLD E TO REVIVE";
        killFeedTimer_ = 4.0f;
    }
    if (attackerId != 0xFFFFFFFFu) StatsFor(attackerId).downs++;
    replay_.AddEvent({matchTime_, game::ReplayEventKind::Downed,
                      attackerId, bot.id, bot.position, 0.0f, false});
    Log(LogLevel::Info, "match: %s downed (squad %d)",
        bot.name.c_str(), bot.squadId);
    SyncSquadState();
}

void MapSession::ReviveBot(Bot& bot) {
    bot.downed = false;
    bot.health = squad_.cfg.reviveHealth;
    bot.bleedoutRemaining = 0.0f;
    bot.state = bot.isSquadmate ? BotState::Follow : BotState::Patrol;
    bot.reviveTargetId = 0xFFFFFFFFu;
    bot.reviveProgress = 0.0f;
    EmitSound(SoundEventType::Revive, bot.position, false, 0, 0.9f);
    if (bot.isSquadmate) {
        killFeed_ = bot.name + " REVIVED";
        killFeedTimer_ = 3.0f;
    }
    Log(LogLevel::Info, "match: %s revived", bot.name.c_str());
    SyncSquadState();
}

void MapSession::DamagePlayer(float damage, uint32_t attackerId,
                              const char* cause, const char* weapon,
                              bool headshot, float gearBypass01) {
    if (!player.s.alive || damage <= 0.0f) return;
    // Campaign spawn protection: hostile damage ignored for 3 s
    // after a checkpoint respawn / revive (world/zone ticks,
    // attacker 0xFFFFFFFF, still apply).
    if (campaignActive_ && campaignSpawnProtectionTimer_ > 0.0f &&
        attackerId != 0xFFFFFFFFu)
        return;
    if (mode_.Active() && !mode_.CanDamage(attackerId, 0)) return;
    {
        std::string w = weapon && weapon[0] ? weapon
                        : attackerId == 0xFFFFFFFFu
                            ? (std::string(cause) == "zone" ? "ZONE"
                                                            : "WORLD")
                            : "AR-416";
        RecordDamage(attackerId, 0, damage, w, headshot);
    }
    if (player.s.downed) {
        // Finishing damage shortens the bleedout clock.
        bleedoutRemaining_ -= damage * 0.4f;
        if (attackerId != 0xFFFFFFFFu)
            EmitSound(SoundEventType::Hurt, player.s.position, true,
                      0, 0.9f, RandRange(0.95f, 1.05f));
        if (bleedoutRemaining_ <= 0.0f)
            KillPlayer(attackerId, cause);
        return;
    }
    // Vest/helmet routing (headshot -> helmet). Getting hit also
    // interrupts a heal channel only when it really hurts; small
    // zone/fire ticks do not (they have their own bypass rules).
    game::DamageResult routed =
        playerGear_.ApplyDamage(damage, headshot, gearBypass01);
    if (routed.brokePiece)
        SetPickupMessage(
            playerGear_.Piece(routed.hitSlot).Label() + " - REPLACE IT",
            2.5f);
    if (useChannel_.active && routed.healthDamage >= 12.0f)
        CancelConsumableUse("hit");
    if (repairChannel_.active && routed.healthDamage >= 8.0f)
        CancelRepair("hit");
    player.ApplyDamage(routed.healthDamage);
    if (attackerId != 0xFFFFFFFFu) // zone ticks warn separately
        EmitSound(SoundEventType::Hurt, player.s.position, true, 0, 0.9f,
                  RandRange(0.95f, 1.05f));
    if (player.s.health <= 0.0f) {
        if (mode_.Active() &&
            mode_.kind == game::ModeKind::Infection &&
            !mode_.IsInfected(0)) {
            // Survivor death converts, whoever dealt it.
            ConvertPlayerToInfected(attackerId);
        } else if (mode_.Active() || campaignActive_ ||
                   hordeActive_) {
            KillPlayer(attackerId, cause); // mode rules decide
        } else if (HasLivingSquadmate()) {
            DownPlayer(attackerId, cause);
        } else {
            KillPlayer(attackerId, cause);
        }
    }
}

void MapSession::DamageBot(Bot& bot, float damage, uint32_t attackerId,
                           const char* weapon, bool headshot) {
    if (!bot.alive || damage <= 0.0f) return;
    // Horde shop DamageUp stacks: local player, or the joiner
    // who fired (authoritative here on the host; the joiner
    // sends unscaled round damage in its BotHit).
    if (hordeActive_ && attackerId == 0) {
        if (const game::HordePlayer* hp =
                hordeRun_.Player(hordeLocalId_))
            damage *= hp->damageMul;
    } else if (hordeActive_ && IsRemoteAttacker(attackerId)) {
        if (const game::HordePlayer* hp = hordeRun_.Player(
                attackerId - kRemoteAttackerBase))
            damage *= hp->damageMul;
    }
    if (mode_.Active() && !mode_.CanDamage(attackerId, bot.id))
        return;
    RecordDamage(attackerId, bot.id, damage,
                 weapon && weapon[0] ? weapon
                 : attackerId == 0xFFFFFFFFu ? "ZONE"
                                             : "AR-416",
                 headshot);
    bot.hitFlash = 0.15f;
    bot.emote.stop(); // getting shot interrupts any emote
    if (bot.downed) {
        bot.bleedoutRemaining -= damage * 0.4f;
        if (bot.bleedoutRemaining <= 0.0f)
            KillBot(bot, attackerId, "finished");
        return;
    }
    const float bypass =
        (weapon && std::string(weapon) == "ZONE") ? 1.0f
        : (weapon && std::string(weapon) == "MOLOTOV") ? 0.5f
                                                       : 0.0f;
    game::DamageResult routed =
        bot.gear.ApplyDamage(damage, headshot, bypass);
    bot.armor = bot.gear.TotalDurability();
    bot.health -= routed.healthDamage;
    // Aggro only on enemies: friendly fire (same squad, incl. the
    // player shooting a squadmate) never turns a bot hostile.
    const int attackerSquad =
        attackerId == 0xFFFFFFFFu ? -1 : TeamOfId(attackerId);
    if (attackerId != 0xFFFFFFFFu && attackerSquad != bot.squadId) {
        bot.state = BotState::Combat;
        bot.spawnGraceTimer = 0.0f; // shot at: grace over
        bot.pauseTimer = 0.0f;
        bot.targetId = attackerId;
        bool attackerFound = false;
        bot.lastKnownPlayer =
            PositionForId(attackerId, &attackerFound);
        if (!attackerFound) bot.lastKnownPlayer = bot.position;
        bot.loseTimer = 0.0f;
        if (bot.reactionTimer <= 0.0f)
            bot.reactionTimer =
                game::BotSkillPreset(bot.skill).hurtReactionSec /
                (bot.campaign
                     ? std::max(0.1f,
                                campaignRun_.params().enemyReactionMul)
                     : 1.0f);
        // Taking fire interrupts an enemy-bot revive channel.
        bot.reviveTargetId = 0xFFFFFFFFu;
        bot.reviveProgress = 0.0f;
    }
    if (bot.health <= 0.0f) {
        if (mode_.Active() &&
            mode_.kind == game::ModeKind::Infection &&
            !bot.infected) {
            ConvertBotToInfected(bot, attackerId);
            return;
        }
        if (mode_.Active()) {
            KillBot(bot, attackerId,
                    weapon && std::string(weapon) == "KNIFE"
                        ? "knife"
                        : "shot");
            return;
        }
        // Downed (not dead) while a squadmate is still up.
        bool teammateUp = bot.isSquadmate
            ? (player.s.alive && !player.s.downed) ||
                  [&] {
                      for (const Bot& other : bots_)
                          if (other.isSquadmate && other.id != bot.id &&
                              other.alive && !other.downed)
                              return true;
                      return false;
                  }()
            : [&] {
                  for (const Bot& other : bots_)
                      if (other.squadId == bot.squadId &&
                          other.id != bot.id && other.alive &&
                          !other.downed)
                          return true;
                  return false;
              }();
        if (teammateUp)
            DownBot(bot, attackerId);
        else
            KillBot(bot, attackerId, "shot");
    }
}

void MapSession::KillBot(Bot& bot, uint32_t killerId, const char* cause) {
    if (!bot.alive) return;
    bot.alive = false;
    bot.downed = false;
    bot.bleedoutRemaining = 0.0f;
    bot.health = 0.0f;
    bot.emote.stop();
    EmitSound(SoundEventType::Death, bot.position, false, 0, 0.8f);
    bot.state = BotState::Dead;
    bot.deathTime = 0.0f;
    bot.velocity = {};
    int placed = br_.OnPlayerKilled(bot.id, killerId);
    if (mode_.Active()) {
        const bool melee = cause && (std::string(cause) == "knife" ||
                                     std::string(cause) == "melee" ||
                                     std::string(cause) == "infected");
        ProcessModeEvents(mode_.OnKill(killerId, bot.id, melee));
    }
    // Stats: kill credit, headshot/longest-kill from the last hit,
    // assists for other recent damagers.
    StatsFor(bot.id).alive = false;
    StatsFor(bot.id).survivalSec = matchTime_;
    if (killerId != 0xFFFFFFFFu) {
        auto& ks = StatsFor(killerId);
        ks.kills++;
        if (bot.id < lastHitByVictim_.size()) {
            const auto& lh = lastHitByVictim_[bot.id];
            if (lh.attacker == killerId &&
                matchTime_ - lh.t < 15.0f) {
                if (lh.headshot) ks.headshots++;
                ks.longestKillM =
                    std::max(ks.longestKillM, lh.distanceM);
            }
        }
        std::vector<uint32_t> assisted;
        for (const auto& e : damageLog_) {
            if (e.victim != bot.id || e.attacker == killerId ||
                e.attacker == 0xFFFFFFFFu ||
                matchTime_ - e.t > 10.0f)
                continue;
            if (std::find(assisted.begin(), assisted.end(),
                          e.attacker) == assisted.end()) {
                assisted.push_back(e.attacker);
                StatsFor(e.attacker).assists++;
            }
        }
    }
    replay_.AddEvent({matchTime_, game::ReplayEventKind::Death,
                      killerId, bot.id, bot.position, 0.0f, false});
    if (bot.campaign && campaignActive_) {
        const bool headshot =
            bot.id < lastHitByVictim_.size() &&
            lastHitByVictim_[bot.id].headshot &&
            matchTime_ - lastHitByVictim_[bot.id].t < 15.0f;
        if (coopActive_)
            coopRun_.NotifyKill(
                IsRemoteAttacker(killerId)
                    ? killerId - kRemoteAttackerBase
                    : coopLocalId_,
                headshot);
        else
            campaignRun_.NotifyKill(headshot);
    }
    if (bot.horde && hordeActive_) {
        const bool headshot =
            bot.id < lastHitByVictim_.size() &&
            lastHitByVictim_[bot.id].headshot &&
            matchTime_ - lastHitByVictim_[bot.id].t < 15.0f;
        // Local kills pay the local player, joiner kills pay
        // the joiner; bot-on-bot / zone kills still advance
        // the wave with no payout.
        hordeRun_.NotifyKill(
            killerId == 0
                ? hordeLocalId_
                : IsRemoteAttacker(killerId)
                      ? killerId - kRemoteAttackerBase
                      : 0,
            bot.hordeKind, headshot);
    }
    if (killerId == 0) {
        ++kills_;
        killFeed_ = "YOU KILLED " + bot.name;
        killFeedTimer_ = 3.5f;
    } else if (IsRemoteAttacker(killerId)) {
        killFeed_ = NameForId(killerId) + " KILLED " + bot.name;
        killFeedTimer_ = 3.5f;
    } else if (killerId != 0xFFFFFFFFu && killerId - 1 < bots_.size()) {
        killFeed_ = bots_[killerId - 1].name + " KILLED " + bot.name;
        killFeedTimer_ = 3.5f;
        // Winner emotes on the body (combat/zone cancels it);
        // never over a squadmate.
        Bot& killer = bots_[killerId - 1];
        if (!mode_.Active() && killer.alive &&
            killer.squadId != bot.squadId)
            killer.emote.play(engine::lobby::emoteForSeed(
                killer.id * 31u + match.seed));
    }
    Log(LogLevel::Info, "match: %s died (%s)%s, %d alive",
        bot.name.c_str(), cause,
        placed ? " - squad wiped" : "", br_.playersAlive);
    if (mode_.Active()) {
        FinishModeMatchIfEnded();
        return; // respawns instead of death loot
    }
    if (bot.horde && hordeActive_)
        return; // horde pays cash/score, not ground loot
    // Death loot: the bot's gun + ammo, its surviving gear, and a
    // roll of consumables (heal / throwable / drink).
    DropGroundWeapon(bot.position + Vec3{-0.7f, 0, 0}, 0,
                     bot.weapon.mag, 60);
    DropLoot(bot.position, LootKind::Ammo, 60);
    loot_.back().ammo = game::AmmoType::Medium;
    loot_.back().label = "AMMO 5.56";
    float roll = Rand01(this);
    if (roll < 0.35f)
        DropGroundHeal(bot.position + Vec3{0.7f, 0, 0},
                       game::HealKind::Bandage, 2);
    else if (roll < 0.55f)
        DropGroundHeal(bot.position + Vec3{0.7f, 0, 0},
                       game::HealKind::Medkit, 1);
    else if (roll < 0.75f)
        DropGroundThrowable(
            bot.position + Vec3{0.7f, 0, 0},
            game::ThrowableKind(int(Rand01(this) * 4.0f) % 4), 1);
    else if (roll < 0.85f)
        DropGroundHeal(bot.position + Vec3{0.7f, 0, 0},
                       game::HealKind::EnergyDrink, 1);
    // Worn gear drops if it still has life in it (better piece).
    const game::GearPiece& vest = bot.gear.vest;
    const game::GearPiece& helmet = bot.gear.helmet;
    const game::GearPiece* dropPiece = nullptr;
    if (vest.Protecting() && vest.durability > 10.0f) dropPiece = &vest;
    if (helmet.Protecting() && helmet.durability > 10.0f &&
        (!dropPiece || helmet.Score() > dropPiece->Score()))
        dropPiece = &helmet;
    if (dropPiece)
        DropGroundGear(bot.position + Vec3{0, 0.8f, 0}, *dropPiece);
}

void MapSession::KillPlayer(uint32_t killerId, const char* cause) {
    if (!player.s.alive) return;
    if (Driving()) {
        vehicles_[(size_t)drivingIndex_].occupied = false;
        drivingIndex_ = -1;
    }
    if (Boating()) {
        boats_[(size_t)boatingIndex_].occupied = false;
        boatingIndex_ = -1;
    }
    if (Flying()) {
        aircraft_[(size_t)flyingIndex_].occupied = false;
        flyingIndex_ = -1;
    }
    CancelRepair();
    drop_.Cancel();
    CancelConsumableUse();
    throwableMode_ = false;
    player.s.alive = false;
    player.s.downed = false;
    bleedoutRemaining_ = 0.0f;
    EmitSound(SoundEventType::Death, player.s.position, true, 0, 1.0f);
    player.s.health = 0.0f;
    player.s.move = game::MoveState::Dead;
    if (hordeActive_) {
        // HordeRun decides: downed (teammate up) / token revive /
        // dead until shop / game over. TickHorde applies the
        // resulting body state (downed pose, respawn, banner).
        StatsFor(0).alive = false;
        if (killerId != 0xFFFFFFFFu && killerId != 0)
            StatsFor(killerId).kills++;
        hordeRun_.PlayerLethalDamage(hordeLocalId_);
        HandleHordeEvents();
        killFeed_ = hordeRun_.phase() == game::HordePhase::GameOver
                        ? "GAME OVER - WAVE " +
                              std::to_string(hordeRun_.wave())
                        : "YOU ARE DOWN";
        killFeedTimer_ = 4.0f;
        Log(LogLevel::Info, "horde: player lethal damage (%s)",
            cause ? cause : "shot");
        return;
    }
    if (campaignActive_) {
        if (coopActive_) {
            // Shared rules: downed while a teammate is up, dead
            // until checkpoint, team wipe = checkpoint rollback.
            // TickCoop applies body state from CoopEvents.
            StatsFor(0).alive = false;
            if (killerId != 0xFFFFFFFFu && killerId != 0)
                StatsFor(killerId).kills++;
            coopRun_.PlayerLethalDamage(coopLocalId_);
            SyncCampaignMirror();
            HandleCoopEvents();
            killFeed_ = "YOU ARE DOWN - TEAMMATE CAN REVIVE";
            killFeedTimer_ = 4.0f;
            Log(LogLevel::Info, "coop: player lethal damage (%s)",
                cause ? cause : "shot");
            return;
        }
        // Checkpoint respawn (or out-of-respawns failure) is
        // resolved by TickCampaign consuming the run events; no
        // spectate/killcam/results in a mission.
        StatsFor(0).alive = false;
        if (killerId != 0xFFFFFFFFu && killerId != 0)
            StatsFor(killerId).kills++;
        campaignRun_.PlayerDied();
        killFeed_ =
            campaignRun_.state() == game::RunState::Failed
                ? "YOU DIED - NO RESPAWNS LEFT"
                : "YOU DIED - RETURNING TO CHECKPOINT";
        killFeedTimer_ = 4.0f;
        Log(LogLevel::Info, "campaign: player died (%s)",
            cause ? cause : "shot");
        return;
    }
    int placed = br_.OnPlayerKilled(0, killerId);
    if (mode_.Active()) {
        const bool melee = cause && (std::string(cause) == "knife" ||
                                     std::string(cause) == "melee" ||
                                     std::string(cause) == "infected");
        ProcessModeEvents(mode_.OnKill(killerId, 0, melee));
    }
    localSurvivalSec_ = matchTime_;
    StatsFor(0).alive = false;
    StatsFor(0).survivalSec = matchTime_;
    if (killerId != 0xFFFFFFFFu && killerId != 0)
        StatsFor(killerId).kills++;
    replay_.AddEvent({matchTime_, game::ReplayEventKind::Death,
                      killerId, 0, player.s.position, 0.0f, false});
    if (mode_.Active()) {
        // Arcade: wait for the respawn timer (HUD counts down),
        // or the results card if that kill ended the match.
        placement_ = mode_.LocalPlacement(0);
        killFeed_ = mode_.Ended()
                        ? mode_.Headline(0)
                        : "YOU DIED - RESPAWNING";
        killFeedTimer_ = 4.0f;
        Log(LogLevel::Info, "mode: player died (%s)%s", cause,
            mode_.Ended() ? " - match over" : " - respawn pending");
        FinishModeMatchIfEnded();
        return;
    }
    // Spectate: squadmates still up -> ride their cameras while
    // the match plays out; killcam/recap/results (and the final
    // placement) wait until the squad wipes or wins (EndSpectate).
    pendingKillerId_ = killerId;
    pendingDeathCause_ = cause ? cause : "shot";
    pendingDeathTime_ = matchTime_;
    if (match.spectateEnabled && !training_.Enabled() &&
        HasSpectateTarget() &&
        spectate_.Begin(SpectateTargets(), player.s.position,
                        player.s.yawDeg, player.s.pitchDeg)) {
        spectate_.cfg.mouseSensDeg = mouseSensitivityDeg;
        spectate_.cfg.padSensDeg = padSensitivityDeg;
        placement_ = 0; // squad placement not decided yet
        matchOver_ = false;
        killFeed_ = "YOU DIED - SPECTATING " + SpectateTargetName();
        killFeedTimer_ = 8.0f;
        Log(LogLevel::Info,
            "match: player died (%s), spectating %s "
            "(LMB/E cycle, Q prev, C view, F free-cam)",
            cause, SpectateTargetName().c_str());
        return;
    }
    placement_ = placed > 0 ? placed : br_.playersAlive + 1;
    matchOver_ = true;
    killFeed_ = "YOU DIED - #" + std::to_string(placement_);
    killFeedTimer_ = 8.0f;
    Log(LogLevel::Info, "match: player died (%s), placement #%d",
        cause, placement_);
    BeginPostMatchDeath(killerId, cause);
    MaybeSaveReplay(placement_, false);
}



// ---- post-match: stats / replay / killcam / results / airdrops -------

game::PlayerMatchStats& MapSession::StatsFor(uint32_t id) {
    if (id >= 100000u) { // absurd id (tests use 999): still tracked
        static thread_local game::PlayerMatchStats dummy;
        return dummy;
    }
    if (id >= matchStats_.size()) {
        size_t old = matchStats_.size();
        matchStats_.resize(id + 1);
        for (size_t i = old; i < matchStats_.size(); ++i) {
            matchStats_[i].id = (uint32_t)i;
            matchStats_[i].name = NameForId((uint32_t)i);
            matchStats_[i].isLocal = i == 0;
            matchStats_[i].alive = true;
            if (i == 0) {
                matchStats_[i].squad = 0;
                matchStats_[i].slot = 0;
            } else if (i - 1 < bots_.size()) {
                matchStats_[i].squad = bots_[i - 1].squadId;
                matchStats_[i].slot = bots_[i - 1].squadSlot;
            }
        }
    }
    return matchStats_[id];
}

std::string MapSession::NameForId(uint32_t id) const {
    if (id == 0) return match.playerName;
    if (IsRemoteAttacker(id)) {
        for (const RemotePlayer& r : remotes_)
            if (r.id == id - kRemoteAttackerBase) return r.name;
        return "PLAYER " +
               std::to_string(id - kRemoteAttackerBase);
    }
    if (id == 0xFFFFFFFFu) return "THE ZONE";
    for (const Bot& bot : bots_)
        if (bot.id == id) return bot.name;
    for (const auto& rec : br_.players)
        if (rec.id == id) return rec.name;
    for (const RemotePlayer& r : remotes_)
        if (r.id == id) return r.name;
    if (const game::SquadMember* m = squad_.Member(id)) return m->name;
    return "PLAYER " + std::to_string(id);
}

Vec3 MapSession::PositionForId(uint32_t id, bool* found) const {
    if (found) *found = true;
    if (id == 0) return player.s.position;
    if (IsRemoteAttacker(id)) {
        for (const RemotePlayer& r : remotes_)
            if (r.id == id - kRemoteAttackerBase) return r.position;
        if (found) *found = false;
        return player.s.position;
    }
    for (const Bot& bot : bots_)
        if (bot.id == id) return bot.position;
    for (const RemotePlayer& r : remotes_)
        if (r.id == id) return r.position;
    if (found) *found = false;
    return player.s.position;
}

void MapSession::RecordDamage(uint32_t attackerId, uint32_t victimId,
                              float amount, const std::string& weapon,
                              bool headshot) {
    if (amount <= 0.0f) return;
    bool attackerFound = false;
    Vec3 attackerPos = PositionForId(attackerId, &attackerFound);
    Vec3 victimPos = PositionForId(victimId);
    float dist = attackerFound && attackerId != 0xFFFFFFFFu
                     ? (attackerPos - victimPos).Length()
                     : 0.0f;
    if (attackerId != 0xFFFFFFFFu && attackerId != victimId)
        StatsFor(attackerId).damageDealt += amount;
    StatsFor(victimId).damageTaken += amount;
    damageLog_.push_back({matchTime_, attackerId, victimId, amount});
    if (damageLog_.size() > 1024)
        damageLog_.erase(damageLog_.begin(),
                         damageLog_.begin() + 256);
    if (victimId >= lastHitByVictim_.size() && victimId < 100000u)
        lastHitByVictim_.resize(victimId + 1);
    if (victimId < lastHitByVictim_.size()) {
        auto& lh = lastHitByVictim_[victimId];
        lh.attacker = attackerId;
        lh.weapon = weapon;
        lh.headshot = headshot;
        lh.distanceM = dist;
        lh.t = matchTime_;
    }
    replay_.AddEvent({matchTime_, game::ReplayEventKind::Hit,
                      attackerId, victimId, attackerPos, amount,
                      headshot});
    if (victimId == 0) {
        // Death-recap timeline; coalesce zone ticks / burst hits
        // from the same attacker+weapon within a second.
        if (!damageTakenLog_.empty()) {
            auto& last = damageTakenLog_.back();
            if (last.attackerId == attackerId &&
                last.weapon == weapon &&
                matchTime_ - last.t < 1.0f) {
                last.amount += amount;
                last.t = matchTime_;
                last.distanceM = dist;
                last.headshot = last.headshot || headshot;
                return;
            }
        }
        game::DamageRecord rec;
        rec.t = matchTime_;
        rec.attackerId = attackerId;
        rec.attackerName = NameForId(attackerId);
        rec.weapon = weapon;
        rec.amount = amount;
        rec.distanceM = dist;
        rec.headshot = headshot;
        damageTakenLog_.push_back(std::move(rec));
        if (damageTakenLog_.size() > 64)
            damageTakenLog_.erase(damageTakenLog_.begin(),
                                  damageTakenLog_.begin() + 16);
    }
}

void MapSession::RecordReplayFrame(bool force) {
    if (!matchStarted_) return;
    if (!force && !replay_.Due(matchTime_)) return;
    {
        game::ReplaySample s;
        s.t = matchTime_;
        s.id = 0;
        s.position = player.s.position;
        s.yawDeg = player.s.yawDeg;
        s.pitchDeg = player.s.pitchDeg;
        s.health = player.s.health;
        s.alive = player.s.alive;
        s.downed = player.s.downed;
        s.weaponId = CurrentWeaponId();
        s.firing = muzzleFlash_ > 0.0f;
        replay_.AddSample(s);
    }
    for (const Bot& bot : bots_) {
        game::ReplaySample s;
        s.t = matchTime_;
        s.id = bot.id;
        s.position = bot.position;
        s.yawDeg = bot.yawDeg;
        // Bots carry no pitch; aim it at their target so the
        // killcam camera looks at the victim, not the horizon.
        bool found = false;
        Vec3 target = PositionForId(bot.targetId, &found);
        if (found && bot.state == BotState::Combat) {
            Vec3 d = target - bot.position;
            float flat = std::sqrt(d.x * d.x + d.y * d.y);
            s.pitchDeg = RadToDeg(std::atan2(d.z, std::max(flat, 0.1f)));
        }
        s.health = bot.health;
        s.alive = bot.alive;
        s.downed = bot.downed;
        s.weaponId = 0; // bot gun is the AR-416 catalog def
        s.firing = bot.muzzleFlash > 0.0f;
        replay_.AddSample(s);
    }
    for (const RemotePlayer& r : remotes_) {
        game::ReplaySample s;
        s.t = matchTime_;
        s.id = r.id;
        s.position = r.position;
        s.yawDeg = r.yawDeg;
        s.pitchDeg = r.pitchDeg;
        s.health = r.health;
        s.alive = r.alive;
        s.downed = r.downed;
        s.weaponId = (int)r.weaponId;
        replay_.AddSample(s);
    }
    // Zone circle at 1 Hz for theater playback (wall + minimap).
    zoneRecordTimer_ -= replay_.cfg.sampleIntervalSec;
    if (match.zoneEnabled && zoneRecordTimer_ <= 0.0f) {
        zoneRecordTimer_ = 1.0f;
        game::ReplayZoneSample z;
        z.t = matchTime_;
        z.center = br_.zone.s.center;
        z.radius = br_.zone.s.radius;
        z.targetCenter = br_.zone.s.targetCenter;
        z.targetRadius = br_.zone.s.targetRadius;
        replay_.AddZoneSample(z);
    }
    replay_.CommitFrame(matchTime_);
}

game::PlayerMatchStats MapSession::LocalStats() const {
    game::PlayerMatchStats local;
    if (!matchStats_.empty()) local = matchStats_[0];
    local.id = 0;
    local.name = match.playerName;
    local.isLocal = true;
    local.squad = 0;
    local.slot = 0;
    local.kills = kills_;
    local.alive = player.s.alive;
    local.placement = placement_;
    // Arcade respawns: survival is the whole match clock.
    local.survivalSec = mode_.Active()
                            ? matchTime_
                            : (localSurvivalSec_ > 0.0f
                                   ? localSurvivalSec_
                                   : matchTime_);
    if (mode_.Active()) {
        if (const game::ModePlayer* row = mode_.Player(0)) {
            local.deaths = row->deaths;
            local.score = row->score;
        }
    }
    return local;
}

game::MatchResults MapSession::BuildCurrentResults(bool won,
                                                    bool quitEarly,
                                                    int placement) {
    game::PlayerMatchStats local = LocalStats();
    local.placement = placement;
    // Arcade: full scoreboard (every roster row, mode order);
    // BR: squad table (local + squadmate bots + LAN members).
    std::vector<game::PlayerMatchStats> squad;
    if (mode_.Active()) {
        for (const game::ModePlayer& row : mode_.players) {
            game::PlayerMatchStats stats =
                row.id < matchStats_.size()
                    ? matchStats_[row.id]
                    : game::PlayerMatchStats{};
            stats.id = row.id;
            stats.name = row.name;
            stats.squad = row.team;
            stats.isLocal = row.id == 0;
            stats.alive = row.alive;
            stats.placement = placement;
            stats.kills = row.kills;
            stats.deaths = row.deaths;
            stats.score = row.score;
            if (stats.survivalSec <= 0.0f)
                stats.survivalSec = matchTime_;
            squad.push_back(stats);
        }
        // Mode scoreboard order: team, then score (GG: stage).
        std::stable_sort(
            squad.begin(), squad.end(),
            [this](const game::PlayerMatchStats& a,
                   const game::PlayerMatchStats& b) {
                if (game::IsTeamMode(mode_.kind) &&
                    a.squad != b.squad)
                    return a.squad < b.squad;
                if (mode_.kind == game::ModeKind::GunGame) {
                    const game::ModePlayer* ra = mode_.Player(a.id);
                    const game::ModePlayer* rb = mode_.Player(b.id);
                    int sa = ra ? ra->stage : 0;
                    int sb = rb ? rb->stage : 0;
                    if (sa != sb) return sa > sb;
                }
                if (a.score != b.score) return a.score > b.score;
                return a.kills > b.kills;
            });
    } else {
        squad.push_back(local);
    }
    for (const Bot& bot : bots_) {
        if (mode_.Active() || !bot.isSquadmate) continue;
        game::PlayerMatchStats row =
            bot.id < matchStats_.size() ? matchStats_[bot.id]
                                        : game::PlayerMatchStats{};
        row.id = bot.id;
        row.name = bot.name;
        row.squad = 0;
        row.slot = bot.squadSlot;
        row.alive = bot.alive;
        if (row.survivalSec <= 0.0f) row.survivalSec = matchTime_;
        squad.push_back(row);
    }
    if (lanSquadActive_) {
        for (const game::SquadMember& m : squad_.Members()) {
            if (m.id == lanLocalId_) continue;
            game::PlayerMatchStats row =
                m.id < matchStats_.size() ? matchStats_[m.id]
                                          : game::PlayerMatchStats{};
            row.id = m.id;
            row.name = m.name;
            row.squad = 0;
            row.slot = m.slot;
            row.alive = m.Alive();
            if (row.survivalSec <= 0.0f) row.survivalSec = matchTime_;
            squad.push_back(row);
        }
    }
    int totalSquads = (int)br_.squads.size();
    if (totalSquads <= 0) totalSquads = std::max(1, placement);
    int totalPlayers = (int)br_.players.size();
    if (totalPlayers <= 0)
        totalPlayers = 1 + (int)bots_.size();
    if (mode_.Active()) {
        totalSquads = mode_.TotalPlacements();
        totalPlayers = int(mode_.players.size());
    }
    uint64_t matchId =
        (uint64_t(match.seed) << 32) | uint64_t(matchCounter_);
    game::DeathRecap recap;
    if (postMatch_.results.valid && !mode_.Active())
        recap = postMatch_.results.recap;
    game::MatchResults results = game::BuildResults(
        matchId, placement, totalSquads, totalPlayers, won,
        quitEarly, local, squad, recap);
    if (mode_.Active()) {
        results.modeName = game::ModeKindName(mode_.kind);
        results.modeHeadline = mode_.Headline(0, quitEarly);
        results.scoreLines = mode_.SummaryLines(0);
        // BuildResults re-sorted the table by kills; restore the
        // mode scoreboard order computed above.
        results.squad = squad;
    }
    return results;
}

void MapSession::BeginPostMatchDeath(uint32_t killerId,
                                     const char* cause, bool won) {
    if (postMatch_.Active()) return;
    // Death may be long past (spectated the squad to the end):
    // recap + killcam anchor at the original death moment, which
    // the full-match recording still holds.
    const float deathTime =
        pendingDeathTime_ >= 0.0f ? pendingDeathTime_ : matchTime_;
    if (deathTime >= matchTime_ - 0.001f)
        RecordReplayFrame(true); // clip ends on the death itself

    game::DeathRecap recap;
    recap.valid = true;
    recap.victimId = 0;
    recap.killerId = killerId;
    recap.killerName =
        killerId == 0xFFFFFFFFu && cause &&
                std::string(cause) == "lan"
            ? "UNKNOWN"
            : NameForId(killerId);
    recap.cause = cause ? cause : "shot";
    recap.placement = placement_;
    recap.survivalSec = deathTime;
    recap.timeOfDeath = deathTime;
    // Killing blow detail from the last recorded hit on the player.
    if (!lastHitByVictim_.empty()) {
        const auto& lh = lastHitByVictim_[0];
        if (deathTime - lh.t < 20.0f && lh.t <= deathTime + 0.001f) {
            recap.weapon = lh.weapon;
            recap.headshot = lh.headshot;
            recap.distanceM = lh.distanceM;
        }
    }
    if (recap.weapon.empty())
        recap.weapon = killerId == 0xFFFFFFFFu ? "ZONE" : "AR-416";
    if (Bot* killer = BotById(killerId)) {
        recap.killerHealth = killer->health;
        recap.killerArmor = killer->armor;
        if (recap.distanceM <= 0.0f)
            recap.distanceM =
                (killer->position - player.s.position).Length();
    }
    // Damage timeline: last 15 s of hits taken, killing blow marked.
    for (const auto& hit : damageTakenLog_) {
        if (deathTime - hit.t > 15.0f || hit.t > deathTime + 0.001f)
            continue;
        recap.hits.push_back(hit);
        if (hit.attackerId == killerId)
            recap.damageFromKiller += hit.amount;
    }
    if (!recap.hits.empty()) recap.hits.back().killingBlow = true;

    game::MatchResults results =
        BuildCurrentResults(won, false, placement_);
    results.recap = recap;

    game::ReplayClip clip;
    if (match.killcamEnabled) {
        float lead = postMatch_.cfg.killcamLeadSec;
        float tail = postMatch_.cfg.killcamTailSec;
        clip = replay_.Extract(std::max(0.0f, deathTime - lead),
                               deathTime + tail);
    }
    postMatch_.BeginDeath(std::move(results), std::move(clip));
    Log(LogLevel::Info,
        "postmatch: %s (killer %s, %s, %.0f m), killcam %s, "
        "rewards +%d BP +%d XP",
        recap.Headline().c_str(), recap.killerName.c_str(),
        recap.weapon.c_str(), (double)recap.distanceM,
        postMatch_.phase == game::PostMatchPhase::Killcam ? "on"
                                                          : "skipped",
        postMatch_.results.rewards.totalBp,
        postMatch_.results.rewards.totalXp);
}

void MapSession::TickPostMatch(const MapInput& input, float dt) {
    bool skipEdge = input.postMatchSkip && !prevPostSkip_;
    bool confirmEdge = input.postMatchConfirm && !prevPostConfirm_;
    prevPostSkip_ = input.postMatchSkip;
    prevPostConfirm_ = input.postMatchConfirm;
    if (!postMatch_.Active()) return;
    auto ev = postMatch_.Tick(dt, skipEdge, confirmEdge);
    if (ev.enteredRecap)
        Log(LogLevel::Info, "postmatch: death recap");
    if (ev.enteredResults)
        Log(LogLevel::Info, "postmatch: results #%d, +%d BP +%d XP",
            postMatch_.results.placement,
            postMatch_.results.rewards.totalBp,
            postMatch_.results.rewards.totalXp);
    if (ev.backToLobby)
        Log(LogLevel::Info,
            "postmatch: back to lobby (ESC/Enter on results)");
}


// ---- spectate + replay theater + replay save --------------------------

std::vector<game::SpectateTarget> MapSession::SpectateTargets() const {
    std::vector<game::SpectateTarget> out;
    for (const Bot& bot : bots_) {
        if (!bot.isSquadmate) continue;
        game::SpectateTarget t;
        t.id = bot.id;
        t.name = bot.name;
        t.slot = bot.squadSlot;
        t.position = bot.position;
        t.yawDeg = bot.yawDeg;
        // Bots carry no pitch; aim at their combat target so the
        // spectate camera looks where the gun points.
        bool found = false;
        Vec3 target = PositionForId(bot.targetId, &found);
        if (found && bot.state == BotState::Combat) {
            Vec3 d = target - bot.position;
            float flat = std::sqrt(d.x * d.x + d.y * d.y);
            t.pitchDeg = RadToDeg(std::atan2(d.z, std::max(flat, 0.1f)));
        }
        t.health = bot.health;
        t.alive = bot.alive;
        t.downed = bot.downed;
        t.weaponId = 0;
        out.push_back(std::move(t));
    }
    if (lanSquadActive_) {
        for (const RemotePlayer& r : remotes_) {
            if (r.squadId != lanSquadId_) continue;
            game::SpectateTarget t;
            t.id = r.id;
            t.name = r.name;
            t.slot = r.squadSlot;
            t.position = r.position;
            t.yawDeg = r.yawDeg;
            t.pitchDeg = r.pitchDeg;
            t.health = r.health;
            t.alive = r.alive;
            t.downed = r.downed;
            t.weaponId = int(r.weaponId);
            out.push_back(std::move(t));
        }
    }
    return out;
}

bool MapSession::HasSpectateTarget() const {
    for (const Bot& bot : bots_)
        if (bot.isSquadmate && bot.alive) return true;
    if (lanSquadActive_)
        for (const RemotePlayer& r : remotes_)
            if (r.squadId == lanSquadId_ && r.alive) return true;
    return false;
}

std::string MapSession::SpectateTargetName() const {
    if (!spectate_.Active() || spectate_.FreeCam()) return {};
    auto targets = SpectateTargets();
    const game::SpectateTarget* t = spectate_.Current(targets);
    return t ? t->name : std::string{};
}

void MapSession::TickSpectate(const MapInput& input, float dt) {
    game::SpectateInput in;
    in.cycleNext = input.spectateNext && !prevSpectateNext_;
    in.cyclePrev = input.spectatePrev && !prevSpectatePrev_;
    in.toggleFreeCam = input.spectateFreeCam && !prevSpectateFreeCam_;
    in.toggleView = input.spectateView && !prevSpectateView_;
    prevSpectateNext_ = input.spectateNext;
    prevSpectatePrev_ = input.spectatePrev;
    prevSpectateFreeCam_ = input.spectateFreeCam;
    prevSpectateView_ = input.spectateView;
    if (!spectate_.Active()) return;
    in.moveForward = input.moveForward;
    in.moveRight = input.moveRight;
    in.moveUp = (input.jump ? 1.0f : 0.0f) -
                (input.crouch ? 1.0f : 0.0f);
    in.lookDX = input.lookDX;
    in.lookDY = input.lookDY;
    in.padLookX = input.padLookX;
    in.padLookY = input.padLookY;
    in.fast = input.sprint;
    auto targets = SpectateTargets();
    bool changed = spectate_.Tick(dt, in, targets);
    if (changed && !spectate_.FreeCam()) {
        killFeed_ = "SPECTATING " + SpectateTargetName();
        killFeedTimer_ = 2.5f;
        Log(LogLevel::Info, "spectate: now watching %s",
            SpectateTargetName().c_str());
    } else if (in.toggleFreeCam) {
        killFeed_ = spectate_.FreeCam()
                        ? "FREE CAM - WASD/SPACE/CTRL FLY, F BACK"
                        : "SPECTATING " + SpectateTargetName();
        killFeedTimer_ = 2.5f;
    }
    // Squad wiped while watching: deferred post-match begins.
    if (spectate_.Exhausted()) EndSpectate(false);
}

void MapSession::EndSpectate(bool won) {
    if (!spectate_.Active()) return;
    spectate_.Stop();
    matchOver_ = true;
    br_.Recount();
    if (won) {
        placement_ = 1;
    } else {
        // Stored squad placement from the wipe, else current count.
        int stored = 0;
        for (const auto& sq : br_.squads)
            if (sq.id == 0) stored = sq.placement;
        placement_ = stored > 0 ? stored
                                : std::max(1, br_.squadsAlive);
    }
    killFeed_ = won ? "SQUAD WINS - #1"
                    : "SQUAD WIPED - #" + std::to_string(placement_);
    killFeedTimer_ = 8.0f;
    Log(LogLevel::Info, "spectate: squad %s, placement #%d",
        won ? "won" : "wiped", placement_);
    RecordReplayFrame(true);
    BeginPostMatchDeath(pendingKillerId_,
                        pendingDeathCause_.empty()
                            ? "shot"
                            : pendingDeathCause_.c_str(),
                        won);
    MaybeSaveReplay(placement_, won);
}

void MapSession::MaybeSaveReplay(int placement, bool won) {
    if (replaySaved_ || match.replayDir.empty() || !matchStarted_ ||
        training_.Enabled() || br_.players.size() <= 1 ||
        replay_.SampleCount() == 0)
        return;
    game::ReplayFile file;
    game::ReplayMeta& meta = file.meta;
    meta.matchId =
        (uint64_t(match.seed) << 32) | uint64_t(matchCounter_);
    meta.recordedAtUnix = int64_t(std::time(nullptr));
    meta.mapName = match.replayMapName.empty() ? map.path
                                               : match.replayMapName;
    meta.mapPath = match.replayMapPath;
    meta.modeName = match.replayModeName.empty()
                        ? (match.squadBotCount > 0 ? "Squad" : "Solo")
                        : match.replayModeName;
    meta.playerName = match.playerName;
    meta.placement = placement;
    meta.totalSquads = int(br_.squads.size());
    meta.totalPlayers = int(br_.players.size());
    meta.kills = kills_;
    meta.won = won;
    meta.durationSec = matchTime_;
    meta.sampleIntervalSec = replay_.cfg.sampleIntervalSec;
    meta.localId = 0;
    file.roster.push_back({0, match.playerName, 0, 0, true});
    for (const Bot& bot : bots_)
        file.roster.push_back(
            {bot.id, bot.name, bot.squadId, bot.squadSlot, false});
    for (const RemotePlayer& r : remotes_) {
        bool known = false;
        for (const auto& e : file.roster)
            if (e.id == r.id) known = true;
        if (!known)
            file.roster.push_back(
                {r.id, r.name, r.squadId, r.squadSlot, false});
    }
    if (int(file.roster.size()) > meta.totalPlayers)
        meta.totalPlayers = int(file.roster.size());
    file.clip = replay_.ExtractAll(matchTime_);
    std::string error;
    std::string path = game::SaveReplayToLibrary(
        match.replayDir, file, match.replayKeep, error);
    if (path.empty()) {
        Log(LogLevel::Warning, "replay: save failed: %s",
            error.c_str());
        return;
    }
    replaySaved_ = true;
    savedReplayPath_ = path;
    Log(LogLevel::Info,
        "replay: saved %s (%.0f s, %zu samples, #%d, %d kills) - "
        "watch it in Lobby > Theater",
        path.c_str(), double(meta.durationSec),
        file.clip.samples.size(), placement, kills_);
}

void MapSession::BeginTheater(game::ReplayFile file) {
    spectate_.Stop();
    postMatch_.Reset();
    theater_.Load(std::move(file));
    theaterActive_ = true;
    matchStarted_ = false;
    matchOver_ = false;
    inventoryOpen_ = false;
    loot_.clear();
    vehicles_.clear();
    drivingIndex_ = -1;
    boats_.clear();
    boatingIndex_ = -1;
    aircraft_.clear();
    flyingIndex_ = -1;
    repairChannel_.Cancel();
    remotes_.clear();
    remoteBots_.clear();
    airdrops_.Clear();
    projectiles_.clear();
    impacts_.clear();
    killFeed_.clear();
    killFeedTimer_ = 0.0f;
    kills_ = theater_.Meta().kills;
    // Mannequins for everyone but the local player (posed from
    // the recording each tick, like the killcam).
    const game::ReplayRosterEntry* local =
        theater_.File().Roster(theater_.Meta().localId);
    const int localSquad = local ? local->squad : 0;
    bots_.clear();
    for (const auto& r : theater_.File().roster) {
        if (r.id == theater_.Meta().localId) continue;
        Bot bot;
        bot.id = r.id;
        bot.entity = 100 + r.id;
        bot.name = r.name;
        bot.squadId = r.squad;
        bot.squadSlot = r.slot;
        bot.isSquadmate = r.squad == localSquad && r.squad >= 0;
        bot.look = engine::lobby::lookForSeed(r.id * 7919u + 13u);
        bots_.push_back(std::move(bot));
    }
    game::ReplayZoneSample zone;
    match.zoneEnabled = theater_.ZoneState(zone);
    prevTheaterPause_ = prevTheaterSeekBack_ = false;
    prevTheaterSeekForward_ = prevTheaterSpeedDown_ = false;
    prevTheaterSpeedUp_ = prevTheaterCamera_ = false;
    prevTheaterNext_ = prevTheaterPrev_ = prevTheaterDeath_ = false;
    PoseTheaterFrame();
    Log(LogLevel::Info,
        "theater: %s on %s, %.0f s, watching %s (Space pause, "
        "Left/Right seek, A/D scrub, Z/X speed, C camera, Q/E "
        "player, N next death, ESC lobby)",
        theater_.Meta().modeName.c_str(),
        theater_.Meta().mapName.c_str(),
        double(theater_.Duration()),
        theater_.TargetName().c_str());
}

void MapSession::EndTheater() {
    theaterActive_ = false;
    theater_.Clear();
}

void MapSession::PoseTheaterFrame() {
    if (!theaterActive_) return;
    matchTime_ = theater_.Time();
    int alive = 0;
    for (const game::ReplaySample& s : theater_.States()) {
        if (s.alive) ++alive;
        if (s.id == theater_.Meta().localId) {
            player.s.position = s.position;
            player.s.yawDeg = s.yawDeg;
            player.s.pitchDeg = s.pitchDeg;
            player.s.health = s.health;
            player.s.alive = s.alive;
            player.s.downed = s.downed;
            continue;
        }
        for (Bot& bot : bots_) {
            if (bot.id != s.id) continue;
            bot.position = s.position;
            bot.yawDeg = s.yawDeg;
            bot.health = s.health;
            bot.alive = s.alive;
            bot.downed = s.downed;
            bot.deathTime = s.alive ? 0.0f : 0.45f; // fallen, visible
            bot.muzzleFlash = s.firing ? 0.05f : 0.0f;
            bot.walkPhase = theater_.Time() * 7.0f;
            bot.emote.stop();
            break;
        }
    }
    br_.playersAlive = alive; // HUD counter follows the playhead
    game::ReplayZoneSample zone;
    if (theater_.ZoneState(zone)) {
        br_.zone.s.center = zone.center;
        br_.zone.s.radius = zone.radius;
        br_.zone.s.targetCenter = zone.targetCenter;
        br_.zone.s.targetRadius = zone.targetRadius;
    }
}

void MapSession::TickTheater(const MapInput& input, float dt) {
    game::TheaterInput in;
    in.pauseToggle = input.theaterPause && !prevTheaterPause_;
    in.seekBack = input.theaterSeekBack && !prevTheaterSeekBack_;
    in.seekForward =
        input.theaterSeekForward && !prevTheaterSeekForward_;
    in.speedDown = input.theaterSpeedDown && !prevTheaterSpeedDown_;
    in.speedUp = input.theaterSpeedUp && !prevTheaterSpeedUp_;
    in.cameraCycle = input.theaterCamera && !prevTheaterCamera_;
    in.cycleNext = input.theaterNextPlayer && !prevTheaterNext_;
    in.cyclePrev = input.theaterPrevPlayer && !prevTheaterPrev_;
    in.nextDeath = input.theaterNextDeath && !prevTheaterDeath_;
    prevTheaterPause_ = input.theaterPause;
    prevTheaterSeekBack_ = input.theaterSeekBack;
    prevTheaterSeekForward_ = input.theaterSeekForward;
    prevTheaterSpeedDown_ = input.theaterSpeedDown;
    prevTheaterSpeedUp_ = input.theaterSpeedUp;
    prevTheaterCamera_ = input.theaterCamera;
    prevTheaterNext_ = input.theaterNextPlayer;
    prevTheaterPrev_ = input.theaterPrevPlayer;
    prevTheaterDeath_ = input.theaterNextDeath;
    const bool freeCam =
        theater_.CameraMode() == game::TheaterCameraMode::FreeCam;
    in.scrubAxis = freeCam ? 0.0f : input.moveRight; // hold A/D
    in.moveForward = input.moveForward;
    in.moveRight = input.moveRight;
    in.moveUp = (input.jump ? 1.0f : 0.0f) -
                (input.crouch ? 1.0f : 0.0f);
    in.lookDX = input.lookDX;
    in.lookDY = input.lookDY;
    in.padLookX = input.padLookX;
    in.padLookY = input.padLookY;
    in.fast = input.sprint;
    auto ev = theater_.Tick(dt, in);
    for (const game::ReplayEvent& e : ev.crossed) {
        if (e.kind == game::ReplayEventKind::Death) {
            killFeed_ = theater_.File().NameFor(e.actor) + " KILLED " +
                        theater_.File().NameFor(e.target);
            killFeedTimer_ = 3.5f;
        }
    }
    if (ev.targetChanged)
        Log(LogLevel::Info, "theater: watching %s",
            theater_.TargetName().c_str());
    killFeedTimer_ = std::max(0.0f, killFeedTimer_ - dt);
    PoseTheaterFrame();
}

game::MatchResults MapSession::FinalizeResults(bool quitEarly) {
    if (theaterActive_) return game::MatchResults{}; // watching, not playing
    if (campaignActive_ || hordeActive_) return game::MatchResults{}; // mission/horde outcome instead
    if (postMatch_.results.valid) return postMatch_.results;
    if (!matchStarted_ || br_.players.size() <= 1)
        return game::MatchResults{}; // free-roam/editor: no card
    if (localSurvivalSec_ <= 0.0f) localSurvivalSec_ = matchTime_;
    // Leaving while spectating (ESC): squad still playing, card
    // lands at the current squad placement and the replay saves
    // as far as it was watched.
    const bool wasSpectating = spectate_.Active();
    if (wasSpectating) spectate_.Stop();
    int placement = placement_;
    if (mode_.Active()) {
        placement = mode_.LocalPlacement(0);
    } else if (placement <= 0) {
        br_.Recount();
        placement = std::max(1, br_.squadsAlive);
    }
    const bool won = mode_.Active()
                         ? mode_.Ended() && mode_.LocalWon(0)
                         : placement == 1 && matchOver_ &&
                               !wasSpectating;
    game::MatchResults results =
        BuildCurrentResults(won, quitEarly || wasSpectating, placement);
    MaybeSaveReplay(placement, won);
    postMatch_.BeginResults(results);
    return postMatch_.results;
}

uint32_t MapSession::LaunchAirdropAt(Vec3 target, float headingDeg) {
    std::vector<game::AirdropEvent> events;
    uint32_t id = airdrops_.LaunchAt(target, headingDeg, &events);
    killFeed_ = "AIRDROP INBOUND";
    killFeedTimer_ = 5.0f;
    EmitSound(SoundEventType::Airdrop, target, true, 0, 0.7f, 1.0f);
    Log(LogLevel::Info, "airdrop: plane inbound to %.0f %.0f",
        (double)target.x, (double)target.y);
    return id;
}

void MapSession::SpawnAirdropLoot(const game::AirdropCrate& crate) {
    auto items = game::RollAirdropLoot(&Rand01, this);
    int placed = 0;
    for (const auto& item : items) {
        // Even ring around the crate (spacing follows item count
        // so later items never land on the first one's spot).
        float ang = float(placed) * 2.0f * kPi /
                    float(std::max<size_t>(1, items.size()));
        Vec3 at = crate.position +
                  Vec3{std::cos(ang) * 1.3f, std::sin(ang) * 1.3f, 0};
        float ground = map.world.GroundHeight(at + Vec3{0, 0, 2.0f});
        if (ground > -1e5f) at.z = ground + 0.05f;
        using Kind = game::AirdropLootItem::Kind;
        switch (item.kind) {
            case Kind::Weapon: {
                int attach[size_t(game::AttachSlot::Count)];
                for (int& a : attach) a = -1;
                for (int attId : item.gunAttachments) {
                    const game::AttachmentDef* def =
                        game::AttachmentCatalogPtr(attId);
                    if (def) attach[size_t(def->slot)] = attId;
                }
                DropGroundWeapon(
                    at, item.weaponId,
                    MapCatalogWeaponDef(item.weaponId).magSize,
                    item.amount, attach);
                loot_.back().label = item.label;
                break;
            }
            case Kind::Attachment:
                DropGroundAttachment(at, item.attachmentId);
                if (!loot_.empty()) loot_.back().label = item.label;
                break;
            case Kind::Armor:
            case Kind::Gear:
                DropGroundGear(
                    at, game::MakeGear(
                            game::GearSlot(
                                std::clamp(item.gearSlot, 0, 1)),
                            item.gearLevel > 0 ? item.gearLevel : 3));
                loot_.back().label = item.label;
                break;
            case Kind::Heal:
                DropGroundHeal(at, game::HealKind::Medkit, 1);
                loot_.back().label = item.label;
                break;
            case Kind::Throwable:
                DropGroundThrowable(
                    at,
                    game::ThrowableKind(std::clamp(
                        item.throwableKind, 0, 3)),
                    std::max(1, item.amount));
                loot_.back().label = item.label;
                break;
            case Kind::Ammo:
                DropLoot(at, LootKind::Ammo, item.amount);
                loot_.back().ammo = game::AmmoType::Sniper;
                loot_.back().label = item.label;
                break;
        }
        if (!loot_.empty()) loot_.back().fromAirdrop = true;
        ++placed;
    }
    Log(LogLevel::Info, "airdrop: crate %u landed, %d high-tier items",
        crate.id, placed);
}

void MapSession::TickAirdrops(float dt) {
    if (!airdrops_.Active()) return;
    Vec3 center = br_.zone.s.center;
    float radius = br_.zone.s.radius;
    if (!match.zoneEnabled || radius > 1e5f) {
        center = map.data ? map.data->bounds.Center() : center;
        radius = map.data
                     ? Vec3{map.data->bounds.maxs.x -
                                map.data->bounds.mins.x,
                            map.data->bounds.maxs.y -
                                map.data->bounds.mins.y,
                            0}
                               .Length() *
                           0.35f
                     : 100.0f;
    }
    auto groundHeight = [this](Vec3 p) {
        float ground;
        if (match.hasZoneSeed) {
            // Terrain: heightfield + building roofs from above.
            float top = map.data ? map.data->bounds.maxs.z + 10.0f
                                 : p.z + 200.0f;
            ground = map.world.GroundHeight({p.x, p.y, top}, 0.0f,
                                            top + 1000.0f);
            // Waterline: re-roll drops that would land in water.
            if (ground < 0.4f) return -1e6f;
        } else {
            // .map: search from player level like RandomGroundPoint
            // (from above, the ray would land on the sky brush).
            float ref = std::max(player.s.position.z, p.z > 50.0f
                                                         ? 0.0f
                                                         : p.z);
            ground = map.world.GroundHeight({p.x, p.y, ref + 2.2f},
                                            0.0f, 40.0f);
        }
        return ground;
    };
    bool live = !matchOver_ && !Dropping() && player.s.alive;
    auto events = airdrops_.Update(dt, center, radius,
                                   environment_.State().wind, live,
                                   groundHeight, &Rand01, this);
    for (const auto& ev : events) {
        switch (ev.kind) {
            case game::AirdropEventKind::Announced:
                killFeed_ = "AIRDROP INBOUND";
                killFeedTimer_ = 5.0f;
                EmitSound(SoundEventType::Airdrop, ev.position, true, 0,
                          0.7f, 1.0f);
                Log(LogLevel::Info,
                    "airdrop: plane inbound to %.0f %.0f",
                    (double)ev.position.x, (double)ev.position.y);
                break;
            case game::AirdropEventKind::Released:
                Log(LogLevel::Info, "airdrop: crate away");
                break;
            case game::AirdropEventKind::Landed: {
                killFeed_ = "AIRDROP LANDED - RED SMOKE";
                killFeedTimer_ = 6.0f;
                EmitSound(SoundEventType::Airdrop, ev.position, true, 0,
                          1.0f, 0.8f);
                if (const game::AirdropCrate* crate =
                        airdrops_.Find(ev.crateId))
                    SpawnAirdropLoot(*crate);
                break;
            }
            case game::AirdropEventKind::SmokeOut:
                Log(LogLevel::Info, "airdrop: smoke out (crate %u)",
                    ev.crateId);
                break;
        }
    }
}

// ---- squad ---------------------------------------------------------------

void MapSession::SyncSquadState() {
    auto stateOf = [](bool alive, bool downed) {
        return !alive ? game::MemberState::Dead
               : downed ? game::MemberState::Downed
                        : game::MemberState::Alive;
    };
    squad_.SyncMember(LocalSquadId(), player.s.position,
                      player.s.health, player.cfg.maxHealth,
                      PlayerArmor(),
                      stateOf(player.s.alive, player.s.downed), true,
                      bleedoutRemaining_);
    for (const Bot& bot : bots_) {
        if (!bot.isSquadmate) continue;
        squad_.SyncMember(bot.id, bot.position, bot.health, 100.0f,
                          bot.armor, stateOf(bot.alive, bot.downed),
                          true, bot.bleedoutRemaining);
    }
    if (lanSquadActive_) {
        for (const RemotePlayer& r : remotes_) {
            if (r.squadId != lanSquadId_) continue;
            squad_.SyncMember(r.id, r.position, r.health, 100.0f,
                              0.0f, stateOf(r.alive, r.downed));
        }
    }
    for (const game::SquadMember& m : squad_.Members())
        squad_.SetSpeaking(m.id, voice_.IsSpeaking(m.id),
                           voice_.SpeakingLevel(m.id));
}

void MapSession::SetLanSquad(uint32_t localId, int squadId,
                             std::vector<LanSquadMember> members) {
    // Rebuild only when the roster actually changes (lobby calls
    // this every frame); pings survive the rebuild.
    bool same = lanSquadActive_ && lanLocalId_ == localId &&
                lanSquadId_ == squadId &&
                squad_.Size() == int(members.size());
    if (same) {
        for (const LanSquadMember& m : members) {
            const game::SquadMember* existing = squad_.Member(m.id);
            if (!existing || existing->slot != m.slot ||
                existing->name != m.name) {
                same = false;
                break;
            }
        }
    }
    if (same) return;
    std::vector<game::SquadPing> pings = squad_.Pings();
    lanSquadActive_ = true;
    lanLocalId_ = localId;
    lanSquadId_ = squadId;
    voice_.SetLocalId(localId);
    squad_.Reset();
    for (const LanSquadMember& m : members)
        squad_.AddMember(m.id, m.name,
                         m.id == localId ? game::MemberKind::Local
                                         : game::MemberKind::Lan,
                         m.slot >= 0 && m.slot < game::kSquadSize
                             ? m.slot
                             : -1);
    if (!squad_.IsMember(localId))
        squad_.AddMember(localId, match.playerName,
                         game::MemberKind::Local);
    for (const game::SquadPing& ping : pings)
        if (squad_.IsMember(ping.ownerId))
            squad_.PlacePing(ping.ownerId, ping.kind, ping.position,
                             true);
    SyncSquadState();
    Log(LogLevel::Info, "squad: LAN squad %d, %d members, local "
        "slot %d", squadId, squad_.Size(),
        squad_.Member(localId) ? squad_.Member(localId)->slot : -1);
}

bool MapSession::PlaceSquadPing(game::PingKind kind, Vec3 position) {
    if (!squad_.PlacePing(LocalSquadId(), kind, position))
        return false;
    const game::SquadPing* ping = squad_.PingFor(LocalSquadId());
    if (ping) localPings_.push_back(*ping);
    EmitSound(SoundEventType::Ping, position, true, 0, 0.8f);
    SetPickupMessage(std::string("PING ") +
                         game::PingKindLabel(kind),
                     1.6f);
    // Bot squadmates obey: move to the mark (Help = come to me).
    for (Bot& bot : bots_) {
        if (!bot.isSquadmate || !bot.alive || bot.downed) continue;
        Vec3 at = kind == game::PingKind::Help
                      ? player.s.position
                      : position;
        Vec3 offset = game::FormationOffset(
            bot.squadSlot, match.squadFormation,
            match.squadSpacing * 0.6f);
        bot.squadOrderTarget = at + Vec3{offset.x, offset.y, 0};
        bot.squadOrderTimer = squad_.cfg.pingLifeSec;
        if (bot.state == BotState::Follow)
            bot.state = BotState::Follow; // order read in TickBot
    }
    Log(LogLevel::Info, "squad: ping %s at %.0f %.0f %.0f",
        game::PingKindLabel(kind), double(position.x),
        double(position.y), double(position.z));
    return true;
}

bool MapSession::PlacePingFromAim() {
    if (!player.s.alive || player.s.downed) return false;
    const Vec3 eye = Eye();
    const Vec3 fwd = player.s.Forward();
    physics::Hit hit = map.world.Raycast(
        {eye, fwd, 400.0f}, physics::Layer::All, player.s.entity);
    Vec3 point = hit.hit ? hit.point : eye + fwd * 100.0f;
    if (!hit.hit) {
        float ground = map.world.GroundHeight(point + Vec3{0, 0, 20});
        if (ground > -1e5f) point.z = ground;
    }
    // Pinging your own mark again clears it.
    if (const game::SquadPing* own =
            squad_.PingFor(LocalSquadId())) {
        if ((own->position - point).Length() < 4.0f) {
            game::SquadPing cleared = *own;
            cleared.cleared = true;
            squad_.ClearPing(LocalSquadId());
            localPings_.push_back(cleared);
            for (Bot& bot : bots_) bot.squadOrderTimer = 0.0f;
            SetPickupMessage("PING CLEARED", 1.2f);
            return true;
        }
    }
    game::PingKind kind = game::PingKind::Go;
    if (hit.hit && hit.entity >= 100 && hit.entity < 10000u) {
        size_t idx = hit.entity - 100;
        if (idx < bots_.size()) {
            kind = bots_[idx].isSquadmate ? game::PingKind::Help
                                          : game::PingKind::Enemy;
            point = bots_[idx].position + Vec3{0, 0, 1.0f};
        }
    } else if (hit.hit && hit.entity >= 10000u &&
               hit.entity < 50000u) {
        for (const RemotePlayer& r : remotes_)
            if (r.id == hit.entity - 10000u) {
                kind = (lanSquadActive_ &&
                        r.squadId == lanSquadId_)
                           ? game::PingKind::Help
                           : game::PingKind::Enemy;
                point = r.position + Vec3{0, 0, 1.0f};
            }
    } else if (hit.hit && hit.entity >= 50000u) {
        kind = game::PingKind::Vehicle;
    } else {
        // Loot nearPtr the aim point reads as a loot ping.
        float best = 3.5f;
        for (const LootPickup& loot : loot_) {
            if (loot.taken) continue;
            float d = (loot.position - point).Length();
            if (d < best) {
                best = d;
                kind = game::PingKind::Loot;
                point = loot.position + Vec3{0, 0, 0.5f};
            }
        }
    }
    return PlaceSquadPing(kind, point);
}

void MapSession::OnSquadPing(const game::SquadPing& ping) {
    if (ping.cleared) {
        squad_.ClearPing(ping.ownerId);
        return;
    }
    if (!squad_.IsMember(ping.ownerId)) return;
    if (squad_.PlacePing(ping.ownerId, ping.kind, ping.position,
                         true)) {
        EmitSound(SoundEventType::Ping, ping.position, false, 0,
                  0.7f);
        const game::SquadMember* owner = squad_.Member(ping.ownerId);
        SetPickupMessage(
            std::string(owner ? owner->name : "SQUAD") + " PING " +
                game::PingKindLabel(ping.kind),
            2.0f);
    }
}

const game::SquadMember* MapSession::RevivePromptTarget() const {
    if (!player.s.alive || player.s.downed || Driving() ||
        Dropping() || inventoryOpen_ || editor_.active)
        return nullptr;
    return squad_.NearestDownedTeammate(LocalSquadId(),
                                        squad_.cfg.reviveRange);
}

void MapSession::CheckSquadWipes() {
    // All-downed squad = death (nobody left to revive anyone).
    if (player.s.alive && player.s.downed &&
        !HasLivingSquadmate())
        KillPlayer(downedById_, "squad wiped");
    for (Bot& bot : bots_) {
        if (!bot.alive || !bot.downed) continue;
        bool teammateUp = false;
        if (bot.isSquadmate) {
            // Player up, or another squad bot / LAN teammate up
            // (this bot is downed, so it never counts itself).
            teammateUp = (player.s.alive && !player.s.downed) ||
                         HasLivingSquadmate();
        } else {
            for (const Bot& other : bots_)
                if (other.squadId == bot.squadId &&
                    other.id != bot.id && other.alive &&
                    !other.downed)
                    teammateUp = true;
        }
        if (!teammateUp) KillBot(bot, bot.downedById, "squad wiped");
    }
}

void MapSession::TickSquad(const MapInput& input, float dt) {
    // Voice: push-to-talk capture (stub mic) + jitter release.
    voice_.SetPushToTalk(input.voicePushToTalk && player.s.alive &&
                         !inventoryOpen_ && !editor_.active);
    voice_.Tick(dt, &voiceCapture_);

    // Middle-mouse ping.
    if (input.pingPressed && !prevPingPressed_ &&
        !inventoryOpen_ && !editor_.active)
        PlacePingFromAim();
    prevPingPressed_ = input.pingPressed;

    // Squad bots rejoin on landing (they waited at spawn).
    if (squadDropPending_ && !Dropping()) {
        squadDropPending_ = false;
        for (Bot& bot : bots_) {
            if (!bot.isSquadmate || !bot.alive) continue;
            Vec3 at = game::FormationTarget(
                player.s.position, player.s.yawDeg, bot.squadSlot,
                match.squadFormation, match.squadSpacing);
            float ground =
                map.world.GroundHeight(at + Vec3{0, 0, 2.0f});
            if (ground > -1e5f) at.z = ground + 0.05f;
            bot.position = at;
            bot.velocity = {};
            bot.yawDeg = player.s.yawDeg;
        }
        Log(LogLevel::Info, "squad: regrouped on landing");
    }

    // Bleedout clocks (authority side). Zone accelerates it.
    const bool zoneDrain = match.zoneEnabled &&
        !br_.zone.s.Inside(player.s.position);
    if (player.s.alive && player.s.downed) {
        bleedoutRemaining_ -= dt;
        if (zoneDrain)
            bleedoutRemaining_ -= br_.zone.s.damagePerSec * dt * 0.4f;
        if (bleedoutRemaining_ <= 0.0f)
            KillPlayer(downedById_, "bleedout");
    }
    for (Bot& bot : bots_) {
        if (!bot.alive || !bot.downed) continue;
        bot.bleedoutRemaining -= dt;
        if (match.zoneEnabled &&
            !br_.zone.s.Inside(bot.position))
            bot.bleedoutRemaining -=
                br_.zone.s.damagePerSec * dt * 0.4f;
        if (bot.bleedoutRemaining <= 0.0f)
            KillBot(bot, bot.downedById, "bleedout");
    }
    CheckSquadWipes();
    SyncSquadState();
    squad_.Update(dt); // ping expiry (bleedout mirrored above)

    // Revive channel: player holding interact, or the designated
    // squad bot that reached the downed teammate (TickBot moves
    // it there and sets state Revive).
    const float playerSpeed =
        Vec3{player.s.velocity.x, player.s.velocity.y, 0}.Length();
    if (squad_.ReviveActive() &&
        squad_.ReviveReviverId() == LocalSquadId() &&
        !input.interact)
        squad_.CancelRevive(LocalSquadId());
    if (!squad_.ReviveActive()) {
        if (input.interact && RevivePromptTarget() &&
            playerSpeed <= 1.0f)
            squad_.StartRevive(LocalSquadId(),
                               RevivePromptTarget()->id);
        if (!squad_.ReviveActive()) {
            for (Bot& bot : bots_) {
                if (!bot.isSquadmate || !bot.alive || bot.downed ||
                    bot.state != BotState::Revive ||
                    Vec3{bot.velocity.x, bot.velocity.y, 0}.Length() >
                        1.0f)
                    continue; // settle before channeling
                // Downed teammate this bot is attending.
                const game::SquadMember* target = nullptr;
                float best = squad_.cfg.reviveRange;
                for (const game::SquadMember& m : squad_.Members()) {
                    if (!m.Downed() || m.id == bot.id) continue;
                    float d = (m.position - bot.position).Length();
                    if (d <= best) { best = d; target = &m; }
                }
                if (target && squad_.StartRevive(bot.id, target->id))
                    break;
            }
        }
    }
    if (squad_.ReviveActive()) {
        float reviverSpeed = playerSpeed;
        if (squad_.ReviveReviverId() != LocalSquadId()) {
            if (Bot* reviver = BotById(squad_.ReviveReviverId()))
                reviverSpeed = Vec3{reviver->velocity.x,
                                    reviver->velocity.y, 0}
                                   .Length();
        }
        const uint32_t targetId = squad_.ReviveTargetId();
        game::ReviveResult result =
            squad_.UpdateRevive(dt, reviverSpeed);
        if (result == game::ReviveResult::Completed) {
            StatsFor(squad_.ReviveReviverId() == LocalSquadId()
                         ? 0u
                         : squad_.ReviveReviverId())
                .revives++;
            replay_.AddEvent({matchTime_,
                              game::ReplayEventKind::Revive,
                              squad_.ReviveReviverId(), targetId,
                              player.s.position, 0.0f, false});
            if (targetId == LocalSquadId()) {
                player.Revive(squad_.cfg.reviveHealth);
                bleedoutRemaining_ = 0.0f;
                EmitSound(SoundEventType::Revive,
                          player.s.position, true, 0, 1.0f);
                SetPickupMessage("REVIVED BY SQUAD", 2.5f);
                killFeed_ = "SQUAD REVIVED YOU";
                killFeedTimer_ = 3.0f;
            } else if (Bot* bot = BotById(targetId)) {
                ReviveBot(*bot);
            }
            // LAN remote target: server completes it, snapshot
            // health/moveState syncs the result back.
        }
    }
    SyncSquadState();
    (void)squad_.DrainEvents(); // sounds/feed emitted at source
}

const LootPickup* MapSession::NearbyLoot() const {
    if (Driving() || Dropping() || editor_.active || inventoryOpen_ ||
        player.s.downed || !player.s.alive)
        return nullptr;
    const LootPickup* best = nullptr;
    float bestDist = 2.4f;
    for (const LootPickup& loot : loot_) {
        if (loot.taken) continue;
        float d = (loot.position - player.s.position).Length();
        // Tie-break to the newest drop: a gun dropped at your feet
        // beats older loot sharing the spot.
        if (d < bestDist - 0.01f ||
            (best && d < bestDist + 0.01f && loot.id > best->id)) {
            bestDist = d;
            best = &loot;
        }
    }
    return best;
}

void MapSession::TickBot(Bot& bot, float dt) {
    bot.spawnGraceTimer =
        std::max(0.0f, bot.spawnGraceTimer - dt);
    bot.blind.Tick(dt);
    bot.hitFlash = std::max(0.0f, bot.hitFlash - dt);
    bot.muzzleFlash = std::max(0.0f, bot.muzzleFlash - dt);
    if (!bot.alive) {
        bot.deathTime += dt;
        return;
    }
    bot.weapon.Update(dt, bot.burstTimer > 0.0f);
    bot.squadOrderTimer = std::max(0.0f, bot.squadOrderTimer - dt);
    const game::BotSkillConfig skill =
        game::BotSkillPreset(bot.skill);

    // Downed: crawl toward the nearest living teammate, no fire.
    if (bot.downed) {
        bot.state = BotState::Downed;
        Vec3 crawlTarget = bot.position;
        float best = 1e9f;
        if (bot.isSquadmate && player.s.alive && !player.s.downed) {
            crawlTarget = player.s.position;
            best = (crawlTarget - bot.position).Length();
        }
        for (const Bot& other : bots_) {
            if (other.id == bot.id || !other.alive || other.downed)
                continue;
            if (other.squadId != bot.squadId) continue;
            float d = (other.position - bot.position).Length();
            if (d < best) { best = d; crawlTarget = other.position; }
        }
        Vec3 to = crawlTarget - bot.position;
        to.z = 0.0f;
        Vec3 dir = to.Length() > 1.4f ? to.Normalized() : Vec3{};
        if (dir.Length() > 0.01f)
            bot.yawDeg = YawOf(dir);
        bot.velocity.x = dir.x * 0.55f;
        bot.velocity.y = dir.y * 0.55f;
        if (bot.grounded) bot.velocity.z = -1.0f;
        else bot.velocity.z -= 14.5f * dt;
        physics::Capsule cap{bot.position + Vec3{0, 0, 0.30f},
                             bot.position + Vec3{0, 0, 0.45f},
                             0.35f};
        auto sweep = map.world.MoveCapsule(cap, bot.velocity, dt);
        bot.position = sweep.position;
        bot.velocity = sweep.velocity;
        bot.grounded = sweep.grounded;
        float ground =
            map.world.GroundHeight(bot.position + Vec3{0, 0, 0.1f});
        if (ground > -1e5f && bot.position.z < ground)
            bot.position.z = ground;
        return;
    }

    // Target: nearest visible opponent (player or another bot), so
    // the lobby fights itself instead of all focusing the player.
    Vec3 targetPos = player.s.position;
    uint32_t seenId = 0xFFFFFFFFu;
    float distTarget = 1e9f;
    auto consider = [&](uint32_t id, Vec3 pos, bool alive) {
        if (!alive) return;
        Vec3 to = pos - bot.position;
        float dist = Vec3{to.x, to.y, 0}.Length();
        if (dist > skill.acquireRange || dist >= distTarget)
            return;
        float facing = std::fabs(AngleDiffDeg(YawOf(to), bot.yawDeg));
        bool inFov = facing < skill.fovHalfDeg || dist < 6.0f ||
                     (bot.state == BotState::Combat && bot.targetId == id);
        if (!inFov) return;
        if (bot.blind.Blinded()) return; // flash: cannot acquire
        if (!map.world.LineOfSight(bot.Eye(), pos + Vec3{0, 0, 1.2f}))
            return;
        // Smoke volume between (or around) the bot kills the shot
        // picture just like a wall.
        if (throwables_.SmokeOcclusion01(bot.Eye(),
                                         pos + Vec3{0, 0, 1.2f}) > 0.55f)
            return;
        seenId = id;
        targetPos = pos;
        distTarget = dist;
    };
    // Bots ignore the driver and the dropper: no acquiring the
    // player in a buggy or under canopy (they fight each other).
    // Never target squadmates or downed characters.
    const bool campaignHoldFire =
        bot.campaign && campaignActive_ &&
        (bot.spawnGraceTimer > 0.0f ||
         campaignSpawnProtectionTimer_ > 0.0f ||
         (bot.campaignLeashed &&
          Vec3{player.s.position.x - bot.campaignAnchor.x,
               player.s.position.y - bot.campaignAnchor.y, 0}
                  .Length() > kCampaignLeashAggroRadius));
    consider(0, player.s.position,
             TeamOfId(bot.id) != TeamOfId(0) && player.s.alive &&
                 !player.s.downed && !Driving() && !Flying() &&
                 !Dropping() && !campaignHoldFire);
    for (const Bot& other : bots_)
        if (other.id != bot.id &&
            TeamOfId(other.id) != TeamOfId(bot.id) &&
            !(bot.campaign && other.campaign))
            consider(other.id, other.position,
                     other.alive && !other.downed);
    // LAN joiners are targets too (host bots hunt the whole
    // party, not just the host player). Squadmate / arcade-
    // teammate bots never target the party.
    if (!bot.isSquadmate &&
        !(mode_.Active() && bot.team == 0))
        for (const RemotePlayer& r : remotes_)
            consider(kRemoteAttackerBase + r.id, r.position,
                     r.alive && !r.downed);
    // Campaign: half the hostiles pressure the escort/defend
    // entity instead of the player when they can see it.
    if (bot.campaign && campaignActive_ && bot.id % 2 == 0) {
        if (campaignEscort_.active)
            consider(kCampaignEscortTarget,
                     campaignEscort_.position, true);
        else if (campaignDefendActive_)
            consider(kCampaignDefendTarget, campaignDefendPos_,
                     true);
    }
    bool seesTarget = seenId != 0xFFFFFFFFu;
    const Vec3 toTarget = targetPos - bot.position;
    if (seesTarget) {
        if (bot.state != BotState::Combat || bot.targetId != seenId)
            bot.reactionTimer = std::max(
                bot.reactionTimer,
                skill.reactionSec /
                    (bot.campaign
                         ? std::max(0.1f, campaignRun_.params()
                                              .enemyReactionMul)
                         : 1.0f));
        bot.state = BotState::Combat;
        bot.targetId = seenId;
        bot.lastKnownPlayer = targetPos;
        bot.loseTimer = 0.0f;
    } else if (bot.state == BotState::Combat) {
        bot.loseTimer += dt;
        // Target died/downed or vanished: back to follow/patrol.
        bool targetAlive = false;
        if (bot.targetId == 0)
            targetAlive = player.s.alive && !player.s.downed;
        else if (IsRemoteAttacker(bot.targetId)) {
            for (const RemotePlayer& r : remotes_)
                if (r.id == bot.targetId - kRemoteAttackerBase)
                    targetAlive = r.alive && !r.downed;
        } else if (bot.targetId - 1 < bots_.size())
            targetAlive = bots_[bot.targetId - 1].alive &&
                          !bots_[bot.targetId - 1].downed;
        if (bot.loseTimer > skill.loseTargetSec || !targetAlive) {
            bot.state = bot.isSquadmate ? BotState::Follow
                                        : BotState::Patrol;
            bot.targetId = 0xFFFFFFFFu;
            bot.repathTimer = 0.0f;
        }
        targetPos = bot.lastKnownPlayer;
        distTarget = Vec3{targetPos.x - bot.position.x,
                          targetPos.y - bot.position.y, 0}.Length();
    }
    // Campaign guard leash: dragged too far from the anchor (or
    // the player has left the guard's ground), drop aggro and
    // return to post instead of camping the respawn / chasing
    // across the map. Movement below walks it back to the anchor.
    if (bot.campaign && campaignActive_ && bot.campaignLeashed &&
        bot.state == BotState::Combat) {
        Vec3 fromAnchor = bot.position - bot.campaignAnchor;
        fromAnchor.z = 0.0f;
        Vec3 playerFromAnchor =
            player.s.position - bot.campaignAnchor;
        playerFromAnchor.z = 0.0f;
        if (fromAnchor.Length() > kCampaignLeashRadius ||
            (bot.targetId == 0 &&
             playerFromAnchor.Length() >
                 kCampaignLeashAggroRadius)) {
            bot.state = BotState::Patrol;
            bot.targetId = 0xFFFFFFFFu;
            bot.lastKnownPlayer = bot.campaignAnchor;
            bot.moveTarget = bot.campaignAnchor;
            bot.loseTimer = 0.0f;
            bot.burstTimer = 0.0f;
            bot.pauseTimer =
                std::max(bot.pauseTimer, 1.0f);
            bot.reactionTimer =
                std::max(bot.reactionTimer, 1.0f);
            seesTarget = false;
            seenId = 0xFFFFFFFFu;
            distTarget = 1e9f;
        }
    }
    // Formation leader anchor. While spectating (player dead) the
    // squad must not camp the corpse: follow the lowest-slot
    // living squadmate instead, or head for the zone when alone.
    Vec3 leaderPos = player.s.position;
    float leaderYaw = player.s.yawDeg;
    Vec3 leaderVel = player.s.velocity;
    if (bot.isSquadmate && !player.s.alive) {
        const Bot* anchor = nullptr;
        for (const Bot& other : bots_) {
            if (!other.isSquadmate || other.id == bot.id ||
                !other.alive || other.downed)
                continue;
            if (!anchor || other.squadSlot < anchor->squadSlot)
                anchor = &other;
        }
        if (anchor) {
            leaderPos = anchor->position;
            leaderYaw = anchor->yawDeg;
        } else {
            leaderPos = br_.zone.s.targetCenter;
            leaderPos.z = bot.position.z;
            Vec3 to = leaderPos - bot.position;
            leaderYaw = to.Length() > 1.0f ? YawOf(to) : bot.yawDeg;
        }
        leaderVel = Vec3{};
    }
    // Squad leash: don't chase a fight away from the leader.
    if (bot.isSquadmate && bot.state == BotState::Combat &&
        (leaderPos - bot.position).Length() > 45.0f &&
        distTarget > 15.0f) {
        bot.state = BotState::Follow;
        bot.targetId = 0xFFFFFFFFu;
    }

    // Revive duty: the nearest living bot of the squad goes for a
    // downed teammate (player included), unless an enemy is close.
    // Other squadmates keep fighting / following (cover).
    Bot* reviveBotTarget = nullptr;
    bool revivePlayerTarget = false;
    Vec3 revivePos;
    {
        float bestDowned = 1e9f;
        auto considerDowned = [&](Vec3 pos, Bot* asBot, bool asPlayer) {
            float d = (pos - bot.position).Length();
            if (d >= bestDowned) return;
            // Am I the nearest living bot of my squad to them?
            for (const Bot& other : bots_) {
                if (other.id == bot.id || !other.alive ||
                    other.downed || other.squadId != bot.squadId)
                    continue;
                if ((pos - other.position).Length() < d - 0.01f)
                    return;
            }
            bestDowned = d;
            revivePos = pos;
            reviveBotTarget = asBot;
            revivePlayerTarget = asPlayer;
        };
        if (bot.isSquadmate && player.s.alive && player.s.downed &&
            !(squad_.ReviveActive() &&
              squad_.ReviveReviverId() == LocalSquadId()))
            considerDowned(player.s.position, nullptr, true);
        for (Bot& other : bots_)
            if (other.id != bot.id && other.alive && other.downed &&
                other.squadId == bot.squadId)
                considerDowned(other.position, &other, false);
        const bool enemyClose = seesTarget && distTarget < 18.0f;
        if ((reviveBotTarget || revivePlayerTarget) && !enemyClose)
            bot.state = BotState::Revive;
        else if (bot.state == BotState::Revive) {
            bot.state = bot.isSquadmate ? BotState::Follow
                                        : BotState::Patrol;
            bot.reviveTargetId = 0xFFFFFFFFu;
            bot.reviveProgress = 0.0f;
        }
    }
    // Zone pressure: head for the circle when outside / shrinking.
    const bool zoneThreat = match.zoneEnabled &&
        (br_.zone.s.DistanceOutside(bot.position) > 0.0f ||
         (br_.zone.s.shrinking &&
          br_.zone.s.DistanceOutside(bot.position) > -8.0f));

    // Emotes: patrol pauses + post-kill celebrations. Seeing a
    // target or zone pressure cancels; sit is capped (no forever).
    bot.emoteCooldown = std::max(0.0f, bot.emoteCooldown - dt);
    if (bot.emote.active()) {
        bot.emote.tick(dt);
        if (bot.emote.time > 4.0f) bot.emote.stop();
        if (seesTarget || zoneThreat) bot.emote.stop();
    } else if (bot.state == BotState::Patrol && !seesTarget &&
               !zoneThreat && bot.emoteCooldown <= 0.0f) {
        bot.emote.play(engine::lobby::emoteForSeed(bot.id * 31u +
                                                   match.seed));
        bot.emoteCooldown = RandRange(16.0f, 34.0f);
    }
    const bool emoting = bot.emote.active();

    Vec3 wishDir{};
    float speed = 2.3f;
    float desiredYaw = bot.yawDeg;
    if (bot.state == BotState::Revive &&
        (reviveBotTarget || revivePlayerTarget)) {
        // Go to the downed teammate and channel. Squad bots use
        // the shared Squad channel (TickSquad); enemy bots channel
        // on their own fields here.
        Vec3 to = revivePos - bot.position;
        to.z = 0.0f;
        const float dist = to.Length();
        desiredYaw = dist > 0.1f ? YawOf(to) : bot.yawDeg;
        if (dist > 1.4f) {
            wishDir = to;
            speed = dist > 14.0f ? 7.0f : 5.2f;
            bot.reviveProgress = 0.0f;
        } else {
            wishDir = {};
            speed = 0.0f;
            if (!bot.isSquadmate && reviveBotTarget) {
                if (bot.reviveTargetId != reviveBotTarget->id) {
                    bot.reviveTargetId = reviveBotTarget->id;
                    bot.reviveProgress = 0.0f;
                }
                bot.reviveProgress += dt;
                if (bot.reviveProgress >= squad_.cfg.reviveTimeSec)
                    ReviveBot(*reviveBotTarget);
            }
        }
    } else if (bot.isSquadmate &&
               bot.state != BotState::Combat) {
        // Formation follow / ping order / hold during drop.
        bot.state = BotState::Follow;
        if (Dropping()) {
            wishDir = {};
            speed = 0.0f;
            desiredYaw = bot.yawDeg;
        } else if (bot.squadOrderTimer > 0.0f && player.s.alive &&
                   (player.s.position - bot.position).Length() <
                       45.0f) {
            Vec3 to = bot.squadOrderTarget - bot.position;
            to.z = 0.0f;
            const float dist = to.Length();
            if (dist > 1.5f) {
                wishDir = to;
                speed = dist > 14.0f ? 7.4f : 5.6f;
                desiredYaw = YawOf(to);
            } else {
                wishDir = {};
                speed = 0.0f;
                desiredYaw = player.s.yawDeg;
            }
        } else {
            bot.squadOrderTimer = 0.0f;
            game::FollowConfig followCfg;
            followCfg.formation = match.squadFormation;
            followCfg.spacing = match.squadSpacing;
            game::FollowCommand cmd = game::ComputeFollow(
                bot.position, leaderPos, leaderYaw, leaderVel,
                bot.squadSlot, followCfg);
            if (cmd.teleportSuggested && !seesTarget) {
                // Hopelessly behind (vehicle/drop): regroup.
                Vec3 at = cmd.target;
                float ground =
                    map.world.GroundHeight(at + Vec3{0, 0, 2.0f});
                if (ground > -1e5f) at.z = ground + 0.05f;
                if (!map.world.PointInBrush(at + Vec3{0, 0, 0.6f})) {
                    bot.position = at;
                    bot.velocity = {};
                }
            }
            wishDir = cmd.moveDir;
            speed = cmd.speed;
            desiredYaw = cmd.desiredYawDeg;
            // Separation from squadmates + player.
            std::vector<Vec3> nearby{player.s.position};
            for (const Bot& other : bots_)
                if (other.isSquadmate && other.id != bot.id &&
                    other.alive)
                    nearby.push_back(other.position);
            Vec3 push = game::SeparationOffset(bot.position, nearby);
            if (push.Length() > 0.01f && speed > 0.0f)
                wishDir = wishDir + push * 0.8f;
            if (zoneThreat && !cmd.holdPosition)
                speed = std::max(speed, 5.6f);
        }
    } else if (bot.state == BotState::Combat) {
        desiredYaw = YawOf(toTarget);
        // Strafe, keep 8-25 m engagement band.
        bot.strafeTimer -= dt;
        if (bot.strafeTimer <= 0.0f) {
            bot.strafeTimer = RandRange(0.7f, 1.5f);
            bot.strafeDir = Rand01(this) < 0.5f ? -1.0f : 1.0f;
        }
        Vec3 fwd = toTarget.Normalized();
        Vec3 side{-fwd.y, fwd.x, 0};
        float rangeBias = distTarget > 25.0f ? 0.8f
                        : distTarget < 8.0f  ? -0.6f
                                             : 0.0f;
        wishDir = side * bot.strafeDir + fwd * rangeBias;
        if (!seesTarget) wishDir = (bot.lastKnownPlayer - bot.position);
        speed = skill.strafeSpeed;
        if (BotMeleeOnly(bot)) {
            // Infected / knife rung: sprint straight at the prey.
            wishDir = seesTarget ? toTarget
                                 : (bot.lastKnownPlayer - bot.position);
            speed = 6.0f;
            if (bot.infected)
                speed *= mode_.cfg.infectedSpeedScale;
        }
    } else if (bot.campaign && campaignActive_) {
        // Mission hostiles advance on their objective (player or
        // escort/defend entity) and hold an engagement ring;
        // combat strafe above takes over once they see a target.
        // Leashed objective guards instead hold their anchor ring
        // (returning if dragged out), and every campaign bot
        // holds position during its spawn grace so a fresh wave /
        // guard ring never rushes the player on frame one.
        if (bot.campaignLeashed || bot.spawnGraceTimer > 0.0f) {
            Vec3 toAnchor = bot.campaignAnchor - bot.position;
            toAnchor.z = 0.0f;
            bot.moveTarget = bot.campaignAnchor;
            if (bot.campaignLeashed && toAnchor.Length() > 28.0f) {
                wishDir = toAnchor;
                desiredYaw = YawOf(toAnchor);
                speed = 4.8f;
            } else {
                wishDir = {};
                speed = 0.0f;
                Vec3 toPlayer = player.s.position - bot.position;
                toPlayer.z = 0.0f;
                if (toPlayer.Length() > 0.5f)
                    desiredYaw = YawOf(toPlayer);
            }
        } else {
        Vec3 objective = CampaignBotObjective(bot);
        Vec3 to = objective - bot.position;
        to.z = 0.0f;
        bot.moveTarget = objective;
        if (to.Length() > 16.0f) {
            wishDir = to;
            desiredYaw = YawOf(to);
            speed = 4.8f;
        } else {
            wishDir = {};
            speed = 0.0f;
            if (to.Length() > 0.5f) desiredYaw = YawOf(to);
        }
        }
    } else if (mode_.Active() && !matchOver_) {
        // Arcade objective movement: Domination bots push the
        // nearest point they do not hold (spread by id), everyone
        // else hunts the nearest opponent; survivors keep away
        // from the nearest infected.
        Vec3 objective = bot.position;
        float objectiveSpeed = 4.6f;
        bool haveObjective = false;
        if (mode_.kind == game::ModeKind::Domination &&
            !mode_.points.empty()) {
            const game::CapturePoint* best = nullptr;
            float bestScore = 1e18f;
            for (size_t i = 0; i < mode_.points.size(); ++i) {
                const game::CapturePoint& cp = mode_.points[i];
                if (cp.owner == bot.team && !cp.contested) continue;
                float d = (cp.position - bot.position).Length();
                // Spread the team across points instead of a blob.
                float score = d + float((bot.id + i) % 3) * 6.0f;
                if (cp.contested) score -= 8.0f;
                if (score < bestScore) {
                    bestScore = score;
                    best = &cp;
                }
            }
            if (best) {
                objective = best->position;
                haveObjective = true;
                // Already on the point: hold inside the radius.
                Vec3 d = objective - bot.position;
                d.z = 0.0f;
                if (d.Length() < best->radius * 0.55f)
                    objectiveSpeed = 0.0f;
            }
        }
        if (!haveObjective) {
            const game::ModePlayer* nearest = nullptr;
            float nearestDist = 1e18f;
            for (const game::ModePlayer& other : mode_.players) {
                if (other.id == bot.id || !other.alive) continue;
                if (other.team == bot.team) continue;
                float d = (other.position - bot.position).Length();
                if (d < nearestDist) {
                    nearestDist = d;
                    nearest = &other;
                }
            }
            if (nearest) {
                objective = nearest->position;
                haveObjective = true;
                if (mode_.kind == game::ModeKind::Infection &&
                    !bot.infected) {
                    // Survivor: back away when infected close in,
                    // otherwise hold ground and shoot.
                    if (nearestDist < 14.0f) {
                        Vec3 away = bot.position - objective;
                        away.z = 0.0f;
                        objective = bot.position +
                                    away.Normalized() * 12.0f;
                        objectiveSpeed = 5.4f;
                    } else {
                        objectiveSpeed = 0.0f;
                    }
                }
            }
        }
        Vec3 toObjective = objective - bot.position;
        toObjective.z = 0.0f;
        if (haveObjective && toObjective.Length() > 1.2f &&
            objectiveSpeed > 0.0f) {
            wishDir = toObjective;
            desiredYaw = YawOf(toObjective);
            speed = objectiveSpeed;
            if (bot.infected)
                speed *= mode_.cfg.infectedSpeedScale;
        } else {
            wishDir = {};
            speed = 0.0f;
            // Face the nearest opponent while holding.
            if (haveObjective && toObjective.Length() > 0.5f)
                desiredYaw = YawOf(toObjective);
        }
        bot.moveTarget = objective;
    } else {
        bot.repathTimer -= dt;
        Vec3 toTarget = bot.moveTarget - bot.position;
        toTarget.z = 0;
        if (bot.repathTimer <= 0.0f || toTarget.Length() < 1.2f) {
            bot.repathTimer = RandRange(4.0f, 9.0f);
            bot.moveTarget = zoneThreat
                ? br_.zone.s.targetCenter +
                      Vec3{RandRange(-0.4f, 0.4f) * br_.zone.s.targetRadius,
                           RandRange(-0.4f, 0.4f) * br_.zone.s.targetRadius,
                           0}
                : RandomGroundPoint(0.0f);
            float ground = map.world.GroundHeight(
                bot.moveTarget + Vec3{0, 0, 2.0f});
            if (ground > -1e5f) bot.moveTarget.z = ground;
            toTarget = bot.moveTarget - bot.position;
            toTarget.z = 0;
        }
        wishDir = toTarget;
        if (wishDir.Length() > 0.1f) desiredYaw = YawOf(wishDir);
        speed = zoneThreat ? 4.4f : 2.3f;
    }
    if (emoting) { wishDir = {}; speed = 0.0f; desiredYaw = bot.yawDeg; }
    if (wishDir.Length() > 0.01f) wishDir = wishDir.Normalized();
    else wishDir = {};

    // Turn toward desired yaw (combat snap, patrol lazy).
    float turnRate = bot.state == BotState::Combat
                         ? skill.turnRateDeg
                     : bot.isSquadmate               ? 260.0f
                                                     : 140.0f;
    float dyaw = AngleDiffDeg(desiredYaw, bot.yawDeg);
    bot.yawDeg += Clamp(dyaw, -turnRate * dt, turnRate * dt);

    // Move with capsule collision + gravity. Explosion knockback
    // rides on top and decays fast.
    bot.velocity.x = wishDir.x * speed + bot.knockback.x;
    bot.velocity.y = wishDir.y * speed + bot.knockback.y;
    if (bot.knockback.z > 0.0f && bot.grounded) {
        bot.velocity.z = bot.knockback.z;
        bot.grounded = false;
    }
    bot.knockback = bot.knockback *
                    std::max(0.0f, 1.0f - dt * 6.0f);
    if (bot.grounded) bot.velocity.z = -1.0f;
    else bot.velocity.z -= 14.5f * dt;
    physics::Capsule cap = bot.BodyCapsule();
    auto sweep = map.world.MoveCapsule(cap, bot.velocity, dt);
    bot.position = sweep.position;
    bot.velocity = sweep.velocity;
    bot.grounded = sweep.grounded;
    float ground = map.world.GroundHeight(bot.position + Vec3{0, 0, 0.1f});
    if (ground > -1e5f && bot.position.z < ground)
        bot.position.z = ground;
    const float prevWalkPhase = bot.walkPhase;
    bot.walkPhase += speed * dt * 2.2f *
                     (wishDir.Length() > 0.1f ? 1.0f : 0.0f);
    if (bot.grounded &&
        (int)(prevWalkPhase / kPi) != (int)(bot.walkPhase / kPi) &&
        (bot.position - player.s.position).Length() < 35.0f)
        EmitSound(SoundEventType::BotFootstep, bot.position, false, 0, 0.5f,
                  RandRange(0.9f, 1.1f));

    // Fire: bursts with pauses, aim error grows with distance;
    // every knob comes from the bot's skill preset.
    bot.reactionTimer = std::max(0.0f, bot.reactionTimer - dt);
    bot.meleeCooldown = std::max(0.0f, bot.meleeCooldown - dt);
    if (BotMeleeOnly(bot) && !matchOver_ &&
        bot.state == BotState::Combat && seesTarget &&
        bot.spawnGraceTimer <= 0.0f &&
        distTarget < 2.1f && bot.meleeCooldown <= 0.0f) {
        bot.meleeCooldown = 0.8f;
        EmitSound(SoundEventType::ThrowItem, bot.position, false, 0,
                  0.7f, 0.9f);
        if (seenId == 0) {
            DamagePlayer(1000.0f, bot.id,
                         bot.infected ? "infected" : "knife",
                         bot.infected ? "INFECTED" : "KNIFE");
        } else if (Bot* victim = BotById(seenId)) {
            DamageBot(*victim, 1000.0f, bot.id,
                      bot.infected ? "INFECTED" : "KNIFE");
        }
    }
    if (!BotMeleeOnly(bot) && !emoting && !bot.blind.Blinded() &&
        bot.state == BotState::Combat && seesTarget &&
        bot.reactionTimer <= 0.0f &&
        !(bot.campaign && campaignActive_ &&
          (bot.spawnGraceTimer > 0.0f ||
           (seenId == 0 &&
            campaignSpawnProtectionTimer_ > 0.0f))) &&
        distTarget < skill.engageRange) {
        if (bot.pauseTimer > 0.0f) {
            bot.pauseTimer -= dt;
        } else {
            if (bot.burstTimer <= 0.0f)
                bot.burstTimer =
                    RandRange(skill.burstMinSec, skill.burstMaxSec);
            bot.burstTimer -= dt;
            if (bot.burstTimer <= 0.0f)
                bot.pauseTimer =
                    RandRange(skill.pauseMinSec, skill.pauseMaxSec);
            Vec3 aim = targetPos + Vec3{0, 0, 1.15f};
            float err = skill.aimErrorBase +
                        distTarget * skill.aimErrorPerMeter;
            if (bot.campaign && campaignActive_)
                err /= std::max(
                    0.1f, campaignRun_.params().enemyAccuracyMul);
            aim.x += RandRange(-err, err);
            aim.y += RandRange(-err, err);
            aim.z += RandRange(-err * 0.6f, err * 0.6f);
            Vec3 eye = bot.Eye();
            Vec3 dir = (aim - eye).Normalized();
            game::ShotResult shot = bot.weapon.TryFire(
                true, true, skill.adsBlend, skill.spreadScale, eye,
                dir, &map.world, bot.entity, &Rand01, this);
            if (shot.fired) {
                ++bot.shotsFired;
                EmitSound(SoundEventType::Gunshot, bot.Eye(), false, 0, 0.9f,
                          RandRange(0.96f, 1.04f));
                bot.muzzleFlash = 0.045f;
                for (auto& p : shot.projectiles)
                    projectiles_.push_back(p);
                for (const auto& hit : shot.hits)
                    ApplyHit(hit, bot.weapon.DamageAt(hit.dist,
                                                      hit.damageScale),
                             bot.entity);
            }
            if (bot.weapon.mag <= 0 && bot.weapon.StartReload())
                EmitSound(SoundEventType::Reload, bot.position, false, 0, 0.5f);
        }
    } else {
        bot.burstTimer = 0.0f;
        bot.pauseTimer = std::max(0.0f, bot.pauseTimer - dt);
    }
}


// ---- arcade modes (game/modes.h) ------------------------------------
// Session side of TDM / Domination / Gun Game / Infection: roster
// + spawn bases + capture points in SetupModeMatch (called from
// StartMatch), per-tick state machine + respawns + local melee in
// TickModes, body-side effects of ModeEvents in ProcessModeEvents.

int MapSession::TeamOfId(uint32_t id) const {
    if (IsRemoteAttacker(id)) return 0; // LAN party, like local
    if (mode_.Active()) return mode_.TeamOf(id);
    if (id == 0) return 0;
    if (id - 1 < bots_.size()) return bots_[id - 1].squadId;
    return -1;
}

bool MapSession::BotMeleeOnly(const Bot& bot) const {
    return mode_.Active() && mode_.MeleeOnly(bot.id);
}

void MapSession::SetupModeMatch(Vec3 center, float mapRadius) {
    // Spawn bases: team 0 at the player spawn, team 1 at the
    // authored spawn farthest from it (or the mirrored point
    // across the map centre), each with a small ring of offsets.
    auto groundSnap = [this](Vec3 p) {
        float ground = map.world.GroundHeight(p + Vec3{0, 0, 2.0f});
        if (ground > -1e5f) p.z = ground + 0.05f;
        return p;
    };
    Vec3 base0 = player.s.position;
    Vec3 base1 = center * 2.0f - base0;
    float bestDist = (base1 - base0).Length();
    for (const auto& spawn : map.data->spawns) {
        float d = (spawn.origin - base0).Length();
        if (d > bestDist) {
            bestDist = d;
            base1 = spawn.origin;
        }
    }
    for (const Vec3& p : match.spawnPoints) {
        float d = (p - base0).Length();
        if (d > bestDist) {
            bestDist = d;
            base1 = p;
        }
    }
    base1 = groundSnap(base1);
    if (map.world.PointInBrush(base1 + Vec3{0, 0, 0.6f}))
        base1 = groundSnap(center);
    const Vec3 bases[2] = {base0, base1};
    for (int team = 0; team < 2; ++team) {
        modeSpawns_[team].clear();
        modeSpawns_[team].push_back(bases[team]);
        for (int i = 0; i < 7; ++i) {
            float ang = float(i) / 7.0f * 2.0f * kPi;
            Vec3 at = bases[team] + Vec3{std::cos(ang) * 2.2f,
                                         std::sin(ang) * 2.2f, 0};
            at = groundSnap(at);
            if (!map.world.PointInBrush(at + Vec3{0, 0, 0.6f}))
                modeSpawns_[team].push_back(at);
        }
    }
    modeSpawnCursor_ = 0;
    prevModeMeleeFire_ = false;
    modeMeleeCooldown_ = 0.0f;

    // Roster mirrors bots_ (already built by StartMatch): player
    // team 0 / FFA unique / survivor; bots carry their team.
    std::vector<game::ModePlayer> roster;
    game::ModePlayer local;
    local.id = 0;
    local.name = match.playerName;
    local.team = 0;
    local.position = player.s.position;
    roster.push_back(local);
    for (const Bot& bot : bots_) {
        game::ModePlayer row;
        row.id = bot.id;
        row.name = bot.name;
        row.team = bot.team;
        row.position = bot.position;
        roster.push_back(row);
    }

    // Domination points: B at the centre, A/C toward each base
    // along the base axis, radius scaled to the map.
    game::ModeConfig cfg = match.modeConfig;
    cfg.seed = match.seed ^ 0xA11CEu;
    std::vector<Vec3> capturePositions;
    if (match.mode == game::ModeKind::Domination) {
        cfg.captureRadius =
            Clamp(mapRadius * 0.16f, 2.5f, 12.0f);
        Vec3 axis = base1 - base0;
        axis.z = 0.0f;
        float len = axis.Length();
        axis = len > 1.0f ? axis / len : Vec3{1, 0, 0};
        float reach = std::min(mapRadius * 0.55f, len * 0.32f);
        reach = std::max(reach, cfg.captureRadius * 1.6f);
        capturePositions = {groundSnap(center - axis * reach),
                            groundSnap(center),
                            groundSnap(center + axis * reach)};
    }
    mode_.Init(match.mode, cfg, roster, capturePositions);

    consumables_.Clear(); // no throwables/heals in arcade modes
    // Arcade health regen (BR heals via consumables only).
    player.cfg.healthRegenDelay = 4.0f;
    player.cfg.healthRegenRate = 20.0f;
    // Start first: loadouts gate on mode_.Active(), and a zero
    // infection delay picks the first infected here.
    ProcessModeEvents(mode_.Start());
    ApplyModeLoadout(0);
    for (Bot& bot : bots_) ApplyModeLoadout(bot.id);
    Log(LogLevel::Info, "mode: %s - %s, %zu players%s",
        game::ModeKindName(match.mode),
        mode_.cfg.Summary(match.mode).c_str(), roster.size(),
        match.mode == game::ModeKind::Domination
            ? " (points A/B/C)"
            : "");
}

void MapSession::ApplyModeLoadout(uint32_t id) {
    if (!mode_.Active()) return;
    const game::ModePlayer* row = mode_.Player(id);
    if (!row) return;
    if (id == 0) {
        playerGear_.Clear();
        if (mode_.kind == game::ModeKind::GunGame) {
            int catalog = mode_.StageOf(0).catalogId;
            if (catalog >= 0) {
                weaponIds_[0] = catalog;
                weapons_[0].Init(&MapCatalogWeaponDef(catalog),
                                 MapCatalogReserveAmmo(catalog) * 2);
            }
            weaponIndex_ = 0;
            drawTimer_ = weapons_[0].def->drawTime;
        } else if (row->infected) {
            player.s.speedScale = mode_.cfg.infectedSpeedScale;
        } else {
            // TDM / Domination / Infection survivor: AR + SMG +
            // pistol, deep reserve (no loot to scavenge).
            static const int kSlots[kWeaponSlots] = {0, 1, 4};
            for (int i = 0; i < kWeaponSlots; ++i) {
                weaponIds_[i] = kSlots[i];
                weapons_[i].Init(
                    &MapCatalogWeaponDef(kSlots[i]),
                    MapCatalogReserveAmmo(kSlots[i]) * 2);
            }
            weaponIndex_ = 0;
            drawTimer_ = weapons_[0].def->drawTime;
            player.s.speedScale = mode_.cfg.survivorSpeedScale;
        }
        return;
    }
    Bot* bot = BotById(id);
    if (!bot) return;
    bot->gear.Clear();
    bot->armor = 0.0f;
    // Team trim: blue teammates, red enemies (infected green is
    // set on conversion; Gun Game keeps the random outfit).
    if (game::IsTeamMode(mode_.kind))
        bot->look.accent = row->team == 0 ? 0x4da3ff : 0xff5040;
    bot->infected = row->infected;
    bot->team = row->team;
    bot->squadId = row->team;
    int catalog = 0; // AR
    if (mode_.kind == game::ModeKind::GunGame)
        catalog = std::max(0, mode_.StageOf(id).catalogId);
    bot->weapon.Init(&MapCatalogWeaponDef(catalog), 999);
}

Vec3 MapSession::ModeSpawnPoint(int team, uint32_t id) {
    // Prefer the spawn farthest from living opponents (classic
    // anti-spawn-camp), rotating ties via the cursor.
    std::vector<Vec3> candidates;
    if (game::IsTeamMode(mode_.kind) && (team == 0 || team == 1)) {
        candidates = modeSpawns_[team];
    } else {
        candidates = modeSpawns_[0];
        candidates.insert(candidates.end(), modeSpawns_[1].begin(),
                          modeSpawns_[1].end());
        for (const auto& spawn : map.data->spawns)
            candidates.push_back(spawn.origin);
    }
    if (candidates.empty()) return player.s.position;
    Vec3 best = candidates[modeSpawnCursor_ % candidates.size()];
    float bestScore = -1.0f;
    for (size_t i = 0; i < candidates.size(); ++i) {
        Vec3 at = candidates[(i + modeSpawnCursor_) %
                             candidates.size()];
        float nearestEnemy = 1e9f;
        for (const game::ModePlayer& p : mode_.players) {
            if (!p.alive || p.id == id) continue;
            // Team modes avoid enemies; FFA / Infection spread
            // away from everyone (infection starts one-sided).
            if (game::IsTeamMode(mode_.kind) && p.team == team)
                continue;
            float d = (p.position - at).Length();
            nearestEnemy = std::min(nearestEnemy, d);
        }
        if (nearestEnemy > bestScore) {
            bestScore = nearestEnemy;
            best = at;
        }
    }
    ++modeSpawnCursor_;
    float ground = map.world.GroundHeight(best + Vec3{0, 0, 2.0f});
    if (ground > -1e5f) best.z = ground + 0.05f;
    return best;
}

void MapSession::RespawnModePlayer(uint32_t id) {
    const game::ModePlayer* row = mode_.Player(id);
    if (!row || matchOver_) return;
    Vec3 at = ModeSpawnPoint(row->team, id);
    if (id == 0) {
        player.Spawn(at, player.s.yawDeg);
        player.s.entity = 1;
        player.s.speedScale = row->infected
                                  ? mode_.cfg.infectedSpeedScale
                                  : mode_.cfg.survivorSpeedScale;
        if (row->infected) player.s.health = mode_.cfg.infectedHealth;
        adsBlend_ = 0.0f;
        inventoryOpen_ = false;
        throwableMode_ = false;
        CancelConsumableUse();
        killFeed_ = "RESPAWNED";
        killFeedTimer_ = 2.0f;
    } else if (Bot* bot = BotById(id)) {
        bot->position = at;
        bot->velocity = {};
        bot->alive = true;
        bot->downed = false;
        bot->health = row->infected ? mode_.cfg.infectedHealth
                                    : 100.0f;
        bot->state = BotState::Patrol;
        bot->targetId = 0xFFFFFFFFu;
        bot->deathTime = 0.0f;
        bot->bleedoutRemaining = 0.0f;
        bot->moveTarget = at;
        bot->repathTimer = 0.0f;
        bot->emote.stop();
    } else {
        return;
    }
    ApplyModeLoadout(id);
    mode_.MarkRespawned(id);
    for (auto& rec : br_.players)
        if (rec.id == id) {
            rec.alive = true;
            rec.downed = false;
            rec.health = id == 0 ? player.s.health
                                 : BotById(id)->health;
            rec.position = at;
        }
    br_.Recount();
    EmitSound(SoundEventType::Revive, at, id == 0, 0, 0.7f);
}

void MapSession::ConvertBotToInfected(Bot& bot, uint32_t attackerId) {
    ProcessModeEvents(mode_.ConvertToInfected(bot.id, attackerId));
    bot.infected = true;
    bot.team = 1;
    bot.squadId = 1;
    bot.isSquadmate = false;
    bot.alive = true;
    bot.downed = false;
    bot.health = mode_.cfg.infectedHealth;
    bot.state = BotState::Patrol;
    bot.targetId = 0xFFFFFFFFu;
    // Sickly green mannequin so infected read at a glance.
    bot.look.torso = 0x3d5c2e;
    bot.look.legs = 0x2e4423;
    bot.look.skin = 0x9db380;
    bot.look.accent = 0x7ee06b;
    ApplyModeLoadout(bot.id);
    EmitSound(SoundEventType::Downed, bot.position, false, 0, 0.9f,
              0.7f);
    FinishModeMatchIfEnded();
}

void MapSession::ConvertPlayerToInfected(uint32_t attackerId) {
    ProcessModeEvents(mode_.ConvertToInfected(0, attackerId));
    player.s.alive = true;
    player.s.downed = false;
    player.s.health = mode_.cfg.infectedHealth;
    player.s.speedScale = mode_.cfg.infectedSpeedScale;
    adsBlend_ = 0.0f;
    throwableMode_ = false;
    CancelConsumableUse();
    killFeed_ = "YOU ARE INFECTED - HUNT THE SURVIVORS";
    killFeedTimer_ = 5.0f;
    EmitSound(SoundEventType::Downed, player.s.position, true, 0,
              1.0f, 0.7f);
    FinishModeMatchIfEnded();
}

void MapSession::ProcessModeEvents(
    const std::vector<game::ModeEvent>& events) {
    using Type = game::ModeEvent::Type;
    for (const game::ModeEvent& ev : events) {
        switch (ev.type) {
            case Type::RespawnReady:
                RespawnModePlayer(ev.actor);
                break;
            case Type::StageUp:
            case Type::Demoted: {
                uint32_t who = ev.type == Type::StageUp ? ev.actor
                                                        : ev.victim;
                ApplyModeLoadout(who);
                if (who == 0 && !ev.text.empty()) {
                    SetPickupMessage(ev.text, 2.5f);
                    EmitSound(SoundEventType::WeaponSwitch, Eye(),
                              true, CurrentWeaponId(), 0.9f, 1.2f);
                } else if (!ev.text.empty()) {
                    killFeed_ = ev.text;
                    killFeedTimer_ = 3.0f;
                }
                break;
            }
            case Type::FirstInfected:
                if (ev.actor == 0) {
                    player.s.health = mode_.cfg.infectedHealth;
                    player.s.speedScale =
                        mode_.cfg.infectedSpeedScale;
                    killFeed_ = "YOU ARE THE FIRST INFECTED";
                    killFeedTimer_ = 5.0f;
                } else if (Bot* bot = BotById(ev.actor)) {
                    bot->infected = true;
                    bot->team = 1;
                    bot->squadId = 1;
                    bot->health = mode_.cfg.infectedHealth;
                    bot->look.torso = 0x3d5c2e;
                    bot->look.legs = 0x2e4423;
                    bot->look.skin = 0x9db380;
                    bot->look.accent = 0x7ee06b;
                    ApplyModeLoadout(bot->id);
                    killFeed_ = ev.text;
                    killFeedTimer_ = 4.0f;
                }
                break;
            case Type::Infected:
                // Body-side conversion is applied by the caller
                // (Convert*ToInfected); just the feed here.
                if (ev.victim != 0 && !ev.text.empty()) {
                    killFeed_ = ev.text;
                    killFeedTimer_ = 3.5f;
                }
                break;
            case Type::Captured:
            case Type::Neutralized:
                if (!ev.text.empty()) {
                    killFeed_ = ev.text;
                    killFeedTimer_ = 3.5f;
                    EmitSound(SoundEventType::Pickup,
                              player.s.position, true, 0, 0.8f,
                              ev.type == Type::Captured ? 1.2f
                                                        : 0.8f);
                }
                break;
            case Type::Kill:
            case Type::MatchEnded:
                break; // killfeed set by KillBot/KillPlayer
        }
    }
}

void MapSession::FinishModeMatchIfEnded() {
    if (!mode_.Ended() || matchOver_) return;
    matchOver_ = true;
    placement_ = mode_.LocalPlacement(0);
    localSurvivalSec_ = matchTime_;
    const bool won = mode_.LocalWon(0);
    killFeed_ = mode_.Headline(0);
    killFeedTimer_ = 10.0f;
    Log(LogLevel::Info, "mode: %s over (%s), placement #%d, %d kills",
        game::ModeKindName(mode_.kind), mode_.endReason.c_str(),
        placement_, kills_);
    if (!postMatch_.Active())
        postMatch_.BeginResults(
            BuildCurrentResults(won, false, placement_));
    MaybeSaveReplay(placement_, won);
}

void MapSession::TickModes(const MapInput& input, float dt) {
    if (!mode_.Active()) return;
    // Sync bodies into the state machine, then advance it.
    mode_.SetPosition(0, player.s.position, player.s.alive);
    for (const Bot& bot : bots_)
        mode_.SetPosition(bot.id, bot.position, bot.alive);
    ProcessModeEvents(mode_.Tick(dt));
    FinishModeMatchIfEnded();

    // Local melee: infected touch / Gun Game knife on LMB edge.
    modeMeleeCooldown_ = std::max(0.0f, modeMeleeCooldown_ - dt);
    const bool fireEdge =
        (input.fire || input.firePressed) && !prevModeMeleeFire_;
    prevModeMeleeFire_ = input.fire || input.firePressed;
    if (!matchOver_ && PlayerMeleeOnly() && player.s.alive &&
        fireEdge && modeMeleeCooldown_ <= 0.0f) {
        modeMeleeCooldown_ = 0.55f;
        EmitSound(SoundEventType::ThrowItem, Eye(), true, 0, 0.6f,
                  1.3f);
        Bot* best = nullptr;
        float bestDist = 2.4f;
        Vec3 fwd = player.s.ForwardFlat();
        for (Bot& bot : bots_) {
            if (!bot.alive || bot.downed) continue;
            if (!mode_.CanDamage(0, bot.id)) continue;
            Vec3 to = bot.position - player.s.position;
            to.z = 0.0f;
            float dist = to.Length();
            if (dist > bestDist) continue;
            if (dist > 0.4f &&
                to.Normalized().Dot(fwd) < 0.35f)
                continue; // must be roughly in front
            best = &bot;
            bestDist = dist;
        }
        if (best) {
            hitmarker_ = 0.15f;
            DamageBot(*best, 1000.0f, 0,
                      mode_.kind == game::ModeKind::Infection
                          ? "INFECTED"
                          : "KNIFE");
        }
    }
    // Infected speed survives boost/heal speedScale writes.
    if (mode_.IsInfected(0) && player.s.alive)
        player.s.speedScale = mode_.cfg.infectedSpeedScale;
}

void MapSession::TickMatch(const MapInput& input, float dt) {
    if (!matchStarted_) return;
    matchTime_ += dt;
    // Firing range: targets animate/respawn; reserve ammo and
    // health top up so a drill never stalls on an empty mag.
    if (training_.Enabled()) {
        training_.Tick(dt);
        trainingRefillTimer_ -= dt;
        if (trainingRefillTimer_ <= 0.0f) {
            trainingRefillTimer_ = 2.0f;
            for (int i = 0; i < kWeaponSlots; ++i)
                weapons_[i].reserve =
                    std::max(weapons_[i].reserve,
                             MapCatalogReserveAmmo(weaponIds_[i]));
            if (player.s.alive)
                player.s.health = player.cfg.maxHealth;
            // Range refill: consumables + fresh Lv2 vest so drills
            // can practise throws/heals without looting.
            consumables_.AddThrowable(game::ThrowableKind::Frag, 2);
            consumables_.AddThrowable(game::ThrowableKind::Smoke, 1);
            consumables_.AddThrowable(game::ThrowableKind::Flash, 1);
            consumables_.AddThrowable(game::ThrowableKind::Molotov, 1);
            consumables_.AddHeal(game::HealKind::Bandage, 3);
            consumables_.AddHeal(game::HealKind::EnergyDrink, 1);
            if (!playerGear_.vest.Protecting())
                playerGear_.vest =
                    game::MakeGear(game::GearSlot::Vest, 2);
        }
    }
    pickupTimer_ = std::max(0.0f, pickupTimer_ - dt);
    killFeedTimer_ = std::max(0.0f, killFeedTimer_ - dt);
    for (LootPickup& loot : loot_) loot.bobPhase += dt * 2.4f;

    for (RemotePlayer& r : remotes_) {
        if (r.emote.active()) {
            r.emote.tick(dt);
            if (r.emote.time > 6.0f) r.emote.stop();
        }
    }
    // Arcade state machine (capture/score/respawns/melee) runs
    // before bots so respawned bodies act this tick.
    if (mode_.Active()) TickModes(input, dt);
    // Squad: voice/ping input, bleedout, revive channels.
    TickSquad(input, dt);
    // Bots think/move/fire (their rounds step next tick).
    RebuildHitboxes();
    for (Bot& bot : bots_) TickBot(bot, dt);
    SyncSquadState();
    // Thrown bodies, smoke/fire volumes, burn damage.
    TickThrowables(dt);
    // Story campaign: objective clock/escort/waves/events/respawn.
    if (campaignActive_) TickCampaign(input, dt);
    // Horde: wave/shop clock, spawn batches, shop input, revive.
    if (hordeActive_) TickHorde(input, dt);

    // Sync gamemode records, advance zone + zone damage, read back.
    auto syncOut = [&](uint32_t id, Vec3 pos, float health,
                       bool alive, bool downed) {
        for (auto& rec : br_.players)
            if (rec.id == id) {
                rec.position = pos;
                rec.health = health;
                rec.alive = alive;
                rec.downed = downed;
            }
    };
    syncOut(0, player.s.position, player.s.health, player.s.alive,
            player.s.downed);
    for (const Bot& bot : bots_)
        syncOut(bot.id, bot.position, bot.health, bot.alive,
                bot.downed);
    // Remember pre-zone health to apply the delta through armor etc.
    float playerHealthBefore = player.s.health;
    std::vector<float> botHealthBefore;
    for (const Bot& bot : bots_) botHealthBefore.push_back(bot.health);
    // With no enemy bots BattleRoyale::Update would end the match
    // at once (one squad alive); run the zone alone instead.
    bool hasEnemies = false;
    for (const Bot& bot : bots_)
        if (!bot.isSquadmate) hasEnemies = true;
    int winner = -1;
    if (campaignActive_ || hordeActive_) {
        // CampaignRun/HordeRun owns win/fail; BR is bookkeeping
        // only (its Update would declare a winner when the last
        // guard dies). Zone is off in missions.
        br_.Recount();
    } else if (mode_.Active()) {
        // ModeMatch owns win conditions; zone is off in arcade.
        br_.Recount();
    } else if (!hasEnemies) {
        // Zone clock waits out the drop phase (no bots to run the
        // full BattleRoyale::Update phase machine).
        if (match.zoneEnabled &&
            br_.phase != game::MatchPhase::Drop) {
            br_.zone.Update(dt, &Rand01, this);
            if (player.s.alive &&
                !br_.zone.s.Inside(player.s.position))
                DamagePlayer(br_.zone.s.damagePerSec * dt, 0xFFFFFFFFu,
                             "zone", "ZONE", false, 1.0f);
        }
    } else {
        winner = br_.Update(dt, &Rand01, this);
    }
    if (match.zoneEnabled && player.s.alive) {
        for (const auto& rec : br_.players) {
            if (rec.id == 0 && rec.health < playerHealthBefore) {
                float dmg = playerHealthBefore - std::max(rec.health, 0.0f);
                player.s.health = playerHealthBefore; // re-apply cleanly
                player.s.alive = true;
                DamagePlayer(dmg, 0xFFFFFFFFu, "zone", "ZONE", false, 1.0f);
                if (!player.s.alive)
                    killFeed_ = "ZONE KILLED YOU - #" +
                                std::to_string(placement_);
            }
        }
        for (size_t i = 0; i < bots_.size(); ++i) {
            Bot& bot = bots_[i];
            if (!bot.alive) continue;
            for (const auto& rec : br_.players) {
                if (rec.id == bot.id && rec.health < botHealthBefore[i]) {
                    float dmg = botHealthBefore[i] -
                                std::max(rec.health, 0.0f);
                    bot.health = botHealthBefore[i];
                    bot.alive = true;
                    DamageBot(bot, dmg, 0xFFFFFFFFu, "ZONE");
                    if (!bot.alive)
                        killFeed_ = bot.name + " DIED TO ZONE";
                }
            }
        }
    }
    if (match.zoneEnabled) {
        const bool shrinking = br_.zone.s.shrinking;
        if (shrinking && !zoneWasShrinking_)
            EmitSound(SoundEventType::ZoneWarning, player.s.position, true);
        zoneWasShrinking_ = shrinking;
        zoneWarnTimer_ = std::max(0.0f, zoneWarnTimer_ - dt);
        if (player.s.alive && !br_.zone.s.Inside(player.s.position) &&
            zoneWarnTimer_ <= 0.0f) {
            EmitSound(SoundEventType::ZoneWarning, player.s.position, true,
                      0, 0.8f, 0.85f);
            zoneWarnTimer_ = 4.0f;
        }
    }
    if (winner >= 0 && !matchOver_) {
        if (spectate_.Active()) {
            // Squad won (or the last enemy squad did, after wiping
            // ours): spectate ends into killcam/recap/results at
            // the squad's final placement.
            EndSpectate(winner == 0);
        } else {
            matchOver_ = true;
            placement_ = winner == 0 ? 1 : placement_;
            if (winner == 0) {
                killFeed_ = "WINNER WINNER - #1";
                killFeedTimer_ = 10.0f;
                localSurvivalSec_ = matchTime_;
                Log(LogLevel::Info, "match: player wins, %d kills",
                    kills_);
                if (!postMatch_.Active())
                    postMatch_.BeginResults(
                        BuildCurrentResults(true, false, 1));
                MaybeSaveReplay(1, true);
            }
        }
    }
    br_.Recount();
    if (!mode_.Active() && !campaignActive_) TickAirdrops(dt);
    RecordReplayFrame();
    TickPostMatch(input, dt);
    TickSpectate(input, dt);

    // Loot pickup / weapon swap on E (interact) edge. F swaps
    // weapons too (handled in Tick, vehicle priority). The Tab
    // inventory suppresses interact, so no pickup while it is open.
    const bool interactPressed = input.interact && !prevInteract_;
    prevInteract_ = input.interact;
    // Hold E revives a downed teammate; that beats loot pickup.
    // In a mission, hold E on an Interact objective beats it too.
    if (interactPressed && !RevivePromptTarget() &&
        !CampaignInteractPrompt())
        PickupNearbyLoot();
}

// ---- day/night + weather + editor ----------------------------------------

void MapSession::TickEnvironment(float dt) {
    environment_.Tick(dt);
    const game::EnvironmentState& env = environment_.State();
    rain_.Tick(dt, CameraEye(), env.wind, env.rainIntensity01);
    if (environment_.ConsumeLightningStrike())
        EmitSound(SoundEventType::Thunder, CameraEye(), true, 0,
                  0.9f, RandRange(0.85f, 1.1f));
}

Vec3 MapSession::ComputeEditorAimPoint() const {
    const Vec3 eye = editor_.cameraPos;
    const Vec3 fwd = editor_.Forward();
    physics::Hit hit = map.world.Raycast(
        {eye, fwd, 400.0f}, physics::Layer::World);
    Vec3 point;
    if (hit.hit) {
        point = hit.point;
        if (hit.normal.z < 0.45f) {
            // Aimed at a wall: place on the ground at its base
            // (or the roof/floor below the hit), not mid-wall.
            float ground = map.world.GroundHeight(
                {point.x, point.y, point.z + 0.4f}, 0.5f, 300.0f);
            if (ground > -1e5f) point.z = ground;
        }
    } else {
        point = eye + fwd * 24.0f;
        float ground = map.world.GroundHeight(
            {point.x, point.y, point.z + 40.0f}, 1.0f, 400.0f);
        if (ground > -1e5f) point.z = ground;
    }
    return point;
}

void MapSession::TickEditor(const MapInput& input, float dt) {
    game::EditorInput ein;
    ein.moveForward = input.moveForward;
    ein.moveRight = input.moveRight;
    ein.moveUp = (input.editorUp ? 1.0f : 0.0f) -
                 (input.editorDown ? 1.0f : 0.0f);
    ein.lookDX = input.lookDX;
    ein.lookDY = input.lookDY;
    ein.fast = input.sprint;
    editor_.Tick(ein, dt, mouseSensitivityDeg);
    editorAim_ = ComputeEditorAimPoint();

    if (input.editorCycleKind && !prevEditorCycleKind_)
        editor_.CycleKind(1);
    prevEditorCycleKind_ = input.editorCycleKind;
    if (input.editorCycleVariant != 0)
        editor_.CycleVariant(input.editorCycleVariant);
    if (input.editorRotate != 0)
        editor_.RotateGhost(editor_.angleSnapDeg *
                            float(input.editorRotate));
    if (input.editorScale != 0)
        editor_.ScaleGhost(input.editorScale > 0 ? 1.25f : 0.8f);

    if (input.editorPlace && !prevEditorPlace_) {
        const game::EditorObject placed = editor_.Place(editorAim_);
        ApplyEditorObject(placed);
        EmitSound(SoundEventType::Pickup, placed.position, true, 0,
                  0.7f, 1.3f);
        Log(LogLevel::Info, "editor: placed %s %s #%u at %.1f %.1f %.1f",
            game::EditorKindName(placed.kind),
            game::EditorVariantName(placed.kind, placed.variant),
            placed.id, double(placed.position.x),
            double(placed.position.y), double(placed.position.z));
    }
    prevEditorPlace_ = input.editorPlace;

    if (input.editorDelete && !prevEditorDelete_) {
        const uint32_t removed = editor_.DeleteNearest(editorAim_);
        if (removed) {
            RemoveEditorObjectEntities(removed);
            EmitSound(SoundEventType::Pickup, editorAim_, true, 0,
                      0.7f, 0.7f);
            Log(LogLevel::Info, "editor: deleted object #%u", removed);
        }
    }
    prevEditorDelete_ = input.editorDelete;

    // Brush placement (Shift+LMB held): stamp spaced copies
    // along the aim path - rows of sandbags/trees/walls.
    if (input.editorBrush) {
        if (editor_.TryBrushPlace(editorAim_)) {
            ApplyEditorObject(editor_.layout.objects.back());
            EmitSound(SoundEventType::Pickup, editorAim_, true, 0,
                      0.55f, 1.45f);
        }
    } else {
        editor_.EndBrush();
    }
    // Pick / duplicate / snap cycles.
    if (input.editorPick && !prevEditorPick_)
        editor_.PickNearest(editorAim_);
    prevEditorPick_ = input.editorPick;
    if (input.editorDuplicate && !prevEditorDuplicate_) {
        if (const game::EditorObject* copy =
                editor_.DuplicateAt(editorAim_, editorAim_)) {
            const game::EditorObject placed = *copy;
            ApplyEditorObject(placed);
            EmitSound(SoundEventType::Pickup, placed.position,
                      true, 0, 0.7f, 1.15f);
        }
    }
    prevEditorDuplicate_ = input.editorDuplicate;
    if (input.editorSnapCycle && !prevEditorSnap_)
        editor_.CycleSnapStep();
    prevEditorSnap_ = input.editorSnapCycle;
    if (input.editorAngleSnapCycle && !prevEditorAngleSnap_)
        editor_.CycleAngleSnap();
    prevEditorAngleSnap_ = input.editorAngleSnapCycle;
    // Undo/redo/clear replace the layout wholesale: refresh the
    // live entities from the old id set to the new layout.
    auto layoutIds = [this] {
        std::vector<uint32_t> ids;
        for (const auto& object : editor_.layout.objects)
            ids.push_back(object.id);
        return ids;
    };
    if (input.editorUndo && !prevEditorUndo_) {
        const std::vector<uint32_t> oldIds = layoutIds();
        if (editor_.Undo()) RefreshEditorEntities(oldIds);
    }
    prevEditorUndo_ = input.editorUndo;
    if (input.editorRedo && !prevEditorRedo_) {
        const std::vector<uint32_t> oldIds = layoutIds();
        if (editor_.Redo()) RefreshEditorEntities(oldIds);
    }
    prevEditorRedo_ = input.editorRedo;
    if (input.editorClear && !prevEditorClear_) {
        const std::vector<uint32_t> oldIds = layoutIds();
        if (editor_.ClearAll() > 0) RefreshEditorEntities(oldIds);
    }
    prevEditorClear_ = input.editorClear;

    if (input.editorSave && !prevEditorSave_) {
        std::string error;
        if (SaveEditorLayout(error)) {
            editor_.status = "SAVED " +
                std::to_string(editor_.layout.objects.size()) +
                " OBJECTS - " + match.editorLayoutPath;
            Log(LogLevel::Info, "editor: saved %zu objects to %s",
                editor_.layout.objects.size(),
                match.editorLayoutPath.c_str());
        } else {
            editor_.status = "SAVE FAILED - " + error;
            Log(LogLevel::Warning, "editor: save failed: %s",
                error.c_str());
        }
    }
    prevEditorSave_ = input.editorSave;

    if (input.editorLoad && !prevEditorLoad_) {
        std::string error;
        if (LoadEditorLayout(error)) {
            editor_.status = "LOADED " +
                std::to_string(editor_.layout.objects.size()) +
                " OBJECTS";
            if (!error.empty()) editor_.status += " - " + error;
            Log(LogLevel::Info, "editor: loaded %zu objects from %s",
                editor_.layout.objects.size(),
                match.editorLayoutPath.c_str());
        } else {
            editor_.status = "LOAD FAILED - " + error;
            Log(LogLevel::Warning, "editor: load failed: %s",
                error.c_str());
        }
    }
    prevEditorLoad_ = input.editorLoad;
    editorAim_ = ComputeEditorAimPoint(); // after place/delete
}

namespace {
// Editor collision entity tag (see physics::World::
// RemoveBrushesByEntity). Map brushes are entity 0, bots 100+,
// remotes 10000+, vehicles 50000+, editor 900000+.
constexpr uint32_t kEditorEntityBase = 900000u;

physics::Surface EditorSurface(game::EditorObjectKind kind,
                               int variant) {
    using namespace game;
    if (kind == EditorObjectKind::Building)
        return physics::Surface::Concrete;
    switch (variant) { // props
        case 1: return physics::Surface::Metal;    // barrel
        case 2: return physics::Surface::Sand;     // sandbags
        case 3: return physics::Surface::Wood;     // tree trunk
        case 4: return physics::Surface::Dirt;     // rock
        case 5: return physics::Surface::Concrete; // wall
        case 6: return physics::Surface::Wood;     // pine trunk
        case 7: return physics::Surface::Dirt;     // cactus
        case 8: return physics::Surface::Wood;     // deadtree
        default: return physics::Surface::Wood;    // crate
    }
}
} // namespace

void MapSession::ApplyEditorObject(const game::EditorObject& object) {
    using namespace game;
    const EditorObjectDims dims =
        EditorDims(object.kind, object.variant);
    const float scale = object.scale;
    switch (object.kind) {
        case EditorObjectKind::Prop: {
            Vec3 centre = object.position +
                          Vec3{0, 0, dims.height * scale * 0.5f};
            physics::Brush brush = MakeBoxBrush(
                centre,
                {dims.halfX * scale, dims.halfY * scale,
                 dims.height * scale * 0.5f},
                object.yawDeg,
                EditorSurface(object.kind, object.variant));
            brush.entity = kEditorEntityBase + object.id;
            map.world.AddBrush(std::move(brush));
            break;
        }
        case EditorObjectKind::Building: {
            // Hollow blockout house: 4 walls (front split around a
            // door opening + lintel), floor + flat roof slabs.
            // What you see in the GPU draw is exactly these boxes.
            const float hx = dims.halfX * scale;
            const float hy = dims.halfY * scale;
            const float h = dims.height * scale;
            const float t = 0.14f * scale; // wall half-thickness
            const float yaw = DegToRad(object.yawDeg);
            const Vec3 fwd{std::cos(yaw), std::sin(yaw), 0};
            const Vec3 left{-fwd.y, fwd.x, 0};
            auto addBox = [&](Vec3 localCentre, Vec3 half) {
                Vec3 world = object.position + fwd * localCentre.x +
                             left * localCentre.y +
                             Vec3{0, 0, localCentre.z};
                physics::Brush brush = MakeBoxBrush(
                    world, half, object.yawDeg,
                    physics::Surface::Concrete);
                brush.entity = kEditorEntityBase + object.id;
                map.world.AddBrush(std::move(brush));
            };
            const float doorHalf = 0.55f * scale;
            const float doorH = std::min(2.15f * scale, h * 0.8f);
            const float segHalf = (hx - doorHalf) * 0.5f;
            // Back + side walls.
            addBox({0, hy - t, h * 0.5f}, {hx, t, h * 0.5f});
            addBox({-hx + t, 0, h * 0.5f}, {t, hy, h * 0.5f});
            addBox({hx - t, 0, h * 0.5f}, {t, hy, h * 0.5f});
            // Front wall (-Y): two segments + lintel over the door.
            addBox({-(doorHalf + segHalf), -hy + t, h * 0.5f},
                   {segHalf, t, h * 0.5f});
            addBox({doorHalf + segHalf, -hy + t, h * 0.5f},
                   {segHalf, t, h * 0.5f});
            addBox({0, -hy + t, (doorH + h) * 0.5f},
                   {doorHalf, t, (h - doorH) * 0.5f});
            // Floor + roof slabs.
            addBox({0, 0, 0.05f * scale},
                   {hx, hy, 0.05f * scale});
            addBox({0, 0, h + 0.09f * scale},
                   {hx + 0.15f * scale, hy + 0.15f * scale,
                    0.09f * scale});
            break;
        }
        case EditorObjectKind::Vehicle: {
            Vehicle vehicle;
            vehicle.id = 1000u + object.id;
            vehicle.editorId = object.id;
            vehicle.Reset(object.position +
                              Vec3{0, 0, vehicle.cfg.rideHeight + 0.03f},
                          object.yawDeg);
            vehicles_.push_back(vehicle);
            break;
        }
        case EditorObjectKind::Loot: {
            LootPickup loot;
            loot.id = nextLootId_++;
            loot.editorId = object.id;
            loot.kind = object.variant == 1 ? LootKind::HealItem
                        : object.variant == 2 ? LootKind::Gear
                        : object.variant == 3 ? LootKind::Weapon
                                              : LootKind::Ammo;
            loot.ammo = AmmoType::Medium;
            loot.amount = loot.kind == LootKind::Ammo ? 60 : 1;
            if (loot.kind == LootKind::Weapon) {
                // AR-416 (catalog 0) with a mag + reserve.
                loot.weaponId = 0;
                loot.mag = 30;
                loot.reserve = 90;
                loot.amount = loot.reserve;
                loot.yawDeg = object.yawDeg;
            }
            if (loot.kind == LootKind::HealItem)
                loot.healKind = int(game::HealKind::Medkit);
            if (loot.kind == LootKind::Gear) {
                loot.gearSlot = int(game::GearSlot::Vest);
                loot.gearLevel = 2;
                loot.gearDurability =
                    game::GearDefFor(game::GearSlot::Vest, 2).durability;
            }
            loot.position = object.position;
            loot.bobPhase = float(object.id % 8) * 0.7f;
            loot.label = loot.kind == LootKind::HealItem ? "MEDKIT X1"
                         : loot.kind == LootKind::Gear
                             ? game::MakeGear(game::GearSlot::Vest, 2)
                                   .Label()
                         : loot.kind == LootKind::Weapon
                             ? "AR-416"
                             : "AMMO 5.56";
            loot_.push_back(loot);
            break;
        }
        case EditorObjectKind::Count:
            break;
    }
    RebuildHitboxes();
}

void MapSession::RemoveEditorObjectEntities(uint32_t editorId) {
    map.world.RemoveBrushesByEntity(kEditorEntityBase + editorId);
    for (size_t i = 0; i < vehicles_.size(); ++i) {
        if (vehicles_[i].editorId != editorId) continue;
        if (drivingIndex_ == int(i)) {
            vehicles_[i].occupied = false;
            drivingIndex_ = -1; // deleted from under the driver
        } else if (drivingIndex_ > int(i)) {
            --drivingIndex_;
        }
        vehicles_.erase(vehicles_.begin() + int(i));
        break;
    }
    loot_.erase(std::remove_if(loot_.begin(), loot_.end(),
                               [&](const LootPickup& loot) {
                                   return loot.editorId == editorId;
                               }),
                loot_.end());
    RebuildHitboxes();
}

void MapSession::RefreshEditorEntities(
    const std::vector<uint32_t>& oldIds) {
    for (uint32_t id : oldIds) RemoveEditorObjectEntities(id);
    // Also drop any current-layout ids (re-apply is idempotent
    // per object, but vehicles/loot would duplicate otherwise).
    for (const auto& object : editor_.layout.objects)
        RemoveEditorObjectEntities(object.id);
    for (const auto& object : editor_.layout.objects)
        ApplyEditorObject(object);
}

void MapSession::ReapplyEditorLayout() {
    // Copy: Apply never mutates the layout, but keep it simple.
    const std::vector<game::EditorObject> objects =
        editor_.layout.objects;
    for (const game::EditorObject& object : objects) {
        RemoveEditorObjectEntities(object.id);
        ApplyEditorObject(object);
    }
}

bool MapSession::SaveEditorLayout(std::string& error) {
    editor_.layout.mapName = map.path;
    editor_.layout.biome = match.biomeName;
    editor_.layout.terrainSeed = match.terrainSeed;
    editor_.layout.hasEnvironment = true;
    editor_.layout.timeOfDay = environment_.TimeOfDay();
    editor_.layout.weather = environment_.Weather();
    return game::SaveEditorLayoutFile(match.editorLayoutPath,
                                      editor_.layout, error);
}

bool MapSession::LoadEditorLayout(std::string& error) {
    // Drop live entities for the old layout first (ids restart
    // from 1 in the file, so stale tags must not linger).
    for (const game::EditorObject& object : editor_.layout.objects)
        RemoveEditorObjectEntities(object.id);
    game::EditorLayout loaded;
    if (!game::LoadEditorLayoutFile(match.editorLayoutPath, loaded,
                                    error))
        return false;
    editor_.layout = std::move(loaded);
    editor_.ResetHistory();
    layoutLoadAttempted_ = true;
    // A layout placed on another island/seed still loads (the
    // objects are world-space), but say so loudly: heights and
    // towns will not line up with where they were placed.
    if (editor_.layout.terrainSeed && match.terrainSeed &&
        editor_.layout.terrainSeed != match.terrainSeed) {
        const std::string note =
            "layout was placed on seed " +
            std::to_string(editor_.layout.terrainSeed) +
            " (" + editor_.layout.biome + "), this island is seed " +
            std::to_string(match.terrainSeed);
        error = error.empty() ? note : error + "; " + note;
        Log(LogLevel::Warning, "editor: %s", note.c_str());
    }
    if (editor_.layout.hasEnvironment) {
        environment_.SetTimeOfDay(editor_.layout.timeOfDay);
        environment_.SetWeather(editor_.layout.weather, true);
        layoutEnvApplied_ = true;
    }
    ReapplyEditorLayout();
    return true;
}

// ---- vehicles + parachute drop -------------------------------------------

namespace {
// Ground height nearPtr a candidate point (short search up so roofs /
// tree canopies do not become parking spots).
float GroundNear(const physics::World& world, Vec3 p) {
    float g = world.GroundHeight(p, 2.5f, 80.0f);
    return g;
}
bool VehicleSpotOk(MapSession& session, Vec3 p, float yawDeg,
                   const std::vector<game::Vehicle>& placed,
                   float minSpacing) {
    float ground = GroundNear(session.map.world, p);
    if (ground < -1e5f) return false;
    if (session.match.hasZoneSeed && ground < 0.25f) return false;
    Vec3 at{p.x, p.y, ground};
    if (session.map.world.PointInBrush(at + Vec3{0, 0, 0.7f}) ||
        session.map.world.PointInBrush(at + Vec3{0, 0, 1.4f}))
        return false;
    float y = DegToRad(yawDeg);
    Vec3 fwd{std::cos(y), std::sin(y), 0};
    Vec3 left{-fwd.y, fwd.x, 0};
    float gF = GroundNear(session.map.world, at + fwd * 1.35f);
    float gR = GroundNear(session.map.world, at - fwd * 1.35f);
    float gL = GroundNear(session.map.world, at + left * 0.85f);
    float gRt = GroundNear(session.map.world, at - left * 0.85f);
    if (gF < -1e5f || gR < -1e5f || gL < -1e5f || gRt < -1e5f)
        return false;
    if (std::fabs(gF - gR) > 1.7f || std::fabs(gL - gRt) > 1.3f)
        return false; // too steep to park
    for (const game::Vehicle& v : placed) {
        Vec3 d = v.position - at;
        d.z = 0;
        if (d.Length() < minSpacing) return false;
    }
    return true;
}
} // namespace

void MapSession::SpawnVehicles() {
    vehicles_.clear();
    if (!loaded()) return;
    // Small maps get fewer buggies (a 13 m room fits one).
    const Bounds& mb = map.data->bounds;
    float diag = Vec3{mb.maxs.x - mb.mins.x, mb.maxs.y - mb.mins.y, 0}
                     .Length();
    int cap = diag < 35.0f ? 1 : diag < 90.0f ? 2 : 32;
    const int count = std::clamp(match.vehicleCount, 0, cap);
    if (count == 0) return;
    auto place = [&](Vec3 p, float yawDeg) {
        float ground = GroundNear(map.world, p);
        game::Vehicle v;
        v.id = (uint32_t)vehicles_.size();
        v.Reset({p.x, p.y, ground + v.cfg.rideHeight + 0.03f}, yawDeg);
        vehicles_.push_back(v);
    };
    // First buggy nearPtr the player spawn so it is findable at once
    // (on the small lobby map this is the one you drive).
    {
        Vec3 spawn = player.s.position;
        bool placedFirst = false;
        // Park beside the spawn (visible, not blocking the way out).
        const float kAngles[] = {80, 100, -80, -100, 55, -55,
                                 130, -130, 25, -25, 0, 180};
        const float kDists[] = {5.5f, 7.5f, 4.2f, 10.0f};
        for (float dist : kDists) {
            for (float off : kAngles) {
                if (placedFirst) break;
                float ang = DegToRad(player.s.yawDeg + off);
                Vec3 p = spawn + Vec3{std::cos(ang) * dist,
                                      std::sin(ang) * dist, 0};
                if (p.x < mb.mins.x + 2.0f || p.x > mb.maxs.x - 2.0f ||
                    p.y < mb.mins.y + 2.0f || p.y > mb.maxs.y - 2.0f)
                    continue;
                float yaw = player.s.yawDeg;
                if (VehicleSpotOk(*this, p, yaw, vehicles_, 4.0f)) {
                    place(p, yaw);
                    placedFirst = true;
                }
            }
            if (placedFirst) break;
        }
        if (!placedFirst && count > 0) {
            Vec3 p = RandomGroundPoint(3.0f);
            if (VehicleSpotOk(*this, p, 0.0f, vehicles_, 3.0f))
                place(p, RandRange(-180.0f, 180.0f));
        }
    }
    // Rest: loot/spawn points spread over the map, else random
    // ground. Spacing keeps them from stacking in one compound.
    std::vector<Vec3> candidates = match.lootPoints;
    candidates.insert(candidates.end(), match.spawnPoints.begin(),
                      match.spawnPoints.end());
    const float spacing = match.hasZoneSeed ? 55.0f : 6.0f;
    size_t stride = candidates.empty()
                        ? 1
                        : std::max<size_t>(1, candidates.size() /
                                                  (size_t)count);
    for (size_t ci = (size_t)(Rand01(this) * 7.0f);
         (int)vehicles_.size() < count && ci < candidates.size();
         ci += stride) {
        Vec3 p = candidates[ci] + Vec3{RandRange(-4.0f, 4.0f),
                                       RandRange(-4.0f, 4.0f), 0};
        float yaw = RandRange(-180.0f, 180.0f);
        if (VehicleSpotOk(*this, p, yaw, vehicles_, spacing))
            place(p, yaw);
    }
    for (int attempt = 0;
         (int)vehicles_.size() < count && attempt < 64; ++attempt) {
        Vec3 p = RandomGroundPoint(match.hasZoneSeed ? 30.0f : 2.0f);
        float yaw = RandRange(-180.0f, 180.0f);
        if (VehicleSpotOk(*this, p, yaw, vehicles_,
                          spacing * 0.6f))
            place(p, yaw);
    }
    Log(LogLevel::Info, "vehicles: %zu buggies spawned (F to drive)",
        vehicles_.size());
}

void MapSession::BeginDropIfEnabled() {
    drop_.Cancel();
    if (!match.dropEnabled || !loaded()) return;
    const Bounds& b = map.data->bounds;
    float diag = Vec3{b.maxs.x - b.mins.x, b.maxs.y - b.mins.y, 0}
                     .Length();
    if (!match.hasZoneSeed && diag < 140.0f) {
        Log(LogLevel::Info,
            "drop: skipped, map too small (%.0f m; game.drop needs a "
            "large map / game.terrain)",
            (double)diag);
        return;
    }
    Vec3 center = br_.zone.s.center;
    float radius = match.zoneEnabled ? br_.zone.s.radius : diag * 0.4f;
    float ground = GroundNear(map.world, center + Vec3{0, 0, 30.0f});
    if (ground < -1e5f) ground = center.z;
    drop_.cfg.altitude = match.dropAltitude;
    drop_.Begin(center, radius, ground, RandRange(-180.0f, 180.0f),
                Rand01(this));
    player.s.position = drop_.position;
    player.s.velocity = drop_.velocity;
    player.s.yawDeg = drop_.planeYawDeg;
    player.s.pitchDeg = -12.0f;
    player.s.grounded = false;
    adsBlend_ = 0.0f;
    br_.phase = game::MatchPhase::Drop; // zone waits for landing
    Log(LogLevel::Info,
        "drop: plane path over zone (alt %.0f m), F to jump",
        (double)drop_.altitudeAboveGround);
}

const game::Vehicle* MapSession::NearbyVehicle() const {
    if (Driving() || Boating() || Flying() || Dropping() ||
        !player.s.alive)
        return nullptr;
    const game::Vehicle* best = nullptr;
    float bestDist = 3.6f;
    for (const game::Vehicle& v : vehicles_) {
        if (v.Destroyed() || v.occupied) continue;
        Vec3 d = v.position - player.s.position;
        d.z = 0;
        float dist = d.Length();
        if (dist < bestDist) { bestDist = dist; best = &v; }
    }
    return best;
}

bool MapSession::TryEnterVehicle() {
    if (player.s.downed || !player.s.alive) return false;
    const game::Vehicle* nearPtr = NearbyVehicle();
    if (!nearPtr) return false;
    drivingIndex_ = (int)(nearPtr - vehicles_.data());
    game::Vehicle& v = vehicles_[(size_t)drivingIndex_];
    v.occupied = true;
    adsBlend_ = 0.0f;
    player.s.yawDeg = v.yawDeg; // chase cam starts behind the buggy
    player.s.pitchDeg = 0.0f;
    player.s.stance = game::Stance::Stand;
    SyncDriverToVehicle();
    EmitSound(SoundEventType::VehicleEnter, v.position, true);
    Log(LogLevel::Info, "vehicle: driving buggy %u (WASD, Space "
                        "handbrake, F exit)",
        v.id);
    return true;
}

void MapSession::ExitVehicle(bool eject) {
    if (!Driving()) return;
    game::Vehicle& v = vehicles_[(size_t)drivingIndex_];
    const float speed = v.Speed();
    // Exit left, else right, else rear; snap to the ground there.
    const Vec3 exits[3] = {{-0.2f, 1.85f, 0}, {-0.2f, -1.85f, 0},
                           {-2.6f, 0, 0}};
    Vec3 spot = v.LocalToWorld(exits[0]);
    for (const Vec3& local : exits) {
        Vec3 p = v.LocalToWorld(local);
        float ground = GroundNear(map.world, p);
        if (ground < -1e5f) continue;
        Vec3 at{p.x, p.y, ground + 0.05f};
        if (map.world.PointInBrush(at + Vec3{0, 0, 0.8f})) continue;
        spot = at;
        break;
    }
    float ground = GroundNear(map.world, spot);
    if (ground > -1e5f) spot.z = ground + 0.05f;
    player.s.position = spot;
    player.s.velocity =
        eject ? v.velocity * 0.35f : Vec3{0, 0, -1.0f};
    player.s.yawDeg = v.yawDeg;
    player.s.pitchDeg = 0.0f;
    player.s.grounded = !eject;
    v.occupied = false;
    drivingIndex_ = -1;
    drawTimer_ = CurrentWeapon().def->drawTime;
    EmitSound(SoundEventType::VehicleExit, spot, true);
    if (!eject && speed > 9.0f) // bailing out at speed hurts
        DamagePlayer((speed - 9.0f) * 1.6f, 0xFFFFFFFFu, "bailout");
    Log(LogLevel::Info, "vehicle: exited (%.0f km/h)",
        (double)(speed * 3.6f));
}

void MapSession::SyncDriverToVehicle() {
    if (!Driving()) return;
    const game::Vehicle& v = vehicles_[(size_t)drivingIndex_];
    // Feet low in the tub so torso/head sit above the bodywork.
    player.s.position = v.LocalToWorld({-0.18f, 0.38f, -0.42f});
    player.s.velocity = v.velocity;
    player.s.grounded = true;
}

void MapSession::TickVehicles(const MapInput& input, float dt) {
    if (vehicles_.empty()) return;
    const int subSteps =
        std::max(1, (int)std::ceil(dt / (1.0f / 60.0f)));
    const float h = dt / (float)subSteps;
    for (size_t i = 0; i < vehicles_.size(); ++i) {
        game::Vehicle& v = vehicles_[i];
        v.occupied = (int)i == drivingIndex_;
        game::VehicleInput vin;
        if (v.occupied) {
            vin.throttle = Clamp(input.moveForward, -1.0f, 1.0f);
            vin.steer = Clamp(input.moveRight, -1.0f, 1.0f);
            vin.handbrake = input.handbrake || input.jump;
        }
        for (int step = 0; step < subSteps; ++step)
            v.Step(vin, h, &map.world);
        ConsumeDamageEvents(v.pendingDamageEvents, v.position,
                            v.occupied, v.pendingOccupantDamage);
        v.pendingDamageEvents = game::VehicleDamageEvents{};
        v.pendingOccupantDamage = 0.0f;
        if (v.lastImpactSpeed > 0.0f) {
            EmitSound(SoundEventType::VehicleCrash, v.position,
                      v.occupied, 0,
                      Clamp(v.lastImpactSpeed / 18.0f, 0.25f, 1.0f),
                      RandRange(0.85f, 1.0f));
            if (v.occupied && v.lastImpactSpeed > 8.0f)
                DamagePlayer((v.lastImpactSpeed - 8.0f) * 1.7f,
                             0xFFFFFFFFu, "crash");
            v.lastImpactSpeed = 0.0f;
        }
    }
    // Vehicle-vehicle: circle push-apart, momentum damp.
    for (size_t i = 0; i < vehicles_.size(); ++i)
        for (size_t j = i + 1; j < vehicles_.size(); ++j) {
            game::Vehicle& a = vehicles_[i];
            game::Vehicle& b = vehicles_[j];
            Vec3 d = b.position - a.position;
            d.z = 0;
            float dist = d.Length();
            if (dist < 3.1f && dist > 0.01f &&
                std::fabs(a.position.z - b.position.z) < 1.6f) {
                Vec3 push = d / dist * ((3.1f - dist) * 0.5f);
                a.position = a.position - push;
                b.position = b.position + push;
                a.velocity.x *= 0.7f; a.velocity.y *= 0.7f;
                b.velocity.x *= 0.7f; b.velocity.y *= 0.7f;
            }
        }
    // Destroyed while driving: eject with damage.
    if (Driving() && vehicles_[(size_t)drivingIndex_].Destroyed()) {
        Log(LogLevel::Info, "vehicle: buggy destroyed, ejecting");
        DamagePlayer(18.0f, 0xFFFFFFFFu, "vehicle fire");
        if (Driving()) ExitVehicle(true);
        return;
    }
    // Run-over (driven, fast) / gentle push-out (parked or slow).
    for (Bot& bot : bots_) {
        bot.vehicleHitCooldown =
            std::max(0.0f, bot.vehicleHitCooldown - dt);
        if (!bot.alive) continue;
        for (size_t i = 0; i < vehicles_.size(); ++i) {
            const game::Vehicle& v = vehicles_[i];
            Vec3 d = bot.position - v.position;
            d.z = 0;
            float dist = d.Length();
            if (dist > 2.1f ||
                std::fabs(bot.position.z - v.position.z) > 1.8f)
                continue;
            if ((int)i == drivingIndex_ && v.Speed() > 3.5f) {
                if (bot.vehicleHitCooldown <= 0.0f) {
                    bot.vehicleHitCooldown = 0.8f;
                    bot.velocity = v.velocity * 0.65f + Vec3{0, 0, 2.5f};
                    DamageBot(bot, 32.0f + v.Speed() * 3.2f, 0, "BUGGY");
                    EmitSound(SoundEventType::VehicleCrash,
                              bot.position, true, 0, 0.8f, 0.75f);
                    if (!bot.alive)
                        killFeed_ = "ROADKILL " + bot.name;
                }
            } else if (dist > 0.01f && dist < 1.75f) {
                bot.position = bot.position +
                               d / dist * (1.75f - dist);
            }
        }
    }
    // On-foot player cannot stand inside a parked buggy.
    if (!Driving() && !Dropping() && player.s.alive) {
        for (const game::Vehicle& v : vehicles_) {
            Vec3 d = player.s.position - v.position;
            d.z = 0;
            float dist = d.Length();
            if (dist > 0.01f && dist < 1.55f &&
                std::fabs(player.s.position.z - v.position.z) < 1.5f)
                player.s.position =
                    player.s.position + d / dist * (1.55f - dist);
        }
    }
}

void MapSession::TickDrop(const MapInput& input, float dt,
                          bool jumpEdge, bool deployEdge) {
    game::DropInput din;
    din.moveForward = Clamp(input.moveForward, -1.0f, 1.0f);
    din.moveRight = Clamp(input.moveRight, -1.0f, 1.0f);
    din.lookYawDeg = player.s.yawDeg;
    din.jumpPressed = jumpEdge;
    din.deployPressed = deployEdge;
    din.wind = environment_.State().wind; // canopy drift
    // Fixed-step the fall so terminal velocity / landing are stable.
    game::DropEvents ev;
    float remaining = dt;
    while (remaining > 0.0f && drop_.Active()) {
        float h = std::min(remaining, 1.0f / 60.0f);
        game::DropEvents step = drop_.Step(din, h, &map.world);
        ev.jumped = ev.jumped || step.jumped;
        ev.forcedJump = ev.forcedJump || step.forcedJump;
        ev.deployed = ev.deployed || step.deployed;
        ev.autoDeployed = ev.autoDeployed || step.autoDeployed;
        ev.landed = ev.landed || step.landed;
        ev.landingSpeed = std::max(ev.landingSpeed, step.landingSpeed);
        din.jumpPressed = din.deployPressed = false;
        remaining -= h;
    }
    player.s.position = drop_.position;
    player.s.velocity = drop_.velocity;
    player.s.grounded = false;
    player.s.stance = game::Stance::Stand;
    if (ev.jumped) {
        EmitSound(SoundEventType::PlaneJump, player.s.position, true);
        Log(LogLevel::Info, "drop: jumped%s at %.0f m",
            ev.forcedJump ? " (forced, end of path)" : "",
            (double)drop_.altitudeAboveGround);
    }
    if (ev.deployed) {
        EmitSound(SoundEventType::ChuteDeploy, player.s.position, true);
        Log(LogLevel::Info, "drop: canopy deployed%s at %.0f m",
            ev.autoDeployed ? " (auto)" : "",
            (double)drop_.altitudeAboveGround);
    }
    if (ev.landed) {
        player.s.position = drop_.position;
        player.s.velocity = {0, 0, -1.0f}; // stick to ground
        player.s.grounded = true;
        player.s.yawDeg = drop_.yawDeg;
        player.s.pitchDeg = 0.0f;
        drawTimer_ = CurrentWeapon().def->drawTime;
        if (matchStarted_ && br_.phase == game::MatchPhase::Drop)
            br_.phase = game::MatchPhase::Playing; // zone clock starts
        EmitSound(SoundEventType::Landing, player.s.position, true);
        pickupMessage_ = "LANDED";
        pickupTimer_ = 2.0f;
        Log(LogLevel::Info, "drop: landed at %.1f m/s",
            (double)ev.landingSpeed);
        if (ev.landingSpeed > 13.0f)
            DamagePlayer((ev.landingSpeed - 13.0f) * 5.0f,
                         0xFFFFFFFFu, "fall");
    }
}


// ---- swimming + boats -------------------------------------------------------

float MapSession::SeabedHeight(Vec3 p) const {
    // Search from just above the feet so a bridge deck overhead
    // (or the boat hull) never reads as the bottom.
    float g = map.world.GroundHeight(p, 0.35f, 90.0f);
    return g;
}

void MapSession::SpawnBoats() {
    boats_.clear();
    boatingIndex_ = -1;
    if (!loaded() || !match.hasWater) return;
    const int count = std::clamp(match.boatCount, 0, 16);
    for (const game::BoatSpawn& spawn : match.boatSpawns) {
        if (int(boats_.size()) >= count) break;
        game::Boat boat;
        boat.id = (uint32_t)boats_.size();
        boat.Reset({spawn.position.x, spawn.position.y,
                    match.waterLevel},
                   spawn.yawDeg);
        boats_.push_back(boat);
    }
    if (!boats_.empty())
        Log(LogLevel::Info,
            "boats: %zu speedboats at shoreline spawns (F to drive)",
            boats_.size());
}

const game::Boat* MapSession::NearbyBoat() const {
    if (Boating() || Driving() || Flying() || Dropping() ||
        !player.s.alive)
        return nullptr;
    const game::Boat* best = nullptr;
    float bestDist = 1e9f;
    for (const game::Boat& b : boats_) {
        if (!b.CanEnter(player.s.position)) continue;
        float d = (b.position - player.s.position).Length();
        if (d < bestDist) { bestDist = d; best = &b; }
    }
    return best;
}

bool MapSession::TryEnterBoat() {
    if (player.s.downed || !player.s.alive) return false;
    const game::Boat* nearPtr = NearbyBoat();
    if (!nearPtr) return false;
    boatingIndex_ = (int)(nearPtr - boats_.data());
    game::Boat& b = boats_[(size_t)boatingIndex_];
    b.occupied = true;
    swim_.Reset(); // climbing aboard ends the swim
    adsBlend_ = 0.0f;
    player.s.yawDeg = b.yawDeg;
    player.s.pitchDeg = 0.0f;
    player.s.stance = game::Stance::Stand;
    SyncDriverToBoat();
    EmitSound(SoundEventType::VehicleEnter, b.position, true);
    Log(LogLevel::Info,
        "boat: driving speedboat %u (WASD, F exit)%s", b.id,
        b.beached ? " [beached - reverse off]" : "");
    return true;
}

void MapSession::ExitBoat(bool eject) {
    if (!Boating()) return;
    game::Boat& b = boats_[(size_t)boatingIndex_];
    const float speed = b.Speed();
    // Exit beside the hull: onto shore when beached/shallow, into
    // a swim when the water is deep (swim step takes over).
    Vec3 spot = b.ExitWorld(0);
    for (int side = 0; side < 3; ++side) {
        Vec3 p = b.ExitWorld(side);
        float ground = SeabedHeight(p + Vec3{0, 0, 1.0f});
        if (ground < -1e5f) continue;
        spot = p;
        if (ground > match.waterLevel - 0.6f) break; // shore side
    }
    float ground = SeabedHeight(spot + Vec3{0, 0, 1.0f});
    if (ground > match.waterLevel - swim_.cfg.enterDepth)
        spot.z = std::max(ground, match.waterLevel - 0.8f) + 0.05f;
    else
        spot.z = match.waterLevel - swim_.cfg.floatDepth;
    player.s.position = spot;
    player.s.velocity = eject ? b.velocity * 0.35f : Vec3{0, 0, -0.5f};
    player.s.yawDeg = b.yawDeg;
    player.s.pitchDeg = 0.0f;
    player.s.grounded = false;
    b.occupied = false;
    boatingIndex_ = -1;
    drawTimer_ = CurrentWeapon().def->drawTime;
    EmitSound(SoundEventType::VehicleExit, spot, true);
    if (!eject && speed > 11.0f)
        DamagePlayer((speed - 11.0f) * 1.4f, 0xFFFFFFFFu, "bailout");
    Log(LogLevel::Info, "boat: exited (%.0f km/h)",
        (double)(speed * 3.6f));
}

void MapSession::SyncDriverToBoat() {
    if (!Boating()) return;
    const game::Boat& b = boats_[(size_t)boatingIndex_];
    player.s.position = b.SeatWorld();
    player.s.velocity = b.velocity;
    player.s.grounded = true;
}

void MapSession::TickBoats(const MapInput& input, float dt) {
    if (boats_.empty()) return;
    const int subSteps =
        std::max(1, (int)std::ceil(dt / (1.0f / 60.0f)));
    const float h = dt / (float)subSteps;
    for (size_t i = 0; i < boats_.size(); ++i) {
        game::Boat& b = boats_[i];
        b.occupied = (int)i == boatingIndex_;
        game::BoatInput bin;
        if (b.occupied) {
            bin.throttle = Clamp(input.moveForward, -1.0f, 1.0f);
            bin.steer = Clamp(input.moveRight, -1.0f, 1.0f);
        }
        for (int step = 0; step < subSteps; ++step)
            b.Step(bin, h, &map.world, match.waterLevel);
        ConsumeDamageEvents(b.pendingDamageEvents, b.position,
                            b.occupied, b.pendingOccupantDamage);
        b.pendingDamageEvents = game::VehicleDamageEvents{};
        b.pendingOccupantDamage = 0.0f;
        if (b.lastImpactSpeed > 0.0f) {
            EmitSound(SoundEventType::VehicleCrash, b.position,
                      b.occupied, 0,
                      Clamp(b.lastImpactSpeed / 16.0f, 0.25f, 1.0f),
                      RandRange(0.8f, 0.95f));
            if (b.occupied && b.lastImpactSpeed > 8.0f)
                DamagePlayer((b.lastImpactSpeed - 8.0f) * 1.3f,
                             0xFFFFFFFFu, "grounding");
            b.lastImpactSpeed = 0.0f;
        }
    }
    if (Boating() && boats_[(size_t)boatingIndex_].Destroyed()) {
        Log(LogLevel::Info, "boat: speedboat destroyed, ejecting");
        DamagePlayer(14.0f, 0xFFFFFFFFu, "boat fire");
        if (Boating()) ExitBoat(true);
    }
}

// ---- aircraft + vehicle damage/repair -------------------------------------

namespace {
bool AircraftSpotOk(MapSession& session, Vec3 p, float yawDeg,
                    game::AircraftKind kind,
                    const std::vector<game::Aircraft>& placed) {
    float ground = GroundNear(session.map.world, p);
    if (ground < -1e5f) return false;
    if (session.match.hasWater &&
        ground < session.match.waterLevel + 0.35f)
        return false; // no parking in the lake
    if (session.match.hasZoneSeed && ground < 0.25f) return false;
    Vec3 at{p.x, p.y, ground};
    if (session.map.world.PointInBrush(at + Vec3{0, 0, 1.2f}) ||
        session.map.world.PointInBrush(at + Vec3{0, 0, 2.6f}))
        return false;
    float y = DegToRad(yawDeg);
    Vec3 fwd{std::cos(y), std::sin(y), 0};
    Vec3 left{-fwd.y, fwd.x, 0};
    const float halfLen =
        kind == game::AircraftKind::Helicopter ? 3.2f : 4.6f;
    const float halfWid =
        kind == game::AircraftKind::Helicopter ? 2.4f : 5.6f;
    float lo = ground, hi = ground;
    for (float fx : {-halfLen, halfLen})
        for (float fy : {-halfWid, halfWid}) {
            float g = GroundNear(session.map.world,
                                 at + fwd * fx + left * fy);
            if (g < -1e5f) return false;
            lo = std::min(lo, g);
            hi = std::max(hi, g);
        }
    if (hi - lo > 2.6f) return false; // too steep / cluttered
    for (const game::Aircraft& a : placed) {
        Vec3 d = a.position - at;
        d.z = 0;
        if (d.Length() < 20.0f) return false;
    }
    for (const game::Vehicle& v : session.Vehicles()) {
        Vec3 d = v.position - at;
        d.z = 0;
        if (d.Length() < 9.0f) return false;
    }
    return true;
}
} // namespace

void MapSession::SpawnAircraft() {
    aircraft_.clear();
    flyingIndex_ = -1;
    if (!loaded()) return;
    const Bounds& mb = map.data->bounds;
    float diag = Vec3{mb.maxs.x - mb.mins.x, mb.maxs.y - mb.mins.y, 0}
                     .Length();
    const int count = std::clamp(match.aircraftCount, 0, 8);
    if (count == 0 || diag < 60.0f) return; // no room to fly
    Vec3 centre{(mb.mins.x + mb.maxs.x) * 0.5f,
                (mb.mins.y + mb.maxs.y) * 0.5f, 0};
    auto place = [&](game::AircraftKind kind, Vec3 p, float yawDeg) {
        float ground = GroundNear(map.world, p);
        game::Aircraft a;
        a.id = (uint32_t)aircraft_.size();
        a.Reset(kind, {p.x, p.y, ground + a.cfg.clearance + 0.03f},
                yawDeg);
        // Reset() sets cfg from kind; clearance used above is the
        // default heli value, so re-seat with the real one.
        a.position.z = ground + a.cfg.clearance + 0.03f;
        aircraft_.push_back(a);
    };
    for (int slot = 0; slot < count; ++slot) {
        const game::AircraftKind kind =
            slot % 2 == 0 ? game::AircraftKind::Helicopter
                          : game::AircraftKind::Plane;
        // A plane needs a takeoff run: big/terrain maps only.
        if (kind == game::AircraftKind::Plane && diag < 170.0f &&
            !match.hasZoneSeed)
            continue;
        bool placed = false;
        if (slot == 0) {
            // First heli parked in sight of spawn, like the buggy.
            const float kAngles[] = {70, -70, 110, -110, 45, -45,
                                     150, -150, 0, 180};
            for (float dist : {16.0f, 21.0f, 12.0f}) {
                for (float off : kAngles) {
                    if (placed) break;
                    float ang = DegToRad(player.s.yawDeg + off);
                    Vec3 p = player.s.position +
                             Vec3{std::cos(ang) * dist,
                                  std::sin(ang) * dist, 0};
                    if (p.x < mb.mins.x + 4.0f ||
                        p.x > mb.maxs.x - 4.0f ||
                        p.y < mb.mins.y + 4.0f ||
                        p.y > mb.maxs.y - 4.0f)
                        continue;
                    float yaw = player.s.yawDeg + 180.0f;
                    if (AircraftSpotOk(*this, p, yaw, kind,
                                       aircraft_)) {
                        place(kind, p, yaw);
                        placed = true;
                    }
                }
                if (placed) break;
            }
        }
        if (!placed) {
            std::vector<Vec3> candidates = match.lootPoints;
            candidates.insert(candidates.end(),
                              match.spawnPoints.begin(),
                              match.spawnPoints.end());
            size_t stride =
                candidates.empty()
                    ? 1
                    : std::max<size_t>(1, candidates.size() / 6);
            for (size_t ci = (size_t)(Rand01(this) * 11.0f);
                 !placed && ci < candidates.size(); ci += stride) {
                Vec3 p = candidates[ci] +
                         Vec3{RandRange(-6.0f, 6.0f),
                              RandRange(-6.0f, 6.0f), 0};
                // Plane noses toward map centre: longest run.
                float yaw =
                    kind == game::AircraftKind::Plane
                        ? RadToDeg(std::atan2(centre.y - p.y,
                                              centre.x - p.x))
                        : RandRange(-180.0f, 180.0f);
                if (AircraftSpotOk(*this, p, yaw, kind, aircraft_)) {
                    place(kind, p, yaw);
                    placed = true;
                }
            }
            for (int attempt = 0; !placed && attempt < 96; ++attempt) {
                Vec3 p = RandomGroundPoint(match.hasZoneSeed ? 40.0f
                                                             : 6.0f);
                float yaw =
                    kind == game::AircraftKind::Plane
                        ? RadToDeg(std::atan2(centre.y - p.y,
                                              centre.x - p.x))
                        : RandRange(-180.0f, 180.0f);
                if (AircraftSpotOk(*this, p, yaw, kind, aircraft_)) {
                    place(kind, p, yaw);
                    placed = true;
                }
            }
        }
    }
    if (!aircraft_.empty())
        Log(LogLevel::Info,
            "aircraft: %zu spawned (F to fly, F at altitude = "
            "parachute bailout)",
            aircraft_.size());
}

const game::Aircraft* MapSession::NearbyAircraft() const {
    if (Flying() || Driving() || Boating() || Dropping() ||
        Swimming() || !player.s.alive)
        return nullptr;
    const game::Aircraft* best = nullptr;
    float bestDist = 1e9f;
    for (const game::Aircraft& a : aircraft_) {
        if (!a.CanEnter(player.s.position)) continue;
        float d = (a.position - player.s.position).Length();
        if (d < bestDist) { bestDist = d; best = &a; }
    }
    return best;
}

bool MapSession::TryEnterAircraft() {
    if (player.s.downed || !player.s.alive) return false;
    const game::Aircraft* nearPtr = NearbyAircraft();
    if (!nearPtr) return false;
    flyingIndex_ = (int)(nearPtr - aircraft_.data());
    game::Aircraft& a = aircraft_[(size_t)flyingIndex_];
    a.occupied = true;
    CancelConsumableUse();
    CancelRepair();
    throwableMode_ = false;
    adsBlend_ = 0.0f;
    player.s.yawDeg = a.yawDeg; // chase cam starts behind the hull
    player.s.pitchDeg = 0.0f;
    player.s.stance = game::Stance::Stand;
    SyncDriverToAircraft();
    EmitSound(SoundEventType::VehicleEnter, a.position, true);
    SetPickupMessage(
        a.kind == game::AircraftKind::Helicopter
            ? "HELICOPTER - SPACE/Ctrl COLLECTIVE, WASD TILT, "
              "Q/E PEDALS, F BAIL OUT"
            : "PLANE - W/S THROTTLE, A/D BANK, SPACE/Ctrl "
              "ELEVATOR, R BRAKE, F BAIL OUT",
        3.5f);
    Log(LogLevel::Info, "aircraft: flying %s %u (hp %.0f %s)",
        game::AircraftKindName(a.kind), a.id, (double)a.health,
        game::VehicleDamageStateName(a.damage.state));
    return true;
}

void MapSession::ExitAircraft(bool eject) {
    if (!Flying()) return;
    game::Aircraft& a = aircraft_[(size_t)flyingIndex_];
    const float speed = a.Speed();
    const bool airborne = a.Airborne() && a.altitudeAgl > 6.0f;
    a.occupied = false;
    flyingIndex_ = -1;
    drawTimer_ = CurrentWeapon().def->drawTime;
    if (airborne && !eject) {
        // Bailout: parachute drop from the hull (drop.h). The
        // aircraft flies on unoccupied and falls where it falls.
        Vec3 exit = a.ExitWorld(0);
        float ground = map.world.GroundHeight(exit, 1.0f, 4000.0f);
        if (ground < -1e5f) ground = 0.0f;
        drop_.BeginBailout(exit, a.velocity, a.yawDeg, ground);
        player.s.position = drop_.position;
        player.s.velocity = drop_.velocity;
        player.s.yawDeg = a.yawDeg;
        player.s.pitchDeg = -12.0f;
        player.s.grounded = false;
        player.s.stance = game::Stance::Stand;
        EmitSound(SoundEventType::PlaneJump, exit, true);
        SetPickupMessage(
            drop_.phase == game::DropPhase::Chute
                ? "BAILED OUT - CANOPY OPEN"
                : "BAILED OUT - F DEPLOY CHUTE",
            2.5f);
        Log(LogLevel::Info,
            "aircraft: parachute bailout from %s at %.0f m AGL",
            game::AircraftKindName(a.kind),
            (double)drop_.altitudeAboveGround);
        return;
    }
    // Ground / low exit beside the hull.
    Vec3 spot = a.ExitWorld(0);
    for (int side = 0; side < 3; ++side) {
        Vec3 p = a.ExitWorld(side);
        float ground = GroundNear(map.world, p);
        if (ground < -1e5f) continue;
        Vec3 at{p.x, p.y, ground + 0.05f};
        if (map.world.PointInBrush(at + Vec3{0, 0, 0.8f})) continue;
        spot = at;
        break;
    }
    float ground = GroundNear(map.world, spot);
    if (ground > -1e5f) spot.z = ground + 0.05f;
    player.s.position = spot;
    player.s.velocity =
        eject ? a.velocity * 0.3f : Vec3{0, 0, -1.0f};
    player.s.yawDeg = a.yawDeg;
    player.s.pitchDeg = 0.0f;
    player.s.grounded = !eject;
    EmitSound(SoundEventType::VehicleExit, spot, true);
    if (!eject && speed > 12.0f) // jumping out rolling fast hurts
        DamagePlayer((speed - 12.0f) * 1.5f, 0xFFFFFFFFu, "bailout");
    Log(LogLevel::Info, "aircraft: exited %s (%.0f km/h)",
        game::AircraftKindName(a.kind), (double)(speed * 3.6f));
}

void MapSession::SyncDriverToAircraft() {
    if (!Flying()) return;
    const game::Aircraft& a = aircraft_[(size_t)flyingIndex_];
    player.s.position = a.SeatWorld();
    player.s.velocity = a.velocity;
    player.s.grounded = true;
}

void MapSession::ConsumeDamageEvents(
    const game::VehicleDamageEvents& ev, Vec3 at, bool occupied,
    float occupantDamage) {
    if (ev.enteredFire) {
        EmitSound(SoundEventType::VehicleFire, at, occupied, 0, 1.0f,
                  1.0f);
        if (occupied)
            SetPickupMessage("VEHICLE ON FIRE - GET OUT OR REPAIR!",
                             2.5f);
        Log(LogLevel::Info, "vehicle: hull on fire at %.0f %.0f",
            (double)at.x, (double)at.y);
    } else if (ev.enteredSmoke && occupied) {
        SetPickupMessage("VEHICLE SMOKING - POWER DOWN", 2.0f);
    }
    if (ev.becameWreck)
        Log(LogLevel::Info, "vehicle: hull wrecked at %.0f %.0f",
            (double)at.x, (double)at.y);
    // Occupant burn in readable chunks, not per-tick spam.
    if (occupied && occupantDamage > 0.0f) {
        vehicleBurnAccum_ += occupantDamage;
        if (vehicleBurnAccum_ >= 3.0f) {
            float chunk = vehicleBurnAccum_;
            vehicleBurnAccum_ = 0.0f;
            DamagePlayer(chunk, 0xFFFFFFFFu, "vehicle fire");
        }
    }
}

void MapSession::TickAircraft(const MapInput& input, float dt) {
    if (aircraft_.empty()) return;
    const int subSteps =
        std::max(1, (int)std::ceil(dt / (1.0f / 60.0f)));
    const float h = dt / (float)subSteps;
    for (size_t i = 0; i < aircraft_.size(); ++i) {
        game::Aircraft& a = aircraft_[i];
        a.occupied = (int)i == flyingIndex_;
        game::AircraftInput ain;
        ain.wind = environment_.State().wind;
        if (a.occupied) {
            const float mf = Clamp(input.moveForward, -1.0f, 1.0f);
            const float mr = Clamp(input.moveRight, -1.0f, 1.0f);
            const float yawAxis =
                (input.leanRight ? 1.0f : 0.0f) -
                (input.leanLeft ? 1.0f : 0.0f);
            ain.rollAxis = mr;
            ain.yawAxis = yawAxis;
            ain.boost = input.sprint;
            if (a.kind == game::AircraftKind::Helicopter) {
                ain.pitchAxis = -mf; // W = nose down = forward
                ain.collective =
                    (input.jump ? 1.0f : 0.0f) -
                    (input.crouch || input.prone ? 1.0f : 0.0f);
            } else {
                ain.throttleAxis = mf;
                ain.pitchAxis = (input.jump ? 1.0f : 0.0f) -
                                (input.crouch ? 1.0f : 0.0f);
                ain.brake = input.reload;
            }
        }
        game::AircraftEvents ev;
        for (int step = 0; step < subSteps; ++step) {
            game::AircraftEvents e = a.Step(
                ain, h, &map.world,
                match.hasWater ? match.waterLevel : -1e6f);
            ev.tookOff |= e.tookOff;
            ev.landed |= e.landed;
            ev.hardLanding |= e.hardLanding;
            ev.stalled |= e.stalled;
            ev.touchdownSink =
                std::max(ev.touchdownSink, e.touchdownSink);
            ev.occupantDamage += e.occupantDamage;
            ev.damage.enteredSmoke |= e.damage.enteredSmoke;
            ev.damage.enteredFire |= e.damage.enteredFire;
            ev.damage.becameWreck |= e.damage.becameWreck;
            ev.damage.occupantDamage += e.damage.occupantDamage;
        }
        ConsumeDamageEvents(ev.damage, a.position, a.occupied,
                            ev.damage.occupantDamage);
        const float crashDamage =
            ev.occupantDamage - ev.damage.occupantDamage;
        if (a.occupied && crashDamage > 0.5f)
            DamagePlayer(crashDamage, 0xFFFFFFFFu, "crash");
        if (a.lastImpactSpeed > 0.0f) {
            EmitSound(SoundEventType::VehicleCrash, a.position,
                      a.occupied, 0,
                      Clamp(a.lastImpactSpeed / 20.0f, 0.25f, 1.0f),
                      RandRange(0.8f, 0.95f));
            a.lastImpactSpeed = 0.0f;
        }
        if (a.occupied && ev.tookOff)
            Log(LogLevel::Info, "aircraft: %s airborne",
                game::AircraftKindName(a.kind));
        if (a.occupied && ev.stalled)
            SetPickupMessage("STALL - NOSE DOWN, BUILD SPEED", 1.8f);
        if (a.occupied && ev.landed)
            Log(LogLevel::Info,
                "aircraft: %s landed (sink %.1f m/s%s, hp %.0f)",
                game::AircraftKindName(a.kind),
                (double)ev.touchdownSink,
                ev.hardLanding ? ", HARD" : "", (double)a.health);
    }
    // Wrecked on the ground with the pilot still seated: eject.
    // (Wrecked airborne keeps falling - bail out with F.)
    if (Flying()) {
        game::Aircraft& a = aircraft_[(size_t)flyingIndex_];
        if (a.Destroyed() && a.grounded) {
            Log(LogLevel::Info, "aircraft: %s wrecked, ejecting",
                game::AircraftKindName(a.kind));
            DamagePlayer(16.0f, 0xFFFFFFFFu, "vehicle fire");
            if (Flying()) ExitAircraft(true);
        }
    }
    // Rotor/prop wash + hull push-out for the on-foot player.
    if (!Flying() && !Dropping() && player.s.alive) {
        for (const game::Aircraft& a : aircraft_) {
            if (!a.grounded) continue;
            Vec3 d = player.s.position - a.position;
            d.z = 0;
            float dist = d.Length();
            if (dist > 0.01f && dist < 2.3f &&
                std::fabs(player.s.position.z - a.position.z) < 2.2f)
                player.s.position =
                    player.s.position + d / dist * (2.3f - dist);
        }
    }
}

// ---- repair kit -----------------------------------------------------------

int MapSession::NearestRepairable(float* distOut) const {
    if (!player.s.alive || player.s.downed || Driving() ||
        Boating() || Flying() || Dropping() || Swimming())
        return -1;
    int best = -1;
    float bestDist = 1e9f;
    auto consider = [&](int key, Vec3 pos, float health,
                        float maxHealth, float range) {
        if (health <= 0.0f || health >= maxHealth - 0.5f) return;
        float d = (pos - player.s.position).Length();
        if (d <= range && d < bestDist) {
            bestDist = d;
            best = key;
        }
    };
    const float base = game::RepairKit().range;
    for (size_t i = 0; i < vehicles_.size(); ++i)
        consider((int)i, vehicles_[i].position, vehicles_[i].health,
                 vehicles_[i].cfg.maxHealth, base);
    for (size_t i = 0; i < boats_.size(); ++i)
        consider(100000 + (int)i, boats_[i].position, boats_[i].health,
                 boats_[i].cfg.maxHealth, base + 1.0f);
    for (size_t i = 0; i < aircraft_.size(); ++i) {
        if (!aircraft_[i].grounded) continue; // no mid-air repairs
        consider(200000 + (int)i, aircraft_[i].position,
                 aircraft_[i].health, aircraft_[i].cfg.maxHealth,
                 base + 2.0f);
    }
    if (distOut) *distOut = best >= 0 ? bestDist : 1e9f;
    return best;
}

bool MapSession::RepairTarget(int key, float& health,
                              float& maxHealth, Vec3& pos) const {
    if (key >= 200000) {
        size_t i = (size_t)(key - 200000);
        if (i >= aircraft_.size()) return false;
        health = aircraft_[i].health;
        maxHealth = aircraft_[i].cfg.maxHealth;
        pos = aircraft_[i].position;
        return aircraft_[i].grounded;
    }
    if (key >= 100000) {
        size_t i = (size_t)(key - 100000);
        if (i >= boats_.size()) return false;
        health = boats_[i].health;
        maxHealth = boats_[i].cfg.maxHealth;
        pos = boats_[i].position;
        return true;
    }
    if (key >= 0 && (size_t)key < vehicles_.size()) {
        health = vehicles_[(size_t)key].health;
        maxHealth = vehicles_[(size_t)key].cfg.maxHealth;
        pos = vehicles_[(size_t)key].position;
        return true;
    }
    return false;
}

bool MapSession::ApplyRepairTo(int key, float amount) {
    if (key >= 200000) {
        size_t i = (size_t)(key - 200000);
        return i < aircraft_.size() &&
               aircraft_[i].Repair(amount) > 0.0f;
    }
    if (key >= 100000) {
        size_t i = (size_t)(key - 100000);
        return i < boats_.size() && boats_[i].Repair(amount) > 0.0f;
    }
    if (key >= 0 && (size_t)key < vehicles_.size())
        return vehicles_[(size_t)key].Repair(amount) > 0.0f;
    return false;
}

bool MapSession::PressRepairKey() {
    if (!player.s.alive || player.s.downed || Driving() ||
        Boating() || Flying() || Dropping() || Swimming() ||
        inventoryOpen_ || repairChannel_.active)
        return false;
    if (consumables_.RepairKitCount() <= 0) {
        SetPickupMessage("NO REPAIR KIT - LOOT ONE (KEY 7)", 1.8f);
        EmitSound(SoundEventType::DryFire, Eye(), true,
                  CurrentWeaponId(), 0.6f, 1.3f);
        return false;
    }
    const int key = NearestRepairable();
    if (key < 0) {
        SetPickupMessage(
            "NO DAMAGED VEHICLE IN RANGE TO REPAIR", 1.8f);
        return false;
    }
    float health, maxHealth;
    Vec3 pos;
    if (!RepairTarget(key, health, maxHealth, pos)) return false;
    CancelConsumableUse();
    ExitThrowableMode(false);
    weapons_[weaponIndex_].CancelReload();
    adsBlend_ = 0.0f;
    if (!repairChannel_.Start(key)) return false;
    repairStartHealth_ = health;
    SetPickupMessage("REPAIRING VEHICLE - HOLD POSITION...", 2.0f);
    EmitSound(SoundEventType::RepairUse, pos, true, 0, 0.8f, 1.0f);
    Log(LogLevel::Info, "repair: channel started (hull %.0f/%.0f)",
        (double)health, (double)maxHealth);
    return true;
}

void MapSession::CancelRepair(const char* why) {
    if (!repairChannel_.active) return;
    repairChannel_.Cancel();
    drawTimer_ = CurrentWeapon().def->drawTime * 0.6f;
    if (why && why[0])
        SetPickupMessage(std::string("REPAIR CANCELLED - ") + why,
                         1.4f);
    Log(LogLevel::Info, "repair: cancelled (%s)", why ? why : "");
}

void MapSession::TickRepair(const MapInput& input, float dt) {
    if (!repairChannel_.active) return;
    const int key = repairChannel_.targetKey;
    float health, maxHealth;
    Vec3 pos;
    const bool valid = RepairTarget(key, health, maxHealth, pos);
    const float range = game::RepairKit().range +
                        (key >= 200000 ? 2.0f
                         : key >= 100000 ? 1.0f
                                         : 0.0f);
    const bool cancel =
        !valid || !player.s.alive || player.s.downed ||
        (pos - player.s.position).Length() > range + 0.6f ||
        health < repairStartHealth_ - 1.0f || // hull taking fire
        health <= 0.0f || input.jump || input.fire ||
        input.sprint || input.reload ||
        std::fabs(input.moveForward) > 0.85f ||
        std::fabs(input.moveRight) > 0.85f;
    if (cancel) {
        CancelRepair(!valid          ? "vehicle gone"
                     : health <= 0.0f ? "wrecked"
                     : input.fire     ? "fire"
                                      : "moved");
        return;
    }
    if (!repairChannel_.Tick(dt)) return;
    // Completed: spend the kit, restore the hull chunk.
    if (!consumables_.SpendRepairKit()) return;
    const float amount =
        game::RepairChannel::RepairAmount(maxHealth);
    const float before = health;
    if (!ApplyRepairTo(key, amount)) return;
    float after, maxAfter;
    Vec3 posAfter;
    RepairTarget(key, after, maxAfter, posAfter);
    SetPickupMessage(
        "REPAIRED +" + std::to_string(int(after - before)) +
            " HP (" +
            std::to_string(int(after / maxAfter * 100.0f)) + "% - " +
            game::VehicleDamageStateName(
                game::VehicleDamageStateFor(after, maxAfter)) +
            ")",
        2.5f);
    EmitSound(SoundEventType::RepairUse, pos, true, 0, 0.9f, 1.35f);
    drawTimer_ = CurrentWeapon().def->drawTime * 0.7f;
    Log(LogLevel::Info, "repair: done, hull %.0f -> %.0f/%.0f",
        (double)before, (double)after, (double)maxAfter);
}

std::string MapSession::VehiclePrompt() const {
    if (editor_.active) return std::string(); // editor HUD instead
    char buf[96];
    switch (drop_.phase) {
        case game::DropPhase::Plane:
            std::snprintf(buf, sizeof(buf),
                          "[F] JUMP   ALT %.0f M",
                          (double)drop_.altitudeAboveGround);
            return buf;
        case game::DropPhase::Freefall:
            std::snprintf(buf, sizeof(buf),
                          "[F] DEPLOY CHUTE   ALT %.0f M",
                          (double)drop_.altitudeAboveGround);
            return buf;
        case game::DropPhase::Chute:
            std::snprintf(buf, sizeof(buf), "ALT %.0f M   W SURGE  "
                                            "S FLARE",
                          (double)drop_.altitudeAboveGround);
            return buf;
        default:
            break;
    }
    if (Repairing()) {
        std::snprintf(buf, sizeof(buf), "REPAIRING... %.0f%%",
                      (double)(RepairProgress01() * 100.0f));
        return buf;
    }
    if (Flying()) {
        const game::Aircraft& a = aircraft_[(size_t)flyingIndex_];
        const char* state =
            game::VehicleDamageStateName(a.damage.state);
        if (a.damage.Burning())
            return "[F] BAIL OUT - ON FIRE!";
        if (a.kind == game::AircraftKind::Helicopter) {
            if (a.Airborne() && a.BailoutHeight())
                std::snprintf(buf, sizeof(buf),
                              "[F] BAIL OUT (CHUTE)  ALT %.0f M  "
                              "%.0f KM/H  %s",
                              (double)a.altitudeAgl,
                              (double)a.SpeedKmh(), state);
            else if (a.Airborne())
                std::snprintf(buf, sizeof(buf),
                              "SPACE CLIMB  CTRL DESCEND  ALT "
                              "%.0f M  %.0f KM/H",
                              (double)a.altitudeAgl,
                              (double)a.SpeedKmh());
            else
                std::snprintf(buf, sizeof(buf),
                              "[F] EXIT  HOLD SPACE TO LIFT OFF  "
                              "ROTOR %.0f%%",
                              (double)(a.spool01 * 100.0f));
            return buf;
        }
        if (a.stalled) return "STALL - NOSE DOWN, BUILD SPEED";
        if (a.Airborne() && a.BailoutHeight())
            std::snprintf(buf, sizeof(buf),
                          "[F] BAIL OUT (CHUTE)  ALT %.0f M  "
                          "%.0f KM/H  THR %.0f%%  %s",
                          (double)a.altitudeAgl, (double)a.SpeedKmh(),
                          (double)(a.throttle01 * 100.0f), state);
        else if (a.Airborne())
            std::snprintf(buf, sizeof(buf),
                          "ALT %.0f M  %.0f KM/H  THR %.0f%%",
                          (double)a.altitudeAgl, (double)a.SpeedKmh(),
                          (double)(a.throttle01 * 100.0f));
        else
            std::snprintf(buf, sizeof(buf),
                          "[F] EXIT  W THROTTLE  SPACE ROTATE  "
                          "%.0f KM/H  THR %.0f%%",
                          (double)a.SpeedKmh(),
                          (double)(a.throttle01 * 100.0f));
        return buf;
    }
    if (Driving()) {
        const game::Vehicle& v = vehicles_[(size_t)drivingIndex_];
        if (v.flipped) return "FLIPPED - RECOVERING";
        std::snprintf(buf, sizeof(buf),
                      "[F] EXIT   SPACE HANDBRAKE   %.0f KM/H",
                      (double)v.SpeedKmh());
        return buf;
    }
    if (Boating()) {
        const game::Boat& b = boats_[(size_t)boatingIndex_];
        if (b.beached)
            return "[F] EXIT   BEACHED - S REVERSE OFF";
        std::snprintf(buf, sizeof(buf), "[F] EXIT   %.0f KM/H",
                      (double)b.SpeedKmh());
        return buf;
    }
    if (const game::Aircraft* na = NearbyAircraft()) {
        // Repair hint rides along when the hull is hurt + kitted.
        if (consumables_.RepairKitCount() > 0 &&
            na->health < na->cfg.maxHealth - 0.5f)
            return std::string("[F] FLY ") +
                   game::AircraftKindName(na->kind) +
                   "   [7] REPAIR (" +
                   std::to_string(int(na->health / na->cfg.maxHealth *
                                      100.0f)) +
                   "%)";
        return std::string("[F] FLY ") +
               game::AircraftKindName(na->kind);
    }
    if (NearbyBoat()) {
        const game::Boat* nb = NearbyBoat();
        if (consumables_.RepairKitCount() > 0 &&
            nb->health < nb->cfg.maxHealth - 0.5f)
            return "[F] DRIVE BOAT   [7] REPAIR (" +
                   std::to_string(int(nb->health / nb->cfg.maxHealth *
                                      100.0f)) +
                   "%)";
        return "[F] DRIVE BOAT";
    }
    if (Swimming()) {
        if (swim_.mode == game::SwimMode::Diving)
            return swim_.Oxygen01() < 0.3f
                       ? "SPACE SURFACE - OXYGEN LOW"
                       : "SPACE SURFACE   CTRL DIVE DEEPER";
        return "SWIMMING - CTRL DIVE   SPACE MANTLE OUT";
    }
    if (NearbyVehicle()) {
        const game::Vehicle* nv = NearbyVehicle();
        if (consumables_.RepairKitCount() > 0 &&
            nv->health < nv->cfg.maxHealth - 0.5f)
            return "[F] DRIVE BUGGY   [7] REPAIR (" +
                   std::to_string(int(nv->health / nv->cfg.maxHealth *
                                      100.0f)) +
                   "%)";
        return "[F] DRIVE BUGGY";
    }
    if (consumables_.RepairKitCount() > 0 &&
        NearestRepairable() >= 0)
        return "[7] REPAIR VEHICLE";
    return std::string();
}

Vec3 MapSession::CameraEye() const {
    if (editor_.active) return editor_.cameraPos;
    if (theaterActive_) {
        auto cam = theater_.Camera();
        if (cam.valid) return cam.eye;
    }
    if (spectate_.Active() && spectate_.Camera().valid)
        return spectate_.Camera().eye;
    if (postMatch_.phase == game::PostMatchPhase::Killcam) {
        auto cam = postMatch_.Camera();
        if (cam.valid) return cam.eye;
    }
    if (Driving()) {
        const game::Vehicle& v = vehicles_[(size_t)drivingIndex_];
        float yaw = DegToRad(player.s.yawDeg);
        Vec3 fwd{std::cos(yaw), std::sin(yaw), 0};
        float dist = 7.6f + Clamp(v.Speed() * 0.07f, 0.0f, 2.6f);
        float elev = DegToRad(Clamp(13.0f - player.s.pitchDeg, -4.0f,
                                    58.0f));
        Vec3 target = v.position + Vec3{0, 0, 1.15f};
        Vec3 eye = target - fwd * (std::cos(elev) * dist) +
                   Vec3{0, 0, std::sin(elev) * dist};
        float ground = map.world.GroundHeight(eye, 1.0f, 60.0f);
        if (ground > -1e5f && eye.z < ground + 0.45f)
            eye.z = ground + 0.45f;
        return eye;
    }
    if (Flying()) {
        const game::Aircraft& a = aircraft_[(size_t)flyingIndex_];
        float yaw = DegToRad(player.s.yawDeg);
        Vec3 fwd{std::cos(yaw), std::sin(yaw), 0};
        float dist = (a.kind == game::AircraftKind::Helicopter
                          ? 15.5f
                          : 17.5f) +
                     Clamp(a.Speed() * 0.10f, 0.0f, 5.0f);
        float elev = DegToRad(Clamp(11.0f - player.s.pitchDeg, -6.0f,
                                    52.0f));
        Vec3 target = a.position + Vec3{0, 0, 1.0f};
        Vec3 eye = target - fwd * (std::cos(elev) * dist) +
                   Vec3{0, 0, std::sin(elev) * dist};
        float ground = map.world.GroundHeight(eye, 1.0f, 400.0f);
        if (ground > -1e5f && eye.z < ground + 0.5f)
            eye.z = ground + 0.5f;
        return eye;
    }
    if (Boating()) {
        const game::Boat& b = boats_[(size_t)boatingIndex_];
        float yaw = DegToRad(player.s.yawDeg);
        Vec3 fwd{std::cos(yaw), std::sin(yaw), 0};
        float dist = 9.2f + Clamp(b.Speed() * 0.16f, 0.0f, 3.4f);
        float elev = DegToRad(Clamp(12.0f - player.s.pitchDeg, -4.0f,
                                    52.0f));
        Vec3 target = b.position + Vec3{0, 0, 1.05f};
        Vec3 eye = target - fwd * (std::cos(elev) * dist) +
                   Vec3{0, 0, std::sin(elev) * dist};
        if (eye.z < match.waterLevel + 0.7f)
            eye.z = match.waterLevel + 0.7f;
        float ground = map.world.GroundHeight(eye, 1.0f, 60.0f);
        if (ground > -1e5f && eye.z < ground + 0.45f)
            eye.z = ground + 0.45f;
        return eye;
    }
    if (drop_.InPlane()) {
        float yaw = DegToRad(player.s.yawDeg);
        Vec3 fwd{std::cos(yaw), std::sin(yaw), 0};
        return drop_.planePos - fwd * 36.0f + Vec3{0, 0, 10.0f};
    }
    if (Dropping()) {
        float yaw = DegToRad(player.s.yawDeg);
        Vec3 fwd{std::cos(yaw), std::sin(yaw), 0};
        bool chute = drop_.phase == game::DropPhase::Chute;
        return player.s.position - fwd * (chute ? 8.0f : 6.5f) +
               Vec3{0, 0, chute ? 3.4f : 2.7f};
    }
    if (PlayerEmoting()) {
        // Pull back so you can see your own emote; mouse orbits.
        float yaw = DegToRad(player.s.yawDeg);
        Vec3 fwd{std::cos(yaw), std::sin(yaw), 0};
        Vec3 eye = player.s.position - fwd * 3.6f + Vec3{0, 0, 1.9f};
        float ground = map.world.GroundHeight(eye, 1.0f, 60.0f);
        if (ground > -1e5f && eye.z < ground + 0.4f) eye.z = ground + 0.4f;
        return eye;
    }
    return Eye();
}

float MapSession::CameraYawDeg() const {
    if (theaterActive_ && theater_.Camera().valid)
        return theater_.Camera().yawDeg;
    if (spectate_.Active() && spectate_.Camera().valid)
        return spectate_.Camera().yawDeg;
    if (postMatch_.phase == game::PostMatchPhase::Killcam) {
        auto cam = postMatch_.Camera();
        if (cam.valid) return cam.yawDeg;
    }
    return editor_.active ? editor_.yawDeg : player.s.yawDeg;
}

float MapSession::CameraPitchDeg() const {
    if (editor_.active) return editor_.pitchDeg;
    if (theaterActive_ && theater_.Camera().valid)
        return theater_.Camera().pitchDeg;
    if (spectate_.Active() && spectate_.Camera().valid)
        return spectate_.Camera().pitchDeg;
    if (postMatch_.phase == game::PostMatchPhase::Killcam) {
        auto cam = postMatch_.Camera();
        if (cam.valid) return cam.pitchDeg;
    }
    if (Driving())
        return -Clamp(13.0f - player.s.pitchDeg, -4.0f, 58.0f) + 4.0f;
    if (Flying())
        return -Clamp(11.0f - player.s.pitchDeg, -6.0f, 52.0f) + 4.0f;
    if (Boating())
        return -Clamp(12.0f - player.s.pitchDeg, -4.0f, 52.0f) + 4.0f;
    if (drop_.InPlane()) return -10.0f + player.s.pitchDeg * 0.35f;
    if (Dropping())
        return (drop_.phase == game::DropPhase::Chute ? -16.0f
                                                       : -20.0f) +
               player.s.pitchDeg * 0.3f;
    if (PlayerEmoting()) return -10.0f + player.s.pitchDeg * 0.3f;
    return player.s.pitchDeg;
}

Mat4 MapSession::ViewModelWorld() const {
    // Pose angles: aim + sway lag + recoil rise, reload dip and
    // draw lower rotate the muzzle down.
    float yaw = player.s.yawDeg + swayYawDeg_;
    float pitch = player.s.pitchDeg + swayPitchDeg_ + viewKick_ * 2.2f;
    if (CurrentWeapon().Reloading())
        pitch -= std::sin(ReloadProgress01() * kPi) * 16.0f;
    pitch -= (1.0f - DrawProgress01()) * 24.0f;

    const float y = DegToRad(yaw), p = DegToRad(pitch);
    Vec3 fwd{std::cos(p) * std::cos(y), std::cos(p) * std::sin(y),
             std::sin(p)};
    Vec3 right = fwd.Cross(Vec3{0, 0, 1});
    right = right.Length() > 0.01f ? right.Normalized()
                                   : player.s.RightFlat();
    const Vec3 up = right.Cross(fwd).Normalized();

    // Hip offset (right + down) blends to the sight line in ADS.
    const float ads = adsBlend_;
    float rightOff = Lerp(0.16f, 0.0f, ads);
    float downOff = Lerp(0.145f,
                         MapCatalogViewModelMetrics(CurrentWeaponId())
                             .sightZ,
                         ads);
    const float fwdOff = Lerp(0.30f, 0.24f, ads);
    const float bobScale = bobAmount_ * (1.0f - ads * 0.85f);
    rightOff += std::sin(bobPhase_) * 0.010f * bobScale;
    downOff -= std::fabs(std::cos(bobPhase_)) * 0.008f * bobScale;

    Vec3 origin = Eye() + fwd * fwdOff + right * rightOff - up * downOff;
    origin = origin - fwd * (viewKick_ * 0.035f);       // recoil push-back
    origin = origin - up * ((1.0f - DrawProgress01()) * 0.16f);

    // Row-vector basis: local +X fwd, +Y left (-right), +Z up.
    Mat4 m = Mat4::Identity();
    m.m[0][0] = fwd.x;    m.m[0][1] = fwd.y;    m.m[0][2] = fwd.z;
    m.m[1][0] = -right.x; m.m[1][1] = -right.y; m.m[1][2] = -right.z;
    m.m[2][0] = up.x;     m.m[2][1] = up.y;     m.m[2][2] = up.z;
    m.m[3][0] = origin.x; m.m[3][1] = origin.y; m.m[3][2] = origin.z;
    return m;
}

Vec3 MapSession::MuzzleWorld() const {
    const Mat4 m = ViewModelWorld();
    const ViewModelMetrics metrics =
        MapCatalogViewModelMetrics(CurrentWeaponId());
    float muzzleX = metrics.muzzleX;
    if (CurrentWeapon().Suppressed()) muzzleX += 0.16f;
    else if (CurrentWeapon().Attachment(game::AttachSlot::Muzzle))
        muzzleX += 0.07f; // compensator
    const float boreZ = metrics.boreZ;
    const Vec3 local{muzzleX, 0.0f, boreZ};
    return {local.x * m.m[0][0] + local.y * m.m[1][0] +
                local.z * m.m[2][0] + m.m[3][0],
            local.x * m.m[0][1] + local.y * m.m[1][1] +
                local.z * m.m[2][1] + m.m[3][1],
            local.x * m.m[0][2] + local.y * m.m[1][2] +
                local.z * m.m[2][2] + m.m[3][2]};
}

#ifdef _WIN32
// ---- GPU scene --------------------------------------------------------------

namespace {

bool CreateGpuMesh(render::RenderDevice& device,
                   const MapSurfaceMesh& surf, render::Mesh& out) {
    std::vector<render::Vertex> verts;
    verts.reserve(surf.vertices.size());
    for (const MapRenderVertex& v : surf.vertices) {
        render::Vertex rv{};
        std::memcpy(rv.pos, v.pos, sizeof(rv.pos));
        std::memcpy(rv.normal, v.normal, sizeof(rv.normal));
        std::memcpy(rv.uv, v.uv, sizeof(rv.uv));
        std::memcpy(rv.tangent, v.tangent, sizeof(rv.tangent));
        verts.push_back(rv);
    }
    return out.create(device.device(), verts, surf.indices);
}

uint32_t UploadMesh(render::RenderDevice& device,
                    render::SceneRenderer& renderer,
                    const MapSurfaceMesh& surf) {
    render::Mesh mesh;
    if (!CreateGpuMesh(device, surf, mesh)) return 0;
    return renderer.addMesh(std::move(mesh), false,
                            surf.materialName);
}

uint32_t MakeMaterial(render::SceneRenderer& renderer, const char* name,
                      Color color, float roughness, float metalness,
                      Color emissive = {0, 0, 0, 1},
                      render::BlendMode blend = render::BlendMode::Opaque,
                      bool depthWrite = true, bool doubleSided = false) {
    render::Material mat;
    mat.name = name;
    mat.constants.baseColor[0] = color.r;
    mat.constants.baseColor[1] = color.g;
    mat.constants.baseColor[2] = color.b;
    mat.constants.baseColor[3] = color.a;
    mat.constants.emissive[0] = emissive.r;
    mat.constants.emissive[1] = emissive.g;
    mat.constants.emissive[2] = emissive.b;
    mat.constants.emissive[3] = 1.0f;
    mat.constants.roughness = roughness;
    mat.constants.metalness = metalness;
    mat.blend = blend;
    mat.depthWrite = depthWrite;
    mat.doubleSided = doubleSided;
    return renderer.addMaterial(std::move(mat));
}

// Row-vector basis matrix: rows are the local axes in world space.
Mat4 BasisMatrix(Vec3 xAxis, Vec3 yAxis, Vec3 zAxis, Vec3 origin) {
    Mat4 m = Mat4::Identity();
    m.m[0][0] = xAxis.x; m.m[0][1] = xAxis.y; m.m[0][2] = xAxis.z;
    m.m[1][0] = yAxis.x; m.m[1][1] = yAxis.y; m.m[1][2] = yAxis.z;
    m.m[2][0] = zAxis.x; m.m[2][1] = zAxis.y; m.m[2][2] = zAxis.z;
    m.m[3][0] = origin.x; m.m[3][1] = origin.y; m.m[3][2] = origin.z;
    return m;
}

Color ImpactColor(physics::Surface surface) {
    switch (surface) {
        case physics::Surface::Metal: return {0.10f, 0.10f, 0.11f, 1};
        case physics::Surface::Wood: return {0.16f, 0.10f, 0.05f, 1};
        case physics::Surface::Dirt:
        case physics::Surface::Sand: return {0.14f, 0.10f, 0.06f, 1};
        case physics::Surface::Glass: return {0.65f, 0.80f, 0.85f, 1};
        case physics::Surface::Flesh: return {0.35f, 0.03f, 0.03f, 1};
        case physics::Surface::Snow: return {0.45f, 0.50f, 0.58f, 1};
        default: return {0.08f, 0.08f, 0.08f, 1}; // concrete scorch
    }
}

// 3x5 font for HUD text (rows top->bottom, '#' = set).
const char* const* GlyphRows(char c) {
    using Rows = const char* const[5];
    static const Rows k0 = {"###", "# #", "# #", "# #", "###"};
    static const Rows k1 = {" # ", "## ", " # ", " # ", "###"};
    static const Rows k2 = {"## ", "  #", " # ", "#  ", "###"};
    static const Rows k3 = {"## ", "  #", " # ", "  #", "## "};
    static const Rows k4 = {"# #", "# #", "###", "  #", "  #"};
    static const Rows k5 = {"###", "#  ", "## ", "  #", "## "};
    static const Rows k6 = {"###", "#  ", "###", "# #", "###"};
    static const Rows k7 = {"###", "  #", " # ", " # ", " # "};
    static const Rows k8 = {"###", "# #", "###", "# #", "###"};
    static const Rows k9 = {"###", "# #", "###", "  #", "###"};
    static const Rows kSlash = {"  #", "  #", " # ", "#  ", "#  "};
    static const Rows kSpace = {"   ", "   ", "   ", "   ", "   "};
    static const Rows kA = {" # ", "# #", "###", "# #", "# #"};
    static const Rows kB = {"## ", "# #", "## ", "# #", "## "};
    static const Rows kC = {" ##", "#  ", "#  ", "#  ", " ##"};
    static const Rows kD = {"## ", "# #", "# #", "# #", "## "};
    static const Rows kE = {"###", "#  ", "## ", "#  ", "###"};
    static const Rows kF = {"###", "#  ", "## ", "#  ", "#  "};
    static const Rows kG = {" ##", "#  ", "# #", "# #", " ##"};
    static const Rows kH = {"# #", "# #", "###", "# #", "# #"};
    static const Rows kI = {"###", " # ", " # ", " # ", "###"};
    static const Rows kJ = {"  #", "  #", "  #", "# #", " # "};
    static const Rows kK = {"# #", "# #", "## ", "# #", "# #"};
    static const Rows kL = {"#  ", "#  ", "#  ", "#  ", "###"};
    static const Rows kM = {"# #", "###", "###", "# #", "# #"};
    static const Rows kN = {"# #", "###", "###", "###", "# #"};
    static const Rows kO = {" # ", "# #", "# #", "# #", " # "};
    static const Rows kP = {"## ", "# #", "## ", "#  ", "#  "};
    static const Rows kQ = {" # ", "# #", "# #", "## ", " ##"};
    static const Rows kR = {"## ", "# #", "## ", "# #", "# #"};
    static const Rows kS = {" ##", "#  ", " # ", "  #", "## "};
    static const Rows kT = {"###", " # ", " # ", " # ", " # "};
    static const Rows kU = {"# #", "# #", "# #", "# #", "###"};
    static const Rows kV = {"# #", "# #", "# #", "# #", " # "};
    static const Rows kW = {"# #", "# #", "###", "###", "# #"};
    static const Rows kX = {"# #", "# #", " # ", "# #", "# #"};
    static const Rows kY = {"# #", "# #", " # ", " # ", " # "};
    static const Rows kZ = {"###", "  #", " # ", "#  ", "###"};
    static const Rows kColon = {"   ", " # ", "   ", " # ", "   "};
    static const Rows kDot = {"   ", "   ", "   ", "   ", " # "};
    static const Rows kMinus = {"   ", "   ", "###", "   ", "   "};
    static const Rows kPlus = {"   ", " # ", "###", " # ", "   "};
    static const Rows kHash = {"# #", "###", "# #", "###", "# #"};
    static const Rows kLBracket = {" ##", " # ", " # ", " # ", " ##"};
    static const Rows kRBracket = {"## ", " # ", " # ", " # ", "## "};
    static const Rows kBang = {" # ", " # ", " # ", "   ", " # "};
    static const Rows kQuest = {"## ", "  #", " # ", "   ", " # "};
    static const Rows kComma = {"   ", "   ", "   ", " # ", "#  "};
    static const Rows kLParen = {"  #", " # ", " # ", " # ", "  #"};
    static const Rows kRParen = {"#  ", " # ", " # ", " # ", "#  "};
    static const Rows kPct = {"# #", "  #", " # ", "#  ", "# #"};
    if (c >= 'a' && c <= 'z') c = (char)(c - 'a' + 'A');
    switch (c) {
        case '0': return k0;
        case '1': return k1;
        case '2': return k2;
        case '3': return k3;
        case '4': return k4;
        case '5': return k5;
        case '6': return k6;
        case '7': return k7;
        case '8': return k8;
        case '9': return k9;
        case '/': return kSlash;
        case ' ': return kSpace;
        case 'A': return kA;
        case 'B': return kB;
        case 'C': return kC;
        case 'D': return kD;
        case 'E': return kE;
        case 'F': return kF;
        case 'G': return kG;
        case 'H': return kH;
        case 'I': return kI;
        case 'J': return kJ;
        case 'K': return kK;
        case 'L': return kL;
        case 'M': return kM;
        case 'N': return kN;
        case 'O': return kO;
        case 'P': return kP;
        case 'Q': return kQ;
        case 'R': return kR;
        case 'S': return kS;
        case 'T': return kT;
        case 'U': return kU;
        case 'V': return kV;
        case 'W': return kW;
        case 'X': return kX;
        case 'Y': return kY;
        case 'Z': return kZ;
        case ':': return kColon;
        case '.': return kDot;
        case '-': return kMinus;
        case '+': return kPlus;
        case '#': return kHash;
        case '[': return kLBracket;
        case ']': return kRBracket;
        case '!': return kBang;
        case '?': return kQuest;
        case ',': return kComma;
        case '(': return kLParen;
        case ')': return kRParen;
        case '%': return kPct;
        default: return kSpace;
    }
}

} // namespace

void MapGpuScene::Reset() {
    uploaded_ = false;
    scene_ = Scene{};
    for (auto& parts : viewModelParts_) parts.clear();
    for (auto& row : attachmentParts_)
        for (auto& parts : row) parts.clear();
    botBaseParts_.clear();
    for (auto& parts : botOutfitParts_) parts.clear();
    for (auto& parts : botHelmetParts_) parts.clear();
    for (auto& parts : botBackpackParts_) parts.clear();
    buggyParts_.clear();
    boatParts_.clear();
    heliParts_.clear();
    lightPlaneParts_.clear();
    chuteParts_.clear();
    planeParts_.clear();
}


namespace {
// CoD4 map materials: decode by name from zone files under
// game.cod4Path + common installs first, then cwd/exe ancestors
// (zone/english/*.ff), with external .iwi fallback; flat colour
// only when no zone carries the material.
struct CodMaterialCache {
    bool tried = false;
    std::vector<std::shared_ptr<const assets::ff::Zone>> zones;
    std::vector<std::string> zonePaths;
    assets::ImageSearchRoots roots;
    std::map<std::string, uint32_t> byName;
    int textured = 0, flat = 0;
};
CodMaterialCache& CodCache() { static CodMaterialCache c; return c; }

void LoadCodZones() {
    CodMaterialCache& cache = CodCache();
    if (cache.tried) return;
    cache.tried = true;
    Log(LogLevel::Info, "map materials: searching CoD4 assets under %s = %s",
        kCod4PathConfigKey, ConfiguredCod4Path().c_str());
    std::vector<std::filesystem::path> zoneDirs;
    auto addRoot = [&](const std::filesystem::path& root) {
        if (root.empty()) return;
        std::string s = root.string();
        if (std::find(cache.roots.begin(), cache.roots.end(), s) ==
            cache.roots.end())
            cache.roots.push_back(s);
        for (const char* sub : {"zone/english", "zone"}) {
            std::filesystem::path dir = root / sub;
            if (std::find(zoneDirs.begin(), zoneDirs.end(), dir) ==
                zoneDirs.end())
                zoneDirs.push_back(dir);
        }
    };
    // Configured install + common installs first: the exe may run
    // from Downloads/build while CoD4 lives on another drive.
    for (const auto& root : Cod4SearchRoots(ConfiguredCod4Path()))
        addRoot(root);
    std::vector<std::filesystem::path> roots;
    std::error_code ec;
    roots.push_back(std::filesystem::current_path(ec));
    roots.push_back(platform::FileSystem::ExeDir());
    for (auto root : roots) {
        for (int up = 0; up < 5 && !root.empty(); ++up) {
            addRoot(root);
            if (root == root.parent_path()) break;
            root = root.parent_path();
        }
    }
    const char* kZones[] = {"lobby_assets.ff", "common_mp.ff",
        "code_post_gfx_mp.ff", "localized_common_mp.ff",
        "localized_code_post_gfx_mp.ff", "ui_mp.ff", "mp_lobby.ff"};
    // Shared zone cache: zones already opened by character loading
    // are reused, not inflated/enumerated again.
    for (const auto& dir : zoneDirs) {
        std::error_code dirEc;
        if (!std::filesystem::is_directory(dir, dirEc)) continue;
        for (const char* name : kZones) {
            std::string s = (dir / name).string();
            if (std::find(cache.zonePaths.begin(), cache.zonePaths.end(),
                          s) != cache.zonePaths.end())
                continue;
            cache.zonePaths.push_back(s);
            std::string error;
            auto zone = assets::ff::OpenZoneCached(s, error);
            if (!zone) {
                if (error.find("cannot open") == std::string::npos)
                    Log(LogLevel::Warning, "map materials: %s: %s",
                        s.c_str(), error.c_str());
                continue;
            }
            cache.zones.push_back(zone);
            Log(LogLevel::Info,
                "map materials: CoD4 zone %s (%zu assets, %zu walked%s%s) | %s",
                s.c_str(), zone->Assets().size(),
                zone->WalkedAssets(),
                zone->WalkStopReason().empty() ? "" : ", walkStop ",
                zone->WalkStopReason().c_str(),
                zone->WalkDiagnostics().c_str());
        }
    }
    if (cache.zones.empty())
        Log(LogLevel::Warning,
            "map materials: no CoD4 zone files found (zone/english/*.ff "
            "under %s = %s, common installs, or cwd/exe); flat colours",
            kCod4PathConfigKey, ConfiguredCod4Path().c_str());
}

uint32_t CodMapMaterial(render::RenderDevice& device,
                        render::SceneRenderer& renderer,
                        const MapSurfaceMesh& surf) {
    CodMaterialCache& cache = CodCache();
    auto it = cache.byName.find(surf.materialName);
    if (it != cache.byName.end()) return it->second;
    LoadCodZones();
    uint32_t id = 0;
    // Procedural terrain names (terrain/grass, props/trunk, ...)
    // never exist in CoD zones: fall back to zone materials whose
    // name carries the same keyword, ranked by
    // CodMapMaterialFallbackCandidates (gfx_/bullethit/impact
    // decals excluded, mc/ world materials preferred), chosen from
    // evidence in the actual zone at runtime and logged.
    std::vector<std::string> tryNames{surf.materialName};
    {
        std::string kw = Lower(surf.materialName);
        size_t slash = kw.rfind('/');
        if (slash != std::string::npos) kw = kw.substr(slash + 1);
        if (kw == "canopy" || kw == "pine" || kw == "bush" ||
            kw == "grass") kw = "grass";
        if (kw == "trunk" || kw == "deadwood") kw = "wood";
        if (kw == "seabed") kw = "sand";
        if (kw == "vertexcolor") kw = "dirt";
        std::vector<std::string> materialNames;
        for (const auto& zone : cache.zones)
            for (const auto& a : zone->Assets())
                if (a.type == assets::ff::AssetType::Material)
                    materialNames.push_back(a.name);
        for (const std::string& name :
             CodMapMaterialFallbackCandidates(kw, materialNames))
            if (std::find(tryNames.begin(), tryNames.end(), name) ==
                tryNames.end())
                tryNames.push_back(name);
    }
    for (const std::string& tryName : tryNames) {
     for (const auto& zone : cache.zones) {
        std::string error, warnings;
        auto decoded = assets::DecodeMaterialByName(
            *zone, tryName, cache.roots, error, &warnings);
        if (!decoded) continue;
        render::Material mat = render::MaterialFromDecoded(
            device.device(), *decoded, &warnings);
        mat.doubleSided = true;
        if (mat.baseColorTex) ++cache.textured;
        id = renderer.addMaterial(std::move(mat));
        if (tryName != surf.materialName)
            Log(LogLevel::Info, "map materials: '%s' -> CoD4 '%s'",
                surf.materialName.c_str(), tryName.c_str());
        break;
     }
     if (id) break;
    }
    if (!id) {
        ++cache.flat;
        id = MakeMaterial(renderer, surf.materialName.c_str(),
                          surf.color, 0.85f, 0.0f);
    }
    cache.byName[surf.materialName] = id;
    return id;
}

struct CodGpuPart { uint32_t meshId = 0, materialId = 0; };
// CoD4 weapon viewmodel xmodel (bind pose) + decoded materials.
// Candidates per catalog gun; procedural fallback logged by caller.
bool CodWeaponViewModel(render::RenderDevice& device,
                        render::SceneRenderer& renderer, int catalogId,
                        std::vector<CodGpuPart>& out) {
    if (catalogId < 0 || catalogId >= 5) return false;
    LoadCodZones();
    CodMaterialCache& cache = CodCache();
    if (cache.zones.empty()) {
        Log(LogLevel::Warning,
            "cod weapon %d: skipped, no CoD4 zones; procedural viewmodel",
            catalogId);
        return false;
    }
    // Exact retail _mp candidates first, then variants actually
    // present in the zones ranked by gun-keyword token (weapon
    // gunXModel nested assets are recorded by the walker).
    std::vector<std::string> xmodelNames;
    for (const auto& zone : cache.zones)
        for (const auto& a : zone->Assets())
            if (a.type == assets::ff::AssetType::XModel)
                xmodelNames.push_back(a.name);
    std::vector<std::string> names =
        RankCodViewModelNames(catalogId, xmodelNames);
    {
        int vmCount = 0;
        std::string sample;
        for (const auto& zone : cache.zones)
            for (const auto& a : zone->Assets())
                if (a.type == assets::ff::AssetType::XModel &&
                    Lower(a.name).find("viewmodel") != std::string::npos) {
                    if (vmCount < 8) sample += " " + a.name;
                    ++vmCount;
                }
        Log(LogLevel::Info,
            "cod weapon %d: %d viewmodel xmodels in zones:%s",
            catalogId, vmCount, sample.c_str());
    }
    for (const std::string& nameStr : names) {
        const char* name = nameStr.c_str();
        for (size_t zi = 0; zi < cache.zones.size(); ++zi) {
            std::string error;
            auto model = assets::DecodeXModelByName(*cache.zones[zi], name, error);
            if (!model || model->lods.empty() || model->lods[0].surfaces.empty()) {
                // Present in the zone but undecodable is evidence,
                // not a miss: log it (absent names stay silent).
                if (error.find("not in zone") == std::string::npos)
                    Log(LogLevel::Warning,
                        "cod weapon %d: '%s' in %s decode failed: %s",
                        catalogId, name, cache.zonePaths[zi].c_str(),
                        error.empty() ? "no surfaces" : error.c_str());
                continue;
            }
            // Orientation: tag_flash (or longest axis) decides muzzle end.
            float minX = 1e9f, maxX = -1e9f, minY = 1e9f, maxY = -1e9f;
            float minZ = 1e9f, maxZ = -1e9f;
            for (auto& v : model->vertices) {
                minX = std::min(minX, v.pos.x); maxX = std::max(maxX, v.pos.x);
                minY = std::min(minY, v.pos.y); maxY = std::max(maxY, v.pos.y);
                minZ = std::min(minZ, v.pos.z); maxZ = std::max(maxZ, v.pos.z);
            }
            bool flipX = false;
            for (auto& bone : model->bones) {
                std::string bn = Lower(bone.name);
                if (bn.find("tag_flash") != std::string::npos ||
                    bn.find("tag_brass") != std::string::npos) {
                    flipX = bone.bindPos.x < (minX + maxX) * 0.5f;
                    break;
                }
            }
            const float scale = 0.0254f; // CoD inches -> metres
            float muzzleX = MapCatalogViewModelMetrics(catalogId).muzzleX;
            float centerY = (minY + maxY) * 0.5f;
            float centerZ = (minZ + maxZ) * 0.5f;
            std::vector<CodGpuPart> parts;
            size_t tris = 0;
            bool ok = true;
            for (const auto& surf : model->lods[0].surfaces) {
                if (!surf.vertexCount || !surf.indexCount) continue;
                if (surf.firstVertex + surf.vertexCount > model->vertices.size() ||
                    surf.firstIndex + surf.indexCount > model->indices.size()) {
                    ok = false; break;
                }
                MapSurfaceMesh mesh;
                mesh.materialName = surf.materialName;
                mesh.color = {0.25f, 0.25f, 0.26f, 1};
                for (uint32_t i = 0; i < surf.vertexCount; ++i) {
                    const auto& src = model->vertices[surf.firstVertex + i];
                    MapRenderVertex v;
                    float x = flipX ? (maxX - src.pos.x) : (src.pos.x - minX);
                    v.pos[0] = muzzleX - (maxX - minX) * scale + x * scale;
                    v.pos[1] = (src.pos.y - centerY) * scale;
                    v.pos[2] = (src.pos.z - centerZ) * scale;
                    Vec3 n{src.normal.x, src.normal.y, src.normal.z};
                    if (flipX) n.x = -n.x;
                    n = n.Normalized();
                    v.normal[0]=n.x; v.normal[1]=n.y; v.normal[2]=n.z;
                    v.uv[0]=src.uv.x; v.uv[1]=src.uv.y;
                    Vec3 t{src.tangent.x, src.tangent.y, src.tangent.z};
                    if (flipX) t.x = -t.x;
                    t = t.Normalized();
                    if (t.Length() < 0.5f) t = {1,0,0};
                    v.tangent[0]=t.x; v.tangent[1]=t.y; v.tangent[2]=t.z;
                    v.tangent[3]=flipX ? -1.0f : 1.0f;
                    mesh.vertices.push_back(v);
                }
                for (uint32_t i = 0; i < surf.indexCount; ++i) {
                    uint32_t idx = model->indices[surf.firstIndex + i];
                    if (idx < surf.firstVertex ||
                        idx >= surf.firstVertex + surf.vertexCount) {
                        ok = false; break;
                    }
                    mesh.indices.push_back(idx - surf.firstVertex);
                }
                if (!ok) break;
                if (flipX) {
                    for (size_t i = 0; i + 2 < mesh.indices.size(); i += 3)
                        std::swap(mesh.indices[i+1], mesh.indices[i+2]);
                }
                uint32_t meshId = UploadMesh(device, renderer, mesh);
                if (!meshId) { ok = false; break; }
                parts.push_back({meshId, CodMapMaterial(device, renderer, mesh)});
                tris += mesh.indices.size() / 3;
            }
            if (ok && !parts.empty()) {
                Log(LogLevel::Info,
                    "cod weapon %d: viewmodel '%s' from %s (%zu surfaces, %zu tris)",
                    catalogId, name, cache.zonePaths[zi].c_str(),
                    parts.size(), tris);
                out = std::move(parts);
                return true;
            }
            Log(LogLevel::Warning,
                "cod weapon %d: '%s' in %s unusable; trying next",
                catalogId, name, cache.zonePaths[zi].c_str());
        }
    }
    Log(LogLevel::Warning,
        "cod weapon %d: no viewmodel xmodel found in zones; procedural viewmodel",
        catalogId);
    return false;
}
} // namespace

bool MapGpuScene::Upload(render::RenderDevice& device,
                         render::SceneRenderer& renderer,
                         const LoadedMap& map, std::string& error) {
    if (uploaded_) return true;
    if (!map.valid()) {
        error = "map not loaded";
        return false;
    }
    size_t triangles = 0;
    size_t lodVariantCount = 0, lodTriangles[3] = {0, 0, 0};
    for (size_t si = 0; si < map.surfaces.size(); ++si) {
        const MapSurfaceMesh& surf = map.surfaces[si];
        uint32_t meshId = UploadMesh(device, renderer, surf);
        if (!meshId) {
            error = "GPU mesh upload failed for material " +
                    surf.materialName;
            return false;
        }
        // Real LOD variant meshes (terrain chunk lodStep 2/4/8,
        // prop/building decimation): registered against the base
        // mesh so the perf plan's per-surface LOD pick draws the
        // decimated geometry, in the lit and shadow passes alike.
        if (si < map.surfaceLods.size()) {
            const MapSurfaceLods& lods = map.surfaceLods[si];
            for (int lod = 1; lod <= 3; ++lod) {
                if (!lods.has[lod - 1]) continue;
                const MapSurfaceMesh& variant =
                    lods.variants[lod - 1];
                render::Mesh gpuMesh;
                if (!CreateGpuMesh(device, variant, gpuMesh) ||
                    !renderer.addMeshLod(
                        meshId, lod, std::move(gpuMesh),
                        variant.materialName + "/lod" +
                            std::to_string(lod))) {
                    error = "GPU LOD mesh upload failed for material " +
                            surf.materialName;
                    return false;
                }
                ++lodVariantCount;
                lodTriangles[lod - 1] += variant.indices.size() / 3;
            }
        }
        uint32_t materialId = CodMapMaterial(device, renderer, surf);
        EntityId e = scene_.Create(surf.materialName);
        auto& mc = scene_.meshes.Add(e);
        mc.meshId = meshId;
        mc.materialId = materialId;
        mc.bounds = surf.bounds; // world space; entity at origin
        mc.castShadow = true;
        triangles += surf.indices.size() / 3;
    }
    Log(LogLevel::Info,
        "map materials: %d CoD4 textured, %d flat fallback, %zu zones",
        CodCache().textured, CodCache().flat, CodCache().zones.size());
    Log(LogLevel::Info,
        "map gpu: %zu surfaces, %zu LOD0 tris, %zu LOD variants "
        "(lod1/2/3 tris %zu/%zu/%zu)",
        map.surfaces.size(), triangles, lodVariantCount,
        lodTriangles[0], lodTriangles[1], lodTriangles[2]);

    // Viewmodels (catalog guns + attachment overlays) + fx.
    using M = ViewModelMaterial;
    const uint32_t kindMaterials[(size_t)M::Count] = {
        MakeMaterial(renderer, "vm_gunmetal", {0.13f, 0.13f, 0.14f, 1},
                     0.45f, 0.80f, {0, 0, 0, 1}, render::BlendMode::Opaque,
                     true, true),
        MakeMaterial(renderer, "vm_polymer", {0.05f, 0.05f, 0.055f, 1},
                     0.85f, 0.0f, {0, 0, 0, 1}, render::BlendMode::Opaque,
                     true, true),
        MakeMaterial(renderer, "vm_accent", {0.85f, 0.45f, 0.05f, 1},
                     0.60f, 0.10f, {0, 0, 0, 1}, render::BlendMode::Opaque,
                     true, true),
        MakeMaterial(renderer, "vm_lens", {0.02f, 0.05f, 0.10f, 1}, 0.15f,
                     0.0f, {0.05f, 0.15f, 0.35f, 1},
                     render::BlendMode::Opaque, true, true),
        MakeMaterial(renderer, "vm_wood", {0.36f, 0.22f, 0.12f, 1}, 0.80f,
                     0.0f, {0, 0, 0, 1}, render::BlendMode::Opaque, true,
                     true),
    };
    for (int id = 0; id < MapWeaponCatalogCount(); ++id) {
        std::vector<CodGpuPart> codParts;
        if (CodWeaponViewModel(device, renderer, id, codParts)) {
            for (auto& part : codParts)
                viewModelParts_[id].push_back({part.meshId, part.materialId});
        } else {
        ViewModel vm = BuildViewModel(id);
        for (const ViewModelPart& part : vm.parts) {
            uint32_t meshId = UploadMesh(device, renderer, part.mesh);
            if (!meshId) {
                error = "GPU viewmodel upload failed";
                return false;
            }
            viewModelParts_[id].push_back(
                {meshId, kindMaterials[(size_t)part.material]});
            triangles += part.mesh.indices.size() / 3;
        }
        }
        for (int a = 0; a < int(game::AttachmentId::Count); ++a) {
            ViewModel overlay = BuildAttachmentModel(id, a);
            for (const ViewModelPart& part : overlay.parts) {
                uint32_t meshId = UploadMesh(device, renderer, part.mesh);
                if (!meshId) {
                    error = "GPU attachment upload failed";
                    return false;
                }
                attachmentParts_[id][a].push_back(
                    {meshId, kindMaterials[(size_t)part.material]});
                triangles += part.mesh.indices.size() / 3;
            }
        }
    }
    laserMaterialId_ = MakeMaterial(
        renderer, "laser_beam", {1.0f, 0.08f, 0.05f, 0.55f}, 1.0f, 0.0f,
        {2.2f, 0.10f, 0.05f, 1}, render::BlendMode::Additive, false, true);
    impactMeshId_ = UploadMesh(device, renderer, BuildUnitQuad());
    impactMaterialId_ = MakeMaterial(
        renderer, "impact_decal", {0.08f, 0.08f, 0.08f, 0.55f}, 0.95f, 0.0f,
        {0, 0, 0, 1}, render::BlendMode::Transparent, false, true);
    flashMeshId_ = UploadMesh(device, renderer, BuildMuzzleFlashMesh());
    flashMaterialId_ = MakeMaterial(
        renderer, "muzzle_flash", {1.0f, 0.55f, 0.15f, 0.85f}, 1.0f, 0.0f,
        {3.0f, 1.4f, 0.35f, 1}, render::BlendMode::Additive, false, true);
    tracerMeshId_ = UploadMesh(device, renderer, BuildUnitBox());
    tracerMaterialId_ = MakeMaterial(
        renderer, "tracer", {1.0f, 0.75f, 0.35f, 1}, 1.0f, 0.0f,
        {2.5f, 1.6f, 0.6f, 1}, render::BlendMode::Opaque, true, true);
    if (!impactMeshId_ || !flashMeshId_ || !tracerMeshId_) {
        error = "GPU weapon fx upload failed";
        return false;
    }

    // Battle royale: bot mannequin, loot crates, zone wall.
    const uint32_t botMaterials[(size_t)BotMaterial::Count] = {
        MakeMaterial(renderer, "bot_uniform", {0.32f, 0.36f, 0.22f, 1},
                     0.90f, 0.0f),
        MakeMaterial(renderer, "bot_vest", {0.16f, 0.17f, 0.14f, 1},
                     0.85f, 0.0f),
        MakeMaterial(renderer, "bot_skin", {0.72f, 0.52f, 0.40f, 1},
                     0.70f, 0.0f),
        MakeMaterial(renderer, "bot_helmet", {0.22f, 0.26f, 0.18f, 1},
                     0.60f, 0.10f),
        MakeMaterial(renderer, "bot_gun", {0.10f, 0.10f, 0.11f, 1},
                     0.45f, 0.80f),
        MakeMaterial(renderer, "bot_hitflash", {0.9f, 0.15f, 0.10f, 1},
                     0.80f, 0.0f, {0.8f, 0.05f, 0.02f, 1}),
        MakeMaterial(renderer, "bot_legs", {0.27f, 0.29f, 0.22f, 1},
                     0.90f, 0.0f),
        MakeMaterial(renderer, "bot_backpack", {0.18f, 0.20f, 0.16f, 1},
                     0.85f, 0.0f),
        MakeMaterial(renderer, "bot_accent", {0.95f, 0.63f, 0.03f, 1},
                     0.55f, 0.05f, {0.20f, 0.12f, 0.01f, 1}),
    };
    botFlashMaterialId_ = botMaterials[(size_t)BotMaterial::HitFlash];
    // Mannequin component sets: base once, each outfit/helmet/
    // backpack style once; DrawMannequin mixes them per look and
    // writes the look's colours into these shared materials.
    {
        auto uploadParts = [&](const std::vector<BotPart>& parts,
                               BotPartKind kind,
                               std::vector<BotGpuPart>& out) {
            for (const BotPart& part : parts) {
                if (part.kind != kind) continue;
                uint32_t meshId = UploadMesh(device, renderer, part.mesh);
                if (!meshId) return false;
                BotGpuPart gpu;
                gpu.meshId = meshId;
                gpu.materialId = botMaterials[(size_t)part.material];
                gpu.material = part.material;
                gpu.kind = part.kind;
                gpu.pivot = part.pivot;
                out.push_back(gpu);
                triangles += part.mesh.indices.size() / 3;
            }
            return true;
        };
        using engine::lobby::CosmeticLook;
        bool ok = true;
        {
            auto base = BuildBotMesh(CosmeticLook{});
            for (BotPartKind kind : {BotPartKind::Body, BotPartKind::ArmL,
                                     BotPartKind::ArmR, BotPartKind::Legs,
                                     BotPartKind::Gun})
                ok = uploadParts(base, kind, botBaseParts_) && ok;
        }
        for (int i = 0; i < 4 && ok; ++i) {
            CosmeticLook look; look.outfitStyle = i;
            ok = uploadParts(BuildBotMesh(look), BotPartKind::Outfit,
                             botOutfitParts_[i]);
        }
        for (int i = 0; i < 5 && ok; ++i) {
            CosmeticLook look; look.helmetStyle = i;
            ok = uploadParts(BuildBotMesh(look), BotPartKind::Helmet,
                             botHelmetParts_[i]);
        }
        for (int i = 0; i < 4 && ok; ++i) {
            CosmeticLook look; look.backpackStyle = i;
            ok = uploadParts(BuildBotMesh(look), BotPartKind::Backpack,
                             botBackpackParts_[i]);
        }
        if (!ok) {
            error = "GPU bot mesh upload failed";
            return false;
        }
    }
    // CoD4 bots/player: decoded body+head xmodels (metres) shared
    // by every mannequin draw; procedural parts above stay as the
    // fallback (and still supply the held-gun part). Loaded once -
    // the renderer registry is append-only across map resets.
    if (!codBotsTried_) {
        codBotsTried_ = true;
        CharacterLoadDesc desc;
        desc.cod4Path = ConfiguredCod4Path();
        desc.unitScale = 0.0254f; // inches -> metres (map units)
        LoadedCharacter loaded = LoadLobbyCharacter(desc);
        if (loaded.fromFastfile && !loaded.body.empty()) {
            std::vector<render::SkinnedVertex> verts;
            verts.reserve(loaded.body.vertices.size());
            for (const SkinnedGeoVertex& g : loaded.body.vertices) {
                render::SkinnedVertex v{};
                std::memcpy(v.pos, g.pos, sizeof(v.pos));
                std::memcpy(v.normal, g.normal, sizeof(v.normal));
                std::memcpy(v.uv, g.uv, sizeof(v.uv));
                std::memcpy(v.tangent, g.tangent, sizeof(v.tangent));
                std::memcpy(v.boneIndex, g.boneIndex,
                            sizeof(v.boneIndex));
                std::memcpy(v.boneWeight, g.boneWeight,
                            sizeof(v.boneWeight));
                verts.push_back(v);
            }
            render::Mesh mesh;
            if (mesh.create(device.device(), verts,
                            loaded.body.indices)) {
                codChar_.skeleton = std::move(loaded.skeleton);
                codChar_.bounds = loaded.bounds;
                codChar_.bodyMeshId = renderer.addMesh(
                    std::move(mesh), /*skinned=*/true, "cod_bot/body");
                codChar_.bodyMaterialId = MakeMaterial(
                    renderer, "cod_bot_body", {0.32f, 0.36f, 0.30f, 1},
                    0.85f, 0.0f, {0, 0, 0, 1},
                    render::BlendMode::Opaque, true, true);
                std::vector<uint32_t> materialIds;
                materialIds.reserve(loaded.materials.size());
                for (const auto& decoded : loaded.materials) {
                    std::string warnings;
                    render::Material mat = decoded
                        ? render::MaterialFromDecoded(
                              device.device(), *decoded, &warnings)
                        : render::Material{};
                    mat.doubleSided = true; // CoD winding/cull
                    if (!warnings.empty())
                        Log(LogLevel::Warning, "bots: %s",
                            warnings.c_str());
                    materialIds.push_back(
                        renderer.addMaterial(std::move(mat)));
                }
                codChar_.bodySurfaces.clear();
                for (const CharacterSurfaceRange& range :
                     loaded.surfaces) {
                    BodySurface surface;
                    surface.firstIndex = range.firstIndex;
                    surface.indexCount = range.indexCount;
                    surface.materialId =
                        range.materialIndex >= 0 &&
                                range.materialIndex <
                                    (int)materialIds.size()
                            ? materialIds[(size_t)range.materialIndex]
                            : 0; // renderer falls back to body material
                    codChar_.bodySurfaces.push_back(surface);
                }
                codIdle_ = std::move(loaded.idle);
                codRun_ = std::move(loaded.run);
                codHasRun_ = loaded.hasRunAnim;
                codBots_ = codChar_.bodyMeshId != 0;
                triangles += loaded.body.indices.size() / 3;
                Log(LogLevel::Info,
                    "bots: CoD4 character from %s shared by "
                    "bots/player (%zu verts, %zu surfaces, idle %s, "
                    "run %s)",
                    loaded.sourcePath.c_str(),
                    loaded.body.vertices.size(),
                    codChar_.bodySurfaces.size(),
                    loaded.hasIdleAnim ? "xanim" : "procedural sway",
                    codHasRun_ ? "xanim" : "procedural bob");
            }
        }
        if (!codBots_)
            Log(LogLevel::Warning,
                "bots: CoD4 character unavailable (%s); procedural "
                "mannequins instead",
                loaded.error.empty() ? "upload failed"
                                     : loaded.error.c_str());
    }
    crateMeshId_ = UploadMesh(device, renderer, BuildLootCrate());
    crateMaterialIds_[0] = MakeMaterial(
        renderer, "loot_ammo", {0.45f, 0.38f, 0.16f, 1}, 0.80f, 0.0f,
        {0.25f, 0.16f, 0.02f, 1});
    crateMaterialIds_[1] = MakeMaterial(
        renderer, "loot_health", {0.85f, 0.85f, 0.85f, 1}, 0.70f, 0.0f,
        {0.35f, 0.03f, 0.03f, 1});
    crateMaterialIds_[2] = MakeMaterial(
        renderer, "loot_armor", {0.25f, 0.35f, 0.55f, 1}, 0.50f, 0.40f,
        {0.02f, 0.06f, 0.20f, 1});
    crateMaterialIds_[3] = MakeMaterial(
        renderer, "loot_weapon", {0.85f, 0.45f, 0.05f, 1}, 0.60f, 0.10f,
        {0.35f, 0.14f, 0.01f, 1});
    crateMaterialIds_[4] = MakeMaterial(
        renderer, "loot_attachment", {0.10f, 0.55f, 0.60f, 1}, 0.50f,
        0.30f, {0.01f, 0.22f, 0.25f, 1});
    // Consumable / gear loot pads + throwable bodies + volumes.
    crateMaterialIds_[5] = MakeMaterial(
        renderer, "loot_throwable", {0.30f, 0.38f, 0.20f, 1}, 0.70f,
        0.10f, {0.10f, 0.16f, 0.03f, 1});
    crateMaterialIds_[6] = MakeMaterial(
        renderer, "loot_healitem", {0.88f, 0.86f, 0.80f, 1}, 0.70f,
        0.0f, {0.30f, 0.05f, 0.05f, 1});
    crateMaterialIds_[7] = MakeMaterial(
        renderer, "loot_gear", {0.22f, 0.30f, 0.48f, 1}, 0.45f,
        0.55f, {0.04f, 0.08f, 0.22f, 1});
    crateMaterialIds_[8] = MakeMaterial(
        renderer, "loot_repairkit", {0.85f, 0.55f, 0.08f, 1}, 0.55f,
        0.30f, {0.35f, 0.18f, 0.01f, 1});
    for (int i = 0; i < 4; ++i) {
        const game::ThrowableDef& def =
            game::ThrowableDefFor(game::ThrowableKind(i));
        char name[32];
        std::snprintf(name, sizeof(name), "throwable_%d", i);
        throwableMaterialIds_[i] = MakeMaterial(
            renderer, name, def.color, 0.55f, 0.25f,
            {def.color.r * 0.25f, def.color.g * 0.25f,
             def.color.b * 0.25f, 1});
    }
    smokeMaterialId_ = MakeMaterial(
        renderer, "smoke_volume", {0.78f, 0.80f, 0.82f, 0.32f}, 1.0f,
        0.0f, {0.20f, 0.20f, 0.21f, 1}, render::BlendMode::Transparent,
        false, true);
    fireMaterialId_ = MakeMaterial(
        renderer, "molotov_fire", {1.0f, 0.45f, 0.08f, 0.65f}, 1.0f,
        0.0f, {1.6f, 0.55f, 0.08f, 1}, render::BlendMode::Additive,
        false, true);
    flashCoreMaterialId_ = MakeMaterial(
        renderer, "flash_core", {1.0f, 1.0f, 0.95f, 0.9f}, 1.0f, 0.0f,
        {3.0f, 3.0f, 2.6f, 1}, render::BlendMode::Additive, false,
        true);
    // Aim-trainer targets: white board, orange bullseye ring
    // colour, dark stand, red hit-flash.
    targetMaterialIds_[0] = MakeMaterial(
        renderer, "target_board", {0.88f, 0.88f, 0.85f, 1}, 0.70f,
        0.0f, {0.10f, 0.10f, 0.10f, 1});
    targetMaterialIds_[1] = MakeMaterial(
        renderer, "target_bullseye", {0.95f, 0.45f, 0.05f, 1},
        0.55f, 0.05f, {0.45f, 0.18f, 0.01f, 1});
    targetMaterialIds_[2] = MakeMaterial(
        renderer, "target_stand", {0.16f, 0.17f, 0.19f, 1}, 0.80f,
        0.20f);
    targetMaterialIds_[3] = MakeMaterial(
        renderer, "target_hitflash", {0.95f, 0.15f, 0.10f, 1},
        0.70f, 0.0f, {0.85f, 0.08f, 0.03f, 1});
    airdropCrateMaterialId_ = MakeMaterial(
        renderer, "airdrop_crate", {0.75f, 0.12f, 0.10f, 1}, 0.55f,
        0.25f, {0.30f, 0.02f, 0.02f, 1});
    airdropSmokeMaterialId_ = MakeMaterial(
        renderer, "airdrop_smoke", {0.90f, 0.10f, 0.08f, 0.45f}, 1.0f,
        0.0f, {0.45f, 0.03f, 0.02f, 1}, render::BlendMode::Transparent,
        false, true);
    airdropChuteMaterialId_ = MakeMaterial(
        renderer, "airdrop_chute", {0.85f, 0.85f, 0.88f, 1}, 0.85f,
        0.0f);
    zoneMeshId_ = UploadMesh(device, renderer, BuildZoneCylinder());
    zoneMaterialId_ = MakeMaterial(
        renderer, "zone_wall", {0.15f, 0.45f, 1.0f, 0.18f}, 1.0f, 0.0f,
        {0.05f, 0.20f, 0.60f, 1}, render::BlendMode::Transparent, false,
        true);
    zoneTargetMaterialId_ = MakeMaterial(
        renderer, "zone_target", {1.0f, 1.0f, 1.0f, 0.10f}, 1.0f, 0.0f,
        {0.30f, 0.30f, 0.30f, 1}, render::BlendMode::Transparent, false,
        true);
    healthBarMeshId_ = impactMeshId_; // unit quad, billboarded
    healthBarMaterialId_ = MakeMaterial(
        renderer, "bot_healthbar", {1, 1, 1, 0.85f}, 1.0f, 0.0f,
        {0, 0, 0, 1}, render::BlendMode::Transparent, false, true);
    if (!crateMeshId_ || !zoneMeshId_) {
        error = "GPU loot/zone upload failed";
        return false;
    }

    // Vehicles + drop: buggy, wheel, parachute, plane.
    {
        using VM = VehicleMaterial;
        const uint32_t vehicleMaterials[(size_t)VM::Count] = {
            MakeMaterial(renderer, "buggy_body", {0.42f, 0.44f, 0.26f, 1},
                         0.55f, 0.25f),
            MakeMaterial(renderer, "buggy_frame", {0.09f, 0.09f, 0.10f, 1},
                         0.50f, 0.70f),
            MakeMaterial(renderer, "buggy_tire", {0.05f, 0.05f, 0.05f, 1},
                         0.95f, 0.0f),
            MakeMaterial(renderer, "buggy_seat", {0.16f, 0.14f, 0.11f, 1},
                         0.90f, 0.0f),
            MakeMaterial(renderer, "buggy_glass",
                         {0.45f, 0.65f, 0.78f, 0.35f}, 0.15f, 0.0f,
                         {0, 0, 0, 1}, render::BlendMode::Transparent,
                         false, true),
            MakeMaterial(renderer, "buggy_light", {1.0f, 0.92f, 0.70f, 1},
                         0.30f, 0.0f, {1.6f, 1.3f, 0.8f, 1}),
            MakeMaterial(renderer, "buggy_accent",
                         {0.85f, 0.42f, 0.05f, 1}, 0.60f, 0.10f),
        };
        vehicleWreckMaterialId_ = MakeMaterial(
            renderer, "buggy_wreck", {0.08f, 0.07f, 0.06f, 1}, 0.95f, 0.0f);
        for (const VehiclePart& part : BuildBuggyMesh()) {
            uint32_t meshId = UploadMesh(device, renderer, part.mesh);
            if (!meshId) { error = "GPU buggy upload failed"; return false; }
            buggyParts_.push_back(
                {meshId, vehicleMaterials[(size_t)part.material]});
            triangles += part.mesh.indices.size() / 3;
        }
        wheelMeshId_ = UploadMesh(device, renderer, BuildWheelMesh());
        wheelMaterialId_ = vehicleMaterials[(size_t)VM::Tire];
        // Speedboat: own palette over the same material kinds.
        const uint32_t boatMaterials[(size_t)VM::Count] = {
            MakeMaterial(renderer, "boat_hull", {0.88f, 0.90f, 0.92f, 1},
                         0.35f, 0.10f),
            MakeMaterial(renderer, "boat_dark", {0.10f, 0.12f, 0.14f, 1},
                         0.55f, 0.40f),
            MakeMaterial(renderer, "boat_rubber", {0.05f, 0.05f, 0.05f, 1},
                         0.95f, 0.0f),
            MakeMaterial(renderer, "boat_seat", {0.16f, 0.28f, 0.38f, 1},
                         0.85f, 0.0f),
            MakeMaterial(renderer, "boat_glass",
                         {0.45f, 0.65f, 0.78f, 0.35f}, 0.15f, 0.0f,
                         {0, 0, 0, 1}, render::BlendMode::Transparent,
                         false, true),
            MakeMaterial(renderer, "boat_light", {1.0f, 0.92f, 0.70f, 1},
                         0.30f, 0.0f, {1.6f, 1.3f, 0.8f, 1}),
            MakeMaterial(renderer, "boat_accent",
                         {0.85f, 0.25f, 0.10f, 1}, 0.50f, 0.10f),
        };
        for (const VehiclePart& part : BuildBoatMesh()) {
            uint32_t meshId = UploadMesh(device, renderer, part.mesh);
            if (!meshId) { error = "GPU boat upload failed"; return false; }
            boatParts_.push_back(
                {meshId, boatMaterials[(size_t)part.material]});
            triangles += part.mesh.indices.size() / 3;
        }
        wakeMaterialId_ = MakeMaterial(
            renderer, "boat_wake", {0.92f, 0.97f, 1.0f, 0.5f}, 1.0f,
            0.0f, {0, 0, 0, 1}, render::BlendMode::Transparent, false,
            true);
        // Flyable aircraft: heli (olive) + light plane (white/red)
        // palettes over the vehicle material kinds, spinning
        // rotor/prop meshes, damage smoke/fire billboard mats.
        const uint32_t heliMaterials[(size_t)VM::Count] = {
            MakeMaterial(renderer, "heli_body", {0.30f, 0.34f, 0.22f, 1},
                         0.50f, 0.35f),
            MakeMaterial(renderer, "heli_frame", {0.10f, 0.11f, 0.10f, 1},
                         0.50f, 0.70f),
            MakeMaterial(renderer, "heli_tire", {0.05f, 0.05f, 0.05f, 1},
                         0.95f, 0.0f),
            MakeMaterial(renderer, "heli_seat", {0.20f, 0.18f, 0.13f, 1},
                         0.90f, 0.0f),
            MakeMaterial(renderer, "heli_glass",
                         {0.40f, 0.62f, 0.75f, 0.38f}, 0.15f, 0.0f,
                         {0, 0, 0, 1}, render::BlendMode::Transparent,
                         false, true),
            MakeMaterial(renderer, "heli_light", {1.0f, 0.92f, 0.70f, 1},
                         0.30f, 0.0f, {1.6f, 1.3f, 0.8f, 1}),
            MakeMaterial(renderer, "heli_accent",
                         {0.85f, 0.42f, 0.05f, 1}, 0.55f, 0.10f),
        };
        for (const VehiclePart& part : BuildHelicopterMesh()) {
            uint32_t meshId = UploadMesh(device, renderer, part.mesh);
            if (!meshId) { error = "GPU heli upload failed"; return false; }
            heliParts_.push_back(
                {meshId, heliMaterials[(size_t)part.material]});
            triangles += part.mesh.indices.size() / 3;
        }
        const uint32_t lightPlaneMaterials[(size_t)VM::Count] = {
            MakeMaterial(renderer, "lplane_body",
                         {0.88f, 0.89f, 0.90f, 1}, 0.40f, 0.20f),
            MakeMaterial(renderer, "lplane_frame",
                         {0.12f, 0.13f, 0.15f, 1}, 0.50f, 0.60f),
            MakeMaterial(renderer, "lplane_tire",
                         {0.05f, 0.05f, 0.05f, 1}, 0.95f, 0.0f),
            MakeMaterial(renderer, "lplane_seat",
                         {0.35f, 0.22f, 0.16f, 1}, 0.85f, 0.0f),
            MakeMaterial(renderer, "lplane_glass",
                         {0.40f, 0.62f, 0.75f, 0.38f}, 0.15f, 0.0f,
                         {0, 0, 0, 1}, render::BlendMode::Transparent,
                         false, true),
            MakeMaterial(renderer, "lplane_light",
                         {1.0f, 0.92f, 0.70f, 1}, 0.30f, 0.0f,
                         {1.6f, 1.3f, 0.8f, 1}),
            MakeMaterial(renderer, "lplane_accent",
                         {0.80f, 0.16f, 0.12f, 1}, 0.50f, 0.10f),
        };
        for (const VehiclePart& part : BuildLightPlaneMesh()) {
            uint32_t meshId = UploadMesh(device, renderer, part.mesh);
            if (!meshId) { error = "GPU light plane upload failed"; return false; }
            lightPlaneParts_.push_back(
                {meshId, lightPlaneMaterials[(size_t)part.material]});
            triangles += part.mesh.indices.size() / 3;
        }
        mainRotorMeshId_ =
            UploadMesh(device, renderer, BuildMainRotorMesh(5.4f));
        tailRotorMeshId_ =
            UploadMesh(device, renderer, BuildTailRotorMesh());
        propMeshId_ =
            UploadMesh(device, renderer, BuildPropMesh(1.15f));
        rotorMaterialId_ = MakeMaterial(
            renderer, "rotor_blur", {0.08f, 0.08f, 0.09f, 0.42f},
            0.90f, 0.0f, {0, 0, 0, 1}, render::BlendMode::Transparent,
            false, true);
        vehicleSmokeMaterialId_ = MakeMaterial(
            renderer, "vehicle_smoke", {0.25f, 0.25f, 0.26f, 0.40f},
            1.0f, 0.0f, {0.03f, 0.03f, 0.03f, 1},
            render::BlendMode::Transparent, false, true);
        vehicleFireMaterialId_ = MakeMaterial(
            renderer, "vehicle_fire", {1.0f, 0.45f, 0.08f, 0.80f},
            1.0f, 0.0f, {1.8f, 0.60f, 0.08f, 1},
            render::BlendMode::Additive, false, true);
        if (!mainRotorMeshId_ || !tailRotorMeshId_ || !propMeshId_) {
            error = "GPU rotor/prop upload failed";
            return false;
        }
        using CM = ChuteMaterial;
        const uint32_t chuteMaterials[(size_t)CM::Count] = {
            MakeMaterial(renderer, "chute_orange",
                         {0.90f, 0.42f, 0.05f, 1}, 0.85f, 0.0f,
                         {0, 0, 0, 1}, render::BlendMode::Opaque, true,
                         true),
            MakeMaterial(renderer, "chute_white",
                         {0.92f, 0.90f, 0.86f, 1}, 0.85f, 0.0f,
                         {0, 0, 0, 1}, render::BlendMode::Opaque, true,
                         true),
            MakeMaterial(renderer, "chute_lines",
                         {0.10f, 0.10f, 0.10f, 1}, 0.90f, 0.0f),
        };
        for (const ChutePart& part : BuildParachuteMesh()) {
            uint32_t meshId = UploadMesh(device, renderer, part.mesh);
            if (!meshId) { error = "GPU chute upload failed"; return false; }
            chuteParts_.push_back(
                {meshId, chuteMaterials[(size_t)part.material]});
            triangles += part.mesh.indices.size() / 3;
        }
        using PM = PlaneMaterial;
        const uint32_t planeMaterials[(size_t)PM::Count] = {
            MakeMaterial(renderer, "plane_body", {0.38f, 0.42f, 0.36f, 1},
                         0.60f, 0.30f),
            MakeMaterial(renderer, "plane_accent",
                         {0.85f, 0.42f, 0.05f, 1}, 0.60f, 0.10f),
            MakeMaterial(renderer, "plane_dark", {0.06f, 0.07f, 0.09f, 1},
                         0.40f, 0.40f, {0, 0, 0, 1},
                         render::BlendMode::Opaque, true, true),
        };
        for (const PlanePart& part : BuildPlaneMesh()) {
            uint32_t meshId = UploadMesh(device, renderer, part.mesh);
            if (!meshId) { error = "GPU plane upload failed"; return false; }
            planeParts_.push_back(
                {meshId, planeMaterials[(size_t)part.material]});
            triangles += part.mesh.indices.size() / 3;
        }
        if (!wheelMeshId_) {
            error = "GPU wheel upload failed";
            return false;
        }
    }

    // Weather + editor materials. editorMaterialIds_ order:
    // 0 crate wood, 1 barrel, 2 sandbag, 3 trunk, 4 canopy,
    // 5 rock, 6 wall concrete, 7 building wall, 8 roof, 9 window,
    // 10 cactus green.
    editorMaterialIds_[0] = MakeMaterial(
        renderer, "editor_crate", {0.45f, 0.34f, 0.20f, 1}, 0.85f, 0.0f);
    editorMaterialIds_[1] = MakeMaterial(
        renderer, "editor_barrel", {0.30f, 0.38f, 0.42f, 1}, 0.45f, 0.65f);
    editorMaterialIds_[2] = MakeMaterial(
        renderer, "editor_sandbag", {0.48f, 0.44f, 0.34f, 1}, 0.95f, 0.0f);
    editorMaterialIds_[3] = MakeMaterial(
        renderer, "editor_trunk", {0.30f, 0.22f, 0.15f, 1}, 0.90f, 0.0f);
    editorMaterialIds_[4] = MakeMaterial(
        renderer, "editor_canopy", {0.16f, 0.32f, 0.14f, 1}, 0.90f, 0.0f);
    editorMaterialIds_[5] = MakeMaterial(
        renderer, "editor_rock", {0.42f, 0.42f, 0.44f, 1}, 0.95f, 0.0f);
    editorMaterialIds_[6] = MakeMaterial(
        renderer, "editor_wall", {0.55f, 0.53f, 0.50f, 1}, 0.90f, 0.0f);
    editorMaterialIds_[7] = MakeMaterial(
        renderer, "editor_building", {0.72f, 0.62f, 0.48f, 1}, 0.85f, 0.0f);
    editorMaterialIds_[8] = MakeMaterial(
        renderer, "editor_roof", {0.42f, 0.24f, 0.18f, 1}, 0.80f, 0.0f);
    editorMaterialIds_[9] = MakeMaterial(
        renderer, "editor_window", {0.10f, 0.14f, 0.20f, 1}, 0.25f, 0.10f,
        {0, 0, 0, 1}); // emissive driven by nightFactor in Draw
    editorMaterialIds_[10] = MakeMaterial(
        renderer, "editor_cactus", {0.20f, 0.44f, 0.24f, 1}, 0.85f,
        0.0f);
    ghostMaterialId_ = MakeMaterial(
        renderer, "editor_ghost", {0.95f, 0.50f, 0.08f, 0.35f}, 0.6f,
        0.0f, {0.45f, 0.20f, 0.02f, 1}, render::BlendMode::Transparent,
        false, true);
    rainMaterialId_ = MakeMaterial(
        renderer, "rain_streak", {0.65f, 0.75f, 0.90f, 0.38f}, 0.4f,
        0.0f, {0.10f, 0.13f, 0.18f, 1}, render::BlendMode::Transparent,
        false, true);
    glowMaterialId_ = MakeMaterial(
        renderer, "night_glow", {1.0f, 0.72f, 0.38f, 0.30f}, 1.0f, 0.0f,
        {0.85f, 0.55f, 0.22f, 1}, render::BlendMode::Additive, false,
        true);
    if (!ghostMaterialId_ || !rainMaterialId_ || !glowMaterialId_) {
        error = "GPU weather/editor material upload failed";
        return false;
    }

    uploaded_ = true;
    Log(LogLevel::Info,
        "map: GPU scene up (%zu surfaces, %zu triangles, viewmodels "
        "AR/SMG/sniper/shotgun/pistol + attachments)",
        map.surfaces.size(), triangles);
    return true;
}

void MapGpuScene::DrawMannequin(
    render::SceneRenderer& renderer,
    const engine::lobby::CosmeticLook& look, const Mat4& world,
    const engine::lobby::EmoteState& emote, float walkPhase,
    bool hitFlash, bool showGun) {
    using namespace engine::lobby;
    MannequinPose pose = mannequinPose(emote.kind, emote.time, walkPhase);
    // Whole-body emote transform composed onto the feet transform:
    // yaw spin, pitch/roll lean, bob/drop. Row-vector: local first.
    Mat4 body = world;
    if (emote.active()) {
        float yaw = DegToRad(pose.yawDeg);
        float pitch = DegToRad(pose.pitchDeg);
        float roll = DegToRad(pose.rollDeg);
        Mat4 spin = BasisMatrix(
            {std::cos(yaw), std::sin(yaw), 0},
            {-std::sin(yaw), std::cos(yaw), 0}, {0, 0, 1}, {});
        Mat4 lean = BasisMatrix(
            {std::cos(pitch), 0, -std::sin(pitch)}, {0, 1, 0},
            {std::sin(pitch), 0, std::cos(pitch)}, {});
        Mat4 sway = BasisMatrix(
            {1, 0, 0}, {0, std::cos(roll), std::sin(roll)},
            {0, -std::sin(roll), std::cos(roll)}, {});
        Mat4 lift = Mat4::Translation({0, 0, pose.bob - pose.drop});
        body = spin * lean * sway * lift * world;
    } else if (pose.bob != 0.0f) {
        body = Mat4::Translation({0, 0, pose.bob}) * world;
    }
    auto setColor = [&](uint32_t materialId, std::uint32_t hex,
                        float emissiveScale = 0.0f) {
        if (render::Material* mat = renderer.material(materialId)) {
            float r, g, b;
            hexToRgb(hex, r, g, b);
            mat->constants.baseColor[0] = r;
            mat->constants.baseColor[1] = g;
            mat->constants.baseColor[2] = b;
            mat->constants.baseColor[3] = 1.0f;
            mat->constants.emissive[0] = r * emissiveScale;
            mat->constants.emissive[1] = g * emissiveScale;
            mat->constants.emissive[2] = b * emissiveScale;
        }
    };
    auto colorFor = [&](BotMaterial mat) -> std::uint32_t {
        switch (mat) {
            case BotMaterial::Uniform: return look.torso;
            case BotMaterial::Legs: return look.legs;
            case BotMaterial::Helmet: return look.helmet;
            case BotMaterial::Backpack: return look.backpack;
            case BotMaterial::Accent: return look.accent;
            case BotMaterial::Skin: return look.skin;
            case BotMaterial::Vest: {
                // Darkened torso colour reads as carrier/boots.
                auto dark = [](std::uint32_t hex) {
                    std::uint32_t r = ((hex >> 16) & 0xFF) / 2;
                    std::uint32_t g = ((hex >> 8) & 0xFF) / 2;
                    std::uint32_t b = (hex & 0xFF) / 2;
                    return (r << 16) | (g << 8) | b;
                };
                return dark(look.torso);
            }
            default: return 0x1a1a1c; // gun
        }
    };
    // Pivoted part world: pitch about the lateral (Y) axis at the
    // pivot, then the body transform.
    auto partWorld = [&](const BotGpuPart& part) {
        float angle = 0.0f;
        if (part.kind == BotPartKind::ArmL) angle = pose.armLDeg;
        else if (part.kind == BotPartKind::ArmR) angle = pose.armRDeg;
        else if (part.kind == BotPartKind::Legs) angle = pose.legsDeg;
        else return body;
        float a = DegToRad(angle);
        Mat4 rot = BasisMatrix({std::cos(a), 0, -std::sin(a)}, {0, 1, 0},
                               {std::sin(a), 0, std::cos(a)}, {});
        return rot * Mat4::Translation(part.pivot) * body;
    };
    // CoD4 body/head instead of procedural parts: shared skinned
    // mesh/materials, per-draw pose + transform. Run xanim when
    // moving (walkPhase is stride radians), idle xanim otherwise
    // (procedural sway clip when no xanim decoded); whole-body
    // emote/fall/prone transform still comes from `body`. The
    // procedural gun part is kept - the xmodel carries no weapon.
    if (codBots_) {
        const Vec3 feetPos{world.m[3][0], world.m[3][1],
                           world.m[3][2]};
        const bool moving = walkPhase != 0.0f && !emote.active();
        if (moving && codHasRun_ && codRun_.duration > 0.0f) {
            SampleClip(codRun_, codChar_.skeleton,
                       walkPhase / 6.2831853f * codRun_.duration,
                       codChar_.pose);
        } else {
            // Desync idle per character by position hash.
            float phase = std::fmod(
                std::fabs(feetPos.x * 0.37f + feetPos.y * 0.73f),
                1.0f);
            SampleClip(codIdle_, codChar_.skeleton,
                       codTime_ + phase * codIdle_.duration,
                       codChar_.pose);
        }
        // Centre XY on the feet origin, feet on the ground,
        // whatever the xmodel origin/bounds are.
        Vec3 centre = codChar_.bounds.Center();
        Mat4 root = Mat4::Translation(
                        {-centre.x, -centre.y,
                         -codChar_.bounds.mins.z}) *
                    body;
        codChar_.pose.Evaluate(codChar_.skeleton, root);
        codChar_.transform.position = feetPos; // culling centre
        codChar_.yawDeg = 0.0f;
        codChar_.visible = true;
        codChar_.alwaysDraw = false;
        std::vector<BodySurface> savedSurfaces;
        uint32_t savedMaterial = codChar_.bodyMaterialId;
        if (hitFlash) {
            savedSurfaces.swap(codChar_.bodySurfaces);
            codChar_.bodyMaterialId = botFlashMaterialId_;
        }
        renderer.drawCharacter(codChar_);
        if (hitFlash) {
            codChar_.bodySurfaces.swap(savedSurfaces);
            codChar_.bodyMaterialId = savedMaterial;
        }
        if (showGun && !pose.hideGun) {
            const Bounds gunBounds{
                {feetPos.x - 0.65f, feetPos.y - 0.65f,
                 feetPos.z - 0.1f},
                {feetPos.x + 0.65f, feetPos.y + 0.65f,
                 feetPos.z + 2.0f}};
            for (const BotGpuPart& part : botBaseParts_) {
                if (part.kind != BotPartKind::Gun) continue;
                if (hitFlash) {
                    renderer.queueMesh(part.meshId,
                                       botFlashMaterialId_,
                                       partWorld(part),
                                       perf::LodCategory::Character,
                                       gunBounds);
                } else {
                    setColor(part.materialId, colorFor(part.material));
                    renderer.queueMesh(part.meshId, part.materialId,
                                       partWorld(part),
                                       perf::LodCategory::Character,
                                       gunBounds);
                }
            }
            renderer.flushQueuedMeshes();
        }
        return;
    }
    const std::vector<BotGpuPart>* sets[] = {
        &botBaseParts_,
        &botOutfitParts_[std::clamp(look.outfitStyle, 0, 3)],
        &botHelmetParts_[std::clamp(look.helmetStyle, 0, 4)],
        &botBackpackParts_[std::clamp(look.backpackStyle, 0, 3)],
    };
    // Perf queue: parts cull/LOD/batch as one Character (shared
    // body bounds from the feet transform). Flushed here, before
    // the next mannequin rewrites the shared material colours -
    // parts sharing a materialId share its colour, so deferring
    // to the flush changes nothing visually.
    const Vec3 feet{world.m[3][0], world.m[3][1], world.m[3][2]};
    const Bounds botBounds{{feet.x - 0.65f, feet.y - 0.65f,
                            feet.z - 0.1f},
                           {feet.x + 0.65f, feet.y + 0.65f,
                            feet.z + 2.0f}};
    for (int setIndex = 0; setIndex < 4; ++setIndex) {
        if (setIndex == 2 && !look.hasHelmet) continue;
        if (setIndex == 3 && !look.hasBackpack) continue;
        for (const BotGpuPart& part : *sets[setIndex]) {
            if (part.kind == BotPartKind::Gun &&
                (!showGun || pose.hideGun))
                continue;
            if (hitFlash) {
                renderer.queueMesh(part.meshId, botFlashMaterialId_,
                                   partWorld(part),
                                   perf::LodCategory::Character,
                                   botBounds);
            } else {
                setColor(part.materialId, colorFor(part.material),
                         part.material == BotMaterial::Accent ? 0.35f
                                                              : 0.0f);
                renderer.queueMesh(part.meshId, part.materialId,
                                   partWorld(part),
                                   perf::LodCategory::Character,
                                   botBounds);
            }
        }
    }
    renderer.flushQueuedMeshes();
}

void MapGpuScene::Draw(render::SceneRenderer& renderer,
                       const MapSession& session, float aspect,
                       float timeSeconds, uint32_t viewportW,
                       uint32_t viewportH) {
    codTime_ = timeSeconds; // idle anim clock for CoD4 bots
    using namespace render;
    // ne::Mat4/ne::Bounds (Z-up scene) vs render::Mat4/render::Bounds
    // (Y-up GPU): unqualified names in this function are the scene
    // ones; without these using-declarations they are ambiguous
    // and the Windows build fails.
    using ne::Bounds;
    using ne::Mat4;
    const LoadedMap& map = session.map;
    // Colorblind semantic palette (accessibility.h): when a mode
    // is on, enemy/teammate/zone/danger/loot markers take palette
    // hues that stay distinct under the deficiency; off = authored
    // colours exactly as before.
    const accessibility::HudPalette palette = session.Palette();
    const bool cbOn = session.a11y.settings.colorblind !=
                      accessibility::ColorblindMode::Off;
    auto pal = [&](engine::ui::Color paletteColor, Color authored) {
        return cbOn ? Color{paletteColor.r, paletteColor.g,
                            paletteColor.b, authored.a}
                    : authored;
    };

    // Save lobby (centimetre) lighting/sky; restore after the frame.
    LightingConstants savedLighting = renderer.lighting().constants;
    SkyConstants savedSky = renderer.sky();
    bool savedSkyEnabled = renderer.skyEnabled();

    // Day/night + weather state drives sun/moon, sky, ambient and
    // fog (game/environment.h). Direction is Z-up in the state,
    // converted to render Y-up here.
    const game::EnvironmentState& env = session.Environment();
    float sunDir[3];
    convertPoint(env.lightDirection, sunDir);
    renderer.lighting().setSun(sunDir[0], sunDir[1], sunDir[2],
                               env.lightColor.r, env.lightColor.g,
                               env.lightColor.b, env.lightIntensity);
    renderer.lighting().constants.ambient[0] = env.ambient.r;
    renderer.lighting().constants.ambient[1] = env.ambient.g;
    renderer.lighting().constants.ambient[2] = env.ambient.b;
    renderer.lighting().constants.fogColor[0] = env.fogColor.r;
    renderer.lighting().constants.fogColor[1] = env.fogColor.g;
    renderer.lighting().constants.fogColor[2] = env.fogColor.b;
    float diag = map.data ? (map.data->bounds.maxs - map.data->bounds.mins)
                                .Length()
                          : 100.0f;
    float fogStart = std::max(30.0f, diag * 0.4f);
    float fogEnd = std::max(150.0f, diag * 1.5f);
    if (session.Dropping() && env.fogDensity01 < 0.4f) {
        // See the island from the plane (unless weather closes in).
        fogStart = std::max(fogStart, 260.0f);
        fogEnd = std::max(fogEnd, 1600.0f);
    }
    // Weather fog density collapses visibility: rain ~45% of the
    // clear range, fog weather down to a few dozen metres.
    const float density = env.fogDensity01;
    fogStart *= Lerp(1.0f, 0.015f, density * density);
    fogEnd *= Lerp(1.0f, 0.055f, density);
    fogStart = std::max(2.0f, fogStart);
    fogEnd = std::max(fogStart + 12.0f, fogEnd);
    renderer.lighting().constants.fogParams[0] = fogStart;
    renderer.lighting().constants.fogParams[1] = fogEnd;
    renderer.skyEnabled() = true;
    renderer.sky().zenithColor[0] = env.zenith.r;
    renderer.sky().zenithColor[1] = env.zenith.g;
    renderer.sky().zenithColor[2] = env.zenith.b;
    renderer.sky().horizonColor[0] = env.horizon.r;
    renderer.sky().horizonColor[1] = env.horizon.g;
    renderer.sky().horizonColor[2] = env.horizon.b;
    renderer.sky().groundColor[0] = env.ground.r;
    renderer.sky().groundColor[1] = env.ground.g;
    renderer.sky().groundColor[2] = env.ground.b;
    renderer.sky().sunColor[0] = env.lightColor.r;
    renderer.sky().sunColor[1] = env.lightColor.g;
    renderer.sky().sunColor[2] = env.lightColor.b;
    renderer.sky().sunColor[3] = env.discIntensity;
    // Editor building windows glow after dark.
    if (render::Material* window = renderer.material(
            editorMaterialIds_[9])) {
        const float glow = env.nightFactor * 1.5f;
        window->constants.emissive[0] = glow;
        window->constants.emissive[1] = glow * 0.68f;
        window->constants.emissive[2] = glow * 0.30f;
    }

    // Map omni lights, nearest first (32 light budget).
    renderer.lighting().clearDynamic();
    // Night lights that made the budget, drawn as glow billboards
    // in the 3D pass below (position + glow size).
    std::vector<std::pair<Vec3, float>> nightGlows;
    if (map.data) {
        Vec3 eye = session.CameraEye();
        std::vector<const assets::MapData::Light*> lights;
        for (const auto& light : map.data->lights) lights.push_back(&light);
        std::sort(lights.begin(), lights.end(),
                  [&](const assets::MapData::Light* a,
                      const assets::MapData::Light* b) {
                      return (a->origin - eye).Length() <
                             (b->origin - eye).Length();
                  });
        for (const assets::MapData::Light* light : lights) {
            float pos[3];
            convertPoint(light->origin, pos);
            if (!renderer.lighting().addOmni(
                    pos, std::max(light->radius, 4.0f), light->color.r,
                    light->color.g, light->color.b, 1.2f))
                break;
        }
    }
    // Night lights: towns/buildings light up as the sun sets
    // (nightFactor). Procedural buildings get a warm interior
    // light at their marker centre, towns a ring of street
    // lights, editor buildings a porch light over the door.
    // Nearest first, reserving omni budget for muzzle flashes.
    if (env.nightFactor > 0.03f) {
        struct NightLight {
            Vec3 pos;
            float radius, r, g, b, intensity, glow;
        };
        std::vector<NightLight> candidates;
        for (const game::MinimapMarker& marker :
             session.MinimapMarkers()) {
            if (marker.kind == game::MinimapMarkerKind::Building) {
                candidates.push_back(
                    {marker.position + Vec3{0, 0, 2.2f}, 15.0f,
                     1.0f, 0.72f, 0.42f, 1.5f, 1.1f});
            } else { // town street lights around the plaza ring
                for (int i = 0; i < 4; ++i) {
                    const float ang =
                        float(i) * kPi * 0.5f + 0.4f;
                    const float ring = marker.radius * 0.45f;
                    candidates.push_back(
                        {marker.position +
                             Vec3{std::cos(ang) * ring,
                                  std::sin(ang) * ring, 4.2f},
                         20.0f, 1.0f, 0.80f, 0.52f, 1.7f, 1.6f});
                }
            }
        }
        for (const game::EditorObject& object :
             session.Editor().layout.objects) {
            if (object.kind != game::EditorObjectKind::Building)
                continue;
            const game::EditorObjectDims dims =
                game::EditorDims(object.kind, object.variant);
            const float yaw = DegToRad(object.yawDeg);
            Vec3 front{-std::sin(yaw), std::cos(yaw), 0}; // -Y local
            Vec3 porch = object.position -
                         front * (dims.halfY * object.scale + 0.6f) +
                         Vec3{0, 0, 2.5f * object.scale};
            candidates.push_back({porch, 13.0f, 1.0f, 0.74f, 0.44f,
                                  1.6f, 1.2f});
        }
        const Vec3 eye = session.CameraEye();
        std::sort(candidates.begin(), candidates.end(),
                  [&](const NightLight& a, const NightLight& b) {
                      return (a.pos - eye).Length() <
                             (b.pos - eye).Length();
                  });
        for (const NightLight& light : candidates) {
            if (renderer.lighting().constants.omniCount >= 27)
                break; // reserve muzzle/bot flash lights
            float pos[3];
            convertPoint(light.pos, pos);
            if (renderer.lighting().addOmni(
                    pos, light.radius, light.r, light.g, light.b,
                    light.intensity * env.nightFactor))
                nightGlows.push_back(
                    {light.pos, light.glow * env.nightFactor});
        }
    }
    // Muzzle flash light at the barrel tip.
    const float flash01 =
        session.WeaponVisible() ? session.MuzzleFlash01() : 0.0f;
    if (flash01 > 0.0f) {
        float pos[3];
        convertPoint(session.MuzzleWorld(), pos);
        renderer.lighting().addOmni(pos, 7.0f, 1.0f, 0.55f, 0.20f,
                                    3.0f * flash01);
    }

    // Camera: first-person on foot, chase cam driving, orbit cam
    // for the drop (session.Camera*). Z-up -> Y-up render camera;
    // player yaw 0 faces +X, render camera yaw 0 faces +Z, so +90.
    Camera camera;
    float eye[3];
    convertPoint(session.CameraEye(), eye);
    camera.pos[0] = eye[0]; camera.pos[1] = eye[1]; camera.pos[2] = eye[2];
    camera.yaw = DegToRad(session.CameraYawDeg() + 90.0f);
    camera.pitch = DegToRad(session.CameraPitchDeg());
    camera.fovY = DegToRad(session.CurrentFovYDeg()); // ADS/speed zoom
    camera.aspect = aspect > 0.0f ? aspect : 16.0f / 9.0f;
    camera.nearZ = session.Driving() || session.Dropping() ? 0.30f
                                                            : 0.05f;
    camera.farZ = std::max(600.0f, diag * 2.5f);

    // Bot muzzle-flash lights.
    for (const Bot& bot : session.Bots()) {
        if (!bot.alive || bot.muzzleFlash <= 0.0f) continue;
        float yaw = DegToRad(bot.yawDeg);
        Vec3 muzzle = bot.position +
                      Vec3{std::cos(yaw) * 0.85f, std::sin(yaw) * 0.85f,
                           1.25f};
        float pos[3];
        convertPoint(muzzle, pos);
        renderer.lighting().addOmni(pos, 6.0f, 1.0f, 0.55f, 0.20f, 2.5f);
    }

    renderer.setWorldUnitsPerMeter(1.0f); // map scene is metres
    renderer.renderShadowMap(scene_, nullptr, 0,
                             session.player.s.position, 45.0f);
    renderer.beginFrame(camera, timeSeconds);
    renderer.drawScene(scene_);

    // Editor-placed props/buildings (vehicles/loot placed in the
    // editor are real match entities, drawn with the rest below).
    // Boxes match the collision brushes from ApplyEditorObject.
    {
        auto drawEditorBox = [&](const game::EditorObject& object,
                                 Vec3 localCentre, Vec3 half,
                                 uint32_t materialId,
                                 float extraYawDeg = 0.0f) {
            const float yaw =
                DegToRad(object.yawDeg + extraYawDeg);
            const Vec3 fwd{std::cos(yaw), std::sin(yaw), 0};
            const Vec3 left{-fwd.y, fwd.x, 0};
            // Local centre is in the object's un-rotated frame;
            // extra yaw only spins the box around its own centre.
            const float baseYaw = DegToRad(object.yawDeg);
            const Vec3 baseFwd{std::cos(baseYaw),
                               std::sin(baseYaw), 0};
            const Vec3 baseLeft{-baseFwd.y, baseFwd.x, 0};
            Vec3 origin = object.position +
                          baseFwd * localCentre.x +
                          baseLeft * localCentre.y +
                          Vec3{0, 0, localCentre.z};
            // Perf queue (flushed after the editor loop): props
            // distance-cull/LOD, buildings never vanish.
            const float rxy =
                std::sqrt(half.x * half.x + half.y * half.y);
            renderer.queueMesh(
                tracerMeshId_, materialId,
                BasisMatrix(fwd * (half.x * 2.0f),
                            left * (half.y * 2.0f),
                            Vec3{0, 0, half.z * 2.0f}, origin),
                object.kind == game::EditorObjectKind::Building
                    ? perf::LodCategory::Building
                    : perf::LodCategory::Prop,
                ne::Bounds{{origin.x - rxy, origin.y - rxy,
                        origin.z - half.z},
                       {origin.x + rxy, origin.y + rxy,
                        origin.z + half.z}});
        };
        for (const game::EditorObject& object :
             session.Editor().layout.objects) {
            const game::EditorObjectDims dims =
                game::EditorDims(object.kind, object.variant);
            const float sc = object.scale;
            if (object.kind == game::EditorObjectKind::Prop) {
                const float hx = dims.halfX * sc;
                const float hy = dims.halfY * sc;
                const float h = dims.height * sc;
                switch (object.variant) {
                    case 1: { // barrel: cylinder sides + lid quad
                        const float yaw = DegToRad(object.yawDeg);
                        const Vec3 fwd{std::cos(yaw), std::sin(yaw), 0};
                        const Vec3 left{-fwd.y, fwd.x, 0};
                        renderer.drawMesh(
                            zoneMeshId_, editorMaterialIds_[1],
                            BasisMatrix(fwd * hx, left * hy,
                                        Vec3{0, 0, h},
                                        object.position));
                        renderer.drawMesh(
                            impactMeshId_, editorMaterialIds_[1],
                            BasisMatrix(fwd * hx * 2.0f,
                                        left * hy * 2.0f,
                                        Vec3{0, 0, 1},
                                        object.position +
                                            Vec3{0, 0, h}));
                        break;
                    }
                    case 2: // sandbags: stacked offset rows
                        for (int row = 0; row < 3; ++row)
                            drawEditorBox(
                                object,
                                {(row % 2 ? 0.12f : -0.12f) * sc, 0,
                                 h * (0.18f + 0.32f * float(row))},
                                {hx, hy, h * 0.17f},
                                editorMaterialIds_[2]);
                        break;
                    case 3: // tree: trunk + two canopy blocks
                        drawEditorBox(object, {0, 0, h * 0.5f},
                                      {hx, hy, h * 0.5f},
                                      editorMaterialIds_[3]);
                        drawEditorBox(object, {0, 0, h * 0.82f},
                                      {1.15f * sc, 1.15f * sc,
                                       0.85f * sc},
                                      editorMaterialIds_[4], 18.0f);
                        drawEditorBox(object, {0.35f * sc, 0.2f * sc,
                                               h * 1.08f},
                                      {0.8f * sc, 0.8f * sc,
                                       0.65f * sc},
                                      editorMaterialIds_[4], -24.0f);
                        break;
                    case 4: // rock: two tilted blocks
                        drawEditorBox(object, {0, 0, h * 0.42f},
                                      {hx, hy, h * 0.45f},
                                      editorMaterialIds_[5], 27.0f);
                        drawEditorBox(object,
                                      {0.25f * sc, -0.15f * sc,
                                       h * 0.82f},
                                      {hx * 0.6f, hy * 0.6f,
                                       h * 0.3f},
                                      editorMaterialIds_[5], -15.0f);
                        break;
                    case 5: // wall + cap
                        drawEditorBox(object, {0, 0, h * 0.5f},
                                      {hx, hy, h * 0.5f},
                                      editorMaterialIds_[6]);
                        drawEditorBox(object, {0, 0, h + 0.06f * sc},
                                      {hx + 0.08f * sc,
                                       hy + 0.08f * sc, 0.06f * sc},
                                      editorMaterialIds_[6]);
                        break;
                    case 6: // pine: trunk + stacked canopy tiers
                        drawEditorBox(object, {0, 0, h * 0.22f},
                                      {hx, hy, h * 0.22f},
                                      editorMaterialIds_[3]);
                        drawEditorBox(object, {0, 0, h * 0.48f},
                                      {1.45f * sc, 1.45f * sc,
                                       h * 0.20f},
                                      editorMaterialIds_[4], 12.0f);
                        drawEditorBox(object, {0, 0, h * 0.72f},
                                      {1.05f * sc, 1.05f * sc,
                                       h * 0.18f},
                                      editorMaterialIds_[4], -18.0f);
                        drawEditorBox(object, {0, 0, h * 0.92f},
                                      {0.60f * sc, 0.60f * sc,
                                       h * 0.16f},
                                      editorMaterialIds_[4], 24.0f);
                        break;
                    case 7: // cactus: column + two arms
                        drawEditorBox(object, {0, 0, h * 0.5f},
                                      {hx, hy, h * 0.5f},
                                      editorMaterialIds_[10]);
                        drawEditorBox(object,
                                      {0.62f * sc, 0, h * 0.62f},
                                      {0.17f * sc, 0.17f * sc,
                                       h * 0.24f},
                                      editorMaterialIds_[10]);
                        drawEditorBox(object,
                                      {0.34f * sc, 0, h * 0.48f},
                                      {0.34f * sc, 0.15f * sc,
                                       0.15f * sc},
                                      editorMaterialIds_[10]);
                        drawEditorBox(object,
                                      {-0.55f * sc, 0.08f * sc,
                                       h * 0.50f},
                                      {0.15f * sc, 0.15f * sc,
                                       h * 0.18f},
                                      editorMaterialIds_[10]);
                        drawEditorBox(object,
                                      {-0.30f * sc, 0.04f * sc,
                                       h * 0.38f},
                                      {0.30f * sc, 0.13f * sc,
                                       0.13f * sc},
                                      editorMaterialIds_[10]);
                        break;
                    case 8: // deadtree: bare trunk + branch stubs
                        drawEditorBox(object, {0.12f * sc, 0, h * 0.5f},
                                      {hx, hy, h * 0.5f},
                                      editorMaterialIds_[3], 6.0f);
                        drawEditorBox(object,
                                      {0.75f * sc, 0.25f * sc,
                                       h * 0.74f},
                                      {0.75f * sc, 0.09f * sc,
                                       0.09f * sc},
                                      editorMaterialIds_[3], 28.0f);
                        drawEditorBox(object,
                                      {-0.55f * sc, -0.3f * sc,
                                       h * 0.86f},
                                      {0.60f * sc, 0.08f * sc,
                                       0.08f * sc},
                                      editorMaterialIds_[3], -34.0f);
                        drawEditorBox(object,
                                      {0.45f * sc, -0.45f * sc,
                                       h * 0.96f},
                                      {0.45f * sc, 0.07f * sc,
                                       0.07f * sc},
                                      editorMaterialIds_[3], 48.0f);
                        break;
                    default: // crate stack
                        drawEditorBox(object, {0, 0, h * 0.28f},
                                      {hx, hy, h * 0.28f},
                                      editorMaterialIds_[0]);
                        drawEditorBox(object, {0.08f * sc, -0.05f * sc,
                                               h * 0.78f},
                                      {hx * 0.82f, hy * 0.82f,
                                       h * 0.24f},
                                      editorMaterialIds_[0], 14.0f);
                        break;
                }
            } else if (object.kind ==
                       game::EditorObjectKind::Building) {
                const float hx = dims.halfX * sc;
                const float hy = dims.halfY * sc;
                const float h = dims.height * sc;
                const float t = 0.14f * sc;
                const float doorHalf = 0.55f * sc;
                const float doorH = std::min(2.15f * sc, h * 0.8f);
                const float segHalf = (hx - doorHalf) * 0.5f;
                const uint32_t wall = editorMaterialIds_[7];
                drawEditorBox(object, {0, hy - t, h * 0.5f},
                              {hx, t, h * 0.5f}, wall);
                drawEditorBox(object, {-hx + t, 0, h * 0.5f},
                              {t, hy, h * 0.5f}, wall);
                drawEditorBox(object, {hx - t, 0, h * 0.5f},
                              {t, hy, h * 0.5f}, wall);
                drawEditorBox(object,
                              {-(doorHalf + segHalf), -hy + t,
                               h * 0.5f},
                              {segHalf, t, h * 0.5f}, wall);
                drawEditorBox(object,
                              {doorHalf + segHalf, -hy + t,
                               h * 0.5f},
                              {segHalf, t, h * 0.5f}, wall);
                drawEditorBox(object,
                              {0, -hy + t, (doorH + h) * 0.5f},
                              {doorHalf, t, (h - doorH) * 0.5f},
                              wall);
                drawEditorBox(object, {0, 0, 0.05f * sc},
                              {hx, hy, 0.05f * sc},
                              editorMaterialIds_[6]);
                drawEditorBox(object, {0, 0, h + 0.09f * sc},
                              {hx + 0.15f * sc, hy + 0.15f * sc,
                               0.09f * sc},
                              editorMaterialIds_[8]);
                // Door slab (ajar look) + windows that glow at
                // night (emissive set from nightFactor above).
                drawEditorBox(object,
                              {doorHalf * 0.55f, -hy + t * 0.4f,
                               doorH * 0.5f},
                              {doorHalf * 0.45f, 0.03f * sc,
                               doorH * 0.5f},
                              editorMaterialIds_[3], -32.0f);
                const float yaw = DegToRad(object.yawDeg);
                const Vec3 fwd{std::cos(yaw), std::sin(yaw), 0};
                const Vec3 left{-fwd.y, fwd.x, 0};
                auto window = [&](Vec3 local, Vec3 xAxis,
                                  Vec3 normal) {
                    Vec3 origin = object.position +
                                  fwd * local.x + left * local.y +
                                  Vec3{0, 0, local.z};
                    renderer.drawMesh(
                        impactMeshId_, editorMaterialIds_[9],
                        BasisMatrix(xAxis, Vec3{0, 0, 1.05f * sc},
                                    normal, origin));
                };
                const float wz = std::min(1.75f * sc, h * 0.62f);
                window({-hx * 0.58f, -hy - 0.01f, wz},
                       fwd * (1.05f * sc), left * -1.0f);
                window({hx * 0.58f, -hy - 0.01f, wz},
                       fwd * (1.05f * sc), left * -1.0f);
                window({-hx * 0.45f, hy + 0.01f, wz},
                       fwd * (1.05f * sc), left);
                window({hx * 0.45f, hy + 0.01f, wz},
                       fwd * (1.05f * sc), left);
            }
        }
        renderer.flushQueuedMeshes(); // editor props/buildings
        // Placement ghost: footprint + height beam at the aim
        // point, snapped exactly where Place() will put it.
        if (session.EditorActive()) {
            const game::Editor& editor = session.Editor();
            const game::EditorObjectDims dims = game::EditorDims(
                editor.selectedKind, editor.selectedVariant);
            const float sc = editor.ghostScale;
            Vec3 aim = session.EditorAimPoint();
            aim = editor.SnapPoint(aim);
            const float yaw = DegToRad(editor.ghostYawDeg);
            const Vec3 fwd{std::cos(yaw), std::sin(yaw), 0};
            const Vec3 left{-fwd.y, fwd.x, 0};
            const float h = dims.height * sc;
            renderer.drawMesh(
                tracerMeshId_, ghostMaterialId_,
                BasisMatrix(fwd * dims.halfX * sc * 2.0f,
                            left * dims.halfY * sc * 2.0f,
                            Vec3{0, 0, h},
                            aim + Vec3{0, 0, h * 0.5f}));
            renderer.drawMesh(
                tracerMeshId_, ghostMaterialId_,
                BasisMatrix(fwd * 0.05f, left * 0.05f,
                            Vec3{0, 0, 3.2f},
                            aim + Vec3{0, 0, h + 1.6f}));
        }
    }

    // Night-light glow billboards (towns/buildings after dark).
    if (!nightGlows.empty()) {
        const float camYaw = DegToRad(session.CameraYawDeg());
        const Vec3 camRight{std::sin(camYaw), -std::cos(camYaw), 0};
        const Vec3 camFwd{std::cos(camYaw), std::sin(camYaw), 0};
        for (const auto& glow : nightGlows) {
            const float size = glow.second;
            renderer.drawMesh(
                impactMeshId_, glowMaterialId_,
                BasisMatrix(camRight * size, Vec3{0, 0, size},
                            camFwd * -1.0f, glow.first));
        }
    }

    // Rain streaks around the camera, slanted by the wind.
    if (session.Rain().ActiveCount() > 0) {
        const std::vector<game::RainDrop>& drops =
            session.Rain().Drops();
        const int count = session.Rain().ActiveCount();
        for (int i = 0; i < count; ++i) {
            const game::RainDrop& drop = drops[(size_t)i];
            Vec3 dir = drop.velocity.Normalized();
            if (dir.Length() < 0.5f) continue;
            Vec3 ref = std::fabs(dir.z) > 0.9f ? Vec3{1, 0, 0}
                                               : Vec3{0, 0, 1};
            Vec3 side = ref.Cross(dir).Normalized();
            Vec3 up2 = dir.Cross(side).Normalized();
            renderer.drawMesh(
                tracerMeshId_, rainMaterialId_,
                BasisMatrix(dir * drop.length, side * 0.012f,
                            up2 * 0.012f, drop.position));
        }
    }


    // Loot: crates bob + spin; ground guns lie on their side with
    // their attachments on; attachments sit on a small pad crate.
    for (const LootPickup& loot : session.Loot()) {
        if (loot.taken) continue;
        const float bob = 0.05f * std::sin(loot.bobPhase);
        if (loot.kind == LootKind::Weapon && loot.weaponId >= 0 &&
            loot.weaponId < MapWeaponCatalogCount()) {
            const float yaw = DegToRad(loot.yawDeg);
            Vec3 fwd{std::cos(yaw), std::sin(yaw), 0};
            Vec3 left{-fwd.y, fwd.x, 0};
            // Local +Y (gun left) -> world up: gun lies on its side.
            Mat4 world = BasisMatrix(
                fwd, {0, 0, 1}, left * -1.0f,
                loot.position + Vec3{0, 0, 0.10f + bob * 0.4f});
            for (const GpuPart& part : viewModelParts_[loot.weaponId])
                renderer.drawMesh(part.meshId, part.materialId, world);
            for (int a : loot.attachments)
                if (a >= 0)
                    for (const GpuPart& part :
                         attachmentParts_[loot.weaponId][a])
                        renderer.drawMesh(part.meshId, part.materialId,
                                          world);
            // Orange pad under the gun so it reads as loot.
            renderer.drawMesh(
                crateMeshId_, crateMaterialIds_[(size_t)loot.kind],
                BasisMatrix(fwd * 1.6f, left * 0.7f, {0, 0, 0.25f},
                            loot.position + Vec3{0, 0, 0.01f}));
            continue;
        }
        float yaw = loot.bobPhase * 0.6f;
        Vec3 xAxis{std::cos(yaw), std::sin(yaw), 0};
        Vec3 yAxis{-std::sin(yaw), std::cos(yaw), 0};
        Vec3 origin = loot.position + Vec3{0, 0, 0.06f + bob};
        const float scale = loot.kind == LootKind::Attachment ? 0.55f
                                                              : 1.0f;
        renderer.drawMesh(crateMeshId_,
                          crateMaterialIds_[(size_t)loot.kind],
                          BasisMatrix(xAxis * scale, yAxis * scale,
                                      {0, 0, scale}, origin));
        // Consumable / gear item model floating over its pad:
        // throwable body in its kind colour, heal box, vest/helmet
        // block sized by level (Lv3 reads bigger across a room).
        if (loot.kind == LootKind::Throwable ||
            loot.kind == LootKind::HealItem ||
            loot.kind == LootKind::Gear) {
            uint32_t itemMat = crateMaterialIds_[(size_t)loot.kind];
            Vec3 itemScale{0.30f, 0.30f, 0.30f};
            if (loot.kind == LootKind::Throwable &&
                loot.throwableKind >= 0 && loot.throwableKind < 4) {
                itemMat = throwableMaterialIds_[loot.throwableKind];
                itemScale = {0.16f, 0.16f, 0.24f};
            } else if (loot.kind == LootKind::HealItem) {
                itemScale = {0.34f, 0.26f, 0.20f};
            } else if (loot.kind == LootKind::Gear) {
                float lv = 0.85f + 0.22f * float(loot.gearLevel);
                itemScale = loot.gearSlot == 1
                                ? Vec3{0.34f * lv, 0.34f * lv,
                                       0.30f * lv}   // helmet
                                : Vec3{0.52f * lv, 0.36f * lv,
                                       0.62f * lv};  // vest
            }
            renderer.drawMesh(
                tracerMeshId_, itemMat,
                BasisMatrix(xAxis * itemScale.x, yAxis * itemScale.y,
                            {0, 0, itemScale.z},
                            loot.position +
                                Vec3{0, 0, 0.48f + bob}));
        }
        if (loot.kind == LootKind::Attachment &&
            loot.attachmentId >= 0) {
            // The attachment itself, floating over its pad (AR
            // geometry reads fine as the generic item model).
            Mat4 world = BasisMatrix(
                xAxis, {0, 0, 1}, yAxis * -1.0f,
                loot.position + Vec3{0, 0, 0.42f + bob});
            for (const GpuPart& part :
                 attachmentParts_[0][loot.attachmentId])
                renderer.drawMesh(part.meshId, part.materialId, world);
        }
    }

    // Throwables in flight (tumbling bodies), smoke volumes and
    // molotov fire (billboard puffs), and the throw arc preview.
    {
        const float camYaw = DegToRad(session.CameraYawDeg());
        const Vec3 camRight{std::sin(camYaw), -std::cos(camYaw), 0};
        for (const game::ThrownItem& item :
             session.Throwables().thrown) {
            float spin = DegToRad(item.spinDeg);
            Vec3 xAxis{std::cos(spin), 0, std::sin(spin)};
            Vec3 zAxis{-std::sin(spin), 0, std::cos(spin)};
            float r = game::ThrowableDefFor(item.kind).radius * 2.2f;
            renderer.drawMesh(
                tracerMeshId_,
                throwableMaterialIds_[size_t(item.kind)],
                BasisMatrix(xAxis * r, {0, r, 0}, zAxis * (r * 1.5f),
                            item.position));
            // Lit fuse spark on a live frag/flash.
            if (item.kind == game::ThrowableKind::Frag ||
                item.kind == game::ThrowableKind::Flash)
                renderer.drawMesh(
                    impactMeshId_, flashCoreMaterialId_,
                    BasisMatrix(camRight * 0.05f, {0, 0, 0.05f},
                                {0, 0, 1},
                                item.position + Vec3{0, 0, r}));
        }
        if (render::Material* smokeMat =
                renderer.material(smokeMaterialId_)) {
            for (const game::SmokeVolume& smoke :
                 session.Throwables().smokes) {
                for (const game::EffectPuff& puff :
                     game::SmokePuffsFor(smoke, timeSeconds,
                                         session.Environment().wind)) {
                    smokeMat->constants.baseColor[3] = puff.alpha01;
                    renderer.drawMesh(
                        impactMeshId_, smokeMaterialId_,
                        BasisMatrix(camRight * puff.radius,
                                    {0, 0, puff.radius},
                                    {0, 0, 1}, puff.position));
                }
            }
        }
        if (render::Material* fireMat =
                renderer.material(fireMaterialId_)) {
            for (const game::FireZone& fire :
                 session.Throwables().fires) {
                // Scorched ground disc under the flames.
                fireMat->constants.baseColor[0] = 0.25f;
                fireMat->constants.baseColor[1] = 0.08f;
                fireMat->constants.baseColor[2] = 0.02f;
                fireMat->constants.baseColor[3] =
                    0.55f * fire.Intensity01();
                renderer.drawMesh(
                    impactMeshId_, fireMaterialId_,
                    BasisMatrix({fire.radius, 0, 0},
                                {0, fire.radius, 0}, {0, 0, 1},
                                fire.center + Vec3{0, 0, 0.04f}));
                for (const game::EffectPuff& puff :
                     game::FirePuffsFor(fire, timeSeconds)) {
                    fireMat->constants.baseColor[0] = 1.0f;
                    fireMat->constants.baseColor[1] =
                        0.25f + 0.55f * puff.heat01;
                    fireMat->constants.baseColor[2] =
                        0.05f + 0.35f * puff.heat01 * puff.heat01;
                    fireMat->constants.baseColor[3] = puff.alpha01;
                    renderer.drawMesh(
                        impactMeshId_, fireMaterialId_,
                        BasisMatrix(camRight * puff.radius,
                                    {0, 0, puff.radius * 1.5f},
                                    {0, 0, 1}, puff.position));
                }
            }
        }
        // Arc preview dots while in throwable mode.
        if (session.ThrowableMode()) {
            if (render::Material* arcMat =
                    renderer.material(flashCoreMaterialId_)) {
                arcMat->constants.baseColor[3] = 0.85f;
                int dot = 0;
                for (const Vec3& point : session.ThrowArcPoints()) {
                    if ((dot++ % 2) != 0) continue;
                    float r = 0.035f;
                    renderer.drawMesh(
                        impactMeshId_, flashCoreMaterialId_,
                        BasisMatrix(camRight * r, {0, 0, r},
                                    {0, 0, 1}, point));
                }
            }
        }
    }

    // Aim-trainer targets: stand + board + bullseye, coloured by
    // kind (moving = orange board edge via bullseye material on
    // the frame, pop-up = board sinks with visible01). Health
    // shows as a shrinking orange bar over the board.
    for (const game::TrainingTarget& target :
         session.Training().Targets()) {
        const float yaw = DegToRad(target.yawDeg);
        const Vec3 fwd{std::cos(yaw), std::sin(yaw), 0};
        const Vec3 left{-fwd.y, fwd.x, 0};
        const Vec3 base = target.anchor;
        // Stand post + feet (static even while the board moves).
        renderer.drawMesh(
            tracerMeshId_, targetMaterialIds_[2],
            BasisMatrix(fwd * 0.10f, left * 0.10f, {0, 0, 1.05f},
                        base + Vec3{0, 0, 0.52f}));
        renderer.drawMesh(
            tracerMeshId_, targetMaterialIds_[2],
            BasisMatrix(fwd * 0.70f, left * 0.70f, {0, 0, 0.08f},
                        base + Vec3{0, 0, 0.04f}));
        if (!target.alive && target.visible01 <= 0.02f) continue;
        const float raise = std::max(target.visible01, 0.05f);
        const uint32_t boardMat =
            target.hitFlash > 0.0f ? targetMaterialIds_[3]
                                   : targetMaterialIds_[0];
        // Board (unit box scaled): width by radius, height by raise.
        renderer.drawMesh(
            tracerMeshId_, boardMat,
            BasisMatrix(fwd * 0.07f,
                        left * (target.radius * 2.0f),
                        Vec3{0, 0, 0.85f * raise},
                        target.position));
        // Frame stripe: kind colour (static white board only,
        // moving orange, pop-up teal via loot attachment mat).
        const uint32_t frameMat =
            target.kind == game::TargetKind::Moving
                ? targetMaterialIds_[1]
            : target.kind == game::TargetKind::PopUp
                ? crateMaterialIds_[4]
                : targetMaterialIds_[2];
        renderer.drawMesh(
            tracerMeshId_, frameMat,
            BasisMatrix(fwd * 0.09f,
                        left * (target.radius * 2.0f + 0.08f),
                        Vec3{0, 0, 0.10f},
                        target.position +
                            Vec3{0, 0, 0.46f * raise}));
        // Bullseye block at the head capsule.
        renderer.drawMesh(
            tracerMeshId_,
            target.hitFlash > 0.0f ? targetMaterialIds_[3]
                                   : targetMaterialIds_[1],
            BasisMatrix(fwd * 0.10f, left * 0.34f,
                        Vec3{0, 0, 0.34f * raise},
                        target.Bullseye()));
        // Health bar over the board.
        if (target.alive && target.Health01() < 0.999f) {
            const float bw = target.radius * 2.0f;
            renderer.drawMesh(
                tracerMeshId_, targetMaterialIds_[2],
                BasisMatrix(fwd * 0.05f, left * bw, {0, 0, 0.07f},
                            target.position +
                                Vec3{0, 0, 0.78f * raise}));
            renderer.drawMesh(
                tracerMeshId_, targetMaterialIds_[1],
                BasisMatrix(
                    fwd * 0.06f,
                    left * (bw * target.Health01()), {0, 0, 0.08f},
                    target.position + Vec3{0, 0, 0.78f * raise} -
                        left * (bw * (1.0f - target.Health01()) *
                                0.5f)));
        }
    }

    // Buggies: body parts + steering/spinning wheels + driver.
    for (const game::Vehicle& v : session.Vehicles()) {
        Mat4 world = BasisMatrix(v.Forward(), v.Left(), v.Up(),
                                 v.position);
        for (const GpuPart& part : buggyParts_)
            renderer.drawMesh(part.meshId,
                              v.Destroyed() ? vehicleWreckMaterialId_
                                            : part.materialId,
                              world);
        float spin = DegToRad(v.wheelSpinDeg);
        for (int i = 0; i < 4; ++i) {
            float steer = i < 2 ? DegToRad(-v.steerDeg) : 0.0f;
            Vec3 fwdS = v.Forward() * std::cos(steer) +
                        v.Left() * std::sin(steer);
            Vec3 leftS = v.Left() * std::cos(steer) -
                         v.Forward() * std::sin(steer);
            Vec3 xAxis = fwdS * std::cos(spin) - v.Up() * std::sin(spin);
            Vec3 zAxis = fwdS * std::sin(spin) + v.Up() * std::cos(spin);
            Vec3 centre = v.WheelWorld(i) +
                          v.Up() * ((0.35f - v.wheelCompression[i]) *
                                    0.30f);
            renderer.drawMesh(wheelMeshId_, wheelMaterialId_,
                              BasisMatrix(xAxis, leftS, zAxis, centre));
        }
        if (v.occupied && session.player.s.alive) {
            Vec3 seat = v.LocalToWorld({-0.18f, 0.38f, -0.42f});
            Mat4 driverWorld =
                BasisMatrix(v.Forward(), v.Left(), v.Up(), seat);
            DrawMannequin(renderer, session.PlayerLook(), driverWorld,
                          engine::lobby::EmoteState{}, 0.0f, false,
                          false);
        }
    }

    // Speedboats + wake ribbons + driver.
    for (const game::Boat& boat : session.Boats()) {
        for (const game::WakePoint& w : boat.wake) {
            if (render::Material* mat = renderer.material(wakeMaterialId_))
                mat->constants.baseColor[3] = w.Alpha();
            Vec3 side{-w.dir.y, w.dir.x, 0};
            renderer.drawMesh(
                impactMeshId_, wakeMaterialId_,
                BasisMatrix(w.dir * (1.6f + w.age * 1.2f),
                            side * w.Width(), {0, 0, 1}, w.position));
        }
        Mat4 world = BasisMatrix(boat.Forward(), boat.Left(), boat.Up(),
                                 boat.position);
        for (const GpuPart& part : boatParts_)
            renderer.drawMesh(part.meshId,
                              boat.Destroyed() ? vehicleWreckMaterialId_
                                               : part.materialId,
                              world);
        if (boat.occupied && session.player.s.alive) {
            Mat4 driverWorld = BasisMatrix(boat.Forward(), boat.Left(),
                                           boat.Up(), boat.SeatWorld());
            DrawMannequin(renderer, session.PlayerLook(), driverWorld,
                          engine::lobby::EmoteState{}, 0.0f, false,
                          false);
        }
    }

    // Flyable aircraft: hull + spinning rotor/prop + pilot.
    for (const game::Aircraft& a : session.Aircraft()) {
        Mat4 world = BasisMatrix(a.Forward(), a.Left(), a.Up(),
                                 a.position);
        const std::vector<GpuPart>& parts =
            a.kind == game::AircraftKind::Helicopter
                ? heliParts_
                : lightPlaneParts_;
        for (const GpuPart& part : parts)
            renderer.drawMesh(part.meshId,
                              a.Destroyed() ? vehicleWreckMaterialId_
                                            : part.materialId,
                              world);
        if (render::Material* mat =
                renderer.material(rotorMaterialId_))
            mat->constants.baseColor[3] = 0.18f + 0.30f * a.spool01;
        const float spin = DegToRad(a.rotorDeg);
        if (a.kind == game::AircraftKind::Helicopter) {
            Vec3 xAxis = a.Forward() * std::cos(spin) +
                         a.Left() * std::sin(spin);
            Vec3 yAxis = -a.Forward() * std::sin(spin) +
                         a.Left() * std::cos(spin);
            renderer.drawMesh(
                mainRotorMeshId_, rotorMaterialId_,
                BasisMatrix(xAxis, yAxis, a.Up(),
                            a.LocalToWorld({0.1f, 0, 1.82f})));
            const float tSpin = DegToRad(a.tailRotorDeg);
            Vec3 tx = a.Forward() * std::cos(tSpin) +
                      a.Up() * std::sin(tSpin);
            Vec3 tz = -a.Forward() * std::sin(tSpin) +
                      a.Up() * std::cos(tSpin);
            renderer.drawMesh(
                tailRotorMeshId_, rotorMaterialId_,
                BasisMatrix(tx, a.Left(), tz,
                            a.LocalToWorld({-5.55f, 0.20f, 0.95f})));
        } else {
            Vec3 yAxis = a.Left() * std::cos(spin) +
                         a.Up() * std::sin(spin);
            Vec3 zAxis = -a.Left() * std::sin(spin) +
                         a.Up() * std::cos(spin);
            renderer.drawMesh(
                propMeshId_, rotorMaterialId_,
                BasisMatrix(a.Forward(), yAxis, zAxis,
                            a.LocalToWorld({4.42f, 0, 0})));
        }
        if (a.occupied && session.player.s.alive) {
            Mat4 driverWorld = BasisMatrix(a.Forward(), a.Left(),
                                           a.Up(), a.SeatWorld());
            DrawMannequin(renderer, session.PlayerLook(), driverWorld,
                          engine::lobby::EmoteState{}, 0.0f, false,
                          false);
        }
    }

    // Vehicle damage smoke/fire: billboard puffs from every
    // smoking/burning hull (buggy, boat, aircraft).
    {
        const float camYaw = DegToRad(session.CameraYawDeg());
        const Vec3 camRight{std::sin(camYaw), -std::cos(camYaw), 0};
        auto drawDamage = [&](const game::VehicleDamage& damage,
                              Vec3 origin, Vec3 velocity,
                              uint32_t seed, float scale) {
            for (const game::VehiclePuff& puff :
                 game::VehicleDamagePuffs(damage, origin, velocity,
                                          timeSeconds, seed, scale)) {
                if (puff.kind == 0) {
                    if (render::Material* mat = renderer.material(
                            vehicleSmokeMaterialId_)) {
                        // Darker + denser as damage worsens.
                        const float grey =
                            0.42f - damage.Smoke01() * 0.28f;
                        mat->constants.baseColor[0] = grey;
                        mat->constants.baseColor[1] = grey;
                        mat->constants.baseColor[2] = grey * 1.02f;
                        mat->constants.baseColor[3] = puff.alpha01;
                    }
                    renderer.drawMesh(
                        impactMeshId_, vehicleSmokeMaterialId_,
                        BasisMatrix(camRight * puff.radius,
                                    {0, 0, puff.radius}, {0, 0, 1},
                                    puff.position));
                } else {
                    if (render::Material* mat = renderer.material(
                            vehicleFireMaterialId_)) {
                        mat->constants.baseColor[0] = 1.0f;
                        mat->constants.baseColor[1] =
                            0.25f + 0.55f * puff.heat01;
                        mat->constants.baseColor[2] =
                            0.05f + 0.35f * puff.heat01 *
                                        puff.heat01;
                        mat->constants.baseColor[3] = puff.alpha01;
                    }
                    renderer.drawMesh(
                        impactMeshId_, vehicleFireMaterialId_,
                        BasisMatrix(camRight * puff.radius,
                                    {0, 0, puff.radius * 1.5f},
                                    {0, 0, 1}, puff.position));
                }
            }
        };
        for (const game::Vehicle& v : session.Vehicles())
            drawDamage(v.damage, v.EngineWorld(), v.velocity,
                       1000u + v.id, 1.0f);
        for (const game::Boat& b : session.Boats())
            drawDamage(b.damage, b.EngineWorld(), b.velocity,
                       2000u + b.id, 1.2f);
        for (const game::Aircraft& a : session.Aircraft())
            drawDamage(a.damage, a.EngineWorld(), a.velocity,
                       3000u + a.id, 1.6f);
    }

    // Drop: plane (riding or receding), falling player + canopy.
    {
        const game::ParachuteDrop& drop = session.Drop();
        if (drop.Active() &&
            (drop.InPlane() || drop.planeProgress01 < 1.0f)) {
            float yaw = DegToRad(drop.planeYawDeg);
            Vec3 fwd{std::cos(yaw), std::sin(yaw), 0};
            Vec3 left{-fwd.y, fwd.x, 0};
            Mat4 world = BasisMatrix(fwd, left, {0, 0, 1},
                                     drop.planePos);
            for (const GpuPart& part : planeParts_)
                renderer.drawMesh(part.meshId, part.materialId, world);
        }
        if ((drop.phase == game::DropPhase::Freefall ||
             drop.phase == game::DropPhase::Chute) &&
            session.player.s.alive) {
            float yaw = DegToRad(drop.yawDeg);
            Vec3 fwd{std::cos(yaw), std::sin(yaw), 0};
            Vec3 left{-fwd.y, fwd.x, 0};
            if (drop.phase == game::DropPhase::Freefall) {
                // Prone: head along heading, face down.
                Mat4 world = BasisMatrix({0, 0, -1}, left, fwd,
                                         session.player.s.position +
                                             Vec3{0, 0, 0.4f});
                DrawMannequin(renderer, session.PlayerLook(), world,
                              engine::lobby::EmoteState{}, 0.0f, false,
                              false);
            } else {
                float sway = DegToRad(drop.swayDeg);
                Vec3 up = Vec3{0, 0, std::cos(sway)} +
                          left * std::sin(sway);
                Vec3 leftS = left * std::cos(sway) -
                             Vec3{0, 0, std::sin(sway)};
                Mat4 world = BasisMatrix(fwd, leftS, up,
                                         session.player.s.position);
                DrawMannequin(renderer, session.PlayerLook(), world,
                              engine::lobby::EmoteState{}, 0.0f, false,
                              false);
                Mat4 canopy = BasisMatrix(
                    fwd, leftS, up,
                    session.player.s.position + Vec3{0, 0, 1.55f});
                for (const GpuPart& part : chuteParts_)
                    renderer.drawMesh(part.meshId, part.materialId,
                                      canopy);
            }
        }
    }

    // Airdrops: plane flyover, crate under canopy, red smoke.
    {
        float camYaw = DegToRad(session.CameraYawDeg());
        Vec3 camRight{std::sin(camYaw), -std::cos(camYaw), 0};
        for (const game::AirdropCrate& crate :
             session.Airdrops().crates) {
            if (crate.PlaneVisible()) {
                float yaw = DegToRad(crate.planeYawDeg);
                Vec3 fwd{std::cos(yaw), std::sin(yaw), 0};
                Vec3 left{-fwd.y, fwd.x, 0};
                Mat4 world = BasisMatrix(fwd, left, {0, 0, 1},
                                         crate.planePos);
                for (const GpuPart& part : planeParts_)
                    renderer.drawMesh(part.meshId, part.materialId,
                                      world);
            }
            if (crate.phase != game::AirdropPhase::PlaneInbound) {
                float yaw = DegToRad(crate.planeYawDeg +
                                     crate.swayDeg);
                Vec3 fwd{std::cos(yaw), std::sin(yaw), 0};
                Vec3 left{-fwd.y, fwd.x, 0};
                // Big red crate (loot-crate mesh scaled up).
                renderer.drawMesh(
                    crateMeshId_, airdropCrateMaterialId_,
                    BasisMatrix(fwd * 2.4f, left * 2.4f,
                                {0, 0, 2.0f}, crate.position));
                if (crate.phase == game::AirdropPhase::Falling) {
                    Mat4 canopy = BasisMatrix(
                        fwd * 1.7f, left * 1.7f, {0, 0, 1.7f},
                        crate.position + Vec3{0, 0, 1.1f});
                    for (const GpuPart& part : chuteParts_)
                        renderer.drawMesh(part.meshId,
                                          airdropChuteMaterialId_,
                                          canopy);
                }
            }
            // Red smoke column (billboard puffs, alpha per puff).
            for (const game::SmokePuff& puff :
                 game::AirdropSmokePuffs(
                     crate, timeSeconds,
                     session.Environment().wind)) {
                if (render::Material* mat =
                        renderer.material(airdropSmokeMaterialId_))
                    mat->constants.baseColor[3] = puff.alpha01;
                renderer.drawMesh(
                    impactMeshId_, airdropSmokeMaterialId_,
                    BasisMatrix(camRight * puff.radius * 2.0f,
                                {0, 0, puff.radius * 2.0f}, {0, 0, 1},
                                puff.position));
            }
        }
    }

    // Killcam victim: your recorded body, seen from the killer.
    // Theater: your recorded body too (hidden when the camera is
    // in your own eyes).
    const bool theaterSelfVisible =
        session.TheaterActive() &&
        !(session.Theater().CameraMode() ==
              game::TheaterCameraMode::FirstPerson &&
          session.Theater().TargetId() ==
              session.Theater().Meta().localId);
    if (session.PostMatch().phase ==
            game::PostMatchPhase::Killcam ||
        theaterSelfVisible) {
        game::ReplaySample replay;
        bool haveReplay =
            session.TheaterActive()
                ? session.Theater().StateAt(
                      session.Theater().Meta().localId, replay)
                : session.PostMatch().ReplayState(0, replay);
        if (haveReplay) {
            float yaw = DegToRad(replay.yawDeg);
            Vec3 fwd{std::cos(yaw), std::sin(yaw), 0};
            float fall = !replay.alive
                             ? DegToRad(86.0f)
                         : replay.downed ? DegToRad(78.0f)
                                         : 0.0f;
            Vec3 zAxis = Vec3{0, 0, std::cos(fall)} -
                         fwd * std::sin(fall);
            Vec3 xAxis = fwd * std::cos(fall) +
                         Vec3{0, 0, std::sin(fall)};
            Vec3 yAxis = zAxis.Cross(xAxis).Normalized();
            Mat4 world = BasisMatrix(
                xAxis, yAxis, zAxis,
                replay.position + Vec3{0, 0, 0.02f});
            DrawMannequin(renderer, session.PlayerLook(), world,
                          engine::lobby::EmoteState{}, 0.0f, false,
                          replay.alive && !replay.downed);
        }
    }

    // Local player in third person while emoting (T), wearing the
    // lobby outfit; camera pulled back in MapSession::CameraEye.
    if (session.PlayerEmoting() && session.player.s.alive) {
        float yaw = DegToRad(session.player.s.yawDeg);
        Vec3 fwd{std::cos(yaw), std::sin(yaw), 0};
        Vec3 yAxis{-fwd.y, fwd.x, 0};
        Mat4 world = BasisMatrix(
            fwd, yAxis, {0, 0, 1},
            session.player.s.position + Vec3{0, 0, 0.02f});
        DrawMannequin(renderer, session.PlayerLook(), world,
                      session.PlayerEmote(), 0.0f, false, false);
    }

    // Swimmer: prone freestyle pose (stroke phase drives the
    // mannequin arm/leg swing), weapon stowed.
    if (session.Swimming() && session.player.s.alive) {
        float yaw = DegToRad(session.player.s.yawDeg);
        Vec3 fwd{std::cos(yaw), std::sin(yaw), 0};
        Vec3 left{-fwd.y, fwd.x, 0};
        float prone = DegToRad(-session.Swim().pose.bodyPitchDeg);
        Vec3 zAxis = fwd * std::sin(prone) +
                     Vec3{0, 0, std::cos(prone)};
        Vec3 xAxis = left.Cross(zAxis).Normalized();
        Mat4 world = BasisMatrix(
            xAxis, left, zAxis,
            session.player.s.position + Vec3{0, 0, 0.18f});
        DrawMannequin(renderer, session.PlayerLook(), world,
                      engine::lobby::EmoteState{},
                      session.Swim().pose.strokePhase, false, false);
    }

    // Bots: mannequin parts, walk bob, death fall + sink, hit flash,
    // muzzle flash, billboard health bar.
    {
        float camYaw = DegToRad(session.CameraYawDeg());
        Vec3 camRight{std::sin(camYaw), -std::cos(camYaw), 0};
        for (const Bot& botLive : session.Bots()) {
            // First-person spectate/theater: the watched body
            // would block its own camera.
            if (session.Spectating() &&
                !session.Spectate().FreeCam() &&
                session.Spectate().View() ==
                    game::SpectateView::FirstPerson &&
                session.Spectate().TargetId() == botLive.id)
                continue;
            if (session.TheaterActive() &&
                session.Theater().CameraMode() ==
                    game::TheaterCameraMode::FirstPerson &&
                session.Theater().TargetId() == botLive.id)
                continue;
            Bot bot = botLive;
            // Killcam: pose every bot from the recording, not live.
            if (session.PostMatch().phase ==
                game::PostMatchPhase::Killcam) {
                game::ReplaySample replay;
                if (session.PostMatch().ReplayState(bot.id, replay)) {
                    bot.position = replay.position;
                    bot.yawDeg = replay.yawDeg;
                    bot.health = replay.health;
                    bot.alive = replay.alive;
                    bot.downed = replay.downed;
                    bot.deathTime = replay.alive ? 0.0f : 0.45f;
                    bot.muzzleFlash = replay.firing ? 0.05f : 0.0f;
                    bot.walkPhase =
                        session.PostMatch().PlaybackTime() * 7.0f;
                    bot.emote.stop();
                }
            }
            if (!bot.alive && bot.deathTime > 9.0f) continue;
            float yaw = DegToRad(bot.yawDeg);
            Vec3 fwd{std::cos(yaw), std::sin(yaw), 0};
            float fall = !bot.alive
                             ? std::min(bot.deathTime * 2.4f, 1.0f) *
                                   DegToRad(86.0f)
                         : bot.downed ? DegToRad(78.0f) // prone crawl
                                      : 0.0f;
            Vec3 zAxis = Vec3{0, 0, std::cos(fall)} - fwd * std::sin(fall);
            Vec3 xAxis = fwd * std::cos(fall) +
                         Vec3{0, 0, std::sin(fall)};
            Vec3 yAxis = zAxis.Cross(xAxis).Normalized();
            float sink = (!bot.alive && bot.deathTime > 6.0f)
                             ? std::min((bot.deathTime - 6.0f) * 0.12f,
                                        0.5f)
                             : 0.0f;
            Vec3 origin = bot.position + Vec3{0, 0, -sink + 0.02f};
            Mat4 world = BasisMatrix(xAxis, yAxis, zAxis, origin);
            DrawMannequin(renderer, bot.look, world,
                          bot.alive ? bot.emote
                                    : engine::lobby::EmoteState{},
                          bot.alive && !bot.downed ? bot.walkPhase
                                                   : 0.0f,
                          bot.hitFlash > 0.0f,
                          bot.alive && !bot.downed);
            if (bot.alive && bot.muzzleFlash > 0.0f) {
                Vec3 muzzle = bot.position + fwd * 0.85f +
                              Vec3{0, 0, 1.25f};
                renderer.drawMesh(
                    flashMeshId_, flashMaterialId_,
                    BasisMatrix(fwd, yAxis, {0, 0, 1}, muzzle));
            }
            if (bot.alive &&
                (bot.health < bot.maxHealth - 0.5f ||
                 bot.isSquadmate || bot.campaign)) {
                if (render::Material* bar =
                        renderer.material(healthBarMaterialId_)) {
                    Vec3 centre = bot.position +
                        Vec3{0, 0, bot.downed ? 1.15f : 2.08f};
                    float frac = bot.downed
                        ? Clamp(bot.bleedoutRemaining /
                                    session.Squad().cfg.bleedoutSec,
                                0.0f, 1.0f)
                        : Clamp(bot.health /
                                    std::max(1.0f, bot.maxHealth),
                                0.0f, 1.0f);
                    bar->constants.baseColor[0] = 0.05f;
                    bar->constants.baseColor[1] = 0.05f;
                    bar->constants.baseColor[2] = 0.05f;
                    bar->constants.baseColor[3] = 0.65f;
                    renderer.drawMesh(
                        healthBarMeshId_, healthBarMaterialId_,
                        BasisMatrix(camRight * 0.85f, {0, 0, 0.09f},
                                    {0, 0, 1}, centre));
                    // Squadmates wear their slot colour; downed
                    // pulses red with the bleedout fraction.
                    Color fill = bot.downed
                        ? pal(palette.danger,
                              Color{1.0f, 0.20f, 0.15f, 0.95f})
                        : bot.isSquadmate
                              ? game::SquadSlotColor(bot.squadSlot)
                              : pal(palette.enemy,
                                    Color{0.85f, 0.20f, 0.10f, 0.90f});
                    bar->constants.baseColor[0] = fill.r;
                    bar->constants.baseColor[1] = fill.g;
                    bar->constants.baseColor[2] = fill.b;
                    bar->constants.baseColor[3] = fill.a;
                    Vec3 fillCentre = centre -
                        camRight * (0.85f * (1.0f - frac) * 0.5f);
                    renderer.drawMesh(
                        healthBarMeshId_, healthBarMaterialId_,
                        BasisMatrix(camRight * (0.85f * frac),
                                    {0, 0, 0.09f}, {0, 0, 1},
                                    fillCentre));
                }
            }
        }
    }

    // LAN remote players: same mannequin as bots + health bar.
    for (const RemotePlayer& r : session.RemotePlayers()) {
        if (!r.alive) continue;
        float yaw = DegToRad(r.yawDeg);
        Vec3 fwd{std::cos(yaw), std::sin(yaw), 0};
        const float fall = r.downed ? DegToRad(78.0f) : 0.0f;
        Vec3 zAxis = Vec3{0, 0, std::cos(fall)} - fwd * std::sin(fall);
        Vec3 xAxis = fwd * std::cos(fall) +
                     Vec3{0, 0, std::sin(fall)};
        Vec3 yAxis = zAxis.Cross(xAxis).Normalized();
        Vec3 origin = r.position + Vec3{0, 0, 0.02f};
        Mat4 world = BasisMatrix(xAxis, yAxis, zAxis, origin);
        DrawMannequin(renderer, r.look, world, r.emote,
                      r.downed ? 0.0f : r.walkPhase, false,
                      !r.downed);
        if (r.health < 99.5f || r.downed) {
            if (render::Material* bar =
                    renderer.material(healthBarMaterialId_)) {
                float rYaw = DegToRad(session.CameraYawDeg());
                Vec3 camRight{std::sin(rYaw), -std::cos(rYaw), 0};
                Vec3 centre = r.position +
                    Vec3{0, 0, r.downed ? 1.15f : 2.08f};
                float frac = Clamp(r.health / 100.0f, 0.0f, 1.0f);
                Color fill = r.downed
                    ? Color{1.0f, 0.20f, 0.15f, 0.95f}
                    : (r.squadSlot >= 0 && r.squadSlot < 4
                           ? game::SquadSlotColor(r.squadSlot)
                           : Color{0.85f, 0.20f, 0.10f, 0.90f});
                bar->constants.baseColor[0] = fill.r;
                bar->constants.baseColor[1] = fill.g;
                bar->constants.baseColor[2] = fill.b;
                bar->constants.baseColor[3] = fill.a;
                Vec3 fillCentre = centre -
                    camRight * (0.85f * (1.0f - frac) * 0.5f);
                renderer.drawMesh(
                    healthBarMeshId_, healthBarMaterialId_,
                    BasisMatrix(camRight * (0.85f * frac),
                                {0, 0, 0.09f}, {0, 0, 1}, fillCentre));
            }
        }
    }

    // LAN replicated bot bodies (joiner): same mannequin as
    // local bots, health bar scaled by maxHealth, death fall +
    // sink from the replicated alive flag. Brutes draw bigger.
    for (const RemoteBot& rb : session.RemoteBots()) {
        if (!rb.alive && rb.deathTime > 9.0f) continue;
        float yaw = DegToRad(rb.yawDeg);
        Vec3 fwd{std::cos(yaw), std::sin(yaw), 0};
        float fall = !rb.alive
                         ? std::min(rb.deathTime * 2.4f, 1.0f) *
                               DegToRad(86.0f)
                     : rb.downed ? DegToRad(78.0f)
                                 : 0.0f;
        Vec3 zAxis = Vec3{0, 0, std::cos(fall)} - fwd * std::sin(fall);
        Vec3 xAxis = fwd * std::cos(fall) +
                     Vec3{0, 0, std::sin(fall)};
        Vec3 yAxis = zAxis.Cross(xAxis).Normalized();
        float sink = (!rb.alive && rb.deathTime > 6.0f)
                         ? std::min((rb.deathTime - 6.0f) * 0.12f,
                                    0.5f)
                         : 0.0f;
        const float scale =
            rb.subKind == uint8_t(game::HordeEnemyKind::Brute)
                ? 1.3f
                : 1.0f;
        Vec3 origin = rb.position + Vec3{0, 0, -sink + 0.02f};
        Mat4 world = BasisMatrix(xAxis * scale, yAxis * scale,
                                 zAxis * scale, origin);
        DrawMannequin(renderer, rb.look, world,
                      engine::lobby::EmoteState{},
                      rb.alive && !rb.downed ? rb.walkPhase : 0.0f,
                      rb.hitFlash > 0.0f,
                      rb.alive && !rb.downed);
        if (rb.alive &&
            (rb.health < rb.maxHealth - 0.5f || rb.Squadmate())) {
            if (render::Material* bar =
                    renderer.material(healthBarMaterialId_)) {
                float rYaw = DegToRad(session.CameraYawDeg());
                Vec3 camRight{std::sin(rYaw), -std::cos(rYaw), 0};
                Vec3 centre = rb.position +
                    Vec3{0, 0,
                         (rb.downed ? 1.15f : 2.08f) * scale};
                float frac = rb.HealthFrac01();
                Color fill = rb.downed
                    ? Color{1.0f, 0.20f, 0.15f, 0.95f}
                    : rb.Squadmate()
                          ? game::SquadSlotColor(
                                std::clamp(rb.squadSlot, 0, 3))
                          : Color{0.85f, 0.20f, 0.10f, 0.90f};
                bar->constants.baseColor[0] = fill.r;
                bar->constants.baseColor[1] = fill.g;
                bar->constants.baseColor[2] = fill.b;
                bar->constants.baseColor[3] = fill.a;
                Vec3 fillCentre = centre -
                    camRight * (0.85f * (1.0f - frac) * 0.5f);
                renderer.drawMesh(
                    healthBarMeshId_, healthBarMaterialId_,
                    BasisMatrix(camRight * (0.85f * frac),
                                {0, 0, 0.09f}, {0, 0, 1},
                                fillCentre));
            }
        }
    }

    // Squad ping markers in world: bobbing diamond + light beam,
    // coloured by kind/owner slot. HUD + minimap carry the label.
    if (!session.SquadPings().empty()) {
        const float camYaw = DegToRad(session.CameraYawDeg());
        const float camPitch = DegToRad(session.CameraPitchDeg());
        Vec3 camFwd{std::cos(camPitch) * std::cos(camYaw),
                    std::cos(camPitch) * std::sin(camYaw),
                    std::sin(camPitch)};
        Vec3 camRight{std::sin(camYaw), -std::cos(camYaw), 0};
        Vec3 camUp = camRight.Cross(camFwd).Normalized();
        if (render::Material* mat =
                renderer.material(healthBarMaterialId_)) {
            for (const game::SquadPing& ping : session.SquadPings()) {
                Color c = game::PingKindColor(ping.kind, ping.slot);
                const float bob =
                    0.18f * std::sin(timeSeconds * 3.0f +
                                     float(ping.slot) * 1.7f);
                const float fade =
                    Clamp(ping.Remaining01() * 4.0f, 0.25f, 1.0f);
                Vec3 centre = ping.position + Vec3{0, 0, 1.1f + bob};
                const float s = 0.34f;
                mat->constants.baseColor[0] = c.r;
                mat->constants.baseColor[1] = c.g;
                mat->constants.baseColor[2] = c.b;
                mat->constants.baseColor[3] = 0.95f * fade;
                renderer.drawMesh(
                    impactMeshId_, healthBarMaterialId_,
                    BasisMatrix((camRight + camUp) * s,
                                (camUp - camRight) * s, camFwd,
                                centre));
                // Beam so the mark reads through clutter at range.
                mat->constants.baseColor[3] = 0.35f * fade;
                renderer.drawMesh(
                    tracerMeshId_, healthBarMaterialId_,
                    BasisMatrix({0.05f, 0, 0}, {0, 0.05f, 0},
                                {0, 0, 14.0f},
                                ping.position + Vec3{0, 0, 7.0f}));
            }
        }
    }

    // Domination capture pillars: translucent cylinder per point,
    // owner-coloured (blue yours, red enemy, white neutral,
    // pulsing amber while contested/capturing).
    if (session.ModeActive() && map.data) {
        const int localTeam = session.Mode().TeamOf(0);
        for (const game::CapturePoint& cp : session.Mode().points) {
            float r = 0.9f, g = 0.9f, b = 0.9f, a = 0.14f;
            if (cp.contested || cp.capturingTeam >= 0) {
                const Color c = pal(palette.danger, {1.0f, 0.70f, 0.20f, 1});
                r = c.r; g = c.g; b = c.b;
                a = 0.20f + 0.10f * std::sin(timeSeconds * 6.0f);
            } else if (cp.owner >= 0 && cp.owner == localTeam) {
                const Color c = pal(palette.teammate, {0.25f, 0.65f, 1.0f, 1});
                r = c.r; g = c.g; b = c.b;
            } else if (cp.owner >= 0) {
                const Color c = pal(palette.enemy, {1.0f, 0.25f, 0.20f, 1});
                r = c.r; g = c.g; b = c.b;
            }
            if (render::Material* wall =
                    renderer.material(zoneMaterialId_)) {
                wall->constants.baseColor[0] = r;
                wall->constants.baseColor[1] = g;
                wall->constants.baseColor[2] = b;
                wall->constants.baseColor[3] = a;
            }
            renderer.drawMesh(
                zoneMeshId_, zoneMaterialId_,
                BasisMatrix({cp.radius, 0, 0}, {0, cp.radius, 0},
                            {0, 0, 7.0f},
                            {cp.position.x, cp.position.y,
                             cp.position.z - 0.5f}));
        }
    }

    // Story campaign: objective marker pillar + diamond, escort
    // entity (medic truck / signal officer) with health bar, and
    // the defend point crate stack.
    if (session.CampaignActive()) {
        const game::HudState hud = session.CampaignHud();
        if (hud.hasMarker) {
            if (render::Material* wall =
                    renderer.material(zoneMaterialId_)) {
                wall->constants.baseColor[0] = 1.0f;
                wall->constants.baseColor[1] = 0.72f;
                wall->constants.baseColor[2] = 0.15f;
                wall->constants.baseColor[3] =
                    0.20f + 0.06f * std::sin(timeSeconds * 3.0f);
            }
            renderer.drawMesh(
                zoneMeshId_, zoneMaterialId_,
                BasisMatrix({1.4f, 0, 0}, {0, 1.4f, 0},
                            {0, 0, 22.0f},
                            {hud.markerPos.x, hud.markerPos.y,
                             hud.markerPos.z - 0.5f}));
            const float camYaw = DegToRad(session.CameraYawDeg());
            const float camPitch = DegToRad(session.CameraPitchDeg());
            Vec3 camFwd{std::cos(camPitch) * std::cos(camYaw),
                        std::cos(camPitch) * std::sin(camYaw),
                        std::sin(camPitch)};
            Vec3 camRight{std::sin(camYaw), -std::cos(camYaw), 0};
            Vec3 camUp = camRight.Cross(camFwd).Normalized();
            if (render::Material* mat =
                    renderer.material(healthBarMaterialId_)) {
                mat->constants.baseColor[0] = 1.0f;
                mat->constants.baseColor[1] = 0.72f;
                mat->constants.baseColor[2] = 0.15f;
                mat->constants.baseColor[3] = 0.95f;
                const float bob =
                    0.25f * std::sin(timeSeconds * 3.0f);
                renderer.drawMesh(
                    impactMeshId_, healthBarMaterialId_,
                    BasisMatrix((camRight + camUp) * 0.45f,
                                (camUp - camRight) * 0.45f, camFwd,
                                hud.markerPos +
                                    Vec3{0, 0, 2.6f + bob}));
            }
        }
        const auto& escort = session.CampaignEscort();
        if (escort.active) {
            float yaw = DegToRad(escort.yawDeg);
            Vec3 fwd{std::cos(yaw), std::sin(yaw), 0};
            Vec3 left{-fwd.y, fwd.x, 0};
            if (escort.vehicle) {
                Mat4 world = BasisMatrix(
                    fwd, left, {0, 0, 1},
                    escort.position + Vec3{0, 0, 0.55f});
                for (const GpuPart& part : buggyParts_)
                    renderer.drawMesh(part.meshId, part.materialId,
                                      world);
            } else {
                Mat4 world = BasisMatrix(
                    fwd, left, {0, 0, 1},
                    escort.position + Vec3{0, 0, 0.02f});
                DrawMannequin(
                    renderer,
                    engine::lobby::lookForSeed(4242u), world,
                    engine::lobby::EmoteState{}, escort.walkPhase,
                    false, false);
            }
            if (render::Material* bar =
                    renderer.material(healthBarMaterialId_)) {
                const float camYaw = DegToRad(session.CameraYawDeg());
                Vec3 camRight{std::sin(camYaw), -std::cos(camYaw),
                              0};
                Vec3 centre = escort.position +
                              Vec3{0, 0,
                                   escort.vehicle ? 2.5f : 2.08f};
                bar->constants.baseColor[0] = 0.05f;
                bar->constants.baseColor[1] = 0.05f;
                bar->constants.baseColor[2] = 0.05f;
                bar->constants.baseColor[3] = 0.65f;
                renderer.drawMesh(
                    healthBarMeshId_, healthBarMaterialId_,
                    BasisMatrix(camRight * 1.1f, {0, 0, 0.11f},
                                {0, 0, 1}, centre));
                const float frac = Clamp(escort.healthFrac, 0.0f, 1.0f);
                bar->constants.baseColor[0] =
                    frac > 0.35f ? 0.30f : 0.90f;
                bar->constants.baseColor[1] =
                    frac > 0.35f ? 0.85f : 0.25f;
                bar->constants.baseColor[2] = 0.30f;
                bar->constants.baseColor[3] = 0.95f;
                renderer.drawMesh(
                    healthBarMeshId_, healthBarMaterialId_,
                    BasisMatrix(camRight * (1.1f * frac),
                                {0, 0, 0.11f}, {0, 0, 1},
                                centre - camRight *
                                             (1.1f * (1.0f - frac) *
                                              0.5f)));
            }
        }
        if (session.CampaignDefendActive()) {
            Vec3 at = session.CampaignDefendPos();
            renderer.drawMesh(
                crateMeshId_, crateMaterialIds_[0],
                BasisMatrix({1.6f, 0, 0}, {0, 1.6f, 0},
                            {0, 0, 1.2f}, at + Vec3{0, 0, 0.02f}));
            renderer.drawMesh(
                crateMeshId_, crateMaterialIds_[4],
                BasisMatrix({1.1f, 0, 0}, {0, 1.1f, 0},
                            {0, 0, 0.9f}, at + Vec3{0, 0, 1.22f}));
        }
    }

    // Zone wall (current circle) + target circle preview.
    if (session.match.zoneEnabled && map.data) {
        const game::ZoneState& zone = session.Match().zone.s;
        float baseZ = map.data->bounds.mins.z - 1.0f;
        float height = 90.0f;
        if (render::Material* wall = renderer.material(zoneMaterialId_)) {
            // Restore zone colour (Domination pillars reuse this
            // material with owner colours); palette zone hue when
            // a colorblind mode is on.
            const Color zoneColor =
                pal(palette.zone, {0.15f, 0.45f, 1.0f, 1});
            wall->constants.baseColor[0] = zoneColor.r;
            wall->constants.baseColor[1] = zoneColor.g;
            wall->constants.baseColor[2] = zoneColor.b;
            wall->constants.baseColor[3] =
                0.16f + 0.05f * std::sin(timeSeconds * 2.0f);
        }
        renderer.drawMesh(
            zoneMeshId_, zoneMaterialId_,
            BasisMatrix({zone.radius, 0, 0}, {0, zone.radius, 0},
                        {0, 0, height},
                        {zone.center.x, zone.center.y, baseZ}));
        if (std::fabs(zone.targetRadius - zone.radius) > 1.0f)
            renderer.drawMesh(
                zoneMeshId_, zoneTargetMaterialId_,
                BasisMatrix({zone.targetRadius, 0, 0},
                            {0, zone.targetRadius, 0}, {0, 0, height},
                            {zone.targetCenter.x, zone.targetCenter.y,
                             baseZ}));
    }

    // Impact decals: oriented quads hugging the surface, fading out.
    if (render::Material* decal = renderer.material(impactMaterialId_)) {
        for (const ImpactMark& mark : session.Impacts()) {
            Vec3 n = mark.normal;
            Vec3 ref = std::fabs(n.z) > 0.9f ? Vec3{1, 0, 0} : Vec3{0, 0, 1};
            Vec3 xAxis = ref.Cross(n).Normalized() * mark.size;
            Vec3 yAxis = n.Cross(xAxis.Normalized()).Normalized() * mark.size;
            Color c = ImpactColor(mark.surface);
            float fade = mark.age > mark.life - 3.0f
                             ? (mark.life - mark.age) / 3.0f
                             : 1.0f;
            decal->constants.baseColor[0] = c.r;
            decal->constants.baseColor[1] = c.g;
            decal->constants.baseColor[2] = c.b;
            decal->constants.baseColor[3] = 0.55f * fade;
            renderer.drawMesh(impactMeshId_, impactMaterialId_,
                              BasisMatrix(xAxis, yAxis, n,
                                          mark.point + n * 0.012f));
        }
    }
    // Tracers: stretched emissive boxes along projectile velocity.
    for (const game::Projectile& p : session.Projectiles()) {
        Vec3 dir = p.vel.Normalized();
        if (dir.Length() < 0.5f) continue;
        Vec3 ref = std::fabs(dir.z) > 0.9f ? Vec3{1, 0, 0} : Vec3{0, 0, 1};
        Vec3 side = ref.Cross(dir).Normalized();
        Vec3 up2 = dir.Cross(side).Normalized();
        renderer.drawMesh(tracerMeshId_, tracerMaterialId_,
                          BasisMatrix(dir * 0.45f, side * 0.014f,
                                      up2 * 0.014f, p.pos - dir * 0.22f));
    }

    // Viewmodel pass: clear depth so the gun never clips into walls.
    // A 4x optic at full ADS hides the gun (scope overlay instead).
    const bool scoped = session.WeaponVisible() &&
                        session.CurrentWeapon().AdsZoom() >= 3.5f &&
                        session.AdsBlend() > 0.85f;
    if (!scoped && session.WeaponVisible()) {
        renderer.clearDepthBuffer();
        const Mat4 vmWorld = session.ViewModelWorld();
        const int gunId = session.CurrentWeaponId();
        for (const GpuPart& part : viewModelParts_[gunId])
            renderer.drawMesh(part.meshId, part.materialId, vmWorld);
        for (size_t i = 0; i < size_t(game::AttachSlot::Count); ++i) {
            const game::AttachmentDef* a =
                session.CurrentWeapon().Attachment(game::AttachSlot(i));
            if (!a) continue;
            for (const GpuPart& part :
                 attachmentParts_[gunId][size_t(a->id)])
                renderer.drawMesh(part.meshId, part.materialId, vmWorld);
        }
        // Laser beam: thin emissive box from the muzzle along aim.
        if (session.CurrentWeapon().HasLaser() &&
            session.AdsBlend() < 0.9f) {
            Vec3 dir = session.player.s.Forward();
            Vec3 ref = std::fabs(dir.z) > 0.9f ? Vec3{1, 0, 0}
                                               : Vec3{0, 0, 1};
            Vec3 side = ref.Cross(dir).Normalized();
            Vec3 up2 = dir.Cross(side).Normalized();
            const float len = 14.0f;
            renderer.drawMesh(
                tracerMeshId_, laserMaterialId_,
                BasisMatrix(dir * len, side * 0.006f, up2 * 0.006f,
                            session.MuzzleWorld() + dir * (len * 0.5f)));
        }
        if (flash01 > 0.0f) {
            // Flash star at the muzzle, rolled per shot, scaled by
            // remaining flash life. Row-vector: roll * scale *
            // translate-to-muzzle * viewmodel world.
            const float roll =
                DegToRad((float)(session.ShotsFired() % 8) * 47.0f);
            Mat4 rollM = Mat4::Identity();
            rollM.m[1][1] = std::cos(roll); rollM.m[1][2] = std::sin(roll);
            rollM.m[2][1] = -std::sin(roll); rollM.m[2][2] = std::cos(roll);
            const float s = (0.65f + 0.65f * flash01) *
                            session.CurrentWeapon().FlashScale();
            const ViewModelMetrics vmMetrics =
                MapCatalogViewModelMetrics(session.CurrentWeaponId());
            float muzzleX = vmMetrics.muzzleX;
            if (session.CurrentWeapon().Suppressed()) muzzleX += 0.16f;
            else if (session.CurrentWeapon().Attachment(
                         game::AttachSlot::Muzzle))
                muzzleX += 0.07f;
            const Vec3 muzzle{muzzleX, 0, vmMetrics.boreZ};
            Mat4 flashWorld = rollM * Mat4::Scale({s, s, s}) *
                              Mat4::Translation(muzzle) * vmWorld;
            renderer.drawMesh(flashMeshId_, flashMaterialId_, flashWorld);
        }
    }
    // Consumable hand item: throwable in hand (charge pose) or
    // heal/drink being applied (channel animation pose). The gun
    // is hidden meanwhile (WeaponVisible), this replaces it.
    if ((session.ThrowableMode() || session.UsingConsumable()) &&
        session.player.s.alive && !session.player.s.downed &&
        !session.Driving() && !session.Dropping()) {
        renderer.clearDepthBuffer();
        const game::UsePose pose = session.ConsumablePose();
        const float yaw = DegToRad(session.YawDeg());
        const float pitch = DegToRad(session.PitchDeg());
        Vec3 fwd{std::cos(pitch) * std::cos(yaw),
                 std::cos(pitch) * std::sin(yaw), std::sin(pitch)};
        Vec3 right{std::sin(yaw), -std::cos(yaw), 0};
        Vec3 up = right.Cross(fwd).Normalized();
        // Item rises into view with the pose, bobs/sways/tilts.
        float raise = pose.handRaise01;
        Vec3 origin = session.Eye() + fwd * 0.42f + right * 0.17f -
                      up * (0.30f - 0.17f * raise - pose.bob);
        float tilt = DegToRad(pose.tiltDeg);
        float sway = DegToRad(pose.swayDeg);
        Vec3 itemUp = up * std::cos(tilt) + fwd * std::sin(tilt);
        Vec3 itemFwd = fwd * std::cos(tilt) - up * std::sin(tilt);
        Vec3 itemRight = right * std::cos(sway) + up * std::sin(sway);
        uint32_t itemMat = crateMaterialIds_[6];
        Vec3 itemScale{0.055f, 0.055f, 0.085f};
        if (session.ThrowableMode()) {
            itemMat =
                throwableMaterialIds_[size_t(session.SelectedThrowable())];
            if (session.SelectedThrowable() ==
                game::ThrowableKind::Molotov)
                itemScale = {0.045f, 0.045f, 0.13f}; // bottle
        } else if (session.UsingKind() ==
                   game::HealKind::EnergyDrink) {
            itemMat = crateMaterialIds_[4]; // teal can
            itemScale = {0.04f, 0.04f, 0.085f};
        } else if (session.UsingKind() == game::HealKind::Medkit) {
            itemScale = {0.11f, 0.08f, 0.06f};
        }
        renderer.drawMesh(
            tracerMeshId_, itemMat,
            BasisMatrix(itemFwd * itemScale.x, itemRight * itemScale.y,
                        itemUp * itemScale.z, origin));
        // Second hand hint: a smaller block under the item while
        // applying a heal (two-hand work read).
        if (session.UsingConsumable())
            renderer.drawMesh(
                tracerMeshId_, crateMaterialIds_[6],
                BasisMatrix(itemFwd * 0.045f, itemRight * 0.09f,
                            itemUp * 0.03f,
                            origin - itemUp * (itemScale.z + 0.025f) -
                                itemRight * 0.05f));
    }
    renderer.endFrame(); // HDR post -> backbuffer

    // HUD quads: crosshair/hitmarker/scope, health/stamina,
    // ammo counter + mag pips + reload bar + weapon slots.
    if (viewportW > 0 && viewportH > 0) {
        const float cx = viewportW * 0.5f, cy = viewportH * 0.5f;
        const game::Weapon& weapon = session.CurrentWeapon();
        std::vector<UiQuad> quads;
        auto quad = [&](float x, float y, float w, float h, float r, float g,
                        float b, float a) {
            if (w <= 0.0f || h <= 0.0f) return;
            UiQuad q;
            q.x = x; q.y = y; q.w = w; q.h = h;
            q.color[0] = r; q.color[1] = g; q.color[2] = b; q.color[3] = a;
            quads.push_back(q);
        };
        auto text = [&](const std::string& raw, float x, float y,
                        float px, float r, float g, float b, float a) {
            const std::string s = FoldForBitmapFont(raw);
            float cursor = x;
            for (char ch : s) {
                const char* const* rows = GlyphRows(ch);
                for (int row = 0; row < 5; ++row)
                    for (int col = 0; col < 3; ++col)
                        if (rows[row][col] == '#')
                            quad(cursor + col * px, y + row * px, px, px,
                                 r, g, b, a);
                cursor += 4.0f * px;
            }
            return cursor - x;
        };

        // Scope overlay (sniper ADS): black surround + fine cross.
        if (scoped) {
            const float a = Clamp((session.AdsBlend() - 0.85f) / 0.15f,
                                  0.0f, 1.0f);
            const float r = viewportH * 0.46f;
            quad(0, 0, cx - r, (float)viewportH, 0, 0, 0, a);
            quad(cx + r, 0, viewportW - cx - r, (float)viewportH, 0, 0, 0, a);
            quad(cx - r, 0, r * 2, cy - r, 0, 0, 0, a);
            quad(cx - r, cy + r, r * 2, viewportH - cy - r, 0, 0, 0, a);
            quad(cx - r, cy - 0.5f, r * 2, 1, 0, 0, 0, 0.9f * a);
            quad(cx - 0.5f, cy - r, 1, r * 2, 0, 0, 0, 0.9f * a);
        } else if (session.WeaponVisible()) {
            // Crosshair gap tracks the live spread cone.
            const float spreadPx =
                std::tan(DegToRad(session.SpreadDeg())) /
                std::tan(DegToRad(session.CurrentFovYDeg()) * 0.5f) *
                viewportH * 0.5f;
            const float gap = 4.0f + std::min(spreadPx, 90.0f);
            const float len = 9.0f;
            quad(cx - gap - len, cy - 1, len, 2, 1, 1, 1, 0.85f);
            quad(cx + gap, cy - 1, len, 2, 1, 1, 1, 0.85f);
            quad(cx - 1, cy - gap - len, 2, len, 1, 1, 1, 0.85f);
            quad(cx - 1, cy + gap, 2, len, 1, 1, 1, 0.85f);
            if (session.AdsBlend() > 0.5f ||
                session.CurrentWeapon().HasLaser())
                quad(cx - 1.5f, cy - 1.5f, 3, 3, 1, 0.15f, 0.1f, 0.95f);
        }
        // Hitmarker X.
        if (session.HitmarkerTimer() > 0.0f) {
            const float a = Clamp(session.HitmarkerTimer() / 0.12f, 0.0f, 1.0f);
            for (int sx = -1; sx <= 1; sx += 2)
                for (int sy = -1; sy <= 1; sy += 2)
                    for (int i = 0; i < 3; ++i)
                        quad(cx + sx * (7.0f + i * 3.0f) - 1.5f,
                             cy + sy * (7.0f + i * 3.0f) - 1.5f, 3, 3,
                             1, 0.55f, 0.1f, a);
        }
        // Floating damage numbers: projected at the hit point,
        // rising/fading per DamageNumber; headshot orange, kill
        // red and bigger, body hits white. Shadow pass first.
        for (const game::DamageNumber& number :
             session.DamageNumbers().Numbers()) {
            const float aspect =
                viewportH > 0 ? float(viewportW) / float(viewportH)
                              : 1.0f;
            game::ScreenMarker marker = game::ProjectWorldToScreen(
                number.position + number.Offset(),
                session.CameraEye(), session.CameraYawDeg(),
                session.CameraPitchDeg(), session.CurrentFovYDeg(),
                aspect, float(viewportW), float(viewportH));
            if (!marker.onScreen) continue;
            const std::string label = number.Text();
            const float distScale =
                Clamp(14.0f / std::max(marker.distance, 4.0f),
                      0.55f, 1.6f);
            const float px = 4.6f * number.Scale() * distScale;
            const float tw = float(label.size()) * 4.0f * px;
            const float a = number.Alpha();
            float r = 1.0f, g = 1.0f, b = 1.0f;
            if (number.kill) {
                const Color c = pal(palette.enemy, {1.0f, 0.25f, 0.18f, 1});
                r = c.r; g = c.g; b = c.b;
            } else if (number.headshot) {
                const Color c = pal(palette.danger, {1.0f, 0.62f, 0.10f, 1});
                r = c.r; g = c.g; b = c.b;
            }
            text(label, marker.x - tw * 0.5f + 2.0f,
                 marker.y + 2.0f, px, 0.0f, 0.0f, 0.0f, a * 0.75f);
            text(label, marker.x - tw * 0.5f, marker.y, px, r, g, b,
                 a);
        }
        // Shared top-centre stack: every top-centre panel/line
        // (training, campaign objective, horde/co-op, zone,
        // alive/kills, killfeed) allocates from this cursor so
        // they stack vertically instead of overlapping.
        float topCenterY = 14.0f;
        // Firing-range score panel (top-centre).
        if (session.TrainingActive()) {
            const std::string line = session.Training().HudLine();
            const float px = 3.4f;
            const float tw = float(line.size()) * 4.0f * px;
            quad(cx - tw * 0.5f - 14, topCenterY, tw + 28, 40, 0, 0, 0,
                 0.48f);
            quad(cx - tw * 0.5f - 14, topCenterY, tw + 28, 3, 0.95f,
                 0.50f, 0.08f, 0.95f);
            text(line, cx - tw * 0.5f, topCenterY + 12, px, 1.0f, 0.88f, 0.55f,
                 0.98f);
            topCenterY += 48.0f;
        }
        // Reload progress under the crosshair.
        if (weapon.Reloading()) {
            const float w = 170.0f;
            quad(cx - w * 0.5f, cy + 42, w, 5, 0, 0, 0, 0.5f);
            quad(cx - w * 0.5f, cy + 42, w * session.ReloadProgress01(), 5,
                 0.85f, 0.45f, 0.05f, 0.95f);
        }

        // Clock + weather (top-left): time of day, weather, wind.
        {
            const game::EnvironmentState& envState =
                session.Environment();
            const int hh = int(envState.timeOfDay) % 24;
            const int mm =
                int((envState.timeOfDay - int(envState.timeOfDay)) *
                    60.0f) %
                60;
            char envText[96];
            std::snprintf(envText, sizeof(envText),
                          "%02d:%02d %s  WIND %.0f M/S", hh, mm,
                          game::WeatherName(envState.weather),
                          double(envState.windSpeed));
            std::string envLine = envText;
            for (char& c : envLine)
                c = (char)std::toupper((unsigned char)c);
            quad(16, 14, (float)envLine.size() * 4.0f * 3.2f + 20,
                 34, 0, 0, 0, 0.40f);
            text(envLine, 26, 22, 3.2f, 0.85f, 0.90f, 1.0f, 0.95f);
        }
        // Editor panel (top-left under the clock).
        if (session.EditorActive()) {
            const game::Editor& editor = session.Editor();
            char line[224];
            std::snprintf(line, sizeof(line),
                          "EDITOR - %s  YAW %.0f  SCALE %.2f  %s",
                          editor.SelectedLabel().c_str(),
                          double(editor.ghostYawDeg),
                          double(editor.ghostScale),
                          editor.SnapLabel().c_str());
            const float panelW =
                std::min((float)viewportW - 32.0f, 860.0f);
            quad(16, 56, panelW, 142, 0, 0, 0, 0.55f);
            quad(16, 56, panelW, 3, 0.95f, 0.50f, 0.08f, 0.95f);
            text(line, 26, 66, 3.6f, 1.0f, 0.85f, 0.45f, 0.98f);
            text("WASD FLY - SPACE UP - CTRL DOWN - SHIFT FAST",
                 26, 92, 3.0f, 1, 1, 1, 0.9f);
            text("TAB KIND - Q/E VARIANT - LMB PLACE - SHIFT+LMB "
                 "BRUSH - RMB DELETE",
                 26, 112, 3.0f, 1, 1, 1, 0.9f);
            text("F PICK - G DUPLICATE - CTRL+Z/Y UNDO/REDO - "
                 "B SNAP - N ANGLE",
                 26, 132, 3.0f, 1, 1, 1, 0.9f);
            text("R ROTATE - Z/X SCALE - F5 SAVE - F9 LOAD - "
                 "SHIFT+DEL CLEAR - F1 EXIT",
                 26, 152, 3.0f, 1, 1, 1, 0.9f);
            if (!editor.status.empty())
                text(editor.status, 26, 172, 3.0f, 0.65f, 1.0f,
                     0.70f, 0.95f);
            // Centre dot = placement aim.
            quad(cx - 2, cy - 2, 4, 4, 0.95f, 0.50f, 0.08f, 0.95f);
        }


        // ---- story campaign HUD: objective panel (top-centre),
        // banner, projected marker, interact prompt -------------
        if (session.CampaignActive()) {
            const game::HudState hud = session.CampaignHud();
            const game::CampaignRun& run = session.Campaign();
            auto upper = [](std::string s) {
                for (char& c : s)
                    c = (char)std::toupper((unsigned char)c);
                return s;
            };
            auto centered = [&](const std::string& s, float y,
                                float px, float r, float g, float b,
                                float a) {
                float w = float(FoldForBitmapFont(s).size()) * 4.0f *
                          px;
                text(s, cx - w * 0.5f, y, px, r, g, b, a);
            };
            const float panelW =
                std::min(560.0f, float(viewportW) - 32.0f);
            const float panelX = cx - panelW * 0.5f;
            const float panelY = topCenterY;
            float panelH = 86.0f;
            if (!hud.optionalText.empty()) panelH += 20.0f;
            if (!hud.waveText.empty()) panelH += 20.0f;
            if (hud.escortHealthFrac >= 0.0f ||
                hud.defendHealthFrac >= 0.0f)
                panelH += 18.0f;
            quad(panelX, panelY, panelW, panelH, 0, 0, 0, 0.52f);
            quad(panelX, panelY, panelW, 3, 1.0f, 0.72f, 0.15f,
                 0.95f);
            centered(upper(run.def().title) + " - " +
                         upper(game::DifficultyName(
                             run.difficulty())) +
                         "  OBJECTIVE " +
                         std::to_string(run.objectiveIndex() + 1) +
                         "/" +
                         std::to_string(run.def().objectives.size()),
                     panelY + 8, 2.6f, 1.0f, 0.85f, 0.45f, 0.95f);
            std::string objectiveLine = upper(hud.objectiveTitle);
            if (!hud.objectiveText.empty())
                objectiveLine += "  " + hud.objectiveText;
            if (hud.timerSec >= 0.0f) {
                char tbuf[32];
                std::snprintf(tbuf, sizeof(tbuf), "  %d:%02d",
                              int(hud.timerSec) / 60,
                              int(hud.timerSec) % 60);
                objectiveLine += tbuf;
            }
            centered(objectiveLine, panelY + 30, 3.4f, 1, 1, 1,
                     0.98f);
            // Objective progress bar.
            quad(panelX + 16, panelY + 56, panelW - 32, 8, 0, 0, 0,
                 0.55f);
            quad(panelX + 16, panelY + 56,
                 (panelW - 32) *
                     Clamp(hud.objectiveFraction, 0.0f, 1.0f),
                 8, 1.0f, 0.72f, 0.15f, 0.95f);
            float lineY = panelY + 68.0f;
            if (hud.escortHealthFrac >= 0.0f ||
                hud.defendHealthFrac >= 0.0f) {
                const bool escort = hud.escortHealthFrac >= 0.0f;
                const float frac = Clamp(
                    escort ? hud.escortHealthFrac
                           : hud.defendHealthFrac,
                    0.0f, 1.0f);
                text(escort ? "ESCORT" : "DEFEND", panelX + 16,
                     lineY, 2.4f, 0.85f, 0.95f, 0.85f, 0.95f);
                quad(panelX + 92, lineY + 1, panelW - 124, 8, 0, 0,
                     0, 0.55f);
                quad(panelX + 92, lineY + 1,
                     (panelW - 124) * frac, 8,
                     frac > 0.35f ? 0.30f : 0.90f,
                     frac > 0.35f ? 0.85f : 0.25f, 0.30f, 0.95f);
                lineY += 18.0f;
            }
            if (!hud.waveText.empty()) {
                centered(upper(hud.waveText), lineY, 2.8f, 1.0f,
                         0.55f, 0.45f, 0.98f);
                lineY += 20.0f;
            }
            if (!hud.optionalText.empty())
                centered(upper(hud.optionalText), lineY, 2.6f,
                         0.75f, 0.85f, 1.0f, 0.92f);
            if (run.respawnsLeft() >= 0)
                text("RESPAWNS " +
                         std::to_string(run.respawnsLeft()),
                     panelX + 16, panelY + 8, 2.4f, 1.0f, 0.65f,
                     0.55f, 0.95f);
            topCenterY = panelY + panelH + 8.0f;
            // Banner (objective/wave/checkpoint/complete).
            const std::string banner = session.CampaignBanner();
            if (!banner.empty()) {
                const std::string b = upper(banner);
                float bw =
                    float(FoldForBitmapFont(b).size()) * 4.0f * 4.2f;
                quad(cx - bw * 0.5f - 18, cy - 150.0f, bw + 36, 44,
                     0, 0, 0, 0.45f);
                centered(b, cy - 140.0f, 4.2f, 1.0f, 0.85f, 0.45f,
                         0.98f);
            }
            // Projected objective marker (edge-clamped diamond).
            if (hud.hasMarker) {
                const Vec3 eye = session.CameraEye();
                const float aspect =
                    viewportH > 0
                        ? float(viewportW) / float(viewportH)
                        : 1.0f;
                game::ScreenMarker marker =
                    game::ProjectWorldToScreen(
                        hud.markerPos + Vec3{0, 0, 2.6f}, eye,
                        session.CameraYawDeg(),
                        session.CameraPitchDeg(),
                        session.CurrentFovYDeg(), aspect,
                        float(viewportW), float(viewportH));
                quad(marker.x - 3, marker.y - 12, 6, 6, 1.0f, 0.72f,
                     0.15f, 0.95f);
                quad(marker.x - 7, marker.y - 6, 14, 6, 1.0f, 0.72f,
                     0.15f, 0.95f);
                quad(marker.x - 11, marker.y, 22, 6, 1.0f, 0.72f,
                     0.15f, 0.95f);
                quad(marker.x - 7, marker.y + 6, 14, 6, 1.0f, 0.72f,
                     0.15f, 0.95f);
                quad(marker.x - 3, marker.y + 12, 6, 6, 1.0f, 0.72f,
                     0.15f, 0.95f);
                char label[64];
                std::snprintf(label, sizeof(label), "%.0fM",
                              double(marker.distance));
                float lw = float(std::strlen(label)) * 4.0f * 2.6f;
                quad(marker.x - lw * 0.5f - 5, marker.y + 20,
                     lw + 10, 19, 0, 0, 0, 0.45f);
                text(label, marker.x - lw * 0.5f, marker.y + 23,
                     2.6f, 1.0f, 0.85f, 0.45f, 0.98f);
            }
            if (session.CampaignInteractPrompt())
                centered("HOLD E - " + upper(hud.objectiveTitle),
                         cy + 52.0f, 3.2f, 1.0f, 0.85f, 0.45f,
                         0.98f);
        }

        // ---- horde / co-op HUD: wave+shop or shared objective
        // panel (top-centre) + banner. Host run and joiner mirror
        // render the same lines (MapSession::HordeHudLines /
        // CoopHudLines); co-op host also gets the campaign panel
        // above, so only the mirror panel shows here for co-op.
        {
            std::vector<std::string> modeLines;
            std::string modeBanner;
            if (session.HordeActive() || session.HordeMirrorActive()) {
                modeLines = session.HordeHudLines();
                modeBanner = session.HordeActive()
                                 ? session.HordeBanner()
                                 : session.HordeMirror().banner;
            } else if (session.CoopMirrorActive() &&
                       !session.CampaignActive()) {
                modeLines = session.CoopHudLines();
                modeBanner = session.CoopMirror().banner;
            }
            if (!modeLines.empty()) {
                const float panelW =
                    std::min(620.0f, float(viewportW) - 32.0f);
                const float panelX = cx - panelW * 0.5f;
                const float panelY = topCenterY;
                const float lineH = 19.0f;
                const float panelH =
                    16.0f + lineH * float(modeLines.size());
                quad(panelX, panelY, panelW, panelH, 0, 0, 0, 0.52f);
                quad(panelX, panelY, panelW, 3, 0.95f, 0.35f, 0.20f,
                     0.95f);
                float lineY = panelY + 8.0f;
                for (size_t i = 0; i < modeLines.size(); ++i) {
                    std::string line = modeLines[i];
                    for (char& c : line)
                        c = (char)std::toupper((unsigned char)c);
                    const bool selected =
                        line.rfind("> ", 0) == 0;
                    text(line, panelX + 14, lineY,
                         i == 0 ? 3.2f : 2.6f,
                         selected ? 1.0f : 1.0f,
                         selected ? 0.85f : 1.0f,
                         selected ? 0.45f : 1.0f, 0.97f);
                    lineY += lineH;
                }
                topCenterY = panelY + panelH + 8.0f;
            }
            if (!modeBanner.empty()) {
                std::string b = modeBanner;
                for (char& c : b)
                    c = (char)std::toupper((unsigned char)c);
                float bw =
                    float(FoldForBitmapFont(b).size()) * 4.0f * 4.2f;
                quad(cx - bw * 0.5f - 18, cy - 150.0f, bw + 36, 44,
                     0, 0, 0, 0.45f);
                text(b, cx - bw * 0.5f, cy - 140.0f, 4.2f, 1.0f,
                     0.85f, 0.45f, 0.98f);
            }
        }

        // ---- squad HUD: party panel (left), nameplates, ping and
        // downed markers, mic meter -------------------------------
        {
            const std::vector<game::SquadHudRow> rows =
                session.SquadHudRows();
            const float panelX = 16.0f;
            float panelY = session.EditorActive() ? 208.0f : 56.0f;
            const float rowW = 252.0f, rowH = 36.0f;
            if (rows.size() > 1 || session.VoiceTransmitting()) {
                quad(panelX - 4, panelY - 22, rowW + 8,
                     rows.size() * (rowH + 4.0f) + 52.0f, 0, 0, 0,
                     0.38f);
                text(session.Loc().Get(StringId::Squad), panelX + 2,
                     panelY - 18, 2.6f, 1.0f,
                     0.85f, 0.45f, 0.95f);
                text("MMB PING - V TALK", panelX + 92, panelY - 18,
                     2.2f, 0.75f, 0.80f, 0.85f, 0.85f);
            }
            for (const game::SquadHudRow& row : rows) {
                const bool dead =
                    row.state == game::MemberState::Dead;
                const bool downed =
                    row.state == game::MemberState::Downed;
                quad(panelX, panelY, rowW, rowH, 0, 0, 0,
                     dead ? 0.30f : 0.48f);
                // Slot chip + number.
                quad(panelX, panelY, 26, rowH, row.color.r,
                     row.color.g, row.color.b, dead ? 0.35f : 0.95f);
                text(std::to_string(row.slot + 1), panelX + 8,
                     panelY + 9, 3.4f, 0.05f, 0.05f, 0.05f, 1.0f);
                std::string name = row.name;
                if (name.size() > 12) name.resize(12);
                if (row.isLocal) name += " (YOU)";
                const float nameA = dead ? 0.45f : 0.97f;
                text(name, panelX + 34, panelY + 4, 2.7f,
                     downed ? 1.0f : 1.0f, downed ? 0.45f : 1.0f,
                     downed ? 0.40f : 1.0f, nameA);
                // Distance / state at the right edge.
                std::string distText;
                if (dead) distText = "DEAD";
                else if (downed)
                    distText = session.Loc().Get(StringId::Downed);
                else if (!row.connected) distText = "LEFT";
                else if (row.isLocal)
                    distText = row.kind == game::MemberKind::Lan
                                   ? "LAN"
                                   : "";
                else {
                    char distBuf[32];
                    std::snprintf(distBuf, sizeof(distBuf), "%.0fM",
                                  double(row.distance));
                    distText = distBuf;
                }
                const float distW =
                    float(FoldForBitmapFont(distText).size()) * 4.0f *
                    2.4f;
                text(distText, panelX + rowW - distW - 8,
                     panelY + 5, 2.4f, downed ? 1.0f : 0.80f,
                     downed ? 0.35f : 0.88f, downed ? 0.30f : 0.95f,
                     nameA);
                // Health bar (bleedout bar while downed) + armor.
                const float barX = panelX + 34;
                const float barW2 = rowW - 46.0f;
                quad(barX, panelY + 21, barW2, 7, 0, 0, 0, 0.55f);
                const float frac =
                    downed ? row.bleedout01 : row.health01;
                const float pulse =
                    downed ? 0.65f + 0.35f * std::sin(
                                         timeSeconds * 6.0f)
                           : 1.0f;
                quad(barX, panelY + 21, barW2 * frac, 7,
                     downed ? 1.0f
                            : (frac > 0.5f ? 0.45f : frac > 0.25f
                                                          ? 0.95f
                                                          : 0.95f),
                     downed ? 0.22f * pulse
                            : (frac > 0.5f ? 0.85f : frac > 0.25f
                                                          ? 0.75f
                                                          : 0.30f),
                     0.25f, dead ? 0.3f : 0.95f);
                if (row.armor01 > 0.01f && !dead)
                    quad(barX, panelY + 29, barW2 * row.armor01, 3,
                         0.30f, 0.55f, 0.95f, 0.9f);
                // Speaking indicator: green dot + level ticks.
                if (row.speaking) {
                    quad(panelX + rowW - 18, panelY + 20, 8, 8, 0.35f,
                         1.0f, 0.45f, 0.98f);
                    const int ticks =
                        int(Clamp(row.voiceLevel, 0.0f, 1.0f) * 4.0f +
                            0.5f);
                    for (int i = 0; i < ticks; ++i)
                        quad(panelX + rowW - 34.0f + i * 4.0f,
                             panelY + 26.0f - i * 2.0f, 3,
                             3.0f + i * 2.0f, 0.35f, 1.0f, 0.45f,
                             0.9f);
                }
                panelY += rowH + 4.0f;
            }
            // Mic level meter (push-to-talk V).
            {
                const bool tx = session.VoiceTransmitting();
                const float level = session.VoiceLevel01();
                const float peak = session.Voice().LocalPeak01();
                text(tx ? "MIC LIVE" : "MIC [V]", panelX + 2,
                     panelY + 2, 2.4f, tx ? 0.45f : 0.75f,
                     tx ? 1.0f : 0.80f, tx ? 0.50f : 0.85f, 0.95f);
                const float meterX = panelX + 92.0f;
                const float meterW = 130.0f;
                quad(meterX, panelY + 3, meterW, 9, 0, 0, 0, 0.55f);
                quad(meterX, panelY + 3, meterW * level, 9,
                     level > 0.85f ? 1.0f : 0.40f,
                     level > 0.85f ? 0.35f : 0.95f, 0.40f, 0.95f);
                if (peak > 0.01f)
                    quad(meterX + meterW * peak - 1.0f, panelY + 1,
                         2, 13, 1, 1, 1, 0.9f);
                if (tx)
                    quad(panelX - 4, panelY - 2, rowW + 8, 2, 0.40f,
                         1.0f, 0.50f, 0.9f);
            }

            // World markers projected to screen: squad nameplates,
            // downed teammates (edge-clamped), pings.
            const Vec3 eye = session.CameraEye();
            const float aspect =
                viewportH > 0 ? float(viewportW) / float(viewportH)
                              : 1.0f;
            auto project = [&](Vec3 world) {
                return game::ProjectWorldToScreen(
                    world, eye, session.CameraYawDeg(),
                    session.CameraPitchDeg(),
                    session.CurrentFovYDeg(), aspect,
                    float(viewportW), float(viewportH));
            };
            for (const game::SquadMember& m :
                 session.Squad().Members()) {
                if (m.id == session.LocalSquadId() || m.Dead())
                    continue;
                game::ScreenMarker marker =
                    project(m.position + Vec3{0, 0, 2.15f});
                if (m.Downed()) {
                    // Red cross + name + distance, always visible.
                    const float a =
                        0.70f + 0.30f * std::sin(timeSeconds * 6.0f);
                    quad(marker.x - 3, marker.y - 11, 6, 22, 1.0f,
                         0.25f, 0.20f, a);
                    quad(marker.x - 11, marker.y - 3, 22, 6, 1.0f,
                         0.25f, 0.20f, a);
                    char label[64];
                    std::snprintf(label, sizeof(label), "%s %.0fM",
                                  m.name.c_str(),
                                  double(marker.distance));
                    const float lw =
                        float(std::strlen(label)) * 4.0f * 2.6f;
                    quad(marker.x - lw * 0.5f - 5, marker.y + 13,
                         lw + 10, 20, 0, 0, 0, 0.5f);
                    text(label, marker.x - lw * 0.5f, marker.y + 17,
                         2.6f, 1.0f, 0.55f, 0.50f, 0.98f);
                } else if (marker.onScreen &&
                           marker.distance < 80.0f) {
                    // Nameplate: name + health bar in slot colour.
                    Color c = game::SquadSlotColor(m.slot);
                    const float lw =
                        float(m.name.size()) * 4.0f * 2.4f;
                    quad(marker.x - lw * 0.5f - 4, marker.y - 22,
                         lw + 8, 18, 0, 0, 0, 0.38f);
                    text(m.name, marker.x - lw * 0.5f,
                         marker.y - 19, 2.4f, c.r, c.g, c.b, 0.97f);
                    const float bw = 56.0f;
                    quad(marker.x - bw * 0.5f, marker.y - 3, bw, 5,
                         0, 0, 0, 0.55f);
                    quad(marker.x - bw * 0.5f, marker.y - 3,
                         bw * m.Health01(), 5, c.r, c.g, c.b, 0.95f);
                    if (m.speaking)
                        quad(marker.x + lw * 0.5f + 7, marker.y - 18,
                             7, 7, 0.35f, 1.0f, 0.45f, 0.98f);
                }
            }
            for (const game::SquadPing& ping : session.SquadPings()) {
                game::ScreenMarker marker =
                    project(ping.position + Vec3{0, 0, 1.1f});
                Color c = game::PingKindColor(ping.kind, ping.slot);
                const float fade =
                    Clamp(ping.Remaining01() * 4.0f, 0.3f, 1.0f);
                // Diamond (stacked quads).
                quad(marker.x - 3, marker.y - 12, 6, 6, c.r, c.g,
                     c.b, fade);
                quad(marker.x - 7, marker.y - 6, 14, 6, c.r, c.g,
                     c.b, fade);
                quad(marker.x - 11, marker.y, 22, 6, c.r, c.g, c.b,
                     fade);
                quad(marker.x - 7, marker.y + 6, 14, 6, c.r, c.g,
                     c.b, fade);
                quad(marker.x - 3, marker.y + 12, 6, 6, c.r, c.g,
                     c.b, fade);
                quad(marker.x - 2, marker.y - 2, 4, 4, 1, 1, 1,
                     fade);
                char label[64];
                std::snprintf(label, sizeof(label), "%s %s %.0fM",
                              std::to_string(ping.slot + 1).c_str(),
                              game::PingKindLabel(ping.kind),
                              double(marker.distance));
                const float lw =
                    float(std::strlen(label)) * 4.0f * 2.5f;
                quad(marker.x - lw * 0.5f - 5, marker.y + 20,
                     lw + 10, 19, 0, 0, 0, 0.45f * fade);
                text(label, marker.x - lw * 0.5f, marker.y + 23,
                     2.5f, c.r, c.g, c.b, fade);
            }
        }

        // Health + stamina (bottom-left).
        const float health = Clamp(session.player.s.health /
                                       session.player.cfg.maxHealth,
                                   0.0f, 1.0f);
        const float stamina = Clamp(session.player.s.stamina /
                                        session.player.cfg.staminaMax,
                                    0.0f, 1.0f);
        const float barW = std::min(320.0f, viewportW * 0.25f);
        quad(24, viewportH - 48.0f, barW, 12, 0, 0, 0, 0.45f);
        {
            const bool low = health < 0.30f && session.player.s.alive;
            const Color hc = low ? pal(palette.danger,
                                       {0.85f, 0.45f, 0.05f, 0.95f})
                                 : Color{0.85f, 0.45f, 0.05f, 0.95f};
            quad(24, viewportH - 48.0f, barW * health, 12, hc.r, hc.g,
                 hc.b, 0.95f); // PUBG orange, danger hue when low
            if (low)
                text(session.Loc().Get(StringId::LowHealth), 24,
                     viewportH - 68.0f, 2.6f, hc.r, hc.g, hc.b, 0.98f);
        }
        quad(24, viewportH - 30.0f, barW * stamina, 6,
             0.9f, 0.9f, 0.9f, 0.8f);
        // Vest + helmet durability bars above health, level pips
        // beside each (blue vest, teal helmet; red when broken).
        {
            const game::ArmorSet& gear = session.PlayerGear();
            const game::GearPiece* pieces[2] = {&gear.vest, &gear.helmet};
            const char* tags[2] = {"VEST", "HELM"};
            for (int i = 0; i < 2; ++i) {
                const game::GearPiece& piece = *pieces[i];
                if (!piece.Worn()) continue;
                float gy = viewportH - 64.0f - float(i) * 16.0f;
                float frac = piece.Durability01();
                bool broken = piece.durability <= 0.0f;
                text(tags[i], 24, gy - 2, 2.2f, 0.75f, 0.85f, 1.0f,
                     0.9f);
                float gx = 24.0f + 5.0f * 4.0f * 2.2f;
                float gw = barW - 5.0f * 4.0f * 2.2f;
                quad(gx, gy, gw, 8, 0, 0, 0, 0.45f);
                quad(gx, gy, gw * frac, 8, broken ? 0.9f : 0.30f,
                     broken ? 0.20f : (i == 0 ? 0.55f : 0.75f),
                     broken ? 0.15f : 0.95f, 0.95f);
                for (int lv = 0; lv < piece.level; ++lv)
                    quad(gx + gw + 6 + float(lv) * 9.0f, gy, 6, 8,
                         0.95f, 0.75f, 0.25f, 0.95f);
                if (broken)
                    text("BROKEN", gx + 6, gy - 2, 2.2f, 1.0f, 0.35f,
                         0.30f, 0.95f);
            }
        }
        // Boost meter (energy drink) under stamina.
        if (session.BoostPoints() > 0.5f) {
            quad(24, viewportH - 18.0f, barW, 5, 0, 0, 0, 0.45f);
            quad(24, viewportH - 18.0f, barW * session.Boost01(), 5,
                 0.20f, 0.75f, 1.0f, 0.95f);
        }
        // Consumable counts (bottom-left, above gear): key 4
        // throwables with the selected kind lit, key 5/6 heals.
        if (session.player.s.alive && !session.Driving() &&
            !session.Boating() && !session.Flying()) {
            const game::ConsumableInventory& bag = session.Consumables();
            float panelY = viewportH - 148.0f;
            std::string throwLine = "[4]";
            for (int i = 0; i < int(game::ThrowableKind::Count); ++i) {
                auto kind = game::ThrowableKind(i);
                throwLine += " " +
                    std::string(game::ThrowableDefFor(kind).shortName) +
                    " X" + std::to_string(bag.ThrowableCount(kind));
            }
            float tw = float(throwLine.size()) * 4.0f * 2.5f;
            quad(20, panelY - 5, tw + 16, 24, 0, 0, 0,
                 session.ThrowableMode() ? 0.62f : 0.38f);
            if (session.ThrowableMode())
                quad(20, panelY - 5, tw + 16, 3, 0.85f, 0.45f, 0.05f,
                     1.0f);
            text(throwLine, 28, panelY, 2.5f,
                 session.ThrowableMode() ? 1.0f : 0.80f,
                 session.ThrowableMode() ? 0.85f : 0.80f,
                 session.ThrowableMode() ? 0.50f : 0.80f, 0.95f);
            std::string healLine =
                "[5] BANDAGE X" +
                std::to_string(bag.HealCount(game::HealKind::Bandage)) +
                " MEDKIT X" +
                std::to_string(bag.HealCount(game::HealKind::Medkit)) +
                "  [6] DRINK X" +
                std::to_string(
                    bag.HealCount(game::HealKind::EnergyDrink)) +
                "  [7] REPAIR X" +
                std::to_string(bag.RepairKitCount());
            float hw = float(healLine.size()) * 4.0f * 2.5f;
            quad(20, panelY + 23, hw + 16, 24, 0, 0, 0,
                 session.UsingConsumable() ? 0.62f : 0.38f);
            if (session.UsingConsumable())
                quad(20, panelY + 23, hw + 16, 3, 0.45f, 1.0f, 0.55f,
                     1.0f);
            text(healLine, 28, panelY + 28, 2.5f, 0.85f, 0.95f, 0.85f,
                 0.95f);
        }
        // Heal/drink channel progress (centre, under crosshair).
        if (session.UsingConsumable()) {
            const float bw = 280.0f;
            std::string label =
                std::string(game::HealName(session.UsingKind())) +
                " " +
                std::to_string(int(std::ceil(session.UseRemaining()))) +
                "S";
            float lw = float(label.size()) * 4.0f * 3.2f;
            text(label, cx - lw * 0.5f, cy + 52.0f, 3.2f, 0.75f, 1.0f,
                 0.75f, 0.98f);
            quad(cx - bw * 0.5f, cy + 74.0f, bw, 9, 0, 0, 0, 0.55f);
            quad(cx - bw * 0.5f, cy + 74.0f,
                 bw * session.UseProgress01(), 9, 0.45f, 1.0f, 0.55f,
                 0.98f);
        }
        // Repair channel progress (centre, under crosshair).
        if (session.Repairing()) {
            const float bw = 280.0f;
            std::string label = "REPAIRING VEHICLE";
            float lw = float(label.size()) * 4.0f * 3.2f;
            text(label, cx - lw * 0.5f, cy + 52.0f, 3.2f, 1.0f,
                 0.80f, 0.40f, 0.98f);
            quad(cx - bw * 0.5f, cy + 74.0f, bw, 9, 0, 0, 0, 0.55f);
            quad(cx - bw * 0.5f, cy + 74.0f,
                 bw * session.RepairProgress01(), 9, 0.95f, 0.65f,
                 0.15f, 0.98f);
        }
        // Throw charge + cook warning (centre).
        if (session.ThrowableMode()) {
            const float bw = 240.0f;
            std::string label =
                std::string(game::ThrowableName(
                    session.SelectedThrowable())) +
                " - HOLD LMB THROW / RMB TOSS";
            float lw = float(label.size()) * 4.0f * 3.0f;
            text(label, cx - lw * 0.5f, cy + 52.0f, 3.0f, 1.0f, 0.85f,
                 0.50f, 0.98f);
            quad(cx - bw * 0.5f, cy + 72.0f, bw, 8, 0, 0, 0, 0.55f);
            quad(cx - bw * 0.5f, cy + 72.0f,
                 bw * session.ThrowCharge01(), 8, 0.95f, 0.60f, 0.10f,
                 0.98f);
            if (session.ThrowCookSec() > 0.05f) {
                float fuse = game::ThrowableDefFor(
                                 session.SelectedThrowable())
                                 .fuseSec;
                float left = Clamp(1.0f - session.ThrowCookSec() / fuse,
                                   0.0f, 1.0f);
                quad(cx - bw * 0.5f, cy + 84.0f, bw, 6, 0, 0, 0, 0.55f);
                quad(cx - bw * 0.5f, cy + 84.0f, bw * left, 6, 1.0f,
                     0.20f, 0.15f, 0.98f);
                if (left < 0.35f)
                    text("THROW IT!", cx - 52.0f, cy + 96.0f, 3.4f,
                         1.0f, 0.30f, 0.25f, 1.0f);
            }
        }
        // Flash blind (white wash) + smoke immersion (grey wash).
        if (session.PlayerBlind01() > 0.01f)
            quad(0, 0, float(viewportW), float(viewportH), 1.0f, 1.0f,
                 0.97f, session.PlayerBlind01() * 0.96f);
        else if (session.PlayerSmokeDensity01() > 0.05f)
            quad(0, 0, float(viewportW), float(viewportH), 0.72f, 0.74f,
                 0.76f, session.PlayerSmokeDensity01() * 0.55f);

        // Oxygen bar above health while swimming / refilling.
        if (session.Swimming() || session.Swim().Oxygen01() < 0.999f) {
            float o2 = session.Swim().Oxygen01();
            quad(24, viewportH - 82.0f, barW, 8, 0, 0, 0, 0.45f);
            quad(24, viewportH - 82.0f, barW * o2, 8,
                 o2 < 0.3f ? 0.95f : 0.35f, o2 < 0.3f ? 0.25f : 0.75f,
                 0.95f, 0.95f);
            text("O2", 24, viewportH - 98.0f, 2.4f, 0.7f, 0.9f, 1.0f,
                 0.95f);
        }

        // Driving/flying speedo + hull health (bottom-right).
        if (session.Driving() || session.Boating() ||
            session.Flying()) {
            const float speedKmh = session.Flying()
                ? session.FlyingAircraft()->SpeedKmh()
                : session.Boating()
                      ? session.DrivingBoat()->SpeedKmh()
                      : session.DrivingVehicle()->SpeedKmh();
            char speedText[32];
            std::snprintf(speedText, sizeof(speedText), "%.0f KM/H",
                          (double)speedKmh);
            const float spx = 6.0f;
            const float sw = (float)std::strlen(speedText) * 4.0f * spx;
            quad(viewportW - 28.0f - sw - 12, viewportH - 92.0f,
                 sw + 24, 5.0f * spx + 20, 0, 0, 0, 0.40f);
            text(speedText, viewportW - 28.0f - sw, viewportH - 82.0f,
                 spx, 1, 1, 1, 0.95f);
            float frac;
            game::VehicleDamageState dmgState;
            if (session.Flying()) {
                const game::Aircraft* a = session.FlyingAircraft();
                frac = Clamp(a->health / a->cfg.maxHealth, 0.0f, 1.0f);
                dmgState = a->damage.state;
                char altText[48];
                std::snprintf(altText, sizeof(altText),
                              "ALT %.0f M  %s",
                              (double)a->altitudeAgl,
                              game::VehicleDamageStateName(dmgState));
                text(altText, viewportW - 28.0f - sw,
                     viewportH - 118.0f, 2.8f,
                     dmgState >= game::VehicleDamageState::HeavySmoke
                         ? 1.0f
                         : 0.85f,
                     dmgState >= game::VehicleDamageState::HeavySmoke
                         ? 0.35f
                         : 0.90f,
                     0.30f, 0.95f);
            } else if (session.Boating()) {
                frac = Clamp(session.DrivingBoat()->health /
                                 session.DrivingBoat()->cfg.maxHealth,
                             0.0f, 1.0f);
                dmgState = session.DrivingBoat()->damage.state;
            } else {
                frac = Clamp(session.DrivingVehicle()->health /
                                 session.DrivingVehicle()->cfg.maxHealth,
                             0.0f, 1.0f);
                dmgState = session.DrivingVehicle()->damage.state;
            }
            if (!session.Flying() &&
                dmgState >= game::VehicleDamageState::LightSmoke)
                text(game::VehicleDamageStateName(dmgState),
                     viewportW - 28.0f - sw, viewportH - 118.0f, 2.8f,
                     1.0f, 0.45f, 0.25f, 0.95f);
            const Color hc =
                game::VehicleDamage::HealthColor(frac, 1.0f);
            quad(viewportW - 28.0f - sw, viewportH - 40.0f, sw, 9,
                 0, 0, 0, 0.45f);
            quad(viewportW - 28.0f - sw, viewportH - 40.0f, sw * frac,
                 9, hc.r, hc.g, hc.b, 0.95f);
        }
        // Ammo (bottom-right): mag/reserve digits, mag pips, slots.
        if (session.WeaponVisible()) {
        const bool empty = weapon.mag <= 0;
        const float ar = empty ? 1.0f : 1.0f;
        const float ag = empty ? 0.25f : 1.0f;
        const float ab = empty ? 0.2f : 1.0f;
        const std::string ammoText = session.Loc().Format(
            StringId::Ammo, std::to_string(weapon.mag),
            std::to_string(weapon.reserve));
        // Safe margins: keep the whole ammo block inside the
        // viewport at any resolution (36 right, 44 bottom).
        const float safeR = 36.0f, safeB = 44.0f;
        const float px = Clamp(viewportH / 180.0f, 3.2f, 5.0f);
        const float textW =
            (float)FoldForBitmapFont(ammoText).size() * 4.0f * px;
        const float ammoX = viewportW - safeR - textW;
        const float ammoY = viewportH - safeB - 5.0f * px;
        quad(ammoX - 10, ammoY - 8, textW + 20, 5.0f * px + 16,
             0, 0, 0, 0.40f);
        text(ammoText, ammoX, ammoY, px, ar, ag, ab, 0.95f);
        // Mag pips above the counter (filled = rounds left).
        const int cap = weapon.MagCapacity();
        const float pipGap = 2.0f;
        const float pipW = cap > 0
            ? std::min(5.0f, std::max(2.0f, 320.0f / float(cap) - pipGap))
            : 5.0f;
        const float pipsW = cap * (pipW + pipGap) - pipGap;
        const float pipX = viewportW - safeR - pipsW;
        const float pipY = ammoY - 26.0f;
        for (int i = 0; i < cap; ++i) {
            const bool filled = i < weapon.mag;
            quad(pipX + i * (pipW + pipGap), pipY, pipW, 12,
                 filled ? 0.95f : 0.25f, filled ? 0.80f : 0.25f,
                 filled ? 0.35f : 0.25f, filled ? 0.95f : 0.55f);
        }
        // Fire-mode pips (auto 3 / burst 2 / semi+bolt 1) + slots.
        const int modePips = weapon.mode == game::FireMode::Auto ? 3
                           : weapon.mode == game::FireMode::Burst ? 2
                                                                  : 1;
        for (int i = 0; i < modePips; ++i)
            quad(pipX + i * 9.0f, pipY - 14.0f, 6, 6,
                 0.85f, 0.45f, 0.05f, 0.95f);
        {
            // Slot boxes sized to their text, right-aligned.
            float slotX = viewportW - safeR;
            for (int slot = kWeaponSlots - 1; slot >= 0; --slot) {
            const std::string slotText =
                std::to_string(slot + 1) + " " +
                session.WeaponAt(slot).def->name;
            const float slotW =
                float(FoldForBitmapFont(slotText).size()) * 4.0f * 2.6f + 14.0f;
            slotX -= slotW;
            const float sx = slotX;
            slotX -= 6.0f;
            const float sy = pipY - 52.0f;
            const bool active = slot == session.WeaponIndex();
            quad(sx, sy, slotW, 30, 0, 0, 0, active ? 0.65f : 0.35f);
            if (active) {
                quad(sx, sy, slotW, 3, 0.85f, 0.45f, 0.05f, 1.0f);
                quad(sx, sy + 27, slotW, 3, 0.85f, 0.45f, 0.05f, 1.0f);
            }
            text(slotText, sx + 7, sy + 7, 2.6f,
                 active ? 1.0f : 0.55f, active ? 0.85f : 0.55f,
                 active ? 0.5f : 0.55f, 0.95f);
            }
        }
        // Held gun attachments line (optic / muzzle / extras).
        {
            std::string line = weapon.def->name;
            for (size_t i = 0; i < size_t(game::AttachSlot::Count); ++i)
                if (const game::AttachmentDef* a =
                        weapon.Attachment(game::AttachSlot(i)))
                    line += " + " + a->name;
            const float lw = (float)line.size() * 4.0f * 2.4f;
            quad(viewportW - safeR - lw - 12, pipY - 82.0f, lw + 16, 24,
                 0, 0, 0, 0.35f);
            text(line, viewportW - safeR - lw - 4, pipY - 76.0f, 2.4f,
                 0.75f, 0.90f, 1.0f, 0.9f);
        }
        } // WeaponVisible

        // ---- battle royale HUD --------------------------------------
        {
            auto centeredText = [&](const std::string& s, float y, float px,
                                    float r, float g, float b, float a) {
                float w =
                    (float)FoldForBitmapFont(s).size() * 4.0f * px;
                quad(cx - w * 0.5f - 8, y - 6, w + 16, 5.0f * px + 12,
                     0, 0, 0, 0.40f);
                text(s, cx - w * 0.5f, y, px, r, g, b, a);
            };
            const game::ZoneState& zone = session.Match().zone.s;
            float hudTopY = topCenterY + 4.0f;
            if (session.ModeActive()) {
                // Arcade HUD: score/objective/clock lines from
                // the mode state machine (game/modes.h).
                for (const std::string& line :
                     session.ModeHudLines()) {
                    centeredText(line, hudTopY, 3.4f, 1.0f, 0.85f,
                                 0.45f, 0.98f);
                    hudTopY += 34.0f;
                }
            } else if (session.match.zoneEnabled) {
                int t = std::max(0, (int)std::ceil(zone.timer));
                char clock[16];
                std::snprintf(clock, sizeof(clock), "%d:%02d", t / 60,
                              t % 60);
                const std::string line =
                    session.Loc().Get(zone.shrinking
                                          ? StringId::ZoneShrinking
                                          : StringId::GetToZone) +
                    " " + clock;
                const Color zc =
                    pal(palette.zone, {0.55f, 0.80f, 1.0f, 0.95f});
                centeredText(line, hudTopY, 3.4f, zc.r, zc.g, zc.b, 0.95f);
                hudTopY += 34.0f;
            }
            if (!session.ModeActive()) {
                const std::string line =
                    session.Loc().Format(
                        StringId::AliveCount,
                        std::to_string(session.PlayersAlive())) +
                    "  " +
                    session.Loc().Format(
                        StringId::KillCount,
                        std::to_string(session.Kills()));
                centeredText(line, hudTopY, 3.4f, 1, 1, 1, 0.95f);
                hudTopY += 34.0f;
            }
            // Empty mag: localized reload prompt naming the
            // player's actual (remapped) reload binding.
            if (session.WeaponVisible() && weapon.mag <= 0 &&
                weapon.reserve > 0 && session.player.s.alive)
                centeredText(
                    session.Loc().Format(
                        StringId::ReloadPrompt,
                        session.a11y.ActionKeyLabel("reload")),
                    cy + 44.0f, 3.4f, 1.0f, 0.85f, 0.45f, 0.98f);
            else if (session.ReloadProgress01() > 0.0f &&
                     session.ReloadProgress01() < 1.0f)
                centeredText(session.Loc().Get(StringId::Reloading),
                             cy + 44.0f, 3.2f, 1, 1, 1, 0.90f);
            if (!session.KillFeed().empty())
                centeredText(session.KillFeed(), hudTopY + 2.0f, 3.2f,
                             1.0f, 0.75f, 0.35f, 0.95f);
            if (session.PlayerOutsideZone() && session.player.s.alive) {
                // Danger edge vignette + warning (palette hue when
                // a colorblind mode is on, red otherwise).
                const float a = 0.35f + 0.20f * std::sin(timeSeconds * 6.0f);
                const Color dc =
                    pal(palette.danger, {0.8f, 0.05f, 0.05f, 1});
                quad(0, 0, (float)viewportW, 26, dc.r, dc.g, dc.b, a);
                quad(0, viewportH - 26.0f, (float)viewportW, 26,
                     dc.r, dc.g, dc.b, a);
                quad(0, 0, 26, (float)viewportH, dc.r, dc.g, dc.b, a);
                quad(viewportW - 26.0f, 0, 26, (float)viewportH,
                     dc.r, dc.g, dc.b, a);
                centeredText(session.Loc().Get(StringId::GetToZone),
                             std::max(120.0f, hudTopY + 8.0f), 3.6f, dc.r, dc.g, dc.b, 0.98f);
            }
            // Vehicle / drop prompt (F drive, jump, deploy...).
            if (!session.VehiclePrompt().empty())
                centeredText(session.VehiclePrompt(),
                             viewportH - 196.0f, 3.8f, 1.0f, 0.85f,
                             0.45f, 0.98f);
            // Downed: bleedout clock + who is reviving.
            if (session.PlayerDowned()) {
                const float a =
                    0.30f + 0.18f * std::sin(timeSeconds * 5.0f);
                quad(0, 0, (float)viewportW, 30, 0.85f, 0.08f,
                     0.05f, a);
                quad(0, viewportH - 30.0f, (float)viewportW, 30,
                     0.85f, 0.08f, 0.05f, a);
                std::string downText;
                if (session.Squad().ReviveActive() &&
                    session.Squad().ReviveTargetId() ==
                        session.LocalSquadId())
                    downText = "BEING REVIVED - HOLD ON";
                else
                    downText =
                        session.Loc().Get(StringId::Downed) + " - " +
                        std::to_string(int(std::ceil(
                            session.PlayerBleedoutRemaining()))) +
                        "S";
                centeredText(downText, cy + 92.0f, 4.2f, 1.0f,
                             0.45f, 0.40f, 0.98f);
                const float bw = 300.0f;
                const float frac = Clamp(
                    session.PlayerBleedoutRemaining() /
                        session.Squad().cfg.bleedoutSec,
                    0.0f, 1.0f);
                quad(cx - bw * 0.5f, cy + 126.0f, bw, 9, 0, 0, 0,
                     0.55f);
                quad(cx - bw * 0.5f, cy + 126.0f, bw * frac, 9,
                     1.0f, 0.25f, 0.20f, 0.95f);
            }
            // Revive prompt / channel progress.
            if (const game::SquadMember* target =
                    session.RevivePromptTarget()) {
                if (session.RevivingTeammate()) {
                    char reviveText[96];
                    std::snprintf(reviveText, sizeof(reviveText),
                                  "REVIVING %s", target->name.c_str());
                    centeredText(reviveText, cy + 58.0f, 3.8f, 0.55f,
                                 1.0f, 0.65f, 0.98f);
                    const float bw = 260.0f;
                    quad(cx - bw * 0.5f, cy + 88.0f, bw, 9, 0, 0, 0,
                         0.55f);
                    quad(cx - bw * 0.5f, cy + 88.0f,
                         bw * session.ReviveProgress01(), 9, 0.45f,
                         1.0f, 0.55f, 0.98f);
                } else {
                    const std::string reviveText =
                        session.Loc().Format(
                            StringId::RevivePrompt,
                            session.a11y.ActionKeyLabel("interact")) +
                        " " + target->name;
                    const Color tc = pal(palette.teammate,
                                         {0.55f, 1.0f, 0.65f, 0.98f});
                    centeredText(reviveText, cy + 58.0f, 3.8f, tc.r,
                                 tc.g, tc.b, 0.98f);
                }
            }
            // Loot prompt / pickup message.
            if (const LootPickup* nearPtr = session.NearbyLoot()) {
                std::string item = nearPtr->label;
                if (nearPtr->kind == LootKind::Ammo)
                    item += " X" + std::to_string(nearPtr->amount);
                std::string prompt =
                    "[" + session.a11y.ActionKeyLabel("interact") +
                    "] " +
                    session.Loc().Format(StringId::PickupPrompt, item);
                if (nearPtr->kind == LootKind::Attachment)
                    prompt += " - TAB TO ATTACH";
                const Color lc =
                    pal(palette.loot, {1.0f, 0.90f, 0.55f, 0.98f});
                centeredText(prompt, viewportH - 150.0f, 3.6f, lc.r,
                             lc.g, lc.b, 0.98f);
            } else if (!session.PickupMessage().empty()) {
                centeredText(session.PickupMessage(), viewportH - 150.0f,
                             3.4f, 0.75f, 1.0f, 0.75f, 0.95f);
            }
            // Spectate banner + controls (dead, squad still up).
            if (session.Spectating()) {
                std::string banner;
                if (session.Spectate().FreeCam()) {
                    banner = session.Loc().Format(StringId::Spectating,
                                                  "FREE CAM");
                } else {
                    banner = session.Loc().Format(
                        StringId::Spectating,
                        session.SpectateTargetName());
                    if (session.Spectate().View() ==
                        game::SpectateView::ThirdPerson)
                        banner += " (" +
                                  session.Loc().Get(
                                      StringId::ThirdPerson) +
                                  ")";
                }
                centeredText(banner, std::max(120.0f, hudTopY + 8.0f), 4.4f, 0.55f, 0.85f,
                             1.0f, 0.98f);
                centeredText(
                    "LMB/E NEXT - Q PREV - C VIEW - F FREE CAM - "
                    "ESC LEAVE",
                    viewportH - 70.0f, 3.2f, 1, 1, 1, 0.85f);
            }
            // Replay theater: title, target/camera, timeline with
            // death markers + playhead, transport line, controls.
            if (session.TheaterActive()) {
                const game::TheaterPlayer& th = session.Theater();
                centeredText(session.Loc().Get(StringId::Theater),
                             120.0f, 4.6f, 1.0f,
                             0.75f, 0.35f, 0.98f);
                char line[192];
                std::snprintf(line, sizeof(line), "WATCHING %s - %s",
                              th.TargetName().c_str(),
                              game::TheaterCameraName(th.CameraMode()));
                centeredText(line, 156.0f, 3.6f, 1, 1, 1, 0.95f);
                const float tx = kTheaterTimelineMarginX;
                const float tw = std::max(
                    50.0f, (float)viewportW - 2.0f * tx);
                const float ty = (float)viewportH -
                                 kTheaterTimelineBottom;
                quad(tx, ty, tw, kTheaterTimelineHeight, 0, 0, 0,
                     0.55f);
                quad(tx, ty, tw * th.Progress01(),
                     kTheaterTimelineHeight, 0.95f, 0.63f, 0.03f,
                     0.95f);
                for (float marker : th.DeathMarkers()) {
                    float frac = th.Duration() > 0.0f
                                     ? (marker - th.Start()) /
                                           th.Duration()
                                     : 0.0f;
                    quad(tx + tw * Clamp(frac, 0.0f, 1.0f) - 1.5f,
                         ty - 3.0f, 3.0f,
                         kTheaterTimelineHeight + 6.0f, 1.0f, 0.25f,
                         0.20f, 0.95f);
                }
                quad(tx + tw * th.Progress01() - 2.0f, ty - 5.0f,
                     4.0f, kTheaterTimelineHeight + 10.0f, 1, 1, 1,
                     1.0f);
                centeredText(th.HudLine(), ty - 34.0f, 3.6f, 1, 1, 1,
                             0.95f);
                centeredText(
                    "SPACE PAUSE - LEFT/RIGHT SEEK - A/D SCRUB - "
                    "Z/X SPEED - C CAMERA - Q/E PLAYER - N DEATH - "
                    "ESC LOBBY",
                    viewportH - 36.0f, 3.0f, 1, 1, 1, 0.85f);
            }
            // Post-match: killcam banner, death recap, results.
            {
                const game::PostMatchFlow& pm = session.PostMatch();
                auto card = [&](const std::vector<std::string>& lines,
                                float y0, float px, float r, float g,
                                float b) {
                    float y = y0;
                    for (const std::string& line : lines) {
                        centeredText(line, y, px, r, g, b, 0.98f);
                        y += 5.0f * px + 14.0f;
                    }
                    return y;
                };
                if (pm.phase == game::PostMatchPhase::Killcam) {
                    centeredText("KILLCAM", 120.0f, 5.0f, 1.0f, 0.30f,
                                 0.25f, 1.0f);
                    centeredText(pm.results.recap.Headline(), 162.0f,
                                 3.6f, 1, 1, 1, 0.95f);
                    // Replay progress bar.
                    const float bw = 360.0f;
                    quad(cx - bw * 0.5f, viewportH - 92.0f, bw, 8, 0,
                         0, 0, 0.55f);
                    quad(cx - bw * 0.5f, viewportH - 92.0f,
                         bw * pm.KillcamProgress01(), 8, 1.0f, 0.30f,
                         0.25f, 0.95f);
                    centeredText("ESC / CLICK - SKIP",
                                 viewportH - 70.0f, 3.2f, 1, 1, 1,
                                 0.85f);
                } else if (pm.phase ==
                           game::PostMatchPhase::Recap) {
                    quad(0, 0, (float)viewportW, (float)viewportH, 0,
                         0, 0, 0.45f);
                    float y = card(pm.results.recap.Lines(),
                                   cy - 150.0f, 4.6f, 1.0f, 0.45f,
                                   0.40f);
                    // Damage timeline (last hits taken).
                    for (const auto& hit : pm.results.recap.hits) {
                        char line[128];
                        std::snprintf(
                            line, sizeof(line),
                            "%.0f DMG - %s - %s%s", (double)hit.amount,
                            hit.attackerName.c_str(),
                            hit.weapon.c_str(),
                            hit.killingBlow ? " - KILLING BLOW" : "");
                        centeredText(line, y, 3.0f, 0.85f, 0.85f,
                                     0.85f, 0.9f);
                        y += 30.0f;
                    }
                    centeredText("ENTER / CLICK - RESULTS", y + 16.0f,
                                 3.6f, 1, 1, 1, 0.95f);
                } else if (pm.phase ==
                           game::PostMatchPhase::Results) {
                    quad(0, 0, (float)viewportW, (float)viewportH, 0,
                         0, 0, 0.45f);
                    float y = cy - 230.0f;
                    y = card(pm.results.StatLines(), y, 4.4f, 1.0f,
                             0.80f, 0.35f);
                    y = card(pm.results.SquadLines(), y + 8.0f, 3.2f,
                             0.85f, 0.90f, 1.0f);
                    y = card(pm.results.rewards.Lines(), y + 8.0f,
                             3.4f, 0.55f, 1.0f, 0.60f);
                    centeredText("ENTER / ESC - BACK TO LOBBY",
                                 y + 18.0f, 3.8f, 1, 1, 1, 0.98f);
                } else if (session.MatchOver()) {
                    std::string banner =
                        session.Placement() == 1
                            ? "WINNER WINNER #1"
                            : "DEAD #" +
                                  std::to_string(session.Placement());
                    centeredText(banner, cy - 120.0f, 7.0f, 1.0f,
                                 0.75f, 0.25f, 1.0f);
                    centeredText("ESC - LOBBY", cy - 60.0f, 3.6f, 1,
                                 1, 1, 0.9f);
                }
            }
            // Minimap (top-right): zone circles, loot, bots, player.
            if (map.data) {
                const float mm = std::min(190.0f, viewportW * 0.16f);
                const float mx = viewportW - mm - 20.0f, my = 20.0f;
                quad(mx - 4, my - 4, mm + 8, mm + 8, 0, 0, 0, 0.55f);
                quad(mx, my, mm, mm, 0.10f, 0.14f, 0.10f, 0.85f);
                const Bounds& b = map.data->bounds;
                auto toMap = [&](Vec3 p, float& ox, float& oy) {
                    float fx = (p.x - b.mins.x) /
                               std::max(1.0f, b.maxs.x - b.mins.x);
                    float fy = (p.y - b.mins.y) /
                               std::max(1.0f, b.maxs.y - b.mins.y);
                    ox = mx + Clamp(fx, 0.0f, 1.0f) * mm;
                    oy = my + (1.0f - Clamp(fy, 0.0f, 1.0f)) * mm;
                };
                auto circle = [&](Vec3 centre, float radius, float r,
                                  float g, float bl, float a) {
                    float scale = mm / std::max(1.0f, b.maxs.x - b.mins.x);
                    float ccx, ccy;
                    toMap(centre, ccx, ccy);
                    for (int i = 0; i < 48; ++i) {
                        float ang = (float)i / 48.0f * 2.0f * kPi;
                        float px2 = ccx + std::cos(ang) * radius * scale;
                        float py2 = ccy - std::sin(ang) * radius * scale;
                        if (px2 < mx || px2 > mx + mm || py2 < my ||
                            py2 > my + mm)
                            continue;
                        quad(px2 - 1.5f, py2 - 1.5f, 3, 3, r, g, bl, a);
                    }
                };
                if (session.match.zoneEnabled) {
                    circle(zone.targetCenter, zone.targetRadius,
                           1, 1, 1, 0.9f);
                    const Color zc =
                        pal(palette.zone, {0.30f, 0.60f, 1.0f, 1});
                    circle(zone.center, zone.radius, zc.r, zc.g, zc.b,
                           1.0f);
                }
                // Dirt roads under the markers: tan dotted lines,
                // bridges brighter (they cross the water).
                for (const game::MinimapLine& line :
                     session.match.minimapRoadLines) {
                    float ax, ay, bx2, by2;
                    toMap(line.a, ax, ay);
                    toMap(line.b, bx2, by2);
                    float segLen = std::sqrt((bx2 - ax) * (bx2 - ax) +
                                             (by2 - ay) * (by2 - ay));
                    int dots = std::max(1, int(segLen / 3.0f));
                    for (int i = 0; i <= dots; ++i) {
                        float t = dots ? float(i) / float(dots) : 0.0f;
                        float px2 = Lerp(ax, bx2, t);
                        float py2 = Lerp(ay, by2, t);
                        if (line.bridge)
                            quad(px2 - 1.6f, py2 - 1.6f, 3.2f, 3.2f,
                                 0.95f, 0.85f, 0.60f, 0.95f);
                        else
                            quad(px2 - 1.2f, py2 - 1.2f, 2.4f, 2.4f,
                                 0.72f, 0.58f, 0.38f, 0.80f);
                    }
                }
                // Towns/buildings under everything else: amber
                // town ring + name, tan building dots.
                for (const game::MinimapMarker& marker :
                     session.MinimapMarkers()) {
                    if (marker.kind ==
                        game::MinimapMarkerKind::Building) {
                        float bx2, by2;
                        toMap(marker.position, bx2, by2);
                        quad(bx2 - 2, by2 - 2, 4, 4, 0.85f, 0.72f,
                             0.45f, 0.9f);
                    }
                }
                for (const game::MinimapMarker& marker :
                     session.MinimapMarkers()) {
                    if (marker.kind != game::MinimapMarkerKind::Town)
                        continue;
                    circle(marker.position, marker.radius, 1.0f, 0.75f,
                           0.30f, 0.55f);
                    float tx, ty;
                    toMap(marker.position, tx, ty);
                    float labelW = std::min(mm, (float)marker.label.size() *
                                                4.0f * 1.6f);
                    float lx = Clamp(tx - labelW * 0.5f, mx, mx + mm - labelW);
                    float ly = Clamp(ty - 9.0f, my + 1.0f, my + mm - 10.0f);
                    text(marker.label, lx, ly, 1.6f, 1.0f, 0.82f, 0.45f,
                         0.95f);
                }
                for (const LootPickup& loot : session.Loot()) {
                    if (loot.taken) continue;
                    float lx, ly;
                    toMap(loot.position, lx, ly);
                    const bool gun = loot.kind == LootKind::Weapon;
                    const bool att = loot.kind == LootKind::Attachment;
                    const bool thr = loot.kind == LootKind::Throwable;
                    const bool gear = loot.kind == LootKind::Gear;
                    quad(lx - 2, ly - 2, 4, 4,
                         gun ? 1.0f : att ? 0.2f : thr ? 0.45f
                             : gear ? 0.35f : 1.0f,
                         gun ? 0.45f : att ? 0.9f : thr ? 0.85f
                             : gear ? 0.55f : 0.85f,
                         gun ? 0.05f : att ? 0.95f : thr ? 0.25f
                             : gear ? 1.0f : 0.30f,
                         0.9f);
                }
                // Campaign objective diamond + escort dot.
                if (session.CampaignActive()) {
                    const game::HudState hud = session.CampaignHud();
                    if (hud.hasMarker) {
                        float ox, oy;
                        toMap(hud.markerPos, ox, oy);
                        quad(ox - 2, oy - 7, 4, 4, 1.0f, 0.72f,
                             0.15f, 0.98f);
                        quad(ox - 5, oy - 3, 10, 4, 1.0f, 0.72f,
                             0.15f, 0.98f);
                        quad(ox - 2, oy + 1, 4, 4, 1.0f, 0.72f,
                             0.15f, 0.98f);
                    }
                    if (session.CampaignEscort().active) {
                        float ex, ey;
                        toMap(session.CampaignEscort().position, ex,
                              ey);
                        quad(ex - 3, ey - 3, 6, 6, 0.30f, 0.90f,
                             0.40f, 0.98f);
                    }
                }
                // Airdrop: red marker at target/crate + label.
                for (const game::AirdropCrate& crate :
                     session.Airdrops().crates) {
                    if (crate.phase == game::AirdropPhase::Done)
                        continue;
                    Vec3 at = crate.phase ==
                                      game::AirdropPhase::PlaneInbound
                                  ? crate.target
                                  : crate.position;
                    float ax, ay;
                    toMap(at, ax, ay);
                    float pulse =
                        7.0f + 2.0f * std::sin(timeSeconds * 5.0f);
                    const Color dc =
                        pal(palette.loot, {1.0f, 0.12f, 0.10f, 0.98f});
                    quad(ax - pulse * 0.5f, ay - 1.5f, pulse, 3,
                         dc.r, dc.g, dc.b, 0.98f);
                    quad(ax - 1.5f, ay - pulse * 0.5f, 3, pulse,
                         dc.r, dc.g, dc.b, 0.98f);
                    text("DROP", ax - 14.0f, ay + 8.0f, 1.7f, dc.r,
                         dc.g, dc.b, 0.98f);
                }
                // Domination points: letter + owner colour ring.
                if (session.ModeActive()) {
                    for (const game::CapturePoint& cp :
                         session.Mode().points) {
                        float px2, py2;
                        toMap(cp.position, px2, py2);
                        const int localTeam =
                            session.Mode().TeamOf(0);
                        float r = 0.85f, g = 0.85f, b = 0.85f;
                        if (cp.contested) {
                            const Color c = pal(palette.danger,
                                                {1.0f, 0.75f, 0.25f, 1});
                            r = c.r; g = c.g; b = c.b;
                        } else if (cp.owner >= 0 &&
                                   cp.owner == localTeam) {
                            const Color c = pal(palette.teammate,
                                                {0.30f, 0.75f, 1.0f, 1});
                            r = c.r; g = c.g; b = c.b;
                        } else if (cp.owner >= 0) {
                            const Color c = pal(palette.enemy,
                                                {1.0f, 0.30f, 0.25f, 1});
                            r = c.r; g = c.g; b = c.b;
                        }
                        circle(cp.position, cp.radius, r, g, b,
                               0.9f);
                        quad(px2 - 6, py2 - 6, 12, 12, 0, 0, 0,
                             0.55f);
                        text(std::string(1, cp.label), px2 - 4.0f,
                             py2 - 5.0f, 2.6f, r, g, b, 0.98f);
                    }
                }
                for (const Bot& bot : session.Bots()) {
                    if (!bot.alive) continue;
                    float bx, by;
                    toMap(bot.position, bx, by);
                    if (session.ModeActive()) {
                        // Teammate/enemy/infected; palette hues
                        // when a colorblind mode is on.
                        const bool teammate =
                            bot.team == session.Mode().TeamOf(0);
                        const Color c = bot.infected
                            ? pal(palette.danger, {0.35f, 0.95f, 0.30f, 1})
                            : teammate
                                  ? pal(palette.teammate,
                                        {0.30f, 0.75f, 1.0f, 1})
                                  : pal(palette.enemy,
                                        {1.0f, 0.25f, 0.20f, 1});
                        quad(bx - 3, by - 3, 6, 6, c.r, c.g, c.b,
                             0.98f);
                    } else if (bot.isSquadmate) {
                        Color c =
                            game::SquadSlotColor(bot.squadSlot);
                        const float sz = bot.downed ? 9.0f : 7.0f;
                        quad(bx - sz * 0.5f, by - sz * 0.5f, sz, sz,
                             bot.downed ? 1.0f : c.r,
                             bot.downed ? 0.25f : c.g,
                             bot.downed ? 0.20f : c.b, 0.98f);
                        quad(bx - 1.5f, by - 1.5f, 3, 3, 1, 1, 1,
                             0.95f);
                    } else {
                        const Color c = pal(palette.enemy,
                                            {1.0f, 0.25f, 0.20f, 0.95f});
                        quad(bx - 2.5f, by - 2.5f, 5, 5, c.r, c.g,
                             c.b, 0.95f);
                    }
                }
                // LAN players: squadmates in slot colour, others
                // orange; downed squadmate pulses bigger/red.
                for (const RemotePlayer& r :
                     session.RemotePlayers()) {
                    if (!r.alive) continue;
                    float rx, ry;
                    toMap(r.position, rx, ry);
                    const bool teammate =
                        r.squadSlot >= 0 && r.squadSlot < 4 &&
                        session.Squad().IsMember(r.id);
                    Color c = teammate
                        ? game::SquadSlotColor(r.squadSlot)
                        : Color{1.0f, 0.55f, 0.15f, 0.95f};
                    const float sz = r.downed && teammate ? 9.0f
                                                           : 6.0f;
                    quad(rx - sz * 0.5f, ry - sz * 0.5f, sz, sz,
                         r.downed && teammate ? 1.0f : c.r,
                         r.downed && teammate ? 0.25f : c.g,
                         r.downed && teammate ? 0.20f : c.b, 0.98f);
                }
                // Replicated bot bodies (joiner minimap).
                for (const RemoteBot& rb : session.RemoteBots()) {
                    if (!rb.alive) continue;
                    float bx, by;
                    toMap(rb.position, bx, by);
                    const Color c = rb.Squadmate()
                        ? game::SquadSlotColor(
                              std::clamp(rb.squadSlot, 0, 3))
                        : pal(palette.enemy,
                              Color{1.0f, 0.25f, 0.20f, 0.95f});
                    const float sz = rb.Elite() ? 7.0f : 5.0f;
                    quad(bx - sz * 0.5f, by - sz * 0.5f, sz, sz,
                         rb.downed ? 1.0f : c.r,
                         rb.downed ? 0.25f : c.g,
                         rb.downed ? 0.20f : c.b, 0.95f);
                }
                // Squad pings: diamond in kind/owner colour.
                for (const game::SquadPing& ping :
                     session.SquadPings()) {
                    float px2, py2;
                    toMap(ping.position, px2, py2);
                    Color c =
                        game::PingKindColor(ping.kind, ping.slot);
                    if (ping.kind == game::PingKind::Enemy)
                        c = pal(palette.enemy, c);
                    else if (ping.kind == game::PingKind::Danger)
                        c = pal(palette.danger, c);
                    const float fade = Clamp(
                        ping.Remaining01() * 4.0f, 0.35f, 1.0f);
                    quad(px2 - 2, py2 - 7, 4, 4, c.r, c.g, c.b,
                         fade);
                    quad(px2 - 5, py2 - 3, 10, 4, c.r, c.g, c.b,
                         fade);
                    quad(px2 - 2, py2 + 1, 4, 4, c.r, c.g, c.b,
                         fade);
                    quad(px2 - 1.5f, py2 - 1.5f, 3, 3, 1, 1, 1,
                         fade);
                }
                for (const game::Vehicle& v : session.Vehicles()) {
                    float vx, vy;
                    toMap(v.position, vx, vy);
                    quad(vx - 3.5f, vy - 3.5f, 7, 7, 0.95f, 0.55f,
                         0.10f, 0.95f); // buggy marker
                }
                for (const game::Boat& boat : session.Boats()) {
                    float vx, vy;
                    toMap(boat.position, vx, vy);
                    quad(vx - 3.5f, vy - 3.5f, 7, 7, 0.20f, 0.80f,
                         0.95f, 0.95f); // boat marker
                }
                for (const game::Aircraft& a : session.Aircraft()) {
                    float vx, vy;
                    toMap(a.position, vx, vy);
                    const bool heli =
                        a.kind == game::AircraftKind::Helicopter;
                    quad(vx - 4.5f, vy - 4.5f, 9, 9,
                         heli ? 0.55f : 0.95f, heli ? 0.95f : 0.85f,
                         0.25f, 0.95f); // aircraft marker
                    quad(vx - 1.5f, vy - 1.5f, 3, 3, 1, 1, 1, 0.95f);
                }
                if (session.Dropping()) {
                    const game::ParachuteDrop& drop = session.Drop();
                    for (int i = 0; i <= 24; ++i) {
                        Vec3 p = drop.planeStart +
                                 (drop.planeEnd - drop.planeStart) *
                                     ((float)i / 24.0f);
                        float lx, ly;
                        toMap(p, lx, ly);
                        quad(lx - 1.5f, ly - 1.5f, 3, 3, 1, 1, 1, 0.7f);
                    }
                    float plx, ply;
                    toMap(drop.planePos, plx, ply);
                    quad(plx - 4.5f, ply - 4.5f, 9, 9, 1.0f, 0.85f,
                         0.25f, 1.0f); // plane marker
                }
                float px3, py3;
                toMap(session.player.s.position, px3, py3);
                quad(px3 - 3.5f, py3 - 3.5f, 7, 7, 1, 1, 1, 1.0f);
                // Facing tick.
                Vec3 fwd = session.player.s.ForwardFlat();
                quad(px3 + fwd.x * 9.0f - 2, py3 - fwd.y * 9.0f - 2, 4, 4,
                     1.0f, 0.75f, 0.25f, 1.0f);
            }
        }
        // Tab inventory screen: carried guns + attachments, backpack
        // list with cursor, held-gun stats. Keyboard driven.
        if (session.InventoryOpen()) {
            const float panelW = std::min(860.0f, viewportW - 40.0f);
            const float panelH = std::min(620.0f, viewportH - 40.0f);
            const float px0 = cx - panelW * 0.5f;
            const float py0 = cy - panelH * 0.5f;
            quad(0, 0, (float)viewportW, (float)viewportH, 0, 0, 0,
                 0.45f);
            quad(px0, py0, panelW, panelH, 0.03f, 0.04f, 0.05f, 0.92f);
            quad(px0, py0, panelW, 4, 0.85f, 0.45f, 0.05f, 1.0f);
            text(session.Loc().Get(StringId::Inventory), px0 + 24,
                 py0 + 18, 4.4f, 1.0f, 0.85f,
                 0.45f, 1.0f);
            text("TAB CLOSE - 1/2/3 GUN - W/S OR ARROWS SELECT - "
                 "ENTER ATTACH/SWAP/DETACH - G DROP",
                 px0 + 24, py0 + 48, 2.3f, 0.75f, 0.80f, 0.85f, 0.95f);
            // Carried guns, one row each with attachment slots.
            float y = py0 + 82.0f;
            for (int slot = 0; slot < kWeaponSlots; ++slot) {
                const game::Weapon& w = session.WeaponAt(slot);
                const bool active = slot == session.WeaponIndex();
                quad(px0 + 18, y - 5, panelW - 36, 58, 1, 1, 1,
                     active ? 0.13f : 0.05f);
                if (active)
                    quad(px0 + 18, y - 5, 4, 58, 0.85f, 0.45f, 0.05f,
                         1.0f);
                char head[96];
                std::snprintf(head, sizeof(head), "%d %s  %d+%d  DMG %.0f"
                                               "  RPM %.0f",
                              slot + 1, w.def->name.c_str(), w.mag,
                              w.reserve,
                              double(w.def->damage * w.def->pellets),
                              double(w.def->rpm));
                text(head, px0 + 34, y, 3.0f, active ? 1.0f : 0.70f,
                     active ? 0.90f : 0.70f, active ? 0.55f : 0.70f,
                     0.98f);
                std::string slots;
                const game::AttachSlot order[] = {
                    game::AttachSlot::Optic, game::AttachSlot::Muzzle,
                    game::AttachSlot::Grip, game::AttachSlot::Mag,
                    game::AttachSlot::Laser};
                for (game::AttachSlot sl : order) {
                    const game::AttachmentDef* a = w.Attachment(sl);
                    slots += std::string(game::AttachSlotName(sl)) +
                             ": " + (a ? a->name : "-") + "   ";
                }
                text(slots, px0 + 34, y + 24, 2.2f, 0.65f, 0.85f, 1.0f,
                     0.92f);
                y += 68.0f;
            }
            // Held-gun effective stats with attachments applied.
            {
                const game::Weapon& w = session.CurrentWeapon();
                char stats[160];
                std::snprintf(
                    stats, sizeof(stats),
                    "%s STATS - MAG %d  ADS %.1fX %.2fS  RECOIL %d PCT  "
                    "HIP SPREAD %.1f  %s",
                    w.def->name.c_str(), w.MagCapacity(),
                    double(w.AdsZoom()), double(w.AdsTime()),
                    int(w.RecoilScale() * 100.0f + 0.5f),
                    double(w.CurrentSpreadDeg(0.0f, 1.0f)),
                    w.Suppressed() ? "SUPPRESSED" : "LOUD");
                text(stats, px0 + 24, y + 2, 2.4f, 0.80f, 1.0f, 0.75f,
                     0.95f);
                y += 34.0f;
            }
            {
                char pool[128];
                std::snprintf(pool, sizeof(pool),
                              "BACKPACK + EQUIPPED - AMMO POOL 5.56 %d "
                              "9MM %d 12GA %d .300 %d",
                              session.AmmoPool(game::AmmoType::Medium),
                              session.AmmoPool(game::AmmoType::Light),
                              session.AmmoPool(game::AmmoType::Shells),
                              session.AmmoPool(game::AmmoType::Sniper));
                text(pool, px0 + 24, y, 2.6f, 1.0f, 0.85f, 0.45f,
                     0.98f);
            }
            y += 28.0f;
            // Consumables + gear summary (keys 4/5/6, vest/helmet).
            {
                const game::ConsumableInventory& bag =
                    session.Consumables();
                std::string line = "[4]";
                for (int i = 0; i < int(game::ThrowableKind::Count);
                     ++i) {
                    auto kind = game::ThrowableKind(i);
                    line += " " +
                        std::string(
                            game::ThrowableDefFor(kind).shortName) +
                        " X" +
                        std::to_string(bag.ThrowableCount(kind));
                }
                line += "   [5] BANDAGE X" +
                    std::to_string(
                        bag.HealCount(game::HealKind::Bandage)) +
                    " MEDKIT X" +
                    std::to_string(
                        bag.HealCount(game::HealKind::Medkit)) +
                    "   [6] DRINK X" +
                    std::to_string(
                        bag.HealCount(game::HealKind::EnergyDrink)) +
                    "   [7] REPAIR X" +
                    std::to_string(bag.RepairKitCount());
                text(line, px0 + 24, y, 2.4f, 0.85f, 0.95f, 0.85f,
                     0.95f);
                y += 26.0f;
                std::string gearLine =
                    session.PlayerGear().vest.Label() + "   " +
                    session.PlayerGear().helmet.Label() +
                    "   BOOST " +
                    std::to_string(int(session.BoostPoints()));
                text(gearLine, px0 + 24, y, 2.4f, 0.70f, 0.85f, 1.0f,
                     0.95f);
                y += 30.0f;
            }
            const std::vector<InventoryEntry> entries =
                session.InventoryEntries();
            if (entries.empty())
                text("EMPTY - LOOT ATTACHMENTS WITH E", px0 + 34, y,
                     2.5f, 0.70f, 0.70f, 0.70f, 0.9f);
            const int maxRows = 8;
            int first = 0;
            if (session.InventoryCursor() >= maxRows)
                first = session.InventoryCursor() - maxRows + 1;
            for (int i = first;
                 i < (int)entries.size() && i < first + maxRows; ++i) {
                const bool sel = i == session.InventoryCursor();
                if (sel)
                    quad(px0 + 18, y - 4, panelW - 36, 24, 0.85f, 0.45f,
                         0.05f, 0.35f);
                text(std::string(sel ? "# " : "  ") + entries[i].label,
                     px0 + 34, y, 2.5f, sel ? 1.0f : 0.80f,
                     sel ? 0.92f : 0.80f, sel ? 0.60f : 0.80f, 0.97f);
                y += 26.0f;
            }
            if (!session.PickupMessage().empty())
                text(session.PickupMessage(), px0 + 24,
                     py0 + panelH - 34.0f, 2.6f, 0.75f, 1.0f, 0.75f,
                     0.97f);
        }
        // Sound-event subtitles (accessibility.h SubtitleQueue,
        // fed from the drained SoundEvents in lobby_app): merged
        // localized lines with direction/distance, bottom-centre
        // above the health/consumable cluster, scaled + backed
        // per a11y.subtitleScale / a11y.subtitleBg.
        {
            const std::vector<std::string> lines =
                session.SubtitleLines();
            const auto& sub = session.a11y.settings.subtitles;
            const float px = 3.6f * sub.scale;
            float y = viewportH - 196.0f -
                      float(lines.size()) * (5.0f * px + 10.0f);
            for (const std::string& line : lines) {
                const float w =
                    float(FoldForBitmapFont(line).size()) * 4.0f * px;
                quad(cx - w * 0.5f - 10.0f, y - 6.0f, w + 20.0f,
                     5.0f * px + 12.0f, 0, 0, 0,
                     sub.backgroundOpacity);
                text(line, cx - w * 0.5f, y, px, 1, 1, 1, 0.98f);
                y += 5.0f * px + 10.0f;
            }
        }
        renderer.drawUi(quads.data(), (int)quads.size());
    }

    renderer.lighting().constants = savedLighting;
    renderer.sky() = savedSky;
    renderer.skyEnabled() = savedSkyEnabled;
}
#endif // _WIN32

} // namespace ne::app
