#include "lightfeather_renderer.h"
#include "renderer_internal.h"

namespace lightfeather {
bool Renderer::Initialize(HWND hwnd, int width, int height) {
    m_hwnd = hwnd;
    m_width = width;
    m_height = height;
    if (!CreateDeviceAndSwapChain(hwnd)) return false;
    if (!CreateRenderTarget()) return false;
    if (!CreateShadersAndLayout()) return false;
    // 3D/post-process resources are created lazily on first 3D use (Begin3D)
    // so 2D-only games do not depend on 3D shader compilation/resources.
    if (!CreateVertexBuffer()) return false;
    return true;
}

void Renderer::Shutdown() {
    m_in3D = false;
    m_postActive = false;
    m_stats = RenderStats{};
    m_vertexCount = 0;
    std::vector<Vertex>().swap(m_vertices);
    m_maxVertices = kDefaultMaxVertices;
    m_shadowPassActive = false;
    m_shadowReady = false;
    if (m_context) m_context->ClearState();
    ReleasePostProcessResources();
    ReleaseShadowResources();
    ReleaseDepthStencil();
    ReleaseRenderTarget();
    m_vertexBuffer.Reset();
    m_layout.Reset();
    m_vs.Reset();
    m_ps.Reset();
    m_sampler.Reset();
    m_blendState.Reset();
    m_rasterState.Reset();
    m_sceneConstants.Reset();
    m_layout3D.Reset();
    m_layout3DInstanced.Reset();
    m_vs3D.Reset();
    m_vs3DInstanced.Reset();
    m_instanceBuffer.Reset();
    m_ps3D.Reset();
    m_depthState3D.Reset();
    m_rasterState3D.Reset();
    m_shadowVS.Reset();
    m_shadowVSInstanced.Reset();
    m_layoutShadowInstanced.Reset();
    m_shadowPS.Reset();
    m_shadowConstants.Reset();
    m_shadowSampler.Reset();
    m_shadowRasterState.Reset();
    m_postVS.Reset();
    m_postPSBright.Reset();
    m_postPSBlur.Reset();
    m_postPSComposite.Reset();
    m_postConstants.Reset();
    m_meshes.clear();
    m_clipStack.clear();
    m_textureViews.clear();
    m_textures.clear();
    m_whiteTexture = InvalidTexture;
    m_batchTexture = InvalidTexture;
    m_frameLatencyWaitable = nullptr; // handle is owned by the swap chain
    m_swapChain.Reset();
    m_context.Reset();
    m_device.Reset();
}

bool Renderer::CreateDeviceAndSwapChain(HWND hwnd) {
    UINT flags = 0;
#ifdef _DEBUG
    flags |= D3D11_CREATE_DEVICE_DEBUG;
#endif
    D3D_FEATURE_LEVEL created = kPreferredFeatureLevel;

    BOOL allowTearing = FALSE;
    {
        ComPtr<IDXGIFactory5> factory5;
        if (SUCCEEDED(CreateDXGIFactory1(IID_PPV_ARGS(&factory5))) && factory5) {
            if (FAILED(factory5->CheckFeatureSupport(DXGI_FEATURE_PRESENT_ALLOW_TEARING,
                                                     &allowTearing, sizeof(allowTearing)))) {
                allowTearing = FALSE;
            }
        }
    }
    m_allowTearing = (allowTearing == TRUE);

    // Prefer a flip-model swap chain with a frame-latency waitable object
    // (the same DXGI mechanism NVIDIA Reflex and AMD Anti-Lag hook into).
    auto create = [&](bool waitable) -> HRESULT {
        DXGI_SWAP_CHAIN_DESC sd = {};
        sd.BufferCount = kSwapChainBufferCount;
        sd.BufferDesc.Width = m_width;
        sd.BufferDesc.Height = m_height;
        sd.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        sd.BufferDesc.RefreshRate.Numerator = kDefaultRefreshNumerator;
        sd.BufferDesc.RefreshRate.Denominator = kDefaultRefreshDenominator;
        sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
        sd.OutputWindow = hwnd;
        sd.SampleDesc.Count = kSampleCountNoMsaa;
        sd.Windowed = TRUE;
        if (waitable) {
            sd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
            sd.Flags = DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT;
            if (m_allowTearing) sd.Flags |= DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING;
        } else {
            sd.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;
            sd.Flags = 0;
        }
        HRESULT hr = D3D11CreateDeviceAndSwapChain(
            nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, flags,
            kFeatureLevels, ARRAYSIZE(kFeatureLevels), D3D11_SDK_VERSION,
            &sd, &m_swapChain, &m_device, &created, &m_context);
        if (FAILED(hr)) {
            hr = D3D11CreateDeviceAndSwapChain(
                nullptr, D3D_DRIVER_TYPE_WARP, nullptr, flags,
                kFeatureLevels, ARRAYSIZE(kFeatureLevels), D3D11_SDK_VERSION,
                &sd, &m_swapChain, &m_device, &created, &m_context);
        }
        if (SUCCEEDED(hr)) m_swapChainFlags = sd.Flags;
        return hr;
    };

    HRESULT hr = create(true);
    if (FAILED(hr)) hr = create(false);
    if (FAILED(hr)) return false;

    SetMaximumFrameLatency(m_maxFrameLatency);

    ComPtr<IDXGISwapChain2> swapChain2;
    if (SUCCEEDED(m_swapChain.As(&swapChain2))) {
        m_frameLatencyWaitable = swapChain2->GetFrameLatencyWaitableObject();
    }
    return true;
}

void Renderer::SetMaximumFrameLatency(unsigned frames) {
    m_maxFrameLatency = std::clamp(frames, kMinFrameLatency, kMaxFrameLatency);

    ComPtr<IDXGISwapChain2> swapChain2;
    if (m_swapChain && SUCCEEDED(m_swapChain.As(&swapChain2))) {
        // When using DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT the
        // swap chain owns frame latency. Setting IDXGIDevice1::SetMaximumFrameLatency
        // as well creates a second throttling mechanism and can deadlock/stall.
        swapChain2->SetMaximumFrameLatency(m_maxFrameLatency);
        return;
    }

    // Fallback for non-waitable swap chains (legacy discard).
    ComPtr<IDXGIDevice1> dxgiDevice;
    if (m_device && SUCCEEDED(m_device.As(&dxgiDevice))) {
        dxgiDevice->SetMaximumFrameLatency(m_maxFrameLatency);
    }
}

void Renderer::WaitForFrameLatency() {
    if (!m_frameLatencyWaitable) return;
    // The waitable object is owned by the swap chain (waitable flip model).
    // Keep this as a plain wait: pumping/dispatching messages here would
    // deliver input before Engine::Run calls Input::BeginFrame(), which drops
    // button/key press edges. With correct frame-latency setup this wait is
    // short (vblank-paced), not a freeze.
    WaitForSingleObjectEx(m_frameLatencyWaitable, kFrameLatencyWaitTimeoutMs, TRUE);
}

bool Renderer::CreateRenderTarget() {
    ComPtr<ID3D11Texture2D> backBuffer;
    HRESULT hr = m_swapChain->GetBuffer(kBackBufferIndex, IID_PPV_ARGS(&backBuffer));
    if (FAILED(hr)) return false;
    hr = m_device->CreateRenderTargetView(backBuffer.Get(), nullptr, &m_rtv);
    return SUCCEEDED(hr);
}

void Renderer::ReleaseRenderTarget() {
    m_rtv.Reset();
}

bool Renderer::CreateDepthStencil() {
    D3D11_TEXTURE2D_DESC desc = {};
    desc.Width = static_cast<UINT>(m_width);
    desc.Height = static_cast<UINT>(m_height);
    desc.MipLevels = kTextureMipLevels;
    desc.ArraySize = kTextureArraySize;
    desc.Format = kDepthFormat;
    desc.SampleDesc.Count = kSampleCountNoMsaa;
    desc.Usage = D3D11_USAGE_DEFAULT;
    desc.BindFlags = D3D11_BIND_DEPTH_STENCIL;
    if (FAILED(m_device->CreateTexture2D(&desc, nullptr, &m_depthTexture))) return false;
    if (FAILED(m_device->CreateDepthStencilView(m_depthTexture.Get(), nullptr, &m_dsv))) {
        m_depthTexture.Reset();
        return false;
    }
    return true;
}

void Renderer::ReleaseDepthStencil() {
    m_dsv.Reset();
    m_depthTexture.Reset();
}

bool Renderer::OnResize(int width, int height) {
    if (!m_swapChain || width <= 0 || height <= 0) return false;
    if (width == m_width && height == m_height && m_rtv) return true;
    m_in3D = false;
    m_postActive = false;
    m_context->OMSetRenderTargets(0, nullptr, nullptr);
    ReleasePostProcessTargets();
    ReleaseRenderTarget();
    ReleaseDepthStencil();
    HRESULT hr = m_swapChain->ResizeBuffers(0, static_cast<UINT>(width), static_cast<UINT>(height),
                                            DXGI_FORMAT_UNKNOWN, m_swapChainFlags);
    if (FAILED(hr)) {
        CreateRenderTarget();
        if (m_postVS) CreatePostProcessTargets();
        return false;
    }

    if (!CreateRenderTarget()) return false;
    m_width = width;
    m_height = height;
    if (m_postVS) CreatePostProcessTargets();
    // OnResize may be called between queued 2D draws and Flush/EndFrame.
    // Restore the 2D target/pipeline so pending vertices are not dropped.
    Bind2DPipeline();
    return true;
}

void Renderer::BeginFrame(const Color& clear) {
    m_in3D = false;
    m_postActive = false;
    m_clearColor = clear;
    m_stats = RenderStats{};
    m_vertexCount = 0;
    m_batchTexture = m_whiteTexture;
    m_clipStack.clear();
    if (!m_rtv) return;

    float clearColor[4] = { clear.r, clear.g, clear.b, clear.a };
    m_context->ClearRenderTargetView(m_rtv.Get(), clearColor);
    Bind2DPipeline();
}

void Renderer::EndFrame() {
    if (m_in3D) End3D();
    Flush();
    UINT interval = m_vsync ? kVSyncPresentInterval : kNoVSyncPresentInterval;
    UINT presentFlags = 0;
    if (!m_vsync && m_allowTearing && (m_swapChainFlags & DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING)) {
        interval = 0;
        presentFlags = DXGI_PRESENT_ALLOW_TEARING;
    }
    if (m_beforePresent) m_beforePresent(m_presentCallbackContext);
    m_swapChain->Present(interval, presentFlags);
    if (m_afterPresent) m_afterPresent(m_presentCallbackContext);
}

} // namespace lightfeather
