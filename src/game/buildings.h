// buildings.h - procedural towns on the terrain island: houses
// (walls with real door/window openings, interior floors, stairs
// to the second floor / flat roof), compound walls with gates,
// crates/barrels, loot points inside buildings, collision brushes
// and minimap markers.
//
// Namespace: ne::game, beside terrain.h. Z-up, metres. A building's
// local frame: origin at the centre of the ground-floor slab top,
// +X along the width, +Y along the depth, the front (main door)
// faces -Y. yawDeg rotates local +X in the world XY plane, so a
// house with yaw 0 has its door on the south side.
//
// How it plugs in (BuildTerrainMap does all of this; config
// game.buildings = town count, 0 = off):
//   BuildingSet bs = GenerateBuildings(terrain, params);
//     // picks flat land spots, flattens a pad per town (mutates
//     // the heightfield, so call BEFORE meshing/scatter), lays
//     // houses in street rows, compounds, crates/barrels, loot
//   surfaces += BuildBuildingMeshes(bs);   // merged per material
//   AddBuildingCollision(world, bs);       // one brush per segment
//   ClearPropsNearBuildings(props, bs);    // no trees in houses
//   match.buildingLootPoints = bs.lootPoints (plain positions);
//   match.minimapMarkers = bs.markers;     // towns + buildings
// MapSession::StartMatch puts ~60% of the loot crates on the
// indoor points (spread across buildings) and the minimap HUD
// draws the markers (town ring + name, building dots).
//
// Construction: every wall is boxes segmented around its openings
// (door/window holes are real gaps, shoot/walk/vault through),
// each box emitting matching geometry + one physics::Brush, so
// what you see is exactly what collides. Stairs are visible steps
// over an invisible wedge-ramp brush (smooth climb, no step
// snagging); gable roofs are two sloped slabs + gable triangles,
// flat roofs a slab with parapet reached by exterior stairs
// (1-storey) or a second interior flight through a roof opening
// (2-storey). Windows have frames but no glass: open, PUBG-style.
//
// Determinism: same terrain + params -> same towns (splitmix64,
// no rand()/time), so server and client agree without networking
// the layout.
#pragma once

#include <core/math.h>
#include <physics/physics.h>

#include <cstdint>
#include <string>
#include <vector>

namespace ne::game {

class Terrain;        // game/terrain.h
struct TerrainMesh;   // game/terrain.h
struct PropInstance;  // game/terrain.h

enum class BuildingKind : uint8_t {
    Cottage,   // 1 storey, gable roof
    House,     // 1 storey, flat roof + exterior stairs to roof
    TwoStorey, // 2 storeys, interior stairs (+ roof if flat)
    Warehouse, // tall 1 storey, wide door, gable roof
};
enum class RoofKind : uint8_t { Flat, Gable };

struct Building {
    BuildingKind kind = BuildingKind::House;
    RoofKind roof = RoofKind::Flat;
    Vec3 center; // ground-floor slab top centre (z = floor height)
    float yawDeg = 0.0f;
    float width = 9.0f;  // local X extent, metres
    float depth = 7.0f;  // local Y extent
    float floorHeight = 3.0f; // per storey
    int floors = 1;
    int townIndex = -1;
    int palette = 0;        // wall/roof colour variant
    bool compound = false;  // walled yard with a gate
    float compoundHalfX = 0.0f, compoundHalfY = 0.0f; // local, if compound
    Vec3 doorPosition;      // world, at the main door threshold
    float doorYawDeg = 0.0f; // facing out of the door
    Bounds bounds{};         // world AABB incl. roof (+compound)
    int lootCount = 0;       // indoor loot points in this building

    float WallTopZ() const { // top of the top-storey walls
        return center.z + floorHeight * float(floors);
    }
    float RoofZ() const { // walkable roof / ridge height
        return WallTopZ() + (roof == RoofKind::Gable ? 1.9f : 0.25f);
    }
    // World -> building-local (z relative to the ground floor).
    Vec3 ToLocal(Vec3 world) const;
    Vec3 ToWorld(Vec3 local) const;
    // Footprint test (margin expands the rectangle). Compound
    // rectangle instead of the house when includeCompound.
    bool ContainsXZ(Vec3 world, float margin = 0.0f,
                    bool includeCompound = false) const;
};

struct Town {
    std::string name;
    Vec3 center; // z = flattened pad height
    float radius = 30.0f;
    float yawDeg = 0.0f; // street direction
    int firstBuilding = 0;
    int buildingCount = 0;
};

enum class BuildingPropKind : uint8_t { Crate, Barrel, Sandbags };
struct BuildingProp {
    BuildingPropKind kind = BuildingPropKind::Crate;
    Vec3 position; // base centre, z = ground it stands on
    float yawDeg = 0.0f;
    float scale = 1.0f;
};

// One indoor loot point (ground floor / upstairs / roof).
struct BuildingLootPoint {
    Vec3 position; // floor the crate sits on
    int buildingIndex = -1;
    int floor = 0; // 0 ground, 1 upstairs, 2 roof
};

enum class MinimapMarkerKind : uint8_t { Town, Building };
struct MinimapMarker {
    MinimapMarkerKind kind = MinimapMarkerKind::Building;
    Vec3 position;
    float radius = 6.0f;   // town ring radius / building footprint
    std::string label;     // town name; empty for buildings
    int townIndex = -1;
    int buildingIndex = -1;
};

struct BuildingParams {
    bool enabled = true;
    uint32_t seed = 0; // 0 = derive from terrain seed
    // Config game.buildings. -1 = auto (scaled by map size:
    // ~1 town per 160 m of map width, clamped 2..8).
    int townCount = -1;
    int minHousesPerTown = 3;
    int maxHousesPerTown = 9;
    float minTownSeparation = 0.0f; // 0 = auto from map size
    bool compoundWalls = true;
    bool cratesAndBarrels = true;
    int lootPerBuilding = 3; // average; warehouses/upstairs add more
};

struct BuildingSet {
    std::vector<Town> towns;
    std::vector<Building> buildings;
    std::vector<BuildingProp> props; // crates / barrels / sandbags
    std::vector<BuildingLootPoint> loot;
    std::vector<MinimapMarker> markers; // towns first, then buildings
    int collisionBrushes = 0; // filled by AddBuildingCollision

    bool empty() const { return buildings.empty(); }
    // Plain indoor loot positions, for MatchConfig.
    std::vector<Vec3> LootPoints() const;
};

// Pick flat land spots and lay out towns. MUTATES the terrain:
// each town pad is flattened (FlattenDisc) so houses, compounds
// and streets sit level - call before meshing/scattering props.
// Towns that cannot find flat, dry, separated land are skipped
// (fewer towns than requested on a hostile island, never houses
// in the sea or on a cliff).
BuildingSet GenerateBuildings(Terrain& terrain,
                              const BuildingParams& params);

// Merged geometry per material (buildings/wall0..4, roof0..2,
// trim, floor, concrete, brick, crate, barrel, sandbag, dirt
// street), world-space, flat colours in TerrainMesh::color.
std::vector<TerrainMesh> BuildBuildingMeshes(const BuildingSet& set);

// Collision: one brush per wall segment / slab / stair ramp /
// compound segment / crate / barrel. Returns brushes added and
// records it in set.collisionBrushes.
int AddBuildingCollision(physics::World& world, BuildingSet& set);

// Remove scattered props standing inside a house footprint
// (+margin) or compound yard. Returns props removed.
int ClearPropsNearBuildings(std::vector<PropInstance>& props,
                            const BuildingSet& set, float margin = 1.2f);

// True when the point is inside any building footprint (+margin,
// optionally compound yards) - spawn/outdoor-loot rejection.
bool PointInBuilding(const BuildingSet& set, Vec3 world,
                     float margin = 0.0f, bool includeCompound = false);

// Flat colour for a buildings/* material name (mesh fallback).
Color BuildingMaterialColor(const std::string& materialName);

} // namespace ne::game
