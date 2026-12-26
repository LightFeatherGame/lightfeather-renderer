#pragma once
#include <d3d11.h>
#include <dxgi.h>
#include <wrl/client.h>
#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>
#include "lightfeather_math.h"

using Microsoft::WRL::ComPtr;

namespace lightfeather {

inline constexpr const char* kRendererVersion = "1.11.0";
inline constexpr uint32_t kMaxPointLights = 4;

struct Color {
    float r, g, b, a;
};

// 2D sprite/text vertex (pixel-space NDC is computed by the renderer).
struct Vertex {
    float x, y;
    float u, v;
    float r, g, b, a;
};

// 3D mesh vertex: position, normal and per-vertex RGBA color.
struct Vertex3D {
    float x, y, z;
    float nx, ny, nz;
    float r, g, b, a;
};

struct PointLight {
    Vec3 position;
    Color color = Color{ 1.0f, 1.0f, 1.0f, 1.0f };
    float intensity = 1.0f;
    float range = 10.0f;
};

// Per-draw surface parameters for the 3D pass.
struct MaterialParams {
    float specular = 0.0f;    // 0 = matte, 1 = mirror-like spec response
    float shininess = 32.0f;  // Blinn-Phong exponent
    float emissive = 0.0f;    // unlit self-illumination (0..1+)
    float _pad = 0.0f;
    float reflectivity = 0.0f; // procedural sky/ground reflection strength (0..1)
    float roughness = 0.35f;   // reflection highlight width (0 = sharp, 1 = broad)
};

// Per-frame renderer counters (reset in BeginFrame).
// capacityGrowths counts dynamic buffer replacements after initialization.
// batchOverflows counts partial batches flushed early to make room for more
// geometry. Both are diagnostic counters and do not affect rendering.
struct RenderStats {
    uint32_t drawCalls = 0;
    uint32_t triangles = 0;
    uint32_t meshDraws = 0;
    uint32_t shadowDraws = 0;
    uint32_t capacityGrowths = 0;
    uint32_t batchOverflows = 0;
};

// Lighting, fog and camera state for one 3D pass.
struct Render3DParams {
    Mat4 view;
    Mat4 projection;
    Vec3 cameraPos;
    Vec3 lightDir = Vec3{ 0.4f, 0.8f, 0.35f }; // direction toward the light
    Color lightColor = Color{ 1.0f, 0.95f, 0.85f, 1.0f };
    Color ambientColor = Color{ 0.42f, 0.48f, 0.58f, 1.0f };
    Color fogColor = Color{ 0.64f, 0.78f, 0.92f, 1.0f };
    Color reflectionSkyColor = Color{ 0.48f, 0.66f, 0.90f, 1.0f };
    Color reflectionGroundColor = Color{ 0.20f, 0.18f, 0.16f, 1.0f };
    std::array<PointLight, kMaxPointLights> pointLights{};
    uint32_t pointLightCount = 0;
    float fogStart = 45.0f;
    float fogEnd = 150.0f;
    float fogAmount = 0.85f;
    // Optional directional shadow map (single cascade). When enabled, call
    // BeginShadowPass()/EndShadowPass() before Begin3D() each frame.
    bool shadowsEnabled = false;
    Mat4 lightViewProj = Mat4{};
    float shadowBias = 0.0012f;
    float shadowNormalBias = 0.012f;
    float shadowStrength = 0.48f;
    float shadowMapSize = 2048.0f;
    // Perspective depth range used by screen-space ambient occlusion.
    float nearPlane = 0.1f;
    float farPlane = 1000.0f;
};

// Post-processing applied to the 3D pass before 2D UI/HUD is drawn on top.
// Scene renders into an offscreen HDR (or LDR fallback) target, then goes
// through bright-pass -> separable Gaussian bloom -> FXAA + bloom composite +
// exposure/ACES tonemap/color grade/vignette/grain/chromatic aberration.
struct PostProcessParams {
    bool enabled = true;
    float exposure = 1.05f;
    float bloomThreshold = 0.78f;
    float bloomIntensity = 0.42f;
    float bloomSpread = 1.0f;
    int bloomPasses = 2;          // 1 = tight glow, 2 = wide cinematic glow
    float vignette = 0.34f;
    float saturation = 1.07f;
    float contrast = 1.05f;
    float grain = 0.012f;
    float chromaticAberration = 0.0015f;
    bool fxaa = true;
    bool tonemap = true;
    // Temporal anti-aliasing accumulates jittered frames using motion-vector
    // reprojection through the previous camera matrix. taaBlend is the weight
    // of the new frame (0.05..0.30); 0.10 is a steady, low-ghost default.
    bool taa = false;
    float taaBlend = 0.10f;
    // Screen-space ambient occlusion darkens creases using the resolved depth
    // buffer. Radius is in world units; intensity scales the multiplied AO.
    bool ssao = false;
    float ssaoRadius = 0.90f;
    float ssaoIntensity = 0.85f;
    float ssaoBias = 0.025f;
    // Multisample count requested for the HDR scene target: 1, 2, 4 or 8.
    // Unsupported counts fall back to the highest supported level and to 1.
    int msaaSamples = 1;
};

enum class PostProcessPreset {
    Off,
    Low,
    Medium,
    High,
    Cinematic,
    Custom
};

class Renderer {
public:
    bool Initialize(HWND hwnd, int width, int height);
    void Shutdown();
    void BeginFrame(const Color& clear);
    void EndFrame();
    void DrawRect(float x, float y, float w, float h, const Color& color); // x,y top-left in pixels
    void DrawRectCentered(float cx, float cy, float w, float h, const Color& color);
    bool OnResize(int width, int height);

    // --- 3D pipeline (depth-tested, lit, fogged indexed meshes) ---
    using MeshId = uint32_t;
    static constexpr MeshId InvalidMesh = 0;
    // Creates an immutable indexed triangle mesh. Renderer owns it until Shutdown.
    MeshId CreateMesh(const Vertex3D* vertices, int vertexCount,
                      const uint32_t* indices, int indexCount);
    // Optional directional shadow pass. Render casters with DrawMesh() between
    // BeginShadowPass/EndShadowPass, then render the normal scene with Begin3D
    // (set params.shadowsEnabled=true and params.lightViewProj to the same matrix).
    bool BeginShadowPass(const Mat4& lightViewProj, int resolution = 2048);
    void EndShadowPass();
    bool HasShadowMap() const { return m_shadowSrv != nullptr; }
    // Starts a 3D pass: clears depth and binds the 3D shaders/raster state.
    // Flushes any pending 2D geometry first. Call End3D() before drawing 2D again.
    void Begin3D(const Render3DParams& params);
    // Draws a mesh with a world transform and multiplicative tint.
    void DrawMesh(MeshId mesh, const Mat4& world,
                  const Color& tint = Color{ 1.0f, 1.0f, 1.0f, 1.0f });
    void DrawMesh(MeshId mesh, const Mat4& world, const Color& tint,
                  const MaterialParams& material);
    // Instanced draw: one GPU draw call for many instances of the same mesh.
    // Each instance has its own world transform and tint; works in both the
    // shadow pass and the main 3D pass. Large batches are split automatically.
    void DrawMeshInstanced(MeshId mesh, const Mat4* worlds, const Color* tints, int count,
                           const MaterialParams& material = MaterialParams{});
    void End3D();

    const RenderStats& Stats() const { return m_stats; }

    // --- Post-processing ---
    void SetPostProcess(const PostProcessParams& params);
    const PostProcessParams& PostProcess() const { return m_post; }
    void SetPostProcessPreset(PostProcessPreset preset);
    PostProcessPreset GetPostProcessPreset() const { return m_postPreset; }
    int ActualMSAASamples() const { return m_msaaSamples; }
    bool IsTaaActive() const { return m_taaActive; }
    bool IsSsaoActive() const { return m_ssaoActive; }
    void ResetTemporalHistory() {
        m_taaHistoryValid = false;
        m_taaFrameIndex = 0;
    }
    bool IsPostProcessActive() const {
        return m_post.enabled && m_sceneRtv && m_sceneSrv && m_postVS &&
               m_postPSBright && m_postPSBlur && m_postPSComposite &&
               m_postConstants && m_bloomRtv[0] && m_bloomSrv[0];
    }

    // --- Textures / text ---
    using TextureId = uint32_t;
    static constexpr TextureId InvalidTexture = 0;
    // RGBA8 pixels. The renderer owns the texture until Shutdown.
    TextureId CreateTexture(const void* rgba, int width, int height);
    void UpdateTexture(TextureId id, const void* rgba, int x, int y, int w, int h);
    void DrawTexturedRect(float x, float y, float w, float h,
                          float u0, float v0, float u1, float v1,
                          const Color& tint, TextureId texture);
    // Batched quads: 8 floats per quad (x, y, w, h, u0, v0, u1, v1).
    void DrawTexturedRects(const float* rectsUV, int count,
                           const Color& tint, TextureId texture);

    // --- Scissor clipping (pixel coordinates, top-left origin) ---
    void PushClipRect(float x, float y, float w, float h);
    void PopClipRect();

    int Width() const { return m_width; }
    int Height() const { return m_height; }
    bool IsReady() const { return m_device != nullptr; }

    // --- Low-latency presentation (Reflex-style plumbing) ---
    void SetVSync(bool enabled) { m_vsync = enabled; }
    bool IsVSync() const { return m_vsync; }
    // Queued frames allowed by DXGI; 1 = lowest latency (default 2).
    void SetMaximumFrameLatency(unsigned frames);
    unsigned MaximumFrameLatency() const { return m_maxFrameLatency; }
    // Blocks until the swap chain can accept a new frame (waitable object).
    // Falls back to a no-op when the waitable swap chain is unavailable.
    void WaitForFrameLatency();
    bool HasFrameLatencyWaitable() const { return m_frameLatencyWaitable != nullptr; }

    // Optional callbacks bracket the DXGI Present call. The context is owned by
    // the caller and is passed unchanged to both callbacks.
    using PresentCallback = void (*)(void* context);
    void SetPresentCallbacks(PresentCallback beforePresent, PresentCallback afterPresent,
                             void* context) {
        m_beforePresent = beforePresent;
        m_afterPresent = afterPresent;
        m_presentCallbackContext = context;
    }

private:
#ifdef LIGHTFEATHER_RENDERER_TESTING
    friend struct RendererTestAccess;
#endif
    // Defaults for DXGI frame pacing and the dynamic vertex batch (1000 quads).
    static constexpr unsigned kDefaultMaxFrameLatency = 2;
    static constexpr size_t kDefaultMaxVertices = 6000;
    // Instanced 3D meshes: one dynamic instance buffer holds up to this many
    // transforms/tints per GPU draw call.
    static constexpr int kMaxInstancesPerBatch = 512;

    bool CreateDeviceAndSwapChain(HWND hwnd);
    bool CreateRenderTarget();
    bool CreateDepthStencil();
    bool CreateShadersAndLayout();
    bool Create3DResources();
    bool CreateShadowResources(int resolution);
    void ReleaseShadowResources();
    bool CreatePostProcessResources();
    bool CreatePostProcessTargets();
    bool CreatePostDepthTarget(int samples);
    void ReleasePostDepthTargets();
    bool CreateVertexBuffer();
    void ReleaseRenderTarget();
    void ReleaseDepthStencil();
    void ReleasePostProcessTargets();
    void ReleasePostProcessResources();
    bool CreateOffscreenTarget(int width, int height, DXGI_FORMAT format,
                               ComPtr<ID3D11Texture2D>& texture,
                               ComPtr<ID3D11RenderTargetView>& rtv,
                               ComPtr<ID3D11ShaderResourceView>& srv,
                               UINT sampleCount = 1);
    void RenderPostProcess();
    void UpdatePostConstants(const void* data, size_t size);
    void Bind2DPipeline();
    void ApplySceneConstants(const Mat4& world, const Color& tint, const MaterialParams& material);
    bool EnsureVertexDemand(size_t demand);
    Vertex* ReserveVertices(size_t count);
    void SetBatchTexture(TextureId texture);
    void Flush();

    struct Mesh {
        ComPtr<ID3D11Buffer> vertexBuffer;
        ComPtr<ID3D11Buffer> indexBuffer;
        UINT indexCount = 0;
    };

    int m_width = 0;
    int m_height = 0;
    HWND m_hwnd = nullptr;
    bool m_vsync = true;
    bool m_allowTearing = false;
    unsigned m_maxFrameLatency = kDefaultMaxFrameLatency;
    UINT m_swapChainFlags = 0;
    HANDLE m_frameLatencyWaitable = nullptr;
    PresentCallback m_beforePresent = nullptr;
    PresentCallback m_afterPresent = nullptr;
    void* m_presentCallbackContext = nullptr;

    ComPtr<ID3D11Device> m_device;
    ComPtr<ID3D11DeviceContext> m_context;
    ComPtr<IDXGISwapChain> m_swapChain;
    ComPtr<ID3D11RenderTargetView> m_rtv;
    ComPtr<ID3D11Texture2D> m_depthTexture;
    ComPtr<ID3D11DepthStencilView> m_dsv;

    // 2D pipeline
    ComPtr<ID3D11VertexShader> m_vs;
    ComPtr<ID3D11PixelShader> m_ps;
    ComPtr<ID3D11InputLayout> m_layout;
    ComPtr<ID3D11Buffer> m_vertexBuffer;
    ComPtr<ID3D11SamplerState> m_sampler;
    ComPtr<ID3D11BlendState> m_blendState;
    ComPtr<ID3D11RasterizerState> m_rasterState;

    // 3D pipeline
    ComPtr<ID3D11VertexShader> m_vs3D;
    ComPtr<ID3D11VertexShader> m_vs3DInstanced;
    ComPtr<ID3D11PixelShader> m_ps3D;
    ComPtr<ID3D11InputLayout> m_layout3D;
    ComPtr<ID3D11InputLayout> m_layout3DInstanced;
    ComPtr<ID3D11Buffer> m_instanceBuffer;
    ComPtr<ID3D11Buffer> m_sceneConstants;
    ComPtr<ID3D11DepthStencilState> m_depthState3D;
    ComPtr<ID3D11RasterizerState> m_rasterState3D;
    Render3DParams m_scene3D;
    Mat4 m_viewProj3D;
    Mat4 m_postViewProj3D;
    bool m_in3D = false;
    Color m_clearColor = Color{ 0.0f, 0.0f, 0.0f, 1.0f };
    RenderStats m_stats;

    // Directional shadow map
    ComPtr<ID3D11Texture2D> m_shadowTexture;
    ComPtr<ID3D11DepthStencilView> m_shadowDsv;
    ComPtr<ID3D11ShaderResourceView> m_shadowSrv;
    ComPtr<ID3D11SamplerState> m_shadowSampler;
    ComPtr<ID3D11RasterizerState> m_shadowRasterState;
    ComPtr<ID3D11VertexShader> m_shadowVS;
    ComPtr<ID3D11VertexShader> m_shadowVSInstanced;
    ComPtr<ID3D11InputLayout> m_layoutShadowInstanced;
    ComPtr<ID3D11PixelShader> m_shadowPS; // null for depth-only
    ComPtr<ID3D11Buffer> m_shadowConstants;
    int m_shadowMapSize = 0;
    bool m_shadowPassActive = false;
    bool m_shadowReady = false;

    // Post-processing pipeline
    PostProcessParams m_post;
    PostProcessPreset m_postPreset = PostProcessPreset::High;
    bool m_postActive = false;
    int m_bloomWidth = 0;
    int m_bloomHeight = 0;
    DXGI_FORMAT m_sceneFormat = DXGI_FORMAT_R8G8B8A8_UNORM;
    ComPtr<ID3D11Texture2D> m_sceneTexture;
    ComPtr<ID3D11RenderTargetView> m_sceneRtv;
    ComPtr<ID3D11ShaderResourceView> m_sceneSrv;
    ComPtr<ID3D11Texture2D> m_bloomTexture[2];
    ComPtr<ID3D11RenderTargetView> m_bloomRtv[2];
    ComPtr<ID3D11ShaderResourceView> m_bloomSrv[2];
    ComPtr<ID3D11VertexShader> m_postVS;
    ComPtr<ID3D11PixelShader> m_postPSBright;
    ComPtr<ID3D11PixelShader> m_postPSBlur;
    ComPtr<ID3D11PixelShader> m_postPSComposite;
    ComPtr<ID3D11PixelShader> m_postPSSsao;
    ComPtr<ID3D11PixelShader> m_postPSSsaoBlur;
    ComPtr<ID3D11PixelShader> m_postPSTaa;
    ComPtr<ID3D11PixelShader> m_postPSDepthResolve;
    ComPtr<ID3D11Buffer> m_postConstants;

    // Multisampled scene + depth, resolved before SSAO/TAA/post-processing.
    int m_msaaSamples = 1;
    ComPtr<ID3D11Texture2D> m_msaaTexture;
    ComPtr<ID3D11RenderTargetView> m_msaaRtv;
    ComPtr<ID3D11Texture2D> m_msaaDepthTexture;
    ComPtr<ID3D11DepthStencilView> m_msaaDepthDsv;
    ComPtr<ID3D11ShaderResourceView> m_msaaDepthSrv;
    ComPtr<ID3D11Texture2D> m_postDepthTexture;
    ComPtr<ID3D11DepthStencilView> m_postDepthDsv;
    ComPtr<ID3D11ShaderResourceView> m_postDepthSrv;
    ComPtr<ID3D11Texture2D> m_depthResolveTexture;
    ComPtr<ID3D11RenderTargetView> m_depthResolveRtv;
    ComPtr<ID3D11ShaderResourceView> m_depthResolveSrv;

    // Half-resolution SSAO ping-pong targets.
    int m_ssaoWidth = 0;
    int m_ssaoHeight = 0;
    bool m_ssaoActive = false;
    ComPtr<ID3D11Texture2D> m_ssaoTexture[2];
    ComPtr<ID3D11RenderTargetView> m_ssaoRtv[2];
    ComPtr<ID3D11ShaderResourceView> m_ssaoSrv[2];

    // Full-resolution HDR temporal history.
    bool m_taaActive = false;
    bool m_taaHistoryValid = false;
    int m_taaHistoryIndex = 0;
    uint32_t m_taaFrameIndex = 0;
    Mat4 m_prevViewProjTaa{};
    Vec3 m_prevCameraPosTaa{};
    ComPtr<ID3D11Texture2D> m_taaTexture[2];
    ComPtr<ID3D11RenderTargetView> m_taaRtv[2];
    ComPtr<ID3D11ShaderResourceView> m_taaSrv[2];

    std::vector<D3D11_RECT> m_clipStack;
    std::vector<ComPtr<ID3D11Texture2D>> m_textures;
    std::vector<ComPtr<ID3D11ShaderResourceView>> m_textureViews;
    std::vector<Mesh> m_meshes;
    TextureId m_whiteTexture = InvalidTexture;
    TextureId m_batchTexture = InvalidTexture;

    // Store quads contiguously. Capacity may grow between frames; flushing a
    // full batch rewinds m_vertexCount and keeps the same GPU buffer.
    std::vector<Vertex> m_vertices;
    size_t m_vertexCount = 0;
    size_t m_maxVertices = kDefaultMaxVertices;
};

} // namespace lightfeather
