// buildings.cpp - see buildings.h.
#include "buildings.h"

#include "terrain.h" // Terrain, TerrainMesh, PropInstance

#include <algorithm>
#include <array>
#include <cmath>
#include <map>
#include <utility>

namespace ne::game {
namespace {

// splitmix64, same family as terrain.cpp (deterministic layout).
struct Rng {
    uint64_t s;
    explicit Rng(uint64_t seed) : s(seed ? seed : 0x9E3779B97F4A7C15ull) {}
    uint64_t Next() {
        s += 0x9E3779B97F4A7C15ull;
        uint64_t z = s;
        z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
        z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
        return z ^ (z >> 31);
    }
    float Float01() { return float(Next() >> 40) / float(1u << 24); }
    float Range(float lo, float hi) { return lo + (hi - lo) * Float01(); }
    int Int(int n) { return n > 0 ? int(Next() % uint64_t(n)) : 0; }
    bool Chance(float p) { return Float01() < p; }
    template <typename T> void Shuffle(std::vector<T>& v) {
        for (size_t i = v.size(); i > 1; --i)
            std::swap(v[i - 1], v[size_t(Int(int(i)))]);
    }
};

uint64_t HashSeed(uint64_t a, uint64_t b) {
    uint64_t z = a + 0x9E3779B97F4A7C15ull + (b << 6) + (b >> 2);
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
    return z ^ (z >> 31);
}

// Per-building layout choices, derived (not stored) so the mesh,
// collision and loot passes all agree on door/partition/stair.
struct Layout {
    float doorX = 0.0f;       // main door centre, local X
    float doorWidth = 1.1f;
    bool partition = false;
    float partitionX = 0.0f;  // interior wall plane x = const
    float stairX0 = 0.0f;     // interior flight bottom (ascends +X)
    float stairRun = 4.2f;
    bool exteriorStair = false; // flat 1-storey: side stairs to roof
    bool roofFlight = false;    // flat 2-storey: 2nd flight to roof
};

Layout ComputeLayout(const Building& b, int index) {
    Rng rng(HashSeed(uint64_t(index + 1) * 0xB011D5ull,
                     uint64_t(int(b.center.x * 4.0f) + 4096) << 20 |
                         uint64_t(int(b.center.y * 4.0f) + 4096)));
    Layout l;
    l.doorWidth = b.kind == BuildingKind::Warehouse ? 2.6f : 1.1f;
    l.doorX = b.kind == BuildingKind::Warehouse
                  ? rng.Range(-1.0f, 1.0f)
                  : rng.Range(-b.width * 0.22f, b.width * 0.22f);
    l.partition = b.kind != BuildingKind::Warehouse && b.width >= 8.0f;
    // Partition away from the door swing, leaving a back corridor
    // (stair strip) open along the +Y wall.
    l.partitionX = l.doorX + (l.doorX < 0.0f ? 2.4f : -2.4f);
    l.partitionX = Clamp(l.partitionX, -b.width * 0.5f + 2.2f,
                         b.width * 0.5f - 2.2f);
    l.stairRun = std::min(4.4f, b.width - 2.6f);
    l.stairX0 = -b.width * 0.5f + 0.85f;
    l.exteriorStair = b.roof == RoofKind::Flat && b.floors == 1 &&
                      b.kind != BuildingKind::Warehouse;
    l.roofFlight = b.roof == RoofKind::Flat && b.floors >= 2;
    return l;
}

constexpr float kWallT = 0.28f; // exterior wall thickness

// ---- primitives: one list drives both mesh and collision -------------------
// A Prim is render triangles + collision planes for the same solid,
// so geometry and brushes can never drift apart.

struct Prim {
    std::string material;
    physics::Surface surface = physics::Surface::Concrete;
    bool render = true;
    bool collide = true;
    struct Tri {
        Vec3 p[3];
        Vec2 uv[3];
    };
    std::vector<Tri> tris;
    std::vector<physics::Brush::Plane> planes;
    Bounds bounds{};
    bool boundsInit = false;
    void Expand(Vec3 p) {
        if (!boundsInit) {
            bounds.mins = bounds.maxs = p;
            boundsInit = true;
            return;
        }
        bounds.mins.x = std::min(bounds.mins.x, p.x);
        bounds.mins.y = std::min(bounds.mins.y, p.y);
        bounds.mins.z = std::min(bounds.mins.z, p.z);
        bounds.maxs.x = std::max(bounds.maxs.x, p.x);
        bounds.maxs.y = std::max(bounds.maxs.y, p.y);
        bounds.maxs.z = std::max(bounds.maxs.z, p.z);
    }
};

Vec2 PlanarUv(Vec3 p, Vec3 n) {
    float ax = std::fabs(n.x), ay = std::fabs(n.y), az = std::fabs(n.z);
    if (az >= ax && az >= ay) return {p.x * 0.5f, p.y * 0.5f};
    if (ax >= ay) return {p.y * 0.5f, p.z * 0.5f};
    return {p.x * 0.5f, p.z * 0.5f};
}

void AddTri(Prim& prim, Vec3 a, Vec3 b, Vec3 c) {
    Vec3 n = (b - a).Cross(c - a);
    if (n.Length() < 1e-9f) return;
    n = n.Normalized();
    Prim::Tri tri;
    tri.p[0] = a; tri.p[1] = b; tri.p[2] = c;
    for (int i = 0; i < 3; ++i) {
        tri.uv[i] = PlanarUv(tri.p[i], n);
        prim.Expand(tri.p[i]);
    }
    prim.tris.push_back(tri);
}
void AddQuad(Prim& prim, Vec3 a, Vec3 b, Vec3 c, Vec3 d) {
    AddTri(prim, a, b, c);
    AddTri(prim, a, c, d);
}

// Oriented box: centre + orthonormal axes + half extents.
Prim& AddBox(std::vector<Prim>& prims, Vec3 center, const Vec3 axes[3],
             Vec3 half, const char* material, physics::Surface surface,
             bool render = true, bool collide = true) {
    Prim prim;
    prim.material = material;
    prim.surface = surface;
    prim.render = render;
    prim.collide = collide;
    const float h[3] = {half.x, half.y, half.z};
    Vec3 corner[2][2][2];
    for (int ix = 0; ix < 2; ++ix)
        for (int iy = 0; iy < 2; ++iy)
            for (int iz = 0; iz < 2; ++iz) {
                Vec3 p = center;
                p = p + axes[0] * (ix ? h[0] : -h[0]);
                p = p + axes[1] * (iy ? h[1] : -h[1]);
                p = p + axes[2] * (iz ? h[2] : -h[2]);
                corner[ix][iy][iz] = p;
            }
    // Faces wound CCW seen from outside.
    AddQuad(prim, corner[1][0][0], corner[1][1][0], corner[1][1][1],
            corner[1][0][1]); // +X
    AddQuad(prim, corner[0][1][0], corner[0][0][0], corner[0][0][1],
            corner[0][1][1]); // -X
    AddQuad(prim, corner[1][1][0], corner[0][1][0], corner[0][1][1],
            corner[1][1][1]); // +Y
    AddQuad(prim, corner[0][0][0], corner[1][0][0], corner[1][0][1],
            corner[0][0][1]); // -Y
    AddQuad(prim, corner[0][0][1], corner[1][0][1], corner[1][1][1],
            corner[0][1][1]); // +Z
    AddQuad(prim, corner[0][1][0], corner[1][1][0], corner[1][0][0],
            corner[0][0][0]); // -Z
    if (collide)
        for (int i = 0; i < 3; ++i) {
            prim.planes.push_back(
                {axes[i], axes[i].Dot(center) + h[i], surface});
            prim.planes.push_back(
                {axes[i] * -1.0f, -axes[i].Dot(center) + h[i], surface});
        }
    prims.push_back(std::move(prim));
    return prims.back();
}

// Yaw-only box (the common case).
Prim& AddYawBox(std::vector<Prim>& prims, Vec3 center, Vec3 half,
                float yawDeg, const char* material,
                physics::Surface surface, bool render = true,
                bool collide = true) {
    float c = std::cos(DegToRad(yawDeg)), s = std::sin(DegToRad(yawDeg));
    Vec3 axes[3] = {{c, s, 0}, {-s, c, 0}, {0, 0, 1}};
    return AddBox(prims, center, axes, half, material, surface, render,
                  collide);
}

// Vertical cylinder (barrel): round render, box brush.
void AddCylinder(std::vector<Prim>& prims, Vec3 base, float radius,
                 float height, const char* material,
                 physics::Surface surface, bool collide = true) {
    Prim prim;
    prim.material = material;
    prim.surface = surface;
    prim.collide = collide;
    constexpr int kSides = 12;
    Vec3 ring[2][kSides];
    for (int k = 0; k < kSides; ++k) {
        float a = float(k) / kSides * 2.0f * kPi;
        Vec3 d{std::cos(a) * radius, std::sin(a) * radius, 0};
        ring[0][k] = base + d;
        ring[1][k] = base + d + Vec3{0, 0, height};
    }
    Vec3 topC = base + Vec3{0, 0, height};
    for (int k = 0; k < kSides; ++k) {
        int k2 = (k + 1) % kSides;
        AddQuad(prim, ring[0][k], ring[0][k2], ring[1][k2], ring[1][k]);
        AddTri(prim, topC, ring[1][k], ring[1][k2]);
        AddTri(prim, base, ring[0][k2], ring[0][k]);
    }
    if (collide) {
        Vec3 center = base + Vec3{0, 0, height * 0.5f};
        float r = radius * 0.92f;
        const Vec3 axes[3] = {{1, 0, 0}, {0, 1, 0}, {0, 0, 1}};
        const float h[3] = {r, r, height * 0.5f};
        for (int i = 0; i < 3; ++i) {
            prim.planes.push_back(
                {axes[i], axes[i].Dot(center) + h[i], surface});
            prim.planes.push_back(
                {axes[i] * -1.0f, -axes[i].Dot(center) + h[i], surface});
        }
    }
    prims.push_back(std::move(prim));
}

// Local frame builder: origin + yaw, local +Z is world +Z. Building
// and town geometry is authored local and transformed here.
struct Frame {
    Vec3 origin;
    float c = 1.0f, s = 0.0f; // cos/sin of yaw
    std::vector<Prim>& prims;
    Frame(Vec3 o, float yawDeg, std::vector<Prim>& p)
        : origin(o), c(std::cos(DegToRad(yawDeg))),
          s(std::sin(DegToRad(yawDeg))), prims(p) {}
    Vec3 Pt(Vec3 local) const {
        return origin + Vec3{local.x * c - local.y * s,
                             local.x * s + local.y * c, local.z};
    }
    Vec3 Dir(Vec3 local) const {
        return Vec3{local.x * c - local.y * s, local.x * s + local.y * c,
                    local.z}
            .Normalized();
    }
    // Axis-aligned local box.
    void Box(Vec3 center, Vec3 half, const char* material,
             physics::Surface surface, bool render = true,
             bool collide = true) {
        Vec3 axes[3] = {Dir({1, 0, 0}), Dir({0, 1, 0}), {0, 0, 1}};
        AddBox(prims, Pt(center), axes, half, material, surface, render,
               collide);
    }
    // Local box with extra yaw inside the frame (door/gate leaves).
    void BoxYaw(Vec3 center, Vec3 half, float yawLocalDeg,
                const char* material, physics::Surface surface,
                bool render = true, bool collide = true) {
        float lc = std::cos(DegToRad(yawLocalDeg));
        float ls = std::sin(DegToRad(yawLocalDeg));
        Vec3 axes[3] = {Dir({lc, ls, 0}), Dir({-ls, lc, 0}), {0, 0, 1}};
        AddBox(prims, Pt(center), axes, half, material, surface, render,
               collide);
    }
    // Local box with arbitrary local axes (roof slabs, stringers).
    void BoxAxes(Vec3 center, const Vec3 localAxes[3], Vec3 half,
                 const char* material, physics::Surface surface,
                 bool render = true, bool collide = true) {
        Vec3 axes[3] = {Dir(localAxes[0]), Dir(localAxes[1]),
                        Dir(localAxes[2])};
        AddBox(prims, Pt(center), axes, half, material, surface, render,
               collide);
    }
    // Collision plane from a local normal + a local point on it.
    void Plane(Prim& prim, Vec3 localNormal, Vec3 localPoint,
               physics::Surface surface) {
        Vec3 n = Dir(localNormal);
        prim.planes.push_back({n, n.Dot(Pt(localPoint)), surface});
    }
};

struct Opening {
    float center = 0.0f; // along the wall, from wall centre
    float width = 1.0f;
    float sill = 0.0f; // above wall base
    float top = 2.2f;
    bool window = false;
};

// One wall, segmented into boxes around its openings. alongX: the
// wall runs along local X at y=fixed; else along Y at x=fixed.
// Openings are real holes: segments beside/below/above them only.
void AddWall(Frame& f, bool alongX, float fixed, float length,
             float baseZ, float height, float thickness,
             std::vector<Opening> openings, const char* material,
             physics::Surface surface, bool frames = true) {
    std::sort(openings.begin(), openings.end(),
              [](const Opening& a, const Opening& b) {
                  return a.center < b.center;
              });
    auto segment = [&](float u0, float u1, float z0, float z1) {
        if (u1 - u0 < 0.03f || z1 - z0 < 0.03f) return;
        float uc = (u0 + u1) * 0.5f, zc = (z0 + z1) * 0.5f;
        Vec3 center = alongX ? Vec3{uc, fixed, zc} : Vec3{fixed, uc, zc};
        Vec3 half = alongX ? Vec3{(u1 - u0) * 0.5f, thickness * 0.5f,
                                  (z1 - z0) * 0.5f}
                           : Vec3{thickness * 0.5f, (u1 - u0) * 0.5f,
                                  (z1 - z0) * 0.5f};
        f.Box(center, half, material, surface);
    };
    float cursor = -length * 0.5f;
    for (const Opening& o : openings) {
        float o0 = o.center - o.width * 0.5f;
        float o1 = o.center + o.width * 0.5f;
        segment(cursor, o0, baseZ, baseZ + height);
        segment(o0, o1, baseZ, baseZ + o.sill);          // below sill
        segment(o0, o1, baseZ + o.top, baseZ + height);  // lintel band
        cursor = o1;
        if (!frames) continue;
        // Trim frame (render only): jambs, head, sill, mullions.
        float ft = thickness + 0.10f;
        auto trim = [&](float uc, float zc, float ulen, float zlen) {
            Vec3 center = alongX ? Vec3{uc, fixed, zc}
                                 : Vec3{fixed, uc, zc};
            Vec3 half = alongX ? Vec3{ulen * 0.5f, ft * 0.5f, zlen * 0.5f}
                               : Vec3{ft * 0.5f, ulen * 0.5f, zlen * 0.5f};
            f.Box(center, half, "buildings/trim", physics::Surface::Wood,
                  true, false);
        };
        float oh = o.top - o.sill;
        trim(o0 - 0.04f, baseZ + o.sill + oh * 0.5f, 0.09f, oh + 0.1f);
        trim(o1 + 0.04f, baseZ + o.sill + oh * 0.5f, 0.09f, oh + 0.1f);
        trim(o.center, baseZ + o.top + 0.04f, o.width + 0.16f, 0.09f);
        if (o.window) {
            trim(o.center, baseZ + o.sill - 0.03f, o.width + 0.22f,
                 0.08f); // sill ledge
            trim(o.center, baseZ + o.sill + oh * 0.5f, 0.05f, oh);
            trim(o.center, baseZ + o.sill + oh * 0.5f, o.width, 0.05f);
        }
    }
    segment(cursor, length * 0.5f, baseZ, baseZ + height);
}

// Slab (floor/roof) over a rectangle, optionally with a rectangular
// stairwell hole: decomposed into up to 4 boxes.
void AddSlab(Frame& f, float hx, float hy, float topZ, float thickness,
             const char* material, physics::Surface surface,
             bool hasHole = false, float holeX0 = 0, float holeX1 = 0,
             float holeY0 = 0, float holeY1 = 0) {
    float zc = topZ - thickness * 0.5f;
    auto box = [&](float x0, float x1, float y0, float y1) {
        if (x1 - x0 < 0.03f || y1 - y0 < 0.03f) return;
        f.Box({(x0 + x1) * 0.5f, (y0 + y1) * 0.5f, zc},
              {(x1 - x0) * 0.5f, (y1 - y0) * 0.5f, thickness * 0.5f},
              material, surface);
    };
    if (!hasHole) {
        box(-hx, hx, -hy, hy);
        return;
    }
    box(-hx, holeX0, -hy, hy);
    box(holeX1, hx, -hy, hy);
    box(holeX0, holeX1, -hy, holeY0);
    box(holeX0, holeX1, holeY1, hy);
}

// Stair flight: visible steps over an invisible wedge-ramp brush
// (smooth climb/descent, no step snagging). uDir = ascent direction
// (unit, horizontal, local), origin = centre of the bottom step's
// front edge at baseZ. solidSteps fills each step to baseZ
// (interior/exterior mass); otherwise floating treads + stringer.
void AddFlight(Frame& f, Vec3 origin, Vec3 uDir, float run, float rise,
               float width, const char* material,
               physics::Surface surface, bool solidSteps,
               bool railing = true) {
    Vec3 vDir{-uDir.y, uDir.x, 0}; // across the flight
    int steps = std::max(4, int(std::round(rise / 0.25f)));
    float tread = run / float(steps);
    for (int i = 0; i < steps; ++i) {
        float topZ = origin.z + rise * float(i + 1) / float(steps);
        Vec3 c = origin + uDir * (tread * (float(i) + 0.5f));
        float halfZ = solidSteps ? (topZ - origin.z) * 0.5f : 0.07f;
        c.z = solidSteps ? origin.z + halfZ : topZ - halfZ;
        // Box axes: u along flight, v across, z up.
        Vec3 axes[3] = {uDir, vDir, {0, 0, 1}};
        f.BoxAxes(c, axes, {tread * 0.5f + 0.015f, width * 0.5f, halfZ},
                  material, surface, true, false); // wedge collides
    }
    if (!solidSteps) {
        // Sloped stringer under the treads.
        float len = std::sqrt(run * run + rise * rise);
        Vec3 uSlope = (uDir * run + Vec3{0, 0, rise}) / len;
        Vec3 wSlope = vDir.Cross(uSlope).Normalized();
        Vec3 axes[3] = {uSlope, vDir, wSlope};
        Vec3 c = origin + uDir * (run * 0.5f) +
                 Vec3{0, 0, rise * 0.5f - 0.22f};
        f.BoxAxes(c, axes, {len * 0.5f, width * 0.5f - 0.06f, 0.09f},
                  material, surface, true, false);
    }
    // Wedge-ramp collision (invisible): triangle cross-section
    // (0,base) (run,base) (run,base+rise) extruded across width.
    {
        Prim prim;
        prim.material = material;
        prim.surface = surface;
        prim.render = false;
        prim.collide = true;
        Vec3 top = origin + uDir * run + Vec3{0, 0, rise};
        f.Plane(prim, {0, 0, -1}, origin, surface);           // bottom
        f.Plane(prim, uDir, top, surface);                    // back
        f.Plane(prim, vDir, origin + vDir * (width * 0.5f), surface);
        f.Plane(prim, vDir * -1.0f, origin - vDir * (width * 0.5f),
                surface);
        Vec3 slopeN = (uDir * -rise + Vec3{0, 0, run}).Normalized();
        f.Plane(prim, slopeN, origin, surface);               // slope
        // Bounds from the wedge corners.
        for (float su : {0.0f, run})
            for (float sv : {-width * 0.5f, width * 0.5f})
                for (float sz : {0.0f, rise})
                    prim.Expand(f.Pt(origin + uDir * su + vDir * sv +
                                     Vec3{0, 0, sz}));
        f.prims.push_back(std::move(prim));
    }
    if (!railing) return;
    // Open-side railing: posts + sloped handrail (render only).
    // Open side is -vDir by convention of the callers.
    Vec3 side = vDir * -(width * 0.5f - 0.05f);
    int posts = std::max(2, int(run / 1.1f));
    for (int i = 0; i <= posts; ++i) {
        float t = float(i) / float(posts);
        Vec3 c = origin + uDir * (run * t) + side +
                 Vec3{0, 0, rise * t + 0.45f};
        f.Box(c, {0.035f, 0.035f, 0.45f}, "buildings/trim",
              physics::Surface::Wood, true, false);
    }
    float len = std::sqrt(run * run + rise * rise);
    Vec3 uSlope = (uDir * run + Vec3{0, 0, rise}) / len;
    Vec3 wSlope = vDir.Cross(uSlope).Normalized();
    Vec3 axes[3] = {uSlope, vDir, wSlope};
    Vec3 c = origin + uDir * (run * 0.5f) + side +
             Vec3{0, 0, rise * 0.5f + 0.92f};
    f.BoxAxes(c, axes, {len * 0.5f, 0.04f, 0.04f}, "buildings/trim",
              physics::Surface::Wood, true, false);
}

// Threshold ramp: wedge from yard level up to the floor slab at a
// doorway. A plain step/slab edge snags the character capsule
// (nearest-face contact pushes back, not up), a slope does not.
void AddThresholdRamp(Frame& f, float centerX, float wallY, float dirY,
                      float width) {
    // dirY -1 = front door (ramp extends to -Y), +1 = back door.
    float yOut = wallY + dirY * 0.95f;
    float yIn = wallY - dirY * 0.10f;
    float zOut = -0.20f, zIn = 0.01f;
    float x0 = centerX - width * 0.5f, x1 = centerX + width * 0.5f;
    Prim prim;
    prim.material = "buildings/concrete";
    prim.surface = physics::Surface::Concrete;
    Vec3 a = f.Pt({x0, yOut, zOut}), b = f.Pt({x1, yOut, zOut});
    Vec3 c = f.Pt({x1, yIn, zIn}), d = f.Pt({x0, yIn, zIn});
    Vec3 aB = f.Pt({x0, yOut, zOut - 0.25f});
    Vec3 bB = f.Pt({x1, yOut, zOut - 0.25f});
    Vec3 cB = f.Pt({x1, yIn, zIn - 0.25f});
    Vec3 dB = f.Pt({x0, yIn, zIn - 0.25f});
    if (dirY < 0) {
        AddQuad(prim, a, b, c, d);       // slope
        AddQuad(prim, b, a, aB, bB);     // outer face
        AddQuad(prim, a, d, dB, aB);     // left
        AddQuad(prim, c, b, bB, cB);     // right
    } else {
        AddQuad(prim, b, a, d, c);
        AddQuad(prim, a, b, bB, aB);
        AddQuad(prim, d, a, aB, dB);
        AddQuad(prim, b, c, cB, bB);
    }
    Vec3 slopeDir{0, yIn - yOut, zIn - zOut};
    Vec3 slopeN = Vec3{1, 0, 0}.Cross(slopeDir).Normalized();
    if (slopeN.z < 0) slopeN = slopeN * -1.0f;
    f.Plane(prim, slopeN, {centerX, yOut, zOut}, prim.surface);
    f.Plane(prim, {-1, 0, 0}, {x0, 0, 0}, prim.surface);
    f.Plane(prim, {1, 0, 0}, {x1, 0, 0}, prim.surface);
    f.Plane(prim, {0, 0, -1}, {0, 0, zOut - 0.25f}, prim.surface);
    f.Plane(prim, {0, -dirY, 0}, {0, yIn, 0}, prim.surface);
    for (Vec3 v : {a, b, c, d, aB, bB, cB, dB}) prim.Expand(v);
    f.prims.push_back(std::move(prim));
}

// ---- one building -----------------------------------------------------------

const char* WallMaterial(int palette) {
    static const char* kMats[5] = {"buildings/wall0_plaster",
                                   "buildings/wall1_brick",
                                   "buildings/wall2_plaster",
                                   "buildings/wall3_stucco",
                                   "buildings/wall4_brick"};
    return kMats[((palette % 5) + 5) % 5];
}
const char* RoofMaterial(int palette) {
    static const char* kMats[3] = {"buildings/roof0_tile",
                                   "buildings/roof1_metal",
                                   "buildings/roof2_tile"};
    return kMats[((palette % 3) + 3) % 3];
}

std::vector<Opening> WindowRow(float length, int count, float sill,
                               float top, float width = 1.15f) {
    std::vector<Opening> out;
    for (int i = 0; i < count; ++i) {
        float u = count == 1 ? 0.0f
                             : -length * 0.5f + length * float(i + 1) /
                                                    float(count + 1);
        out.push_back({u, width, sill, top, true});
    }
    return out;
}

void AddBuildingPrims(std::vector<Prim>& prims, const Building& b,
                      int index) {
    Layout lay = ComputeLayout(b, index);
    Frame f(b.center, b.yawDeg, prims);
    const float hw = b.width * 0.5f, hd = b.depth * 0.5f;
    const float fh = b.floorHeight;
    const float wallTop = fh * float(b.floors);
    const char* wallMat = WallMaterial(b.palette);
    const bool warehouse = b.kind == BuildingKind::Warehouse;
    using S = physics::Surface;

    // Foundation skirt + ground-floor slab + door step.
    f.Box({0, 0, -0.95f}, {hw + 0.12f, hd + 0.12f, 0.75f},
          "buildings/concrete", S::Concrete);
    // Slab edge recessed behind the wall face so the threshold
    // ramp (not a slab corner) meets the capsule at the door.
    AddSlab(f, hw - 0.02f, hd - 0.02f, 0.0f, 0.35f,
            "buildings/floor_wood", S::Wood);
    AddThresholdRamp(f, lay.doorX, -hd, -1.0f, lay.doorWidth + 0.7f);
    if (!warehouse && b.width >= 8.5f)
        AddThresholdRamp(f, -lay.doorX, hd, 1.0f, 1.75f);

    // Walls per storey, openings per facade.
    for (int floor = 0; floor < b.floors; ++floor) {
        float baseZ = fh * float(floor);
        float winSill = warehouse ? 2.3f : 0.95f;
        float winTop = warehouse ? 3.5f : 2.15f;
        // Front (-Y): main door on the ground floor, windows beside.
        std::vector<Opening> front;
        if (floor == 0) {
            front.push_back({lay.doorX, lay.doorWidth, 0.0f,
                             warehouse ? 2.9f : 2.25f, false});
            for (float cand : {-hw + 1.7f, hw - 1.7f, lay.doorX - 2.7f,
                               lay.doorX + 2.7f}) {
                if (std::fabs(cand) > hw - 1.1f) continue;
                if (std::fabs(cand - lay.doorX) <
                    lay.doorWidth * 0.5f + 1.15f)
                    continue;
                bool dup = false;
                for (const Opening& o : front)
                    if (std::fabs(o.center - cand) < 1.6f) dup = true;
                if (!dup && front.size() < 3)
                    front.push_back({cand, 1.15f, winSill, winTop, true});
            }
        } else {
            front = WindowRow(b.width, b.width > 9.0f ? 3 : 2, winSill,
                              winTop);
        }
        AddWall(f, true, -hd + kWallT * 0.5f, b.width, baseZ, fh, kWallT,
                front, wallMat, S::Concrete);
        // Back (+Y): windows; a back door on larger houses.
        std::vector<Opening> back =
            WindowRow(b.width, b.width > 9.0f ? 3 : 2, winSill, winTop);
        if (floor == 0 && !warehouse && b.width >= 8.5f) {
            float backDoorX = -lay.doorX;
            back.erase(std::remove_if(back.begin(), back.end(),
                                      [&](const Opening& o) {
                                          return std::fabs(o.center -
                                                           backDoorX) <
                                                 1.5f;
                                      }),
                       back.end());
            back.push_back({backDoorX, 1.05f, 0.0f, 2.2f, false});
        }
        AddWall(f, true, hd - kWallT * 0.5f, b.width, baseZ, fh, kWallT,
                back, wallMat, S::Concrete);
        // Sides (+/-X), length inset between front/back walls.
        float sideLen = b.depth - 2.0f * kWallT;
        std::vector<Opening> sideL =
            WindowRow(sideLen, b.depth > 7.5f ? 2 : 1, winSill, winTop);
        std::vector<Opening> sideR = sideL;
        if (lay.exteriorStair && floor == 0)
            sideR.clear(); // exterior flight runs past this wall
        if (lay.roofFlight && floor == b.floors - 1)
            sideR.clear(); // roof flight runs past this wall
        AddWall(f, false, -hw + kWallT * 0.5f, sideLen, baseZ, fh, kWallT,
                sideL, wallMat, S::Concrete);
        AddWall(f, false, hw - kWallT * 0.5f, sideLen, baseZ, fh, kWallT,
                sideR, wallMat, S::Concrete);

        // Interior partition with a doorway; stops short of the
        // back wall so the stair corridor stays open.
        if (lay.partition) {
            float y0 = -hd + kWallT, y1 = hd - 1.75f;
            float len = y1 - y0, yc = (y0 + y1) * 0.5f;
            // AddWall centres on the frame origin; emulate the
            // offset span with a wall centred at yc by shifting
            // openings and trimming via two calls is overkill -
            // build it directly as segments around the doorway.
            float doorY = -0.6f, doorW = 1.05f, doorH = 2.15f;
            auto pseg = [&](float ya, float yb, float za, float zb) {
                if (yb - ya < 0.03f || zb - za < 0.03f) return;
                f.Box({lay.partitionX, (ya + yb) * 0.5f,
                       baseZ + (za + zb) * 0.5f},
                      {0.09f, (yb - ya) * 0.5f, (zb - za) * 0.5f},
                      "buildings/interior_plaster", S::Concrete);
            };
            (void)len; (void)yc;
            pseg(y0, doorY - doorW * 0.5f, 0.0f, fh);
            pseg(doorY + doorW * 0.5f, y1, 0.0f, fh);
            pseg(doorY - doorW * 0.5f, doorY + doorW * 0.5f, doorH, fh);
        }
    }

    // Open main-door leaf, flat against the inside front wall.
    if (!warehouse) {
        float leafX = lay.doorX + lay.doorWidth * 0.5f + 0.52f;
        if (leafX > hw - 0.7f) leafX = lay.doorX - lay.doorWidth * 0.5f - 0.52f;
        f.Box({leafX, -hd + kWallT + 0.05f, 1.05f}, {0.5f, 0.035f, 1.05f},
              "buildings/door_wood", S::Wood);
    }
    // Corner boards (render only).
    for (float sx : {-1.0f, 1.0f})
        for (float sy : {-1.0f, 1.0f})
            f.Box({sx * (hw - 0.02f), sy * (hd - 0.02f), wallTop * 0.5f},
                  {0.09f, 0.09f, wallTop * 0.5f}, "buildings/trim",
                  S::Wood, true, false);

    // Second-floor slab with stairwell hole + balustrade.
    const float stairY = hd - 0.85f; // flight centreline (back strip)
    if (b.floors >= 2) {
        float holeX0 = lay.stairX0 - 0.25f;
        float holeX1 = lay.stairX0 + lay.stairRun + 0.35f;
        float holeY0 = hd - 1.65f, holeY1 = hd - kWallT;
        AddSlab(f, hw, hd, fh, 0.28f, "buildings/floor_wood", S::Wood,
                true, holeX0, holeX1, holeY0, holeY1);
        // Balustrade along the hole's open edge, gap at the top
        // landing exit (near holeX1).
        float railX1 = holeX1 - 1.15f;
        if (railX1 > holeX0 + 0.4f) {
            f.Box({(holeX0 + railX1) * 0.5f, holeY0 + 0.05f, fh + 0.5f},
                  {(railX1 - holeX0) * 0.5f, 0.05f, 0.5f},
                  "buildings/trim", S::Wood);
            f.Box({(holeX0 + railX1) * 0.5f, holeY0 + 0.05f, fh + 1.02f},
                  {(railX1 - holeX0) * 0.5f, 0.09f, 0.05f},
                  "buildings/door_wood", S::Wood, true, false);
        }
        // Interior flight: ground -> second floor, along back wall.
        AddFlight(f, {lay.stairX0, stairY, 0.0f}, {1, 0, 0},
                  lay.stairRun, fh, 1.15f, "buildings/stair_concrete",
                  S::Concrete, true);
    }

    // Roof.
    if (b.roof == RoofKind::Flat) {
        float slabTop = wallTop + 0.25f;
        bool hole = lay.roofFlight;
        // Roof flight hole: side strip along +X wall.
        AddSlab(f, hw + 0.18f, hd + 0.18f, slabTop, 0.25f,
                "buildings/roof_flat_concrete", S::Concrete, hole,
                hw - 1.65f, hw - kWallT, -hd + 0.55f, hd - 1.55f);
        // Parapet, with a gap where the exterior stair lands.
        float parH = 0.55f, parT = 0.22f;
        auto parapet = [&](bool alongX, float fixed, float len,
                           std::vector<Opening> gaps) {
            // Reuse wall segmentation: gaps are full-height openings.
            AddWall(f, alongX, fixed, len, slabTop, parH, parT, gaps,
                    wallMat, S::Concrete, false);
        };
        parapet(true, -hd + parT * 0.5f, b.width, {});
        // Back parapet gap onto the exterior-stair balcony.
        std::vector<Opening> backGap;
        if (lay.exteriorStair)
            backGap.push_back({hw - 0.9f, 1.8f, 0.0f, parH, false});
        parapet(true, hd - parT * 0.5f, b.width, backGap);
        parapet(false, -hw + parT * 0.5f, b.depth - 2 * parT, {});
        parapet(false, hw - parT * 0.5f, b.depth - 2 * parT, {});
        if (lay.exteriorStair) {
            // Side flight: ground (front) -> roof (back), +X wall.
            // The wedge tops out flush with the roof slab beside
            // the parapet gap - no landing box edge to snag on.
            float run = b.depth - 0.70f;
            float rise = slabTop + 0.18f; // from pad (floor - 0.18)
            AddFlight(f, {hw + 0.85f, -hd + 0.55f, -0.18f}, {0, 1, 0},
                      run, rise, 1.15f, "buildings/stair_concrete",
                      S::Concrete, true);
            // Balcony landing past the back wall, flush with the
            // wedge top and the roof slab: up the flight, left
            // along the balcony, left through the parapet gap.
            f.Box({hw - 0.05f, hd + 0.475f, slabTop - 0.125f},
                  {1.55f, 0.625f, 0.125f}, "buildings/stair_concrete",
                  S::Concrete);
            for (float px : {hw - 1.45f, hw + 1.35f})
                f.Box({px, hd + 0.95f, (slabTop - 0.18f) * 0.5f},
                      {0.09f, 0.09f, (slabTop + 0.18f) * 0.5f},
                      "buildings/concrete", S::Concrete);
            // Balcony railing: back + outer edges.
            f.Box({hw - 0.05f, hd + 1.02f, slabTop + 0.28f},
                  {1.55f, 0.06f, 0.28f}, wallMat, S::Concrete);
            f.Box({hw + 1.44f, hd + 0.475f, slabTop + 0.28f},
                  {0.06f, 0.625f, 0.28f}, wallMat, S::Concrete);
        }
        if (lay.roofFlight) {
            // Second flight: floor 2 -> roof, along the +X wall,
            // ascending toward the front (-Y). Bottom at the back
            // corner where the first flight lands.
            float run = b.depth - 2.3f;
            AddFlight(f, {hw - 0.95f, hd - 1.75f, fh}, {0, -1, 0}, run,
                      fh + 0.25f, 1.15f, "buildings/stair_wood", S::Wood,
                      false);
            // Balustrade around the roof hole on the roof itself
            // is skipped (open hatch); curb trim instead.
            f.Box({hw - 1.7f, 0.0f, slabTop + 0.06f},
                  {0.06f, hd - 1.0f, 0.06f}, "buildings/trim", S::Wood,
                  true, false);
        }
    } else {
        // Gable roof: two sloped slabs, gable triangles, ridge,
        // exposed rafter beams inside.
        float rise = 1.9f;
        float over = 0.45f;
        float slopeLen = std::sqrt((hd + over) * (hd + over) + rise * rise);
        float ang = std::atan2(rise, hd + over);
        for (float side : {-1.0f, 1.0f}) {
            // Slab axes: X along ridge, Y down-slope, Z slab normal.
            Vec3 ay{0, side * std::cos(ang), -std::sin(ang)};
            Vec3 az{0, side * std::sin(ang), std::cos(ang)};
            Vec3 axes[3] = {{1, 0, 0}, ay, az};
            Vec3 c{0, side * (hd + over) * 0.5f,
                   wallTop + rise * 0.5f + 0.06f};
            f.BoxAxes(c, axes, {hw + over, slopeLen * 0.5f, 0.09f},
                      RoofMaterial(b.palette), S::Concrete);
        }
        f.Box({0, 0, wallTop + rise + 0.10f}, {hw + over, 0.14f, 0.09f},
              "buildings/trim", S::Wood, true, false);
        // Gable triangles (prism, thickness = wall) at both ends.
        for (float side : {-1.0f, 1.0f}) {
            float x = side * (hw - kWallT * 0.5f);
            float x0 = x - kWallT * 0.5f, x1 = x + kWallT * 0.5f;
            Vec3 a0 = f.Pt({x0, -hd, wallTop}), b0 = f.Pt({x0, hd, wallTop});
            Vec3 c0 = f.Pt({x0, 0, wallTop + rise});
            Vec3 a1 = f.Pt({x1, -hd, wallTop}), b1 = f.Pt({x1, hd, wallTop});
            Vec3 c1 = f.Pt({x1, 0, wallTop + rise});
            Prim prim;
            prim.material = wallMat;
            prim.surface = S::Concrete;
            if (side > 0) {
                AddTri(prim, a1, b1, c1);
                AddTri(prim, b0, a0, c0);
            } else {
                AddTri(prim, b0, a0, c0);
                AddTri(prim, a1, b1, c1);
            }
            AddQuad(prim, a0, a1, c1, c0); // -Y slope face
            AddQuad(prim, b1, b0, c0, c1); // +Y slope face
            AddQuad(prim, a1, a0, b0, b1); // bottom
            f.Plane(prim, {side, 0, 0}, {x + side * kWallT * 0.5f, 0, 0},
                    S::Concrete);
            f.Plane(prim, {-side, 0, 0}, {x - side * kWallT * 0.5f, 0, 0},
                    S::Concrete);
            f.Plane(prim, {0, 0, -1}, {0, 0, wallTop}, S::Concrete);
            Vec3 nPos = Vec3{0, rise, hd}.Normalized();
            Vec3 nNeg = Vec3{0, -rise, hd}.Normalized();
            f.Plane(prim, nPos, {0, hd, wallTop}, S::Concrete);
            f.Plane(prim, nNeg, {0, -hd, wallTop}, S::Concrete);
            prim.Expand(a0); prim.Expand(b0); prim.Expand(c0);
            prim.Expand(a1); prim.Expand(b1); prim.Expand(c1);
            prims.push_back(std::move(prim));
        }
        // Rafters / tie beams under the roof.
        int beams = std::max(2, int(b.width / 1.8f));
        for (int i = 0; i < beams; ++i) {
            float x = -hw + b.width * float(i + 1) / float(beams + 1);
            f.Box({x, 0, wallTop - 0.12f}, {0.09f, hd - 0.1f, 0.12f},
                  "buildings/door_wood", S::Wood, true, false);
        }
    }

    // Furniture (collision boxes): table + shelf downstairs, bed
    // upstairs. Placed against walls, clear of door/partition/stair.
    if (!warehouse) {
        float tableX = lay.partition && lay.partitionX < 0 ? hw - 1.6f
                                                           : -hw + 1.6f;
        // Keep the doorway path clear: furniture that would block
        // entry is skipped, not moved into a loot slot.
        if (std::fabs(tableX - lay.doorX) >= 2.3f)
            f.Box({tableX, -hd + 1.15f, 0.42f}, {0.85f, 0.5f, 0.42f},
                  "buildings/door_wood", S::Wood);
        float shelfX = -tableX;
        if (std::fabs(shelfX - lay.doorX) >= 2.0f)
            f.Box({shelfX, -hd + 0.45f, 0.95f}, {0.8f, 0.22f, 0.95f},
                  "buildings/door_wood", S::Wood);
        if (b.floors >= 2)
            f.Box({-hw + 1.35f, -hd + 1.0f, fh + 0.28f},
                  {1.0f, 0.65f, 0.28f}, "buildings/fabric", S::Wood);
    }

    // Compound wall: segmented rectangle with a front gate aligned
    // (clamped) to the door. Segment heights jitter for a lived-in
    // look; cap stones + corner posts on top.
    if (b.compound) {
        Rng rng(HashSeed(uint64_t(index + 7) * 0xC04Full,
                         uint64_t(int(b.center.x) + 8192)));
        float cx = b.compoundHalfX, cy = b.compoundHalfY;
        float gateX = Clamp(lay.doorX, -cx + 1.6f, cx - 1.6f);
        const char* mat = (b.palette % 2 == 0)
                              ? "buildings/compound_brick"
                              : "buildings/compound_stone";
        auto runWall = [&](bool alongX, float fixed, float from, float to,
                           float gateCenter, float gateWidth) {
            float u = from;
            while (u < to - 0.05f) {
                float segLen = std::min(rng.Range(2.2f, 3.4f), to - u);
                float u1 = u + segLen;
                // Split around the gate gap.
                float pieces[2][2] = {{u, u1}, {0, 0}};
                int pieceCount = 1;
                if (gateWidth > 0.0f) {
                    float g0 = gateCenter - gateWidth * 0.5f;
                    float g1 = gateCenter + gateWidth * 0.5f;
                    if (u < g1 && u1 > g0) {
                        pieces[0][0] = u; pieces[0][1] = std::min(u1, g0);
                        pieces[1][0] = std::max(u, g1); pieces[1][1] = u1;
                        pieceCount = 2;
                    }
                }
                float h = rng.Range(1.55f, 1.85f);
                for (int p = 0; p < pieceCount; ++p) {
                    float p0 = pieces[p][0], p1 = pieces[p][1];
                    if (p1 - p0 < 0.15f) continue;
                    float uc = (p0 + p1) * 0.5f;
                    Vec3 center = alongX ? Vec3{uc, fixed, -0.18f + h * 0.5f}
                                         : Vec3{fixed, uc, -0.18f + h * 0.5f};
                    Vec3 half = alongX
                                    ? Vec3{(p1 - p0) * 0.5f, 0.14f, h * 0.5f}
                                    : Vec3{0.14f, (p1 - p0) * 0.5f, h * 0.5f};
                    f.Box(center, half, mat, S::Concrete);
                    Vec3 capC = center;
                    capC.z = -0.18f + h + 0.05f;
                    Vec3 capH = half;
                    capH.z = 0.05f;
                    if (alongX) capH.y = 0.20f; else capH.x = 0.20f;
                    f.Box(capC, capH, "buildings/concrete", S::Concrete,
                          true, false);
                }
                u = u1;
            }
        };
        runWall(true, -cy, -cx, cx, gateX, 1.7f);   // front + gate
        runWall(true, cy, -cx, cx, 0.0f, 0.0f);     // back
        runWall(false, -cx, -cy, cy, 0.0f, 0.0f);   // left
        runWall(false, cx, -cy, cy, 0.0f, 0.0f);    // right
        for (float sx : {-1.0f, 1.0f})
            for (float sy : {-1.0f, 1.0f})
                f.Box({sx * cx, sy * cy, 0.82f}, {0.22f, 0.22f, 1.0f},
                      mat, S::Concrete);
        // Gate posts + open gate leaf against the front wall.
        for (float gx : {gateX - 0.95f, gateX + 0.95f})
            f.Box({gx, -cy, 0.82f}, {0.16f, 0.16f, 1.0f},
                  "buildings/concrete", S::Concrete);
        f.Box({gateX + 1.75f, -cy + 0.22f, 0.62f}, {0.8f, 0.04f, 0.8f},
              "buildings/door_wood", S::Wood);
    }
}

// Crates / barrels / sandbags.
void AddPropPrims(std::vector<Prim>& prims, const BuildingProp& p) {
    using S = physics::Surface;
    switch (p.kind) {
        case BuildingPropKind::Crate: {
            float s = 0.9f * p.scale;
            AddYawBox(prims, p.position + Vec3{0, 0, s * 0.5f},
                      {s * 0.5f, s * 0.5f, s * 0.5f}, p.yawDeg,
                      "buildings/crate_wood", S::Wood);
            // Edge battens (render only).
            Frame f(p.position, p.yawDeg, prims);
            for (float sx : {-1.0f, 1.0f})
                for (float sy : {-1.0f, 1.0f})
                    f.Box({sx * s * 0.5f, sy * s * 0.5f, s * 0.5f},
                          {0.05f, 0.05f, s * 0.5f}, "buildings/trim",
                          S::Wood, true, false);
            f.Box({0, 0, s + 0.02f}, {s * 0.52f, s * 0.52f, 0.03f},
                  "buildings/trim", S::Wood, true, false);
            break;
        }
        case BuildingPropKind::Barrel: {
            float r = 0.32f * p.scale, h = 0.92f * p.scale;
            AddCylinder(prims, p.position, r, h,
                        "buildings/barrel_metal", S::Metal);
            AddCylinder(prims, p.position + Vec3{0, 0, h * 0.28f},
                        r + 0.02f, 0.07f, "buildings/barrel_rust",
                        S::Metal, false);
            AddCylinder(prims, p.position + Vec3{0, 0, h * 0.68f},
                        r + 0.02f, 0.07f, "buildings/barrel_rust",
                        S::Metal, false);
            break;
        }
        case BuildingPropKind::Sandbags: {
            // Three staggered rows of bags, one collision box.
            Frame f(p.position, p.yawDeg, prims);
            float len = 2.2f * p.scale;
            for (int row = 0; row < 3; ++row) {
                int bags = 4 - (row == 2 ? 1 : 0);
                for (int i = 0; i < bags; ++i) {
                    float x = -len * 0.5f +
                              len * (float(i) + 0.5f) / float(bags) +
                              (row % 2 ? 0.12f : -0.06f);
                    f.Box({x, 0, 0.14f + float(row) * 0.24f},
                          {len / float(bags) * 0.48f, 0.26f, 0.13f},
                          "buildings/sandbag", S::Dirt, true, false);
                }
            }
            f.Box({0, 0, 0.38f}, {len * 0.5f, 0.27f, 0.38f},
                  "buildings/sandbag", S::Dirt, false, true);
            break;
        }
    }
}

// Town street + plaza + door paths (render only; the flattened
// heightfield is the ground collision).
void AddTownPrims(std::vector<Prim>& prims, const BuildingSet& set) {
    using S = physics::Surface;
    for (const Town& town : set.towns) {
        Frame f(town.center, town.yawDeg, prims);
        float streetLen = town.radius * 1.55f;
        f.Box({0, 0, 0.03f}, {streetLen * 0.5f, 3.6f, 0.035f},
              "buildings/street_dirt", S::Dirt, true, false);
        AddCylinder(prims, town.center + Vec3{0, 0, 0.0f}, 6.5f, 0.09f,
                    "buildings/street_dirt", S::Dirt, false);
        // Cross street for bigger towns.
        if (town.buildingCount >= 7)
            f.Box({0, 0, 0.025f}, {3.2f, town.radius * 0.62f, 0.03f},
                  "buildings/street_dirt", S::Dirt, true, false);
    }
    // Paths: door -> street edge (row houses) or plaza (end houses).
    for (const Building& b : set.buildings) {
        if (b.townIndex < 0 || b.townIndex >= int(set.towns.size()))
            continue;
        const Town& town = set.towns[size_t(b.townIndex)];
        Frame tf(town.center, town.yawDeg, prims);
        // Door in town-local coords.
        Vec3 d = b.doorPosition - town.center;
        float c = std::cos(DegToRad(town.yawDeg));
        float s = std::sin(DegToRad(town.yawDeg));
        Vec2 local{d.x * c + d.y * s, -d.x * s + d.y * c};
        Vec2 target = std::fabs(local.y) > 5.0f
                          ? Vec2{local.x, local.y > 0 ? 3.6f : -3.6f}
                          : Vec2{local.x > 0 ? 5.0f : -5.0f, 0.0f};
        Vec2 mid{(local.x + target.x) * 0.5f,
                 (local.y + target.y) * 0.5f};
        float len = std::sqrt((target.x - local.x) * (target.x - local.x) +
                              (target.y - local.y) * (target.y - local.y));
        if (len < 1.0f) continue;
        float yaw = RadToDeg(std::atan2(target.y - local.y,
                                        target.x - local.x));
        tf.BoxYaw({mid.x, mid.y, 0.045f}, {len * 0.5f, 0.75f, 0.03f}, yaw,
                  "buildings/path_dirt", S::Dirt, true, false);
    }
}

std::vector<Prim> BuildPrims(const BuildingSet& set) {
    std::vector<Prim> prims;
    prims.reserve(set.buildings.size() * 160 + set.props.size() * 4 + 64);
    AddTownPrims(prims, set);
    for (size_t i = 0; i < set.buildings.size(); ++i)
        AddBuildingPrims(prims, set.buildings[i], int(i));
    for (const BuildingProp& p : set.props) AddPropPrims(prims, p);
    return prims;
}

} // namespace

// ---- public: building helpers ------------------------------------------------

Vec3 Building::ToLocal(Vec3 world) const {
    Vec3 d = world - center;
    float c = std::cos(DegToRad(yawDeg)), s = std::sin(DegToRad(yawDeg));
    return {d.x * c + d.y * s, -d.x * s + d.y * c, d.z};
}
Vec3 Building::ToWorld(Vec3 local) const {
    float c = std::cos(DegToRad(yawDeg)), s = std::sin(DegToRad(yawDeg));
    return center + Vec3{local.x * c - local.y * s,
                         local.x * s + local.y * c, local.z};
}
bool Building::ContainsXZ(Vec3 world, float margin,
                          bool includeCompound) const {
    Vec3 l = ToLocal(world);
    float hx = (includeCompound && compound ? compoundHalfX
                                            : width * 0.5f) +
               margin;
    float hy = (includeCompound && compound ? compoundHalfY
                                            : depth * 0.5f) +
               margin;
    return std::fabs(l.x) <= hx && std::fabs(l.y) <= hy;
}

std::vector<Vec3> BuildingSet::LootPoints() const {
    std::vector<Vec3> out;
    out.reserve(loot.size());
    for (const BuildingLootPoint& p : loot) out.push_back(p.position);
    return out;
}

bool PointInBuilding(const BuildingSet& set, Vec3 world, float margin,
                     bool includeCompound) {
    for (const Building& b : set.buildings)
        if (b.ContainsXZ(world, margin, includeCompound)) return true;
    return false;
}

int ClearPropsNearBuildings(std::vector<PropInstance>& props,
                            const BuildingSet& set, float margin) {
    if (set.empty()) return 0;
    size_t before = props.size();
    props.erase(
        std::remove_if(props.begin(), props.end(),
                       [&](const PropInstance& p) {
                           if (PointInBuilding(set, p.position, margin,
                                               true))
                               return true;
                           // Keep streets/plazas clear of woody
                           // props and rocks (grass may stay).
                           if (p.type == PropType::Grass) return false;
                           for (const Town& town : set.towns) {
                               Vec3 d = p.position - town.center;
                               if (d.x * d.x + d.y * d.y >
                                   town.radius * town.radius)
                                   continue;
                               float c = std::cos(DegToRad(town.yawDeg));
                               float s = std::sin(DegToRad(town.yawDeg));
                               float lx = d.x * c + d.y * s;
                               float ly = -d.x * s + d.y * c;
                               if (std::fabs(ly) < 4.6f &&
                                   std::fabs(lx) < town.radius * 0.82f)
                                   return true;
                               if (lx * lx + ly * ly < 7.5f * 7.5f)
                                   return true; // plaza
                           }
                           return false;
                       }),
        props.end());
    return int(before - props.size());
}

// ---- public: generation -------------------------------------------------------

namespace {

const char* kTownNames[] = {
    "ASHFORD", "BRAMLEY", "CINDER BAY", "DUNMORE", "ELM ROW",
    "FENWICK", "GRAVELTON", "HARBOR VIEW", "IRONHOLM", "JUNIPER",
    "KESTREL", "LARKSPUR", "MILL CREEK", "NORTHFIELD", "OAKHAVEN",
    "PINEHURST",
};

// Flat-land score for a town pad: lower is better, -1 = reject.
// Samples a disc: all dry, height spread and mean slope bounded.
float TownSiteScore(const Terrain& terrain, float cx, float cy,
                    float radius, float maxSpread, float maxSlopeDeg,
                    float minAboveWater, float& medianHeight) {
    const float water = terrain.waterLevel();
    std::vector<float> heights;
    float slopeSum = 0.0f;
    int samples = 0;
    for (int iy = -3; iy <= 3; ++iy)
        for (int ix = -3; ix <= 3; ++ix) {
            float x = cx + radius * 0.82f * float(ix) / 3.0f;
            float y = cy + radius * 0.82f * float(iy) / 3.0f;
            float dx = x - cx, dy = y - cy;
            if (dx * dx + dy * dy > radius * radius) continue;
            if (!terrain.Contains(x, y)) return -1.0f;
            float h = terrain.HeightAt(x, y);
            if (h < water + minAboveWater) return -1.0f; // dry pad
            heights.push_back(h);
            slopeSum += terrain.SlopeDegAt(x, y);
            ++samples;
        }
    if (samples < 12) return -1.0f;
    std::sort(heights.begin(), heights.end());
    medianHeight = heights[heights.size() / 2];
    // p10..p90 spread: one rock outcrop should not veto a site the
    // pad flattening will level anyway.
    float spread = heights[size_t(float(heights.size() - 1) * 0.9f)] -
                   heights[size_t(float(heights.size() - 1) * 0.1f)];
    float meanSlope = slopeSum / float(samples);
    if (spread > maxSpread || meanSlope > maxSlopeDeg) return -1.0f;
    // Prefer low, flat sites (PUBG towns sit in valleys/coasts,
    // not on peaks); plateau sites still win when the lowland is
    // a narrow steep coast ring, as on the default island.
    return spread * 2.0f + meanSlope * 0.35f +
           std::max(0.0f, medianHeight - water - 10.0f) * 0.18f;
}

Building MakeBuilding(BuildingKind kind, Rng& rng) {
    Building b;
    b.kind = kind;
    b.palette = rng.Int(5);
    switch (kind) {
        case BuildingKind::Cottage:
            b.width = rng.Range(6.8f, 8.0f);
            b.depth = rng.Range(5.8f, 6.8f);
            b.floors = 1;
            b.roof = RoofKind::Gable;
            break;
        case BuildingKind::House:
            b.width = rng.Range(8.4f, 9.8f);
            b.depth = rng.Range(6.8f, 7.8f);
            b.floors = 1;
            b.roof = RoofKind::Flat;
            break;
        case BuildingKind::TwoStorey:
            b.width = rng.Range(9.2f, 10.6f);
            b.depth = rng.Range(7.4f, 8.4f);
            b.floors = 2;
            b.roof = rng.Chance(0.55f) ? RoofKind::Flat : RoofKind::Gable;
            break;
        case BuildingKind::Warehouse:
            b.width = rng.Range(12.5f, 14.5f);
            b.depth = rng.Range(8.6f, 9.6f);
            b.floors = 1;
            b.floorHeight = 4.3f;
            b.roof = RoofKind::Gable;
            break;
    }
    return b;
}

} // namespace

BuildingSet GenerateBuildings(Terrain& terrain,
                              const BuildingParams& params) {
    BuildingSet set;
    if (!params.enabled || !terrain.valid()) return set;
    const float size = terrain.sizeMeters();
    const float half = size * 0.5f;
    int townTarget = params.townCount;
    if (townTarget < 0)
        townTarget = std::clamp(int(std::round(size / 160.0f)), 2, 8);
    townTarget = std::clamp(townTarget, 0, 16);
    if (townTarget == 0) return set;
    uint32_t seed = params.seed ? params.seed
                                : terrain.params().seed ^ 0xB011D5u;
    Rng rng(seed);
    float separation = params.minTownSeparation > 0.0f
                           ? params.minTownSeparation
                           : std::clamp(size * 0.20f, 70.0f, 210.0f);
    int maxHouses = std::clamp(params.maxHousesPerTown, 1, 14);
    if (size < 500.0f) maxHouses = std::min(maxHouses, 7);
    int minHouses = std::clamp(params.minHousesPerTown, 1, maxHouses);

    std::vector<int> nameOrder;
    for (int i = 0; i < 16; ++i) nameOrder.push_back(i);
    rng.Shuffle(nameOrder);

    for (int townIdx = 0; townIdx < townTarget; ++townIdx) {
        int houses = minHouses + rng.Int(maxHouses - minHouses + 1);
        // Row layout extent -> town radius (see layout below).
        int perRow = (houses + 1) / 2;
        // Layout extent (step 16.5, rows at +/-11, end houses on
        // big towns) -> marker/pad radius covering every house.
        float rowHalfX = float(perRow - 1) * 0.5f * 16.5f;
        float radius = std::sqrt(rowHalfX * rowHalfX + 11.0f * 11.0f) +
                       10.0f;
        if (houses >= 7) radius = std::max(radius, rowHalfX + 22.0f);
        radius = std::clamp(radius, 27.0f, size * 0.16f);

        // Find a flat site: random candidates, best score wins;
        // passes relax spread/slope/separation so a town lands
        // whenever the island has any reasonable flat land.
        Vec3 bestCenter{};
        float bestScore = 1e30f, bestPad = 0.0f;
        bool found = false;
        for (int pass = 0; pass < 4 && !found; ++pass) {
            float maxSpread = pass == 0 ? 6.5f
                              : pass == 1 ? 10.0f
                              : pass == 2 ? 15.0f
                                          : 21.0f;
            float maxSlope = pass == 0 ? 13.0f
                             : pass == 1 ? 18.0f
                             : pass == 2 ? 24.0f
                                         : 31.0f;
            float minAbove = pass == 0 ? 0.9f : pass == 1 ? 0.6f : 0.35f;
            float sep = separation * (pass == 0 ? 1.0f
                                      : pass == 1 ? 0.75f
                                      : pass == 2 ? 0.55f
                                                  : 0.42f);
            for (int attempt = 0; attempt < 900; ++attempt) {
                float x, y;
                if (attempt % 3 == 2) {
                    // Stratified: jittered grid cell, for coverage.
                    int gx = rng.Int(9), gy = rng.Int(9);
                    x = -half + size * (float(gx) + rng.Float01()) / 9.0f;
                    y = -half + size * (float(gy) + rng.Float01()) / 9.0f;
                } else {
                    float ang = rng.Range(0.0f, 2.0f * kPi);
                    float r = half * 0.78f * std::sqrt(rng.Float01());
                    x = std::cos(ang) * r;
                    y = std::sin(ang) * r;
                }
                float edge = half - radius * 0.55f;
                if (std::fabs(x) > edge || std::fabs(y) > edge) continue;
                bool tooClose = false;
                for (const Town& other : set.towns) {
                    float dx = other.center.x - x;
                    float dy = other.center.y - y;
                    if (dx * dx + dy * dy < sep * sep) tooClose = true;
                }
                if (tooClose) continue;
                float median = 0.0f;
                float score = TownSiteScore(terrain, x, y, radius,
                                            maxSpread, maxSlope, minAbove,
                                            median);
                if (score < 0.0f) continue;
                // Slight preference for spread-out towns.
                float nearest = 1e9f;
                for (const Town& other : set.towns) {
                    float dx = other.center.x - x;
                    float dy = other.center.y - y;
                    nearest = std::min(nearest, std::sqrt(dx * dx + dy * dy));
                }
                if (nearest < 1e8f)
                    score -= std::min(nearest, sep * 1.6f) * 0.01f;
                if (score < bestScore) {
                    bestScore = score;
                    bestCenter = {x, y, median};
                    bestPad = std::max(median, terrain.waterLevel() + 1.2f);
                    found = true;
                }
            }
        }
        if (!found) continue; // no flat land left; fewer towns

        Town town;
        town.name = kTownNames[nameOrder[size_t(townIdx) % 16]];
        town.radius = radius;
        town.yawDeg = rng.Range(0.0f, 360.0f);
        town.center = {bestCenter.x, bestCenter.y, bestPad};
        town.firstBuilding = int(set.buildings.size());

        // Flatten the pad before anything meshes/scatters. Wide
        // blend = a ramp up to the town, not a cliff-walled mesa.
        terrain.FlattenDisc(town.center.x, town.center.y, radius * 0.82f,
                            bestPad, std::max(16.0f, radius * 0.55f));

        // Street-row layout in town-local coords: two rows facing
        // the street, plus end houses facing the plaza on big towns.
        struct Slot { Vec2 pos; float facingYaw; bool end; };
        std::vector<Slot> slots;
        int rowCount = houses;
        bool useEnds = houses >= 7;
        if (useEnds) rowCount = houses - 2;
        int north = (rowCount + 1) / 2, south = rowCount - north;
        const float stepX = 16.5f, rowY = 11.0f;
        for (int i = 0; i < north; ++i)
            slots.push_back({{(float(i) - float(north - 1) * 0.5f) * stepX,
                              rowY},
                             0.0f, false});
        for (int i = 0; i < south; ++i)
            slots.push_back({{(float(i) - float(south - 1) * 0.5f) * stepX,
                              -rowY},
                             180.0f, false});
        if (useEnds) {
            float endX = float(std::max(north, south) - 1) * stepX * 0.5f + 12.0f;
            slots.push_back({{-endX, 0.0f}, 90.0f, true});
            slots.push_back({{endX, 0.0f}, -90.0f, true});
        }
        rng.Shuffle(slots);
        bool warehousePlaced = false;
        // Kind deck: every town gets a mix (flat-roof house with
        // roof stairs, two-storey, cottage) instead of leaving
        // variety to a per-house roll.
        std::vector<BuildingKind> kindDeck;
        const BuildingKind kPattern[] = {
            BuildingKind::House, BuildingKind::TwoStorey,
            BuildingKind::Cottage, BuildingKind::House,
            BuildingKind::TwoStorey, BuildingKind::Cottage,
            BuildingKind::TwoStorey, BuildingKind::House,
            BuildingKind::Cottage, BuildingKind::House,
            BuildingKind::TwoStorey, BuildingKind::Cottage,
            BuildingKind::House, BuildingKind::TwoStorey};
        for (int i = 0; i < houses; ++i)
            kindDeck.push_back(kPattern[i % 14]);
        rng.Shuffle(kindDeck);
        int twoStoreySeen = 0;
        std::vector<Prim> scratch; // layout frame only uses Pt()
        Frame layoutFrame(town.center, town.yawDeg, scratch);
        for (const Slot& slot : slots) {
            BuildingKind kind = kindDeck.back();
            kindDeck.pop_back();
            if (slot.end && houses >= 7 && !warehousePlaced &&
                rng.Chance(0.65f)) {
                kind = BuildingKind::Warehouse;
                warehousePlaced = true;
            }
            Building b = MakeBuilding(kind, rng);
            if (kind == BuildingKind::TwoStorey) {
                // Alternate flat (roof flight) / gable per town.
                b.roof = (twoStoreySeen++ % 2 == 0)
                             ? RoofKind::Flat
                             : RoofKind::Gable;
            }
            Vec2 jitter{rng.Range(-1.2f, 1.2f), rng.Range(-0.8f, 0.8f)};
            Vec3 local{slot.pos.x + jitter.x, slot.pos.y + jitter.y, 0.18f};
            b.center = layoutFrame.Pt(local);
            b.center.z = bestPad + 0.18f;
            b.yawDeg = town.yawDeg + slot.facingYaw + rng.Range(-2.5f, 2.5f);
            b.townIndex = int(set.towns.size());
            Layout lay = ComputeLayout(b, int(set.buildings.size()));
            b.doorPosition = b.ToWorld({lay.doorX, -b.depth * 0.5f, 0.0f});
            b.doorYawDeg = b.yawDeg - 90.0f; // local -Y in world yaw
            b.compound = params.compoundWalls &&
                         kind != BuildingKind::Warehouse &&
                         rng.Chance(0.5f);
            if (b.compound) {
                b.compoundHalfX = b.width * 0.5f +
                                  (lay.exteriorStair ? 3.4f : 2.8f);
                b.compoundHalfY = b.depth * 0.5f + 2.7f;
            }
            set.buildings.push_back(b);
        }
        town.buildingCount =
            int(set.buildings.size()) - town.firstBuilding;
        // Per-house pads at the town height: houses near the pad
        // edge (end houses, corners) still sit level with a ramp.
        for (int i = town.firstBuilding;
             i < town.firstBuilding + town.buildingCount; ++i) {
            const Building& b = set.buildings[size_t(i)];
            terrain.FlattenDisc(
                b.center.x, b.center.y,
                std::max(b.width, b.depth) * 0.72f + 3.5f, bestPad,
                8.0f);
        }
        set.towns.push_back(town);
    }

    if (set.towns.empty() &&
        !(params.townCount == 1 && params.minHousesPerTown == 3 &&
          params.maxHousesPerTown == 3)) {
        // No flat land for a full town (hostile island): retry
        // once as a single 3-house hamlet before giving up.
        BuildingParams small = params;
        small.townCount = 1;
        small.minHousesPerTown = 3;
        small.maxHousesPerTown = 3;
        return GenerateBuildings(terrain, small);
    }

    // Compound overlap post-pass: a yard that would swallow a
    // neighbour (or another yard) is dropped, house stays.
    for (size_t i = 0; i < set.buildings.size(); ++i) {
        Building& b = set.buildings[i];
        if (!b.compound) continue;
        for (size_t j = 0; j < set.buildings.size(); ++j) {
            if (i == j) continue;
            const Building& o = set.buildings[j];
            Vec3 corners[4] = {
                o.ToWorld({-o.width * 0.5f, -o.depth * 0.5f, 0}),
                o.ToWorld({o.width * 0.5f, -o.depth * 0.5f, 0}),
                o.ToWorld({o.width * 0.5f, o.depth * 0.5f, 0}),
                o.ToWorld({-o.width * 0.5f, o.depth * 0.5f, 0})};
            bool clash = false;
            for (Vec3 corner : corners)
                if (b.ContainsXZ(corner, 0.6f, true)) clash = true;
            if (o.compound && j < i &&
                b.ContainsXZ(o.center, 0.0f, true))
                clash = true;
            if (clash) {
                b.compound = false;
                break;
            }
        }
    }

    // Bounds, crates/barrels, indoor loot, markers.
    for (size_t i = 0; i < set.buildings.size(); ++i) {
        Building& b = set.buildings[i];
        Layout lay = ComputeLayout(b, int(i));
        float hx = b.compound ? b.compoundHalfX : b.width * 0.5f + 1.6f;
        float hy = b.compound ? b.compoundHalfY : b.depth * 0.5f + 1.6f;
        bool first = true;
        for (float sx : {-1.0f, 1.0f})
            for (float sy : {-1.0f, 1.0f}) {
                Vec3 p = b.ToWorld({sx * hx, sy * hy, 0});
                if (first) {
                    b.bounds.mins = b.bounds.maxs = p;
                    first = false;
                } else {
                    b.bounds.mins.x = std::min(b.bounds.mins.x, p.x);
                    b.bounds.mins.y = std::min(b.bounds.mins.y, p.y);
                    b.bounds.maxs.x = std::max(b.bounds.maxs.x, p.x);
                    b.bounds.maxs.y = std::max(b.bounds.maxs.y, p.y);
                }
            }
        b.bounds.mins.z = b.center.z - 1.8f;
        b.bounds.maxs.z = b.RoofZ() + 0.8f;

        Rng rng(HashSeed(seed, uint64_t(i + 1) * 0x1007ull));
        if (params.cratesAndBarrels) {
            // Yard cluster beside the house (clear of the door path
            // and the exterior stair on +X).
            int clusters = 1 + rng.Int(2);
            for (int cIdx = 0; cIdx < clusters; ++cIdx) {
                float sideX = (cIdx == 0 ? -1.0f : 1.0f) *
                              (b.width * 0.5f + rng.Range(1.2f, 2.0f));
                if (lay.exteriorStair && sideX > 0) sideX = -sideX;
                float ly = rng.Range(-b.depth * 0.3f, b.depth * 0.3f);
                Vec3 base = b.ToWorld({sideX, ly, -0.18f});
                int crates = 1 + rng.Int(3);
                for (int k = 0; k < crates; ++k) {
                    BuildingProp p;
                    p.kind = BuildingPropKind::Crate;
                    p.position = base + Vec3{rng.Range(-0.7f, 0.7f),
                                             rng.Range(-0.7f, 0.7f),
                                             k == 2 ? 0.9f : 0.0f};
                    p.yawDeg = b.yawDeg + rng.Range(-18.0f, 18.0f);
                    p.scale = rng.Range(0.85f, 1.1f);
                    set.props.push_back(p);
                }
                int barrels = rng.Int(3);
                for (int k = 0; k < barrels; ++k) {
                    BuildingProp p;
                    p.kind = BuildingPropKind::Barrel;
                    p.position = b.ToWorld(
                        {sideX + rng.Range(-1.1f, 1.1f),
                         ly + rng.Range(0.9f, 1.7f), -0.18f});
                    p.yawDeg = rng.Range(0.0f, 360.0f);
                    set.props.push_back(p);
                }
            }
            // Sandbag line in front of some houses (street cover).
            if (rng.Chance(0.4f)) {
                BuildingProp p;
                p.kind = BuildingPropKind::Sandbags;
                float lx = Clamp(lay.doorX + rng.Range(2.4f, 3.6f) *
                                                 (rng.Chance(0.5f) ? 1 : -1),
                                 -b.width * 0.5f, b.width * 0.5f);
                p.position = b.ToWorld({lx, -b.depth * 0.5f - 2.6f, -0.18f});
                p.yawDeg = b.yawDeg + rng.Range(-10.0f, 10.0f);
                set.props.push_back(p);
            }
            // Warehouse interior crates.
            if (b.kind == BuildingKind::Warehouse) {
                for (int k = 0; k < 5; ++k) {
                    BuildingProp p;
                    p.kind = k % 3 == 2 ? BuildingPropKind::Barrel
                                        : BuildingPropKind::Crate;
                    p.position = b.ToWorld(
                        {rng.Range(-b.width * 0.38f, b.width * 0.38f),
                         rng.Range(b.depth * 0.18f, b.depth * 0.36f),
                         0.0f});
                    p.yawDeg = b.yawDeg + rng.Range(-25.0f, 25.0f);
                    set.props.push_back(p);
                }
            }
        }

        // Indoor loot: candidate slots per floor, shuffled, with
        // upstairs/roof guaranteed when reachable.
        float hw = b.width * 0.5f, hd = b.depth * 0.5f;
        struct Slot { Vec3 local; int floor; };
        float doorSideX = Clamp(lay.doorX - 1.9f, -hw + 2.6f, hw - 2.6f);
        // Centre-room slot, offset clear of the partition wall.
        float centreX = lay.partition
                            ? Clamp(lay.partitionX +
                                        (lay.partitionX < 0 ? 1.4f : -1.4f),
                                    -hw + 1.2f, hw - 1.2f)
                            : 0.0f;
        std::vector<Slot> ground = {
            {{-hw + 1.1f, -0.2f, 0}, 0},
            {{hw - 1.1f, -0.2f, 0}, 0},
            {{-hw + 1.1f, hd - 2.3f, 0}, 0},
            {{hw - 1.1f, hd - 2.3f, 0}, 0},
            {{centreX, 0.5f, 0}, 0},
            {{doorSideX, -hd + 1.2f, 0}, 0},
        };
        std::vector<Slot> upper, roof;
        if (b.floors >= 2) {
            float fh = b.floorHeight;
            upper = {{{-hw + 1.1f, -0.2f, fh}, 1},
                     {{hw - 2.2f, -hd + 1.1f, fh}, 1},
                     {{-hw + 1.1f, hd - 2.4f, fh}, 1},
                     {{centreX, 0.0f, fh}, 1}};
        }
        if (b.roof == RoofKind::Flat) {
            float rz = b.floorHeight * float(b.floors) + 0.25f;
            roof = {{{-hw + 1.2f, -hd + 1.2f, rz}, 2},
                    {{hw - 1.2f, -hd + 1.2f, rz}, 2},
                    {{-hw + 1.2f, hd - 1.2f, rz}, 2}};
        }
        int want = std::max(1, params.lootPerBuilding) +
                   (b.kind == BuildingKind::Warehouse ? 2 : 0) +
                   (b.floors >= 2 ? 1 : 0);
        std::vector<Slot> picked;
        rng.Shuffle(ground);
        rng.Shuffle(upper);
        rng.Shuffle(roof);
        if (!ground.empty()) picked.push_back(ground.back()), ground.pop_back();
        if (!upper.empty()) picked.push_back(upper.back()), upper.pop_back();
        if (!roof.empty() && rng.Chance(0.8f))
            picked.push_back(roof.back()), roof.pop_back();
        std::vector<Slot> rest = ground;
        rest.insert(rest.end(), upper.begin(), upper.end());
        rest.insert(rest.end(), roof.begin(), roof.end());
        rng.Shuffle(rest);
        while (int(picked.size()) < want && !rest.empty()) {
            picked.push_back(rest.back());
            rest.pop_back();
        }
        b.lootCount = int(picked.size());
        for (const Slot& slot : picked) {
            BuildingLootPoint lp;
            lp.position = b.ToWorld(slot.local);
            lp.buildingIndex = int(i);
            lp.floor = slot.floor;
            set.loot.push_back(lp);
        }
    }
    // Plaza crates/barrels per town.
    if (params.cratesAndBarrels) {
        for (const Town& town : set.towns) {
            Rng rng(HashSeed(seed, uint64_t(int(town.center.x) + 8192)));
            for (int k = 0; k < 4; ++k) {
                BuildingProp p;
                p.kind = k % 2 ? BuildingPropKind::Barrel
                               : BuildingPropKind::Crate;
                float ang = rng.Range(0.0f, 2.0f * kPi);
                float r = rng.Range(4.2f, 5.6f);
                p.position = town.center +
                             Vec3{std::cos(ang) * r, std::sin(ang) * r, 0.09f};
                p.yawDeg = rng.Range(0.0f, 360.0f);
                set.props.push_back(p);
            }
        }
    }
    // Markers: towns (named, ring) then buildings (dots).
    for (size_t i = 0; i < set.towns.size(); ++i) {
        MinimapMarker m;
        m.kind = MinimapMarkerKind::Town;
        m.position = set.towns[i].center;
        m.radius = set.towns[i].radius;
        m.label = set.towns[i].name;
        m.townIndex = int(i);
        set.markers.push_back(m);
    }
    for (size_t i = 0; i < set.buildings.size(); ++i) {
        const Building& b = set.buildings[i];
        MinimapMarker m;
        m.kind = MinimapMarkerKind::Building;
        m.position = b.center;
        m.radius = std::max(b.width, b.depth) * 0.5f;
        m.townIndex = b.townIndex;
        m.buildingIndex = int(i);
        set.markers.push_back(m);
    }
    return set;
}

// ---- public: meshes + collision ------------------------------------------------

Color BuildingMaterialColor(const std::string& materialName) {
    const std::string& n = materialName;
    auto has = [&](const char* k) { return n.find(k) != std::string::npos; };
    if (has("wall0")) return {0.78f, 0.70f, 0.55f, 1}; // sand plaster
    if (has("wall1")) return {0.58f, 0.33f, 0.24f, 1}; // red brick
    if (has("wall2")) return {0.82f, 0.80f, 0.74f, 1}; // white plaster
    if (has("wall3")) return {0.66f, 0.62f, 0.50f, 1}; // grey stucco
    if (has("wall4")) return {0.62f, 0.44f, 0.30f, 1}; // brown brick
    if (has("interior")) return {0.76f, 0.72f, 0.64f, 1};
    if (has("roof0")) return {0.52f, 0.26f, 0.18f, 1}; // terracotta
    if (has("roof1")) return {0.36f, 0.42f, 0.46f, 1}; // blue-grey metal
    if (has("roof2")) return {0.42f, 0.30f, 0.24f, 1}; // brown tile
    if (has("roof_flat")) return {0.50f, 0.50f, 0.48f, 1};
    if (has("compound_brick")) return {0.55f, 0.32f, 0.24f, 1};
    if (has("compound_stone")) return {0.55f, 0.53f, 0.48f, 1};
    if (has("concrete")) return {0.58f, 0.58f, 0.56f, 1};
    if (has("floor")) return {0.52f, 0.38f, 0.24f, 1};
    if (has("stair_concrete")) return {0.54f, 0.54f, 0.52f, 1};
    if (has("stair")) return {0.48f, 0.34f, 0.20f, 1};
    if (has("crate")) return {0.55f, 0.42f, 0.26f, 1};
    if (has("barrel_rust")) return {0.48f, 0.28f, 0.16f, 1};
    if (has("barrel")) return {0.28f, 0.38f, 0.44f, 1};
    if (has("sandbag")) return {0.52f, 0.48f, 0.34f, 1};
    if (has("street")) return {0.42f, 0.36f, 0.27f, 1};
    if (has("path")) return {0.50f, 0.43f, 0.32f, 1};
    if (has("fabric")) return {0.40f, 0.44f, 0.52f, 1};
    if (has("door")) return {0.42f, 0.28f, 0.16f, 1};
    if (has("trim")) return {0.88f, 0.85f, 0.78f, 1};
    return {0.6f, 0.6f, 0.6f, 1};
}

std::vector<TerrainMesh> BuildBuildingMeshes(const BuildingSet& set) {
    std::vector<TerrainMesh> out;
    if (set.empty()) return out;
    std::map<std::string, size_t> index;
    for (const Prim& prim : BuildPrims(set)) {
        if (!prim.render || prim.tris.empty()) continue;
        auto it = index.find(prim.material);
        size_t slot;
        if (it == index.end()) {
            slot = out.size();
            index[prim.material] = slot;
            TerrainMesh mesh;
            mesh.materialName = prim.material;
            mesh.color = BuildingMaterialColor(prim.material);
            out.push_back(std::move(mesh));
        } else {
            slot = it->second;
        }
        TerrainMesh& mesh = out[slot];
        Color color = mesh.color;
        for (const Prim::Tri& tri : prim.tris) {
            Vec3 n = (tri.p[1] - tri.p[0])
                         .Cross(tri.p[2] - tri.p[0])
                         .Normalized();
            Vec3 tangent = Vec3{1, 0, 0} - n * n.x;
            tangent = tangent.Length() > 0.1f ? tangent.Normalized()
                                              : Vec3{0, 1, 0};
            uint32_t base = uint32_t(mesh.vertices.size());
            for (int i = 0; i < 3; ++i) {
                TerrainVertex v;
                v.pos[0] = tri.p[i].x;
                v.pos[1] = tri.p[i].y;
                v.pos[2] = tri.p[i].z;
                v.normal[0] = n.x; v.normal[1] = n.y; v.normal[2] = n.z;
                v.uv[0] = tri.uv[i].x; v.uv[1] = tri.uv[i].y;
                v.tangent[0] = tangent.x;
                v.tangent[1] = tangent.y;
                v.tangent[2] = tangent.z;
                v.tangent[3] = 1.0f;
                v.color[0] = color.r; v.color[1] = color.g;
                v.color[2] = color.b; v.color[3] = color.a;
                if (mesh.vertices.empty() && i == 0 && base == 0)
                    mesh.bounds.mins = mesh.bounds.maxs = tri.p[i];
                mesh.bounds.mins.x =
                    std::min(mesh.bounds.mins.x, tri.p[i].x);
                mesh.bounds.mins.y =
                    std::min(mesh.bounds.mins.y, tri.p[i].y);
                mesh.bounds.mins.z =
                    std::min(mesh.bounds.mins.z, tri.p[i].z);
                mesh.bounds.maxs.x =
                    std::max(mesh.bounds.maxs.x, tri.p[i].x);
                mesh.bounds.maxs.y =
                    std::max(mesh.bounds.maxs.y, tri.p[i].y);
                mesh.bounds.maxs.z =
                    std::max(mesh.bounds.maxs.z, tri.p[i].z);
                mesh.vertices.push_back(v);
            }
            mesh.indices.insert(mesh.indices.end(),
                                {base, base + 1, base + 2});
        }
    }
    return out;
}

int AddBuildingCollision(physics::World& world, BuildingSet& set) {
    int added = 0;
    if (set.empty()) {
        set.collisionBrushes = 0;
        return 0;
    }
    for (const Prim& prim : BuildPrims(set)) {
        if (!prim.collide || prim.planes.empty()) continue;
        physics::Brush brush;
        brush.planes = prim.planes;
        brush.bounds = {prim.bounds.mins, prim.bounds.maxs};
        brush.layer = physics::Layer::World;
        brush.entity = 0;
        world.AddBrush(std::move(brush));
        ++added;
    }
    set.collisionBrushes = added;
    return added;
}

} // namespace ne::game
