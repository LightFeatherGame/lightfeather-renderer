# Changelog

All notable changes to this project are documented in this file.
Format based on [Keep a Changelog](https://keepachangelog.com/en/1.1.0/),
versioning follows [Semantic Versioning](https://semver.org/spec/v2.0.0.html).

## [1.10.0] - 2026-12-25

### Added
- 2D batch diagnostics in `RenderStats`: `capacityGrowths` and `batchOverflows`.
- Real DX11 device test covering full-batch reuse, one-call capacity growth, pixel correctness, clipping, texture changes, mid-frame resize and device re-creation.

### Changed
- The 2D vertex batcher now writes into pre-sized indexed storage, reuses the same buffer after a flush and grows only for a single batch that exceeds current capacity.
- `DrawTexturedRects` reserves capacity for the complete call before emitting quads, avoiding repeated capacity flushes for large runs.
- `OnResize` restores the bound 2D pipeline after recreating targets, and `Shutdown` clears reusable buffer state and frame counters.

## [1.7.0] - 2026-12-25

### Added
- Optional callbacks around the DXGI `Present` call for accurate frame-phase timing.

## [1.6.0] - 2026-12-25

### Changed
- 3D resources (3D shaders/pipelines, depth/stencil view, post-process targets) are now created lazily on the first `Begin3D` instead of during `Initialize`, so 2D-only games do not need any 3D resources.
- Removed the redundant `ClearRenderTargetView` for the backbuffer when rendering into the scene offscreen target, and the redundant pipeline rebind/state restoration after the shadow pass.

## [1.5.0] - 2026-12-25

### Added
- `DrawMeshInstanced`: draws many instances of one mesh with a single `DrawIndexedInstanced` call, with per-instance world matrix and tint. Supports both the main 3D pass and the shadow pass; batches larger than `kMaxInstancesPerBatch` are split automatically, and the call falls back to individual `DrawMesh` draws if instancing resources are unavailable.

## [1.4.0] - 2026-12-25

### Added
- Per-draw MaterialParams for 3D meshes (specular, shininess, emissive) with Blinn-Phong/specular+fresnel shading.
- Per-frame RenderStats (drawCalls, 	riangles, meshDraws, shadowDraws) exposed via Renderer::Stats().

## [1.3.0] - 2026-12-25

### Added
- Directional shadow mapping for the 3D pass: BeginShadowPass / EndShadowPass, depth shadow map, PCF 3x3 sampling, and shadow parameters in Render3DParams (shadowsEnabled, lightViewProj, bias/strength/normal bias).

## [1.2.0] - 2026-12-25

### Added
- Post-processing pipeline for the 3D pass (`PostProcessParams`, `PostProcessPreset`, `SetPostProcess`, `SetPostProcessPreset`): HDR float16 offscreen scene target with RGBA8 fallback, soft-knee bright pass, separable Gaussian bloom (1–2 iterations), FXAA, exposure + ACES filmic tonemap, saturation/contrast grading, vignette, film grain and chromatic aberration.
- Post-processing resolves in `End3D()` before the 2D pipeline is restored, so HUD/UI text remains crisp and untouched.

## [1.1.0] - 2026-12-25

### Added
- Indexed 3D mesh pipeline (`Vertex3D`, `Render3DParams`, `CreateMesh`, `Begin3D`, `DrawMesh`, `End3D`) with depth buffer, directional + hemisphere ambient lighting, distance fog and two-sided normals.

## [1.0.0] - 2026-12-24

### Added
- DirectX 11 renderer: device and swap chain, embedded HLSL shaders, batched colored rectangles, textures and batched textured quads (`DrawTexturedRects`).
- Scissor clipping (`PushClipRect`/`PopClipRect`) and straight alpha blending for text and translucent overlays.
- Low-latency presentation: flip-model waitable swap chain, `SetMaximumFrameLatency`, `WaitForFrameLatency`, VSync toggle.
