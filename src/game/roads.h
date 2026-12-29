// roads.h - dirt road network connecting the procedural towns,
// with bridges where a road crosses a water inlet.
//
// Namespace: ne::game, beside terrain.h / buildings.h. Z-up,
// metres. How it plugs in (BuildTerrainMap does all of this;
// config game.roads): after GenerateBuildings flattens the town
// pads and BEFORE terrain meshing / prop scatter,
//   RoadNetwork roads = GenerateRoads(terrain, buildings, params);
//     // MST over towns (+ loop edges), A* routing on a coarse
//     // grid (slope / water / building cost), smoothed polylines,
//     // land segments flattened into the heightfield, water
//     // crossings become bridge spans with a raised deck
//   surfaces += BuildRoadMeshes(roads, terrain);
//     // dirt ribbon hugging the flattened path + bridge deck /
//     // rails / piers
//   AddRoadCollision(world, roads);   // bridge deck + rails
//   ClearPropsNearRoads(props, roads);
//   match.minimapRoadLines = roads.minimapLines; // HUD lines
//   match.boatSpawns = FindShoreBoatSpawns(terrain, buildings, n);
//
// Routing cost prefers valleys and dry land; a short water
// crossing is allowed (that is what bridges are for) but priced
// per metre so the road only bridges an inlet when going around
// is much longer. Deterministic: same terrain + towns -> same
// roads (no rand()/time), so server and client agree.
#pragma once

#include <core/math.h>
#include <physics/physics.h>

#include <cstdint>
#include <utility>
#include <vector>

namespace ne::game {

class Terrain;       // game/terrain.h
struct TerrainMesh;  // game/terrain.h
struct BuildingSet;  // game/buildings.h
struct PropInstance; // game/terrain.h

struct RoadParams {
    bool enabled = true;      // config game.roads
    float width = 5.6f;       // dirt ribbon width, metres
    int extraEdges = 1;       // loop-closing roads past the MST
    float bridgeClearance = 2.3f; // deck height above water
    uint32_t seed = 0;        // 0 = derive from terrain seed
};

// One town-to-town road: smoothed polyline, z = road surface
// height (flattened terrain on land, bridge deck over water).
struct RoadEdge {
    int townA = -1, townB = -1;
    std::vector<Vec3> points;
    std::vector<uint8_t> bridge; // per point: 1 = on a bridge span
    float length = 0.0f;
    bool hasBridge = false;
};

// A contiguous bridge span (for collision / mesh / stats).
struct BridgeSpan {
    Vec3 a, b;          // deck centreline ends, z = deck top
    float width = 5.6f;
    int edgeIndex = -1;
};

// Minimap polyline segment (world coords; HUD projects them).
struct MinimapLine {
    Vec3 a, b;
    bool bridge = false;
};

struct RoadNetwork {
    std::vector<RoadEdge> edges;
    std::vector<BridgeSpan> bridges;
    std::vector<MinimapLine> minimapLines;
    float totalLength = 0.0f;
    float width = 5.6f;
    int collisionBrushes = 0; // filled by AddRoadCollision

    bool empty() const { return edges.empty(); }
    // Distance from (x,y) to the nearest road centreline.
    float DistanceToRoad(float x, float y) const;
    bool NearRoad(Vec3 p, float dist) const {
        return DistanceToRoad(p.x, p.y) < dist;
    }
    // Deck height when (x,y) is over a bridge span, else -1e6.
    // Boats/swimmers use it to know a deck is overhead.
    float BridgeDeckAt(float x, float y) const;
};

// Route + flatten. MUTATES the terrain along land segments
// (call before meshing/scatter, after town pads). Fewer than 2
// towns -> empty network.
RoadNetwork GenerateRoads(Terrain& terrain,
                          const BuildingSet& buildings,
                          const RoadParams& params);

// Dirt ribbons (roads/dirt, wheel-rut vertex colours) + bridge
// decks/rails/piers (roads/bridge_deck, roads/bridge_rail,
// roads/bridge_pier), merged per material, world-space.
std::vector<TerrainMesh> BuildRoadMeshes(const RoadNetwork& roads,
                                         const Terrain& terrain);

// Bridge deck + rail brushes (walk/drive over, rails block the
// drop). Land roads need none - the flattened heightfield is
// the collision. Returns brushes added.
int AddRoadCollision(physics::World& world, RoadNetwork& roads);

// Remove scattered props standing on a road / bridge approach.
int ClearPropsNearRoads(std::vector<PropInstance>& props,
                        const RoadNetwork& roads, float margin = 1.0f);

// Flat colour for a roads/* material name (mesh fallback).
Color RoadMaterialColor(const std::string& materialName);

// Shoreline boat spawn points: floating depth (1-3.5 m) a short
// swim/wade from dry land, spread around the coast near towns
// first. z = water level, yaw faces open water. Deterministic.
struct BoatSpawn {
    Vec3 position;
    float yawDeg = 0.0f;
};
std::vector<BoatSpawn> FindShoreBoatSpawns(
    const Terrain& terrain, const BuildingSet& buildings, int count,
    uint32_t seed = 0);

} // namespace ne::game
