// roads.cpp - see roads.h.
#include "roads.h"

#include "buildings.h" // Town / BuildingSet
#include "terrain.h"   // Terrain, TerrainMesh, PropInstance

#include <algorithm>
#include <cmath>
#include <limits>
#include <map>
#include <queue>
#include <string>
#include <utility>

namespace ne::game {
namespace {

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
};

float Dist2D(Vec3 a, Vec3 b) {
    float dx = a.x - b.x, dy = a.y - b.y;
    return std::sqrt(dx * dx + dy * dy);
}
float SegDist2D(float x, float y, Vec3 a, Vec3 b, float* tOut = nullptr) {
    float abx = b.x - a.x, aby = b.y - a.y;
    float len2 = abx * abx + aby * aby;
    float t = len2 > 1e-6f
                  ? Clamp(((x - a.x) * abx + (y - a.y) * aby) / len2,
                          0.0f, 1.0f)
                  : 0.0f;
    if (tOut) *tOut = t;
    float dx = x - (a.x + abx * t), dy = y - (a.y + aby * t);
    return std::sqrt(dx * dx + dy * dy);
}

// ---- A* routing grid ---------------------------------------------------------

struct RouteGrid {
    int n = 0;          // cells per side
    float size = 0.0f;  // world metres, square centred on origin
    float cell = 0.0f;
    std::vector<float> cost; // per-cell traversal multiplier
    Vec3 CellPos(int ix, int iy) const {
        return {-size * 0.5f + (float(ix) + 0.5f) * cell,
                -size * 0.5f + (float(iy) + 0.5f) * cell, 0.0f};
    }
    void CellOf(Vec3 p, int& ix, int& iy) const {
        ix = std::clamp(int((p.x + size * 0.5f) / cell), 0, n - 1);
        iy = std::clamp(int((p.y + size * 0.5f) / cell), 0, n - 1);
    }
};

RouteGrid BuildRouteGrid(const Terrain& terrain,
                         const BuildingSet& buildings) {
    RouteGrid g;
    g.size = terrain.sizeMeters();
    g.n = std::clamp(int(g.size / 6.0f), 48, 160);
    g.cell = g.size / float(g.n);
    g.cost.assign(size_t(g.n) * g.n, 1.0f);
    const float water = terrain.waterLevel();
    for (int iy = 0; iy < g.n; ++iy)
        for (int ix = 0; ix < g.n; ++ix) {
            Vec3 p = g.CellPos(ix, iy);
            float h = terrain.HeightAt(p.x, p.y);
            float c = 1.0f;
            if (h < water + 0.15f) {
                // Water: bridgeable, but priced by depth so only
                // genuine inlets get crossed, never open sea.
                float depth = water - h;
                c += 2.2f + depth * 0.8f;
            } else {
                float slope = terrain.SlopeAt(p.x, p.y); // rise/run
                c += slope * slope * 14.0f;              // avoid cliffs
                c += std::max(0.0f, h - water - 22.0f) * 0.06f;
                if (h < water + 0.8f) c += 1.2f; // soggy shoreline
            }
            // Keep the ribbon out of houses / compound yards.
            for (const Building& b : buildings.buildings) {
                Vec3 d = p - b.center;
                float rr = std::max(b.width, b.depth) * 0.5f + 7.0f;
                if (d.x * d.x + d.y * d.y > rr * rr) continue;
                if (b.ContainsXZ(p, 2.5f, true)) { c += 60.0f; break; }
                if (b.ContainsXZ(p, 7.0f, true)) c += 4.0f;
            }
            g.cost[size_t(iy) * g.n + ix] = c;
        }
    return g;
}

// A* between two world points; returns world-space polyline
// (endpoints exact). Empty on failure (should not happen: water
// is costly, never blocked).
std::vector<Vec3> Route(const RouteGrid& g, Vec3 from, Vec3 to) {
    int sx, sy, tx, ty;
    g.CellOf(from, sx, sy);
    g.CellOf(to, tx, ty);
    const int n = g.n;
    const float inf = std::numeric_limits<float>::infinity();
    std::vector<float> dist(size_t(n) * n, inf);
    std::vector<int> came(size_t(n) * n, -1);
    auto idx = [&](int x, int y) { return y * n + x; };
    using Node = std::pair<float, int>; // (f, cell)
    std::priority_queue<Node, std::vector<Node>, std::greater<Node>> open;
    dist[size_t(idx(sx, sy))] = 0.0f;
    open.push({0.0f, idx(sx, sy)});
    const int dirs[8][2] = {{1, 0}, {-1, 0}, {0, 1}, {0, -1},
                            {1, 1}, {1, -1}, {-1, 1}, {-1, -1}};
    while (!open.empty()) {
        auto [f, cur] = open.top();
        open.pop();
        int cx = cur % n, cy = cur / n;
        if (cx == tx && cy == ty) break;
        if (f > dist[size_t(cur)] + 1e6f) continue;
        for (auto& d : dirs) {
            int nx = cx + d[0], ny = cy + d[1];
            if (nx < 0 || ny < 0 || nx >= n || ny >= n) continue;
            float step = g.cell *
                         ((d[0] && d[1]) ? 1.41421f : 1.0f) *
                         0.5f * (g.cost[size_t(cur)] +
                                 g.cost[size_t(idx(nx, ny))]);
            float nd = dist[size_t(cur)] + step;
            if (nd < dist[size_t(idx(nx, ny))]) {
                dist[size_t(idx(nx, ny))] = nd;
                came[size_t(idx(nx, ny))] = cur;
                float hx = float(nx - tx) * g.cell;
                float hy = float(ny - ty) * g.cell;
                open.push({nd + std::sqrt(hx * hx + hy * hy),
                           idx(nx, ny)});
            }
        }
    }
    if (came[size_t(idx(tx, ty))] < 0 && !(sx == tx && sy == ty))
        return {};
    std::vector<Vec3> path;
    for (int cur = idx(tx, ty); cur >= 0; cur = came[size_t(cur)]) {
        path.push_back(g.CellPos(cur % n, cur / n));
        if (cur == idx(sx, sy)) break;
    }
    std::reverse(path.begin(), path.end());
    if (!path.empty()) {
        path.front() = {from.x, from.y, 0.0f};
        path.back() = {to.x, to.y, 0.0f};
    }
    return path;
}

// Chaikin corner-cutting (endpoints kept), then resample at a
// fixed spacing so profile/mesh/collision segments are uniform.
std::vector<Vec3> SmoothResample(std::vector<Vec3> pts, float spacing) {
    for (int iter = 0; iter < 2 && pts.size() > 2; ++iter) {
        std::vector<Vec3> out;
        out.push_back(pts.front());
        for (size_t i = 0; i + 1 < pts.size(); ++i) {
            Vec3 a = pts[i], b = pts[i + 1];
            out.push_back(a * 0.75f + b * 0.25f);
            out.push_back(a * 0.25f + b * 0.75f);
        }
        out.push_back(pts.back());
        pts = std::move(out);
    }
    std::vector<Vec3> out;
    if (pts.empty()) return out;
    out.push_back(pts[0]);
    float carry = 0.0f;
    for (size_t i = 0; i + 1 < pts.size(); ++i) {
        Vec3 a = pts[i], b = pts[i + 1];
        float len = Dist2D(a, b);
        float d = spacing - carry;
        while (d < len) {
            float t = d / len;
            out.push_back({Lerp(a.x, b.x, t), Lerp(a.y, b.y, t), 0.0f});
            d += spacing;
        }
        carry = len - (d - spacing);
    }
    if (Dist2D(out.back(), pts.back()) > 1.0f) out.push_back(pts.back());
    else out.back() = pts.back();
    return out;
}

// Height profile: land follows terrain, bridge points sit at
// deck clearance, grade clamped, approaches ramp (causeway).
void BuildProfile(RoadEdge& edge, const Terrain& terrain,
                  const RoadParams& params, float startZ, float endZ) {
    const float water = terrain.waterLevel();
    const size_t m = edge.points.size();
    edge.bridge.assign(m, 0);
    std::vector<float> z(m, water);
    for (size_t i = 0; i < m; ++i) {
        Vec3& p = edge.points[i];
        float h = terrain.HeightAt(p.x, p.y);
        if (h < water + 0.15f) {
            edge.bridge[i] = 1;
            z[i] = water + params.bridgeClearance;
        } else {
            z[i] = std::max(h, water + 0.30f);
        }
    }
    // Abutments: one land point each side of a span joins the deck.
    for (size_t i = 0; i < m; ++i)
        if (edge.bridge[i]) {
            if (i > 0) edge.bridge[i - 1] = 1;
            if (i + 1 < m) edge.bridge[i + 1] = 1;
        }
    if (m > 0) { z.front() = startZ; z.back() = endZ; }
    // Smooth + grade clamp, re-enforcing bridge clearance and the
    // town-pad endpoint heights each pass.
    const float maxGrade = 0.16f; // ~9 degrees, buggy-friendly
    for (int pass = 0; pass < 24; ++pass) {
        std::vector<float> s = z;
        for (size_t i = 1; i + 1 < m; ++i)
            s[i] = z[i] * 0.5f + (z[i - 1] + z[i + 1]) * 0.25f;
        z = std::move(s);
        for (size_t i = 1; i < m; ++i) {
            float run = std::max(1.0f, Dist2D(edge.points[i - 1],
                                              edge.points[i]));
            float dz = Clamp(z[i] - z[i - 1], -maxGrade * run,
                             maxGrade * run);
            z[i] = z[i - 1] + dz;
        }
        for (size_t i = m - 1; i-- > 0;) {
            float run = std::max(1.0f, Dist2D(edge.points[i],
                                              edge.points[i + 1]));
            float dz = Clamp(z[i] - z[i + 1], -maxGrade * run,
                             maxGrade * run);
            z[i] = z[i + 1] + dz;
        }
        for (size_t i = 0; i < m; ++i)
            if (edge.bridge[i])
                z[i] = std::max(z[i], water + params.bridgeClearance);
        if (m > 0) { z.front() = startZ; z.back() = endZ; }
    }
    edge.length = 0.0f;
    edge.hasBridge = false;
    for (size_t i = 0; i < m; ++i) {
        edge.points[i].z = z[i];
        if (edge.bridge[i]) edge.hasBridge = true;
        if (i > 0) edge.length += Dist2D(edge.points[i - 1],
                                         edge.points[i]);
    }
}

// ---- mesh soup ---------------------------------------------------------------

struct Soup {
    std::map<std::string, TerrainMesh> meshes;
    TerrainMesh& Mesh(const char* material, Color color) {
        auto it = meshes.find(material);
        if (it == meshes.end()) {
            TerrainMesh m;
            m.materialName = material;
            m.color = color;
            m.bounds.mins = {1e30f, 1e30f, 1e30f};
            m.bounds.maxs = {-1e30f, -1e30f, -1e30f};
            it = meshes.emplace(material, std::move(m)).first;
        }
        return it->second;
    }
    void Tri(const char* material, Color color, Vec3 a, Vec3 b, Vec3 c,
             Color tint) {
        TerrainMesh& m = Mesh(material, color);
        Vec3 n = (b - a).Cross(c - a);
        if (n.Length() < 1e-9f) return;
        n = n.Normalized();
        uint32_t base = uint32_t(m.vertices.size());
        for (Vec3 p : {a, b, c}) {
            TerrainVertex v;
            v.pos[0] = p.x; v.pos[1] = p.y; v.pos[2] = p.z;
            v.normal[0] = n.x; v.normal[1] = n.y; v.normal[2] = n.z;
            v.uv[0] = p.x * 0.125f; v.uv[1] = p.y * 0.125f;
            v.color[0] = tint.r; v.color[1] = tint.g;
            v.color[2] = tint.b; v.color[3] = tint.a;
            m.vertices.push_back(v);
            m.bounds.mins.x = std::min(m.bounds.mins.x, p.x);
            m.bounds.mins.y = std::min(m.bounds.mins.y, p.y);
            m.bounds.mins.z = std::min(m.bounds.mins.z, p.z);
            m.bounds.maxs.x = std::max(m.bounds.maxs.x, p.x);
            m.bounds.maxs.y = std::max(m.bounds.maxs.y, p.y);
            m.bounds.maxs.z = std::max(m.bounds.maxs.z, p.z);
        }
        m.indices.push_back(base);
        m.indices.push_back(base + 1);
        m.indices.push_back(base + 2);
    }
    void Quad(const char* material, Color color, Vec3 a, Vec3 b, Vec3 c,
              Vec3 d, Color tint) {
        Tri(material, color, a, b, c, tint);
        Tri(material, color, a, c, d, tint);
    }
    // Yaw box (posts / piers).
    void Box(const char* material, Color color, Vec3 center, Vec3 half,
             float yawDeg, Color tint) {
        float c = std::cos(DegToRad(yawDeg));
        float s = std::sin(DegToRad(yawDeg));
        Vec3 axes[3] = {{c, s, 0}, {-s, c, 0}, {0, 0, 1}};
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
        Quad(material, color, corner[1][0][0], corner[1][1][0],
             corner[1][1][1], corner[1][0][1], tint);
        Quad(material, color, corner[0][1][0], corner[0][0][0],
             corner[0][0][1], corner[0][1][1], tint);
        Quad(material, color, corner[1][1][0], corner[0][1][0],
             corner[0][1][1], corner[1][1][1], tint);
        Quad(material, color, corner[0][0][0], corner[1][0][0],
             corner[1][0][1], corner[0][0][1], tint);
        Quad(material, color, corner[0][0][1], corner[1][0][1],
             corner[1][1][1], corner[0][1][1], tint);
        Quad(material, color, corner[0][1][0], corner[1][1][0],
             corner[1][0][0], corner[0][0][0], tint);
    }
    std::vector<TerrainMesh> Finish() {
        std::vector<TerrainMesh> out;
        for (auto& kv : meshes)
            if (!kv.second.indices.empty())
                out.push_back(std::move(kv.second));
        return out;
    }
};

} // namespace

float RoadNetwork::DistanceToRoad(float x, float y) const {
    float best = 1e9f;
    for (const RoadEdge& e : edges)
        for (size_t i = 0; i + 1 < e.points.size(); ++i)
            best = std::min(best, SegDist2D(x, y, e.points[i],
                                            e.points[i + 1]));
    return best;
}

float RoadNetwork::BridgeDeckAt(float x, float y) const {
    float best = -1e6f;
    float bestDist = width * 0.5f + 0.5f;
    for (const RoadEdge& e : edges)
        for (size_t i = 0; i + 1 < e.points.size(); ++i) {
            if (!e.bridge[i] && !e.bridge[i + 1]) continue;
            float t = 0.0f;
            float d = SegDist2D(x, y, e.points[i], e.points[i + 1], &t);
            if (d < bestDist) {
                bestDist = d;
                best = Lerp(e.points[i].z, e.points[i + 1].z, t);
            }
        }
    return best;
}

RoadNetwork GenerateRoads(Terrain& terrain,
                          const BuildingSet& buildings,
                          const RoadParams& params) {
    RoadNetwork net;
    net.width = params.width;
    const auto& towns = buildings.towns;
    if (!params.enabled || towns.size() < 2 || !terrain.valid())
        return net;

    // Town graph: MST (Prim, straight-line weights) + shortest
    // remaining pairs as loop closures.
    const int nt = int(towns.size());
    std::vector<std::pair<int, int>> pairs;
    std::vector<bool> inTree(size_t(nt), false);
    inTree[0] = true;
    for (int added = 1; added < nt; ++added) {
        float bestD = 1e18f;
        int bestA = -1, bestB = -1;
        for (int a = 0; a < nt; ++a) if (inTree[size_t(a)])
            for (int b = 0; b < nt; ++b) if (!inTree[size_t(b)]) {
                float d = Dist2D(towns[size_t(a)].center,
                                 towns[size_t(b)].center);
                if (d < bestD) { bestD = d; bestA = a; bestB = b; }
            }
        if (bestB < 0) break;
        pairs.push_back({bestA, bestB});
        inTree[size_t(bestB)] = true;
    }
    std::vector<std::pair<float, std::pair<int, int>>> rest;
    for (int a = 0; a < nt; ++a)
        for (int b = a + 1; b < nt; ++b) {
            bool have = false;
            for (auto& p : pairs)
                if ((p.first == a && p.second == b) ||
                    (p.first == b && p.second == a)) have = true;
            if (!have)
                rest.push_back({Dist2D(towns[size_t(a)].center,
                                       towns[size_t(b)].center),
                                {a, b}});
        }
    std::sort(rest.begin(), rest.end());
    for (int i = 0; i < params.extraEdges && i < int(rest.size()); ++i)
        pairs.push_back(rest[size_t(i)].second);

    RouteGrid grid = BuildRouteGrid(terrain, buildings);
    const float spacing = std::clamp(terrain.sizeMeters() / 160.0f,
                                     4.0f, 7.0f);
    for (auto& pr : pairs) {
        const Town& ta = towns[size_t(pr.first)];
        const Town& tb = towns[size_t(pr.second)];
        std::vector<Vec3> raw = Route(grid, ta.center, tb.center);
        if (raw.size() < 2) continue;
        RoadEdge edge;
        edge.townA = pr.first;
        edge.townB = pr.second;
        edge.points = SmoothResample(std::move(raw), spacing);
        if (edge.points.size() < 2) continue;
        BuildProfile(edge, terrain, params, ta.center.z, tb.center.z);
        // Flatten land segments into the heightfield (bridge
        // spans keep the seabed; approaches ramp as causeway).
        for (size_t i = 0; i + 1 < edge.points.size(); ++i) {
            Vec3 a = edge.points[i], b = edge.points[i + 1];
            bool spanBridge = edge.bridge[i] && edge.bridge[i + 1] &&
                              terrain.HeightAt(a.x, a.y) <
                                  terrain.waterLevel() + 0.15f &&
                              terrain.HeightAt(b.x, b.y) <
                                  terrain.waterLevel() + 0.15f;
            if (spanBridge) continue;
            Vec3 mid = (a + b) * 0.5f;
            if (PointInBuilding(buildings, mid, 1.0f, false))
                continue; // never carve through a house
            terrain.FlattenSegment(a, b, params.width * 0.5f + 0.7f,
                                   5.0f);
        }
        net.totalLength += edge.length;
        net.edges.push_back(std::move(edge));
    }

    // Bridge spans (contiguous runs) + minimap lines.
    for (size_t ei = 0; ei < net.edges.size(); ++ei) {
        const RoadEdge& e = net.edges[ei];
        for (size_t i = 0; i < e.points.size();) {
            if (!e.bridge[i]) { ++i; continue; }
            size_t j = i;
            while (j + 1 < e.points.size() && e.bridge[j + 1]) ++j;
            if (j > i) {
                BridgeSpan span;
                span.a = e.points[i];
                span.b = e.points[j];
                span.width = params.width;
                span.edgeIndex = int(ei);
                net.bridges.push_back(span);
            }
            i = j + 1;
        }
        for (size_t i = 0; i + 1 < e.points.size(); i += 2) {
            size_t j = std::min(i + 2, e.points.size() - 1);
            MinimapLine line;
            line.a = e.points[i];
            line.b = e.points[j];
            line.bridge = e.bridge[i] || e.bridge[j];
            net.minimapLines.push_back(line);
        }
    }
    return net;
}

Color RoadMaterialColor(const std::string& materialName) {
    if (materialName == "roads/dirt") return {0.45f, 0.36f, 0.24f, 1};
    if (materialName == "roads/bridge_deck")
        return {0.42f, 0.34f, 0.24f, 1};
    if (materialName == "roads/bridge_rail")
        return {0.30f, 0.24f, 0.18f, 1};
    if (materialName == "roads/bridge_pier")
        return {0.38f, 0.38f, 0.40f, 1};
    return {0.5f, 0.5f, 0.5f, 1};
}

std::vector<TerrainMesh> BuildRoadMeshes(const RoadNetwork& roads,
                                         const Terrain& terrain) {
    Soup soup;
    const Color dirt = RoadMaterialColor("roads/dirt");
    const Color deck = RoadMaterialColor("roads/bridge_deck");
    const Color rail = RoadMaterialColor("roads/bridge_rail");
    const Color pier = RoadMaterialColor("roads/bridge_pier");
    const float hw = roads.width * 0.5f;
    // Ribbon cross-section: edge / wheel rut / centre / rut / edge.
    const float offs[5] = {-hw, -hw * 0.45f, 0.0f, hw * 0.45f, hw};
    const Color tints[5] = {{1.08f, 1.05f, 1.0f, 1},
                            {0.72f, 0.68f, 0.64f, 1},
                            {0.95f, 0.92f, 0.88f, 1},
                            {0.72f, 0.68f, 0.64f, 1},
                            {1.08f, 1.05f, 1.0f, 1}};
    for (const RoadEdge& e : roads.edges) {
        float pierCarry = 0.0f;
        for (size_t i = 0; i + 1 < e.points.size(); ++i) {
            Vec3 a = e.points[i], b = e.points[i + 1];
            Vec3 dir = b - a;
            dir.z = 0.0f;
            float len = dir.Length();
            if (len < 0.01f) continue;
            dir = dir / len;
            Vec3 side{-dir.y, dir.x, 0.0f};
            float yaw = RadToDeg(std::atan2(dir.y, dir.x));
            bool bridgeSeg = e.bridge[i] || e.bridge[i + 1];
            if (!bridgeSeg) {
                // Dirt ribbon hugging the flattened path.
                Vec3 va[5], vb[5];
                for (int k = 0; k < 5; ++k) {
                    Vec3 pa = a + side * offs[k];
                    Vec3 pb = b + side * offs[k];
                    pa.z = std::max(terrain.HeightAt(pa.x, pa.y),
                                    a.z - 0.28f) + 0.07f;
                    pb.z = std::max(terrain.HeightAt(pb.x, pb.y),
                                    b.z - 0.28f) + 0.07f;
                    va[k] = pa;
                    vb[k] = pb;
                }
                for (int k = 0; k < 4; ++k)
                    soup.Quad("roads/dirt", dirt, va[k], vb[k],
                              vb[k + 1], va[k + 1], tints[k]);
            } else {
                // Bridge: deck top + fascia sides, rails, piers.
                Vec3 aL = a + side * hw, aR = a - side * hw;
                Vec3 bL = b + side * hw, bR = b - side * hw;
                soup.Quad("roads/bridge_deck", deck, aR, bR, bL, aL,
                          {1, 1, 1, 1});
                const float fascia = 0.38f;
                soup.Quad("roads/bridge_deck", deck,
                          aL - Vec3{0, 0, fascia}, bL - Vec3{0, 0, fascia},
                          bL, aL, {0.8f, 0.8f, 0.8f, 1});
                soup.Quad("roads/bridge_deck", deck, aR, bR,
                          bR - Vec3{0, 0, fascia}, aR - Vec3{0, 0, fascia},
                          {0.8f, 0.8f, 0.8f, 1});
                // Plank seams across the deck.
                for (float s = 1.2f; s < len; s += 1.2f) {
                    Vec3 c = a + (b - a) * (s / len) + Vec3{0, 0, 0.012f};
                    soup.Quad("roads/bridge_rail", rail,
                              c - side * hw - dir * 0.05f,
                              c - side * hw + dir * 0.05f,
                              c + side * hw + dir * 0.05f,
                              c + side * hw - dir * 0.05f,
                              {0.7f, 0.7f, 0.7f, 1});
                }
                for (float sgn : {1.0f, -1.0f}) {
                    Vec3 off = side * (sgn * (hw - 0.14f));
                    // Top rail (two heights) as thin quads.
                    for (float hgt : {0.92f, 0.52f}) {
                        Vec3 ra = a + off + Vec3{0, 0, hgt};
                        Vec3 rb = b + off + Vec3{0, 0, hgt};
                        soup.Quad("roads/bridge_rail", rail,
                                  ra - Vec3{0, 0, 0.07f},
                                  rb - Vec3{0, 0, 0.07f}, rb, ra,
                                  {1, 1, 1, 1});
                        soup.Quad("roads/bridge_rail", rail,
                                  ra + side * (sgn * 0.09f),
                                  rb + side * (sgn * 0.09f),
                                  rb + side * (sgn * 0.09f) -
                                      Vec3{0, 0, 0.07f},
                                  ra + side * (sgn * 0.09f) -
                                      Vec3{0, 0, 0.07f},
                                  {0.85f, 0.85f, 0.85f, 1});
                    }
                    // Posts at segment ends.
                    for (Vec3 end : {a, b}) {
                        Vec3 c = end + off + Vec3{0, 0, 0.46f};
                        soup.Box("roads/bridge_rail", rail, c,
                                 {0.07f, 0.07f, 0.46f}, yaw, {1, 1, 1, 1});
                    }
                }
                // Piers down to the seabed every ~15 m.
                pierCarry += len;
                if (pierCarry > 15.0f) {
                    pierCarry = 0.0f;
                    Vec3 mid = (a + b) * 0.5f;
                    float bed = terrain.HeightAt(mid.x, mid.y);
                    float top = mid.z - fascia;
                    if (top - bed > 0.8f) {
                        Vec3 c{mid.x, mid.y, (top + bed) * 0.5f};
                        soup.Box("roads/bridge_pier", pier, c,
                                 {0.55f, hw * 0.72f, (top - bed) * 0.5f},
                                 yaw, {1, 1, 1, 1});
                    }
                }
            }
        }
    }
    return soup.Finish();
}

int AddRoadCollision(physics::World& world, RoadNetwork& roads) {
    int added = 0;
    const float hw = roads.width * 0.5f;
    for (const RoadEdge& e : roads.edges)
        for (size_t i = 0; i + 1 < e.points.size(); ++i) {
            if (!e.bridge[i] && !e.bridge[i + 1]) continue;
            Vec3 a = e.points[i], b = e.points[i + 1];
            Vec3 mid = (a + b) * 0.5f;
            float len = Dist2D(a, b);
            if (len < 0.01f) continue;
            float yaw = RadToDeg(std::atan2(b.y - a.y, b.x - a.x));
            Vec3 dir{std::cos(DegToRad(yaw)), std::sin(DegToRad(yaw)), 0};
            Vec3 side{-dir.y, dir.x, 0};
            // Deck slab, top flush with the road surface.
            world.AddBrush(MakeBoxBrush(
                {mid.x, mid.y, mid.z - 0.20f},
                {len * 0.5f + 0.15f, hw, 0.20f}, yaw,
                physics::Surface::Wood));
            ++added;
            // Rails: block the drop for walkers and buggies.
            for (float sgn : {1.0f, -1.0f}) {
                Vec3 c = mid + side * (sgn * (hw - 0.14f));
                world.AddBrush(MakeBoxBrush(
                    {c.x, c.y, mid.z + 0.46f},
                    {len * 0.5f + 0.1f, 0.13f, 0.46f}, yaw,
                    physics::Surface::Wood));
                ++added;
            }
        }
    roads.collisionBrushes = added;
    return added;
}

int ClearPropsNearRoads(std::vector<PropInstance>& props,
                        const RoadNetwork& roads, float margin) {
    if (roads.empty()) return 0;
    const float clear = roads.width * 0.5f + margin;
    size_t before = props.size();
    props.erase(std::remove_if(props.begin(), props.end(),
                               [&](const PropInstance& p) {
                                   return roads.NearRoad(p.position,
                                                         clear);
                               }),
                props.end());
    return int(before - props.size());
}

std::vector<BoatSpawn> FindShoreBoatSpawns(
    const Terrain& terrain, const BuildingSet& buildings, int count,
    uint32_t seed) {
    std::vector<BoatSpawn> out;
    if (count <= 0 || !terrain.valid()) return out;
    const float water = terrain.waterLevel();
    Rng rng(seed ? seed : terrain.params().seed ^ 0xB0A75u);
    auto tryAdd = [&](Vec3 p, float minSep) {
        float depth = water - terrain.HeightAt(p.x, p.y);
        if (depth < 0.9f || depth > 4.0f) return false;
        // Dry land within a short wade (some direction, 14 m).
        bool shoreNear = false;
        for (int k = 0; k < 12 && !shoreNear; ++k) {
            float a = float(k) / 12.0f * 2.0f * kPi;
            Vec3 q = p + Vec3{std::cos(a) * 13.0f,
                              std::sin(a) * 13.0f, 0.0f};
            if (terrain.HeightAt(q.x, q.y) > water + 0.4f)
                shoreNear = true;
        }
        if (!shoreNear) return false;
        for (const BoatSpawn& s : out)
            if (Dist2D(s.position, p) < minSep) return false;
        // Face open water: downhill height gradient.
        Vec2 grad = terrain.GradientAt(p.x, p.y);
        float yaw = (std::fabs(grad.x) + std::fabs(grad.y) > 0.01f)
                        ? RadToDeg(std::atan2(-grad.y, -grad.x))
                        : 0.0f;
        out.push_back({{p.x, p.y, water}, yaw});
        return true;
    };
    // Near towns first (boats where players loot), then coast-wide.
    for (const Town& town : buildings.towns) {
        if (int(out.size()) >= count) break;
        for (int attempt = 0; attempt < 220; ++attempt) {
            float a = rng.Range(0.0f, 2.0f * kPi);
            float r = rng.Range(town.radius, town.radius + 170.0f);
            Vec3 p = town.center +
                     Vec3{std::cos(a) * r, std::sin(a) * r, 0.0f};
            if (tryAdd(p, 55.0f)) break;
        }
    }
    const float half = terrain.sizeMeters() * 0.5f;
    for (int attempt = 0; attempt < 4000 && int(out.size()) < count;
         ++attempt) {
        Vec3 p{rng.Range(-half, half), rng.Range(-half, half), 0.0f};
        tryAdd(p, 70.0f);
    }
    for (int attempt = 0; attempt < 4000 && int(out.size()) < count;
         ++attempt) {
        Vec3 p{rng.Range(-half, half), rng.Range(-half, half), 0.0f};
        tryAdd(p, 25.0f); // relax spacing rather than return fewer
    }
    return out;
}

} // namespace ne::game
