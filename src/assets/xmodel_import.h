// xmodel_import.h - CoD4 asset import: xmodel (body/head/weapon),
// xanim (idle/walk/fire), material definitions. Decoded into engine
// structs; the renderer/scene never see retail file formats.
//
// Sources, in priority order:
//  1. Raw exports in the game folder (raw/xmodel, raw/xanim, raw/materials)
//     - text-ish formats from the mod tools, easiest to parse.
//  2. Fastfile (.ff) zone assets - binary, via the zone reader (later).
// Interfaces below cover both; structs are the contract.
#pragma once

#include "asset.h"
#include "../anim/cod_xanim.h"
#include "texture.h"

#include <array>
#include <cctype>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace ne::assets {

// --- math-light PODs (scene/render convert to their own types) -------------
struct Vec2 { float x = 0, y = 0; };
struct Vec3 { float x = 0, y = 0, z = 0; };
struct Quat { float x = 0, y = 0, z = 0, w = 1; };

// --- material ----------------------------------------------------------------
enum class BlendMode : uint8_t { Opaque, AlphaTest, AlphaBlend, Additive };
enum class CullMode : uint8_t { Back, Front, None };

struct MaterialDef {
    std::string name;
    std::string techniqueSet;       // retail name, mapped to our shader
    BlendMode blend = BlendMode::Opaque;
    CullMode cull = CullMode::Back;
    float alphaTestRef = 0.5f;
    bool depthWrite = true;
    // Texture slots by retail semantic name.
    std::string colorMap;           // "colorMap"
    std::string normalMap;
    std::string specularMap;
    std::string detailMap;
    Vec3 tint{1, 1, 1};
    float roughness = 0.8f;         // derived for PBR path
    float metalness = 0.0f;
};

// --- xmodel ------------------------------------------------------------------
struct Bone {
    std::string name;               // e.g. "J_Spine4", "tag_weapon"
    int32_t parent = -1;
    Vec3 bindPos;                   // local to parent
    Quat bindRot;
    // World bind pose from baseMat (DObjAnimMat array, composed by
    // the linker; XModelCalcBasePose in retail). Inches, model space.
    Vec3 bindWorldPos;
    Quat bindWorldRot;
    bool hasBindWorld = false;
    // Raw baseMat DObjAnimMat (quat[4], trans[3], transWeight),
    // unnormalised, inches. Retail skinning feeds this verbatim
    // to ConvertQuatToInverseSkelMat; normalising the quat or
    // dropping transWeight changes the axis.
    float baseMatQuat[4] = {0, 0, 0, 0};
    float baseMatTrans[3] = {0, 0, 0};
    float baseMatTransWeight = 0.0f;
    // Inverse bind matrix (row-major 3x4) for skinning.
    std::array<float, 12> invBind{};
};

struct Vertex {
    Vec3 pos;
    Vec3 normal;
    Vec2 uv;
    Vec3 tangent;
    uint8_t boneIndex[4] = {0, 0, 0, 0};
    float boneWeight[4] = {1, 0, 0, 0};
};

struct Surface {
    std::string materialName;
    // Inline Material struct offset in the zone stream when the
    // materialHandle was follow/temp (0 when alias/null). Name may
    // still be empty (alias name ptr) -- decode by offset then.
    uint32_t materialOffset = 0;
    uint32_t materialHandleFixup = 0; // raw handle value, diagnostics
    Handle<MaterialDef> material;
    uint32_t firstVertex = 0, vertexCount = 0;
    uint32_t firstIndex = 0, indexCount = 0;
    // Bones this surface actually uses (for partial skinning uploads).
    std::vector<uint16_t> bonePalette;
};

struct Lod {
    float distance = 0;             // switch distance (units)
    std::vector<Surface> surfaces;
};

struct ModelData {
    std::string name;
    int32_t numRootBones = 0; // XModel::numRootBones (dobj_skel root split)
    std::vector<Bone> bones;
    std::vector<Vertex> vertices;   // all LODs share the vertex pool
    std::vector<uint32_t> indices;
    std::vector<Lod> lods;          // lods[0] = highest detail
    Vec3 mins, maxs;                // from sane verts only (see below)
    float radius = 0;
    // Verts with finite |pos| < 200in. Outliers (desynced surface
    // data) are clamped into the sane bounds, not into +-10000.
    size_t saneVertices = 0;
    // Attachment points resolved by name at import.
    int32_t FindBone(const std::string& boneName) const {
        for (size_t i = 0; i < bones.size(); ++i) {
            const std::string& b = bones[i].name;
            if (b.size() != boneName.size()) continue;
            bool eq = true;
            for (size_t k = 0; k < b.size(); ++k)
                if (std::tolower((unsigned char)b[k]) !=
                    std::tolower((unsigned char)boneName[k])) { eq = false; break; }
            if (eq) return int32_t(i);
        }
        return -1;
    }
};

// --- xanim -------------------------------------------------------------------
struct AnimBoneTrack {
    std::string boneName;
    // XAnimParts boneCount categories (xanim_calc.cpp XAnimCalcParts):
    // rot 0 identity,1 anim zw,2 anim xyzw,3 static zw,4 static xyzw;
    // trans 5 anim byte,6 anim short,7 static,8 none. -1 = absent.
    int rotCategory = -1;
    int transCategory = -1;
    // Keyframes; times normalized 0..1 over the clip.
    struct PosKey { float time; Vec3 pos; };
    struct RotKey { float time; Quat rot; };
    std::vector<PosKey> posKeys;
    std::vector<RotKey> rotKeys;
};

struct AnimData {
    std::string name;
    float frameRate = 30.0f;
    uint32_t frameCount = 0;
    bool looped = false;
    bool additive = false;
    std::vector<AnimBoneTrack> tracks;
    // Raw XAnimParts diagnostics: boneCount[0..9] category counts
    // and names[] in stream order (quat-category sorted by the
    // linker, xanim_load_obj.cpp qsort XAnimCompareQuatParts).
    int boneCount[10] = {};
    std::vector<std::string> partNames;
    // Retail XAnimParts in retail layout (cod_xanim.h), evaluated
    // by XAnimCalcParts exactly as KisakCOD does. Null for raw/
    // pack-imported anims, which keep per-bone tracks instead.
    std::shared_ptr<cod::XAnimParts> retail;
    float Duration() const {
        return frameRate > 0 ? frameCount / frameRate : 0.0f;
    }
};

// --- import interfaces ---------------------------------------------------------
// Each returns nullptr + error on failure; never throws, never crashes
// on malformed retail data (assets are untrusted input).
std::shared_ptr<ModelData> ImportXModelRaw(
    const std::string& name, const platform::FileData& file,
    std::string& error);
std::shared_ptr<AnimData> ImportXAnimRaw(
    const std::string& name, const platform::FileData& file,
    std::string& error);
std::shared_ptr<MaterialDef> ImportMaterialRaw(
    const std::string& name, const platform::FileData& file,
    std::string& error);

// Fastfile zone reader: enumerate + extract named assets from a .ff.
// (lobby_assets.ff carries body/head/idle today.)
struct ZoneAssetInfo {
    std::string name;
    std::string type;   // "xmodel", "xanim", "material", "image", ...
    uint32_t size = 0;
};
class FastFile {
public:
    bool Open(const platform::FileData& file, std::string& error);
    const std::vector<ZoneAssetInfo>& Assets() const { return m_assets; }
    bool Extract(const std::string& name, const std::string& type,
                 platform::FileData& out) const;
private:
    platform::FileData m_file;
    std::vector<ZoneAssetInfo> m_assets;
};

// Register all CoD4 loaders with the registry:
//   .iwi/.dds -> TextureData, xmodel/xanim/material raw names -> data.
// Raw retail assets have no extension; loaders key off directory prefix
// via the registry's extension fallback handled in RegisterCod4Loaders.
void RegisterCod4Loaders(AssetRegistry& registry);

// Well-known lobby asset names (single source of truth).
namespace cod4 {
inline constexpr const char* kBodyAssault = "xmodel/body_mp_usmc_assault";
inline constexpr const char* kHeadAssault = "xmodel/head_mp_usmc_tactical_mich";
inline constexpr const char* kIdleAnim    = "xanim/casual_stand_idle";
inline constexpr const char* kHeadBone    = "J_Spine4";
} // namespace cod4

} // namespace ne::assets
