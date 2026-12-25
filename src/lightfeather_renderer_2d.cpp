#include "lightfeather_renderer.h"
#include "renderer_internal.h"

namespace lightfeather {
namespace {

static constexpr size_t kGrowFloorVertices = 6000;

size_t VertexCapacityLimit() noexcept {
    return static_cast<size_t>((std::numeric_limits<UINT>::max)()) / sizeof(Vertex);
}

} // namespace

bool Renderer::CreateShadersAndLayout() {
    UINT compileFlags = D3DCOMPILE_ENABLE_STRICTNESS;
#ifdef _DEBUG
    compileFlags |= D3DCOMPILE_DEBUG;
#endif
    ComPtr<ID3DBlob> vsBlob, psBlob, errBlob;

    HRESULT hr = D3DCompile(kShaderSource, strlen(kShaderSource), kShaderSourceName, nullptr, nullptr,
        kVertexShaderEntry, kVertexShaderTarget, compileFlags, 0, &vsBlob, &errBlob);
    if (FAILED(hr)) return false;

    hr = D3DCompile(kShaderSource, strlen(kShaderSource), kShaderSourceName, nullptr, nullptr,
        kPixelShaderEntry, kPixelShaderTarget, compileFlags, 0, &psBlob, &errBlob);
    if (FAILED(hr)) return false;

    hr = m_device->CreateVertexShader(vsBlob->GetBufferPointer(), vsBlob->GetBufferSize(), nullptr, &m_vs);
    if (FAILED(hr)) return false;
    hr = m_device->CreatePixelShader(psBlob->GetBufferPointer(), psBlob->GetBufferSize(), nullptr, &m_ps);
    if (FAILED(hr)) return false;

    D3D11_INPUT_ELEMENT_DESC layout[] = {
        { "POSITION", 0, DXGI_FORMAT_R32G32_FLOAT,       kFirstResourceSlot, kPositionOffset, D3D11_INPUT_PER_VERTEX_DATA, 0 },
        { "TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT,       kFirstResourceSlot, kTexCoordOffset, D3D11_INPUT_PER_VERTEX_DATA, 0 },
        { "COLOR",    0, DXGI_FORMAT_R32G32B32A32_FLOAT, kFirstResourceSlot, kColorOffset,    D3D11_INPUT_PER_VERTEX_DATA, 0 },
    };
    hr = m_device->CreateInputLayout(layout, ARRAYSIZE(layout),
        vsBlob->GetBufferPointer(), vsBlob->GetBufferSize(), &m_layout);
    if (FAILED(hr)) return false;

    D3D11_SAMPLER_DESC sd = {};
    sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    sd.MaxLOD = D3D11_FLOAT32_MAX;
    hr = m_device->CreateSamplerState(&sd, &m_sampler);
    if (FAILED(hr)) return false;

    // Straight alpha blending: needed for anti-aliased text and overlay colors.
    D3D11_BLEND_DESC bd = {};
    bd.RenderTarget[0].BlendEnable = TRUE;
    bd.RenderTarget[0].SrcBlend = D3D11_BLEND_SRC_ALPHA;
    bd.RenderTarget[0].DestBlend = D3D11_BLEND_INV_SRC_ALPHA;
    bd.RenderTarget[0].BlendOp = D3D11_BLEND_OP_ADD;
    bd.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ONE;
    bd.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_INV_SRC_ALPHA;
    bd.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
    bd.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
    hr = m_device->CreateBlendState(&bd, &m_blendState);
    if (FAILED(hr)) return false;

    D3D11_RASTERIZER_DESC rd = {};
    rd.FillMode = D3D11_FILL_SOLID;
    rd.CullMode = D3D11_CULL_NONE;
    rd.ScissorEnable = TRUE;
    rd.DepthClipEnable = TRUE;
    hr = m_device->CreateRasterizerState(&rd, &m_rasterState);
    if (FAILED(hr)) return false;

    const uint8_t white[4] = {
        kFullWhiteChannel, kFullWhiteChannel, kFullWhiteChannel, kFullWhiteChannel
    };
    m_whiteTexture = CreateTexture(white, kWhiteTextureSide, kWhiteTextureSide);
    m_batchTexture = m_whiteTexture;
    return m_whiteTexture != InvalidTexture;
}

void Renderer::Bind2DPipeline() {
    if (!m_rtv || !m_context) return;
    ID3D11RenderTargetView* rtv = m_rtv.Get();
    m_context->OMSetRenderTargets(1, &rtv, nullptr);
    m_context->OMSetBlendState(m_blendState.Get(), kOpaqueBlendFactor, kAllSamplesMask);
    m_context->OMSetDepthStencilState(nullptr, 0);
    m_context->RSSetState(m_rasterState.Get());

    D3D11_VIEWPORT vp = {};
    vp.TopLeftX = 0.0f;
    vp.TopLeftY = 0.0f;
    vp.Width = static_cast<float>(m_width);
    vp.Height = static_cast<float>(m_height);
    vp.MinDepth = kMinViewportDepth;
    vp.MaxDepth = kMaxViewportDepth;
    m_context->RSSetViewports(1, &vp);

    D3D11_RECT scissor = { 0, 0, (LONG)m_width, (LONG)m_height };
    if (!m_clipStack.empty()) scissor = m_clipStack.back();
    m_context->RSSetScissorRects(1, &scissor);

    if (m_vertexBuffer) {
        UINT stride = sizeof(Vertex);
        UINT offset = 0;
        ID3D11Buffer* vb = m_vertexBuffer.Get();
        m_context->IASetVertexBuffers(kFirstResourceSlot, 1, &vb, &stride, &offset);
    }
    m_context->IASetInputLayout(m_layout.Get());
    m_context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    m_context->VSSetShader(m_vs.Get(), nullptr, 0);
    m_context->PSSetShader(m_ps.Get(), nullptr, 0);
    m_context->PSSetSamplers(kFirstResourceSlot, 1, m_sampler.GetAddressOf());
}

Renderer::TextureId Renderer::CreateTexture(const void* rgba, int width, int height) {
    if (!m_device || !rgba || width <= 0 || height <= 0) return InvalidTexture;
    D3D11_TEXTURE2D_DESC desc = {};
    desc.Width = (UINT)width;
    desc.Height = (UINT)height;
    desc.MipLevels = kTextureMipLevels;
    desc.ArraySize = kTextureArraySize;
    desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    desc.SampleDesc.Count = kSampleCountNoMsaa;
    desc.Usage = D3D11_USAGE_DEFAULT;
    desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    D3D11_SUBRESOURCE_DATA data = {};
    data.pSysMem = rgba;
    data.SysMemPitch = (UINT)width * kRgba8BytesPerPixel;
    ComPtr<ID3D11Texture2D> texture;
    if (FAILED(m_device->CreateTexture2D(&desc, &data, &texture))) return InvalidTexture;
    ComPtr<ID3D11ShaderResourceView> view;
    if (FAILED(m_device->CreateShaderResourceView(texture.Get(), nullptr, &view)))
        return InvalidTexture;
    m_textures.push_back(texture);
    m_textureViews.push_back(view);
    return (TextureId)m_textureViews.size(); // 1-based id
}

void Renderer::UpdateTexture(TextureId id, const void* rgba, int x, int y, int w, int h) {
    if (!m_context || id == InvalidTexture || id > m_textures.size() || !rgba) return;
    if (w <= 0 || h <= 0) return;
    D3D11_BOX box = {};
    box.left = (UINT)x;
    box.top = (UINT)y;
    box.right = (UINT)(x + w);
    box.bottom = (UINT)(y + h);
    box.front = 0;
    box.back = kTextureArraySize;
    m_context->UpdateSubresource(m_textures[id - 1].Get(), 0, &box, rgba,
        (UINT)w * kRgba8BytesPerPixel, 0);
}

void Renderer::SetBatchTexture(TextureId texture) {
    if (texture == InvalidTexture) texture = m_whiteTexture;
    if (m_batchTexture == texture) return;
    Flush();
    m_batchTexture = texture;
}

bool Renderer::CreateVertexBuffer() {
    static_assert(kDefaultMaxVertices % kVerticesPerQuad == 0,
                  "default vertex capacity must hold whole quads");
    m_vertices.resize(m_maxVertices);
    m_vertexCount = 0;
    D3D11_BUFFER_DESC bd = {};
    bd.Usage = D3D11_USAGE_DYNAMIC;
    bd.ByteWidth = static_cast<UINT>(sizeof(Vertex) * m_maxVertices);
    bd.BindFlags = D3D11_BIND_VERTEX_BUFFER;
    bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    const HRESULT hr = m_device->CreateBuffer(&bd, nullptr, &m_vertexBuffer);
    if (FAILED(hr)) {
        m_vertices.clear();
        return false;
    }
    return true;
}

Vertex* Renderer::ReserveVertices(size_t count) {
    if (count == 0 || !m_rtv || !m_vertexBuffer || !m_device) return nullptr;
    const size_t capacityLimit = VertexCapacityLimit();
    if (count > capacityLimit) return nullptr;

    if (count > m_maxVertices) {
        // The new item cannot fit in the current buffer at all. Preserve all
        // previously appended vertices in their own draw before replacing it.
        if (m_vertexCount != 0) {
            Flush();
            ++m_stats.batchOverflows;
        }
        if (!EnsureVertexDemand(count)) return nullptr;
    } else if (m_vertexCount > m_maxVertices - count) {
        // Normal full-batch reuse: flush into the existing GPU/CPU storage.
        Flush();
        ++m_stats.batchOverflows;
    }

    if (m_vertexCount > m_maxVertices || count > m_maxVertices - m_vertexCount) return nullptr;
    return m_vertices.data() + m_vertexCount;
}

bool Renderer::EnsureVertexDemand(size_t demand) {
    if (!m_rtv || !m_vertexBuffer || !m_device || demand == 0) return false;
    const size_t capacityLimit = VertexCapacityLimit();
    if (demand > capacityLimit) return false;
    if (demand <= m_maxVertices) return true;

    // Double capacity (with a modest floor), while holding whole quads and
    // rejecting overflow before allocating either CPU or GPU memory.
    const size_t doubled = m_maxVertices > capacityLimit / 2 ? capacityLimit : m_maxVertices * 2;
    const size_t requested = demand > capacityLimit / 2 ? capacityLimit : demand * 2;
    const size_t capacity = (std::min)(capacityLimit,
        (std::max)({ demand, kGrowFloorVertices, doubled, requested }));
    if (capacity <= m_maxVertices) return false;
    const size_t rounded = capacity - (capacity % kVerticesPerQuad);
    if (rounded < demand || rounded <= m_maxVertices) return false;

    std::vector<Vertex> newVertices;
    try {
        newVertices.resize(rounded);
    } catch (...) {
        return false;
    }
    D3D11_BUFFER_DESC bd = {};
    bd.Usage = D3D11_USAGE_DYNAMIC;
    bd.ByteWidth = static_cast<UINT>(sizeof(Vertex) * rounded);
    bd.BindFlags = D3D11_BIND_VERTEX_BUFFER;
    bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    ComPtr<ID3D11Buffer> buffer;
    if (FAILED(m_device->CreateBuffer(&bd, nullptr, &buffer))) return false;
    if (!m_rtv || !m_context) return false;
    m_vertexBuffer = buffer;
    m_vertices.swap(newVertices);
    m_maxVertices = rounded;
    m_vertexCount = 0;
    ++m_stats.capacityGrowths;
    UINT stride = sizeof(Vertex);
    UINT offset = 0;
    ID3D11Buffer* vb = m_vertexBuffer.Get();
    m_context->IASetVertexBuffers(kFirstResourceSlot, 1, &vb, &stride, &offset);
    return true;
}

static float PxToNdcX(float x, int w) { return (x / (float)w) * kNdcFullRange - kNdcOrigin; }
static float PxToNdcY(float y, int h) { return kNdcOrigin - (y / (float)h) * kNdcFullRange; }

void Renderer::DrawRect(float x, float y, float w, float h, const Color& color) {
    SetBatchTexture(m_whiteTexture);
    Vertex* out = ReserveVertices(kVerticesPerQuad);
    if (!out) return;

    float x0 = PxToNdcX(x, m_width);
    float y0 = PxToNdcY(y, m_height);
    float x1 = PxToNdcX(x + w, m_width);
    float y1 = PxToNdcY(y + h, m_height);

    Vertex v0{ x0, y0, 0.0f, 0.0f, color.r, color.g, color.b, color.a };
    Vertex v1{ x1, y0, 0.0f, 0.0f, color.r, color.g, color.b, color.a };
    Vertex v2{ x0, y1, 0.0f, 0.0f, color.r, color.g, color.b, color.a };
    Vertex v3{ x1, y0, 0.0f, 0.0f, color.r, color.g, color.b, color.a };
    Vertex v4{ x1, y1, 0.0f, 0.0f, color.r, color.g, color.b, color.a };
    Vertex v5{ x0, y1, 0.0f, 0.0f, color.r, color.g, color.b, color.a };

    out[0] = v0;
    out[1] = v1;
    out[2] = v2;
    out[3] = v3;
    out[4] = v4;
    out[5] = v5;
    m_vertexCount += kVerticesPerQuad;
}

void Renderer::DrawTexturedRect(float x, float y, float w, float h,
                                float u0, float v0, float u1, float v1,
                                const Color& tint, TextureId texture) {
    const float quad[kFloatsPerTexturedQuad] = { x, y, w, h, u0, v0, u1, v1 };
    DrawTexturedRects(quad, kSingleQuadCount, tint, texture);
}

void Renderer::DrawTexturedRects(const float* rectsUV, int count,
                                 const Color& tint, TextureId texture) {
    if (!rectsUV || count <= 0) return;
    if (texture == InvalidTexture) return;
    SetBatchTexture(texture);

    const size_t capacityLimit = VertexCapacityLimit();
    if (static_cast<size_t>(count) > capacityLimit / kVerticesPerQuad) return;
    const size_t requestedVertices = static_cast<size_t>(count) * kVerticesPerQuad;
    if (requestedVertices > m_maxVertices) {
        if (m_vertexCount != 0) {
            Flush();
            ++m_stats.batchOverflows;
        }
        if (!EnsureVertexDemand(requestedVertices)) return;
    }

    const Color& c = tint;
    for (int i = 0; i < count; ++i) {
        Vertex* out = ReserveVertices(kVerticesPerQuad);
        if (!out) break;
        const float* q = rectsUV + (size_t)i * kFloatsPerTexturedQuad;
        const float x0 = PxToNdcX(q[0], m_width);
        const float y0 = PxToNdcY(q[1], m_height);
        const float x1 = PxToNdcX(q[0] + q[2], m_width);
        const float y1 = PxToNdcY(q[1] + q[3], m_height);
        const float u0 = q[4], v0 = q[5], u1 = q[6], v1 = q[7];
        out[0] = { x0, y0, u0, v0, c.r, c.g, c.b, c.a };
        out[1] = { x1, y0, u1, v0, c.r, c.g, c.b, c.a };
        out[2] = { x0, y1, u0, v1, c.r, c.g, c.b, c.a };
        out[3] = { x1, y0, u1, v0, c.r, c.g, c.b, c.a };
        out[4] = { x1, y1, u1, v1, c.r, c.g, c.b, c.a };
        out[5] = { x0, y1, u0, v1, c.r, c.g, c.b, c.a };
        m_vertexCount += kVerticesPerQuad;
        if (i + 1 < count && m_vertexCount > m_maxVertices - kVerticesPerQuad) {
            Flush();
            ++m_stats.batchOverflows;
        }
    }
}

void Renderer::DrawRectCentered(float cx, float cy, float w, float h, const Color& color) {
    DrawRect(cx - w * kHalf, cy - h * kHalf, w, h, color);
}

void Renderer::Flush() {
    if (m_vertexCount == 0) return;
    const size_t submitted = m_vertexCount;
    m_vertexCount = 0;
    if (!m_rtv || !m_vertexBuffer || !m_context) return;
    D3D11_MAPPED_SUBRESOURCE mapped;
    HRESULT hr = m_context->Map(m_vertexBuffer.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped);
    if (FAILED(hr)) return;
    memcpy(mapped.pData, m_vertices.data(), sizeof(Vertex) * submitted);
    m_context->Unmap(m_vertexBuffer.Get(), 0);

    ID3D11ShaderResourceView* view =
        (m_batchTexture != InvalidTexture && m_batchTexture <= m_textureViews.size())
            ? m_textureViews[m_batchTexture - 1].Get() : nullptr;
    m_context->PSSetShaderResources(0, 1, &view);
    m_context->Draw(static_cast<UINT>(submitted), 0);
    m_stats.drawCalls++;
    m_stats.triangles += static_cast<uint32_t>(submitted / 3);
}

void Renderer::PushClipRect(float x, float y, float w, float h) {
    Flush(); // pending vertices must keep the previous scissor
    D3D11_RECT rect = { (LONG)x, (LONG)y, (LONG)(x + w), (LONG)(y + h) };
    if (!m_clipStack.empty()) {
        const D3D11_RECT& parent = m_clipStack.back();
        rect.left = (std::max)(rect.left, parent.left);
        rect.top = (std::max)(rect.top, parent.top);
        rect.right = (std::min)(rect.right, parent.right);
        rect.bottom = (std::min)(rect.bottom, parent.bottom);
    }
    if (rect.right < rect.left) rect.right = rect.left;
    if (rect.bottom < rect.top) rect.bottom = rect.top;
    m_clipStack.push_back(rect);
    m_context->RSSetScissorRects(1, &rect);
}

void Renderer::PopClipRect() {
    Flush();
    if (!m_clipStack.empty()) m_clipStack.pop_back();
    D3D11_RECT rect = { 0, 0, (LONG)m_width, (LONG)m_height };
    if (!m_clipStack.empty()) rect = m_clipStack.back();
    m_context->RSSetScissorRects(1, &rect);
}

} // namespace lightfeather
