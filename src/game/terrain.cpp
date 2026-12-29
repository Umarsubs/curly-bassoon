// terrain.cpp - see terrain.h.
#include "terrain.h"

#include "../app/map_app.h" // MapSurfaceMesh / LoadedMap conversion
#include "../scene/mesh_lod.h" // decimation + tile split for LODs

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <map>

namespace ne::game {
namespace {

// splitmix64: small, deterministic across platforms (no rand()).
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
};

uint32_t Hash2(int x, int y, uint32_t seed) {
    uint32_t h = seed + uint32_t(x) * 0x8DA6B343u + uint32_t(y) * 0xD8163841u;
    h ^= h >> 13;
    h *= 0x165667B1u;
    h ^= h >> 16;
    return h;
}
float Lattice(int x, int y, uint32_t seed) {
    return float(Hash2(x, y, seed) >> 8) / float(1u << 24); // [0,1)
}
// Smooth value noise at (x,y) in lattice units.
float ValueNoise(float x, float y, uint32_t seed) {
    int ix = int(std::floor(x)), iy = int(std::floor(y));
    float fx = x - float(ix), fy = y - float(iy);
    float sx = fx * fx * (3.0f - 2.0f * fx);
    float sy = fy * fy * (3.0f - 2.0f * fy);
    float a = Lattice(ix, iy, seed), b = Lattice(ix + 1, iy, seed);
    float c = Lattice(ix, iy + 1, seed), d = Lattice(ix + 1, iy + 1, seed);
    return Lerp(Lerp(a, b, sx), Lerp(c, d, sx), sy);
}
// fBm in [0,1]-ish (amplitude-normalised), ridged variant folded in.
float Fbm(float x, float y, uint32_t seed, int octaves, float ridgeMix) {
    float sum = 0.0f, amp = 0.5f, norm = 0.0f;
    float fx = x, fy = y;
    for (int o = 0; o < octaves; ++o) {
        float n = ValueNoise(fx, fy, seed + uint32_t(o) * 1013u);
        float ridged = 1.0f - std::fabs(2.0f * n - 1.0f);
        sum += amp * Lerp(n, ridged * ridged, ridgeMix);
        norm += amp;
        fx *= 2.03f;
        fy *= 2.03f;
        amp *= 0.5f;
    }
    return norm > 0.0f ? sum / norm : 0.5f;
}

Color MixColor(Color a, Color b, float t) {
    return {Lerp(a.r, b.r, t), Lerp(a.g, b.g, t), Lerp(a.b, b.b, t),
            Lerp(a.a, b.a, t)};
}
void ExpandBounds(Bounds& b, Vec3 p, bool& first) {
    if (first) {
        b.mins = b.maxs = p;
        first = false;
        return;
    }
    b.mins.x = std::min(b.mins.x, p.x);
    b.mins.y = std::min(b.mins.y, p.y);
    b.mins.z = std::min(b.mins.z, p.z);
    b.maxs.x = std::max(b.maxs.x, p.x);
    b.maxs.y = std::max(b.maxs.y, p.y);
    b.maxs.z = std::max(b.maxs.z, p.z);
}
bool SetError(std::string* error, const std::string& msg) {
    if (error) *error = msg;
    Log(LogLevel::Warning, "terrain: %s", msg.c_str());
    return false;
}

} // namespace

// ---- Terrain: generation / loading -------------------------------------------

std::shared_ptr<Terrain> Terrain::Create(const TerrainParams& params) {
    auto t = std::make_shared<Terrain>();
    if (!t->Generate(params)) return nullptr;
    return t;
}

bool Terrain::Generate(const TerrainParams& params) {
    params_ = params;
    // Biome set without a palette (direct TerrainParams use):
    // adopt the biome palette instead of temperate colours.
    // Preset-built params already carry their palette.
    if (params_.biome != BiomeKind::Temperate) {
        const TerrainPalette temperate = TemperatePalette();
        const TerrainPalette& pal = params_.palette;
        if (pal.ground.r == temperate.ground.r &&
            pal.ground.g == temperate.ground.g &&
            pal.snowLineFraction == temperate.snowLineFraction &&
            pal.beachHeight == temperate.beachHeight)
            params_.palette = PaletteForBiome(params_.biome);
    }
    params_.resolution = std::clamp(params.resolution, 2, 4097);
    params_.sizeMeters = std::max(params.sizeMeters, 1.0f);
    resolution_ = params_.resolution;
    size_ = params_.sizeMeters;
    heights_.assign((size_t)resolution_ * resolution_, params_.waterLevel);

    const float half = size_ * 0.5f;
    // Hill wavelength in metres, not per-map: a 400 m map samples
    // half as many noise cells as the 800 m reference, so slopes
    // stay comparable instead of doubling on small maps.
    const float features =
        std::max(params_.noiseFeatures * size_ / 800.0f, 0.5f);
    const int octaves = std::clamp(params_.octaves, 1, 10);
    for (int iy = 0; iy < resolution_; ++iy) {
        for (int ix = 0; ix < resolution_; ++ix) {
            float x = -half + size_ * float(ix) / float(resolution_ - 1);
            float y = -half + size_ * float(iy) / float(resolution_ - 1);
            // Noise coords: `features` cells across the map, offset
            // so seed 0 still samples away from the lattice origin.
            float nx = (x / size_ + 0.5f) * features + 17.31f;
            float ny = (y / size_ + 0.5f) * features + 9.17f;
            float n = Fbm(nx, ny, params_.seed, octaves,
                          Clamp(params_.ridgeMix, 0.0f, 1.0f));
            // Contrast-stretch the fBm (its raw distribution is a
            // narrow bell around 0.5, which would cap peaks far
            // below maxHeight and flood the lowlands), then an
            // elevation curve: broad lowlands, rarer peaks.
            float stretched = Clamp((n - 0.24f) / 0.50f, 0.0f, 1.0f);
            float elev = std::pow(stretched,
                                  Clamp(params_.elevationPower, 0.4f, 4.0f));
            // Island falloff: 1 inside falloffStart radius, easing
            // to 0 at the corners so edges sink below water.
            float r = std::sqrt(x * x + y * y) / half; // 0..1.41
            float fall = 1.0f - Smoothstep(params_.falloffStart, 1.05f,
                                           std::pow(r, std::max(
                                               params_.falloffPower, 0.1f) *
                                               0.5f + 0.5f));
            float h = params_.waterLevel - params_.seaFloorDepth +
                      (params_.maxHeight + params_.seaFloorDepth) *
                          elev * fall * 1.05f;
            // Desert dunes: anisotropic ridges across the wind,
            // strongest on the low/mid ground (mesas keep their
            // shape), fading at the shore so beaches stay smooth.
            // Crest phase wobbles with a coarse noise so dune
            // lines bend instead of reading as corduroy.
            if (params_.duneAmplitude > 0.01f && h > params_.waterLevel) {
                const float dir = DegToRad(params_.duneDirectionDeg);
                const float along = x * std::cos(dir) + y * std::sin(dir);
                const float across = -x * std::sin(dir) + y * std::cos(dir);
                const float wobble =
                    (ValueNoise(across / 140.0f + 4.2f, 7.7f,
                                params_.seed ^ 0xD0E5u) - 0.5f) * 26.0f;
                const float phase =
                    (along + wobble) / std::max(params_.duneWavelength, 8.0f) *
                    2.0f * kPi;
                const float crest = std::pow(
                    0.5f + 0.5f * std::sin(phase), 1.6f);
                const float rel = h - params_.waterLevel;
                const float mask =
                    Smoothstep(0.8f, 5.0f, rel) *
                    (1.0f - Smoothstep(params_.maxHeight * 0.55f,
                                       params_.maxHeight * 0.9f, rel)) *
                    fall;
                h += params_.duneAmplitude * (crest - 0.38f) * mask;
            }
            // Guarantee the rim is sea floor even where noise peaks.
            if (r > 0.98f)
                h = std::min(h, params_.waterLevel -
                                    params_.seaFloorDepth *
                                        Smoothstep(0.98f, 1.3f, r));
            heights_[(size_t)iy * resolution_ + ix] = h;
        }
    }
    if (params_.centrePlateauRadius > 0.0f) {
        float target = std::max(HeightAt(0.0f, 0.0f),
                                params_.waterLevel + 1.5f);
        FlattenDisc(0.0f, 0.0f, params_.centrePlateauRadius, target,
                    std::max(6.0f, params_.centrePlateauRadius * 0.4f));
    }
    RecomputeDerived();
    TerrainStats st = Stats();
    Log(LogLevel::Info,
        "terrain: generated %s seed %u size %.0f res %d land %.0f%% "
        "height %.1f..%.1f maxSlope %.0f deg",
        BiomeConfigName(params_.biome), params_.seed, size_,
        resolution_, st.landFraction * 100.0f,
        st.minHeight, st.maxHeight, st.maxSlopeDeg);
    return true;
}

bool Terrain::SetHeights(std::vector<float> heights, float sizeMeters,
                         float waterLevel) {
    size_t n = heights.size();
    int res = int(std::sqrt(double(n)) + 0.5);
    if (res < 2 || (size_t)res * (size_t)res != n || sizeMeters <= 0.0f)
        return SetError(nullptr, "SetHeights: need square grid + size");
    heights_ = std::move(heights);
    resolution_ = res;
    size_ = sizeMeters;
    params_.sizeMeters = sizeMeters;
    params_.resolution = res;
    params_.waterLevel = waterLevel;
    RecomputeDerived();
    return true;
}

bool Terrain::LoadRawFloatFile(const std::string& path, float sizeMeters,
                               int resolution, float heightScale,
                               float heightOffset, std::string* error) {
    if (resolution < 2 || sizeMeters <= 0.0f)
        return SetError(error, "raw heightmap: bad size/resolution");
    std::ifstream in(path, std::ios::binary);
    if (!in) return SetError(error, "raw heightmap: cannot open " + path);
    std::vector<float> raw((size_t)resolution * resolution);
    in.read(reinterpret_cast<char*>(raw.data()),
            std::streamsize(raw.size() * sizeof(float)));
    if (size_t(in.gcount()) != raw.size() * sizeof(float))
        return SetError(error, "raw heightmap: short file " + path);
    for (float& h : raw) h = h * heightScale + heightOffset;
    params_.waterLevel = heightOffset; // caller overrides via SetHeights
    if (!SetHeights(std::move(raw), sizeMeters, heightOffset))
        return SetError(error, "raw heightmap: bad grid");
    Log(LogLevel::Info, "terrain: loaded raw heightmap %s (%dx%d)",
        path.c_str(), resolution, resolution);
    return true;
}

bool Terrain::LoadPgmFile(const std::string& path,
                          const TerrainParams& params, std::string* error) {
    std::ifstream in(path, std::ios::binary);
    if (!in) return SetError(error, "pgm: cannot open " + path);
    std::string magic;
    in >> magic;
    if (magic != "P5" && magic != "P2")
        return SetError(error, "pgm: not P5/P2: " + path);
    auto nextInt = [&](int& out) {
        std::string tok;
        while (in >> tok) {
            if (!tok.empty() && tok[0] == '#') { // comment to EOL
                std::string rest;
                std::getline(in, rest);
                continue;
            }
            out = std::atoi(tok.c_str());
            return true;
        }
        return false;
    };
    int w = 0, hgt = 0, maxval = 0;
    if (!nextInt(w) || !nextInt(hgt) || !nextInt(maxval) || w < 2 ||
        hgt < 2 || maxval < 1 || maxval > 65535)
        return SetError(error, "pgm: bad header " + path);
    if (w != hgt)
        return SetError(error, "pgm: heightmap must be square");
    std::vector<float> heights((size_t)w * hgt);
    const float lo = params.waterLevel - params.seaFloorDepth;
    const float hi = params.waterLevel + params.maxHeight;
    auto store = [&](int ix, int iy, int v) {
        // Image row 0 = +Y (north); grid row 0 = -Y.
        heights[(size_t)(hgt - 1 - iy) * w + ix] =
            Lerp(lo, hi, float(v) / float(maxval));
    };
    if (magic == "P2") {
        for (int iy = 0; iy < hgt; ++iy)
            for (int ix = 0; ix < w; ++ix) {
                int v = 0;
                if (!nextInt(v))
                    return SetError(error, "pgm: short ascii data");
                store(ix, iy, std::clamp(v, 0, maxval));
            }
    } else {
        in.get(); // single whitespace after maxval
        const int bytes = maxval > 255 ? 2 : 1;
        std::vector<unsigned char> buf((size_t)w * hgt * bytes);
        in.read(reinterpret_cast<char*>(buf.data()),
                std::streamsize(buf.size()));
        if (size_t(in.gcount()) != buf.size())
            return SetError(error, "pgm: short binary data");
        for (int iy = 0; iy < hgt; ++iy)
            for (int ix = 0; ix < w; ++ix) {
                size_t i = ((size_t)iy * w + ix) * bytes;
                int v = bytes == 1 ? buf[i] : (buf[i] << 8) | buf[i + 1];
                store(ix, iy, std::clamp(v, 0, maxval));
            }
    }
    params_ = params;
    if (!SetHeights(std::move(heights), params.sizeMeters,
                    params.waterLevel))
        return SetError(error, "pgm: bad grid");
    params_ = params; // SetHeights overwrote size/res/water only
    Log(LogLevel::Info, "terrain: loaded pgm heightmap %s (%dx%d)",
        path.c_str(), w, hgt);
    return true;
}

bool Terrain::SaveRawFloatFile(const std::string& path,
                               std::string* error) const {
    std::ofstream out(path, std::ios::binary);
    if (!out) return SetError(error, "raw heightmap: cannot write " + path);
    out.write(reinterpret_cast<const char*>(heights_.data()),
              std::streamsize(heights_.size() * sizeof(float)));
    if (!out) return SetError(error, "raw heightmap: write failed " + path);
    return true;
}

void Terrain::RecomputeDerived() {
    minHeight_ = maxHeight_ = heights_.empty() ? 0.0f : heights_[0];
    for (float h : heights_) {
        minHeight_ = std::min(minHeight_, h);
        maxHeight_ = std::max(maxHeight_, h);
    }
    maxGradient_ = 0.0f;
    const float cell = cellSize();
    for (int iy = 0; iy < resolution_; ++iy)
        for (int ix = 0; ix < resolution_; ++ix) {
            float gx = (SampleGrid(ix + 1, iy) - SampleGrid(ix - 1, iy)) /
                       (2.0f * cell);
            float gy = (SampleGrid(ix, iy + 1) - SampleGrid(ix, iy - 1)) /
                       (2.0f * cell);
            maxGradient_ = std::max(maxGradient_,
                                    std::sqrt(gx * gx + gy * gy));
        }
    maxGradient_ = std::max(maxGradient_, 0.05f);
}

TerrainStats Terrain::Stats() const {
    TerrainStats st;
    st.minHeight = minHeight_;
    st.maxHeight = maxHeight_;
    if (heights_.empty()) return st;
    size_t land = 0;
    double landSum = 0.0;
    for (float h : heights_)
        if (h > params_.waterLevel) {
            ++land;
            landSum += h - params_.waterLevel;
        }
    st.landFraction = float(land) / float(heights_.size());
    st.meanLandHeight =
        land ? float(landSum / double(land)) : 0.0f;
    st.maxSlopeDeg = RadToDeg(std::atan(maxGradient_));
    return st;
}

// ---- Terrain: sampling ---------------------------------------------------------

float Terrain::HeightAt(float x, float y) const {
    if (!valid()) return params_.waterLevel;
    float half = size_ * 0.5f;
    float gx = Clamp((x + half) / size_, 0.0f, 1.0f) * float(resolution_ - 1);
    float gy = Clamp((y + half) / size_, 0.0f, 1.0f) * float(resolution_ - 1);
    int ix = std::min(int(gx), resolution_ - 2);
    int iy = std::min(int(gy), resolution_ - 2);
    float fx = gx - float(ix), fy = gy - float(iy);
    float a = SampleGrid(ix, iy), b = SampleGrid(ix + 1, iy);
    float c = SampleGrid(ix, iy + 1), d = SampleGrid(ix + 1, iy + 1);
    return Lerp(Lerp(a, b, fx), Lerp(c, d, fx), fy);
}

Vec2 Terrain::GradientAt(float x, float y) const {
    // Central difference over one cell: matches the bilinear surface
    // closely and stays smooth across cell borders for normals.
    float e = std::max(cellSize(), 0.05f);
    return {(HeightAt(x + e, y) - HeightAt(x - e, y)) / (2.0f * e),
            (HeightAt(x, y + e) - HeightAt(x, y - e)) / (2.0f * e)};
}

Vec3 Terrain::NormalAt(float x, float y) const {
    Vec2 g = GradientAt(x, y);
    return Vec3{-g.x, -g.y, 1.0f}.Normalized();
}

Bounds Terrain::HeightfieldBounds() const {
    float half = size_ * 0.5f;
    return {{-half, -half, minHeight_}, {half, half, maxHeight_}};
}

bool Terrain::RaycastHeightfield(const physics::Ray& ray,
                                 physics::Hit& out) const {
    if (!valid()) return false;
    Vec3 dir = ray.dir.Normalized();
    if (dir.Length() < 0.5f || ray.maxDist <= 0.0f) return false;
    // Clip to field bounds (slab test, as in the generic march).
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
    Vec3 start = ray.origin + dir * t0;
    if (start.z - HeightAt(start.x, start.y) < -1e-4f)
        return false; // starts under the ground

    const float half = size_ * 0.5f;
    const float cell = cellSize();
    const int cells = resolution_ - 1;
    auto gridX = [&](float x) { return (x + half) / cell; };
    auto gridY = [&](float y) { return (y + half) / cell; };
    int ix = std::clamp(int(std::floor(gridX(start.x))), 0, cells - 1);
    int iy = std::clamp(int(std::floor(gridY(start.y))), 0, cells - 1);
    const int stepX = dir.x > 0 ? 1 : -1;
    const int stepY = dir.y > 0 ? 1 : -1;
    const float tDeltaX =
        std::fabs(dir.x) > 1e-8f ? cell / std::fabs(dir.x) : 1e30f;
    const float tDeltaY =
        std::fabs(dir.y) > 1e-8f ? cell / std::fabs(dir.y) : 1e30f;
    auto firstBoundary = [&](float g, int i, int step, float delta) {
        if (delta >= 1e29f) return 1e30f;
        float frac = step > 0 ? (float(i + 1) - g) : (g - float(i));
        return t0 + std::max(frac, 0.0f) * delta;
    };
    float tMaxX = firstBoundary(gridX(start.x), ix, stepX, tDeltaX);
    float tMaxY = firstBoundary(gridY(start.y), iy, stepY, tDeltaY);

    float tCur = t0;
    for (int iter = 0; iter < 4 * cells + 8 && tCur <= t1; ++iter) {
        float tNext = std::min({tMaxX, tMaxY, t1});
        // Bilinear patch of cell (ix,iy): h = a + b u + c v + d u v,
        // u/v fractional grid coords along the ray segment.
        float h00 = SampleGrid(ix, iy), h10 = SampleGrid(ix + 1, iy);
        float h01 = SampleGrid(ix, iy + 1), h11 = SampleGrid(ix + 1, iy + 1);
        float A = h00, B = h10 - h00, C = h01 - h00;
        float D = h11 - h10 - h01 + h00;
        Vec3 p0 = ray.origin + dir * tCur;
        float u0 = gridX(p0.x) - float(ix);
        float v0 = gridY(p0.y) - float(iy);
        float du = dir.x / cell, dv = dir.y / cell;
        // f(s) = z(s) - h(u(s),v(s)), s in [0, tNext-tCur]: quadratic.
        float qa = -D * du * dv;
        float qb = dir.z - (B * du + C * dv + D * (u0 * dv + v0 * du));
        float qc = p0.z - (A + B * u0 + C * v0 + D * u0 * v0);
        float segLen = tNext - tCur;
        float bestS = -1.0f;
        auto consider = [&](float sRoot) {
            if (sRoot < -1e-6f || sRoot > segLen + 1e-6f) return;
            sRoot = Clamp(sRoot, 0.0f, segLen);
            // Crossing into the ground, not grazing along it:
            // derivative negative, or clearly below just after.
            float deriv = 2.0f * qa * sRoot + qb;
            float after = qa * (sRoot + 0.01f) * (sRoot + 0.01f) +
                          qb * (sRoot + 0.01f) + qc;
            if (deriv < -1e-5f || after < -1e-4f)
                if (bestS < 0.0f || sRoot < bestS) bestS = sRoot;
        };
        if (std::fabs(qa) < 1e-9f) {
            if (std::fabs(qb) > 1e-9f) consider(-qc / qb);
        } else {
            float disc = qb * qb - 4.0f * qa * qc;
            if (disc >= 0.0f) {
                float sq = std::sqrt(disc);
                consider((-qb - sq) / (2.0f * qa));
                consider((-qb + sq) / (2.0f * qa));
            }
        }
        if (bestS >= 0.0f) {
            float th = tCur + bestS;
            out.hit = true;
            out.dist = th;
            out.point = ray.origin + dir * th;
            out.normal = NormalAt(out.point.x, out.point.y);
            out.surface = SurfaceAt(out.point.x, out.point.y);
            out.entity = 0;
            return true;
        }
        if (tNext >= t1) break;
        if (tMaxX < tMaxY) {
            ix += stepX;
            tCur = tMaxX;
            tMaxX += tDeltaX;
        } else {
            iy += stepY;
            tCur = tMaxY;
            tMaxY += tDeltaY;
        }
        if (ix < 0 || iy < 0 || ix >= cells || iy >= cells) break;
    }
    return false;
}

physics::Hit Terrain::RaycastTerrain(Vec3 origin, Vec3 dir,
                                     float maxDist) const {
    physics::Hit hit;
    hit.dist = maxDist;
    RaycastHeightfield({origin, dir, maxDist}, hit);
    return hit;
}

void Terrain::FlattenDisc(float cx, float cy, float radius,
                          float targetHeight, float blendWidth) {
    if (!valid() || radius <= 0.0f) return;
    float half = size_ * 0.5f;
    float blend = std::max(blendWidth, cellSize());
    for (int iy = 0; iy < resolution_; ++iy)
        for (int ix = 0; ix < resolution_; ++ix) {
            float x = -half + size_ * float(ix) / float(resolution_ - 1);
            float y = -half + size_ * float(iy) / float(resolution_ - 1);
            float d = std::sqrt((x - cx) * (x - cx) + (y - cy) * (y - cy));
            if (d > radius + blend) continue;
            float t = 1.0f - Smoothstep(radius, radius + blend, d);
            float& h = heights_[(size_t)iy * resolution_ + ix];
            h = Lerp(h, targetHeight, t);
        }
    RecomputeDerived();
}

void Terrain::FlattenSegment(Vec3 a, Vec3 b, float halfWidth,
                             float blendWidth) {
    if (!valid() || halfWidth <= 0.0f) return;
    const float half = size_ * 0.5f;
    const float blend = std::max(blendWidth, cellSize());
    const float reach = halfWidth + blend;
    auto toIndex = [&](float v) {
        return int(std::floor((v + half) / size_ *
                              float(resolution_ - 1)));
    };
    const int ix0 = std::clamp(toIndex(std::min(a.x, b.x) - reach), 0,
                               resolution_ - 1);
    const int ix1 = std::clamp(toIndex(std::max(a.x, b.x) + reach) + 1,
                               0, resolution_ - 1);
    const int iy0 = std::clamp(toIndex(std::min(a.y, b.y) - reach), 0,
                               resolution_ - 1);
    const int iy1 = std::clamp(toIndex(std::max(a.y, b.y) + reach) + 1,
                               0, resolution_ - 1);
    const Vec3 ab{b.x - a.x, b.y - a.y, 0.0f};
    const float len2 = ab.x * ab.x + ab.y * ab.y;
    for (int iy = iy0; iy <= iy1; ++iy)
        for (int ix = ix0; ix <= ix1; ++ix) {
            float x = -half + size_ * float(ix) / float(resolution_ - 1);
            float y = -half + size_ * float(iy) / float(resolution_ - 1);
            float t = len2 > 1e-6f
                          ? Clamp(((x - a.x) * ab.x + (y - a.y) * ab.y) /
                                      len2,
                                  0.0f, 1.0f)
                          : 0.0f;
            float px = a.x + ab.x * t, py = a.y + ab.y * t;
            float d = std::sqrt((x - px) * (x - px) +
                                (y - py) * (y - py));
            if (d > reach) continue;
            float w = 1.0f - Smoothstep(halfWidth, reach, d);
            float target = Lerp(a.z, b.z, t);
            float& h = heights_[(size_t)iy * resolution_ + ix];
            h = Lerp(h, target, w);
        }
    RecomputeDerived();
}

bool Terrain::InstallInWorld(physics::World& world,
                             float maxWalkSlopeDeg) const {
    try {
        world.SetHeightfield(shared_from_this(), maxWalkSlopeDeg);
        return true;
    } catch (const std::bad_weak_ptr&) {
        Log(LogLevel::Warning,
            "terrain: InstallInWorld needs shared ownership "
            "(Terrain::Create); heightfield not installed");
        return false;
    }
}

// ---- colour / material classification -------------------------------------------
// Palette + thresholds come from TerrainParams (game/biome.h):
// temperate = green island, snow = white fields to the shore,
// desert = sand/dirt/sandstone with bleached summits. Bucket
// names are biome-independent; colours and SurfaceAt are not.

namespace {
float SnowLine(const Terrain& t) {
    return t.waterLevel() +
           std::max(t.params().maxHeight, 1.0f) *
               t.params().palette.snowLineFraction;
}
float TreeLine(const Terrain& t) {
    // Pines/broadleaf thin out above here. On the snow map the
    // snow line is near the shore, so the tree line is its own
    // fraction of the peak instead of tracking the snow.
    const TerrainPalette& p = t.params().palette;
    if (t.params().biome == BiomeKind::Snow)
        return t.waterLevel() + std::max(t.params().maxHeight, 1.0f) *
                                    (0.25f + 0.45f * p.treeLineFraction);
    return SnowLine(t) * p.treeLineFraction + 4.0f;
}
} // namespace

Color Terrain::ColorAt(float x, float y) const {
    const TerrainPalette& p = params_.palette;
    float h = HeightAt(x, y);
    float slope = SlopeAt(x, y); // tan(angle)
    float rel = h - params_.waterLevel;
    Color c;
    if (rel < 0.0f) {
        c = MixColor(p.seabed, p.deepBed,
                     Smoothstep(0.0f, params_.seaFloorDepth, -rel));
        c = MixColor(p.sand, c, Smoothstep(0.0f, -1.5f, rel));
    } else {
        // Ground with dry/wet (snow: scoured, desert: redder)
        // patches from a coarse noise mask.
        float patch = ValueNoise(x / 55.0f + 3.7f, y / 55.0f + 8.1f,
                                 params_.seed ^ 0x51AB3u);
        c = MixColor(p.ground, p.groundDry,
                     Smoothstep(0.45f, 0.8f, patch));
        c = MixColor(p.sand, c,
                     Smoothstep(p.beachHeight * 0.35f,
                                p.beachHeight * 1.8f, rel)); // beach
        c = MixColor(c, p.dirt,
                     Smoothstep(0.35f, 0.65f, slope) * 0.8f);
        float snowT = Smoothstep(SnowLine(*this),
                                 SnowLine(*this) + 6.0f, h);
        // Steep faces shed snow: cliffs stay rock-coloured.
        snowT *= 1.0f - Smoothstep(0.55f, 0.95f, slope);
        c = MixColor(c, p.snow, snowT);
        if (params_.biome == BiomeKind::Desert) {
            // Bleached summits instead of snow caps.
            float bleach = Smoothstep(params_.maxHeight * 0.72f,
                                      params_.maxHeight * 1.02f, rel) *
                           (1.0f - Smoothstep(0.6f, 1.0f, slope));
            c = MixColor(c, p.snow, bleach * 0.65f);
        }
    }
    // Steep = rock at any height (cliffs, shoreline bluffs).
    c = MixColor(c, p.rock, Smoothstep(0.65f, 1.15f, slope));
    return c;
}

const char* TerrainMaterialAt(const Terrain& terrain, float x, float y) {
    const TerrainPalette& p = terrain.params().palette;
    float h = terrain.HeightAt(x, y);
    float rel = h - terrain.waterLevel();
    float slope = terrain.SlopeAt(x, y);
    if (slope > 0.85f) return "terrain/rock";
    if (rel < -0.3f) return "terrain/seabed";
    if (rel < p.beachHeight) return "terrain/sand";
    if (h > SnowLine(terrain) + 2.0f && slope < 0.8f)
        return "terrain/snow";
    if (slope > 0.5f) return "terrain/dirt";
    return "terrain/grass";
}

Color TerrainMaterialColor(const std::string& materialName,
                           const TerrainPalette& p) {
    if (materialName == "terrain/sand") return p.sand;
    if (materialName == "terrain/grass") return p.ground;
    if (materialName == "terrain/dirt") return p.dirt;
    if (materialName == "terrain/rock") return p.rock;
    if (materialName == "terrain/snow") return p.snow;
    if (materialName == "terrain/seabed") return p.seabed;
    if (materialName == "terrain/water") return p.water;
    if (materialName == "props/trunk") return p.trunk;
    if (materialName == "props/canopy") return p.canopy;
    if (materialName == "props/pine") return p.pine;
    if (materialName == "props/rock") return p.propRock;
    if (materialName == "props/bush") return p.bush;
    if (materialName == "props/grass") return p.grassTuft;
    if (materialName == "props/cactus") return p.cactus;
    if (materialName == "props/deadwood") return p.deadwood;
    return {0.6f, 0.6f, 0.6f, 1};
}
Color TerrainMaterialColor(const std::string& materialName) {
    return TerrainMaterialColor(materialName, TemperatePalette());
}

physics::Surface Terrain::SurfaceAt(float x, float y) const {
    const char* m = TerrainMaterialAt(*this, x, y);
    if (std::strcmp(m, "terrain/rock") == 0)
        return physics::Surface::Concrete; // no Rock surface type
    if (std::strcmp(m, "terrain/snow") == 0 ||
        params_.biome == BiomeKind::Snow)
        return physics::Surface::Snow; // frozen shore included
    if (std::strcmp(m, "terrain/sand") == 0 ||
        std::strcmp(m, "terrain/seabed") == 0 ||
        params_.biome == BiomeKind::Desert)
        return physics::Surface::Sand; // desert ground is sand
    return physics::Surface::Dirt;
}

const char* PropTypeName(PropType type) {
    switch (type) {
        case PropType::Pine: return "pine";
        case PropType::Rock: return "rock";
        case PropType::Bush: return "bush";
        case PropType::Grass: return "grass";
        case PropType::Cactus: return "cactus";
        case PropType::DeadTree: return "deadtree";
        default: return "tree";
    }
}

// ---- preset -> generator mapping --------------------------------------------

TerrainParams TerrainParamsForPreset(const MapPreset& preset,
                                     uint32_t seedOverride) {
    TerrainParams tp;
    tp.seed = preset.EffectiveSeed(seedOverride);
    tp.sizeMeters = preset.sizeMeters;
    tp.maxHeight = preset.maxHeight;
    tp.seaFloorDepth = preset.seaFloorDepth;
    tp.noiseFeatures = preset.noiseFeatures;
    tp.octaves = preset.octaves;
    tp.falloffStart = preset.falloffStart;
    tp.falloffPower = preset.falloffPower;
    tp.ridgeMix = preset.ridgeMix;
    tp.centrePlateauRadius = preset.centrePlateauRadius;
    tp.biome = preset.biome;
    tp.palette = preset.Palette();
    tp.elevationPower = preset.elevationPower;
    tp.duneAmplitude = preset.duneAmplitude;
    tp.duneWavelength = preset.duneWavelength;
    return tp;
}

PropScatterParams PropScatterParamsForBiome(BiomeKind biome) {
    const PropProfile profile = PropProfileForBiome(biome);
    PropScatterParams params;
    params.biome = biome;
    params.palette = PaletteForBiome(biome);
    params.maxTrees = profile.maxTrees;
    params.maxPines = profile.maxPines;
    params.maxCacti = profile.maxCacti;
    params.maxDeadTrees = profile.maxDeadTrees;
    params.maxRocks = profile.maxRocks;
    params.maxBushes = profile.maxBushes;
    params.maxGrass = profile.maxGrass;
    params.spacing = profile.spacing;
    params.grassSpacing = profile.grassSpacing;
    params.forestNoiseScale = profile.forestNoiseScale;
    params.treeWeight = profile.treeWeight;
    params.pineWeight = profile.pineWeight;
    params.cactusWeight = profile.cactusWeight;
    params.deadTreeWeight = profile.deadTreeWeight;
    params.rockWeight = profile.rockWeight;
    params.bushWeight = profile.bushWeight;
    params.grassDensity = profile.grassDensity;
    return params;
}

MapPreviewStats ComputeMapPreviewStats(const MapPreset& preset,
                                       uint32_t seedOverride,
                                       int resolution) {
    MapPreviewStats stats;
    stats.authored = preset.authored;
    stats.seed = preset.EffectiveSeed(seedOverride);
    stats.sizeMeters = preset.sizeMeters;
    stats.recommendedPlayers = preset.recommendedPlayers;
    stats.estimatedTowns = EstimateTownCount(preset);
    if (preset.authored) return stats;
    TerrainParams tp = TerrainParamsForPreset(preset, seedOverride);
    tp.resolution = std::clamp(resolution, 17, 257);
    Terrain terrain;
    if (!terrain.Generate(tp)) return stats;
    const TerrainStats measured = terrain.Stats();
    stats.landFraction = measured.landFraction;
    stats.peakMeters =
        std::max(0.0f, measured.maxHeight - tp.waterLevel);
    stats.meanLandMeters = measured.meanLandHeight;
    stats.maxSlopeDeg = measured.maxSlopeDeg;
    // Prop estimate: profile caps scaled by how much of the
    // square is land (caps are tuned for a typical island) and
    // by map area vs the 800 m reference the caps assume.
    const float areaScale =
        (preset.sizeMeters / 800.0f) * (preset.sizeMeters / 800.0f);
    const float landScale =
        Clamp(measured.landFraction / 0.45f, 0.25f, 1.6f);
    stats.estimatedProps = int(preset.Props().TotalCap() *
                               areaScale * landScale + 0.5f);
    return stats;
}

// ---- meshes --------------------------------------------------------------------

namespace {

TerrainVertex MakeVertex(Vec3 pos, Vec3 normal, Color color, float uvScale) {
    TerrainVertex v;
    v.pos[0] = pos.x; v.pos[1] = pos.y; v.pos[2] = pos.z;
    Vec3 n = normal.Normalized();
    if (n.Length() < 0.5f) n = {0, 0, 1};
    v.normal[0] = n.x; v.normal[1] = n.y; v.normal[2] = n.z;
    v.uv[0] = pos.x / uvScale;
    v.uv[1] = pos.y / uvScale;
    // Tangent: surface direction of +X, for future normal maps.
    Vec3 t = Vec3{1, 0, 0} - n * n.x;
    t = t.Length() > 0.1f ? t.Normalized() : Vec3{0, 1, 0};
    v.tangent[0] = t.x; v.tangent[1] = t.y; v.tangent[2] = t.z;
    v.tangent[3] = 1.0f;
    v.color[0] = color.r; v.color[1] = color.g;
    v.color[2] = color.b; v.color[3] = color.a;
    return v;
}

void PushVertex(TerrainMesh& mesh, const TerrainVertex& v, bool& first) {
    mesh.vertices.push_back(v);
    ExpandBounds(mesh.bounds, {v.pos[0], v.pos[1], v.pos[2]}, first);
}

// Sample indices along one axis: start..end inclusive, stepping by
// lodStep but always landing exactly on end (chunk seams match).
std::vector<int> AxisSamples(int start, int end, int lodStep) {
    std::vector<int> out;
    for (int i = start; i < end; i += lodStep) out.push_back(i);
    out.push_back(end);
    return out;
}

TerrainVertex GridVertex(const Terrain& t, int ix, int iy) {
    float half = t.sizeMeters() * 0.5f;
    float x = -half + t.sizeMeters() * float(ix) / float(t.resolution() - 1);
    float y = -half + t.sizeMeters() * float(iy) / float(t.resolution() - 1);
    return MakeVertex({x, y, t.HeightAt(x, y)}, t.NormalAt(x, y),
                      t.ColorAt(x, y), 8.0f);
}

} // namespace

std::vector<TerrainMesh> BuildTerrainChunks(const Terrain& terrain,
                                            int chunkCells, int lodStep) {
    std::vector<TerrainMesh> out;
    if (!terrain.valid()) return out;
    const int cells = terrain.resolution() - 1;
    chunkCells = std::clamp(chunkCells, 1, cells);
    lodStep = std::clamp(lodStep, 1, cells);
    for (int cy = 0; cy < cells; cy += chunkCells) {
        for (int cx = 0; cx < cells; cx += chunkCells) {
            int x1 = std::min(cx + chunkCells, cells);
            int y1 = std::min(cy + chunkCells, cells);
            std::vector<int> xs = AxisSamples(cx, x1, lodStep);
            std::vector<int> ys = AxisSamples(cy, y1, lodStep);
            TerrainMesh mesh;
            mesh.materialName = "terrain/vertexcolor";
            mesh.color = TerrainMaterialColor("terrain/grass",
                                          terrain.params().palette);
            mesh.vertices.reserve(xs.size() * ys.size());
            bool first = true;
            for (int iy : ys)
                for (int ix : xs)
                    PushVertex(mesh, GridVertex(terrain, ix, iy), first);
            const uint32_t w = uint32_t(xs.size());
            for (uint32_t j = 0; j + 1 < ys.size(); ++j)
                for (uint32_t i = 0; i + 1 < w; ++i) {
                    uint32_t a = j * w + i, b = a + 1;
                    uint32_t c = a + w, d = c + 1;
                    // CCW from above (+Z normal side).
                    mesh.indices.insert(mesh.indices.end(),
                                        {a, b, c, b, d, c});
                }
            out.push_back(std::move(mesh));
        }
    }
    return out;
}

namespace {
// Material buckets over one grid region [x0,x1] x [y0,y1] (sample
// indices) at lodStep. Whole-map buckets and per-chunk LOD
// variants share this so classification/geometry match exactly.
std::vector<TerrainMesh> MaterialMeshesInRegion(const Terrain& terrain,
                                                int x0, int y0, int x1,
                                                int y1, int lodStep) {
    std::vector<TerrainMesh> out;
    if (!terrain.valid()) return out;
    const int cells = terrain.resolution() - 1;
    lodStep = std::clamp(lodStep, 1, cells);
    std::vector<int> xs = AxisSamples(x0, x1, lodStep);
    std::vector<int> ys = AxisSamples(y0, y1, lodStep);
    // Shared grid vertices; each bucket copies them and indexes the
    // triangles classified into it (duplication is one vertex grid
    // per bucket present, ~66k verts at full res - acceptable, and
    // it keeps every surface a plain indexed mesh).
    std::vector<TerrainVertex> grid;
    grid.reserve(xs.size() * ys.size());
    for (int iy : ys)
        for (int ix : xs) grid.push_back(GridVertex(terrain, ix, iy));
    const uint32_t w = uint32_t(xs.size());
    std::map<std::string, size_t> bucketIndex;
    // Per-bucket vertex remap (grid index -> bucket index, -1 =
    // unused) so buckets hold only vertices their triangles use,
    // not a full grid copy each.
    std::vector<std::vector<int32_t>> remaps;
    auto bucket = [&](const char* name) -> size_t {
        auto it = bucketIndex.find(name);
        if (it != bucketIndex.end()) return it->second;
        TerrainMesh mesh;
        mesh.materialName = name;
        mesh.color =
            TerrainMaterialColor(name, terrain.params().palette);
        bucketIndex[name] = out.size();
        out.push_back(std::move(mesh));
        remaps.emplace_back(grid.size(), -1);
        return out.size() - 1;
    };
    float half = terrain.sizeMeters() * 0.5f;
    for (uint32_t j = 0; j + 1 < ys.size(); ++j) {
        for (uint32_t i = 0; i + 1 < w; ++i) {
            uint32_t quad[4] = {j * w + i, j * w + i + 1,
                                (j + 1) * w + i, (j + 1) * w + i + 1};
            float cx = -half + terrain.sizeMeters() *
                                   float(xs[i] + xs[i + 1]) * 0.5f /
                                   float(terrain.resolution() - 1);
            float cy = -half + terrain.sizeMeters() *
                                   float(ys[j] + ys[j + 1]) * 0.5f /
                                   float(terrain.resolution() - 1);
            size_t bi = bucket(TerrainMaterialAt(terrain, cx, cy));
            TerrainMesh& mesh = out[bi];
            uint32_t local[4];
            for (int k = 0; k < 4; ++k) {
                int32_t& slot = remaps[bi][quad[k]];
                if (slot < 0) {
                    slot = int32_t(mesh.vertices.size());
                    bool first = mesh.vertices.empty();
                    PushVertex(mesh, grid[quad[k]], first);
                }
                local[k] = uint32_t(slot);
            }
            mesh.indices.insert(mesh.indices.end(),
                                {local[0], local[1], local[2],
                                 local[1], local[3], local[2]});
        }
    }
    // Buckets whose triangles never happened still hold a full grid
    // copy; drop empty ones. (All buckets created above have at
    // least one triangle by construction.)
    out.erase(std::remove_if(out.begin(), out.end(),
                             [](const TerrainMesh& m) {
                                 return m.indices.empty();
                             }),
              out.end());
    return out;
}
} // namespace

std::vector<TerrainMesh> BuildTerrainMaterialMeshes(const Terrain& terrain,
                                                    int lodStep) {
    if (!terrain.valid()) return {};
    const int cells = terrain.resolution() - 1;
    return MaterialMeshesInRegion(terrain, 0, 0, cells, cells, lodStep);
}

void BuildTerrainChunkMaterialLods(
    const Terrain& terrain, int chunkCells,
    std::vector<TerrainMesh>& bases,
    std::vector<TerrainSurfaceLods>& lods) {
    bases.clear();
    lods.clear();
    if (!terrain.valid()) return;
    const int cells = terrain.resolution() - 1;
    chunkCells = std::clamp(chunkCells, 1, cells);
    for (int cy = 0; cy < cells; cy += chunkCells) {
        for (int cx = 0; cx < cells; cx += chunkCells) {
            const int x1 = std::min(cx + chunkCells, cells);
            const int y1 = std::min(cy + chunkCells, cells);
            std::vector<TerrainMesh> base = MaterialMeshesInRegion(
                terrain, cx, cy, x1, y1, 1);
            // Coarser rebuilds of the same region, matched to the
            // base buckets by material name.
            std::vector<TerrainMesh> coarse[3];
            for (int lod = 1; lod <= 3; ++lod)
                coarse[lod - 1] = MaterialMeshesInRegion(
                    terrain, cx, cy, x1, y1, 1 << lod);
            for (TerrainMesh& mesh : base) {
                TerrainSurfaceLods set;
                for (int lod = 1; lod <= 3; ++lod) {
                    for (TerrainMesh& variant : coarse[lod - 1]) {
                        if (variant.materialName != mesh.materialName)
                            continue;
                        if (variant.TriangleCount() <
                            mesh.TriangleCount()) {
                            set.variants[lod - 1] = std::move(variant);
                            set.has[lod - 1] = true;
                        }
                        break;
                    }
                }
                bases.push_back(std::move(mesh));
                lods.push_back(std::move(set));
            }
        }
    }
}

namespace {
perf::LodCategory CategoryForMaterial(const std::string& name) {
    auto hasPrefix = [&](const char* prefix) {
        return name.rfind(prefix, 0) == 0;
    };
    if (hasPrefix("props/") || hasPrefix("prop/"))
        return perf::LodCategory::Prop;
    if (hasPrefix("terrain/") || hasPrefix("roads/"))
        return perf::LodCategory::Terrain;
    return perf::LodCategory::Building; // buildings/* and unknown
}
} // namespace

TerrainSurfaceLods BuildDecimatedSurfaceLods(const TerrainMesh& mesh) {
    TerrainSurfaceLods set;
    lod::LodSet<TerrainVertex> decimated = lod::BuildDecimatedLods(
        mesh.vertices, mesh.indices,
        CategoryForMaterial(mesh.materialName));
    for (int lod = 1; lod <= 3; ++lod) {
        if (!decimated.has[lod - 1]) continue;
        TerrainMesh& variant = set.variants[lod - 1];
        variant.materialName = mesh.materialName;
        variant.color = mesh.color;
        variant.vertices = std::move(decimated.variants[lod - 1].vertices);
        variant.indices = std::move(decimated.variants[lod - 1].indices);
        variant.bounds = decimated.variants[lod - 1].bounds;
        set.has[lod - 1] = true;
    }
    return set;
}

TerrainMesh BuildWaterMesh(const Terrain& terrain, float oversize) {
    TerrainMesh mesh;
    mesh.materialName = "terrain/water";
    mesh.color = TerrainMaterialColor("terrain/water",
                                      terrain.params().palette);
    float e = terrain.sizeMeters() * 0.5f * std::max(oversize, 1.0f);
    float z = terrain.waterLevel();
    bool first = true;
    const Vec3 corners[4] = {{-e, -e, z}, {e, -e, z}, {-e, e, z}, {e, e, z}};
    for (Vec3 p : corners)
        PushVertex(mesh, MakeVertex(p, {0, 0, 1}, mesh.color, 16.0f), first);
    mesh.indices = {0, 1, 2, 1, 3, 2}; // CCW from above
    return mesh;
}

app::MapSurfaceMesh ToMapSurfaceMesh(const TerrainMesh& mesh) {
    app::MapSurfaceMesh out;
    out.materialName = mesh.materialName;
    out.bounds = mesh.bounds;
    out.color = mesh.color;
    out.vertices.reserve(mesh.vertices.size());
    for (const TerrainVertex& v : mesh.vertices) {
        app::MapRenderVertex rv;
        std::memcpy(rv.pos, v.pos, sizeof(rv.pos));
        std::memcpy(rv.normal, v.normal, sizeof(rv.normal));
        std::memcpy(rv.uv, v.uv, sizeof(rv.uv));
        std::memcpy(rv.tangent, v.tangent, sizeof(rv.tangent));
        out.vertices.push_back(rv);
    }
    out.indices = mesh.indices;
    return out;
}

// ---- props: scatter --------------------------------------------------------------

std::vector<PropInstance> ScatterProps(const Terrain& terrain,
                                       const PropScatterParams& params) {
    std::vector<PropInstance> out;
    if (!terrain.valid()) return out;
    uint32_t seed = params.seed ? params.seed
                                : terrain.params().seed ^ 0x9E3779B9u;
    Rng rng(seed);
    const float half = terrain.sizeMeters() * 0.5f;
    const float water = terrain.waterLevel();
    const float treeLine = TreeLine(terrain);
    const float beach = terrain.params().palette.beachHeight;
    constexpr size_t kTypes = size_t(PropType::Count);
    int counts[kTypes] = {};
    const int caps[kTypes] = {params.maxTrees, params.maxPines,
                              params.maxRocks, params.maxBushes,
                              params.maxGrass, params.maxCacti,
                              params.maxDeadTrees};
    auto capped = [&](PropType t) {
        return counts[size_t(t)] >= caps[size_t(t)];
    };

    // Woody props + rocks on one jittered grid: one candidate per
    // cell guarantees spacing; the cluster mask groups forest
    // (temperate/snow) or oasis scrub (desert). Type pick is a
    // weighted draw over the biome profile (game/biome.h), with
    // per-type height/slope gates zeroing weights that don't fit
    // the spot - so cacti never stand in the snow (weight 0 and
    // gate), pines favour high cold ground, rocks favour slopes.
    const float spacing = std::max(params.spacing, 1.0f);
    const float forestScale = std::max(params.forestNoiseScale, 5.0f);
    for (float gy = -half + spacing * 0.5f; gy < half; gy += spacing) {
        for (float gx = -half + spacing * 0.5f; gx < half; gx += spacing) {
            float x = gx + rng.Range(-0.42f, 0.42f) * spacing;
            float y = gy + rng.Range(-0.42f, 0.42f) * spacing;
            float h = terrain.HeightAt(x, y);
            float rel = h - water;
            float slopeDeg = terrain.SlopeDegAt(x, y);
            if (rel < 0.35f) continue; // nothing stands in water/beach wash
            float forest = ValueNoise(x / forestScale + 11.3f,
                                      y / forestScale + 4.9f,
                                      seed ^ 0xF00D5u);
            const float cluster = Smoothstep(0.32f, 0.72f, forest);
            // Keep-rate: forest cells are dense, open ground is
            // sparse - except desert, where cacti/rocks dot the
            // open dunes too.
            float keep = 0.28f + 0.55f * cluster;
            if (params.biome == BiomeKind::Desert) keep += 0.22f;
            if (rng.Float01() > std::min(keep, 0.95f)) continue;

            struct Candidate { PropType type; float weight; };
            const bool highGround = h > treeLine - 16.0f;
            Candidate candidates[] = {
                {PropType::Tree,
                 (rel > beach && slopeDeg < 38.0f && h < treeLine)
                     ? params.treeWeight * (0.15f + cluster)
                     : 0.0f},
                {PropType::Pine,
                 (rel > beach * 0.8f && slopeDeg < 42.0f &&
                  h < treeLine + 6.0f)
                     ? params.pineWeight *
                           (0.25f + cluster) *
                           (highGround ? 1.6f : 0.8f)
                     : 0.0f},
                {PropType::Cactus,
                 (rel > beach * 0.7f && slopeDeg < 24.0f)
                     ? params.cactusWeight *
                           (0.55f + 0.45f * (1.0f - cluster))
                     : 0.0f},
                {PropType::DeadTree,
                 (rel > 0.8f && slopeDeg < 40.0f)
                     ? params.deadTreeWeight *
                           (0.5f + 0.5f * cluster) *
                           (highGround ? 1.5f : 1.0f)
                     : 0.0f},
                {PropType::Rock,
                 slopeDeg < 55.0f
                     ? params.rockWeight *
                           (slopeDeg > 18.0f ? 1.5f : 0.55f)
                     : 0.0f},
                {PropType::Bush,
                 (rel > 0.5f && slopeDeg < 35.0f)
                     ? params.bushWeight * (0.35f + 0.65f * cluster)
                     : 0.0f},
            };
            float totalWeight = 0.0f;
            for (const Candidate& c : candidates)
                if (!capped(c.type)) totalWeight += c.weight;
            if (totalWeight <= 0.0f) continue;
            float pick = rng.Float01() * totalWeight;
            PropType type = PropType::Rock;
            for (const Candidate& c : candidates) {
                if (capped(c.type) || c.weight <= 0.0f) continue;
                pick -= c.weight;
                if (pick <= 0.0f) { type = c.type; break; }
                type = c.type; // float tail: last weighted type
            }
            PropInstance p;
            p.type = type;
            p.yawDeg = rng.Range(0.0f, 360.0f);
            switch (type) {
                case PropType::Tree:
                    p.scale = rng.Range(0.8f, 1.35f);
                    p.radius = 0.30f * p.scale;
                    p.height = 6.5f * p.scale;
                    break;
                case PropType::Pine:
                    p.scale = rng.Range(0.85f, 1.4f);
                    p.radius = 0.26f * p.scale;
                    p.height = 8.5f * p.scale;
                    break;
                case PropType::Cactus:
                    p.scale = rng.Range(0.75f, 1.5f);
                    p.radius = 0.34f * p.scale;
                    p.height = 3.4f * p.scale;
                    break;
                case PropType::DeadTree:
                    p.scale = rng.Range(0.8f, 1.3f);
                    p.radius = 0.24f * p.scale;
                    p.height = 5.2f * p.scale;
                    break;
                case PropType::Rock:
                    p.scale = rng.Range(0.5f, 2.2f);
                    p.radius = 0.85f * p.scale;
                    p.height = 1.5f * p.scale;
                    break;
                case PropType::Bush:
                    p.scale = rng.Range(0.7f, 1.5f);
                    p.radius = 0.55f * p.scale;
                    p.height = 1.1f * p.scale;
                    break;
                case PropType::Grass:
                case PropType::Count:
                    break;
            }
            // Sink slightly so slopes don't leave a floating rim.
            p.position = {x, y, h - 0.12f * p.scale};
            out.push_back(p);
        }
    }

    // Grass/tufts on their own finer grid, denser in the cluster
    // mask and on gentle lowland; never in water, thins with
    // altitude (snow: pale tufts below the tree line; desert:
    // straw tufts in the scrub mask). Density from the profile.
    const float grassCeiling =
        water + std::max(terrain.params().maxHeight, 1.0f) * 0.78f;
    const float gSpacing = std::max(params.grassSpacing, 0.5f);
    for (float gy = -half + gSpacing * 0.5f; gy < half; gy += gSpacing) {
        for (float gx = -half + gSpacing * 0.5f; gx < half; gx += gSpacing) {
            float x = gx + rng.Range(-0.45f, 0.45f) * gSpacing;
            float y = gy + rng.Range(-0.45f, 0.45f) * gSpacing;
            float h = terrain.HeightAt(x, y);
            if (h - water < 0.25f || h > grassCeiling) continue;
            if (terrain.SlopeDegAt(x, y) > 38.0f) continue;
            float forest = ValueNoise(x / forestScale + 11.3f,
                                      y / forestScale + 4.9f,
                                      seed ^ 0xF00D5u);
            const float keep =
                (0.25f + 0.65f * forest) *
                Clamp(params.grassDensity, 0.0f, 2.0f);
            if (rng.Float01() > keep) continue;
            PropInstance p;
            p.type = PropType::Grass;
            p.yawDeg = rng.Range(0.0f, 360.0f);
            p.scale = rng.Range(0.7f, 1.4f);
            p.radius = 0.0f;
            p.height = 0.55f * p.scale;
            p.position = {x, y, h - 0.03f};
            out.push_back(p);
        }
    }

    // Apply caps after a deterministic shuffle: capping during the
    // grid walk would strip props from the last-scanned (north)
    // half of the island once a cap filled.
    for (size_t i = out.size(); i > 1; --i)
        std::swap(out[i - 1], out[size_t(rng.Int(int(i)))]);
    std::vector<PropInstance> kept;
    kept.reserve(out.size());
    for (const PropInstance& p : out) {
        if (capped(p.type)) continue;
        counts[size_t(p.type)]++;
        kept.push_back(p);
    }
    // Stable spatial order for collision-cap fairness + debugging.
    std::sort(kept.begin(), kept.end(),
              [](const PropInstance& a, const PropInstance& b) {
                  if (a.position.y != b.position.y)
                      return a.position.y < b.position.y;
                  return a.position.x < b.position.x;
              });
    return kept;
}

// ---- props: merged geometry ------------------------------------------------------

namespace {

// Per-material builder; vertices are world-space, tint per instance.
struct PropBuilder {
    TerrainPalette palette = TemperatePalette();
    std::map<std::string, TerrainMesh> meshes;
    std::map<std::string, bool> first;
    TerrainMesh& Of(const char* name) {
        auto it = meshes.find(name);
        if (it != meshes.end()) return it->second;
        TerrainMesh& m = meshes[name];
        m.materialName = name;
        m.color = TerrainMaterialColor(name, palette);
        first[name] = true;
        return m;
    }
    uint32_t Vert(const char* name, Vec3 pos, Vec3 normal, Color tint) {
        TerrainMesh& m = Of(name);
        Color c = m.color; // base colour, per-instance tint below
        c.r = Clamp(m.color.r * tint.r, 0.0f, 1.0f);
        c.g = Clamp(m.color.g * tint.g, 0.0f, 1.0f);
        c.b = Clamp(m.color.b * tint.b, 0.0f, 1.0f);
        c.a = m.color.a;
        PushVertex(m, MakeVertex(pos, normal, c, 2.0f), first[name]);
        return uint32_t(m.vertices.size() - 1);
    }
    void Tri(const char* name, uint32_t a, uint32_t b, uint32_t c) {
        TerrainMesh& m = Of(name);
        m.indices.insert(m.indices.end(), {a, b, c});
    }
    // Triangle from raw points, flat normal, CCW from outside.
    void TriPts(const char* name, Vec3 a, Vec3 b, Vec3 c, Color tint) {
        Vec3 n = (b - a).Cross(c - a).Normalized();
        uint32_t ia = Vert(name, a, n, tint);
        uint32_t ib = Vert(name, b, n, tint);
        uint32_t ic = Vert(name, c, n, tint);
        Tri(name, ia, ib, ic);
    }
};

// Local-to-world for one prop: yaw about Z, uniform scale, base pos.
struct PropXform {
    Vec3 origin;
    float c, s, scale;
    PropXform(const PropInstance& p)
        : origin(p.position), c(std::cos(DegToRad(p.yawDeg))),
          s(std::sin(DegToRad(p.yawDeg))), scale(p.scale) {}
    Vec3 Pt(Vec3 local) const {
        Vec3 v = local * scale;
        return origin + Vec3{v.x * c - v.y * s, v.x * s + v.y * c, v.z};
    }
    Vec3 Dir(Vec3 local) const {
        return Vec3{local.x * c - local.y * s, local.x * s + local.y * c,
                    local.z}
            .Normalized();
    }
};

// Tapered open cylinder along +Z (trunk / cactus column),
// optionally offset from the prop origin (cactus arms).
void AddTrunk(PropBuilder& b, const PropXform& xf, float r0, float r1,
              float height, Color tint,
              const char* material = "props/trunk",
              Vec3 base = {0, 0, 0}) {
    constexpr int kSides = 7;
    uint32_t ring[2][kSides];
    for (int k = 0; k < kSides; ++k) {
        float a = float(k) / kSides * 2.0f * kPi;
        Vec3 dir{std::cos(a), std::sin(a), 0};
        ring[0][k] = b.Vert(material, xf.Pt(base + dir * r0),
                            xf.Dir(dir), tint);
        ring[1][k] = b.Vert(material,
                            xf.Pt(base + dir * r1 + Vec3{0, 0, height}),
                            xf.Dir(dir), tint);
    }
    // Rounded cap: fan to a centre point above the top ring.
    uint32_t cap = b.Vert(material,
                          xf.Pt(base + Vec3{0, 0, height + r1 * 0.7f}),
                          xf.Dir({0, 0, 1}), tint);
    for (int k = 0; k < kSides; ++k) {
        int k2 = (k + 1) % kSides;
        // CCW from outside: bottom-k, bottom-k2, top-k2 ...
        b.Tri(material, ring[0][k], ring[0][k2], ring[1][k2]);
        b.Tri(material, ring[0][k], ring[1][k2], ring[1][k]);
        b.Tri(material, ring[1][k], ring[1][k2], cap);
    }
}

// Tapered cylinder between two local points (dead-tree branches,
// cactus arm elbows). Ring basis from the limb axis.
void AddLimb(PropBuilder& b, const char* material,
             const PropXform& xf, Vec3 from, Vec3 to, float r0,
             float r1, Color tint) {
    Vec3 axis = (to - from).Normalized();
    if (axis.Length() < 0.5f) return;
    Vec3 helper = std::fabs(axis.z) < 0.9f ? Vec3{0, 0, 1}
                                           : Vec3{1, 0, 0};
    Vec3 side = axis.Cross(helper).Normalized();
    Vec3 up = side.Cross(axis).Normalized();
    constexpr int kSides = 6;
    uint32_t ring[2][kSides];
    for (int k = 0; k < kSides; ++k) {
        float a = float(k) / kSides * 2.0f * kPi;
        Vec3 dir = side * std::cos(a) + up * std::sin(a);
        ring[0][k] = b.Vert(material, xf.Pt(from + dir * r0),
                            xf.Dir(dir), tint);
        ring[1][k] = b.Vert(material, xf.Pt(to + dir * r1),
                            xf.Dir(dir), tint);
    }
    for (int k = 0; k < kSides; ++k) {
        int k2 = (k + 1) % kSides;
        b.Tri(material, ring[0][k], ring[0][k2], ring[1][k2]);
        b.Tri(material, ring[0][k], ring[1][k2], ring[1][k]);
    }
}

// Icosahedron blob (canopy / bush / rock), optionally deformed by a
// per-vertex hash so rocks don't read as identical balls.
void AddBlob(PropBuilder& b, const char* material, const PropXform& xf,
             Vec3 centre, Vec3 radii, Color tint, uint32_t deformSeed) {
    const float t = (1.0f + std::sqrt(5.0f)) * 0.5f;
    Vec3 v[12] = {{-1, t, 0}, {1, t, 0}, {-1, -t, 0}, {1, -t, 0},
                  {0, -1, t}, {0, 1, t}, {0, -1, -t}, {0, 1, -t},
                  {t, 0, -1}, {t, 0, 1}, {-t, 0, -1}, {-t, 0, 1}};
    // Faces wound CCW from outside (standard icosahedron table,
    // verified by the outward-normal check in the test build).
    static const int f[20][3] = {
        {0, 11, 5}, {0, 5, 1}, {0, 1, 7}, {0, 7, 10}, {0, 10, 11},
        {1, 5, 9}, {5, 11, 4}, {11, 10, 2}, {10, 7, 6}, {7, 1, 8},
        {3, 9, 4}, {3, 4, 2}, {3, 2, 6}, {3, 6, 8}, {3, 8, 9},
        {4, 9, 5}, {2, 4, 11}, {6, 2, 10}, {8, 6, 7}, {9, 8, 1}};
    Vec3 pts[12];
    for (int i = 0; i < 12; ++i) {
        Vec3 d = v[i].Normalized();
        float deform = 1.0f;
        if (deformSeed) {
            float h = float(Hash2(i, int(deformSeed & 0xFFFF),
                                  deformSeed) >>
                            8) /
                      float(1u << 24);
            deform = 0.72f + 0.5f * h;
        }
        pts[i] = centre + Vec3{d.x * radii.x, d.y * radii.y,
                               d.z * radii.z} *
                              deform;
    }
    for (auto& face : f) {
        Vec3 a = xf.Pt(pts[face[0]]), bb = xf.Pt(pts[face[1]]),
             c = xf.Pt(pts[face[2]]);
        // Guarantee outward winding regardless of table convention:
        // normal must point away from the blob centre.
        Vec3 n = (bb - a).Cross(c - a);
        Vec3 mid = (a + bb + c) * (1.0f / 3.0f);
        if (n.Dot(mid - xf.Pt(centre)) < 0.0f) std::swap(bb, c);
        b.TriPts(material, a, bb, c, tint);
    }
}

// Cone along +Z (pine tiers), open base.
void AddCone(PropBuilder& b, const char* material, const PropXform& xf,
             float radius, float zBase, float height, Color tint) {
    constexpr int kSides = 8;
    Vec3 apex = xf.Pt({0, 0, zBase + height});
    uint32_t ring[kSides];
    for (int k = 0; k < kSides; ++k) {
        float a = float(k) / kSides * 2.0f * kPi;
        Vec3 dir{std::cos(a), std::sin(a), 0};
        Vec3 n = xf.Dir(Vec3{dir.x, dir.y, radius / height}.Normalized());
        ring[k] = b.Vert(material, xf.Pt(dir * radius + Vec3{0, 0, zBase}),
                         n, tint);
    }
    uint32_t ia = b.Vert(material, apex, {0, 0, 1}, tint);
    for (int k = 0; k < kSides; ++k) {
        int k2 = (k + 1) % kSides;
        b.Tri(material, ring[k], ring[k2], ia);
    }
}

} // namespace

std::vector<TerrainMesh> BuildPropMeshes(
    const std::vector<PropInstance>& props,
    const TerrainPalette& palette) {
    PropBuilder b;
    b.palette = palette;
    Rng tintRng(0x71A7u);
    for (const PropInstance& p : props) {
        PropXform xf(p);
        float v = tintRng.Range(0.82f, 1.12f);
        Color tint{v, v * tintRng.Range(0.92f, 1.05f), v * 0.95f, 1};
        switch (p.type) {
            case PropType::Tree:
                AddTrunk(b, xf, 0.30f, 0.16f, 3.4f, tint);
                AddBlob(b, "props/canopy", xf, {0, 0, 5.0f},
                        {1.9f, 1.9f, 1.6f}, tint, 0);
                AddBlob(b, "props/canopy", xf, {0.9f, 0.4f, 4.1f},
                        {1.25f, 1.25f, 1.05f}, tint, 0);
                AddBlob(b, "props/canopy", xf, {-0.85f, -0.5f, 4.3f},
                        {1.15f, 1.15f, 1.0f}, tint, 0);
                break;
            case PropType::Pine:
                AddTrunk(b, xf, 0.26f, 0.13f, 2.2f, tint);
                AddCone(b, "props/pine", xf, 1.75f, 1.6f, 2.6f, tint);
                AddCone(b, "props/pine", xf, 1.35f, 3.2f, 2.4f, tint);
                AddCone(b, "props/pine", xf, 0.9f, 4.8f, 2.2f, tint);
                AddCone(b, "props/pine", xf, 0.45f, 6.2f, 1.8f, tint);
                break;
            case PropType::Rock: {
                uint32_t ds = Hash2(int(p.position.x * 10.0f),
                                    int(p.position.y * 10.0f), 0x90C5u);
                AddBlob(b, "props/rock", xf, {0, 0, 0.55f},
                        {0.95f, 0.8f, 0.75f}, tint, ds);
                break;
            }
            case PropType::Bush:
                AddBlob(b, "props/bush", xf, {0, 0, 0.55f},
                        {0.75f, 0.75f, 0.55f}, tint, 0);
                break;
            case PropType::Cactus: {
                // Saguaro: main column + two elbow arms (one high,
                // one low, opposite sides; yaw randomises facing).
                AddTrunk(b, xf, 0.34f, 0.27f, 3.3f, tint,
                         "props/cactus");
                AddLimb(b, "props/cactus", xf, {0.2f, 0, 1.7f},
                        {0.85f, 0, 1.85f}, 0.17f, 0.16f, tint);
                AddTrunk(b, xf, 0.17f, 0.14f, 1.15f, tint,
                         "props/cactus", {0.85f, 0, 1.8f});
                AddLimb(b, "props/cactus", xf, {-0.2f, 0.1f, 1.15f},
                        {-0.75f, 0.1f, 1.28f}, 0.15f, 0.14f, tint);
                AddTrunk(b, xf, 0.15f, 0.12f, 0.85f, tint,
                         "props/cactus", {-0.75f, 0.1f, 1.22f});
                break;
            }
            case PropType::DeadTree: {
                // Bare snag: leaning trunk + 3-4 bare branches.
                AddLimb(b, "props/deadwood", xf, {0, 0, -0.1f},
                        {0.35f, 0.1f, 4.9f}, 0.26f, 0.07f, tint);
                AddLimb(b, "props/deadwood", xf, {0.18f, 0.05f, 2.6f},
                        {1.5f, 0.5f, 3.9f}, 0.11f, 0.04f, tint);
                AddLimb(b, "props/deadwood", xf, {0.24f, 0.07f, 3.3f},
                        {-1.1f, -0.6f, 4.5f}, 0.10f, 0.035f, tint);
                AddLimb(b, "props/deadwood", xf, {0.3f, 0.09f, 4.0f},
                        {0.9f, -0.9f, 5.1f}, 0.08f, 0.03f, tint);
                AddLimb(b, "props/deadwood", xf, {0.12f, 0.03f, 1.8f},
                        {-0.9f, 0.7f, 2.7f}, 0.09f, 0.04f, tint);
                break;
            }
            case PropType::Grass: {
                // Three crossed quads, both windings so backface
                // culling never eats a tuft.
                for (int k = 0; k < 3; ++k) {
                    float a = float(k) * kPi / 3.0f;
                    Vec3 dir{std::cos(a), std::sin(a), 0};
                    Vec3 l = xf.Pt(dir * -0.32f);
                    Vec3 r = xf.Pt(dir * 0.32f);
                    Vec3 lt = xf.Pt(dir * -0.10f + Vec3{0, 0, 0.55f});
                    Vec3 rt = xf.Pt(dir * 0.10f + Vec3{0, 0, 0.55f});
                    b.TriPts("props/grass", l, r, rt, tint);
                    b.TriPts("props/grass", l, rt, lt, tint);
                    b.TriPts("props/grass", r, l, lt, tint);
                    b.TriPts("props/grass", r, lt, rt, tint);
                }
                break;
            }
            case PropType::Count:
                break;
        }
    }
    std::vector<TerrainMesh> out;
    for (auto& [name, mesh] : b.meshes)
        if (!mesh.indices.empty()) out.push_back(std::move(mesh));
    return out;
}
std::vector<TerrainMesh> BuildPropMeshes(
    const std::vector<PropInstance>& props) {
    return BuildPropMeshes(props, TemperatePalette());
}

// ---- props: collision ------------------------------------------------------------

physics::Brush MakeBoxBrush(Vec3 center, Vec3 halfExtents, float yawDeg,
                            physics::Surface surface) {
    physics::Brush brush;
    float c = std::cos(DegToRad(yawDeg)), s = std::sin(DegToRad(yawDeg));
    Vec3 axes[3] = {{c, s, 0}, {-s, c, 0}, {0, 0, 1}};
    float half[3] = {halfExtents.x, halfExtents.y, halfExtents.z};
    for (int i = 0; i < 3; ++i) {
        brush.planes.push_back(
            {axes[i], axes[i].Dot(center) + half[i], surface});
        brush.planes.push_back(
            {axes[i] * -1.0f, -axes[i].Dot(center) + half[i], surface});
    }
    float ex = std::fabs(c) * half[0] + std::fabs(s) * half[1];
    float ey = std::fabs(s) * half[0] + std::fabs(c) * half[1];
    brush.bounds = {{center.x - ex, center.y - ey, center.z - half[2]},
                    {center.x + ex, center.y + ey, center.z + half[2]}};
    brush.layer = physics::Layer::World;
    brush.entity = 0;
    return brush;
}

int AddPropCollision(physics::World& world,
                     const std::vector<PropInstance>& props,
                     int maxColliders) {
    // Hashed visit order: a cap thins evenly across the map.
    std::vector<const PropInstance*> order;
    order.reserve(props.size());
    for (const PropInstance& p : props) order.push_back(&p);
    std::sort(order.begin(), order.end(),
              [](const PropInstance* a, const PropInstance* b) {
                  return Hash2(int(a->position.x * 8.0f),
                               int(a->position.y * 8.0f), 0xC011u) <
                         Hash2(int(b->position.x * 8.0f),
                               int(b->position.y * 8.0f), 0xC011u);
              });
    int added = 0;
    for (const PropInstance* pp : order) {
        const PropInstance& p = *pp;
        if (added >= maxColliders) break;
        switch (p.type) {
            case PropType::Tree:
            case PropType::Pine:
            case PropType::Cactus:
            case PropType::DeadTree: {
                // Trunk/column only, to ~55% height (cactus arms
                // and canopy stay shoot-through).
                float h = p.height * (p.type == PropType::Cactus
                                          ? 0.85f
                                          : 0.55f);
                Vec3 centre = p.position + Vec3{0, 0, h * 0.5f};
                world.AddBrush(MakeBoxBrush(
                    centre, {p.radius, p.radius, h * 0.5f}, p.yawDeg,
                    physics::Surface::Wood));
                ++added;
                break;
            }
            case PropType::Rock: {
                float h = p.height * 0.85f;
                Vec3 centre = p.position + Vec3{0, 0, h * 0.5f};
                world.AddBrush(MakeBoxBrush(
                    centre, {p.radius * 0.85f, p.radius * 0.85f, h * 0.5f},
                    p.yawDeg, physics::Surface::Concrete));
                ++added;
                break;
            }
            case PropType::Bush:
            case PropType::Grass:
            case PropType::Count:
                break; // walk-through dressing
        }
    }
    return added;
}

// ---- large-map BR layout -----------------------------------------------------------

namespace {

bool LandOk(const Terrain& t, float x, float y, float minAboveWater,
            float maxSlopeDeg) {
    if (!t.Contains(x, y)) return false;
    if (t.HeightAt(x, y) - t.waterLevel() < minAboveWater) return false;
    return t.SlopeDegAt(x, y) <= maxSlopeDeg;
}
bool ClearOfProps(const std::vector<PropInstance>* props, float x,
                  float y, float margin) {
    if (!props) return true;
    for (const PropInstance& p : *props) {
        if (p.radius <= 0.0f) continue;
        float r = p.radius + margin;
        float dx = p.position.x - x, dy = p.position.y - y;
        if (dx * dx + dy * dy < r * r) return false;
    }
    return true;
}
bool Separated(const std::vector<Vec3>& pts, float x, float y, float minSep) {
    float d2 = minSep * minSep;
    for (const Vec3& p : pts) {
        float dx = p.x - x, dy = p.y - y;
        if (dx * dx + dy * dy < d2) return false;
    }
    return true;
}

} // namespace

ZoneSeed InitialZone(const Terrain& terrain) {
    ZoneSeed zone;
    if (!terrain.valid()) return zone;
    // Centroid + extent of above-water samples (grid stride keeps
    // this O(128^2) regardless of resolution).
    const int res = terrain.resolution();
    const int stride = std::max(1, res / 128);
    const float half = terrain.sizeMeters() * 0.5f;
    double sx = 0, sy = 0;
    size_t n = 0;
    std::vector<Vec2> land;
    for (int iy = 0; iy < res; iy += stride)
        for (int ix = 0; ix < res; ix += stride) {
            float x = -half + terrain.sizeMeters() * float(ix) /
                                  float(res - 1);
            float y = -half + terrain.sizeMeters() * float(iy) /
                                  float(res - 1);
            if (terrain.HeightAt(x, y) > terrain.waterLevel()) {
                sx += x; sy += y; ++n;
                land.push_back({x, y});
            }
        }
    if (n == 0) {
        zone.center = {0, 0, terrain.HeightAt(0, 0)};
        zone.radius = half;
        return zone;
    }
    float cx = float(sx / double(n)), cy = float(sy / double(n));
    float farthest = 0.0f;
    for (Vec2 p : land) {
        float d = std::sqrt((p.x - cx) * (p.x - cx) +
                            (p.y - cy) * (p.y - cy));
        farthest = std::max(farthest, d);
    }
    zone.center = {cx, cy, terrain.HeightAt(cx, cy)};
    zone.radius = std::min(farthest * 1.02f, half);
    return zone;
}

bool RandomLandPoint(const Terrain& terrain, uint32_t& rngState, Vec3& out,
                     float minHeightAboveWater, float maxSlopeDeg) {
    if (!terrain.valid()) return false;
    Rng rng(rngState);
    const float half = terrain.sizeMeters() * 0.5f * 0.96f;
    for (int attempt = 0; attempt < 256; ++attempt) {
        float x = rng.Range(-half, half), y = rng.Range(-half, half);
        if (LandOk(terrain, x, y, minHeightAboveWater, maxSlopeDeg)) {
            out = terrain.GroundPoint(x, y);
            rngState = uint32_t(rng.s) ^ uint32_t(rng.s >> 32);
            return true;
        }
    }
    // Grid-scan fallback: highest gentle land wins.
    float bestH = -1e30f;
    bool found = false;
    const int steps = 64;
    for (int iy = 0; iy <= steps; ++iy)
        for (int ix = 0; ix <= steps; ++ix) {
            float x = -half + 2.0f * half * float(ix) / steps;
            float y = -half + 2.0f * half * float(iy) / steps;
            if (!LandOk(terrain, x, y, minHeightAboveWater, maxSlopeDeg))
                continue;
            float h = terrain.HeightAt(x, y);
            if (h > bestH) {
                bestH = h;
                out = terrain.GroundPoint(x, y);
                found = true;
            }
        }
    rngState = uint32_t(rng.s) ^ uint32_t(rng.s >> 32);
    return found;
}

std::vector<Vec3> GenerateSpawnPoints(
    const Terrain& terrain, int count, uint32_t seed, float minSeparation,
    float maxSlopeDeg, const std::vector<PropInstance>* avoidProps) {
    std::vector<Vec3> out;
    if (!terrain.valid() || count <= 0) return out;
    Rng rng(seed ? seed : 0x51A9u);
    const float half = terrain.sizeMeters() * 0.5f;
    if (minSeparation <= 0.0f)
        minSeparation = std::max(12.0f, terrain.sizeMeters() /
                                            (2.2f * std::sqrt(float(count))));
    // Passes relax separation, then slope, so count points come
    // back on any island with room; land-above-water never relaxes.
    for (int pass = 0; pass < 4 && int(out.size()) < count; ++pass) {
        float sep = minSeparation * (pass == 0 ? 1.0f
                                     : pass == 1 ? 0.6f
                                     : pass == 2 ? 0.3f
                                                 : 0.0f);
        float slope = maxSlopeDeg + (pass >= 3 ? 20.0f : 0.0f);
        for (int attempt = 0; attempt < count * 60 &&
                              int(out.size()) < count;
             ++attempt) {
            float x, y;
            if (attempt % 2 == 0) {
                // Stratified ring: even angular spread, radius in
                // the island body (not the beach, not dead centre).
                int slot = int(out.size()) + attempt / 2;
                float ang = (float(slot % count) / float(count)) * 2.0f *
                                kPi +
                            rng.Range(-0.25f, 0.25f);
                float r = half * rng.Range(0.18f, 0.72f);
                x = std::cos(ang) * r;
                y = std::sin(ang) * r;
            } else {
                float ang = rng.Range(0.0f, 2.0f * kPi);
                float r = half * 0.8f * std::sqrt(rng.Float01());
                x = std::cos(ang) * r;
                y = std::sin(ang) * r;
            }
            if (!LandOk(terrain, x, y, 0.6f, slope)) continue;
            if (!ClearOfProps(avoidProps, x, y, 0.8f)) continue;
            if (!Separated(out, x, y, sep)) continue;
            out.push_back(terrain.GroundPoint(x, y));
        }
    }
    return out;
}

std::vector<Vec3> GenerateLootPoints(const Terrain& terrain,
                                     const std::vector<PropInstance>& props,
                                     int count, uint32_t seed,
                                     float minSeparation,
                                     float maxSlopeDeg) {
    std::vector<Vec3> out;
    if (!terrain.valid() || count <= 0) return out;
    Rng rng(seed ? seed : 0x1007u);
    std::vector<const PropInstance*> landmarks;
    for (const PropInstance& p : props)
        if (p.type == PropType::Tree || p.type == PropType::Pine ||
            p.type == PropType::Rock || p.type == PropType::Cactus ||
            p.type == PropType::DeadTree)
            landmarks.push_back(&p);
    for (int pass = 0; pass < 3 && int(out.size()) < count; ++pass) {
        float sep = minSeparation * (pass == 0 ? 1.0f : pass == 1 ? 0.5f : 0.0f);
        for (int attempt = 0; attempt < count * 60 &&
                              int(out.size()) < count;
             ++attempt) {
            float x, y;
            if (!landmarks.empty() && rng.Float01() < 0.6f) {
                const PropInstance& p =
                    *landmarks[size_t(rng.Int(int(landmarks.size())))];
                float ang = rng.Range(0.0f, 2.0f * kPi);
                float d = rng.Range(1.5f, 4.5f);
                x = p.position.x + std::cos(ang) * d;
                y = p.position.y + std::sin(ang) * d;
            } else {
                uint32_t state = uint32_t(rng.Next());
                Vec3 pt;
                if (!RandomLandPoint(terrain, state, pt, 0.4f, maxSlopeDeg))
                    continue;
                x = pt.x; y = pt.y;
            }
            if (!LandOk(terrain, x, y, 0.4f, maxSlopeDeg)) continue;
            if (!ClearOfProps(&props, x, y, 0.5f)) continue;
            if (!Separated(out, x, y, sep)) continue;
            out.push_back(terrain.GroundPoint(x, y));
        }
    }
    return out;
}

// ---- whole-map assembly ------------------------------------------------------------

TerrainMap BuildTerrainMap(const TerrainParams& params,
                           const PropScatterParams& propParams,
                           const TerrainMapOptions& options) {
    TerrainMap tm;
    tm.terrain = Terrain::Create(params);
    if (!tm.terrain) return tm;
    const Terrain& t = *tm.terrain;

    // Towns first: site selection reads the raw heightfield and
    // flattening pads mutates it, so this precedes meshing,
    // scatter and layout (all of which then see the pads).
    tm.buildings = GenerateBuildings(*tm.terrain, options.buildings);

    // Roads next: routing reads the town pads, flattening the
    // ribbon mutates the heightfield, so this also precedes
    // meshing/scatter (props then clear off the road below).
    tm.roads = GenerateRoads(*tm.terrain, tm.buildings, options.roads);
    tm.boatSpawns = FindShoreBoatSpawns(*tm.terrain, tm.buildings,
                                        options.boatCount);

    // Surfaces + parallel LOD variants. Terrain chunks rebuild at
    // lodStep 2/4/8; merged building/road/prop meshes are
    // tile-split (per-tile bounds for cull/LOD/shadow) and each
    // tile gets vertex-clustering decimation variants.
    auto appendSurface = [&](TerrainMesh&& mesh,
                             TerrainSurfaceLods&& lods) {
        tm.surfaces.push_back(std::move(mesh));
        tm.surfaceLods.push_back(std::move(lods));
    };
    auto appendMerged = [&](TerrainMesh&& mesh) {
        if (!options.buildLods) {
            appendSurface(std::move(mesh), TerrainSurfaceLods{});
            return;
        }
        std::vector<lod::MeshData<TerrainVertex>> tiles =
            lod::SplitMeshTiles(mesh.vertices, mesh.indices,
                                options.lodTileSize);
        if (tiles.empty()) {
            appendSurface(std::move(mesh), TerrainSurfaceLods{});
            return;
        }
        for (auto& tile : tiles) {
            TerrainMesh tileMesh;
            tileMesh.materialName = mesh.materialName;
            tileMesh.color = mesh.color;
            tileMesh.vertices = std::move(tile.vertices);
            tileMesh.indices = std::move(tile.indices);
            tileMesh.bounds = tile.bounds;
            TerrainSurfaceLods lods =
                BuildDecimatedSurfaceLods(tileMesh);
            appendSurface(std::move(tileMesh), std::move(lods));
        }
    };
    if (options.meshMode == TerrainMeshMode::ChunkedMaterialLods &&
        options.buildLods) {
        BuildTerrainChunkMaterialLods(t, options.chunkCells,
                                      tm.surfaces, tm.surfaceLods);
    } else if (options.meshMode ==
               TerrainMeshMode::VertexColorChunks) {
        for (TerrainMesh& m : BuildTerrainChunks(
                 t, options.chunkCells, options.lodStep))
            appendSurface(std::move(m), TerrainSurfaceLods{});
    } else {
        // MaterialBuckets, or chunked mode with LODs disabled:
        // whole-map buckets (chunking without variants would only
        // multiply draw calls).
        for (TerrainMesh& m :
             BuildTerrainMaterialMeshes(t, options.lodStep))
            appendSurface(std::move(m), TerrainSurfaceLods{});
    }
    if (options.includeWater)
        appendSurface(BuildWaterMesh(t), TerrainSurfaceLods{});
    for (TerrainMesh& m : BuildBuildingMeshes(tm.buildings))
        appendMerged(std::move(m));
    for (TerrainMesh& m : BuildRoadMeshes(tm.roads, t))
        appendMerged(std::move(m));

    if (options.includeProps) {
        // Biome profile drives caps/weights/palette unless the
        // caller hand-tuned scatter (fromBiomeProfile=false).
        PropScatterParams scatter = propParams;
        if (scatter.fromBiomeProfile) {
            const uint32_t scatterSeed = scatter.seed;
            scatter = PropScatterParamsForBiome(params.biome);
            scatter.seed = scatterSeed;
            scatter.palette = params.palette;
        }
        tm.props = ScatterProps(t, scatter);
        ClearPropsNearBuildings(tm.props, tm.buildings);
        ClearPropsNearRoads(tm.props, tm.roads);
        for (TerrainMesh& m : BuildPropMeshes(tm.props, params.palette))
            appendMerged(std::move(m));
    }

    tm.terrain->InstallInWorld(tm.world, options.maxWalkSlopeDeg);
    int colliders = 0;
    if (options.includeProps && options.propCollision)
        colliders = AddPropCollision(tm.world, tm.props);
    int buildingColliders = AddBuildingCollision(tm.world, tm.buildings);
    int bridgeColliders = AddRoadCollision(tm.world, tm.roads);

    uint32_t layoutSeed = options.layoutSeed
                              ? options.layoutSeed
                              : params.seed ^ 0xB07B07u;
    // Over-generate, then reject points inside houses/compounds
    // (spawns) or house footprints (outdoor loot; indoor loot is
    // tm.buildingLootPoints, compound-yard loot is welcome).
    tm.spawnPoints = GenerateSpawnPoints(t, options.spawnCount * 2,
                                         layoutSeed, 0.0f, 25.0f,
                                         &tm.props);
    tm.spawnPoints.erase(
        std::remove_if(tm.spawnPoints.begin(), tm.spawnPoints.end(),
                       [&](const Vec3& p) {
                           return PointInBuilding(tm.buildings, p, 1.5f,
                                                  true);
                       }),
        tm.spawnPoints.end());
    if (int(tm.spawnPoints.size()) > options.spawnCount)
        tm.spawnPoints.resize(size_t(options.spawnCount));
    tm.lootPoints = GenerateLootPoints(t, tm.props,
                                       options.lootCount + 40,
                                       layoutSeed ^ 0x5EEDu);
    tm.lootPoints.erase(
        std::remove_if(tm.lootPoints.begin(), tm.lootPoints.end(),
                       [&](const Vec3& p) {
                           return PointInBuilding(tm.buildings, p, 0.8f,
                                                  false);
                       }),
        tm.lootPoints.end());
    if (int(tm.lootPoints.size()) > options.lootCount)
        tm.lootPoints.resize(size_t(options.lootCount));
    tm.buildingLootPoints = tm.buildings.LootPoints();
    tm.minimapMarkers = tm.buildings.markers;
    tm.zone = InitialZone(t);
    if (!tm.spawnPoints.empty()) {
        tm.spawn = tm.spawnPoints[0];
    } else {
        uint32_t state = layoutSeed;
        Vec3 pt{0, 0, t.HeightAt(0, 0)};
        RandomLandPoint(t, state, pt);
        tm.spawn = pt;
        tm.spawnPoints.push_back(pt);
    }
    // Face the island centre (zone centre) from spawn.
    tm.spawnYawDeg = RadToDeg(std::atan2(tm.zone.center.y - tm.spawn.y,
                                         tm.zone.center.x - tm.spawn.x));
    Bounds hb = t.HeightfieldBounds();
    tm.bounds = hb;
    for (const Building& b : tm.buildings.buildings)
        tm.bounds.maxs.z = std::max(tm.bounds.maxs.z, b.bounds.maxs.z);

    size_t tris = 0;
    for (const TerrainMesh& m : tm.surfaces) tris += m.TriangleCount();
    size_t lodVariants = 0, lodTris[3] = {0, 0, 0};
    for (const TerrainSurfaceLods& set : tm.surfaceLods)
        for (int lod = 0; lod < 3; ++lod)
            if (set.has[lod]) {
                ++lodVariants;
                lodTris[lod] += set.variants[lod].TriangleCount();
            }
    TerrainStats st = t.Stats();
    Log(LogLevel::Info,
        "terrain map: %s seed %u size %.0f land %.0f%% surfaces %zu "
        "tris %zu props %zu colliders %d towns %zu buildings %zu "
        "building brushes %d spawns %zu loot %zu indoor loot %zu "
        "zone centre %.0f %.0f radius %.0f spawn %.0f %.0f %.1f "
        "roads %zu (%.0f m, %zu bridges, %d bridge brushes) boats %zu "
        "lod variants %zu (lod1/2/3 tris %zu/%zu/%zu)",
        BiomeConfigName(params.biome), params.seed,
        t.sizeMeters(), st.landFraction * 100.0f,
        tm.surfaces.size(), tris, tm.props.size(), colliders,
        tm.buildings.towns.size(), tm.buildings.buildings.size(),
        buildingColliders, tm.spawnPoints.size(), tm.lootPoints.size(),
        tm.buildingLootPoints.size(), tm.zone.center.x,
        tm.zone.center.y, tm.zone.radius, tm.spawn.x, tm.spawn.y,
        tm.spawn.z, tm.roads.edges.size(),
        (double)tm.roads.totalLength, tm.roads.bridges.size(),
        bridgeColliders, tm.boatSpawns.size(), lodVariants,
        lodTris[0], lodTris[1], lodTris[2]);
    for (const Town& town : tm.buildings.towns)
        Log(LogLevel::Info, "town: %s at %.0f %.0f pad %.1f radius %.0f "
                            "%d buildings",
            town.name.c_str(), town.center.x, town.center.y,
            town.center.z, town.radius, town.buildingCount);
    return tm;
}

app::LoadedMap ToLoadedMap(const TerrainMap& tm) {
    app::LoadedMap out;
    if (!tm.valid()) return out;
    auto data = std::make_shared<assets::MapData>();
    data->name = std::string("terrain_") +
                 BiomeConfigName(tm.terrain->params().biome) + "_" +
                 std::to_string(tm.terrain->params().seed);
    data->bounds = tm.bounds;
    for (const Vec3& p : tm.spawnPoints) {
        assets::MapData::Spawn spawn;
        spawn.origin = p + Vec3{0, 0, 0.05f};
        spawn.yaw = RadToDeg(std::atan2(tm.zone.center.y - p.y,
                                        tm.zone.center.x - p.x));
        spawn.classname = "info_player_terrain";
        data->spawns.push_back(spawn);
    }
    // Mirror surfaces into MapData (vertices/indices/surface ranges)
    // so anything reading data->surfaces sees the same geometry the
    // renderer uploads from LoadedMap::surfaces. Collision brushes
    // are NOT mirrored: the heightfield + prop brushes live in
    // out.world, and data->collision would double-add props if a
    // caller ran BuildLoadedMap over this data.
    for (size_t si = 0; si < tm.surfaces.size(); ++si) {
        const TerrainMesh& mesh = tm.surfaces[si];
        assets::MapSurface surf;
        surf.materialName = mesh.materialName;
        surf.firstVertex = uint32_t(data->vertices.size());
        surf.vertexCount = uint32_t(mesh.vertices.size());
        surf.firstIndex = uint32_t(data->indices.size());
        surf.indexCount = uint32_t(mesh.indices.size());
        surf.bounds = mesh.bounds;
        for (const TerrainVertex& v : mesh.vertices) {
            assets::MapVertex mv;
            mv.pos = {v.pos[0], v.pos[1], v.pos[2]};
            mv.normal = {v.normal[0], v.normal[1], v.normal[2]};
            mv.uv = {v.uv[0], v.uv[1]};
            mv.tangent = {v.tangent[0], v.tangent[1], v.tangent[2]};
            data->vertices.push_back(mv);
        }
        for (uint32_t idx : mesh.indices)
            data->indices.push_back(surf.firstVertex + idx);
        data->surfaces.push_back(surf);
        out.surfaces.push_back(ToMapSurfaceMesh(mesh));
        // LOD variants ride along parallel to surfaces (MapData
        // mirror stays LOD0-only; the renderer uploads variants
        // from LoadedMap::surfaceLods via addMeshLod).
        app::MapSurfaceLods lods;
        if (si < tm.surfaceLods.size()) {
            const TerrainSurfaceLods& set = tm.surfaceLods[si];
            for (int lod = 0; lod < 3; ++lod) {
                if (!set.has[lod]) continue;
                lods.variants[lod] =
                    ToMapSurfaceMesh(set.variants[lod]);
                lods.has[lod] = true;
            }
        }
        out.surfaceLods.push_back(std::move(lods));
    }
    out.data = data;
    out.world = tm.world; // heightfield shared_ptr copies with it
    out.spawn.origin = tm.spawn + Vec3{0, 0, 0.05f};
    out.spawn.yaw = tm.spawnYawDeg;
    out.spawn.classname = "info_player_terrain";
    out.hasSpawn = true;
    out.path = data->name;
    return out;
}

} // namespace ne::game
