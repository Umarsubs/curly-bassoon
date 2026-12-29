// character.h - skinned character: body + head + attachments + anim.
// The lobby showcase and in-game player share this. Attachments bind
// to named bones (head at J_Spine4 like CoD, weapon at tag_weapon),
// each with its own mesh/material, drawn with the character pose.
#pragma once
#include "blend.h"
#include <string>
#include <vector>

namespace ne {

struct Attachment {
    std::string name;          // "head", "helmet", "weapon", "backpack"
    std::string bone;          // attach bone, e.g. "J_Spine4"
    uint32_t meshId = 0;
    uint32_t materialId = 0;
    Transform offset;          // local offset from the bone
    Bounds bounds{};
    bool visible = true;
};

// One material's index range in the body mesh (xmodel surfaces).
// materialId 0 = use Character::bodyMaterialId for that range.
struct BodySurface {
    uint32_t firstIndex = 0;
    uint32_t indexCount = 0;
    uint32_t materialId = 0;
};

struct Character {
    Skeleton skeleton;
    Pose pose;
    AnimStateMachine anim;
    uint32_t bodyMeshId = 0;
    uint32_t bodyMaterialId = 0; // fallback / whole-mesh material
    // Per-surface materials; empty = whole body mesh in one draw
    // with bodyMaterialId (placeholder, single-material models).
    std::vector<BodySurface> bodySurfaces;
    Bounds bounds{};           // body bounds, local space
    std::vector<Attachment> attachments;
    Transform transform;       // placement in the scene
    float yawDeg = 0;          // facing (spin for lobby showcase)
    bool visible = true;
    bool alwaysDraw = false;   // lobby showcase: never cull

    // Standard lobby/game setup: body, head, idle clip.
    void SetupLobbyShowcase(uint32_t bodyMesh, uint32_t bodyMat,
                            uint32_t headMesh, uint32_t headMat,
                            const AnimClip* idle) {
        bodyMeshId = bodyMesh;
        bodyMaterialId = bodyMat;
        bodySurfaces.clear(); // caller fills after setup when decoded
        attachments.clear();
        if (headMesh)
            attachments.push_back({"head", "J_Spine4", headMesh, headMat, {}, {}, true});
        if (idle)
            anim.AddState("idle", std::make_unique<ClipNode>(idle));
        anim.Play("idle");
    }

    Attachment* FindAttachment(const std::string& name) {
        for (auto& a : attachments) if (a.name == name) return &a;
        return nullptr;
    }
    void SetAttachmentVisible(const std::string& name, bool v) {
        if (auto* a = FindAttachment(name)) a->visible = v;
    }

    // Advance animation and resolve pose + skinning matrices.
    void Update(float dt) {
        anim.Update(dt);
        anim.Evaluate(skeleton, pose);
        Transform root = transform;
        root.rotation = Quat::AxisAngle({0, 0, 1}, yawDeg) * transform.rotation;
        pose.Evaluate(skeleton, TransformToMat4(root));
    }

    // World matrix for an attachment (bone world * offset).
    Mat4 AttachmentWorld(const Attachment& a) const {
        int bone = skeleton.Find(a.bone);
        Mat4 boneWorld = (bone >= 0 && bone < (int)pose.world.size())
            ? pose.world[bone] : Mat4::Identity();
        return TransformToMat4(a.offset) * boneWorld;
    }
    Vec3 HeadPosition() const { return pose.BoneWorldPosition(skeleton, "j_head"); }

    // Camera framing for the lobby showcase: distance that fits the
    // body bounds at the given vertical FOV, scaled by zoom.
    float ShowcaseDistance(float fovYDeg, float zoom = 1.0f) const {
        float r = bounds.Radius() > 1.0f ? bounds.Radius() : 36.0f;
        float fit = r / std::tan(DegToRad(fovYDeg) * 0.5f);
        return fit * 1.15f / (zoom > 0.05f ? zoom : 1.0f);
    }
    Vec3 ShowcaseCenter() const {
        Vec3 c = bounds.Center();
        return transform.position + Vec3{c.x, c.y, c.z};
    }
};

// A minimal humanoid skeleton (CoD bone names) for tests/lobby before
// real xmodel import lands. Heights in cm-ish game units, Z-up.
inline Skeleton MakeHumanoidSkeleton() {
    Skeleton s;
    int pelvis = s.AddBone("j_pelvis", -1, {{0, 0, 96}, {}, {1, 1, 1}});
    int spine = s.AddBone("j_spine1", pelvis, {{0, 0, 14}, {}, {1, 1, 1}});
    int spine4 = s.AddBone("J_Spine4", spine, {{0, 0, 24}, {}, {1, 1, 1}});
    s.AddBone("j_neck", spine4, {{0, 0, 10}, {}, {1, 1, 1}});
    s.AddBone("j_head", spine4, {{0, 0, 16}, {}, {1, 1, 1}});
    int shoulderL = s.AddBone("j_shoulder_le", spine4, {{0, 10, 8}, {}, {1, 1, 1}});
    int elbowL = s.AddBone("j_elbow_le", shoulderL, {{0, 28, 0}, {}, {1, 1, 1}});
    s.AddBone("j_wrist_le", elbowL, {{0, 26, 0}, {}, {1, 1, 1}});
    int shoulderR = s.AddBone("j_shoulder_ri", spine4, {{0, -10, 8}, {}, {1, 1, 1}});
    int elbowR = s.AddBone("j_elbow_ri", shoulderR, {{0, -28, 0}, {}, {1, 1, 1}});
    int wristR = s.AddBone("j_wrist_ri", elbowR, {{0, -26, 0}, {}, {1, 1, 1}});
    s.AddBone("tag_weapon", wristR, {{0, 0, 0}, {}, {1, 1, 1}});
    int hipL = s.AddBone("j_hip_le", pelvis, {{0, 10, -4}, {}, {1, 1, 1}});
    int kneeL = s.AddBone("j_knee_le", hipL, {{0, 0, -44}, {}, {1, 1, 1}});
    s.AddBone("j_ankle_le", kneeL, {{0, 0, -44}, {}, {1, 1, 1}});
    int hipR = s.AddBone("j_hip_ri", pelvis, {{0, -10, -4}, {}, {1, 1, 1}});
    int kneeR = s.AddBone("j_knee_ri", hipR, {{0, 0, -44}, {}, {1, 1, 1}});
    s.AddBone("j_ankle_ri", kneeR, {{0, 0, -44}, {}, {1, 1, 1}});
    s.FinalizeBindPose();
    return s;
}

} // namespace ne
