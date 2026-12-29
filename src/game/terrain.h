// terrain.h - large-map terrain: procedural island heightmap
// (temperate / snow / desert biomes, game/biome.h), prop
// scatter (trees/rocks/bushes/grass), and battle-royale layout
// helpers (spawns, loot, initial zone) for the BR mode.
//
// Namespace: ne::game, beside player.h / gamemode.h. Z-up, metres,
// terrain centred on the origin: x,y in [-size/2, +size/2].
//
// How it plugs in (wired in lobby_app EnsureMapLoaded, config
// game.terrain / game.terrainSeed / game.terrainSize):
//   game::TerrainParams tp; tp.seed = ...; tp.sizeMeters = ...;
//   game::TerrainMap tm = game::BuildTerrainMap(tp);
//   session.match.hasZoneSeed = true;
//   session.match.zoneCenter = tm.zone.center;
//   session.match.zoneRadius = tm.zone.radius;
//   session.match.spawnPoints = tm.spawnPoints;
//   session.match.lootPoints = tm.lootPoints;
//   session.map = game::ToLoadedMap(tm);
// ToLoadedMap synthesises the assets::MapData MapSession reads
// (bounds, spawns) and converts surfaces to app::MapSurfaceMesh,
// so terrain mode needs no map_app changes beyond the MatchConfig
// overrides above. Player/bot movement, hitscan, projectiles and
// LOS all go through physics::World, which consults the
// heightfield alongside brushes.
//
// Collision: Terrain derives from physics::Heightfield.
// BuildTerrainMap installs it into TerrainMap::world (shared_ptr,
// so the heightfield outlives every copy of the world) and adds
// box brushes for tree trunks / rocks. Walking uphill/downhill,
// grounded, slope limit + slide, bullet/LOS raycasts and
// GroundHeight all work through the existing World API. Canopies,
// bushes and grass have no collision (documented at AddPropCollision).
//
// Rendering: TerrainVertex is app::MapRenderVertex (pos/normal/uv/
// tangent, 48 bytes) with color[4] appended at offset 48. The
// current renderer uploads MapRenderVertex with a flat material
// colour, so ToLoadedMap strips the colour and the per-surface
// materialName/color carry the look instead: by default
// BuildTerrainMap emits per-chunk material-bucket surfaces
// (terrain/sand, terrain/grass, terrain/dirt, terrain/rock,
// terrain/snow, terrain/seabed + props/* + terrain/water) with
// real LOD1..3 variants in TerrainMap::surfaceLods (terrain
// chunks rebuilt at lodStep 2/4/8; props/buildings/roads
// tile-split then vertex-cluster decimated, scene/mesh_lod.h),
// which ToLoadedMap carries into LoadedMap::surfaceLods for the
// renderer's addMeshLod uploads. When the GPU path learns vertex
// colour (stride 64, COLOR at offset 48, multiply into baseColor),
// switch TerrainMapOptions::meshMode to VertexColorChunks for
// smooth sand->grass->rock->snow blends and per-chunk culling
// bounds; the bucket mode is the flat-colour fallback.
//
// Towns/buildings (game/buildings.h, config game.buildings):
// BuildTerrainMap first lays out procedural towns on flat land
// spots (flattening a pad per town, before meshing/scatter), then
// merges building geometry into surfaces, building brushes into
// world, clears props out of houses/compounds/streets, keeps
// spawns/outdoor loot out of footprints, and exposes indoor loot
// points + minimap markers for MapSession (match.buildingLootPoints
// / match.minimapMarkers, wired in lobby_app EnsureMapLoaded).
//
// Roads/bridges/boats (game/roads.h, game/water.h, config
// game.roads / game.boats): after the town pads, a dirt road
// network is routed between towns (A* over slope/water/building
// cost), land segments flattened into the heightfield, water
// inlet crossings raised as bridges (deck + rails + piers, deck
// and rail collision brushes), props cleared off the ribbon,
// minimap road lines + shoreline boat spawns exposed for
// MapSession (match.minimapRoadLines / match.boatSpawns).
// Swimming and boat driving live in game/water.h, ticked by
// MapSession against match.waterLevel.
//
// Determinism: same params -> same heights, props, spawns, loot
// (seeded splitmix64 + value noise, no rand()/time). Server and
// client can generate independently and agree.
//
// Known limits: no world border past the square's
// edge (zone damage is the soft wall), canopy/bush/grass have no
// collision, and BuildTerrainMap at defaults takes ~1 s (generate
// on a loading screen / job, not mid-frame).
#pragma once

#include <core/engine.h> // ne::Log
#include <core/math.h>
#include <physics/physics.h>

#include "biome.h"     // biome palettes / prop profiles / map presets
#include "buildings.h" // towns/houses on the island
#include "roads.h"     // dirt roads + bridges between towns

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace ne::app {
struct MapSurfaceMesh; // app/map_app.h; conversion defined in .cpp
struct LoadedMap;
} // namespace ne::app

namespace ne::game {

// ---- heightmap -------------------------------------------------------------

struct TerrainParams {
    uint32_t seed = 1337;      // config game.terrainSeed
    float sizeMeters = 800.0f; // config game.terrainSize, square
    int resolution = 257;      // samples per side (2^n+1 for LOD)
    float maxHeight = 60.0f;   // peak height above water, metres
    float waterLevel = 0.0f;
    float seaFloorDepth = 10.0f; // how far below water edges drop
    // Shape: fBm value noise, island falloff to the sea floor.
    float noiseFeatures = 5.0f; // noise cells across an 800 m map;
                                // scaled by size so hill wavelength
                                // (and slope) is size-invariant
    int octaves = 5;
    float falloffStart = 0.45f; // radius fraction where falloff begins
    float falloffPower = 2.0f;
    float ridgeMix = 0.35f; // 0 = rolling hills, 1 = sharp ridges
    // Optional flat disc at the centre (warmup / spawn plateau).
    // 0 = off. Flattened after generation, before meshing.
    float centrePlateauRadius = 0.0f;
    // Biome variant (game/biome.h): palette + classification
    // thresholds travel with the params so ColorAt / material
    // buckets / SurfaceAt all agree (snow map = white fields +
    // Snow surface, desert = sand buckets + Sand surface).
    BiomeKind biome = BiomeKind::Temperate;
    TerrainPalette palette = TemperatePalette();
    float elevationPower = 1.7f; // lowland/peak balance curve
    // Desert dune ridging: anisotropic sine ridges folded into
    // the heightfield (0 = off). Amplitude metres, wavelength
    // metres crest-to-crest, direction = crest travel heading.
    float duneAmplitude = 0.0f;
    float duneWavelength = 46.0f;
    float duneDirectionDeg = 24.0f;
};

// Terrain params for a catalog preset + optional custom seed
// (0 = preset seed). The one place preset -> generator mapping
// lives; PLAY, custom matches and config all go through it.
TerrainParams TerrainParamsForPreset(const MapPreset& preset,
                                     uint32_t seedOverride = 0);
// Measured preview for the PLAY card: builds the heightfield at
// low resolution (default 65) and reports real land/peak/slope
// for the effective seed. Cheap (<1 ms); cache per map+seed.
MapPreviewStats ComputeMapPreviewStats(const MapPreset& preset,
                                       uint32_t seedOverride = 0,
                                       int resolution = 65);

struct TerrainStats {
    float minHeight = 0, maxHeight = 0;
    float landFraction = 0;   // samples above water
    float meanLandHeight = 0; // above water
    float maxSlopeDeg = 0;
};

class Terrain : public physics::Heightfield,
                public std::enable_shared_from_this<Terrain> {
public:
    Terrain() = default;

    // Procedural island. Replaces any previous heights.
    bool Generate(const TerrainParams& params);
    // Explicit heights (tests, editor, loaded data): row-major
    // resolution*resolution, index = iy*resolution + ix, ix -> x
    // from -size/2, iy -> y from -size/2. Heights are metres.
    bool SetHeights(std::vector<float> heights, float sizeMeters,
                    float waterLevel);
    // Raw little-endian float32 grid, resolution*resolution values,
    // height = value*heightScale + heightOffset (scale 1 = metres,
    // or bake a 0..1 map with scale = maxHeight).
    bool LoadRawFloatFile(const std::string& path, float sizeMeters,
                          int resolution, float heightScale = 1.0f,
                          float heightOffset = 0.0f,
                          std::string* error = nullptr);
    // PGM (P5 binary / P2 ascii, 8- or 16-bit). Pixel 0 maps to
    // waterLevel-seaFloorDepth, maxval to waterLevel+maxHeight.
    // Image row 0 is +Y (north), so the map reads like a picture.
    bool LoadPgmFile(const std::string& path, const TerrainParams& params,
                     std::string* error = nullptr);
    bool SaveRawFloatFile(const std::string& path,
                          std::string* error = nullptr) const;

    bool valid() const { return resolution_ >= 2 && !heights_.empty(); }
    const TerrainParams& params() const { return params_; }
    int resolution() const { return resolution_; }
    float sizeMeters() const { return size_; }
    float cellSize() const {
        return resolution_ > 1 ? size_ / float(resolution_ - 1) : size_;
    }
    float waterLevel() const { return params_.waterLevel; }
    const std::vector<float>& heights() const { return heights_; }
    TerrainStats Stats() const;

    // Sampling. HeightAt clamps to the edge outside the field;
    // Contains() is the coverage test collision uses.
    float HeightAt(float x, float y) const override;
    bool Contains(float x, float y) const override {
        float h = size_ * 0.5f;
        return valid() && x >= -h && x <= h && y >= -h && y <= h;
    }
    Bounds HeightfieldBounds() const override;
    Vec3 NormalAt(float x, float y) const override;
    // Gradient (dh/dx, dh/dy); SlopeAt is its magnitude (rise/run,
    // tan of the slope angle), SlopeDegAt the angle itself.
    Vec2 GradientAt(float x, float y) const;
    float SlopeAt(float x, float y) const {
        Vec2 g = GradientAt(x, y);
        return std::sqrt(g.x * g.x + g.y * g.y);
    }
    float SlopeDegAt(float x, float y) const {
        return RadToDeg(std::atan(SlopeAt(x, y)));
    }
    bool IsUnderwater(float x, float y) const {
        return HeightAt(x, y) < params_.waterLevel;
    }
    bool IsUnderwater(Vec3 p) const {
        return p.z < params_.waterLevel && IsUnderwater(p.x, p.y);
    }
    // Feet position on the surface.
    Vec3 GroundPoint(float x, float y, float lift = 0.0f) const {
        return {x, y, HeightAt(x, y) + lift};
    }
    // Exact grid walk (DDA over heightfield cells, quadratic solve
    // against the bilinear patch in each cell) - no marching step
    // can tunnel through a ridge, and long BR sight-lines stay
    // cheap. dir need not be normalized. A ray starting below the
    // surface reports no hit, as in physics::Heightfield.
    bool RaycastHeightfield(const physics::Ray& ray,
                            physics::Hit& out) const override;
    physics::Hit RaycastTerrain(Vec3 origin, Vec3 dir,
                                float maxDist = 1e6f) const;
    physics::Surface SurfaceAt(float x, float y) const override;
    float RayStep() const override { return cellSize() * 0.5f; }
    float MaxGradient() const override { return maxGradient_; }
    // Vertex colour by height/slope: seabed, sand, grass (with
    // dry/wet variation), dirt, rock, snow. Also the bucket
    // classifier's palette; see TerrainMaterialAt.
    Color ColorAt(float x, float y) const;

    // Flatten a disc to targetHeight with a smooth rim (spawn
    // plateau, building pad). Call before meshing/scatter; the
    // heightfield reads heights live so collision follows.
    void FlattenDisc(float cx, float cy, float radius,
                     float targetHeight, float blendWidth = 8.0f);
    // Flatten a capsule along segment a->b (z = target height at
    // each end, interpolated) with a smooth rim: road carving
    // (game/roads.h). Bbox-limited, unlike FlattenDisc.
    void FlattenSegment(Vec3 a, Vec3 b, float halfWidth,
                        float blendWidth = 5.0f);

    // Install into a physics world. Requires shared ownership
    // (Terrain::Create / make_shared); returns false + logs when
    // called on a stack Terrain, whose lifetime the world could
    // not guarantee. BuildTerrainMap handles this for you.
    bool InstallInWorld(physics::World& world,
                        float maxWalkSlopeDeg = 50.0f) const;
    static std::shared_ptr<Terrain> Create(const TerrainParams& params);

private:
    void RecomputeDerived();
    float SampleGrid(int ix, int iy) const {
        ix = std::clamp(ix, 0, resolution_ - 1);
        iy = std::clamp(iy, 0, resolution_ - 1);
        return heights_[(size_t)iy * resolution_ + ix];
    }

    TerrainParams params_;
    std::vector<float> heights_;
    int resolution_ = 0;
    float size_ = 0.0f;
    float minHeight_ = 0.0f, maxHeight_ = 0.0f;
    float maxGradient_ = 1.0f;
};

// Material bucket for a point: "terrain/sand" | "terrain/grass" |
// "terrain/dirt" | "terrain/rock" | "terrain/snow" |
// "terrain/seabed". Names carry keywords MapMaterialColor already
// knows, so even the flat-colour fallback reads right.
const char* TerrainMaterialAt(const Terrain& terrain, float x, float y);
// Flat bucket colour. The palette overload is what biome maps
// use; the name-only form is the temperate default palette.
Color TerrainMaterialColor(const std::string& materialName,
                           const TerrainPalette& palette);
Color TerrainMaterialColor(const std::string& materialName);

// ---- meshes ------------------------------------------------------------------

// pos/normal/uv/tangent identical to app::MapRenderVertex, then
// color. Winding is CCW seen from outside (map_import convention,
// FrontCounterClockwise rasterizer). UVs are world-planar metres/8
// so a tiling ground texture drops in later.
struct TerrainVertex {
    float pos[3] = {0, 0, 0};
    float normal[3] = {0, 0, 1};
    float uv[2] = {0, 0};
    float tangent[4] = {1, 0, 0, 1};
    float color[4] = {1, 1, 1, 1};
};
struct TerrainMesh {
    std::string materialName;
    std::vector<TerrainVertex> vertices;
    std::vector<uint32_t> indices;
    Bounds bounds{};
    Color color{0.6f, 0.6f, 0.6f, 1.0f}; // flat fallback colour
    size_t TriangleCount() const { return indices.size() / 3; }
};

enum class TerrainMeshMode : uint8_t {
    // Per-chunk material buckets with real LOD variants (lodStep
    // 2/4/8 rebuilds of the same chunk): flat colours like
    // MaterialBuckets, but per-chunk bounds so frustum/distance
    // culling, LOD pick and shadow culling work per chunk.
    ChunkedMaterialLods,
    MaterialBuckets,   // whole-map flat-colour buckets, no LODs
    VertexColorChunks, // chunked, needs vertex-colour GPU path
};

// LOD variants for one surface, parallel to TerrainMap::surfaces
// (variants[lod-1], lod 1..3; has[] false = no variant at that
// level, renderer falls back to the nearest lower mesh).
struct TerrainSurfaceLods {
    TerrainMesh variants[3];
    bool has[3] = {false, false, false};
    int VariantCount() const {
        return (has[0] ? 1 : 0) + (has[1] ? 1 : 0) + (has[2] ? 1 : 0);
    }
};

// Chunked grid, lodStep 1 = full res, 2/4/8 decimated (sampled
// heights, normals still from the full field). One mesh per chunk
// (chunkCells x chunkCells cells), bounds per chunk for culling.
std::vector<TerrainMesh> BuildTerrainChunks(const Terrain& terrain,
                                            int chunkCells = 64,
                                            int lodStep = 1);
// One mesh per material bucket (triangle classified at its
// centroid), lodStep as above. Vertex colours are still filled.
std::vector<TerrainMesh> BuildTerrainMaterialMeshes(
    const Terrain& terrain, int lodStep = 1);
// Chunked material buckets with LOD variants: for every chunk
// (chunkCells x chunkCells cells) and every material present in
// it at full res, one base mesh plus lodStep 2/4/8 rebuilds of
// the same chunk region classified the same way. Returns base
// meshes in `bases` and their variants in `lods` (parallel
// vectors, same size). A variant is absent only when the coarse
// classification produced no triangles of that material in the
// chunk. Neighbouring chunks at different LODs share seam
// vertices only at the coarser step (T-junctions): hairline
// cracks are possible on steep seams, the standard chunked-LOD
// trade-off without skirts.
void BuildTerrainChunkMaterialLods(
    const Terrain& terrain, int chunkCells,
    std::vector<TerrainMesh>& bases,
    std::vector<TerrainSurfaceLods>& lods);
// Vertex-clustering decimation variants (scene/mesh_lod.h) for a
// merged prop/building/road mesh, category picked from the
// material name (props/*, buildings/*, roads/*). Empty has[]
// when the mesh is too small or does not shrink.
TerrainSurfaceLods BuildDecimatedSurfaceLods(const TerrainMesh& mesh);
// Flat water plane at waterLevel, oversized past the island edge
// so the horizon is water, not void. No collision; alpha in color
// (renderer must blend for it to be translucent).
TerrainMesh BuildWaterMesh(const Terrain& terrain, float oversize = 1.6f);

// Strip vertex colour into the renderer's current vertex format.
app::MapSurfaceMesh ToMapSurfaceMesh(const TerrainMesh& mesh);

// ---- props -------------------------------------------------------------------

enum class PropType : uint8_t {
    Tree, Pine, Rock, Bush, Grass,
    Cactus,   // desert: trunk+arms, collision
    DeadTree, // desert/snow snag: bare trunk+branches, collision
    Count
};
const char* PropTypeName(PropType type);

struct PropInstance {
    PropType type = PropType::Tree;
    Vec3 position;      // base, z = terrain height (sunk slightly)
    float yawDeg = 0.0f;
    float scale = 1.0f;
    float radius = 0.3f; // trunk/rock collision radius, metres
    float height = 5.0f; // overall height, metres
};

struct PropScatterParams {
    uint32_t seed = 0; // 0 = derive from terrain seed
    // Caps (merged geometry + collision brushes stay bounded).
    int maxTrees = 700;   // broadleaf
    int maxPines = 500;
    int maxCacti = 0;
    int maxDeadTrees = 60;
    int maxRocks = 400;
    int maxBushes = 700;
    int maxGrass = 3500;
    float spacing = 9.0f;      // jittered-grid cell, woody props
    float grassSpacing = 3.5f; // jittered-grid cell, grass tufts
    float forestNoiseScale = 90.0f; // metres per forest-cluster cell
    // Biome pick weights (game/biome.h PropProfile). BuildTerrainMap
    // overwrites caps/spacing/weights from the terrain biome
    // unless the caller sets fromBiomeProfile=false (tests that
    // hand-tune scatter). Palette colours the merged meshes.
    float treeWeight = 1.5f, pineWeight = 0.75f;
    float cactusWeight = 0.0f, deadTreeWeight = 0.08f;
    float rockWeight = 0.35f, bushWeight = 0.55f;
    float grassDensity = 1.0f;
    bool fromBiomeProfile = true;
    BiomeKind biome = BiomeKind::Temperate;
    TerrainPalette palette = TemperatePalette();
};

// Scatter params from a biome prop profile (caps/weights/spacing
// + palette). Seed stays 0 = derive from the terrain seed.
PropScatterParams PropScatterParamsForBiome(BiomeKind biome);

// Deterministic scatter: jittered grid (min spacing by construction),
// density from a forest-cluster noise mask, rejected underwater /
// on beaches (trees) / on steep slopes / above the snow line
// (thinned). No prop stands in water.
std::vector<PropInstance> ScatterProps(const Terrain& terrain,
                                       const PropScatterParams& params);

// Merged geometry per material (props/trunk, props/canopy,
// props/pine, props/rock, props/bush, props/grass), instance
// transforms baked, per-instance tint in vertex colour. Procedural
// parts: tapered trunk cylinder + icosahedron canopy blobs, pine
// trunk + stacked cones, deformed icosahedron rock, squashed
// canopy bush, crossed-quad grass (both windings, no cull needed).
std::vector<TerrainMesh> BuildPropMeshes(
    const std::vector<PropInstance>& props,
    const TerrainPalette& palette);
std::vector<TerrainMesh> BuildPropMeshes(
    const std::vector<PropInstance>& props);

// Collision brushes into the world: tree/pine trunk box (to ~60%
// height, canopy is shoot-through), rock box. Bush/grass none.
// Returns brushes added; maxColliders caps the brush count the
// raycast/movement loops iterate. Props are visited in a hashed
// spatial order, so a cap thins colliders evenly across the map
// instead of stripping one side. Default cap covers default
// scatter (trees+pines+rocks).
int AddPropCollision(physics::World& world,
                     const std::vector<PropInstance>& props,
                     int maxColliders = 2400);

// Axis-aligned-in-yaw box brush (prop trunks, crates, pads).
physics::Brush MakeBoxBrush(Vec3 center, Vec3 halfExtents, float yawDeg,
                            physics::Surface surface);

// ---- large-map BR layout -----------------------------------------------------

struct ZoneSeed {
    Vec3 center;       // land centroid, z = terrain height there
    float radius = 0;  // covers the landmass, not the water corners
};

// Initial zone: centre = centroid of above-water samples, radius =
// farthest land sample from it (x1.02), capped at size/2.
ZoneSeed InitialZone(const Terrain& terrain);

// N spawn points on land (above water + margin, slope < maxSlope),
// stratified around a ring + random candidates, min separation
// enforced then relaxed in passes so N points come back whenever
// the island has room. z = terrain height. Deterministic in seed.
// avoidProps (optional): points keep clear of prop collision
// footprints, so nobody spawns inside a tree trunk / rock.
std::vector<Vec3> GenerateSpawnPoints(
    const Terrain& terrain, int count, uint32_t seed,
    float minSeparation = 0.0f, float maxSlopeDeg = 25.0f,
    const std::vector<PropInstance>* avoidProps = nullptr);
// Loot points: ~60% near a random prop (1.5-4.5 m away, where a
// crate reads as "someone was here"), rest random land; same land/
// slope/separation rules as spawns.
std::vector<Vec3> GenerateLootPoints(
    const Terrain& terrain, const std::vector<PropInstance>& props,
    int count, uint32_t seed, float minSeparation = 10.0f,
    float maxSlopeDeg = 30.0f);
// One random land point (rejection sampling, grid-scan fallback).
// Returns false only when the terrain has no qualifying land.
bool RandomLandPoint(const Terrain& terrain, uint32_t& rngState,
                     Vec3& out, float minHeightAboveWater = 0.4f,
                     float maxSlopeDeg = 30.0f);

// ---- whole-map assembly ------------------------------------------------------

struct TerrainMapOptions {
    TerrainMeshMode meshMode = TerrainMeshMode::ChunkedMaterialLods;
    int chunkCells = 32; // chunked modes: cells per chunk side
    int lodStep = 1;     // MaterialBuckets/VertexColorChunks base
    // Build LOD1..3 variants: terrain chunk rebuilds (lodStep
    // 2/4/8) + prop/building/road decimation, and tile-split the
    // merged prop/building/road meshes (tileSize metres) so each
    // tile culls/LODs on its own bounds.
    bool buildLods = true;
    float lodTileSize = 128.0f;
    bool includeWater = true;
    bool includeProps = true;
    bool propCollision = true;
    float maxWalkSlopeDeg = 50.0f;
    int spawnCount = 32;
    int lootCount = 64; // outdoor loot points (indoor is separate)
    uint32_t layoutSeed = 0; // 0 = derive from terrain seed
    // Procedural towns (config game.buildings -> townCount:
    // -1 auto, 0 off, N towns). Enabled by default.
    BuildingParams buildings;
    // Dirt roads + bridges between towns (config game.roads).
    RoadParams roads;
    int boatCount = 4; // shoreline speedboat spawns (game.boats)
};

struct TerrainMap {
    std::shared_ptr<Terrain> terrain; // keeps heightfield alive
    std::vector<TerrainMesh> surfaces; // terrain + water + props
    // LOD1..3 variants, parallel to surfaces (same size whenever
    // surfaces is non-empty; has[] all false = LOD0 only).
    std::vector<TerrainSurfaceLods> surfaceLods;
    physics::World world;              // heightfield + prop brushes
    std::vector<PropInstance> props;
    BuildingSet buildings; // towns/houses/compounds/crates/loot
    std::vector<Vec3> spawnPoints;
    std::vector<Vec3> lootPoints;         // outdoor crates
    std::vector<Vec3> buildingLootPoints; // inside buildings
    std::vector<MinimapMarker> minimapMarkers; // towns + buildings
    RoadNetwork roads;               // dirt roads + bridge spans
    std::vector<BoatSpawn> boatSpawns; // shoreline speedboats
    Vec3 spawn;          // player spawn (first spawn point)
    float spawnYawDeg = 0.0f; // facing the island centre
    ZoneSeed zone;
    Bounds bounds{}; // xy = terrain square, z = min..max height
    bool valid() const { return terrain && terrain->valid(); }
};

// Generate + scatter + mesh + collide + layout, one call. Logs a
// one-line summary (seed, land %, props, triangles, spawns).
TerrainMap BuildTerrainMap(const TerrainParams& params,
                           const PropScatterParams& propParams = {},
                           const TerrainMapOptions& options = {});

// Convert to the LoadedMap MapSession consumes: synthesised
// MapData (bounds/spawns for StartMatch, surfaces mirrored),
// converted surfaces (vertex colour stripped), world copied
// (heightfield shared_ptr copies with it), spawn set. The
// TerrainMap must outlive nothing - the LoadedMap is self-contained
// except that its world shares the Terrain heightfield.
app::LoadedMap ToLoadedMap(const TerrainMap& terrainMap);

} // namespace ne::game
