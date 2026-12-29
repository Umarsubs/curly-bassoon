// render_device.h - DX11 device, swapchain, render targets, depth.
// The one object that owns D3D11. Everything else borrows ID3D11Device*.
#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h> // HWND/BOOL/TRUE: d3d11.h does not pull these in
#include <d3d11.h>
#include <dxgi1_2.h>
#include <wrl/client.h>
#include <cstdint>
#include <string>

namespace ne::render {

using Microsoft::WRL::ComPtr;

// A color render target with an optional shader-resource view (for post).
struct RenderTarget {
    ComPtr<ID3D11Texture2D>        texture;
    ComPtr<ID3D11RenderTargetView> rtv;
    ComPtr<ID3D11ShaderResourceView> srv;
    uint32_t width = 0, height = 0;
    DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
    bool valid() const { return rtv != nullptr; }
};

// Depth/stencil target. srv exposes depth for soft particles / SSAO.
struct DepthTarget {
    ComPtr<ID3D11Texture2D>        texture;
    ComPtr<ID3D11DepthStencilView> dsv;
    ComPtr<ID3D11ShaderResourceView> srv;
    uint32_t width = 0, height = 0;
    bool valid() const { return dsv != nullptr; }
};

struct DeviceDesc {
    HWND     window = nullptr;
    uint32_t width = 1280, height = 720;
    bool     vsync = true;
    uint32_t msaaSamples = 1;          // 1 = off, 4 = typical
    bool     debugLayer = false;       // D3D11_CREATE_DEVICE_DEBUG
};

class RenderDevice {
public:
    bool init(const DeviceDesc& desc);
    void shutdown();

    // Resize swapchain + backbuffer/depth. Call on WM_SIZE.
    bool resize(uint32_t width, uint32_t height);

    void beginFrame(const float clearColor[4]);
    // Clear the swapchain backbuffer (post pass calls this first
    // so no previous frame can show through anywhere).
    void clearBackBuffer(const float color[4]);
    void endFrame();                   // Present
    // VSync is just the Present interval: applies live, no recreate.
    void setVsync(bool vsync) { desc_.vsync = vsync; }
    bool vsync() const { return desc_.vsync; }
    uint32_t msaaSamples() const { return desc_.msaaSamples; }

    // Bind backbuffer (or a target) + main depth, set viewport.
    void bindBackBuffer();
    void bindTarget(const RenderTarget& rt, const DepthTarget* depth);
    void clearTarget(const RenderTarget& rt, const float color[4]);
    void clearDepth(const DepthTarget& dt, float depth = 1.0f, uint8_t stencil = 0);

    RenderTarget createRenderTarget(uint32_t w, uint32_t h, DXGI_FORMAT fmt,
                                    bool withSrv = true, uint32_t msaa = 1);
    // msaa 0 = device default (swapchain count). The scene depth
    // passes 1 so it matches the 1x HDR target and its SRV is a
    // plain Texture2D the post chain (SSAO/motion blur) can Load.
    DepthTarget  createDepthTarget(uint32_t w, uint32_t h,
                                   bool withSrv = false,
                                   uint32_t msaa = 0);

    ID3D11Device*        device()  const { return device_.Get(); }
    ID3D11DeviceContext* context() const { return context_.Get(); }
    uint32_t width()  const { return desc_.width; }
    uint32_t height() const { return desc_.height; }
    float    aspect() const { return desc_.height ? (float)desc_.width / desc_.height : 1.0f; }
    const std::string& lastError() const { return lastError_; }

private:
    bool createSwapChain();
    bool createBackBuffer();
    // Flip model: after Present the old backbuffer RTV points at
    // the presented buffer; reacquire buffer 0 + a fresh RTV or
    // frames layer/ghost over each other (stacked menus/HUD).
    bool refreshBackBufferView();
    void setViewport(uint32_t w, uint32_t h);

    DeviceDesc desc_{};
    ComPtr<ID3D11Device>        device_;
    ComPtr<ID3D11DeviceContext> context_;
    ComPtr<IDXGISwapChain1>     swapChain_;
    RenderTarget backBuffer_;
    DepthTarget  depth_;
    std::string  lastError_;
    bool flipModel_ = false;
};

} // namespace ne::render
