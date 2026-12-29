// obj_import.h - Wavefront .obj -> ModelData, plus source-image
// loaders (TGA / PPM) for the cooker. OBJ is the interchange format
// artists actually export; xmodel stays the retail path.
#pragma once

#include "texture_compress.h"
#include "xmodel_import.h"

#include <memory>
#include <string>
#include <vector>

namespace ne::assets {

// Parse OBJ text: v/vt/vn, f (fan-triangulated, negative indices,
// v, v/vt, v//vn, v/vt/vn forms), usemtl / o / g start a new
// surface. Missing normals are computed (smooth, area-weighted);
// missing UVs are zero. One LOD, no bones. Y-up OBJ files should
// pass yUp=true to convert to engine Z-up (x, -z, y) with winding
// preserved.
std::shared_ptr<ModelData> ParseObjText(const std::string& name,
                                        const std::string& text,
                                        bool yUp, std::string& error);

// TGA: types 1/2/3/9/10/11 (colour-mapped, truecolour, grey;
// raw + RLE), 8/24/32 bpp. Origin bits honoured (output top-down).
bool DecodeTga(const uint8_t* data, size_t size, RgbaImage& out,
               std::string& error);
// PPM: P6 binary / P3 ascii, maxval up to 65535.
bool DecodePpm(const uint8_t* data, size_t size, RgbaImage& out,
               std::string& error);
// Dispatch on magic: TGA has none, so callers pass the extension.
bool DecodeSourceImage(const std::string& extension, const uint8_t* data,
                       size_t size, RgbaImage& out, std::string& error);

} // namespace ne::assets
