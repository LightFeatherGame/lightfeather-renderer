# lightfeather-renderer
> **Версия 1.10.0** · [CHANGELOG](CHANGELOG.md) · [Лицензия MIT](LICENSE) · [Релизы](https://github.com/LightFeatherGame/lightfeather-renderer/releases)

[![Build](https://github.com/LightFeatherGame/lightfeather-renderer/actions/workflows/build.yml/badge.svg)](https://github.com/LightFeatherGame/lightfeather-renderer/actions/workflows/build.yml)
DirectX 11 renderer library for LightFeather Engine: device/swapchain, embedded HLSL shaders, batched 2D rectangles/textures, indexed 3D meshes and post-processing.

## 2D-only and 3D independence
- 2D-only games use only the batched 2D path (`BeginFrame` / `DrawRect` / `DrawTextured*` / `EndFrame`). 3D shaders, 3D pipeline resources, depth/stencil view and post-process targets are created lazily on the first `Begin3D` (or first `End3D`-dependent use), so a 2D-only game does not allocate or require any 3D resources.
- 3D games must call `Begin3D` before any `DrawMesh`/`DrawMeshInstanced` and `End3D()` to return to the 2D pipeline.

## 2D vertex batching
- The renderer owns one pre-sized CPU vertex buffer and one dynamic GPU vertex buffer. Quads are written by index without per-vertex bounds checks; a full batch rewinds and reuses the same storage, so steady-state frames perform no vertex-vector growth or GPU buffer replacement.
- A single `DrawTexturedRects()` call larger than the current capacity grows both buffers once (at least doubling, rounded to whole quads, bounded by a `UINT` byte-size limit). Subsequent frames reuse that capacity.
- `RenderStats::capacityGrowths` reports post-init buffer replacements and `RenderStats::batchOverflows` reports bounded early flushes. Both reset in `BeginFrame()`.
- `OnResize()` restores the 2D render target/pipeline immediately, so pending batches are not dropped. `Shutdown()` releases reusable-buffer state and resets frame counters.
- The `lightfeather-engine` integration test (`tests/renderer_batch_test.cpp`) validates real DX11 pixels for full batches, growth, reuse, clipping, texture switches, resize and device re-creation.

## 3D meshes
- Per-draw materials: MaterialParams (specular, shininess, emissive) with Blinn-Phong specular/fresnel in the 3D shader.
- Frame stats: Renderer::Stats() returns draw calls, triangles, mesh draws and shadow draws.
- Directional shadow mapping: BeginShadowPass(lightViewProj, resolution) / EndShadowPass() builds a depth map, then Render3DParams (shadowsEnabled, lightViewProj, shadowBias, shadowNormalBias, shadowStrength, shadowMapSize) enables PCF 3x3 shadows in the main pass.
- `Vertex3D` (position, normal, RGBA), `Render3DParams` (view/projection, camera, sun light, ambient, distance fog), `CreateMesh`, `Begin3D`, `DrawMesh`, `DrawMeshInstanced`, `End3D`.
- Instanced draws: `DrawMeshInstanced(mesh, worlds, tints, count, material)` renders many copies of a mesh in one draw call (main + shadow pass).
- Depth buffer `D24_UNORM_S8_UINT`, two-sided lighting (back faces flip normals), alpha blending. `End3D()` restores the 2D pipeline.

## Post-processing
- Enabled by default for the 3D pass: scene renders to an offscreen `R16G16B16A16_FLOAT` target (falls back to `R8G8B8A8_UNORM`), then `End3D()` resolves it to the back buffer before 2D UI is drawn.
- Chain: soft-knee bright pass → half-res separable Gaussian bloom (1–2 passes) → FXAA + bloom composite → exposure + ACES filmic tonemap → saturation/contrast → vignette → film grain → chromatic aberration.
- `SetPostProcessPreset(Off | Low | Medium | High | Cinematic)` or fine-grained `SetPostProcess(PostProcessParams)`; `PostProcess()` / `GetPostProcessPreset()` read the current state.
- Resizing recreates all offscreen targets; post-processing degrades gracefully to direct-to-back-buffer rendering if the device cannot create the targets.

## Textures and text
- `CreateTexture(rgba, w, h)` / `UpdateTexture(id, rgba, x, y, w, h)` / `DrawTexturedRect(..., uv, tint, id)` / `DrawTexturedRects(rectsUV, count, tint, id)` (batch of 8 floats per quad).
- `PushClipRect(x, y, w, h)` / `PopClipRect()` — scissor clipping (intersected with the parent rect, applied per draw after a batch flush).
- One shader samples a texture and multiplies by vertex color; solid rectangles use a 1x1 white texture, so text and shapes share the same batched pipeline (batching flushes when the texture changes).

## Low-latency presentation
- Flip-model swap chain (`DXGI_SWAP_EFFECT_FLIP_DISCARD`) with `DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT`; falls back to the classic discard model if unavailable.
- `SetMaximumFrameLatency(n)` (1 = lowest), `WaitForFrameLatency()` (blocks until the GPU/queue can accept a new frame), `SetVSync(bool)`.
- Optional `SetPresentCallbacks(beforePresent, afterPresent, context)` hooks run immediately around the DXGI `Present` call. They can separate render submission timing from presentation wait time.
- These are the DXGI mechanisms NVIDIA Reflex / AMD Anti-Lag integrate with, so the engine can pace frames before sampling input.

## Constants
- The default limits (`kDefaultMaxFrameLatency`, `kDefaultMaxVertices`) live in `include/lightfeather_renderer.h`; the remaining DX11 constants (feature levels, swap chain buffer count, HLSL entry points/targets, vertex layout offsets, batch stride, wait timeout, frame latency bounds, post-processing buffer layout) are named in the anonymous namespace of the renderer implementation files.
- HLSL shader sources (`kShaderSource`, `kShader3DSource`, `kPostShaderSource`) are kept verbatim; input layout offsets are derived from `Vertex` / `Vertex3D` via `offsetof` so they stay in sync.
