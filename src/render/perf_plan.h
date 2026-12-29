// perf_plan.h - headless bridge between scene/perf.h (LOD, cull,
// batch, memory) and the DX11 SceneRenderer.
//
// Everything the renderer needs to decide *what* to draw lives
// here as pure data, so it is unit-testable without a window or
// D3D11 (scene_renderer.h itself only compiles on Windows):
//   - surface-name -> LodCategory classification,
//   - render view (Y-up, world units) -> perf view (Z-up, metres),
//   - a caching CullPlanner: spatial grid + frustum/distance cull
//     + LOD pick with hysteresis + draw batching, with a fallback
//     path that draws everything at LOD0 (perf disabled, or an
//     item whose bounds are degenerate/unset),
//   - LOD variant resolution (no variant registered = LOD0 mesh,
//     i.e. today's behaviour),
//   - shadow-pass caster culling (light-frustum test + shadow LOD
//     pick, so the depth pass stops drawing the whole map into a
//     45 m ortho box),
//   - frame-stat merging and the F4 overlay lines (cull stats +
//     memory report).
// NOTE: Bounds below is always ne::Bounds (Z-up scene space);
// ne::render::Bounds in mesh.h is a different float[3] type that
// would otherwise shadow it inside this namespace.
//
// The renderer only executes the plan: bind material once per
// batch, bind object transform per item, draw the resolved mesh.
#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "../scene/perf.h"
#include "camera.h" // render::Mat4 (no D3D dependency)

namespace ne::render::perfplan {

using perf::CullResult;
using perf::CullStats;
using perf::LodCategory;

// ---------------------------------------------------------- classify

// Map-surface material names are namespaced by the generators
// (terrain/*, props/*, buildings/*, roads/* in game/*.cpp).
// Unknown names fall back to Building: its policy never
// distance-culls, so an unclassified surface can lose detail but
// can never vanish - the safe default for merged map geometry.
inline LodCategory ClassifySurface(const std::string& name) {
    auto hasPrefix = [&](const char* prefix) {
        return name.rfind(prefix, 0) == 0;
    };
    if (hasPrefix("terrain/") || hasPrefix("roads/"))
        return LodCategory::Terrain;
    if (hasPrefix("props/") || hasPrefix("prop/"))
        return LodCategory::Prop;
    if (hasPrefix("buildings/") || hasPrefix("building/"))
        return LodCategory::Building;
    if (hasPrefix("bot") || hasPrefix("character") ||
        hasPrefix("player"))
        return LodCategory::Character;
    return LodCategory::Building;
}

// Quality preset -> LOD bias (perf::PickLod: >0 cheaper). Custom
// (4) and High keep the authored thresholds.
inline float LodBiasForPreset(int preset) {
    switch (preset) {
    case 0: return 0.5f;   // Low
    case 1: return 0.25f;  // Medium
    case 3: return -0.25f; // Ultra
    default: return 0.0f;  // High / Custom
    }
}

// -------------------------------------------------------------- view

// Perf space: Z-up, metres (perf.h policies are in metres, the
// spatial grid is the Z-up XY ground plane).
struct View {
    Frustum frustum{};          // Z-up, metres
    Vec3 cameraMeters{};
    float viewDistanceMeters = 0.0f; // far plane, metres
    // XY footprint of the frustum (Z-up metres): the grid query
    // box. Degenerate (mins > maxs) when it could not be derived,
    // in which case the planner falls back to a radius query.
    ne::Bounds frustumBoxMeters{{1e30f, 1e30f, 0}, {-1e30f, -1e30f, 0}};
    float lodBias = 0.0f;
    bool HasFrustumBox() const {
        return frustumBoxMeters.maxs.x >= frustumBoxMeters.mins.x &&
               frustumBoxMeters.maxs.y >= frustumBoxMeters.mins.y;
    }
};

// General 4x4 inverse (Gauss-Jordan); false if singular.
inline bool InverseMat4(const Mat4& in, Mat4& out) {
    float a[4][8] = {};
    for (int i = 0; i < 4; ++i) {
        for (int j = 0; j < 4; ++j) a[i][j] = in.m[i][j];
        a[i][4 + i] = 1.0f;
    }
    for (int col = 0, row = 0; col < 4 && row < 4; ++col, ++row) {
        int pivot = row;
        for (int i = row + 1; i < 4; ++i)
            if (std::fabs(a[i][col]) > std::fabs(a[pivot][col]))
                pivot = i;
        if (std::fabs(a[pivot][col]) < 1e-12f) return false;
        if (pivot != row)
            for (int j = 0; j < 8; ++j) std::swap(a[pivot][j], a[row][j]);
        float inv = 1.0f / a[row][col];
        for (int j = 0; j < 8; ++j) a[row][j] *= inv;
        for (int i = 0; i < 4; ++i) {
            if (i == row) continue;
            float f = a[i][col];
            for (int j = 0; j < 8; ++j) a[i][j] -= f * a[row][j];
        }
    }
    for (int i = 0; i < 4; ++i)
        for (int j = 0; j < 4; ++j) out.m[i][j] = a[i][4 + j];
    return true;
}

// Convert the renderer's Y-up view-projection + camera position
// (world units: metres in-map, centimetres in the lobby showcase)
// into perf space. Point bridge is (x, y, z)_zup -> (x, z, -y)_yup,
// so a Y-up plane n.p + d >= 0 becomes (nx, -nz, ny).p_zup + d >= 0;
// scaling p to metres divides d by worldUnitsPerMeter.
inline View MakeView(const Mat4& viewProjYUp,
                     const float cameraPosYUp[3], float farZWorld,
                     float worldUnitsPerMeter, float lodBias = 0.0f) {
    const float upm =
        (std::isfinite(worldUnitsPerMeter) && worldUnitsPerMeter > 0.0f)
            ? worldUnitsPerMeter
            : 1.0f;
    ne::Mat4 vp;
    for (int i = 0; i < 4; ++i)
        for (int j = 0; j < 4; ++j) vp.m[i][j] = viewProjYUp.m[i][j];
    Frustum yup = Frustum::FromViewProjection(vp);
    View view;
    for (int i = 0; i < 6; ++i) {
        const Plane& p = yup.planes[i];
        view.frustum.planes[i] = Plane{
            {p.normal.x, -p.normal.z, p.normal.y}, p.d / upm};
    }
    // Inverse bridge: (x, y, z)_yup -> (x, -z, y)_zup.
    view.cameraMeters = {cameraPosYUp[0] / upm, -cameraPosYUp[2] / upm,
                         cameraPosYUp[1] / upm};
    view.viewDistanceMeters =
        (std::isfinite(farZWorld) && farZWorld > 0.0f)
            ? farZWorld / upm
            : 0.0f;
    view.lodBias = lodBias;
    // Frustum XY footprint: unproject the 8 NDC corners through
    // inverse view-projection, convert to Z-up metres, bound them.
    Mat4 invVp;
    if (InverseMat4(viewProjYUp, invVp)) {
        bool ok = true;
        ne::Bounds box{{1e30f, 1e30f, 0}, {-1e30f, -1e30f, 0}};
        for (int corner = 0; corner < 8 && ok; ++corner) {
            float ndc[4] = {(corner & 1) ? 1.0f : -1.0f,
                            (corner & 2) ? 1.0f : -1.0f,
                            (corner & 4) ? 1.0f : 0.0f, 1.0f};
            float p[4] = {0, 0, 0, 0};
            for (int j = 0; j < 4; ++j)
                for (int i = 0; i < 4; ++i)
                    p[j] += ndc[i] * invVp.m[i][j];
            if (std::fabs(p[3]) < 1e-9f) { ok = false; break; }
            // Y-up world -> Z-up metres: (x, -z, y) / upm.
            Vec3 zup{p[0] / p[3] / upm, -p[2] / p[3] / upm,
                     p[1] / p[3] / upm};
            if (!std::isfinite(zup.x) || !std::isfinite(zup.y)) {
                ok = false;
                break;
            }
            box.mins.x = std::min(box.mins.x, zup.x);
            box.mins.y = std::min(box.mins.y, zup.y);
            box.maxs.x = std::max(box.maxs.x, zup.x);
            box.maxs.y = std::max(box.maxs.y, zup.y);
        }
        if (ok) view.frustumBoxMeters = box;
    }
    return view;
}

inline ne::Bounds ScaleBounds(const ne::Bounds& worldZUp,
                          float worldUnitsPerMeter) {
    const float upm =
        (std::isfinite(worldUnitsPerMeter) && worldUnitsPerMeter > 0.0f)
            ? worldUnitsPerMeter
            : 1.0f;
    return {worldZUp.mins / upm, worldZUp.maxs / upm};
}

// Bounds the culler can trust. Unset bounds are all-zero (point at
// the origin) and merged/decoded geometry can carry non-finite
// values; those items take the fallback path (always drawn, LOD0)
// instead of being culled by a meaningless box.
inline bool BoundsUsable(const ne::Bounds& b) {
    return std::isfinite(b.mins.x) && std::isfinite(b.mins.y) &&
           std::isfinite(b.mins.z) && std::isfinite(b.maxs.x) &&
           std::isfinite(b.maxs.y) && std::isfinite(b.maxs.z) &&
           b.Radius() > 1e-4f;
}

// ----------------------------------------------------------- planner

struct DrawItem {
    int id = 0; // caller-stable (entity / queue index / surface)
    ne::Bounds boundsMeters{};
    LodCategory category = LodCategory::Prop;
    int materialId = 0;
    int meshId = 0;
    int triangles = 0; // LOD0
    bool transparent = false;
};

// One cull domain (scene surfaces, queued bot/prop meshes,
// character surfaces). Items are re-submitted every frame; the
// spatial grid is only rebuilt when the item set actually changes
// (static map surfaces hit the cache, moving bots rebuild - bot
// counts are small and below the grid threshold anyway). prevLod
// per item id persists across frames for LOD hysteresis.
class CullPlanner {
public:
    // Below this many items brute force beats grid bookkeeping.
    static constexpr size_t kGridThreshold = 64;

    bool enabled = true; // false = fallback: draw all at LOD0

    void SetItems(std::vector<DrawItem> items) {
        items_ = std::move(items);
        uint64_t sig = Signature(items_);
        if (sig != signature_) {
            signature_ = sig;
            std::vector<ne::Bounds> bounds;
            bounds.reserve(items_.size());
            for (const DrawItem& item : items_)
                bounds.push_back(item.boundsMeters);
            grid_.Rebuild(bounds);
            ++gridRebuilds_;
        }
    }

    CullResult Plan(const View& view) {
        lastUsedGrid_ = false;
        if (!enabled) return FallbackPlan();

        // Split off degenerate-bounds items: always drawn (LOD0),
        // merged back into the batched result below.
        std::vector<perf::PerfItem> perfItems;
        std::vector<int> perfIndex; // perfItems[i] -> items_ index
        std::vector<perf::VisibleItem> forced;
        perfItems.reserve(items_.size());
        for (int i = 0; i < int(items_.size()); ++i) {
            const DrawItem& item = items_[i];
            if (!BoundsUsable(item.boundsMeters)) {
                perf::VisibleItem v;
                v.id = item.id;
                v.lod = 0;
                v.distance = 0.0f;
                v.triangles = item.triangles;
                v.materialId = item.materialId;
                v.meshId = item.meshId;
                v.transparent = item.transparent;
                forced.push_back(v);
                continue;
            }
            perf::PerfItem p;
            p.id = item.id;
            p.bounds = item.boundsMeters;
            p.category = item.category;
            p.materialId = item.materialId;
            p.meshId = item.meshId;
            p.triangles = item.triangles;
            p.transparent = item.transparent;
            auto prev = prevLod_.find(item.id);
            p.prevLod = prev != prevLod_.end() ? prev->second : -1;
            perfItems.push_back(p);
            perfIndex.push_back(i);
        }

        CullResult result;
        if (perfItems.size() >= kGridThreshold &&
            (view.HasFrustumBox() || view.viewDistanceMeters > 0.0f)) {
            // Grid ids are indices into the submitted item list;
            // rebuild a grid over perfItems when forced items were
            // split out (rare), else reuse the cached grid. The
            // frustum-footprint box is the query (a far-plane
            // radius would span the whole map and prune nothing);
            // radius is the fallback when no box was derived.
            auto runGrid = [&](const SpatialGrid& grid) {
                return view.HasFrustumBox()
                           ? perf::CullWithGridBox(
                                 perfItems, grid, view.frustum,
                                 view.cameraMeters,
                                 view.frustumBoxMeters, view.lodBias)
                           : perf::CullWithGrid(
                                 perfItems, grid, view.frustum,
                                 view.cameraMeters,
                                 view.viewDistanceMeters, view.lodBias);
            };
            if (forced.empty()) {
                result = runGrid(grid_);
            } else {
                SpatialGrid grid;
                std::vector<ne::Bounds> bounds;
                for (const auto& p : perfItems)
                    bounds.push_back(p.bounds);
                grid.Rebuild(bounds);
                result = runGrid(grid);
            }
            lastUsedGrid_ = true;
        } else {
            result = perf::CullItems(perfItems, view.frustum,
                                     view.cameraMeters, view.lodBias);
        }

        for (const perf::VisibleItem& v : result.visible)
            prevLod_[v.id] = v.lod;

        if (!forced.empty()) {
            for (const perf::VisibleItem& v : forced) {
                result.visible.push_back(v);
                ++result.stats.tested;
                ++result.stats.visible;
                ++result.stats.lodCounts[0];
                result.stats.trianglesBefore += v.triangles;
                result.stats.trianglesAfter += v.triangles;
                prevLod_[v.id] = 0;
            }
            result.batches = perf::BatchVisible(result.visible);
            result.stats.drawCallsBefore = result.stats.visible;
            result.stats.drawCallsAfter = int(result.batches.size());
        }
        return result;
    }

    int GridRebuilds() const { return gridRebuilds_; }
    bool LastUsedGrid() const { return lastUsedGrid_; }
    size_t ItemCount() const { return items_.size(); }
    void ClearHistory() { prevLod_.clear(); }

private:
    // Fallback path: the pre-perf behaviour (everything visible,
    // LOD0), still batched by material/mesh so state binds are
    // shared. Stats say so honestly: nothing culled.
    CullResult FallbackPlan() {
        CullResult result;
        for (const DrawItem& item : items_) {
            perf::VisibleItem v;
            v.id = item.id;
            v.lod = 0;
            v.distance = BoundsUsable(item.boundsMeters)
                             ? (item.boundsMeters.Center() -
                                lastCamera_)
                                   .Length()
                             : 0.0f;
            v.triangles = item.triangles;
            v.materialId = item.materialId;
            v.meshId = item.meshId;
            v.transparent = item.transparent;
            result.visible.push_back(v);
            ++result.stats.tested;
            ++result.stats.visible;
            ++result.stats.lodCounts[0];
            result.stats.trianglesBefore += item.triangles;
            result.stats.trianglesAfter += item.triangles;
        }
        result.batches = perf::BatchVisible(result.visible);
        result.stats.drawCallsBefore = result.stats.visible;
        result.stats.drawCallsAfter = int(result.batches.size());
        return result;
    }

    static uint64_t Signature(const std::vector<DrawItem>& items) {
        // FNV-1a over identity + quantised bounds (mm precision:
        // sub-mm jitter does not rebuild the grid).
        uint64_t h = 1469598103934665603ull;
        auto mix = [&](uint64_t v) {
            h ^= v;
            h *= 1099511628211ull;
        };
        mix(items.size());
        for (const DrawItem& item : items) {
            mix(uint64_t(uint32_t(item.id)));
            mix(uint64_t(uint32_t(item.meshId)));
            mix(uint64_t(uint32_t(item.materialId)));
            const float f[6] = {item.boundsMeters.mins.x,
                                item.boundsMeters.mins.y,
                                item.boundsMeters.mins.z,
                                item.boundsMeters.maxs.x,
                                item.boundsMeters.maxs.y,
                                item.boundsMeters.maxs.z};
            for (float v : f)
                mix(std::isfinite(v)
                        ? uint64_t(int64_t(std::llround(v * 1000.0f)))
                        : 0xDEADBEEFull);
        }
        return h;
    }

    std::vector<DrawItem> items_;
    SpatialGrid grid_;
    uint64_t signature_ = 0;
    int gridRebuilds_ = 0;
    bool lastUsedGrid_ = false;
    Vec3 lastCamera_{};
    std::unordered_map<int, int> prevLod_;

public:
    // Remember the camera for fallback draw ordering.
    void NoteCamera(Vec3 cameraMeters) { lastCamera_ = cameraMeters; }
};

// ------------------------------------------------------- LOD variants

// Optional per-mesh LOD meshes. Resolve() walks down from the
// picked LOD to the nearest registered variant and finally to the
// base mesh itself - so with nothing registered (today's uploads)
// every LOD draws the LOD0 mesh, exactly the old behaviour, while
// the LOD selection/stats are already live for when decimated
// variants are uploaded.
class LodVariants {
public:
    void Register(int baseMeshId, int lod, int variantMeshId) {
        if (baseMeshId <= 0 || variantMeshId <= 0) return;
        lod = std::clamp(lod, 1, 3);
        variants_[baseMeshId][lod] = variantMeshId;
    }
    int Resolve(int baseMeshId, int lod) const {
        auto it = variants_.find(baseMeshId);
        if (it == variants_.end()) return baseMeshId;
        for (int l = std::clamp(lod, 0, 3); l >= 1; --l)
            if (it->second[l] > 0) return it->second[l];
        return baseMeshId;
    }
    bool HasVariant(int baseMeshId, int lod) const {
        return Resolve(baseMeshId, lod) != baseMeshId;
    }
    size_t RegisteredMeshes() const { return variants_.size(); }

private:
    std::unordered_map<int, std::array<int, 4>> variants_;
};

// ------------------------------------------------------- shadow pass

// One shadow caster candidate: a scene surface (terrain chunk,
// prop/building tile) or a character, in perf space.
struct ShadowCasterItem {
    int id = 0; // caller-stable (entity index / character index)
    ne::Bounds boundsMeters{};
    LodCategory category = LodCategory::Building;
    int triangles = 0; // LOD0
};

struct ShadowCaster {
    int id = 0;
    int lod = 0; // variant to draw into the shadow map
};

struct ShadowPlan {
    std::vector<ShadowCaster> casters; // draw these, in input order
    int tested = 0;
    int culledFrustum = 0;  // outside the light ortho box
    int culledDistance = 0; // beyond the shadow radius (props)
    int lodCounts[4] = {0, 0, 0, 0};
    int64_t trianglesBefore = 0; // all candidates at LOD0
    int64_t trianglesAfter = 0;  // kept casters at shadow LOD (est.)
};

// Cull shadow casters against the light frustum and pick a shadow
// LOD per caster. lightViewProjYUp is the exact matrix the depth
// pass renders with, so the frustum test is the ortho box itself:
// anything outside cannot write shadow texels. Degenerate bounds
// always cast (fallback, same rule as the lit planner).
// centerMeters/radiusMeters describe the shadow sphere the caller
// centred the ortho box on: LOD distance is measured from that
// centre (the area the shadow map actually resolves), and Prop
// casters whose nearest point is beyond the radius are dropped
// even inside the box corners. Terrain/buildings/characters are
// never distance-dropped here - a building just outside the sphere
// can still cast into it along the sun direction, and the frustum
// test already bounds the work. enabled=false = draw everything
// at LOD0 (perf fallback).
inline ShadowPlan PlanShadowCasters(
    const std::vector<ShadowCasterItem>& items,
    const Mat4& lightViewProjYUp, float worldUnitsPerMeter,
    Vec3 centerMeters, float radiusMeters, bool enabled = true) {
    ShadowPlan plan;
    plan.tested = int(items.size());
    for (const ShadowCasterItem& item : items)
        plan.trianglesBefore += item.triangles;
    if (!enabled) {
        for (const ShadowCasterItem& item : items) {
            plan.casters.push_back({item.id, 0});
            ++plan.lodCounts[0];
            plan.trianglesAfter += item.triangles;
        }
        return plan;
    }
    // Light frustum in perf space (same plane bridge as MakeView).
    const float upm =
        (std::isfinite(worldUnitsPerMeter) && worldUnitsPerMeter > 0.0f)
            ? worldUnitsPerMeter
            : 1.0f;
    ne::Mat4 vp;
    for (int i = 0; i < 4; ++i)
        for (int j = 0; j < 4; ++j) vp.m[i][j] = lightViewProjYUp.m[i][j];
    Frustum yup = Frustum::FromViewProjection(vp);
    Frustum frustum;
    for (int i = 0; i < 6; ++i) {
        const Plane& p = yup.planes[i];
        frustum.planes[i] = Plane{
            {p.normal.x, -p.normal.z, p.normal.y}, p.d / upm};
    }
    for (const ShadowCasterItem& item : items) {
        if (!BoundsUsable(item.boundsMeters)) {
            plan.casters.push_back({item.id, 0});
            ++plan.lodCounts[0];
            plan.trianglesAfter += item.triangles;
            continue;
        }
        if (!frustum.IntersectsBounds(item.boundsMeters)) {
            ++plan.culledFrustum;
            continue;
        }
        const float radius = item.boundsMeters.Radius();
        const float dist = std::max(
            0.0f, (item.boundsMeters.Center() - centerMeters).Length() -
                      radius);
        if (item.category == LodCategory::Prop &&
            radiusMeters > 0.0f && dist > radiusMeters) {
            ++plan.culledDistance;
            continue;
        }
        const perf::LodPolicy policy =
            perf::DefaultLodPolicy(item.category);
        int lod = perf::PickLod(policy, dist, radius);
        if (lod < 0) lod = 3; // shadow: coarsest, never vanish here
        plan.casters.push_back({item.id, lod});
        ++plan.lodCounts[lod];
        plan.trianglesAfter += int64_t(std::lround(
            item.triangles * policy.triangleScale[lod]));
    }
    return plan;
}

// Far characters shed small attachments (weapon/backpack/helmet
// are sub-pixel at LOD3 distances); the head always stays - a
// headless silhouette reads as a bug, not as LOD.
inline bool ShouldDrawAttachment(const std::string& name, int lod) {
    if (lod < 3) return true;
    return name == "head";
}

// ----------------------------------------------------- stats / overlay

inline void MergeStats(CullStats& into, const CullStats& from) {
    into.tested += from.tested;
    into.visible += from.visible;
    into.culledFrustum += from.culledFrustum;
    into.culledDistance += from.culledDistance;
    for (int i = 0; i < 4; ++i) into.lodCounts[i] += from.lodCounts[i];
    into.trianglesBefore += from.trianglesBefore;
    into.trianglesAfter += from.trianglesAfter;
    into.drawCallsBefore += from.drawCallsBefore;
    into.drawCallsAfter += from.drawCallsAfter;
}

// F4 overlay lines: cull/LOD/batch summary + memory report
// (summary + largest assets). ASCII for the 5x7 bitmap font;
// memory entry names are upper-cased by the caller if wanted -
// the font handles lowercase by folding, names stay readable.
inline std::vector<std::string> OverlayLines(
    const CullStats& stats, const perf::MemoryReport& memory,
    bool perfEnabled, bool usedGrid, int memoryTopN = 5) {
    std::vector<std::string> lines;
    lines.push_back(stats.Line());
    char buf[160];
    std::snprintf(buf, sizeof(buf),
                  "PERF %s GRID %s BATCHES %d TRI-EST-SAVE %.0f%%",
                  perfEnabled ? "ON" : "OFF(FALLBACK)",
                  usedGrid ? "ON" : "BRUTE", stats.drawCallsAfter,
                  double(stats.TriangleSaving() * 100.0f));
    lines.emplace_back(buf);
    for (std::string& line : memory.Lines(memoryTopN))
        lines.push_back(std::move(line));
    return lines;
}

// ------------------------------------------------------------ memory

// GPU bytes for a DXGI texture by numeric DXGI_FORMAT value (the
// renderer passes desc.Format; keeping the table here keeps this
// header D3D-free and testable). BC formats route through
// perf::TextureBytes; unknown formats estimate 4 B/px.
inline int64_t DxgiTextureBytes(int dxgiFormat, uint32_t width,
                                uint32_t height, uint32_t mipLevels,
                                uint32_t arraySize) {
    if (width == 0 || height == 0) return 0;
    const int mips = mipLevels > 0 ? int(mipLevels) : 0;
    const int64_t array = arraySize > 0 ? arraySize : 1;
    using assets::PixelFormat;
    switch (dxgiFormat) {
    case 71: case 72: // BC1_UNORM / _SRGB
        return perf::TextureBytes(width, height, PixelFormat::BC1,
                                  mips) * array;
    case 74: case 75: case 77: case 78: // BC2 / BC3
        return perf::TextureBytes(width, height, PixelFormat::BC3,
                                  mips) * array;
    case 80: case 81: // BC4
        return perf::TextureBytes(width, height, PixelFormat::BC4,
                                  mips) * array;
    case 83: case 84: // BC5
        return perf::TextureBytes(width, height, PixelFormat::BC5,
                                  mips) * array;
    case 98: case 99: // BC7 (16 B / 4x4 block, like BC3)
        return perf::TextureBytes(width, height, PixelFormat::BC3,
                                  mips) * array;
    default: break;
    }
    int bytesPerPixel = 4;
    switch (dxgiFormat) {
    case 10: case 11: case 12: case 13: // R16G16B16A16_*
        bytesPerPixel = 8; break;
    case 2: case 3: case 4: // R32G32B32A32_*
        bytesPerPixel = 16; break;
    case 61: case 62: case 63: // R8_*
        bytesPerPixel = 1; break;
    case 49: case 50: case 51: // R8G8_*
        bytesPerPixel = 2; break;
    case 41: case 42: case 43: // R32_*
    case 44: case 45: case 46: // R24G8 / D24S8
    case 28: case 29: case 87: case 88: // RGBA8 / BGRA8
    default:
        bytesPerPixel = 4; break;
    }
    int64_t total = 0;
    uint32_t w = width, h = height;
    for (int m = 0; mips <= 0 || m < mips; ++m) {
        total += int64_t(w) * h * bytesPerPixel;
        if (w == 1 && h == 1) break;
        w = w > 1 ? w / 2 : 1;
        h = h > 1 ? h / 2 : 1;
    }
    return total * array;
}

} // namespace ne::render::perfplan
