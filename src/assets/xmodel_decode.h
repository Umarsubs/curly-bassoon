// xmodel_decode.h - decode CoD4 xmodel/xanim assets from a fastfile
// Zone (see fastfile.h) into ModelData/AnimData (xmodel_import.h).
//
// Layouts follow the retail 32-bit structs (KisakCOD xmodel.h/xanim.h):
//   XModel     220 bytes, XSurface 56, GfxPackedVertex 32,
//   XAnimParts  88 bytes.
// Pointer fields are zone fixups: block pointers resolve through
// Zone::ResolvePtr; follow pointers (0xFFFFFFFF) point at data stored
// inline after the containing struct, in the field order the retail
// loader (db_load.cpp Load_XModel/Load_XSurface/Load_XAnimParts)
// walks them. We track that inline cursor explicitly.
//
// Bone names are uint16 script-string ids; resolved through the zone
// string list (ScriptStringList after the XFile header).
//
// Everything is bounds-checked: malformed zones return nullptr +
// error (model) or a partial clip with warnings (anim), never crash.
#pragma once

#include "fastfile.h"
#include "xmodel_import.h"

#include <memory>
#include <string>
#include <vector>

namespace ne::assets {

// Zone script-string table, resolved once per zone.
class ZoneStrings {
public:
    explicit ZoneStrings(const ff::Zone& zone);
    // Empty string for unknown/out-of-range ids.
    std::string Get(uint16_t id) const;
    size_t Count() const { return m_strings.size(); }
private:
    std::vector<std::string> m_strings;
};

// Decode the xmodel asset at a ZoneAsset (type must be XModel).
std::shared_ptr<ModelData> DecodeXModel(const ff::Zone& zone,
                                        const ff::ZoneAsset& asset,
                                        const ZoneStrings& strings,
                                        std::string& error);
// Convenience: find by name ("body_mp_usmc_assault") and decode.
std::shared_ptr<ModelData> DecodeXModelByName(const ff::Zone& zone,
                                              const std::string& name,
                                              std::string& error);

// Decode the xanim asset at a ZoneAsset (type must be XAnim).
// warnings (optional) collects non-fatal decode problems; a clip with
// some tracks skipped is still returned. nullptr only if the header
// itself is unreadable/implausible.
std::shared_ptr<AnimData> DecodeXAnim(const ff::Zone& zone,
                                      const ff::ZoneAsset& asset,
                                      const ZoneStrings& strings,
                                      std::string& error,
                                      std::string* warnings = nullptr);
std::shared_ptr<AnimData> DecodeXAnimByName(const ff::Zone& zone,
                                            const std::string& name,
                                            std::string& error,
                                            std::string* warnings = nullptr);

} // namespace ne::assets
