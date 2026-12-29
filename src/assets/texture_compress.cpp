// texture_compress.cpp - see texture_compress.h.
#include "texture_compress.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace ne::assets {
namespace {

struct F4 { float c[4] = {0, 0, 0, 0}; };

// BC7 4-bit index interpolation weights (spec table, /64).
constexpr int kBc7Weights[16] = {0, 4, 9, 13, 17, 21, 26, 30,
                                 34, 38, 43, 47, 51, 55, 60, 64};
// BC1 palette fractions for the 4-colour mode.
constexpr float kBc1T[4] = {0.0f, 1.0f, 1.0f / 3.0f, 2.0f / 3.0f};

float Clamp255(float v) { return std::max(0.0f, std::min(255.0f, v)); }

// Principal axis of the texel cloud (channels 0..channels-1) via
// power iteration on the covariance matrix. Deterministic seed:
// the largest-variance channel axis. Returns false for a flat block.
bool PrincipalAxis(const F4 pts[16], const bool use[16], int channels,
                   F4& mean, F4& axis) {
    int n = 0;
    mean = F4{};
    for (int i = 0; i < 16; ++i) if (use[i]) {
        ++n;
        for (int c = 0; c < channels; ++c) mean.c[c] += pts[i].c[c];
    }
    if (n == 0) return false;
    for (int c = 0; c < channels; ++c) mean.c[c] /= float(n);
    float cov[4][4] = {};
    for (int i = 0; i < 16; ++i) if (use[i])
        for (int a = 0; a < channels; ++a)
            for (int b = 0; b < channels; ++b)
                cov[a][b] += (pts[i].c[a] - mean.c[a]) *
                             (pts[i].c[b] - mean.c[b]);
    int seed = 0;
    for (int c = 1; c < channels; ++c)
        if (cov[c][c] > cov[seed][seed]) seed = c;
    if (cov[seed][seed] < 1e-6f) return false;
    axis = F4{};
    axis.c[seed] = 1.0f;
    for (int iter = 0; iter < 24; ++iter) {
        F4 next{};
        for (int a = 0; a < channels; ++a)
            for (int b = 0; b < channels; ++b)
                next.c[a] += cov[a][b] * axis.c[b];
        float len = 0;
        for (int c = 0; c < channels; ++c) len += next.c[c] * next.c[c];
        len = std::sqrt(len);
        if (len < 1e-9f) return false;
        for (int c = 0; c < channels; ++c) axis.c[c] = next.c[c] / len;
    }
    return true;
}

// Initial endpoints: extremes of the projection onto the axis,
// pulled in by 1/16 of the span (texel extremes are outliers more
// often than palette entries; the refit iterations recover).
void InitialEndpoints(const F4 pts[16], const bool use[16], int channels,
                      F4& e0, F4& e1) {
    F4 mean, axis;
    if (!PrincipalAxis(pts, use, channels, mean, axis)) {
        e0 = e1 = mean;
        return;
    }
    float lo = 1e30f, hi = -1e30f;
    for (int i = 0; i < 16; ++i) if (use[i]) {
        float t = 0;
        for (int c = 0; c < channels; ++c)
            t += (pts[i].c[c] - mean.c[c]) * axis.c[c];
        lo = std::min(lo, t);
        hi = std::max(hi, t);
    }
    float inset = (hi - lo) / 16.0f;
    lo += inset;
    hi -= inset;
    for (int c = 0; c < 4; ++c) {
        e0.c[c] = Clamp255(mean.c[c] + axis.c[c] * lo);
        e1.c[c] = Clamp255(mean.c[c] + axis.c[c] * hi);
    }
}

// Least-squares endpoint refit for fixed assignments: palette
// colour = (1-t)*e0 + t*e1, solve the 2x2 normal equations per
// channel. Degenerate assignment (all one t) keeps the old pair.
void RefitEndpoints(const F4 pts[16], const bool use[16],
                    const float t[16], int channels, F4& e0, F4& e1) {
    double s00 = 0, s01 = 0, s11 = 0;
    double r0[4] = {}, r1[4] = {};
    for (int i = 0; i < 16; ++i) if (use[i]) {
        double a = 1.0 - t[i], b = t[i];
        s00 += a * a; s01 += a * b; s11 += b * b;
        for (int c = 0; c < channels; ++c) {
            r0[c] += a * pts[i].c[c];
            r1[c] += b * pts[i].c[c];
        }
    }
    double det = s00 * s11 - s01 * s01;
    if (std::fabs(det) < 1e-9) return;
    for (int c = 0; c < channels; ++c) {
        e0.c[c] = Clamp255(float((r0[c] * s11 - r1[c] * s01) / det));
        e1.c[c] = Clamp255(float((r1[c] * s00 - r0[c] * s01) / det));
    }
}

float Dist2(const F4& a, const F4& b, int channels) {
    float d = 0;
    for (int c = 0; c < channels; ++c) {
        float e = a.c[c] - b.c[c];
        d += e * e;
    }
    return d;
}

// --- BC1 helpers -------------------------------------------------------------
uint16_t Quantize565(const F4& c) {
    auto q = [](float v, int bits) {
        float maxv = float((1 << bits) - 1);
        return uint32_t(std::lround(Clamp255(v) / 255.0f * maxv));
    };
    return uint16_t((q(c.c[0], 5) << 11) | (q(c.c[1], 6) << 5) |
                    q(c.c[2], 5));
}
F4 Expand565(uint16_t v) {
    uint32_t r = (v >> 11) & 31, g = (v >> 5) & 63, b = v & 31;
    F4 c;
    c.c[0] = float((r << 3) | (r >> 2));
    c.c[1] = float((g << 2) | (g >> 4));
    c.c[2] = float((b << 3) | (b >> 2));
    c.c[3] = 255.0f;
    return c;
}
void Bc1Palette(uint16_t c0, uint16_t c1, F4 pal[4]) {
    pal[0] = Expand565(c0);
    pal[1] = Expand565(c1);
    if (c0 > c1) {
        for (int c = 0; c < 3; ++c) {
            pal[2].c[c] = (2 * pal[0].c[c] + pal[1].c[c]) / 3.0f;
            pal[3].c[c] = (pal[0].c[c] + 2 * pal[1].c[c]) / 3.0f;
        }
        pal[2].c[3] = pal[3].c[3] = 255.0f;
    } else {
        for (int c = 0; c < 3; ++c)
            pal[2].c[c] = (pal[0].c[c] + pal[1].c[c]) / 2.0f;
        pal[2].c[3] = 255.0f;
        pal[3] = F4{}; // transparent
    }
}

// --- BC7 helpers -------------------------------------------------------------
// Quantise one endpoint: 7 bits/channel + shared p-bit (the LSB of
// every reconstructed channel). Picks p minimising squared error.
void QuantizeBc7Endpoint(const F4& c, uint8_t q[4], int& p) {
    float bestErr = 1e30f;
    uint8_t bestQ[4] = {};
    int bestP = 0;
    for (int cand = 0; cand <= 1; ++cand) {
        uint8_t cq[4];
        float err = 0;
        for (int ch = 0; ch < 4; ++ch) {
            int v = int(std::lround((Clamp255(c.c[ch]) - cand) / 2.0f));
            v = std::max(0, std::min(127, v));
            cq[ch] = uint8_t(v);
            float recon = float((v << 1) | cand);
            err += (recon - c.c[ch]) * (recon - c.c[ch]);
        }
        if (err < bestErr) {
            bestErr = err; bestP = cand;
            std::memcpy(bestQ, cq, 4);
        }
    }
    std::memcpy(q, bestQ, 4);
    p = bestP;
}
F4 ExpandBc7Endpoint(const uint8_t q[4], int p) {
    F4 c;
    for (int ch = 0; ch < 4; ++ch)
        c.c[ch] = float((q[ch] << 1) | p);
    return c;
}

struct BitWriter {
    uint8_t* out;
    int pos = 0; // bit position, LSB-first within each byte
    void Bits(uint32_t value, int count) {
        for (int i = 0; i < count; ++i, ++pos)
            if ((value >> i) & 1u)
                out[pos >> 3] |= uint8_t(1u << (pos & 7));
    }
};
struct BitReader {
    const uint8_t* in;
    int pos = 0;
    uint32_t Bits(int count) {
        uint32_t v = 0;
        for (int i = 0; i < count; ++i, ++pos)
            if ((in[pos >> 3] >> (pos & 7)) & 1u) v |= 1u << i;
        return v;
    }
};

} // namespace

// --- BC1 ---------------------------------------------------------------------
void EncodeBc1Block(const uint8_t rgba[64], uint8_t out[8]) {
    F4 pts[16];
    bool opaque[16];
    bool anyTransparent = false, anyOpaque = false;
    for (int i = 0; i < 16; ++i) {
        for (int c = 0; c < 4; ++c) pts[i].c[c] = rgba[i * 4 + c];
        opaque[i] = rgba[i * 4 + 3] >= 128;
        anyTransparent |= !opaque[i];
        anyOpaque |= opaque[i];
    }
    std::memset(out, 0, 8);
    if (!anyOpaque) { // fully transparent: c0 == c1, all index 3
        out[4] = out[5] = out[6] = out[7] = 0xFF;
        return;
    }
    F4 e0, e1;
    InitialEndpoints(pts, opaque, 3, e0, e1);

    // Iterate assign/refit in float, then score the quantised
    // result; keep the best quantised pair seen.
    uint16_t bestC0 = 0, bestC1 = 0;
    uint8_t bestIdx[16] = {};
    float bestErr = 1e30f;
    for (int iter = 0; iter < 6; ++iter) {
        uint16_t c0 = Quantize565(e0), c1 = Quantize565(e1);
        // Order endpoints for the mode we are emitting.
        bool swap = anyTransparent ? (c0 > c1) : (c0 < c1);
        if (!anyTransparent && c0 == c1) {
            // Flat block: nudge so we stay in 4-colour mode unless
            // the colour is exactly representable at c0 == c1 (then
            // 3-colour palette still contains it at index 0).
            swap = false;
        }
        if (swap) std::swap(c0, c1);
        F4 pal[4];
        Bc1Palette(c0, c1, pal);
        int usable = anyTransparent ? 3 : 4;
        uint8_t idx[16];
        float err = 0;
        float t[16] = {};
        for (int i = 0; i < 16; ++i) {
            if (!opaque[i]) { idx[i] = 3; continue; }
            int best = 0;
            float bd = 1e30f;
            for (int k = 0; k < usable; ++k) {
                float d = Dist2(pts[i], pal[k], 3);
                if (d < bd) { bd = d; best = k; }
            }
            idx[i] = uint8_t(best);
            err += bd;
            t[i] = anyTransparent ? (best == 0 ? 0.0f : best == 1 ? 1.0f : 0.5f)
                                  : kBc1T[best];
        }
        if (err < bestErr) {
            bestErr = err; bestC0 = c0; bestC1 = c1;
            std::memcpy(bestIdx, idx, 16);
            if (err < 1e-6f) break;
        }
        // Refit in the emitted orientation.
        F4 f0 = Expand565(c0), f1 = Expand565(c1);
        // Seed the refit from the float endpoints (more freedom
        // than the quantised pair), mapped to emitted order.
        F4 r0 = swap ? e1 : e0, r1 = swap ? e0 : e1;
        (void)f0; (void)f1;
        RefitEndpoints(pts, opaque, t, 3, r0, r1);
        e0 = swap ? r1 : r0;
        e1 = swap ? r0 : r1;
    }
    out[0] = uint8_t(bestC0 & 0xFF);
    out[1] = uint8_t(bestC0 >> 8);
    out[2] = uint8_t(bestC1 & 0xFF);
    out[3] = uint8_t(bestC1 >> 8);
    for (int i = 0; i < 16; ++i)
        out[4 + i / 4] |= uint8_t(bestIdx[i] << ((i % 4) * 2));
}

void DecodeBc1Block(const uint8_t block[8], uint8_t rgba[64]) {
    uint16_t c0 = uint16_t(block[0] | (block[1] << 8));
    uint16_t c1 = uint16_t(block[2] | (block[3] << 8));
    F4 pal[4];
    Bc1Palette(c0, c1, pal);
    for (int i = 0; i < 16; ++i) {
        int idx = (block[4 + i / 4] >> ((i % 4) * 2)) & 3;
        for (int c = 0; c < 4; ++c)
            rgba[i * 4 + c] = uint8_t(std::lround(Clamp255(pal[idx].c[c])));
    }
}

// --- BC7 mode 6 --------------------------------------------------------------
// Layout (LSB first): mode bits 0000001 (7), R0 R1 G0 G1 B0 B1 A0 A1
// (7 bits each), p0 p1 (1 bit each), indices: texel 0 in 3 bits
// (anchor, MSB implied 0), texels 1..15 in 4 bits. Total 128.
bool IsBc7Mode6(const uint8_t block[16]) {
    // Mode = position of the least-significant set bit; mode 6 has
    // bits 0..5 clear and bit 6 set.
    return (block[0] & 0x7F) == 0x40;
}

void EncodeBc7Block(const uint8_t rgba[64], uint8_t out[16]) {
    F4 pts[16];
    bool use[16];
    for (int i = 0; i < 16; ++i) {
        for (int c = 0; c < 4; ++c) pts[i].c[c] = rgba[i * 4 + c];
        use[i] = true;
    }
    F4 e0, e1;
    InitialEndpoints(pts, use, 4, e0, e1);

    uint8_t bestQ[2][4] = {};
    int bestP[2] = {0, 0};
    uint8_t bestIdx[16] = {};
    float bestErr = 1e30f;
    for (int iter = 0; iter < 8; ++iter) {
        uint8_t q[2][4];
        int p[2];
        QuantizeBc7Endpoint(e0, q[0], p[0]);
        QuantizeBc7Endpoint(e1, q[1], p[1]);
        F4 pal[16];
        F4 qe0 = ExpandBc7Endpoint(q[0], p[0]);
        F4 qe1 = ExpandBc7Endpoint(q[1], p[1]);
        for (int k = 0; k < 16; ++k)
            for (int c = 0; c < 4; ++c) {
                int w = kBc7Weights[k];
                pal[k].c[c] = (qe0.c[c] * (64 - w) + qe1.c[c] * w + 32) / 64.0f;
            }
        uint8_t idx[16];
        float t[16], err = 0;
        for (int i = 0; i < 16; ++i) {
            int best = 0;
            float bd = 1e30f;
            for (int k = 0; k < 16; ++k) {
                float d = Dist2(pts[i], pal[k], 4);
                if (d < bd) { bd = d; best = k; }
            }
            idx[i] = uint8_t(best);
            t[i] = kBc7Weights[best] / 64.0f;
            err += bd;
        }
        if (err < bestErr) {
            bestErr = err;
            std::memcpy(bestQ, q, sizeof(q));
            bestP[0] = p[0]; bestP[1] = p[1];
            std::memcpy(bestIdx, idx, 16);
            if (err < 1e-6f) break;
        }
        RefitEndpoints(pts, use, t, 4, e0, e1);
    }
    // Anchor constraint: texel 0's index is stored in 3 bits, so it
    // must be <= 7. Swapping endpoints maps index k -> 15-k.
    if (bestIdx[0] > 7) {
        for (int c = 0; c < 4; ++c) std::swap(bestQ[0][c], bestQ[1][c]);
        std::swap(bestP[0], bestP[1]);
        for (int i = 0; i < 16; ++i) bestIdx[i] = uint8_t(15 - bestIdx[i]);
    }
    std::memset(out, 0, 16);
    BitWriter w{out};
    w.Bits(0x40, 7); // mode 6
    for (int c = 0; c < 4; ++c) {
        w.Bits(bestQ[0][c], 7);
        w.Bits(bestQ[1][c], 7);
    }
    w.Bits(uint32_t(bestP[0]), 1);
    w.Bits(uint32_t(bestP[1]), 1);
    w.Bits(bestIdx[0], 3);
    for (int i = 1; i < 16; ++i) w.Bits(bestIdx[i], 4);
}

bool DecodeBc7Block(const uint8_t block[16], uint8_t rgba[64]) {
    if (!IsBc7Mode6(block)) return false;
    BitReader r{block};
    r.Bits(7); // mode
    uint8_t q[2][4];
    for (int c = 0; c < 4; ++c) {
        q[0][c] = uint8_t(r.Bits(7));
        q[1][c] = uint8_t(r.Bits(7));
    }
    int p0 = int(r.Bits(1)), p1 = int(r.Bits(1));
    F4 e0 = ExpandBc7Endpoint(q[0], p0);
    F4 e1 = ExpandBc7Endpoint(q[1], p1);
    uint8_t idx[16];
    idx[0] = uint8_t(r.Bits(3));
    for (int i = 1; i < 16; ++i) idx[i] = uint8_t(r.Bits(4));
    for (int i = 0; i < 16; ++i) {
        int w = kBc7Weights[idx[i]];
        for (int c = 0; c < 4; ++c) {
            float v = (e0.c[c] * (64 - w) + e1.c[c] * w + 32) / 64.0f;
            rgba[i * 4 + c] = uint8_t(std::lround(Clamp255(v)));
        }
    }
    return true;
}

// --- whole textures ----------------------------------------------------------
RgbaImage DownsampleHalf(const RgbaImage& src) {
    RgbaImage dst;
    if (!src.Valid()) return dst;
    dst.width = std::max(1u, src.width / 2);
    dst.height = std::max(1u, src.height / 2);
    dst.pixels.resize(size_t(dst.width) * dst.height * 4);
    // Linear-light averaging (gamma 2.2 approximation of sRGB).
    auto toLin = [](float v) { return std::pow(v / 255.0f, 2.2f); };
    auto toSrgb = [](float v) {
        return Clamp255(std::pow(std::max(0.0f, v), 1.0f / 2.2f) * 255.0f);
    };
    for (uint32_t y = 0; y < dst.height; ++y)
        for (uint32_t x = 0; x < dst.width; ++x) {
            float acc[4] = {};
            int n = 0;
            for (uint32_t dy = 0; dy < 2; ++dy)
                for (uint32_t dx = 0; dx < 2; ++dx) {
                    uint32_t sx = std::min(src.width - 1, x * 2 + dx);
                    uint32_t sy = std::min(src.height - 1, y * 2 + dy);
                    const uint8_t* t = src.Texel(sx, sy);
                    for (int c = 0; c < 3; ++c) acc[c] += toLin(t[c]);
                    acc[3] += t[3];
                    ++n;
                }
            uint8_t* o = dst.Texel(x, y);
            for (int c = 0; c < 3; ++c)
                o[c] = uint8_t(std::lround(toSrgb(acc[c] / n)));
            o[3] = uint8_t(std::lround(acc[3] / n));
        }
    return dst;
}

namespace {
void GatherBlock(const RgbaImage& img, uint32_t bx, uint32_t by,
                 uint8_t rgba[64]) {
    for (uint32_t y = 0; y < 4; ++y)
        for (uint32_t x = 0; x < 4; ++x) {
            uint32_t sx = std::min(img.width - 1, bx * 4 + x);
            uint32_t sy = std::min(img.height - 1, by * 4 + y);
            std::memcpy(&rgba[(y * 4 + x) * 4], img.Texel(sx, sy), 4);
        }
}
} // namespace

std::shared_ptr<TextureData> CompressRgba(const RgbaImage& src,
                                          PixelFormat format,
                                          bool generateMips, bool srgb,
                                          const std::string& name,
                                          std::string& error) {
    if (!src.Valid()) { error = "invalid source image"; return nullptr; }
    if (format != PixelFormat::BC1 && format != PixelFormat::BC7) {
        error = "CompressRgba only encodes BC1/BC7";
        return nullptr;
    }
    auto tex = std::make_shared<TextureData>();
    tex->name = name;
    tex->width = src.width;
    tex->height = src.height;
    tex->format = format;
    tex->srgb = srgb;
    uint32_t mipCount = 1;
    if (generateMips) {
        uint32_t s = std::max(src.width, src.height);
        while (s > 1) { s /= 2; ++mipCount; }
    }
    BuildMipTable(*tex, mipCount);
    tex->pixels.resize(tex->mips.back().offset + tex->mips.back().size);
    RgbaImage level = src;
    for (uint32_t m = 0; m < mipCount; ++m) {
        const MipLevel& mip = tex->mips[m];
        uint8_t* dst = tex->pixels.data() + mip.offset;
        uint32_t blocksX = (mip.width + 3) / 4;
        uint32_t blocksY = (mip.height + 3) / 4;
        uint32_t blockBytes = BlockBytes(format);
        for (uint32_t by = 0; by < blocksY; ++by)
            for (uint32_t bx = 0; bx < blocksX; ++bx) {
                uint8_t rgba[64];
                GatherBlock(level, bx, by, rgba);
                uint8_t* block = dst + (by * blocksX + bx) * blockBytes;
                if (format == PixelFormat::BC1) EncodeBc1Block(rgba, block);
                else EncodeBc7Block(rgba, block);
            }
        if (m + 1 < mipCount) level = DownsampleHalf(level);
    }
    return tex;
}

RgbaImage DecompressTexture(const TextureData& tex, uint32_t mip,
                            std::string& error) {
    RgbaImage img;
    if (mip >= tex.MipCount()) { error = "mip out of range"; return img; }
    const MipLevel& level = tex.mips[mip];
    const uint8_t* data = tex.MipData(mip);
    if (!data) { error = "missing mip data"; return img; }
    img.width = level.width;
    img.height = level.height;
    img.pixels.resize(size_t(img.width) * img.height * 4);
    if (tex.format == PixelFormat::BC1 || tex.format == PixelFormat::BC7) {
        uint32_t blocksX = (level.width + 3) / 4;
        uint32_t blocksY = (level.height + 3) / 4;
        uint32_t blockBytes = BlockBytes(tex.format);
        for (uint32_t by = 0; by < blocksY; ++by)
            for (uint32_t bx = 0; bx < blocksX; ++bx) {
                const uint8_t* block =
                    data + (by * blocksX + bx) * blockBytes;
                uint8_t rgba[64];
                if (tex.format == PixelFormat::BC1) {
                    DecodeBc1Block(block, rgba);
                } else if (!DecodeBc7Block(block, rgba)) {
                    error = "BC7 block is not mode 6 (unsupported)";
                    return RgbaImage{};
                }
                for (uint32_t y = 0; y < 4; ++y)
                    for (uint32_t x = 0; x < 4; ++x) {
                        uint32_t dx = bx * 4 + x, dy = by * 4 + y;
                        if (dx < img.width && dy < img.height)
                            std::memcpy(img.Texel(dx, dy),
                                        &rgba[(y * 4 + x) * 4], 4);
                    }
            }
        return img;
    }
    if (tex.format == PixelFormat::RGBA8 ||
        tex.format == PixelFormat::BGRA8 || tex.format == PixelFormat::R8) {
        for (uint32_t i = 0; i < img.width * img.height; ++i) {
            uint8_t* o = &img.pixels[size_t(i) * 4];
            if (tex.format == PixelFormat::R8) {
                o[0] = o[1] = o[2] = data[i];
                o[3] = 255;
            } else if (tex.format == PixelFormat::BGRA8) {
                o[0] = data[i * 4 + 2]; o[1] = data[i * 4 + 1];
                o[2] = data[i * 4 + 0]; o[3] = data[i * 4 + 3];
            } else {
                std::memcpy(o, data + i * 4, 4);
            }
        }
        return img;
    }
    error = "unsupported format for CPU decompression";
    return RgbaImage{};
}

RgbaImage TextureToRgba(const TextureData& tex, std::string& error) {
    return DecompressTexture(tex, 0, error);
}

std::shared_ptr<TextureData> RgbaToTexture(const RgbaImage& src,
                                           bool generateMips, bool srgb,
                                           const std::string& name) {
    if (!src.Valid()) return nullptr;
    auto tex = std::make_shared<TextureData>();
    tex->name = name;
    tex->width = src.width;
    tex->height = src.height;
    tex->format = PixelFormat::RGBA8;
    tex->srgb = srgb;
    uint32_t mipCount = 1;
    if (generateMips) {
        uint32_t s = std::max(src.width, src.height);
        while (s > 1) { s /= 2; ++mipCount; }
    }
    BuildMipTable(*tex, mipCount);
    tex->pixels.resize(tex->mips.back().offset + tex->mips.back().size);
    RgbaImage level = src;
    for (uint32_t m = 0; m < mipCount; ++m) {
        std::memcpy(tex->pixels.data() + tex->mips[m].offset,
                    level.pixels.data(),
                    size_t(level.width) * level.height * 4);
        if (m + 1 < mipCount) level = DownsampleHalf(level);
    }
    return tex;
}

double ImagePsnr(const RgbaImage& a, const RgbaImage& b, bool includeAlpha) {
    if (!a.Valid() || !b.Valid() || a.width != b.width ||
        a.height != b.height)
        return 0.0;
    double sse = 0;
    size_t n = 0;
    int channels = includeAlpha ? 4 : 3;
    for (size_t i = 0; i < size_t(a.width) * a.height; ++i)
        for (int c = 0; c < channels; ++c) {
            double d = double(a.pixels[i * 4 + c]) - b.pixels[i * 4 + c];
            sse += d * d;
            ++n;
        }
    if (sse <= 0) return 99.0;
    double mse = sse / double(n);
    return 10.0 * std::log10(255.0 * 255.0 / mse);
}

double ImageMae(const RgbaImage& a, const RgbaImage& b) {
    if (!a.Valid() || !b.Valid() || a.width != b.width ||
        a.height != b.height)
        return 255.0;
    double sum = 0;
    size_t n = size_t(a.width) * a.height * 4;
    for (size_t i = 0; i < n; ++i)
        sum += std::fabs(double(a.pixels[i]) - b.pixels[i]);
    return sum / double(n);
}

} // namespace ne::assets
