// pack.h - cooked asset pack (.nepack): the binary container the
// cooker writes and the game loads, replacing loose .map/.ff/.iwi
// parsing at runtime.
//
// Format (little-endian, version 1):
//   header  32 bytes: magic "NEPK", version u32, entryCount u32,
//           tableOffset u32, reserved[4] u32
//   table   entryCount records: nameLen u16, type u8, flags u8,
//           offset u32, size u32, crc32 u32, then name bytes
//           (forward-slash virtual path, no NUL)
//   payloads, each 16-byte aligned, CRC32 (IEEE) over payload bytes
//
// Payloads are self-describing sub-formats (own magic + version):
//   Map      "NMAP"  assets::MapData (entities, collision, mesh)
//   Terrain  "NTER"  TerrainCookData (params + height grid)
//   Model    "NMOD"  assets::ModelData (bones, verts, LOD surfaces)
//   Anim     "NANM"  assets::AnimData
//   Texture  "NTEX"  assets::TextureData (BC1/BC7/RGBA8..., mips)
//   Material "NMAT"  MaterialDef + texture slot names (pixels are
//                    separate Texture entries the slots reference)
//   Raw      verbatim bytes (manifests, scripts, unknown inputs)
//
// Everything is bounds-checked on read: a truncated/corrupt pack
// fails with an error, never reads out of the buffer. Counts are
// capped so a hostile header cannot force a giant allocation.
#pragma once

#include "map_import.h"
#include "texture.h"
#include "xmodel_import.h"

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace ne::assets {

enum class PackEntryType : uint8_t {
    Raw = 0, Map = 1, Terrain = 2, Model = 3,
    Anim = 4, Texture = 5, Material = 6,
};
const char* PackEntryTypeName(PackEntryType type);

uint32_t Crc32(const uint8_t* data, size_t size);

// Terrain as cooked: generator params (for regeneration / editor)
// plus the baked height grid (what collision + meshing consume).
// heights is resolution*resolution, row-major, metres, index
// iy*resolution+ix with ix -> x from -sizeMeters/2 (game::Terrain
// convention, so Terrain::SetHeights takes it directly).
struct TerrainCookData {
    std::string name;
    uint32_t seed = 1337;
    float sizeMeters = 800.0f;
    uint32_t resolution = 0;
    float waterLevel = 0.0f;
    float maxHeight = 60.0f;
    uint8_t biome = 0; // game::BiomeKind
    std::vector<float> heights;
    bool Valid() const {
        return resolution >= 2 &&
               heights.size() == size_t(resolution) * resolution;
    }
};

// Material as cooked: definition + slot -> texture entry name.
struct MaterialCookData {
    MaterialDef def;
    struct Slot { std::string slotName; std::string textureEntry; };
    std::vector<Slot> slots;
};

// --- payload serialisation ---------------------------------------------------
// Each Serialize returns the payload bytes; each Deserialize takes
// payload bytes (as returned by Pack::Get) and returns nullptr /
// false + error on malformed input.
std::vector<uint8_t> SerializeMap(const MapData& map);
std::shared_ptr<MapData> DeserializeMap(const uint8_t* data, size_t size,
                                        std::string& error);
std::vector<uint8_t> SerializeTerrain(const TerrainCookData& terrain);
bool DeserializeTerrain(const uint8_t* data, size_t size,
                        TerrainCookData& out, std::string& error);
std::vector<uint8_t> SerializeModel(const ModelData& model);
std::shared_ptr<ModelData> DeserializeModel(const uint8_t* data,
                                            size_t size,
                                            std::string& error);
std::vector<uint8_t> SerializeAnim(const AnimData& anim);
std::shared_ptr<AnimData> DeserializeAnim(const uint8_t* data, size_t size,
                                          std::string& error);
std::vector<uint8_t> SerializeTexture(const TextureData& tex);
std::shared_ptr<TextureData> DeserializeTexture(const uint8_t* data,
                                                size_t size,
                                                std::string& error);
std::vector<uint8_t> SerializeMaterial(const MaterialCookData& material);
bool DeserializeMaterial(const uint8_t* data, size_t size,
                         MaterialCookData& out, std::string& error);

// --- pack builder --------------------------------------------------------------
class PackBuilder {
public:
    // Add or replace (same name+type replaces, so re-cooking a
    // directory over itself is idempotent).
    void Add(std::string name, PackEntryType type,
             std::vector<uint8_t> payload);
    void AddMap(const MapData& map);               // name = map.name
    void AddTerrain(const TerrainCookData& terrain);
    void AddModel(const ModelData& model);
    void AddAnim(const AnimData& anim);
    void AddTexture(const TextureData& tex);
    void AddMaterial(const MaterialCookData& material);
    void AddRaw(std::string name, std::vector<uint8_t> bytes);
    void AddRawText(std::string name, const std::string& text);

    size_t Count() const { return m_entries.size(); }
    size_t PayloadBytes() const;
    // Serialise the whole pack. Entries are written sorted by name
    // so identical inputs produce identical packs (diff-friendly).
    std::vector<uint8_t> Build() const;
    bool Save(const std::string& path, std::string& error) const;

private:
    struct Entry {
        std::string name;
        PackEntryType type;
        std::vector<uint8_t> payload;
    };
    std::vector<Entry> m_entries;
};

// --- pack reader ---------------------------------------------------------------
struct PackEntryInfo {
    std::string name;
    PackEntryType type = PackEntryType::Raw;
    uint32_t offset = 0, size = 0, crc = 0;
};

class Pack {
public:
    bool Open(std::vector<uint8_t> bytes, std::string& error);
    bool OpenFile(const std::string& path, std::string& error);
    bool IsOpen() const { return !m_bytes.empty(); }
    const std::vector<PackEntryInfo>& Entries() const { return m_entries; }
    const PackEntryInfo* Find(const std::string& name) const;
    const PackEntryInfo* Find(const std::string& name,
                              PackEntryType type) const;
    // Payload bytes (CRC verified; nullptr + error on mismatch).
    const uint8_t* Get(const PackEntryInfo& entry, std::string& error) const;
    const uint8_t* Get(const std::string& name, size_t& size,
                       std::string& error) const;
    // Verify every entry's CRC. Returns entries checked, or -1 +
    // error naming the first bad entry.
    int VerifyAll(std::string& error) const;
    size_t TotalBytes() const { return m_bytes.size(); }

    // Typed convenience loaders (find + CRC + deserialise).
    std::shared_ptr<MapData> LoadMap(const std::string& name,
                                     std::string& error) const;
    bool LoadTerrain(const std::string& name, TerrainCookData& out,
                     std::string& error) const;
    std::shared_ptr<ModelData> LoadModel(const std::string& name,
                                         std::string& error) const;
    std::shared_ptr<AnimData> LoadAnim(const std::string& name,
                                       std::string& error) const;
    std::shared_ptr<TextureData> LoadTexture(const std::string& name,
                                             std::string& error) const;
    bool LoadMaterial(const std::string& name, MaterialCookData& out,
                      std::string& error) const;

private:
    std::vector<uint8_t> m_bytes;
    std::vector<PackEntryInfo> m_entries;
};

} // namespace ne::assets
