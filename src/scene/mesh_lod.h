// mesh_lod.h - CPU mesh decimation + spatial tiling for real LOD
// variant meshes (the geometry half of scene/perf.h's LOD pick;
// render/perf_plan.h resolves which variant a frame draws).
//
// Two operations, both headless and deterministic:
//   - DecimateMesh: vertex-clustering simplification. Vertices
//     falling in one grid cell (cellSize metres) collapse to their
//     centroid (attributes from the first vertex in the cell,
//     normal = normalised average). Triangles that degenerate or
//     duplicate an earlier triangle are dropped. Clustering is
//     crude next to quadric edge collapse, but it is robust on the
//     merged, non-manifold, duplicated-vertex geometry the
//     generators emit (props/buildings/roads/authored brushes),
//     where edge-collapse simplifiers crack or need welding first.
//     At LOD distances (perf.h thresholds) the silhouette error of
//     a sub-metre cell is sub-pixel.
//   - SplitMeshTiles: cut a merged whole-map mesh into spatial
//     tiles (triangle centroid -> tile) so culling/LOD/shadow
//     culling get per-tile bounds instead of one map-sized box
//     whose centre distance means nothing. Triangles are not
//     clipped at tile borders; a long triangle lives in one tile
//     and the tile bounds grow to contain it.
//
// Vertex type is duck-typed: float pos[3], float normal[3]
// (game::TerrainVertex, app::MapRenderVertex). Z-up metres.
#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <unordered_map>
#include <utility>
#include <vector>

#include "../core/math.h"
#include "perf.h" // LodCategory

namespace ne::lod {

template <typename Vertex>
struct MeshData {
    std::vector<Vertex> vertices;
    std::vector<uint32_t> indices;
    Bounds bounds{};
    size_t TriangleCount() const { return indices.size() / 3; }
    bool empty() const { return indices.empty(); }
};

// Absolute clustering cell (metres) per category/LOD. Absolute,
// not bounds-relative: a merged prop surface spans the map, but a
// tree canopy is the same size wherever it stands. LOD1 cells are
// ~1/4 of the detail that reads at the LOD1 threshold distance;
// each step doubles. Terrain never decimates this way (it rebuilds
// from the heightfield at lodStep 2/4/8); its row is for roads.
inline float DecimationCellSize(perf::LodCategory category, int lod) {
    lod = std::clamp(lod, 1, 3);
    float base = 0.3f;
    switch (category) {
    case perf::LodCategory::Terrain:   base = 0.6f;  break; // roads
    case perf::LodCategory::Prop:      base = 0.35f; break;
    case perf::LodCategory::Building:  base = 0.25f; break;
    case perf::LodCategory::Character: base = 0.06f; break;
    }
    return base * float(1 << (lod - 1));
}

namespace detail {
struct CellKey {
    int32_t x, y, z;
    bool operator==(const CellKey& o) const {
        return x == o.x && y == o.y && z == o.z;
    }
};
struct CellHash {
    size_t operator()(const CellKey& k) const {
        uint64_t h = uint64_t(uint32_t(k.x)) * 0x9E3779B97F4A7C15ull;
        h ^= uint64_t(uint32_t(k.y)) * 0xC2B2AE3D27D4EB4Full;
        h ^= uint64_t(uint32_t(k.z)) * 0x165667B19E3779F9ull;
        h ^= h >> 29;
        return size_t(h);
    }
};
inline int32_t CellCoord(float v, float invCell) {
    float c = std::floor(v * invCell);
    if (!(c > -2.0e9f)) return -2000000000;
    if (c > 2.0e9f) return 2000000000;
    return int32_t(c);
}
inline void Expand(Bounds& b, Vec3 p, bool& first) {
    if (first) {
        b.mins = b.maxs = p;
        first = false;
        return;
    }
    b.mins.x = std::min(b.mins.x, p.x);
    b.mins.y = std::min(b.mins.y, p.y);
    b.mins.z = std::min(b.mins.z, p.z);
    b.maxs.x = std::max(b.maxs.x, p.x);
    b.maxs.y = std::max(b.maxs.y, p.y);
    b.maxs.z = std::max(b.maxs.z, p.z);
}
} // namespace detail

// Vertex-clustering decimation. Returns false (out untouched
// semantics: out is cleared) when the result would be empty or
// not actually smaller - the caller then registers no variant and
// that LOD falls back to the next-lower mesh, which is always
// correct. `minSaving` is the required triangle reduction
// fraction (0.08 = at least 8% fewer triangles).
template <typename Vertex>
bool DecimateMesh(const std::vector<Vertex>& vertices,
                  const std::vector<uint32_t>& indices, float cellSize,
                  MeshData<Vertex>& out, float minSaving = 0.08f) {
    out = MeshData<Vertex>{};
    if (vertices.empty() || indices.size() < 3 || !(cellSize > 0.0f))
        return false;
    const float invCell = 1.0f / cellSize;
    struct Accum {
        Vertex vertex;          // first vertex: attributes
        double pos[3] = {0, 0, 0};
        double normal[3] = {0, 0, 0};
        uint32_t count = 0;
    };
    std::unordered_map<detail::CellKey, uint32_t, detail::CellHash> cells;
    cells.reserve(vertices.size() * 2);
    std::vector<Accum> accums;
    std::vector<uint32_t> remap(vertices.size(), 0);
    for (size_t i = 0; i < vertices.size(); ++i) {
        const Vertex& v = vertices[i];
        detail::CellKey key{detail::CellCoord(v.pos[0], invCell),
                            detail::CellCoord(v.pos[1], invCell),
                            detail::CellCoord(v.pos[2], invCell)};
        auto it = cells.find(key);
        uint32_t slot;
        if (it == cells.end()) {
            slot = uint32_t(accums.size());
            cells.emplace(key, slot);
            Accum a;
            a.vertex = v;
            accums.push_back(a);
        } else {
            slot = it->second;
        }
        Accum& a = accums[slot];
        for (int k = 0; k < 3; ++k) {
            a.pos[k] += v.pos[k];
            a.normal[k] += v.normal[k];
        }
        ++a.count;
        remap[i] = slot;
    }
    out.vertices.reserve(accums.size());
    bool first = true;
    for (Accum& a : accums) {
        Vertex v = a.vertex;
        const double inv = 1.0 / double(a.count);
        for (int k = 0; k < 3; ++k) v.pos[k] = float(a.pos[k] * inv);
        Vec3 n{float(a.normal[0]), float(a.normal[1]),
               float(a.normal[2])};
        if (n.Length() > 1e-6f) {
            n = n.Normalized();
            v.normal[0] = n.x; v.normal[1] = n.y; v.normal[2] = n.z;
        }
        detail::Expand(out.bounds, {v.pos[0], v.pos[1], v.pos[2]}, first);
        out.vertices.push_back(v);
    }
    // Remap triangles, dropping degenerate + duplicate (same three
    // slots, same winding - opposite-winding pairs are intentional
    // double-sided geometry, e.g. crossed-quad grass, and stay).
    std::unordered_map<uint64_t, uint8_t> seen;
    seen.reserve(indices.size() / 3 * 2);
    out.indices.reserve(indices.size());
    for (size_t t = 0; t + 2 < indices.size(); t += 3) {
        uint32_t a = indices[t], b = indices[t + 1], c = indices[t + 2];
        if (a >= vertices.size() || b >= vertices.size() ||
            c >= vertices.size())
            continue; // corrupt input index: drop, never crash
        uint32_t ra = remap[a], rb = remap[b], rc = remap[c];
        if (ra == rb || rb == rc || ra == rc) continue;
        // Canonical rotation (smallest slot first), winding kept.
        uint32_t s[3] = {ra, rb, rc};
        if (s[1] < s[0] && s[1] < s[2]) {
            s[0] = rb; s[1] = rc; s[2] = ra;
        } else if (s[2] < s[0] && s[2] < s[1]) {
            s[0] = rc; s[1] = ra; s[2] = rb;
        }
        // 21 bits per slot covers 2M clustered vertices; beyond
        // that duplicates may slip through (harmless).
        uint64_t key = (uint64_t(s[0] & 0x1FFFFF) << 42) |
                       (uint64_t(s[1] & 0x1FFFFF) << 21) |
                       uint64_t(s[2] & 0x1FFFFF);
        if (!seen.emplace(key, 1).second) continue;
        out.indices.push_back(ra);
        out.indices.push_back(rb);
        out.indices.push_back(rc);
    }
    const size_t inTris = indices.size() / 3;
    const size_t outTris = out.TriangleCount();
    if (outTris == 0 ||
        double(outTris) > double(inTris) * (1.0 - double(minSaving))) {
        out = MeshData<Vertex>{};
        return false;
    }
    return true;
}

// Split into XY tiles of tileSize metres (triangle centroid picks
// the tile; vertices are duplicated per tile, indices rebased).
// A mesh already inside one tile comes back as a single tile
// (bounds recomputed from the geometry). Tiles with no triangles
// are omitted; order is deterministic (sorted by tile x, then y).
template <typename Vertex>
std::vector<MeshData<Vertex>> SplitMeshTiles(
    const std::vector<Vertex>& vertices,
    const std::vector<uint32_t>& indices, float tileSize) {
    std::vector<MeshData<Vertex>> out;
    if (vertices.empty() || indices.size() < 3 || !(tileSize > 0.0f))
        return out;
    // A mesh that already fits in one tile stays one tile, even
    // when it straddles a tile-grid line (small authored maps
    // centred on the origin must not split into quadrants).
    {
        Bounds bounds{};
        bool first = true;
        for (const Vertex& v : vertices)
            detail::Expand(bounds, {v.pos[0], v.pos[1], v.pos[2]},
                           first);
        if (bounds.maxs.x - bounds.mins.x <= tileSize &&
            bounds.maxs.y - bounds.mins.y <= tileSize) {
            MeshData<Vertex> single;
            single.vertices = vertices;
            single.indices = indices;
            single.bounds = bounds;
            out.push_back(std::move(single));
            return out;
        }
    }
    const float invTile = 1.0f / tileSize;
    struct Tile {
        int32_t tx, ty;
        MeshData<Vertex> mesh;
        std::unordered_map<uint32_t, uint32_t> remap;
        bool first = true;
    };
    std::vector<Tile> tiles;
    std::unordered_map<uint64_t, size_t> tileIndex;
    for (size_t t = 0; t + 2 < indices.size(); t += 3) {
        uint32_t idx[3] = {indices[t], indices[t + 1], indices[t + 2]};
        if (idx[0] >= vertices.size() || idx[1] >= vertices.size() ||
            idx[2] >= vertices.size())
            continue;
        float cx = 0.0f, cy = 0.0f;
        for (uint32_t i : idx) {
            cx += vertices[i].pos[0];
            cy += vertices[i].pos[1];
        }
        int32_t tx = detail::CellCoord(cx / 3.0f, invTile);
        int32_t ty = detail::CellCoord(cy / 3.0f, invTile);
        uint64_t key = (uint64_t(uint32_t(tx)) << 32) |
                       uint64_t(uint32_t(ty));
        auto it = tileIndex.find(key);
        size_t slot;
        if (it == tileIndex.end()) {
            slot = tiles.size();
            tileIndex.emplace(key, slot);
            tiles.push_back(Tile{tx, ty, {}, {}, true});
        } else {
            slot = it->second;
        }
        Tile& tile = tiles[slot];
        for (uint32_t i : idx) {
            auto rit = tile.remap.find(i);
            uint32_t local;
            if (rit == tile.remap.end()) {
                local = uint32_t(tile.mesh.vertices.size());
                tile.remap.emplace(i, local);
                tile.mesh.vertices.push_back(vertices[i]);
                const Vertex& v = vertices[i];
                detail::Expand(tile.mesh.bounds,
                               {v.pos[0], v.pos[1], v.pos[2]},
                               tile.first);
            } else {
                local = rit->second;
            }
            tile.mesh.indices.push_back(local);
        }
    }
    std::sort(tiles.begin(), tiles.end(),
              [](const Tile& a, const Tile& b) {
                  return a.tx != b.tx ? a.tx < b.tx : a.ty < b.ty;
              });
    out.reserve(tiles.size());
    for (Tile& tile : tiles)
        if (!tile.mesh.empty()) out.push_back(std::move(tile.mesh));
    return out;
}

// Decimated variants LOD1..3 for one mesh. has[lod-1] is false
// when that level did not shrink enough (small/simple mesh): the
// renderer then resolves to the nearest lower variant or LOD0.
// Meshes under minTriangles get no variants at all - the variant
// upload would cost more memory than the triangles it saves.
template <typename Vertex>
struct LodSet {
    MeshData<Vertex> variants[3];
    bool has[3] = {false, false, false};
    int VariantCount() const {
        return (has[0] ? 1 : 0) + (has[1] ? 1 : 0) + (has[2] ? 1 : 0);
    }
};

template <typename Vertex>
LodSet<Vertex> BuildDecimatedLods(const std::vector<Vertex>& vertices,
                                  const std::vector<uint32_t>& indices,
                                  perf::LodCategory category,
                                  size_t minTriangles = 64) {
    LodSet<Vertex> set;
    if (indices.size() / 3 < minTriangles) return set;
    for (int lod = 1; lod <= 3; ++lod) {
        set.has[lod - 1] = DecimateMesh(
            vertices, indices, DecimationCellSize(category, lod),
            set.variants[lod - 1]);
    }
    return set;
}

} // namespace ne::lod
