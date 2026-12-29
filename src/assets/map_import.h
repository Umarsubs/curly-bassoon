// map_import.h - Radiant .map import (CoD4 mod-tools format).
//
// A .map is text: entities { "key" "value" ... primitives }, where a
// primitive is a brush (convex solid, one plane per side, defined by
// 3 points + material + texture axes) or a patchDef2 (bezier terrain).
// We parse it into three engine-ready outputs:
//   1. entities      - key/values (classname, origin, spawns, lights)
//   2. collision     - ne::physics::Brush half-space solids
//   3. render meshes - triangulated faces grouped by material
// No BSP compile step: brushes render directly (our maps are lobby /
// training scale first; a cooker can merge/occlude later).
//
// Units: Radiant/CoD units are ~inches. ImportOptions::unitsToMeters
// converts to engine meters (physics/player are metric). Z-up kept.
#pragma once

#include <core/math.h>
#include <physics/physics.h>
#include <platform/filesystem.h>

#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace ne::assets {

// --- parsed source -----------------------------------------------------------
struct MapBrushSide {
    ne::Vec3 p[3];                 // plane-defining points (source units)
    std::string material;      // e.g. "caulk", "brick/wall01"
    float shift[2] = {0, 0};   // texture shift (texels)
    float rotate = 0;          // texture rotation (degrees)
    float scale[2] = {1, 1};   // texture scale
    uint32_t contents = 0;     // CONTENTS_* flags from the side line
    uint32_t surfaceFlags = 0;
    int32_t value = 0;
};

struct MapBrush {
    std::vector<MapBrushSide> sides;
};

struct MapPatch {
    std::string material;
    int width = 0, height = 0;             // control-point grid
    int subdivX = 0, subdivY = 0;          // 0 = auto (Radiant default)
    struct Ctrl { ne::Vec3 pos; ne::Vec2 uv; };
    std::vector<Ctrl> ctrl;                // row-major, width*height
};

struct MapEntity {
    std::map<std::string, std::string> keys;   // classname, origin, ...
    std::vector<MapBrush> brushes;
    std::vector<MapPatch> patches;
    std::string Classname() const {
        auto it = keys.find("classname");
        return it == keys.end() ? std::string() : it->second;
    }
    bool GetVec3(const char* key, ne::Vec3& out) const; // "x y z" values
    bool GetFloat(const char* key, float& out) const;
};

struct MapSource {
    std::string name;
    std::vector<MapEntity> entities;   // entities[0] is worldspawn
};

// --- cooked output -----------------------------------------------------------
struct MapVertex {
    ne::Vec3 pos, normal;
    ne::Vec2 uv;
    ne::Vec3 tangent;
};

struct MapSurface {
    std::string materialName;
    uint32_t firstVertex = 0, vertexCount = 0;
    uint32_t firstIndex = 0, indexCount = 0;
    Bounds bounds;
};

struct MapData {
    std::string name;
    std::vector<MapEntity> entities;          // gameplay keys, converted
    std::vector<physics::Brush> collision;    // world + brush entities
    std::vector<MapVertex> vertices;
    std::vector<uint32_t> indices;
    std::vector<MapSurface> surfaces;         // grouped by material
    Bounds bounds;
    // Spawn/light helpers resolved from entities at cook time.
    struct Spawn { ne::Vec3 origin; float yaw = 0; std::string classname; };
    std::vector<Spawn> spawns;
    struct Light { ne::Vec3 origin; Color color; float radius = 0; };
    std::vector<Light> lights;
};

struct MapImportOptions {
    float unitsToMeters = 0.0254f;  // CoD unit ~= inch; 1.0 = keep raw
    bool buildCollision = true;
    bool buildRenderMesh = true;
    // Materials that never render (still collide unless also in
    // noCollideMaterials): caulk, clip, hint, skip, trigger, origin...
    std::vector<std::string> noRenderMaterials = {
        "caulk", "clip", "clipweap", "hint", "hintskip", "skip",
        "trigger", "origin", "nodraw", "portal", "areaportal"};
    std::vector<std::string> noCollideMaterials = {
        "hint", "hintskip", "skip", "portal", "areaportal", "nodraw"};
    int patchTessellation = 8;      // segments per patch cell span
};

// Parse .map text. Returns nullptr + error on malformed input; never
// throws on untrusted map files. Warnings (degenerate sides, unknown
// primitives) are collected, not fatal.
std::shared_ptr<MapSource> ParseMapText(const std::string& name,
                                        const std::string& text,
                                        std::string& error,
                                        std::vector<std::string>* warnings = nullptr);

// Cook parsed source into collision + render geometry.
// Brush face polygon = plane clipped by every other side's half-space,
// fan-triangulated; UVs from Radiant texture axes (dominant-axis
// projection, shift/rotate/scale applied). Patches tessellated as
// quadratic bezier grids.
std::shared_ptr<MapData> CookMap(const MapSource& source,
                                 const MapImportOptions& options,
                                 std::string& error);

// One-call import from the virtual filesystem (mods override base).
std::shared_ptr<MapData> ImportMap(const std::string& name,
                                   const platform::FileData& file,
                                   const MapImportOptions& options,
                                   std::string& error);

// Material name -> physics surface type (impact sounds, penetration).
physics::Surface SurfaceForMaterial(const std::string& materialName);

namespace detail {

// Plane from 3 Radiant points. Winding is clockwise seen from outside
// in CoD .map files, so the outward normal is (p2-p0) x (p1-p0).
// Returns false for degenerate (collinear) points.
inline bool PlaneFromPoints(const ne::Vec3 p[3], ne::Vec3& normal, float& dist) {
    ne::Vec3 n = (p[2] - p[0]).Cross(p[1] - p[0]);
    float len = n.Length();
    if (len < 1e-6f) return false;
    normal = n / len;
    dist = normal.Dot(p[0]);
    return true;
}

// Sutherland-Hodgman clip of a convex polygon against Dot(n,p) <= d.
inline std::vector<ne::Vec3> ClipPolygon(const std::vector<ne::Vec3>& poly,
                                     ne::Vec3 n, float d) {
    std::vector<ne::Vec3> out;
    if (poly.empty()) return out;
    for (size_t i = 0; i < poly.size(); ++i) {
        ne::Vec3 a = poly[i], b = poly[(i + 1) % poly.size()];
        float da = d - n.Dot(a), db = d - n.Dot(b);
        if (da >= 0) out.push_back(a);
        if ((da >= 0) != (db >= 0)) {
            float t = da / (da - db);
            out.push_back(a + (b - a) * t);
        }
    }
    return out;
}

// Large quad on a plane, used as the starting face polygon.
inline std::vector<ne::Vec3> PlaneQuad(ne::Vec3 n, float d, float extent = 65536.0f) {
    ne::Vec3 up = std::fabs(n.z) < 0.9f ? ne::Vec3{0, 0, 1} : ne::Vec3{1, 0, 0};
    ne::Vec3 u = up.Cross(n).Normalized();
    ne::Vec3 v = n.Cross(u);
    ne::Vec3 c = n * d;
    return {c - u * extent - v * extent, c + u * extent - v * extent,
            c + u * extent + v * extent, c - u * extent + v * extent};
}

} // namespace detail
} // namespace ne::assets
