// texture_gpu.h - upload decoded CPU textures (assets::TextureData)
// to DX11 and convert decoded CoD materials (assets::DecodedMaterial)
// into renderer Materials.
//
// Slot mapping: colorMap -> baseColor (sRGB), normalMap -> normal
// (linear; encoding flagged in MaterialConstants::normalMode for the
// shader: BC5 = RG, CoD DXT5 = x-in-alpha swizzle). The retail
// specularMap binds to t2 with specularMode=1: shader converts
// CoD specular colour/gloss (RGB/A) to F0 tint + roughness.
// Missing/failed textures stay null here; SceneRenderer::addMaterial
// substitutes its fallback textures, so a material always renders.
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
#include <algorithm>
#include <memory>
#include <string>
#include <vector>

#include "../assets/material_decode.h"
#include "material.h"

namespace ne::render {

using Microsoft::WRL::ComPtr;

// DXGI format for a decoded pixel format. sRGB variants exist only
// for colour formats; BC4/BC5/R8/RG8 (normal/data maps) stay linear.
inline DXGI_FORMAT DxgiFormatFor(assets::PixelFormat format, bool srgb) {
    using assets::PixelFormat;
    switch (format) {
    case PixelFormat::RGBA8:
        return srgb ? DXGI_FORMAT_R8G8B8A8_UNORM_SRGB
                    : DXGI_FORMAT_R8G8B8A8_UNORM;
    case PixelFormat::BGRA8:
        return srgb ? DXGI_FORMAT_B8G8R8A8_UNORM_SRGB
                    : DXGI_FORMAT_B8G8R8A8_UNORM;
    case PixelFormat::R8:  return DXGI_FORMAT_R8_UNORM;
    case PixelFormat::RG8: return DXGI_FORMAT_R8G8_UNORM;
    case PixelFormat::BC1:
        return srgb ? DXGI_FORMAT_BC1_UNORM_SRGB : DXGI_FORMAT_BC1_UNORM;
    case PixelFormat::BC2:
        return srgb ? DXGI_FORMAT_BC2_UNORM_SRGB : DXGI_FORMAT_BC2_UNORM;
    case PixelFormat::BC3:
        return srgb ? DXGI_FORMAT_BC3_UNORM_SRGB : DXGI_FORMAT_BC3_UNORM;
    case PixelFormat::BC4: return DXGI_FORMAT_BC4_UNORM;
    case PixelFormat::BC5: return DXGI_FORMAT_BC5_UNORM;
    case PixelFormat::BC7:
        return srgb ? DXGI_FORMAT_BC7_UNORM_SRGB : DXGI_FORMAT_BC7_UNORM;
    default: return DXGI_FORMAT_UNKNOWN;
    }
}

// Upload one TextureData (all mips, cubemap faces when present) as an
// immutable texture + SRV. srgb selects the sRGB view of colour
// formats (base colour yes, normal/data no). Returns nullptr + error
// on invalid data or device failure; never reads out of bounds.
inline ComPtr<ID3D11ShaderResourceView> UploadTexture(
    ID3D11Device* dev, const assets::TextureData& tex, bool srgb,
    std::string* error = nullptr) {
    auto fail = [&](const std::string& why) {
        if (error) *error = why;
        return ComPtr<ID3D11ShaderResourceView>{};
    };
    if (!dev) return fail("no device");
    std::string why;
    if (!assets::ValidateTextureData(tex, why))
        return fail("invalid texture '" + tex.name + "': " + why);
    DXGI_FORMAT format = DxgiFormatFor(tex.format, srgb);
    if (format == DXGI_FORMAT_UNKNOWN)
        return fail("unsupported format for '" + tex.name + "'");

    const uint32_t mipCount = tex.MipCount();
    const uint32_t faces = tex.cubemap ? 6 : 1;
    // D3D11 subresource order is face-major: face * MipLevels + mip,
    // which matches TextureData's mip table layout.
    std::vector<D3D11_SUBRESOURCE_DATA> init((size_t)faces * mipCount);
    for (uint32_t face = 0; face < faces; ++face) {
        for (uint32_t mip = 0; mip < mipCount; ++mip) {
            const assets::MipLevel& level =
                tex.mips[(size_t)face * mipCount + mip];
            D3D11_SUBRESOURCE_DATA& sub = init[(size_t)face * mipCount + mip];
            sub.pSysMem = tex.pixels.data() + level.offset;
            sub.SysMemPitch = assets::RowPitchBytes(level.width, tex.format);
            sub.SysMemSlicePitch = level.size;
        }
    }

    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = tex.width;
    desc.Height = tex.height;
    desc.MipLevels = mipCount;
    desc.ArraySize = faces;
    desc.Format = format;
    desc.SampleDesc.Count = 1;
    desc.Usage = D3D11_USAGE_IMMUTABLE;
    desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    desc.MiscFlags = tex.cubemap ? D3D11_RESOURCE_MISC_TEXTURECUBE : 0;
    ComPtr<ID3D11Texture2D> texture;
    if (FAILED(dev->CreateTexture2D(&desc, init.data(), &texture)))
        return fail("CreateTexture2D failed for '" + tex.name + "'");

    D3D11_SHADER_RESOURCE_VIEW_DESC srvDesc{};
    srvDesc.Format = format;
    if (tex.cubemap) {
        srvDesc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURECUBE;
        srvDesc.TextureCube.MipLevels = mipCount;
    } else {
        srvDesc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
        srvDesc.Texture2D.MipLevels = mipCount;
    }
    ComPtr<ID3D11ShaderResourceView> srv;
    if (FAILED(dev->CreateShaderResourceView(texture.Get(), &srvDesc, &srv)))
        return fail("CreateShaderResourceView failed for '" + tex.name + "'");
    return srv;
}

inline ComPtr<ID3D11ShaderResourceView> UploadTexture(
    ID3D11Device* dev,
    const std::shared_ptr<assets::TextureData>& tex, bool srgb,
    std::string* error = nullptr) {
    if (!tex) {
        if (error) *error = "no texture data";
        return nullptr;
    }
    return UploadTexture(dev, *tex, srgb, error);
}

// Convert one decoded material. Texture upload failures are warnings,
// not fatal: the slot stays null and addMaterial's fallback applies.
inline Material MaterialFromDecoded(ID3D11Device* dev,
                                    const assets::DecodedMaterial& decoded,
                                    std::string* warnings = nullptr) {
    const assets::MaterialDef& def = decoded.def;
    Material mat;
    mat.name = def.name;
    mat.constants.baseColor[0] = def.tint.x;
    mat.constants.baseColor[1] = def.tint.y;
    mat.constants.baseColor[2] = def.tint.z;
    mat.constants.baseColor[3] = 1.0f;
    mat.constants.roughness = std::clamp(def.roughness, 0.05f, 1.0f);
    mat.constants.metalness = std::clamp(def.metalness, 0.0f, 1.0f);
    mat.constants.alphaCutoff = std::clamp(def.alphaTestRef, 0.0f, 1.0f);
    switch (def.blend) {
    case assets::BlendMode::AlphaTest:  mat.blend = BlendMode::AlphaTest; break;
    case assets::BlendMode::AlphaBlend: mat.blend = BlendMode::Transparent; break;
    case assets::BlendMode::Additive:   mat.blend = BlendMode::Additive; break;
    default:                            mat.blend = BlendMode::Opaque; break;
    }
    mat.doubleSided = def.cull == assets::CullMode::None;
    mat.depthWrite = def.depthWrite;

    auto uploadSlot = [&](const char* slotName, bool srgb,
                          ComPtr<ID3D11ShaderResourceView>& target)
        -> const assets::MaterialTexture* {
        const assets::MaterialTexture* slot = decoded.FindSlot(slotName);
        if (!slot || !slot->texture) return slot;
        std::string error;
        target = UploadTexture(dev, slot->texture, srgb, &error);
        if (!target && warnings)
            *warnings += "material '" + def.name + "' " + slotName +
                         " upload failed: " + error + "\n";
        return slot;
    };

    uploadSlot("colorMap", /*srgb=*/true, mat.baseColorTex);
    if (!mat.baseColorTex) {
        // No colour texture (decode pending/failed): light grey,
        // never black - white fallback tex * tint could be ~0.
        for (int i = 0; i < 3; ++i)
            mat.constants.baseColor[i] =
                std::max(mat.constants.baseColor[i], 0.72f);
    }
    if (const auto* spec = uploadSlot("specularMap", false, mat.roughMetalTex);
        spec && spec->texture && mat.roughMetalTex)
        mat.constants.specularMode = 1.0f;
    if (const assets::MaterialTexture* normal =
            uploadSlot("normalMap", /*srgb=*/false, mat.normalTex);
        normal && normal->texture && mat.normalTex) {
        // Tell the shader how the normal map is encoded (see
        // MaterialConstants::normalMode). CoD4 normals are DXT5 with
        // x in alpha; ATI2/BC5 stores xy in RG.
        mat.constants.normalMode =
            normal->texture->format == assets::PixelFormat::BC5 ? 1.0f
            : normal->texture->format == assets::PixelFormat::BC3 ? 2.0f
                                                                  : 0.0f;
    }
    return mat;
}

} // namespace ne::render
