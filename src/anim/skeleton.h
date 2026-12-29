// skeleton.h - bones, bind pose, runtime pose, skinning matrices.
// Concepts mirror CoD xanim/DObj (bone list + parent indices, pose
// evaluated parent-first) but with plain vectors and named lookup.
#pragma once
#include "../scene/scene.h"
#include "cod_pose_math.h"
#include <cctype>
#include <string>
#include <unordered_map>
#include <vector>

namespace ne {

constexpr int kMaxBones = 128;

struct Bone {
    std::string name;          // e.g. "j_head", "J_Spine4", "tag_weapon"
    int parent = -1;           // index into Skeleton::bones, -1 = root
    Transform bindLocal;       // local transform in bind pose
    Mat4 inverseBind = Mat4::Identity(); // world bind inverse, for skinning
    // Retail DObj metadata (KisakCOD xanim/dobj_skel.cpp). For a CoD
    // bone bindLocal.position is model->trans[3*boneOffset] and
    // bindLocal.rotation is model->quats (identity for root bones,
    // DObjCalcBaseAnim xanim_calc.cpp DObjCalcAnim post-pass).
    int modelIndex = -1;       // submodel in Skeleton::models
    bool isRoot = false;       // local index < model numRootBones
    int modelParent = -1;      // root bones: attach bone (255 = none)
    int duplicateOf = -1;      // melded duplicate: copy source mat
    // Retail baseMat world for THIS submodel only
    // (XModelGetBasePose(model), xmodel_utils.cpp:91). Skinning
    // is invBaseMat * skelWorld per model (r_model_skin.cpp:114),
    // so a head attached at j_spine4 must NOT fold the spine
    // attach into its inverseBind.
    Mat4 baseWorld = Mat4::Identity();
    bool hasBaseWorld = false;
    // Raw retail baseMat for this bone (quat/trans/transWeight,
    // unnormalised). Retail skinning is
    // R_MultiplySkelMat(ConvertQuatToInverseSkelMat(baseMat),
    // ConvertQuatToSkelMat(skelWorld)) (r_model_skin.cpp:112).
    cod::DObjAnimMat baseMat{};
    bool hasBaseMat = false;
};

// One submodel of a retail DObj (body, head, ...), in bone order.
struct SkeletonModel {
    int firstBone = 0;
    int numBones = 0;
    int numRootBones = 0;
    int modelParent = -1;      // NO_BONEINDEX (255) when -1
};

// Accumulated anim mat before CalcSkel (retail DObjAnimMat verbatim
// in cod_pose_math.h) plus animToModel/category metadata for logs.
struct CodAnimMat {
    cod::DObjAnimMat mat{};
    bool mapped = false;       // animToModel mapped (animPartBits)
    int rotCategory = -1;
    int transCategory = -1;
};

struct Skeleton {
    std::vector<Bone> bones;
    std::unordered_map<std::string, int> byName;
    // Retail DObj state: submodels, hidePartBits (dobj.cpp DObjCreate
    // zeroes them; DObjSetHidePartBits). Bit i = 0x80000000>>(i&31)
    // in word i>>5, as in KisakCOD partBits everywhere.
    std::vector<SkeletonModel> models;
    uint32_t hidePartBits[4] = {0, 0, 0, 0};
    bool codRetail = false;
    static bool PartBit(const uint32_t bits[4], int i) {
        return i >= 0 && i < 128 &&
               (bits[i >> 5] & (0x80000000u >> (i & 31))) != 0;
    }
    static void SetPartBit(uint32_t bits[4], int i) {
        if (i >= 0 && i < 128) bits[i >> 5] |= 0x80000000u >> (i & 31);
    }

    int AddBone(std::string name, int parent, Transform bindLocal = {}) {
        int idx = (int)bones.size();
        Bone bone;
        bone.name = std::move(name);
        bone.parent = parent;
        bone.bindLocal = bindLocal;
        bones.push_back(std::move(bone));
        byName[bones.back().name] = idx;
        return idx;
    }
    int Find(const std::string& name) const {
        auto it = byName.find(name);
        if (it != byName.end()) return it->second;
        // Retail bone names are case-insensitive script strings
        // ("j_spine4" in zones vs "J_Spine4" in code); exact lookup
        // missed the head attach bone and fell back to root (0,0,0),
        // putting the lobby head at the feet.
        for (size_t i = 0; i < bones.size(); ++i) {
            const std::string& b = bones[i].name;
            if (b.size() != name.size()) continue;
            bool eq = true;
            for (size_t k = 0; k < b.size(); ++k)
                if (std::tolower((unsigned char)b[k]) !=
                    std::tolower((unsigned char)name[k])) { eq = false; break; }
            if (eq) return int(i);
        }
        return -1;
    }
    // Fill inverseBind from bind pose. Parents must precede children.
    void FinalizeBindPose() {
        std::vector<Mat4> world(bones.size(), Mat4::Identity());
        std::vector<Mat4> modelWorld(bones.size(), Mat4::Identity());
        for (size_t i = 0; i < bones.size(); ++i) {
            Mat4 local = TransformToMat4(bones[i].bindLocal);
            world[i] = bones[i].parent >= 0 ? local * world[bones[i].parent] : local;
            // Model-local base pose: reset at submodel roots
            // (modelParent attach is in skelWorld, not baseMat).
            int p = bones[i].parent;
            bool sameModel = p >= 0 && !bones[i].isRoot &&
                bones[i].modelIndex >= 0 &&
                bones[size_t(p)].modelIndex == bones[i].modelIndex;
            modelWorld[i] = sameModel ? local * modelWorld[size_t(p)] : local;
            if (bones[i].hasBaseMat) {
                cod::DObjSkelMat inv{};
                cod::ConvertQuatToInverseSkelMat(&bones[i].baseMat, &inv);
                Mat4 r = Mat4::Identity();
                for (int a = 0; a < 3; ++a)
                    for (int b = 0; b < 3; ++b) r.m[a][b] = inv.axis[a][b];
                r.m[3][0] = inv.origin[0];
                r.m[3][1] = inv.origin[1];
                r.m[3][2] = inv.origin[2];
                bones[i].inverseBind = r;
            } else if (bones[i].hasBaseWorld)
                bones[i].inverseBind = InverseRigid(bones[i].baseWorld);
            else if (codRetail)
                bones[i].inverseBind = InverseRigid(modelWorld[i]);
            else
                bones[i].inverseBind = InverseRigid(world[i]);
        }
    }
    static Mat4 InverseRigid(const Mat4& m) {
        Mat4 r = Mat4::Identity();
        for (int i = 0; i < 3; ++i)
            for (int j = 0; j < 3; ++j) r.m[i][j] = m.m[j][i];
        Vec3 t{m.m[3][0], m.m[3][1], m.m[3][2]};
        r.m[3][0] = -t.Dot({r.m[0][0], r.m[1][0], r.m[2][0]});
        r.m[3][1] = -t.Dot({r.m[0][1], r.m[1][1], r.m[2][1]});
        r.m[3][2] = -t.Dot({r.m[0][2], r.m[1][2], r.m[2][2]});
        return r;
    }
};

// One evaluated pose: local transforms per bone + resolved worlds.
struct Pose {
    std::vector<Transform> local;
    std::vector<Mat4> world;
    std::vector<Mat4> skinning; // inverseBind * world, upload to GPU
    // Retail DObjCalcSkel result (world quat/trans per bone) when
    // SampleClip took the CoD path; Evaluate then uses these mats
    // verbatim instead of recomposing locals.
    std::vector<CodAnimMat> retailAnim;  // accumulated, pre-CalcSkel
    std::vector<cod::DObjAnimMat> retailWorld; // post-CalcSkel
    bool retailValid = false;

    void ResetToBind(const Skeleton& skel) {
        local.resize(skel.bones.size());
        for (size_t i = 0; i < skel.bones.size(); ++i) local[i] = skel.bones[i].bindLocal;
        retailValid = false;
        retailAnim.clear();
        retailWorld.clear();
    }
    void Evaluate(const Skeleton& skel, const Mat4& rootWorld = Mat4::Identity()) {
        world.resize(skel.bones.size());
        skinning.resize(skel.bones.size());
        if (retailValid && retailWorld.size() == skel.bones.size()) {
            // Retail only (cod_pose_math.h): world axis/trans from
            // ConvertQuatToSkelMat, skinning =
            // R_MultiplySkelMat(invBaseMat, skelMat) then the
            // placement root, all as DObjSkelMat. Mat4 is only the
            // output container (elementwise copy, no Mat4 math,
            // no QuatToMat4/TransformPoint/Quat::Rotate).
            cod::DObjSkelMat root{};
            for (int a = 0; a < 3; ++a) {
                for (int b = 0; b < 3; ++b)
                    root.axis[a][b] = rootWorld.m[a][b];
                root.axis[a][3] = 0.0f;
            }
            root.origin[0] = rootWorld.m[3][0];
            root.origin[1] = rootWorld.m[3][1];
            root.origin[2] = rootWorld.m[3][2];
            root.origin[3] = 1.0f;
            for (size_t i = 0; i < skel.bones.size(); ++i) {
                cod::DObjSkelMat skelMat{};
                cod::ConvertQuatToSkelMat(&retailWorld[i], &skelMat);
                cod::DObjSkelMat worldMat{};
                cod::R_MultiplySkelMat(&skelMat, &root, &worldMat);
                worldMat.axis[0][3] = 0.0f;
                worldMat.axis[1][3] = 0.0f;
                worldMat.axis[2][3] = 0.0f;
                worldMat.origin[3] = 1.0f;
                world[i] = Mat4::Identity();
                for (int a = 0; a < 3; ++a)
                    for (int b = 0; b < 3; ++b)
                        world[i].m[a][b] = worldMat.axis[a][b];
                world[i].m[3][0] = worldMat.origin[0];
                world[i].m[3][1] = worldMat.origin[1];
                world[i].m[3][2] = worldMat.origin[2];
                cod::DObjSkelMat invBase{};
                if (skel.bones[i].hasBaseMat) {
                    cod::ConvertQuatToInverseSkelMat(
                        &skel.bones[i].baseMat, &invBase);
                } else {
                    // No decoded baseMat (synthetic skeletons):
                    // inverseBind rows are the invBase axis/trans.
                    for (int a = 0; a < 3; ++a) {
                        for (int b = 0; b < 3; ++b)
                            invBase.axis[a][b] =
                                skel.bones[i].inverseBind.m[a][b];
                        invBase.axis[a][3] = 0.0f;
                    }
                    invBase.origin[0] = skel.bones[i].inverseBind.m[3][0];
                    invBase.origin[1] = skel.bones[i].inverseBind.m[3][1];
                    invBase.origin[2] = skel.bones[i].inverseBind.m[3][2];
                    invBase.origin[3] = 1.0f;
                }
                cod::DObjSkelMat skin{};
                cod::R_MultiplySkelMat(&invBase, &skelMat, &skin);
                cod::DObjSkelMat skinRoot{};
                cod::R_MultiplySkelMat(&skin, &root, &skinRoot);
                skinRoot.axis[0][3] = 0.0f;
                skinRoot.axis[1][3] = 0.0f;
                skinRoot.axis[2][3] = 0.0f;
                skinRoot.origin[3] = 1.0f;
                skinning[i] = Mat4::Identity();
                for (int a = 0; a < 3; ++a)
                    for (int b = 0; b < 3; ++b)
                        skinning[i].m[a][b] = skinRoot.axis[a][b];
                skinning[i].m[3][0] = skinRoot.origin[0];
                skinning[i].m[3][1] = skinRoot.origin[1];
                skinning[i].m[3][2] = skinRoot.origin[2];
            }
            return;
        }
        for (size_t i = 0; i < skel.bones.size(); ++i) {
            Mat4 m = TransformToMat4(local[i]);
            int p = skel.bones[i].parent;
            world[i] = (p >= 0 ? m * world[p] : m) * rootWorld;
            skinning[i] = skel.bones[i].inverseBind * world[i];
        }
    }
    Vec3 BoneWorldPosition(const Skeleton& skel, const std::string& name) const {
        int i = skel.Find(name);
        if (i < 0 || i >= (int)world.size()) return {};
        return {world[i].m[3][0], world[i].m[3][1], world[i].m[3][2]};
    }
};

// Quaternion helpers for animation blending.
inline Quat QuatNormalized(Quat q) {
    float l = std::sqrt(q.x * q.x + q.y * q.y + q.z * q.z + q.w * q.w);
    if (l <= 0) return {};
    return {q.x / l, q.y / l, q.z / l, q.w / l};
}
inline Quat Slerp(Quat a, Quat b, float t) {
    float dot = a.x * b.x + a.y * b.y + a.z * b.z + a.w * b.w;
    if (dot < 0) { b = {-b.x, -b.y, -b.z, -b.w}; dot = -dot; }
    if (dot > 0.9995f)
        return QuatNormalized({Lerp(a.x, b.x, t), Lerp(a.y, b.y, t),
                               Lerp(a.z, b.z, t), Lerp(a.w, b.w, t)});
    float theta = std::acos(Clamp(dot, -1.0f, 1.0f));
    float s = std::sin(theta);
    float wa = std::sin((1 - t) * theta) / s, wb = std::sin(t * theta) / s;
    return {a.x * wa + b.x * wb, a.y * wa + b.y * wb,
            a.z * wa + b.z * wb, a.w * wa + b.w * wb};
}
inline Transform BlendTransform(const Transform& a, const Transform& b, float t) {
    return {{Lerp(a.position.x, b.position.x, t),
             Lerp(a.position.y, b.position.y, t),
             Lerp(a.position.z, b.position.z, t)},
            Slerp(a.rotation, b.rotation, t),
            {Lerp(a.scale.x, b.scale.x, t),
             Lerp(a.scale.y, b.scale.y, t),
             Lerp(a.scale.z, b.scale.z, t)}};
}

} // namespace ne
