# Graphics Knowledge Bank -> Godot Fork TODO

Baseline: **Godot 4.9.0-dev** (`b729a56c899680fdc5093270d727c5c8f31479a9`)

This checklist tracks changes from the `academic-graphics-bank` audit that require **engine C++ modifications** (plus a reference list of features better kept as **standalone plugins/shaders**). Items are ordered roughly from smallest blast radius to largest architectural overhaul.

> **Compatibility note:** Every `CompositorEffect` item assumes **Forward+**. Mobile (`render_forward_mobile.cpp:923-929`) skips `POST_OPAQUE` and `POST_SKY`, and Compatibility (`drivers/gles3/`) has no `RenderingDevice` or `CompositorEffect`.

---

## Phase 0 — Core Bug Fixes & Quick Wins (Low Blast Radius)

- [ ] **Fix built-in FXAA placement & subpixel constant** (`morphological-and-temporal-aa`)
  - `servers/rendering/renderer_rd/shaders/effects/tonemap.glsl:542-545,873-875`
  - Problem: FXAA 3.11 currently runs **pre-tonemap in linear HDR** with hardcoded `SUBPIXEL_QUALITY = 0.75` (active conflict: `hdr-pre-tonemap-fxaa`).
  - Goal: Move FXAA after tonemapping/perceptual mapping and expose or tune subpixel quality.
- [ ] **Complete Mobile `CompositorEffect` callback parity**
  - `servers/rendering/renderer_rd/forward_mobile/render_forward_mobile.cpp:923-929,1189,1370,1422`
  - Problem: Queries `_has_compositor_effect(POST_OPAQUE)` but never executes `POST_OPAQUE` or `POST_SKY`.
- [ ] **Upgrade specular AA roughness limiter** (`specular-aa`, `pbr-filtering`)
  - `servers/rendering/renderer_rd/shaders/effects/roughness_limiter.glsl:28-69`
  - Currently uses `acos(max(0, r)) / HALF_PI` (threshold `0.4`).
  - Goal: Replace/optionally add Kaplanyan/Tokuyoshi Eq. 4/5 NDF variance filtering.
- [ ] **Improve built-in clearcoat energy conservation** (`automotive-car-paint`)
  - `servers/rendering/renderer_rd/shaders/scene_forward_lights_inc.glsl:206-218`
  - Currently uses vertex normal + `V_Kelemen` + single-pass `cc_attenuation = 1.0 - Fr` (no exit `(1 - F_o)` or Beer-Lambert absorption `T`).
- [ ] **Add missing post-processing features to `tonemap.glsl` & enums** (`post-processing-and-color`, `morphological-and-temporal-aa`)
  - `servers/rendering/rendering_server_enums.h:685-691`, `servers/rendering/renderer_rd/shaders/effects/tonemap.glsl:93-262,843-953`
  - [ ] Additional tonemappers (e.g., Khronos PBR Neutral, GT/Uchimura)
  - [ ] Replace Gaussian glow (`renderer_scene_render_rd.cpp:602-670`) with Karis dual-filter bloom
  - [ ] TPDF dither option (currently Iestyn RGB dither at `:843-851`)
  - [ ] Motion blur pass (currently absent in `servers/rendering/`)
  - [ ] Optional SMAA `S2x` / `4x` and responsive AA stencil mask (`effects/smaa.h:47-55`)
  - [ ] Optional 5-ref auto-exposure / `ICtCp` grading

---

## Phase 1 — Moderate Engine Enhancements (Forward+ / Storage / Importers)

- [ ] **Compact `DecalData` struct** (`clustered-decals-and-autodiff`)
  - `servers/rendering/renderer_rd/shaders/decal_data_inc.glsl:1-17`
  - Shrink from **240 B** toward cache-line **64 B** packed quaternion representation.
- [ ] **Upgrade `ClusterBuilderRD` culling** (`clustered-forward-plus`)
  - `servers/rendering/renderer_rd/cluster_builder_rd.h:39-120`, `shaders/cluster_store.glsl:60-105`
  - [ ] Drobot Z-binning
  - [ ] Sparse occupied-cluster compaction
  - [ ] 54-bin normal-cone culling
- [ ] **GPU Two-Pass Hi-Z occlusion culling for core scene draws** (`occlusion-culling`)
  - Currently uses CPU Embree 4 (`renderer_scene_occlusion_cull.h:40-45`); existing Hi-Z pyramid (`effects/ss_effects.h:38`) is SSR-only.
  - Add 5-phase draw ordering (alpha-tested foliage first in basepass / 4-tier basepass sort).
- [ ] **Core transparency & decal options** (`transparency-and-foliage`, `frame-optimization-methodology`)
  - `servers/rendering/renderer_rd/forward_clustered/render_forward_clustered.cpp`
  - Optional core OIT pass (WBOIT / MBOIT / PPLL) and/or D-Buffer decals.
- [ ] **Lightmap baking & GI decode upgrades** (`baked-lighting`, `global-illumination`, `cryengine-vendor-agnostic-rt`)
  - `modules/lightmapper_rd/lightmapper_rd.cpp:419,872,911-950,1182-1194,1378-1396`
  - `servers/rendering/renderer_rd/shaders/scene_forward_gi_inc.glsl`
  - [ ] Built-in `BC6H` lightmap export (preserve `>= 4 px` UV2 gutters)
  - [ ] Optional HL2 RNM / Ambient Dice directional GI encoding & decode
  - [ ] Hook/API to share or extend internal `VoxelGI` octree (`environment/gi.h:158-240`)
  - [ ] Clean hook to replace core diffuse/specular GI terms without double-lighting
- [ ] **Working color space upgrade** (`pbr-filtering`)
  - Support BT.2020 / ACEScg working primaries beyond current sRGB / Rec.709 pipeline (`tonemap.glsl`).
- [ ] **Separate diffuse-only SSSS RT / stencil-tagged skin target** (`character-shading-and-perceptual-realism`)
  - `servers/rendering/renderer_rd/shaders/effects/subsurface_scattering.glsl:9-80`, `render_forward_clustered.cpp:60-88,175-258`
- [ ] **Core upscaling / checkerboard hooks** (`upsampling-and-reconstruction`)
  - `spatial_upscaler.h`: add 2x2 Q-buffer checkerboard rendering and cleaner third-party upscaler replacement.
- [ ] **Kulla-Conty reciprocal `f_ms` lobe option** (`multiple-scattering-microfacet`)
  - `shaders/scene_forward_lights_inc.glsl:286`, `integrate_dfg.glsl:97-101`

---

## Phase 2 — Frame Graph, GPU Drivers & Frame Pacing

- [ ] **Vulkan Synchronization2 (`vkCmdPipelineBarrier2`) & split barriers** (`frame-graph-and-gpu-sync`, `shader-occupancy-and-sync`)
  - `drivers/vulkan/rendering_device_driver_vulkan.cpp:937,3104,3114`
  - Migrate from legacy `vkCmdPipelineBarrier` to `vkCmdPipelineBarrier2` and add `BEGIN_ONLY`/`END_ONLY` split barrier support.
- [ ] **Expose & extend `RenderingDeviceGraph`** (`frame-graph-and-gpu-sync`)
  - `servers/rendering/rendering_device.h:1764`, `servers/rendering/rendering_device_graph.h:49,183,898-949`
  - Expose controlled read/pass hooks to ClassDB/GDExtension.
  - Add multi-queue `(2+2)` sub-poset `First`/`Last[Q]` + `CrossQueueDeps` async compute aliasing (do **not** reuse single `[first, last]` intervals).
- [ ] **Fast PSO library & compilation pipeline** (`frame-pacing-and-pso`)
  - Add `VK_EXT_graphics_pipeline_library` (Vulkan) and `ID3D12PipelineLibrary` (D3D12).
- [ ] **Vulkan `VK_EXT_device_generated_commands` (DGC)** (`cpu-submission-and-frame-telemetry`)
  - Match D3D12 `ExecuteIndirect` parity (`drivers/d3d12/rendering_device_driver_d3d12.cpp:5125-5174`).
- [ ] **Public SM 6.6 `ResourceDescriptorHeap` bindless API** (`frame-pacing-and-pso`)
  - Currently internal for spirv2dxil BDA (`rendering_device_driver_d3d12.cpp:1095`).
- [ ] **Low-latency swapchain & pre-VSync JIT submit offset** (`frame-pacing-and-pso`, `shader-occupancy-and-sync`)
  - Support `DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT` and configurable submit offset.
- [ ] **DX12 hardware `SamplerFeedback` / SVT / NTBC** (`memory-and-textures`, `froxels-lod-vt-and-gpu-arch`, `open-world-racing-pipelines`)
  - Add `MinMip` / `MipRegionUsed` feedback and engine-level streaming virtual texturing ring buffers.
- [ ] **VR Forward+ extensions** (`vr-forward-plus-source2`)
  - `modules/openxr/openxr_interface.cpp:973-985,1716-1718`
  - Checkerboard Radial Density Masking (RDM), VRSAA (`4x SSAA + 2x2 Tier 2 VRS`), autonomous pose-resubmit render thread.

---

## Phase 3 — Major Renderer Architecture Overhauls

- [ ] **Automatic Scene-Graph BLAS/TLAS & Material Table Sync** (`hybrid-ray-tracing`, `restir-and-radiance-caches`, `wavefront-gpu-path-tracing`)
  - `servers/rendering/rendering_device.cpp:9398-9459` already binds low-level RT APIs, but `renderer_rd/` does not populate BLAS/TLAS automatically (`effects/fsr2.cpp:522` sets `raytracingSupported = false`).
  - Needed before production Lumen-style Surface Cache, ReSTIR GI, SHaRC, or HWRT shadows/reflections can replace core passes.
- [ ] **Mesh & Task Shader Support across Vulkan / D3D12 / Metal** (`virtualized-geometry`, `virtual-shadow-maps`)
  - Currently only debug stage-name bit checks exist (`drivers/vulkan/rendering_device_driver_vulkan.cpp:488-491`).
- [ ] **Virtual Shadow Maps (VSM) & MSM / LiSPSM / SDSM** (`virtual-shadow-maps`, `shadow-mapping`)
  - Replace/augment hardcoded atlas in `LightStorage` (`rendering_server_default.h:560-565,797-799`, `light_storage.cpp:822-851,1213-1261`).
  - Add sparse VPT/PPT page table, HPB culling, `atomicMin` pool, and core shader sampling path.
- [ ] **Virtualized Geometry (Cluster-DAG / Visibility Buffer)** (`virtualized-geometry`)
  - Requires mesh/task shaders or compute software rasterizer + 32–64 bpp visibility buffer + barycentric compute shade.
- [ ] **Extensible `RenderingMethod` / Deferred+ / `deferred-msaa` / Fox Engine Compact Deferred** (`deferred-msaa`, `compact-deferred-fox-engine`, `renderer-architecture-tradeoffs`)
  - `servers/rendering/rendering_method.h:49`, `servers/rendering/renderer_compositor.h:52`
  - Unblock custom MRT layouts (`render_forward_clustered.cpp:60-88,175-258`) for:
    - Edge-classified two-pass pixel/sample-frequency deferred MSAA lighting
    - 96 bpp albedo-omitted G-buffer + Material-ID LUT + dual HDR diff/spec
    - Explicit per-material BRDF G-buffer IDs / Realis 13-MRT
    - Deferred stencil-bounded `R8_UNORM` shadow masks

---

## Keep Out of Engine Fork (Build as Plugins / Addons / GDExtension)

These do **not** require modifying Godot C++ source:

- **Shader / GDScript / C# Addons:**
  - Automotive car paint (Beer-Lambert, Belcour 2/3-lobe, orange peel, flakes/glints)
  - Dual-lobe skin, Chiang `R/TT/TRT/TRRT+` hair BCSDF, Snell corneal eye
  - KSK diffuse, Charlie sheen, Ashikhmin velvet, thin-film iridescence (`<= 1 um`), exact Fresnel/TIR/BTDF
  - Slope-space `(x/z, y/z, 1)` detail normal blending, wet-surface porosity/puddles/ripples/streaks
  - Analytic solar disk, `SHADER_SKY` volumetric clouds, `SHADER_FOG` volumes
  - Tight cutouts, ordered-dither LODs, oblique near-plane / frustum-extraction math
  - Offline coverage-preserving alpha-mip & Texture Sets import plugins
  - Closed-loop DRS hysteresis controller (`Viewport.scaling_3d_scale`), VR 3-rule adaptive quality ladder (1.4x cap)
  - Amortized 1–2 face/frame cubemap scheduling, geometry clipmaps, analytical headlight cones
- **GDExtension + `CompositorEffect` / `RenderingDevice` (Forward+):**
  - Hillaire (2020) atmosphere LUT compute pipeline (`POST_SKY` / `PRE_TRANSPARENT`)
  - Custom GTAO, custom post-tonemap FXAA, compute SMAA T2x, tile motion blur, Karis dual-filter bloom, standalone CAS/RCAS, post-AA CA, TPDF dither
  - Standalone stochastic GGX SSSR + PCC override
  - Standalone WBOIT / half-res bilateral VFX, custom 64 B clustered decals, Onesweep radix sort
  - Standalone TVB 2.0 compute rasterizer / 2-pass HZB prototype (note: Metal lacks 64-bit LDS atomics)
  - Standalone 3D DDA / SVO / SVDAG / BVH8 SWRT, 2D/screen-space Radiance Cascades
  - Standalone HWRT/wavefront GPU path tracer, Guo 2018 random-walk BSDF, Heitz/Dupuy VNDF, hero-wavelength spectral (`C=4`), experimental ReSTIR GI / SHaRC / ReGIR / ray cones

---

## Mandatory Conflict Guardrails

Do **not** combine these pairs when implementing or enabling plugins:

- `morphological-and-temporal-aa` vs `hdr-pre-tonemap-fxaa` (live in current `tonemap.glsl:873-875`)
- `morphological-and-temporal-aa` vs `unbounded-history-taa` (do not stack SMAA T2x over EMA TAA)
- `upsampling-and-reconstruction` vs `stacked-sharpening-passes` (do not stack custom CAS/RCAS on top of FSR 1/2 RCAS)
- `post-processing-and-color` vs `pre-aa-chromatic-aberration` (run CA post-AA only)
- `stochastic-dither-alpha` vs `native-edge-sharpness-zero-taa`
- `zero-taa-pipeline` vs `undersampled-stochastic-ssr`
- `ign-volumetric-fog-jitter` vs `conservative-aa-pipeline`
- `ao-on-direct-lighting` vs `physically-based-lighting`
- `restir-gi-spatial-reuse` vs `mirror-specular-lobes` (`roughness < 0.1`)
- `raw-rgb-denoiser-blur` vs `svgf-denoiser`
- `hwrt-kitbashed-overlapping-meshes` vs `swrt-global-sdf`
- `dxr-lrs-per-instance-cpu` vs `large-dynamic-scene-sbt`
- `fixed-world-space-ray-epsilon` vs `wavefront-gpu-path-tracing` (use integer-ULP `offset_ray`)
- `naive-bilinear-rc-thin-occluders` vs `radiance-cascades-gi`
- `hardware-msaa` vs `fat-deferred-gbuffer`
- `single-interval-lifespan` vs `multi-queue-frame-graph`
- `shader-occupancy-and-sync` vs `legacy-common-state-barriers`
- `tvb2-lds-64bit-atomics` vs `apple-metal-tbdr`
- `vr-2.0x-8x-msaa-stereo` vs `4gb-vram-budget`
