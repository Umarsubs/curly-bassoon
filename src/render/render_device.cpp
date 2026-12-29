// render_device.cpp - see render_device.h.
#include "render_device.h"
#include <cstdio>

namespace ne::render {

static std::string hrString(const char* what, HRESULT hr) {
    char buf[160];
    std::snprintf(buf, sizeof(buf), "%s failed (hr=0x%08lx)", what, (unsigned long)hr);
    return buf;
}

bool RenderDevice::init(const DeviceDesc& desc) {
    desc_ = desc;
    UINT flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT;
    if (desc.debugLayer) flags |= D3D11_CREATE_DEVICE_DEBUG;
    const D3D_FEATURE_LEVEL levels[] = { D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0 };
    D3D_FEATURE_LEVEL got{};
    HRESULT hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, flags,
                                   levels, 2, D3D11_SDK_VERSION,
                                   &device_, &got, &context_);
    if (FAILED(hr)) { lastError_ = hrString("D3D11CreateDevice", hr); return false; }
    return createSwapChain() && createBackBuffer();
}

void RenderDevice::shutdown() {
    if (context_) { context_->ClearState(); context_->Flush(); }
    depth_ = {}; backBuffer_ = {}; swapChain_.Reset();
    context_.Reset(); device_.Reset();
}

bool RenderDevice::createSwapChain() {
    ComPtr<IDXGIDevice> dxgiDevice;
    if (FAILED(device_.As(&dxgiDevice))) { lastError_ = "IDXGIDevice QI failed"; return false; }
    ComPtr<IDXGIAdapter> adapter;
    dxgiDevice->GetAdapter(&adapter);
    ComPtr<IDXGIFactory2> factory;
    adapter->GetParent(IID_PPV_ARGS(&factory));

    DXGI_SWAP_CHAIN_DESC1 sd{};
    sd.Width = desc_.width; sd.Height = desc_.height;
    sd.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    sd.SampleDesc.Count = desc_.msaaSamples;
    sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.BufferCount = 2;
    sd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    sd.AlphaMode = DXGI_ALPHA_MODE_IGNORE;
    sd.Scaling = DXGI_SCALING_STRETCH;
    sd.Flags = 0;
    HRESULT hr = factory->CreateSwapChainForHwnd(device_.Get(), desc_.window, &sd,
                                                 nullptr, nullptr, &swapChain_);
    flipModel_ = SUCCEEDED(hr);
    if (FAILED(hr)) {
        // Fallback: classic discard model (older drivers/GPUs).
        sd.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;
        sd.BufferCount = 1;
        sd.AlphaMode = DXGI_ALPHA_MODE_UNSPECIFIED;
        hr = factory->CreateSwapChainForHwnd(device_.Get(), desc_.window, &sd,
                                             nullptr, nullptr, &swapChain_);
    }
    if (FAILED(hr)) { lastError_ = hrString("CreateSwapChainForHwnd", hr); return false; }
    factory->MakeWindowAssociation(desc_.window, DXGI_MWA_NO_ALT_ENTER);
    return true;
}

bool RenderDevice::refreshBackBufferView() {
    ComPtr<ID3D11Texture2D> bb;
    HRESULT hr = swapChain_->GetBuffer(0, IID_PPV_ARGS(&bb));
    if (FAILED(hr)) { lastError_ = hrString("GetBuffer", hr); return false; }
    backBuffer_.texture = bb;
    backBuffer_.width = desc_.width; backBuffer_.height = desc_.height;
    backBuffer_.format = DXGI_FORMAT_R8G8B8A8_UNORM;
    backBuffer_.rtv.Reset();
    hr = device_->CreateRenderTargetView(bb.Get(), nullptr, &backBuffer_.rtv);
    if (FAILED(hr)) { lastError_ = hrString("CreateRenderTargetView", hr); return false; }
    return true;
}

bool RenderDevice::createBackBuffer() {
    if (!refreshBackBufferView()) return false;
    depth_ = createDepthTarget(desc_.width, desc_.height, true);
    return depth_.valid();
}

void RenderDevice::clearBackBuffer(const float color[4]) {
    if (backBuffer_.rtv)
        context_->ClearRenderTargetView(backBuffer_.rtv.Get(), color);
}

bool RenderDevice::resize(uint32_t width, uint32_t height) {
    if (!swapChain_ || width == 0 || height == 0) return false;
    desc_.width = width; desc_.height = height;
    context_->OMSetRenderTargets(0, nullptr, nullptr);
    backBuffer_ = {}; depth_ = {};
    HRESULT hr = swapChain_->ResizeBuffers(0, width, height, DXGI_FORMAT_UNKNOWN, 0);
    if (FAILED(hr)) { lastError_ = hrString("ResizeBuffers", hr); return false; }
    return createBackBuffer();
}

void RenderDevice::setViewport(uint32_t w, uint32_t h) {
    D3D11_VIEWPORT vp{0.0f, 0.0f, (float)w, (float)h, 0.0f, 1.0f};
    context_->RSSetViewports(1, &vp);
}

void RenderDevice::bindBackBuffer() {
    ID3D11RenderTargetView* rtvs[] = { backBuffer_.rtv.Get() };
    context_->OMSetRenderTargets(1, rtvs, depth_.dsv.Get());
    setViewport(desc_.width, desc_.height);
}

void RenderDevice::bindTarget(const RenderTarget& rt, const DepthTarget* depth) {
    ID3D11RenderTargetView* rtvs[] = { rt.rtv.Get() };
    context_->OMSetRenderTargets(1, rtvs, depth ? depth->dsv.Get() : nullptr);
    setViewport(rt.width, rt.height);
}

void RenderDevice::clearTarget(const RenderTarget& rt, const float color[4]) {
    if (rt.rtv) context_->ClearRenderTargetView(rt.rtv.Get(), color);
}

void RenderDevice::clearDepth(const DepthTarget& dt, float depth, uint8_t stencil) {
    if (dt.dsv) context_->ClearDepthStencilView(dt.dsv.Get(),
        D3D11_CLEAR_DEPTH | D3D11_CLEAR_STENCIL, depth, stencil);
}

void RenderDevice::beginFrame(const float clearColor[4]) {
    bindBackBuffer();
    clearTarget(backBuffer_, clearColor);
    clearDepth(depth_);
}

void RenderDevice::endFrame() {
    swapChain_->Present(desc_.vsync ? 1 : 0, 0);
    // Flip-discard rotates buffers: the RTV we just presented is
    // no longer the back buffer. Reacquire before the next frame
    // draws, otherwise rendering lands in the presented buffer
    // and old frames (menus/HUD) ghost through new ones.
    if (flipModel_) {
        context_->OMSetRenderTargets(0, nullptr, nullptr);
        refreshBackBufferView();
    }
}

RenderTarget RenderDevice::createRenderTarget(uint32_t w, uint32_t h, DXGI_FORMAT fmt,
                                              bool withSrv, uint32_t msaa) {
    RenderTarget rt; rt.width = w; rt.height = h; rt.format = fmt;
    D3D11_TEXTURE2D_DESC td{};
    td.Width = w; td.Height = h; td.MipLevels = 1; td.ArraySize = 1;
    td.Format = fmt; td.SampleDesc.Count = msaa;
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_RENDER_TARGET | (withSrv ? D3D11_BIND_SHADER_RESOURCE : 0);
    if (FAILED(device_->CreateTexture2D(&td, nullptr, &rt.texture))) return {};
    if (FAILED(device_->CreateRenderTargetView(rt.texture.Get(), nullptr, &rt.rtv))) return {};
    if (withSrv && FAILED(device_->CreateShaderResourceView(rt.texture.Get(), nullptr, &rt.srv)))
        return {};
    return rt;
}

DepthTarget RenderDevice::createDepthTarget(uint32_t w, uint32_t h,
                                            bool withSrv, uint32_t msaa) {
    if (msaa == 0) msaa = desc_.msaaSamples;
    DepthTarget dt; dt.width = w; dt.height = h;
    D3D11_TEXTURE2D_DESC td{};
    td.Width = w; td.Height = h; td.MipLevels = 1; td.ArraySize = 1;
    td.Format = withSrv ? DXGI_FORMAT_R24G8_TYPELESS : DXGI_FORMAT_D24_UNORM_S8_UINT;
    td.SampleDesc.Count = msaa;
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_DEPTH_STENCIL | (withSrv ? D3D11_BIND_SHADER_RESOURCE : 0);
    if (FAILED(device_->CreateTexture2D(&td, nullptr, &dt.texture))) return {};
    D3D11_DEPTH_STENCIL_VIEW_DESC dsv{};
    dsv.Format = DXGI_FORMAT_D24_UNORM_S8_UINT;
    dsv.ViewDimension = msaa > 1 ? D3D11_DSV_DIMENSION_TEXTURE2DMS
                                              : D3D11_DSV_DIMENSION_TEXTURE2D;
    if (FAILED(device_->CreateDepthStencilView(dt.texture.Get(), &dsv, &dt.dsv))) return {};
    if (withSrv) {
        D3D11_SHADER_RESOURCE_VIEW_DESC srv{};
        srv.Format = DXGI_FORMAT_R24_UNORM_X8_TYPELESS;
        srv.ViewDimension = msaa > 1 ? D3D11_SRV_DIMENSION_TEXTURE2DMS
                                                  : D3D11_SRV_DIMENSION_TEXTURE2D;
        srv.Texture2D.MipLevels = 1;
        if (FAILED(device_->CreateShaderResourceView(dt.texture.Get(), &srv, &dt.srv)))
            return {};
    }
    return dt;
}

} // namespace ne::render
