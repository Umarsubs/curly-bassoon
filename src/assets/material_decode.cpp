// material_decode.cpp - see material_decode.h.
#include <assets/material_decode.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>

namespace ne::assets {
namespace {

struct Reader {
    const ff::Zone& zone;
    bool Ok(uint32_t off, size_t count) const {
        return size_t(off) + count <= zone.Size() &&
               size_t(off) + count >= off;
    }
    uint8_t U8(uint32_t off) const { return Ok(off, 1) ? zone.Data()[off] : 0; }
    uint16_t U16(uint32_t off) const {
        if (!Ok(off, 2)) return 0;
        const uint8_t* p = zone.Data() + off;
        return uint16_t(p[0] | (p[1] << 8));
    }
    uint32_t U32(uint32_t off) const {
        uint32_t v = 0; zone.ReadU32(off, v); return v;
    }
    float F32(uint32_t off) const {
        uint32_t bits = U32(off); float f;
        std::memcpy(&f, &bits, 4);
        return std::isfinite(f) ? f : 0.0f;
    }
    bool IsFollow(uint32_t fixup) const {
        return fixup == ff::kPtrFollow || fixup == ff::kPtrTemp;
    }
    bool Ptr(uint32_t fixup, uint32_t inlineCursor, uint32_t& out) const {
        if (IsFollow(fixup)) { out = inlineCursor; return Ok(out, 1); }
        if (fixup == 0) return false;
        return zone.ResolvePtr(fixup, out);
    }
    // String field: follow pointers store the string at inlineCursor.
    std::string Name(uint32_t fixup, uint32_t inlineCursor,
                     uint32_t& consumed) const {
        consumed = 0;
        uint32_t off;
        if (!Ptr(fixup, inlineCursor, off)) return {};
        std::string s;
        if (!zone.ReadCString(off, s) || s.size() > 512) return {};
        if (IsFollow(fixup)) consumed = uint32_t(s.size()) + 1;
        return s;
    }
};

void Warn(std::string* warnings, const std::string& msg) {
    if (!warnings) return;
    if (!warnings->empty()) *warnings += "; ";
    *warnings += msg;
}

constexpr uint32_t kMaterialSize = 80;
constexpr uint32_t kTextureDefSize = 12;
constexpr uint32_t kConstantDefSize = 32;
constexpr uint32_t kTechniqueSetSize = 148;
constexpr uint32_t kGfxImageSize = 36;
constexpr uint32_t kLoadDefHeader = 16;
constexpr uint32_t kTechniqueUnlit = 4;
constexpr uint32_t kTechniqueLit = 7;
constexpr uint8_t kTsColorMap = 2;
constexpr uint8_t kTsNormalMap = 5;
constexpr uint8_t kTsSpecularMap = 8;
constexpr uint8_t kTsWaterMap = 11;

std::string BaseName(const std::string& path) {
    size_t slash = path.find_last_of("/\\");
    return slash == std::string::npos ? path : path.substr(slash + 1);
}

std::string StripIwiExt(std::string name) {
    if (name.size() > 4 &&
        (name.compare(name.size() - 4, 4, ".iwi") == 0 ||
         name.compare(name.size() - 4, 4, ".IWI") == 0))
        name.resize(name.size() - 4);
    return name;
}

platform::FileData ReadFileBytes(const std::string& path) {
    std::ifstream in(path, std::ios::binary | std::ios::ate);
    if (!in) return {};
    std::streamoff size = in.tellg();
    if (size <= 0 || size > 256 * 1024 * 1024) return {};
    platform::FileData data;
    data.bytes.resize(size_t(size));
    in.seekg(0);
    in.read(reinterpret_cast<char*>(data.bytes.data()), size);
    if (!in) return {};
    return data;
}

// D3DFORMAT -> PixelFormat. FourCC formats store the code directly.
PixelFormat D3dFormatToPixel(uint32_t format) {
    auto fourcc = [](const char* s) {
        return uint32_t(uint8_t(s[0])) | uint32_t(uint8_t(s[1])) << 8 |
               uint32_t(uint8_t(s[2])) << 16 | uint32_t(uint8_t(s[3])) << 24;
    };
    if (format == fourcc("DXT1")) return PixelFormat::BC1;
    if (format == fourcc("DXT3")) return PixelFormat::BC2;
    if (format == fourcc("DXT5")) return PixelFormat::BC3;
    if (format == fourcc("ATI1")) return PixelFormat::BC4;
    if (format == fourcc("ATI2")) return PixelFormat::BC5;
    switch (format) {
    case 21: // A8R8G8B8 (BGRA byte order on disk)
    case 22: // X8R8G8B8
        return PixelFormat::BGRA8;
    case 28: // A8
    case 50: // L8
        return PixelFormat::R8;
    case 51: // A8L8
    case 60: // V8U8
        return PixelFormat::RG8;
    default:
        return PixelFormat::Unknown;
    }
}

std::string D3dFormatName(uint32_t format) {
    char fourcc[5] = {};
    bool printable = true;
    for (int i = 0; i < 4; ++i) {
        char c = char((format >> (8 * i)) & 0xFF);
        fourcc[i] = c;
        if (c < 0x20 || c > 0x7E) printable = false;
    }
    if (printable && D3dFormatToPixel(format) != PixelFormat::Unknown)
        return fourcc;
    switch (format) {
    case 21: return "A8R8G8B8";
    case 22: return "X8R8G8B8";
    case 28: return "A8";
    case 50: return "L8";
    case 51: return "A8L8";
    case 60: return "V8U8";
    default: return "fmt" + std::to_string(format);
    }
}

// Embedded pixels from a GfxImageLoadDef at `off`. Returns nullptr +
// warning on implausible data; consumed = header + resourceSize.
std::shared_ptr<TextureData> DecodeLoadDef(const Reader& r, uint32_t off,
                                           const std::string& imageName,
                                           bool cubemap, uint32_t& consumed,
                                           std::string* warnings,
                                           uint32_t headerWidth = 0,
                                           uint32_t headerHeight = 0,
                                           std::string* formatName = nullptr,
                                           uint32_t* levelCountOut = nullptr,
                                           uint32_t* resourceSizeOut = nullptr) {
    consumed = 0;
    if (!r.Ok(off, kLoadDefHeader)) {
        Warn(warnings, "image '" + imageName + "' loadDef out of bounds");
        return nullptr;
    }
    uint32_t levelCount = r.U8(off);
    uint32_t flags = r.U8(off + 1);
    int32_t width = int16_t(r.U16(off + 2));
    int32_t height = int16_t(r.U16(off + 4));
    int32_t depth = int16_t(r.U16(off + 6));
    uint32_t format = r.U32(off + 8);
    int32_t resourceSize = int32_t(r.U32(off + 12));
    if (formatName) *formatName = D3dFormatName(format);
    if (levelCountOut) *levelCountOut = levelCount;
    if (resourceSizeOut)
        *resourceSizeOut = resourceSize > 0 ? uint32_t(resourceSize) : 0;
    // Cursor MUST advance past the inline loadDef even when its
    // contents are rejected: consumed=0 here desynced every later
    // texture slot in the material (Charles log: specular loadDef
    // implausible, then normalMap/colorMap "gfximage header
    // implausible" reading loadDef pixel bytes as a header).
    // delayLoadPixels images (the retail norm for character/world
    // textures) stream ONLY the 16B loadDef header with
    // resourceSize=0; pixels live in main/*.iwd images/<name>.iwi
    // (KisakCOD Load_GfxTextureLoad -> Load_GfxImageLoadDef always
    // streams 16 + resourceSize; Load_Texture then delay-loads).
    // resourceSize==0 is therefore sane and consumed=16, NOT 0.
    bool resourceSane = resourceSize >= 0 &&
                        resourceSize <= 256 * 1024 * 1024 &&
                        r.Ok(off + kLoadDefHeader, size_t(resourceSize));
    if (resourceSane) consumed = kLoadDefHeader + uint32_t(resourceSize);
    // Header dims are authoritative when loadDef dims look wrong
    // (generated ~...~hash images); levelCount 0/>16 is clamped by
    // the mip-fit loop below instead of rejecting the image.
    if ((width <= 0 || width > 16384) && headerWidth > 0 &&
        headerWidth <= 16384)
        width = int32_t(headerWidth);
    if ((height <= 0 || height > 16384) && headerHeight > 0 &&
        headerHeight <= 16384)
        height = int32_t(headerHeight);
    if (resourceSane && resourceSize == 0) {
        // Delay-load: no inline pixels by design. Caller resolves
        // the image name against external .iwi (main/*.iwd).
        return nullptr;
    }
    if (width <= 0 || height <= 0 || width > 16384 || height > 16384 ||
        !resourceSane) {
        Warn(warnings, "image '" + imageName + "' loadDef implausible"
                       " (levels " + std::to_string(levelCount) +
                       " flags " + std::to_string(flags) + " dims " +
                       std::to_string(width) + "x" +
                       std::to_string(height) + "x" +
                       std::to_string(depth) + " format " +
                       D3dFormatName(format) + " resourceSize " +
                       std::to_string(resourceSize) + ")");
        return nullptr;
    }
    PixelFormat pixelFormat = D3dFormatToPixel(format);
    if (pixelFormat == PixelFormat::Unknown) {
        Warn(warnings, "image '" + imageName + "' unsupported D3DFORMAT " +
                           D3dFormatName(format) + " (" +
                           std::to_string(format) + ") dims " +
                           std::to_string(width) + "x" +
                           std::to_string(height));
        return nullptr;
    }
    auto tex = std::make_shared<TextureData>();
    tex->name = imageName;
    tex->width = uint32_t(width);
    tex->height = uint32_t(height);
    tex->format = pixelFormat;
    tex->cubemap = cubemap;
    // Shrink the mip chain until it fits the stored resource; retail
    // picmip may have dropped the largest levels from the zone.
    // levelCount 0 or >16: derive the full chain for the dims and
    // let the fit loop trim it to resourceSize.
    uint32_t levels = levelCount;
    if (levels == 0 || levels > 16) {
        levels = 1;
        uint32_t w = tex->width, h = tex->height;
        while ((w > 1 || h > 1) && levels < 16) {
            w = std::max(1u, w / 2); h = std::max(1u, h / 2);
            ++levels;
        }
    }
    while (levels > 1) {
        BuildMipTable(*tex, levels);
        size_t total = tex->mips.back().offset + tex->mips.back().size;
        if (total <= size_t(resourceSize)) break;
        --levels;
    }
    BuildMipTable(*tex, levels);
    size_t total = tex->mips.back().offset + tex->mips.back().size;
    if (total > size_t(resourceSize)) {
        Warn(warnings, "image '" + imageName + "' pixels truncated (" +
                           std::to_string(resourceSize) + " < " +
                           std::to_string(total) + ", " +
                           std::to_string(width) + "x" +
                           std::to_string(height) + " " +
                           D3dFormatName(format) + ")");
        return nullptr;
    }
    if (levels != levelCount)
        Warn(warnings, "image '" + imageName + "' mip chain trimmed " +
                           std::to_string(levelCount) + " -> " +
                           std::to_string(levels));
    tex->pixels.resize(total);
    std::memcpy(tex->pixels.data(), r.zone.Data() + off + kLoadDefHeader,
                total);
    return tex;
}

// Decode a GfxImage header at `off`. When the header itself was
// stored inline (follow pointer from a texture table), *inlineEnd
// receives the offset just past its inline name/loadDef data so the
// caller can continue its cursor; otherwise it is left untouched.
std::shared_ptr<DecodedImage> DecodeImageAt(const ff::Zone& zone,
                                            uint32_t off,
                                            const ImageSearchRoots& roots,
                                            std::string& error,
                                            std::string* warnings,
                                            uint32_t* inlineEnd) {
    Reader r{zone};
    if (!r.Ok(off, kGfxImageSize)) {
        error = "gfximage header out of bounds";
        return nullptr;
    }
    auto image = std::make_shared<DecodedImage>();
    image->mapType = r.U32(off);
    image->semantic = r.U8(off + 11);
    image->width = r.U16(off + 24);
    image->height = r.U16(off + 26);
    image->depth = r.U16(off + 28);
    image->category = r.U8(off + 30);
    image->delayLoadPixels = r.U8(off + 31) != 0;
    if (image->mapType > 5 || image->width > 16384 ||
        image->height > 16384) {
        // Do NOT bail: the inline name/loadDef still follow the
        // 36B header in stream order, and returning early left the
        // caller's cursor on this header, cascading "header
        // implausible" into every later slot. Parse on; the name
        // alone enables the external .iwi/.iwd lookup.
        Warn(warnings, "gfximage header implausible (mapType " +
                           std::to_string(image->mapType) + " dims " +
                           std::to_string(image->width) + "x" +
                           std::to_string(image->height) +
                           " semantic " +
                           std::to_string(image->semantic) + ")");
        if (image->width > 16384) image->width = 0;
        if (image->height > 16384) image->height = 0;
    }
    uint32_t cursor = off + kGfxImageSize;
    uint32_t consumed = 0;
    image->name = r.Name(r.U32(off + 32), cursor, consumed);
    cursor += consumed;

    uint32_t textureFixup = r.U32(off + 4);
    if (textureFixup != 0) {
        uint32_t loadDefOff = 0;
        if (r.Ptr(textureFixup, cursor, loadDefOff)) {
            uint32_t loadConsumed = 0;
            image->texture = DecodeLoadDef(
                r, loadDefOff, image->name, image->mapType == 5,
                loadConsumed, warnings, image->width, image->height,
                &image->formatName, &image->loadDefLevels,
                &image->loadDefResourceSize);
            if (image->texture) {
                image->embedded = true;
                if (image->width == 0) image->width = uint16_t(image->texture->width);
                if (image->height == 0) image->height = uint16_t(image->texture->height);
            }
            if (r.IsFollow(textureFixup)) cursor += loadConsumed;
        } else {
            Warn(warnings, "image '" + image->name +
                               "' loadDef pointer unresolvable");
        }
    }
    if (inlineEnd) *inlineEnd = cursor;

    if (!image->texture && !image->name.empty() && !roots.empty()) {
        std::string extError;
        image->texture = LoadExternalIwi(image->name, roots, extError);
        if (!image->texture)
            Warn(warnings, "image '" + image->name +
                               "' has no embedded pixels and no external "
                               ".iwi (" + extError + ")");
    }
    return image;
}

std::string SlotNameFor(uint32_t nameHash, uint8_t semantic, size_t index) {
    static const char* kKnown[] = {
        "colorMap", "normalMap", "specularMap", "detailMap",
        "detailNormalMap", "occlusionMap", "envMap", "lightMap",
        "waterMap", "colorMap1", "colorMap2", "normalMap1",
    };
    for (const char* known : kKnown)
        if (MaterialNameHash(known) == nameHash) return known;
    switch (semantic) {
    case kTsColorMap: return "colorMap";
    case kTsNormalMap: return "normalMap";
    case kTsSpecularMap: return "specularMap";
    case kTsWaterMap: return "waterMap";
    default: return "texture" + std::to_string(index);
    }
}

// Derive blend/cull/alpha-test/depth-write from GfxStateBits.
// loadBits[0]: srcBlend[0:4] dstBlend[4:8] blendOp[8:11]
//              alphaTest[12:14] cull[14:16] (r_state.h GFXS0_*)
// loadBits[1]: depthWrite bit0 (GFXS1_DEPTHWRITE)
// Blend factors index the retail blend table (0=zero, 1=one,
// 2=srcColor, 3=invSrcColor, 4=srcAlpha, 5=invSrcAlpha, ...);
// raw bits are preserved on DecodedMaterial for verification.
void DeriveState(MaterialDef& def, uint32_t bits0, uint32_t bits1) {
    uint32_t src = bits0 & 0xF;
    uint32_t dst = (bits0 >> 4) & 0xF;
    uint32_t alphaTest = (bits0 >> 12) & 0x3;
    uint32_t cull = (bits0 >> 14) & 0x3;
    constexpr uint32_t kZero = 0, kOne = 1, kInvSrcAlpha = 5;
    if (src == kOne && dst == kOne)
        def.blend = BlendMode::Additive;
    else if (dst == kInvSrcAlpha || (src != kOne && dst != kZero) ||
             (src == kOne && dst != kZero && dst != kOne))
        def.blend = BlendMode::AlphaBlend;
    else if (alphaTest != 0)
        def.blend = BlendMode::AlphaTest;
    else
        def.blend = BlendMode::Opaque;
    // Alpha-test materials often also carry blend bits for the
    // depth prepass entry; GE_128 (3) with opaque blending is the
    // classic cutout case handled above.
    def.alphaTestRef = alphaTest == 1 ? 0.0f : 0.5f;
    def.cull = cull == 1 ? CullMode::None
               : cull == 3 ? CullMode::Front
                           : CullMode::Back;
    def.depthWrite = (bits1 & 0x1) != 0;
}

} // namespace

uint32_t MaterialNameHash(const std::string& name) {
    uint32_t hash = 0;
    for (char c : name)
        hash = (uint32_t(uint8_t(c)) | 0x20) ^ (33 * hash);
    return hash;
}

namespace {

// Retail external images live in .iwd archives (zip): main/iw_*.iwd
// contains images/<name>.iwi (KisakCOD Image_LoadFromFileWithReader:
// "images/" + name + ".iwi" through the FS, which searches iwd).
// Loose raw/images/*.iwi only exists in mod-tools installs, which is
// why every external lookup missed on Charles's PC.
struct IwdEntry {
    uint32_t method = 0;        // 0 stored, 8 deflate
    uint32_t compressed = 0;
    uint32_t uncompressed = 0;
    uint32_t localOffset = 0;   // local header offset in archive
};
using IwdIndex = std::map<std::string, IwdEntry>; // lowercase path

uint32_t ZipU32(const uint8_t* p) {
    return uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 |
           uint32_t(p[3]) << 24;
}
uint16_t ZipU16(const uint8_t* p) {
    return uint16_t(p[0] | (p[1] << 8));
}
std::string Lower(std::string s) {
    for (char& c : s) c = char(std::tolower(uint8_t(c)));
    return s;
}

// Central-directory index of one .iwd, cached process-wide (iw_*.iwd
// are tens of MB; only the tail + central directory are read).
const IwdIndex* IwdIndexFor(const std::string& archivePath) {
    static std::mutex mutex;
    static std::map<std::string, IwdIndex> cache;
    std::lock_guard<std::mutex> lock(mutex);
    auto it = cache.find(archivePath);
    if (it != cache.end()) return &it->second;
    IwdIndex index;
    std::ifstream in(archivePath, std::ios::binary | std::ios::ate);
    if (in) {
        std::streamoff size = in.tellg();
        const std::streamoff tailSize =
            std::min<std::streamoff>(size, 22 + 65536);
        if (size >= 22 && tailSize >= 22) {
            std::vector<uint8_t> tail; tail.resize(size_t(tailSize));
            in.seekg(size - tailSize);
            in.read(reinterpret_cast<char*>(tail.data()), tailSize);
            // Find End Of Central Directory (PK\x05\x06), scan back.
            int64_t eocd = -1;
            for (int64_t i = int64_t(tail.size()) - 22; i >= 0; --i) {
                if (ZipU32(&tail[size_t(i)]) == 0x06054b50u) {
                    eocd = i;
                    break;
                }
            }
            if (eocd >= 0) {
                uint32_t cdSize = ZipU32(&tail[size_t(eocd) + 12]);
                uint32_t cdOff = ZipU32(&tail[size_t(eocd) + 16]);
                if (cdSize <= 64u * 1024 * 1024 &&
                    uint64_t(cdOff) + cdSize <= uint64_t(size)) {
                    std::vector<uint8_t> cd; cd.resize(cdSize);
                    in.seekg(cdOff);
                    in.read(reinterpret_cast<char*>(cd.data()), cdSize);
                    size_t pos = 0;
                    while (pos + 46 <= cd.size() &&
                           ZipU32(&cd[pos]) == 0x02014b50u) {
                        IwdEntry entry;
                        entry.method = ZipU16(&cd[pos + 10]);
                        entry.compressed = ZipU32(&cd[pos + 20]);
                        entry.uncompressed = ZipU32(&cd[pos + 24]);
                        uint32_t nameLen = ZipU16(&cd[pos + 28]);
                        uint32_t extraLen = ZipU16(&cd[pos + 30]);
                        uint32_t commentLen = ZipU16(&cd[pos + 32]);
                        entry.localOffset = ZipU32(&cd[pos + 42]);
                        if (pos + 46 + nameLen > cd.size()) break;
                        std::string name(
                            reinterpret_cast<const char*>(&cd[pos + 46]),
                            nameLen);
                        for (char& c : name)
                            if (c == '\\') c = '/';
                        index[Lower(name)] = entry;
                        pos += 46 + nameLen + extraLen + commentLen;
                    }
                }
            }
        }
    }
    auto inserted = cache.emplace(archivePath, std::move(index));
    return &inserted.first->second;
}

bool ReadIwdEntry(const std::string& archivePath, const IwdEntry& entry,
                  platform::FileData& out) {
    if (entry.uncompressed == 0 ||
        entry.uncompressed > 256u * 1024 * 1024 ||
        entry.compressed > 256u * 1024 * 1024)
        return false;
    std::ifstream in(archivePath, std::ios::binary);
    if (!in) return false;
    in.seekg(entry.localOffset);
    uint8_t header[30];
    in.read(reinterpret_cast<char*>(header), 30);
    if (!in || ZipU32(header) != 0x04034b50u) return false;
    uint32_t nameLen = ZipU16(header + 26);
    uint32_t extraLen = ZipU16(header + 28);
    in.seekg(entry.localOffset + 30 + nameLen + extraLen);
    std::vector<uint8_t> packed(entry.compressed);
    in.read(reinterpret_cast<char*>(packed.data()), entry.compressed);
    if (!in) return false;
    out.bytes.clear();
    if (entry.method == 0) {
        out.bytes = std::move(packed);
    } else if (entry.method == 8) {
        std::string error;
        if (!ff::InflateRawDeflate(packed.data(), packed.size(),
                                   entry.uncompressed, out.bytes, error))
            return false;
    } else {
        return false;
    }
    return out.bytes.size() == entry.uncompressed;
}

} // namespace

std::shared_ptr<TextureData> LoadExternalIwi(
    const std::string& imageName, const ImageSearchRoots& roots,
    std::string& error) {
    std::string base = StripIwiExt(BaseName(imageName));
    std::string rel = StripIwiExt(imageName);
    for (const std::string& root : roots) {
        std::string prefix = root.empty() ? "" : root + "/";
        const std::string candidates[] = {
            prefix + "raw/images/" + base + ".iwi",
            prefix + "images/" + base + ".iwi",
            prefix + "main/images/" + base + ".iwi",
            prefix + rel + ".iwi",
            prefix + "raw/" + rel + ".iwi",
        };
        for (const std::string& path : candidates) {
            platform::FileData file = ReadFileBytes(path);
            if (!file.Ok()) continue;
            std::string decodeError;
            auto tex = DecodeIwi(base, file, decodeError);
            if (tex) return tex;
            error = path + ": " + decodeError;
            return nullptr;
        }
    }
    // .iwd archives under each root: main/*.iwd, *.iwd, mods/*/*.iwd.
    std::string wanted = "images/" + Lower(base) + ".iwi";
    for (const std::string& root : roots) {
        if (root.empty()) continue;
        std::vector<std::filesystem::path> archives;
        auto collect = [&](const std::filesystem::path& dir) {
            std::error_code ec;
            if (!std::filesystem::is_directory(dir, ec)) return;
            for (const auto& e :
                 std::filesystem::directory_iterator(dir, ec)) {
                std::string ext = Lower(e.path().extension().string());
                if (ext == ".iwd") archives.push_back(e.path());
            }
        };
        collect(std::filesystem::path(root) / "main");
        collect(std::filesystem::path(root));
        std::error_code ec;
        auto mods = std::filesystem::path(root) / "mods";
        if (std::filesystem::is_directory(mods, ec))
            for (const auto& e :
                 std::filesystem::directory_iterator(mods, ec))
                if (e.is_directory(ec)) collect(e.path());
        std::sort(archives.begin(), archives.end());
        for (const auto& archive : archives) {
            const IwdIndex* index = IwdIndexFor(archive.string());
            if (!index) continue;
            auto it = index->find(wanted);
            if (it == index->end()) continue;
            platform::FileData file;
            if (!ReadIwdEntry(archive.string(), it->second, file)) {
                error = archive.string() + ": cannot extract " + wanted;
                continue;
            }
            std::string decodeError;
            auto tex = DecodeIwi(base, file, decodeError);
            if (tex) return tex;
            error = archive.string() + "!" + wanted + ": " + decodeError;
            return nullptr;
        }
    }
    error = "no .iwi for '" + imageName + "' under " +
            std::to_string(roots.size()) +
            " root(s) (loose or main/*.iwd images/)";
    return nullptr;
}

std::shared_ptr<DecodedImage> DecodeGfxImageAt(
    const ff::Zone& zone, uint32_t headerOffset,
    const ImageSearchRoots& roots, std::string& error,
    std::string* warnings) {
    return DecodeImageAt(zone, headerOffset, roots, error, warnings,
                         nullptr);
}

std::shared_ptr<DecodedImage> DecodeGfxImage(
    const ff::Zone& zone, const ff::ZoneAsset& asset,
    const ImageSearchRoots& roots, std::string& error,
    std::string* warnings) {
    if (asset.type != ff::AssetType::Image) {
        error = "asset '" + asset.name + "' is not an image";
        return nullptr;
    }
    return DecodeGfxImageAt(zone, asset.headerOffset, roots, error,
                            warnings);
}

std::shared_ptr<DecodedImage> ResolveImage(
    const ff::Zone& zone, const std::string& imageName,
    const ImageSearchRoots& roots, std::string& error,
    std::string* warnings) {
    std::string wanted = StripIwiExt(BaseName(imageName));
    Reader r{zone};
    for (const ff::ZoneAsset& asset : zone.Assets()) {
        if (asset.type != ff::AssetType::Image) continue;
        uint32_t off = asset.headerOffset;
        if (!r.Ok(off, kGfxImageSize)) continue;
        uint32_t consumed = 0;
        std::string name =
            r.Name(r.U32(off + 32), off + kGfxImageSize, consumed);
        if (StripIwiExt(BaseName(name)) != wanted) continue;
        return DecodeImageAt(zone, off, roots, error, warnings, nullptr);
    }
    // Not in the zone: external .iwi only.
    std::string extError;
    auto tex = LoadExternalIwi(imageName, roots, extError);
    if (!tex) {
        error = "image '" + imageName + "' not in zone; " + extError;
        return nullptr;
    }
    auto image = std::make_shared<DecodedImage>();
    image->name = wanted;
    image->mapType = 3;
    image->width = uint16_t(tex->width);
    image->height = uint16_t(tex->height);
    image->texture = std::move(tex);
    return image;
}

std::shared_ptr<DecodedMaterial> DecodeMaterialAt(
    const ff::Zone& zone, uint32_t off, const ImageSearchRoots& roots,
    std::string& error, std::string* warnings) {
    Reader r{zone};
    if (!r.Ok(off, kMaterialSize)) {
        error = "material header out of bounds";
        return nullptr;
    }
    uint32_t textureCount = r.U8(off + 58);
    uint32_t constantCount = r.U8(off + 59);
    uint32_t stateBitsCount = r.U8(off + 60);
    if (textureCount > 64 || constantCount > 64 || stateBitsCount > 64) {
        error = "material header implausible (textureCount " +
                std::to_string(textureCount) + ")";
        return nullptr;
    }

    auto material = std::make_shared<DecodedMaterial>();
    material->sortKey = r.U8(off + 5);
    material->stateFlags = r.U8(off + 61);

    // Inline data cursor, in retail loader order: info name,
    // technique set, texture table (+ inline images), constants,
    // state bits. cursorValid drops when an inline blob's size is
    // unknowable (inline technique set); block pointers still work.
    uint32_t cursor = off + kMaterialSize;
    bool cursorValid = true;
    uint32_t consumed = 0;
    material->def.name = r.Name(r.U32(off), cursor, consumed);
    cursor += consumed;

    // ---- technique set ---------------------------------------------------
    uint32_t techFixup = r.U32(off + 64);
    if (techFixup != 0) {
        uint32_t techOff = 0;
        if (r.IsFollow(techFixup)) {
            if (cursorValid && r.Ok(cursor, kTechniqueSetSize)) {
                techOff = cursor;
                uint32_t nameConsumed = 0;
                material->def.techniqueSet = r.Name(
                    r.U32(techOff), techOff + kTechniqueSetSize,
                    nameConsumed);
                uint32_t techEnd = cursor;
                if (ff::SkipAssetStream(zone, ff::AssetType::TechniqueSet,
                                        cursor, techEnd))
                    cursor = techEnd;
                else
                    cursorValid = false;
            }
        } else if (r.Ptr(techFixup, 0, techOff) &&
                   r.Ok(techOff, kTechniqueSetSize)) {
            uint32_t nameConsumed = 0;
            material->def.techniqueSet = r.Name(
                r.U32(techOff), techOff + kTechniqueSetSize, nameConsumed);
        }
        if (material->def.techniqueSet.empty())
            Warn(warnings, "material '" + material->def.name +
                               (r.IsFollow(techFixup)
                                    ? "' technique set name unresolved"
                                    : "' technique set is a block alias "
                                      "(already loaded); name unresolved"));
    }

    // ---- texture table ----------------------------------------------------
    uint32_t tableFixup = r.U32(off + 68);
    if (textureCount > 0 && tableFixup != 0) {
        uint32_t tableOff = 0;
        bool tableOk = false;
        if (r.IsFollow(tableFixup)) {
            if (cursorValid &&
                r.Ok(cursor, kTextureDefSize * textureCount)) {
                tableOff = cursor;
                cursor += kTextureDefSize * textureCount;
                tableOk = true;
            }
        } else if (r.Ptr(tableFixup, 0, tableOff) &&
                   r.Ok(tableOff, kTextureDefSize * textureCount)) {
            tableOk = true;
        }
        if (!tableOk) {
            Warn(warnings, "material '" + material->def.name +
                               "' texture table unreadable");
        } else {
            for (uint32_t i = 0; i < textureCount; ++i) {
                uint32_t entry = tableOff + kTextureDefSize * i;
                MaterialTexture slot;
                slot.nameHash = r.U32(entry);
                slot.samplerState = r.U8(entry + 6);
                slot.semantic = r.U8(entry + 7);
                slot.slotName = SlotNameFor(slot.nameHash, slot.semantic, i);
                uint32_t imageFixup = r.U32(entry + 8);
                if (slot.semantic == kTsWaterMap) {
                    Warn(warnings, "material '" + material->def.name +
                                       "' water texture skipped");
                } else if (imageFixup != 0) {
                    std::shared_ptr<DecodedImage> image;
                    std::string imageError;
                    if (r.IsFollow(imageFixup)) {
                        if (cursorValid) {
                            uint32_t inlineEnd = cursor;
                            image = DecodeImageAt(zone, cursor, roots,
                                                  imageError, warnings,
                                                  &inlineEnd);
                            cursor = inlineEnd;
                        } else {
                            Warn(warnings,
                                 "material '" + material->def.name +
                                     "' inline image for slot " +
                                     slot.slotName + " unreachable");
                        }
                    } else {
                        uint32_t imageOff = 0;
                        if (r.Ptr(imageFixup, 0, imageOff))
                            image = DecodeImageAt(zone, imageOff, roots,
                                                  imageError, warnings,
                                                  nullptr);
                        else
                            Warn(warnings,
                                 "material '" + material->def.name +
                                     "' slot " + slot.slotName +
                                     " image is a block alias (already "
                                     "loaded elsewhere); cannot resolve "
                                     "name/pixels from stream");
                    }
                    if (image) {
                        slot.imageName = image->name;
                        slot.texture = image->texture;
                        slot.embedded = image->embedded;
                        slot.imageWidth = image->width;
                        slot.imageHeight = image->height;
                        slot.imageFormat = image->formatName;
                        slot.delayLoadPixels = image->delayLoadPixels;
                        if (slot.texture && slot.imageWidth == 0) {
                            slot.imageWidth = slot.texture->width;
                            slot.imageHeight = slot.texture->height;
                        }
                    } else if (!imageError.empty()) {
                        Warn(warnings, "material '" + material->def.name +
                                           "' slot " + slot.slotName +
                                           ": " + imageError);
                    }
                    // Image header may carry no name (streamed);
                    // fall back to a zone/external lookup by the
                    // name we do have, if any.
                    if (!slot.texture && !slot.imageName.empty()) {
                        std::string resolveError;
                        auto resolved = ResolveImage(zone, slot.imageName,
                                                     roots, resolveError,
                                                     warnings);
                        if (resolved && resolved->texture) {
                            slot.texture = resolved->texture;
                            slot.embedded = resolved->embedded;
                        }
                    }
                }
                if (slot.texture)
                    slot.texture->srgb = slot.slotName == "colorMap" ||
                                         slot.slotName == "detailMap";
                if (slot.slotName == "colorMap")
                    material->def.colorMap = slot.imageName;
                else if (slot.slotName == "normalMap")
                    material->def.normalMap = slot.imageName;
                else if (slot.slotName == "specularMap")
                    material->def.specularMap = slot.imageName;
                else if (slot.slotName == "detailMap")
                    material->def.detailMap = slot.imageName;
                material->textures.push_back(std::move(slot));
            }
        }
    }

    // ---- constants ---------------------------------------------------------
    uint32_t constFixup = r.U32(off + 72);
    if (constantCount > 0 && constFixup != 0) {
        uint32_t constOff = 0;
        bool constOk = false;
        if (r.IsFollow(constFixup)) {
            if (cursorValid &&
                r.Ok(cursor, kConstantDefSize * constantCount)) {
                constOff = cursor;
                cursor += kConstantDefSize * constantCount;
                constOk = true;
            }
        } else if (r.Ptr(constFixup, 0, constOff) &&
                   r.Ok(constOff, kConstantDefSize * constantCount)) {
            constOk = true;
        }
        if (constOk) {
            for (uint32_t i = 0; i < constantCount; ++i) {
                uint32_t entry = constOff + kConstantDefSize * i;
                MaterialConstant constant;
                char name[13] = {};
                if (r.Ok(entry + 4, 12))
                    std::memcpy(name, zone.Data() + entry + 4, 12);
                constant.name = name;
                for (int k = 0; k < 4; ++k)
                    constant.literal[k] = r.F32(entry + 16 + 4 * k);
                if (constant.name == "colorTint" ||
                    constant.name == "diffuseColor" ||
                    constant.name == "tint") {
                    material->def.tint = {constant.literal[0],
                                          constant.literal[1],
                                          constant.literal[2]};
                }
                material->constants.push_back(std::move(constant));
            }
        }
    }

    // ---- state bits ----------------------------------------------------------
    uint32_t bitsFixup = r.U32(off + 76);
    if (stateBitsCount > 0 && bitsFixup != 0) {
        uint32_t bitsOff = 0;
        bool bitsOk = false;
        if (r.IsFollow(bitsFixup)) {
            if (cursorValid && r.Ok(cursor, 8 * stateBitsCount)) {
                bitsOff = cursor;
                cursor += 8 * stateBitsCount;
                bitsOk = true;
            }
        } else if (r.Ptr(bitsFixup, 0, bitsOff) &&
                   r.Ok(bitsOff, 8 * stateBitsCount)) {
            bitsOk = true;
        }
        if (bitsOk) {
            // stateBitsEntry[tech] is 0xFF when the technique is
            // absent (r_material_load_obj.cpp:5049). Retail draws
            // character materials with a LIT variant (sun/shadow/
            // spot/omni), never UNLIT; the unlit entry commonly
            // carries alpha-blend + no depth-write, which made
            // back gear show through the torso (Charles screenshot
            // 2026-12-29). Pick the first present lit entry.
            uint32_t entry = 0xFF;
            for (uint32_t tech : {9u, 8u, kTechniqueLit, 13u, 12u,
                                  11u, 10u, kTechniqueUnlit}) {
                uint32_t e = r.U8(off + 24 + tech);
                if (e != 0xFF && e < stateBitsCount) { entry = e; break; }
            }
            if (entry == 0xFF) entry = 0;
            material->stateBits = {r.U32(bitsOff + 8 * entry),
                                   r.U32(bitsOff + 8 * entry + 4)};
            material->hasStateBits = true;
            DeriveState(material->def, material->stateBits[0],
                        material->stateBits[1]);
        }
    }
    if (!material->hasStateBits) {
        // No state table: cutout if the technique name says so.
        if (material->def.techniqueSet.find("alpha") != std::string::npos)
            material->def.blend = BlendMode::AlphaTest;
    }
    if (!material->def.specularMap.empty()) {
        material->def.roughness = 0.55f;
        material->def.metalness = 0.1f;
    }
    return material;
}

std::shared_ptr<DecodedMaterial> DecodeMaterial(
    const ff::Zone& zone, const ff::ZoneAsset& asset,
    const ImageSearchRoots& roots, std::string& error,
    std::string* warnings) {
    if (asset.type != ff::AssetType::Material) {
        error = "asset '" + asset.name + "' is not a material";
        return nullptr;
    }
    auto material = DecodeMaterialAt(zone, asset.headerOffset, roots,
                                     error, warnings);
    if (material && material->def.name.empty())
        material->def.name = asset.name;
    return material;
}

std::shared_ptr<DecodedMaterial> DecodeMaterialByName(
    const ff::Zone& zone, const std::string& name,
    const ImageSearchRoots& roots, std::string& error,
    std::string* warnings) {
    if (const ff::ZoneAsset* asset =
            zone.Find(name, ff::AssetType::Material))
        return DecodeMaterial(zone, *asset, roots, error, warnings);
    // Suffix match: zone names may be "models/.../mtl_x" style paths
    // while xmodel surfaces carry the bare name (or vice versa).
    std::string wanted = BaseName(name);
    Reader r{zone};
    for (const ff::ZoneAsset& asset : zone.Assets()) {
        if (asset.type != ff::AssetType::Material) continue;
        std::string assetName = asset.name;
        if (assetName.empty() && r.Ok(asset.headerOffset, kMaterialSize)) {
            // Enumeration cannot resolve follow-pointer names; the
            // inline name sits right past the Material struct.
            uint32_t consumed = 0;
            assetName = r.Name(r.U32(asset.headerOffset),
                               asset.headerOffset + kMaterialSize,
                               consumed);
        }
        if (BaseName(assetName) != wanted) continue;
        return DecodeMaterial(zone, asset, roots, error, warnings);
    }
    error = "material '" + name + "' not in zone";
    return nullptr;
}

} // namespace ne::assets
