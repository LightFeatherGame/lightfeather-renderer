#include "lightfeather_renderer.h"
#include "renderer_internal.h"

namespace lightfeather {
void Renderer::SetPostProcess(const PostProcessParams& params) {
    m_post = params;
    m_postPreset = PostProcessPreset::Custom;
}

void Renderer::SetPostProcessPreset(PostProcessPreset preset) {
    m_postPreset = preset;
    PostProcessParams p;
    switch (preset) {
    case PostProcessPreset::Off:
        p.enabled = false;
        break;
    case PostProcessPreset::Low:
        p.exposure = 1.00f; p.bloomIntensity = 0.20f; p.bloomPasses = 1;
        p.vignette = 0.18f; p.saturation = 1.02f; p.contrast = 1.02f;
        p.grain = 0.0f; p.chromaticAberration = 0.0f; p.fxaa = false;
        break;
    case PostProcessPreset::Medium:
        p.exposure = 1.03f; p.bloomIntensity = 0.32f; p.bloomPasses = 1;
        p.vignette = 0.28f; p.saturation = 1.05f; p.contrast = 1.03f;
        p.grain = 0.008f; p.chromaticAberration = 0.0f;
        break;
    case PostProcessPreset::High:
        break; // struct defaults
    case PostProcessPreset::Cinematic:
        p.exposure = 1.08f; p.bloomThreshold = 0.70f; p.bloomIntensity = 0.55f;
        p.bloomPasses = kMaxBloomPasses; p.vignette = 0.50f;
        p.saturation = 1.12f; p.contrast = 1.10f; p.grain = 0.025f;
        p.chromaticAberration = 0.003f;
        break;
    case PostProcessPreset::Custom:
        return;
    }
    m_post = p;
}

bool Renderer::CreateOffscreenTarget(int width, int height, DXGI_FORMAT format,
                                     ComPtr<ID3D11Texture2D>& texture,
                                     ComPtr<ID3D11RenderTargetView>& rtv,
                                     ComPtr<ID3D11ShaderResourceView>& srv) {
    texture.Reset();
    rtv.Reset();
    srv.Reset();
    D3D11_TEXTURE2D_DESC desc = {};
    desc.Width = static_cast<UINT>(width);
    desc.Height = static_cast<UINT>(height);
    desc.MipLevels = kTextureMipLevels;
    desc.ArraySize = kTextureArraySize;
    desc.Format = format;
    desc.SampleDesc.Count = kSampleCountNoMsaa;
    desc.Usage = D3D11_USAGE_DEFAULT;
    desc.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    if (FAILED(m_device->CreateTexture2D(&desc, nullptr, &texture))) return false;
    if (FAILED(m_device->CreateRenderTargetView(texture.Get(), nullptr, &rtv))) return false;
    if (FAILED(m_device->CreateShaderResourceView(texture.Get(), nullptr, &srv))) return false;
    return true;
}

bool Renderer::CreatePostProcessResources() {
    if (!m_device || m_width <= 0 || m_height <= 0) return false;
    ReleasePostProcessResources();

    UINT compileFlags = D3DCOMPILE_ENABLE_STRICTNESS;
#ifdef _DEBUG
    compileFlags |= D3DCOMPILE_DEBUG;
#endif
    ComPtr<ID3DBlob> vsBlob, brightBlob, blurBlob, compositeBlob, errBlob;
    const size_t sourceLen = strlen(kPostShaderSource);
    HRESULT hr = D3DCompile(kPostShaderSource, sourceLen, kPostShaderSourceName, nullptr, nullptr,
        kVertexShaderEntry, kVertexShaderTarget, compileFlags, 0, &vsBlob, &errBlob);
    if (FAILED(hr)) { ReleasePostProcessResources(); return false; }
    hr = D3DCompile(kPostShaderSource, sourceLen, kPostShaderSourceName, nullptr, nullptr,
        kPostBrightEntry, kPixelShaderTarget, compileFlags, 0, &brightBlob, &errBlob);
    if (FAILED(hr)) { ReleasePostProcessResources(); return false; }
    hr = D3DCompile(kPostShaderSource, sourceLen, kPostShaderSourceName, nullptr, nullptr,
        kPostBlurEntry, kPixelShaderTarget, compileFlags, 0, &blurBlob, &errBlob);
    if (FAILED(hr)) { ReleasePostProcessResources(); return false; }
    hr = D3DCompile(kPostShaderSource, sourceLen, kPostShaderSourceName, nullptr, nullptr,
        kPostCompositeEntry, kPixelShaderTarget, compileFlags, 0, &compositeBlob, &errBlob);
    if (FAILED(hr)) { ReleasePostProcessResources(); return false; }

    hr = m_device->CreateVertexShader(vsBlob->GetBufferPointer(), vsBlob->GetBufferSize(), nullptr, &m_postVS);
    if (FAILED(hr)) { ReleasePostProcessResources(); return false; }
    hr = m_device->CreatePixelShader(brightBlob->GetBufferPointer(), brightBlob->GetBufferSize(), nullptr, &m_postPSBright);
    if (FAILED(hr)) { ReleasePostProcessResources(); return false; }
    hr = m_device->CreatePixelShader(blurBlob->GetBufferPointer(), blurBlob->GetBufferSize(), nullptr, &m_postPSBlur);
    if (FAILED(hr)) { ReleasePostProcessResources(); return false; }
    hr = m_device->CreatePixelShader(compositeBlob->GetBufferPointer(), compositeBlob->GetBufferSize(), nullptr, &m_postPSComposite);
    if (FAILED(hr)) { ReleasePostProcessResources(); return false; }

    D3D11_BUFFER_DESC cb = {};
    cb.ByteWidth = sizeof(PostConstants);
    cb.Usage = D3D11_USAGE_DYNAMIC;
    cb.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    cb.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    hr = m_device->CreateBuffer(&cb, nullptr, &m_postConstants);
    if (FAILED(hr)) { ReleasePostProcessResources(); return false; }

    return CreatePostProcessTargets();
}

bool Renderer::CreatePostProcessTargets() {
    if (!m_device || m_width <= 0 || m_height <= 0) return false;
    ReleasePostProcessTargets();

    // Prefer an HDR float16 scene target for physically nicer bloom; fall back
    // to RGBA8 on feature levels / adapters without blendable float16 support.
    DXGI_FORMAT format = DXGI_FORMAT_R8G8B8A8_UNORM;
    UINT support = 0;
    constexpr UINT kHdrNeeds = D3D11_FORMAT_SUPPORT_RENDER_TARGET |
                               D3D11_FORMAT_SUPPORT_SHADER_SAMPLE |
                               D3D11_FORMAT_SUPPORT_BLENDABLE;
    if (SUCCEEDED(m_device->CheckFormatSupport(DXGI_FORMAT_R16G16B16A16_FLOAT, &support)) &&
        (support & kHdrNeeds) == kHdrNeeds) {
        format = DXGI_FORMAT_R16G16B16A16_FLOAT;
    }
    m_bloomWidth = (std::max)(1, m_width / kBloomDivisor);
    m_bloomHeight = (std::max)(1, m_height / kBloomDivisor);

    if (!CreateOffscreenTarget(m_width, m_height, format,
                               m_sceneTexture, m_sceneRtv, m_sceneSrv)) {
        ReleasePostProcessTargets();
        return false;
    }
    for (int i = 0; i < kBloomBufferCount; ++i) {
        if (!CreateOffscreenTarget(m_bloomWidth, m_bloomHeight, format,
                                   m_bloomTexture[i], m_bloomRtv[i], m_bloomSrv[i])) {
            ReleasePostProcessTargets();
            return false;
        }
    }
    return true;
}

void Renderer::ReleasePostProcessTargets() {
    m_sceneRtv.Reset();
    m_sceneSrv.Reset();
    m_sceneTexture.Reset();
    for (int i = 0; i < kBloomBufferCount; ++i) {
        m_bloomRtv[i].Reset();
        m_bloomSrv[i].Reset();
        m_bloomTexture[i].Reset();
    }
    m_bloomWidth = 0;
    m_bloomHeight = 0;
}

void Renderer::ReleasePostProcessResources() {
    ReleasePostProcessTargets();
    m_postVS.Reset();
    m_postPSBright.Reset();
    m_postPSBlur.Reset();
    m_postPSComposite.Reset();
    m_postConstants.Reset();
}

void Renderer::UpdatePostConstants(const void* data, size_t size) {
    if (!m_postConstants || !data) return;
    D3D11_MAPPED_SUBRESOURCE mapped = {};
    if (SUCCEEDED(m_context->Map(m_postConstants.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped))) {
        std::memcpy(mapped.pData, data, size);
        m_context->Unmap(m_postConstants.Get(), 0);
    }
    ID3D11Buffer* cb = m_postConstants.Get();
    m_context->PSSetConstantBuffers(kFirstResourceSlot, 1, &cb);
}

void Renderer::RenderPostProcess() {
    if (!m_post.enabled || !m_sceneRtv || !m_sceneSrv || !m_rtv ||
        !m_postVS || !m_postPSBright || !m_postPSBlur || !m_postPSComposite ||
        !m_postConstants || m_bloomWidth <= 0 || m_bloomHeight <= 0) {
        return;
    }

    const float invW = 1.0f / static_cast<float>(m_width);
    const float invH = 1.0f / static_cast<float>(m_height);
    const float invBW = 1.0f / static_cast<float>(m_bloomWidth);
    const float invBH = 1.0f / static_cast<float>(m_bloomHeight);
    const float time = static_cast<float>(GetTickCount64() & 0xFFFF) * 0.001f;
    const int passes = std::clamp(m_post.bloomPasses, 1, kMaxBloomPasses);

    m_context->OMSetRenderTargets(0, nullptr, nullptr);
    m_context->OMSetDepthStencilState(nullptr, 0);
    m_context->OMSetBlendState(nullptr, kOpaqueBlendFactor, kAllSamplesMask);
    m_context->RSSetState(m_rasterState3D.Get());
    m_context->IASetVertexBuffers(kFirstResourceSlot, 0, nullptr, nullptr, nullptr);
    m_context->IASetInputLayout(nullptr);
    m_context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    m_context->VSSetShader(m_postVS.Get(), nullptr, 0);
    m_context->PSSetSamplers(kFirstResourceSlot, 1, m_sampler.GetAddressOf());

    D3D11_VIEWPORT vp = {};
    vp.MinDepth = kMinViewportDepth;
    vp.MaxDepth = kMaxViewportDepth;

    auto drawTo = [&](ID3D11RenderTargetView* rtv, int w, int h) {
        vp.Width = static_cast<float>(w);
        vp.Height = static_cast<float>(h);
        m_context->OMSetRenderTargets(1, &rtv, nullptr);
        m_context->RSSetViewports(1, &vp);
        m_context->Draw(kFullscreenTriangleVertices, 0);
    };
    auto bindScene = [&]() {
        ID3D11ShaderResourceView* srv = m_sceneSrv.Get();
        m_context->PSSetShaderResources(kFirstResourceSlot, 1, &srv);
    };
    auto bindBloom = [&](int index) {
        ID3D11ShaderResourceView* srv = m_bloomSrv[index].Get();
        m_context->PSSetShaderResources(kFirstResourceSlot, 1, &srv);
    };

    // 1. Bright-pass extraction into half-res buffer 0.
    {
        PostConstants c = {};
        SetPostFloat4(c, 0, m_post.exposure, m_post.bloomThreshold,
                      m_post.bloomIntensity, m_post.bloomSpread);
        SetPostFloat4(c, 1, m_post.vignette, m_post.saturation,
                      m_post.contrast, m_post.grain);
        SetPostFloat4(c, 2, invW, invH, time, m_post.chromaticAberration);
        SetPostFloat4(c, 3, 0.0f, 0.0f, m_post.fxaa ? 1.0f : 0.0f, m_post.tonemap ? 1.0f : 0.0f);
        UpdatePostConstants(&c, sizeof(c));
        m_context->PSSetShader(m_postPSBright.Get(), nullptr, 0);
        bindScene();
        drawTo(m_bloomRtv[0].Get(), m_bloomWidth, m_bloomHeight);
    }

    // 2. Separable Gaussian blur (ping-pong), wider on the second iteration.
    m_context->PSSetShader(m_postPSBlur.Get(), nullptr, 0);
    for (int pass = 0; pass < passes; ++pass) {
        const float spread = m_post.bloomSpread * (1.0f + pass * kBloomPassSpreadStep);
        for (int axis = 0; axis < 2; ++axis) {
            const int src = axis == 0 ? 0 : 1;
            const int dst = axis == 0 ? 1 : 0;
            PostConstants c = {};
            SetPostFloat4(c, 0, m_post.exposure, m_post.bloomThreshold,
                          m_post.bloomIntensity, spread);
            SetPostFloat4(c, 1, m_post.vignette, m_post.saturation,
                          m_post.contrast, m_post.grain);
            SetPostFloat4(c, 2, invBW, invBH, time, m_post.chromaticAberration);
            SetPostFloat4(c, 3, axis == 0 ? spread * invBW : 0.0f,
                          axis == 1 ? spread * invBH : 0.0f, 0.0f, 0.0f);
            UpdatePostConstants(&c, sizeof(c));
            bindBloom(src);
            drawTo(m_bloomRtv[dst].Get(), m_bloomWidth, m_bloomHeight);
        }
    }

    // 3. Final composite into the swap chain (bloom buffer 0 holds the result).
    {
        PostConstants c = {};
        SetPostFloat4(c, 0, m_post.exposure, m_post.bloomThreshold,
                      m_post.bloomIntensity, m_post.bloomSpread);
        SetPostFloat4(c, 1, m_post.vignette, m_post.saturation,
                      m_post.contrast, m_post.grain);
        SetPostFloat4(c, 2, invW, invH, time, m_post.chromaticAberration);
        SetPostFloat4(c, 3, 0.0f, 0.0f, m_post.fxaa ? 1.0f : 0.0f, m_post.tonemap ? 1.0f : 0.0f);
        UpdatePostConstants(&c, sizeof(c));
        m_context->PSSetShader(m_postPSComposite.Get(), nullptr, 0);
        ID3D11ShaderResourceView* srvs[2] = { m_sceneSrv.Get(), m_bloomSrv[0].Get() };
        m_context->PSSetShaderResources(kFirstResourceSlot, 2, srvs);
        drawTo(m_rtv.Get(), m_width, m_height);
    }

    // Unbind SRVs so the scene texture can be bound as an RTV next frame.
    ID3D11ShaderResourceView* empty[2] = { nullptr, nullptr };
    m_context->PSSetShaderResources(kFirstResourceSlot, 2, empty);
}

} // namespace lightfeather
