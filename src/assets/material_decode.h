// material_decode.h - decode CoD4 Material + GfxImage assets from a
// fastfile Zone (see fastfile.h) into MaterialDef + TextureData
// (xmodel_import.h / texture.h).
//
// Layouts follow the retail 32-bit structs (KisakCOD r_material.h /
// r_gfx.h) and the loader walk order (db_load.cpp Load_Material /
// Load_GfxImage), which fixes where follow-pointer inline data sits:
//   Material            80 bytes; info.name @0, stateBitsEntry @24,
//                       textureCount @58, constantCount @59,
//                       stateBitsCount @60, techniqueSet @64,
//                       textureTable @68, constantTable @72,
//                       stateBitsTable @76
//   MaterialTextureDef  12 bytes; nameHash @0, samplerState @6,
//                       semantic @7, image ptr @8
//   MaterialConstantDef 32 bytes; nameHash @0, name[12] @4, literal @16
//   MaterialTechniqueSet 148 bytes; name @0
//   GfxImage            36 bytes; mapType @0, texture(loadDef) @4,
//                       semantic @11, width @24, height @26,
//                       depth @28, category @30, name @32
//   GfxImageLoadDef     16-byte header + resourceSize pixel bytes;
//                       levelCount @0, flags @1, dimensions[3] @2,
//                       D3DFORMAT @8, resourceSize @12, data @16
//
// Texture slots are matched by retail semantic (TS_COLOR_MAP=2,
// TS_NORMAL_MAP=5, TS_SPECULAR_MAP=8, TS_WATER_MAP=11) and by
// R_HashString name ("colorMap"/"normalMap"/"specularMap"/
// "detailMap"), whichever identifies the slot.
//
// Image pixels: embedded GfxImageLoadDef in the zone first; if the
// image has no embedded data (delayLoadPixels / streamed), external
// raw/images/<name>.iwi under the caller's search roots.
//
// Everything bounds-checked: malformed zones return nullptr + error
// (material/image header unreadable) or a partial result with
// warnings (missing texture, inline technique set we cannot walk
// past), never crash.
#pragma once

#include "fastfile.h"
#include "texture.h"
#include "xmodel_import.h"

#include <array>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace ne::assets {

// One texture-table entry of a decoded material.
struct MaterialTexture {
    std::string slotName;    // "colorMap", "normalMap", ... (best effort)
    uint32_t nameHash = 0;   // retail R_HashString of the slot name
    uint8_t semantic = 0;    // TS_* retail semantic
    uint8_t samplerState = 0;
    std::string imageName;   // GfxImage name, e.g. "usmc_body_col"
    // Resolved pixels; nullptr when neither embedded nor external
    // image data was found (see warnings). Renderer substitutes a
    // fallback texture, never samples null.
    std::shared_ptr<TextureData> texture;
    bool embedded = false;   // pixels came from the zone loadDef
    // Diagnostics (Charles log: slots decoded but no color texture):
    // GfxImage header dims / loadDef format, delay-load flag.
    uint32_t imageWidth = 0, imageHeight = 0;
    std::string imageFormat; // "DXT1"/"ATI2"/"A8R8G8B8"/... or ""
    bool delayLoadPixels = false;
};

struct MaterialConstant {
    std::string name;
    std::array<float, 4> literal{};
};

struct DecodedMaterial {
    MaterialDef def;  // name/techniqueSet/blend/cull/maps/tint filled
    std::vector<MaterialTexture> textures;
    std::vector<MaterialConstant> constants;
    // Raw GfxStateBits (loadBits[0..1]) of the lit technique entry,
    // preserved so blend/cull/alpha-test derivation can be revisited
    // against real zones. hasStateBits false when the table is absent.
    std::array<uint32_t, 2> stateBits{};
    bool hasStateBits = false;
    uint8_t sortKey = 0;
    uint8_t stateFlags = 0;

    const MaterialTexture* FindSlot(const std::string& slotName) const {
        for (const auto& t : textures)
            if (t.slotName == slotName) return &t;
        return nullptr;
    }
};

// A decoded GfxImage asset (header + pixels when available).
struct DecodedImage {
    std::string name;
    uint32_t mapType = 0;    // 3 = 2D, 4 = 3D, 5 = cube (retail)
    uint8_t semantic = 0;
    uint8_t category = 0;
    bool delayLoadPixels = false;
    uint16_t width = 0, height = 0, depth = 0;
    std::shared_ptr<TextureData> texture; // nullptr: no pixel data
    bool embedded = false;
    std::string formatName; // loadDef D3DFORMAT, for diagnostics
    uint32_t loadDefLevels = 0, loadDefResourceSize = 0;
};

// External .iwi search roots (game/mod directories). Image <name>
// resolves as <root>/raw/images/<name>.iwi, then <root>/images/...
using ImageSearchRoots = std::vector<std::string>;

// Retail slot-name hash (r_utils.cpp R_HashString).
uint32_t MaterialNameHash(const std::string& name);

// Decode the material asset at a ZoneAsset (type must be Material),
// or at an arbitrary image offset (inline material referenced from an
// xmodel). External roots are only consulted for images without
// embedded pixels. warnings (optional) collects non-fatal problems.
std::shared_ptr<DecodedMaterial> DecodeMaterial(
    const ff::Zone& zone, const ff::ZoneAsset& asset,
    const ImageSearchRoots& roots, std::string& error,
    std::string* warnings = nullptr);
std::shared_ptr<DecodedMaterial> DecodeMaterialAt(
    const ff::Zone& zone, uint32_t headerOffset,
    const ImageSearchRoots& roots, std::string& error,
    std::string* warnings = nullptr);
// Convenience: find by name ("mtl_usmc_body") and decode. Material
// names in zones sometimes carry a path prefix; a suffix match on
// "/<name>" is accepted when no exact match exists.
std::shared_ptr<DecodedMaterial> DecodeMaterialByName(
    const ff::Zone& zone, const std::string& name,
    const ImageSearchRoots& roots, std::string& error,
    std::string* warnings = nullptr);

// Decode one GfxImage asset / header offset. Pixels from the embedded
// loadDef, else external .iwi under roots. nullptr only when the
// header itself is unreadable/implausible.
std::shared_ptr<DecodedImage> DecodeGfxImage(
    const ff::Zone& zone, const ff::ZoneAsset& asset,
    const ImageSearchRoots& roots, std::string& error,
    std::string* warnings = nullptr);
std::shared_ptr<DecodedImage> DecodeGfxImageAt(
    const ff::Zone& zone, uint32_t headerOffset,
    const ImageSearchRoots& roots, std::string& error,
    std::string* warnings = nullptr);
// Find an image asset by name in the zone (GfxImage name is at +32,
// so enumeration names are unreliable; this scans Image assets), else
// external .iwi. nullptr + error when neither exists.
std::shared_ptr<DecodedImage> ResolveImage(
    const ff::Zone& zone, const std::string& imageName,
    const ImageSearchRoots& roots, std::string& error,
    std::string* warnings = nullptr);

// External-only image load: raw/images/<name>.iwi under roots
// (name may already carry .iwi). nullptr + error when not found.
std::shared_ptr<TextureData> LoadExternalIwi(
    const std::string& imageName, const ImageSearchRoots& roots,
    std::string& error);

} // namespace ne::assets
