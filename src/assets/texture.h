// texture.h - CPU-side image data + CoD4 .iwi and DDS decoding.
// The renderer uploads TextureData to DX11; this layer knows formats.
#pragma once

#include "../platform/filesystem.h"

#include <cstdint>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

namespace ne::assets {

enum class PixelFormat : uint8_t {
    Unknown,
    RGBA8, BGRA8, R8, RG8,
    BC1, // DXT1
    BC2, // DXT3
    BC3, // DXT5
    BC4, BC5, BC7,
};

inline uint32_t BlockBytes(PixelFormat f) {
    switch (f) {
    case PixelFormat::BC1: case PixelFormat::BC4: return 8;
    case PixelFormat::BC2: case PixelFormat::BC3:
    case PixelFormat::BC5: case PixelFormat::BC7: return 16;
    default: return 0;
    }
}
inline bool IsCompressed(PixelFormat f) { return BlockBytes(f) != 0; }
inline uint32_t BytesPerPixel(PixelFormat f) {
    switch (f) {
    case PixelFormat::RGBA8: case PixelFormat::BGRA8: return 4;
    case PixelFormat::RG8: return 2;
    case PixelFormat::R8: return 1;
    default: return 0;
    }
}

struct MipLevel {
    uint32_t width = 0, height = 0;
    uint32_t offset = 0; // into TextureData::pixels
    uint32_t size = 0;
};

struct TextureData {
    uint32_t width = 0, height = 0;
    PixelFormat format = PixelFormat::Unknown;
    bool srgb = true;
    bool cubemap = false;
    std::vector<MipLevel> mips;   // per face when cubemap (6x)
    std::vector<uint8_t> pixels;
    std::string name;

    uint32_t MipCount() const {
        return cubemap ? uint32_t(mips.size() / 6) : uint32_t(mips.size());
    }
    const uint8_t* MipData(uint32_t mip, uint32_t face = 0) const {
        uint32_t i = cubemap ? face * MipCount() + mip : mip;
        return i < mips.size() ? pixels.data() + mips[i].offset : nullptr;
    }
};

inline uint32_t MipSizeBytes(uint32_t w, uint32_t h, PixelFormat f) {
    if (IsCompressed(f))
        return ((w + 3) / 4) * ((h + 3) / 4) * BlockBytes(f);
    return w * h * BytesPerPixel(f);
}

// Row pitch for one mip level (DX11 SysMemPitch): compressed rows
// are block rows, uncompressed rows are width * bytes-per-pixel.
inline uint32_t RowPitchBytes(uint32_t w, PixelFormat f) {
    if (IsCompressed(f)) return ((w + 3) / 4) * BlockBytes(f);
    return w * BytesPerPixel(f);
}

// Structural validation before GPU upload: dimensions, format, mip
// table shape (6 faces when cubemap), and every mip's byte range
// inside pixels. Decoders produce best-effort data; the uploader
// must never read out of bounds on a malformed zone.
inline bool ValidateTextureData(const TextureData& t, std::string& error) {
    if (t.width == 0 || t.height == 0) {
        error = "zero dimensions";
        return false;
    }
    if (t.format == PixelFormat::Unknown) {
        error = "unknown pixel format";
        return false;
    }
    uint32_t mipCount = t.MipCount();
    if (mipCount == 0 || t.mips.size() != mipCount * (t.cubemap ? 6u : 1u)) {
        error = "bad mip table";
        return false;
    }
    // Mip chain cannot exceed the full chain for the base size.
    uint32_t maxMips = 1;
    for (uint32_t s = t.width > t.height ? t.width : t.height; s > 1; s /= 2)
        ++maxMips;
    if (mipCount > maxMips) {
        error = "mip count exceeds dimensions";
        return false;
    }
    for (const MipLevel& mip : t.mips) {
        if (mip.width == 0 || mip.height == 0 ||
            mip.size < MipSizeBytes(mip.width, mip.height, t.format) ||
            uint64_t(mip.offset) + mip.size > t.pixels.size()) {
            error = "mip level out of bounds";
            return false;
        }
    }
    return true;
}

inline void BuildMipTable(TextureData& t, uint32_t mipCount) {
    t.mips.clear();
    uint32_t faces = t.cubemap ? 6 : 1;
    uint32_t offset = 0;
    for (uint32_t face = 0; face < faces; ++face) {
        uint32_t w = t.width, h = t.height;
        for (uint32_t m = 0; m < mipCount; ++m) {
            MipLevel level{w, h, offset, MipSizeBytes(w, h, t.format)};
            offset += level.size;
            t.mips.push_back(level);
            w = w > 1 ? w / 2 : 1;
            h = h > 1 ? h / 2 : 1;
        }
    }
}

// --- CoD4 .iwi ---------------------------------------------------------------
// Retail GfxImageFileHeader (KisakCOD src/gfx_d3d/r_image.h:139,
// 28 bytes): tag[3], version, format, flags, dimensions[3],
// fileSizeForPicmip[4]. The last field is NOT mip offsets:
// fileSizeForPicmip[0] == whole file size, [p] == size when the
// largest p mips are dropped (r_image_load_obj.cpp:465-473).
// Pixel data follows the header sequentially, SMALLEST mip first,
// faces inner per mip (Image_LoadDxtc r_image_load_obj.cpp:385-400,
// Image_LoadBitmap :540-575). Mip count from dimensions unless
// IMG_FLAG_NOMIPMAPS (r_imagedecode.cpp:419). Treating the picmip
// sizes as offsets copied wrong regions into every mip -- the
// washed/glitchy lobby textures (Charles 2026-12-29).
// Format enum r_image.h:24: 1 RGBA, 2 RGB, 3 luminance+alpha,
// 4 luminance, 5 alpha, 0x0B DXT1, 0x0C DXT3, 0x0D DXT5, 0x0E DXN.
// Flags r_image.h:44: 1 NOPICMIP, 2 NOMIPMAPS, 4 CUBEMAP.
struct IwiHeader {
    char magic[3];
    uint8_t version;
    uint8_t format;
    uint8_t flags;
    uint16_t width;
    uint16_t height;
    uint16_t depth;
    uint32_t fileSizeForPicmip[4];
};

inline std::shared_ptr<TextureData> DecodeIwi(
    const std::string& name, const platform::FileData& file,
    std::string& error) {
    if (file.bytes.size() < sizeof(IwiHeader) ||
        std::memcmp(file.bytes.data(), "IWi", 3) != 0) {
        error = "not an iwi: " + name;
        return nullptr;
    }
    IwiHeader hdr;
    std::memcpy(&hdr, file.bytes.data(), sizeof(hdr));
    if (hdr.width == 0 || hdr.height == 0) {
        error = "iwi zero dimensions: " + name;
        return nullptr;
    }
    auto tex = std::make_shared<TextureData>();
    tex->name = name;
    tex->width = hdr.width;
    tex->height = hdr.height;
    tex->cubemap = (hdr.flags & 0x04) != 0;
    // Source bytes per pixel for uncompressed formats; RGB expands
    // BGR -> BGRA (retail Image_ExpandBgr), RGBA is stored BGRA
    // (D3DFMT_A8R8G8B8 memory order).
    uint32_t srcBpp = 0;
    switch (hdr.format) {
    case 0x0B: tex->format = PixelFormat::BC1; break;
    case 0x0C: tex->format = PixelFormat::BC2; break;
    case 0x0D: tex->format = PixelFormat::BC3; break;
    case 0x0E: tex->format = PixelFormat::BC5; break;
    case 0x01: tex->format = PixelFormat::BGRA8; srcBpp = 4; break;
    case 0x02: tex->format = PixelFormat::BGRA8; srcBpp = 3; break;
    case 0x03: tex->format = PixelFormat::RG8;   srcBpp = 2; break;
    case 0x04: case 0x05:
        tex->format = PixelFormat::R8; srcBpp = 1; break;
    default:
        error = "unsupported iwi format " + std::to_string(hdr.format);
        return nullptr;
    }
    uint32_t mipCount = 1;
    if (!(hdr.flags & 0x02)) { // !IMG_FLAG_NOMIPMAPS
        uint32_t w = hdr.width, h = hdr.height;
        while (w > 1 || h > 1) {
            w = w >> 1 > 1 ? w >> 1 : 1;
            h = h >> 1 > 1 ? h >> 1 : 1;
            ++mipCount;
        }
    }
    BuildMipTable(*tex, mipCount);
    tex->pixels.assign(tex->mips.back().offset + tex->mips.back().size, 0);
    const uint32_t faces = tex->cubemap ? 6 : 1;
    size_t src = sizeof(IwiHeader);
    // Smallest mip first; per mip, all faces (retail loop order).
    for (uint32_t m = mipCount; m-- > 0;) {
        uint32_t mw = hdr.width >> m > 1 ? hdr.width >> m : 1;
        uint32_t mh = hdr.height >> m > 1 ? hdr.height >> m : 1;
        for (uint32_t face = 0; face < faces; ++face) {
            const MipLevel& level = tex->mips[face * mipCount + m];
            uint8_t* dst = tex->pixels.data() + level.offset;
            if (srcBpp == 0 || srcBpp == BytesPerPixel(tex->format)) {
                size_t n = level.size;
                if (src + n > file.bytes.size())
                    n = src < file.bytes.size()
                            ? file.bytes.size() - src : 0;
                std::memcpy(dst, file.bytes.data() + src, n);
                src += level.size;
            } else { // RGB 3 -> BGRA 4 expansion
                size_t count = size_t(mw) * mh;
                for (size_t i = 0; i < count; ++i) {
                    size_t s = src + i * 3;
                    if (s + 2 >= file.bytes.size()) break;
                    dst[i * 4 + 0] = file.bytes[s + 0];
                    dst[i * 4 + 1] = file.bytes[s + 1];
                    dst[i * 4 + 2] = file.bytes[s + 2];
                    dst[i * 4 + 3] = 255;
                }
                src += count * 3;
            }
        }
    }
    return tex;
}

// --- DDS ---------------------------------------------------------------------
struct DdsHeader {
    uint32_t magic; // 'DDS '
    uint32_t size, flags, height, width, pitchOrLinear, depth, mipCount;
    uint32_t reserved[11];
    struct { uint32_t size, flags, fourCC, rgbBits, rMask, gMask, bMask, aMask; } pf;
    uint32_t caps, caps2, caps3, caps4, reserved2;
};

inline std::shared_ptr<TextureData> DecodeDds(
    const std::string& name, const platform::FileData& file,
    std::string& error) {
    if (file.bytes.size() < sizeof(DdsHeader) + 4) {
        error = "not a dds: " + name;
        return nullptr;
    }
    DdsHeader hdr;
    std::memcpy(&hdr, file.bytes.data(), sizeof(hdr));
    if (hdr.magic != 0x20534444u) { error = "bad dds magic"; return nullptr; }
    auto tex = std::make_shared<TextureData>();
    tex->name = name;
    tex->width = hdr.width;
    tex->height = hdr.height;
    tex->cubemap = (hdr.caps2 & 0x200) != 0; // DDSCAPS2_CUBEMAP
    auto fourCC = [&](const char* s) {
        return hdr.pf.fourCC == (uint32_t(s[0]) | uint32_t(s[1]) << 8 |
                                 uint32_t(s[2]) << 16 | uint32_t(s[3]) << 24);
    };
    if (fourCC("DXT1")) tex->format = PixelFormat::BC1;
    else if (fourCC("DXT3")) tex->format = PixelFormat::BC2;
    else if (fourCC("DXT5")) tex->format = PixelFormat::BC3;
    else if (fourCC("ATI1")) tex->format = PixelFormat::BC4;
    else if (fourCC("ATI2")) tex->format = PixelFormat::BC5;
    else if (hdr.pf.rgbBits == 32) tex->format = PixelFormat::BGRA8;
    else if (hdr.pf.rgbBits == 8) tex->format = PixelFormat::R8;
    else { error = "unsupported dds format"; return nullptr; }

    uint32_t mipCount = hdr.mipCount ? hdr.mipCount : 1;
    BuildMipTable(*tex, mipCount);
    size_t total = tex->mips.back().offset + tex->mips.back().size;
    tex->pixels.resize(total);
    size_t avail = file.bytes.size() - sizeof(DdsHeader);
    std::memcpy(tex->pixels.data(), file.bytes.data() + sizeof(DdsHeader),
                total < avail ? total : avail);
    return tex;
}

// Solid-color / checkerboard fallback so missing textures are visible,
// never a crash (lobby must always render something).
inline std::shared_ptr<TextureData> MakeCheckerboard(
    uint32_t size = 64, uint32_t c0 = 0xFFFF00FF, uint32_t c1 = 0xFF000000) {
    auto tex = std::make_shared<TextureData>();
    tex->width = tex->height = size;
    tex->format = PixelFormat::RGBA8;
    BuildMipTable(*tex, 1);
    tex->pixels.resize(size * size * 4);
    for (uint32_t y = 0; y < size; ++y)
        for (uint32_t x = 0; x < size; ++x) {
            uint32_t c = ((x / 8 + y / 8) & 1) ? c0 : c1;
            std::memcpy(&tex->pixels[(y * size + x) * 4], &c, 4);
        }
    return tex;
}

} // namespace ne::assets
