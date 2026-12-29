// xmodel_decode.cpp - see xmodel_decode.h.
#include <assets/xmodel_decode.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace ne::assets {
namespace {

// Bounds-checked little-endian reader over the zone image.
struct Reader {
    const ff::Zone& zone;
    bool Ok(uint32_t off, size_t count) const {
        return size_t(off) + count <= zone.Size() && size_t(off) + count >= off;
    }
    uint8_t U8(uint32_t off) const { return Ok(off, 1) ? zone.Data()[off] : 0; }
    uint16_t U16(uint32_t off) const {
        if (!Ok(off, 2)) return 0;
        const uint8_t* p = zone.Data() + off;
        return uint16_t(p[0] | (p[1] << 8));
    }
    int16_t I16(uint32_t off) const { return int16_t(U16(off)); }
    uint32_t U32(uint32_t off) const {
        uint32_t v = 0; zone.ReadU32(off, v); return v;
    }
    float F32(uint32_t off) const {
        uint32_t bits = U32(off); float f;
        std::memcpy(&f, &bits, 4);
        return std::isfinite(f) ? f : 0.0f;
    }
    // Resolve a pointer field. `inlineCursor` is where follow-pointer
    // data lives; when used, caller advances it by the data size.
    // Returns false for null/unresolvable.
    bool Ptr(uint32_t fixup, uint32_t inlineCursor, uint32_t& out) const {
        if (fixup == ff::kPtrFollow || fixup == ff::kPtrTemp) {
            out = inlineCursor;
            return Ok(out, 1);
        }
        if (fixup == 0) return false;
        return zone.ResolvePtr(fixup, out);
    }
    bool IsFollow(uint32_t fixup) const {
        return fixup == ff::kPtrFollow || fixup == ff::kPtrTemp;
    }
    std::string Name(uint32_t fixup, uint32_t inlineCursor,
                     uint32_t& consumed) const {
        consumed = 0;
        uint32_t off;
        if (!Ptr(fixup, inlineCursor, off)) return {};
        std::string s;
        if (!zone.ReadCString(off, s)) return {};
        if (IsFollow(fixup)) consumed = uint32_t(s.size()) + 1;
        return s;
    }
};

// PackedTexCoords is NOT IEEE half: CoD custom pack (KisakCOD
// qcommon/com_pack.cpp Vec2PackTexCoords/Vec2UnpackTexCoords).
// 16-bit half: low 14 bits clamped fixed-point magnitude, high
// 2 bits float exponent bits 30-31. Reading as IEEE half distorted
// every UV (flat orange forearms, stretched skin region).
float UnpackTexCoordHalf(uint16_t h) {
    if (!h) return 0.0f;
    uint32_t bits = (uint32_t(h) << 16) & 0x80000000u |
        (((((uint32_t(h) << 14) & 0xFFFC000u) -
           (~(uint32_t(h) << 14) & 0x10000000u)) ^ 0x80000000u) >> 1);
    float f; std::memcpy(&f, &bits, 4);
    return std::isfinite(f) ? f : 0.0f;
}

// PackedUnitVec: bytes xyz scaled by (w + 192) / 32385 (com_pack.cpp).
Vec3 UnpackUnitVec(const Reader& r, uint32_t off) {
    float scale = (float(r.U8(off + 3)) + 192.0f) / 32385.0f;
    Vec3 v{(float(r.U8(off)) - 127.0f) * scale,
           (float(r.U8(off + 1)) - 127.0f) * scale,
           (float(r.U8(off + 2)) - 127.0f) * scale};
    float len = std::sqrt(v.x * v.x + v.y * v.y + v.z * v.z);
    if (len > 1e-6f) { v.x /= len; v.y /= len; v.z /= len; }
    return v;
}

Quat NormalizeQuat(Quat q) {
    float len = std::sqrt(q.x * q.x + q.y * q.y + q.z * q.z + q.w * q.w);
    if (len < 1e-6f) return {0, 0, 0, 1};
    return {q.x / len, q.y / len, q.z / len, q.w / len};
}

// Inverse bind (row-major 3x4) from bind pos/rot: R^T | -R^T t.
std::array<float, 12> InvBind(Vec3 t, Quat q) {
    q = NormalizeQuat(q);
    float x = q.x, y = q.y, z = q.z, w = q.w;
    float r[3][3] = {
        {1 - 2 * (y * y + z * z), 2 * (x * y - z * w), 2 * (x * z + y * w)},
        {2 * (x * y + z * w), 1 - 2 * (x * x + z * z), 2 * (y * z - x * w)},
        {2 * (x * z - y * w), 2 * (y * z + x * w), 1 - 2 * (x * x + y * y)}};
    std::array<float, 12> m{};
    for (int i = 0; i < 3; ++i) {
        for (int j = 0; j < 3; ++j) m[i * 4 + j] = r[j][i];
        m[i * 4 + 3] = -(r[0][i] * t.x + r[1][i] * t.y + r[2][i] * t.z);
    }
    return m;
}

constexpr uint32_t kXModelSize = 220;
constexpr uint32_t kXSurfaceSize = 56;
constexpr uint32_t kPackedVertexSize = 32;
constexpr uint32_t kXAnimPartsSize = 88;
constexpr uint32_t kMaterialNameMax = 512;

// Header-field dump appended to decode errors so a scan-found
// header can be judged from the log alone (Charles: viewmodel_m4_mp
// in common_mp.ff, walked 2, scan recovery).
std::string XModelHeaderDump(const Reader& r, uint32_t base,
                             const std::string& name) {
    char buf[512];
    std::snprintf(buf, sizeof(buf),
        " [xmodel '%s' @%u bones %u root %u surfs %u lods %d "
        "radius %.2f mins %.1f %.1f %.1f maxs %.1f %.1f %.1f "
        "ptrs boneNames %08x parent %08x quats %08x trans %08x "
        "partClass %08x baseMat %08x surfs %08x materials %08x "
        "collSurfs %08x boneInfo %08x physPreset %08x physGeoms %08x]",
        name.c_str(), base, r.U8(base + 4), r.U8(base + 5),
        r.U8(base + 6), int(r.I16(base + 196)), double(r.F32(base + 168)),
        double(r.F32(base + 172)), double(r.F32(base + 176)),
        double(r.F32(base + 180)), double(r.F32(base + 184)),
        double(r.F32(base + 188)), double(r.F32(base + 192)),
        r.U32(base + 8), r.U32(base + 12), r.U32(base + 16),
        r.U32(base + 20), r.U32(base + 24), r.U32(base + 28),
        r.U32(base + 32), r.U32(base + 36), r.U32(base + 152),
        r.U32(base + 164), r.U32(base + 212), r.U32(base + 216));
    return buf;
}

} // namespace

ZoneStrings::ZoneStrings(const ff::Zone& zone) {
    // Parsed by Zone::Open from the stream-order string list.
    m_strings = zone.ScriptStrings();
}

std::string ZoneStrings::Get(uint16_t id) const {
    // Script string ids in zones index the string list directly;
    // some linkers offset by the reserved ids, so fall back to id-1
    // only when the direct slot is empty.
    if (id < m_strings.size() && !m_strings[id].empty())
        return m_strings[id];
    return {};
}

std::shared_ptr<ModelData> DecodeXModel(const ff::Zone& zone,
                                        const ff::ZoneAsset& asset,
                                        const ZoneStrings& strings,
                                        std::string& error) {
    error.clear();
    Reader r{zone};
    const uint32_t base = asset.headerOffset;
    if (asset.type != ff::AssetType::XModel || !r.Ok(base, kXModelSize)) {
        error = "xmodel header out of bounds";
        return nullptr;
    }
    auto model = std::make_shared<ModelData>();
    uint32_t cursor = base + kXModelSize; // inline (follow) data cursor

    uint32_t consumed = 0;
    model->name = r.Name(r.U32(base + 0), cursor, consumed);
    cursor += consumed;
    if (model->name.empty()) model->name = asset.name;

    const int numBones = r.U8(base + 4);
    const int numRootBones = r.U8(base + 5);
    const int numSurfs = r.U8(base + 6);
    if (numBones > 128 || numRootBones > numBones || numSurfs > 64) {
        error = "implausible xmodel bone/surface counts";
        return nullptr;
    }
    const int numNonRoot = numBones - numRootBones;

    // Field order = Load_XModel: boneNames, parentList, quats, trans,
    // partClassification, baseMat, surfs, materialHandles, collSurfs,
    // boneInfo, physPreset, physGeoms.
    // Plain-pointer arrays stream inline ONLY when following (-1)
    // (unlinker load_xmodel.cpp: every array is DB_IsFollowingPtr-
    // gated; alias = already loaded, no stream bytes). Treating
    // surfs/materialHandles as unconditional consumed the following
    // asset's bytes for alias-array models (shared weapon surfaces)
    // and desynced decode. Alias arrays resolve through recorded
    // alias slots when the walk placed them; otherwise fail with
    // the header dump instead of reading shifted garbage.
    auto takeArray = [&](uint32_t fieldOff, size_t bytes,
                         uint32_t& out) -> bool {
        uint32_t fixup = r.U32(base + fieldOff);
        if (fixup == 0) { out = 0; return true; } // absent array: defaults
        if (!r.Ptr(fixup, cursor, out) || !r.Ok(out, bytes)) return false;
        if (r.IsFollow(fixup)) cursor += uint32_t(bytes);
        return true;
    };

    uint32_t boneNames = 0, parentList = 0, quats = 0, trans = 0;
    uint32_t partClass = 0, baseMat = 0;
    if (!takeArray(8, 2 * numBones, boneNames) ||
        !takeArray(12, numNonRoot, parentList) ||
        !takeArray(16, 8 * numNonRoot, quats) ||
        !takeArray(20, 16 * numNonRoot, trans) ||
        !takeArray(24, numBones, partClass) ||
        !takeArray(28, 32 * numBones, baseMat)) {
        error = "xmodel bone arrays out of bounds" + XModelHeaderDump(r, base, model->name);
        return nullptr;
    }
    (void)partClass;

    model->numRootBones = numRootBones;
    model->bones.resize(numBones);
    for (int i = 0; i < numBones; ++i) {
        Bone& bone = model->bones[i];
        bone.name = boneNames ? strings.Get(r.U16(boneNames + 2 * i)) : "";
        if (bone.name.empty()) bone.name = "bone_" + std::to_string(i);
        if (i < numRootBones) {
            bone.parent = -1;
            if (baseMat) { // DObjAnimMat: quat[4], trans[3], transWeight
                uint32_t m = baseMat + 32 * i;
                bone.bindRot = NormalizeQuat({r.F32(m), r.F32(m + 4),
                                              r.F32(m + 8), r.F32(m + 12)});
                bone.bindPos = {r.F32(m + 16), r.F32(m + 20), r.F32(m + 24)};
            }
        } else {
            int j = i - numRootBones;
            // parentList stores distance back to parent.
            int back = parentList ? r.U8(parentList + j) : 0;
            bone.parent = (back > 0 && back <= i) ? i - back : -1;
            if (quats) { // int16 quat xyzw / 32767
                uint32_t q = quats + 8 * j;
                bone.bindRot = NormalizeQuat({
                    r.I16(q) / 32767.0f, r.I16(q + 2) / 32767.0f,
                    r.I16(q + 4) / 32767.0f, r.I16(q + 6) / 32767.0f});
            }
            if (trans) { // packed float trans[3] per child bone
                // (array allocated/written 16*numNonRoot bytes, but
                // values are packed 3 floats/bone: linker
                // xmodel_load_obj.cpp trans+=3, unlinker
                // xmodel_parts.cpp model.trans[child*3]. Stride 16
                // gave every child after the first a wrong bindPos.)
                uint32_t t = trans + 12 * j;
                bone.bindPos = {r.F32(t), r.F32(t + 4), r.F32(t + 8)};
            }
        }
        if (baseMat) { // baseMat[i] = world bind (all bones)
            uint32_t m = baseMat + 32 * i;
            bone.bindWorldRot = NormalizeQuat({r.F32(m), r.F32(m + 4),
                                               r.F32(m + 8), r.F32(m + 12)});
            bone.bindWorldPos = {r.F32(m + 16), r.F32(m + 20),
                                 r.F32(m + 24)};
            bone.baseMatQuat[0] = r.F32(m);
            bone.baseMatQuat[1] = r.F32(m + 4);
            bone.baseMatQuat[2] = r.F32(m + 8);
            bone.baseMatQuat[3] = r.F32(m + 12);
            bone.baseMatTrans[0] = r.F32(m + 16);
            bone.baseMatTrans[1] = r.F32(m + 20);
            bone.baseMatTrans[2] = r.F32(m + 24);
            bone.baseMatTransWeight = r.F32(m + 28);
            bone.hasBindWorld = true;
        }
        bone.invBind = InvBind(bone.bindPos, bone.bindRot);
    }

    // Surfaces + materials, retail stream order (Load_XModel):
    // surfs array, each surface's nested data (vertsBlend, verts0,
    // vertList + collision trees, triIndices), materialHandles
    // array, each handle's nested Material. `cursor` tracks it.
    uint32_t surfs = 0;
    if (numSurfs > 0 &&
        !takeArray(32, kXSurfaceSize * numSurfs, surfs)) {
        error = "xmodel surface array out of bounds" + XModelHeaderDump(r, base, model->name);
        return nullptr;
    }
    struct SurfData { uint32_t vertsBlend=0, verts0=0, vertList=0,
                      triIndices=0, vertListCount=0; };
    std::vector<SurfData> surfData(numSurfs);
    for (int s = 0; s < numSurfs; ++s) {
        const uint32_t sb = surfs + kXSurfaceSize * s;
        const int vertCount = r.U16(sb + 2);
        const int triCount = r.U16(sb + 4);
        int blendCounts[4];
        for (int k = 0; k < 4; ++k) blendCounts[k] = r.I16(sb + 16 + 2 * k);
        const size_t blendShorts = size_t(std::max(0, blendCounts[0])) +
            3 * size_t(std::max(0, blendCounts[1])) +
            5 * size_t(std::max(0, blendCounts[2])) +
            7 * size_t(std::max(0, blendCounts[3]));
        SurfData& sd = surfData[s];
        sd.vertListCount = r.U32(sb + 32);
        if (sd.vertListCount > 4096) {
            error = "implausible xmodel vertListCount";
            return nullptr;
        }
        auto surfArray = [&](uint32_t fixup, size_t bytes,
                             uint32_t& out) -> bool {
            if (fixup == 0) { out = 0; return bytes == 0; }
            if (!r.Ptr(fixup, cursor, out) || !r.Ok(out, bytes))
                return false;
            if (r.IsFollow(fixup)) cursor += uint32_t(bytes);
            return true;
        };
        if (!surfArray(r.U32(sb + 24), 2 * blendShorts, sd.vertsBlend) ||
            !surfArray(r.U32(sb + 28), kPackedVertexSize * vertCount,
                       sd.verts0) ||
            !surfArray(r.U32(sb + 36), 12 * sd.vertListCount,
                       sd.vertList)) {
            error = "xmodel surface data out of bounds" + XModelHeaderDump(r, base, model->name);
            return nullptr;
        }
        if (sd.vertList && r.U32(sb + 36) == ff::kPtrFollow) {
            for (uint32_t v = 0; v < sd.vertListCount; ++v) {
                uint32_t tree = r.U32(sd.vertList + 12 * v + 8);
                if (tree == ff::kPtrFollow) { // retail: ==-1 only
                    if (!r.Ok(cursor, 40)) {
                        error = "xmodel collision tree out of bounds";
                        return nullptr;
                    }
                    // XSurfaceCollisionTree: nodeCount@24 nodes@28
                    // leafCount@32 leafs@36 (xanim.h). Wrong offsets
                    // here desynced all later surfaces + materials.
                    uint32_t nodes = r.U32(cursor + 24);
                    uint32_t leafs = r.U32(cursor + 32);
                    uint32_t nodesPtr = r.U32(cursor + 28);
                    uint32_t leafsPtr = r.U32(cursor + 36);
                    if (nodes > 65536 || leafs > 65536) {
                        error = "xmodel collision tree counts implausible";
                        return nullptr;
                    }
                    cursor += 40;
                    if (nodesPtr) cursor += 16 * nodes;
                    if (leafsPtr) cursor += 2 * leafs;
                    if (!r.Ok(cursor, 0)) {
                        error = "xmodel collision tree out of bounds";
                        return nullptr;
                    }
                }
            }
        }
        if (!surfArray(r.U32(sb + 12), 2 * 3 * triCount,
                       sd.triIndices)) {
            error = "xmodel surface indices out of bounds" + XModelHeaderDump(r, base, model->name);
            return nullptr;
        }
    }
    // Material handles + nested materials (names only; full decode
    // happens by name through DecodeMaterialByName).
    std::vector<std::string> surfMaterialNames(numSurfs);
    std::vector<uint32_t> surfMaterialOffsets(numSurfs, 0);
    std::vector<uint32_t> surfMaterialFixups(numSurfs, 0);
    uint32_t materials = 0;
    if (numSurfs > 0 && !takeArray(36, 4 * numSurfs, materials)) {
        // Alias materialHandles whose slot the walk never recorded
        // (scan recovery): geometry is still decodable, surfaces
        // just get fallback materials. Follow-pointer overrun is
        // real corruption and stays fatal.
        if (r.IsFollow(r.U32(base + 36))) {
            error = "xmodel material handles out of bounds" +
                    XModelHeaderDump(r, base, model->name);
            return nullptr;
        }
        materials = 0;
    }
    if (materials) {
        for (int s = 0; s < numSurfs; ++s) {
            uint32_t mfix = r.U32(materials + 4 * s);
            surfMaterialFixups[s] = mfix;
            if (mfix == ff::kPtrFollow || mfix == ff::kPtrTemp) {
                surfMaterialOffsets[s] = cursor;
                // Material.info.name@0, inline string right past the
                // 80B struct; name ptr may be follow (-1) or temp (-2).
                if (r.Ok(cursor, 80) &&
                    (r.U32(cursor) == ff::kPtrFollow ||
                     r.U32(cursor) == ff::kPtrTemp))
                    zone.ReadCString(cursor + 80, surfMaterialNames[s]);
                uint32_t end = cursor;
                if (!ff::SkipAssetStream(zone, ff::AssetType::Material,
                                         cursor, end)) {
                    error = "xmodel nested material out of bounds";
                    return nullptr;
                }
                cursor = end;
            } else if (mfix != 0) {
                // Block alias ((4<<28)|slotPos)+1: the material was
                // first loaded through an earlier slot (another
                // xmodel's materialHandles entry, a top-level asset
                // header, or an inserted slot). The zone walker
                // recorded those slots; resolve to that material so
                // the surface gets its real body material instead
                // of falling back to flat grey.
                if (const ff::ZoneAsset* rec = zone.ResolveAlias(
                        mfix, ff::AssetType::Material)) {
                    surfMaterialNames[s] = rec->name;
                    surfMaterialOffsets[s] = rec->headerOffset;
                }
            }
        }
    }
    std::vector<Surface> surfaces;
    size_t saneVerts = 0;
    for (int s = 0; s < numSurfs; ++s) {
        const uint32_t sb = surfs + kXSurfaceSize * s;
        const int vertCount = r.U16(sb + 2);
        const int triCount = r.U16(sb + 4);
        int blendCounts[4];
        for (int k = 0; k < 4; ++k) blendCounts[k] = r.I16(sb + 16 + 2 * k);
        const size_t blendShorts = size_t(std::max(0, blendCounts[0])) +
            3 * size_t(std::max(0, blendCounts[1])) +
            5 * size_t(std::max(0, blendCounts[2])) +
            7 * size_t(std::max(0, blendCounts[3]));
        const uint32_t vertsBlend = surfData[s].vertsBlend;
        const uint32_t verts0 = surfData[s].verts0;
        const uint32_t vertList = surfData[s].vertList;
        const uint32_t triIndices = surfData[s].triIndices;
        const uint32_t vertListCount = surfData[s].vertListCount;
        Surface surf;
        surf.firstVertex = uint32_t(model->vertices.size());
        surf.vertexCount = uint32_t(vertCount);
        surf.firstIndex = uint32_t(model->indices.size());
        surf.indexCount = uint32_t(3 * triCount);
        surf.materialName = surfMaterialNames[s];
        surf.materialOffset = surfMaterialOffsets[s];
        surf.materialHandleFixup = surfMaterialFixups[s];

        // Rigid bone per vert range (vertList), default bone 0.
        std::vector<uint16_t> rigidBone(vertCount, 0);
        if (vertList && vertListCount <= 1024) {
            // XRigidVertList: boneOffset, vertCount, triOffset,
            // triCount, collisionTree. KisakCOD r_dobj_skin.cpp:
            // bone index = boneOffset >> 6 (64B DObjSkelMat stride).
            // Verts grouped by bone in list order: sequential cursor.
            int cursorVert = 0;
            for (uint32_t v = 0; v < vertListCount; ++v) {
                uint32_t e = vertList + 12 * v;
                int bone = r.U16(e) >> 6, count = r.U16(e + 2);
                bone = std::min(bone, std::max(0, numBones - 1));
                for (int i = cursorVert;
                     i < std::min(vertCount, cursorVert + count); ++i)
                    rigidBone[i] = uint16_t(bone);
                cursorVert += count;
            }
        }

        size_t blendPos = 0;
        int blendStage = 0, blendInStage = 0;
        for (int i = 0; i < vertCount; ++i) {
            Vertex vtx;
            if (verts0) {
                uint32_t v = verts0 + kPackedVertexSize * i;
                vtx.pos = {r.F32(v), r.F32(v + 4), r.F32(v + 8)};
                // Sane = finite, |pos| < 200in (character ~70in).
                // Outliers are clamped into the sane bounds after
                // all surfaces decode (below), never +-10000, which
                // poisoned bounds/camera (Charles log). Model is
                // rejected if sane verts are not the majority.
                auto saneComp = [](float c) {
                    return std::isfinite(c) && std::fabs(c) < 200.0f;
                };
                if (saneComp(vtx.pos.x) && saneComp(vtx.pos.y) &&
                    saneComp(vtx.pos.z))
                    ++saneVerts;
                uint32_t tc = r.U32(v + 20);
                // PackedTexCoords: CoD custom pack, u high, v low
                // (com_pack.cpp Vec2PackTexCoords: v | u<<16).
                vtx.uv = {UnpackTexCoordHalf(uint16_t(tc >> 16)),
                          UnpackTexCoordHalf(uint16_t(tc & 0xFFFF))};
                vtx.normal = UnpackUnitVec(r, v + 24);
                vtx.tangent = UnpackUnitVec(r, v + 28);
            }
            vtx.boneIndex[0] = uint8_t(rigidBone[i]);
            vtx.boneWeight[0] = 1.0f;
            // vertsBlend layout (KisakCOD xmodel_load_obj.cpp:788-838,
            // unlinker load_r_xsurface.cpp): verts grouped by weight
            // stage; stage k vert = [baseBoneOffset,
            // (blendBoneOffset, weight) x k]. Bone entries are
            // boneOffset = boneIndex << 6 (64B DObjSkelMat stride),
            // NOT raw bone indices -- reading them raw clamped to
            // bone 255 and exploded blended verts (head spikes).
            // Base bone short comes FIRST, then the pairs.
            while (blendStage < 4 && blendInStage >= std::max(0, blendCounts[blendStage])) {
                blendStage++; blendInStage = 0;
            }
            if (vertsBlend && blendStage < 4) {
                auto nextShort = [&]() -> uint16_t {
                    return blendPos < blendShorts
                               ? r.U16(vertsBlend + 2 * blendPos++)
                               : uint16_t(0);
                };
                auto boneOf = [&](uint16_t boneOffset) {
                    return uint8_t(std::clamp<int>(boneOffset >> 6, 0,
                                        std::max(0, numBones - 1)));
                };
                vtx.boneIndex[0] = boneOf(nextShort());
                float used = 0;
                for (int k = 1; k <= blendStage && k < 4; ++k) {
                    vtx.boneIndex[k] = boneOf(nextShort());
                    vtx.boneWeight[k] = nextShort() / 65535.0f;
                    used += vtx.boneWeight[k];
                }
                vtx.boneWeight[0] = std::max(0.0f, 1.0f - used);
                blendInStage++;
            }
            for (int k = 0; k < 4; ++k)
                if (vtx.boneWeight[k] > 0 &&
                    std::find(surf.bonePalette.begin(), surf.bonePalette.end(),
                              vtx.boneIndex[k]) == surf.bonePalette.end())
                    surf.bonePalette.push_back(vtx.boneIndex[k]);
            model->vertices.push_back(vtx);
        }
        for (int i = 0; i < 3 * triCount; ++i) {
            uint32_t idx = triIndices ? r.U16(triIndices + 2 * i) : 0;
            if (idx >= uint32_t(vertCount)) idx = 0; // clamp bad index
            model->indices.push_back(surf.firstVertex + idx);
        }
        surfaces.push_back(std::move(surf));
    }

    model->saneVertices = saneVerts;
    if (!model->vertices.empty() &&
        saneVerts * 2 <= model->vertices.size()) {
        error = "xmodel '" + model->name + "' vertex data implausible (" +
                std::to_string(saneVerts) + " sane of " +
                std::to_string(model->vertices.size()) +
                " verts); stream cursor desync";
        return nullptr;
    }
    // LODs: lodInfo[4] at offset 40, 28 bytes each.
    const int numLods = std::clamp<int>(r.I16(base + 196), 0, 4);
    for (int l = 0; l < numLods; ++l) {
        uint32_t lb = base + 40 + 28 * l;
        Lod lod;
        lod.distance = r.F32(lb);
        int count = r.U16(lb + 4), first = r.U16(lb + 6);
        for (int s = first; s < std::min(numSurfs, first + count); ++s)
            lod.surfaces.push_back(surfaces[s]);
        if (!lod.surfaces.empty()) model->lods.push_back(std::move(lod));
    }
    if (model->lods.empty() && !surfaces.empty()) {
        Lod lod; lod.surfaces = surfaces;
        model->lods.push_back(std::move(lod));
    }

    model->radius = r.F32(base + 168);
    model->mins = {r.F32(base + 172), r.F32(base + 176), r.F32(base + 180)};
    model->maxs = {r.F32(base + 184), r.F32(base + 188), r.F32(base + 192)};
    auto saneBounds = [&] {
        return std::isfinite(model->radius) && model->radius > 0 &&
               model->radius < 10000 &&
               model->mins.x <= model->maxs.x &&
               model->mins.y <= model->maxs.y &&
               model->mins.z <= model->maxs.z &&
               std::fabs(model->mins.x) < 10000 &&
               std::fabs(model->maxs.z) < 10000;
    };
    if (!model->vertices.empty() || !saneBounds()) {
        if (!model->vertices.empty()) {
        // Bounds from sane verts only; outliers clamped into them so
        // a few desynced verts cannot blow up height/camera.
        auto saneComp = [](float c) {
            return std::isfinite(c) && std::fabs(c) < 200.0f;
        };
        Vec3 mn{1e30f, 1e30f, 1e30f}, mx{-1e30f, -1e30f, -1e30f};
        for (auto& v : model->vertices) {
            if (!saneComp(v.pos.x) || !saneComp(v.pos.y) ||
                !saneComp(v.pos.z))
                continue;
            mn.x = std::min(mn.x, v.pos.x); mn.y = std::min(mn.y, v.pos.y);
            mn.z = std::min(mn.z, v.pos.z); mx.x = std::max(mx.x, v.pos.x);
            mx.y = std::max(mx.y, v.pos.y); mx.z = std::max(mx.z, v.pos.z);
        }
        if (mn.x > mx.x) { mn = {-36, -36, 0}; mx = {36, 36, 72}; }
        for (auto& v : model->vertices) {
            v.pos.x = std::isfinite(v.pos.x)
                          ? std::clamp(v.pos.x, mn.x, mx.x) : mn.x;
            v.pos.y = std::isfinite(v.pos.y)
                          ? std::clamp(v.pos.y, mn.y, mx.y) : mn.y;
            v.pos.z = std::isfinite(v.pos.z)
                          ? std::clamp(v.pos.z, mn.z, mx.z) : mn.z;
        }
        model->mins = mn; model->maxs = mx;
        float dx = mx.x - mn.x, dy = mx.y - mn.y, dz = mx.z - mn.z;
        model->radius = 0.5f * std::sqrt(dx * dx + dy * dy + dz * dz);
        } else {
            model->mins = {-36, -36, 0}; model->maxs = {36, 36, 72};
            model->radius = 54;
        }
    }
    return model;
}

std::shared_ptr<ModelData> DecodeXModelByName(const ff::Zone& zone,
                                              const std::string& name,
                                              std::string& error) {
    const ff::ZoneAsset* asset = zone.Find(name, ff::AssetType::XModel);
    if (!asset) { error = "xmodel not in zone: " + name; return nullptr; }
    ZoneStrings strings(zone);
    return DecodeXModel(zone, *asset, strings, error);
}

// --- xanim -------------------------------------------------------------------
// Retail method (Charles, 2026-12-29: implement KisakCOD's system,
// no conversion): XAnimParts is captured in retail in-memory layout
// (cod::XAnimParts, src/anim/cod_xanim.h) and evaluated by the
// XAnimCalcParts port there. This function only walks the loader
// stream exactly as Load_XAnimParts does and copies the arrays.
//
// Stream order (unlinker_pc load_xanim.cpp:152 Load_XAnimParts;
// KisakCOD db_load.cpp Load_XAnimParts): header 88B, name XString,
// names (script-string array, boneCount[9]), notify (8B each),
// deltaPart, dataByte, dataShort, dataInt, randomDataShort,
// randomDataByte, randomDataInt, indices.
// Pointer rule (zone_stream.h): follow (0xFFFFFFFF) / inserted
// (0xFFFFFFFE) data is inline next and advances the cursor; an
// alias fixup resolves to the slot the object first loaded through
// and consumes NO stream bytes. The old decoder violated this for
// deltaPart (nested trans/quat skipped even when deltaPart itself
// was an alias) and for indices (always assumed inline), shifting
// dataByte and corrupting every trans bone byte after it -- the
// pb_hold_idle 'bone index out of range' desync.
std::shared_ptr<AnimData> DecodeXAnim(const ff::Zone& zone,
                                      const ff::ZoneAsset& asset,
                                      const ZoneStrings& strings,
                                      std::string& error,
                                      std::string* warnings) {
    error.clear();
    Reader r{zone};
    const uint32_t base = asset.headerOffset;
    auto warn = [&](const std::string& msg) {
        if (warnings) { if (!warnings->empty()) *warnings += "; "; *warnings += msg; }
    };
    if (asset.type != ff::AssetType::XAnim || !r.Ok(base, kXAnimPartsSize)) {
        error = "xanim header out of bounds";
        return nullptr;
    }
    auto anim = std::make_shared<AnimData>();
    auto parts = std::make_shared<cod::XAnimParts>();
    uint32_t cursor = base + kXAnimPartsSize;
    uint32_t consumed = 0;
    anim->name = r.Name(r.U32(base + 0), cursor, consumed);
    cursor += consumed;
    if (anim->name.empty()) anim->name = asset.name;
    parts->name = anim->name;

    // XAnimParts header fields (xanim.h:155, 88 bytes).
    parts->dataByteCount = r.U16(base + 4);
    parts->dataShortCount = r.U16(base + 6);
    parts->dataIntCount = r.U16(base + 8);
    parts->randomDataByteCount = r.U16(base + 10);
    parts->randomDataIntCount = r.U16(base + 12);
    parts->numframes = r.U16(base + 14);
    parts->bLoop = r.U8(base + 16) != 0;
    parts->bDelta = r.U8(base + 17) != 0;
    for (int i = 0; i < 10; ++i) parts->boneCount[i] = r.U8(base + 18 + i);
    parts->notifyCount = r.U8(base + 28);
    parts->randomDataShortCount = r.U32(base + 32);
    parts->indexCount = r.U32(base + 36);
    parts->framerate = r.F32(base + 40);
    parts->frequency = r.F32(base + 44);
    anim->frameCount = parts->numframes;
    anim->looped = parts->bLoop;
    anim->additive = parts->bDelta;
    anim->frameRate = parts->framerate;
    if (anim->frameRate <= 0 || anim->frameRate > 240) anim->frameRate = 30;
    if (parts->boneCount[9] > 128) {
        error = "implausible xanim counts";
        return nullptr;
    }
    for (int i = 0; i < 10; ++i) anim->boneCount[i] = parts->boneCount[i];

    // take(): resolve a pointer field at `fieldOff`; follow/inserted
    // data sits at the cursor and advances it, alias data is read
    // from its recorded slot and advances nothing.
    auto take = [&](uint32_t fieldOff, size_t bytes, uint32_t& out,
                    bool& wasFollow) -> bool {
        uint32_t fixup = r.U32(base + fieldOff);
        wasFollow = r.IsFollow(fixup);
        if (fixup == 0) { out = 0; return bytes == 0; }
        if (!r.Ptr(fixup, cursor, out) || !r.Ok(out, bytes))
            return false;
        if (wasFollow) cursor += uint32_t(bytes);
        return true;
    };
    auto copyBytes = [&](uint32_t off, size_t bytes,
                         std::vector<uint8_t>& dst) {
        dst.assign(zone.Data() + off, zone.Data() + off + bytes);
    };
    auto copyShorts = [&](uint32_t off, size_t count,
                          std::vector<int16_t>& dst) {
        dst.resize(count);
        for (size_t i = 0; i < count; ++i)
            dst[i] = r.I16(off + 2 * uint32_t(i));
    };
    auto copyInts = [&](uint32_t off, size_t count,
                        std::vector<int32_t>& dst) {
        dst.resize(count);
        for (size_t i = 0; i < count; ++i)
            dst[i] = int32_t(r.U32(off + 4 * uint32_t(i)));
    };

    uint32_t names = 0, notify = 0, delta = 0;
    bool namesFollow = false, notifyFollow = false, deltaFollow = false;
    if (!take(48, 2 * size_t(parts->boneCount[9]), names, namesFollow) ||
        !take(80, 8 * size_t(parts->notifyCount), notify, notifyFollow) ||
        !take(84, parts->bDelta ? 8 : 0, delta, deltaFollow)) {
        error = "xanim data arrays out of bounds";
        return nullptr;
    }
    (void)namesFollow; (void)notify; (void)notifyFollow;

    // deltaPart (xanim.h:144 XAnimDeltaPart {trans, quat}).
    // Load_XAnimDeltaPart (load_xanim.cpp:118): struct streamed,
    // then trans if follow, then quat if follow. Alias trans/quat
    // consume nothing. When deltaPart itself is an alias, its
    // nested follow data sits after the ORIGINAL struct, so parse
    // with a local cursor anchored at the resolved struct and only
    // charge the main cursor when deltaPart was follow here.
    if (delta) {
        parts->hasDelta = true;
        uint32_t local = delta + 8;
        auto parseTrans = [&](uint32_t fixup) -> bool {
            if (!fixup) return true;
            uint32_t off;
            bool follow = r.IsFollow(fixup);
            if (!r.Ptr(fixup, local, off) || !r.Ok(off, 4)) return false;
            if (follow) local += 4;
            // Load_XAnimPartTrans (load_xanim.cpp:500): 4B header
            // (size u16, smallTrans u8), then data.
            cod::XAnimDeltaTrans& t = parts->deltaTrans;
            t.present = true;
            t.size = r.U16(off);
            t.smallTrans = r.U8(off + 2) != 0;
            uint32_t data = follow ? local : off + 4;
            if (t.size == 0) { // frame0 vec3, 12B inline
                if (!r.Ok(data, 12)) return false;
                for (int i = 0; i < 3; ++i) t.mins[i] = r.F32(data + 4 * i);
                if (follow) local += 12;
                return true;
            }
            // Load_XAnimPartTransFrames (:478): 28B streamed
            // (mins[3], size[3], frames ptr), then indices array
            // (size+1 byte/short), then frames array if follow.
            if (!r.Ok(data, 28)) return false;
            for (int i = 0; i < 3; ++i) {
                t.mins[i] = r.F32(data + 4 * i);
                t.sizeVec[i] = r.F32(data + 12 + 4 * i);
            }
            uint32_t framesFixup = r.U32(data + 24);
            uint32_t idxOff = data + 28;
            size_t idxBytes = size_t(t.size + 1) *
                              (parts->numframes >= 256 ? 2 : 1);
            if (!r.Ok(idxOff, idxBytes)) return false;
            if (parts->numframes >= 256) {
                t.indicesShort.resize(t.size + 1);
                for (size_t i = 0; i < t.indicesShort.size(); ++i)
                    t.indicesShort[i] = r.U16(idxOff + 2 * uint32_t(i));
            } else {
                copyBytes(idxOff, idxBytes, t.indicesByte);
            }
            uint32_t framesCursor = idxOff + uint32_t(idxBytes);
            size_t frameElems = 3 * size_t(t.size + 1);
            size_t frameBytes = frameElems * (t.smallTrans ? 1 : 2);
            uint32_t framesOff;
            if (!framesFixup ||
                !r.Ptr(framesFixup, framesCursor, framesOff) ||
                !r.Ok(framesOff, frameBytes))
                return false;
            if (t.smallTrans) {
                copyBytes(framesOff, frameBytes, t.framesByte);
            } else {
                t.framesShort.resize(frameElems);
                for (size_t i = 0; i < frameElems; ++i)
                    t.framesShort[i] = r.U16(framesOff + 2 * uint32_t(i));
            }
            if (follow) {
                local = framesCursor;
                if (r.IsFollow(framesFixup)) local += uint32_t(frameBytes);
            }
            return true;
        };
        auto parseQuat = [&](uint32_t fixup) -> bool {
            if (!fixup) return true;
            uint32_t off;
            bool follow = r.IsFollow(fixup);
            if (!r.Ptr(fixup, local, off) || !r.Ok(off, 4)) return false;
            if (follow) local += 4;
            // Load_XAnimDeltaPartQuat (load_xanim.cpp:375): 4B
            // header (size u16), then data.
            cod::XAnimDeltaQuat& q = parts->deltaQuat;
            q.present = true;
            q.size = r.U16(off);
            uint32_t data = follow ? local : off + 4;
            if (q.size == 0) { // frame0 XQuat2, 4B inline
                if (!r.Ok(data, 4)) return false;
                q.frame0[0] = r.I16(data);
                q.frame0[1] = r.I16(data + 2);
                if (follow) local += 4;
                return true;
            }
            // Load_XAnimDeltaPartQuatDataFrames (:76): 4B frames
            // ptr streamed, then indices (size+1), then frames
            // array (XQuat2 each) if follow.
            if (!r.Ok(data, 4)) return false;
            uint32_t framesFixup = r.U32(data);
            uint32_t idxOff = data + 4;
            size_t idxBytes = size_t(q.size + 1) *
                              (parts->numframes >= 256 ? 2 : 1);
            if (!r.Ok(idxOff, idxBytes)) return false;
            if (parts->numframes >= 256) {
                q.indicesShort.resize(q.size + 1);
                for (size_t i = 0; i < q.indicesShort.size(); ++i)
                    q.indicesShort[i] = r.U16(idxOff + 2 * uint32_t(i));
            } else {
                copyBytes(idxOff, idxBytes, q.indicesByte);
            }
            uint32_t framesCursor = idxOff + uint32_t(idxBytes);
            size_t frameBytes = 4 * size_t(q.size + 1);
            uint32_t framesOff;
            if (!framesFixup ||
                !r.Ptr(framesFixup, framesCursor, framesOff) ||
                !r.Ok(framesOff, frameBytes))
                return false;
            copyShorts(framesOff, 2 * size_t(q.size + 1), q.frames);
            if (follow) {
                local = framesCursor;
                if (r.IsFollow(framesFixup)) local += uint32_t(frameBytes);
            }
            return true;
        };
        if (!parseTrans(r.U32(delta)) || !parseQuat(r.U32(delta + 4))) {
            error = "xanim delta part out of bounds";
            return nullptr;
        }
        if (deltaFollow) cursor = local;
    }

    // Packed arrays, in Load_XAnimParts order.
    uint32_t off = 0; bool follow = false;
    if (!take(52, parts->dataByteCount, off, follow)) goto oob;
    if (off) copyBytes(off, parts->dataByteCount, parts->dataByte);
    if (!take(56, 2 * size_t(parts->dataShortCount), off, follow)) goto oob;
    if (off) copyShorts(off, parts->dataShortCount, parts->dataShort);
    if (!take(60, 4 * size_t(parts->dataIntCount), off, follow)) goto oob;
    if (off) copyInts(off, parts->dataIntCount, parts->dataInt);
    if (!take(64, 2 * size_t(parts->randomDataShortCount), off, follow))
        goto oob;
    if (off) copyShorts(off, parts->randomDataShortCount,
                        parts->randomDataShort);
    if (!take(68, parts->randomDataByteCount, off, follow)) goto oob;
    if (off) copyBytes(off, parts->randomDataByteCount,
                       parts->randomDataByte);
    if (!take(72, 4 * size_t(parts->randomDataIntCount), off, follow))
        goto oob;
    if (off) copyInts(off, parts->randomDataIntCount,
                      parts->randomDataInt);
    // indices (Load_XAnimIndices, load_xanim.cpp:10): follow data
    // inline, alias resolves with no stream bytes.
    {
        size_t idxBytes = size_t(parts->indexCount) *
                          (parts->numframes >= 256 ? 2 : 1);
        if (!take(76, idxBytes, off, follow)) goto oob;
        if (off && parts->indexCount) {
            if (parts->numframes >= 256) {
                parts->indicesShort.resize(parts->indexCount);
                for (size_t i = 0; i < parts->indicesShort.size(); ++i)
                    parts->indicesShort[i] = r.U16(off + 2 * uint32_t(i));
            } else {
                copyBytes(off, idxBytes, parts->indicesByte);
            }
        }
    }
    goto captured;
oob:
    error = "xanim data arrays out of bounds";
    return nullptr;
captured:

    // names[] script-string indices -> part names.
    parts->names.resize(parts->boneCount[9]);
    parts->partNames.resize(parts->boneCount[9]);
    for (int i = 0; i < parts->boneCount[9]; ++i) {
        parts->names[i] = names ? r.U16(names + 2 * uint32_t(i)) : 0;
        std::string n = strings.Get(parts->names[i]);
        if (n.empty()) n = "bone_" + std::to_string(i);
        parts->partNames[i] = n;
    }
    anim->partNames = parts->partNames;
    anim->retail = parts;

    // Consumption audit through the retail evaluator itself:
    // identity animToModel, nothing ignored. Every packed array
    // must be consumed exactly and every trans bone byte must
    // name a real part; otherwise the stream walk above diverged.
    {
        uint8_t identity[128];
        for (int i = 0; i < 128; ++i) identity[i] = uint8_t(i);
        cod::DObjAnimMat mats[128]{};
        uint32_t ignore[4] = {0, 0, 0, 0};
        cod::XAnimAudit audit;
        cod::XAnimCalcParts(*parts, identity, 0.0f, 1.0f, 1.0f,
                            mats, ignore, &audit);
        if (!audit.Exact(*parts) || audit.badBone)
            warn("xanim consumption mismatch byte " +
                 std::to_string(audit.dataByte) + "/" +
                 std::to_string(parts->dataByteCount) + " short " +
                 std::to_string(audit.dataShort) + "/" +
                 std::to_string(parts->dataShortCount) + " int " +
                 std::to_string(audit.dataInt) + "/" +
                 std::to_string(parts->dataIntCount) + " randShort " +
                 std::to_string(audit.randomDataShort) + "/" +
                 std::to_string(parts->randomDataShortCount) +
                 " randByte " + std::to_string(audit.randomDataByte) +
                 "/" + std::to_string(parts->randomDataByteCount) +
                 " indices " + std::to_string(audit.indices) + "/" +
                 std::to_string(parts->indexCount) + " badBone " +
                 std::to_string(audit.badBone) +
                 (audit.overrun ? " overrun" : ""));
        // Track metadata for reports/cooker only; evaluation uses
        // the retail parts, never these.
        anim->tracks.resize(parts->boneCount[9]);
        for (int i = 0; i < parts->boneCount[9]; ++i) {
            anim->tracks[i].boneName = parts->partNames[i];
            anim->tracks[i].rotCategory = audit.rotCategory[i];
            anim->tracks[i].transCategory = audit.transCategory[i];
        }
    }
    return anim;
}

std::shared_ptr<AnimData> DecodeXAnimByName(const ff::Zone& zone,
                                            const std::string& name,
                                            std::string& error,
                                            std::string* warnings) {
    const ff::ZoneAsset* asset = zone.Find(name, ff::AssetType::XAnim);
    if (!asset) { error = "xanim not in zone: " + name; return nullptr; }
    ZoneStrings strings(zone);
    return DecodeXAnim(zone, *asset, strings, error, warnings);
}

} // namespace ne::assets
