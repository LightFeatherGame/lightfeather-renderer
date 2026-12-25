#include "lightfeather_renderer.h"
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <d3dcompiler.h>
#include <dxgi1_3.h>
#include <dxgi1_5.h>

#ifdef _MSC_VER
#pragma comment(lib, "d3d11.lib")
#pragma comment(lib, "dxgi.lib")
#pragma comment(lib, "d3dcompiler.lib")
#endif

namespace lightfeather {
namespace {

// ------------------------------------------------------------
// 2D pipeline: textured tiles for UI, shapes and DirectWrite glyphs
// ------------------------------------------------------------
const char* kShaderSource = R"(
Texture2D g_texture : register(t0);
SamplerState g_sampler : register(s0);
struct VSInput {
    float2 pos : POSITION;
    float2 uv : TEXCOORD0;
    float4 col : COLOR;
};
struct PSInput {
    float4 pos : SV_POSITION;
    float2 uv : TEXCOORD0;
    float4 col : COLOR;
};
PSInput VSMain(VSInput input) {
    PSInput o;
    o.pos = float4(input.pos, 0.0f, 1.0f);
    o.uv = input.uv;
    o.col = input.col;
    return o;
}
float4 PSMain(PSInput input) : SV_TARGET {
    return g_texture.Sample(g_sampler, input.uv) * input.col;
}
)";

// ------------------------------------------------------------
// 3D pipeline: world/view-projection transforms, directional sun +
// hemisphere ambient, distance fog and two-sided lighting.
// ------------------------------------------------------------
const char* kShader3DSource = R"HLSL(
Texture2D g_shadowMap : register(t0);
SamplerComparisonState g_shadowSampler : register(s1);
cbuffer Scene : register(b0) {
    column_major float4x4 uViewProj;
    column_major float4x4 uWorld;
    column_major float4x4 uNormalWorld;
    column_major float4x4 uLightViewProj;
    float4 uLightDir;      // xyz = direction toward the light
    float4 uLightColor;
    float4 uAmbientColor;
    float4 uFogColor;
    float4 uFogParams;     // x = start, y = end, z = amount, w = unused
    float4 uCameraPos;
    float4 uTint;
    float4 uShadowParams;  // x = enabled, y = bias, z = strength, w = map size
    float4 uShadowParams2; // x = normal bias, y = specular, z = shininess, w = emissive
};
struct VSInput {
    float3 pos : POSITION;
    float3 nrm : NORMAL;
    float4 col : COLOR0;
};
struct PSInput {
    float4 pos : SV_POSITION;
    float3 nrm : NORMAL;
    float4 col : COLOR0;
    float3 worldPos : TEXCOORD0;
    float4 shadowPos : TEXCOORD1;
};
PSInput VSMain(VSInput input) {
    PSInput o;
    float4 wp = mul(uWorld, float4(input.pos, 1.0));
    o.worldPos = wp.xyz;
    o.pos = mul(uViewProj, wp);
    o.nrm = mul((float3x3)uNormalWorld, input.nrm);
    o.col = input.col;
    o.shadowPos = mul(uLightViewProj, wp);
    return o;
}
struct VSInstInput {
    float3 pos : POSITION;
    float3 nrm : NORMAL;
    float4 col : COLOR0;
    float4 w0 : INSTANCE_WORLD0;
    float4 w1 : INSTANCE_WORLD1;
    float4 w2 : INSTANCE_WORLD2;
    float4 w3 : INSTANCE_WORLD3;
    float4 tint : INSTANCE_TINT;
};
PSInput VSMainInstanced(VSInstInput input) {
    PSInput o;
    // Instance columns are stored like lightfeather::Mat4 (column-major).
    float4 wp = input.w0 * input.pos.x + input.w1 * input.pos.y +
                input.w2 * input.pos.z + input.w3;
    o.worldPos = wp.xyz;
    o.pos = mul(uViewProj, wp);
    o.nrm = input.w0.xyz * input.nrm.x + input.w1.xyz * input.nrm.y +
            input.w2.xyz * input.nrm.z;
    o.col = float4(input.col.rgb * input.tint.rgb, input.col.a * input.tint.a);
    o.shadowPos = mul(uLightViewProj, wp);
    return o;
}
float SampleShadow(float4 shadowPos, float ndl) {
    if (uShadowParams.x < 0.5) return 1.0;
    float3 p = shadowPos.xyz / max(shadowPos.w, 0.0001);
    float2 uv = float2(p.x * 0.5 + 0.5, 0.5 - p.y * 0.5);
    if (uv.x < 0.0 || uv.x > 1.0 || uv.y < 0.0 || uv.y > 1.0 || p.z < 0.0 || p.z > 1.0) return 1.0;
    float bias = uShadowParams.y + (1.0 - saturate(ndl)) * uShadowParams2.x;
    float z = p.z - bias;
    float texel = 1.0 / max(uShadowParams.w, 1.0);
    float sum = 0.0;
    [unroll] for (int y = -1; y <= 1; ++y) {
        [unroll] for (int x = -1; x <= 1; ++x) {
            sum += g_shadowMap.SampleCmpLevelZero(g_shadowSampler, uv + float2(x, y) * texel, z);
        }
    }
    return sum / 9.0;
}
float4 PSMain(PSInput input, bool facing : SV_IsFrontFace) : SV_TARGET {
    float3 n = normalize(input.nrm);
    if (!facing) n = -n;
    float3 l = normalize(uLightDir.xyz);
    float ndl = saturate(dot(n, l));
    float sky = saturate(n.y * 0.5 + 0.5);
    float3 ambient = uAmbientColor.rgb * lerp(0.62, 1.0, sky);
    float shadow = SampleShadow(input.shadowPos, ndl);
    float sun = ndl * lerp(1.0, shadow, saturate(uShadowParams.z));

    float3 viewDir = normalize(uCameraPos.xyz - input.worldPos);
    float3 halfDir = normalize(l + viewDir);
    float specPow = max(uShadowParams2.z, 1.0);
    float spec = pow(saturate(dot(n, halfDir)), specPow) * uShadowParams2.y;
    spec *= lerp(0.15, 1.0, shadow); // keep a little rim/spec in penumbra
    float fresnel = pow(1.0 - saturate(dot(n, viewDir)), 4.0) * uShadowParams2.y * 0.35;

    float3 base = input.col.rgb * uTint.rgb;
    float3 lit = base * (ambient + uLightColor.rgb * sun) + uLightColor.rgb * (spec + fresnel);
    lit += base * uShadowParams2.w; // emissive
    float dist = distance(input.worldPos, uCameraPos.xyz);
    float fog = saturate((dist - uFogParams.x) / max(uFogParams.y - uFogParams.x, 0.001));
    lit = lerp(lit, uFogColor.rgb, fog * uFogParams.z);
    return float4(lit, input.col.a * uTint.a);
}
)HLSL";

// Depth-only shader for the shadow pass (writes depth, no color output).
const char* kShadowShaderSource = R"HLSL(
cbuffer Shadow : register(b0) {
    column_major float4x4 uLightViewProj;
    column_major float4x4 uWorld;
};
struct VSInput {
    float3 pos : POSITION;
    float3 nrm : NORMAL;
    float4 col : COLOR0;
};
float4 VSMain(VSInput input) : SV_POSITION {
    float4 wp = mul(uWorld, float4(input.pos, 1.0));
    return mul(uLightViewProj, wp);
}
struct VSInstInput {
    float3 pos : POSITION;
    float4 w0 : INSTANCE_WORLD0;
    float4 w1 : INSTANCE_WORLD1;
    float4 w2 : INSTANCE_WORLD2;
    float4 w3 : INSTANCE_WORLD3;
};
float4 VSMainInstanced(VSInstInput input) : SV_POSITION {
    float4 wp = input.w0 * input.pos.x + input.w1 * input.pos.y +
                input.w2 * input.pos.z + input.w3;
    return mul(uLightViewProj, wp);
}
)HLSL";

// ------------------------------------------------------------
// Post-processing pipeline: fullscreen triangle + bright pass,
// separable Gaussian bloom and final composite (FXAA, bloom,
// ACES tonemap, grading, vignette, grain, chromatic aberration).
// ------------------------------------------------------------
const char* kPostShaderSource = R"HLSL(
Texture2D g_scene : register(t0);
Texture2D g_bloom : register(t1);
SamplerState g_sampler : register(s0);
cbuffer PostParams : register(b0) {
    float4 p0; // x = exposure, y = threshold, z = bloom intensity, w = spread
    float4 p1; // x = vignette, y = saturation, z = contrast, w = grain
    float4 p2; // x = texelW, y = texelH, z = time, w = chromatic aberration
    float4 p3; // x = blurDirX, y = blurDirY, z = fxaa, w = tonemap
};
struct PSInput {
    float4 pos : SV_POSITION;
    float2 uv : TEXCOORD0;
};
PSInput VSMain(uint id : SV_VertexID) {
    PSInput o;
    float2 p = float2((id == 1) ? 3.0 : -1.0, (id == 2) ? 3.0 : -1.0);
    o.pos = float4(p, 0.0, 1.0);
    o.uv = float2(p.x * 0.5 + 0.5, 0.5 - p.y * 0.5);
    return o;
}
float3 BloomBright(float2 uv) {
    float3 c = g_scene.Sample(g_sampler, uv).rgb;
    float lum = dot(c, float3(0.2126, 0.7152, 0.0722));
    const float knee = 0.25;
    float soft = clamp(lum - p0.y + knee, 0.0, 2.0 * knee);
    soft = soft * soft / (4.0 * knee + 0.0001);
    float contrib = max(soft, lum - p0.y) / max(lum, 0.0001);
    return c * saturate(contrib);
}
float4 PSBright(PSInput input) : SV_TARGET {
    return float4(BloomBright(input.uv), 1.0);
}
float4 PSBlur(PSInput input) : SV_TARGET {
    float2 stepUV = p3.xy;
    float3 c = g_scene.Sample(g_sampler, input.uv).rgb * 0.227027;
    c += (g_scene.Sample(g_sampler, input.uv + stepUV * 1.0).rgb +
          g_scene.Sample(g_sampler, input.uv - stepUV * 1.0).rgb) * 0.1945946;
    c += (g_scene.Sample(g_sampler, input.uv + stepUV * 2.0).rgb +
          g_scene.Sample(g_sampler, input.uv - stepUV * 2.0).rgb) * 0.1216216;
    c += (g_scene.Sample(g_sampler, input.uv + stepUV * 3.0).rgb +
          g_scene.Sample(g_sampler, input.uv - stepUV * 3.0).rgb) * 0.054054;
    c += (g_scene.Sample(g_sampler, input.uv + stepUV * 4.0).rgb +
          g_scene.Sample(g_sampler, input.uv - stepUV * 4.0).rgb) * 0.016216;
    return float4(c, 1.0);
}
float Luma(float3 c) { return dot(c, float3(0.299, 0.587, 0.114)); }
float3 SampleScene(float2 uv) {
    if (p2.w > 0.0) {
        float2 d = (uv - 0.5) * p2.w;
        return float3(g_scene.Sample(g_sampler, uv + d).r,
                      g_scene.Sample(g_sampler, uv).g,
                      g_scene.Sample(g_sampler, uv - d).b);
    }
    return g_scene.Sample(g_sampler, uv).rgb;
}
float3 ApplyFxaa(float2 uv, float3 rgbM) {
    if (p3.z < 0.5) return rgbM;
    float2 t = p2.xy;
    float3 rgbNW = g_scene.Sample(g_sampler, uv + float2(-t.x, -t.y)).rgb;
    float3 rgbNE = g_scene.Sample(g_sampler, uv + float2( t.x, -t.y)).rgb;
    float3 rgbSW = g_scene.Sample(g_sampler, uv + float2(-t.x,  t.y)).rgb;
    float3 rgbSE = g_scene.Sample(g_sampler, uv + float2( t.x,  t.y)).rgb;
    float lM = Luma(rgbM);
    float lNW = Luma(rgbNW), lNE = Luma(rgbNE), lSW = Luma(rgbSW), lSE = Luma(rgbSE);
    float lMin = min(lM, min(min(lNW, lNE), min(lSW, lSE)));
    float lMax = max(lM, max(max(lNW, lNE), max(lSW, lSE)));
    if (lMax - lMin < max(0.0312, lMax * 0.125)) return rgbM;
    float2 dir = float2(-((lNW + lNE) - (lSW + lSE)), ((lNW + lSW) - (lNE + lSE)));
    float dirReduce = max((lNW + lNE + lSW + lSE) * 0.03125, 0.0078125);
    float rcpDirMin = 1.0 / (min(abs(dir.x), abs(dir.y)) + dirReduce);
    dir = clamp(dir * rcpDirMin, float2(-8.0, -8.0), float2(8.0, 8.0)) * t;
    float3 rgbA = 0.5 * (g_scene.Sample(g_sampler, uv + dir * (1.0 / 3.0 - 0.5)).rgb +
                         g_scene.Sample(g_sampler, uv + dir * (2.0 / 3.0 - 0.5)).rgb);
    float3 rgbB = rgbA * 0.5 + 0.25 * (g_scene.Sample(g_sampler, uv + dir * -0.5).rgb +
                                       g_scene.Sample(g_sampler, uv + dir *  0.5).rgb);
    return (Luma(rgbB) < lMin || Luma(rgbB) > lMax) ? rgbA : rgbB;
}
float3 ACESFilm(float3 x) {
    return saturate((x * (2.51 * x + 0.03)) / (x * (2.43 * x + 0.59) + 0.14));
}
float4 PSComposite(PSInput input) : SV_TARGET {
    float3 c = ApplyFxaa(input.uv, SampleScene(input.uv));
    c += g_bloom.Sample(g_sampler, input.uv).rgb * p0.z;
    c *= p0.x;
    c = (p3.w > 0.5) ? ACESFilm(c) : saturate(c);
    float lum = dot(c, float3(0.2126, 0.7152, 0.0722));
    c = lerp(float3(lum, lum, lum), c, p1.y);
    c = (c - 0.5) * p1.z + 0.5;
    float2 d = input.uv - 0.5;
    float v = pow(saturate(1.0 - dot(d, d) * p1.x * 2.2), 1.4);
    c *= lerp(1.0, v, 0.85);
    float noise = frac(sin(dot(input.uv * 1024.0 + p2.z, float2(12.9898, 78.233))) * 43758.5453);
    c += (noise - 0.5) * p1.w;
    return float4(saturate(c), 1.0);
}
)HLSL";

constexpr const char* kPostShaderSourceName = "shaders_post";
constexpr const char* kPostBrightEntry = "PSBright";
constexpr const char* kPostBlurEntry = "PSBlur";
constexpr const char* kPostCompositeEntry = "PSComposite";

// HLSL compilation: diagnostic labels, entry points and shader model targets.
constexpr const char* kShaderSourceName = "shaders";
constexpr const char* kShader3DSourceName = "shaders3d";
constexpr const char* kShadowShaderSourceName = "shaders_shadow";
constexpr const char* kVertexShaderEntry = "VSMain";
constexpr const char* kVertexShaderInstancedEntry = "VSMainInstanced";
constexpr const char* kVertexShaderTarget = "vs_5_0";
constexpr const char* kInstancedWorldSemantic = "INSTANCE_WORLD";
constexpr const char* kInstancedTintSemantic = "INSTANCE_TINT";
constexpr UINT kInstanceSlot = 1;
constexpr UINT kInstanceDataStepRate = 1;
constexpr const char* kPixelShaderEntry = "PSMain";
constexpr const char* kPixelShaderTarget = "ps_5_0";

// Feature levels attempted in order (DX11.0 preferred, DX10.0 fallback).
constexpr D3D_FEATURE_LEVEL kFeatureLevels[] = {
    D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_0
};
constexpr D3D_FEATURE_LEVEL kPreferredFeatureLevel = D3D_FEATURE_LEVEL_11_0;

// Swap chain defaults: double buffering, 60 Hz refresh hint, no MSAA.
constexpr UINT kSwapChainBufferCount = 2;
constexpr UINT kDefaultRefreshNumerator = 60;
constexpr UINT kDefaultRefreshDenominator = 1;
constexpr UINT kSampleCountNoMsaa = 1;
constexpr UINT kBackBufferIndex = 0;

// DXGI frame latency limits and the maximum wait for the latency waitable object.
constexpr unsigned kMinFrameLatency = 1;
constexpr unsigned kMaxFrameLatency = 3;
constexpr DWORD kFrameLatencyWaitTimeoutMs = 1000;

// Vertex input layout offsets derived from the vertex structs so they cannot drift.
constexpr UINT kPositionOffset = static_cast<UINT>(offsetof(Vertex, x));
constexpr UINT kTexCoordOffset = static_cast<UINT>(offsetof(Vertex, u));
constexpr UINT kColorOffset = static_cast<UINT>(offsetof(Vertex, r));
constexpr UINT kPosition3DOffset = static_cast<UINT>(offsetof(Vertex3D, x));
constexpr UINT kNormal3DOffset = static_cast<UINT>(offsetof(Vertex3D, nx));
constexpr UINT kColor3DOffset = static_cast<UINT>(offsetof(Vertex3D, r));

// RGBA8 texture defaults: 4 bytes per pixel, one mip level, one array slice.
constexpr UINT kRgba8BytesPerPixel = 4;
constexpr UINT kTextureMipLevels = 1;
constexpr UINT kTextureArraySize = 1;
constexpr int kWhiteTextureSide = 1; // 1x1 fallback texture
constexpr uint8_t kFullWhiteChannel = 255;

// Quad geometry and batched UV input stride (x, y, w, h, u0, v0, u1, v1).
constexpr size_t kVerticesPerQuad = 6; // two triangles per quad
constexpr size_t kFloatsPerTexturedQuad = 8;
constexpr int kSingleQuadCount = 1;

// Pixel -> normalized device coordinates: [0, size] maps to [-1, 1] (Y flipped).
constexpr float kNdcFullRange = 2.0f;
constexpr float kNdcOrigin = 1.0f;
constexpr float kHalf = 0.5f;

// Fixed-function state defaults (all samples/mask bits enabled).
constexpr UINT kFirstResourceSlot = 0;
constexpr UINT kAllSamplesMask = 0xFFFFFFFF;
constexpr float kOpaqueBlendFactor[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
constexpr float kMinViewportDepth = 0.0f;
constexpr float kMaxViewportDepth = 1.0f;
constexpr float kDepthClearValue = 1.0f;
constexpr UINT kVSyncPresentInterval = 1;
constexpr UINT kNoVSyncPresentInterval = 0;

// Offsets into the 3D constant buffer as float4 slots.
constexpr int kSceneFloat4Slots = 16 + 16 + 16 + 16 + 7 * 4 + 2 * 4;
constexpr int kLightViewProjSlot = 12; // float4 index, 4 slots
constexpr int kLightDirSlot = 16;      // float4 index
constexpr int kLightColorSlot = 17;
constexpr int kAmbientColorSlot = 18;
constexpr int kFogColorSlot = 19;
constexpr int kFogParamsSlot = 20;
constexpr int kCameraPosSlot = 21;
constexpr int kTintSlot = 22;
constexpr int kShadowParamsSlot = 23;
constexpr int kShadowParams2Slot = 24;

// Mirrors the HLSL cbuffer Scene exactly (column-major matrices).
struct SceneConstants {
    float data[kSceneFloat4Slots];
};

struct ShadowConstants {
    float data[16 + 16];
};

// Per-instance data stream for DrawMeshInstanced: column-major world matrix
// (matches Mat4 memory layout) followed by an RGBA tint.
struct MeshInstanceData {
    float world[16];
    float tint[4];
};
constexpr UINT kInstanceDataStride = sizeof(MeshInstanceData);
constexpr UINT kInstanceWorld0Offset = offsetof(MeshInstanceData, world);
constexpr UINT kInstanceWorld1Offset = kInstanceWorld0Offset + sizeof(float) * 4;
constexpr UINT kInstanceWorld2Offset = kInstanceWorld0Offset + sizeof(float) * 8;
constexpr UINT kInstanceWorld3Offset = kInstanceWorld0Offset + sizeof(float) * 12;
constexpr UINT kInstanceTintOffset = offsetof(MeshInstanceData, tint);

// Per-mesh stride / index format for the 3D pipeline.
constexpr UINT kVertex3DStride = sizeof(Vertex3D);
constexpr DXGI_FORMAT kIndexFormat = DXGI_FORMAT_R32_UINT;
constexpr DXGI_FORMAT kDepthFormat = DXGI_FORMAT_D24_UNORM_S8_UINT;

// Shadow map defaults / safety limits.
constexpr int kMinShadowMapSize = 256;
constexpr int kMaxShadowMapSize = 8192;
constexpr INT kShadowDepthBias = 1500;
constexpr float kShadowDepthBiasClamp = 0.0f;
constexpr float kShadowSlopeScaledBias = 2.0f;
constexpr float kShadowBorderColor[4] = { 1.0f, 1.0f, 1.0f, 1.0f };

// Post-processing buffer / constant layout.
constexpr int kPostFloat4Slots = 4 * 4;
constexpr int kBloomBufferCount = 2;
constexpr int kBloomDivisor = 2;
constexpr int kMaxBloomPasses = 2;
constexpr int kFullscreenTriangleVertices = 3;
constexpr float kBloomPassSpreadStep = 1.75f;

struct PostConstants {
    float data[kPostFloat4Slots];
};

void SetPostFloat4(PostConstants& c, int slot, float x, float y, float z, float w) {
    c.data[slot * 4 + 0] = x;
    c.data[slot * 4 + 1] = y;
    c.data[slot * 4 + 2] = z;
    c.data[slot * 4 + 3] = w;
}

} // namespace

bool Renderer::Initialize(HWND hwnd, int width, int height) {
    m_hwnd = hwnd;
    m_width = width;
    m_height = height;
    if (!CreateDeviceAndSwapChain(hwnd)) return false;
    if (!CreateRenderTarget()) return false;
    if (!CreateShadersAndLayout()) return false;
    // 3D/post-process resources are created lazily on first 3D use so 2D-only
    // games do not depend on 3D shader compilation/resources.
    Create3DResources();
    if (!CreateVertexBuffer()) return false;
    return true;
}

void Renderer::Shutdown() {
    m_in3D = false;
    m_postActive = false;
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
    if (m_post.enabled && !m_postVS) {
        CreatePostProcessResources(); // optional
    }
    // The depth/stencil view is only needed for 3D; create it lazily so 2D-only
    // games do not allocate a depth texture/view at all.
    if (!m_dsv && !CreateDepthStencil()) return;
    if (!m_rtv || !m_dsv || !m_vs3D || !m_ps3D || !m_layout3D || !m_sceneConstants || !m_rasterState3D) {
        return;
    }
    m_scene3D = params;
    m_scene3D.lightDir = Normalize(params.lightDir);
    if (Length(m_scene3D.lightDir) <= 0.0001f) m_scene3D.lightDir = Vec3{ 0.0f, 1.0f, 0.0f };
    m_viewProj3D = params.projection * params.view;
    m_in3D = true;

    // Render into an offscreen target when post-processing is on; End3D will
    // resolve it through the post chain into the back buffer before 2D UI.
    m_postActive = m_post.enabled && m_sceneRtv && m_sceneSrv &&
                   m_postVS && m_postPSBright && m_postPSBlur &&
                   m_postPSComposite && m_postConstants;
    if (m_postActive) {
        ID3D11ShaderResourceView* empty[2] = { nullptr, nullptr };
        m_context->PSSetShaderResources(kFirstResourceSlot, 2, empty);
    }
    ID3D11RenderTargetView* rtv = m_postActive ? m_sceneRtv.Get() : m_rtv.Get();
    m_context->OMSetRenderTargets(1, &rtv, m_dsv.Get());
    m_context->OMSetDepthStencilState(m_depthState3D.Get(), 0);
    m_context->OMSetBlendState(m_blendState.Get(), kOpaqueBlendFactor, kAllSamplesMask);
    m_context->RSSetState(m_rasterState3D.Get());
    float clearColor[4] = { m_clearColor.r, m_clearColor.g, m_clearColor.b, m_clearColor.a };
    // When post is inactive we render directly to the backbuffer, which was
    // already cleared in BeginFrame. Clear only the scene target in post mode.
    if (m_postActive) {
        m_context->ClearRenderTargetView(rtv, clearColor);
    }
    m_context->ClearDepthStencilView(m_dsv.Get(), D3D11_CLEAR_DEPTH, kDepthClearValue, 0);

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

void Renderer::End3D() {
    if (!m_in3D) return;
    m_in3D = false;
    // Unbind shadow SRV to avoid SRV/DSV hazards on the next shadow pass.
    if (m_context) {
        ID3D11ShaderResourceView* nullSrv = nullptr;
        m_context->PSSetShaderResources(0, 1, &nullSrv);
    }
    if (m_postActive) {
        RenderPostProcess();
        m_postActive = false;
    }
    m_batchTexture = m_whiteTexture;
    m_vertices.clear();
    m_clipStack.clear();
    Bind2DPipeline();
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
    D3D11_BUFFER_DESC bd = {};
    bd.Usage = D3D11_USAGE_DYNAMIC;
    bd.ByteWidth = static_cast<UINT>(sizeof(Vertex) * m_maxVertices);
    bd.BindFlags = D3D11_BIND_VERTEX_BUFFER;
    bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    HRESULT hr = m_device->CreateBuffer(&bd, nullptr, &m_vertexBuffer);
    if (FAILED(hr)) return false;
    m_vertices.reserve(m_maxVertices);
    return true;
}

void Renderer::OnResize(int width, int height) {
    if (!m_swapChain || width <= 0 || height <= 0) return;
    if (width == m_width && height == m_height) return;
    m_width = width;
    m_height = height;
    m_in3D = false;
    m_postActive = false;
    m_context->OMSetRenderTargets(0, nullptr, nullptr);
    ReleasePostProcessTargets();
    ReleaseRenderTarget();
    ReleaseDepthStencil();
    m_swapChain->ResizeBuffers(0, m_width, m_height, DXGI_FORMAT_UNKNOWN, m_swapChainFlags);
    CreateRenderTarget();
    if (m_postVS) CreatePostProcessTargets();
}

static float PxToNdcX(float x, int w) { return (x / (float)w) * kNdcFullRange - kNdcOrigin; }
static float PxToNdcY(float y, int h) { return kNdcOrigin - (y / (float)h) * kNdcFullRange; }

void Renderer::DrawRect(float x, float y, float w, float h, const Color& color) {
    SetBatchTexture(m_whiteTexture);
    if (m_vertices.size() + kVerticesPerQuad > m_maxVertices) Flush();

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

    m_vertices.push_back(v0);
    m_vertices.push_back(v1);
    m_vertices.push_back(v2);
    m_vertices.push_back(v3);
    m_vertices.push_back(v4);
    m_vertices.push_back(v5);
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

    const Color& c = tint;
    for (int i = 0; i < count; ++i) {
        if (m_vertices.size() + kVerticesPerQuad > m_maxVertices) Flush();
        const float* q = rectsUV + (size_t)i * kFloatsPerTexturedQuad;
        const float x0 = PxToNdcX(q[0], m_width);
        const float y0 = PxToNdcY(q[1], m_height);
        const float x1 = PxToNdcX(q[0] + q[2], m_width);
        const float y1 = PxToNdcY(q[1] + q[3], m_height);
        const float u0 = q[4], v0 = q[5], u1 = q[6], v1 = q[7];
        m_vertices.push_back({ x0, y0, u0, v0, c.r, c.g, c.b, c.a });
        m_vertices.push_back({ x1, y0, u1, v0, c.r, c.g, c.b, c.a });
        m_vertices.push_back({ x0, y1, u0, v1, c.r, c.g, c.b, c.a });
        m_vertices.push_back({ x1, y0, u1, v0, c.r, c.g, c.b, c.a });
        m_vertices.push_back({ x1, y1, u1, v1, c.r, c.g, c.b, c.a });
        m_vertices.push_back({ x0, y1, u0, v1, c.r, c.g, c.b, c.a });
    }
}

void Renderer::DrawRectCentered(float cx, float cy, float w, float h, const Color& color) {
    DrawRect(cx - w * kHalf, cy - h * kHalf, w, h, color);
}

void Renderer::BeginFrame(const Color& clear) {
    m_in3D = false;
    m_postActive = false;
    m_clearColor = clear;
    m_stats = RenderStats{};
    m_vertices.clear();
    m_batchTexture = m_whiteTexture;
    m_clipStack.clear();
    if (!m_rtv) return;

    float clearColor[4] = { clear.r, clear.g, clear.b, clear.a };
    m_context->ClearRenderTargetView(m_rtv.Get(), clearColor);
    Bind2DPipeline();
}

void Renderer::Flush() {
    if (m_vertices.empty()) return;
    if (!m_rtv || !m_vertexBuffer) { m_vertices.clear(); return; }
    D3D11_MAPPED_SUBRESOURCE mapped;
    HRESULT hr = m_context->Map(m_vertexBuffer.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped);
    if (FAILED(hr)) { m_vertices.clear(); return; }
    memcpy(mapped.pData, m_vertices.data(), sizeof(Vertex) * m_vertices.size());
    m_context->Unmap(m_vertexBuffer.Get(), 0);

    ID3D11ShaderResourceView* view =
        (m_batchTexture != InvalidTexture && m_batchTexture <= m_textureViews.size())
            ? m_textureViews[m_batchTexture - 1].Get() : nullptr;
    m_context->PSSetShaderResources(0, 1, &view);
    m_context->Draw(static_cast<UINT>(m_vertices.size()), 0);
    m_stats.drawCalls++;
    m_stats.triangles += static_cast<uint32_t>(m_vertices.size() / 3);

    m_vertices.clear();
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

void Renderer::EndFrame() {
    if (m_in3D) End3D();
    Flush();
    UINT interval = m_vsync ? kVSyncPresentInterval : kNoVSyncPresentInterval;
    UINT presentFlags = 0;
    if (!m_vsync && m_allowTearing && (m_swapChainFlags & DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING)) {
        interval = 0;
        presentFlags = DXGI_PRESENT_ALLOW_TEARING;
    }
    m_swapChain->Present(interval, presentFlags);
}

} // namespace lightfeather
