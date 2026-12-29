// physics.h - collision world: static brushes/heightfield, dynamic
// capsules, raycasts (hitscan + projectile), character sweep.
// Z-up, meters. Deterministic fixed-step friendly.
//
// Broadphase: brushes (props/buildings/map) and dynamic capsules
// (bots) sit in uniform XY spatial grids (core/spatial_grid.h),
// rebuilt lazily after mutation, so a raycast/move only tests
// candidates near it instead of every brush on the island.
// SetSpatialGridEnabled(false) restores the brute-force loops
// (benchmark before/after + correctness cross-check). Candidate
// ids are sorted before testing, so tie-breaking matches brute
// force exactly.
#pragma once
#include <core/math.h>
#include <core/spatial_grid.h>
#include <cstdint>
#include <memory>
#include <utility>
#include <vector>
#include <algorithm>
#include <cmath>

namespace ne::physics {

enum class Surface : uint8_t { None, Concrete, Metal, Wood, Dirt, Water, Flesh, Glass, Sand, Snow };
enum class Layer : uint32_t {
    None = 0, World = 1u << 0, Player = 1u << 1, Vehicle = 1u << 2,
    Projectile = 1u << 3, Pickup = 1u << 4, Trigger = 1u << 5, All = ~0u
};
inline Layer operator|(Layer a, Layer b) { return Layer(uint32_t(a) | uint32_t(b)); }
inline bool Any(Layer mask, Layer l) { return (uint32_t(mask) & uint32_t(l)) != 0; }

struct Ray { Vec3 origin; Vec3 dir; float maxDist = 1e6f; }; // dir normalized
struct Hit {
    bool hit = false;
    float dist = 0;
    Vec3 point, normal;
    Surface surface = Surface::None;
    uint32_t entity = 0;      // 0 = world
    int bone = -1;            // hitbox bone index, -1 = body
    float damageScale = 1.0f; // headshot multiplier etc.
    float damage = 0.0f;      // filled by projectile stepping (falloff applied)
    uint32_t owner = 0;       // shooter entity (kill credit)
};

struct Aabb { Vec3 mins, maxs;
    bool Contains(Vec3 p) const {
        return p.x >= mins.x && p.y >= mins.y && p.z >= mins.z &&
               p.x <= maxs.x && p.y <= maxs.y && p.z <= maxs.z;
    }
    bool Overlaps(const Aabb& o) const {
        return mins.x <= o.maxs.x && maxs.x >= o.mins.x &&
               mins.y <= o.maxs.y && maxs.y >= o.mins.y &&
               mins.z <= o.maxs.z && maxs.z >= o.mins.z;
    }
};

// Convex brush (BSP-style): intersection of half-spaces. Map geometry,
// buildings, crates. Planes: Dot(n, p) <= d is inside.
struct Brush {
    struct Plane { Vec3 n; float d; Surface surface = Surface::Concrete; };
    std::vector<Plane> planes;
    Aabb bounds;
    Layer layer = Layer::World;
    uint32_t entity = 0;
};

inline bool RayBrush(const Ray& ray, const Brush& b, Hit& out) {
    // Broadphase: ray vs brush AABB (slab test). With ~1k prop
    // brushes on a terrain map this rejects nearly all of them
    // before the plane tests. Degenerate/unset bounds (a point)
    // skip the broadphase rather than rejecting a real brush.
    if (b.bounds.maxs.x > b.bounds.mins.x ||
        b.bounds.maxs.y > b.bounds.mins.y ||
        b.bounds.maxs.z > b.bounds.mins.z) {
        // Sign early-outs first: most prop brushes are behind the
        // ray on some axis, and this avoids the slab divisions.
        if ((ray.dir.x > 0 && b.bounds.maxs.x < ray.origin.x) ||
            (ray.dir.x < 0 && b.bounds.mins.x > ray.origin.x) ||
            (ray.dir.y > 0 && b.bounds.maxs.y < ray.origin.y) ||
            (ray.dir.y < 0 && b.bounds.mins.y > ray.origin.y) ||
            (ray.dir.z > 0 && b.bounds.maxs.z < ray.origin.z) ||
            (ray.dir.z < 0 && b.bounds.mins.z > ray.origin.z))
            return false;
        float t0 = 0.0f, t1 = ray.maxDist;
        const float o[3] = {ray.origin.x, ray.origin.y, ray.origin.z};
        const float d[3] = {ray.dir.x, ray.dir.y, ray.dir.z};
        const float lo[3] = {b.bounds.mins.x, b.bounds.mins.y,
                             b.bounds.mins.z};
        const float hi[3] = {b.bounds.maxs.x, b.bounds.maxs.y,
                             b.bounds.maxs.z};
        for (int i = 0; i < 3; ++i) {
            if (std::fabs(d[i]) < 1e-8f) {
                if (o[i] < lo[i] || o[i] > hi[i]) return false;
                continue;
            }
            float inv = 1.0f / d[i];
            float ta = (lo[i] - o[i]) * inv;
            float tb = (hi[i] - o[i]) * inv;
            if (ta > tb) std::swap(ta, tb);
            t0 = std::max(t0, ta);
            t1 = std::min(t1, tb);
            if (t0 > t1) return false;
        }
    }
    float tEnter = 0.0f, tExit = ray.maxDist;
    Vec3 enterNormal{};
    Surface enterSurface = Surface::Concrete;
    for (const auto& p : b.planes) {
        float denom = p.n.Dot(ray.dir);
        float dist = p.d - p.n.Dot(ray.origin);
        if (std::fabs(denom) < 1e-8f) {
            if (dist < 0) return false; // parallel, outside
            continue;
        }
        float t = dist / denom;
        if (denom < 0) { // entering
            if (t > tEnter) { tEnter = t; enterNormal = p.n; enterSurface = p.surface; }
        } else {         // exiting
            if (t < tExit) tExit = t;
        }
        if (tEnter > tExit) return false;
    }
    if (tEnter > ray.maxDist) return false;
    out.hit = true; out.dist = tEnter;
    out.point = ray.origin + ray.dir * tEnter;
    out.normal = enterNormal; out.surface = enterSurface; out.entity = b.entity;
    return true;
}

// Capsule: segment [a,b] swept by radius. Player/vehicle hitboxes.
struct Capsule { Vec3 a, b; float radius = 0.35f; };
inline Vec3 ClosestOnSegment(Vec3 p, Vec3 a, Vec3 b) {
    Vec3 ab = b - a; float len2 = ab.Dot(ab);
    float t = len2 > 0 ? Clamp((p - a).Dot(ab) / len2, 0.0f, 1.0f) : 0.0f;
    return a + ab * t;
}
inline bool RayCapsule(const Ray& ray, const Capsule& c, Hit& out) {
    // Sample-free approach: solve against infinite cylinder, clamp to caps.
    Vec3 axis = (c.b - c.a).Normalized();
    Vec3 oc = ray.origin - c.a;
    Vec3 dPerp = ray.dir - axis * ray.dir.Dot(axis);
    Vec3 oPerp = oc - axis * oc.Dot(axis);
    float A = dPerp.Dot(dPerp), B = 2.0f * dPerp.Dot(oPerp);
    float C = oPerp.Dot(oPerp) - c.radius * c.radius;
    float disc = B * B - 4.0f * A * C;
    float best = ray.maxDist; bool found = false; Vec3 bestN{};
    if (A > 1e-8f && disc >= 0) {
        float t = (-B - std::sqrt(disc)) / (2.0f * A);
        if (t >= 0 && t < best) {
            Vec3 p = ray.origin + ray.dir * t;
            Vec3 closest = ClosestOnSegment(p, c.a, c.b);
            if ((p - closest).Length() <= c.radius + 1e-4f) {
                best = t; found = true; bestN = (p - closest).Normalized();
            }
        }
    }
    for (Vec3 cap : {c.a, c.b}) { // sphere caps
        Vec3 ocap = ray.origin - cap;
        float bq = ocap.Dot(ray.dir);
        float cq = ocap.Dot(ocap) - c.radius * c.radius;
        float dq = bq * bq - cq;
        if (dq < 0) continue;
        float t = -bq - std::sqrt(dq);
        if (t >= 0 && t < best) {
            best = t; found = true;
            bestN = (ray.origin + ray.dir * t - cap).Normalized();
        }
    }
    if (!found) return false;
    out.hit = true; out.dist = best;
    out.point = ray.origin + ray.dir * best; out.normal = bestN;
    out.surface = Surface::Flesh;
    return true;
}

// Character capsule vs world sweep (slide). Returns corrected position.
struct SweepResult { Vec3 position; Vec3 velocity; bool grounded = false; Vec3 groundNormal{0, 0, 1}; };

// Dynamic character hitbox: body capsule + optional head capsule,
// rebuilt per tick by the game layer (bots/player). Raycast tests
// these alongside brushes; head hits report bone 1 + damageScale.
struct DynamicCapsule {
    Capsule body;
    Capsule head;
    bool hasHead = false;
    uint32_t entity = 0;
    float headDamageScale = 2.0f;
    Layer layer = Layer::Player;
};

// Heightfield ground (terrain): a single-valued surface z = h(x, y)
// the World consults alongside brushes for raycasts, ground height
// and character movement. Physics stays decoupled from any terrain
// implementation: the game layer (game/terrain.h) derives from this
// and hands the World a shared_ptr, so the heightfield stays alive
// exactly as long as the world that collides against it. Only
// HeightAt is required; the defaults below derive normals by finite
// difference and raycast by marching + bisection, which is correct
// for any h whose gradient stays under MaxGradient().
struct Heightfield {
    virtual ~Heightfield() = default;
    // Surface height in metres at world (x, y). Outside the field
    // the implementation clamps to its edge; Contains() says whether
    // (x, y) is really covered (collision ignores outside points).
    virtual float HeightAt(float x, float y) const = 0;
    virtual bool Contains(float /*x*/, float /*y*/) const { return true; }
    // World bounds: xy = covered rectangle, z = min/max height.
    // Used to clip rays; the default is effectively unbounded.
    virtual Bounds HeightfieldBounds() const {
        return {{-1e6f, -1e6f, -1e6f}, {1e6f, 1e6f, 1e6f}};
    }
    // Impact surface at (x, y): sand/grass(dirt)/rock/snow/water...
    virtual Surface SurfaceAt(float /*x*/, float /*y*/) const {
        return Surface::Dirt;
    }
    // Marching step for raycasts (~half a heightfield cell) and an
    // upper bound on |grad h|; together they size the adaptive
    // march so a ridge between samples cannot be jumped over.
    virtual float RayStep() const { return 1.0f; }
    virtual float MaxGradient() const { return 4.0f; }
    virtual Vec3 NormalAt(float x, float y) const {
        const float e = std::max(RayStep(), 0.05f);
        float dx = HeightAt(x + e, y) - HeightAt(x - e, y);
        float dy = HeightAt(x, y + e) - HeightAt(x, y - e);
        return Vec3{-dx, -dy, 2.0f * e}.Normalized();
    }
    // Ray vs surface. A ray starting below the surface reports no
    // hit (it starts inside solid ground); callers asking for the
    // ground under a point must start above it, as GroundHeight's
    // searchUp does. Override only for a faster grid walk.
    virtual bool RaycastHeightfield(const Ray& ray, Hit& out) const {
        Vec3 dir = ray.dir.Normalized();
        if (dir.Length() < 0.5f || ray.maxDist <= 0.0f) return false;
        // Clip the segment to the field bounds (slab test).
        const Bounds b = HeightfieldBounds();
        float t0 = 0.0f, t1 = ray.maxDist;
        const float o[3] = {ray.origin.x, ray.origin.y, ray.origin.z};
        const float d[3] = {dir.x, dir.y, dir.z};
        const float lo[3] = {b.mins.x, b.mins.y, b.mins.z};
        const float hi[3] = {b.maxs.x, b.maxs.y, b.maxs.z};
        for (int i = 0; i < 3; ++i) {
            if (std::fabs(d[i]) < 1e-8f) {
                if (o[i] < lo[i] || o[i] > hi[i]) return false;
                continue;
            }
            float ta = (lo[i] - o[i]) / d[i], tb = (hi[i] - o[i]) / d[i];
            if (ta > tb) std::swap(ta, tb);
            t0 = std::max(t0, ta);
            t1 = std::min(t1, tb);
            if (t0 > t1) return false;
        }
        auto clearance = [&](float t) {
            Vec3 p = ray.origin + dir * t;
            return p.z - HeightAt(p.x, p.y);
        };
        float tPrev = t0, fPrev = clearance(t0);
        if (fPrev < -1e-4f) return false; // starts under the ground
        if (fPrev <= 1e-4f && t0 > 0.0f) { // enters exactly on surface
            out.hit = true; out.dist = t0;
            out.point = ray.origin + dir * t0;
            out.normal = NormalAt(out.point.x, out.point.y);
            out.surface = SurfaceAt(out.point.x, out.point.y);
            out.entity = 0;
            return dir.Dot(out.normal) < 0.0f;
        }
        const float baseStep = Clamp(RayStep(), 0.02f, 16.0f);
        // |df/dt| <= |dir.z| + MaxGradient * |dir.xy| bounds how far
        // we can march while clearance stays positive.
        const float rate = std::fabs(dir.z) +
            std::max(MaxGradient(), 0.0f) *
                std::sqrt(dir.x * dir.x + dir.y * dir.y) + 1e-4f;
        float t = t0;
        for (int iter = 0; iter < 262144 && t < t1; ++iter) {
            float step = Clamp(fPrev / rate * 0.9f, baseStep * 0.5f, 64.0f);
            tPrev = t; // fPrev is clearance at tPrev
            t = std::min(t + step, t1);
            float f = clearance(t);
            if (f < 0.0f) { // crossed: bisect [tPrev, t]
                float a = tPrev, c = t;
                for (int i = 0; i < 28; ++i) {
                    float m = 0.5f * (a + c);
                    if (clearance(m) >= 0.0f) a = m; else c = m;
                }
                float th = 0.5f * (a + c);
                out.hit = true; out.dist = th;
                out.point = ray.origin + dir * th;
                out.normal = NormalAt(out.point.x, out.point.y);
                out.surface = SurfaceAt(out.point.x, out.point.y);
                out.entity = 0;
                return true;
            }
            fPrev = f;
        }
        return false;
    }
};

class World {
public:
    void AddBrush(Brush b) {
        brushes_.push_back(std::move(b));
        brushGridDirty_ = true;
    }
    // Install (or replace) the terrain heightfield. Shared ownership:
    // the field lives as long as this world. maxWalkSlopeDeg is the
    // steepest slope a character can stand/climb on; steeper ground
    // pushes the capsule back downhill (slide) and is not grounded.
    void SetHeightfield(std::shared_ptr<const Heightfield> field,
                        float maxWalkSlopeDeg = 50.0f) {
        heightfield_ = std::move(field);
        maxWalkSlopeCos_ =
            std::cos(DegToRad(Clamp(maxWalkSlopeDeg, 5.0f, 85.0f)));
    }
    void ClearHeightfield() { heightfield_.reset(); }
    bool HasHeightfield() const { return heightfield_ != nullptr; }
    const std::shared_ptr<const Heightfield>& HeightfieldPtr() const {
        return heightfield_;
    }
    // Character/terrain tuning: ledge step-up height and how far
    // downhill feet snap to stay grounded (stairs, slopes).
    void SetTerrainMoveParams(float stepHeight, float snapDown) {
        stepHeight_ = std::max(0.0f, stepHeight);
        snapDown_ = std::max(0.0f, snapDown);
    }
    float MaxWalkSlopeCos() const { return maxWalkSlopeCos_; }
    // Full reset, heightfield included (a reused world must not keep
    // colliding with the previous map's terrain).
    void Clear() {
        brushes_.clear();
        capsules_.clear();
        heightfield_.reset();
        brushGridDirty_ = capsuleGridDirty_ = true;
    }
    // Broadphase on/off + measured candidate counts (perf pass).
    void SetSpatialGridEnabled(bool enabled) { gridEnabled_ = enabled; }
    bool SpatialGridEnabled() const { return gridEnabled_; }
    struct SpatialStats {
        int brushes = 0, capsules = 0;
        SpatialGridStats brushGrid, capsuleGrid;
    };
    SpatialStats GetSpatialStats() const {
        EnsureGrids();
        SpatialStats s;
        s.brushes = int(brushes_.size());
        s.capsules = int(capsules_.size());
        s.brushGrid = brushGrid_.Stats();
        s.capsuleGrid = capsuleGrid_.Stats();
        return s;
    }
    void ResetSpatialStats() const {
        brushGrid_.ResetQueryStats();
        capsuleGrid_.ResetQueryStats();
    }
    size_t BrushCount() const { return brushes_.size(); }
    // Remove every brush tagged with this entity (editor-placed
    // props/buildings use 900000+objectId so delete/reload can
    // rebuild their collision without touching map brushes, which
    // are entity 0). Returns brushes removed.
    int RemoveBrushesByEntity(uint32_t entity) {
        const size_t before = brushes_.size();
        brushes_.erase(
            std::remove_if(brushes_.begin(), brushes_.end(),
                           [&](const Brush& b) {
                               return b.entity == entity;
                           }),
            brushes_.end());
        if (brushes_.size() != before) brushGridDirty_ = true;
        return int(before - brushes_.size());
    }
    void ClearDynamicCapsules() {
        capsules_.clear();
        capsuleGridDirty_ = true;
    }
    void AddDynamicCapsule(const DynamicCapsule& c) {
        capsules_.push_back(c);
        capsuleGridDirty_ = true;
    }
    size_t DynamicCapsuleCount() const { return capsules_.size(); }

    // Nearest hit; mask filters layers. ignoreEntity skips the shooter
    // (entity 0 is worldspawn, so the no-ignore sentinel is ~0u).
    Hit Raycast(const Ray& ray, Layer mask = Layer::All,
                uint32_t ignoreEntity = 0xFFFFFFFFu) const {
        Hit best; best.dist = ray.maxDist;
        for (int idx : BrushCandidates(ray)) {
            const Brush& b = brushes_[idx];
            if (!Any(mask, b.layer) || b.entity == ignoreEntity) continue;
            // RayBrush broadphases against the brush AABB first.
            Hit h;
            if (RayBrush(ray, b, h) && h.dist < best.dist) best = h;
        }
        if (heightfield_ && Any(mask, Layer::World) &&
            ignoreEntity != 0) { // heightfield is world entity 0
            Hit h;
            if (heightfield_->RaycastHeightfield(ray, h) &&
                h.dist < best.dist)
                best = h;
        }
        for (int idx : CapsuleCandidates(ray)) {
            const DynamicCapsule& c = capsules_[idx];
            if (!Any(mask, c.layer) || c.entity == ignoreEntity) continue;
            Hit h;
            if (c.hasHead && RayCapsule(ray, c.head, h) &&
                h.dist < best.dist) {
                h.entity = c.entity;
                h.bone = 1; // head
                h.damageScale = c.headDamageScale;
                best = h;
                continue;
            }
            if (RayCapsule(ray, c.body, h) && h.dist < best.dist) {
                h.entity = c.entity;
                h.bone = 0; // body
                h.damageScale = 1.0f;
                best = h;
            }
        }
        return best;
    }

    // All hits sorted by distance (penetration / wallbang).
    void RaycastAll(const Ray& ray, Layer mask, std::vector<Hit>& out) const {
        out.clear();
        for (int idx : BrushCandidates(ray)) {
            const Brush& b = brushes_[idx];
            if (!Any(mask, b.layer)) continue;
            Hit h; if (RayBrush(ray, b, h)) out.push_back(h);
        }
        if (heightfield_ && Any(mask, Layer::World)) {
            Hit h;
            if (heightfield_->RaycastHeightfield(ray, h))
                out.push_back(h);
        }
        for (int idx : CapsuleCandidates(ray)) {
            const DynamicCapsule& c = capsules_[idx];
            if (!Any(mask, c.layer)) continue;
            Hit h;
            if (c.hasHead && RayCapsule(ray, c.head, h)) {
                h.entity = c.entity; h.bone = 1;
                h.damageScale = c.headDamageScale;
                out.push_back(h);
            } else if (RayCapsule(ray, c.body, h)) {
                h.entity = c.entity; h.bone = 0;
                out.push_back(h);
            }
        }
        std::sort(out.begin(), out.end(),
                  [](const Hit& a, const Hit& b) { return a.dist < b.dist; });
    }

    // True when p is inside a solid brush (spawn-point validation).
    bool PointInBrush(Vec3 p, Layer mask = Layer::World) const {
        EnsureGrids();
        std::vector<int>& cand = brushScratch_;
        if (gridEnabled_) {
            brushGrid_.QueryPoint(p, cand);
            std::sort(cand.begin(), cand.end());
        } else {
            AllIndices(int(brushes_.size()), cand);
        }
        for (int idx : cand) {
            const Brush& b = brushes_[idx];
            if (!Any(mask, b.layer) || !b.bounds.Contains(p)) continue;
            bool inside = true;
            for (const auto& plane : b.planes)
                if (plane.n.Dot(p) > plane.d + 1e-4f) {
                    inside = false;
                    break;
                }
            if (inside) return true;
        }
        return false;
    }

    // True when p is under the heightfield surface (inside terrain).
    bool PointUnderHeightfield(Vec3 p) const {
        return heightfield_ && heightfield_->Contains(p.x, p.y) &&
               p.z < heightfield_->HeightAt(p.x, p.y);
    }
    // Brush or terrain: spawn validation that covers both.
    bool PointInSolid(Vec3 p, Layer mask = Layer::World) const {
        return PointInBrush(p, mask) ||
               (Any(mask, Layer::World) && PointUnderHeightfield(p));
    }

    bool LineOfSight(Vec3 from, Vec3 to, Layer mask = Layer::World) const {
        Vec3 d = to - from; float len = d.Length();
        if (len < 1e-4f) return true;
        return !Raycast({from, d / len, len}, mask).hit;
    }

    // Move a vertical character capsule by velocity*dt, resolving
    // penetration against brushes (slide along contact normals) and
    // the heightfield (walkable slope: feet snap to the surface,
    // uphill and downhill; too-steep slope: pushed back along the
    // surface normal so the character slides and cannot climb).
    // cap.a/cap.b are the lower/upper sphere centres; the returned
    // position is the feet (cap.a dropped by radius), matching
    // PlayerState::position. Capsule approximated by 3 spheres.
    // Per sphere/brush the contact plane is the one with the largest
    // signed distance s = n.c - d (nearest face); contact when
    // s < radius, penetration radius - s. That handles both resting
    // on a floor slab (centre outside, s = radius) and being pushed
    // into a wall (centre inside, s < 0).
    // Terrain is sampled at the feet centre only: on a sharp crest
    // the capsule shoulders can clip the slope visually, but feet
    // placement (what gameplay reads) is exact.
    SweepResult MoveCapsule(Capsule cap, Vec3 velocity, float dt) const {
        SweepResult r;
        Vec3 feet = cap.a - Vec3{0, 0, cap.radius};
        float segLen = (cap.b - cap.a).Length();
        Vec3 pos = feet + velocity * dt;
        bool brushGrounded = false;
        for (int iter = 0; iter < 4; ++iter) {
            bool moved = false;
            // --- brushes: resolve the worst penetration -----------
            float worstPen = 0.0f;
            Vec3 worstN{};
            bool hit = false;
            EnsureGrids();
            std::vector<int>& cand = brushScratch_;
            if (gridEnabled_) {
                // Same XY footprint the broadphase below tests.
                Bounds column{{pos.x - cap.radius, pos.y - cap.radius, pos.z},
                              {pos.x + cap.radius, pos.y + cap.radius, pos.z}};
                brushGrid_.QueryAabb(column, cand);
                std::sort(cand.begin(), cand.end());
            } else {
                AllIndices(int(brushes_.size()), cand);
            }
            for (int idx : cand) {
                const Brush& b = brushes_[idx];
                if (!Any(Layer::World, b.layer)) continue;
                // Broadphase: capsule column vs brush bounds.
                if (pos.x + cap.radius < b.bounds.mins.x ||
                    pos.x - cap.radius > b.bounds.maxs.x ||
                    pos.y + cap.radius < b.bounds.mins.y ||
                    pos.y - cap.radius > b.bounds.maxs.y ||
                    pos.z + segLen + 2.0f * cap.radius < b.bounds.mins.z ||
                    pos.z > b.bounds.maxs.z)
                    continue;
                for (float f : {0.0f, 0.5f, 1.0f}) {
                    Vec3 c = pos + Vec3{0, 0, cap.radius + segLen * f};
                    float maxS = -1e30f;
                    Vec3 maxN{};
                    for (const auto& p : b.planes) {
                        float s = p.n.Dot(c) - p.d;
                        if (s > maxS) { maxS = s; maxN = p.n; }
                    }
                    float pen = cap.radius - maxS;
                    if (pen > worstPen) {
                        worstPen = pen; worstN = maxN; hit = true;
                    }
                }
            }
            if (hit && worstPen > 0.0005f) {
                pos = pos + worstN * (worstPen + 0.0005f);
                float vn = velocity.Dot(worstN);
                if (vn < 0) velocity = velocity - worstN * vn;
                if (worstN.z > 0.7f) {
                    r.grounded = true; r.groundNormal = worstN;
                    brushGrounded = true;
                }
                moved = true;
            }
            // --- heightfield --------------------------------------
            if (heightfield_ && heightfield_->Contains(pos.x, pos.y)) {
                const float ground = heightfield_->HeightAt(pos.x, pos.y);
                const Vec3 n = heightfield_->NormalAt(pos.x, pos.y);
                const bool walkable = n.z >= maxWalkSlopeCos_;
                if (pos.z < ground - 0.0005f) {
                    const float rise = ground - pos.z;
                    // Ledge step-up: steep face, but flat ground a
                    // capsule-radius ahead within step height.
                    bool ledge = false;
                    if (!walkable && rise <= stepHeight_) {
                        Vec3 flat{velocity.x, velocity.y, 0};
                        if (flat.Length() > 0.1f) {
                            Vec3 ahead = pos + flat.Normalized() *
                                                   (cap.radius + 0.05f);
                            ledge = heightfield_->Contains(ahead.x, ahead.y) &&
                                heightfield_->NormalAt(ahead.x, ahead.y).z >=
                                    maxWalkSlopeCos_ &&
                                heightfield_->HeightAt(ahead.x, ahead.y) -
                                        pos.z <=
                                    stepHeight_;
                        }
                    }
                    if (walkable || ledge) {
                        pos.z = ground;
                        float vn = velocity.Dot(n);
                        if (vn < 0) velocity = velocity - n * vn;
                        if (walkable) {
                            r.grounded = true; r.groundNormal = n;
                        }
                    } else {
                        // Too steep: push out along the normal. The
                        // horizontal part shoves the feet downhill
                        // faster than wish-velocity climbs, so the
                        // character slides instead of scaling cliffs.
                        float push = std::min(
                            rise / std::max(n.z, 0.2f), 1.0f);
                        pos = pos + n * push;
                        // Slide: penetration push alone is slow
                        // because character controllers re-zero
                        // horizontal velocity against friction each
                        // tick, so add a downhill drift scaled by
                        // steepness (n.xy points downhill).
                        Vec3 downhill{n.x, n.y, 0};
                        float slopeSin = downhill.Length();
                        if (slopeSin > 0.01f && dt > 0.0f) {
                            pos = pos + downhill * (2.2f * dt);
                            // Undo this tick's uphill progress, so
                            // even sprint wish-velocity cannot scale
                            // a too-steep slope (wall-like block).
                            Vec3 uphill = downhill * (-1.0f / slopeSin);
                            float vUp = velocity.x * uphill.x +
                                        velocity.y * uphill.y;
                            if (vUp > 0.0f)
                                pos = pos - uphill * (vUp * dt);
                        }
                        float vn = velocity.Dot(n);
                        if (vn < 0) velocity = velocity - n * vn;
                        r.grounded = false;
                    }
                    moved = true;
                } else if (!brushGrounded && velocity.z <= 0.01f &&
                           walkable && pos.z - ground <= snapDown_) {
                    // Downhill stick / landing snap. Skipped while
                    // standing on a brush (roof, crate) so terrain
                    // below it cannot pull the feet through the brush;
                    // skipped while rising so jumps leave the ground.
                    if (pos.z > ground + 0.0005f) moved = true;
                    pos.z = ground;
                    r.grounded = true; r.groundNormal = n;
                    if (velocity.z < 0.0f) velocity.z = 0.0f;
                }
            }
            if (!moved) break;
        }
        // Resting contact: standing exactly on a surface counts as
        // grounded even with no penetration to resolve. The normal
        // check keeps a too-steep slope from reading as ground.
        if (!r.grounded && velocity.z <= 0.0f) {
            Ray ray{{pos.x, pos.y, pos.z + 0.3f}, {0, 0, -1}, 0.4f};
            Hit h = Raycast(ray, Layer::World);
            if (h.hit && pos.z - h.point.z < 0.05f &&
                h.normal.z >= std::min(0.7f, maxWalkSlopeCos_)) {
                r.grounded = true; r.groundNormal = h.normal;
            }
        }
        r.position = pos; r.velocity = velocity;
        return r;
    }

    // Ground height under a point (terrain/brush tops), -1e6 if
    // none. The probe starts searchUp above p: with a heightfield,
    // p buried more than searchUp under the surface finds no ground
    // (the ray starts inside solid), so pass a point near/above the
    // expected surface, as existing callers do.
    float GroundHeight(Vec3 p, float searchUp = 2.0f, float searchDown = 1000.0f) const {
        Ray ray{{p.x, p.y, p.z + searchUp}, {0, 0, -1}, searchUp + searchDown};
        Hit h = Raycast(ray, Layer::World);
        return h.hit ? h.point.z : -1e6f;
    }

private:
    // Lazy grid (re)build: bulk AddBrush during map load costs one
    // build on first query; per-tick capsule refill likewise.
    void EnsureGrids() const {
        if (brushGridDirty_) {
            std::vector<Bounds> bounds;
            bounds.reserve(brushes_.size());
            for (const Brush& b : brushes_)
                bounds.push_back({b.bounds.mins, b.bounds.maxs});
            brushGrid_.Rebuild(bounds);
            brushGridDirty_ = false;
        }
        if (capsuleGridDirty_) {
            std::vector<Bounds> bounds;
            bounds.reserve(capsules_.size());
            for (const DynamicCapsule& c : capsules_) {
                float r = std::max(c.body.radius,
                                   c.hasHead ? c.head.radius : 0.0f);
                Vec3 lo{std::min(c.body.a.x, c.body.b.x) - r,
                        std::min(c.body.a.y, c.body.b.y) - r,
                        std::min(c.body.a.z, c.body.b.z) - r};
                Vec3 hi{std::max(c.body.a.x, c.body.b.x) + r,
                        std::max(c.body.a.y, c.body.b.y) + r,
                        std::max(c.body.a.z, c.body.b.z) + r};
                if (c.hasHead) {
                    lo.x = std::min({lo.x, c.head.a.x - r, c.head.b.x - r});
                    lo.y = std::min({lo.y, c.head.a.y - r, c.head.b.y - r});
                    lo.z = std::min({lo.z, c.head.a.z - r, c.head.b.z - r});
                    hi.x = std::max({hi.x, c.head.a.x + r, c.head.b.x + r});
                    hi.y = std::max({hi.y, c.head.a.y + r, c.head.b.y + r});
                    hi.z = std::max({hi.z, c.head.a.z + r, c.head.b.z + r});
                }
                bounds.push_back({lo, hi});
            }
            // Bots are sparse and move: fixed 16 m cells beat auto
            // (which would size cells to the whole island).
            capsuleGrid_.Rebuild(bounds, 16.0f);
            capsuleGridDirty_ = false;
        }
    }
    static void AllIndices(int n, std::vector<int>& out) {
        out.clear();
        out.reserve(size_t(n));
        for (int i = 0; i < n; ++i) out.push_back(i);
    }
    // Candidates along the ray, sorted so equal-distance ties
    // resolve exactly as the brute-force loop did.
    const std::vector<int>& BrushCandidates(const Ray& ray) const {
        EnsureGrids();
        if (!gridEnabled_) {
            AllIndices(int(brushes_.size()), brushScratch_);
            return brushScratch_;
        }
        float len = std::min(ray.maxDist, 1e7f);
        brushGrid_.QuerySegment(ray.origin,
                                ray.origin + ray.dir * len, 0.0f,
                                brushScratch_);
        std::sort(brushScratch_.begin(), brushScratch_.end());
        return brushScratch_;
    }
    const std::vector<int>& CapsuleCandidates(const Ray& ray) const {
        EnsureGrids();
        if (!gridEnabled_) {
            AllIndices(int(capsules_.size()), capsuleScratch_);
            return capsuleScratch_;
        }
        float len = std::min(ray.maxDist, 1e7f);
        capsuleGrid_.QuerySegment(ray.origin,
                                  ray.origin + ray.dir * len, 0.0f,
                                  capsuleScratch_);
        std::sort(capsuleScratch_.begin(), capsuleScratch_.end());
        return capsuleScratch_;
    }

    std::vector<Brush> brushes_;
    std::vector<DynamicCapsule> capsules_;
    mutable SpatialGrid brushGrid_, capsuleGrid_;
    mutable bool brushGridDirty_ = true, capsuleGridDirty_ = true;
    mutable std::vector<int> brushScratch_, capsuleScratch_;
    bool gridEnabled_ = true;
    std::shared_ptr<const Heightfield> heightfield_;
    float maxWalkSlopeCos_ = 0.6428f; // cos(50 deg)
    float stepHeight_ = 0.55f;
    float snapDown_ = 0.65f;
};

// Projectile integration step (ballistics): gravity + quadratic
// drag relative to the air mass, so weather wind (environment.h)
// pushes rounds sideways/downrange exactly as drag would: a
// tailwind reduces drag, a crosswind drifts the round. Wind is
// horizontal m/s; zero wind = the old still-air step.
inline void IntegrateProjectile(Vec3& pos, Vec3& vel, float dt,
                                float gravity = 9.81f, float dragK = 0.0f,
                                Vec3 wind = {}) {
    vel.z -= gravity * dt;
    if (dragK > 0) {
        Vec3 airVel = vel - wind;
        vel = vel - airVel * (dragK * airVel.Length() * dt);
    } else if (wind.Length() > 0.01f) {
        // Drag-free rounds still feel a whisper of wind so the
        // effect never fully vanishes for low-drag defs.
        vel = vel + (wind - vel) * (0.012f * dt);
    }
    pos = pos + vel * dt;
}

} // namespace ne::physics
