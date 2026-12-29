// scene.h - entity/component scene graph with transform hierarchy.
// Entities are ids; components live in typed pools. Transforms form a
// tree (parent index), world matrices are resolved in one pass when
// parents precede children (enforced on reparent).
#pragma once
#include "../core/math.h"
#include <cstdint>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace ne {

using EntityId = uint32_t;
constexpr EntityId kInvalidEntity = 0xFFFFFFFFu;

// Quat -> rotation matrix (row-vector convention, matches Mat4).
inline Mat4 QuatToMat4(const Quat& q) {
    float x = q.x, y = q.y, z = q.z, w = q.w;
    Mat4 r = Mat4::Identity();
    r.m[0][0] = 1 - 2 * (y * y + z * z); r.m[0][1] = 2 * (x * y + z * w);     r.m[0][2] = 2 * (x * z - y * w);
    r.m[1][0] = 2 * (x * y - z * w);     r.m[1][1] = 1 - 2 * (x * x + z * z); r.m[1][2] = 2 * (y * z + x * w);
    r.m[2][0] = 2 * (x * z + y * w);     r.m[2][1] = 2 * (y * z - x * w);     r.m[2][2] = 1 - 2 * (x * x + y * y);
    return r;
}
inline Mat4 TransformToMat4(const Transform& t) {
    return Mat4::Scale(t.scale) * QuatToMat4(t.rotation) * Mat4::Translation(t.position);
}
inline Vec3 TransformPoint(const Mat4& m, Vec3 p) {
    return {p.x * m.m[0][0] + p.y * m.m[1][0] + p.z * m.m[2][0] + m.m[3][0],
            p.x * m.m[0][1] + p.y * m.m[1][1] + p.z * m.m[2][1] + m.m[3][1],
            p.x * m.m[0][2] + p.y * m.m[1][2] + p.z * m.m[2][2] + m.m[3][2]};
}

// ---- components (plain data; systems iterate pools) ------------------
struct NameComponent { std::string name; };
struct TransformComponent {
    Transform local;
    EntityId parent = kInvalidEntity;
    Mat4 world = Mat4::Identity();
    bool dirty = true;
};
struct MeshComponent {
    uint32_t meshId = 0;       // render mesh handle
    uint32_t materialId = 0;
    Bounds bounds{};           // local space
    float lodBias = 0.0f;
    bool visible = true;
    bool castShadow = true;
};
struct LightComponent {
    enum Type { Sun, Omni, Spot } type = Omni;
    Color color{1, 1, 1, 1};
    float intensity = 1.0f;
    float radius = 512.0f;     // omni/spot falloff range
    float spotAngleDeg = 45.0f;
    bool castShadow = false;
};
struct CameraComponent {
    float fovYDeg = 70.0f, aspect = 16.0f / 9.0f;
    float zNear = 1.0f, zFar = 100000.0f;
    bool active = false;
};

// Typed pool keyed by entity; sparse vector, -1 = absent.
template <typename T>
struct ComponentPool {
    std::vector<T> items;
    std::vector<int32_t> indexOf; // per entity slot
    void Ensure(EntityId e) { if (e >= indexOf.size()) indexOf.resize(e + 1, -1); }
    T& Add(EntityId e, T value = {}) {
        Ensure(e);
        if (indexOf[e] >= 0) { items[indexOf[e]] = std::move(value); return items[indexOf[e]]; }
        indexOf[e] = (int32_t)items.size();
        items.push_back(std::move(value));
        return items.back();
    }
    T* Get(EntityId e) { return (e < indexOf.size() && indexOf[e] >= 0) ? &items[indexOf[e]] : nullptr; }
    const T* Get(EntityId e) const { return (e < indexOf.size() && indexOf[e] >= 0) ? &items[indexOf[e]] : nullptr; }
    bool Has(EntityId e) const { return Get(e) != nullptr; }
    void Remove(EntityId e) { if (e < indexOf.size()) indexOf[e] = -1; } // tombstone; compact on save
};

struct Scene {
    std::vector<EntityId> entities;
    std::vector<EntityId> freeList;
    ComponentPool<NameComponent> names;
    ComponentPool<TransformComponent> transforms;
    ComponentPool<MeshComponent> meshes;
    ComponentPool<LightComponent> lights;
    ComponentPool<CameraComponent> cameras;
    EntityId nextId = 1;

    EntityId Create(const std::string& name = {}, EntityId parent = kInvalidEntity) {
        EntityId e = freeList.empty() ? nextId++ : freeList.back();
        if (!freeList.empty()) freeList.pop_back();
        entities.push_back(e);
        names.Add(e, {name});
        auto& t = transforms.Add(e);
        t.parent = parent; t.dirty = true;
        return e;
    }
    void Destroy(EntityId e) {
        // Children are orphaned to root (callers reparent first if needed).
        for (EntityId c : entities) {
            auto* t = transforms.Get(c);
            if (t && t->parent == e) { t->parent = kInvalidEntity; t->dirty = true; }
        }
        names.Remove(e); transforms.Remove(e); meshes.Remove(e);
        lights.Remove(e); cameras.Remove(e);
        entities.erase(std::remove(entities.begin(), entities.end(), e), entities.end());
        freeList.push_back(e);
    }
    EntityId Find(const std::string& name) const {
        for (EntityId e : entities) {
            auto* n = names.Get(e);
            if (n && n->name == name) return e;
        }
        return kInvalidEntity;
    }
    void SetParent(EntityId e, EntityId parent) {
        auto* t = transforms.Get(e);
        if (t) { t->parent = parent; t->dirty = true; }
    }
    void SetLocal(EntityId e, const Transform& local) {
        auto* t = transforms.Get(e);
        if (t) { t->local = local; t->dirty = true; }
    }
    // Resolve world matrices. Repeated passes handle any creation order;
    // depth is small (lobby/game hierarchies), so this stays cheap.
    void UpdateWorldTransforms() {
        for (int pass = 0; pass < 32; ++pass) {
            bool any = false;
            for (EntityId e : entities) {
                auto* t = transforms.Get(e);
                if (!t || !t->dirty) continue;
                if (t->parent == kInvalidEntity) {
                    t->world = TransformToMat4(t->local);
                    t->dirty = false;
                } else if (auto* p = transforms.Get(t->parent); p && !p->dirty) {
                    t->world = TransformToMat4(t->local) * p->world;
                    t->dirty = false;
                } else any = true;
            }
            if (!any) break;
        }
    }
    Vec3 WorldPosition(EntityId e) const {
        auto* t = transforms.Get(e);
        return t ? Vec3{t->world.m[3][0], t->world.m[3][1], t->world.m[3][2]} : Vec3{};
    }
    Bounds WorldBounds(EntityId e) const {
        auto* mesh = meshes.Get(e);
        auto* t = transforms.Get(e);
        if (!mesh || !t) return {};
        Vec3 c = TransformPoint(t->world, mesh->bounds.Center());
        float r = mesh->bounds.Radius();
        return {{c.x - r, c.y - r, c.z - r}, {c.x + r, c.y + r, c.z + r}};
    }
};

} // namespace ne
