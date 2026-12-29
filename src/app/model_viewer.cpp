// model_viewer.cpp - see model_viewer.h.
#include "model_viewer.h"

#include <assets/cooker.h>
#include <assets/fastfile.h>
#include <assets/obj_import.h>
#include <assets/xmodel_decode.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>

namespace ne::app {
namespace {

using assets::ModelData;
using assets::RgbaImage;

Vec3 ToVec3(assets::Vec3 v) { return {v.x, v.y, v.z}; }

uint32_t HashName(const std::string& s) {
    uint32_t h = 2166136261u;
    for (char c : s) h = (h ^ uint8_t(c)) * 16777619u;
    return h;
}

// Distinct, readable surface colours (hashed by material name so a
// surface keeps its colour between runs/models).
void SurfaceColor(const std::string& name, float rgb[3]) {
    static const float palette[][3] = {
        {0.85f, 0.45f, 0.30f}, {0.35f, 0.65f, 0.85f},
        {0.45f, 0.80f, 0.45f}, {0.90f, 0.75f, 0.35f},
        {0.70f, 0.50f, 0.90f}, {0.40f, 0.85f, 0.80f},
        {0.90f, 0.55f, 0.70f}, {0.65f, 0.70f, 0.75f},
        {0.55f, 0.45f, 0.35f}, {0.30f, 0.55f, 0.45f},
    };
    const float* c = palette[HashName(name) % 10];
    rgb[0] = c[0]; rgb[1] = c[1]; rgb[2] = c[2];
}

struct CamVert {
    Vec3 cam; // x right, y up, z forward (positive in front)
    Vec3 world;
};

} // namespace

bool ModelViewer::LoadModel(std::shared_ptr<ModelData> model,
                            std::string& error) {
    if (!model || model->vertices.empty() || model->indices.empty()) {
        error = "model has no geometry";
        return false;
    }
    if (model->radius <= 0) {
        Vec3 d = ToVec3(model->maxs) - ToVec3(model->mins);
        model->radius = std::max(0.001f, d.Length() * 0.5f);
    }
    m_model = std::move(model);
    Frame();
    return true;
}

bool ModelViewer::LoadMap(const assets::MapData& map, std::string& error) {
    auto model = std::make_shared<ModelData>();
    model->name = map.name;
    model->vertices.reserve(map.vertices.size());
    for (const assets::MapVertex& v : map.vertices) {
        assets::Vertex vert;
        vert.pos = {v.pos.x, v.pos.y, v.pos.z};
        vert.normal = {v.normal.x, v.normal.y, v.normal.z};
        vert.uv = {v.uv.x, v.uv.y};
        vert.tangent = {v.tangent.x, v.tangent.y, v.tangent.z};
        model->vertices.push_back(vert);
    }
    model->indices = map.indices;
    assets::Lod lod;
    for (const assets::MapSurface& s : map.surfaces) {
        assets::Surface surf;
        surf.materialName = s.materialName;
        surf.firstVertex = s.firstVertex;
        surf.vertexCount = s.vertexCount;
        surf.firstIndex = s.firstIndex;
        surf.indexCount = s.indexCount;
        lod.surfaces.push_back(std::move(surf));
    }
    model->lods.push_back(std::move(lod));
    model->mins = {map.bounds.mins.x, map.bounds.mins.y, map.bounds.mins.z};
    model->maxs = {map.bounds.maxs.x, map.bounds.maxs.y, map.bounds.maxs.z};
    model->radius = map.bounds.Radius();
    return LoadModel(std::move(model), error);
}

bool ModelViewer::LoadTerrain(const assets::TerrainCookData& terrain,
                              std::string& error) {
    if (!terrain.Valid()) {
        error = "invalid terrain data";
        return false;
    }
    // Mesh at most ~192x192 quads for the preview.
    uint32_t res = terrain.resolution;
    uint32_t step = std::max(1u, (res - 1) / 192);
    uint32_t grid = (res - 1) / step + 1;
    auto model = std::make_shared<ModelData>();
    model->name = terrain.name;
    float half = terrain.sizeMeters * 0.5f;
    float cell = terrain.sizeMeters / float(res - 1);
    auto heightAt = [&](uint32_t ix, uint32_t iy) {
        return terrain.heights[size_t(iy) * res + ix];
    };
    for (uint32_t gy = 0; gy < grid; ++gy)
        for (uint32_t gx = 0; gx < grid; ++gx) {
            uint32_t ix = std::min(res - 1, gx * step);
            uint32_t iy = std::min(res - 1, gy * step);
            assets::Vertex v;
            v.pos = {-half + ix * cell, -half + iy * cell,
                     heightAt(ix, iy)};
            float hx = heightAt(std::min(res - 1, ix + 1), iy) -
                       heightAt(ix ? ix - 1 : 0, iy);
            float hy = heightAt(ix, std::min(res - 1, iy + 1)) -
                       heightAt(ix, iy ? iy - 1 : 0);
            Vec3 n{-hx / (2 * cell), -hy / (2 * cell), 1.0f};
            n = n.Normalized();
            v.normal = {n.x, n.y, n.z};
            v.uv = {float(gx) / float(grid - 1),
                    float(gy) / float(grid - 1)};
            v.tangent = {1, 0, 0};
            model->vertices.push_back(v);
        }
    for (uint32_t gy = 0; gy + 1 < grid; ++gy)
        for (uint32_t gx = 0; gx + 1 < grid; ++gx) {
            uint32_t a = gy * grid + gx, b = a + 1, c = a + grid,
                     d = c + 1;
            model->indices.insert(model->indices.end(), {a, b, c, b, d, c});
        }
    assets::Lod lod;
    assets::Surface surf;
    surf.materialName = "terrain";
    surf.vertexCount = uint32_t(model->vertices.size());
    surf.indexCount = uint32_t(model->indices.size());
    lod.surfaces.push_back(std::move(surf));
    model->lods.push_back(std::move(lod));
    model->mins = {-half, -half, *std::min_element(terrain.heights.begin(),
                                                   terrain.heights.end())};
    model->maxs = {half, half, *std::max_element(terrain.heights.begin(),
                                                 terrain.heights.end())};
    return LoadModel(std::move(model), error);
}

bool ModelViewer::LoadFile(const std::string& path,
                           const std::string& entry, std::string& error) {
    std::filesystem::path p(path);
    std::string ext = p.extension().string();
    for (char& c : ext) c = char(std::tolower(uint8_t(c)));
    if (ext == ".nepack") {
        assets::Pack pack;
        if (!pack.OpenFile(path, error)) return false;
        if (!entry.empty()) {
            if (auto model = pack.LoadModel(entry, error))
                return LoadModel(model, error);
            assets::TerrainCookData terrain;
            std::string err2;
            if (pack.LoadTerrain(entry, terrain, err2))
                return LoadTerrain(terrain, error);
            if (auto map = pack.LoadMap(entry, err2))
                return LoadMap(*map, error);
            return false; // error from LoadModel stands
        }
        for (const assets::PackEntryInfo& e : pack.Entries()) {
            std::string err;
            if (e.type == assets::PackEntryType::Model) {
                if (auto model = pack.LoadModel(e.name, err))
                    return LoadModel(model, error);
            } else if (e.type == assets::PackEntryType::Map) {
                if (auto map = pack.LoadMap(e.name, err))
                    return LoadMap(*map, error);
            } else if (e.type == assets::PackEntryType::Terrain) {
                assets::TerrainCookData terrain;
                if (pack.LoadTerrain(e.name, terrain, err))
                    return LoadTerrain(terrain, error);
            }
        }
        error = "pack has no model/map/terrain entry: " + path;
        return false;
    }
    if (ext == ".ff") {
        std::ifstream in(p, std::ios::binary | std::ios::ate);
        if (!in) { error = "cannot open " + path; return false; }
        platform::FileData file;
        file.bytes.resize(size_t(in.tellg()));
        in.seekg(0);
        in.read(reinterpret_cast<char*>(file.bytes.data()),
                std::streamsize(file.bytes.size()));
        assets::ff::Zone zone;
        if (!zone.Open(file, assets::ff::DefaultInflate(), error))
            return false;
        if (!entry.empty()) {
            auto model = assets::DecodeXModelByName(zone, entry, error);
            return model && LoadModel(model, error);
        }
        assets::ZoneStrings strings(zone);
        for (const assets::ff::ZoneAsset& asset : zone.Assets()) {
            if (asset.type != assets::ff::AssetType::XModel) continue;
            std::string err;
            if (auto model =
                    assets::DecodeXModel(zone, asset, strings, err))
                return LoadModel(model, error);
            error = err;
        }
        if (error.empty()) error = "fastfile has no xmodel: " + path;
        return false;
    }
    // Source formats go through the cooker into a throwaway pack,
    // so the viewer sees exactly what the game would load.
    assets::PackBuilder builder;
    assets::CookOptions options;
    options.terrain.resolution = 129;
    assets::CookReport report;
    if (!assets::CookFile(path, options, builder, report, error))
        return false;
    assets::Pack pack;
    if (!pack.Open(builder.Build(), error)) return false;
    for (const assets::PackEntryInfo& e : pack.Entries()) {
        std::string err;
        if (e.type == assets::PackEntryType::Model) {
            if (auto model = pack.LoadModel(e.name, err))
                return LoadModel(model, error);
        } else if (e.type == assets::PackEntryType::Map) {
            if (auto map = pack.LoadMap(e.name, err))
                return LoadMap(*map, error);
        } else if (e.type == assets::PackEntryType::Terrain) {
            assets::TerrainCookData terrain;
            if (pack.LoadTerrain(e.name, terrain, err))
                return LoadTerrain(terrain, error);
        }
    }
    error = "no viewable geometry in " + path;
    return false;
}

ViewerStats ModelViewer::Stats() const {
    ViewerStats stats;
    if (!m_model) return stats;
    stats.name = m_model->name;
    stats.vertices = m_model->vertices.size();
    stats.triangles = m_model->indices.size() / 3;
    stats.bones = m_model->bones.size();
    stats.bounds = {ToVec3(m_model->mins), ToVec3(m_model->maxs)};
    stats.radius = m_model->radius;
    stats.drawnTriangles = m_drawnTriangles;
    if (!m_model->lods.empty()) {
        stats.surfaces = m_model->lods[0].surfaces.size();
        for (const assets::Surface& s : m_model->lods[0].surfaces)
            stats.materialNames.push_back(s.materialName);
    }
    return stats;
}

void ModelViewer::Frame() {
    if (!m_model) return;
    m_distance = std::max(0.01f, m_model->radius * 2.6f);
}
void ModelViewer::Orbit(float deltaYawDeg, float deltaPitchDeg) {
    m_yaw += deltaYawDeg;
    m_pitch = std::max(-85.0f, std::min(85.0f, m_pitch + deltaPitchDeg));
}
void ModelViewer::Zoom(float factor) {
    if (factor > 0)
        m_distance = std::max(0.001f, m_distance / factor);
}
void ModelViewer::SetOrbit(float yawDeg, float pitchDeg, float distance) {
    m_yaw = yawDeg;
    m_pitch = std::max(-85.0f, std::min(85.0f, pitchDeg));
    if (distance > 0) m_distance = distance;
}

RgbaImage ModelViewer::Render(const ViewerOptions& options) {
    RgbaImage img;
    img.width = std::max(1u, options.width);
    img.height = std::max(1u, options.height);
    img.pixels.resize(size_t(img.width) * img.height * 4);
    // Vertical gradient backdrop.
    for (uint32_t y = 0; y < img.height; ++y) {
        float t = float(y) / float(img.height);
        uint8_t r = uint8_t(24 + 30 * (1 - t));
        uint8_t g = uint8_t(28 + 34 * (1 - t));
        uint8_t b = uint8_t(38 + 44 * (1 - t));
        for (uint32_t x = 0; x < img.width; ++x) {
            uint8_t* px = img.Texel(x, y);
            px[0] = r; px[1] = g; px[2] = b; px[3] = 255;
        }
    }
    m_drawnTriangles = 0;
    if (!m_model) return img;

    Vec3 center = (ToVec3(m_model->mins) + ToVec3(m_model->maxs)) * 0.5f;
    float yaw = m_yaw * 3.14159265f / 180.0f;
    float pitch = m_pitch * 3.14159265f / 180.0f;
    Vec3 eye = center + Vec3{std::cos(pitch) * std::cos(yaw),
                             std::cos(pitch) * std::sin(yaw),
                             std::sin(pitch)} *
                            m_distance;
    Vec3 forward = (center - eye).Normalized();
    Vec3 right = forward.Cross(Vec3{0, 0, 1});
    if (right.Length() < 1e-6f) right = {1, 0, 0};
    right = right.Normalized();
    Vec3 up = right.Cross(forward);
    float focal = float(img.height) * 0.5f /
                  std::tan(options.fovDeg * 0.5f * 3.14159265f / 180.0f);
    float nearZ = std::max(0.001f, m_distance * 0.01f);
    std::vector<float> zbuffer(size_t(img.width) * img.height, 1e30f);

    auto toCam = [&](Vec3 world) {
        Vec3 d = world - eye;
        return CamVert{{d.Dot(right), d.Dot(up), d.Dot(forward)}, world};
    };
    auto project = [&](const CamVert& v, float& sx, float& sy) {
        sx = img.width * 0.5f + v.cam.x / v.cam.z * focal;
        sy = img.height * 0.5f - v.cam.y / v.cam.z * focal;
    };
    auto putPixel = [&](int x, int y, float depth, uint8_t r, uint8_t g,
                        uint8_t b) {
        if (x < 0 || y < 0 || x >= int(img.width) || y >= int(img.height))
            return;
        size_t i = size_t(y) * img.width + x;
        if (depth >= zbuffer[i]) return;
        zbuffer[i] = depth;
        uint8_t* px = &img.pixels[i * 4];
        px[0] = r; px[1] = g; px[2] = b; px[3] = 255;
    };
    auto drawLine = [&](Vec3 a, Vec3 b, uint8_t r, uint8_t g, uint8_t bl) {
        CamVert ca = toCam(a), cb = toCam(b);
        if (ca.cam.z < nearZ || cb.cam.z < nearZ) return;
        float ax, ay, bx, by;
        project(ca, ax, ay);
        project(cb, bx, by);
        int steps = int(std::max(std::fabs(bx - ax), std::fabs(by - ay))) + 1;
        steps = std::min(steps, 4096);
        for (int i = 0; i <= steps; ++i) {
            float t = steps ? float(i) / steps : 0;
            float depth = ca.cam.z + (cb.cam.z - ca.cam.z) * t;
            putPixel(int(std::lround(ax + (bx - ax) * t)),
                     int(std::lround(ay + (by - ay) * t)), depth, r, g, bl);
        }
    };

    if (options.showGrid) {
        float extent = std::max(1.0f, m_model->radius * 1.6f);
        float step = extent / 8.0f;
        float gz = m_model->mins.z;
        for (int i = -8; i <= 8; ++i) {
            uint8_t shade = i == 0 ? 110 : 70;
            drawLine(center + Vec3{-extent, i * step, gz - center.z},
                     center + Vec3{extent, i * step, gz - center.z},
                     shade, shade, shade);
            drawLine(center + Vec3{i * step, -extent, gz - center.z},
                     center + Vec3{i * step, extent, gz - center.z},
                     shade, shade, shade);
        }
    }

    int lodIndex = std::max(0, std::min(options.lod,
                                         int(m_model->lods.size()) - 1));
    const assets::Lod* lod =
        m_model->lods.empty() ? nullptr : &m_model->lods[lodIndex];
    Vec3 lightDir = Vec3{-0.45f, -0.55f, 0.75f}.Normalized();

    auto drawTriangle = [&](const CamVert v[3], const float rgb[3],
                            bool wireOnly) {
        // Clip against the near plane (Sutherland-Hodgman, one plane).
        CamVert poly[4];
        int n = 0;
        for (int i = 0; i < 3; ++i) {
            const CamVert& a = v[i];
            const CamVert& b = v[(i + 1) % 3];
            bool aIn = a.cam.z >= nearZ, bIn = b.cam.z >= nearZ;
            if (aIn) poly[n++] = a;
            if (aIn != bIn) {
                float t = (nearZ - a.cam.z) / (b.cam.z - a.cam.z);
                CamVert c;
                c.cam = a.cam + (b.cam - a.cam) * t;
                c.world = a.world + (b.world - a.world) * t;
                poly[n++] = c;
            }
        }
        if (n < 3) return;
        Vec3 normal = (v[1].world - v[0].world)
                          .Cross(v[2].world - v[0].world)
                          .Normalized();
        float diffuse = std::max(0.0f, normal.Dot(lightDir));
        float shade = 0.30f + 0.70f * diffuse;
        uint8_t cr = uint8_t(std::min(255.0f, rgb[0] * shade * 255));
        uint8_t cg = uint8_t(std::min(255.0f, rgb[1] * shade * 255));
        uint8_t cb = uint8_t(std::min(255.0f, rgb[2] * shade * 255));
        for (int f = 1; f + 1 < n; ++f) {
            const CamVert tri[3] = {poly[0], poly[f], poly[f + 1]};
            ++m_drawnTriangles;
            if (wireOnly) continue;
            float sx[3], sy[3];
            for (int i = 0; i < 3; ++i) project(tri[i], sx[i], sy[i]);
            float area = (sx[1] - sx[0]) * (sy[2] - sy[0]) -
                         (sy[1] - sy[0]) * (sx[2] - sx[0]);
            if (std::fabs(area) < 1e-6f) continue;
            int minX = std::max(0, int(std::floor(
                                       std::min({sx[0], sx[1], sx[2]}))));
            int maxX = std::min(int(img.width) - 1,
                                int(std::ceil(std::max({sx[0], sx[1], sx[2]}))));
            int minY = std::max(0, int(std::floor(
                                       std::min({sy[0], sy[1], sy[2]}))));
            int maxY = std::min(int(img.height) - 1,
                                int(std::ceil(std::max({sy[0], sy[1], sy[2]}))));
            for (int y = minY; y <= maxY; ++y)
                for (int x = minX; x <= maxX; ++x) {
                    float px = x + 0.5f, py = y + 0.5f;
                    float w0 = ((sx[1] - px) * (sy[2] - py) -
                                (sy[1] - py) * (sx[2] - px)) / area;
                    float w1 = ((sx[2] - px) * (sy[0] - py) -
                                (sy[2] - py) * (sx[0] - px)) / area;
                    float w2 = 1.0f - w0 - w1;
                    if (w0 < 0 || w1 < 0 || w2 < 0) continue;
                    float invZ = w0 / tri[0].cam.z + w1 / tri[1].cam.z +
                                 w2 / tri[2].cam.z;
                    putPixel(x, y, 1.0f / invZ, cr, cg, cb);
                }
        }
        if (options.wireframe || wireOnly)
            for (int i = 0; i < n; ++i)
                drawLine(poly[i].world, poly[(i + 1) % n].world, 20, 20, 24);
    };

    auto drawRange = [&](uint32_t firstIndex, uint32_t indexCount,
                         const std::string& material) {
        float rgb[3];
        SurfaceColor(material, rgb);
        for (uint32_t i = firstIndex; i + 2 < firstIndex + indexCount;
             i += 3) {
            if (i + 2 >= m_model->indices.size()) break;
            CamVert tri[3];
            bool bad = false;
            for (int k = 0; k < 3; ++k) {
                uint32_t vi = m_model->indices[i + k];
                if (vi >= m_model->vertices.size()) { bad = true; break; }
                tri[k] = toCam(ToVec3(m_model->vertices[vi].pos));
            }
            if (!bad) drawTriangle(tri, rgb, false);
        }
    };
    if (lod && !lod->surfaces.empty()) {
        for (size_t s = 0; s < lod->surfaces.size(); ++s) {
            if (options.surfaceFilter >= 0 &&
                int(s) != options.surfaceFilter)
                continue;
            drawRange(lod->surfaces[s].firstIndex,
                      lod->surfaces[s].indexCount,
                      lod->surfaces[s].materialName);
        }
    } else {
        drawRange(0, uint32_t(m_model->indices.size()), m_model->name);
    }

    if (options.showBones && !m_model->bones.empty()) {
        // World bind positions via the parent chain (bind rotation
        // applied to child offsets).
        struct Xform { Vec3 pos; assets::Quat rot; };
        std::vector<Xform> world(m_model->bones.size());
        auto rotate = [](assets::Quat q, Vec3 v) {
            Vec3 u{q.x, q.y, q.z};
            Vec3 t = u.Cross(v) * 2.0f;
            return v + t * q.w + u.Cross(t);
        };
        auto mul = [](assets::Quat a, assets::Quat b) {
            return assets::Quat{
                a.w * b.x + a.x * b.w + a.y * b.z - a.z * b.y,
                a.w * b.y - a.x * b.z + a.y * b.w + a.z * b.x,
                a.w * b.z + a.x * b.y - a.y * b.x + a.z * b.w,
                a.w * b.w - a.x * b.x - a.y * b.y - a.z * b.z};
        };
        for (size_t i = 0; i < m_model->bones.size(); ++i) {
            const assets::Bone& bone = m_model->bones[i];
            Vec3 local = ToVec3(bone.bindPos);
            if (bone.parent >= 0 && bone.parent < int(i)) {
                world[i].pos = world[bone.parent].pos +
                               rotate(world[bone.parent].rot, local);
                world[i].rot = mul(world[bone.parent].rot, bone.bindRot);
            } else {
                world[i].pos = local;
                world[i].rot = bone.bindRot;
            }
        }
        for (size_t i = 0; i < m_model->bones.size(); ++i) {
            int parent = m_model->bones[i].parent;
            if (parent >= 0 && parent < int(world.size()))
                drawLine(world[parent].pos, world[i].pos, 255, 220, 60);
        }
    }
    return img;
}

bool WriteImageFile(const RgbaImage& image, const std::string& path,
                    std::string& error) {
    if (!image.Valid()) { error = "invalid image"; return false; }
    std::filesystem::path p(path);
    std::string ext = p.extension().string();
    for (char& c : ext) c = char(std::tolower(uint8_t(c)));
    std::ofstream out(p, std::ios::binary | std::ios::trunc);
    if (!out) { error = "cannot write " + path; return false; }
    if (ext == ".bmp") {
        uint32_t rowBytes = (image.width * 3 + 3) & ~3u;
        uint32_t dataSize = rowBytes * image.height;
        uint8_t header[54] = {};
        header[0] = 'B'; header[1] = 'M';
        auto put32 = [&](int off, uint32_t v) {
            std::memcpy(header + off, &v, 4);
        };
        auto put16 = [&](int off, uint16_t v) {
            std::memcpy(header + off, &v, 2);
        };
        put32(2, 54 + dataSize);
        put32(10, 54);
        put32(14, 40);
        put32(18, image.width);
        put32(22, image.height); // bottom-up
        put16(26, 1);
        put16(28, 24);
        put32(34, dataSize);
        out.write(reinterpret_cast<const char*>(header), 54);
        std::vector<uint8_t> row(rowBytes, 0);
        for (int y = int(image.height) - 1; y >= 0; --y) {
            for (uint32_t x = 0; x < image.width; ++x) {
                const uint8_t* px = image.Texel(x, uint32_t(y));
                row[x * 3 + 0] = px[2];
                row[x * 3 + 1] = px[1];
                row[x * 3 + 2] = px[0];
            }
            out.write(reinterpret_cast<const char*>(row.data()), rowBytes);
        }
    } else {
        char header[64];
        std::snprintf(header, sizeof(header), "P6\n%u %u\n255\n",
                      image.width, image.height);
        out << header;
        for (size_t i = 0; i < size_t(image.width) * image.height; ++i)
            out.write(reinterpret_cast<const char*>(&image.pixels[i * 4]),
                      3);
    }
    if (!out) { error = "write failed: " + path; return false; }
    return true;
}

bool WantsModelViewer(int argc, char** argv) {
    for (int i = 1; i < argc; ++i)
        if (std::strcmp(argv[i], "--viewer") == 0 ||
            std::strcmp(argv[i], "--model") == 0)
            return true;
    return false;
}

int RunModelViewerCli(int argc, char** argv) {
    std::string path, entry, out = "viewer.ppm";
    ViewerOptions options;
    float yaw = -35, pitch = 18, distance = 0;
    bool yawSet = false, pitchSet = false;
    int frames = 1;
    for (int i = 1; i < argc; ++i) {
        std::string arg = argv[i];
        auto next = [&](const char* what) -> std::string {
            if (i + 1 >= argc) {
                std::fprintf(stderr, "viewer: %s needs a value\n", what);
                return {};
            }
            return argv[++i];
        };
        if (arg == "--viewer" || arg == "--model") path = next("--viewer");
        else if (arg == "--entry") entry = next("--entry");
        else if (arg == "--out") out = next("--out");
        else if (arg == "--frames") frames = std::atoi(next("--frames").c_str());
        else if (arg == "--yaw") { yaw = std::atof(next("--yaw").c_str()); yawSet = true; }
        else if (arg == "--pitch") { pitch = std::atof(next("--pitch").c_str()); pitchSet = true; }
        else if (arg == "--dist") distance = std::atof(next("--dist").c_str());
        else if (arg == "--width") options.width = uint32_t(std::atoi(next("--width").c_str()));
        else if (arg == "--height") options.height = uint32_t(std::atoi(next("--height").c_str()));
        else if (arg == "--lod") options.lod = std::atoi(next("--lod").c_str());
        else if (arg == "--surface") options.surfaceFilter = std::atoi(next("--surface").c_str());
        else if (arg == "--wireframe") options.wireframe = true;
        else if (arg == "--bones") options.showBones = true;
        else if (arg == "--no-grid") options.showGrid = false;
        else if (!arg.empty() && arg[0] != '-' && path.empty()) path = arg;
        else {
            std::fprintf(stderr, "viewer: unknown argument %s\n", arg.c_str());
            return 2;
        }
    }
    if (path.empty()) {
        std::fprintf(stderr,
                     "usage: NewEngine --viewer <asset.obj|.map|.terrain|"
                     ".nepack|.ff> [--entry name] [--out frame.ppm] "
                     "[--frames N] [--yaw d] [--pitch d] [--dist m] "
                     "[--wireframe] [--bones] [--lod n]\n");
        return 2;
    }
    ModelViewer viewer;
    std::string error;
    if (!viewer.LoadFile(path, entry, error)) {
        std::fprintf(stderr, "viewer: %s\n", error.c_str());
        return 1;
    }
    viewer.SetOrbit(yawSet ? yaw : viewer.YawDeg(),
                    pitchSet ? pitch : viewer.PitchDeg(), distance);
    ViewerStats stats = viewer.Stats();
    std::printf("%s: %zu verts, %zu tris, %zu surfaces, %zu bones\n",
                stats.name.c_str(), stats.vertices, stats.triangles,
                stats.surfaces, stats.bones);
    std::printf("bounds (%.2f %.2f %.2f)..(%.2f %.2f %.2f) radius %.2f\n",
                stats.bounds.mins.x, stats.bounds.mins.y, stats.bounds.mins.z,
                stats.bounds.maxs.x, stats.bounds.maxs.y, stats.bounds.maxs.z,
                stats.radius);
    for (size_t i = 0; i < stats.materialNames.size(); ++i)
        std::printf("  surface %zu: %s\n", i, stats.materialNames[i].c_str());
    frames = std::max(1, frames);
    for (int frame = 0; frame < frames; ++frame) {
        if (frames > 1)
            viewer.Orbit(360.0f / frames, 0);
        RgbaImage image = viewer.Render(options);
        std::string frameOut = out;
        if (frames > 1) {
            std::filesystem::path p(out);
            char suffix[16];
            std::snprintf(suffix, sizeof(suffix), "_%03d", frame);
            frameOut = (p.parent_path() /
                        (p.stem().string() + suffix + p.extension().string()))
                           .string();
        }
        if (!WriteImageFile(image, frameOut, error)) {
            std::fprintf(stderr, "viewer: %s\n", error.c_str());
            return 1;
        }
        std::printf("wrote %s (%ux%u, %zu tris drawn)\n", frameOut.c_str(),
                    image.width, image.height, viewer.Stats().drawnTriangles);
    }
    return 0;
}

} // namespace ne::app
