// perf.h - headless performance pass: distance LOD, frustum-cull
// statistics, draw-call batching, texture/mesh memory report.
//
// Pure data over Bounds + ids (no DX11, no game types), so the
// numbers are unit-testable and benchmarkable without a window:
// the renderer feeds PerfItems (terrain chunks, prop/building
// meshes, bots), gets back visible items grouped into batches and
// a CullStats it can show on the F4 overlay. Spatial partitioning
// lives in core/spatial_grid.h; CullWithGrid uses it so a frame
// only frustum-tests items near the camera instead of the map.
#pragma once

#include <assets/texture.h>
#include <core/math.h>
#include <core/spatial_grid.h>
#include <scene/culling.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace ne::perf {

// ---------------------------------------------------------------- LOD

enum class LodCategory : uint8_t { Terrain, Prop, Building, Character };

struct LodPolicy {
    // Distance at which LOD0->1, 1->2, 2->3 (metres, for an item of
    // referenceRadius). Bigger items hold detail longer: thresholds
    // scale by clamp(radius / referenceRadius, 0.25, 4), a cheap
    // screen-size approximation - a grass tuft drops out long
    // before a warehouse at the same distance.
    float thresholds[3] = {60.0f, 150.0f, 300.0f};
    float cullDistance = 450.0f; // < 0 = never distance-cull
    float referenceRadius = 2.0f;
    float hysteresis = 0.08f;    // fraction, anti-popping band
    // Triangle fraction kept per LOD (estimates for stats/budget;
    // terrain is exact: lodStep 1/2/4/8 quarters each time).
    float triangleScale[4] = {1.0f, 0.45f, 0.18f, 0.05f};
};

inline LodPolicy DefaultLodPolicy(LodCategory c) {
    LodPolicy p;
    switch (c) {
    case LodCategory::Terrain:
        p = {{120.0f, 300.0f, 600.0f}, -1.0f, 32.0f, 0.08f,
             {1.0f, 0.25f, 0.0625f, 0.015625f}};
        break;
    case LodCategory::Prop:
        p = {{60.0f, 150.0f, 300.0f}, 450.0f, 2.0f, 0.08f,
             {1.0f, 0.45f, 0.18f, 0.05f}};
        break;
    case LodCategory::Building:
        // Far buildings become shells, never vanish: a town on the
        // horizon is a landmark (and a drop target).
        p = {{150.0f, 400.0f, 900.0f}, -1.0f, 8.0f, 0.08f,
             {1.0f, 0.6f, 0.35f, 0.2f}};
        break;
    case LodCategory::Character:
        p = {{80.0f, 200.0f, 400.0f}, 700.0f, 1.0f, 0.08f,
             {1.0f, 0.6f, 0.35f, 0.15f}};
        break;
    }
    return p;
}

// Terrain chunk decimation for a LOD (BuildTerrainChunks lodStep).
inline int TerrainLodStep(int lod) { return 1 << std::clamp(lod, 0, 3); }

// Pick LOD 0..3, or -1 when distance-culled. prevLod >= 0 applies
// hysteresis: detail only drops past threshold*(1+h) and only
// returns inside threshold*(1-h), so a camera hovering on a
// boundary does not pop every frame. lodBias > 0 = cheaper
// (quality setting), < 0 = sharper.
inline int PickLod(const LodPolicy& p, float distance, float radius,
                   int prevLod = -1, float lodBias = 0.0f) {
    float sizeScale = std::clamp(
        radius / std::max(p.referenceRadius, 0.01f), 0.25f, 4.0f);
    float d = distance * (1.0f + std::clamp(lodBias, -0.9f, 4.0f));
    if (p.cullDistance > 0.0f) {
        float cull = p.cullDistance * sizeScale;
        float band = prevLod >= 0 ? cull * p.hysteresis : 0.0f;
        if (d > cull + band) return -1;
    }
    int lod = 0;
    for (int i = 0; i < 3; ++i) {
        float t = p.thresholds[i] * sizeScale;
        if (prevLod >= 0)
            t *= (i < prevLod) ? (1.0f - p.hysteresis)
                               : (1.0f + p.hysteresis);
        if (d >= t) lod = i + 1;
    }
    return lod;
}

// ------------------------------------------------------- cull + batch

struct PerfItem {
    int id = 0;
    Bounds bounds{};
    LodCategory category = LodCategory::Prop;
    int materialId = 0; // batch key (with meshId + lod)
    int meshId = 0;
    int triangles = 0;  // LOD0 triangle count
    bool transparent = false;
    int prevLod = -1;   // last frame's LOD, for hysteresis
};

struct VisibleItem {
    int id = 0;
    int lod = 0;
    float distance = 0.0f; // camera to nearest bounds point
    int triangles = 0;     // after LOD scale
    int materialId = 0;
    int meshId = 0;
    bool transparent = false;
};

struct DrawBatch {
    int materialId = 0;
    int meshId = 0;
    int lod = 0;
    bool transparent = false;
    std::vector<int> itemIds; // instances, in draw order
    int triangles = 0;
    float nearestDistance = 0.0f;
};

struct CullStats {
    int tested = 0;           // items frustum/distance tested
    int visible = 0;
    int culledFrustum = 0;
    int culledDistance = 0;
    int lodCounts[4] = {0, 0, 0, 0};
    int64_t trianglesBefore = 0; // visible items at LOD0
    int64_t trianglesAfter = 0;  // visible items at picked LOD
    int drawCallsBefore = 0;     // one per visible item
    int drawCallsAfter = 0;      // one per batch

    float TriangleSaving() const {
        return trianglesBefore > 0
                   ? 1.0f - float(trianglesAfter) / float(trianglesBefore)
                   : 0.0f;
    }
    std::string Line() const {
        char buf[192];
        std::snprintf(buf, sizeof(buf),
                      "CULL %d/%d VIS %d (FRUST %d DIST %d) LOD %d/%d/%d/%d "
                      "TRI %lldK->%lldK DRAW %d->%d",
                      tested - visible, tested, visible, culledFrustum,
                      culledDistance, lodCounts[0], lodCounts[1],
                      lodCounts[2], lodCounts[3],
                      (long long)(trianglesBefore / 1000),
                      (long long)(trianglesAfter / 1000), drawCallsBefore,
                      drawCallsAfter);
        return buf;
    }
};

struct CullResult {
    std::vector<VisibleItem> visible; // draw order (see BatchVisible)
    std::vector<DrawBatch> batches;   // draw order
    CullStats stats;
};

// Group visible items into instanced batches keyed by
// (transparent, material, mesh, lod). Opaque batches draw
// front-to-back (early-z), transparent back-to-front (blending);
// items inside a batch keep that order. Sorts `visible` in place
// into draw order and returns the batches over it.
inline std::vector<DrawBatch> BatchVisible(
    std::vector<VisibleItem>& visible) {
    std::sort(visible.begin(), visible.end(),
              [](const VisibleItem& a, const VisibleItem& b) {
                  if (a.transparent != b.transparent)
                      return !a.transparent;
                  if (a.materialId != b.materialId)
                      return a.materialId < b.materialId;
                  if (a.meshId != b.meshId) return a.meshId < b.meshId;
                  if (a.lod != b.lod) return a.lod < b.lod;
                  return a.transparent ? a.distance > b.distance
                                       : a.distance < b.distance;
              });
    std::vector<DrawBatch> batches;
    for (const VisibleItem& v : visible) {
        if (batches.empty() || batches.back().transparent != v.transparent ||
            batches.back().materialId != v.materialId ||
            batches.back().meshId != v.meshId ||
            batches.back().lod != v.lod) {
            DrawBatch b;
            b.materialId = v.materialId;
            b.meshId = v.meshId;
            b.lod = v.lod;
            b.transparent = v.transparent;
            b.nearestDistance = v.distance;
            batches.push_back(std::move(b));
        }
        DrawBatch& b = batches.back();
        b.itemIds.push_back(v.id);
        b.triangles += v.triangles;
        b.nearestDistance = std::min(b.nearestDistance, v.distance);
    }
    // Batch order: opaque front-to-back, transparent back-to-front
    // (by nearest instance; exact for opaque, conservative for
    // transparent groups, which is what per-batch sorting can do).
    std::stable_sort(batches.begin(), batches.end(),
                     [](const DrawBatch& a, const DrawBatch& b) {
                         if (a.transparent != b.transparent)
                             return !a.transparent;
                         return a.transparent
                                    ? a.nearestDistance > b.nearestDistance
                                    : a.nearestDistance < b.nearestDistance;
                     });
    return batches;
}

namespace detail {
inline void TestItem(const PerfItem& item, const Frustum& frustum,
                     Vec3 cameraPos, const LodPolicy policies[4],
                     float lodBias, CullResult& out) {
    ++out.stats.tested;
    if (!frustum.IntersectsBounds(item.bounds)) {
        ++out.stats.culledFrustum;
        return;
    }
    const LodPolicy& p = policies[int(item.category)];
    // Distance to the nearest point of the bounds, not the centre:
    // a 100 m terrain chunk / prop tile the camera stands next to
    // is LOD0 at its near edge even though its centre is 50 m
    // away, and a far tile drops LOD by its near edge. The
    // radius size-scale in PickLod still holds big items longer.
    float dist = std::max(
        0.0f, (item.bounds.Center() - cameraPos).Length() -
                  item.bounds.Radius());
    int lod = PickLod(p, dist, item.bounds.Radius(), item.prevLod,
                      lodBias);
    if (lod < 0) {
        ++out.stats.culledDistance;
        return;
    }
    VisibleItem v;
    v.id = item.id;
    v.lod = lod;
    v.distance = dist;
    v.triangles = int(std::lround(item.triangles * p.triangleScale[lod]));
    v.materialId = item.materialId;
    v.meshId = item.meshId;
    v.transparent = item.transparent;
    out.visible.push_back(v);
    ++out.stats.visible;
    ++out.stats.lodCounts[lod];
    out.stats.trianglesBefore += item.triangles;
    out.stats.trianglesAfter += v.triangles;
}
inline void Finish(CullResult& out) {
    out.stats.drawCallsBefore = out.stats.visible;
    out.batches = BatchVisible(out.visible);
    out.stats.drawCallsAfter = int(out.batches.size());
}
inline void DefaultPolicies(LodPolicy policies[4]) {
    for (int i = 0; i < 4; ++i)
        policies[i] = DefaultLodPolicy(LodCategory(i));
}
} // namespace detail

// Brute-force cull: tests every item. The before number.
inline CullResult CullItems(const std::vector<PerfItem>& items,
                            const Frustum& frustum, Vec3 cameraPos,
                            float lodBias = 0.0f) {
    LodPolicy policies[4];
    detail::DefaultPolicies(policies);
    CullResult out;
    for (const PerfItem& item : items)
        detail::TestItem(item, frustum, cameraPos, policies, lodBias, out);
    detail::Finish(out);
    return out;
}

// Grid cull: only items within viewDistance of the camera are
// tested at all (stats.tested shows the saving). Items beyond
// viewDistance are not counted as culled - they were never
// candidates; size viewDistance to the far plane / max cull
// distance. Grid ids must be indices into items.
inline CullResult CullWithGrid(const std::vector<PerfItem>& items,
                               const SpatialGrid& grid,
                               const Frustum& frustum, Vec3 cameraPos,
                               float viewDistance, float lodBias = 0.0f) {
    LodPolicy policies[4];
    detail::DefaultPolicies(policies);
    CullResult out;
    std::vector<int> candidates;
    grid.QueryRadius(cameraPos, viewDistance, candidates);
    for (int idx : candidates) {
        if (idx < 0 || idx >= int(items.size())) continue;
        detail::TestItem(items[idx], frustum, cameraPos, policies,
                         lodBias, out);
    }
    detail::Finish(out);
    return out;
}

// Grid cull by box: only items whose XY footprint overlaps `box`
// are tested. The renderer passes the frustum's XY footprint, so
// items behind/beside the camera are never tested even when the
// far plane (and thus a radius query) spans the whole map. The
// box must contain the frustum's XY extent; visible-set results
// then match CullItems exactly.
inline CullResult CullWithGridBox(const std::vector<PerfItem>& items,
                                  const SpatialGrid& grid,
                                  const Frustum& frustum,
                                  Vec3 cameraPos, const Bounds& box,
                                  float lodBias = 0.0f) {
    LodPolicy policies[4];
    detail::DefaultPolicies(policies);
    CullResult out;
    std::vector<int> candidates;
    grid.QueryAabb(box, candidates);
    for (int idx : candidates) {
        if (idx < 0 || idx >= int(items.size())) continue;
        detail::TestItem(items[idx], frustum, cameraPos, policies,
                         lodBias, out);
    }
    detail::Finish(out);
    return out;
}

// ------------------------------------------------------------ memory

inline std::string FormatBytes(int64_t bytes) {
    char buf[64];
    double b = double(bytes);
    if (bytes >= (int64_t(1) << 30))
        std::snprintf(buf, sizeof(buf), "%.2f GiB", b / double(1 << 30));
    else if (bytes >= (int64_t(1) << 20))
        std::snprintf(buf, sizeof(buf), "%.2f MiB", b / double(1 << 20));
    else if (bytes >= (int64_t(1) << 10))
        std::snprintf(buf, sizeof(buf), "%.1f KiB", b / double(1 << 10));
    else
        std::snprintf(buf, sizeof(buf), "%lld B", (long long)bytes);
    return buf;
}

// GPU bytes for a texture spec: sum of mip levels (x6 cubemap).
// mipCount <= 0 = full chain down to 1x1.
inline int64_t TextureBytes(uint32_t width, uint32_t height,
                            assets::PixelFormat format, int mipCount = 0,
                            bool cubemap = false) {
    if (width == 0 || height == 0) return 0;
    int64_t total = 0;
    uint32_t w = width, h = height;
    for (int m = 0; mipCount <= 0 || m < mipCount; ++m) {
        total += assets::MipSizeBytes(w, h, format);
        if (w == 1 && h == 1) break;
        w = w > 1 ? w / 2 : 1;
        h = h > 1 ? h / 2 : 1;
    }
    return total * (cubemap ? 6 : 1);
}

enum class MemoryKind : uint8_t { Texture, Mesh, Other };

struct MemoryEntry {
    std::string name;
    MemoryKind kind = MemoryKind::Other;
    int64_t bytes = 0;
};

struct MemoryReport {
    std::vector<MemoryEntry> entries; // sorted largest first
    int64_t textureBytes = 0;
    int64_t meshBytes = 0;
    int64_t otherBytes = 0;
    int64_t totalBytes = 0;
    int64_t budgetBytes = 0; // 0 = no budget

    bool OverBudget() const {
        return budgetBytes > 0 && totalBytes > budgetBytes;
    }
    const MemoryEntry* Largest() const {
        return entries.empty() ? nullptr : &entries.front();
    }
    // Summary + top-N lines, overlay/log friendly.
    std::vector<std::string> Lines(int topN = 8) const {
        std::vector<std::string> lines;
        char buf[224];
        std::snprintf(buf, sizeof(buf),
                      "MEM %s (TEX %s MESH %s OTHER %s) %d ASSETS%s",
                      FormatBytes(totalBytes).c_str(),
                      FormatBytes(textureBytes).c_str(),
                      FormatBytes(meshBytes).c_str(),
                      FormatBytes(otherBytes).c_str(),
                      int(entries.size()),
                      OverBudget() ? " OVER BUDGET" : "");
        lines.emplace_back(buf);
        int n = std::min(topN, int(entries.size()));
        for (int i = 0; i < n; ++i) {
            std::snprintf(buf, sizeof(buf), "  %-40s %10s %s",
                          entries[i].name.c_str(),
                          FormatBytes(entries[i].bytes).c_str(),
                          entries[i].kind == MemoryKind::Texture ? "tex"
                          : entries[i].kind == MemoryKind::Mesh
                              ? "mesh"
                              : "other");
            lines.emplace_back(buf);
        }
        return lines;
    }
};

class MemoryTracker {
public:
    void SetBudget(int64_t bytes) { budget_ = bytes; }
    void Add(std::string name, MemoryKind kind, int64_t bytes) {
        if (bytes <= 0) return;
        entries_.push_back({std::move(name), kind, bytes});
    }
    void AddTexture(const std::string& name,
                    const assets::TextureData& tex) {
        // Resident size is the mip table, not whatever the CPU
        // buffer happens to hold.
        int64_t bytes = 0;
        for (const assets::MipLevel& mip : tex.mips) bytes += mip.size;
        if (bytes == 0)
            bytes = TextureBytes(tex.width, tex.height, tex.format,
                                 int(tex.MipCount()), tex.cubemap);
        Add(name.empty() ? tex.name : name, MemoryKind::Texture, bytes);
    }
    void AddTextureSpec(const std::string& name, uint32_t width,
                        uint32_t height, assets::PixelFormat format,
                        int mipCount = 0, bool cubemap = false) {
        Add(name, MemoryKind::Texture,
            TextureBytes(width, height, format, mipCount, cubemap));
    }
    // Vertex + index buffer bytes (indexBytes 2 or 4).
    void AddMesh(const std::string& name, size_t vertexCount,
                 size_t vertexStride, size_t indexCount,
                 size_t indexBytes = 4) {
        Add(name, MemoryKind::Mesh,
            int64_t(vertexCount * vertexStride + indexCount * indexBytes));
    }
    void Clear() { entries_.clear(); }

    MemoryReport Report() const {
        MemoryReport r;
        r.entries = entries_;
        r.budgetBytes = budget_;
        std::sort(r.entries.begin(), r.entries.end(),
                  [](const MemoryEntry& a, const MemoryEntry& b) {
                      return a.bytes > b.bytes;
                  });
        for (const MemoryEntry& e : r.entries) {
            r.totalBytes += e.bytes;
            if (e.kind == MemoryKind::Texture) r.textureBytes += e.bytes;
            else if (e.kind == MemoryKind::Mesh) r.meshBytes += e.bytes;
            else r.otherBytes += e.bytes;
        }
        return r;
    }

private:
    std::vector<MemoryEntry> entries_;
    int64_t budget_ = 0;
};

} // namespace ne::perf
