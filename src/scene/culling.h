// culling.h - frustum construction and visibility tests.
// Planes are (normal, d) with inside = dot(n, p) + d >= 0.
#pragma once
#include "scene.h"
#include <array>

namespace ne {

struct Plane {
    Vec3 normal{0, 0, 1};
    float d = 0;
    float Distance(Vec3 p) const { return normal.Dot(p) + d; }
    Plane Normalized() const {
        float l = normal.Length();
        return l > 0 ? Plane{normal / l, d / l} : *this;
    }
};

struct Frustum {
    // left, right, bottom, top, near, far
    std::array<Plane, 6> planes{};

    // From view-projection (row-vector: clip = p * VP).
    static Frustum FromViewProjection(const Mat4& vp) {
        auto col = [&](int j) {
            return Vec4{vp.m[0][j], vp.m[1][j], vp.m[2][j], vp.m[3][j]};
        };
        Vec4 c0 = col(0), c1 = col(1), c2 = col(2), c3 = col(3);
        auto plane = [](Vec4 a, Vec4 b, float sign) {
            Vec4 v{a.x + sign * b.x, a.y + sign * b.y, a.z + sign * b.z, a.w + sign * b.w};
            return Plane{{v.x, v.y, v.z}, v.w}.Normalized();
        };
        Frustum f;
        f.planes[0] = plane(c3, c0, +1); // left:   x + w >= 0
        f.planes[1] = plane(c3, c0, -1); // right: -x + w >= 0
        f.planes[2] = plane(c3, c1, +1); // bottom: y + w >= 0
        f.planes[3] = plane(c3, c1, -1); // top:   -y + w >= 0
        f.planes[4] = Plane{{c2.x, c2.y, c2.z}, c2.w}.Normalized(); // near: z >= 0
        f.planes[5] = plane(c3, c2, -1); // far:   -z + w >= 0
        return f;
    }

    // Camera entity convenience: world transform + projection.
    static Frustum FromCamera(const Scene& scene, EntityId cam) {
        auto* c = scene.cameras.Get(cam);
        auto* t = scene.transforms.Get(cam);
        if (!c || !t) return {};
        // View = inverse of camera world (rigid + uniform-ish scale assumed).
        Mat4 rot = QuatToMat4(t->local.rotation);
        Mat4 view = Mat4::Identity();
        for (int i = 0; i < 3; ++i)
            for (int j = 0; j < 3; ++j) view.m[i][j] = rot.m[j][i];
        Vec3 p = scene.WorldPosition(cam);
        view.m[3][0] = -p.Dot({view.m[0][0], view.m[1][0], view.m[2][0]});
        view.m[3][1] = -p.Dot({view.m[0][1], view.m[1][1], view.m[2][1]});
        view.m[3][2] = -p.Dot({view.m[0][2], view.m[1][2], view.m[2][2]});
        return FromViewProjection(view * Mat4::Perspective(c->fovYDeg, c->aspect, c->zNear, c->zFar));
    }

    bool ContainsPoint(Vec3 p) const {
        for (auto& pl : planes) if (pl.Distance(p) < 0) return false;
        return true;
    }
    bool IntersectsSphere(Vec3 center, float radius) const {
        for (auto& pl : planes) if (pl.Distance(center) < -radius) return false;
        return true;
    }
    bool IntersectsBounds(const Bounds& b) const {
        for (auto& pl : planes) {
            // Positive vertex: farthest corner along the normal.
            Vec3 pv{pl.normal.x >= 0 ? b.maxs.x : b.mins.x,
                    pl.normal.y >= 0 ? b.maxs.y : b.mins.y,
                    pl.normal.z >= 0 ? b.maxs.z : b.mins.z};
            if (pl.Distance(pv) < 0) return false;
        }
        return true;
    }
};

// Visible mesh entities for one view, in scene order.
inline std::vector<EntityId> CullScene(const Scene& scene, const Frustum& frustum) {
    std::vector<EntityId> visible;
    for (EntityId e : scene.entities) {
        auto* mesh = scene.meshes.Get(e);
        if (!mesh || !mesh->visible) continue;
        if (frustum.IntersectsBounds(scene.WorldBounds(e)))
            visible.push_back(e);
    }
    return visible;
}

// Distance LOD pick: 0 = highest detail.
inline int PickLod(float distance, float lodBias, const float* thresholds, int count) {
    float d = distance * (1.0f + lodBias);
    for (int i = 0; i < count; ++i)
        if (d < thresholds[i]) return i;
    return count;
}

} // namespace ne
