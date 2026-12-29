// shader.h - HLSL compile (runtime, d3dcompiler) + load, VS/PS pair,
// input layout from a vertex-format description, constant buffers.
#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h> // HWND/BOOL/TRUE: d3d11.h does not pull these in
#include <d3d11.h>
#include <d3dcompiler.h>
#include <wrl/client.h>
#include <cstring>
#include <string>
#include <vector>
#include <cstdint>
#include "matrix_packing.h"

#ifdef _MSC_VER
#pragma comment(lib, "d3dcompiler.lib") // MinGW: CMake links it
#endif

namespace ne::render {

static_assert(kHlslPackMatrixRowMajorFlag ==
                  (uint32_t)D3DCOMPILE_PACK_MATRIX_ROW_MAJOR,
              "matrix packing flag drifted from d3dcompiler.h");

using Microsoft::WRL::ComPtr;

// Compile HLSL source text. entry e.g. "VSMain", target "vs_5_0"/"ps_5_0".
inline ComPtr<ID3DBlob> compileHlsl(const std::string& source, const char* entry,
                                    const char* target, std::string* error = nullptr) {
    ComPtr<ID3DBlob> code, errors;
    // CPU matrices are row-major / row-vector (mul(vector, matrix)
    // in every shader). HLSL cbuffers pack column-major by default,
    // which made the shader see every world/view/proj transposed:
    // giant warped triangles in-game, invisible lobby character.
    UINT flags = D3DCOMPILE_ENABLE_STRICTNESS |
                 kHlslPackMatrixRowMajorFlag;
#ifdef _DEBUG
    flags |= D3DCOMPILE_DEBUG | D3DCOMPILE_SKIP_OPTIMIZATION;
#else
    flags |= D3DCOMPILE_OPTIMIZATION_LEVEL3;
#endif
    HRESULT hr = D3DCompile(source.data(), source.size(), nullptr, nullptr,
                            D3D_COMPILE_STANDARD_FILE_INCLUDE, entry, target,
                            flags, 0, &code, &errors);
    if (FAILED(hr)) {
        if (error) *error = errors ? (const char*)errors->GetBufferPointer()
                                   : "D3DCompile failed";
        return nullptr;
    }
    return code;
}

// Load a .hlsl file and compile one entry point.
inline ComPtr<ID3DBlob> compileHlslFile(const std::wstring& path, const char* entry,
                                        const char* target, std::string* error = nullptr) {
    ComPtr<ID3DBlob> code, errors;
    // CPU matrices are row-major / row-vector (mul(vector, matrix)
    // in every shader). HLSL cbuffers pack column-major by default,
    // which made the shader see every world/view/proj transposed:
    // giant warped triangles in-game, invisible lobby character.
    UINT flags = D3DCOMPILE_ENABLE_STRICTNESS |
                 kHlslPackMatrixRowMajorFlag;
#ifdef _DEBUG
    flags |= D3DCOMPILE_DEBUG | D3DCOMPILE_SKIP_OPTIMIZATION;
#else
    flags |= D3DCOMPILE_OPTIMIZATION_LEVEL3;
#endif
    HRESULT hr = D3DCompileFromFile(path.c_str(), nullptr,
                                    D3D_COMPILE_STANDARD_FILE_INCLUDE, entry, target,
                                    flags, 0, &code, &errors);
    if (FAILED(hr)) {
        if (error) *error = errors ? (const char*)errors->GetBufferPointer()
                                   : "D3DCompileFromFile failed";
        return nullptr;
    }
    return code;
}

// One vertex attribute, e.g. {"POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0}
struct VertexAttrib {
    const char* semantic;
    uint32_t    semanticIndex;
    DXGI_FORMAT format;
    uint32_t    offset; // bytes within the vertex
};

struct ShaderProgram {
    ComPtr<ID3D11VertexShader> vs;
    ComPtr<ID3D11PixelShader>  ps;
    ComPtr<ID3D11InputLayout>  layout;
    bool valid() const { return vs && ps; }

    // Build from HLSL source containing VSMain/PSMain.
    bool build(ID3D11Device* dev, const std::string& hlsl,
               const std::vector<VertexAttrib>& attribs, uint32_t vertexStride,
               std::string* error = nullptr) {
        auto vsCode = compileHlsl(hlsl, "VSMain", "vs_5_0", error);
        auto psCode = compileHlsl(hlsl, "PSMain", "ps_5_0", error);
        if (!vsCode || !psCode) return false;
        if (FAILED(dev->CreateVertexShader(vsCode->GetBufferPointer(),
                                           vsCode->GetBufferSize(), nullptr, &vs)))
            return false;
        if (FAILED(dev->CreatePixelShader(psCode->GetBufferPointer(),
                                          psCode->GetBufferSize(), nullptr, &ps)))
            return false;
        std::vector<D3D11_INPUT_ELEMENT_DESC> elems;
        for (auto& a : attribs)
            elems.push_back({a.semantic, a.semanticIndex, a.format, 0, a.offset,
                             D3D11_INPUT_PER_VERTEX_DATA, 0});
        (void)vertexStride;
        return SUCCEEDED(dev->CreateInputLayout(elems.data(), (UINT)elems.size(),
                                                vsCode->GetBufferPointer(),
                                                vsCode->GetBufferSize(), &layout));
    }

    void bind(ID3D11DeviceContext* ctx) const {
        ctx->IASetInputLayout(layout.Get());
        ctx->VSSetShader(vs.Get(), nullptr, 0);
        ctx->PSSetShader(ps.Get(), nullptr, 0);
    }
};

// Typed constant buffer (16-byte aligned size, updated via Map discard).
template <typename T>
struct ConstantBuffer {
    ComPtr<ID3D11Buffer> buffer;
    bool create(ID3D11Device* dev) {
        D3D11_BUFFER_DESC bd{};
        bd.ByteWidth = (sizeof(T) + 15) & ~15u;
        bd.Usage = D3D11_USAGE_DYNAMIC;
        bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
        return SUCCEEDED(dev->CreateBuffer(&bd, nullptr, &buffer));
    }
    void update(ID3D11DeviceContext* ctx, const T& data) const {
        D3D11_MAPPED_SUBRESOURCE ms{};
        if (SUCCEEDED(ctx->Map(buffer.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &ms))) {
            std::memcpy(ms.pData, &data, sizeof(T));
            ctx->Unmap(buffer.Get(), 0);
        }
    }
    void bindVS(ID3D11DeviceContext* ctx, uint32_t slot) const {
        ID3D11Buffer* b = buffer.Get(); ctx->VSSetConstantBuffers(slot, 1, &b);
    }
    void bindPS(ID3D11DeviceContext* ctx, uint32_t slot) const {
        ID3D11Buffer* b = buffer.Get(); ctx->PSSetConstantBuffers(slot, 1, &b);
    }
};

} // namespace ne::render
