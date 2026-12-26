#include "lightfeather_renderer.h"
#include "renderer_internal.h"

namespace lightfeather {
bool Renderer::Create3DResources() {
    if (m_vs3D && m_ps3D && m_layout3D && m_sceneConstants && m_rasterState3D && m_depthState3D) {
        return true;
    }
    UINT compileFlags = D3DCOMPILE_ENABLE_STRICTNESS;
#ifdef _DEBUG
    compileFlags |= D3DCOMPILE_DEBUG;
#endif
    ComPtr<ID3DBlob> vsBlob, psBlob, vsInstBlob, shadowVsBlob, shadowVsInstBlob, errBlob;

    HRESULT hr = D3DCompile(kShader3DSource, strlen(kShader3DSource), kShader3DSourceName, nullptr, nullptr,
        kVertexShaderEntry, kVertexShaderTarget, compileFlags, 0, &vsBlob, &errBlob);
    if (FAILED(hr)) return false;
    hr = D3DCompile(kShader3DSource, strlen(kShader3DSource), kShader3DSourceName, nullptr, nullptr,
        kVertexShaderInstancedEntry, kVertexShaderTarget, compileFlags, 0, &vsInstBlob, &errBlob);
    if (FAILED(hr)) return false;
    hr = D3DCompile(kShader3DSource, strlen(kShader3DSource), kShader3DSourceName, nullptr, nullptr,
        kPixelShaderEntry, kPixelShaderTarget, compileFlags, 0, &psBlob, &errBlob);
    if (FAILED(hr)) return false;
    hr = D3DCompile(kShadowShaderSource, strlen(kShadowShaderSource), kShadowShaderSourceName, nullptr, nullptr,
        kVertexShaderEntry, kVertexShaderTarget, compileFlags, 0, &shadowVsBlob, &errBlob);
    if (FAILED(hr)) return false;
    hr = D3DCompile(kShadowShaderSource, strlen(kShadowShaderSource), kShadowShaderSourceName, nullptr, nullptr,
        kVertexShaderInstancedEntry, kVertexShaderTarget, compileFlags, 0, &shadowVsInstBlob, &errBlob);
    if (FAILED(hr)) return false;

    hr = m_device->CreateVertexShader(vsBlob->GetBufferPointer(), vsBlob->GetBufferSize(), nullptr, &m_vs3D);
    if (FAILED(hr)) return false;
    hr = m_device->CreateVertexShader(vsInstBlob->GetBufferPointer(), vsInstBlob->GetBufferSize(), nullptr, &m_vs3DInstanced);
    if (FAILED(hr)) return false;
    hr = m_device->CreatePixelShader(psBlob->GetBufferPointer(), psBlob->GetBufferSize(), nullptr, &m_ps3D);
    if (FAILED(hr)) return false;
    hr = m_device->CreateVertexShader(shadowVsBlob->GetBufferPointer(), shadowVsBlob->GetBufferSize(), nullptr, &m_shadowVS);
    if (FAILED(hr)) return false;
    hr = m_device->CreateVertexShader(shadowVsInstBlob->GetBufferPointer(), shadowVsInstBlob->GetBufferSize(), nullptr, &m_shadowVSInstanced);
    if (FAILED(hr)) return false;

    D3D11_INPUT_ELEMENT_DESC layout[] = {
        { "POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT,    kFirstResourceSlot, kPosition3DOffset, D3D11_INPUT_PER_VERTEX_DATA, 0 },
        { "NORMAL",   0, DXGI_FORMAT_R32G32B32_FLOAT,    kFirstResourceSlot, kNormal3DOffset,   D3D11_INPUT_PER_VERTEX_DATA, 0 },
        { "COLOR",    0, DXGI_FORMAT_R32G32B32A32_FLOAT, kFirstResourceSlot, kColor3DOffset,    D3D11_INPUT_PER_VERTEX_DATA, 0 },
    };
    hr = m_device->CreateInputLayout(layout, ARRAYSIZE(layout),
        vsBlob->GetBufferPointer(), vsBlob->GetBufferSize(), &m_layout3D);
    if (FAILED(hr)) return false;

    // Instanced layout: mesh vertex attributes from slot 0, per-instance
    // world matrix columns + tint from slot 1.
    D3D11_INPUT_ELEMENT_DESC instLayout[] = {
        { "POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT,    kFirstResourceSlot, kPosition3DOffset, D3D11_INPUT_PER_VERTEX_DATA, 0 },
        { "NORMAL",   0, DXGI_FORMAT_R32G32B32_FLOAT,    kFirstResourceSlot, kNormal3DOffset,   D3D11_INPUT_PER_VERTEX_DATA, 0 },
        { "COLOR",    0, DXGI_FORMAT_R32G32B32A32_FLOAT, kFirstResourceSlot, kColor3DOffset,    D3D11_INPUT_PER_VERTEX_DATA, 0 },
        { kInstancedWorldSemantic, 0, DXGI_FORMAT_R32G32B32A32_FLOAT, kInstanceSlot, kInstanceWorld0Offset, D3D11_INPUT_PER_INSTANCE_DATA, kInstanceDataStepRate },
        { kInstancedWorldSemantic, 1, DXGI_FORMAT_R32G32B32A32_FLOAT, kInstanceSlot, kInstanceWorld1Offset, D3D11_INPUT_PER_INSTANCE_DATA, kInstanceDataStepRate },
        { kInstancedWorldSemantic, 2, DXGI_FORMAT_R32G32B32A32_FLOAT, kInstanceSlot, kInstanceWorld2Offset, D3D11_INPUT_PER_INSTANCE_DATA, kInstanceDataStepRate },
        { kInstancedWorldSemantic, 3, DXGI_FORMAT_R32G32B32A32_FLOAT, kInstanceSlot, kInstanceWorld3Offset, D3D11_INPUT_PER_INSTANCE_DATA, kInstanceDataStepRate },
        { kInstancedTintSemantic, 0, DXGI_FORMAT_R32G32B32A32_FLOAT, kInstanceSlot, kInstanceTintOffset, D3D11_INPUT_PER_INSTANCE_DATA, kInstanceDataStepRate },
    };
    hr = m_device->CreateInputLayout(instLayout, ARRAYSIZE(instLayout),
        vsInstBlob->GetBufferPointer(), vsInstBlob->GetBufferSize(), &m_layout3DInstanced);
    if (FAILED(hr)) return false;

    // Shadow instanced layout only carries position + per-instance world columns.
    D3D11_INPUT_ELEMENT_DESC shadowInstLayout[] = {
        { "POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, kFirstResourceSlot, kPosition3DOffset, D3D11_INPUT_PER_VERTEX_DATA, 0 },
        { kInstancedWorldSemantic, 0, DXGI_FORMAT_R32G32B32A32_FLOAT, kInstanceSlot, kInstanceWorld0Offset, D3D11_INPUT_PER_INSTANCE_DATA, kInstanceDataStepRate },
        { kInstancedWorldSemantic, 1, DXGI_FORMAT_R32G32B32A32_FLOAT, kInstanceSlot, kInstanceWorld1Offset, D3D11_INPUT_PER_INSTANCE_DATA, kInstanceDataStepRate },
        { kInstancedWorldSemantic, 2, DXGI_FORMAT_R32G32B32A32_FLOAT, kInstanceSlot, kInstanceWorld2Offset, D3D11_INPUT_PER_INSTANCE_DATA, kInstanceDataStepRate },
        { kInstancedWorldSemantic, 3, DXGI_FORMAT_R32G32B32A32_FLOAT, kInstanceSlot, kInstanceWorld3Offset, D3D11_INPUT_PER_INSTANCE_DATA, kInstanceDataStepRate },
    };
    hr = m_device->CreateInputLayout(shadowInstLayout, ARRAYSIZE(shadowInstLayout),
        shadowVsInstBlob->GetBufferPointer(), shadowVsInstBlob->GetBufferSize(), &m_layoutShadowInstanced);
    if (FAILED(hr)) return false;

    D3D11_BUFFER_DESC instDesc = {};
    instDesc.ByteWidth = static_cast<UINT>(sizeof(MeshInstanceData) * kMaxInstancesPerBatch);
    instDesc.Usage = D3D11_USAGE_DYNAMIC;
    instDesc.BindFlags = D3D11_BIND_VERTEX_BUFFER;
    instDesc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    hr = m_device->CreateBuffer(&instDesc, nullptr, &m_instanceBuffer);
    if (FAILED(hr)) return false;

    D3D11_BUFFER_DESC cb = {};
    cb.ByteWidth = sizeof(SceneConstants);
    cb.Usage = D3D11_USAGE_DYNAMIC;
    cb.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    cb.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    hr = m_device->CreateBuffer(&cb, nullptr, &m_sceneConstants);
    if (FAILED(hr)) return false;

    cb.ByteWidth = sizeof(ShadowConstants);
    hr = m_device->CreateBuffer(&cb, nullptr, &m_shadowConstants);
    if (FAILED(hr)) return false;

    D3D11_DEPTH_STENCIL_DESC ds = {};
    ds.DepthEnable = TRUE;
    ds.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ALL;
    ds.DepthFunc = D3D11_COMPARISON_LESS_EQUAL;
    ds.StencilEnable = FALSE;
    hr = m_device->CreateDepthStencilState(&ds, &m_depthState3D);
    if (FAILED(hr)) return false;

    D3D11_RASTERIZER_DESC rd = {};
    rd.FillMode = D3D11_FILL_SOLID;
    rd.CullMode = D3D11_CULL_NONE; // shader flips normals on back faces
    rd.FrontCounterClockwise = FALSE;
    rd.DepthClipEnable = TRUE;
    rd.ScissorEnable = FALSE;
    hr = m_device->CreateRasterizerState(&rd, &m_rasterState3D);
    if (FAILED(hr)) return false;

    // Shadow rasterizer: depth bias reduces acne on low-poly casters.
    rd.DepthBias = kShadowDepthBias;
    rd.DepthBiasClamp = kShadowDepthBiasClamp;
    rd.SlopeScaledDepthBias = kShadowSlopeScaledBias;
    hr = m_device->CreateRasterizerState(&rd, &m_shadowRasterState);
    if (FAILED(hr)) return false;

    D3D11_SAMPLER_DESC ss = {};
    ss.Filter = D3D11_FILTER_COMPARISON_MIN_MAG_LINEAR_MIP_POINT;
    ss.AddressU = ss.AddressV = ss.AddressW = D3D11_TEXTURE_ADDRESS_BORDER;
    std::memcpy(ss.BorderColor, kShadowBorderColor, sizeof(kShadowBorderColor));
    ss.ComparisonFunc = D3D11_COMPARISON_LESS_EQUAL;
    ss.MaxLOD = D3D11_FLOAT32_MAX;
    hr = m_device->CreateSamplerState(&ss, &m_shadowSampler);
    if (FAILED(hr)) return false;

    return true;
}

// ------------------------------------------------------------
// Post-processing resources and presets
// ------------------------------------------------------------
bool Renderer::CreateShadowResources(int resolution) {
    if (!m_device) return false;
    resolution = std::clamp(resolution, kMinShadowMapSize, kMaxShadowMapSize);
    if (m_shadowSrv && m_shadowMapSize == resolution) return true;
    ReleaseShadowResources();
    m_shadowMapSize = resolution;

    D3D11_TEXTURE2D_DESC desc = {};
    desc.Width = static_cast<UINT>(resolution);
    desc.Height = static_cast<UINT>(resolution);
    desc.MipLevels = 1;
    desc.ArraySize = 1;
    desc.Format = DXGI_FORMAT_R32_TYPELESS;
    desc.SampleDesc.Count = 1;
    desc.Usage = D3D11_USAGE_DEFAULT;
    desc.BindFlags = D3D11_BIND_DEPTH_STENCIL | D3D11_BIND_SHADER_RESOURCE;
    if (FAILED(m_device->CreateTexture2D(&desc, nullptr, &m_shadowTexture))) {
        ReleaseShadowResources();
        return false;
    }

    D3D11_DEPTH_STENCIL_VIEW_DESC dsv = {};
    dsv.Format = DXGI_FORMAT_D32_FLOAT;
    dsv.ViewDimension = D3D11_DSV_DIMENSION_TEXTURE2D;
    if (FAILED(m_device->CreateDepthStencilView(m_shadowTexture.Get(), &dsv, &m_shadowDsv))) {
        ReleaseShadowResources();
        return false;
    }

    D3D11_SHADER_RESOURCE_VIEW_DESC srv = {};
    srv.Format = DXGI_FORMAT_R32_FLOAT;
    srv.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
    srv.Texture2D.MipLevels = 1;
    if (FAILED(m_device->CreateShaderResourceView(m_shadowTexture.Get(), &srv, &m_shadowSrv))) {
        ReleaseShadowResources();
        return false;
    }
    return true;
}

void Renderer::ReleaseShadowResources() {
    m_shadowSrv.Reset();
    m_shadowDsv.Reset();
    m_shadowTexture.Reset();
    m_shadowMapSize = 0;
    m_shadowReady = false;
}

bool Renderer::BeginShadowPass(const Mat4& lightViewProj, int resolution) {
    if (!m_device || !m_context || !m_shadowVS || !m_shadowConstants) return false;
    if (m_in3D || m_shadowPassActive) return false;
    if (!CreateShadowResources(resolution)) return false;
    Flush();

    m_shadowPassActive = true;
    m_in3D = true; // reuse DrawMesh path
    m_shadowReady = false;
    m_viewProj3D = lightViewProj; // shadow pass uses this as light VP
    m_scene3D = Render3DParams{};
    m_scene3D.lightViewProj = lightViewProj;

    ID3D11RenderTargetView* nullRtv = nullptr;
    m_context->OMSetRenderTargets(1, &nullRtv, m_shadowDsv.Get());
    m_context->OMSetDepthStencilState(m_depthState3D.Get(), 0);
    m_context->OMSetBlendState(nullptr, kOpaqueBlendFactor, kAllSamplesMask);
    m_context->RSSetState(m_shadowRasterState.Get());
    m_context->ClearDepthStencilView(m_shadowDsv.Get(), D3D11_CLEAR_DEPTH, kDepthClearValue, 0);

    D3D11_VIEWPORT vp = {};
    vp.TopLeftX = 0.0f;
    vp.TopLeftY = 0.0f;
    vp.Width = static_cast<float>(m_shadowMapSize);
    vp.Height = static_cast<float>(m_shadowMapSize);
    vp.MinDepth = kMinViewportDepth;
    vp.MaxDepth = kMaxViewportDepth;
    m_context->RSSetViewports(1, &vp);

    m_context->IASetInputLayout(m_layout3D.Get());
    m_context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    m_context->VSSetShader(m_shadowVS.Get(), nullptr, 0);
    m_context->PSSetShader(nullptr, nullptr, 0);
    ID3D11Buffer* cb = m_shadowConstants.Get();
    m_context->VSSetConstantBuffers(kFirstResourceSlot, 1, &cb);
    return true;
}

void Renderer::EndShadowPass() {
    if (!m_shadowPassActive) return;
    m_shadowPassActive = false;
    m_in3D = false;
    m_shadowReady = (m_shadowSrv != nullptr);

    // Unbind DSV so the shadow map can be sampled as SRV.
    ID3D11RenderTargetView* nullRtv = nullptr;
    m_context->OMSetRenderTargets(1, &nullRtv, nullptr);

    // Restore viewport and a safe 2D-capable pipeline state for flexibility.
    D3D11_VIEWPORT vp = {};
    vp.TopLeftX = 0.0f;
    vp.TopLeftY = 0.0f;
    vp.Width = static_cast<float>(m_width);
    vp.Height = static_cast<float>(m_height);
    vp.MinDepth = kMinViewportDepth;
    vp.MaxDepth = kMaxViewportDepth;
    m_context->RSSetViewports(1, &vp);
    Bind2DPipeline();
}

Renderer::MeshId Renderer::CreateMesh(const Vertex3D* vertices, int vertexCount,
                                      const uint32_t* indices, int indexCount) {
    if (!m_device || !vertices || !indices || vertexCount <= 0 || indexCount <= 0) {
        return InvalidMesh;
    }

    D3D11_BUFFER_DESC vbd = {};
    vbd.ByteWidth = static_cast<UINT>(sizeof(Vertex3D) * static_cast<size_t>(vertexCount));
    vbd.Usage = D3D11_USAGE_IMMUTABLE;
    vbd.BindFlags = D3D11_BIND_VERTEX_BUFFER;
    D3D11_SUBRESOURCE_DATA vdata = {};
    vdata.pSysMem = vertices;

    Mesh mesh;
    if (FAILED(m_device->CreateBuffer(&vbd, &vdata, &mesh.vertexBuffer))) return InvalidMesh;

    D3D11_BUFFER_DESC ibd = {};
    ibd.ByteWidth = static_cast<UINT>(sizeof(uint32_t) * static_cast<size_t>(indexCount));
    ibd.Usage = D3D11_USAGE_IMMUTABLE;
    ibd.BindFlags = D3D11_BIND_INDEX_BUFFER;
    D3D11_SUBRESOURCE_DATA idata = {};
    idata.pSysMem = indices;
    if (FAILED(m_device->CreateBuffer(&ibd, &idata, &mesh.indexBuffer))) return InvalidMesh;

    mesh.indexCount = static_cast<UINT>(indexCount);
    m_meshes.push_back(mesh);
    return static_cast<MeshId>(m_meshes.size()); // 1-based id
}

void Renderer::Begin3D(const Render3DParams& params) {
    Flush(); // pending 2D geometry must finish before switching pipeline
    if (m_shadowPassActive) return;
    if (!m_vs3D || !m_ps3D || !m_layout3D || !m_sceneConstants || !m_rasterState3D) {
        if (!Create3DResources()) return;
    }
    // Post resources are also required when post is off but MSAA is requested,
    // because the multisampled scene must be resolved before presentation.
    const bool needOffscreen = m_post.enabled || m_post.msaaSamples > 1;
    if (needOffscreen && !m_postVS) {
        CreatePostProcessResources(); // optional; fall back to direct rendering
    } else if (m_postVS && !m_sceneRtv) {
        CreatePostProcessTargets();
    }

    m_scene3D = params;
    m_scene3D.pointLightCount = std::min(params.pointLightCount, kMaxPointLights);
    m_scene3D.lightDir = Normalize(params.lightDir);
    if (Length(m_scene3D.lightDir) <= 0.0001f) m_scene3D.lightDir = Vec3{ 0.0f, 1.0f, 0.0f };
    m_scene3D.nearPlane = (std::max)(params.nearPlane, 0.001f);
    m_scene3D.farPlane = (std::max)(params.farPlane, m_scene3D.nearPlane + 0.001f);

    // Logical matrices are used for depth reconstruction and temporal
    // reprojection. A subpixel Halton offset is applied only to the rasterized
    // projection while TAA accumulates consecutive frames.
    m_postViewProj3D = params.projection * params.view;
    Mat4 rasterProjection = params.projection;
    if (m_taaActive) {
        const Vec3 cameraDelta = params.cameraPos - m_prevCameraPosTaa;
        if (m_taaHistoryValid && Length(cameraDelta) > 8.0f) {
            m_taaHistoryValid = false;
            m_taaFrameIndex = 0;
        }
        const uint32_t sampleIndex = (m_taaFrameIndex % 64u) + 1u;
        const float jitterX = (HaltonSequence(sampleIndex, 2u) - 0.5f) * 2.0f /
                              static_cast<float>((std::max)(m_width, 1));
        const float jitterY = (HaltonSequence(sampleIndex, 3u) - 0.5f) * 2.0f /
                              static_cast<float>((std::max)(m_height, 1));
        // In this left-handed projection clip.w == view.z, so column 2 row 0/1
        // offsets NDC.x/NDC.y by jitter * clip.w.
        rasterProjection.m[8] += jitterX;
        rasterProjection.m[9] += jitterY;
        ++m_taaFrameIndex;
    }
    m_prevCameraPosTaa = params.cameraPos;
    m_viewProj3D = rasterProjection * params.view;
    m_in3D = true;

    ID3D11RenderTargetView* sceneRtv = m_msaaSamples > 1 ? m_msaaRtv.Get() : m_sceneRtv.Get();
    ID3D11DepthStencilView* sceneDsv = m_msaaSamples > 1 ? m_msaaDepthDsv.Get() : m_postDepthDsv.Get();
    if (!sceneDsv) sceneDsv = m_dsv.Get();
    if (!sceneDsv && !CreateDepthStencil()) return;
    if (!sceneDsv) sceneDsv = m_dsv.Get();

    m_postActive = needOffscreen && sceneRtv && m_sceneRtv && m_sceneSrv &&
                   m_postVS && m_postPSBright && m_postPSBlur &&
                   m_postPSComposite && m_postConstants && sceneDsv;
    if (m_postActive) {
        ID3D11ShaderResourceView* empty[6] = { nullptr, nullptr, nullptr, nullptr, nullptr, nullptr };
        m_context->PSSetShaderResources(kFirstResourceSlot, 6, empty);
    }
    ID3D11RenderTargetView* rtv = m_postActive ? sceneRtv : m_rtv.Get();
    m_context->OMSetRenderTargets(1, &rtv, sceneDsv);
    m_context->OMSetDepthStencilState(m_depthState3D.Get(), 0);
    m_context->OMSetBlendState(m_blendState.Get(), kOpaqueBlendFactor, kAllSamplesMask);
    m_context->RSSetState(m_rasterState3D.Get());
    float clearColor[4] = { m_clearColor.r, m_clearColor.g, m_clearColor.b, m_clearColor.a };
    // When rendering directly to the backbuffer it was already cleared in
    // BeginFrame. Offscreen (post or MSAA) targets must be cleared here.
    if (m_postActive) {
        m_context->ClearRenderTargetView(rtv, clearColor);
    }
    m_context->ClearDepthStencilView(sceneDsv, D3D11_CLEAR_DEPTH, kDepthClearValue, 0);

    D3D11_VIEWPORT vp = {};
    vp.TopLeftX = 0.0f;
    vp.TopLeftY = 0.0f;
    vp.Width = static_cast<float>(m_width);
    vp.Height = static_cast<float>(m_height);
    vp.MinDepth = kMinViewportDepth;
    vp.MaxDepth = kMaxViewportDepth;
    m_context->RSSetViewports(1, &vp);
    m_context->IASetInputLayout(m_layout3D.Get());
    m_context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    m_context->VSSetShader(m_vs3D.Get(), nullptr, 0);
    m_context->PSSetShader(m_ps3D.Get(), nullptr, 0);

    // Bind shadow map (t0) + comparison sampler (s1). When no shadow map exists
    // bind null SRV; the shader branches on uShadowParams.x anyway.
    ID3D11ShaderResourceView* shadowSrv = (m_shadowReady && m_shadowSrv) ? m_shadowSrv.Get() : nullptr;
    m_context->PSSetShaderResources(0, 1, &shadowSrv);
    ID3D11SamplerState* shadowSampler = m_shadowSampler.Get();
    m_context->PSSetSamplers(1, 1, &shadowSampler);
}

void Renderer::ApplySceneConstants(const Mat4& world, const Color& tint, const MaterialParams& material) {
    SceneConstants sc = {};
    std::memcpy(&sc.data[0], m_viewProj3D.m, sizeof(float) * 16);
    std::memcpy(&sc.data[16], world.m, sizeof(float) * 16);
    const Mat4 normal = NormalMatrix(world);
    std::memcpy(&sc.data[32], normal.m, sizeof(float) * 16);
    std::memcpy(&sc.data[kLightViewProjSlot * 4], m_scene3D.lightViewProj.m, sizeof(float) * 16);

    sc.data[kLightDirSlot * 4 + 0] = m_scene3D.lightDir.x;
    sc.data[kLightDirSlot * 4 + 1] = m_scene3D.lightDir.y;
    sc.data[kLightDirSlot * 4 + 2] = m_scene3D.lightDir.z;
    sc.data[kLightColorSlot * 4 + 0] = m_scene3D.lightColor.r;
    sc.data[kLightColorSlot * 4 + 1] = m_scene3D.lightColor.g;
    sc.data[kLightColorSlot * 4 + 2] = m_scene3D.lightColor.b;
    sc.data[kAmbientColorSlot * 4 + 0] = m_scene3D.ambientColor.r;
    sc.data[kAmbientColorSlot * 4 + 1] = m_scene3D.ambientColor.g;
    sc.data[kAmbientColorSlot * 4 + 2] = m_scene3D.ambientColor.b;
    sc.data[kFogColorSlot * 4 + 0] = m_scene3D.fogColor.r;
    sc.data[kFogColorSlot * 4 + 1] = m_scene3D.fogColor.g;
    sc.data[kFogColorSlot * 4 + 2] = m_scene3D.fogColor.b;
    sc.data[kFogParamsSlot * 4 + 0] = m_scene3D.fogStart;
    sc.data[kFogParamsSlot * 4 + 1] = m_scene3D.fogEnd;
    sc.data[kFogParamsSlot * 4 + 2] = m_scene3D.fogAmount;
    sc.data[kCameraPosSlot * 4 + 0] = m_scene3D.cameraPos.x;
    sc.data[kCameraPosSlot * 4 + 1] = m_scene3D.cameraPos.y;
    sc.data[kCameraPosSlot * 4 + 2] = m_scene3D.cameraPos.z;
    sc.data[kTintSlot * 4 + 0] = tint.r;
    sc.data[kTintSlot * 4 + 1] = tint.g;
    sc.data[kTintSlot * 4 + 2] = tint.b;
    sc.data[kTintSlot * 4 + 3] = tint.a;
    const bool useShadow = m_scene3D.shadowsEnabled && m_shadowReady && m_shadowSrv;
    sc.data[kShadowParamsSlot * 4 + 0] = useShadow ? 1.0f : 0.0f;
    sc.data[kShadowParamsSlot * 4 + 1] = m_scene3D.shadowBias;
    sc.data[kShadowParamsSlot * 4 + 2] = m_scene3D.shadowStrength;
    sc.data[kShadowParamsSlot * 4 + 3] = m_scene3D.shadowMapSize;
    sc.data[kShadowParams2Slot * 4 + 0] = m_scene3D.shadowNormalBias;
    sc.data[kShadowParams2Slot * 4 + 1] = material.specular;
    sc.data[kShadowParams2Slot * 4 + 2] = material.shininess;
    sc.data[kShadowParams2Slot * 4 + 3] = material.emissive;
    sc.data[kReflectionSkySlot * 4 + 0] = m_scene3D.reflectionSkyColor.r;
    sc.data[kReflectionSkySlot * 4 + 1] = m_scene3D.reflectionSkyColor.g;
    sc.data[kReflectionSkySlot * 4 + 2] = m_scene3D.reflectionSkyColor.b;
    sc.data[kReflectionGroundSlot * 4 + 0] = m_scene3D.reflectionGroundColor.r;
    sc.data[kReflectionGroundSlot * 4 + 1] = m_scene3D.reflectionGroundColor.g;
    sc.data[kReflectionGroundSlot * 4 + 2] = m_scene3D.reflectionGroundColor.b;
    sc.data[kMaterialParamsSlot * 4 + 0] = material.reflectivity;
    sc.data[kMaterialParamsSlot * 4 + 1] = material.roughness;
    for (uint32_t i = 0; i < kMaxPointLights; ++i) {
        const PointLight& light = m_scene3D.pointLights[i];
        const int positionSlot = (kPointLightPositionSlot + static_cast<int>(i)) * 4;
        const int colorSlot = (kPointLightColorSlot + static_cast<int>(i)) * 4;
        sc.data[positionSlot + 0] = light.position.x;
        sc.data[positionSlot + 1] = light.position.y;
        sc.data[positionSlot + 2] = light.position.z;
        sc.data[positionSlot + 3] = light.range;
        sc.data[colorSlot + 0] = light.color.r;
        sc.data[colorSlot + 1] = light.color.g;
        sc.data[colorSlot + 2] = light.color.b;
        sc.data[colorSlot + 3] = light.intensity;
    }
    sc.data[kPointLightCountSlot * 4] = static_cast<float>(m_scene3D.pointLightCount);

    D3D11_MAPPED_SUBRESOURCE mapped = {};
    if (SUCCEEDED(m_context->Map(m_sceneConstants.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped))) {
        std::memcpy(mapped.pData, &sc, sizeof(sc));
        m_context->Unmap(m_sceneConstants.Get(), 0);
    }
    ID3D11Buffer* cb = m_sceneConstants.Get();
    m_context->VSSetConstantBuffers(kFirstResourceSlot, 1, &cb);
    m_context->PSSetConstantBuffers(kFirstResourceSlot, 1, &cb);
}

void Renderer::DrawMesh(MeshId mesh, const Mat4& world, const Color& tint) {
    DrawMesh(mesh, world, tint, MaterialParams{});
}

void Renderer::DrawMesh(MeshId mesh, const Mat4& world, const Color& tint, const MaterialParams& material) {
    if (!m_in3D || mesh == InvalidMesh || mesh > m_meshes.size()) return;
    const Mesh& m = m_meshes[mesh - 1];

    if (m_shadowPassActive) {
        D3D11_MAPPED_SUBRESOURCE mapped = {};
        if (SUCCEEDED(m_context->Map(m_shadowConstants.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped))) {
            ShadowConstants sc = {};
            std::memcpy(sc.data, m_viewProj3D.m, sizeof(float) * 16);
            std::memcpy(sc.data + 16, world.m, sizeof(float) * 16);
            std::memcpy(mapped.pData, &sc, sizeof(sc));
            m_context->Unmap(m_shadowConstants.Get(), 0);
        }
        ID3D11Buffer* cb = m_shadowConstants.Get();
        m_context->VSSetConstantBuffers(kFirstResourceSlot, 1, &cb);
        m_stats.shadowDraws++;
    } else {
        ApplySceneConstants(world, tint, material);
        m_stats.meshDraws++;
    }

    UINT stride = kVertex3DStride;
    UINT offset = 0;
    ID3D11Buffer* vb = m.vertexBuffer.Get();
    ID3D11Buffer* ib = m.indexBuffer.Get();
    m_context->IASetVertexBuffers(kFirstResourceSlot, 1, &vb, &stride, &offset);
    m_context->IASetIndexBuffer(ib, kIndexFormat, 0);
    m_context->DrawIndexed(m.indexCount, 0, 0);
    m_stats.drawCalls++;
    m_stats.triangles += m.indexCount / 3;
}

void Renderer::DrawMeshInstanced(MeshId mesh, const Mat4* worlds, const Color* tints, int count,
                                 const MaterialParams& material) {
    if (!m_in3D || mesh == InvalidMesh || mesh > m_meshes.size() || !worlds || !tints || count <= 0) return;
    const Mesh& m = m_meshes[mesh - 1];
    const bool instancingReady = m_instanceBuffer && m_vs3DInstanced && m_layout3DInstanced &&
                                 m_shadowVSInstanced && m_layoutShadowInstanced;
    if (!instancingReady) {
        for (int i = 0; i < count; ++i) DrawMesh(mesh, worlds[i], tints[i], material);
        return;
    }

    if (m_shadowPassActive) {
        D3D11_MAPPED_SUBRESOURCE mapped = {};
        if (SUCCEEDED(m_context->Map(m_shadowConstants.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped))) {
            ShadowConstants sc = {};
            std::memcpy(sc.data, m_viewProj3D.m, sizeof(float) * 16);
            // World matrix is unused by the instanced shadow shader; keep identity.
            sc.data[16 + 0] = 1.0f; sc.data[16 + 5] = 1.0f;
            sc.data[16 + 10] = 1.0f; sc.data[16 + 15] = 1.0f;
            std::memcpy(mapped.pData, &sc, sizeof(sc));
            m_context->Unmap(m_shadowConstants.Get(), 0);
        }
        ID3D11Buffer* cb = m_shadowConstants.Get();
        m_context->VSSetConstantBuffers(kFirstResourceSlot, 1, &cb);
        m_context->IASetInputLayout(m_layoutShadowInstanced.Get());
        m_context->VSSetShader(m_shadowVSInstanced.Get(), nullptr, 0);
    } else {
        // Shader reads transforms from the instance stream; constants still
        // carry camera/lighting/shadow state and uniform white tint.
        ApplySceneConstants(Mat4{}, Color{ 1.0f, 1.0f, 1.0f, 1.0f }, material);
        m_context->IASetInputLayout(m_layout3DInstanced.Get());
        m_context->VSSetShader(m_vs3DInstanced.Get(), nullptr, 0);
    }

    const UINT stride0 = kVertex3DStride;
    const UINT offset0 = 0;
    const UINT stride1 = kInstanceDataStride;
    const UINT offset1 = 0;
    ID3D11Buffer* meshVb = m.vertexBuffer.Get();
    ID3D11Buffer* instVb = m_instanceBuffer.Get();
    ID3D11Buffer* ib = m.indexBuffer.Get();

    for (int start = 0; start < count; start += kMaxInstancesPerBatch) {
        const int batch = (std::min)(kMaxInstancesPerBatch, count - start);
        D3D11_MAPPED_SUBRESOURCE mapped = {};
        if (FAILED(m_context->Map(m_instanceBuffer.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped))) {
            break;
        }
        MeshInstanceData* dst = static_cast<MeshInstanceData*>(mapped.pData);
        for (int i = 0; i < batch; ++i) {
            const Mat4& w = worlds[start + i];
            const Color& c = tints[start + i];
            std::memcpy(dst[i].world, w.m, sizeof(dst[i].world));
            dst[i].tint[0] = c.r;
            dst[i].tint[1] = c.g;
            dst[i].tint[2] = c.b;
            dst[i].tint[3] = c.a;
        }
        m_context->Unmap(m_instanceBuffer.Get(), 0);
        ID3D11Buffer* vbs[2] = { meshVb, instVb };
        UINT strides[2] = { stride0, stride1 };
        UINT offsets[2] = { offset0, offset1 };
        m_context->IASetVertexBuffers(kFirstResourceSlot, 2, vbs, strides, offsets);
        m_context->IASetIndexBuffer(ib, kIndexFormat, 0);
        m_context->DrawIndexedInstanced(m.indexCount, static_cast<UINT>(batch), 0, 0, 0);
        m_stats.drawCalls++;
        if (m_shadowPassActive) m_stats.shadowDraws++;
        else m_stats.meshDraws++;
        m_stats.triangles += (m.indexCount / 3) * static_cast<uint32_t>(batch);
    }

    // Restore the non-instanced pipeline state expected by DrawMesh.
    m_context->IASetInputLayout(m_layout3D.Get());
    m_context->VSSetShader(m_shadowPassActive ? m_shadowVS.Get() : m_vs3D.Get(), nullptr, 0);
}

void Renderer::End3D() {
    if (!m_in3D) return;
    m_in3D = false;
    // Unbind scene/shadow SRVs before resolving and running post-processing so
    // no read/write hazard can arise on the freshly rendered targets.
    if (m_context) {
        ID3D11ShaderResourceView* empty[6] = { nullptr, nullptr, nullptr, nullptr, nullptr, nullptr };
        m_context->PSSetShaderResources(kFirstResourceSlot, 6, empty);
        // A source resource must not remain bound to the output merger while
        // ResolveSubresource copies its samples.
        m_context->OMSetRenderTargets(0, nullptr, nullptr);
    }
    if (m_postActive) {
        if (m_msaaSamples > 1 && m_msaaTexture && m_sceneTexture) {
            m_context->ResolveSubresource(m_sceneTexture.Get(), 0, m_msaaTexture.Get(), 0,
                                          m_sceneFormat);
        }
        RenderPostProcess();
        m_postActive = false;
    }
    m_batchTexture = m_whiteTexture;
    m_vertices.clear();
    m_clipStack.clear();
    Bind2DPipeline();
}

} // namespace lightfeather
