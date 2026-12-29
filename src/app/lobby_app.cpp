// lobby_app.cpp - see lobby_app.h.
//
// Layout: portable helpers first (procedural geometry, idle clip,
// draw-list -> quads with a 5x7 bitmap font), then the Win32/DX11
// application under _WIN32, then a headless fallback elsewhere.
#include "lobby_app.h"
#include "character_loader.h"
#include "cod4_paths.h"
#include "map_app.h"
#include "profile.h"
#include "a11y_wiring.h"
#include "settings.h"

#include "../audio/audio_output.h"
#include "../audio/synth.h"
#include "../assets/fastfile.h"
#include "../assets/sound_decode.h"
#include "../platform/filesystem.h"
#include <filesystem>
#include <fstream>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <utility>

#include "../core/engine.h"
#include "../lobby/inventory.h"
#include "../lobby/lobby.h"
#include "../game/terrain.h"
#include "../mods/mod_sync.h"
#include "../net/discovery.h"
#include "../net/session.h"
#include "../platform/timer.h"

namespace ne::app {
namespace {

// ---- small geometry builders -------------------------------------------

Vec3 BoneBindWorld(const Skeleton& skel, int bone) {
    Pose pose;
    pose.ResetToBind(skel);
    pose.Evaluate(skel);
    const Mat4& m = pose.world[(size_t)bone];
    return {m.m[3][0], m.m[3][1], m.m[3][2]};
}

float BoneRadius(const std::string& name) {
    if (name == "j_pelvis") return 15.0f;
    if (name == "j_spine1") return 16.0f;
    if (name == "J_Spine4") return 17.0f;
    if (name == "j_neck") return 6.5f;
    if (name.find("shoulder") != std::string::npos) return 8.0f;
    if (name.find("elbow") != std::string::npos) return 6.0f;
    if (name.find("wrist") != std::string::npos) return 4.5f;
    if (name.find("hip") != std::string::npos) return 9.0f;
    if (name.find("knee") != std::string::npos) return 7.0f;
    if (name.find("ankle") != std::string::npos) return 5.0f;
    return 6.0f;
}

// Elliptical squash: torso is wider (Y) than deep (X); limbs round.
void BoneSquash(const std::string& name, float& depth, float& width) {
    depth = 1.0f; width = 1.0f;
    if (name == "j_pelvis" || name == "j_spine1" || name == "J_Spine4") {
        depth = 0.62f; width = 1.0f;
    }
}

struct SkinWeights {
    uint8_t index[4] = {0, 0, 0, 0};
    float weight[4] = {1, 0, 0, 0};
};

void PushSkinned(GeoMesh<SkinnedGeoVertex>& mesh, Vec3 pos, Vec3 normal,
                 float u, float v, const SkinWeights& skin) {
    SkinnedGeoVertex vert;
    vert.pos[0] = pos.x; vert.pos[1] = pos.y; vert.pos[2] = pos.z;
    Vec3 n = normal.Normalized();
    vert.normal[0] = n.x; vert.normal[1] = n.y; vert.normal[2] = n.z;
    vert.uv[0] = u; vert.uv[1] = v;
    std::memcpy(vert.boneIndex, skin.index, sizeof(skin.index));
    std::memcpy(vert.boneWeight, skin.weight, sizeof(skin.weight));
    mesh.vertices.push_back(vert);
}

void ExpandBounds(Bounds& b, Vec3 p) {
    if (b.mins.x > b.maxs.x) { b.mins = p; b.maxs = p; return; } // empty
    b.mins.x = std::min(b.mins.x, p.x); b.mins.y = std::min(b.mins.y, p.y);
    b.mins.z = std::min(b.mins.z, p.z);
    b.maxs.x = std::max(b.maxs.x, p.x); b.maxs.y = std::max(b.maxs.y, p.y);
    b.maxs.z = std::max(b.maxs.z, p.z);
}

// Tapered prism from a to b. Ring A blends parent/child, ring B is
// fully child, so elbows/knees bend without tearing.
void AddSegment(GeoMesh<SkinnedGeoVertex>& mesh, Vec3 a, Vec3 b,
                float radiusA, float radiusB, float depth, float width,
                const SkinWeights& skinA, const SkinWeights& skinB) {
    Vec3 axis = (b - a).Normalized();
    if (axis.Length() < 0.5f) return;
    Vec3 ref = std::fabs(axis.z) > 0.9f ? Vec3{1, 0, 0} : Vec3{0, 0, 1};
    Vec3 u = ref.Cross(axis).Normalized();      // ~depth direction
    Vec3 v = axis.Cross(u).Normalized();        // ~width direction
    if (std::fabs(axis.z) > 0.9f) std::swap(u, v); // u=X depth, v=Y width
    constexpr int kSides = 10;
    uint32_t base = (uint32_t)mesh.vertices.size();
    for (int ring = 0; ring < 2; ++ring) {
        Vec3 c = ring == 0 ? a : b;
        float r = ring == 0 ? radiusA : radiusB;
        for (int i = 0; i <= kSides; ++i) {
            float ang = (float)i / kSides * 2.0f * kPi;
            Vec3 dir = u * (std::cos(ang) * depth) + v * (std::sin(ang) * width);
            PushSkinned(mesh, c + dir * r, dir, (float)i / kSides,
                        (float)ring, ring == 0 ? skinA : skinB);
            ExpandBounds(mesh.bounds, c + dir * r);
        }
    }
    for (int i = 0; i < kSides; ++i) {
        uint32_t a0 = base + i, a1 = base + i + 1;
        uint32_t b0 = base + (kSides + 1) + i, b1 = b0 + 1;
        mesh.indices.insert(mesh.indices.end(), {a0, b0, a1, a1, b0, b1});
    }
}

void AddJointSphere(GeoMesh<SkinnedGeoVertex>& mesh, Vec3 center, float radius,
                    float depth, float width, const SkinWeights& skin) {
    constexpr int kLon = 10, kLat = 6;
    uint32_t base = (uint32_t)mesh.vertices.size();
    for (int lat = 0; lat <= kLat; ++lat) {
        float phi = (float)lat / kLat * kPi; // 0 top .. pi bottom
        for (int lon = 0; lon <= kLon; ++lon) {
            float theta = (float)lon / kLon * 2.0f * kPi;
            Vec3 dir{std::sin(phi) * std::cos(theta) * depth,
                     std::sin(phi) * std::sin(theta) * width,
                     std::cos(phi)};
            PushSkinned(mesh, center + dir * radius, dir,
                        (float)lon / kLon, (float)lat / kLat, skin);
            ExpandBounds(mesh.bounds, center + dir * radius);
        }
    }
    for (int lat = 0; lat < kLat; ++lat)
        for (int lon = 0; lon < kLon; ++lon) {
            uint32_t a = base + lat * (kLon + 1) + lon;
            uint32_t b = a + kLon + 1;
            mesh.indices.insert(mesh.indices.end(), {a, b, a + 1, a + 1, b, b + 1});
        }
}

// Axis-aligned box (feet), skinned to one bone.
void AddBox(GeoMesh<SkinnedGeoVertex>& mesh, Vec3 mins, Vec3 maxs,
            const SkinWeights& skin) {
    const Vec3 corners[8] = {
        {mins.x, mins.y, mins.z}, {maxs.x, mins.y, mins.z},
        {maxs.x, maxs.y, mins.z}, {mins.x, maxs.y, mins.z},
        {mins.x, mins.y, maxs.z}, {maxs.x, mins.y, maxs.z},
        {maxs.x, maxs.y, maxs.z}, {mins.x, maxs.y, maxs.z}};
    const int faces[6][4] = {{0, 1, 2, 3}, {4, 7, 6, 5}, {0, 4, 5, 1},
                             {1, 5, 6, 2}, {2, 6, 7, 3}, {3, 7, 4, 0}};
    const Vec3 normals[6] = {{0, 0, -1}, {0, 0, 1}, {0, -1, 0},
                             {1, 0, 0},  {0, 1, 0}, {-1, 0, 0}};
    for (int f = 0; f < 6; ++f) {
        uint32_t base = (uint32_t)mesh.vertices.size();
        for (int i = 0; i < 4; ++i) {
            PushSkinned(mesh, corners[faces[f][i]], normals[f],
                        (i == 1 || i == 2) ? 1.0f : 0.0f, i >= 2 ? 1.0f : 0.0f,
                        skin);
            ExpandBounds(mesh.bounds, corners[faces[f][i]]);
        }
        mesh.indices.insert(mesh.indices.end(),
                            {base, base + 1, base + 2, base, base + 2, base + 3});
    }
}

SkinWeights OneBone(int bone) {
    SkinWeights s;
    s.index[0] = (uint8_t)std::clamp(bone, 0, 255);
    return s;
}
SkinWeights BlendBones(int a, int b, float weightB) {
    SkinWeights s;
    s.index[0] = (uint8_t)std::clamp(a, 0, 255);
    s.index[1] = (uint8_t)std::clamp(b, 0, 255);
    s.weight[0] = 1.0f - weightB;
    s.weight[1] = weightB;
    return s;
}

} // namespace

GeoMesh<SkinnedGeoVertex> BuildPlaceholderBody(const Skeleton& skeleton) {
    GeoMesh<SkinnedGeoVertex> mesh;
    mesh.bounds.mins = {1e30f, 1e30f, 1e30f};
    mesh.bounds.maxs = {-1e30f, -1e30f, -1e30f};
    const int count = (int)skeleton.bones.size();
    std::vector<Vec3> world((size_t)count);
    for (int i = 0; i < count; ++i) world[(size_t)i] = BoneBindWorld(skeleton, i);

    for (int i = 0; i < count; ++i) {
        const Bone& bone = skeleton.bones[(size_t)i];
        if (bone.name == "j_head" || bone.name == "tag_weapon") continue;
        float depth, width;
        BoneSquash(bone.name, depth, width);
        AddJointSphere(mesh, world[(size_t)i], BoneRadius(bone.name) * 0.92f,
                       depth, width, OneBone(i));
        if (bone.parent < 0) continue;
        const Bone& parent = skeleton.bones[(size_t)bone.parent];
        float pDepth, pWidth;
        BoneSquash(parent.name, pDepth, pWidth);
        AddSegment(mesh, world[(size_t)bone.parent], world[(size_t)i],
                   BoneRadius(parent.name), BoneRadius(bone.name),
                   (depth + pDepth) * 0.5f, (width + pWidth) * 0.5f,
                   BlendBones(bone.parent, i, 0.35f), OneBone(i));
    }
    // Hip bar + feet so the silhouette reads as a person, not sticks.
    int hipL = skeleton.Find("j_hip_le"), hipR = skeleton.Find("j_hip_ri");
    int pelvis = skeleton.Find("j_pelvis");
    if (hipL >= 0 && hipR >= 0 && pelvis >= 0)
        AddSegment(mesh, world[(size_t)hipL], world[(size_t)hipR], 10.0f, 10.0f,
                   0.7f, 1.0f, OneBone(pelvis), OneBone(pelvis));
    for (const char* ankleName : {"j_ankle_le", "j_ankle_ri"}) {
        int ankle = skeleton.Find(ankleName);
        if (ankle < 0) continue;
        Vec3 a = world[(size_t)ankle];
        AddBox(mesh, {a.x - 6.0f, a.y - 4.5f, 0.0f},
               {a.x + 17.0f, a.y + 4.5f, 6.0f}, OneBone(ankle));
    }
    return mesh;
}

GeoMesh<GeoVertex> BuildPlaceholderHead() {
    GeoMesh<GeoVertex> mesh;
    mesh.bounds.mins = {1e30f, 1e30f, 1e30f};
    mesh.bounds.maxs = {-1e30f, -1e30f, -1e30f};
    auto push = [&](Vec3 pos, Vec3 normal, float u, float v) {
        GeoVertex vert;
        vert.pos[0] = pos.x; vert.pos[1] = pos.y; vert.pos[2] = pos.z;
        Vec3 n = normal.Normalized();
        vert.normal[0] = n.x; vert.normal[1] = n.y; vert.normal[2] = n.z;
        vert.uv[0] = u; vert.uv[1] = v;
        mesh.vertices.push_back(vert);
        ExpandBounds(mesh.bounds, pos);
    };
    // Head sphere in J_Spine4 local space (j_head sits at z=+16).
    const Vec3 center{1.5f, 0, 25.0f};
    const Vec3 radii{10.5f, 9.0f, 12.0f};
    constexpr int kLon = 14, kLat = 10;
    for (int lat = 0; lat <= kLat; ++lat) {
        float phi = (float)lat / kLat * kPi;
        for (int lon = 0; lon <= kLon; ++lon) {
            float theta = (float)lon / kLon * 2.0f * kPi;
            Vec3 dir{std::sin(phi) * std::cos(theta),
                     std::sin(phi) * std::sin(theta), std::cos(phi)};
            push(center + Vec3{dir.x * radii.x, dir.y * radii.y, dir.z * radii.z},
                 dir, (float)lon / kLon, (float)lat / kLat);
        }
    }
    for (int lat = 0; lat < kLat; ++lat)
        for (int lon = 0; lon < kLon; ++lon) {
            uint32_t a = (uint32_t)(lat * (kLon + 1) + lon);
            uint32_t b = a + kLon + 1;
            mesh.indices.insert(mesh.indices.end(), {a, b, a + 1, a + 1, b, b + 1});
        }
    // Helmet cap: top half of a slightly larger sphere + brim ring.
    uint32_t capBase = (uint32_t)mesh.vertices.size();
    constexpr int kCapLat = 5;
    for (int lat = 0; lat <= kCapLat; ++lat) {
        float phi = (float)lat / kCapLat * kPi * 0.55f;
        for (int lon = 0; lon <= kLon; ++lon) {
            float theta = (float)lon / kLon * 2.0f * kPi;
            Vec3 dir{std::sin(phi) * std::cos(theta),
                     std::sin(phi) * std::sin(theta), std::cos(phi)};
            Vec3 r{radii.x + 1.6f, radii.y + 1.6f, radii.z + 1.6f};
            push(center + Vec3{dir.x * r.x, dir.y * r.y, dir.z * r.z + 1.0f},
                 dir, (float)lon / kLon, (float)lat / kCapLat);
        }
    }
    for (int lat = 0; lat < kCapLat; ++lat)
        for (int lon = 0; lon < kLon; ++lon) {
            uint32_t a = capBase + (uint32_t)(lat * (kLon + 1) + lon);
            uint32_t b = a + kLon + 1;
            mesh.indices.insert(mesh.indices.end(), {a, b, a + 1, a + 1, b, b + 1});
        }
    return mesh;
}

GeoMesh<GeoVertex> BuildGroundDisc(float radius, int segments) {
    GeoMesh<GeoVertex> mesh;
    mesh.bounds = {{-radius, -radius, 0}, {radius, radius, 0}};
    auto push = [&](Vec3 pos, float u, float v) {
        GeoVertex vert;
        vert.pos[0] = pos.x; vert.pos[1] = pos.y; vert.pos[2] = pos.z;
        vert.normal[2] = 1.0f;
        vert.uv[0] = u; vert.uv[1] = v;
        mesh.vertices.push_back(vert);
    };
    push({0, 0, 0}, 0.5f, 0.5f);
    for (int i = 0; i <= segments; ++i) {
        float ang = (float)i / segments * 2.0f * kPi;
        Vec3 p{std::cos(ang) * radius, std::sin(ang) * radius, 0};
        push(p, 0.5f + p.x / (2.0f * radius), 0.5f + p.y / (2.0f * radius));
    }
    for (int i = 0; i < segments; ++i)
        mesh.indices.insert(mesh.indices.end(),
                            {0u, (uint32_t)(i + 2), (uint32_t)(i + 1)});
    return mesh;
}

AnimClip MakeIdleSwayClip(const Skeleton& skeleton) {
    AnimClip clip;
    clip.name = "placeholder_idle";
    clip.duration = 4.0f;
    clip.frameRate = 30.0f;
    clip.loop = true;
    auto bindPos = [&](const char* name) {
        int i = skeleton.Find(name);
        return i >= 0 ? skeleton.bones[(size_t)i].bindLocal.position : Vec3{};
    };
    auto addTrack = [&](const char* bone, std::vector<Key<Vec3>> positions,
                        std::vector<Key<Quat>> rotations) {
        int boneIdx = skeleton.Find(bone);
        if (boneIdx < 0) return;
        // Sway quats are small deltas, not absolute local rotations:
        // CoD bind quats are non-identity (arms/spine), and SampleTrack
        // replaces bind rotation with the track quat. Compose
        // sway * bind (row-vector: applies bind, then sway in parent
        // space) or the fallback itself explodes CoD arms. Placeholder
        // bind quats are identity, so it is unchanged there.
        Quat bindRot = skeleton.bones[(size_t)boneIdx].bindLocal.rotation;
        for (auto& key : rotations)
            key.value = QuatNormalized(key.value * bindRot);
        BoneTrack track;
        track.bone = bone;
        track.positions = std::move(positions);
        track.rotations = std::move(rotations);
        clip.tracks.push_back(std::move(track));
    };
    auto rotKeys = [](Vec3 axis, float a0, float a1, float a2, float a3) {
        return std::vector<Key<Quat>>{
            {0.0f, Quat::AxisAngle(axis, a0)}, {1.0f, Quat::AxisAngle(axis, a1)},
            {2.0f, Quat::AxisAngle(axis, a2)}, {3.0f, Quat::AxisAngle(axis, a3)},
            {4.0f, Quat::AxisAngle(axis, a0)}};
    };
    // Pelvis bob + weight shift.
    Vec3 pelvis = bindPos("j_pelvis");
    addTrack("j_pelvis",
             {{0.0f, pelvis},
              {1.0f, pelvis + Vec3{0, 0.8f, -1.1f}},
              {2.0f, pelvis + Vec3{0, 0, 0.4f}},
              {3.0f, pelvis + Vec3{0, -0.8f, -1.1f}},
              {4.0f, pelvis}},
             rotKeys({1, 0, 0}, 0, 1.2f, 0, -1.2f));
    // Breathing: spine pitch (about lateral Y, facing is +X).
    addTrack("j_spine1", {}, rotKeys({0, 1, 0}, 0, -1.6f, 0, -1.6f));
    addTrack("J_Spine4", {}, rotKeys({0, 1, 0}, 0, -1.2f, 0.4f, -1.2f));
    // Head slow look left/right (yaw about Z).
    addTrack("j_head", {}, rotKeys({0, 0, 1}, 0, 7.0f, 0, -7.0f));
    // Arms hang and swing slightly, opposite phase.
    addTrack("j_shoulder_le", {}, rotKeys({1, 0, 0}, 2.0f, -2.0f, 2.0f, -2.0f));
    addTrack("j_shoulder_ri", {}, rotKeys({1, 0, 0}, -2.0f, 2.0f, -2.0f, 2.0f));
    addTrack("j_elbow_le", {}, rotKeys({0, 1, 0}, -4.0f, -7.0f, -4.0f, -7.0f));
    addTrack("j_elbow_ri", {}, rotKeys({0, 1, 0}, -7.0f, -4.0f, -7.0f, -4.0f));
    return clip;
}

// ---- procedural cosmetic parts (J_Spine4 local, cm) -------------------
// Head centre {1.5,0,25} (see BuildPlaceholderHead); torso spans
// z -38 (pelvis) .. +8 (shoulders), facing +X, width along Y.
namespace {

struct GeoBuilder {
    GeoMesh<GeoVertex> mesh;
    GeoBuilder() {
        mesh.bounds.mins = {1e30f, 1e30f, 1e30f};
        mesh.bounds.maxs = {-1e30f, -1e30f, -1e30f};
    }
    void Push(Vec3 pos, Vec3 normal, float u, float v) {
        GeoVertex vert;
        vert.pos[0] = pos.x; vert.pos[1] = pos.y; vert.pos[2] = pos.z;
        Vec3 n = normal.Normalized();
        vert.normal[0] = n.x; vert.normal[1] = n.y; vert.normal[2] = n.z;
        vert.uv[0] = u; vert.uv[1] = v;
        mesh.vertices.push_back(vert);
        ExpandBounds(mesh.bounds, pos);
    }
    // Box, pitchDeg tilts +X end up in the XZ plane.
    void Box(Vec3 center, Vec3 half, float pitchDeg = 0.0f) {
        float c = std::cos(DegToRad(pitchDeg));
        float s = std::sin(DegToRad(pitchDeg));
        auto rot = [&](Vec3 p) {
            return Vec3{center.x + p.x * c - p.z * s, center.y + p.y,
                        center.z + p.x * s + p.z * c};
        };
        auto rotN = [&](Vec3 n) {
            return Vec3{n.x * c - n.z * s, n.y, n.x * s + n.z * c};
        };
        const Vec3 corners[8] = {
            {-half.x, -half.y, -half.z}, {half.x, -half.y, -half.z},
            {half.x, half.y, -half.z},   {-half.x, half.y, -half.z},
            {-half.x, -half.y, half.z},  {half.x, -half.y, half.z},
            {half.x, half.y, half.z},    {-half.x, half.y, half.z}};
        const int faces[6][4] = {{0, 1, 2, 3}, {4, 7, 6, 5}, {0, 4, 5, 1},
                                 {1, 5, 6, 2}, {2, 6, 7, 3}, {3, 7, 4, 0}};
        const Vec3 normals[6] = {{0, 0, -1}, {0, 0, 1}, {0, -1, 0},
                                 {1, 0, 0},  {0, 1, 0}, {-1, 0, 0}};
        for (int f = 0; f < 6; ++f) {
            uint32_t base = (uint32_t)mesh.vertices.size();
            for (int i = 0; i < 4; ++i)
                Push(rot(corners[faces[f][i]]), rotN(normals[f]),
                     (i == 1 || i == 2) ? 1.0f : 0.0f, i >= 2 ? 1.0f : 0.0f);
            mesh.indices.insert(mesh.indices.end(),
                                {base, base + 1, base + 2,
                                 base, base + 2, base + 3});
        }
    }
    // Ellipsoid patch: phi 0 (top) .. pi, theta around Z from +X.
    void Sphere(Vec3 center, Vec3 radii, float phiMax = kPi,
                float theta0 = 0.0f, float theta1 = 2.0f * kPi) {
        constexpr int kLon = 14, kLat = 10;
        uint32_t base = (uint32_t)mesh.vertices.size();
        for (int lat = 0; lat <= kLat; ++lat) {
            float phi = (float)lat / kLat * phiMax;
            for (int lon = 0; lon <= kLon; ++lon) {
                float theta = theta0 + (float)lon / kLon * (theta1 - theta0);
                Vec3 dir{std::sin(phi) * std::cos(theta),
                         std::sin(phi) * std::sin(theta), std::cos(phi)};
                Push(center + Vec3{dir.x * radii.x, dir.y * radii.y,
                                   dir.z * radii.z},
                     dir, (float)lon / kLon, (float)lat / kLat);
            }
        }
        for (int lat = 0; lat < kLat; ++lat)
            for (int lon = 0; lon < kLon; ++lon) {
                uint32_t a = base + (uint32_t)(lat * (kLon + 1) + lon);
                uint32_t b = a + kLon + 1;
                mesh.indices.insert(mesh.indices.end(),
                                    {a, b, a + 1, a + 1, b, b + 1});
            }
    }
};

const Vec3 kHeadCenter{1.5f, 0, 25.0f};
const Vec3 kHeadRadii{10.5f, 9.0f, 12.0f};

} // namespace

GeoMesh<GeoVertex> BuildHelmetMesh(int style) {
    GeoBuilder b;
    switch (std::clamp(style, 0, 4)) {
        case 0: // field cap
            b.Sphere(kHeadCenter + Vec3{0, 0, 2.0f},
                     kHeadRadii + Vec3{1.2f, 1.2f, 1.2f}, kPi * 0.48f);
            break;
        case 2: // spetsnaz: full shell
            b.Sphere(kHeadCenter, kHeadRadii + Vec3{2.6f, 2.4f, 2.2f},
                     kPi * 0.92f);
            b.Box({8.0f, 0, 12.0f}, {5.0f, 8.5f, 4.0f}); // jaw guard
            break;
        case 3: // crown band
            b.Sphere(kHeadCenter + Vec3{0, 0, 3.0f},
                     kHeadRadii + Vec3{1.6f, 1.6f, 1.0f}, kPi * 0.42f);
            break;
        case 4: // hood: back + top, face open (theta away from +X)
            b.Sphere(kHeadCenter + Vec3{-2.0f, 0, 1.0f},
                     kHeadRadii + Vec3{3.2f, 3.0f, 2.6f}, kPi * 0.95f,
                     kPi * 0.32f, kPi * 1.68f);
            break;
        default: // 1 MICH
            b.Sphere(kHeadCenter + Vec3{0, 0, 1.4f},
                     kHeadRadii + Vec3{2.0f, 2.0f, 2.0f}, kPi * 0.58f);
            break;
    }
    return std::move(b.mesh);
}

GeoMesh<GeoVertex> BuildHelmetAccentMesh(int style) {
    GeoBuilder b;
    switch (std::clamp(style, 0, 4)) {
        case 0: // cap brim
            b.Box({13.5f, 0, 30.5f}, {7.0f, 8.0f, 0.9f}, -6.0f);
            break;
        case 2: // visor slit + crest stripe
            b.Box({12.2f, 0, 26.0f}, {1.6f, 7.5f, 2.6f});
            b.Box({0.5f, 0, 39.2f}, {8.0f, 2.2f, 1.2f});
            break;
        case 3: // crown spikes
            for (int i = -2; i <= 2; ++i)
                b.Box({2.0f - std::fabs((float)i) * 2.6f, i * 4.6f, 40.5f},
                      {2.2f, 1.7f, 6.0f});
            break;
        case 4: // hood trim around the face opening
            b.Box({10.5f, 0, 34.0f}, {1.4f, 9.5f, 1.6f});
            for (float side : {-9.5f, 9.5f})
                b.Box({7.5f, side, 24.0f}, {1.4f, 1.4f, 9.0f});
            break;
        default: // MICH side rails + goggle strap
            for (float side : {-11.2f, 11.2f})
                b.Box({1.5f, side, 27.0f}, {6.5f, 1.2f, 2.2f});
            b.Box({11.8f, 0, 26.5f}, {1.2f, 8.0f, 2.4f});
            break;
    }
    return std::move(b.mesh);
}

GeoMesh<GeoVertex> BuildBackpackMesh(int style) {
    GeoBuilder b;
    switch (std::clamp(style, 0, 3)) {
        case 1: // medic pack
            b.Box({-19.0f, 0, -6.0f}, {8.0f, 15.0f, 22.0f});
            b.Box({-19.0f, 0, 18.0f}, {8.5f, 15.5f, 3.5f});
            break;
        case 2: // dragon pack + wings
            b.Box({-19.0f, 0, -7.0f}, {8.0f, 14.0f, 20.0f});
            for (float side : {-1.0f, 1.0f})
                b.Box({-26.0f, side * 27.0f, 6.0f}, {13.0f, 17.0f, 2.0f},
                      22.0f);
            break;
        case 3: // neon slim pack
            b.Box({-17.5f, 0, -6.0f}, {6.5f, 13.0f, 21.0f});
            break;
        default: // field pack + flap
            b.Box({-19.0f, 0, -6.0f}, {8.0f, 15.0f, 22.0f});
            b.Box({-19.0f, 0, 18.0f}, {8.5f, 15.5f, 3.5f});
            for (float side : {-16.5f, 16.5f})
                b.Box({-18.0f, side, -12.0f}, {6.0f, 3.5f, 10.0f});
            break;
    }
    return std::move(b.mesh);
}

GeoMesh<GeoVertex> BuildBackpackAccentMesh(int style) {
    GeoBuilder b;
    switch (std::clamp(style, 0, 3)) {
        case 1: // medic cross on the back face
            b.Box({-27.6f, 0, -2.0f}, {1.0f, 3.2f, 10.0f});
            b.Box({-27.6f, 0, -2.0f}, {1.0f, 10.0f, 3.2f});
            break;
        case 2: // wing claws + spine spikes
            for (float side : {-1.0f, 1.0f})
                b.Box({-34.0f, side * 41.0f, 16.0f}, {2.6f, 2.6f, 8.0f});
            for (float z : {10.0f, -2.0f, -14.0f})
                b.Box({-27.8f, 0, z}, {3.5f, 2.2f, 4.5f});
            break;
        case 3: // neon strips
            for (float side : {-6.5f, 6.5f})
                b.Box({-24.6f, side, -6.0f}, {1.0f, 1.8f, 18.0f});
            break;
        default: // bedroll strap
            b.Box({-19.0f, 0, 9.0f}, {8.6f, 15.6f, 1.8f});
            break;
    }
    return std::move(b.mesh);
}

GeoMesh<GeoVertex> BuildOutfitMesh(int style) {
    GeoBuilder b;
    switch (std::clamp(style, 0, 3)) {
        case 0: // jacket: collar + belt (torso is the body mesh)
            b.Box({-2.0f, 0, 10.0f}, {9.0f, 12.0f, 6.0f});
            b.Box({0, 0, -27.0f}, {11.5f, 17.0f, 3.5f});
            break;
        case 2: // long coat skirt + high collar
            b.Box({-9.0f, 0, -38.0f}, {4.5f, 16.0f, 22.0f});
            for (float side : {-16.5f, 16.5f})
                b.Box({0, side, -38.0f}, {11.0f, 3.0f, 22.0f});
            b.Box({-3.0f, 0, 12.0f}, {8.5f, 12.5f, 8.0f});
            break;
        case 3: // neon rig carrier + shoulder pads
            b.Box({9.0f, 0, -8.0f}, {5.0f, 16.0f, 17.0f});
            for (float side : {-21.0f, 21.0f})
                b.Box({0, side, 9.0f}, {9.0f, 5.0f, 3.5f});
            break;
        default: // 1 plate carrier + pouches
            b.Box({9.5f, 0, -8.0f}, {5.5f, 17.0f, 18.0f});
            for (float side : {-10.0f, 0.0f, 10.0f})
                b.Box({15.5f, side, -19.0f}, {3.0f, 4.2f, 6.5f});
            for (float side : {-21.0f, 21.0f})
                b.Box({0, side, 9.0f}, {9.0f, 5.0f, 3.5f});
            break;
    }
    return std::move(b.mesh);
}

GeoMesh<GeoVertex> BuildOutfitAccentMesh(int style) {
    GeoBuilder b;
    switch (std::clamp(style, 0, 3)) {
        case 0: // jacket zipper
            b.Box({11.2f, 0, -8.0f}, {1.0f, 2.2f, 18.0f});
            break;
        case 2: // coat trim + belt
            b.Box({11.2f, 0, -6.0f}, {1.0f, 2.6f, 17.0f});
            b.Box({0, 0, -24.0f}, {11.8f, 17.2f, 2.2f});
            break;
        case 3: // neon chest strips
            for (float z : {2.0f, -8.0f, -18.0f})
                b.Box({14.6f, 0, z}, {1.0f, 14.0f, 1.7f});
            break;
        default: // carrier name patch
            b.Box({15.4f, 0, 4.0f}, {1.0f, 8.0f, 2.6f});
            break;
    }
    return std::move(b.mesh);
}

AnimClip MakeEmoteClip(const Skeleton& skeleton,
                       engine::lobby::EmoteKind kind) {
    using engine::lobby::EmoteKind;
    AnimClip clip;
    clip.frameRate = 30.0f;
    auto bindPos = [&](const char* name) {
        int i = skeleton.Find(name);
        return i >= 0 ? skeleton.bones[(size_t)i].bindLocal.position : Vec3{};
    };
    auto addTrack = [&](const char* bone,
                        std::vector<Key<Vec3>> positions,
                        std::vector<Key<Quat>> rotations) {
        if (skeleton.Find(bone) < 0) return;
        BoneTrack track;
        track.bone = bone;
        track.positions = std::move(positions);
        track.rotations = std::move(rotations);
        clip.tracks.push_back(std::move(track));
    };
    // Rotation keys about one axis: (time, degrees) pairs.
    auto rot = [](Vec3 axis,
                  std::initializer_list<std::pair<float, float>> keys) {
        std::vector<Key<Quat>> out;
        for (auto [t, deg] : keys)
            out.push_back({t, Quat::AxisAngle(axis, deg)});
        return out;
    };
    Vec3 pelvis = bindPos("j_pelvis");
    switch (kind) {
        case EmoteKind::Wave: {
            clip.name = "emote_wave";
            clip.duration = 2.4f;
            clip.loop = false;
            // Right arm up (T-pose -Y arm: Rx -145 lifts it overhead),
            // forearm oscillates; left arm relaxes down.
            addTrack("j_shoulder_ri", {},
                     rot({1, 0, 0}, {{0, 0}, {0.35f, -145}, {2.0f, -145},
                                     {2.4f, 0}}));
            addTrack("j_elbow_ri", {},
                     rot({1, 0, 0},
                         {{0, 0}, {0.35f, -15}, {0.6f, 28}, {0.85f, -28},
                          {1.1f, 28}, {1.35f, -28}, {1.6f, 28},
                          {1.85f, -15}, {2.4f, 0}}));
            addTrack("j_shoulder_le", {},
                     rot({1, 0, 0}, {{0, 0}, {0.35f, -55}, {2.0f, -55},
                                     {2.4f, 0}}));
            addTrack("j_head", {},
                     rot({0, 0, 1}, {{0, 0}, {0.6f, 8}, {1.4f, -6},
                                     {2.4f, 0}}));
            addTrack("j_pelvis",
                     {{0.0f, pelvis}, {0.6f, pelvis + Vec3{0, 0, 1.5f}},
                      {1.4f, pelvis + Vec3{0, 0, 1.5f}}, {2.4f, pelvis}},
                     {});
            break;
        }
        case EmoteKind::Dance: {
            clip.name = "emote_dance";
            clip.duration = 2.0f;
            clip.loop = true;
            addTrack("j_pelvis",
                     {{0.0f, pelvis + Vec3{0, -3.0f, -2.0f}},
                      {0.5f, pelvis + Vec3{0, 3.0f, 2.5f}},
                      {1.0f, pelvis + Vec3{0, -3.0f, -2.0f}},
                      {1.5f, pelvis + Vec3{0, 3.0f, 2.5f}},
                      {2.0f, pelvis + Vec3{0, -3.0f, -2.0f}}},
                     rot({0, 0, 1},
                         {{0, -14}, {0.5f, 14}, {1.0f, -14},
                          {1.5f, 14}, {2.0f, -14}}));
            addTrack("j_spine1", {},
                     rot({0, 0, 1},
                         {{0, 12}, {0.5f, -12}, {1.0f, 12},
                          {1.5f, -12}, {2.0f, 12}}));
            addTrack("J_Spine4", {},
                     rot({0, 1, 0},
                         {{0, 6}, {0.5f, -4}, {1.0f, 6},
                          {1.5f, -4}, {2.0f, 6}}));
            addTrack("j_shoulder_le", {},
                     rot({1, 0, 0},
                         {{0, 130}, {0.5f, 20}, {1.0f, 130},
                          {1.5f, 20}, {2.0f, 130}}));
            addTrack("j_shoulder_ri", {},
                     rot({1, 0, 0},
                         {{0, -20}, {0.5f, -130}, {1.0f, -20},
                          {1.5f, -130}, {2.0f, -20}}));
            addTrack("j_elbow_le", {},
                     rot({0, 1, 0},
                         {{0, -35}, {0.5f, -70}, {1.0f, -35},
                          {1.5f, -70}, {2.0f, -35}}));
            addTrack("j_elbow_ri", {},
                     rot({0, 1, 0},
                         {{0, -70}, {0.5f, -35}, {1.0f, -70},
                          {1.5f, -35}, {2.0f, -70}}));
            addTrack("j_head", {},
                     rot({1, 0, 0},
                         {{0, -10}, {0.5f, 10}, {1.0f, -10},
                          {1.5f, 10}, {2.0f, -10}}));
            addTrack("j_hip_le", {},
                     rot({0, 1, 0},
                         {{0, -16}, {0.5f, 6}, {1.0f, -16},
                          {1.5f, 6}, {2.0f, -16}}));
            addTrack("j_hip_ri", {},
                     rot({0, 1, 0},
                         {{0, 6}, {0.5f, -16}, {1.0f, 6},
                          {1.5f, -16}, {2.0f, 6}}));
            addTrack("j_knee_le", {},
                     rot({0, 1, 0},
                         {{0, 22}, {0.5f, 8}, {1.0f, 22},
                          {1.5f, 8}, {2.0f, 22}}));
            addTrack("j_knee_ri", {},
                     rot({0, 1, 0},
                         {{0, 8}, {0.5f, 22}, {1.0f, 8},
                          {1.5f, 22}, {2.0f, 8}}));
            break;
        }
        case EmoteKind::Sit: {
            clip.name = "emote_sit";
            clip.duration = 1.0f;
            clip.loop = false; // eases in, then holds the pose
            Vec3 seated = pelvis + Vec3{-4.0f, 0, -44.0f};
            addTrack("j_pelvis", {{0.0f, pelvis}, {0.8f, seated},
                                  {1.0f, seated}},
                     {});
            for (const char* hip : {"j_hip_le", "j_hip_ri"})
                addTrack(hip, {},
                         rot({0, 1, 0}, {{0, 0}, {0.8f, -86}, {1.0f, -86}}));
            for (const char* knee : {"j_knee_le", "j_knee_ri"})
                addTrack(knee, {},
                         rot({0, 1, 0}, {{0, 0}, {0.8f, 84}, {1.0f, 84}}));
            addTrack("j_spine1", {},
                     rot({0, 1, 0}, {{0, 0}, {0.8f, 7}, {1.0f, 7}}));
            // Arms down to the knees.
            addTrack("j_shoulder_le", {},
                     rot({1, 0, 0}, {{0, 0}, {0.8f, -68}, {1.0f, -68}}));
            addTrack("j_shoulder_ri", {},
                     rot({1, 0, 0}, {{0, 0}, {0.8f, 68}, {1.0f, 68}}));
            addTrack("j_elbow_le", {},
                     rot({0, 1, 0}, {{0, 0}, {0.8f, -18}, {1.0f, -18}}));
            addTrack("j_elbow_ri", {},
                     rot({0, 1, 0}, {{0, 0}, {0.8f, -18}, {1.0f, -18}}));
            break;
        }
        default:
            clip.name = "emote_none";
            clip.duration = 0.0f;
            break;
    }
    return clip;
}

// ---- 5x7 bitmap font -----------------------------------------------------
// Rows top->bottom, '#' = set pixel. Uppercase only; text is folded.
namespace {

const char* const* GlyphRows(char c) {
    using Rows = const char* const[7];
    static const Rows kSpace = {"     ","     ","     ","     ","     ","     ","     "};
    static const Rows kA = {" ### ","#   #","#   #","#####","#   #","#   #","#   #"};
    static const Rows kB = {"#### ","#   #","#   #","#### ","#   #","#   #","#### "};
    static const Rows kC = {" ####","#    ","#    ","#    ","#    ","#    "," ####"};
    static const Rows kD = {"#### ","#   #","#   #","#   #","#   #","#   #","#### "};
    static const Rows kE = {"#####","#    ","#    ","#### ","#    ","#    ","#####"};
    static const Rows kF = {"#####","#    ","#    ","#### ","#    ","#    ","#    "};
    static const Rows kG = {" ####","#    ","#    ","#  ##","#   #","#   #"," ### "};
    static const Rows kH = {"#   #","#   #","#   #","#####","#   #","#   #","#   #"};
    static const Rows kI = {" ### ","  #  ","  #  ","  #  ","  #  ","  #  "," ### "};
    static const Rows kJ = {"#####","    #","    #","    #","    #","#   #"," ### "};
    static const Rows kK = {"#   #","#  # ","# #  ","##   ","# #  ","#  # ","#   #"};
    static const Rows kL = {"#    ","#    ","#    ","#    ","#    ","#    ","#####"};
    static const Rows kM = {"#   #","## ##","# # #","# # #","#   #","#   #","#   #"};
    static const Rows kN = {"#   #","##  #","# # #","#  ##","#   #","#   #","#   #"};
    static const Rows kO = {" ### ","#   #","#   #","#   #","#   #","#   #"," ### "};
    static const Rows kP = {"#### ","#   #","#   #","#### ","#    ","#    ","#    "};
    static const Rows kQ = {" ### ","#   #","#   #","#   #","# # #","#  # "," ## #"};
    static const Rows kR = {"#### ","#   #","#   #","#### ","# #  ","#  # ","#   #"};
    static const Rows kS = {" ####","#    ","#    "," ### ","    #","    #","#### "};
    static const Rows kT = {"#####","  #  ","  #  ","  #  ","  #  ","  #  ","  #  "};
    static const Rows kU = {"#   #","#   #","#   #","#   #","#   #","#   #"," ### "};
    static const Rows kV = {"#   #","#   #","#   #","#   #","#   #"," # # ","  #  "};
    static const Rows kW = {"#   #","#   #","#   #","# # #","# # #","## ##","#   #"};
    static const Rows kX = {"#   #"," # # ","  #  ","  #  ","  #  "," # # ","#   #"};
    static const Rows kY = {"#   #","#   #"," # # ","  #  ","  #  ","  #  ","  #  "};
    static const Rows kZ = {"#####","    #","   # ","  #  "," #   ","#    ","#####"};
    static const Rows k0 = {" ### ","#  ##","# # #","##  #","#   #","#   #"," ### "};
    static const Rows k1 = {"  #  "," ##  ","# #  ","  #  ","  #  ","  #  ","#####"};
    static const Rows k2 = {" ### ","#   #","    #","   # ","  #  "," #   ","#####"};
    static const Rows k3 = {"#####","   # ","  #  ","   # ","    #","#   #"," ### "};
    static const Rows k4 = {"   # ","  ## "," # # ","#  # ","#####","   # ","   # "};
    static const Rows k5 = {"#####","#    ","#### ","    #","    #","#   #"," ### "};
    static const Rows k6 = {" ### ","#    ","#    ","#### ","#   #","#   #"," ### "};
    static const Rows k7 = {"#####","    #","   # ","  #  ","  #  ","  #  ","  #  "};
    static const Rows k8 = {" ### ","#   #","#   #"," ### ","#   #","#   #"," ### "};
    static const Rows k9 = {" ### ","#   #","#   #"," ####","    #","    #"," ### "};
    static const Rows kDot = {"     ","     ","     ","     ","     "," ##  "," ##  "};
    static const Rows kComma = {"     ","     ","     ","     "," ##  "," ##  ","#    "};
    static const Rows kColon = {"     "," ##  "," ##  ","     "," ##  "," ##  ","     "};
    static const Rows kSemi = {"     "," ##  "," ##  ","     "," ##  "," ##  ","#    "};
    static const Rows kBang = {"  #  ","  #  ","  #  ","  #  ","  #  ","     ","  #  "};
    static const Rows kQuest = {" ### ","#   #","    #","   # ","  #  ","     ","  #  "};
    static const Rows kSlash = {"    #","    #","   # ","  #  "," #   ","#    ","#    "};
    static const Rows kLParen = {"   ##","  #  "," #   "," #   "," #   ","  #  ","   ##"};
    static const Rows kRParen = {"##   ","  #  ","   # ","   # ","   # ","  #  ","##   "};
    static const Rows kDash = {"     ","     ","     ","#####","     ","     ","     "};
    static const Rows kPlus = {"     ","  #  ","  #  ","#####","  #  ","  #  ","     "};
    static const Rows kPipe = {"  #  ","  #  ","  #  ","  #  ","  #  ","  #  ","  #  "};
    static const Rows kApos = {"  #  ","  #  "," #   ","     ","     ","     ","     "};
    static const Rows kPct = {"##  #","## # ","    #","   # ","  #  "," # ##","#  ##"};
    static const Rows kUnder = {"     ","     ","     ","     ","     ","     ","#####"};
    static const Rows kStar = {"     ","# # #"," ### ","#####"," ### ","# # #","     "};
    static const Rows kEq = {"     ","     ","#####","     ","#####","     ","     "};
    static const Rows kLt = {"   # ","  #  "," #   ","#    "," #   ","  #  ","   # "};
    static const Rows kGt = {" #   ","  #  ","   # ","    #","   # ","  #  "," #   "};
    static const Rows kHash = {" # # "," # # ","#####"," # # ","#####"," # # "," # # "};
    if (c >= 'a' && c <= 'z') c = char(c - 'a' + 'A');
    switch (c) {
        case 'A': return kA; case 'B': return kB; case 'C': return kC;
        case 'D': return kD; case 'E': return kE; case 'F': return kF;
        case 'G': return kG; case 'H': return kH; case 'I': return kI;
        case 'J': return kJ; case 'K': return kK; case 'L': return kL;
        case 'M': return kM; case 'N': return kN; case 'O': return kO;
        case 'P': return kP; case 'Q': return kQ; case 'R': return kR;
        case 'S': return kS; case 'T': return kT; case 'U': return kU;
        case 'V': return kV; case 'W': return kW; case 'X': return kX;
        case 'Y': return kY; case 'Z': return kZ;
        case '0': return k0; case '1': return k1; case '2': return k2;
        case '3': return k3; case '4': return k4; case '5': return k5;
        case '6': return k6; case '7': return k7; case '8': return k8;
        case '9': return k9;
        case '.': return kDot; case ',': return kComma;
        case ':': return kColon; case ';': return kSemi;
        case '!': return kBang; case '?': return kQuest;
        case '/': return kSlash; case '(': return kLParen;
        case ')': return kRParen; case '-': return kDash;
        case '+': return kPlus; case '|': return kPipe;
        case '\'': return kApos; case '%': return kPct;
        case '_': return kUnder; case '*': return kStar;
        case '=': return kEq; case '<': return kLt; case '>': return kGt;
        case '#': return kHash;
        default: return kSpace;
    }
}

engine::ui::Rect Intersect(engine::ui::Rect a, engine::ui::Rect b) {
    float x0 = std::max(a.x, b.x), y0 = std::max(a.y, b.y);
    float x1 = std::min(a.right(), b.right());
    float y1 = std::min(a.bottom(), b.bottom());
    return {x0, y0, std::max(0.0f, x1 - x0), std::max(0.0f, y1 - y0)};
}

} // namespace

std::vector<Quad> DrawListToQuads(const engine::ui::DrawList& list,
                                  float viewportW, float viewportH,
                                  font::TextRenderer* text) {
    using namespace engine::ui;
    std::vector<Quad> quads;
    std::vector<Rect> clipStack;
    bool hasModelViewport = false;
    for (const DrawCommand& cmd : list)
        if (cmd.kind == DrawCommand::Kind::ModelViewport) hasModelViewport = true;
    bool backdropDropped = false;

    auto emit = [&](engine::ui::Rect rect, engine::ui::Color color) {
        if (color.a <= 0.0f) return;
        for (const Rect& clip : clipStack) rect = Intersect(rect, clip);
        if (rect.w <= 0.0f || rect.h <= 0.0f) return;
        Quad q;
        q.x = rect.x; q.y = rect.y; q.w = rect.w; q.h = rect.h;
        q.color[0] = color.r; q.color[1] = color.g;
        q.color[2] = color.b; q.color[3] = color.a;
        quads.push_back(q);
    };
    // Textured (SDF glyph) quad with clip intersection adjusting uv.
    auto emitQuad = [&](Quad q) {
        if (q.color[3] <= 0.0f || q.w <= 0.0f || q.h <= 0.0f) return;
        for (const Rect& clip : clipStack) {
            const Rect clipped = Intersect({q.x, q.y, q.w, q.h}, clip);
            if (clipped.w <= 0.0f || clipped.h <= 0.0f) return;
            const float du = (q.uv[2] - q.uv[0]) / q.w;
            const float dv = (q.uv[3] - q.uv[1]) / q.h;
            q.uv[0] += (clipped.x - q.x) * du;
            q.uv[2] -= (q.x + q.w - clipped.right()) * du;
            q.uv[1] += (clipped.y - q.y) * dv;
            q.uv[3] -= (q.y + q.h - clipped.bottom()) * dv;
            q.x = clipped.x; q.y = clipped.y;
            q.w = clipped.w; q.h = clipped.h;
        }
        quads.push_back(q);
    };

    for (const DrawCommand& cmd : list) {
        switch (cmd.kind) {
            case DrawCommand::Kind::ClipPush:
                clipStack.push_back(cmd.rect);
                break;
            case DrawCommand::Kind::ClipPop:
                if (!clipStack.empty()) clipStack.pop_back();
                break;
            case DrawCommand::Kind::ModelViewport:
                break; // 3D scene already rendered behind the UI
            case DrawCommand::Kind::Rect:
            case DrawCommand::Kind::Image: {
                // The lobby backdrop panel would hide the 3D showcase;
                // the sky/scene clear colour replaces it.
                if (!backdropDropped &&
                    cmd.rect.w >= viewportW * 0.95f &&
                    cmd.rect.h >= viewportH * 0.95f) {
                    backdropDropped = true;
                    break;
                }
                emit(cmd.rect, cmd.color);
                if (cmd.borderWidth > 0.0f && cmd.borderColor.a > 0.0f) {
                    float b = cmd.borderWidth;
                    Rect r = cmd.rect;
                    emit({r.x, r.y, r.w, b}, cmd.borderColor);
                    emit({r.x, r.bottom() - b, r.w, b}, cmd.borderColor);
                    emit({r.x, r.y, b, r.h}, cmd.borderColor);
                    emit({r.right() - b, r.y, b, r.h}, cmd.borderColor);
                }
                break;
            }
            case DrawCommand::Kind::Text: {
                if (cmd.text.empty() || cmd.fontSize <= 0.0f) break;
                if (text && text->Ready()) {
                    // Real SDF text: shaped Urdu/Arabic, kerning,
                    // true advances. Vertically centred in the rect
                    // like the bitmap path was.
                    font::TextStyle style;
                    style.fontSize = cmd.fontSize;
                    // Shrink to fit the rect, then ellipsize:
                    // menu text must never overflow its button.
                    if (cmd.rect.w > 8.0f) {
                        const float tw = text->MeasureWidth(
                            cmd.text, style.fontSize);
                        if (tw > cmd.rect.w - 8.0f && tw > 0.0f)
                            style.fontSize = std::max(
                                10.0f, style.fontSize *
                                           (cmd.rect.w - 8.0f) / tw);
                    }
                    style.align = cmd.textAlign;
                    style.maxWidth = cmd.rect.w;
                    style.wrap = false;
                    const std::string fitted =
                        cmd.rect.w > 8.0f
                            ? text->FitText(cmd.text, cmd.rect.w - 8.0f,
                                            style.fontSize)
                            : cmd.text;
                    font::TextLayout layout =
                        text->Layout(fitted, style, cmd.rect.x, cmd.rect.y);
                    const float dy =
                        (cmd.rect.h - layout.height) * 0.5f;
                    for (const font::TextQuad& tq : layout.quads) {
                        Quad q;
                        q.x = tq.x; q.y = tq.y + dy;
                        q.w = tq.w; q.h = tq.h;
                        q.color[0] = cmd.color.r; q.color[1] = cmd.color.g;
                        q.color[2] = cmd.color.b; q.color[3] = cmd.color.a;
                        q.uv[0] = tq.u0; q.uv[1] = tq.v0;
                        q.uv[2] = tq.u1; q.uv[3] = tq.v1;
                        q.sdf = true;
                        emitQuad(q);
                    }
                    break;
                }
                // 5x7 bitmap font is ASCII: fold localized UTF-8
                // for display (accents -> base letters, scripts it
                // cannot draw -> '?' per codepoint, never blank).
                const std::string folded = FoldForBitmapFont(cmd.text);
                // Match ui::Node::measure(): ~0.55 * fontSize per char.
                float fitScale = 1.0f;
                if (cmd.rect.w > 8.0f && !folded.empty()) {
                    const float rawW = cmd.fontSize * 0.55f *
                                       float(folded.size());
                    if (rawW > cmd.rect.w - 8.0f)
                        fitScale = std::max(0.45f,
                                            (cmd.rect.w - 8.0f) / rawW);
                }
                float unitY = cmd.fontSize * fitScale / 7.0f;
                float unitX = cmd.fontSize * fitScale * 0.55f / 6.0f;
                float textW = unitX * 6.0f * (float)folded.size();
                float startX = cmd.rect.x;
                if (cmd.textAlign == TextAlign::Center)
                    startX = cmd.rect.center().x - textW * 0.5f;
                else if (cmd.textAlign == TextAlign::Right)
                    startX = cmd.rect.right() - textW;
                float startY = cmd.rect.center().y -
                               cmd.fontSize * fitScale * 0.5f;
                for (size_t i = 0; i < folded.size(); ++i) {
                    const char* const* rows = GlyphRows(folded[i]);
                    float gx = startX + (float)i * unitX * 6.0f;
                    for (int row = 0; row < 7; ++row) {
                        // Merge horizontal pixel runs into one quad.
                        int col = 0;
                        while (col < 5) {
                            if (rows[row][col] != '#') { ++col; continue; }
                            int runStart = col;
                            while (col < 5 && rows[row][col] == '#') ++col;
                            emit({gx + runStart * unitX,
                                  startY + row * unitY,
                                  (col - runStart) * unitX, unitY},
                                 cmd.color);
                        }
                    }
                }
                break;
            }
        }
    }
    return quads;
}

std::vector<Quad> FrameStatsQuads(const FrameStatsTracker& tracker,
                                  const std::string& extra) {
    return FrameStatsQuads(
        tracker, extra.empty() ? std::vector<std::string>{}
                               : std::vector<std::string>{extra});
}

std::vector<Quad> FrameStatsQuads(
    const FrameStatsTracker& tracker,
    const std::vector<std::string>& extraLines,
    font::TextRenderer* text) {
    if (!tracker.visible) return {};
    using namespace engine::ui;
    const std::vector<std::string> lines = tracker.Lines(extraLines);
    const float fontSize = 20.0f;
    const float lineH = 26.0f;
    const float pad = 12.0f;
    const float graphH = 36.0f;
    float longestPx = 0.0f;
    for (const auto& line : lines) {
        // Real advances when the SDF font is up, else the bitmap
        // font's 0.55 * fontSize per char.
        const float w = (text && text->Ready())
                            ? text->MeasureWidth(line, fontSize)
                            : (float)line.size() * fontSize * 0.55f;
        longestPx = std::max(longestPx, w);
    }
    const float panelW = pad * 2 + longestPx;
    const float panelH = pad * 2 + lineH * (float)lines.size() + graphH + 6;
    DrawList list;
    DrawCommand panel;
    panel.kind = DrawCommand::Kind::Rect;
    panel.rect = {10, 10, panelW, panelH};
    panel.color = engine::ui::Color::hex(0x0b0e13, 0.78f);
    panel.borderWidth = 1.0f;
    panel.borderColor = engine::ui::Color::hex(0xf2a007, 0.9f);
    list.push_back(panel);
    for (size_t i = 0; i < lines.size(); ++i) {
        DrawCommand text;
        text.kind = DrawCommand::Kind::Text;
        text.rect = {10 + pad, 10 + pad + lineH * (float)i,
                     panelW - pad * 2, lineH};
        text.color = i == 0 ? engine::ui::Color::hex(0xf2a007) : engine::ui::kWhite;
        text.text = lines[i];
        text.fontSize = fontSize;
        list.push_back(text);
    }
    // Frame-time graph: one bar per recent frame, 33.3ms = full
    // height; green under 16.7ms, amber under 33.3, red over.
    const std::vector<float> bars = tracker.GraphBars(60);
    const float graphY = 10 + pad + lineH * (float)lines.size() + 6;
    const float barW = bars.empty()
                           ? 4.0f
                           : (panelW - pad * 2) / (float)bars.size();
    for (size_t i = 0; i < bars.size(); ++i) {
        float h = std::clamp(bars[i], 0.02f, 1.0f) * graphH;
        DrawCommand bar;
        bar.kind = DrawCommand::Kind::Rect;
        bar.rect = {10 + pad + barW * (float)i, graphY + graphH - h,
                    std::max(1.0f, barW - 1.0f), h};
        bar.color = bars[i] <= 0.51f   ? engine::ui::Color::hex(0x7fd97f)
                    : bars[i] <= 1.0f  ? engine::ui::Color::hex(0xf2a007)
                                       : engine::ui::Color::hex(0xe5484d);
        list.push_back(bar);
    }
    return DrawListToQuads(list, panelW + 20, panelH + 20, text);
}

} // namespace ne::app

// ---- application ---------------------------------------------------------
// Everything below the portable helpers: Win32 window + DX11 renderer
// on Windows, headless lobby ticks elsewhere.

#ifdef _WIN32
#include "../platform/input.h"
#include "../platform/window.h"
#include "../render/scene_renderer.h"
#include "../render/texture_gpu.h"
#include "../scene/scene.h"
#endif

namespace ne::app {
namespace {

using engine::lobby::ItemCatalog;
using engine::lobby::Lobby;
using engine::lobby::Screen;

// Cosmetic catalog: outfits/helmets/backpacks/emotes with procedural
// colours + part styles (lobby/cosmetics.h) and shop prices. Starter
// gear is unpriced (owned from first run); the rest is bought with
// BP (soft) or G-coin (premium) in the Shop screen. Models are the
// retail names the showcase resolves once fastfile loading is wired;
// the procedural parts stand in regardless.
void SeedCatalog(ItemCatalog& catalog) {
    using namespace engine::lobby;
    // id, name, slot, rarity, colour, accent, style, price, currency
    auto add = [&](const char* id, const char* name, Slot slot,
                   Rarity rarity, std::uint32_t color,
                   std::uint32_t accent, int style, int price = 0,
                   const char* currency = "bp") {
        ItemDef def;
        def.id = id; def.name = name; def.slot = slot;
        def.rarity = rarity; def.model = id;
        def.color = color; def.accentColor = accent;
        def.style = style; def.price = price; def.currency = currency;
        catalog.add(std::move(def));
    };
    auto emote = [&](const char* id, const char* name, Rarity rarity,
                     EmoteKind kind, int price = 0,
                     const char* currency = "bp") {
        ItemDef def;
        def.id = id; def.name = name; def.slot = Slot::Emote;
        def.rarity = rarity; def.model = id;
        def.emote = (int)kind; def.price = price; def.currency = currency;
        def.color = rarityColor(rarity);
        catalog.add(std::move(def));
    };
    // Helmets / hats (style: 0 cap, 1 MICH, 2 spetsnaz, 3 crown, 4 hood)
    add("head_cap", "Field Cap", Slot::Head, Rarity::Common,
        0x6b7a52, 0x3f4a2e, 0);
    add("head_tactical_mich", "Tactical MICH Helmet", Slot::Head,
        Rarity::Rare, 0x38422e, 0xf2a007, 1);
    add("head_desert_hood", "Desert Hood", Slot::Head, Rarity::Uncommon,
        0xa68a5c, 0x7a6238, 4, 1800);
    add("head_arctic_mich", "Arctic MICH", Slot::Head, Rarity::Rare,
        0xe8edf0, 0x4a90d9, 1, 3200);
    add("head_spetsnaz", "Spetsnaz Helmet", Slot::Head, Rarity::Epic,
        0x2a2a2e, 0xe5484d, 2, 6500);
    add("head_neon_visor", "Neon Visor Helm", Slot::Head, Rarity::Epic,
        0x14151c, 0x37e0c8, 2, 180, "gcoin");
    add("head_golden_crown", "Golden Crown", Slot::Head,
        Rarity::Legendary, 0xd4af37, 0xfff2b0, 3, 420, "gcoin");
    // Outfits (style: 0 jacket, 1 vest, 2 coat, 3 neon rig)
    add("torso_jacket", "Survivor Jacket", Slot::Torso,
        Rarity::Uncommon, 0x5c6650, 0x2e3328, 0);
    add("torso_assault", "Assault Vest", Slot::Torso, Rarity::Epic,
        0x525c40, 0xf2a007, 1);
    add("torso_desert", "Desert Fatigues", Slot::Torso, Rarity::Common,
        0x8a6b42, 0xd8c9a3, 0, 1500);
    add("torso_arctic", "Arctic Parka", Slot::Torso, Rarity::Rare,
        0xd9dee2, 0x4a90d9, 0, 3400);
    add("torso_crimson_coat", "Crimson Long Coat", Slot::Torso,
        Rarity::Legendary, 0x7a1f24, 0xe8a33d, 2, 9800);
    add("torso_violet_coat", "Violet Noble Coat", Slot::Torso,
        Rarity::Epic, 0x5c2e6b, 0xe548c8, 2, 240, "gcoin");
    add("torso_neon_rig", "Neon Circuit Rig", Slot::Torso,
        Rarity::Mythic, 0x23242e, 0x37e0c8, 3, 650, "gcoin");
    // Legs + feet
    add("legs_cargo", "Cargo Pants", Slot::Legs, Rarity::Common,
        0x454a38, 0x2e3328, 0);
    add("legs_desert", "Desert Trousers", Slot::Legs, Rarity::Common,
        0x6b5433, 0xd8c9a3, 0, 900);
    add("legs_arctic", "Arctic Pants", Slot::Legs, Rarity::Rare,
        0xb9c2c9, 0x4a90d9, 0, 2200);
    add("legs_crimson", "Crimson Slacks", Slot::Legs, Rarity::Epic,
        0x3a3a40, 0xe8a33d, 0, 4200);
    add("legs_neon", "Neon Runner Pants", Slot::Legs, Rarity::Legendary,
        0x1a1b22, 0x37e0c8, 0, 260, "gcoin");
    add("feet_boots", "Combat Boots", Slot::Feet, Rarity::Common,
        0x2e2a24, 0x141210, 0);
    add("feet_sneakers", "Street Sneakers", Slot::Feet, Rarity::Rare,
        0xe8e8e8, 0xe5484d, 0, 2000);
    // Backpacks (style: 0 pack, 1 medic, 2 dragon, 3 neon)
    add("backpack_3", "Backpack (Lv.3)", Slot::Backpack, Rarity::Rare,
        0x2e3328, 0xf2a007, 0);
    add("backpack_desert", "Desert Rucksack", Slot::Backpack,
        Rarity::Uncommon, 0x4a3a24, 0xd8c9a3, 0, 1600);
    add("backpack_medic", "Medic Pack", Slot::Backpack, Rarity::Rare,
        0xe8e8e8, 0xe5484d, 1, 3600);
    add("backpack_dragon", "Dragon Wings Pack", Slot::Backpack,
        Rarity::Legendary, 0x4d1418, 0xe8a33d, 2, 12000);
    add("backpack_neon", "Neon Reactor Pack", Slot::Backpack,
        Rarity::Mythic, 0x1c1e2e, 0x37e0c8, 3, 580, "gcoin");
    // Weapon (showcase only for now)
    add("weapon_m416", "M416", Slot::PrimaryWeapon, Rarity::Epic,
        0x1a1a1c, 0xf2a007, 0);
    // Emotes (T in a match, preview in Customize)
    emote("emote_wave", "Wave", Rarity::Common, EmoteKind::Wave);
    emote("emote_sit", "Sit Down", Rarity::Rare, EmoteKind::Sit, 2800);
    emote("emote_dance", "Victory Dance", Rarity::Epic, EmoteKind::Dance,
          7500);
}

void SeedInventory(Lobby& lobby) {
    auto& inv = lobby.inventory();
    for (const char* id : {"head_tactical_mich", "head_cap", "torso_assault",
                           "torso_jacket", "legs_cargo", "feet_boots",
                           "backpack_3", "weapon_m416", "emote_wave"})
        inv.add(id);
    inv.grant("bp", 12500);
    inv.grant("gcoin", 450);
    lobby.profile().name = "PLAYER";
    lobby.profile().level = 42;
    lobby.profile().xp = 640;
    // Wear the starter outfit so the showcase/match mannequin and
    // preset 1 start dressed; emote_wave is the T-key emote.
    for (const char* id : {"head_tactical_mich", "torso_assault",
                           "legs_cargo", "feet_boots", "backpack_3",
                           "weapon_m416", "emote_wave"})
        for (const auto& item : inv.all())
            if (item.defId == id) { inv.equip(item.uid); break; }
    lobby.savePreset(0, "Starter");
    lobby.refreshShowcaseModels();
}

engine::lobby::LobbySettings ToLobbySettings(const Settings& s) {
    engine::lobby::LobbySettings out;
    out.mouseSensitivity = s.mouseSensitivity;
    out.invertX = s.invertX;
    out.invertY = s.invertY;
    out.fov = s.fov;
    out.masterVolume = s.masterVolume;
    out.musicVolume = s.musicVolume;
    out.sfxVolume = s.sfxVolume;
    out.weaponsVolume = s.weaponsVolume;
    out.uiVolume = s.uiVolume;
    out.fullscreen = s.fullscreen;
    out.vsync = s.vsync;
    out.quality = s.quality;
    out.graphics = s.graphics;
    return out;
}
Settings FromLobbySettings(const engine::lobby::LobbySettings& s) {
    Settings out;
    out.mouseSensitivity = s.mouseSensitivity;
    out.invertX = s.invertX;
    out.invertY = s.invertY;
    out.fov = s.fov;
    out.masterVolume = s.masterVolume;
    out.musicVolume = s.musicVolume;
    out.sfxVolume = s.sfxVolume;
    out.weaponsVolume = s.weaponsVolume;
    out.uiVolume = s.uiVolume;
    out.fullscreen = s.fullscreen;
    out.vsync = s.vsync;
    out.quality = s.quality;
    out.graphics = s.graphics;
    out.ClampAll();
    return out;
}

// Replace procedural effects with CoD4 LoadedSound assets when zones
// are present. Discovery is substring-based because retail sound
// names are paths/aliases; every slot logs loaded or skipped+why.
void LoadCodSounds(audio::AudioEngine& audio) {
    struct Slot { audio::SoundId id; const char* label;
                  const char* needles[4]; };
    const Slot slots[] = {
        {audio::SoundId::GunshotAR, "AR gunshot", {"m4_fire", "m4a1", "ak47_fire", "weap_m4"}},
        {audio::SoundId::GunshotSMG, "SMG gunshot", {"mp5_fire", "p90_fire", "uzi_fire", "weap_mp5"}},
        {audio::SoundId::GunshotSniper, "sniper gunshot", {"m40a3", "dragunov", "barrett", "remington700"}},
        {audio::SoundId::GunshotShotgun, "shotgun", {"m1014", "winchester1200", "w1200", "shotgun_fire"}},
        {audio::SoundId::GunshotPistol, "pistol", {"beretta", "usp_fire", "colt1911", "deserteagle"}},
        {audio::SoundId::Reload, "reload", {"reload", nullptr, nullptr, nullptr}},
        {audio::SoundId::Footstep, "footstep", {"footstep", "step_default", nullptr, nullptr}},
        {audio::SoundId::UiClick, "UI click", {"ui_click", "menu_click", nullptr, nullptr}},
    };
    std::vector<assets::ff::Zone> zones;
    std::vector<std::string> paths;
    std::vector<std::filesystem::path> roots;
    std::error_code ec;
    roots.push_back(std::filesystem::current_path(ec));
    roots.push_back(platform::FileSystem::ExeDir());
    const char* names[] = {"common_mp.ff", "localized_common_mp.ff",
        "code_post_gfx_mp.ff", "lobby_assets.ff", "ui_mp.ff"};
    for (auto root : roots) {
        for (int up = 0; up < 5 && !root.empty(); ++up) {
            for (const char* name : names) {
                auto path = root / "zone" / "english" / name;
                std::string s = path.string();
                if (std::find(paths.begin(), paths.end(), s) != paths.end())
                    continue;
                std::ifstream in(path, std::ios::binary | std::ios::ate);
                if (!in) continue;
                std::streamoff size = in.tellg();
                if (size <= 0 || size > 512 * 1024 * 1024) continue;
                platform::FileData file;
                file.bytes.resize((size_t)size);
                in.seekg(0);
                in.read(reinterpret_cast<char*>(file.bytes.data()), size);
                if (!in) continue;
                assets::ff::Zone zone;
                std::string error;
                if (!zone.Open(file, assets::ff::DefaultInflate(), error)) {
                    Log(LogLevel::Warning, "cod sounds: %s skipped: %s",
                        s.c_str(), error.c_str());
                    continue;
                }
                int loadedSounds = 0;
                for (auto& a : zone.Assets())
                    if (a.type == assets::ff::AssetType::LoadedSound)
                        ++loadedSounds;
                Log(LogLevel::Info, "cod sounds: zone %s (%d loadedsounds)",
                    s.c_str(), loadedSounds);
                paths.push_back(s);
                zones.push_back(std::move(zone));
            }
            if (root == root.parent_path()) break;
            root = root.parent_path();
        }
    }
    if (zones.empty()) {
        Log(LogLevel::Warning,
            "cod sounds: no CoD4 zones found; procedural sounds kept");
        return;
    }
    for (const Slot& slot : slots) {
        bool done = false;
        std::string report;
        for (const char* needle : slot.needles) {
            if (!needle || done) continue;
            for (size_t zi = 0; zi < zones.size() && !done; ++zi) {
                std::string error;
                auto sound = assets::FindLoadedSound(
                    zones[zi], needle, error, &report);
                if (!sound) continue;
                audio::SoundBuffer buffer;
                buffer.samples = sound->samples;
                buffer.sampleRate = sound->sampleRate;
                if (audio.SetSoundBuffer(slot.id, std::move(buffer))) {
                    Log(LogLevel::Info,
                        "cod sounds: %s <- '%s' from %s (%zu samples @ %d Hz, fmt %d)",
                        slot.label, sound->name.c_str(), paths[zi].c_str(),
                        sound->samples.size(), sound->sampleRate,
                        sound->format);
                    done = true;
                }
            }
        }
        if (!done)
            Log(LogLevel::Warning,
                "cod sounds: %s skipped (no matching loadedsound%s); procedural kept",
                slot.label, report.empty() ? "" : ("; " + report).c_str());
    }
}

} // namespace

// Virtual UI space the lobby tree is authored in; quads and pointer
// coordinates are scaled between this and the real window size.
constexpr float kVirtualW = 1920.0f;
constexpr float kVirtualH = 1080.0f;

// App state machine: Lobby (showcase/menus) <-> InMap (first-person
// map scene). PLAY -> simulated matchmaking -> Loading -> EnterMap;
// ESC in-map -> ExitMap -> lobby showcase. Map load failure returns
// to the lobby with the reason on the matchmaking status line.
enum class AppState { Lobby, InMap };

struct LobbyApp::Impl {
    LobbyAppDesc desc;
    bool quit = false;
    AppState state = AppState::Lobby;
    MapSession mapSession;
    std::string mapPath = kDefaultMapPath; // config game.map
    float mapFovDeg = 75.0f;               // settings.fov
    float mouseSensitivityDeg = 0.11f;     // settings.mouseSensitivity
    Settings settings;                     // persisted via Config
    // Localization/accessibility master (ui.language, a11y.*,
    // bind.* in Config). mapSession mirrors it via
    // ApplyAccessibility; the lobby tree is re-localized from
    // a11y.loc after every buildUi(), the post matrix + palette
    // read a11y.settings, and the remap screen edits a11y.remap
    // and re-applies it to platform::Input.
    A11yHost a11y;
    bool showA11yPanel = false;  // accessibility overlay (Settings)
    bool showRemapPanel = false; // remap overlay (from a11y panel)
    bool a11yOverlayDirty = true;
    FrameStatsTracker frameStats;          // F4 overlay (visible
                                           // seeded from settings)
    font::TextRenderer text;               // SDF UI/HUD text (ui/font.h)
    bool textTried = false;
    // Load fonts once (./fonts drop-in, else system Latin + Arabic
    // fallback), prebake the atlas, and give ui layout real text
    // measurement. No font found = 5x7 bitmap fallback, logged.
    void EnsureText() {
        if (textTried) return;
        textTried = true;
        std::string log;
        const int loaded = text.fonts.LoadSystemFonts(&log);
        if (loaded > 0) {
            text.PrebakeCommon();
            font::TextRenderer* renderer = &text;
            engine::ui::setTextMeasurer(
                [renderer](const std::string& s, float size) {
                    return renderer->MeasureWidth(s, size);
                });
            Log(LogLevel::Info,
                "text: SDF font rendering on (%d fonts, atlas %dx%d, "
                "%zu glyphs prebaked)",
                loaded, text.atlas.width(), text.atlas.height(),
                text.atlas.glyphCount());
        } else {
            Log(LogLevel::Info,
                "text: no TTF font found, 5x7 bitmap fallback "
                "(drop a .ttf in fonts/ for real text)");
        }
        if (!log.empty())
            Log(LogLevel::Info, "%s", log.c_str());
    }
    audio::AudioEngine audio;              // synth bank + WASAPI/silent
    std::string profilePath = kDefaultProfilePath;
    bool pendingFullscreen = false;        // settings toggled fullscreen
    bool wantFullscreen = false;
    // Simulated matchmaking clock (placeholder until net layer):
    // Searching -> Found after kSearchSeconds, Loading -> map load.
    double searchElapsed = -1.0;
    double loadingElapsed = -1.0;
    // LAN multiplayer (config net.mode off|host|join) + terrain
    // large-map mode (config game.terrain). Host = authoritative
    // server + local player; join = client to net.host:net.port.
    std::string netMode = "off";
    std::string netHost = "127.0.0.1";
    int netPort = net::kDefaultPort;
    std::string netName = "PLAYER";
    int netMaxPlayers = 16;
    bool terrainEnabled = false;
    // Config game.mapPreset (erangel/miramar/sanhok/vikendi or
    // snow/desert aliases; "" = legacy game.terrain behaviour),
    // game.terrainBiome for the legacy island, and
    // game.terrainSeed as seed-box text (number/hex/word;
    // "" = preset seed). Seeds PLAY defaults too.
    std::string mapPresetId;
    game::BiomeKind terrainBiome = game::BiomeKind::Temperate;
    uint32_t terrainSeed = 0; // override, 0 = preset seed
    std::string terrainSeedText;
    float terrainSize = 800.0f;
    int buildingTowns = -1; // config game.buildings (-1 auto, 0 off)
    bool roadsEnabled = true; // config game.roads
    int boatCount = 4;        // config game.boats
    // PLAY selection captured at matchmaking start; applied to
    // the MatchConfig in EnterMap (custom/training/solo-duo-squad
    // all change bots/zone/loot/terrain/time). Base values are
    // the config defaults each application starts from.
    engine::lobby::PlaySelection pendingSelection;
    bool hasPendingSelection = false;
    // Story campaign: START MISSION captured def/difficulty;
    // campaignHosting while the map session runs the mission
    // (ExitMap then pays/abandons instead of BR results).
    game::MissionDef pendingCampaignDef;
    game::Difficulty pendingCampaignDifficulty =
        game::Difficulty::Regular;
    bool hasPendingCampaign = false;
    bool campaignHosting = false;
    // Co-op campaign (config game.coop + net.mode host): START
    // MISSION hosts the shared mission for the LAN party.
    bool coopEnabled = false;
    // Joiner horde shop cursor (arrows/Enter/B -> mode actions).
    int hordeMirrorCursor = 0;
    bool prevMirrorUp = false, prevMirrorDown = false;
    bool prevMirrorConfirm = false, prevMirrorReady = false;
    bool selectionOverridesEnvironment = false;
    std::string loadedMapKey; // terrain/map cache key (GPU too)
    int baseBotCount = 12, baseSquadBotCount = 3, baseLootCount = 30;
    int baseVehicleCount = 4, baseAircraftCount = 2;
    bool baseZoneEnabled = true, baseDropEnabled = true;
    bool baseAirdropsEnabled = true;
    game::BotSkill baseBotSkill = game::BotSkill::Regular;
    bool baseDamageNumbers = true;
    game::TrainingConfig baseTraining; // config game.training*
    // Config game.mode (br/tdm/dom/gungame/infection): arcade
    // mode for the startInMap path; PLAY selection overrides.
    game::ModeKind baseMode = game::ModeKind::BattleRoyale;
    game::ModeConfig baseModeConfig;
    // Day/night + weather clock shared by lobby and match: the
    // showcase runs it, PLAY starts the match at lobby time, and
    // leaving the map hands the match clock back to the lobby.
    game::Environment lobbyEnv;
    uint32_t rainVoice = 0, windVoice = 0; // looping weather beds
    bool pendingEditorToggle = false; // F1 in lobby / ESC in editor
    bool pendingPostMatchSkip = false; // ESC during killcam/recap
    // Replay theater (config game.replayDir / game.replayKeep).
    std::string replayDir = "replays";
    int replayKeep = game::kReplayKeepDefault;
    // Data-only mods (config mods.dir / mods.enabled). The lobby
    // owns the ModManager + Mods screen; this snapshot mirrors
    // its content for EnterMap (terrain/authored mod maps) and
    // the loot-catalog weapon overrides.
    std::string modsDir = ne::mods::kDefaultModsDir;
    bool modsEnabled = true;
    std::vector<ne::mods::ModMapDef> modMaps;
    std::string mapPresetText; // raw config game.mapPreset
    bool profileReady = false; // profile loaded/seeded: safe to save
    const ne::mods::ModMapDef* FindModMap(const std::string& id) const {
        for (const ne::mods::ModMapDef& def : modMaps)
            if (def.id == id) return &def;
        return nullptr;
    }
    // Loaded mods as the LAN sees them (host list + joiner
    // yardstick); rebuilt on every mod apply.
    ne::mods::ModSyncList modSync;
    void ApplyModContent(const ne::mods::ModManager& manager) {
        modMaps = manager.content().maps;
        ClearMapCatalogWeaponOverrides();
        std::vector<ModCatalogWeapon> newGuns;
        for (const ne::mods::ModWeaponDef& weapon :
             manager.content().weapons) {
            int catalogId = ne::mods::BaseWeaponCatalogId(weapon.id);
            if (catalogId >= 0)
                SetMapCatalogWeaponOverride(catalogId, &weapon.def);
            else
                newGuns.push_back({weapon.id, weapon.def});
        }
        // New mod guns join the loot pool (catalog ids 5+, load
        // order) with stats-built viewmodels; dropped past the
        // catalog cap / melee / throwable are reported, not silent.
        int registered = SetMapModWeapons(newGuns);
        if (registered < int(newGuns.size()))
            Log(LogLevel::Warning,
                "mods: %d of %zu new weapon(s) registered in the "
                "loot pool (catalog cap / melee / throwable)",
                registered, newGuns.size());
        else if (registered > 0)
            Log(LogLevel::Info,
                "mods: %d new weapon(s) in the loot pool next match",
                registered);
        // Fire-rate validation enforces each catalog gun's real
        // effective RPM, mod guns included.
        std::vector<float> rpms;
        for (int id = 0; id < MapWeaponCatalogCount(); ++id)
            rpms.push_back(
                game::EffectiveRpm(MapCatalogWeaponDef(id)));
        net::SetCatalogWeaponRpms(std::move(rpms));
        // Modded-LAN sync: host advertises this list, joiner
        // compares the host's against it and warns on mismatch.
        std::vector<std::string> syncWarnings;
        modSync = ne::mods::BuildModSyncList(manager, &syncWarnings);
        for (const std::string& warning : syncWarnings)
            Log(LogLevel::Warning, "mods: %s", warning.c_str());
        netServer.SetModSyncList(modSync);
        netClient.SetLocalMods(modSync);
        Log(LogLevel::Info, "mods: %s",
            manager.StatusLine().c_str());
        for (const std::string& note : manager.content().overrides)
            Log(LogLevel::Info, "mods: %s", note.c_str());
        for (const ne::mods::ModInfo& mod : manager.mods())
            if (!mod.Loaded() &&
                mod.status != ne::mods::ModStatus::Disabled)
                Log(LogLevel::Warning, "mods: %s [%s] %s",
                    mod.manifest.id.c_str(),
                    ne::mods::ModStatusName(mod.status),
                    mod.FirstProblem().c_str());
    }
    bool forceMapFile = false; // theater replay was on a .map
    net::NetServer netServer;
    net::NetClient netClient;
    // LAN discovery + anti-cheat validation config (net.* keys).
    net::DiscoveryConfig discoveryCfg;
    net::ValidationConfig validationCfg;
    std::string netServerName; // config net.serverName, may be empty
    net::LanAnnouncer announcer;   // host: answers + announces
    net::ServerBrowser browser;    // lobby: LAN server list
    std::string browserSignature;  // last pushed list (change detect)
    bool netJoinStarted = false; // connect kicked off in matchmaking
    bool netFailLogged = false;
    // Protocol v4: map the joined server told us to load. While
    // set (join mode), it overrides the PLAY/config selection in
    // ActiveTerrainPreset/EffectiveMapPath, so EnterMap loads the
    // server's map and a mid-match rotation auto-reloads.
    net::MapInfo serverMap;
    bool hasServerMap = false;
    static constexpr double kSearchSeconds = 4.0;
    static constexpr double kLoadingSeconds = 1.5;

    // Settings screen changed a value: persist + apply live.
    // Fullscreen is deferred to the frame loop (window lives
    // there); the frame loop also pushes graphics quality + VSync
    // into the renderer/device whenever they differ, so preset,
    // shadow/SSAO/bloom/motion-blur/resolution-scale and FOV all
    // apply without a restart. Only MSAA waits for next launch.
    void ApplySettings(const engine::lobby::LobbySettings& changed,
                       Config& config) {
        const bool fsChanged = changed.fullscreen != settings.fullscreen;
        settings = FromLobbySettings(changed);
        settings.Store(config);
        mapFovDeg = settings.fov;
        mouseSensitivityDeg = settings.mouseSensitivity;
        mapSession.fovYDeg = settings.fov;
        mapSession.mouseSensitivityDeg = settings.mouseSensitivity;
        mapSession.invertMouseX = settings.invertX;
        mapSession.invertMouseY = settings.invertY;
        audio.SetVolumes(settings.masterVolume, settings.musicVolume,
                         settings.sfxVolume, settings.weaponsVolume,
                         settings.uiVolume);
        frameStats.visible = settings.graphics.showFrameStats;
        if (fsChanged) {
            wantFullscreen = settings.fullscreen;
            pendingFullscreen = true;
        }
        const auto& g = settings.graphics;
        Log(LogLevel::Info,
            "settings: sens %.2f fov %.0f vol %.0f%% quality %s "
            "shadow %s ssao %s bloom %d mb %d res %.0f%% fs %d",
            (double)settings.mouseSensitivity, (double)settings.fov,
            (double)settings.masterVolume * 100.0,
            settings.QualityName(), ShadowQualityName(g.shadowQuality),
            SsaoName(g.ssao), g.bloom ? 1 : 0, g.motionBlur ? 1 : 0,
            (double)g.resolutionScale * 100.0,
            settings.fullscreen ? 1 : 0);
    }
    // Rain/wind loop volumes follow the environment state.
    // scale < 1 in the lobby (weather heard through the walls).
    void UpdateWeatherAudio(float rain01, float windSpeed,
                            float scale) {
        const float rainVol =
            rain01 * 0.55f * settings.sfxVolume * scale;
        if (rainVol > 0.01f) {
            if (!audio.VoicePlaying(rainVoice))
                rainVoice = audio.PlayLoop(audio::SoundId::RainLoop,
                                           audio::Bus::Ambience,
                                           rainVol);
            else
                audio.SetVoiceVolume(rainVoice, rainVol);
        } else if (rainVoice) {
            audio.StopVoice(rainVoice);
            rainVoice = 0;
        }
        const float wind01 =
            Clamp((windSpeed - 1.5f) / 11.0f, 0.0f, 1.0f);
        const float windVol =
            wind01 * 0.60f * settings.sfxVolume * scale;
        if (windVol > 0.01f) {
            if (!audio.VoicePlaying(windVoice))
                windVoice = audio.PlayLoop(audio::SoundId::WindLoop,
                                           audio::Bus::Ambience,
                                           windVol);
            else
                audio.SetVoiceVolume(windVoice, windVol);
        } else if (windVoice) {
            audio.StopVoice(windVoice);
            windVoice = 0;
        }
    }
    void SaveProfileNow(const Lobby& lobby) {
        if (!SaveProfile(profilePath, lobby))
            Log(LogLevel::Warning, "profile: save to %s failed",
                profilePath.c_str());
    }
    // Drain simulation sound cues into the mixer. Listener is the
    // player eye (metres, Z-up); local sounds play non-positional.
    void PlaySoundEvents() {
        auto events = mapSession.DrainSoundEvents();
        if (events.empty()) return;
        // Same batch captions the sound events (localized,
        // direction/distance) for the HUD subtitle lines.
        mapSession.CaptionSoundEvents(events);
        const float yaw = DegToRad(mapSession.CameraYawDeg());
        const float pitch = DegToRad(mapSession.CameraPitchDeg());
        Vec3 forward{std::cos(pitch) * std::cos(yaw),
                     std::cos(pitch) * std::sin(yaw), std::sin(pitch)};
        audio.SetListener(mapSession.CameraEye(), forward, {0, 0, 1},
                          mapSession.player.s.velocity);
        for (const SoundEvent& e : events) {
            using audio::Bus;
            using audio::SoundId;
            switch (e.type) {
                case SoundEventType::Gunshot:
                    // weaponSlot = catalog id; 99 = muffled bot gun.
                    // volume carries suppressor/compensator scale.
                    audio.PlayGunshot(
                        e.local ? MapCatalogGunshotSoundId(e.weaponSlot)
                                : 99,
                                      e.position, e.local, e.volume);
                    break;
                case SoundEventType::Reload:
                    audio.Play(SoundId::Reload, Bus::Weapons, e.position,
                               e.volume, e.pitch, !e.local, 2.0f);
                    break;
                case SoundEventType::DryFire:
                    audio.Play(SoundId::DryFire, Bus::Weapons, e.position,
                               e.volume, e.pitch, false, 2.0f);
                    break;
                case SoundEventType::WeaponSwitch:
                    audio.Play(SoundId::WeaponSwitch, Bus::Weapons,
                               e.position, e.volume, e.pitch, false, 1.5f);
                    break;
                case SoundEventType::Hitmarker:
                    audio.Play(SoundId::Hitmarker, Bus::Ui, e.position,
                               e.volume, e.pitch, false, 3.0f);
                    break;
                case SoundEventType::Hurt:
                    audio.Play(SoundId::Hurt, Bus::Sfx, e.position,
                               e.volume, e.pitch, false, 3.0f);
                    break;
                case SoundEventType::Footstep:
                    audio.Play(SoundId::Footstep, Bus::Sfx, e.position,
                               e.volume * 0.8f, e.pitch, false, 0.5f);
                    break;
                case SoundEventType::BotFootstep:
                    audio.Play(SoundId::Footstep, Bus::Sfx, e.position,
                               e.volume, e.pitch, true, 0.5f);
                    break;
                case SoundEventType::ZoneWarning:
                    audio.Play(SoundId::ZoneWarning, Bus::Ui, e.position,
                               e.volume, e.pitch, false, 4.0f);
                    audio.Duck(Bus::Music, 0.35f, 1.2f);
                    break;
                case SoundEventType::Pickup:
                    audio.Play(SoundId::Pickup, Bus::Ui, e.position,
                               e.volume, e.pitch, false, 2.0f);
                    break;
                case SoundEventType::Death:
                    audio.Play(SoundId::Hurt, Bus::Sfx, e.position,
                               e.volume, 0.7f, !e.local, 2.5f);
                    break;
                case SoundEventType::VehicleEnter:
                case SoundEventType::VehicleExit:
                    audio.Play(SoundId::UiClick, Bus::Sfx, e.position,
                               0.9f, 0.6f, false, 1.5f);
                    break;
                case SoundEventType::VehicleCrash:
                    audio.Play(SoundId::Hurt, Bus::Sfx, e.position,
                               e.volume, 0.45f, !e.local, 3.0f);
                    break;
                case SoundEventType::PlaneJump:
                    audio.Play(SoundId::ZoneWarning, Bus::Sfx,
                               e.position, 0.7f, 1.4f, false, 2.0f);
                    break;
                case SoundEventType::ChuteDeploy:
                    audio.Play(SoundId::Pickup, Bus::Sfx, e.position,
                               1.0f, 0.7f, false, 2.0f);
                    break;
                case SoundEventType::Landing:
                    audio.Play(SoundId::Footstep, Bus::Sfx, e.position,
                               1.0f, 0.6f, false, 1.5f);
                    break;
                case SoundEventType::Explosion:
                    // Thunder rumble pitched down = frag blast.
                    audio.Play(SoundId::Thunder, Bus::Sfx, e.position,
                               e.volume, 0.55f, true, 6.0f);
                    audio.Duck(Bus::Music, 0.4f, 0.8f);
                    break;
                case SoundEventType::FlashPop:
                    audio.Play(SoundId::DryFire, Bus::Sfx, e.position,
                               e.volume, 2.2f, true, 5.0f);
                    break;
                case SoundEventType::SmokePop:
                    audio.Play(SoundId::Pickup, Bus::Sfx, e.position,
                               e.volume * 0.8f, 0.55f, true, 3.0f);
                    break;
                case SoundEventType::FireIgnite:
                    audio.Play(SoundId::Hurt, Bus::Sfx, e.position,
                               e.volume, 0.5f, true, 4.0f);
                    break;
                case SoundEventType::ThrowItem:
                    audio.Play(SoundId::WeaponSwitch, Bus::Weapons,
                               e.position, e.volume * 0.7f,
                               e.pitch, false, 1.5f);
                    break;
                case SoundEventType::Bounce:
                    audio.Play(SoundId::UiClick, Bus::Sfx, e.position,
                               e.volume, e.pitch, true, 2.0f);
                    break;
                case SoundEventType::VehicleFire:
                    audio.Play(SoundId::Hurt, Bus::Sfx, e.position,
                               e.volume, 0.42f, !e.local, 4.0f);
                    break;
                case SoundEventType::RepairUse:
                case SoundEventType::HealUse:
                case SoundEventType::DrinkUse:
                    audio.Play(SoundId::Pickup, Bus::Ui, e.position,
                               e.volume, e.pitch, false, 2.0f);
                    break;
                case SoundEventType::Ping:
                    audio.Play(SoundId::Pickup, Bus::Ui, e.position,
                               e.volume, 1.5f, !e.local, 3.0f);
                    break;
                case SoundEventType::Downed:
                    audio.Play(SoundId::Hurt, Bus::Sfx, e.position,
                               e.volume, 0.6f, !e.local, 3.5f);
                    break;
                case SoundEventType::Revive:
                    audio.Play(SoundId::Pickup, Bus::Ui, e.position,
                               e.volume, 1.2f, !e.local, 3.0f);
                    break;
                case SoundEventType::Airdrop:
                    audio.Play(SoundId::ZoneWarning, Bus::Sfx,
                               e.position, e.volume, e.pitch, !e.local,
                               3.0f);
                    break;
                case SoundEventType::Thunder:
                    audio.Play(SoundId::Thunder, Bus::Ambience,
                               e.position, e.volume, e.pitch, false,
                               4.0f);
                    audio.Duck(Bus::Music, 0.5f, 1.6f);
                    break;
            }
        }
    }

    void OnStartMatchmaking() {
        searchElapsed = 0.0; loadingElapsed = -1.0;
        netFailLogged = false;
        if (netMode == "join" && !netJoinStarted) {
            // Real matchmaking for join: connect now, PLAY waits
            // for the handshake instead of the simulated clock.
            std::string error;
            netClient.SetLocalMods(modSync);
            if (netClient.Connect(netHost, (uint16_t)netPort, netName,
                                  error)) {
                netJoinStarted = true;
                // Joiner rounds into replicated bots go to the
                // host, which owns the real bot bodies.
                mapSession.onRemoteBotHit =
                    [this](uint32_t botId, float damage,
                           bool headshot, uint16_t weaponId) {
                        netClient.SendBotHit(botId, damage,
                                             headshot, weaponId);
                    };
                Log(LogLevel::Info, "net: joining %s:%d as %s...",
                    netHost.c_str(), netPort, netName.c_str());
            } else {
                Log(LogLevel::Error, "net: join failed: %s",
                    error.c_str());
            }
        }
    }
    void OnCancelMatchmaking() {
        searchElapsed = -1.0;
        if (netJoinStarted) {
            netClient.Disconnect();
            netJoinStarted = false;
        }
    }
    void OnMatchReady() { loadingElapsed = 0.0; searchElapsed = -1.0; }

    // Terrain preset for the pending PLAY selection, else the
    // config terrain settings. PLAY map cards are real: BR
    // modes build the selected catalog island (Erangel
    // temperate / Miramar desert / Sanhok jungle / Vikendi
    // snow) with the seed-box seed; Custom uses its terrain
    // cycle (which the cards keep in sync); Training and the
    // arcade modes stay on the authored .map (range / small
    // respawn maps). No selection (startInMap / F1 editor):
    // config game.mapPreset wins, else legacy game.terrain.
    // Authored map file to load: the server's (join mode) or the
    // configured game.map. A bare server name means
    // map_source/<name>.map; ".." is refused (server-supplied).
    std::string EffectiveMapPath() const {
        if (netMode == "join" && hasServerMap &&
            !serverMap.terrain &&
            serverMap.name.find("..") == std::string::npos) {
            const std::string& n = serverMap.name;
            if (n.find('/') != std::string::npos ||
                n.find('\\') != std::string::npos ||
                (n.size() > 4 &&
                 n.compare(n.size() - 4, 4, ".map") == 0))
                return n;
            return "map_source/" + n + ".map";
        }
        // Authored mod map selected on the PLAY cards (or named
        // by game.mapPreset): its .map lives in the mod folder,
        // already sandbox-checked inside it at scan time.
        const std::string wantedId =
            hasPendingSelection ? pendingSelection.mapId : mapPresetId;
        if (const ne::mods::ModMapDef* def = FindModMap(wantedId))
            if (def->authored) return def->resolvedMapPath;
        return mapPath;
    }
    // Terrain island for a mod .mapdef (biome shape defaults
    // mirror the legacy game.terrain branch below).
    game::TerrainPreset ModTerrainPreset(
        const ne::mods::ModMapDef& def,
        uint32_t seedOverride) const {
        game::TerrainPreset preset;
        preset.enabled = !def.authored;
        preset.mapId = def.id;
        preset.biome = def.biome;
        preset.seed = seedOverride ? seedOverride : def.seed;
        preset.sizeMeters = def.sizeMeters;
        preset.buildingTowns = def.towns;
        if (def.biome == game::BiomeKind::Snow) {
            preset.maxHeight = 84.0f;
            preset.noiseFeatures = 4.6f;
            preset.ridgeMix = 0.48f;
            preset.elevationPower = 1.8f;
        } else if (def.biome == game::BiomeKind::Desert) {
            preset.maxHeight = 72.0f;
            preset.noiseFeatures = 4.2f;
            preset.octaves = 4;
            preset.ridgeMix = 0.22f;
            preset.elevationPower = 1.45f;
            preset.duneAmplitude = 3.2f;
            preset.duneWavelength = 52.0f;
        }
        return preset;
    }
    game::TerrainPreset ActiveTerrainPreset() const {
        if (forceMapFile) return game::TerrainPreset{};
        if (netMode == "join" && hasServerMap) {
            if (!serverMap.terrain) return game::TerrainPreset{};
            // Catalog island at the server's effective seed; an
            // unknown terrain name builds a custom island from
            // the biome/seed/size the server sent.
            game::TerrainPreset preset =
                game::TerrainPresetForMapId(serverMap.name,
                                            serverMap.terrainSeed);
            if (!preset.enabled) {
                preset.enabled = true;
                preset.mapId = serverMap.name;
                preset.biome =
                    game::BiomeKind(serverMap.biome <= 2
                                        ? serverMap.biome
                                        : 0);
                preset.seed = serverMap.terrainSeed
                                  ? serverMap.terrainSeed
                                  : 1337;
                if (serverMap.sizeMeters > 0)
                    preset.sizeMeters = serverMap.sizeMeters;
            }
            return preset;
        }
        using engine::lobby::PlayMode;
        if (hasPendingSelection) {
            const auto& sel = pendingSelection;
            if (sel.mode == PlayMode::Custom)
                return game::TerrainPresetFor(
                    sel.custom.mapTerrain,
                    sel.custom.terrainSeed ? sel.custom.terrainSeed
                                           : sel.terrainSeed);
            if (sel.mode == PlayMode::Training ||
                engine::lobby::isArcadePlayMode(sel.mode))
                return game::TerrainPreset{}; // authored .map
            if (const ne::mods::ModMapDef* def = FindModMap(sel.mapId))
                return ModTerrainPreset(*def, sel.terrainSeed);
            return game::TerrainPresetForMapId(sel.mapId,
                                               sel.terrainSeed);
        }
        if (!mapPresetId.empty()) {
            if (const ne::mods::ModMapDef* def =
                    FindModMap(mapPresetId))
                return ModTerrainPreset(*def, terrainSeed);
            return game::TerrainPresetForMapId(mapPresetId,
                                               terrainSeed);
        }
        game::TerrainPreset preset;
        preset.enabled = terrainEnabled;
        preset.biome = terrainBiome;
        preset.seed = terrainSeed ? terrainSeed : 1337;
        preset.sizeMeters = terrainSize;
        preset.buildingTowns = buildingTowns;
        // Biome shape for the legacy island (snow/desert via
        // game.terrainBiome without naming a catalog map).
        if (terrainBiome == game::BiomeKind::Snow) {
            preset.maxHeight = 84.0f;
            preset.noiseFeatures = 4.6f;
            preset.ridgeMix = 0.48f;
            preset.elevationPower = 1.8f;
        } else if (terrainBiome == game::BiomeKind::Desert) {
            preset.maxHeight = 72.0f;
            preset.noiseFeatures = 4.2f;
            preset.octaves = 4;
            preset.ridgeMix = 0.22f;
            preset.elevationPower = 1.45f;
            preset.duneAmplitude = 3.2f;
            preset.duneWavelength = 52.0f;
        }
        return preset;
    }
    std::string ActiveMapKey() const {
        game::TerrainPreset preset = ActiveTerrainPreset();
        return preset.enabled ? preset.Key()
                              : "map:" + EffectiveMapPath();
    }

    // Translate the PLAY selection into MatchConfig. Starts from
    // the config base every time so a custom match cannot leak
    // its bot count / zone speed into the next squad match.
    void ApplyPendingSelection() {
        using engine::lobby::PlayMode;
        auto& match = mapSession.match;
        match.botCount = baseBotCount;
        match.squadBotCount =
            netMode != "off" ? 0 : baseSquadBotCount;
        match.zoneEnabled = baseZoneEnabled;
        match.zoneWaitSec = 25.0f;
        match.zoneShrinkSec = 35.0f;
        match.lootCount = baseLootCount;
        match.vehicleCount = baseVehicleCount;
        match.aircraftCount = baseAircraftCount;
        match.dropEnabled = baseDropEnabled;
        match.airdropsEnabled = baseAirdropsEnabled;
        match.botSkill = baseBotSkill;
        match.damageNumbers = baseDamageNumbers;
        match.training = baseTraining;
        match.mode = baseMode;
        match.modeConfig = baseModeConfig;
        selectionOverridesEnvironment = false;
        if (!hasPendingSelection) {
            // Config-driven arcade mode (game.mode + startInMap):
            // same overrides as PLAY TDM/Dom/Gun Game/Infection.
            if (game::IsArcadeMode(match.mode)) {
                match.zoneEnabled = false;
                match.lootCount = 0;
                match.vehicleCount = 0;
                match.aircraftCount = 0;
                match.dropEnabled = false;
                match.airdropsEnabled = false;
                match.training.enabled = false;
                Log(LogLevel::Info, "mode: %s (config game.mode)",
                    match.modeConfig.Summary(match.mode).c_str());
            }
            if (game::IsHordeMode(match.mode)) {
                match.botCount = 0; // waves spawn in-mission
                match.squadBotCount = 0;
                match.zoneEnabled = false;
                match.lootCount = 0;
                match.vehicleCount = 0;
                match.aircraftCount = 0;
                match.dropEnabled = false;
                match.airdropsEnabled = false;
                match.training.enabled = false;
                Log(LogLevel::Info,
                    "horde: endless waves (config game.mode)");
            }
            // Config-driven range (game.training + startInMap):
            // same overrides as PLAY Training.
            if (match.training.enabled) {
                match.botCount = 0;
                match.squadBotCount = 0;
                match.zoneEnabled = false;
                match.vehicleCount = 0;
                match.aircraftCount = 0;
                match.dropEnabled = false;
                match.airdropsEnabled = false;
            }
            return;
        }
        const auto& sel = pendingSelection;
        switch (sel.mode) {
            case PlayMode::Solo:
                match.squadBotCount = 0;
                break;
            case PlayMode::Duo:
                if (netMode == "off") match.squadBotCount = 1;
                break;
            case PlayMode::Squad:
                if (netMode == "off")
                    match.squadBotCount = baseSquadBotCount;
                break;
            case PlayMode::Training:
                // Firing range: targets only, no zone/bots/drop.
                match.botCount = 0;
                match.squadBotCount = 0;
                match.zoneEnabled = false;
                match.lootCount = 9; // guns to try on the range
                match.vehicleCount = 0;
                match.aircraftCount = 0;
                match.dropEnabled = false;
                match.airdropsEnabled = false;
                match.damageNumbers = sel.training.damageNumbers;
                match.training.enabled = true;
                match.training.drill = sel.training.drill;
                match.training.targetCount =
                    sel.training.targetCount;
                break;
            case PlayMode::TeamDeathmatch:
            case PlayMode::Domination:
            case PlayMode::GunGame:
            case PlayMode::Infection: {
                // Arcade: respawns + score limit, no zone/loot/
                // drop/vehicles/airdrops. Roster size comes from
                // the PLAY steppers (modeConfig), bots fill it.
                match.mode = engine::lobby::playModeKind(sel.mode);
                match.modeConfig = sel.arcade;
                match.modeConfig.ClampAll();
                match.zoneEnabled = false;
                match.lootCount = 0;
                match.vehicleCount = 0;
                match.aircraftCount = 0;
                match.dropEnabled = false;
                match.airdropsEnabled = false;
                match.training.enabled = false;
                match.squadBotCount = 0;
                Log(LogLevel::Info, "mode: %s - %s",
                    game::ModeKindName(match.mode),
                    match.modeConfig.Summary(match.mode).c_str());
                break;
            }
            case PlayMode::Horde:
                // Endless waves + shop; bots are wave spawns, the
                // party is solo or LAN humans (join in progress).
                match.mode = game::ModeKind::Horde;
                match.botCount = 0;
                match.squadBotCount = 0;
                match.zoneEnabled = false;
                match.lootCount = 0;
                match.vehicleCount = 0;
                match.aircraftCount = 0;
                match.dropEnabled = false;
                match.airdropsEnabled = false;
                match.training.enabled = false;
                Log(LogLevel::Info, "horde: PLAY Horde selected");
                break;
            case PlayMode::Custom: {
                const auto& custom = sel.custom;
                match.botCount = custom.botCount;
                match.botSkill = custom.botSkill;
                match.zoneEnabled =
                    baseZoneEnabled && custom.ZoneEnabled();
                match.zoneWaitSec = custom.ZoneWaitSec(25.0f);
                match.zoneShrinkSec = custom.ZoneShrinkSec(35.0f);
                match.lootCount =
                    custom.EffectiveLootCount(baseLootCount);
                match.damageNumbers = custom.damageNumbers;
                match.training.enabled = false;
                match.timeOfDay = custom.timeOfDay;
                match.weather = custom.weather;
                selectionOverridesEnvironment = true;
                Log(LogLevel::Info, "custom match: %s",
                    custom.Summary().c_str());
                break;
            }
        }
        // Catalog map loot density (Sanhok rich, Miramar lean).
        if (!engine::lobby::isArcadePlayMode(sel.mode) &&
            sel.mode != PlayMode::Training &&
            sel.mode != PlayMode::Horde) {
            if (const game::MapPreset* preset =
                    game::FindMapPreset(sel.mapId))
                if (!preset->authored)
                    match.lootCount = int(
                        match.lootCount * preset->lootMultiplier +
                        0.5f);
        }
    }

    // Load the .map or build the terrain island. Cached by key:
    // a custom match that changes the map/terrain preset rebuilds
    // (and the GPU scene re-uploads, see the frame loop).
    bool EnsureMapLoaded(std::string& error) {
        const std::string key = ActiveMapKey();
        if (mapSession.loaded() && key == loadedMapKey) return true;
        game::TerrainPreset preset = ActiveTerrainPreset();
        // Clear stale terrain seeds before a rebuild.
        mapSession.match.hasZoneSeed = false;
        mapSession.match.spawnPoints.clear();
        mapSession.match.lootPoints.clear();
        mapSession.match.buildingLootPoints.clear();
        mapSession.match.minimapMarkers.clear();
        mapSession.match.minimapRoadLines.clear();
        mapSession.match.boatSpawns.clear();
        mapSession.match.hasWater = false;
        mapSession.match.mapPresetId = preset.mapId;
        mapSession.match.biomeName =
            preset.enabled
                ? game::BiomeConfigName(preset.biome)
                : "";
        mapSession.match.terrainSeed =
            preset.enabled ? preset.seed : 0;
        if (preset.enabled) {
            // Full preset shape: biome palette/props, noise,
            // dunes, falloff - not just seed/size/height.
            game::TerrainParams tp = game::TerrainParamsForPreset(
                preset.ToMapPreset());
            game::TerrainMapOptions opts;
            opts.buildings.townCount = preset.buildingTowns;
            opts.buildings.enabled = preset.buildingTowns != 0;
            opts.roads.enabled = roadsEnabled;
            opts.boatCount = boatCount;
            game::TerrainMap tm = game::BuildTerrainMap(tp, {}, opts);
            if (!tm.valid()) {
                error = "terrain generation failed";
                return false;
            }
            mapSession.match.hasZoneSeed = true;
            mapSession.match.zoneCenter = tm.zone.center;
            mapSession.match.zoneRadius = tm.zone.radius;
            mapSession.match.spawnPoints = tm.spawnPoints;
            mapSession.match.lootPoints = tm.lootPoints;
            mapSession.match.buildingLootPoints =
                tm.buildingLootPoints;
            mapSession.match.minimapMarkers = tm.minimapMarkers;
            mapSession.match.minimapRoadLines = tm.roads.minimapLines;
            mapSession.match.boatSpawns = tm.boatSpawns;
            mapSession.match.hasWater = true;
            mapSession.match.waterLevel = tm.terrain->waterLevel();
            mapSession.match.boatCount = boatCount;
            mapSession.map = game::ToLoadedMap(tm);
            Log(LogLevel::Info,
                "terrain: %s (%s) seed %u island %.0f m, "
                "zone r=%.0f, %zu spawns, "
                "%zu loot points (%zu indoor), %zu props, "
                "%zu towns, %zu buildings, %zu roads (%zu bridges), "
                "%zu boats",
                preset.mapId.empty() ? "custom"
                                     : preset.mapId.c_str(),
                game::BiomeConfigName(preset.biome), preset.seed,
                (double)preset.sizeMeters, (double)tm.zone.radius,
                tm.spawnPoints.size(), tm.lootPoints.size(),
                tm.buildingLootPoints.size(), tm.props.size(),
                tm.buildings.towns.size(),
                tm.buildings.buildings.size(), tm.roads.edges.size(),
                tm.roads.bridges.size(), tm.boatSpawns.size());
            if (mapSession.loaded()) loadedMapKey = key;
            return mapSession.loaded();
        }
        if (!LoadMapFile(EffectiveMapPath(), mapSession.map, error))
            return false;
        loadedMapKey = key;
        return true;
    }

    // Display name of the map a host is running (browser list).
    std::string MapDisplayName() const {
        const game::TerrainPreset preset = ActiveTerrainPreset();
        if (preset.enabled) {
            const game::MapPreset* catalog =
                game::FindMapPreset(preset.mapId);
            std::string name = catalog ? catalog->name
                                       : "Island (terrain)";
            name += " (" +
                    std::string(game::BiomeName(preset.biome)) +
                    " seed " + std::to_string(preset.seed) + ")";
            return name;
        }
        std::string base = EffectiveMapPath();
        size_t slash = base.find_last_of("/\\");
        if (slash != std::string::npos) base = base.substr(slash + 1);
        size_t dot = base.find_last_of('.');
        if (dot != std::string::npos) base = base.substr(0, dot);
        return base.empty() ? "mp_lobby" : base;
    }
    std::string ServerDisplayName() const {
        return netServerName.empty() ? netName + "'s game"
                                     : netServerName;
    }
    net::ServerInfo AnnouncerInfo() const {
        net::ServerInfo info;
        info.name = ServerDisplayName();
        info.map = MapDisplayName();
        info.mode = campaignHosting && coopEnabled
                        ? "Co-op Campaign"
                    : mapSession.HordeActive()
                        ? "Horde"
                    : hasPendingSelection
                        ? engine::lobby::playModeName(
                              pendingSelection.mode)
                        : "LAN";
        info.address = {0, uint16_t(netServer.Port())};
        info.players = netServer.PlayerCount();
        info.maxPlayers = netMaxPlayers;
        info.protocolVersion = net::kProtocolVersion;
        info.modCount = int(modSync.size());
        info.modChecksum = modSync.Fingerprint();
        return info;
    }
    void StartAnnouncer() {
        if (!discoveryCfg.enabled || !discoveryCfg.announce) return;
        std::string error;
        if (!announcer.Start(discoveryCfg, AnnouncerInfo(), error))
            Log(LogLevel::Warning,
                "net: LAN announcer not started (%s); hosting "
                "continues, friends join by IP",
                error.c_str());
    }
    // Lobby server browser: start on demand, tick while in the
    // lobby, push the list into the Lobby when it changes.
    void EnsureBrowser() {
        if (browser.IsRunning() || !discoveryCfg.enabled) return;
        std::string error;
        if (!browser.Start(discoveryCfg, error))
            Log(LogLevel::Warning, "net: server browser failed: %s",
                error.c_str());
    }
    void PushBrowserEntries(Lobby& lobby) {
        std::vector<engine::lobby::ServerBrowserEntry> entries;
        std::string signature;
        for (const net::ServerInfo& info : browser.Servers()) {
            engine::lobby::ServerBrowserEntry entry;
            entry.name = info.name;
            entry.map = info.map;
            entry.mode = info.mode;
            entry.host = info.HostString();
            entry.port = info.address.port;
            entry.players = info.players;
            entry.maxPlayers = info.maxPlayers;
            entry.pingMs =
                info.pingMs < 0.0f ? -1 : int(info.pingMs + 0.5f);
            entry.compatible = info.compatible;
            entry.password = info.password;
            entry.modCount = info.modCount;
            entry.modChecksum = info.modChecksum;
            entry.modMismatch =
                info.modCount >= 0 &&
                info.modChecksum != modSync.Fingerprint();
            signature += entry.addressText() + "|" + entry.name + "|" +
                         entry.map + "|" +
                         std::to_string(entry.players) + "|" +
                         std::to_string(entry.pingMs) + "|" +
                         std::to_string(entry.modCount) + "|" +
                         entry.modChecksum + ";";
            entries.push_back(std::move(entry));
        }
        if (signature == browserSignature) return;
        browserSignature = signature;
        std::string status;
        if (!discoveryCfg.enabled)
            status = "LAN discovery is off (net.discovery 0)";
        else if (entries.empty())
            status = "Searching LAN... no servers yet";
        else
            status = std::to_string(entries.size()) +
                     " server(s) on the LAN";
        lobby.setServerEntries(std::move(entries), status);
    }
    void TickBrowser(Lobby& lobby, float dt) {
        if (!browser.IsRunning()) return;
        browser.Tick(dt);
        PushBrowserEntries(lobby);
    }
    void JoinFromBrowser(const engine::lobby::ServerBrowserEntry& entry,
                         Lobby& lobby) {
        netMode = "join";
        netHost = entry.host;
        netPort = entry.port;
        mapSession.match.squadBotCount = 0; // LAN humans
        browser.Stop();
        browserSignature.clear();
        Log(LogLevel::Info, "net: joining %s (%s) from server browser",
            entry.name.c_str(), entry.addressText().c_str());
        if (!lobby.pressPlay())
            Log(LogLevel::Warning,
                "net: join queued but PLAY is unavailable");
    }
    void HostFromBrowser(Lobby& lobby) {
        netMode = "host";
        mapSession.match.squadBotCount = 0;
        browser.Stop();
        browserSignature.clear();
        Log(LogLevel::Info,
            "net: hosting from server browser (port %d)", netPort);
        if (!lobby.pressPlay())
            Log(LogLevel::Warning,
                "net: host queued but PLAY is unavailable");
    }

    // Protocol v4 auto-load: record the server's map; in-map,
    // rebuild terrain/.map now (GPU re-uploads via loadedMapKey)
    // and respawn locally. In the lobby it just steers EnterMap.
    void ApplyServerMap(const net::MapInfo& info) {
        serverMap = info;
        hasServerMap = true;
        Log(LogLevel::Info,
            "net: server map gen %u %s%s seed %u%s",
            info.generation, info.name.c_str(),
            info.terrain ? " (terrain)" : "", info.terrainSeed,
            state == AppState::InMap ? " - loading" : "");
        if (state != AppState::InMap) return;
        std::string error;
        if (!EnsureMapLoaded(error)) {
            Log(LogLevel::Error,
                "net: server map %s failed to load: %s "
                "(staying on current map)",
                info.name.c_str(), error.c_str());
            return;
        }
        mapSession.SetRemotePlayers({});
        mapSession.SetRemoteBots({});
        mapSession.Spawn();
        mapSession.match.replayMapName = MapDisplayName();
        mapSession.match.replayMapPath =
            ActiveTerrainPreset().enabled ? ""
                                          : EffectiveMapPath();
    }
    void PollServerMapChanges() {
        net::MapInfo info;
        while (netClient.PollMapChange(info)) ApplyServerMap(info);
    }

    // Start host server / join client once in-map. False = error.
    bool StartNet(std::string& error) {
        if (netMode == "host") {
            if (!netServer.IsRunning()) {
                netServer.SetServerName(ServerDisplayName());
                netServer.SetValidationConfig(validationCfg);
                netServer.SetModSyncList(modSync); // v5 host mods
                // v4: joiners auto-load the host's map/seed.
                {
                    game::TerrainPreset preset =
                        ActiveTerrainPreset();
                    if (preset.enabled)
                        netServer.SetMapInfo(
                            preset.mapId.empty() ? "island"
                                                 : preset.mapId,
                            true, preset.seed,
                            uint8_t(preset.biome),
                            preset.sizeMeters);
                    else
                        netServer.SetMapInfo(mapPath, false, 0);
                }
                std::vector<net::SpawnPoint> spawns;
                for (const Vec3& p : mapSession.match.spawnPoints)
                    spawns.push_back({p, 0.0f});
                if (spawns.empty() && mapSession.map.data)
                    for (const auto& sp : mapSession.map.data->spawns)
                        spawns.push_back({sp.origin, sp.yaw});
                if (!spawns.empty())
                    netServer.SetSpawnPoints(spawns);
                if (!netServer.Start((uint16_t)netPort, netMaxPlayers,
                                     error))
                    return false;
                uint32_t localId = netServer.AddLocalPlayer(netName);
                StartAnnouncer(); // browsers can now find this game
                mapSession.onRemoteHit =
                    [this](uint32_t remoteId, float damage) {
                        netServer.DamagePlayer(remoteId, damage);
                    };
                mapSession.onRemoteBotHit = nullptr; // host owns bots
                Log(LogLevel::Info,
                    "net: hosting on port %d (max %d players), "
                    "local id %u - friends join with "
                    "-set net.mode join -set net.host <your LAN IP>",
                    netPort, netMaxPlayers, localId);
            }
            return true;
        }
        if (netMode == "join") {
            browser.Stop();
            if (!netJoinStarted) { // startInMap path: connect now
                netClient.SetLocalMods(modSync);
                if (!netClient.Connect(netHost, (uint16_t)netPort,
                                       netName, error))
                    return false;
                netJoinStarted = true;
                Log(LogLevel::Info, "net: joining %s:%d as %s...",
                    netHost.c_str(), netPort, netName.c_str());
            }
            return true;
        }
        return true; // off: solo bots
    }

    void StopNet() {
        hasServerMap = false;
        serverMap = net::MapInfo{};
        announcer.Stop();
        if (netServer.IsRunning()) netServer.Stop();
        if (netJoinStarted) {
            netClient.Disconnect();
            netJoinStarted = false;
        }
        mapSession.SetRemotePlayers({});
        mapSession.SetRemoteBots({});
        mapSession.onRemoteHit = nullptr;
        mapSession.onRemoteBotHit = nullptr;
        if (netServer.IsRunning()) netServer.SetBotEntities({});
    }

    void LogNetEventsServer() {
        net::NetEvent ev;
        while (netServer.PollEvent(ev)) {
            Log(LogLevel::Info, "net: %s %s", ev.name.c_str(),
                ev.text.c_str());
            // Co-op / horde party membership follows LAN joins:
            // joiners spawn into the shared mission/run.
            if (ev.type == net::NetEvent::Type::PlayerJoined ||
                ev.type ==
                    net::NetEvent::Type::PlayerReconnected) {
                if (mapSession.CoopActive()) {
                    auto joined =
                        mapSession.CoopJoin(ev.playerId, ev.name);
                    if (joined.accepted) {
                        // Spawn at the shared checkpoint ring.
                        std::vector<net::SpawnPoint> ring;
                        for (int i = 0; i < 4; ++i) {
                            float ang = float(i) * 1.5707963f;
                            ring.push_back(
                                {joined.spawnPos +
                                     Vec3{std::cos(ang) * 2.0f,
                                          std::sin(ang) * 2.0f, 0},
                                 0.0f});
                        }
                        netServer.SetSpawnPoints(ring);
                        netServer.RespawnPlayer(ev.playerId);
                        netServer.BroadcastChat(
                            ev.name + " joined the mission - " +
                            joined.objectiveTitle);
                    } else {
                        netServer.BroadcastChat(
                            ev.name + ": " + joined.reason);
                    }
                } else if (mapSession.HordeActive()) {
                    std::string reason;
                    if (mapSession.HordeJoin(ev.playerId, ev.name,
                                             &reason))
                        netServer.BroadcastChat(
                            ev.name + " joined the horde");
                    else
                        netServer.BroadcastChat(ev.name + ": " +
                                                reason);
                }
            } else if (ev.type == net::NetEvent::Type::PlayerLeft) {
                mapSession.CoopLeave(ev.playerId);
                mapSession.HordeLeave(ev.playerId);
            }
        }
        // Joiner mode actions (horde shop buy / ready), validated
        // by HordeRun on this host before anything applies.
        net::ModeAction action;
        while (netServer.PollModeAction(action)) {
            if (action.text == "horde_ready") {
                mapSession.HordeReadyFor(action.playerId);
            } else if (action.text.rfind("horde_buy:", 0) == 0) {
                auto bought = mapSession.HordeBuyFor(
                    action.playerId, action.text.substr(10));
                // Heal lands on the authoritative body too, or
                // the next snapshot overwrites the joiner's
                // locally-applied heal.
                if (bought.ok && bought.item &&
                    bought.item->kind ==
                        game::HordeShopKind::Heal)
                    netServer.HealPlayer(action.playerId,
                                         bought.item->amount);
                Log(LogLevel::Info, "horde: %s %s (%s)",
                    action.name.c_str(),
                    bought.ok ? "bought" : "buy refused",
                    bought.reason.c_str());
            } else {
                Log(LogLevel::Warning,
                    "net: unknown mode action from %s: %s",
                    action.name.c_str(), action.text.c_str());
            }
        }
        // Broadcast the shared snapshot (SetModeState dedupes;
        // the session resends 1x/s for loss/late joiners).
        if (mapSession.CoopActive())
            netServer.SetModeState(
                mapSession.SerializeCoopSnapshot());
        else if (mapSession.HordeActive())
            netServer.SetModeState(
                mapSession.SerializeHordeSnapshot());
    }
    void LogNetEventsClient() {
        net::NetEvent ev;
        while (netClient.PollEvent(ev))
            Log(LogLevel::Info, "net: %s %s", ev.name.c_str(),
                ev.text.c_str());
    }

    // Per-frame net tick while in-map (host sim + remotes, or
    // client input send + interpolated remotes + reconciliation).
    void TickNet(float dt) {
        if (netMode == "host" && netServer.IsRunning()) {
            netServer.SetLocalInput(mapSession.LastPlayerInput());
            // Bot body replication (v7): host bots ride in
            // snapshots for joiners, relevance-capped server-side.
            {
                std::vector<net::EntityState> bots;
                for (const BotBody& body :
                     mapSession.ExportBotBodies()) {
                    net::EntityState e;
                    e.id = body.key; // host key; server maps wire id
                    e.kind = net::EntityKind::Bot;
                    e.position = body.position;
                    e.velocity = body.velocity;
                    e.yawDeg = body.yawDeg;
                    e.pitchDeg = body.pitchDeg;
                    e.health = body.health;
                    e.maxHealth = body.maxHealth;
                    e.alive = body.alive;
                    e.moveState = body.downed
                        ? uint8_t(game::MoveState::Downed)
                        : uint8_t(game::MoveState::Idle);
                    e.weaponId = body.weaponId;
                    e.squadId = uint8_t(body.squadId);
                    e.squadSlot = uint8_t(body.squadSlot);
                    e.subKind = body.subKind;
                    e.flags = body.flags;
                    bots.push_back(e);
                }
                netServer.SetBotEntities(std::move(bots));
            }
            // Horde SpeedUp stacks in the authoritative sim, so
            // sped-up joiners are not rubber-banded.
            if (mapSession.HordeActive())
                for (const game::HordePlayer& hp :
                     mapSession.Horde().players()) {
                    netServer.SetPlayerSpeedScale(hp.id,
                                                  hp.speedMul);
                    // Armor level -> authoritative damage scale
                    // (vest reduction; durability is joiner-side
                    // HUD only until gear replicates).
                    float reduction = game::GearDefFor(
                        game::GearSlot::Vest, hp.armorLevel)
                                          .reduction;
                    netServer.SetPlayerDamageScale(
                        hp.id, 1.0f - reduction);
                }
            netServer.Tick(dt, &mapSession.map.world);
            // Joiner bot hits: validate + apply to the real bot
            // (kill credit / horde payout to the shooter).
            {
                net::BotHitEvent hit;
                while (netServer.PollBotHit(hit)) {
                    uint32_t key =
                        netServer.BotKeyForWireId(hit.botId);
                    Vec3 shooterPos{};
                    for (const net::NetPlayerInfo& info :
                         netServer.Players())
                        if (info.id == hit.playerId &&
                            info.hasState)
                            shooterPos = info.state.position;
                    if (key == 0 ||
                        !mapSession.DamageBotByKey(
                            key, hit.damage, hit.playerId,
                            shooterPos, hit.headshot,
                            hit.weaponId))
                        Log(LogLevel::Info,
                            "net: bot hit from %s refused "
                            "(bot %u)",
                            hit.name.c_str(), hit.botId);
                }
            }
            if (announcer.IsRunning()) {
                announcer.SetInfo(AnnouncerInfo());
                announcer.Tick(dt);
            }
            LogNetEventsServer();
            std::vector<RemotePlayer> remotes;
            for (const net::NetPlayerInfo& info : netServer.Players()) {
                if (info.isLocal || !info.hasState) continue;
                RemotePlayer r;
                r.id = info.id;
                r.name = info.name;
                r.position = info.state.position;
                r.yawDeg = info.state.yawDeg;
                r.pitchDeg = info.state.pitchDeg;
                r.health = info.state.health;
                r.alive = info.state.alive;
                r.downed = info.downed;
                r.squadId = info.squadId;
                r.squadSlot = info.squadSlot;
                r.weaponId = info.state.weaponId;
                remotes.push_back(std::move(r));
            }
            mapSession.SetRemotePlayers(std::move(remotes));
            SyncSquadNetHost();
        } else if (netMode == "join" && netJoinStarted) {
            netClient.Tick(dt, mapSession.LastPlayerInput());
            PollServerMapChanges(); // rotation auto-load
            LogNetEventsClient();
            {
                std::string modeState;
                while (netClient.PollModeState(modeState)) {
                    if (modeState.rfind("coop|", 0) == 0)
                        mapSession.ApplyCoopSnapshotText(modeState);
                    else if (modeState.rfind("horde|", 0) == 0)
                        // Own id: shop stacks apply to our body.
                        mapSession.ApplyHordeSnapshotText(
                            modeState, netClient.LocalPlayerId());
                }
            }
            if (netClient.State() == net::ClientState::Failed &&
                !netFailLogged) {
                netFailLogged = true;
                Log(LogLevel::Error, "net: connection failed: %s",
                    netClient.FailReason().c_str());
            }
            if (netClient.State() != net::ClientState::Connected) {
                // Connecting/reconnecting (auto-resume): stale
                // remotes from before the drop must not linger.
                mapSession.SetRemotePlayers({});
                mapSession.SetRemoteBots({});
                return;
            }
            netFailLogged = false;
            std::vector<RemotePlayer> remotes;
            for (const net::NetPlayerInfo& info : netClient.Players()) {
                if (info.isLocal) continue;
                net::EntityState st;
                if (!netClient.SampleRemote(info.id, st)) {
                    if (!info.hasState) continue;
                    st = info.state;
                }
                RemotePlayer r;
                r.id = info.id;
                r.name = info.name;
                r.position = st.position;
                r.yawDeg = st.yawDeg;
                r.pitchDeg = st.pitchDeg;
                r.health = st.health;
                r.alive = st.alive;
                r.downed = info.downed;
                r.squadId = info.squadId;
                r.squadSlot = info.squadSlot;
                r.weaponId = st.weaponId;
                remotes.push_back(std::move(r));
            }
            mapSession.SetRemotePlayers(std::move(remotes));
            // Replicated bot bodies, interpolated like remotes
            // (health/alive/downed from the newest snapshot).
            {
                std::vector<RemoteBot> remoteBots;
                for (const net::EntityState& latest :
                     netClient.BotEntities()) {
                    net::EntityState st;
                    if (!netClient.SampleBot(latest.id, st))
                        st = latest;
                    RemoteBot rb;
                    rb.id = st.id;
                    rb.position = st.position;
                    rb.yawDeg = st.yawDeg;
                    rb.pitchDeg = st.pitchDeg;
                    rb.health = st.health;
                    rb.maxHealth = st.maxHealth;
                    rb.alive = st.alive;
                    rb.downed = st.Downed();
                    rb.weaponId = st.weaponId;
                    rb.squadId = st.squadId;
                    rb.squadSlot = st.squadSlot;
                    rb.subKind = st.subKind;
                    rb.flags = st.flags;
                    remoteBots.push_back(rb);
                }
                mapSession.SetRemoteBots(std::move(remoteBots));
            }
            net::EntityState auth;
            if (netClient.LocalAuthoritative(auth))
                mapSession.ApplyAuthoritative(
                    auth.position, auth.velocity, auth.health,
                    auth.alive, auth.Downed());
            SyncSquadNetClient();
        } else {
            // Solo: voice/pings stay local (bot squadmates hear
            // the ping order; PTT meter still runs). Drain queues
            // so they never grow, play back any decoded frames.
            (void)mapSession.DrainLocalPings();
            (void)mapSession.DrainVoicePackets();
            PlayVoicePlayback();
        }
    }

    // Decoded voice frames -> mixer Voice bus + music ducking.
    void PlayVoicePlayback() {
        for (const audio::VoicePlaybackFrame& frame :
             mapSession.DrainVoicePlayback())
            audio.PushVoiceSamples(
                frame.senderId, frame.samples.data(),
                int(frame.samples.size()), audio::kVoiceSampleRate,
                1.0f);
        if (mapSession.Voice().AnyoneSpeaking())
            audio.Duck(audio::Bus::Music, 0.45f, 0.4f);
    }
    // LAN squad roster (same net squad as local) -> session HUD.
    void SyncLanSquadRoster(
        const std::vector<net::NetPlayerInfo>& players,
        uint32_t localId, int localSquadId) {
        std::vector<MapSession::LanSquadMember> members;
        for (const net::NetPlayerInfo& info : players) {
            if (info.squadId != localSquadId) continue;
            members.push_back({info.id, info.name, info.squadSlot});
        }
        if (!members.empty())
            mapSession.SetLanSquad(localId, localSquadId,
                                   std::move(members));
    }
    void SyncSquadNetHost() {
        SyncLanSquadRoster(netServer.Players(),
                           netServer.LocalPlayerId(),
                           netServer.LocalSquadId());
        for (const game::SquadPing& ping :
             mapSession.DrainLocalPings()) {
            if (ping.cleared) netServer.ClearLocalPing();
            else netServer.PlaceLocalPing(ping.kind, ping.position);
        }
        game::SquadPing ping;
        while (netServer.PollSquadPing(ping))
            mapSession.OnSquadPing(ping);
        for (const audio::VoicePacket& packet :
             mapSession.DrainVoicePackets())
            netServer.SendLocalVoice(packet);
        audio::VoicePacket packet;
        while (netServer.PollVoicePacket(packet))
            mapSession.OnVoicePacket(packet);
        PlayVoicePlayback();
    }
    void SyncSquadNetClient() {
        SyncLanSquadRoster(netClient.Players(),
                           netClient.LocalPlayerId(),
                           netClient.LocalSquadId());
        for (const game::SquadPing& ping :
             mapSession.DrainLocalPings()) {
            if (ping.cleared) netClient.ClearSquadPing();
            else netClient.SendSquadPing(ping.kind, ping.position);
        }
        game::SquadPing ping;
        while (netClient.PollSquadPing(ping))
            mapSession.OnSquadPing(ping);
        for (const audio::VoicePacket& packet :
             mapSession.DrainVoicePackets())
            netClient.SendVoicePacket(packet);
        audio::VoicePacket packet;
        while (netClient.PollVoicePacket(packet))
            mapSession.OnVoicePacket(packet);
        PlayVoicePlayback();
    }

    // Load (once, cached) + spawn. False = back to lobby with reason.
    // campaignDef set = story mission: solo PvE config, no net,
    // StartCampaign after Spawn (see EnterCampaign).
    bool EnterMap(Lobby& lobby,
                  const game::MissionDef* campaignDef = nullptr,
                  game::Difficulty campaignDifficulty =
                      game::Difficulty::Regular) {
        forceMapFile = false;
        ApplyPendingSelection();
        if (campaignDef) {
            auto& match = mapSession.match;
            match.botCount = 0;      // guards/waves spawn in-mission
            match.squadBotCount = 0; // solo: checkpoint respawn
            match.zoneEnabled = false;
            match.lootCount = std::max(baseLootCount, 18);
            match.vehicleCount = 0;
            match.aircraftCount = 0;
            match.dropEnabled = false;
            match.airdropsEnabled = false;
            match.training.enabled = false;
            match.mode = game::ModeKind::BattleRoyale;
            match.seed = campaignDef->seed ^ 0xCA9916u;
            match.replayDir.clear(); // no theater replay for missions
        }
        {
            std::string error;
            if (!EnsureMapLoaded(error)) {
                Log(LogLevel::Error, "map: %s", error.c_str());
                state = AppState::Lobby;
                if (campaignDef)
                    lobby.campaignMissionFailed(
                        "Could not load " + campaignDef->title +
                        ": " + error);
                else
                    lobby.matchmakingFailed(error);
                return false;
            }
        }
        mapSession.fovYDeg = mapFovDeg;
        mapSession.mouseSensitivityDeg = mouseSensitivityDeg;
        mapSession.invertMouseX = settings.invertX;
        mapSession.invertMouseY = settings.invertY;
        // Equipped outfit + emote travel into the match (mannequin
        // wears them; T plays the emote). Wave is the fallback so
        // T always does something.
        {
            auto kind = lobby.equippedEmoteKind();
            if (kind == engine::lobby::EmoteKind::None)
                kind = engine::lobby::EmoteKind::Wave;
            mapSession.SetPlayerCosmetics(lobby.look(), kind);
        }
        if (netMode == "join") {
            // Host simulates + replicates the bots (v7); a
            // joiner spawning its own would diverge/double up.
            mapSession.match.botCount = 0;
            mapSession.match.squadBotCount = 0;
        }
        mapSession.match.playerName =
            netMode != "off" ? netName : lobby.profile().name;
        // Replay theater stamp: where the match-end replay saves
        // and what its library row says.
        mapSession.match.replayDir = replayDir;
        mapSession.match.replayKeep = replayKeep;
        mapSession.match.replayMapName = MapDisplayName();
        mapSession.match.replayMapPath =
            ActiveTerrainPreset().enabled ? ""
                                          : EffectiveMapPath();
        mapSession.match.replayModeName =
            campaignDef ? "Campaign"
            : hasPendingSelection
                ? engine::lobby::playModeName(pendingSelection.mode)
                : netMode != "off" ? "LAN" : "Squad";
        if (campaignDef) mapSession.match.replayDir.clear();
        mapSession.Spawn();
        if (campaignDef && coopEnabled && netMode == "host") {
            // Co-op: net first (host id), then the shared mission.
            std::string error;
            if (!StartNet(error)) {
                Log(LogLevel::Error, "net: %s", error.c_str());
                state = AppState::Lobby;
                lobby.campaignMissionFailed(error);
                return false;
            }
            if (!mapSession.StartCoopCampaign(
                    *campaignDef, campaignDifficulty,
                    netServer.LocalPlayerId())) {
                state = AppState::Lobby;
                lobby.campaignMissionFailed("Could not start " +
                                            campaignDef->title);
                return false;
            }
            netServer.SetModeState(
                mapSession.SerializeCoopSnapshot());
            Log(LogLevel::Info,
                "coop: hosting mission - friends join with "
                "-set net.mode join -set net.host <your LAN IP> "
                "and spawn in at the checkpoint");
        } else if (campaignDef) {
            if (coopEnabled)
                Log(LogLevel::Warning,
                    "coop: game.coop needs net.mode host; "
                    "starting solo mission");
            if (!mapSession.StartCampaign(*campaignDef,
                                          campaignDifficulty)) {
                state = AppState::Lobby;
                lobby.campaignMissionFailed("Could not start " +
                                            campaignDef->title);
                return false;
            }
        }
        // Match starts at the lobby clock (unless a saved editor
        // layout set its own time/weather mood).
        if (!mapSession.LayoutEnvironmentApplied() &&
            !selectionOverridesEnvironment) {
            mapSession.EnvironmentClock().SetTimeOfDay(
                lobbyEnv.TimeOfDay());
            mapSession.EnvironmentClock().SetWeather(
                lobbyEnv.Weather(), true);
        }
        if (!campaignDef) {
            std::string error;
            if (!StartNet(error)) {
                Log(LogLevel::Error, "net: %s", error.c_str());
                state = AppState::Lobby;
                lobby.matchmakingFailed(error);
                return false;
            }
            if (game::IsHordeMode(mapSession.match.mode) &&
                netMode != "join") {
                // Solo or LAN host runs the waves; joiners mirror
                // the host snapshot and buy via mode actions.
                uint32_t localId =
                    netMode == "host" ? netServer.LocalPlayerId() : 0;
                if (mapSession.StartHorde(localId) &&
                    netMode == "host")
                    netServer.SetModeState(
                        mapSession.SerializeHordeSnapshot());
            }
        }
        state = AppState::InMap;
        if (campaignDef) {
            campaignHosting = true;
            Log(LogLevel::Info,
                "campaign: in mission. Follow the objective marker, "
                "hold E to interact/collect, stay close to the "
                "escort, ESC abandons (no rewards)");
            return true;
        }
        Log(LogLevel::Info,
            "map: in game. WASD move, mouse look, Shift sprint, "
            "Space jump/handbrake, Ctrl crouch, C prone, Q/E lean, "
            "X slide, LMB fire, RMB ADS, R reload, 1/2/3 weapons, "
            "4 throwable (hold LMB throw), 5 heal, 6 drink, "
            "7 repair kit at a damaged vehicle, "
            "B fire mode, E loot pickup / hold revive, T emote, "
            "F drive/fly / bail out / jump / deploy chute, "
            "MMB squad ping, "
            "hold V voice, F1 editor, F2 weather, F3 time +1h, "
            "ESC lobby. Dead with squad up: spectate (LMB/E cycle, "
            "Q prev, C view, F free-cam)");
        return true;
    }
    void FailMap(Lobby& lobby, const std::string& error) {
        Log(LogLevel::Error, "map: %s", error.c_str());
        state = AppState::Lobby;
        lobby.matchmakingFailed(error);
    }
    // Theater WATCH: load the replay file and enter the map scene
    // in playback mode (no net, no match simulation).
    bool EnterTheater(Lobby& lobby,
                      const game::ReplayLibraryEntry& entry) {
        game::ReplayFile file;
        std::string error;
        if (!game::LoadReplayFile(entry.path, file, error)) {
            Log(LogLevel::Error, "theater: %s", error.c_str());
            lobby.refreshReplays();
            return false;
        }
        if (!file.meta.mapPath.empty()) {
            // Replay was recorded on a .map: reload that map.
            if (file.meta.mapPath != mapPath)
                mapPath = file.meta.mapPath;
            forceMapFile = true;
        }
        if (!EnsureMapLoaded(error)) {
            Log(LogLevel::Error, "theater: map load: %s",
                error.c_str());
            forceMapFile = false;
            return false;
        }
        mapSession.fovYDeg = mapFovDeg;
        mapSession.mouseSensitivityDeg = mouseSensitivityDeg;
        mapSession.invertMouseX = settings.invertX;
        mapSession.invertMouseY = settings.invertY;
        {
            auto kind = lobby.equippedEmoteKind();
            if (kind == engine::lobby::EmoteKind::None)
                kind = engine::lobby::EmoteKind::Wave;
            mapSession.SetPlayerCosmetics(lobby.look(), kind);
        }
        mapSession.BeginTheater(std::move(file));
        state = AppState::InMap;
        return true;
    }
    // START MISSION: load the mission island at its seed and run
    // it solo in the map session. The PLAY selection machinery
    // carries mapId/seed into ActiveTerrainPreset/EnsureMapLoaded.
    bool EnterCampaign(Lobby& lobby, const game::MissionDef& def,
                       game::Difficulty difficulty) {
        pendingCampaignDef = def;
        pendingCampaignDifficulty = difficulty;
        hasPendingCampaign = true;
        pendingSelection = engine::lobby::PlaySelection{};
        pendingSelection.mode = engine::lobby::PlayMode::Solo;
        pendingSelection.mapId = def.mapId;
        pendingSelection.terrainSeed = def.seed;
        hasPendingSelection = true;
        searchElapsed = loadingElapsed = -1.0;
        Log(LogLevel::Info,
            "campaign: starting %s (%s) on %s seed %u",
            def.title.c_str(), game::DifficultyName(difficulty),
            def.mapId.c_str(), def.seed);
        return EnterMap(lobby, &pendingCampaignDef, difficulty);
    }
    // Mission finished in-map: leave to the Campaign screen,
    // paying rewards on success. True = exited (caller skips the
    // rest of the in-map frame).
    bool CheckCampaignFinished(Lobby& lobby) {
        if (state != AppState::InMap || !campaignHosting ||
            !mapSession.CampaignFinished())
            return false;
        ExitMap(lobby);
        return true;
    }
    void ExitMap(Lobby& lobby) {
        if (mapSession.TheaterActive()) {
            mapSession.EndTheater();
            state = AppState::Lobby;
            lobby.refreshReplays();
            lobby.show(Screen::Theater);
            Log(LogLevel::Info, "theater: back to lobby theater");
            return;
        }
        if (campaignHosting || mapSession.CampaignActive()) {
            // Mission end: completion pays + unlocks + saves via
            // completeCampaignMission; failure/abandon (ESC while
            // still active) pays nothing. Either way the lobby
            // lands on the Campaign screen, never BR results.
            lobbyEnv.SetTimeOfDay(mapSession.Environment().timeOfDay);
            lobbyEnv.SetWeather(mapSession.Environment().weather,
                                true);
            StopNet();
            state = AppState::Lobby;
            campaignHosting = false;
            hasPendingCampaign = false;
            hasPendingSelection = false;
            if (!mapSession.CampaignFinished())
                mapSession.AbandonCampaign();
            MapSession::CampaignOutcome outcome;
            if (mapSession.ConsumeCampaignOutcome(outcome) &&
                outcome.success) {
                auto grant = lobby.completeCampaignMission(
                    outcome.missionId, outcome.difficulty,
                    outcome.stats, outcome.optionalBonusBp);
                SaveProfileNow(lobby);
                Log(LogLevel::Info,
                    "campaign: %s complete - +%d BP +%d XP%s, "
                    "profile saved, back to campaign screen",
                    outcome.missionId.c_str(), grant.bp, grant.xp,
                    grant.gcoin > 0
                        ? (" +" + std::to_string(grant.gcoin) + " G")
                              .c_str()
                        : "");
            } else {
                lobby.campaignMissionFailed(
                    outcome.message.empty()
                        ? "Mission abandoned - no rewards"
                        : outcome.message + " - no rewards");
                Log(LogLevel::Info,
                    "campaign: mission ended without rewards (%s)",
                    outcome.message.c_str());
            }
            return;
        }
        // Hand the match clock back to the showcase.
        lobbyEnv.SetTimeOfDay(mapSession.Environment().timeOfDay);
        lobbyEnv.SetWeather(mapSession.Environment().weather, true);
        StopNet();
        state = AppState::Lobby;
        if (mapSession.HordeActive())
            Log(LogLevel::Info, "horde: %s",
                mapSession.Horde().ResultsText().c_str());
        // Post-match: death/win results if the flow ran, else a
        // quit-early card. Rewards apply to profile/BP once and
        // persist; the lobby lands on the Results screen, whose
        // BACK TO LOBBY button (or ESC) returns to the showcase.
        // No real match (editor/free-roam) = straight to showcase.
        auto results = mapSession.FinalizeResults(
            mapSession.player.s.alive && !mapSession.MatchOver());
        lobby.refreshReplays(); // a replay may have just saved
        if (results.valid) {
            bool paid = lobby.showResults(results);
            SaveProfileNow(lobby);
            Log(LogLevel::Info,
                "postmatch: #%d, %d kills, +%d BP +%d XP%s; "
                "results screen up (BACK TO LOBBY to continue)",
                results.placement, results.local.kills,
                results.rewards.totalBp, results.rewards.totalXp,
                paid ? " applied + saved" : " (already applied)");
        } else {
            lobby.returnToLobby();
            Log(LogLevel::Info, "map: returned to lobby");
        }
    }

    void TickMatchmaking(Lobby& lobby, double dt) {
        if (netMode == "join" && netJoinStarted &&
            searchElapsed >= 0.0) {
            // Real handshake instead of the simulated queue.
            netClient.Tick((float)dt);
            PollServerMapChanges();
            LogNetEventsClient();
            searchElapsed += dt;
            lobby.matchmakingProgress(
                (int)netClient.Players().size(),
                std::max(0.0, 5.0 - searchElapsed));
            if (netClient.State() == net::ClientState::Connected) {
                Log(LogLevel::Info,
                    "net: connected to %s (id %u, rtt %.0f ms)",
                    netClient.ServerName().c_str(),
                    netClient.LocalPlayerId(),
                    (double)netClient.RttMs());
                lobby.matchFound();
            } else if (netClient.State() ==
                       net::ClientState::Failed) {
                searchElapsed = -1.0;
                netJoinStarted = false;
                lobby.matchmakingFailed(netClient.FailReason());
            }
            return;
        }
        if (searchElapsed >= 0.0) {
            searchElapsed += dt;
            int inQueue = 12 + (int)(searchElapsed * 18.0);
            lobby.matchmakingProgress(inQueue,
                                      std::max(0.0, kSearchSeconds - searchElapsed));
            if (searchElapsed >= kSearchSeconds) lobby.matchFound();
        } else if (loadingElapsed >= 0.0) {
            if (netMode == "join" && netJoinStarted) {
                netClient.Tick((float)dt);
                PollServerMapChanges();
                LogNetEventsClient();
            }
            loadingElapsed += dt;
            if (loadingElapsed >= kLoadingSeconds) {
                loadingElapsed = -1.0;
                EnterMap(lobby);
            }
        }
    }
};

LobbyApp::LobbyApp() : impl_(std::make_unique<Impl>()) {}
LobbyApp::~LobbyApp() { engine::ui::setTextMeasurer(nullptr); }

#ifdef _WIN32
using namespace ne::render;
namespace ui = engine::ui;
namespace {

render::Mesh UploadMesh(ID3D11Device* dev, const GeoMesh<GeoVertex>& geo) {
    std::vector<render::Vertex> verts;
    verts.reserve(geo.vertices.size());
    for (const GeoVertex& g : geo.vertices) {
        render::Vertex v{};
        std::memcpy(v.pos, g.pos, sizeof(v.pos));
        std::memcpy(v.normal, g.normal, sizeof(v.normal));
        std::memcpy(v.uv, g.uv, sizeof(v.uv));
        v.tangent[0] = 1.0f; v.tangent[3] = 1.0f;
        verts.push_back(v);
    }
    render::Mesh mesh;
    mesh.create(dev, verts, geo.indices);
    return mesh;
}

render::Mesh UploadSkinnedMesh(ID3D11Device* dev,
                               const GeoMesh<SkinnedGeoVertex>& geo) {
    std::vector<render::SkinnedVertex> verts;
    verts.reserve(geo.vertices.size());
    for (const SkinnedGeoVertex& g : geo.vertices) {
        render::SkinnedVertex v{};
        std::memcpy(v.pos, g.pos, sizeof(v.pos));
        std::memcpy(v.normal, g.normal, sizeof(v.normal));
        std::memcpy(v.uv, g.uv, sizeof(v.uv));
        std::memcpy(v.tangent, g.tangent, sizeof(v.tangent));
        std::memcpy(v.boneIndex, g.boneIndex, sizeof(v.boneIndex));
        std::memcpy(v.boneWeight, g.boneWeight, sizeof(v.boneWeight));
        verts.push_back(v);
    }
    render::Mesh mesh;
    mesh.create(dev, verts, geo.indices);
    return mesh;
}

uint32_t AddMaterial(SceneRenderer& renderer, const char* name,
                     float r, float g, float b, float roughness = 0.75f,
                     float metalness = 0.0f) {
    render::Material mat;
    mat.name = name;
    mat.constants.baseColor[0] = r;
    mat.constants.baseColor[1] = g;
    mat.constants.baseColor[2] = b;
    mat.constants.baseColor[3] = 1.0f;
    mat.constants.roughness = roughness;
    mat.constants.metalness = metalness;
    return renderer.addMaterial(std::move(mat));
}

} // namespace
#endif // _WIN32

int LobbyApp::Run(int argc, char** argv, const LobbyAppDesc& desc) {
    impl_->desc = desc;
    impl_->quit = false;

    Engine engine;
    if (!engine.Init(argc, argv)) return 1;
    impl_->mapPath = engine.GetConfig().Get("game.map", kDefaultMapPath);
    // CoD4 asset searches (character, map materials) start here,
    // wherever the exe itself was launched from.
    SetConfiguredCod4Path(Cod4PathFromConfig(engine.GetConfig()));
    impl_->settings.Load(engine.GetConfig());
    impl_->a11y.Load(engine.GetConfig());
    impl_->mapSession.ApplyAccessibility(impl_->a11y);
    Log(LogLevel::Info,
        "a11y: language %s colorblind %s (%.0f%%) subtitles %d "
        "captions %d aimAssist %d (%.0f%%)",
        loc::LanguageCode(impl_->a11y.settings.language),
        accessibility::ColorblindCode(impl_->a11y.settings.colorblind),
        (double)impl_->a11y.settings.colorblindStrength * 100.0,
        impl_->a11y.settings.subtitles.enabled ? 1 : 0,
        impl_->a11y.settings.subtitles.soundCaptions ? 1 : 0,
        impl_->a11y.settings.aimAssist.enabled ? 1 : 0,
        (double)impl_->a11y.settings.aimAssist.strength * 100.0);
    impl_->frameStats.visible =
        impl_->settings.graphics.showFrameStats;
    impl_->mapFovDeg = impl_->settings.fov;
    impl_->mapSession.fovYDeg = impl_->settings.fov;
    impl_->mouseSensitivityDeg = impl_->settings.mouseSensitivity;
    impl_->mapSession.mouseSensitivityDeg =
        impl_->settings.mouseSensitivity;
    impl_->mapSession.invertMouseX = impl_->settings.invertX;
    impl_->mapSession.invertMouseY = impl_->settings.invertY;
    impl_->profilePath =
        engine.GetConfig().Get("profile.path", kDefaultProfilePath);
    impl_->audio.Init();
    impl_->audio.SetVolumes(impl_->settings.masterVolume,
                            impl_->settings.musicVolume,
                            impl_->settings.sfxVolume,
                            impl_->settings.weaponsVolume,
                            impl_->settings.uiVolume);
    Log(LogLevel::Info, "audio: backend %s",
        impl_->audio.backendName());
    LoadCodSounds(impl_->audio);
    impl_->EnsureText();
    impl_->mapSession.match.botCount =
        engine.GetConfig().GetInt("game.bots", 12);
    impl_->mapSession.match.squadBotCount =
        engine.GetConfig().GetInt("game.squadBots", 3);
    impl_->mapSession.match.squadFormation =
        game::ParseFormation(engine.GetConfig().Get(
            "game.squadFormation", "wedge"));
    impl_->mapSession.match.squadSpacing =
        engine.GetConfig().GetFloat("game.squadSpacing", 4.5f);
    impl_->mapSession.match.voiceTestTone =
        engine.GetConfig().GetBool("voice.testTone");
    impl_->mapSession.match.zoneEnabled =
        engine.GetConfig().GetBool("game.zone", true);
    impl_->mapSession.match.lootCount =
        engine.GetConfig().GetInt("game.loot", 30);
    impl_->mapSession.match.vehicleCount =
        engine.GetConfig().GetInt("game.vehicles", 4);
    impl_->mapSession.match.aircraftCount =
        engine.GetConfig().GetInt("game.aircraft", 2);
    impl_->mapSession.match.dropEnabled =
        engine.GetConfig().GetBool("game.drop", true);
    impl_->mapSession.match.airdropsEnabled =
        engine.GetConfig().GetBool("game.airdrops", true);
    impl_->mapSession.match.airdropFirstSec =
        engine.GetConfig().GetFloat("game.airdropFirst", 90.0f);
    impl_->mapSession.match.airdropIntervalSec =
        engine.GetConfig().GetFloat("game.airdropInterval", 150.0f);
    impl_->mapSession.match.killcamEnabled =
        engine.GetConfig().GetBool("game.killcam", true);
    impl_->mapSession.match.spectateEnabled =
        engine.GetConfig().GetBool("game.spectate", true);
    impl_->replayDir =
        engine.GetConfig().Get("game.replayDir", "replays");
    impl_->modsDir = engine.GetConfig().Get(
        "mods.dir", ne::mods::kDefaultModsDir);
    impl_->modsEnabled = engine.GetConfig().GetBool("mods.enabled", true);
    impl_->replayKeep =
        engine.GetConfig().GetInt("game.replayKeep",
                                  game::kReplayKeepDefault);
    impl_->mapSession.match.replayDir = impl_->replayDir;
    impl_->mapSession.match.replayKeep = impl_->replayKeep;
    const bool startInMap = engine.GetConfig().GetBool("game.startInMap");
    impl_->netMode = engine.GetConfig().Get("net.mode", "off");
    impl_->netHost = engine.GetConfig().Get("net.host", "127.0.0.1");
    impl_->netPort = engine.GetConfig().GetInt("net.port",
                                               net::kDefaultPort);
    impl_->netName = engine.GetConfig().Get("net.name", "PLAYER");
    impl_->netMaxPlayers =
        engine.GetConfig().GetInt("net.maxPlayers", 16);
    impl_->netServerName =
        engine.GetConfig().Get("net.serverName", "");
    impl_->discoveryCfg =
        net::DiscoveryConfig::FromConfig(engine.GetConfig());
    impl_->validationCfg =
        net::ValidationConfig::FromConfig(engine.GetConfig());
    if (impl_->netMode != "off")
        impl_->mapSession.match.squadBotCount = 0; // LAN humans
    impl_->terrainEnabled =
        engine.GetConfig().GetBool("game.terrain");
    {
        // Map preset + biome + seed-box text. Unknown preset
        // names warn and fall back to the legacy island.
        const std::string presetText =
            engine.GetConfig().Get("game.mapPreset", "");
        impl_->mapPresetText = presetText;
        if (!presetText.empty()) {
            if (const game::MapPreset* preset =
                    game::FindMapPreset(presetText)) {
                impl_->mapPresetId = preset->id;
                impl_->terrainEnabled = !preset->authored;
            }
            // Unknown here may still be a mod map id; the warning
            // fires after the mods scan below if it matches none.
        }
        impl_->terrainBiome = game::ParseBiome(
            engine.GetConfig().Get("game.terrainBiome",
                                   "temperate"));
        impl_->terrainSeedText =
            engine.GetConfig().Get("game.terrainSeed", "");
        std::string seedError;
        if (!game::ParseTerrainSeed(impl_->terrainSeedText,
                                    impl_->terrainSeed,
                                    &seedError)) {
            Log(LogLevel::Warning,
                "config: bad game.terrainSeed '%s' (%s); "
                "using preset seed",
                impl_->terrainSeedText.c_str(), seedError.c_str());
            impl_->terrainSeed = 0;
            impl_->terrainSeedText.clear();
        }
    }
    impl_->terrainSize =
        engine.GetConfig().GetFloat("game.terrainSize", 800.0f);
    impl_->buildingTowns =
        engine.GetConfig().GetInt("game.buildings", -1);
    impl_->roadsEnabled =
        engine.GetConfig().GetBool("game.roads", true);
    impl_->boatCount = engine.GetConfig().GetInt("game.boats", 4);
    impl_->mapSession.match.boatCount = impl_->boatCount;
    impl_->mapSession.match.timeOfDay =
        engine.GetConfig().GetFloat("game.timeOfDay", 10.5f);
    impl_->mapSession.match.dayLengthSec =
        engine.GetConfig().GetFloat("game.dayLength", 1200.0f);
    impl_->mapSession.match.weather = game::ParseWeather(
        engine.GetConfig().Get("game.weather", "clear"));
    impl_->mapSession.match.editorLayoutPath =
        engine.GetConfig().Get("game.editorLayout",
                               "editor_layout.txt");
    impl_->mapSession.match.editorAutoLoad =
        engine.GetConfig().GetBool("game.editorAutoLoad", true);
    // Bot difficulty / damage numbers / firing range (PLAY select
    // can override per match; these are the defaults it seeds).
    impl_->mapSession.match.botSkill = game::ParseBotSkill(
        engine.GetConfig().Get("game.botSkill", "regular"));
    impl_->mapSession.match.damageNumbers =
        engine.GetConfig().GetBool("game.damageNumbers", true);
    impl_->mapSession.match.training.enabled =
        engine.GetConfig().GetBool("game.training");
    impl_->mapSession.match.training.drill =
        game::ParseTrainingDrill(
            engine.GetConfig().Get("game.trainingDrill", "mixed"));
    impl_->mapSession.match.training.targetCount =
        engine.GetConfig().GetInt("game.trainingTargets", 12);
    impl_->mapSession.match.training.ClampAll();
    // Arcade mode for startInMap (PLAY overrides per match):
    // game.mode tdm|dom|gungame|infection|horde, score/time.
    {
        game::ModeKind kind = game::ModeKind::BattleRoyale;
        std::string modeText =
            engine.GetConfig().Get("game.mode", "br");
        if (game::ParseModeKind(modeText, kind)) {
            impl_->mapSession.match.mode = kind;
            impl_->mapSession.match.modeConfig =
                game::DefaultModeConfig(kind);
            int score = engine.GetConfig().GetInt("game.modeScore", 0);
            if (score > 0)
                impl_->mapSession.match.modeConfig.scoreLimit = score;
            float time = engine.GetConfig().GetFloat(
                "game.modeTime", 0.0f);
            if (time > 0.0f)
                impl_->mapSession.match.modeConfig.timeLimitSec = time;
            impl_->mapSession.match.modeConfig.ClampAll();
        } else {
            Log(LogLevel::Warning,
                "config: unknown game.mode '%s' (br/tdm/dom/"
                "gungame/infection/horde)",
                modeText.c_str());
        }
    }
    // Co-op campaign + horde tuning.
    impl_->coopEnabled = engine.GetConfig().GetBool("game.coop");
    impl_->mapSession.match.coopCampaign = impl_->coopEnabled;
    impl_->mapSession.match.coopConfig.joinInProgress =
        engine.GetConfig().GetBool("game.coopJoinInProgress", true);
    impl_->mapSession.match.hordeConfig.firstShopSec =
        engine.GetConfig().GetFloat("game.hordeFirstShop", 20.0f);
    impl_->mapSession.match.hordeConfig.shopSec =
        engine.GetConfig().GetFloat("game.hordeShopTime", 30.0f);
    impl_->mapSession.match.hordeConfig.startCurrency =
        engine.GetConfig().GetInt("game.hordeStartCash", 150);
    impl_->mapSession.match.hordeConfig.ClampAll();
    impl_->mapSession.match.coopConfig.ClampAll();
    // Snapshot config bases: ApplyPendingSelection starts here.
    impl_->baseBotCount = impl_->mapSession.match.botCount;
    impl_->baseSquadBotCount = impl_->mapSession.match.squadBotCount;
    impl_->baseLootCount = impl_->mapSession.match.lootCount;
    impl_->baseVehicleCount = impl_->mapSession.match.vehicleCount;
    impl_->baseAircraftCount =
        impl_->mapSession.match.aircraftCount;
    impl_->baseZoneEnabled = impl_->mapSession.match.zoneEnabled;
    impl_->baseDropEnabled = impl_->mapSession.match.dropEnabled;
    impl_->baseAirdropsEnabled =
        impl_->mapSession.match.airdropsEnabled;
    impl_->baseBotSkill = impl_->mapSession.match.botSkill;
    impl_->baseDamageNumbers = impl_->mapSession.match.damageNumbers;
    impl_->baseTraining = impl_->mapSession.match.training;
    impl_->baseMode = impl_->mapSession.match.mode;
    impl_->baseModeConfig = impl_->mapSession.match.modeConfig;
    {
        game::EnvironmentConfig envCfg;
        envCfg.timeOfDay = impl_->mapSession.match.timeOfDay;
        envCfg.dayLengthSec = impl_->mapSession.match.dayLengthSec;
        envCfg.weather = impl_->mapSession.match.weather;
        impl_->lobbyEnv.Reset(envCfg);
        Log(LogLevel::Info,
            "environment: %s %s, day length %.0f s, editor layout "
            "%s (F1 editor, F2 weather, F3 time)",
            impl_->lobbyEnv.ClockText().c_str(),
            game::WeatherName(impl_->lobbyEnv.Weather()),
            double(envCfg.dayLengthSec),
            impl_->mapSession.match.editorLayoutPath.c_str());
    }
    if (impl_->netMode != "off" || impl_->terrainEnabled ||
        !impl_->mapPresetId.empty())
        Log(LogLevel::Info, "net: mode %s host %s:%d name %s; "
            "terrain %d preset %s biome %s seed %u (%.0f m, "
            "buildings %d)",
            impl_->netMode.c_str(), impl_->netHost.c_str(),
            impl_->netPort, impl_->netName.c_str(),
            impl_->terrainEnabled ? 1 : 0,
            impl_->mapPresetId.empty() ? "-"
                                       : impl_->mapPresetId.c_str(),
            game::BiomeConfigName(impl_->terrainBiome),
            impl_->terrainSeed, (double)impl_->terrainSize,
            impl_->buildingTowns);

    ItemCatalog catalog;
    SeedCatalog(catalog);
    Lobby::Events events;
    events.onQuit = [this] { impl_->quit = true; };
    events.onStartMatchmaking =
        [this](const engine::lobby::PlaySelection& selection) {
            impl_->pendingSelection = selection;
            impl_->pendingSelection.clampOptions();
            impl_->hasPendingSelection = true;
            impl_->OnStartMatchmaking();
        };
    events.onCancelMatchmaking = [this] { impl_->OnCancelMatchmaking(); };
    events.onMatchReady = [this](const engine::lobby::PlaySelection&) {
        impl_->OnMatchReady();
    };
    events.onScreenChanged = [this](Screen screen) {
        Log(LogLevel::Info, "lobby: screen %d", (int)screen);
        if (screen == Screen::ServerBrowser) {
            impl_->EnsureBrowser();
            impl_->browser.Refresh();
        }
    };
    events.onSettingsChanged =
        [this, &engine](const engine::lobby::LobbySettings& changed) {
            impl_->ApplySettings(changed, engine.GetConfig());
            impl_->audio.PlayUi(audio::SoundId::UiClick, 0.7f);
        };
    events.onRefreshServers = [this] {
        impl_->EnsureBrowser();
        impl_->browser.Refresh();
    };
    Lobby* lobbyPtr = nullptr; // set below; equip hook saves profile
    events.onJoinServer =
        [this, &lobbyPtr](
            const engine::lobby::ServerBrowserEntry& entry) {
            if (lobbyPtr) impl_->JoinFromBrowser(entry, *lobbyPtr);
        };
    events.onHostServer = [this, &lobbyPtr] {
        if (lobbyPtr) impl_->HostFromBrowser(*lobbyPtr);
    };
    events.onStartCampaignMission =
        [this, &lobbyPtr](const game::MissionDef& def,
                          game::Difficulty difficulty) {
            if (lobbyPtr)
                impl_->EnterCampaign(*lobbyPtr, def, difficulty);
        };
    events.onPlayReplay = [this, &lobbyPtr](
                              const game::ReplayLibraryEntry& entry) {
        if (lobbyPtr) impl_->EnterTheater(*lobbyPtr, entry);
    };
    events.onModsChanged =
        [this, &lobbyPtr](const ne::mods::ModManager& manager) {
            impl_->ApplyModContent(manager);
            // Granted mod cosmetics persist; never save before
            // the profile load (would clobber profile.txt).
            if (lobbyPtr && impl_->profileReady)
                impl_->SaveProfileNow(*lobbyPtr);
        };
    events.onEquipChanged = [this, &lobbyPtr](std::uint64_t) {
        if (lobbyPtr) impl_->SaveProfileNow(*lobbyPtr);
    };
    events.onProfileChanged = [this, &lobbyPtr] {
        if (lobbyPtr) impl_->SaveProfileNow(*lobbyPtr);
    };
    Lobby lobby(catalog, events);
    lobbyPtr = &lobby;
    // Mods scan before profile load so mod cosmetics in the
    // profile resolve; grants re-apply after the load below.
    if (impl_->modsEnabled) {
        lobby.setModsDir(impl_->modsDir);
        if (impl_->mapPresetId.empty() &&
            !impl_->mapPresetText.empty() &&
            impl_->FindModMap(impl_->mapPresetText)) {
            impl_->mapPresetId = impl_->mapPresetText;
            impl_->terrainEnabled =
                !impl_->FindModMap(impl_->mapPresetId)->authored;
        }
    } else {
        Log(LogLevel::Info, "mods: disabled (mods.enabled 0)");
    }
    if (!impl_->mapPresetText.empty() && impl_->mapPresetId.empty())
        Log(LogLevel::Warning,
            "config: unknown game.mapPreset '%s' "
            "(erangel/miramar/sanhok/vikendi/snow/desert or a mod "
            "map id)",
            impl_->mapPresetText.c_str());
    lobby.setReplayDir(impl_->replayDir); // Theater library
    lobby.setSettings(ToLobbySettings(impl_->settings));
    {
        // Seed PLAY-select custom/training defaults from config.
        game::CustomMatchOptions custom;
        custom.botCount = impl_->baseBotCount;
        custom.botSkill = impl_->baseBotSkill;
        custom.damageNumbers = impl_->baseDamageNumbers;
        custom.timeOfDay = impl_->mapSession.match.timeOfDay;
        custom.weather = impl_->mapSession.match.weather;
        if (!impl_->mapPresetId.empty())
            custom.mapTerrain =
                game::MapTerrainKindForMapId(impl_->mapPresetId);
        else if (impl_->terrainEnabled)
            custom.mapTerrain =
                impl_->terrainBiome == game::BiomeKind::Snow
                    ? game::MapTerrainKind::SnowIsland
                : impl_->terrainBiome == game::BiomeKind::Desert
                    ? game::MapTerrainKind::DesertIsland
                    : game::MapTerrainKind::Island;
        custom.terrainSeed = impl_->terrainSeed;
        game::TrainingOptions training;
        training.drill = impl_->baseTraining.drill;
        training.targetCount = impl_->baseTraining.targetCount;
        training.damageNumbers = impl_->baseDamageNumbers;
        lobby.setPlayOptions(custom, training);
        // Config map/seed seed the PLAY cards + seed box.
        if (!impl_->mapPresetId.empty())
            lobby.setMap(impl_->mapPresetId);
        if (!impl_->terrainSeedText.empty())
            lobby.setTerrainSeedText(impl_->terrainSeedText);
    }
    // Profile: saved name/level/currency/inventory/equipped wins;
    // first run seeds the starter inventory and writes profile.txt.
    {
        std::string profileError;
        if (LoadProfile(impl_->profilePath, lobby, &profileError)) {
            Log(LogLevel::Info, "profile: loaded %s (%s Lv.%d)",
                impl_->profilePath.c_str(), lobby.profile().name.c_str(),
                lobby.profile().level);
        } else {
            Log(LogLevel::Info, "profile: %s; seeding starter profile",
                profileError.c_str());
            SeedInventory(lobby);
            impl_->SaveProfileNow(lobby);
        }
    }
    impl_->profileReady = true;
    if (impl_->modsEnabled) {
        lobby.applyMods(); // grant mod cosmetics post-profile-load
        impl_->SaveProfileNow(lobby);
    }
    // Ranked/missions/pass: initialise or roll over for today
    // (season reward, if owed, pays + saves via onProfileChanged).
    lobby.refreshProgressionNow();
    // Equip changes persist immediately via onEquipChanged above;
    // profile also saves on quit, map exit and UI clicks.

    // Showcase character: real body/head/idle from lobby_assets.ff
    // (config lobby.assets/body/head/idle), placeholder on failure.
    LoadedCharacter loaded = LoadLobbyCharacter(engine.GetConfig());

#ifndef _WIN32
    // Headless fallback: tick lobby state + UI construction so the
    // flow is exercised without a window (CI, Linux dev). With
    // game.startInMap the map session ticks instead (walk forward).
    if (startInMap) impl_->EnterMap(lobby);
    platform::Timer timer;
    const engine::ui::Node* localizedRoot = nullptr;
    bool treeMirrored = false;
    int ticks = desc.headlessTicks > 0 ? desc.headlessTicks : 120;
    for (int i = 0; i < ticks && !impl_->quit; ++i) {
        float dt = timer.Tick();
        // Headless ticks run instantly; floor dt so movement/weapons
        // actually advance (deterministic 60 Hz exercise).
        if (dt < 1.0f / 60.0f) dt = 1.0f / 60.0f;
        if (impl_->state == AppState::InMap) {
            MapInput mapInput;
            mapInput.moveForward = 1.0f;
            mapInput.fire = (i % 90) >= 45; // exercise weapons headless
            if (i == 60) mapInput.weaponSlot = 1;
            if (i == 90) mapInput.reload = true;
            // F: jump from plane / deploy / enter buggy, headless.
            mapInput.vehicleToggle = (i == 20 || i == 140);
            mapInput.pingPressed = (i == 70); // squad ping exercise
            mapInput.voicePushToTalk = (i >= 80 && i < 100);
            mapInput.handbrake = mapInput.jump;
            impl_->mapSession.Tick(mapInput, dt);
            if (!impl_->mapSession.TheaterActive() &&
                !impl_->campaignHosting)
                impl_->TickNet(dt);
            impl_->PlaySoundEvents();
            impl_->UpdateWeatherAudio(
                impl_->mapSession.Environment().rainIntensity01,
                impl_->mapSession.Environment().windSpeed, 1.0f);
            impl_->CheckCampaignFinished(lobby);
            continue;
        }
        impl_->frameStats.Push(dt);
        lobby.update(dt);
        impl_->TickBrowser(lobby, dt);
        impl_->lobbyEnv.Tick(dt);
        impl_->UpdateWeatherAudio(
            impl_->lobbyEnv.State().rainIntensity01,
            impl_->lobbyEnv.State().windSpeed, 0.45f);
        impl_->TickMatchmaking(lobby, dt);
        auto root = lobby.buildUi();
        {
            if (root.get() != localizedRoot) {
                localizedRoot = root.get();
                treeMirrored = false;
            }
            LocalizeLobbyTree(*root, impl_->a11y.loc, treeMirrored);
        }
        root->layoutTree({0, 0, kVirtualW, kVirtualH});
        (void)DrawListToQuads(root->drawList(), kVirtualW, kVirtualH,
                              &impl_->text);
    }
    if (impl_->state == AppState::InMap) {
        Vec3 pos = impl_->mapSession.player.s.position;
        Log(LogLevel::Info,
            "map: headless run finished at %.2f %.2f %.2f (grounded %d, "
            "%u shots, %u hits, %zu impact marks)",
            pos.x, pos.y, pos.z,
            impl_->mapSession.player.s.grounded ? 1 : 0,
            impl_->mapSession.ShotsFired(),
            impl_->mapSession.HitsLanded(),
            impl_->mapSession.Impacts().size());
    }
    impl_->StopNet();
    impl_->browser.Stop();
    Log(LogLevel::Info, "lobby: headless run finished (%d ticks)", ticks);
    impl_->SaveProfileNow(lobby);
    impl_->audio.Shutdown();
    engine.Shutdown();
    return 0;
#else
    // ---- window ------------------------------------------------------
    platform::Window window;
    bool resizePending = false;
    uint32_t pendingW = desc.width, pendingH = desc.height;
    struct InputState {
        float mouseX = 0, mouseY = 0;      // window pixels
        bool leftDown = false;
        bool dragging = false;             // showcase drag-rotate
        float lastDragX = 0;
        bool escPressed = false;
        bool fullscreenToggle = false;
    } input;

    // platform::Input owns key/mouse/pad state + named actions; the
    // lobby UI handlers chain onto its sinks. Bindings come from
    // the remap table (config bind.*, edited on the remap screen):
    // every remappable action is cleared and rebound from its
    // primary/secondary codes, so unbind/swap/steal land exactly.
    // Prone/lean/slide are not in the remap table and keep their
    // fixed keys.
    platform::Input platformInput;
    // BindingSpec ordinals mirror platform/input.h (a11y_wiring.h).
    static_assert(int(platform::Key::Count) == kSpecKeyCount);
    static_assert(int(platform::Key::A) == 1 &&
                  int(platform::Key::Num0) == 27 &&
                  int(platform::Key::Escape) == 37 &&
                  int(platform::Key::Space) == 43 &&
                  int(platform::Key::F1) == 56 &&
                  int(platform::Key::MouseLeft) == 68 &&
                  int(platform::Key::Mouse5) == 72);
    static_assert(int(platform::PadButton::Count) ==
                  kSpecPadButtonCount);
    static_assert(int(platform::PadButton::A) == 0 &&
                  int(platform::PadButton::Start) == 7 &&
                  int(platform::PadButton::DRight) == 13);
    auto applyRemapToInput = [&]() {
        for (const auto& b : impl_->a11y.remap.bindings)
            platformInput.ClearBindings(b.action);
        for (const auto& [action, spec] : RemapSpecs(impl_->a11y.remap)) {
            platform::Binding binding;
            if (spec.kind == BindingKind::Key)
                binding.key = platform::Key(spec.code);
            else if (spec.kind == BindingKind::PadButton)
                binding.pad = platform::PadButton(spec.code);
            else if (spec.kind == BindingKind::PadAxis) {
                binding.padAxis = spec.code;
                binding.axisSign = spec.sign;
            } else {
                continue;
            }
            platformInput.Bind(action, binding);
        }
        for (const char* fixed :
             {"prone", "lean_left", "lean_right", "slide"})
            platformInput.ClearBindings(fixed);
        platformInput.BindKey("prone", platform::Key::C);
        platformInput.BindKey("lean_left", platform::Key::Q);
        platformInput.BindKey("lean_right", platform::Key::E);
        platformInput.BindKey("slide", platform::Key::X); // V = voice
    };
    applyRemapToInput();

    platform::WindowEvents windowEvents;
    platformInput.Attach(windowEvents);
    auto inputOnKey = windowEvents.onKey;
    auto inputOnMouseButton = windowEvents.onMouseButton;
    auto inputOnFocus = windowEvents.onFocus;
    windowEvents.onResize = [&](uint32_t w, uint32_t h) {
        pendingW = w; pendingH = h; resizePending = true;
    };
    windowEvents.onClose = [this] { impl_->quit = true; };
    windowEvents.onFocus = [&, inputOnFocus](bool focused) {
        if (inputOnFocus) inputOnFocus(focused);
    };
    windowEvents.onKey = [&, inputOnKey](int vk, bool down) {
        if (inputOnKey) inputOnKey(vk, down);
        if (!down) return;
        if (vk == VK_ESCAPE) input.escPressed = true;
        if (vk == VK_F11) input.fullscreenToggle = true;
    };
    windowEvents.onMouseButton = [&, inputOnMouseButton](int button,
                                                         bool down, int x,
                                                         int y) {
        if (inputOnMouseButton) inputOnMouseButton(button, down, x, y);
        if (button != 0) return;
        input.mouseX = (float)x; input.mouseY = (float)y;
        input.leftDown = down;
        // Press/release are forwarded to the UI tree in the frame
        // loop (it needs the laid-out tree); record the edge here.
        input.dragging = false; // decided in frame loop on press edge
    };
    platform::WindowDesc windowDesc;
    windowDesc.title = L"NewEngine - Lobby";
    windowDesc.width = (uint32_t)std::max(
        320, engine.GetConfig().GetInt("window.width", (int)desc.width));
    windowDesc.height = (uint32_t)std::max(
        240, engine.GetConfig().GetInt("window.height", (int)desc.height));
    windowDesc.fullscreen = impl_->settings.fullscreen || desc.fullscreen;
    if (!window.Create(windowDesc, windowEvents)) {
        Log(LogLevel::Error, "lobby: window creation failed");
        engine.Shutdown();
        return 1;
    }

    // ---- renderer ------------------------------------------------------
    RenderDevice device;
    DeviceDesc deviceDesc;
    deviceDesc.window = window.Handle();
    deviceDesc.width = window.Width();
    deviceDesc.height = window.Height();
    deviceDesc.vsync = impl_->settings.vsync;
    deviceDesc.msaaSamples = (uint32_t)impl_->settings.MsaaSamples();
    if (!device.init(deviceDesc)) {
        Log(LogLevel::Error, "lobby: DX11 device failed: %s",
            device.lastError().c_str());
        engine.Shutdown();
        return 1;
    }
    { // renderer scope: DX resources released before device shutdown
    SceneRenderer renderer;
    std::string renderError;
    if (!renderer.init(device, &renderError)) {
        Log(LogLevel::Error, "lobby: scene renderer failed: %s",
            renderError.c_str());
        engine.Shutdown();
        return 1;
    }
    // Centimetre world: push fog out, lift ambient for the showcase.
    renderer.lighting().constants.fogParams[0] = 900.0f;
    renderer.lighting().constants.fogParams[1] = 6000.0f;
    renderer.lighting().constants.ambient[0] = 0.22f;
    renderer.lighting().constants.ambient[1] = 0.24f;
    renderer.lighting().constants.ambient[2] = 0.28f;
    renderer.lighting().setSun(-0.45f, -0.75f, 0.35f, 1.25f, 1.15f, 1.0f, 1.0f);
    renderer.post().exposure = 1.18f;
    renderer.post().saturation = 1.06f;
    renderer.post().vignette = 0.32f;
    // Graphics quality from settings (preset or custom): shadow
    // size/PCF, SSAO, bloom, motion blur, resolution scale.
    renderer.setGraphicsQuality(impl_->settings.graphics);
    renderer.setWorldUnitsPerMeter(100.0f); // showcase is cm
    GraphicsQuality appliedGraphics = impl_->settings.graphics;
    Log(LogLevel::Info,
        "graphics: %s shadow %s (%u) ssao %s bloom %d motionBlur %d "
        "resScale %.0f%% render %ux%u (F4 stats overlay)",
        impl_->settings.QualityName(),
        ShadowQualityName(appliedGraphics.shadowQuality),
        renderer.shadowMapSize(), SsaoName(appliedGraphics.ssao),
        appliedGraphics.bloom ? 1 : 0,
        appliedGraphics.motionBlur ? 1 : 0,
        (double)appliedGraphics.resolutionScale * 100.0,
        renderer.renderWidth(), renderer.renderHeight());
    // SDF font atlas on the GPU: re-uploaded only when new glyphs
    // were rasterized (atlas version bump) or it grew. R8_UNORM,
    // sampled by the uiSdf pixel shader.
    font::TextRenderer* textRenderer =
        impl_->text.Ready() ? &impl_->text : nullptr;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> fontAtlasSrv;
    uint64_t fontAtlasVersion = 0;
    auto syncFontAtlas = [&]() -> ID3D11ShaderResourceView* {
        if (!textRenderer) return nullptr;
        const font::GlyphAtlas& atlas = textRenderer->atlas;
        if (fontAtlasSrv && fontAtlasVersion == atlas.version())
            return fontAtlasSrv.Get();
        D3D11_TEXTURE2D_DESC td{};
        td.Width = (UINT)atlas.width();
        td.Height = (UINT)atlas.height();
        td.MipLevels = 1;
        td.ArraySize = 1;
        td.Format = DXGI_FORMAT_R8_UNORM;
        td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_DEFAULT;
        td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        D3D11_SUBRESOURCE_DATA init{};
        init.pSysMem = atlas.pixels().data();
        init.SysMemPitch = (UINT)atlas.width();
        Microsoft::WRL::ComPtr<ID3D11Texture2D> tex;
        if (FAILED(device.device()->CreateTexture2D(&td, &init, &tex)))
            return nullptr;
        fontAtlasSrv.Reset();
        if (FAILED(device.device()->CreateShaderResourceView(
                tex.Get(), nullptr, &fontAtlasSrv)))
            return nullptr;
        fontAtlasVersion = atlas.version();
        return fontAtlasSrv.Get();
    };
    auto toUiQuad = [&](const Quad& q, float scaleX, float scaleY,
                        ID3D11ShaderResourceView* atlasSrv) {
        UiQuad uq;
        uq.x = q.x * scaleX; uq.y = q.y * scaleY;
        uq.w = q.w * scaleX; uq.h = q.h * scaleY;
        std::memcpy(uq.color, q.color, sizeof(uq.color));
        std::memcpy(uq.uv, q.uv, sizeof(uq.uv));
        uq.sdf = q.sdf;
        uq.texture = q.sdf ? atlasSrv : nullptr;
        return uq;
    };
    // F4 overlay: feed the tracker this frame's stats and draw it
    // over whatever is on the backbuffer (lobby UI or map HUD).
    auto drawFrameStats = [&](float frameDt) {
        const RenderStats& rs = renderer.stats();
        impl_->frameStats.Push(frameDt, rs.drawCalls, rs.triangles,
                               rs.culled);
        if (!impl_->frameStats.visible) return;
        const auto& g = impl_->settings.graphics;
        char extra[160];
        std::snprintf(
            extra, sizeof(extra),
            "RES %uX%u @%.0f%% %s SHADOW %s SSAO %s BLOOM %s MB %s",
            renderer.renderWidth(), renderer.renderHeight(),
            (double)g.resolutionScale * 100.0,
            GraphicsPresetName(g.preset),
            ShadowQualityName(g.shadowQuality), SsaoName(g.ssao),
            g.bloom ? "ON" : "OFF", g.motionBlur ? "ON" : "OFF");
        // F4 also shows the renderer's perf plan: frame cull/LOD/
        // batch stats + GPU memory report (scene/perf.h).
        std::vector<std::string> extraLines{extra};
        for (std::string& line : renderer.perfOverlayLines())
            extraLines.push_back(std::move(line));
        auto quads = FrameStatsQuads(impl_->frameStats, extraLines,
                                     textRenderer);
        ID3D11ShaderResourceView* atlasSrv = syncFontAtlas();
        std::vector<UiQuad> uiQuads;
        uiQuads.reserve(quads.size());
        for (const Quad& q : quads)
            uiQuads.push_back(toUiQuad(q, 1.0f, 1.0f, atlasSrv));
        renderer.drawUi(uiQuads.data(), (int)uiQuads.size());
    };

    // ---- showcase character + podium -----------------------------------
    // Real fastfile character when loaded (head merged into body mesh,
    // so no rigid head attachment); placeholder otherwise. Decoded
    // xmodel materials upload per surface range; ranges without a
    // decoded material fall back to the flat body material.
    Character character;
    character.skeleton = std::move(loaded.skeleton);
    AnimClip idleClip = std::move(loaded.idle);
    character.bounds = loaded.bounds;
    uint32_t bodyMesh = renderer.addMesh(
        UploadSkinnedMesh(device.device(), loaded.body), /*skinned=*/true,
        "character/body");
    uint32_t headMesh = loaded.head.empty() ? 0 : renderer.addMesh(
        UploadMesh(device.device(), loaded.head), false,
        "character/head");
    uint32_t bodyMat = AddMaterial(renderer,
                                   loaded.fromFastfile ? "character_body"
                                                       : "placeholder_body",
                                   0.32f, 0.36f, 0.30f, 0.85f); // olive drab
    uint32_t headMat = AddMaterial(renderer, "placeholder_head",
                                   0.55f, 0.48f, 0.38f, 0.7f);
    character.SetupLobbyShowcase(bodyMesh, bodyMat, headMesh, headMat,
                                 &idleClip);
    if (render::Material* m = renderer.material(bodyMat))
        m->doubleSided = true;
    if (render::Material* m = renderer.material(headMat))
        m->doubleSided = true;
    if (loaded.fromFastfile && !loaded.surfaces.empty()) {
        std::vector<uint32_t> materialIds;
        materialIds.reserve(loaded.materials.size());
        int textured = 0;
        for (const auto& decoded : loaded.materials) {
            std::string warnings;
            render::Material mat = decoded
                ? MaterialFromDecoded(device.device(), *decoded, &warnings)
                : render::Material{};
            mat.doubleSided = true; // CoD winding/cull must not hide him
            if (!warnings.empty())
                Log(LogLevel::Warning, "lobby: %s", warnings.c_str());
            if (mat.baseColorTex) ++textured;
            materialIds.push_back(renderer.addMaterial(std::move(mat)));
        }
        for (const CharacterSurfaceRange& range : loaded.surfaces) {
            BodySurface surface;
            surface.firstIndex = range.firstIndex;
            surface.indexCount = range.indexCount;
            surface.materialId =
                range.materialIndex >= 0 &&
                        range.materialIndex < (int)materialIds.size()
                    ? materialIds[(size_t)range.materialIndex]
                    : 0; // renderer falls back to bodyMat
            character.bodySurfaces.push_back(surface);
        }
        Log(LogLevel::Info,
            "lobby: character materials: %zu decoded (%d with colour "
            "texture), %zu surface ranges",
            loaded.materials.size(), textured,
            character.bodySurfaces.size());
    }
    // Centre on podium (XY) and feet on it (Z), whatever the
    // model origin/bounds are (placeholder or CoD4 xmodel).
    character.alwaysDraw = true;
    {
        // NaN guard: inf/nan bounds made cam nan (Charles log).
        auto finiteVec = [](Vec3 v) {
            return std::isfinite(v.x) && std::isfinite(v.y) &&
                   std::isfinite(v.z);
        };
        if (!finiteVec(character.bounds.mins) ||
            !finiteVec(character.bounds.maxs) ||
            character.bounds.maxs.z - character.bounds.mins.z < 10.0f ||
            character.bounds.maxs.z - character.bounds.mins.z > 400.0f) {
            Log(LogLevel::Warning,
                "lobby: showcase bounds implausible, using default "
                "170cm framing");
            character.bounds.mins = {-40, -40, 0};
            character.bounds.maxs = {40, 40, 170};
        }
        Vec3 c = character.bounds.Center();
        character.transform.position = {-c.x, -c.y,
                                        -character.bounds.mins.z};
        Log(LogLevel::Info,
            "lobby: showcase character %s bounds %.0f %.0f %.0f .. "
            "%.0f %.0f %.0f (%.0f cm tall, %zu verts, %zu surfaces)",
            loaded.fromFastfile ? "CoD4 fastfile" : "PLACEHOLDER",
            character.bounds.mins.x, character.bounds.mins.y,
            character.bounds.mins.z, character.bounds.maxs.x,
            character.bounds.maxs.y, character.bounds.maxs.z,
            character.bounds.maxs.z - character.bounds.mins.z,
            loaded.body.vertices.size(), loaded.surfaces.size());
    }

    // Cosmetic attachments: every helmet/backpack/outfit style
    // uploaded once; per frame the equipped style's mesh + the
    // look's colours are selected (see frame loop). Accent meshes
    // carry the trim colour.
    uint32_t helmetMeshes[5], helmetAccentMeshes[5];
    uint32_t backpackMeshes[4], backpackAccentMeshes[4];
    uint32_t outfitMeshes[4], outfitAccentMeshes[4];
    for (int i = 0; i < 5; ++i) {
        helmetMeshes[i] = renderer.addMesh(
            UploadMesh(device.device(), BuildHelmetMesh(i)));
        helmetAccentMeshes[i] = renderer.addMesh(
            UploadMesh(device.device(), BuildHelmetAccentMesh(i)));
    }
    for (int i = 0; i < 4; ++i) {
        backpackMeshes[i] = renderer.addMesh(
            UploadMesh(device.device(), BuildBackpackMesh(i)));
        backpackAccentMeshes[i] = renderer.addMesh(
            UploadMesh(device.device(), BuildBackpackAccentMesh(i)));
        outfitMeshes[i] = renderer.addMesh(
            UploadMesh(device.device(), BuildOutfitMesh(i)));
        outfitAccentMeshes[i] = renderer.addMesh(
            UploadMesh(device.device(), BuildOutfitAccentMesh(i)));
    }
    uint32_t helmetMat = AddMaterial(renderer, "cosmetic_helmet",
                                     0.22f, 0.26f, 0.18f, 0.6f, 0.1f);
    uint32_t backpackMat = AddMaterial(renderer, "cosmetic_backpack",
                                       0.18f, 0.20f, 0.16f, 0.85f);
    uint32_t outfitMat = AddMaterial(renderer, "cosmetic_outfit",
                                     0.32f, 0.36f, 0.25f, 0.85f);
    uint32_t accentMat = AddMaterial(renderer, "cosmetic_accent",
                                     0.95f, 0.63f, 0.03f, 0.5f, 0.05f);
    auto addCosmetic = [&](const char* name, uint32_t meshId,
                           uint32_t materialId) {
        Attachment att;
        att.name = name;
        att.bone = "J_Spine4";
        att.meshId = meshId;
        att.materialId = materialId;
        character.attachments.push_back(att);
    };
    // Procedural helmet/backpack/outfit boxes are sized for the
    // placeholder mannequin; over the decoded CoD4 body they cover
    // the torso as grey boxes (Charles screenshot). Only show them
    // on the placeholder; the CoD4 body carries its own gear.
    const bool showCosmetics = !loaded.fromFastfile;
    if (!showCosmetics)
        Log(LogLevel::Info,
            "lobby: procedural cosmetics hidden (CoD4 character)");
    addCosmetic("helmet", helmetMeshes[1], helmetMat);
    addCosmetic("helmet_accent", helmetAccentMeshes[1], accentMat);
    addCosmetic("backpack", backpackMeshes[0], backpackMat);
    addCosmetic("backpack_accent", backpackAccentMeshes[0], accentMat);
    addCosmetic("outfit", outfitMeshes[1], outfitMat);
    addCosmetic("outfit_accent", outfitAccentMeshes[1], accentMat);
    // Emote clips for the showcase skeleton; swapped in the frame
    // loop when the lobby preview emote changes.
    AnimClip waveClip = MakeEmoteClip(
        character.skeleton, engine::lobby::EmoteKind::Wave);
    AnimClip danceClip = MakeEmoteClip(
        character.skeleton, engine::lobby::EmoteKind::Dance);
    AnimClip sitClip = MakeEmoteClip(
        character.skeleton, engine::lobby::EmoteKind::Sit);
    engine::lobby::EmoteKind showcaseEmote =
        engine::lobby::EmoteKind::None;

    Scene scene;
    auto addDisc = [&](const char* name, float radius, float z,
                       uint32_t materialId) {
        auto geo = BuildGroundDisc(radius);
        uint32_t meshId = renderer.addMesh(UploadMesh(device.device(), geo));
        EntityId e = scene.Create(name);
        auto* t = scene.transforms.Get(e);
        t->local.position = {0, 0, z};
        t->dirty = true;
        auto& mc = scene.meshes.Add(e);
        mc.meshId = meshId;
        mc.materialId = materialId;
        mc.bounds = geo.bounds;
        mc.castShadow = false;
        return e;
    };
    uint32_t groundMat = AddMaterial(renderer, "podium", 0.24f, 0.26f, 0.30f,
                                     0.95f);
    uint32_t ringMat = AddMaterial(renderer, "podium_ring", 0.85f, 0.45f,
                                   0.05f, 0.5f, 0.2f); // PUBG orange
    addDisc("ground", 420.0f, -0.5f, groundMat);
    addDisc("podium_ring", 95.0f, 0.0f, ringMat);
    addDisc("podium_top", 88.0f, 0.6f, groundMat);

    Log(LogLevel::Info,
        "lobby: showcase up (%ux%u). Drag to rotate, ESC back, F11 fullscreen",
        window.Width(), window.Height());

    // ---- frame loop ------------------------------------------------------
    MapGpuScene mapGpu;
    std::string mapGpuKey;
    bool mapMouseCaptured = false;
    if (startInMap) impl_->EnterMap(lobby); // game.startInMap test path
    platform::Timer timer;
    bool prevLeftDown = false;
    float elapsed = 0.0f;
    // Localization/accessibility overlay state (Settings screen):
    // the retained lobby tree is re-localized in place each frame;
    // the a11y/remap panels are host-owned nodes appended to it.
    const engine::ui::Node* localizedRoot = nullptr;
    bool treeMirrored = false;
    engine::ui::Node::Ptr a11yOverlay;
    const engine::ui::Node* a11yOverlayRoot = nullptr;
    float prevPadAxes[6] = {}; // remap capture crossings
    while (!impl_->quit && !window.ShouldClose()) {
        if (!window.PumpMessages()) break;
        platformInput.BeginFrame(); // poll pads; edges latched by pump
        float dt = timer.Tick();
        elapsed += dt;

        if (resizePending) {
            resizePending = false;
            if (pendingW > 0 && pendingH > 0) {
                device.resize(pendingW, pendingH);
                renderer.resize(pendingW, pendingH);
            }
        }
        // Live graphics apply: settings screen edits (preset,
        // shadow, SSAO, bloom, motion blur, resolution scale) and
        // VSync take effect this frame; only MSAA is next-launch.
        if (appliedGraphics != impl_->settings.graphics) {
            appliedGraphics = impl_->settings.graphics;
            renderer.setGraphicsQuality(appliedGraphics);
        }
        device.setVsync(impl_->settings.vsync);
        // Colorblind correction matrix into the post pass (lobby
        // showcase + map alike; strength 0 = identity no-op).
        {
            const PostColorblind post = impl_->a11y.Post();
            auto& pc = renderer.post();
            for (int i = 0; i < 3; ++i) {
                float* row = i == 0 ? pc.cbRow0
                             : i == 1 ? pc.cbRow1
                                      : pc.cbRow2;
                row[0] = post.rows[i][0];
                row[1] = post.rows[i][1];
                row[2] = post.rows[i][2];
            }
            pc.cbStrength = post.strength;
        }
        // F4: FPS / frame-stats overlay, lobby and in-map alike.
        if (window.Focused() &&
            platformInput.Pressed(platform::Key::F4)) {
            impl_->frameStats.Toggle();
            impl_->settings.graphics.showFrameStats =
                impl_->frameStats.visible;
            appliedGraphics.showFrameStats = impl_->frameStats.visible;
            impl_->settings.Store(engine.GetConfig());
            lobby.setSettings(ToLobbySettings(impl_->settings));
        }
        if (input.fullscreenToggle) {
            input.fullscreenToggle = false;
            window.SetFullscreen(!window.IsFullscreen());
            impl_->settings.fullscreen = window.IsFullscreen();
            impl_->settings.Store(engine.GetConfig());
            auto synced = ToLobbySettings(impl_->settings);
            lobby.setSettings(synced);
        }
        if (impl_->pendingFullscreen) {
            impl_->pendingFullscreen = false;
            if (window.IsFullscreen() != impl_->wantFullscreen)
                window.SetFullscreen(impl_->wantFullscreen);
        }
        if (input.escPressed) {
            input.escPressed = false;
            if (impl_->a11y.remap.Capturing()) {
                // ESC cancels the remap capture (the capture poll
                // below sees the pressed key); it does not also
                // leave the screen.
            } else if (impl_->state == AppState::Lobby &&
                lobby.seedEditing()) {
                lobby.cancelSeedEdit(); // ESC cancels seed entry
            } else if (impl_->state == AppState::InMap &&
                impl_->mapSession.InventoryOpen()) {
                impl_->mapSession.CloseInventory(); // ESC closes Tab
            } else if (impl_->state == AppState::InMap &&
                impl_->mapSession.EditorActive()) {
                // ESC leaves the editor first, not the map.
                impl_->pendingEditorToggle = true;
            } else if (impl_->state == AppState::InMap &&
                impl_->mapSession.PostMatch().Active() &&
                impl_->mapSession.PostMatch().phase !=
                    game::PostMatchPhase::Results) {
                // ESC skips the killcam / recap, not the match.
                impl_->pendingPostMatchSkip = true;
            } else if (impl_->state == AppState::InMap) {
                impl_->ExitMap(lobby); // ESC: map -> lobby showcase
                if (mapMouseCaptured) {
                    window.SetMouseCapture(false);
                    mapMouseCaptured = false;
                }
            } else {
                lobby.back(); // no-op on showcase home, by design
            }
        }

        // PLAY seed-box keyboard entry: typed text goes to the
        // seed, Enter applies, Backspace edits. While editing,
        // the lobby hotkeys below are suppressed (typing "snow"
        // must not toggle the emote on T etc.).
        if (impl_->state == AppState::Lobby && window.Focused() &&
            lobby.seedEditing()) {
            using platform::Key;
            for (wchar_t ch : platformInput.TextInput())
                if (ch >= 32 && ch < 127)
                    lobby.seedEditInput(char(ch));
            if (platformInput.Pressed(Key::Backspace))
                lobby.seedEditBackspace();
            if (platformInput.Pressed(Key::Enter))
                lobby.commitSeedEdit();
        }
        // F1 in the lobby: straight into the map editor. F2/F3
        // change the showcase weather/clock (carried into PLAY).
        if (impl_->state == AppState::Lobby && window.Focused() &&
            !lobby.seedEditing() && !impl_->a11y.remap.Capturing()) {
            using platform::Key;
            if (platformInput.Pressed(Key::F1)) {
                impl_->pendingEditorToggle = true;
                if (!impl_->EnterMap(lobby))
                    impl_->pendingEditorToggle = false;
            } else if (platformInput.Pressed(Key::F2)) {
                static const game::WeatherKind kOrder[] = {
                    game::WeatherKind::Clear,
                    game::WeatherKind::Overcast,
                    game::WeatherKind::Rain,
                    game::WeatherKind::Storm,
                    game::WeatherKind::Fog};
                int next = 0;
                for (int i = 0; i < 5; ++i)
                    if (kOrder[i] == impl_->lobbyEnv.Weather())
                        next = (i + 1) % 5;
                impl_->lobbyEnv.SetWeather(kOrder[next]);
                Log(LogLevel::Info, "environment: lobby weather %s",
                    game::WeatherName(impl_->lobbyEnv.Weather()));
            } else if (platformInput.Pressed(Key::F3)) {
                impl_->lobbyEnv.SetTimeOfDay(
                    impl_->lobbyEnv.TimeOfDay() + 1.0f);
                Log(LogLevel::Info, "environment: lobby time %s",
                    impl_->lobbyEnv.ClockText().c_str());
            }
            // T: preview/stop the equipped emote on the showcase.
            if (platformInput.Pressed(Key::T)) {
                if (lobby.emote().active()) lobby.stopEmote();
                else lobby.playEquippedEmote();
            }
        }

        // ---- in-map frame: first-person, no lobby UI -------------------
        if (impl_->state == AppState::InMap) {
            if (mapGpu.uploaded() &&
                mapGpuKey != impl_->loadedMapKey) {
                mapGpu.Reset(); // custom match changed the map
                mapGpuKey.clear();
            }
            if (!mapGpu.uploaded()) {
                std::string error;
                if (!mapGpu.Upload(device, renderer,
                                   impl_->mapSession.map, error)) {
                    impl_->FailMap(lobby, error);
                    platformInput.EndFrame();
                    continue;
                }
                mapGpuKey = impl_->loadedMapKey;
            }
            // Mouse capture follows focus; only toggle on transitions
            // (ShowCursor is counter-based in Win32).
            // Theater keeps the cursor free for timeline clicks.
            bool wantCapture = window.Focused() &&
                               !impl_->mapSession.TheaterActive();
            if (wantCapture != mapMouseCaptured) {
                window.SetMouseCapture(wantCapture);
                mapMouseCaptured = wantCapture;
            }
            MapInput mapInput;
            if (window.Focused()) {
                mapInput.moveForward =
                    platformInput.ActionAxis("move_forward") -
                    platformInput.ActionAxis("move_back");
                mapInput.moveRight =
                    platformInput.ActionAxis("move_right") -
                    platformInput.ActionAxis("move_left");
                mapInput.lookDX = platformInput.MouseDX();
                mapInput.lookDY = platformInput.MouseDY();
                mapInput.padLookX = platformInput.Pad().rightX;
                mapInput.padLookY = -platformInput.Pad().rightY;
                mapInput.usingGamepad = platformInput.Pad().connected;
                mapInput.padAds =
                    platformInput.Pad().leftTrigger > 0.5f;
                mapInput.jump = platformInput.ActionDown("jump");
                mapInput.sprint = platformInput.ActionDown("sprint");
                mapInput.crouch = platformInput.ActionDown("crouch");
                mapInput.prone = platformInput.ActionDown("prone");
                mapInput.slide = platformInput.ActionDown("slide") ||
                    (platformInput.ActionPressed("crouch") &&
                     platformInput.ActionDown("sprint"));
                mapInput.leanLeft = platformInput.ActionDown("lean_left");
                mapInput.leanRight = platformInput.ActionDown("lean_right");
                mapInput.fire = platformInput.ActionDown("fire");
                mapInput.firePressed =
                    platformInput.ActionPressed("fire");
                mapInput.ads = platformInput.ActionDown("aim");
                mapInput.reload = platformInput.ActionDown("reload");
                mapInput.interact = platformInput.ActionDown("interact");
                mapInput.vehicleToggle =
                    platformInput.ActionDown("vehicle");
                mapInput.handbrake = mapInput.jump; // Space in buggy
                if (platformInput.ActionPressed("weapon_1"))
                    mapInput.weaponSlot = 0;
                if (platformInput.ActionPressed("weapon_2"))
                    mapInput.weaponSlot = 1;
                if (platformInput.ActionPressed("weapon_3"))
                    mapInput.weaponSlot = 2;
                if (platformInput.ActionPressed("throwable"))
                    mapInput.consumableKey = 0; // key 4
                if (platformInput.ActionPressed("heal"))
                    mapInput.consumableKey = 1; // key 5
                if (platformInput.ActionPressed("drink"))
                    mapInput.consumableKey = 2; // key 6
                if (platformInput.ActionPressed("repair"))
                    mapInput.consumableKey = 3; // key 7
                mapInput.cycleFireMode =
                    platformInput.ActionPressed("fire_mode");
                // Horde joiner shop: arrows select, Enter buys,
                // B readies - sent as mode actions, host validates.
                if (impl_->netMode == "join" &&
                    impl_->mapSession.HordeMirrorActive() &&
                    impl_->mapSession.HordeMirror().phase ==
                        game::HordePhase::Shop) {
                    const int count =
                        int(game::HordeShopCatalog().size());
                    bool up = platformInput.Down(platform::Key::Up);
                    bool down = platformInput.Down(platform::Key::Down);
                    bool confirm = platformInput.Down(platform::Key::Enter);
                    bool ready = platformInput.Down(platform::Key::B);
                    if (up && !impl_->prevMirrorUp)
                        impl_->hordeMirrorCursor =
                            (impl_->hordeMirrorCursor + count - 1) %
                            count;
                    if (down && !impl_->prevMirrorDown)
                        impl_->hordeMirrorCursor =
                            (impl_->hordeMirrorCursor + 1) % count;
                    if (confirm && !impl_->prevMirrorConfirm)
                        impl_->netClient.SendModeAction(
                            "horde_buy:" +
                            game::HordeShopCatalog()
                                [size_t(impl_->hordeMirrorCursor)]
                                    .id);
                    if (ready && !impl_->prevMirrorReady)
                        impl_->netClient.SendModeAction(
                            "horde_ready");
                    impl_->prevMirrorUp = up;
                    impl_->prevMirrorDown = down;
                    impl_->prevMirrorConfirm = confirm;
                    impl_->prevMirrorReady = ready;
                }
                // Tab inventory (session suppresses combat input
                // while it is open; editor Tab overrides below).
                using platform::Key;
                mapInput.inventoryToggle = platformInput.Down(Key::Tab);
                mapInput.inventoryUp = platformInput.Down(Key::Up) ||
                                       platformInput.Down(Key::W);
                mapInput.inventoryDown = platformInput.Down(Key::Down) ||
                                         platformInput.Down(Key::S);
                mapInput.inventoryConfirm =
                    platformInput.Down(Key::Enter) ||
                    platformInput.Down(Key::E);
                mapInput.inventoryDrop = platformInput.Down(Key::G);
                mapInput.emoteToggle = platformInput.Down(Key::T);
                mapInput.pingPressed =
                    platformInput.ActionPressed("ping");
                mapInput.voicePushToTalk =
                    platformInput.ActionDown("voice_ptt");
                // Killcam/recap/results: Enter or click confirms,
                // ESC (pending flag) skips to the next card.
                mapInput.postMatchConfirm =
                    platformInput.Down(Key::Enter) ||
                    platformInput.Down(Key::MouseLeft);
                mapInput.postMatchSkip =
                    impl_->pendingPostMatchSkip;
                impl_->pendingPostMatchSkip = false;
                // Spectate (dead, squad up): LMB/E next teammate,
                // Q prev, F free-cam toggle, C first/third person.
                mapInput.spectateNext =
                    platformInput.Down(Key::MouseLeft) ||
                    platformInput.Down(Key::E);
                mapInput.spectatePrev = platformInput.Down(Key::Q);
                mapInput.spectateFreeCam =
                    platformInput.Down(Key::F);
                mapInput.spectateView = platformInput.Down(Key::C);
                // Replay theater transport.
                mapInput.theaterPause = platformInput.Down(Key::Space);
                mapInput.theaterSeekBack =
                    platformInput.Down(Key::Left);
                mapInput.theaterSeekForward =
                    platformInput.Down(Key::Right);
                mapInput.theaterSpeedDown =
                    platformInput.Down(Key::Z);
                mapInput.theaterSpeedUp = platformInput.Down(Key::X);
                mapInput.theaterCamera = platformInput.Down(Key::C);
                mapInput.theaterNextPlayer =
                    platformInput.Down(Key::E);
                mapInput.theaterPrevPlayer =
                    platformInput.Down(Key::Q);
                mapInput.theaterNextDeath =
                    platformInput.Down(Key::N);
                // Environment + editor keys (F1/F2/F3 anywhere
                // in-map; the rest only bite while editing).
                mapInput.editorToggle =
                    platformInput.Down(Key::F1) ||
                    impl_->pendingEditorToggle;
                impl_->pendingEditorToggle = false;
                mapInput.weatherCycle = platformInput.Down(Key::F2);
                mapInput.timeAdvance = platformInput.Down(Key::F3);
                if (impl_->mapSession.EditorActive()) {
                    // Editing overrides combat keys: LMB places
                    // instead of firing, Q/E cycle variants, etc.
                    mapInput.fire = mapInput.ads = false;
                    mapInput.firePressed = false;
                    mapInput.reload = mapInput.interact = false;
                    mapInput.vehicleToggle = false;
                    mapInput.weaponSlot = -1;
                    mapInput.consumableKey = -1;
                    mapInput.cycleFireMode = false;
                    mapInput.inventoryToggle = false;
                    mapInput.crouch = mapInput.prone = false;
                    mapInput.slide = false;
                    mapInput.leanLeft = mapInput.leanRight = false;
                    mapInput.jump = false;
                    mapInput.pingPressed = false;
                    mapInput.voicePushToTalk = false;
                    mapInput.editorBrush =
                        platformInput.Down(Key::Shift) &&
                        platformInput.Down(Key::MouseLeft);
                    mapInput.editorPlace =
                        platformInput.Down(Key::MouseLeft) &&
                        !mapInput.editorBrush;
                    mapInput.editorClear =
                        platformInput.Down(Key::Shift) &&
                        platformInput.Down(Key::Delete);
                    mapInput.editorDelete =
                        platformInput.Down(Key::MouseRight) ||
                        (platformInput.Down(Key::Delete) &&
                         !mapInput.editorClear);
                    mapInput.editorUndo =
                        platformInput.Down(Key::Ctrl) &&
                        platformInput.Down(Key::Z);
                    mapInput.editorRedo =
                        platformInput.Down(Key::Ctrl) &&
                        platformInput.Down(Key::Y);
                    mapInput.editorDuplicate =
                        platformInput.Down(Key::G);
                    mapInput.editorPick =
                        platformInput.Down(Key::F);
                    mapInput.editorSnapCycle =
                        platformInput.Down(Key::B);
                    mapInput.editorAngleSnapCycle =
                        platformInput.Down(Key::N);
                    mapInput.editorCycleKind =
                        platformInput.Down(Key::Tab);
                    mapInput.editorCycleVariant =
                        platformInput.Pressed(Key::E) ? 1
                        : platformInput.Pressed(Key::Q) ? -1 : 0;
                    mapInput.editorRotate =
                        platformInput.Pressed(Key::R)
                            ? (platformInput.Down(Key::Shift) ? -1 : 1)
                            : 0;
                    mapInput.editorScale =
                        platformInput.Down(Key::Ctrl) ? 0
                        : platformInput.Pressed(Key::X) ? 1
                        : platformInput.Pressed(Key::Z) ? -1 : 0;
                    mapInput.editorSave = platformInput.Down(Key::F5);
                    mapInput.editorLoad = platformInput.Down(Key::F9);
                    mapInput.editorUp = platformInput.Down(Key::Space);
                    mapInput.editorDown =
                        platformInput.Down(Key::Ctrl) &&
                        !platformInput.Down(Key::Z) &&
                        !platformInput.Down(Key::Y);
                }
            }
            // Theater timeline click-to-scrub.
            if (impl_->mapSession.TheaterActive() && input.leftDown &&
                !prevLeftDown) {
                POINT cursor{};
                if (GetCursorPos(&cursor) &&
                    ScreenToClient(window.Handle(), &cursor)) {
                    float barY = (float)window.Height() -
                                 kTheaterTimelineBottom;
                    float barX = kTheaterTimelineMarginX;
                    float barW = (float)window.Width() - 2.0f * barX;
                    if (cursor.y >= barY - 8 &&
                        cursor.y <= barY + kTheaterTimelineHeight + 8 &&
                        cursor.x >= barX && cursor.x <= barX + barW)
                        impl_->mapSession.TheaterSeek01(
                            (cursor.x - barX) / barW);
                }
            }
            impl_->mapSession.Tick(mapInput, dt);
            if (!impl_->mapSession.TheaterActive() &&
                !impl_->campaignHosting)
                impl_->TickNet(dt);
            impl_->PlaySoundEvents();
            if (impl_->CheckCampaignFinished(lobby)) {
                if (mapMouseCaptured) {
                    window.SetMouseCapture(false);
                    mapMouseCaptured = false;
                }
                prevLeftDown = input.leftDown;
                platformInput.EndFrame();
                continue;
            }
            impl_->UpdateWeatherAudio(
                impl_->mapSession.Environment().rainIntensity01,
                impl_->mapSession.Environment().windSpeed, 1.0f);
            mapGpu.Draw(renderer, impl_->mapSession, device.aspect(),
                        elapsed, window.Width(), window.Height());
            drawFrameStats(dt);
            device.endFrame(); // Present
            prevLeftDown = input.leftDown;
            platformInput.EndFrame();
            continue;
        }

        // Cursor position (window client pixels) for hover/drag.
        POINT cursor{};
        if (GetCursorPos(&cursor) && ScreenToClient(window.Handle(), &cursor)) {
            input.mouseX = (float)cursor.x;
            input.mouseY = (float)cursor.y;
        }
        float scaleX = window.Width() ? kVirtualW / (float)window.Width() : 1.0f;
        float scaleY = window.Height() ? kVirtualH / (float)window.Height() : 1.0f;
        ui::Vec2 pointerVirtual{input.mouseX * scaleX, input.mouseY * scaleY};

        impl_->TickBrowser(lobby, dt);

        // Remap capture: the next key/mouse/pad press binds the
        // capturing row (Escape cancels via RemapState). Applied
        // bindings go straight to platform::Input + Config.
        {
            const auto& pad = platformInput.Pad();
            const float axes[6] = {pad.leftX, pad.leftY, pad.rightX,
                                   pad.rightY, pad.leftTrigger,
                                   pad.rightTrigger};
            if (impl_->a11y.remap.Capturing() && window.Focused()) {
                CaptureSnapshot snap;
                for (int i = 1; i < kSpecKeyCount; ++i)
                    snap.keyPressed[size_t(i)] =
                        platformInput.Pressed(platform::Key(i));
                for (int i = 0; i < kSpecPadButtonCount; ++i)
                    snap.padPressed[size_t(i)] =
                        pad.pressed[size_t(i)];
                for (int i = 0; i < 6; ++i) {
                    snap.axes[i] = axes[i];
                    snap.prevAxes[i] = prevPadAxes[i];
                }
                const std::string code = CaptureCodeFromSnapshot(snap);
                if (!code.empty()) {
                    const auto result =
                        impl_->a11y.remap.Capture(code);
                    if (result ==
                        accessibility::CaptureResult::Applied) {
                        applyRemapToInput();
                        impl_->a11y.Store(engine.GetConfig());
                        impl_->mapSession.ApplyAccessibility(
                            impl_->a11y);
                        Log(LogLevel::Info, "remap: bound %s",
                            code.c_str());
                    }
                    impl_->a11yOverlayDirty = true;
                }
                input.escPressed = false; // consumed by capture
            }
            for (int i = 0; i < 6; ++i) prevPadAxes[i] = axes[i];
        }

        // UI tree for this frame (rebuilt by lobby when state changed).
        auto root = lobby.buildUi();
        if (root.get() != localizedRoot) {
            localizedRoot = root.get();
            treeMirrored = false;
            a11yOverlay.reset(); // belonged to the old tree
            a11yOverlayRoot = nullptr;
            impl_->a11yOverlayDirty = true;
        }
        // Language setting applied to lobby strings (+ RTL mirror).
        LocalizeLobbyTree(*root, impl_->a11y.loc, treeMirrored);
        // Settings gets an ACCESSIBILITY entry button (host-owned,
        // appended once per tree) opening the a11y overlay.
        if (lobby.screen() == Screen::Settings) {
            if (auto sheet = root->find("settings_sheet")) {
                auto entry = root->find("a11y_open");
                if (!entry) {
                    entry = ui::button(
                        "a11y_open",
                        impl_->a11y.loc.Get(StringId::Accessibility),
                        [this](ui::Node&) {
                            impl_->showA11yPanel =
                                !impl_->showA11yPanel;
                            impl_->showRemapPanel = false;
                            impl_->a11yOverlayDirty = true;
                        });
                    entry->size = {300, 40};
                    sheet->add(entry);
                }
                entry->text =
                    impl_->a11y.loc.Get(StringId::Accessibility);
            }
        } else {
            impl_->showA11yPanel = impl_->showRemapPanel = false;
            if (impl_->a11y.remap.Capturing())
                impl_->a11y.remap.CancelCapture();
        }
        // Accessibility / remap overlay panel over the lobby tree.
        if (impl_->showA11yPanel || impl_->showRemapPanel) {
            if (!a11yOverlay || impl_->a11yOverlayDirty ||
                a11yOverlayRoot != root.get()) {
                if (a11yOverlay && a11yOverlayRoot == root.get())
                    root->remove(a11yOverlay);
                engine::ui::Node::Ptr panel;
                if (impl_->showRemapPanel) {
                    panel = accessibility::BuildRemapScreen(
                        impl_->a11y.loc, impl_->a11y.remap,
                        [this](const std::string& action, int slot) {
                            impl_->a11y.remap.BeginCapture(action,
                                                           slot);
                            impl_->a11yOverlayDirty = true;
                        },
                        [this, &engine, &applyRemapToInput] {
                            impl_->a11y.remap.ResetDefaults();
                            applyRemapToInput();
                            impl_->a11y.Store(engine.GetConfig());
                            impl_->mapSession.ApplyAccessibility(
                                impl_->a11y);
                            impl_->a11yOverlayDirty = true;
                        });
                } else {
                    panel = accessibility::BuildAccessibilityScreen(
                        impl_->a11y.loc, impl_->a11y.settings,
                        [this, &engine, &lobby](
                            const std::string& row, int dir) {
                            if (row == "remap") {
                                impl_->showRemapPanel = true;
                            } else if (impl_->a11y.Cycle(row, dir)) {
                                if (row == "language")
                                    // Force a tree rebuild so
                                    // generic labels re-emit in
                                    // English and re-localize.
                                    lobby.setSettings(ToLobbySettings(
                                        impl_->settings));
                                impl_->a11y.Store(
                                    engine.GetConfig());
                                impl_->mapSession.ApplyAccessibility(
                                    impl_->a11y);
                                Log(LogLevel::Info,
                                    "a11y: %s -> language %s "
                                    "colorblind %s subtitles %d "
                                    "captions %d aim %d",
                                    row.c_str(),
                                    loc::LanguageCode(
                                        impl_->a11y.settings.language),
                                    accessibility::ColorblindCode(
                                        impl_->a11y.settings
                                            .colorblind),
                                    impl_->a11y.settings.subtitles
                                            .enabled
                                        ? 1
                                        : 0,
                                    impl_->a11y.settings.subtitles
                                            .soundCaptions
                                        ? 1
                                        : 0,
                                    impl_->a11y.settings.aimAssist
                                            .enabled
                                        ? 1
                                        : 0);
                            }
                            impl_->a11yOverlayDirty = true;
                        });
                }
                // Dim backdrop wrapper: blocks clicks to the
                // settings sheet behind, centres the panel, and
                // carries the Back/Close button.
                auto wrap = ui::Node::make("a11y_overlay");
                wrap->anchor = ui::Anchor::Fullscreen;
                wrap->style.background =
                    ui::Color::hex(0x000000, 0.55f);
                panel->anchor = ui::Anchor::Center;
                wrap->add(panel);
                auto back = ui::button(
                    "a11y_back",
                    impl_->a11y.loc.Get(
                        impl_->showRemapPanel ? StringId::Back
                                              : StringId::Close),
                    [this](ui::Node&) {
                        if (impl_->showRemapPanel) {
                            impl_->showRemapPanel = false;
                            impl_->a11y.remap.CancelCapture();
                        } else {
                            impl_->showA11yPanel = false;
                        }
                        impl_->a11yOverlayDirty = true;
                    });
                back->size = {220, 40};
                back->anchor = ui::Anchor::BottomCenter;
                back->offset = {0, -28};
                wrap->add(back);
                a11yOverlay = wrap;
                a11yOverlayRoot = root.get();
                root->add(a11yOverlay);
                impl_->a11yOverlayDirty = false;
            }
        } else if (a11yOverlay) {
            if (a11yOverlayRoot == root.get())
                root->remove(a11yOverlay);
            a11yOverlay.reset();
            a11yOverlayRoot = nullptr;
        }
        root->layoutTree({0, 0, kVirtualW, kVirtualH});

        bool pressEdge = input.leftDown && !prevLeftDown;
        bool releaseEdge = !input.leftDown && prevLeftDown;
        prevLeftDown = input.leftDown;

        // Hover always; press/release forwarded so buttons click.
        // Drag-rotate starts only when the press misses every
        // focusable (button) node, so PLAY etc. never rotate.
        ui::PointerEvent move;
        move.position = pointerVirtual;
        root->pointer(move);
        { // hover tick when the hovered focusable changes
            static const ui::Node* lastHovered = nullptr;
            const ui::Node* hovered = nullptr;
            std::vector<ui::Node*> focusable;
            root->collectFocusable(focusable);
            for (ui::Node* node : focusable)
                if (node->rect().contains(pointerVirtual)) hovered = node;
            if (hovered && hovered != lastHovered)
                impl_->audio.PlayUi(audio::SoundId::UiHover, 0.5f);
            lastHovered = hovered;
        }
        if (pressEdge) {
            std::vector<ui::Node*> focusable;
            root->collectFocusable(focusable);
            bool overButton = false;
            for (ui::Node* node : focusable)
                if (node->rect().contains(pointerVirtual)) overButton = true;
            // Inventory cells are clickable panels, not focusable;
            // treat presses on the left sheet as UI too.
            if (!overButton && lobby.screen() == Screen::Showcase) {
                input.dragging = true;
                input.lastDragX = input.mouseX;
            }
            ui::PointerEvent press = move;
            press.pressed = true;
            root->pointer(press);
        }
        if (releaseEdge) {
            input.dragging = false;
            ui::PointerEvent release = move;
            release.released = true;
            root->pointer(release); // fires onClick (PLAY, START, ...)
            impl_->audio.PlayUi(audio::SoundId::UiClick, 0.8f);
            impl_->SaveProfileNow(lobby); // equip/settings may have changed
        }
        if (input.dragging && input.leftDown) {
            float dx = input.mouseX - input.lastDragX;
            input.lastDragX = input.mouseX;
            if (dx != 0.0f) lobby.dragShowcase(dx * 0.45f);
        }

        lobby.update(dt);
        impl_->lobbyEnv.Tick(dt);
        impl_->UpdateWeatherAudio(
            impl_->lobbyEnv.State().rainIntensity01,
            impl_->lobbyEnv.State().windSpeed, 0.45f);
        impl_->TickMatchmaking(lobby, dt);
        // Matchmaking may have entered the map this frame; the
        // in-map branch above handles the next one.
        if (impl_->state == AppState::InMap) {
            platformInput.EndFrame();
            continue;
        }

        // Showcase lighting follows the day/night + weather clock
        // (centimetre world: fog ranges scaled up, density same).
        {
            const game::EnvironmentState& env =
                impl_->lobbyEnv.State();
            float sunDir[3];
            convertPoint(env.lightDirection, sunDir);
            renderer.lighting().setSun(
                sunDir[0], sunDir[1], sunDir[2], env.lightColor.r,
                env.lightColor.g, env.lightColor.b,
                env.lightIntensity);
            renderer.lighting().constants.ambient[0] =
                env.ambient.r + 0.10f; // showcase lift
            renderer.lighting().constants.ambient[1] =
                env.ambient.g + 0.10f;
            renderer.lighting().constants.ambient[2] =
                env.ambient.b + 0.10f;
            renderer.lighting().constants.fogColor[0] =
                env.fogColor.r;
            renderer.lighting().constants.fogColor[1] =
                env.fogColor.g;
            renderer.lighting().constants.fogColor[2] =
                env.fogColor.b;
            const float density = env.fogDensity01;
            renderer.lighting().constants.fogParams[0] =
                std::max(60.0f, 900.0f * Lerp(1.0f, 0.015f,
                                              density * density));
            renderer.lighting().constants.fogParams[1] =
                std::max(400.0f,
                         6000.0f * Lerp(1.0f, 0.055f, density));
            renderer.sky().zenithColor[0] = env.zenith.r;
            renderer.sky().zenithColor[1] = env.zenith.g;
            renderer.sky().zenithColor[2] = env.zenith.b;
            renderer.sky().horizonColor[0] = env.horizon.r;
            renderer.sky().horizonColor[1] = env.horizon.g;
            renderer.sky().horizonColor[2] = env.horizon.b;
            renderer.sky().groundColor[0] = env.ground.r;
            renderer.sky().groundColor[1] = env.ground.g;
            renderer.sky().groundColor[2] = env.ground.b;
            renderer.sky().sunColor[0] = env.lightColor.r;
            renderer.sky().sunColor[1] = env.lightColor.g;
            renderer.sky().sunColor[2] = env.lightColor.b;
            renderer.sky().sunColor[3] = env.discIntensity;
            // Showcase floors: lobby must read bright at any clock/
            // weather (PUBG lobby is a lit stage, not night gameplay).
            auto floor3 = [](float* c, float r, float g, float b) {
                c[0] = std::max(c[0], r); c[1] = std::max(c[1], g);
                c[2] = std::max(c[2], b);
            };
            floor3(renderer.sky().zenithColor, 0.16f, 0.30f, 0.55f);
            floor3(renderer.sky().horizonColor, 0.45f, 0.52f, 0.62f);
            floor3(renderer.sky().groundColor, 0.14f, 0.13f, 0.12f);
            floor3(renderer.lighting().constants.ambient,
                   0.34f, 0.36f, 0.40f);
            renderer.post().exposure =
                std::max(renderer.post().exposure, 1.18f);
            renderer.post().vignette =
                std::min(renderer.post().vignette, 0.32f);
        }

        // Showcase character follows lobby state.
        const auto& showcase = lobby.showcase();
        character.yawDeg = showcase.yawDegrees;
        character.visible = true;
        {
            // Equipped outfit: style meshes + colours. Body/head
            // fallback materials take the torso/skin colours (the
            // placeholder); decoded fastfile surfaces keep their
            // textures and the attachments carry the outfit.
            const auto& look = showcase.look;
            auto setMat = [&](uint32_t id, std::uint32_t hex,
                              float emissiveScale = 0.0f) {
                if (render::Material* mat = renderer.material(id)) {
                    float r, g, b;
                    engine::lobby::hexToRgb(hex, r, g, b);
                    mat->constants.baseColor[0] = r;
                    mat->constants.baseColor[1] = g;
                    mat->constants.baseColor[2] = b;
                    mat->constants.baseColor[3] = 1.0f;
                    mat->constants.emissive[0] = r * emissiveScale;
                    mat->constants.emissive[1] = g * emissiveScale;
                    mat->constants.emissive[2] = b * emissiveScale;
                }
            };
            setMat(bodyMat, look.torso);
            setMat(headMat, look.skin);
            setMat(helmetMat, look.helmet);
            setMat(backpackMat, look.backpack);
            setMat(outfitMat, look.torso);
            setMat(accentMat, look.accent, 0.30f);
            auto setAtt = [&](const char* name, uint32_t meshId,
                              bool visible) {
                if (Attachment* att = character.FindAttachment(name)) {
                    att->meshId = meshId;
                    att->visible = visible && showCosmetics;
                }
            };
            int hs = std::clamp(look.helmetStyle, 0, 4);
            int bs = std::clamp(look.backpackStyle, 0, 3);
            int os = std::clamp(look.outfitStyle, 0, 3);
            setAtt("helmet", helmetMeshes[hs], look.hasHelmet);
            setAtt("helmet_accent", helmetAccentMeshes[hs],
                   look.hasHelmet);
            setAtt("backpack", backpackMeshes[bs], look.hasBackpack);
            setAtt("backpack_accent", backpackAccentMeshes[bs],
                   look.hasBackpack);
            setAtt("outfit", outfitMeshes[os], true);
            setAtt("outfit_accent", outfitAccentMeshes[os], true);
            // Emote preview: crossfade the anim node on change.
            if (showcase.emote.kind != showcaseEmote) {
                showcaseEmote = showcase.emote.kind;
                const AnimClip* clip = &idleClip;
                if (showcaseEmote == engine::lobby::EmoteKind::Wave)
                    clip = &waveClip;
                else if (showcaseEmote ==
                         engine::lobby::EmoteKind::Dance)
                    clip = &danceClip;
                else if (showcaseEmote == engine::lobby::EmoteKind::Sit)
                    clip = &sitClip;
                auto node = std::make_unique<ClipNode>(clip);
                if (character.anim.current)
                    character.anim.current =
                        std::make_unique<CrossfadeNode>(
                            std::move(character.anim.current),
                            std::move(node), 0.25f);
                else
                    character.anim.current = std::move(node);
                character.anim.currentName =
                    engine::lobby::emoteName(showcaseEmote);
            }
        }
        character.Update(dt);

        // Camera: fixed in front of the character (facing +X in Z-up
        // space => +X in render space), drag rotates the character.
        Vec3 centerZUp = character.ShowcaseCenter();
        float target[3];
        convertPoint(centerZUp, target);
        Camera camera;
        camera.aspect = device.aspect();
        // Settings FOV applies live here too, scaled around the
        // showcase framing (42deg at the 75deg default, so the
        // default view is unchanged; map uses the raw value).
        camera.fovY = DegToRad(std::clamp(
            showcase.cameraFovDegrees * impl_->settings.fov / 75.0f,
            30.0f, 60.0f));
        camera.nearZ = 2.0f;
        camera.farZ = 8000.0f;
        // Frame from actual bounds so placeholder and CoD4 body
        // both fill centre-frame regardless of scale/origin.
        float fit = character.ShowcaseDistance(
            RadToDeg(camera.fovY), 1.0f);
        float distance = std::clamp(
            std::max({showcase.cameraDistance, 240.0f, fit}),
            200.0f, 900.0f);
        camera.orbit(target, distance, showcase.cameraHeight, kPi * 0.5f);

        // Fill light from the camera so the front never goes black.
        renderer.lighting().clearDynamic();
        {
            const game::EnvironmentState& env =
                impl_->lobbyEnv.State();
            // Camera fill: full by day, warm porch-light at night
            // so the character never goes black after dark.
            const float fill =
                Lerp(0.85f, 1.10f, env.dayFactor);
            renderer.lighting().addOmni(
                camera.pos, 900.0f, 1.0f,
                Lerp(0.78f, 0.95f, env.dayFactor),
                Lerp(0.58f, 0.90f, env.dayFactor), fill);
        }

        renderer.setWorldUnitsPerMeter(100.0f); // showcase is cm
        renderer.skyEnabled() = true;
        renderer.renderShadowMap(scene, &character, 1, centerZUp, 320.0f);
        renderer.beginFrame(camera, elapsed);
        renderer.drawScene(scene);
        renderer.drawCharacter(character);
        renderer.endFrame(); // HDR post -> backbuffer

        // UI overlay quads (virtual -> window pixels).
        auto quads = DrawListToQuads(root->drawList(), kVirtualW, kVirtualH,
                                     textRenderer);
        ID3D11ShaderResourceView* atlasSrv = syncFontAtlas();
        std::vector<UiQuad> uiQuads;
        uiQuads.reserve(quads.size());
        float invScaleX = 1.0f / scaleX, invScaleY = 1.0f / scaleY;
        for (const Quad& q : quads)
            uiQuads.push_back(toUiQuad(q, invScaleX, invScaleY, atlasSrv));
        // UI quads draw after the post pass, so the colorblind
        // correction matrix never reaches them: daltonize lobby
        // UI colours on the CPU with the same settings.
        if (impl_->a11y.settings.colorblind !=
            accessibility::ColorblindMode::Off) {
            for (UiQuad& uq : uiQuads) {
                const ui::Color corrected =
                    accessibility::CorrectColorblind(
                        impl_->a11y.settings.colorblind,
                        {uq.color[0], uq.color[1], uq.color[2],
                         uq.color[3]},
                        impl_->a11y.settings.colorblindStrength);
                uq.color[0] = corrected.r;
                uq.color[1] = corrected.g;
                uq.color[2] = corrected.b;
            }
        }
        // Rain streaks over the showcase when weather is wet.
        {
            const float rain01 =
                impl_->lobbyEnv.State().rainIntensity01;
            if (rain01 > 0.02f && window.Width() > 0 &&
                window.Height() > 0) {
                const int streaks = int(rain01 * 130.0f);
                for (int i = 0; i < streaks; ++i) {
                    const float speed =
                        620.0f + float((i * 37) % 260);
                    float x = std::fmod(float(i * 173) +
                                            elapsed * 90.0f,
                                        float(window.Width()));
                    float y = std::fmod(float(i * 97) +
                                            elapsed * speed,
                                        float(window.Height() + 40)) -
                              40.0f;
                    UiQuad streak;
                    streak.x = x; streak.y = y;
                    streak.w = 2.0f; streak.h = 26.0f;
                    streak.color[0] = 0.65f;
                    streak.color[1] = 0.75f;
                    streak.color[2] = 0.90f;
                    streak.color[3] = 0.16f * rain01 + 0.05f;
                    uiQuads.push_back(streak);
                }
            }
        }
        renderer.drawUi(uiQuads.data(), (int)uiQuads.size());
        drawFrameStats(dt);
        {
            static int lobbyFrame = 0;
            if ((++lobbyFrame % 240) == 1) {
                const RenderStats& rs = renderer.stats();
                Log(LogLevel::Info,
                    "lobby draw: calls %d tris %d culled %d (frustum %d) "
                    "shadow %d uiQuads %zu cam %.0f %.0f %.0f centre %.0f %.0f %.0f "
                    "sun %.2f ambient %.2f %.2f %.2f exposure %.2f sky %.2f %.2f %.2f",
                    rs.drawCalls, rs.triangles, rs.culled,
                    rs.culledFrustum, rs.shadowDrawCalls, uiQuads.size(),
                    camera.pos[0], camera.pos[1], camera.pos[2],
                    centerZUp.x, centerZUp.y, centerZUp.z,
                    renderer.lighting().constants.sun.color[3],
                    renderer.lighting().constants.ambient[0],
                    renderer.lighting().constants.ambient[1],
                    renderer.lighting().constants.ambient[2],
                    renderer.post().exposure,
                    renderer.sky().zenithColor[0],
                    renderer.sky().zenithColor[1],
                    renderer.sky().zenithColor[2]);
            }
        }
        device.endFrame(); // Present
        platformInput.EndFrame();
    }
    if (mapMouseCaptured) window.SetMouseCapture(false);

    impl_->StopNet();
    Log(LogLevel::Info, "lobby: shutting down (%.1f fps avg)",
        timer.Fps());
    } // renderer destroyed here
    impl_->SaveProfileNow(lobby);
    impl_->audio.Shutdown();
    device.shutdown();
    window.Destroy();
    engine.Shutdown();
    return 0;
#endif
}

} // namespace ne::app
