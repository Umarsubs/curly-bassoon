// obj_import.cpp - see obj_import.h.
#include "obj_import.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <map>
#include <sstream>
#include <tuple>

namespace ne::assets {
namespace {

Vec3 Convert(Vec3 v, bool yUp) {
    return yUp ? Vec3{v.x, -v.z, v.y} : v;
}

} // namespace

std::shared_ptr<ModelData> ParseObjText(const std::string& name,
                                        const std::string& text, bool yUp,
                                        std::string& error) {
    std::vector<Vec3> positions, normals;
    std::vector<Vec2> uvs;
    auto model = std::make_shared<ModelData>();
    model->name = name;
    Lod lod;
    lod.distance = 0;
    std::string material = "default";
    Surface* surface = nullptr;
    std::map<std::tuple<int, int, int>, uint32_t> dedupe;
    bool anyNormals = false;

    auto ensureSurface = [&]() -> Surface& {
        if (!surface || surface->materialName != material) {
            Surface s;
            s.materialName = material;
            s.firstIndex = uint32_t(model->indices.size());
            lod.surfaces.push_back(std::move(s));
            surface = &lod.surfaces.back();
        }
        return *surface;
    };
    auto resolve = [](int idx, size_t count) -> int {
        if (idx > 0) return idx - 1;
        if (idx < 0) return int(count) + idx;
        return -1;
    };

    std::istringstream in(text);
    std::string line;
    int lineNo = 0;
    while (std::getline(in, line)) {
        ++lineNo;
        std::istringstream ls(line);
        std::string tag;
        if (!(ls >> tag) || tag[0] == '#') continue;
        if (tag == "v") {
            Vec3 v;
            if (!(ls >> v.x >> v.y >> v.z)) {
                error = "bad vertex at line " + std::to_string(lineNo);
                return nullptr;
            }
            positions.push_back(Convert(v, yUp));
        } else if (tag == "vn") {
            Vec3 n;
            if (!(ls >> n.x >> n.y >> n.z)) {
                error = "bad normal at line " + std::to_string(lineNo);
                return nullptr;
            }
            normals.push_back(Convert(n, yUp));
        } else if (tag == "vt") {
            Vec2 uv;
            if (!(ls >> uv.x >> uv.y)) {
                error = "bad uv at line " + std::to_string(lineNo);
                return nullptr;
            }
            uvs.push_back(uv);
        } else if (tag == "usemtl" || tag == "o" || tag == "g") {
            std::string m;
            if (ls >> m) material = m;
            surface = nullptr; // next face opens a surface
        } else if (tag == "f") {
            std::vector<uint32_t> face;
            std::string token;
            while (ls >> token) {
                int vi = 0, ti = 0, ni = 0;
                // v, v/vt, v//vn, v/vt/vn
                size_t s1 = token.find('/');
                vi = std::atoi(token.c_str());
                if (s1 != std::string::npos) {
                    size_t s2 = token.find('/', s1 + 1);
                    if (s2 == std::string::npos) {
                        ti = std::atoi(token.c_str() + s1 + 1);
                    } else {
                        if (s2 > s1 + 1)
                            ti = std::atoi(token.c_str() + s1 + 1);
                        ni = std::atoi(token.c_str() + s2 + 1);
                    }
                }
                int v = resolve(vi, positions.size());
                int t = ti ? resolve(ti, uvs.size()) : -1;
                int n = ni ? resolve(ni, normals.size()) : -1;
                if (v < 0 || v >= int(positions.size())) {
                    error = "face index out of range at line " +
                            std::to_string(lineNo);
                    return nullptr;
                }
                auto key = std::make_tuple(v, t, n);
                auto it = dedupe.find(key);
                uint32_t index;
                if (it != dedupe.end()) {
                    index = it->second;
                } else {
                    Vertex vert;
                    vert.pos = positions[v];
                    if (t >= 0 && t < int(uvs.size())) vert.uv = uvs[t];
                    if (n >= 0 && n < int(normals.size())) {
                        vert.normal = normals[n];
                        anyNormals = true;
                    }
                    vert.tangent = {1, 0, 0};
                    index = uint32_t(model->vertices.size());
                    model->vertices.push_back(vert);
                    dedupe[key] = index;
                }
                face.push_back(index);
            }
            if (face.size() < 3) {
                error = "degenerate face at line " + std::to_string(lineNo);
                return nullptr;
            }
            ensureSurface();
            for (size_t i = 1; i + 1 < face.size(); ++i) {
                model->indices.push_back(face[0]);
                model->indices.push_back(face[i]);
                model->indices.push_back(face[i + 1]);
            }
        }
        // mtllib / s / l / p etc: ignored.
    }
    if (model->vertices.empty() || model->indices.empty()) {
        error = "obj has no faces: " + name;
        return nullptr;
    }
    // Close surfaces: index counts from firstIndex spans; drop
    // surfaces that never received a face.
    std::vector<Surface> kept;
    for (size_t i = 0; i < lod.surfaces.size(); ++i) {
        Surface s = lod.surfaces[i];
        uint32_t end = (i + 1 < lod.surfaces.size())
                           ? lod.surfaces[i + 1].firstIndex
                           : uint32_t(model->indices.size());
        s.indexCount = end - s.firstIndex;
        s.firstVertex = 0;
        s.vertexCount = uint32_t(model->vertices.size());
        if (s.indexCount > 0) kept.push_back(std::move(s));
    }
    lod.surfaces = std::move(kept);
    model->lods.push_back(std::move(lod));

    if (!anyNormals) {
        // Smooth area-weighted normals.
        for (size_t i = 0; i + 2 < model->indices.size(); i += 3) {
            Vertex& a = model->vertices[model->indices[i]];
            Vertex& b = model->vertices[model->indices[i + 1]];
            Vertex& c = model->vertices[model->indices[i + 2]];
            Vec3 ab{b.pos.x - a.pos.x, b.pos.y - a.pos.y, b.pos.z - a.pos.z};
            Vec3 ac{c.pos.x - a.pos.x, c.pos.y - a.pos.y, c.pos.z - a.pos.z};
            Vec3 n{ab.y * ac.z - ab.z * ac.y, ab.z * ac.x - ab.x * ac.z,
                   ab.x * ac.y - ab.y * ac.x};
            for (Vertex* v : {&a, &b, &c}) {
                v->normal.x += n.x;
                v->normal.y += n.y;
                v->normal.z += n.z;
            }
        }
        for (Vertex& v : model->vertices) {
            float len = std::sqrt(v.normal.x * v.normal.x +
                                  v.normal.y * v.normal.y +
                                  v.normal.z * v.normal.z);
            if (len > 1e-9f) {
                v.normal.x /= len;
                v.normal.y /= len;
                v.normal.z /= len;
            } else {
                v.normal = {0, 0, 1};
            }
        }
    }
    model->mins = model->maxs = model->vertices[0].pos;
    for (const Vertex& v : model->vertices) {
        model->mins.x = std::min(model->mins.x, v.pos.x);
        model->mins.y = std::min(model->mins.y, v.pos.y);
        model->mins.z = std::min(model->mins.z, v.pos.z);
        model->maxs.x = std::max(model->maxs.x, v.pos.x);
        model->maxs.y = std::max(model->maxs.y, v.pos.y);
        model->maxs.z = std::max(model->maxs.z, v.pos.z);
    }
    Vec3 d{model->maxs.x - model->mins.x, model->maxs.y - model->mins.y,
           model->maxs.z - model->mins.z};
    model->radius = 0.5f * std::sqrt(d.x * d.x + d.y * d.y + d.z * d.z);
    return model;
}

// --- TGA ---------------------------------------------------------------------
bool DecodeTga(const uint8_t* data, size_t size, RgbaImage& out,
               std::string& error) {
    if (size < 18) { error = "truncated tga header"; return false; }
    uint8_t idLen = data[0], colorMapType = data[1], imageType = data[2];
    uint16_t cmapStart = uint16_t(data[3] | (data[4] << 8));
    uint16_t cmapLen = uint16_t(data[5] | (data[6] << 8));
    uint8_t cmapDepth = data[7];
    uint16_t width = uint16_t(data[12] | (data[13] << 8));
    uint16_t height = uint16_t(data[14] | (data[15] << 8));
    uint8_t bpp = data[16];
    uint8_t descriptor = data[17];
    bool rle = imageType >= 9;
    int baseType = rle ? imageType - 8 : imageType;
    if (width == 0 || height == 0 ||
        (baseType != 1 && baseType != 2 && baseType != 3)) {
        error = "unsupported tga type " + std::to_string(imageType);
        return false;
    }
    size_t pos = 18 + idLen;
    const uint8_t* cmap = nullptr;
    size_t cmapBytes = 0;
    if (colorMapType) {
        cmapBytes = size_t(cmapLen) * ((cmapDepth + 7) / 8);
        if (pos + cmapBytes > size) {
            error = "truncated tga colour map";
            return false;
        }
        cmap = data + pos;
        pos += cmapBytes;
    }
    int srcBytes = (bpp + 7) / 8;
    if (srcBytes < 1 || srcBytes > 4) {
        error = "unsupported tga depth " + std::to_string(bpp);
        return false;
    }
    out.width = width;
    out.height = height;
    out.pixels.assign(size_t(width) * height * 4, 0);
    size_t total = size_t(width) * height;
    size_t written = 0;
    auto readPixel = [&](const uint8_t* p, uint8_t rgba[4]) {
        if (baseType == 1 && cmap) { // colour-mapped index
            uint32_t index = srcBytes == 1 ? p[0]
                             : srcBytes == 2 ? uint32_t(p[0] | (p[1] << 8))
                                             : 0;
            index = index >= cmapStart ? index - cmapStart : 0;
            if (index >= cmapLen) index = cmapLen ? cmapLen - 1 : 0;
            const uint8_t* c = cmap + index * ((cmapDepth + 7) / 8);
            if (cmapDepth == 32) {
                rgba[0] = c[2]; rgba[1] = c[1]; rgba[2] = c[0]; rgba[3] = c[3];
            } else if (cmapDepth == 24) {
                rgba[0] = c[2]; rgba[1] = c[1]; rgba[2] = c[0]; rgba[3] = 255;
            } else { // 15/16-bit BGR555
                uint16_t v = uint16_t(c[0] | (c[1] << 8));
                rgba[0] = uint8_t(((v >> 10) & 31) * 255 / 31);
                rgba[1] = uint8_t(((v >> 5) & 31) * 255 / 31);
                rgba[2] = uint8_t((v & 31) * 255 / 31);
                rgba[3] = (v & 0x8000) ? 255 : 0;
            }
        } else if (baseType == 3 || bpp == 8) {
            rgba[0] = rgba[1] = rgba[2] = p[0];
            rgba[3] = 255;
        } else if (bpp == 32) {
            rgba[0] = p[2]; rgba[1] = p[1]; rgba[2] = p[0]; rgba[3] = p[3];
        } else if (bpp == 24) {
            rgba[0] = p[2]; rgba[1] = p[1]; rgba[2] = p[0]; rgba[3] = 255;
        } else { // 15/16
            uint16_t v = uint16_t(p[0] | (p[1] << 8));
            rgba[0] = uint8_t(((v >> 10) & 31) * 255 / 31);
            rgba[1] = uint8_t(((v >> 5) & 31) * 255 / 31);
            rgba[2] = uint8_t((v & 31) * 255 / 31);
            rgba[3] = (v & 0x8000) ? 255 : 0;
        }
    };
    auto putPixel = [&](const uint8_t rgba[4]) {
        // File order is bottom-up unless descriptor bit 5; bit 4 =
        // right-to-left. Normalise to top-down, left-to-right.
        size_t i = written++;
        uint32_t x = uint32_t(i % width), y = uint32_t(i / width);
        if (!(descriptor & 0x20)) y = height - 1 - y;
        if (descriptor & 0x10) x = width - 1 - x;
        std::memcpy(out.Texel(x, y), rgba, 4);
    };
    while (written < total) {
        if (rle) {
            if (pos >= size) { error = "truncated tga rle"; return false; }
            uint8_t header = data[pos++];
            int count = (header & 0x7F) + 1;
            if (header & 0x80) {
                if (pos + srcBytes > size) {
                    error = "truncated tga rle packet";
                    return false;
                }
                uint8_t rgba[4];
                readPixel(data + pos, rgba);
                pos += srcBytes;
                for (int i = 0; i < count && written < total; ++i)
                    putPixel(rgba);
            } else {
                for (int i = 0; i < count && written < total; ++i) {
                    if (pos + srcBytes > size) {
                        error = "truncated tga rle packet";
                        return false;
                    }
                    uint8_t rgba[4];
                    readPixel(data + pos, rgba);
                    pos += srcBytes;
                    putPixel(rgba);
                }
            }
        } else {
            if (pos + srcBytes > size) {
                error = "truncated tga pixels";
                return false;
            }
            uint8_t rgba[4];
            readPixel(data + pos, rgba);
            pos += srcBytes;
            putPixel(rgba);
        }
    }
    return true;
}

// --- PPM ---------------------------------------------------------------------
bool DecodePpm(const uint8_t* data, size_t size, RgbaImage& out,
               std::string& error) {
    std::string text(reinterpret_cast<const char*>(data),
                     std::min(size, size_t(4096)));
    if (size < 2 || data[0] != 'P' || (data[1] != '6' && data[1] != '3')) {
        error = "not a ppm (P6/P3)";
        return false;
    }
    bool binary = data[1] == '6';
    size_t pos = 2;
    auto nextInt = [&](long& value) -> bool {
        while (pos < size) {
            char c = char(data[pos]);
            if (c == '#') {
                while (pos < size && data[pos] != '\n') ++pos;
            } else if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
                ++pos;
            } else break;
        }
        if (pos >= size || data[pos] < '0' || data[pos] > '9') return false;
        value = 0;
        while (pos < size && data[pos] >= '0' && data[pos] <= '9')
            value = value * 10 + (data[pos++] - '0');
        return true;
    };
    long w, h, maxval;
    if (!nextInt(w) || !nextInt(h) || !nextInt(maxval) || w <= 0 || h <= 0 ||
        maxval <= 0 || maxval > 65535) {
        error = "bad ppm header";
        return false;
    }
    out.width = uint32_t(w);
    out.height = uint32_t(h);
    out.pixels.assign(size_t(w) * h * 4, 255);
    auto scale = [&](long v) {
        return uint8_t(std::max(0L, std::min(255L, v * 255 / maxval)));
    };
    if (binary) {
        ++pos; // single whitespace after maxval
        int bytesPer = maxval > 255 ? 2 : 1;
        if (pos + size_t(w) * h * 3 * bytesPer > size) {
            error = "truncated ppm pixels";
            return false;
        }
        for (size_t i = 0; i < size_t(w) * h; ++i)
            for (int c = 0; c < 3; ++c) {
                long v = bytesPer == 1
                             ? data[pos]
                             : (long(data[pos]) << 8) | data[pos + 1];
                pos += bytesPer;
                out.pixels[i * 4 + c] = scale(v);
            }
    } else {
        for (size_t i = 0; i < size_t(w) * h; ++i)
            for (int c = 0; c < 3; ++c) {
                long v;
                if (!nextInt(v)) {
                    error = "truncated ppm pixels";
                    return false;
                }
                out.pixels[i * 4 + c] = scale(v);
            }
    }
    return true;
}

bool DecodeSourceImage(const std::string& extension, const uint8_t* data,
                       size_t size, RgbaImage& out, std::string& error) {
    if (extension == ".tga") return DecodeTga(data, size, out, error);
    if (extension == ".ppm") return DecodePpm(data, size, out, error);
    error = "no source image decoder for " + extension;
    return false;
}

} // namespace ne::assets
