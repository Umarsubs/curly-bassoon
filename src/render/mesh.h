// mesh.h - vertex/index buffers, standard vertex format, draw calls.
#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h> // HWND/BOOL/TRUE: d3d11.h does not pull these in
#include <d3d11.h>
#include <wrl/client.h>
#include <cmath>
#include <vector>
#include <cstdint>
#include <cstring>
#include "shader.h"

namespace ne::render {

using Microsoft::WRL::ComPtr;

// Standard lit vertex: position, normal, uv, tangent (w = handedness).
struct Vertex {
    float pos[3];
    float normal[3];
    float uv[2];
    float tangent[4];
};
inline const std::vector<VertexAttrib>& standardAttribs() {
    static const std::vector<VertexAttrib> a = {
        {"POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT,    0},
        {"NORMAL",   0, DXGI_FORMAT_R32G32B32_FLOAT,    12},
        {"TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT,       24},
        {"TANGENT",  0, DXGI_FORMAT_R32G32B32A32_FLOAT, 32},
    };
    return a;
}

// Skinned vertex for characters (4-bone blend).
struct SkinnedVertex {
    float pos[3];
    float normal[3];
    float uv[2];
    float tangent[4];
    uint8_t boneIndex[4];
    float   boneWeight[4];
};

struct Mesh {
    ComPtr<ID3D11Buffer> vertexBuffer;
    ComPtr<ID3D11Buffer> indexBuffer;
    uint32_t indexCount = 0;
    uint32_t vertexCount = 0; // for the perf memory report
    uint32_t vertexStride = sizeof(Vertex);
    DXGI_FORMAT indexFormat = DXGI_FORMAT_R32_UINT;
    D3D11_PRIMITIVE_TOPOLOGY topology = D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST;

    bool valid() const { return vertexBuffer && indexBuffer && indexCount > 0; }
    // Resident VB+IB bytes (index buffer is 32-bit, see create()).
    uint64_t gpuBytes() const {
        return uint64_t(vertexCount) * vertexStride +
               uint64_t(indexCount) * sizeof(uint32_t);
    }

    template <typename V>
    bool create(ID3D11Device* dev, const std::vector<V>& verts,
                const std::vector<uint32_t>& indices) {
        vertexStride = sizeof(V);
        vertexCount = (uint32_t)verts.size();
        indexCount = (uint32_t)indices.size();
        D3D11_BUFFER_DESC bd{};
        bd.Usage = D3D11_USAGE_IMMUTABLE;
        bd.BindFlags = D3D11_BIND_VERTEX_BUFFER;
        bd.ByteWidth = (UINT)(verts.size() * sizeof(V));
        D3D11_SUBRESOURCE_DATA init{verts.data(), 0, 0};
        if (FAILED(dev->CreateBuffer(&bd, &init, &vertexBuffer))) return false;
        bd.BindFlags = D3D11_BIND_INDEX_BUFFER;
        bd.ByteWidth = (UINT)(indices.size() * sizeof(uint32_t));
        init.pSysMem = indices.data();
        return SUCCEEDED(dev->CreateBuffer(&bd, &init, &indexBuffer));
    }

    void draw(ID3D11DeviceContext* ctx) const {
        drawRange(ctx, 0, indexCount);
    }

    // One material's index range (multi-material character surfaces).
    // Range is clamped to the index buffer; empty ranges draw nothing.
    void drawRange(ID3D11DeviceContext* ctx, uint32_t firstIndex,
                   uint32_t rangeIndexCount) const {
        if (firstIndex >= indexCount || rangeIndexCount == 0) return;
        if (rangeIndexCount > indexCount - firstIndex)
            rangeIndexCount = indexCount - firstIndex;
        UINT stride = vertexStride, offset = 0;
        ID3D11Buffer* vb = vertexBuffer.Get();
        ctx->IASetVertexBuffers(0, 1, &vb, &stride, &offset);
        ctx->IASetIndexBuffer(indexBuffer.Get(), indexFormat, 0);
        ctx->IASetPrimitiveTopology(topology);
        ctx->DrawIndexed(rangeIndexCount, firstIndex, 0);
    }
};

// Axis-aligned bounds for culling/framing.
struct Bounds {
    float mins[3] = { 1e30f,  1e30f,  1e30f};
    float maxs[3] = {-1e30f, -1e30f, -1e30f};
    void expand(const float p[3]) {
        for (int i = 0; i < 3; ++i) {
            if (p[i] < mins[i]) mins[i] = p[i];
            if (p[i] > maxs[i]) maxs[i] = p[i];
        }
    }
    void center(float out[3]) const {
        for (int i = 0; i < 3; ++i) out[i] = (mins[i] + maxs[i]) * 0.5f;
    }
    float radius() const {
        float d[3]; for (int i = 0; i < 3; ++i) d[i] = maxs[i] - mins[i];
        return 0.5f * std::sqrt(d[0]*d[0] + d[1]*d[1] + d[2]*d[2]);
    }
};

inline Bounds computeBounds(const std::vector<Vertex>& verts) {
    Bounds b; for (auto& v : verts) b.expand(v.pos); return b;
}

} // namespace ne::render
