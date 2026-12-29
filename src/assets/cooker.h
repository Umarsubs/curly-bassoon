// cooker.h - asset pipeline: source assets -> .nepack entries.
//
// Dispatch by extension:
//   .map      Radiant map  -> Map entry (collision + render mesh +
//             spawns/lights, units converted per CookOptions)
//   .terrain  key=value terrain params -> Terrain entry (baked
//             height grid; see ParseTerrainText for the keys)
//   .pgm      heightmap image -> Terrain entry (Terrain::LoadPgmFile
//             mapping: 0 = water-seaFloor, max = water+maxHeight)
//   .r32      raw float32 height grid (square, or options resolution)
//             -> Terrain entry
//   .ff       CoD4 fastfile -> Model/Anim/Material/Texture entries
//             for every decodable asset + a Raw manifest listing
//             the whole zone (undecodable types are listed, not
//             fatal). Material textures become Texture entries the
//             material's slots reference by name.
//   .obj      Wavefront model -> Model entry
//   .tga/.ppm source image -> Texture entry, BC7/BC1 compressed
//             with mips unless disabled
//   .iwi/.dds retail texture -> Texture entry (recompressed to
//             BC7/BC1 when it decodes to RGBA8 and compression is
//             on; already-compressed data passes through)
//   anything else -> Raw entry verbatim (scripts, configs), unless
//             includeRawFallback is off, which makes it an error.
//
// Entry names default to the file stem (fastfile assets:
// "<stem>/<asset>"); CookDirectory prefixes the relative path so
// same-stem files in different folders do not collide.
#pragma once

#include "pack.h"
#include "texture_compress.h"

#include <game/terrain.h>

#include <cstdint>
#include <string>
#include <vector>

namespace ne::assets {

struct CookOptions {
    PixelFormat textureFormat = PixelFormat::BC7; // BC1 or BC7
    bool compressTextures = true;
    bool generateMips = true;
    bool srgbTextures = true;
    float mapUnitsToMeters = 0.0254f;
    bool objYUp = false;
    bool includeRawFallback = true;
    bool decodeFastfileAssets = true;
    // Defaults for .pgm/.r32 heightfields and .terrain files that
    // omit keys.
    game::TerrainParams terrain;
};

struct CookReport {
    int filesCooked = 0;
    int entriesAdded = 0;
    uint64_t bytesIn = 0;
    std::vector<std::string> log;      // one line per entry / note
    std::vector<std::string> warnings; // non-fatal (ff asset skips)
};

// Parse ".terrain" text: key=value lines, '#' comments. Keys:
// seed, size, resolution, maxHeight, waterLevel, seaFloorDepth,
// biome (temperate|snow|desert), octaves, noiseFeatures,
// falloffStart, ridgeMix, centrePlateauRadius. Unknown keys warn.
bool ParseTerrainText(const std::string& text, game::TerrainParams& params,
                      std::string& error,
                      std::vector<std::string>* warnings = nullptr);

// Cook one in-memory asset. name is the virtual path / file name
// used for dispatch + entry naming ("maps/mp_lobby.map").
bool CookBytes(const std::string& name, const std::vector<uint8_t>& bytes,
               const CookOptions& options, PackBuilder& pack,
               CookReport& report, std::string& error);
// Cook one file from disk (entry name from the file stem).
bool CookFile(const std::string& path, const CookOptions& options,
              PackBuilder& pack, CookReport& report, std::string& error);
// Cook a directory tree recursively (sorted for determinism).
// Hidden files/dirs are skipped. One bad file fails the cook with
// the path in the error; entries cooked before it stay in the pack.
bool CookDirectory(const std::string& root, const CookOptions& options,
                   PackBuilder& pack, CookReport& report,
                   std::string& error);

} // namespace ne::assets
