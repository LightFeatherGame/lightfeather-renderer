#include "lightfeather_renderer.h"
#include "renderer_internal.h"
#include <string>

namespace lightfeather {
void Renderer::SetPostProcess(const PostProcessParams& params) {
    const int oldSamples = std::clamp(m_post.msaaSamples, 1, 8);
    const bool structural = oldSamples != std::clamp(params.msaaSamples, 1, 8) ||
                            m_post.enabled != params.enabled ||
                            m_post.taa != params.taa || m_post.ssao != params.ssao;
    m_post = params;
    m_postPreset = PostProcessPreset::Custom;
    if (structural && m_postVS) CreatePostProcessTargets();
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
    const int oldSamples = std::clamp(m_post.msaaSamples, 1, 8);
    const bool structural = oldSamples != std::clamp(p.msaaSamples, 1, 8) ||
                            m_post.enabled != p.enabled ||
                            m_post.taa != p.taa || m_post.ssao != p.ssao;
    m_post = p;
    m_postPreset = preset;
    if (structural && m_postVS) CreatePostProcessTargets();
}

bool Renderer::CreateOffscreenTarget(int width, int height, DXGI_FORMAT format,
                                     ComPtr<ID3D11Texture2D>& texture,
                                     ComPtr<ID3D11RenderTargetView>& rtv,
                                     ComPtr<ID3D11ShaderResourceView>& srv,
                                     UINT sampleCount) {
    texture.Reset();
    rtv.Reset();
    srv.Reset();
    D3D11_TEXTURE2D_DESC desc = {};
    desc.Width = static_cast<UINT>(width);
    desc.Height = static_cast<UINT>(height);
    desc.MipLevels = kTextureMipLevels;
    desc.ArraySize = kTextureArraySize;
    desc.Format = format;
    desc.SampleDesc.Count = (std::max)(1u, sampleCount);
    desc.SampleDesc.Quality = 0;
    desc.Usage = D3D11_USAGE_DEFAULT;
    desc.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    if (FAILED(m_device->CreateTexture2D(&desc, nullptr, &texture))) return false;
    if (FAILED(m_device->CreateRenderTargetView(texture.Get(), nullptr, &rtv))) {
        texture.Reset();
        return false;
    }
    if (FAILED(m_device->CreateShaderResourceView(texture.Get(), nullptr, &srv))) {
        rtv.Reset();
        texture.Reset();
        return false;
    }
    return true;
}

bool Renderer::CreatePostDepthTarget(int samples) {
    ReleasePostDepthTargets();
    if (!m_device || m_width <= 0 || m_height <= 0) return false;
    samples = (std::max)(1, samples);

    if (samples > 1) {
        D3D11_TEXTURE2D_DESC depthDesc = {};
        depthDesc.Width = static_cast<UINT>(m_width);
        depthDesc.Height = static_cast<UINT>(m_height);
        depthDesc.MipLevels = kTextureMipLevels;
        depthDesc.ArraySize = kTextureArraySize;
        depthDesc.Format = DXGI_FORMAT_R32_TYPELESS;
        depthDesc.SampleDesc.Count = static_cast<UINT>(samples);
        depthDesc.SampleDesc.Quality = 0;
        depthDesc.Usage = D3D11_USAGE_DEFAULT;
        depthDesc.BindFlags = D3D11_BIND_DEPTH_STENCIL | D3D11_BIND_SHADER_RESOURCE;
        if (FAILED(m_device->CreateTexture2D(&depthDesc, nullptr, &m_msaaDepthTexture))) return false;
        D3D11_DEPTH_STENCIL_VIEW_DESC dsvDesc = {};
        dsvDesc.Format = DXGI_FORMAT_D32_FLOAT;
        dsvDesc.ViewDimension = D3D11_DSV_DIMENSION_TEXTURE2DMS;
        if (FAILED(m_device->CreateDepthStencilView(m_msaaDepthTexture.Get(), &dsvDesc,
                                                    &m_msaaDepthDsv))) {
            ReleasePostDepthTargets();
            return false;
        }
        D3D11_SHADER_RESOURCE_VIEW_DESC srvDesc = {};
        srvDesc.Format = DXGI_FORMAT_R32_FLOAT;
        srvDesc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2DMS;
        if (FAILED(m_device->CreateShaderResourceView(m_msaaDepthTexture.Get(), &srvDesc,
                                                      &m_msaaDepthSrv))) {
            ReleasePostDepthTargets();
            return false;
        }
        // Single-sample nearest-depth target consumed by SSAO and TAA. The
        // downsample pass reads all MSAA samples explicitly, avoiding driver
        // differences in depth ResolveSubresource behavior.
        if (!CreateOffscreenTarget(m_width, m_height, DXGI_FORMAT_R32_FLOAT,
                                   m_depthResolveTexture, m_depthResolveRtv,
                                   m_depthResolveSrv)) {
            ReleasePostDepthTargets();
            return false;
        }
        return true;
    }

    D3D11_TEXTURE2D_DESC desc = {};
    desc.Width = static_cast<UINT>(m_width);
    desc.Height = static_cast<UINT>(m_height);
    desc.MipLevels = kTextureMipLevels;
    desc.ArraySize = kTextureArraySize;
    desc.Format = DXGI_FORMAT_R32_TYPELESS;
    desc.SampleDesc.Count = kSampleCountNoMsaa;
    desc.SampleDesc.Quality = 0;
    desc.Usage = D3D11_USAGE_DEFAULT;
    desc.BindFlags = D3D11_BIND_DEPTH_STENCIL | D3D11_BIND_SHADER_RESOURCE;
    if (FAILED(m_device->CreateTexture2D(&desc, nullptr, &m_postDepthTexture))) return false;
    D3D11_DEPTH_STENCIL_VIEW_DESC dsvDesc = {};
    dsvDesc.Format = DXGI_FORMAT_D32_FLOAT;
    dsvDesc.ViewDimension = D3D11_DSV_DIMENSION_TEXTURE2D;
    if (FAILED(m_device->CreateDepthStencilView(m_postDepthTexture.Get(), &dsvDesc, &m_postDepthDsv))) {
        ReleasePostDepthTargets();
        return false;
    }
    D3D11_SHADER_RESOURCE_VIEW_DESC srvDesc = {};
    srvDesc.Format = DXGI_FORMAT_R32_FLOAT;
    srvDesc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
    srvDesc.Texture2D.MipLevels = 1;
    if (FAILED(m_device->CreateShaderResourceView(m_postDepthTexture.Get(), &srvDesc, &m_postDepthSrv))) {
        ReleasePostDepthTargets();
        return false;
    }
    return true;
}

void Renderer::ReleasePostDepthTargets() {
    m_msaaDepthSrv.Reset();
    m_msaaDepthDsv.Reset();
    m_msaaDepthTexture.Reset();
    m_postDepthSrv.Reset();
    m_postDepthDsv.Reset();
    m_postDepthTexture.Reset();
    m_depthResolveRtv.Reset();
    m_depthResolveSrv.Reset();
    m_depthResolveTexture.Reset();
}

bool Renderer::CreatePostProcessResources() {
    if (!m_device || m_width <= 0 || m_height <= 0) return false;
    ReleasePostProcessResources();

    UINT compileFlags = D3DCOMPILE_ENABLE_STRICTNESS;
#ifdef _DEBUG
    compileFlags |= D3DCOMPILE_DEBUG;
#endif
    ComPtr<ID3DBlob> vsBlob, brightBlob, blurBlob, compositeBlob;
    ComPtr<ID3DBlob> ssaoBlob, ssaoBlurBlob, taaBlob, depthResolveBlob, errBlob;
    const size_t sourceLen = strlen(kPostShaderSource);
    auto logCompileError = [&](const char* entry) {
        if (!errBlob) return;
        std::string message = "LightFeather post shader compile failed [";
        message += entry;
        message += "]: ";
        message.append(static_cast<const char*>(errBlob->GetBufferPointer()), errBlob->GetBufferSize());
        message += "\n";
        OutputDebugStringA(message.c_str());
    };
    auto compile = [&](const char* entry, const char* target, ComPtr<ID3DBlob>& blob) -> bool {
        errBlob.Reset();
        const HRESULT compiled = D3DCompile(kPostShaderSource, sourceLen, kPostShaderSourceName,
            nullptr, nullptr, entry, target, compileFlags, 0, &blob, &errBlob);
        if (FAILED(compiled)) logCompileError(entry);
        return SUCCEEDED(compiled);
    };
    if (!compile(kVertexShaderEntry, kVertexShaderTarget, vsBlob)) {
        ReleasePostProcessResources();
        return false;
    }
    if (!compile(kPostBrightEntry, kPixelShaderTarget, brightBlob) ||
        !compile(kPostBlurEntry, kPixelShaderTarget, blurBlob) ||
        !compile(kPostCompositeEntry, kPixelShaderTarget, compositeBlob) ||
        !compile(kPostSsaoEntry, kPixelShaderTarget, ssaoBlob) ||
        !compile(kPostSsaoBlurEntry, kPixelShaderTarget, ssaoBlurBlob) ||
        !compile(kPostTaaEntry, kPixelShaderTarget, taaBlob) ||
        !compile(kPostDepthResolveEntry, kPixelShaderTarget, depthResolveBlob)) {
        ReleasePostProcessResources();
        return false;
    }

    HRESULT hr = m_device->CreateVertexShader(vsBlob->GetBufferPointer(), vsBlob->GetBufferSize(), nullptr, &m_postVS);
    if (FAILED(hr)) { ReleasePostProcessResources(); return false; }
    auto createPS = [&](ID3DBlob* blob, ComPtr<ID3D11PixelShader>& ps) -> bool {
        return SUCCEEDED(m_device->CreatePixelShader(blob->GetBufferPointer(), blob->GetBufferSize(), nullptr, &ps));
    };
    if (!createPS(brightBlob.Get(), m_postPSBright) || !createPS(blurBlob.Get(), m_postPSBlur) ||
        !createPS(depthResolveBlob.Get(), m_postPSDepthResolve) ||
        !createPS(compositeBlob.Get(), m_postPSComposite) || !createPS(ssaoBlob.Get(), m_postPSSsao) ||
        !createPS(ssaoBlurBlob.Get(), m_postPSSsaoBlur) || !createPS(taaBlob.Get(), m_postPSTaa)) {
        ReleasePostProcessResources();
        return false;
    }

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
    m_sceneFormat = format;
    m_bloomWidth = (std::max)(1, m_width / kBloomDivisor);
    m_bloomHeight = (std::max)(1, m_height / kBloomDivisor);

    if (!CreateOffscreenTarget(m_width, m_height, format,
                               m_sceneTexture, m_sceneRtv, m_sceneSrv)) {
        ReleasePostProcessTargets();
        return false;
    }

    // Choose the requested MSAA level only after checking both the colour and
    // depth formats. Unsupported requests degrade deterministically to 1x.
    int requested = std::clamp(m_post.msaaSamples, 1, 8);
    if (requested > 1) {
        if (requested <= 2) requested = 2;
        else if (requested <= 4) requested = 4;
        else requested = 8;
    }
    m_msaaSamples = 1;
    for (int candidate = requested; candidate > 1; candidate /= 2) {
        UINT colorQuality = 0;
        UINT depthQuality = 0;
        UINT colorSupport = 0;
        UINT depthSupport = 0;
        const bool colorOk = SUCCEEDED(m_device->CheckMultisampleQualityLevels(format,
            static_cast<UINT>(candidate), &colorQuality)) && colorQuality > 0 &&
            SUCCEEDED(m_device->CheckFormatSupport(format, &colorSupport)) &&
            (colorSupport & D3D11_FORMAT_SUPPORT_MULTISAMPLE_RENDERTARGET) &&
            (colorSupport & D3D11_FORMAT_SUPPORT_MULTISAMPLE_RESOLVE);
        const bool depthOk = SUCCEEDED(m_device->CheckMultisampleQualityLevels(DXGI_FORMAT_D32_FLOAT,
            static_cast<UINT>(candidate), &depthQuality)) && depthQuality > 0 &&
            SUCCEEDED(m_device->CheckFormatSupport(DXGI_FORMAT_D32_FLOAT, &depthSupport)) &&
            (depthSupport & D3D11_FORMAT_SUPPORT_DEPTH_STENCIL) &&
            (depthSupport & D3D11_FORMAT_SUPPORT_MULTISAMPLE_RENDERTARGET);
        if (!colorOk || !depthOk) continue;

        D3D11_TEXTURE2D_DESC desc = {};
        desc.Width = static_cast<UINT>(m_width);
        desc.Height = static_cast<UINT>(m_height);
        desc.MipLevels = kTextureMipLevels;
        desc.ArraySize = kTextureArraySize;
        desc.Format = format;
        desc.SampleDesc.Count = static_cast<UINT>(candidate);
        desc.SampleDesc.Quality = 0;
        desc.Usage = D3D11_USAGE_DEFAULT;
        desc.BindFlags = D3D11_BIND_RENDER_TARGET;
        ComPtr<ID3D11Texture2D> msaaTexture;
        ComPtr<ID3D11RenderTargetView> msaaRtv;
        if (SUCCEEDED(m_device->CreateTexture2D(&desc, nullptr, &msaaTexture)) &&
            SUCCEEDED(m_device->CreateRenderTargetView(msaaTexture.Get(), nullptr, &msaaRtv))) {
            m_msaaTexture = msaaTexture;
            m_msaaRtv = msaaRtv;
            m_msaaSamples = candidate;
            break;
        }
    }

    for (int i = 0; i < kBloomBufferCount; ++i) {
        if (!CreateOffscreenTarget(m_bloomWidth, m_bloomHeight, format,
                                   m_bloomTexture[i], m_bloomRtv[i], m_bloomSrv[i])) {
            ReleasePostProcessTargets();
            return false;
        }
    }

    m_ssaoWidth = (std::max)(1, m_width / kBloomDivisor);
    m_ssaoHeight = (std::max)(1, m_height / kBloomDivisor);
    bool ssaoTargetsReady = true;
    for (int i = 0; i < 2; ++i) {
        if (!CreateOffscreenTarget(m_ssaoWidth, m_ssaoHeight, DXGI_FORMAT_R8_UNORM,
                                   m_ssaoTexture[i], m_ssaoRtv[i], m_ssaoSrv[i])) {
            ssaoTargetsReady = false;
            break;
        }
    }
    if (!ssaoTargetsReady) {
        for (int i = 0; i < 2; ++i) {
            m_ssaoSrv[i].Reset();
            m_ssaoRtv[i].Reset();
            m_ssaoTexture[i].Reset();
        }
    }

    bool taaTargetsReady = true;
    for (int i = 0; i < 2; ++i) {
        if (!CreateOffscreenTarget(m_width, m_height, format,
                                   m_taaTexture[i], m_taaRtv[i], m_taaSrv[i])) {
            taaTargetsReady = false;
            break;
        }
    }
    if (!taaTargetsReady) {
        for (int i = 0; i < 2; ++i) {
            m_taaSrv[i].Reset();
            m_taaRtv[i].Reset();
            m_taaTexture[i].Reset();
        }
    }

    const bool depthReady = CreatePostDepthTarget(m_msaaSamples);
    if (!depthReady && m_msaaSamples > 1) {
        m_msaaRtv.Reset();
        m_msaaTexture.Reset();
        m_msaaSamples = 1;
        CreatePostDepthTarget(1);
    }

    const bool depthResolveReady = m_msaaSamples <= 1 ||
        (m_depthResolveSrv && m_depthResolveRtv && m_msaaDepthSrv && m_postPSDepthResolve);
    const ID3D11ShaderResourceView* depthView = depthResolveReady
        ? (m_msaaSamples > 1 ? m_depthResolveSrv.Get() : m_postDepthSrv.Get()) : nullptr;
    m_ssaoActive = m_post.ssao && m_post.enabled && ssaoTargetsReady &&
                   m_postPSSsao && m_postPSSsaoBlur && depthView != nullptr;
    m_taaActive = m_post.taa && m_post.enabled && taaTargetsReady && m_sceneSrv &&
                  m_postPSTaa && depthView != nullptr;
    m_taaHistoryValid = false;
    m_taaHistoryIndex = 0;
    m_taaFrameIndex = 0;
    return true;
}

void Renderer::ReleasePostProcessTargets() {
    ReleasePostDepthTargets();
    m_msaaRtv.Reset();
    m_msaaTexture.Reset();
    m_msaaSamples = 1;
    m_sceneRtv.Reset();
    m_sceneSrv.Reset();
    m_sceneTexture.Reset();
    for (int i = 0; i < kBloomBufferCount; ++i) {
        m_bloomRtv[i].Reset();
        m_bloomSrv[i].Reset();
        m_bloomTexture[i].Reset();
    }
    for (int i = 0; i < 2; ++i) {
        m_ssaoRtv[i].Reset();
        m_ssaoSrv[i].Reset();
        m_ssaoTexture[i].Reset();
        m_taaRtv[i].Reset();
        m_taaSrv[i].Reset();
        m_taaTexture[i].Reset();
    }
    m_bloomWidth = 0;
    m_bloomHeight = 0;
    m_ssaoWidth = 0;
    m_ssaoHeight = 0;
    m_ssaoActive = false;
    m_taaActive = false;
    m_taaHistoryValid = false;
    m_taaHistoryIndex = 0;
    m_taaFrameIndex = 0;
}

void Renderer::ReleasePostProcessResources() {
    ReleasePostProcessTargets();
    m_postVS.Reset();
    m_postPSBright.Reset();
    m_postPSBlur.Reset();
    m_postPSComposite.Reset();
    m_postPSDepthResolve.Reset();
    m_postPSSsao.Reset();
    m_postPSSsaoBlur.Reset();
    m_postPSTaa.Reset();
    m_postPSDepthResolve.Reset();
    m_postConstants.Reset();
}

void Renderer::UpdatePostConstants(const void* data, size_t size) {
    if (!m_postConstants || !data) return;
    D3D11_MAPPED_SUBRESOURCE mapped = {};
    if (SUCCEEDED(m_context->Map(m_postConstants.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped))) {
        std::memcpy(mapped.pData, data, (std::min)(size, sizeof(PostConstants)));
        m_context->Unmap(m_postConstants.Get(), 0);
    }
    ID3D11Buffer* cb = m_postConstants.Get();
    m_context->PSSetConstantBuffers(kFirstResourceSlot, 1, &cb);
}

void Renderer::RenderPostProcess() {
    if (!m_sceneRtv || !m_sceneSrv || !m_rtv || !m_postVS || !m_postPSBright ||
        !m_postPSBlur || !m_postPSComposite || !m_postConstants ||
        m_bloomWidth <= 0 || m_bloomHeight <= 0) {
        return;
    }

    const float invW = 1.0f / static_cast<float>(m_width);
    const float invH = 1.0f / static_cast<float>(m_height);
    const float invBW = 1.0f / static_cast<float>(m_bloomWidth);
    const float invBH = 1.0f / static_cast<float>(m_bloomHeight);
    const float invAOW = m_ssaoWidth > 0 ? 1.0f / static_cast<float>(m_ssaoWidth) : invW;
    const float invAOH = m_ssaoHeight > 0 ? 1.0f / static_cast<float>(m_ssaoHeight) : invH;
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
    auto bindTextures = [&](ID3D11ShaderResourceView* scene, ID3D11ShaderResourceView* bloom,
                            ID3D11ShaderResourceView* ao, ID3D11ShaderResourceView* depth,
                            ID3D11ShaderResourceView* history) {
        // Release the previous pass's RTV before any of those textures become
        // shader inputs. D3D11 otherwise leaves the resource bound as both an
        // output and an input, producing an undefined read (often black).
        m_context->OMSetRenderTargets(0, nullptr, nullptr);
        ID3D11ShaderResourceView* srvs[5] = { scene, bloom, ao, depth, history };
        m_context->PSSetShaderResources(kFirstResourceSlot, 5, srvs);
    };
    auto clearBindings = [&]() {
        ID3D11ShaderResourceView* empty[6] = { nullptr, nullptr, nullptr, nullptr, nullptr, nullptr };
        m_context->PSSetShaderResources(kFirstResourceSlot, 6, empty);
    };
    auto setCompositeConstants = [&](PostConstants& c, bool neutral, float aoStrength,
                                     bool aoApplied, bool taaApplied) {
        if (neutral) {
            SetPostFloat4(c, 0, 1.0f, 1.0f, 0.0f, 1.0f);
            SetPostFloat4(c, 1, 0.0f, 1.0f, 1.0f, 0.0f);
            SetPostFloat4(c, 2, invW, invH, 0.0f, 0.0f);
            SetPostFloat4(c, 3, 0.0f, 0.0f, 0.0f, 0.0f);
            SetPostFloat4(c, 4, 0.0f, 0.0f, 0.0f, 0.0f);
        } else {
            SetPostFloat4(c, 0, m_post.exposure, m_post.bloomThreshold,
                          m_post.bloomIntensity, m_post.bloomSpread);
            SetPostFloat4(c, 1, m_post.vignette, m_post.saturation,
                          m_post.contrast, m_post.grain);
            SetPostFloat4(c, 2, invW, invH, time, m_post.chromaticAberration);
            SetPostFloat4(c, 3, 0.0f, 0.0f,
                          (m_post.fxaa && !taaApplied) ? 1.0f : 0.0f,
                          m_post.tonemap ? 1.0f : 0.0f);
            SetPostFloat4(c, 4, aoStrength, aoApplied ? 1.0f : 0.0f, taaApplied ? 1.0f : 0.0f, 0.0f);
        }
        SetPostFloat4(c, 5, 0.0f, 0.0f, 0.0f, 0.0f);
    };

    // When the full post chain is off, MSAA may still have rendered to an
    // offscreen target. A neutral composite performs the final resolve/copy.
    if (!m_post.enabled) {
        PostConstants c = {};
        setCompositeConstants(c, true, 0.0f, false, false);
        UpdatePostConstants(&c, sizeof(c));
        m_context->PSSetShader(m_postPSComposite.Get(), nullptr, 0);
        bindTextures(m_sceneSrv.Get(), nullptr, nullptr, nullptr, nullptr);
        drawTo(m_rtv.Get(), m_width, m_height);
        clearBindings();
        return;
    }

    if ((m_ssaoActive || m_taaActive) && m_msaaSamples > 1 &&
        m_depthResolveRtv && m_depthResolveSrv && m_msaaDepthSrv && m_postPSDepthResolve) {
        PostConstants c = {};
        SetPostFloat4(c, 0, static_cast<float>(m_msaaSamples), 0.0f, 0.0f, 0.0f);
        UpdatePostConstants(&c, sizeof(c));
        m_context->PSSetShader(m_postPSDepthResolve.Get(), nullptr, 0);
        bindTextures(nullptr, nullptr, nullptr, nullptr, nullptr);
        ID3D11ShaderResourceView* depthMsSrv = m_msaaDepthSrv.Get();
        m_context->PSSetShaderResources(5, 1, &depthMsSrv);
        drawTo(m_depthResolveRtv.Get(), m_width, m_height);
        ID3D11ShaderResourceView* unboundDepthMs = nullptr;
        m_context->PSSetShaderResources(5, 1, &unboundDepthMs);
    }
    ID3D11ShaderResourceView* depthSrv = m_msaaSamples > 1 ? m_depthResolveSrv.Get()
                                                           : m_postDepthSrv.Get();

    // 1. Half-resolution SSAO + Gaussian softening.
    if (m_ssaoActive && depthSrv && m_postPSSsao && m_postPSSsaoBlur) {
        PostConstants c = {};
        SetPostFloat4(c, 0, invW, invH, (std::max)(m_scene3D.nearPlane, 0.001f),
                      (std::max)(m_scene3D.farPlane, m_scene3D.nearPlane + 0.001f));
        SetPostFloat4(c, 1, m_scene3D.projection.m[0], m_scene3D.projection.m[5],
                      std::clamp(m_post.ssaoRadius, 0.05f, 8.0f),
                      std::clamp(m_post.ssaoIntensity, 0.0f, 1.0f));
        SetPostFloat4(c, 2, invW, invH, std::clamp(m_post.ssaoBias, 0.0001f, 1.0f), 0.0f);
        SetPostFloat4(c, 3, 0.0f, 0.0f, 0.0f, 0.0f);
        UpdatePostConstants(&c, sizeof(c));
        m_context->PSSetShader(m_postPSSsao.Get(), nullptr, 0);
        bindTextures(nullptr, nullptr, nullptr, depthSrv, nullptr);
        drawTo(m_ssaoRtv[0].Get(), m_ssaoWidth, m_ssaoHeight);

        SetPostFloat4(c, 3, invAOW, invAOH, 0.0f, 0.0f);
        UpdatePostConstants(&c, sizeof(c));
        m_context->PSSetShader(m_postPSSsaoBlur.Get(), nullptr, 0);
        bindTextures(nullptr, nullptr, m_ssaoSrv[0].Get(), nullptr, nullptr);
        drawTo(m_ssaoRtv[1].Get(), m_ssaoWidth, m_ssaoHeight);
    }
    ID3D11ShaderResourceView* aoSrv = m_ssaoActive ? m_ssaoSrv[1].Get() : nullptr;

    // 2. Temporal accumulation into a full-resolution HDR history.
    ID3D11ShaderResourceView* effectiveScene = m_sceneSrv.Get();
    bool taaApplied = false;
    if (m_taaActive && depthSrv && m_postPSTaa) {
        const int outputIndex = m_taaHistoryValid ? 1 - m_taaHistoryIndex : 0;
        const float currentWeight = m_taaHistoryValid
            ? std::clamp(m_post.taaBlend, 0.02f, 0.50f) : 1.0f;
        ID3D11ShaderResourceView* historySrv = m_taaHistoryValid
            ? m_taaSrv[m_taaHistoryIndex].Get() : m_sceneSrv.Get();
        PostConstants c = {};
        SetPostFloat4(c, 0, invW, invH, time, currentWeight);
        SetPostFloat4(c, 1, m_ssaoActive ? std::clamp(m_post.ssaoIntensity, 0.0f, 1.0f) : 0.0f,
                      0.0f, 1.25f, 0.0f);
        SetPostFloat4(c, 2, invW, invH, 0.0f, 0.0f);
        SetPostFloat4(c, 3, 0.0f, 0.0f, 0.0f, 0.0f);
        const Mat4 invViewProj = InvertMat4(m_postViewProj3D);
        SetPostMatrix(c, kPostMatrixFloatOffset, invViewProj);
        SetPostMatrix(c, kPostMatrixFloatOffset + 16, m_prevViewProjTaa);
        UpdatePostConstants(&c, sizeof(c));
        m_context->PSSetShader(m_postPSTaa.Get(), nullptr, 0);
        bindTextures(m_sceneSrv.Get(), nullptr, aoSrv, depthSrv, historySrv);
        drawTo(m_taaRtv[outputIndex].Get(), m_width, m_height);
        m_taaHistoryIndex = outputIndex;
        m_taaHistoryValid = true;
        effectiveScene = m_taaSrv[outputIndex].Get();
        taaApplied = true;
        m_prevViewProjTaa = m_postViewProj3D;
    }

    // 3. Bright-pass extraction into half-res buffer 0.
    {
        PostConstants c = {};
        SetPostFloat4(c, 0, m_post.exposure, m_post.bloomThreshold,
                      m_post.bloomIntensity, m_post.bloomSpread);
        SetPostFloat4(c, 1, m_post.vignette, m_post.saturation,
                      m_post.contrast, m_post.grain);
        SetPostFloat4(c, 2, invW, invH, time, m_post.chromaticAberration);
        SetPostFloat4(c, 3, 0.0f, 0.0f, 0.0f, m_post.tonemap ? 1.0f : 0.0f);
        UpdatePostConstants(&c, sizeof(c));
        m_context->PSSetShader(m_postPSBright.Get(), nullptr, 0);
        bindTextures(effectiveScene, nullptr, nullptr, nullptr, nullptr);
        drawTo(m_bloomRtv[0].Get(), m_bloomWidth, m_bloomHeight);
    }

    // 4. Separable Gaussian blur (ping-pong), wider on the second iteration.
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
            bindTextures(nullptr, m_bloomSrv[src].Get(), nullptr, nullptr, nullptr);
            drawTo(m_bloomRtv[dst].Get(), m_bloomWidth, m_bloomHeight);
        }
    }

    // 5. Final composite into the swap chain (bloom buffer 0 holds the result).
    {
        const bool aoInComposite = m_ssaoActive && !taaApplied;
        PostConstants c = {};
        setCompositeConstants(c, false,
                              aoInComposite ? std::clamp(m_post.ssaoIntensity, 0.0f, 1.0f) : 0.0f,
                              aoInComposite, taaApplied);
        UpdatePostConstants(&c, sizeof(c));
        m_context->PSSetShader(m_postPSComposite.Get(), nullptr, 0);
        bindTextures(effectiveScene, m_bloomSrv[0].Get(), aoInComposite ? aoSrv : nullptr,
                     nullptr, nullptr);
        drawTo(m_rtv.Get(), m_width, m_height);
    }

    clearBindings();
    if (!taaApplied) m_taaHistoryValid = false;
}

} // namespace lightfeather
