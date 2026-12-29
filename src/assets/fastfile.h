// fastfile.h - CoD4 fastfile (.ff) zone reader.
//
// A .ff is a serialized asset database, NOT an archive of files:
//   header   8 bytes magic: "IWffu100" (unsigned) / "IWffs100" (signed,
//            RSA block follows; we only read unsigned/mod zones)
//   body     one zlib stream. Inflated it is NOT a block memory
//            image: it is the retail loader's read stream (KisakCOD
//            db_file_load.cpp DB_LoadXFileInternal): XFile header,
//            XAssetList, script-string list, the contiguous XAsset
//            array, then each asset's struct + nested data in asset
//            order (Load_XAssetHeader per entry). Follow-pointer
//            (-1/-2) data is inline in that stream order; block-offset
//            pointers ((block<<28|offset)+1) alias data already
//            loaded into a zone block and have no stream offset.
// So "extracting" an asset means walking its serialized struct with a
// per-type decoder (xmodel/xanim/material/image/...), which is what
// xmodel_import.h's FastFile facade will delegate to. This header is
// the low-level layer: inflate, header parse, asset enumeration,
// block-addressed reads for the decoders.
//
// Decompression: zlib inflate, chunked. We take an injected inflate
// function so the engine has no hard zlib dependency at this layer
// (link zlib/miniz in the .cpp and pass the adapter, or the platform
// layer provides one). Expected inflated size is in the XFile header
// but only readable after inflating the first bytes, so inflate is
// streaming with a growing buffer and a hard size cap (untrusted data).
//
// Pointer fixups inside the inflated image (retail DB_LoadXAssets):
//   value == 0xFFFFFFFF  -> pointer to data stored inline, right after
//                           the containing struct ("follow" pointer)
//   value == 0xFFFFFFFE  -> pointer into a temporary block, also inline
//   otherwise            -> block alias: ((block << 28) | offset) + 1
//                           (unlinker_pc zone_stream.cpp
//                           FindSavedPointer: block=(saved-1)>>28,
//                           pos=(saved-1)&((1<<28)-1); DB_OFFSET_SHIFT
//                           =28 in cod4/engine/engine.h). It points at
//                           the SLOT through which the asset was first
//                           loaded (DB_ConvertOffsetToAlias), in block
//                           4 (virtual) for material handles: e.g.
//                           0x4000fc45 = virtual slot 0xfc44.
// Strings are inline NUL-terminated via follow pointers. Asset header
// pointers in the asset list use the same encoding.
#pragma once

#include <platform/filesystem.h>

#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace ne::assets::ff {

// --- on-disk / inflated layout (little-endian, 32-bit retail) ---------------
inline constexpr char kMagicUnsigned[9] = "IWffu100";
inline constexpr char kMagicSigned[9]   = "IWffs100";
inline constexpr int kBlockCount = 9; // temp,runtime,large_runtime,physical_runtime,virtual,large,physical,vertex,index
inline constexpr uint32_t kPtrFollow = 0xFFFFFFFFu;
inline constexpr uint32_t kPtrTemp   = 0xFFFFFFFEu;

struct XFileHeader {           // first struct in the inflated image
    uint32_t size;             // total inflated size
    uint32_t externalSize;     // size of external (streamed) data
    uint32_t blockSize[kBlockCount];
};

struct XAssetListHeader {      // follows XFileHeader, 16 bytes retail
    uint32_t stringCount;      // ScriptStringList.count
    uint32_t stringsPtr;       // ScriptStringList.strings (follow)
    uint32_t assetCount;
    uint32_t assetsPtr;        // follow -> XAsset[assetCount] in stream
};

struct XAssetEntry {
    uint32_t type;             // AssetType
    uint32_t headerPtr;        // fixup -> type-specific struct
};

// Retail asset type ids (CoD4). Only the ones we decode are named;
// unknown ids enumerate as "type_<id>" and are skipped, never fatal.
enum class AssetType : uint32_t {
    XModelPieces = 0, PhysPreset = 1, XAnim = 2, XModel = 3,
    Material = 4, TechniqueSet = 5, Image = 6, Sound = 7,
    SoundCurve = 8, LoadedSound = 9, ClipMap = 10, ClipMapPvs = 11,
    ComWorld = 12, GameWorldSp = 13, GameWorldMp = 14, MapEnts = 15,
    GfxWorld = 16, LightDef = 17, UiMap = 18, Font = 19,
    MenuList = 20, Menu = 21, Localize = 22, Weapon = 23,
    SndDriverGlobals = 24, Fx = 25, ImpactFx = 26, AiType = 27,
    MpType = 28, Character = 29, XModelAlias = 30, RawFile = 31,
    StringTable = 32, Count = 33,
};
const char* AssetTypeName(AssetType type);   // "xmodel", "xanim", ...

// --- reader ------------------------------------------------------------------
// Streaming zlib inflate adapter: feed compressed bytes, append inflated
// bytes to out, return false + error on corrupt stream. Implementations
// must enforce maxOut (zip-bomb guard).
using InflateFn = std::function<bool(const uint8_t* data, size_t size,
                                     size_t maxOut,
                                     std::vector<uint8_t>& out,
                                     std::string& error)>;

struct AliasTarget {
    uint32_t fixup = 0;
    uint32_t block = 0;      // slot block (4 = virtual, reachable)
    uint32_t slotPos = 0;    // slot position within that block
    AssetType type = AssetType::Count;
    std::string tag;         // retail tag: "Material", "XModel", ...
    uint32_t streamOffset = 0; // target struct in inflated image
    uint32_t headerOffset = 0; // same, for asset targets
    std::string name;
    bool topLevel = false;
};

struct ZoneAsset {
    std::string name;          // resolved from the asset struct, if known
    AssetType type = AssetType::Count;
    uint32_t headerOffset = 0; // offset into inflated image (post-fixup)
    uint32_t aliasFixup = 0;   // block-alias encoding of the slot this
                               // asset was first loaded through, if the
                               // walker could place that slot (0 = unknown)
};

// Block-alias fixup encoding (see above). Block 0 (temp) never
// appears: FindSavedPointer rejects it.
inline uint32_t BlockAliasFixup(uint32_t block, uint32_t pos) {
    return ((block << 28) | (pos & 0x0FFFFFFFu)) + 1;
}
inline bool DecodeBlockAlias(uint32_t fixup, uint32_t& block,
                             uint32_t& pos) {
    if (fixup == 0 || fixup == kPtrFollow || fixup == kPtrTemp)
        return false;
    block = (fixup - 1) >> 28;
    pos = (fixup - 1) & 0x0FFFFFFFu;
    return block > 0 && block < uint32_t(kBlockCount);
}

class Zone {
public:
    // Parse magic, inflate body, read headers, enumerate assets.
    // Asset names need per-type struct walks; enumeration fills name
    // for types whose first field is a name follow-pointer (xmodel,
    // xanim, material, image, rawfile, ...), empty otherwise.
    bool Open(const platform::FileData& file, const InflateFn& inflate,
              std::string& error);
    bool IsOpen() const { return !m_image.empty(); }
    bool WasSigned() const { return m_signed; }
    const XFileHeader& Header() const { return m_header; }
    const std::vector<ZoneAsset>& Assets() const { return m_assets; }
    // Script strings from the zone string list (bone names etc.).
    const std::vector<std::string>& ScriptStrings() const {
        return m_scriptStrings;
    }
    // Assets whose stream data was walked (headerOffset/name valid).
    // < Assets().size() when an unskippable type stopped the walk;
    // xmodel/xanim/material/image names are then recovered by a
    // validated struct scan (see fastfile.cpp).
    size_t WalkedAssets() const { return m_walked; }
    // Why the stream walk stopped (asset index/type/offset), empty
    // when complete. Charles's zones walked 0 with no reason logged.
    const std::string& WalkStopReason() const { return m_walkStop; }
    bool EnumerationComplete() const {
        return m_walked >= m_assetCount; // top-level only; m_assets
        // may also hold nested assets recorded by the walk
    }
    const ZoneAsset* Find(const std::string& name, AssetType type) const;
    // Resolve a block-alias fixup (e.g. an xmodel materialHandle
    // 0x4000fc45) to the asset first loaded through that slot.
    // The walker simulates zone block positions (virtual/temp/
    // vertex/index) while walking, recording each follow/inserted
    // asset-pointer slot it can place: top-level asset headers,
    // xmodel materialHandles, material texture-table image slots,
    // follow fields inside virtual allocations (fx visuals etc.),
    // and inserted (-2) slots (allocated in virtual by
    // DB_InsertPointer, including image loadDef / loaded-sound
    // data slots, which advance virtual without being recorded).
    // nullptr when the slot was not recorded
    // (walk stopped early, or slot placement unmodelled) or the
    // recorded type differs. Returned pointer stays valid while
    // the Zone lives.
    const ZoneAsset* ResolveAlias(uint32_t fixup, AssetType type) const;
    size_t AliasSlotCount() const { return m_aliasSlots.size(); }
    // Generic alias-slot lookup (any recorded tag); type-checked
    // overload returns false on tag mismatch. ResolveAlias above
    // remains the asset-typed convenience wrapper.
    bool ResolveAliasTarget(uint32_t fixup, AliasTarget& out) const;
    bool ResolveAliasTarget(uint32_t fixup, const char* tag,
                            AliasTarget& out) const;
    // Exact-walk diagnostics (unlinker CheckEnd): tempPeak is the
    // TEMP high-water mark compared with blockSize[0]; StreamEnd
    // is the inflated-image cursor after the walk (+ queued
    // runtime bytes for blocks 2/3, read after the asset walk).
    uint32_t TempPeak() const { return m_tempPeak; }
    uint32_t StreamEnd() const { return m_streamEnd; }
    bool BlockPositionsExact() const { return m_blocksExact; }
    size_t ResolvedAliasCount() const { return m_aliasResolved; }
    size_t UnresolvedAliasCount() const { return m_aliasUnresolved; }
    // One line: all 9 simulated block ends vs header blockSize,
    // tempPeak, stream end, alias counts. Lobby expectation:
    // temp 368 virtual 2245493 vertex 9199648 index 1914092.
    const std::string& WalkDiagnostics() const { return m_walkDiag; }
    // Simulated end position of a zone block after the walk;
    // equals Header().blockSize[block] when the walk completed
    // and block accounting was exact (diagnostic).
    uint32_t BlockPosition(int block) const {
        return block >= 0 && block < kBlockCount ? m_blockPos[block] : 0;
    }

    // Block-addressed reads for per-type decoders. All bounds-checked;
    // malformed zones return false, never read out of the image.
    const uint8_t* Data() const { return m_image.data(); }
    size_t Size() const { return m_image.size(); }
    bool ReadU32(uint32_t offset, uint32_t& out) const;
    bool ReadBytes(uint32_t offset, void* dst, size_t count) const;
    // Block-alias fixups ((block<<28|pos)+1) point at the slot an
    // asset was first loaded through, not at stream data. When the
    // walker recorded that slot (ResolveAlias), this returns the
    // asset's header stream offset so decoders (material
    // techniqueSet/image slots) resolve transparently; otherwise
    // false (plain data pointers into a block have no stream
    // offset in the inflated image).
    bool ResolvePtr(uint32_t fixup, uint32_t& offset) const;
    bool ReadCString(uint32_t offset, std::string& out) const;

private:
    std::vector<uint8_t> m_image;      // inflated zone
    XFileHeader m_header{};
    std::vector<ZoneAsset> m_assets;
    std::map<uint32_t, ZoneAsset> m_aliasSlots; // fixup -> asset
    std::map<uint32_t, AliasTarget> m_aliasTargets;
    uint32_t m_blockPos[kBlockCount] = {};
    uint32_t m_tempPeak = 0;
    uint32_t m_streamEnd = 0;
    bool m_blocksExact = false;
    size_t m_aliasResolved = 0;
    size_t m_aliasUnresolved = 0;
    std::string m_walkDiag;
    std::vector<std::string> m_scriptStrings;
    size_t m_walked = 0;
    size_t m_assetCount = 0; // top-level asset list size
    std::string m_walkStop;
    bool m_signed = false;
};

// Self-contained zlib/DEFLATE inflater (RFC 1950/1951: stored, fixed
// and dynamic Huffman blocks, Adler-32 checked, maxOut enforced).
// No external dependency; also what DefaultInflate falls back to when
// zlib.h was unavailable at build time (e.g. Windows MinGW).
InflateFn BuiltinInflate();

// Raw DEFLATE (RFC 1951, no zlib wrapper/Adler) inflate, for zip
// entries inside retail .iwd archives (images/<name>.iwi).
bool InflateRawDeflate(const uint8_t* data, size_t size, size_t maxOut,
                       std::vector<uint8_t>& out, std::string& error);

// Convenience: default inflate adapter (zlib if linked at build time,
// else BuiltinInflate()). Defined in fastfile.cpp.
InflateFn DefaultInflate();

// Hard cap for inflated zones (largest retail .ff inflates well under
// this; lobby_assets.ff is a few MB).
inline constexpr size_t kMaxInflatedZone = 512u * 1024u * 1024u;

// Stream size of one asset's inline data (struct + nested follow
// data, retail Load_* order) starting at `offset`; false when the
// type's stream layout is not modelled or data is implausible.
// Decoders use this to step over nested assets (e.g. materials
// inside an xmodel's materialHandles).
bool SkipAssetStream(const Zone& zone, AssetType type, uint32_t offset,
                     uint32_t& endOffset);

// Process-wide zone cache: character loading and map materials both
// open lobby_assets/common_mp/...; inflating+enumerating each zone
// once (keyed by canonical path) instead of per call site was the
// 9.5 s lobby stall. Returns nullptr + error on failure (failures
// are cached too, so missing zones are not retried).
std::shared_ptr<const Zone> OpenZoneCached(const std::string& path,
                                           std::string& error);
size_t CachedZoneCount();

} // namespace ne::assets::ff
