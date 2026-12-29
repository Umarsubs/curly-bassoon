// pack.cpp - see pack.h.
#include "pack.h"

#include <algorithm>
#include <cstring>
#include <fstream>

namespace ne::assets {
namespace {

constexpr uint32_t kPackVersion = 1;
constexpr uint32_t kPayloadVersion = 1;
constexpr size_t kMaxCount = 64u * 1024u * 1024u; // sanity cap

struct Writer {
    std::vector<uint8_t> out;
    void Raw(const void* p, size_t n) {
        const uint8_t* b = static_cast<const uint8_t*>(p);
        out.insert(out.end(), b, b + n);
    }
    void Magic(const char m[4]) { Raw(m, 4); }
    void U8(uint8_t v) { out.push_back(v); }
    void U16(uint16_t v) { Raw(&v, 2); }
    void U32(uint32_t v) { Raw(&v, 4); }
    void I32(int32_t v) { Raw(&v, 4); }
    void F32(float v) { Raw(&v, 4); }
    void Str(const std::string& s) {
        U32(uint32_t(s.size()));
        Raw(s.data(), s.size());
    }
    void Count(size_t n) { U32(uint32_t(n)); }
    void W3(ne::Vec3 v) { F32(v.x); F32(v.y); F32(v.z); }
    void W3a(Vec3 v) { F32(v.x); F32(v.y); F32(v.z); }
    void W2(ne::Vec2 v) { F32(v.x); F32(v.y); }
    void W2a(Vec2 v) { F32(v.x); F32(v.y); }
    void Bounds(ne::Bounds b) { W3(b.mins); W3(b.maxs); }
};

struct Reader {
    const uint8_t* data;
    size_t size;
    size_t pos = 0;
    bool ok = true;
    bool Need(size_t n) {
        if (pos + n > size) { ok = false; return false; }
        return true;
    }
    bool Magic(const char m[4]) {
        if (!Need(4) || std::memcmp(data + pos, m, 4) != 0) {
            ok = false;
            return false;
        }
        pos += 4;
        return true;
    }
    uint8_t U8() { return Need(1) ? data[pos++] : 0; }
    uint16_t U16() {
        uint16_t v = 0;
        if (Need(2)) { std::memcpy(&v, data + pos, 2); pos += 2; }
        return v;
    }
    uint32_t U32() {
        uint32_t v = 0;
        if (Need(4)) { std::memcpy(&v, data + pos, 4); pos += 4; }
        return v;
    }
    int32_t I32() { return int32_t(U32()); }
    float F32() {
        float v = 0;
        uint32_t bits = U32();
        std::memcpy(&v, &bits, 4);
        return v;
    }
    size_t Count() {
        uint32_t n = U32();
        if (n > kMaxCount) { ok = false; return 0; }
        return n;
    }
    std::string Str() {
        uint32_t n = U32();
        if (n > kMaxCount || !Need(n)) { ok = false; return {}; }
        std::string s(reinterpret_cast<const char*>(data + pos), n);
        pos += n;
        return s;
    }
    ne::Vec3 R3() { float x = F32(), y = F32(), z = F32(); return {x, y, z}; }
    Vec3 R3a() { float x = F32(), y = F32(), z = F32(); return {x, y, z}; }
    ne::Vec2 R2() { float x = F32(), y = F32(); return {x, y}; }
    Vec2 R2a() { float x = F32(), y = F32(); return {x, y}; }
    ne::Bounds Bounds() {
        ne::Bounds b;
        b.mins = R3();
        b.maxs = R3();
        return b;
    }
    const uint8_t* Bytes(size_t n) {
        if (!Need(n)) return nullptr;
        const uint8_t* p = data + pos;
        pos += n;
        return p;
    }
};

bool CheckHeader(Reader& r, const char magic[4], const char* what,
                 std::string& error) {
    if (!r.Magic(magic)) {
        error = std::string("not a cooked ") + what + " payload";
        return false;
    }
    if (r.U32() != kPayloadVersion) {
        error = std::string("unsupported cooked ") + what + " version";
        return false;
    }
    return true;
}

} // namespace

const char* PackEntryTypeName(PackEntryType type) {
    switch (type) {
    case PackEntryType::Raw: return "raw";
    case PackEntryType::Map: return "map";
    case PackEntryType::Terrain: return "terrain";
    case PackEntryType::Model: return "model";
    case PackEntryType::Anim: return "anim";
    case PackEntryType::Texture: return "texture";
    case PackEntryType::Material: return "material";
    }
    return "?";
}

uint32_t Crc32(const uint8_t* data, size_t size) {
    static uint32_t table[256];
    static bool ready = [] {
        for (uint32_t i = 0; i < 256; ++i) {
            uint32_t c = i;
            for (int k = 0; k < 8; ++k)
                c = (c & 1) ? (0xEDB88320u ^ (c >> 1)) : (c >> 1);
            table[i] = c;
        }
        return true;
    }();
    (void)ready;
    uint32_t crc = 0xFFFFFFFFu;
    for (size_t i = 0; i < size; ++i)
        crc = table[(crc ^ data[i]) & 0xFF] ^ (crc >> 8);
    return crc ^ 0xFFFFFFFFu;
}

// --- map ---------------------------------------------------------------------
std::vector<uint8_t> SerializeMap(const MapData& map) {
    Writer w;
    w.Magic("NMAP");
    w.U32(kPayloadVersion);
    w.Str(map.name);
    w.Bounds(map.bounds);
    w.Count(map.entities.size());
    for (const MapEntity& e : map.entities) {
        w.Count(e.keys.size());
        for (auto& [k, v] : e.keys) { w.Str(k); w.Str(v); }
        // Brushes/patches are source form; cooked collision + mesh
        // below are what runtime needs, so they are not stored.
    }
    w.Count(map.collision.size());
    for (const physics::Brush& b : map.collision) {
        w.Count(b.planes.size());
        for (const auto& p : b.planes) {
            w.W3(p.n); w.F32(p.d); w.U8(uint8_t(p.surface));
        }
        w.W3(b.bounds.mins);
        w.W3(b.bounds.maxs);
        w.U32(uint32_t(b.layer));
        w.U32(b.entity);
    }
    w.Count(map.vertices.size());
    for (const MapVertex& v : map.vertices) {
        w.W3(v.pos); w.W3(v.normal); w.W2(v.uv); w.W3(v.tangent);
    }
    w.Count(map.indices.size());
    for (uint32_t i : map.indices) w.U32(i);
    w.Count(map.surfaces.size());
    for (const MapSurface& s : map.surfaces) {
        w.Str(s.materialName);
        w.U32(s.firstVertex); w.U32(s.vertexCount);
        w.U32(s.firstIndex); w.U32(s.indexCount);
        w.Bounds(s.bounds);
    }
    w.Count(map.spawns.size());
    for (const auto& s : map.spawns) {
        w.W3(s.origin); w.F32(s.yaw); w.Str(s.classname);
    }
    w.Count(map.lights.size());
    for (const auto& l : map.lights) {
        w.W3(l.origin);
        w.F32(l.color.r); w.F32(l.color.g); w.F32(l.color.b); w.F32(l.color.a);
        w.F32(l.radius);
    }
    return w.out;
}

std::shared_ptr<MapData> DeserializeMap(const uint8_t* data, size_t size,
                                        std::string& error) {
    Reader r{data, size};
    if (!CheckHeader(r, "NMAP", "map", error)) return nullptr;
    auto map = std::make_shared<MapData>();
    map->name = r.Str();
    map->bounds = r.Bounds();
    size_t entities = r.Count();
    for (size_t i = 0; i < entities && r.ok; ++i) {
        MapEntity e;
        size_t keys = r.Count();
        for (size_t k = 0; k < keys && r.ok; ++k) {
            std::string key = r.Str(), value = r.Str();
            e.keys[key] = value;
        }
        map->entities.push_back(std::move(e));
    }
    size_t brushes = r.Count();
    for (size_t i = 0; i < brushes && r.ok; ++i) {
        physics::Brush b;
        size_t planes = r.Count();
        for (size_t p = 0; p < planes && r.ok; ++p) {
            physics::Brush::Plane plane;
            plane.n = r.R3();
            plane.d = r.F32();
            plane.surface = physics::Surface(r.U8());
            b.planes.push_back(plane);
        }
        b.bounds.mins = r.R3();
        b.bounds.maxs = r.R3();
        b.layer = physics::Layer(r.U32());
        b.entity = r.U32();
        map->collision.push_back(std::move(b));
    }
    size_t verts = r.Count();
    map->vertices.reserve(std::min(verts, size_t(1) << 20));
    for (size_t i = 0; i < verts && r.ok; ++i) {
        MapVertex v;
        v.pos = r.R3(); v.normal = r.R3();
        v.uv = r.R2(); v.tangent = r.R3();
        map->vertices.push_back(v);
    }
    size_t indices = r.Count();
    for (size_t i = 0; i < indices && r.ok; ++i)
        map->indices.push_back(r.U32());
    size_t surfaces = r.Count();
    for (size_t i = 0; i < surfaces && r.ok; ++i) {
        MapSurface s;
        s.materialName = r.Str();
        s.firstVertex = r.U32(); s.vertexCount = r.U32();
        s.firstIndex = r.U32(); s.indexCount = r.U32();
        s.bounds = r.Bounds();
        map->surfaces.push_back(std::move(s));
    }
    size_t spawns = r.Count();
    for (size_t i = 0; i < spawns && r.ok; ++i) {
        MapData::Spawn s;
        s.origin = r.R3(); s.yaw = r.F32(); s.classname = r.Str();
        map->spawns.push_back(std::move(s));
    }
    size_t lights = r.Count();
    for (size_t i = 0; i < lights && r.ok; ++i) {
        MapData::Light l;
        l.origin = r.R3();
        l.color.r = r.F32(); l.color.g = r.F32();
        l.color.b = r.F32(); l.color.a = r.F32();
        l.radius = r.F32();
        map->lights.push_back(l);
    }
    if (!r.ok) { error = "truncated cooked map payload"; return nullptr; }
    return map;
}

// --- terrain -----------------------------------------------------------------
std::vector<uint8_t> SerializeTerrain(const TerrainCookData& t) {
    Writer w;
    w.Magic("NTER");
    w.U32(kPayloadVersion);
    w.Str(t.name);
    w.U32(t.seed);
    w.F32(t.sizeMeters);
    w.U32(t.resolution);
    w.F32(t.waterLevel);
    w.F32(t.maxHeight);
    w.U8(t.biome);
    w.Count(t.heights.size());
    for (float h : t.heights) w.F32(h);
    return w.out;
}

bool DeserializeTerrain(const uint8_t* data, size_t size,
                        TerrainCookData& out, std::string& error) {
    Reader r{data, size};
    if (!CheckHeader(r, "NTER", "terrain", error)) return false;
    out.name = r.Str();
    out.seed = r.U32();
    out.sizeMeters = r.F32();
    out.resolution = r.U32();
    out.waterLevel = r.F32();
    out.maxHeight = r.F32();
    out.biome = r.U8();
    size_t n = r.Count();
    out.heights.clear();
    out.heights.reserve(std::min(n, size_t(1) << 20));
    for (size_t i = 0; i < n && r.ok; ++i) out.heights.push_back(r.F32());
    if (!r.ok) { error = "truncated cooked terrain payload"; return false; }
    if (!out.Valid()) {
        error = "cooked terrain height grid does not match resolution";
        return false;
    }
    return true;
}

// --- model -------------------------------------------------------------------
std::vector<uint8_t> SerializeModel(const ModelData& m) {
    Writer w;
    w.Magic("NMOD");
    w.U32(kPayloadVersion);
    w.Str(m.name);
    w.W3a(m.mins);
    w.W3a(m.maxs);
    w.F32(m.radius);
    w.Count(m.bones.size());
    for (const Bone& b : m.bones) {
        w.Str(b.name);
        w.I32(b.parent);
        w.W3a(b.bindPos);
        w.F32(b.bindRot.x); w.F32(b.bindRot.y);
        w.F32(b.bindRot.z); w.F32(b.bindRot.w);
        for (float f : b.invBind) w.F32(f);
    }
    w.Count(m.vertices.size());
    for (const Vertex& v : m.vertices) {
        w.W3a(v.pos); w.W3a(v.normal); w.W2a(v.uv); w.W3a(v.tangent);
        for (int i = 0; i < 4; ++i) w.U8(v.boneIndex[i]);
        for (int i = 0; i < 4; ++i) w.F32(v.boneWeight[i]);
    }
    w.Count(m.indices.size());
    for (uint32_t i : m.indices) w.U32(i);
    w.Count(m.lods.size());
    for (const Lod& lod : m.lods) {
        w.F32(lod.distance);
        w.Count(lod.surfaces.size());
        for (const Surface& s : lod.surfaces) {
            w.Str(s.materialName);
            w.U32(s.firstVertex); w.U32(s.vertexCount);
            w.U32(s.firstIndex); w.U32(s.indexCount);
            w.Count(s.bonePalette.size());
            for (uint16_t b : s.bonePalette) w.U16(b);
        }
    }
    return w.out;
}

std::shared_ptr<ModelData> DeserializeModel(const uint8_t* data, size_t size,
                                            std::string& error) {
    Reader r{data, size};
    if (!CheckHeader(r, "NMOD", "model", error)) return nullptr;
    auto m = std::make_shared<ModelData>();
    m->name = r.Str();
    m->mins = r.R3a();
    m->maxs = r.R3a();
    m->radius = r.F32();
    size_t bones = r.Count();
    for (size_t i = 0; i < bones && r.ok; ++i) {
        Bone b;
        b.name = r.Str();
        b.parent = r.I32();
        b.bindPos = r.R3a();
        b.bindRot.x = r.F32(); b.bindRot.y = r.F32();
        b.bindRot.z = r.F32(); b.bindRot.w = r.F32();
        for (float& f : b.invBind) f = r.F32();
        m->bones.push_back(std::move(b));
    }
    size_t verts = r.Count();
    m->vertices.reserve(std::min(verts, size_t(1) << 20));
    for (size_t i = 0; i < verts && r.ok; ++i) {
        Vertex v;
        v.pos = r.R3a(); v.normal = r.R3a();
        v.uv = r.R2a(); v.tangent = r.R3a();
        for (int k = 0; k < 4; ++k) v.boneIndex[k] = r.U8();
        for (int k = 0; k < 4; ++k) v.boneWeight[k] = r.F32();
        m->vertices.push_back(v);
    }
    size_t indices = r.Count();
    for (size_t i = 0; i < indices && r.ok; ++i)
        m->indices.push_back(r.U32());
    size_t lods = r.Count();
    for (size_t i = 0; i < lods && r.ok; ++i) {
        Lod lod;
        lod.distance = r.F32();
        size_t surfaces = r.Count();
        for (size_t s = 0; s < surfaces && r.ok; ++s) {
            Surface surf;
            surf.materialName = r.Str();
            surf.firstVertex = r.U32(); surf.vertexCount = r.U32();
            surf.firstIndex = r.U32(); surf.indexCount = r.U32();
            size_t palette = r.Count();
            for (size_t p = 0; p < palette && r.ok; ++p)
                surf.bonePalette.push_back(r.U16());
            lod.surfaces.push_back(std::move(surf));
        }
        m->lods.push_back(std::move(lod));
    }
    if (!r.ok) { error = "truncated cooked model payload"; return nullptr; }
    return m;
}

// --- anim --------------------------------------------------------------------
std::vector<uint8_t> SerializeAnim(const AnimData& a) {
    Writer w;
    w.Magic("NANM");
    w.U32(kPayloadVersion);
    w.Str(a.name);
    w.F32(a.frameRate);
    w.U32(a.frameCount);
    w.U8(a.looped ? 1 : 0);
    w.U8(a.additive ? 1 : 0);
    w.Count(a.tracks.size());
    for (const AnimBoneTrack& t : a.tracks) {
        w.Str(t.boneName);
        w.Count(t.posKeys.size());
        for (const auto& k : t.posKeys) { w.F32(k.time); w.W3a(k.pos); }
        w.Count(t.rotKeys.size());
        for (const auto& k : t.rotKeys) {
            w.F32(k.time);
            w.F32(k.rot.x); w.F32(k.rot.y); w.F32(k.rot.z); w.F32(k.rot.w);
        }
    }
    return w.out;
}

std::shared_ptr<AnimData> DeserializeAnim(const uint8_t* data, size_t size,
                                          std::string& error) {
    Reader r{data, size};
    if (!CheckHeader(r, "NANM", "anim", error)) return nullptr;
    auto a = std::make_shared<AnimData>();
    a->name = r.Str();
    a->frameRate = r.F32();
    a->frameCount = r.U32();
    a->looped = r.U8() != 0;
    a->additive = r.U8() != 0;
    size_t tracks = r.Count();
    for (size_t i = 0; i < tracks && r.ok; ++i) {
        AnimBoneTrack t;
        t.boneName = r.Str();
        size_t pos = r.Count();
        for (size_t k = 0; k < pos && r.ok; ++k) {
            AnimBoneTrack::PosKey key;
            key.time = r.F32();
            key.pos = r.R3a();
            t.posKeys.push_back(key);
        }
        size_t rot = r.Count();
        for (size_t k = 0; k < rot && r.ok; ++k) {
            AnimBoneTrack::RotKey key;
            key.time = r.F32();
            key.rot.x = r.F32(); key.rot.y = r.F32();
            key.rot.z = r.F32(); key.rot.w = r.F32();
            t.rotKeys.push_back(key);
        }
        a->tracks.push_back(std::move(t));
    }
    if (!r.ok) { error = "truncated cooked anim payload"; return nullptr; }
    return a;
}

// --- texture -----------------------------------------------------------------
std::vector<uint8_t> SerializeTexture(const TextureData& t) {
    Writer w;
    w.Magic("NTEX");
    w.U32(kPayloadVersion);
    w.Str(t.name);
    w.U32(t.width);
    w.U32(t.height);
    w.U8(uint8_t(t.format));
    w.U8(t.srgb ? 1 : 0);
    w.U8(t.cubemap ? 1 : 0);
    w.Count(t.mips.size());
    for (const MipLevel& m : t.mips) {
        w.U32(m.width); w.U32(m.height); w.U32(m.offset); w.U32(m.size);
    }
    w.Count(t.pixels.size());
    w.Raw(t.pixels.data(), t.pixels.size());
    return w.out;
}

std::shared_ptr<TextureData> DeserializeTexture(const uint8_t* data,
                                                size_t size,
                                                std::string& error) {
    Reader r{data, size};
    if (!CheckHeader(r, "NTEX", "texture", error)) return nullptr;
    auto t = std::make_shared<TextureData>();
    t->name = r.Str();
    t->width = r.U32();
    t->height = r.U32();
    t->format = PixelFormat(r.U8());
    t->srgb = r.U8() != 0;
    t->cubemap = r.U8() != 0;
    size_t mips = r.Count();
    for (size_t i = 0; i < mips && r.ok; ++i) {
        MipLevel m;
        m.width = r.U32(); m.height = r.U32();
        m.offset = r.U32(); m.size = r.U32();
        t->mips.push_back(m);
    }
    size_t pixels = r.Count();
    const uint8_t* bytes = r.Bytes(pixels);
    if (!r.ok || !bytes) {
        error = "truncated cooked texture payload";
        return nullptr;
    }
    t->pixels.assign(bytes, bytes + pixels);
    if (!ValidateTextureData(*t, error)) return nullptr;
    return t;
}

// --- material ----------------------------------------------------------------
std::vector<uint8_t> SerializeMaterial(const MaterialCookData& m) {
    Writer w;
    w.Magic("NMAT");
    w.U32(kPayloadVersion);
    const MaterialDef& d = m.def;
    w.Str(d.name);
    w.Str(d.techniqueSet);
    w.U8(uint8_t(d.blend));
    w.U8(uint8_t(d.cull));
    w.F32(d.alphaTestRef);
    w.U8(d.depthWrite ? 1 : 0);
    w.Str(d.colorMap);
    w.Str(d.normalMap);
    w.Str(d.specularMap);
    w.Str(d.detailMap);
    w.W3a(d.tint);
    w.F32(d.roughness);
    w.F32(d.metalness);
    w.Count(m.slots.size());
    for (const auto& s : m.slots) { w.Str(s.slotName); w.Str(s.textureEntry); }
    return w.out;
}

bool DeserializeMaterial(const uint8_t* data, size_t size,
                         MaterialCookData& out, std::string& error) {
    Reader r{data, size};
    if (!CheckHeader(r, "NMAT", "material", error)) return false;
    MaterialDef& d = out.def;
    d.name = r.Str();
    d.techniqueSet = r.Str();
    d.blend = BlendMode(r.U8());
    d.cull = CullMode(r.U8());
    d.alphaTestRef = r.F32();
    d.depthWrite = r.U8() != 0;
    d.colorMap = r.Str();
    d.normalMap = r.Str();
    d.specularMap = r.Str();
    d.detailMap = r.Str();
    d.tint = r.R3a();
    d.roughness = r.F32();
    d.metalness = r.F32();
    size_t slots = r.Count();
    out.slots.clear();
    for (size_t i = 0; i < slots && r.ok; ++i) {
        MaterialCookData::Slot s;
        s.slotName = r.Str();
        s.textureEntry = r.Str();
        out.slots.push_back(std::move(s));
    }
    if (!r.ok) { error = "truncated cooked material payload"; return false; }
    return true;
}

// --- builder -----------------------------------------------------------------
void PackBuilder::Add(std::string name, PackEntryType type,
                      std::vector<uint8_t> payload) {
    for (Entry& e : m_entries) {
        if (e.name == name && e.type == type) {
            e.payload = std::move(payload);
            return;
        }
    }
    m_entries.push_back({std::move(name), type, std::move(payload)});
}
void PackBuilder::AddMap(const MapData& map) {
    Add(map.name, PackEntryType::Map, SerializeMap(map));
}
void PackBuilder::AddTerrain(const TerrainCookData& t) {
    Add(t.name, PackEntryType::Terrain, SerializeTerrain(t));
}
void PackBuilder::AddModel(const ModelData& m) {
    Add(m.name, PackEntryType::Model, SerializeModel(m));
}
void PackBuilder::AddAnim(const AnimData& a) {
    Add(a.name, PackEntryType::Anim, SerializeAnim(a));
}
void PackBuilder::AddTexture(const TextureData& t) {
    Add(t.name, PackEntryType::Texture, SerializeTexture(t));
}
void PackBuilder::AddMaterial(const MaterialCookData& m) {
    Add(m.def.name, PackEntryType::Material, SerializeMaterial(m));
}
void PackBuilder::AddRaw(std::string name, std::vector<uint8_t> bytes) {
    Add(std::move(name), PackEntryType::Raw, std::move(bytes));
}
void PackBuilder::AddRawText(std::string name, const std::string& text) {
    AddRaw(std::move(name),
           std::vector<uint8_t>(text.begin(), text.end()));
}
size_t PackBuilder::PayloadBytes() const {
    size_t n = 0;
    for (const Entry& e : m_entries) n += e.payload.size();
    return n;
}

std::vector<uint8_t> PackBuilder::Build() const {
    std::vector<const Entry*> sorted;
    for (const Entry& e : m_entries) sorted.push_back(&e);
    std::sort(sorted.begin(), sorted.end(),
              [](const Entry* a, const Entry* b) {
                  if (a->name != b->name) return a->name < b->name;
                  return a->type < b->type;
              });
    size_t tableSize = 0;
    for (const Entry* e : sorted) tableSize += 16 + e->name.size();
    size_t payloadBase = 32 + tableSize;
    auto align16 = [](size_t v) { return (v + 15) & ~size_t(15); };

    std::vector<uint32_t> offsets;
    size_t cursor = align16(payloadBase);
    for (const Entry* e : sorted) {
        offsets.push_back(uint32_t(cursor));
        cursor = align16(cursor + e->payload.size());
    }
    std::vector<uint8_t> out(cursor, 0);
    std::memcpy(out.data(), "NEPK", 4);
    auto put32 = [&](size_t off, uint32_t v) {
        std::memcpy(out.data() + off, &v, 4);
    };
    put32(4, kPackVersion);
    put32(8, uint32_t(sorted.size()));
    put32(12, 32); // table offset
    size_t pos = 32;
    for (size_t i = 0; i < sorted.size(); ++i) {
        const Entry& e = *sorted[i];
        uint16_t nameLen = uint16_t(e.name.size());
        std::memcpy(out.data() + pos, &nameLen, 2);
        out[pos + 2] = uint8_t(e.type);
        out[pos + 3] = 0; // flags
        put32(pos + 4, offsets[i]);
        put32(pos + 8, uint32_t(e.payload.size()));
        put32(pos + 12, Crc32(e.payload.data(), e.payload.size()));
        std::memcpy(out.data() + pos + 16, e.name.data(), e.name.size());
        pos += 16 + e.name.size();
        std::memcpy(out.data() + offsets[i], e.payload.data(),
                    e.payload.size());
    }
    return out;
}

bool PackBuilder::Save(const std::string& path, std::string& error) const {
    std::vector<uint8_t> bytes = Build();
#ifdef _WIN32
    std::ofstream out(std::filesystem::path(path),
                      std::ios::binary | std::ios::trunc);
#else
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
#endif
    if (!out) { error = "cannot write " + path; return false; }
    out.write(reinterpret_cast<const char*>(bytes.data()),
              std::streamsize(bytes.size()));
    if (!out) { error = "write failed: " + path; return false; }
    return true;
}

// --- reader ------------------------------------------------------------------
bool Pack::Open(std::vector<uint8_t> bytes, std::string& error) {
    m_bytes.clear();
    m_entries.clear();
    if (bytes.size() < 32 || std::memcmp(bytes.data(), "NEPK", 4) != 0) {
        error = "not a .nepack (bad magic)";
        return false;
    }
    auto get32 = [&](size_t off) {
        uint32_t v;
        std::memcpy(&v, bytes.data() + off, 4);
        return v;
    };
    if (get32(4) != kPackVersion) {
        error = "unsupported .nepack version " + std::to_string(get32(4));
        return false;
    }
    uint32_t count = get32(8);
    uint32_t tableOffset = get32(12);
    if (count > kMaxCount || tableOffset >= bytes.size()) {
        error = "corrupt .nepack header";
        return false;
    }
    size_t pos = tableOffset;
    std::vector<PackEntryInfo> entries;
    for (uint32_t i = 0; i < count; ++i) {
        if (pos + 16 > bytes.size()) {
            error = "truncated .nepack table";
            return false;
        }
        uint16_t nameLen;
        std::memcpy(&nameLen, bytes.data() + pos, 2);
        PackEntryInfo e;
        e.type = PackEntryType(bytes[pos + 2]);
        e.offset = get32(pos + 4);
        e.size = get32(pos + 8);
        e.crc = get32(pos + 12);
        pos += 16;
        if (pos + nameLen > bytes.size() ||
            uint64_t(e.offset) + e.size > bytes.size()) {
            error = "corrupt .nepack entry (out of bounds)";
            return false;
        }
        e.name.assign(reinterpret_cast<const char*>(bytes.data() + pos),
                      nameLen);
        pos += nameLen;
        entries.push_back(std::move(e));
    }
    m_bytes = std::move(bytes);
    m_entries = std::move(entries);
    return true;
}

bool Pack::OpenFile(const std::string& path, std::string& error) {
#ifdef _WIN32
    std::ifstream in(std::filesystem::path(path),
                     std::ios::binary | std::ios::ate);
#else
    std::ifstream in(path, std::ios::binary | std::ios::ate);
#endif
    if (!in) { error = "cannot open " + path; return false; }
    std::vector<uint8_t> bytes(size_t(in.tellg()));
    in.seekg(0);
    in.read(reinterpret_cast<char*>(bytes.data()),
            std::streamsize(bytes.size()));
    if (!in && !bytes.empty()) { error = "read failed: " + path; return false; }
    return Open(std::move(bytes), error);
}

const PackEntryInfo* Pack::Find(const std::string& name) const {
    for (const PackEntryInfo& e : m_entries)
        if (e.name == name) return &e;
    return nullptr;
}
const PackEntryInfo* Pack::Find(const std::string& name,
                                PackEntryType type) const {
    for (const PackEntryInfo& e : m_entries)
        if (e.name == name && e.type == type) return &e;
    return nullptr;
}

const uint8_t* Pack::Get(const PackEntryInfo& entry,
                         std::string& error) const {
    if (uint64_t(entry.offset) + entry.size > m_bytes.size()) {
        error = "entry out of bounds: " + entry.name;
        return nullptr;
    }
    const uint8_t* p = m_bytes.data() + entry.offset;
    if (Crc32(p, entry.size) != entry.crc) {
        error = "CRC mismatch: " + entry.name;
        return nullptr;
    }
    return p;
}

const uint8_t* Pack::Get(const std::string& name, size_t& size,
                         std::string& error) const {
    const PackEntryInfo* e = Find(name);
    if (!e) { error = "no such entry: " + name; return nullptr; }
    size = e->size;
    return Get(*e, error);
}

int Pack::VerifyAll(std::string& error) const {
    for (const PackEntryInfo& e : m_entries)
        if (!Get(e, error)) return -1;
    return int(m_entries.size());
}

namespace {
template <typename T>
std::shared_ptr<T> LoadTyped(const Pack& pack, const std::string& name,
                             PackEntryType type,
                             std::shared_ptr<T> (*decode)(const uint8_t*,
                                                          size_t,
                                                          std::string&),
                             std::string& error) {
    const PackEntryInfo* e = pack.Find(name, type);
    if (!e) {
        error = std::string("no ") + PackEntryTypeName(type) +
                " entry: " + name;
        return nullptr;
    }
    const uint8_t* p = pack.Get(*e, error);
    if (!p) return nullptr;
    return decode(p, e->size, error);
}
} // namespace

std::shared_ptr<MapData> Pack::LoadMap(const std::string& name,
                                       std::string& error) const {
    return LoadTyped<MapData>(*this, name, PackEntryType::Map,
                              &DeserializeMap, error);
}
std::shared_ptr<ModelData> Pack::LoadModel(const std::string& name,
                                           std::string& error) const {
    return LoadTyped<ModelData>(*this, name, PackEntryType::Model,
                                &DeserializeModel, error);
}
std::shared_ptr<AnimData> Pack::LoadAnim(const std::string& name,
                                         std::string& error) const {
    return LoadTyped<AnimData>(*this, name, PackEntryType::Anim,
                               &DeserializeAnim, error);
}
std::shared_ptr<TextureData> Pack::LoadTexture(const std::string& name,
                                               std::string& error) const {
    return LoadTyped<TextureData>(*this, name, PackEntryType::Texture,
                                  &DeserializeTexture, error);
}
bool Pack::LoadTerrain(const std::string& name, TerrainCookData& out,
                       std::string& error) const {
    const PackEntryInfo* e = Find(name, PackEntryType::Terrain);
    if (!e) { error = "no terrain entry: " + name; return false; }
    const uint8_t* p = Get(*e, error);
    return p && DeserializeTerrain(p, e->size, out, error);
}
bool Pack::LoadMaterial(const std::string& name, MaterialCookData& out,
                        std::string& error) const {
    const PackEntryInfo* e = Find(name, PackEntryType::Material);
    if (!e) { error = "no material entry: " + name; return false; }
    const uint8_t* p = Get(*e, error);
    return p && DeserializeMaterial(p, e->size, out, error);
}

} // namespace ne::assets
