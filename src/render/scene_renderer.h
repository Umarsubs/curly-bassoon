// scene_renderer.h - draws a Scene + skinned Characters into an HDR
// target, then post (tonemap) to the backbuffer, then UI quads.
//
// Coordinate bridge: scene/anim are Z-up right-handed (CoD units);
// the renderer/camera are Y-up. World matrices are converted with a
// rotation about X (x, y, z) -> (x, z, -y) at draw time, and the
// rasterizer uses FrontCounterClockwise to match the RH winding.
//
// Frame flow:
//   renderer.gatherLights(scene);            // optional, per frame
//   renderer.renderShadowMap(scene, chars);  // optional
//   renderer.beginFrame(camera, time);       // HDR + sky
//   renderer.drawScene(scene);
//   renderer.drawCharacter(character);       // body + attachments
//   renderer.endFrame();                     // post -> backbuffer
//   renderer.drawUi(quads, count);           // optional overlay
//   device.endFrame();                       // Present
//
// Performance (scene/perf.h via render/perf_plan.h): drawScene,
// drawCharacter and queueMesh/flushQueuedMeshes run frustum +
// distance culling over a spatial grid, pick a LOD per surface /
// character / prop (quality preset = LOD bias), and draw in
// material batches (material state bound once per batch). A mesh
// with no registered LOD variant (addMeshLod) draws its LOD0 mesh
// at every LOD, degenerate bounds always draw, and
// setPerfEnabled(false) restores the draw-everything fallback;
// drawMesh stays immediate for viewmodels/fx. Frame cull stats +
// the GPU memory report are exposed for the F4 overlay
// (perfOverlayLines()).
//
// Graphics quality (ne::GraphicsQuality: shadow map size/PCF,
// SSAO-lite/contact, bloom, motion blur, resolution scale) is
// applied live via setGraphicsQuality() - shadow/bloom/HDR targets
// are recreated in place, no device restart. resize() takes the
// OUTPUT (window) size; the HDR/depth/bloom targets live at
// output * resolutionScale and post upscales to the backbuffer,
// while drawUi always works in output pixels.
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <memory>
#include <string>
#include <unordered_set>
#include <utility>
#include <vector>

#include "../anim/character.h"
#include "../core/graphics_quality.h"
#include "../scene/scene.h"
#include "camera.h"
#include "lighting.h"
#include "material.h"
#include "mesh.h"
#include "perf_plan.h"
#include "post.h"
#include "render_device.h"
#include "shaders.h"

namespace ne::render {

// Mirrors cbuffer SkinCB (b4) / ShadowCB (b5) / SkyCB (b2) / UiCB (b0).
struct SkinConstants { Mat4 bones[128]; };
struct ShadowConstants {
    Mat4 lightViewProj = Mat4::identity();
    float params[4] = {0, 0, 0.0015f, 0}; // texel xy, bias, strength
    float extra[4] = {2, 0, 0, 0};         // x PCF radius in texels
};
struct SkyConstants {
    Mat4 invViewProj = Mat4::identity();
    float sunDirection[4] = {-0.5f, -0.8f, 0.3f, 0};
    float zenithColor[4]  = {0.18f, 0.32f, 0.55f, 1};
    float horizonColor[4] = {0.62f, 0.68f, 0.75f, 1};
    float groundColor[4]  = {0.16f, 0.14f, 0.12f, 1};
    float sunColor[4]     = {1.2f, 1.1f, 0.95f, 6.0f};
    float cameraPos[4]    = {0, 0, 0, 1};
};
struct UiConstants { float viewport[4] = {0, 0, 0, 0}; };
struct UiVertex { float pos[2]; float uv[2]; float color[4]; };
struct UiQuad {
    float x = 0, y = 0, w = 0, h = 0;          // pixels, top-left origin
    float uv[4] = {0, 0, 1, 1};                // u0 v0 u1 v1
    float color[4] = {1, 1, 1, 1};
    ID3D11ShaderResourceView* texture = nullptr; // null = solid color
    bool sdf = false; // true: texture is the font SDF atlas (uiSdf PS)
};
struct RenderStats {
    int drawCalls = 0, triangles = 0, culled = 0;
    // Perf plan (scene/perf.h): per-frame cull/LOD/batch totals.
    int culledFrustum = 0, culledDistance = 0;
    int batches = 0;       // material batches executed
    int materialBinds = 0; // state binds (<= drawCalls when batched)
    int lodCounts[4] = {0, 0, 0, 0};
    // Shadow pass: casters drawn / culled by the light-frustum
    // plan (perfplan::PlanShadowCasters), depth triangles drawn.
    int shadowDrawCalls = 0, shadowCulled = 0, shadowTriangles = 0;
};

// ---- matrix helpers ---------------------------------------------------
inline Mat4 toRender(const ne::Mat4& m) {
    Mat4 r; std::memcpy(r.m, m.m, sizeof(r.m)); return r;
}
// Z-up RH -> Y-up: (x, y, z) -> (x, z, -y), row-vector form.
inline Mat4 zUpToYUp() {
    Mat4 a = Mat4::identity();
    a.m[1][1] = 0; a.m[1][2] = -1;
    a.m[2][1] = 1; a.m[2][2] = 0;
    return a;
}
inline Mat4 convertWorld(const ne::Mat4& worldZUp) {
    return mul(toRender(worldZUp), zUpToYUp());
}
inline void convertPoint(Vec3 p, float out[3]) {
    out[0] = p.x; out[1] = p.z; out[2] = -p.y;
}
inline Mat4 transpose(const Mat4& m) {
    Mat4 r;
    for (int i = 0; i < 4; ++i)
        for (int j = 0; j < 4; ++j) r.m[i][j] = m.m[j][i];
    return r;
}
// General 4x4 inverse (Gauss-Jordan); identity if singular.
inline Mat4 inverse(const Mat4& in) {
    float a[4][8] = {};
    for (int i = 0; i < 4; ++i) {
        for (int j = 0; j < 4; ++j) a[i][j] = in.m[i][j];
        a[i][4 + i] = 1.0f;
    }
    for (int col = 0, row = 0; col < 4 && row < 4; ++col, ++row) {
        int pivot = row;
        for (int i = row + 1; i < 4; ++i)
            if (std::fabs(a[i][col]) > std::fabs(a[pivot][col])) pivot = i;
        if (std::fabs(a[pivot][col]) < 1e-12f) return Mat4::identity();
        if (pivot != row)
            for (int j = 0; j < 8; ++j) std::swap(a[pivot][j], a[row][j]);
        float inv = 1.0f / a[row][col];
        for (int j = 0; j < 8; ++j) a[row][j] *= inv;
        for (int i = 0; i < 4; ++i) {
            if (i == row) continue;
            float f = a[i][col];
            for (int j = 0; j < 8; ++j) a[i][j] -= f * a[row][j];
        }
    }
    Mat4 r;
    for (int i = 0; i < 4; ++i)
        for (int j = 0; j < 4; ++j) r.m[i][j] = a[i][4 + j];
    return r;
}

class SceneRenderer {
public:
    bool init(RenderDevice& device, std::string* error = nullptr) {
        device_ = &device;
        ID3D11Device* dev = device.device();
        if (!shaders_.build(dev, error)) return false;
        if (!buildDepthPrograms(dev, error)) return false;
        if (!frameCb_.create(dev) || !objectCb_.create(dev) ||
            !skinCb_.create(dev) || !shadowCb_.create(dev) ||
            !skyCb_.create(dev) || !uiCb_.create(dev))
            return false;
        if (!lighting_.create(dev)) return false;
        if (!post_.create(dev, error)) return false;

        whiteTex_   = makeSolidTexture(dev, 255, 255, 255, 255);
        normalTex_  = makeSolidTexture(dev, 128, 128, 255, 255);
        blackTex_   = makeSolidTexture(dev, 0, 0, 0, 255);
        if (!whiteTex_ || !normalTex_ || !blackTex_) return false;

        // RH scene winding -> counter-clockwise front faces.
        D3D11_RASTERIZER_DESC rd{};
        rd.FillMode = D3D11_FILL_SOLID;
        rd.CullMode = D3D11_CULL_BACK;
        rd.FrontCounterClockwise = TRUE;
        rd.DepthClipEnable = TRUE;
        if (FAILED(dev->CreateRasterizerState(&rd, &rasterCull_))) return false;
        rd.CullMode = D3D11_CULL_NONE;
        if (FAILED(dev->CreateRasterizerState(&rd, &rasterDoubleSided_)))
            return false;
        rd.CullMode = D3D11_CULL_BACK;
        rd.DepthBias = 100;              // shadow acne guard
        rd.SlopeScaledDepthBias = 1.5f;
        if (FAILED(dev->CreateRasterizerState(&rd, &rasterShadow_))) return false;

        D3D11_SAMPLER_DESC sd{};
        sd.Filter = D3D11_FILTER_COMPARISON_MIN_MAG_LINEAR_MIP_POINT;
        sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_BORDER;
        sd.BorderColor[0] = sd.BorderColor[1] = sd.BorderColor[2] =
            sd.BorderColor[3] = 1.0f;
        sd.ComparisonFunc = D3D11_COMPARISON_LESS_EQUAL;
        sd.MaxLOD = D3D11_FLOAT32_MAX;
        if (FAILED(dev->CreateSamplerState(&sd, &shadowSampler_))) return false;

        D3D11_BLEND_DESC bd{};
        auto& rt = bd.RenderTarget[0];
        rt.BlendEnable = TRUE;
        rt.SrcBlend = D3D11_BLEND_SRC_ALPHA;
        rt.DestBlend = D3D11_BLEND_INV_SRC_ALPHA;
        rt.BlendOp = D3D11_BLEND_OP_ADD;
        rt.SrcBlendAlpha = D3D11_BLEND_ONE;
        rt.DestBlendAlpha = D3D11_BLEND_INV_SRC_ALPHA;
        rt.BlendOpAlpha = D3D11_BLEND_OP_ADD;
        rt.RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
        if (FAILED(dev->CreateBlendState(&bd, &uiBlend_))) return false;

        D3D11_DEPTH_STENCIL_DESC dd{};
        dd.DepthEnable = FALSE;
        dd.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ZERO;
        if (FAILED(dev->CreateDepthStencilState(&dd, &depthOff_))) return false;
        dd.DepthEnable = TRUE;
        dd.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ZERO;
        dd.DepthFunc = D3D11_COMPARISON_LESS_EQUAL;
        if (FAILED(dev->CreateDepthStencilState(&dd, &depthSky_))) return false;

        sd = {};
        sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
        sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
        sd.MaxLOD = D3D11_FLOAT32_MAX;
        if (FAILED(dev->CreateSamplerState(&sd, &uiSampler_))) return false;

        applyGraphicsToPost();
        uint32_t shadowSize = graphics_.ShadowMapSize();
        if (shadowSize == 0) shadowSize = 512; // off: inert placeholder
        shadowMap_ = device.createDepthTarget(shadowSize, shadowSize,
                                              true, 1);
        if (!shadowMap_.valid()) return false;
        return resize(device.width(), device.height());
    }

    // Recreate HDR + depth + bloom at output * resolutionScale
    // (call on window resize; setGraphicsQuality calls it when the
    // scale changes). No-op when the render size is unchanged.
    bool resize(uint32_t outputWidth, uint32_t outputHeight) {
        if (!device_ || outputWidth == 0 || outputHeight == 0)
            return false;
        outputWidth_ = outputWidth;
        outputHeight_ = outputHeight;
        uint32_t w = graphics_.RenderWidth(outputWidth);
        uint32_t h = graphics_.RenderHeight(outputHeight);
        if (hdr_.valid() && w == width_ && h == height_) return true;
        width_ = w; height_ = h;
        hdr_ = device_->createRenderTarget(w, h,
                                           DXGI_FORMAT_R16G16B16A16_FLOAT, true);
        // 1x depth: matches HDR and is post-sampleable (SSAO/blur).
        depth_ = device_->createDepthTarget(w, h, true, 1);
        bool bloomOk = post_.resize(*device_, w, h);
        hasPrevViewProj_ = false; // reprojection across a resize smears
        return hdr_.valid() && depth_.valid() && bloomOk;
    }

    // Apply quality live: shadow map size/PCF, SSAO, bloom, motion
    // blur and resolution scale all take effect next frame. Only
    // MSAA is excluded (swapchain, next launch). Returns false if a
    // target recreation failed (previous targets kept where possible).
    bool setGraphicsQuality(const GraphicsQuality& quality) {
        GraphicsQuality q = quality;
        q.ClampAll();
        const bool scaleChanged =
            q.resolutionScale != graphics_.resolutionScale;
        graphics_ = q;
        applyGraphicsToPost();
        bool ok = true;
        uint32_t shadowSize = graphics_.ShadowMapSize();
        if (device_ && shadowSize > 0 &&
            (!shadowMap_.valid() || shadowMap_.width != shadowSize)) {
            DepthTarget next = device_->createDepthTarget(
                shadowSize, shadowSize, true, 1);
            if (next.valid()) shadowMap_ = std::move(next);
            else ok = false;
        }
        if (!graphics_.ShadowsEnabled())
            shadowConstants_.params[3] = 0.0f; // strength off now
        if (scaleChanged && outputWidth_ > 0)
            ok = resize(outputWidth_, outputHeight_) && ok;
        return ok;
    }
    const GraphicsQuality& graphicsQuality() const { return graphics_; }
    // World units per metre for SSAO radius (lobby showcase is
    // centimetres = 100, map scene is metres = 1).
    void setWorldUnitsPerMeter(float units) {
        if (units > 0.0f && units != worldUnitsPerMeter_) {
            worldUnitsPerMeter_ = units;
            applyGraphicsToPost();
        }
    }
    uint32_t outputWidth() const { return outputWidth_; }
    uint32_t outputHeight() const { return outputHeight_; }
    uint32_t renderWidth() const { return width_; }
    uint32_t renderHeight() const { return height_; }
    uint32_t shadowMapSize() const { return shadowMap_.width; }

    // ---- resource registry (ids are 1-based; 0 = none) ----------------
    uint32_t addMesh(Mesh&& mesh, bool skinned = false,
                     const std::string& name = "") {
        meshes_.push_back({std::move(mesh), skinned, name});
        return (uint32_t)meshes_.size();
    }
    // Register a decimated variant for LOD 1..3 of a base mesh.
    // Returns the variant's mesh id (0 if the base id is invalid).
    // Without a variant, that LOD draws the base (LOD0) mesh.
    uint32_t addMeshLod(uint32_t baseMeshId, int lod, Mesh&& mesh,
                        const std::string& name = "") {
        if (!this->mesh(baseMeshId)) return 0;
        bool skinned = meshes_[baseMeshId - 1].skinned;
        uint32_t variantId = addMesh(std::move(mesh), skinned, name);
        lodVariants_.Register((int)baseMeshId, lod, (int)variantId);
        return variantId;
    }
    // Perf plan toggle: false = fallback (draw everything, LOD0,
    // still material-batched). Default on.
    void setPerfEnabled(bool enabled) { perfEnabled_ = enabled; }
    bool perfEnabled() const { return perfEnabled_; }
    const perf::CullStats& perfStats() const { return frameCull_; }
    void setMemoryBudgetBytes(int64_t bytes) {
        memoryBudgetBytes_ = bytes;
        memoryCacheKey_ = 0; // rebuild report with the new budget
    }
    uint32_t addMaterial(Material&& material) {
        auto m = std::make_unique<Material>(std::move(material));
        if (!m->shader) m->shader = &shaders_.lit;
        if (!m->baseColorTex)  m->baseColorTex = whiteTex_;
        if (!m->normalTex)     m->normalTex = normalTex_;
        if (!m->roughMetalTex) m->roughMetalTex = whiteTex_;
        if (!m->emissiveTex)   m->emissiveTex = blackTex_;
        m->createStates(device_->device());
        materials_.push_back(std::move(m));
        return (uint32_t)materials_.size();
    }
    Material* material(uint32_t id) {
        return id >= 1 && id <= materials_.size() ? materials_[id - 1].get()
                                                  : nullptr;
    }
    Mesh* mesh(uint32_t id) {
        return id >= 1 && id <= meshes_.size() ? &meshes_[id - 1].mesh : nullptr;
    }

    Lighting& lighting() { return lighting_; }
    PostConstants& post() { return post_.constants; }
    SkyConstants& sky() { return skyConstants_; }
    bool& skyEnabled() { return skyEnabled_; }
    const RenderStats& stats() const { return stats_; }

    // Fill dynamic lights from scene LightComponents (sun replaces the
    // configured sun). Call before beginFrame; clears previous dynamics.
    void gatherLights(Scene& scene) {
        scene.UpdateWorldTransforms();
        lighting_.clearDynamic();
        for (EntityId e : scene.entities) {
            auto* light = scene.lights.Get(e);
            auto* t = scene.transforms.Get(e);
            if (!light || !t) continue;
            float pos[3];
            convertPoint(scene.WorldPosition(e), pos);
            // Light shines along local -Z (row 2 of the world matrix).
            Vec3 dirZUp{-t->world.m[2][0], -t->world.m[2][1], -t->world.m[2][2]};
            float dir[3];
            convertPoint(dirZUp.Normalized(), dir);
            const Color& c = light->color;
            switch (light->type) {
                case LightComponent::Sun:
                    lighting_.setSun(dir[0], dir[1], dir[2],
                                     c.r, c.g, c.b, light->intensity);
                    break;
                case LightComponent::Omni:
                    lighting_.addOmni(pos, light->radius,
                                      c.r, c.g, c.b, light->intensity);
                    break;
                case LightComponent::Spot:
                    lighting_.addSpot(pos, dir, light->radius,
                                      light->spotAngleDeg * 0.8f,
                                      light->spotAngleDeg,
                                      c.r, c.g, c.b, light->intensity);
                    break;
            }
        }
    }

    // Sun shadow map over a sphere (center/radius in scene Z-up units).
    // Alpha-tested casters render opaque here (known limitation).
    void renderShadowMap(Scene& scene, const Character* characters = nullptr,
                         int characterCount = 0,
                         Vec3 centerZUp = {}, float radius = 2000.0f) {
        resetStatsIfPending();
        if (!graphics_.ShadowsEnabled() || !shadowMap_.valid()) {
            shadowConstants_.params[3] = 0.0f; // lit pass: no shadow
            return;
        }
        auto* ctx = device_->context();
        float center[3];
        convertPoint(centerZUp, center);
        const float* sunDir = lighting_.constants.sun.direction;
        float eye[3] = {center[0] - sunDir[0] * radius,
                        center[1] - sunDir[1] * radius,
                        center[2] - sunDir[2] * radius};
        Mat4 view = lookAt(eye, center);
        Mat4 proj = ortho(radius, radius, 1.0f, radius * 3.0f);
        shadowConstants_.lightViewProj = mul(view, proj);
        shadowConstants_.params[0] = 1.0f / (float)shadowMap_.width;
        shadowConstants_.params[1] = 1.0f / (float)shadowMap_.height;
        shadowConstants_.params[2] = graphics_.ShadowDepthBias();
        shadowConstants_.params[3] = graphics_.ShadowStrength();
        shadowConstants_.extra[0] = (float)graphics_.ShadowPcfRadius();

        ID3D11ShaderResourceView* nullSrv = nullptr;
        ctx->PSSetShaderResources(4, 1, &nullSrv); // unbind before writing
        ctx->OMSetRenderTargets(0, nullptr, shadowMap_.dsv.Get());
        D3D11_VIEWPORT vp{0, 0, (float)shadowMap_.width,
                          (float)shadowMap_.height, 0, 1};
        ctx->RSSetViewports(1, &vp);
        ctx->RSSetState(rasterShadow_.Get());
        device_->clearDepth(shadowMap_);
        shadowCb_.update(ctx, shadowConstants_);
        shadowCb_.bindVS(ctx, 5);

        // Shadow-pass culling: only casters intersecting the light
        // ortho box draw, at a shadow LOD picked from the shadow
        // centre (perfplan::PlanShadowCasters). Before this, every
        // map surface drew into the shadow map and clipping threw
        // almost all of it away. perfEnabled=false draws all LOD0.
        scene.UpdateWorldTransforms();
        std::vector<EntityId> casterEntities;
        std::vector<perfplan::ShadowCasterItem> casterItems;
        for (EntityId e : scene.entities) {
            auto* mc = scene.meshes.Get(e);
            auto* t = scene.transforms.Get(e);
            if (!mc || !t || !mc->visible || !mc->castShadow) continue;
            Mesh* m = mesh(mc->meshId);
            if (!m || !m->valid() || meshes_[mc->meshId - 1].skinned)
                continue;
            auto* name = scene.names.Get(e);
            perfplan::ShadowCasterItem item;
            item.id = (int)casterEntities.size();
            item.boundsMeters = perfplan::ScaleBounds(
                scene.WorldBounds(e), worldUnitsPerMeter_);
            item.category = perfplan::ClassifySurface(
                name ? name->name : std::string());
            item.triangles = (int)m->indexCount / 3;
            casterEntities.push_back(e);
            casterItems.push_back(item);
        }
        const Vec3 centerMeters =
            centerZUp / std::max(worldUnitsPerMeter_, 1e-6f);
        const float radiusMeters =
            radius / std::max(worldUnitsPerMeter_, 1e-6f);
        perfplan::ShadowPlan shadowPlan = perfplan::PlanShadowCasters(
            casterItems, shadowConstants_.lightViewProj,
            worldUnitsPerMeter_, centerMeters, radiusMeters,
            perfEnabled_);
        stats_.shadowCulled += shadowPlan.culledFrustum +
                               shadowPlan.culledDistance;
        depthRigid_.bind(ctx);
        for (const perfplan::ShadowCaster& caster : shadowPlan.casters) {
            EntityId e = casterEntities[(size_t)caster.id];
            auto* mc = scene.meshes.Get(e);
            auto* t = scene.transforms.Get(e);
            Mesh* m = mesh((uint32_t)lodVariants_.Resolve(
                (int)mc->meshId, caster.lod));
            if (!m || !m->valid()) continue;
            bindObject(convertWorld(t->world));
            m->draw(ctx);
            ++stats_.drawCalls;
            ++stats_.shadowDrawCalls;
            stats_.shadowTriangles += (int)m->indexCount / 3;
        }
        // Characters: same light-frustum test on the body bounds
        // (attachments share the body's verdict - they are within
        // its silhouette for shadow purposes).
        std::vector<perfplan::ShadowCasterItem> charItems;
        for (int i = 0; i < characterCount; ++i) {
            const Character& ch = characters[i];
            if (!ch.visible) continue;
            Vec3 c = ch.bounds.Center();
            Vec3 centre = ch.transform.position + c;
            float r = ch.bounds.Radius();
            ne::Bounds worldBounds{
                {centre.x - r, centre.y - r, centre.z - r},
                {centre.x + r, centre.y + r, centre.z + r}};
            perfplan::ShadowCasterItem item;
            item.id = i;
            item.boundsMeters = perfplan::ScaleBounds(
                worldBounds, worldUnitsPerMeter_);
            item.category = perf::LodCategory::Character;
            Mesh* m = mesh(ch.bodyMeshId);
            item.triangles = m ? (int)m->indexCount / 3 : 0;
            charItems.push_back(item);
        }
        perfplan::ShadowPlan charPlan = perfplan::PlanShadowCasters(
            charItems, shadowConstants_.lightViewProj,
            worldUnitsPerMeter_, centerMeters, radiusMeters,
            perfEnabled_);
        stats_.shadowCulled += charPlan.culledFrustum +
                               charPlan.culledDistance;
        for (const perfplan::ShadowCaster& caster : charPlan.casters) {
            const Character& ch = characters[caster.id];
            Mesh* m = mesh((uint32_t)lodVariants_.Resolve(
                (int)ch.bodyMeshId, caster.lod));
            if (m && m->valid()) {
                bindSkin(ch);
                depthSkinned_.bind(ctx);
                m->draw(ctx);
                ++stats_.drawCalls;
                ++stats_.shadowDrawCalls;
                stats_.shadowTriangles += (int)m->indexCount / 3;
            }
            for (auto& a : ch.attachments) {
                if (!perfplan::ShouldDrawAttachment(a.name, caster.lod))
                    continue;
                Mesh* am = mesh((uint32_t)lodVariants_.Resolve(
                    (int)a.meshId, caster.lod));
                if (!a.visible || !am || !am->valid()) continue;
                bindObject(convertWorld(ch.AttachmentWorld(a)));
                depthRigid_.bind(ctx);
                am->draw(ctx);
                ++stats_.drawCalls;
                ++stats_.shadowDrawCalls;
                stats_.shadowTriangles += (int)am->indexCount / 3;
            }
        }
    }

    void beginFrame(const Camera& camera, float time) {
        auto* ctx = device_->context();
        resetStatsIfPending(); // shadow pass may already have counted
        camera_ = camera;
        device_->bindTarget(hdr_, &depth_);
        const float clear[4] = {0.18f, 0.32f, 0.55f, 1.0f}; // sky blue: never black
        device_->clearTarget(hdr_, clear);
        device_->clearDepth(depth_);

        FrameConstants fc = camera.frameConstants(time);
        viewProj_ = fc.viewProj;
        proj_ = fc.proj;
        if (!hasPrevViewProj_) {
            prevViewProj_ = viewProj_;
            hasPrevViewProj_ = true;
        }
        frameCb_.update(ctx, fc);
        frameCb_.bindVS(ctx, 0);
        frameCb_.bindPS(ctx, 0);
        lighting_.bind(ctx); // b3
        shadowCb_.update(ctx, shadowConstants_);
        shadowCb_.bindPS(ctx, 5);
        ID3D11ShaderResourceView* shadowSrv = shadowMap_.srv.Get();
        ctx->PSSetShaderResources(4, 1, &shadowSrv);
        ID3D11SamplerState* sampler = shadowSampler_.Get();
        ctx->PSSetSamplers(1, 1, &sampler);

        if (skyEnabled_) drawSky(fc);
    }

    // Scene surfaces through the perf plan: classify by entity
    // name (terrain/props/buildings/...), grid + frustum +
    // distance cull, LOD pick per surface, material batches.
    void drawScene(Scene& scene) {
        scene.UpdateWorldTransforms();
        std::vector<EntityId> entities;
        std::vector<perfplan::DrawItem> items;
        for (EntityId e : scene.entities) {
            auto* mc = scene.meshes.Get(e);
            auto* t = scene.transforms.Get(e);
            if (!mc || !t || !mc->visible) continue;
            Mesh* m = mesh(mc->meshId);
            Material* mat = material(mc->materialId);
            auto* name = scene.names.Get(e);
            perfplan::DrawItem item;
            item.id = (int)entities.size();
            item.boundsMeters = perfplan::ScaleBounds(
                scene.WorldBounds(e), worldUnitsPerMeter_);
            item.category = perfplan::ClassifySurface(
                name ? name->name : std::string());
            item.materialId = (int)mc->materialId;
            item.meshId = (int)mc->meshId;
            item.triangles = m ? (int)m->indexCount / 3 : 0;
            item.transparent =
                mat && (mat->blend == BlendMode::Transparent ||
                        mat->blend == BlendMode::Additive);
            entities.push_back(e);
            items.push_back(item);
        }
        perf::CullResult plan = runPlan(scenePlanner_, std::move(items));
        auto* ctx = device_->context();
        for (const perf::DrawBatch& batch : plan.batches) {
            Material* mat = material((uint32_t)batch.materialId);
            if (!mat) continue;
            bindMaterial(mat); // once per batch, not per surface
            ++stats_.materialBinds;
            for (int id : batch.itemIds) {
                EntityId e = entities[(size_t)id];
                auto* mc = scene.meshes.Get(e);
                auto* t = scene.transforms.Get(e);
                Mesh* m = mesh((uint32_t)lodVariants_.Resolve(
                    (int)mc->meshId, batch.lod));
                if (!m || !m->valid()) continue;
                bindObject(convertWorld(t->world));
                m->draw(ctx);
                ++stats_.drawCalls;
                stats_.triangles += (int)m->indexCount / 3;
            }
        }
    }

    // Skinned body (pose.skinning must be evaluated: Character::Update)
    // plus rigid bone attachments (head, weapon, backpack...). Body
    // draws per surface range when bodySurfaces is filled (decoded
    // xmodel materials), else one whole-mesh draw. A range with no
    // material of its own falls back to bodyMaterialId.
    //
    // Perf: one Character-category item per surface (shared body
    // bounds) - a far/off-screen bot is culled whole, surfaces
    // batch by material, and at LOD3 small attachments are shed
    // (head stays). LOD variant meshes apply to the whole-mesh
    // path and to attachments; surface ranges index the LOD0 mesh,
    // so ranged bodies keep drawing it (fallback) at every LOD.
    void drawCharacter(const Character& ch) {
        if (!ch.visible) return;
        auto* ctx = device_->context();
        Mesh* body = mesh(ch.bodyMeshId);
        Material* fallback = material(ch.bodyMaterialId);
        // World bounds: local centre offset from the placement
        // (same approximation as Character::ShowcaseCenter).
        Vec3 c = ch.bounds.Center();
        Vec3 centre = ch.transform.position + c;
        float r = ch.bounds.Radius();
        ne::Bounds worldBounds{{centre.x - r, centre.y - r, centre.z - r},
                           {centre.x + r, centre.y + r, centre.z + r}};
        std::vector<perfplan::DrawItem> items;
        if (body && body->valid()) {
            if (ch.bodySurfaces.empty()) {
                if (fallback) {
                    perfplan::DrawItem item;
                    item.id = 0;
                    item.boundsMeters = perfplan::ScaleBounds(
                        worldBounds, worldUnitsPerMeter_);
                    item.category = perf::LodCategory::Character;
                    item.materialId = (int)ch.bodyMaterialId;
                    item.meshId = (int)ch.bodyMeshId;
                    item.triangles = (int)body->indexCount / 3;
                    items.push_back(item);
                }
            } else {
                for (size_t i = 0; i < ch.bodySurfaces.size(); ++i) {
                    const BodySurface& surface = ch.bodySurfaces[i];
                    if (surface.indexCount == 0) continue;
                    uint32_t matId = surface.materialId
                                         ? surface.materialId
                                         : ch.bodyMaterialId;
                    if (!material(matId)) continue;
                    perfplan::DrawItem item;
                    item.id = (int)i;
                    item.boundsMeters = perfplan::ScaleBounds(
                        worldBounds, worldUnitsPerMeter_);
                    item.category = perf::LodCategory::Character;
                    item.materialId = (int)matId;
                    item.meshId = (int)ch.bodyMeshId;
                    item.triangles = (int)surface.indexCount / 3;
                    items.push_back(item);
                }
            }
        }
        int lod = 0;
        if (!items.empty()) {
            perf::CullResult plan;
            if (ch.alwaysDraw) {
                // Showcase: draw every surface at LOD0, no culling.
                for (const auto& item : items) {
                    perf::VisibleItem v; v.id = item.id; v.lod = 0;
                    plan.visible.push_back(v);
                }
                perf::DrawBatch batch; batch.lod = 0;
                // one batch per material to keep binds correct
                for (const auto& item : items) {
                    bool found = false;
                    for (auto& b : plan.batches)
                        if (b.materialId == item.materialId) {
                            b.itemIds.push_back(item.id); found = true; break;
                        }
                    if (!found) {
                        perf::DrawBatch b; b.lod = 0;
                        b.materialId = item.materialId;
                        b.itemIds.push_back(item.id);
                        plan.batches.push_back(std::move(b));
                    }
                }
            } else {
                plan = runPlan(characterPlanner_, std::move(items));
                if (plan.visible.empty()) return; // bot culled whole
                lod = plan.visible.front().lod;
            }
            // Opaque/alpha-test first (depth write), transparent
            // last: accessories_alpha must not draw before the body
            // it sits on or back gear shows through the torso.
            std::stable_sort(plan.batches.begin(), plan.batches.end(),
                [&](const perf::DrawBatch& a, const perf::DrawBatch& b) {
                    auto transp = [&](const perf::DrawBatch& batch) {
                        Material* m = material((uint32_t)batch.materialId);
                        return m && (m->blend == BlendMode::Transparent ||
                                     m->blend == BlendMode::Additive);
                    };
                    return !transp(a) && transp(b);
                });
            bindSkin(ch);
            for (const perf::DrawBatch& batch : plan.batches) {
                Material* mat = material((uint32_t)batch.materialId);
                if (!mat) continue;
                bindMaterial(mat);
                ++stats_.materialBinds;
                shaders_.skinned.bind(ctx); // override lit VS/PS/layout
                for (int id : batch.itemIds) {
                    if (ch.bodySurfaces.empty()) {
                        Mesh* m = mesh((uint32_t)lodVariants_.Resolve(
                            (int)ch.bodyMeshId, batch.lod));
                        if (!m || !m->valid()) continue;
                        m->draw(ctx);
                        ++stats_.drawCalls;
                        stats_.triangles += (int)m->indexCount / 3;
                    } else {
                        const BodySurface& surface =
                            ch.bodySurfaces[(size_t)id];
                        body->drawRange(ctx, surface.firstIndex,
                                        surface.indexCount);
                        ++stats_.drawCalls;
                        stats_.triangles +=
                            (int)surface.indexCount / 3;
                    }
                }
            }
        }
        for (auto& a : ch.attachments) {
            if (!perfplan::ShouldDrawAttachment(a.name, lod)) continue;
            Mesh* m = mesh((uint32_t)lodVariants_.Resolve(
                (int)a.meshId, lod));
            Material* mat = material(a.materialId);
            if (!a.visible || !m || !m->valid() || !mat) continue;
            bindObject(convertWorld(ch.AttachmentWorld(a)));
            bindMaterial(mat);
            ++stats_.materialBinds;
            m->draw(ctx);
            ++stats_.drawCalls;
            stats_.triangles += (int)m->indexCount / 3;
        }
    }

    // Queued rigid meshes (bots' mannequin parts, editor props,
    // loot...): cull/LOD/batch together at flushQueuedMeshes().
    // boundsZUp is the world-space box for culling; omit it (or
    // pass degenerate bounds) for the always-draw fallback.
    void queueMesh(uint32_t meshId, uint32_t materialId,
                   const ne::Mat4& worldZUp,
                   perf::LodCategory category =
                       perf::LodCategory::Prop,
                   const ne::Bounds& boundsZUp = {}) {
        queue_.push_back({meshId, materialId, worldZUp, category,
                          boundsZUp});
    }
    void flushQueuedMeshes() {
        if (queue_.empty()) return;
        std::vector<perfplan::DrawItem> items;
        items.reserve(queue_.size());
        for (size_t i = 0; i < queue_.size(); ++i) {
            const QueuedMesh& q = queue_[i];
            Mesh* m = mesh(q.meshId);
            Material* mat = material(q.materialId);
            perfplan::DrawItem item;
            item.id = (int)i;
            item.boundsMeters = perfplan::ScaleBounds(
                q.boundsZUp, worldUnitsPerMeter_);
            item.category = q.category;
            item.materialId = (int)q.materialId;
            item.meshId = (int)q.meshId;
            item.triangles = m ? (int)m->indexCount / 3 : 0;
            item.transparent =
                mat && (mat->blend == BlendMode::Transparent ||
                        mat->blend == BlendMode::Additive);
            items.push_back(item);
        }
        perf::CullResult plan = runPlan(queuePlanner_, std::move(items));
        auto* ctx = device_->context();
        for (const perf::DrawBatch& batch : plan.batches) {
            Material* mat = material((uint32_t)batch.materialId);
            if (!mat) continue;
            bindMaterial(mat); // once per batch
            ++stats_.materialBinds;
            for (int id : batch.itemIds) {
                const QueuedMesh& q = queue_[(size_t)id];
                Mesh* m = mesh((uint32_t)lodVariants_.Resolve(
                    (int)q.meshId, batch.lod));
                if (!m || !m->valid()) continue;
                bindObject(convertWorld(q.worldZUp));
                m->draw(ctx);
                ++stats_.drawCalls;
                stats_.triangles += (int)m->indexCount / 3;
            }
        }
        queue_.clear();
    }

    // GPU memory report over the registry + render targets
    // (perf::MemoryTracker): mesh VB/IB bytes exact, material
    // textures deduped by SRV and sized from their descriptors,
    // HDR/depth/shadow/bloom targets by dimensions. Cached until
    // the registry or target sizes change.
    perf::MemoryReport memoryReport() const {
        size_t key = meshes_.size() * 1315423911u ^
                     materials_.size() * 2654435761u ^
                     (size_t(width_) << 20) ^ height_ ^
                     (size_t(shadowMap_.width) << 8) ^
                     size_t(memoryBudgetBytes_);
        if (key == memoryCacheKey_ && key != 0) return memoryCache_;
        perf::MemoryTracker tracker;
        tracker.SetBudget(memoryBudgetBytes_);
        for (size_t i = 0; i < meshes_.size(); ++i) {
            const MeshEntry& entry = meshes_[i];
            std::string name = entry.name.empty()
                                   ? "mesh#" + std::to_string(i + 1)
                                   : entry.name;
            tracker.Add(name, perf::MemoryKind::Mesh,
                        (int64_t)entry.mesh.gpuBytes());
        }
        std::unordered_set<void*> seenTextures;
        for (const auto& matPtr : materials_) {
            const Material& mat = *matPtr;
            ID3D11ShaderResourceView* srvs[4] = {
                mat.baseColorTex.Get(), mat.normalTex.Get(),
                mat.roughMetalTex.Get(), mat.emissiveTex.Get()};
            static const char* kSlot[4] = {"base", "normal", "rough",
                                           "emissive"};
            for (int slot = 0; slot < 4; ++slot) {
                ID3D11ShaderResourceView* srv = srvs[slot];
                if (!srv || !seenTextures.insert((void*)srv).second)
                    continue;
                ComPtr<ID3D11Resource> resource;
                srv->GetResource(&resource);
                ComPtr<ID3D11Texture2D> tex;
                if (!resource ||
                    FAILED(resource.As(&tex)) || !tex)
                    continue;
                D3D11_TEXTURE2D_DESC desc{};
                tex->GetDesc(&desc);
                std::string name =
                    (mat.name.empty() ? "material" : mat.name) + "/" +
                    kSlot[slot];
                tracker.Add(
                    name, perf::MemoryKind::Texture,
                    perfplan::DxgiTextureBytes(
                        (int)desc.Format, desc.Width, desc.Height,
                        desc.MipLevels, desc.ArraySize));
            }
        }
        auto addTarget = [&](const char* name, uint32_t w, uint32_t h,
                             int64_t bytesPerPixel) {
            tracker.Add(name, perf::MemoryKind::Other,
                        int64_t(w) * h * bytesPerPixel);
        };
        addTarget("target/hdr", width_, height_, 8);   // RGBA16F
        addTarget("target/depth", width_, height_, 4); // D24S8
        addTarget("target/shadow", shadowMap_.width,
                  shadowMap_.height, 4);
        uint32_t bw = std::max(1u, width_ / 2);
        uint32_t bh = std::max(1u, height_ / 2);
        addTarget("target/bloom x2", bw, bh, 16); // 2x half-res RGBA16F
        tracker.Add("ui/vertex-buffer", perf::MemoryKind::Other,
                    int64_t(uiBufferCapacity_) * sizeof(UiVertex));
        memoryCache_ = tracker.Report();
        memoryCacheKey_ = key;
        return memoryCache_;
    }

    // F4 overlay lines: frame cull/LOD/batch stats + memory
    // report (summary + largest assets).
    std::vector<std::string> perfOverlayLines() const {
        std::vector<std::string> lines = perfplan::OverlayLines(
            frameCull_, memoryReport(), perfEnabled_, frameUsedGrid_);
        char buf[128];
        std::snprintf(buf, sizeof(buf),
                      "SHADOW CASTERS %d CULLED %d TRI %d LODVARIANTS %zu",
                      stats_.shadowDrawCalls, stats_.shadowCulled,
                      stats_.shadowTriangles,
                      lodVariants_.RegisteredMeshes());
        lines.emplace_back(buf);
        return lines;
    }
    // Registered LOD variant meshes (addMeshLod), for logs/overlay.
    size_t lodVariantMeshCount() const {
        return lodVariants_.RegisteredMeshes();
    }

    // One registered mesh at a Z-up world transform (viewmodel,
    // impact decals, tracers, muzzle flash...). Immediate fallback
    // path: no cull/LOD/batch, drawn in call order. Call between
    // beginFrame and endFrame.
    void drawMesh(uint32_t meshId, uint32_t materialId,
                  const ne::Mat4& worldZUp) {
        Mesh* m = mesh(meshId);
        Material* mat = material(materialId);
        if (!m || !m->valid() || !mat) return;
        bindObject(convertWorld(worldZUp));
        bindMaterial(mat);
        ++stats_.materialBinds;
        m->draw(device_->context());
        ++stats_.drawCalls;
        stats_.triangles += (int)m->indexCount / 3;
    }

    // Clear HDR depth mid-frame (viewmodel pass: the gun must never
    // clip into walls). Colour target stays bound.
    void clearDepthBuffer() { device_->clearDepth(depth_); }

    // Post HDR -> backbuffer (bloom, SSAO/contact, motion blur,
    // tonemap; upscales when resolutionScale != 1). UI + Present
    // are the caller's next steps.
    void endFrame() {
        auto* ctx = device_->context();
        ID3D11ShaderResourceView* nullSrv = nullptr;
        ctx->PSSetShaderResources(4, 1, &nullSrv);
        PostConstants& pc = post_.constants;
        pc.invProj = inverse(proj_);
        pc.invViewProj = inverse(viewProj_);
        pc.prevViewProj = prevViewProj_;
        pc.projScale[0] = proj_.m[0][0];
        pc.projScale[1] = proj_.m[1][1];
        if (!depth_.srv) { // no depth: depth effects stay inert
            pc.ssaoIntensity = 0.0f;
            pc.motionBlurStrength = 0.0f;
        }
        post_.renderBloom(ctx, hdr_);
        if (post_.bloomEnabled()) ++stats_.drawCalls;
        device_->bindBackBuffer(); // output-size viewport: upscale
        {   // Never let a previous frame show through (stacked
            // menus/HUD ghosting): clear, then post overwrites.
            const float clear[4] = {0.18f, 0.32f, 0.55f, 1.0f}; // sky blue, never black
            device_->clearBackBuffer(clear);
        }
        post_.apply(ctx, hdr_, depth_.srv.Get());
        ++stats_.drawCalls;
        prevViewProj_ = viewProj_;
        hasPrevViewProj_ = true;
        statsResetPending_ = true;
        applyGraphicsToPost(); // restore intensities zeroed above
    }

    // Pixel-space quads over the backbuffer (menus/HUD), batched by
    // texture. Call after endFrame, before device.endFrame().
    void drawUi(const UiQuad* quads, int count) {
        if (!quads || count <= 0) return;
        auto* ctx = device_->context();
        std::vector<UiVertex> verts;
        verts.reserve((size_t)count * 6);
        for (int i = 0; i < count; ++i) {
            const UiQuad& q = quads[i];
            float x0 = q.x, y0 = q.y, x1 = q.x + q.w, y1 = q.y + q.h;
            UiVertex v[4] = {
                {{x0, y0}, {q.uv[0], q.uv[1]}, {}},
                {{x1, y0}, {q.uv[2], q.uv[1]}, {}},
                {{x1, y1}, {q.uv[2], q.uv[3]}, {}},
                {{x0, y1}, {q.uv[0], q.uv[3]}, {}},
            };
            for (auto& vert : v) std::memcpy(vert.color, q.color, sizeof(q.color));
            verts.insert(verts.end(), {v[0], v[1], v[2], v[0], v[2], v[3]});
        }
        if (!ensureUiBuffer((uint32_t)verts.size())) return;
        D3D11_MAPPED_SUBRESOURCE ms{};
        if (FAILED(ctx->Map(uiBuffer_.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &ms)))
            return;
        std::memcpy(ms.pData, verts.data(), verts.size() * sizeof(UiVertex));
        ctx->Unmap(uiBuffer_.Get(), 0);

        device_->bindBackBuffer();
        shaders_.ui.bind(ctx); // re-bound per run below (ui vs uiSdf)
        // UI quads are output pixels, whatever the render scale.
        uint32_t uiW = outputWidth_ ? outputWidth_ : width_;
        uint32_t uiH = outputHeight_ ? outputHeight_ : height_;
        UiConstants uc{{(float)uiW, (float)uiH,
                        uiW ? 1.0f / uiW : 0, uiH ? 1.0f / uiH : 0}};
        uiCb_.update(ctx, uc);
        uiCb_.bindVS(ctx, 0);
        ID3D11SamplerState* sampler = uiSampler_.Get();
        ctx->PSSetSamplers(0, 1, &sampler);
        const float blendFactor[4] = {0, 0, 0, 0};
        ctx->OMSetBlendState(uiBlend_.Get(), blendFactor, 0xFFFFFFFF);
        ctx->OMSetDepthStencilState(depthOff_.Get(), 0);
        ctx->RSSetState(rasterDoubleSided_.Get());
        UINT stride = sizeof(UiVertex), offset = 0;
        ID3D11Buffer* vb = uiBuffer_.Get();
        ctx->IASetVertexBuffers(0, 1, &vb, &stride, &offset);
        ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        int runStart = 0;
        for (int i = 1; i <= count; ++i) {
            if (i < count && quads[i].texture == quads[runStart].texture &&
                quads[i].sdf == quads[runStart].sdf)
                continue;
            ID3D11ShaderResourceView* srv =
                quads[runStart].texture ? quads[runStart].texture
                                        : whiteTex_.Get();
            if (quads[runStart].sdf) shaders_.uiSdf.bind(ctx);
            else shaders_.ui.bind(ctx);
            ctx->PSSetShaderResources(0, 1, &srv);
            ctx->Draw((UINT)(i - runStart) * 6, (UINT)runStart * 6);
            ++stats_.drawCalls;
            runStart = i;
        }
    }

private:
    void applyGraphicsToPost() {
        PostConstants& pc = post_.constants;
        pc.bloomIntensity =
            graphics_.BloomEnabled() ? graphics_.bloomIntensity : 0.0f;
        pc.bloomThreshold = graphics_.BloomThreshold();
        pc.ssaoIntensity =
            graphics_.SsaoEnabled() ? graphics_.SsaoIntensity() : 0.0f;
        pc.ssaoRadius = graphics_.SsaoRadius() * worldUnitsPerMeter_;
        pc.ssaoSamples = (float)graphics_.SsaoSamples();
        pc.motionBlurStrength = graphics_.MotionBlurEnabled()
                                    ? graphics_.motionBlurStrength
                                    : 0.0f;
        pc.motionBlurSamples = (float)graphics_.MotionBlurSamples();
        post_.bloomIterations = graphics_.preset == 3 ? 2 : 1;
    }
    void resetStatsIfPending() {
        if (statsResetPending_) {
            stats_ = {};
            frameCull_ = {};
            frameUsedGrid_ = false;
            queue_.clear(); // unflushed queue never leaks a frame
            statsResetPending_ = false;
        }
    }
    struct MeshEntry {
        Mesh mesh;
        bool skinned = false;
        std::string name; // memory report
    };
    struct QueuedMesh {
        uint32_t meshId = 0, materialId = 0;
        ne::Mat4 worldZUp;
        perf::LodCategory category = perf::LodCategory::Prop;
        ne::Bounds boundsZUp{};
    };
    // Run one planner against the current camera and fold its
    // stats into the frame totals (F4 overlay + RenderStats).
    perf::CullResult runPlan(
        perfplan::CullPlanner& planner,
        std::vector<perfplan::DrawItem> items) {
        perfplan::View view = perfplan::MakeView(
            viewProj_, camera_.pos, camera_.farZ,
            worldUnitsPerMeter_,
            perfplan::LodBiasForPreset(graphics_.preset));
        planner.enabled = perfEnabled_;
        planner.NoteCamera(view.cameraMeters);
        planner.SetItems(std::move(items));
        perf::CullResult plan = planner.Plan(view);
        perfplan::MergeStats(frameCull_, plan.stats);
        frameUsedGrid_ = frameUsedGrid_ || planner.LastUsedGrid();
        stats_.culled +=
            plan.stats.culledFrustum + plan.stats.culledDistance;
        stats_.culledFrustum += plan.stats.culledFrustum;
        stats_.culledDistance += plan.stats.culledDistance;
        stats_.batches += (int)plan.batches.size();
        for (int i = 0; i < 4; ++i)
            stats_.lodCounts[i] += plan.stats.lodCounts[i];
        return plan;
    }

    bool buildDepthPrograms(ID3D11Device* dev, std::string* error) {
        const char* common = R"(
cbuffer ObjectCB : register(b1) { float4x4 world; float4x4 worldInvTranspose; };
cbuffer ShadowCB : register(b5) { float4x4 lightViewProj; float4 shadowParams; };
float4 PSMain() : SV_Target { return 0.0; }
)";
        std::string rigid = std::string(common) + R"(
float4 VSMain(float3 pos : POSITION) : SV_Position {
    return mul(mul(float4(pos, 1.0), world), lightViewProj);
}
)";
        std::string skinned = std::string(common) + R"(
cbuffer SkinCB : register(b4) { float4x4 bones[128]; };
struct VSIn { float3 pos : POSITION; uint4 boneIndex : BLENDINDICES;
              float4 boneWeight : BLENDWEIGHT; };
float4 VSMain(VSIn i) : SV_Position {
    float wSum = max(dot(i.boneWeight, 1.0), 1e-6);
    float4 weights = i.boneWeight / wSum;
    float3 worldPos = 0.0;
    [unroll] for (int n = 0; n < 4; ++n)
        worldPos += mul(float4(i.pos, 1.0), bones[i.boneIndex[n]]).xyz * weights[n];
    return mul(float4(worldPos, 1.0), lightViewProj);
}
)";
        // Depth VS reads only POSITION (+ skin attrs at their offsets in
        // the standard vertex formats), so the same VBs bind unchanged.
        static const std::vector<VertexAttrib> rigidAttribs = {
            {"POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0}};
        static const std::vector<VertexAttrib> skinAttribs = {
            {"POSITION",     0, DXGI_FORMAT_R32G32B32_FLOAT,    0},
            {"BLENDINDICES", 0, DXGI_FORMAT_R8G8B8A8_UINT,      48},
            {"BLENDWEIGHT",  0, DXGI_FORMAT_R32G32B32A32_FLOAT, 52}};
        return depthRigid_.build(dev, rigid, rigidAttribs,
                                 sizeof(Vertex), error) &&
               depthSkinned_.build(dev, skinned, skinAttribs,
                                   sizeof(SkinnedVertex), error);
    }

    ComPtr<ID3D11ShaderResourceView> makeSolidTexture(ID3D11Device* dev,
            uint8_t r, uint8_t g, uint8_t b, uint8_t a) {
        uint8_t pixel[4] = {r, g, b, a};
        D3D11_TEXTURE2D_DESC td{};
        td.Width = td.Height = 1;
        td.MipLevels = td.ArraySize = 1;
        td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_IMMUTABLE;
        td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        D3D11_SUBRESOURCE_DATA init{pixel, 4, 0};
        ComPtr<ID3D11Texture2D> tex;
        ComPtr<ID3D11ShaderResourceView> srv;
        if (FAILED(dev->CreateTexture2D(&td, &init, &tex))) return nullptr;
        if (FAILED(dev->CreateShaderResourceView(tex.Get(), nullptr, &srv)))
            return nullptr;
        return srv;
    }

    void bindObject(const Mat4& world) {
        ObjectConstants oc{world, transpose(inverse(world))};
        objectCb_.update(device_->context(), oc);
        objectCb_.bindVS(device_->context(), 1);
    }
    void bindMaterial(Material* mat) {
        mat->constants.pad = mat->blend == BlendMode::AlphaTest ? 1.0f : 0.0f;
        mat->bind(device_->context());
        device_->context()->RSSetState(
            mat->doubleSided ? rasterDoubleSided_.Get() : rasterCull_.Get());
    }
    void bindSkin(const Character& ch) {
        SkinConstants sc;
        size_t count = std::min(ch.pose.skinning.size(), (size_t)128);
        for (size_t i = 0; i < count; ++i)
            sc.bones[i] = mul(toRender(ch.pose.skinning[i]), zUpToYUp());
        for (size_t i = count; i < 128; ++i) sc.bones[i] = Mat4::identity();
        skinCb_.update(device_->context(), sc);
        skinCb_.bindVS(device_->context(), 4);
    }

    void drawSky(const FrameConstants& fc) {
        auto* ctx = device_->context();
        skyConstants_.invViewProj = inverse(fc.viewProj);
        std::memcpy(skyConstants_.sunDirection,
                    lighting_.constants.sun.direction, sizeof(float) * 4);
        std::memcpy(skyConstants_.cameraPos, fc.cameraPos, sizeof(float) * 4);
        ctx->IASetInputLayout(nullptr);
        ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        ctx->VSSetShader(shaders_.sky.vs.Get(), nullptr, 0);
        ctx->PSSetShader(shaders_.sky.ps.Get(), nullptr, 0);
        skyCb_.update(ctx, skyConstants_);
        skyCb_.bindPS(ctx, 2);
        ctx->OMSetDepthStencilState(depthSky_.Get(), 0);
        ctx->RSSetState(rasterDoubleSided_.Get());
        const float blendFactor[4] = {0, 0, 0, 0};
        ctx->OMSetBlendState(nullptr, blendFactor, 0xFFFFFFFF);
        ctx->Draw(3, 0);
        ++stats_.drawCalls;
    }

    bool ensureUiBuffer(uint32_t vertexCount) {
        if (uiBuffer_ && uiBufferCapacity_ >= vertexCount) return true;
        D3D11_BUFFER_DESC bd{};
        bd.ByteWidth = vertexCount * sizeof(UiVertex);
        bd.Usage = D3D11_USAGE_DYNAMIC;
        bd.BindFlags = D3D11_BIND_VERTEX_BUFFER;
        bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
        if (FAILED(device_->device()->CreateBuffer(&bd, nullptr, &uiBuffer_)))
            return false;
        uiBufferCapacity_ = vertexCount;
        return true;
    }

    static Mat4 lookAt(const float eye[3], const float target[3]) {
        float f[3] = {target[0] - eye[0], target[1] - eye[1], target[2] - eye[2]};
        float fl = std::sqrt(f[0]*f[0] + f[1]*f[1] + f[2]*f[2]);
        if (fl > 1e-6f) { f[0] /= fl; f[1] /= fl; f[2] /= fl; }
        float up[3] = {0, 1, 0};
        if (std::fabs(f[1]) > 0.99f) { up[0] = 0; up[1] = 0; up[2] = 1; }
        float r[3] = {up[1]*f[2] - up[2]*f[1], up[2]*f[0] - up[0]*f[2],
                      up[0]*f[1] - up[1]*f[0]};
        float rl = std::sqrt(r[0]*r[0] + r[1]*r[1] + r[2]*r[2]);
        if (rl > 1e-6f) { r[0] /= rl; r[1] /= rl; r[2] /= rl; }
        float u[3] = {f[1]*r[2] - f[2]*r[1], f[2]*r[0] - f[0]*r[2],
                      f[0]*r[1] - f[1]*r[0]};
        Mat4 v = Mat4::identity();
        v.m[0][0] = r[0]; v.m[1][0] = r[1]; v.m[2][0] = r[2];
        v.m[0][1] = u[0]; v.m[1][1] = u[1]; v.m[2][1] = u[2];
        v.m[0][2] = f[0]; v.m[1][2] = f[1]; v.m[2][2] = f[2];
        v.m[3][0] = -(r[0]*eye[0] + r[1]*eye[1] + r[2]*eye[2]);
        v.m[3][1] = -(u[0]*eye[0] + u[1]*eye[1] + u[2]*eye[2]);
        v.m[3][2] = -(f[0]*eye[0] + f[1]*eye[1] + f[2]*eye[2]);
        return v;
    }
    static Mat4 ortho(float halfW, float halfH, float nearZ, float farZ) {
        Mat4 p;
        p.m[0][0] = 1.0f / halfW;
        p.m[1][1] = 1.0f / halfH;
        p.m[2][2] = 1.0f / (farZ - nearZ);
        p.m[3][2] = -nearZ / (farZ - nearZ);
        p.m[3][3] = 1.0f;
        return p;
    }
    RenderDevice* device_ = nullptr;
    BuiltinShaders shaders_;
    ShaderProgram depthRigid_, depthSkinned_;
    Lighting lighting_;
    PostProcess post_;
    SkyConstants skyConstants_;
    ShadowConstants shadowConstants_;
    bool skyEnabled_ = true;

    ConstantBuffer<FrameConstants> frameCb_;
    ConstantBuffer<ObjectConstants> objectCb_;
    ConstantBuffer<SkinConstants> skinCb_;
    ConstantBuffer<ShadowConstants> shadowCb_;
    ConstantBuffer<SkyConstants> skyCb_;
    ConstantBuffer<UiConstants> uiCb_;

    RenderTarget hdr_;
    DepthTarget depth_, shadowMap_;
    uint32_t width_ = 0, height_ = 0;             // render size
    uint32_t outputWidth_ = 0, outputHeight_ = 0; // window size
    Camera camera_{};
    Mat4 viewProj_ = Mat4::identity();
    Mat4 proj_ = Mat4::identity();
    Mat4 prevViewProj_ = Mat4::identity();
    bool hasPrevViewProj_ = false;
    GraphicsQuality graphics_{}; // High preset until host applies
    float worldUnitsPerMeter_ = 1.0f;
    RenderStats stats_{};
    bool statsResetPending_ = true;
    // Perf plan state (scene/perf.h via perf_plan.h).
    bool perfEnabled_ = true;
    perfplan::CullPlanner scenePlanner_, characterPlanner_,
        queuePlanner_;
    perfplan::LodVariants lodVariants_;
    std::vector<QueuedMesh> queue_;
    perf::CullStats frameCull_{};
    bool frameUsedGrid_ = false;
    int64_t memoryBudgetBytes_ = 0;
    mutable perf::MemoryReport memoryCache_{};
    mutable size_t memoryCacheKey_ = 0;

    std::vector<MeshEntry> meshes_;
    std::vector<std::unique_ptr<Material>> materials_;

    ComPtr<ID3D11ShaderResourceView> whiteTex_, normalTex_, blackTex_;
    ComPtr<ID3D11RasterizerState> rasterCull_, rasterDoubleSided_, rasterShadow_;
    ComPtr<ID3D11SamplerState> shadowSampler_, uiSampler_;
    ComPtr<ID3D11BlendState> uiBlend_;
    ComPtr<ID3D11DepthStencilState> depthOff_, depthSky_;
    ComPtr<ID3D11Buffer> uiBuffer_;
    uint32_t uiBufferCapacity_ = 0;
};

} // namespace ne::render
