// clip.h - animation clips: per-bone keyframe tracks, sampling.
// Like CoD xanim parts: each track animates one bone by name, so a
// clip authored for a full character still drives a body-only model
// (unmatched tracks are skipped, unmatched bones keep bind pose).
#pragma once
#include "skeleton.h"
#include "cod_xanim.h"
#include <memory>
#include <algorithm>
#include <string>
#include <vector>

namespace ne {

template <typename T>
struct Key { float time = 0; T value{}; };

struct BoneTrack {
    std::string bone;
    std::vector<Key<Vec3>> positions;   // retail: raw anim trans
    std::vector<Key<Quat>> rotations;   // retail: raw anim quat
    std::vector<Key<Vec3>> scales;
    int rotCategory = -1;   // XAnimParts category, -1 = none
    int transCategory = -1;
};

struct AnimClip {
    std::string name;
    float duration = 0;        // seconds
    float frameRate = 30.0f;
    bool loop = true;
    std::vector<BoneTrack> tracks;
    // CoD xanim: SampleClip uses the retail DObjCalcAnim +
    // DObjCalcSkel method (KisakCOD xanim_calc.cpp/dobj_skel.cpp),
    // not bind-fallback track sampling.
    bool codRetail = false;
    // Retail XAnimParts (cod_xanim.h): when set, SampleCodRetailClip
    // evaluates with XAnimCalcParts on the packed arrays exactly as
    // KisakCOD does; tracks are then metadata only.
    std::shared_ptr<const cod::XAnimParts> retailParts;
    float retailTransScale = 1.0f; // inches -> skeleton units
    // Root motion over the whole clip (for locomotion extraction).
    Vec3 rootMotionDelta{};

    float WrapTime(float t) const {
        if (duration <= 0) return 0;
        if (loop) {
            t = std::fmod(t, duration);
            return t < 0 ? t + duration : t;
        }
        return Clamp(t, 0.0f, duration);
    }
};

namespace detail {
template <typename T, typename Blend>
T SampleKeys(const std::vector<Key<T>>& keys, float t, T fallback, Blend blend) {
    if (keys.empty()) return fallback;
    if (t <= keys.front().time) return keys.front().value;
    if (t >= keys.back().time) return keys.back().value;
    auto it = std::upper_bound(keys.begin(), keys.end(), t,
        [](float v, const Key<T>& k) { return v < k.time; });
    const Key<T>& b = *it;
    const Key<T>& a = *(it - 1);
    float span = b.time - a.time;
    float f = span > 0 ? (t - a.time) / span : 0.0f;
    return blend(a.value, b.value, f);
}
inline Vec3 LerpVec(Vec3 a, Vec3 b, float t) {
    return {Lerp(a.x, b.x, t), Lerp(a.y, b.y, t), Lerp(a.z, b.z, t)};
}
} // namespace detail

// Sample one track at time t into a local transform (bind = fallback).
inline Transform SampleTrack(const BoneTrack& track, float t, const Transform& bind) {
    Transform out = bind;
    out.position = detail::SampleKeys<Vec3>(track.positions, t, bind.position, detail::LerpVec);
    out.rotation = detail::SampleKeys<Quat>(track.rotations, t, bind.rotation,
        [](Quat a, Quat b, float f) { return Slerp(a, b, f); });
    out.scale = detail::SampleKeys<Vec3>(track.scales, t, bind.scale, detail::LerpVec);
    return out;
}

namespace detail {
// Linear key sample: retail XAnimCalcParts interpolates with
// Vec4MadMad / Vec3Lerp (linear), never slerp.
inline Quat LerpQuatRaw(Quat a, Quat b, float t) {
    return {Lerp(a.x, b.x, t), Lerp(a.y, b.y, t),
            Lerp(a.z, b.z, t), Lerp(a.w, b.w, t)};
}
// animToModel (xanim.cpp XAnimInitModelMap/XAnimGetAnimMap): every
// submodel bone is inserted in order, lookup returns the FIRST
// bone with the part name; unmatched parts map to 127 and are
// ignored via ignorePartBits bit 127 (DObjCalcAnim).
inline int AnimToModel(const Skeleton& skel, const std::string& name) {
    for (size_t i = 0; i < skel.bones.size(); ++i)
        if (skel.bones[i].name == name) return int(i);
    int ci = skel.Find(name); // script strings are case-insensitive
    return ci >= 0 ? ci : 127;
}
} // namespace detail

// Retail pose evaluation, KisakCOD method with verbatim math
// (cod_pose_math.h). No engine Quat::Rotate / QuatToMat4 /
// TransformPoint / Mat4 in this path: accumulation and CalcSkel
// operate on cod::DObjAnimMat float[4]/float[3] only.
//  XAnimClearRotTransArray (xanim_calc.cpp:229) zeroes quat/trans/
//  transWeight for non-ignored bones; XAnimCalcParts (:251)
//  accumulates categories 0-8 at weightScale=1 (single leaf);
//  DObjCalcAnim post-pass (:1785) gives bones NOT mapped by the
//  anim their model bind quat (root: identity) and zero trans.
//  Then DObjCalcSkel (dobj_skel.cpp:7): duplicate bones memcpy
//  their source mat, CalcSkelRootBonesNoParentOrDuplicate /
//  WithParent / CalcSkelNonRootBones, in that order per model:
//    QuatMultiplyEquals(parentMat->quat, childMat->quat)
//    transWeight = 2/Vec4LengthSq(quat) (zero quat: w=1, 2.0)
//    non-root: Vec3Add(childMat->trans, model->trans[3*offset])
//    MatrixTransformVectorQuatTransEquals(parentMat,
//                                         childMat->trans)
//  controlPartBits are zero (no procedural bone control here).
inline void SampleCodRetailClip(const AnimClip& clip,
                                const Skeleton& skel, float time,
                                Pose& pose) {
    const int numBones = int(skel.bones.size());
    pose.ResetToBind(skel);
    float t = clip.WrapTime(time);
    // ignorePartBits: hidePartBits + bit 127 (unmatched anim parts).
    uint32_t ignoreBits[4] = {skel.hidePartBits[0], skel.hidePartBits[1],
                              skel.hidePartBits[2], skel.hidePartBits[3]};
    Skeleton::SetPartBit(ignoreBits, 127);
    std::vector<CodAnimMat> anim((size_t)numBones);
    // XAnimClearRotTransArray: DObjAnimMat zero-initialised above;
    // ignored bones keep zero and are skipped below.
    if (clip.retailParts) {
        // Retail method: animToModel from part names (first bone
        // with the name wins, unmatched = 127), then XAnimCalcParts
        // accumulates categories 0-8 from the packed arrays.
        const cod::XAnimParts& parts = *clip.retailParts;
        uint8_t animToModel[128];
        for (int i = 0; i < 128; ++i) animToModel[i] = 127;
        int partCount = parts.boneCount[9];
        if (partCount > 128) partCount = 128;
        for (int i = 0; i < partCount; ++i) {
            int bone = detail::AnimToModel(skel, parts.partNames[i]);
            animToModel[i] = uint8_t(bone < 128 ? bone : 127);
            if (bone < numBones) anim[size_t(bone)].mapped = true;
        }
        std::vector<cod::DObjAnimMat> mats(128);
        cod::XAnimAudit audit;
        float norm = clip.duration > 0 ? t / clip.duration : 0.0f;
        if (norm >= 1.0f) norm = clip.loop ? 0.0f : 1.0f;
        cod::XAnimCalcParts(parts, animToModel, norm, 1.0f,
                            clip.retailTransScale, mats.data(),
                            ignoreBits, &audit);
        for (int i = 0; i < numBones; ++i)
            anim[size_t(i)].mat = mats[size_t(i)];
        for (int i = 0; i < partCount; ++i) {
            int bone = animToModel[i];
            if (bone < numBones) {
                anim[size_t(bone)].rotCategory = audit.rotCategory[i];
                anim[size_t(bone)].transCategory =
                    audit.transCategory[i];
            }
        }
    } else for (const BoneTrack& track : clip.tracks) {
        int bone = detail::AnimToModel(skel, track.bone);
        if (bone >= numBones) continue; // 127: unmatched part
        if (Skeleton::PartBit(ignoreBits, bone)) continue;
        CodAnimMat& m = anim[size_t(bone)];
        m.mapped = true;
        m.rotCategory = track.rotCategory;
        m.transCategory = track.transCategory;
        // Rotation categories 0-4 (XAnimCalcParts, weightScale=1,
        // linear Vec4MadMad interpolation, never slerp).
        if (track.rotCategory == 0) {
            m.mat.quat[3] += 1.0f;
        } else if (track.rotCategory > 0 && !track.rotations.empty()) {
            Quat q = detail::SampleKeys<Quat>(
                track.rotations, t, Quat{0, 0, 0, 0},
                detail::LerpQuatRaw);
            m.mat.quat[0] += q.x; m.mat.quat[1] += q.y;
            m.mat.quat[2] += q.z; m.mat.quat[3] += q.w;
        }
        // Translation categories 5-8.
        if (track.transCategory == 8) {
            m.mat.transWeight += 1.0f;
        } else if (track.transCategory >= 5 &&
                   !track.positions.empty()) {
            Vec3 v = detail::SampleKeys<Vec3>(
                track.positions, t, Vec3{}, detail::LerpVec);
            m.mat.trans[0] += v.x;
            m.mat.trans[1] += v.y;
            m.mat.trans[2] += v.z;
            m.mat.transWeight += 1.0f;
        }
    }
    // DObjCalcAnim post-pass: unmapped bones get model bind quat
    // (non-root model->quats; root identity), trans 0.
    for (int i = 0; i < numBones; ++i) {
        CodAnimMat& m = anim[size_t(i)];
        if (m.mapped || Skeleton::PartBit(ignoreBits, i)) continue;
        const Bone& bone = skel.bones[size_t(i)];
        if (bone.isRoot) {
            m.mat.quat[0] = 0.0f; m.mat.quat[1] = 0.0f;
            m.mat.quat[2] = 0.0f; m.mat.quat[3] = 1.0f;
        } else {
            m.mat.quat[0] = bone.bindLocal.rotation.x;
            m.mat.quat[1] = bone.bindLocal.rotation.y;
            m.mat.quat[2] = bone.bindLocal.rotation.z;
            m.mat.quat[3] = bone.bindLocal.rotation.w;
        }
        m.mat.trans[0] = 0.0f; m.mat.trans[1] = 0.0f;
        m.mat.trans[2] = 0.0f;
        m.mat.transWeight = 0.0f;
    }
    pose.retailAnim = anim;
    // DObjCalcSkel: skel->mat starts as the accumulated anim mats
    // and is mutated in place, model by model.
    std::vector<cod::DObjAnimMat> mat((size_t)numBones);
    for (int i = 0; i < numBones; ++i) mat[size_t(i)] = anim[size_t(i)].mat;
    auto finishTransWeight = [](cod::DObjAnimMat& m) {
        // CalcSkel* verbatim: v8 = Vec4LengthSq(quat).
        float v8 = m.quat[0]*m.quat[0] + m.quat[1]*m.quat[1] +
                   m.quat[2]*m.quat[2] + m.quat[3]*m.quat[3];
        if (v8 == 0.0f) {
            m.quat[3] = 1.0f;
            m.transWeight = 2.0f;
        } else {
            m.transWeight = 2.0f / v8;
        }
    };
    // Submodel order; skeletons without model metadata are one model
    // whose roots are the parentless bones.
    std::vector<SkeletonModel> models = skel.models;
    if (models.empty())
        models.push_back({0, numBones, 0, -1});
    for (const SkeletonModel& model : models) {
        int first = model.firstBone;
        int end = std::min(numBones, first + model.numBones);
        // CalcSkelDuplicateBones: memcpy source mat.
        for (int i = first; i < end; ++i) {
            int dup = skel.bones[size_t(i)].duplicateOf;
            if (dup >= 0 && dup < numBones)
                mat[size_t(i)] = mat[size_t(dup)];
        }
        for (int i = first; i < end; ++i) {
            const Bone& bone = skel.bones[size_t(i)];
            if (bone.duplicateOf >= 0) continue;
            if (Skeleton::PartBit(ignoreBits, i)) continue;
            cod::DObjAnimMat& childMat = mat[size_t(i)];
            bool root = bone.isRoot ||
                        (skel.models.empty() && bone.parent < 0);
            if (root && model.modelParent < 0) {
                // CalcSkelRootBonesNoParentOrDuplicate.
                finishTransWeight(childMat);
            } else if (root) {
                // CalcSkelRootBonesWithParent.
                const cod::DObjAnimMat& parentMat =
                    mat[size_t(model.modelParent)];
                cod::QuatMultiplyEquals(parentMat.quat, childMat.quat);
                finishTransWeight(childMat);
                cod::MatrixTransformVectorQuatTransEquals(
                    &parentMat, childMat.trans);
            } else {
                // CalcSkelNonRootBones: parent by back-distance
                // (bone.parent), trans += model->trans[3*offset]
                // (bindLocal.position), then transform by parent.
                int p = bone.parent;
                if (p >= 0) {
                    const cod::DObjAnimMat& parentMat = mat[size_t(p)];
                    cod::QuatMultiplyEquals(parentMat.quat,
                                            childMat.quat);
                    finishTransWeight(childMat);
                    childMat.trans[0] += bone.bindLocal.position.x;
                    childMat.trans[1] += bone.bindLocal.position.y;
                    childMat.trans[2] += bone.bindLocal.position.z;
                    cod::MatrixTransformVectorQuatTransEquals(
                        &parentMat, childMat.trans);
                } else {
                    finishTransWeight(childMat);
                }
            }
            // Local mirror for blend/inspection consumers (raw
            // accumulated components, no normalisation).
            pose.local[size_t(i)].rotation = {
                anim[size_t(i)].mat.quat[0],
                anim[size_t(i)].mat.quat[1],
                anim[size_t(i)].mat.quat[2],
                anim[size_t(i)].mat.quat[3]};
            pose.local[size_t(i)].position = root
                ? Vec3{anim[size_t(i)].mat.trans[0],
                       anim[size_t(i)].mat.trans[1],
                       anim[size_t(i)].mat.trans[2]}
                : Vec3{anim[size_t(i)].mat.trans[0] +
                           bone.bindLocal.position.x,
                       anim[size_t(i)].mat.trans[1] +
                           bone.bindLocal.position.y,
                       anim[size_t(i)].mat.trans[2] +
                           bone.bindLocal.position.z};
        }
    }
    pose.retailWorld = std::move(mat);
    pose.retailValid = true;
}

// Sample a whole clip into a pose (starts from bind, applies tracks).
inline void SampleClip(const AnimClip& clip, const Skeleton& skel, float time, Pose& pose) {
    if (clip.codRetail) {
        SampleCodRetailClip(clip, skel, time, pose);
        return;
    }
    pose.ResetToBind(skel);
    float t = clip.WrapTime(time);
    for (const BoneTrack& track : clip.tracks) {
        int bone = skel.Find(track.bone);
        if (bone < 0) continue; // clip bone not on this model: skip
        pose.local[bone] = SampleTrack(track, t, skel.bones[bone].bindLocal);
    }
}

// Playback state for one clip instance.
struct ClipPlayer {
    const AnimClip* clip = nullptr;
    float time = 0;
    float speed = 1.0f;
    bool playing = true;
    bool finished = false;

    void Play(const AnimClip* c, bool restart = true) {
        clip = c;
        if (restart) time = 0;
        playing = true;
        finished = false;
    }
    void Update(float dt) {
        if (!clip || !playing) return;
        time += dt * speed;
        if (!clip->loop && time >= clip->duration) {
            time = clip->duration;
            finished = true;
            playing = false;
        }
    }
    void Sample(const Skeleton& skel, Pose& pose) const {
        if (clip) SampleClip(*clip, skel, time, pose);
        else pose.ResetToBind(skel);
    }
};

} // namespace ne
