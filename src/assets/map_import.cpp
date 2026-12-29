// map_import.cpp - Radiant .map parser + cooker. See map_import.h.
#include <assets/map_import.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <map>
#include <set>

namespace ne::assets {
namespace {

std::string Lower(std::string s) {
    for (char& c : s) c = char(std::tolower((unsigned char)c));
    return s;
}
bool Contains(const std::vector<std::string>& list, const std::string& mat) {
    std::string m = Lower(mat);
    // Match full name or last path component ("common/caulk" ~ "caulk").
    std::string leaf = m.substr(m.find_last_of('/') + 1);
    for (const auto& e : list)
        if (m == Lower(e) || leaf == Lower(e)) return true;
    return false;
}

// --- tokenizer ---------------------------------------------------------------
struct Token {
    enum Kind { Word, String, LBrace, RBrace, LParen, RParen, End } kind = End;
    std::string text;
    int line = 1;
};

struct Lexer {
    const std::string& src;
    size_t pos = 0;
    int line = 1;
    Token cur;
    explicit Lexer(const std::string& s) : src(s) { Advance(); }

    void Advance() {
        for (;;) {
            while (pos < src.size() && std::isspace((unsigned char)src[pos])) {
                if (src[pos] == '\n') ++line;
                ++pos;
            }
            if (pos + 1 < src.size() && src[pos] == '/' && src[pos + 1] == '/') {
                while (pos < src.size() && src[pos] != '\n') ++pos;
                continue;
            }
            break;
        }
        cur = Token{};
        cur.line = line;
        if (pos >= src.size()) { cur.kind = Token::End; return; }
        char c = src[pos];
        if (c == '{') { ++pos; cur.kind = Token::LBrace; return; }
        if (c == '}') { ++pos; cur.kind = Token::RBrace; return; }
        if (c == '(') { ++pos; cur.kind = Token::LParen; return; }
        if (c == ')') { ++pos; cur.kind = Token::RParen; return; }
        if (c == '"') {
            ++pos;
            cur.kind = Token::String;
            while (pos < src.size() && src[pos] != '"') {
                if (src[pos] == '\n') ++line;
                cur.text += src[pos++];
            }
            if (pos < src.size()) ++pos; // closing quote
            return;
        }
        cur.kind = Token::Word;
        while (pos < src.size() && !std::isspace((unsigned char)src[pos]) &&
               src[pos] != '{' && src[pos] != '}' && src[pos] != '(' &&
               src[pos] != ')' && src[pos] != '"')
            cur.text += src[pos++];
    }
    bool Eat(Token::Kind k) {
        if (cur.kind != k) return false;
        Advance();
        return true;
    }
    bool Number(float& out) {
        if (cur.kind != Token::Word) return false;
        char* end = nullptr;
        out = std::strtof(cur.text.c_str(), &end);
        if (end == cur.text.c_str()) return false;
        Advance();
        return true;
    }
};

struct Parser {
    Lexer lex;
    std::string& error;
    std::vector<std::string>* warnings;
    Parser(const std::string& text, std::string& err,
           std::vector<std::string>* warn)
        : lex(text), error(err), warnings(warn) {}

    bool Fail(const std::string& msg) {
        error = "line " + std::to_string(lex.cur.line) + ": " + msg;
        return false;
    }
    void Warn(const std::string& msg) {
        if (warnings)
            warnings->push_back("line " + std::to_string(lex.cur.line) +
                                ": " + msg);
    }
    // Skip a balanced { ... } block (unknown primitive).
    bool SkipBlock() {
        if (!lex.Eat(Token::LBrace)) return Fail("expected '{'");
        int depth = 1;
        while (depth > 0) {
            if (lex.cur.kind == Token::End) return Fail("unterminated block");
            if (lex.cur.kind == Token::LBrace) ++depth;
            if (lex.cur.kind == Token::RBrace) --depth;
            lex.Advance();
        }
        return true;
    }
    bool Vec3Paren(Vec3& out) {
        if (!lex.Eat(Token::LParen)) return Fail("expected '('");
        if (!lex.Number(out.x) || !lex.Number(out.y) || !lex.Number(out.z))
            return Fail("expected 3 numbers in point");
        if (!lex.Eat(Token::RParen)) return Fail("expected ')'");
        return true;
    }
    bool Brush(MapBrush& brush) {
        // Sides until '}'. Side: (p)(p)(p) material shift shift rotate
        // scale scale [contents surface value]
        while (lex.cur.kind == Token::LParen) {
            MapBrushSide side;
            for (int i = 0; i < 3; ++i)
                if (!Vec3Paren(side.p[i])) return false;
            if (lex.cur.kind != Token::Word && lex.cur.kind != Token::String)
                return Fail("expected material name");
            side.material = lex.cur.text;
            lex.Advance();
            float v;
            // Optional numeric tail; stop at next side / closing brace.
            std::vector<float> tail;
            while (lex.cur.kind == Token::Word && lex.Number(v))
                tail.push_back(v);
            if (tail.size() >= 2) { side.shift[0] = tail[0]; side.shift[1] = tail[1]; }
            if (tail.size() >= 3) side.rotate = tail[2];
            if (tail.size() >= 5) { side.scale[0] = tail[3]; side.scale[1] = tail[4]; }
            if (tail.size() >= 6) side.contents = (uint32_t)(int32_t)tail[5];
            if (tail.size() >= 7) side.surfaceFlags = (uint32_t)(int32_t)tail[6];
            if (tail.size() >= 8) side.value = (int32_t)tail[7];
            if (side.scale[0] == 0) side.scale[0] = 1;
            if (side.scale[1] == 0) side.scale[1] = 1;
            Vec3 n; float d;
            if (!detail::PlaneFromPoints(side.p, n, d))
                Warn("degenerate brush side (" + side.material + "), kept");
            brush.sides.push_back(std::move(side));
        }
        if (brush.sides.size() < 4)
            Warn("brush with fewer than 4 sides");
        return true;
    }
    bool Patch(MapPatch& patch) {
        // patchDef2 { material ( w h subdivX subdivY unused )
        //             ( ( ( x y z u v ) ... ) ... ) }
        if (lex.cur.kind != Token::Word || Lower(lex.cur.text) != "patchdef2")
            return Fail("expected patchDef2");
        lex.Advance();
        if (!lex.Eat(Token::LBrace)) return Fail("expected '{' after patchDef2");
        if (lex.cur.kind != Token::Word && lex.cur.kind != Token::String)
            return Fail("expected patch material");
        patch.material = lex.cur.text;
        lex.Advance();
        if (!lex.Eat(Token::LParen)) return Fail("expected patch dimensions");
        float w, h, sx = 0, sy = 0, extra;
        if (!lex.Number(w) || !lex.Number(h)) return Fail("bad patch size");
        lex.Number(sx); lex.Number(sy);
        while (lex.Number(extra)) {} // trailing fields vary by Radiant
        if (!lex.Eat(Token::RParen)) return Fail("expected ')' after patch size");
        patch.width = (int)w; patch.height = (int)h;
        patch.subdivX = (int)sx; patch.subdivY = (int)sy;
        if (patch.width < 3 || patch.height < 3 ||
            patch.width > 129 || patch.height > 129)
            return Fail("patch size out of range");
        if (!lex.Eat(Token::LParen)) return Fail("expected patch rows");
        for (int y = 0; y < patch.height; ++y) {
            if (!lex.Eat(Token::LParen)) return Fail("expected patch row");
            for (int x = 0; x < patch.width; ++x) {
                if (!lex.Eat(Token::LParen)) return Fail("expected patch point");
                MapPatch::Ctrl c;
                if (!lex.Number(c.pos.x) || !lex.Number(c.pos.y) ||
                    !lex.Number(c.pos.z) || !lex.Number(c.uv.x) ||
                    !lex.Number(c.uv.y))
                    return Fail("bad patch point");
                if (!lex.Eat(Token::RParen)) return Fail("expected ')' in patch");
                patch.ctrl.push_back(c);
            }
            if (!lex.Eat(Token::RParen)) return Fail("expected ')' after patch row");
        }
        if (!lex.Eat(Token::RParen)) return Fail("expected ')' after patch");
        if (!lex.Eat(Token::RBrace)) return Fail("expected '}' after patchDef2");
        return true;
    }
    bool Entity(MapEntity& ent) {
        if (!lex.Eat(Token::LBrace)) return Fail("expected '{' for entity");
        for (;;) {
            if (lex.cur.kind == Token::RBrace) { lex.Advance(); return true; }
            if (lex.cur.kind == Token::End) return Fail("unterminated entity");
            if (lex.cur.kind == Token::String) {
                std::string key = lex.cur.text;
                lex.Advance();
                if (lex.cur.kind != Token::String)
                    return Fail("expected value for key '" + key + "'");
                ent.keys[key] = lex.cur.text;
                lex.Advance();
                continue;
            }
            if (lex.cur.kind == Token::LBrace) {
                // Primitive: brush (starts with '(') or patch block.
                lex.Advance();
                if (lex.cur.kind == Token::LParen) {
                    MapBrush brush;
                    if (!Brush(brush)) return false;
                    if (!lex.Eat(Token::RBrace))
                        return Fail("expected '}' after brush");
                    ent.brushes.push_back(std::move(brush));
                } else if (lex.cur.kind == Token::Word &&
                           Lower(lex.cur.text) == "patchdef2") {
                    MapPatch patch;
                    if (!Patch(patch)) return false;
                    if (!lex.Eat(Token::RBrace))
                        return Fail("expected '}' after patch");
                    ent.patches.push_back(std::move(patch));
                } else {
                    Warn("unknown primitive skipped");
                    // Rewind one brace: SkipBlock expects to eat it.
                    // Emulate by depth-counting from current position.
                    int depth = 1;
                    while (depth > 0) {
                        if (lex.cur.kind == Token::End)
                            return Fail("unterminated primitive");
                        if (lex.cur.kind == Token::LBrace) ++depth;
                        if (lex.cur.kind == Token::RBrace) --depth;
                        lex.Advance();
                    }
                }
                continue;
            }
            return Fail("unexpected token '" + lex.cur.text + "'");
        }
    }
};

template <typename B>
void ExpandBounds(B& b, Vec3 p, bool& first) {
    if (first) { b.mins = b.maxs = p; first = false; return; }
    b.mins.x = std::min(b.mins.x, p.x); b.mins.y = std::min(b.mins.y, p.y);
    b.mins.z = std::min(b.mins.z, p.z); b.maxs.x = std::max(b.maxs.x, p.x);
    b.maxs.y = std::max(b.maxs.y, p.y); b.maxs.z = std::max(b.maxs.z, p.z);
}

// Radiant UV: dominant-axis projection. Texture size unknown at import,
// so 1 unit of UV = 128 source units at scale 1 (retail default texel
// density); material cooker rescales per-texture if needed.
Vec2 SideUV(const MapBrushSide& side, Vec3 n, Vec3 p, Vec3& tangent) {
    float ax = std::fabs(n.x), ay = std::fabs(n.y), az = std::fabs(n.z);
    Vec3 uAxis, vAxis;
    if (az >= ax && az >= ay)      { uAxis = {1, 0, 0}; vAxis = {0, -1, 0}; }
    else if (ax >= ay)             { uAxis = {0, 1, 0}; vAxis = {0, 0, -1}; }
    else                           { uAxis = {1, 0, 0}; vAxis = {0, 0, -1}; }
    if (n.Dot(uAxis.Cross(vAxis)) < 0) uAxis = uAxis * -1.0f;
    tangent = uAxis;
    float u = p.Dot(uAxis), v = p.Dot(vAxis);
    float rot = DegToRad(side.rotate);
    float ru = u * std::cos(rot) - v * std::sin(rot);
    float rv = u * std::sin(rot) + v * std::cos(rot);
    return {ru / (128.0f * side.scale[0]) + side.shift[0] / 128.0f,
            rv / (128.0f * side.scale[1]) + side.shift[1] / 128.0f};
}

Vec3 Bezier(Vec3 a, Vec3 b, Vec3 c, float t) {
    float s = 1.0f - t;
    return a * (s * s) + b * (2 * s * t) + c * (t * t);
}
Vec2 Bezier2(Vec2 a, Vec2 b, Vec2 c, float t) {
    float s = 1.0f - t;
    return a * (s * s) + b * (2 * s * t) + c * (t * t);
}

} // namespace

bool MapEntity::GetVec3(const char* key, Vec3& out) const {
    auto it = keys.find(key);
    if (it == keys.end()) return false;
    return std::sscanf(it->second.c_str(), "%f %f %f",
                       &out.x, &out.y, &out.z) == 3;
}
bool MapEntity::GetFloat(const char* key, float& out) const {
    auto it = keys.find(key);
    if (it == keys.end()) return false;
    char* end = nullptr;
    out = std::strtof(it->second.c_str(), &end);
    return end != it->second.c_str();
}

std::shared_ptr<MapSource> ParseMapText(const std::string& name,
                                        const std::string& text,
                                        std::string& error,
                                        std::vector<std::string>* warnings) {
    error.clear();
    Parser parser(text, error, warnings);
    auto source = std::make_shared<MapSource>();
    source->name = name;
    while (parser.lex.cur.kind != Token::End) {
        MapEntity ent;
        if (!parser.Entity(ent)) return nullptr;
        source->entities.push_back(std::move(ent));
    }
    if (source->entities.empty()) {
        error = "map has no entities";
        return nullptr;
    }
    return source;
}

physics::Surface SurfaceForMaterial(const std::string& materialName) {
    std::string m = Lower(materialName);
    auto has = [&](const char* k) { return m.find(k) != std::string::npos; };
    if (has("glass") || has("window")) return physics::Surface::Glass;
    if (has("water")) return physics::Surface::Water;
    if (has("metal") || has("steel") || has("iron") || has("tin"))
        return physics::Surface::Metal;
    if (has("wood") || has("plank") || has("crate")) return physics::Surface::Wood;
    if (has("sand")) return physics::Surface::Sand;
    if (has("snow") || has("ice")) return physics::Surface::Snow;
    if (has("dirt") || has("grass") || has("mud") || has("terrain"))
        return physics::Surface::Dirt;
    if (has("flesh")) return physics::Surface::Flesh;
    return physics::Surface::Concrete; // brick/concrete/plaster/default
}

std::shared_ptr<MapData> CookMap(const MapSource& source,
                                 const MapImportOptions& options,
                                 std::string& error) {
    error.clear();
    auto data = std::make_shared<MapData>();
    data->name = source.name;
    const float s = options.unitsToMeters;
    bool firstBound = true;

    // Geometry grouped by material; surfaces emitted after gathering.
    struct Pending { std::vector<MapVertex> verts; std::vector<uint32_t> idx; };
    std::map<std::string, Pending> byMaterial;

    for (size_t ei = 0; ei < source.entities.size(); ++ei) {
        const MapEntity& ent = source.entities[ei];
        MapEntity cooked = ent;
        cooked.brushes.clear();
        cooked.patches.clear();
        Vec3 origin;
        if (ent.GetVec3("origin", origin)) {
            char buf[96];
            std::snprintf(buf, sizeof(buf), "%g %g %g",
                          origin.x * s, origin.y * s, origin.z * s);
            cooked.keys["origin"] = buf;
        }
        data->entities.push_back(cooked);

        std::string cn = Lower(ent.Classname());
        if (cn.find("spawn") != std::string::npos && ent.GetVec3("origin", origin)) {
            MapData::Spawn spawn;
            spawn.origin = origin * s;
            spawn.classname = ent.Classname();
            float angle = 0;
            if (ent.GetFloat("angle", angle)) spawn.yaw = angle;
            Vec3 angles;
            if (ent.GetVec3("angles", angles)) spawn.yaw = angles.y;
            data->spawns.push_back(spawn);
        }
        if (cn == "light" && ent.GetVec3("origin", origin)) {
            MapData::Light light;
            light.origin = origin * s;
            light.radius = 300.0f * s;
            float r;
            if (ent.GetFloat("radius", r)) light.radius = r * s;
            Vec3 c{1, 1, 1};
            if (ent.GetVec3("_color", c) || ent.GetVec3("color", c))
                light.color = {c.x, c.y, c.z, 1.0f};
            data->lights.push_back(light);
        }

        for (const MapBrush& brush : ent.brushes) {
            // Planes in engine units.
            struct Plane { Vec3 n; float d; const MapBrushSide* side; };
            std::vector<Plane> planes;
            for (const auto& side : brush.sides) {
                Vec3 n; float d;
                if (detail::PlaneFromPoints(side.p, n, d))
                    planes.push_back({n, d * s, &side});
            }
            if (planes.size() < 4) continue;

            if (options.buildCollision) {
                bool allNoCollide = true, isTrigger = false;
                for (const auto& p : planes) {
                    if (!Contains(options.noCollideMaterials, p.side->material))
                        allNoCollide = false;
                    if (Lower(p.side->material).find("trigger") != std::string::npos)
                        isTrigger = true;
                }
                if (!allNoCollide) {
                    physics::Brush col;
                    col.entity = (uint32_t)ei;
                    col.layer = isTrigger ? physics::Layer::Trigger
                                          : physics::Layer::World;
                    bool first = true;
                    for (const auto& p : planes) {
                        col.planes.push_back(
                            {p.n, p.d, SurfaceForMaterial(p.side->material)});
                        // Bounds from clipped face corners (below would
                        // duplicate work; use face polygons here too).
                        std::vector<Vec3> poly = detail::PlaneQuad(p.n, p.d);
                        for (const auto& q : planes)
                            poly = detail::ClipPolygon(poly, q.n, q.d + 1e-4f);
                        for (Vec3 v : poly) ExpandBounds(col.bounds, v, first);
                    }
                    if (!first) data->collision.push_back(std::move(col));
                }
            }

            if (!options.buildRenderMesh) continue;
            for (const auto& p : planes) {
                if (Contains(options.noRenderMaterials, p.side->material))
                    continue;
                std::vector<Vec3> poly = detail::PlaneQuad(p.n, p.d);
                for (const auto& q : planes)
                    poly = detail::ClipPolygon(poly, q.n, q.d + 1e-4f);
                if (poly.size() < 3) continue;
                Pending& pending = byMaterial[p.side->material];
                uint32_t base = (uint32_t)pending.verts.size();
                for (Vec3 v : poly) {
                    MapVertex vert;
                    vert.pos = v;
                    vert.normal = p.n;
                    // UVs computed in source units for stable density.
                    vert.uv = SideUV(*p.side, p.n, v / (s == 0 ? 1 : s),
                                     vert.tangent);
                    pending.verts.push_back(vert);
                    ExpandBounds(data->bounds, v, firstBound);
                }
                // Fan triangulation; winding flipped to face outward
                // (ClipPolygon preserves PlaneQuad order, CCW from -n).
                for (size_t i = 1; i + 1 < poly.size(); ++i) {
                    pending.idx.push_back(base);
                    pending.idx.push_back(base + (uint32_t)i + 1);
                    pending.idx.push_back(base + (uint32_t)i);
                }
            }
        }

        if (!options.buildRenderMesh) continue;
        for (const MapPatch& patch : ent.patches) {
            if (Contains(options.noRenderMaterials, patch.material)) continue;
            Pending& pending = byMaterial[patch.material];
            int cellsX = (patch.width - 1) / 2, cellsY = (patch.height - 1) / 2;
            int tess = std::max(1, options.patchTessellation);
            if (patch.subdivX > 0) tess = std::max(tess, patch.subdivX);
            auto ctrl = [&](int x, int y) -> const MapPatch::Ctrl& {
                return patch.ctrl[(size_t)y * patch.width + x];
            };
            for (int cy = 0; cy < cellsY; ++cy)
                for (int cx = 0; cx < cellsX; ++cx) {
                    uint32_t base = (uint32_t)pending.verts.size();
                    for (int j = 0; j <= tess; ++j)
                        for (int i = 0; i <= tess; ++i) {
                            float u = float(i) / tess, v = float(j) / tess;
                            // Tensor-product quadratic bezier.
                            Vec3 rows[3]; Vec2 rowUv[3];
                            for (int r = 0; r < 3; ++r) {
                                rows[r] = Bezier(ctrl(cx * 2, cy * 2 + r).pos,
                                                 ctrl(cx * 2 + 1, cy * 2 + r).pos,
                                                 ctrl(cx * 2 + 2, cy * 2 + r).pos, u);
                                rowUv[r] = Bezier2(ctrl(cx * 2, cy * 2 + r).uv,
                                                   ctrl(cx * 2 + 1, cy * 2 + r).uv,
                                                   ctrl(cx * 2 + 2, cy * 2 + r).uv, u);
                            }
                            MapVertex vert;
                            vert.pos = Bezier(rows[0], rows[1], rows[2], v) * s;
                            vert.uv = Bezier2(rowUv[0], rowUv[1], rowUv[2], v);
                            vert.normal = {0, 0, 1}; // refined below by grid
                            vert.tangent = {1, 0, 0};
                            pending.verts.push_back(vert);
                            ExpandBounds(data->bounds, vert.pos, firstBound);
                        }
                    int stride = tess + 1;
                    for (int j = 0; j < tess; ++j)
                        for (int i = 0; i < tess; ++i) {
                            uint32_t a = base + j * stride + i;
                            uint32_t b = a + 1, c = a + stride, d = c + 1;
                            pending.idx.insert(pending.idx.end(),
                                               {a, c, b, b, c, d});
                        }
                    // Grid normals from neighbours.
                    for (int j = 0; j <= tess; ++j)
                        for (int i = 0; i <= tess; ++i) {
                            uint32_t idx = base + j * stride + i;
                            Vec3 p = pending.verts[idx].pos;
                            Vec3 px = pending.verts[base + j * stride +
                                        std::min(i + 1, tess)].pos;
                            Vec3 py = pending.verts[base +
                                        std::min(j + 1, tess) * stride + i].pos;
                            Vec3 n = (px - p).Cross(py - p);
                            if (n.Length() > 1e-8f)
                                pending.verts[idx].normal = n.Normalized();
                        }
                }
        }
    }

    for (auto& [material, pending] : byMaterial) {
        if (pending.idx.empty()) continue;
        MapSurface surf;
        surf.materialName = material;
        surf.firstVertex = (uint32_t)data->vertices.size();
        surf.vertexCount = (uint32_t)pending.verts.size();
        surf.firstIndex = (uint32_t)data->indices.size();
        surf.indexCount = (uint32_t)pending.idx.size();
        bool first = true;
        for (const auto& v : pending.verts) {
            ExpandBounds(surf.bounds, v.pos, first);
            data->vertices.push_back(v);
        }
        for (uint32_t i : pending.idx)
            data->indices.push_back(surf.firstVertex + i);
        data->surfaces.push_back(std::move(surf));
    }
    return data;
}

std::shared_ptr<MapData> ImportMap(const std::string& name,
                                   const platform::FileData& file,
                                   const MapImportOptions& options,
                                   std::string& error) {
    if (!file.Ok()) {
        error = "map file '" + name + "' is empty or missing";
        return nullptr;
    }
    auto source = ParseMapText(name, file.Text(), error);
    if (!source) return nullptr;
    return CookMap(*source, options, error);
}

} // namespace ne::assets
