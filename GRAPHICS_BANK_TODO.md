# Graphics Knowledge Bank -> Godot Fork TODO

- **Baseline:** Godot **4.9.0-dev** (`b729a56c899680fdc5093270d727c5c8f31479a9`)
- **Branch:** `custom` (`apicalshark/godot`)
- **Scope:** Engineering roadmap mapping the 52 `academic-graphics-bank` topics across `shading`, `lighting`, `visibility`, `post-process`, and `pipeline` into concrete Godot C++ engine modifications vs. standalone plugins/addons/GDExtensions.

> **Renderer Compatibility Matrix**
> | Feature Surface | Forward+ | Mobile | Compatibility (GLES3) |
> | :--- | :---: | :---: | :---: |
> | `CompositorEffect` hooks | All 5 (`PRE_OPAQUE`, `POST_OPAQUE`, `POST_SKY`, `PRE_TRANSPARENT`, `POST_TRANSPARENT`) | All 5 (PR #28; opt-in `warn_on_mobile_subpass_break` for `POST_OPAQUE`/`POST_SKY`) | None |
> | `RenderingDevice` (compute / indirect / 4.9 HW RT APIs) | Yes | Yes | None |
> | `SSAO` / `SSIL` / `SSR` / `SSS` | Yes | No (`render_forward_mobile.cpp:906`) | No |
> | Reverse-Z | Yes | Yes | No |
> | `DecalData` 64 B + atlas-rect SSBO | Yes (RD, PR #34) | Yes (RD, PR #34) | No (legacy path) |
> | GPU Hi-Z two-pass culling | Yes (opt-in, default off; PR #36) | No | No |
> | `BC6H` / HL2 RNM / Ambient Dice lightmaps | Yes (bake RD `lightmapper_rd`; PR #37, #44) | Decode RNM & Ambient Dice | Decode RNM & Ambient Dice |

---

## Execution Dependency Graph

```mermaid
flowchart LR
  P0A["Phase 0: FXAA / Clearcoat / Roughness Limiter"] --> P0B["Phase 0: tonemap.glsl & Post-Process"]
  P0C["Phase 0: Mobile CompositorEffect Parity"] --> P1A["Phase 1: Forward+ Extensions"]
  P1B["Phase 1: ClusterBuilderRD + Hi-Z Culling"] --> P3B["Phase 3: VSM & Virtualized Geometry"]
  P2A["Phase 2: Vulkan Sync2 & Split Barriers"] --> P2B["Phase 2: RenderingDeviceGraph Multi-Queue"]
  P2C["Phase 2: GPL / DGC / Bindless / Waitable Swapchain"] --> P3C["Phase 3: Auto BLAS/TLAS Scene Sync"]
  P3A["Phase 3: Mesh / Task Shaders"] --> P3B
  P3D["Phase 3: Extensible RenderingMethod & MRTs"] --> P3E["Phase 3: Deferred MSAA / Fox 96bpp / VisBuffer"]
```

---

## Phase 0 — Core Bug Fixes & Quick Wins (Low Blast Radius)

### 0.1 Fix built-in FXAA placement & subpixel constant — Done (PR #27, #1)
- **Priority:** P0 | **Effort:** S | **Risk:** Low | **Depends on:** —
- **Knowledge bank:** `atlas/post-process/morphological-and-temporal-aa.md`, `vault/derivations/post_process_aa.md#L9-L17`
- **Status:** Merged via PR #27 (`6ed015b1`), closes #1. Moved FXAA 3.11 to a dedicated shared post-tonemap sRGB pass (`servers/rendering/renderer_rd/shaders/effects/fxaa.glsl`) with `rendering/anti_aliasing/quality/fxaa_subpixel_quality` (default `0.35`).
- **Tasks:**
  - [x] Move the `do_fxaa` call after tone mapping / perceptual sRGB-like luminance mapping in `tonemap.glsl`.
  - [x] Replace hardcoded `SUBPIXEL_QUALITY = 0.75` with a push-constant / environment parameter (default conservative value, e.g., `0.25–0.50` when sharpness matters).
  - [x] Ensure FXAA runs strictly **before** any post-AA chromatic aberration or film grain.
- **Verification:**
  - High-contrast HDR edges (`> 1.0` linear luminance) smooth properly without ringing/broken edge detection.
  - Subpixel texture sharpness test chart shows reduced smear compared to `0.75`.

### 0.2 Complete Mobile `CompositorEffect` callback parity — Done (PR #28, #2)
- **Priority:** P0 | **Effort:** S | **Risk:** Low | **Depends on:** —
- **Status:** Merged via PR #28 (`816ac2b5`), closes #2. Wired `POST_OPAQUE` and `POST_SKY` callbacks in `render_forward_mobile.cpp` with on-demand draw-list splitting and opt-in `rendering/rendering_device/warn_on_mobile_subpass_break`.
- **Tasks:**
  - [x] Wire `POST_OPAQUE` and `POST_SKY` callbacks in `render_forward_mobile.cpp` (or document/gate TBDR subpass breaks explicitly if splitting a subpass is undesirable).
  - [x] Add an opt-in flag warning users when a `CompositorEffect` forces a TBDR subpass resolve/store.
- **Verification:**
  - Verify a test `CompositorEffect` executes all 5 callbacks on Mobile without validation errors or broken depth/color resolves.

### 0.3 Upgrade specular AA roughness limiter — Done (PR #30, #3)
- **Priority:** P1 | **Effort:** S–M | **Risk:** Low | **Depends on:** —
- **Knowledge bank:** `atlas/shading/specular-aa.md`, `atlas/shading/pbr-filtering.md`, `vault/derivations/pbr_perceptual_response.md#L66-L73`, `vault/derivations/toksvig-kaplanyan-specular-aa.md#L24-L32`
- **Status:** Merged via PR #30 (`4bc7d636`), closes #3. Removed legacy `effects/roughness_limiter.{h,cpp,glsl}` and implemented inline Tokuyoshi & Kaplanyan (2019) squared linear GGX roughness (`alpha^2`) NDF filtering in Forward+ and Mobile (including vertex-normal `geo_normal` clearcoat filtering), `rendering/anti_aliasing/screen_space_roughness_limiter/mode` (Conservative Eq. 4 `2 * sigma^2` vs. Less Conservative Eq. 5 `1 * sigma^2`), per-material overrides (`disable_specular_aa`, `specular_aa_override`, `specular_aa_variance`, `specular_aa_threshold`, `SPECULAR_AA_VARIANCE`/`SPECULAR_AA_THRESHOLD`/`specular_aa_disabled`), and BC5 Toksvig mipmap baking controls (`roughness/strength`, `roughness/threshold`) in `ResourceImporterTexture` / `Image::generate_mipmap_roughness`. Bank branch `fix/gemini-audit-followup` superseded the old Kaplanyan-2016-attributed screen-space variance-clamping section (`σ²=max(‖∂n/∂x‖²,‖∂n/∂y‖²)`, `k_v`/`k_max` constants, fp16 `α_min=0.045` floor) in favor of Kaplanyan's slope-space filtering (toksvig §3) and the Tokuyoshi (2019) Eq. 4/5 form (pbr §2.3); PR #30 implements the Tokuyoshi form and does not depend on the dropped `0.045` floor (no such constant in the specular-AA shaders).
- **Tasks:**
  - [x] Add a variance-driven additive clamping mode (screen-space normal derivatives using unit-disk projection, avoiding `1/h_z^3` grazing divergence).
  - [x] Add an editor import option to pre-bake normal-map variance into roughness mipmaps for static BC5 assets (BC5 destroys `||n_bar|| < 1`).
  - [x] Expose shader toggle / threshold via ProjectSettings or material flag.
- **Verification:**
  - Check flat grazing-angle dielectric/conductor Fresnel response (no global roughness flattening).
  - Check distant high-frequency normal-mapped surfaces for reduced specular shimmer in motion.

### 0.4 Improve built-in clearcoat energy conservation — Done (PR #29, PR #32, #4)
- **Priority:** P1 | **Effort:** S | **Risk:** Low | **Depends on:** —
- **Knowledge bank:** `atlas/shading/automotive-car-paint.md`, `vault/derivations/automotive_and_car_paint_brdf.md#L31-L45`
- **Status:** Merged via PR #29 (`ccac5edb`, exit Fresnel `(1 - F_o)` attenuation across Forward+, Mobile, and GLES3 direct/area/IBL paths) and PR #32 (`5343d9c2`, optional Beer–Lambert `CLEARCOAT_TINT` / `CLEARCOAT_THICKNESS` absorption with `clearcoat` weight masking and `MaterialKey::clearcoat_absorption` gating), closes #4.
- **Tasks:**
  - [x] Add exit-interface attenuation `(1 - F_o)` and optional Beer-Lambert tint/thickness absorption term to clearcoat lighting.
  - [x] Guard against naive additive `f_coat + f_base` exceeding `1.0` albedo at grazing angles.
- **Verification:**
  - White-furnace test at grazing angles remains energy-conserving (`<= 1.0`).

### 0.5 Upgrade `tonemap.glsl` & core post-processing pipeline — Done (PR #31, #5)
- **Priority:** P1 | **Effort:** M | **Risk:** Low–Medium | **Depends on:** 0.1
- **Knowledge bank:** `atlas/post-process/post-processing-and-color.md`, `atlas/post-process/morphological-and-temporal-aa.md`, `vault/derivations/post_processing_and_color.md#L30-L71`, `vault/derivations/gt_hdr_pipeline.md#L5-L9`
- **Status:** Merged via PR #31 (`e3b32573`), closes #5. Added `TONE_MAPPER_KHRONOS_PBR_NEUTRAL` and `TONE_MAPPER_GT_UCHIMURA`, 6-mip normalized Karis dual-filter bloom (`karis_bloom.glsl`), TPDF dithering (`tpdf_dither_inc.glsl`), three-pass McGuire (2012) tile-based motion blur (`motion_blur.cpp`, `motion_blur_{tile_max,neighbor_max,gather}.glsl` with shutter bias), `VIEWPORT_SCREEN_SPACE_AA_SMAA_S2X` / `SMAA_4X` (2-frame diagonal jitter, finite 2-frame velocity-weighted resolve, YCoCg 3×3 clamp, responsive AA mask, TAA mutual-exclusion guardrail, XR fallback), 5-reference photometric auto-exposure, `ICtCp` highlight display mapping (`tonemap_shared_inc.glsl`), and strictly post-AA chromatic aberration (`chromatic_aberration.glsl`).
- **Tasks:**
  - [x] Add `KHRONOS_PBR_NEUTRAL` and `GT_UCHIMURA` to `Environment::ToneMapper` enum and `tonemap.glsl`.
  - [x] Add normalized Karis dual-filter bloom option replacing/augmenting Gaussian glow (avoid `raw-additive-bloom`).
  - [x] Add TPDF (triangular PDF) dithering option alongside Iestyn RGB dither.
  - [x] Add optional tile-based motion blur pass (`McGuire2012` velocity dilation).
  - [x] Extend SMAA with optional `S2x` / `4x`, synchronized UV jitter, and responsive AA stencil mask (avoid stacking with unbounded EMA TAA).
  - [x] Add optional 5-ref auto-exposure / `ICtCp` grading path.
- **Verification:**
  - Confirm 8-bit/10-bit gradient ramps show reduced banding with TPDF dither.
  - Confirm bloom preserves highlight contrast without washing dark regions.
  - Confirm CA (if enabled) runs strictly post-AA.

### 0.6 Add multiscattering diffuse BRDF modes (`CHAN`, `HAMMON`, `EON`) — Done (PR #33, #26)
- **Priority:** P1 | **Effort:** S–M | **Risk:** Low | **Depends on:** —
- **Knowledge bank:** `atlas/shading/pbr-filtering.md`, `vault/derivations/pbr_perceptual_response.md#L143-L171`
- **Status:** Merged via PR #33 (`05c79ff5`), closes #26. Added `DIFFUSE_CHAN` (`diffuse_chan`), `DIFFUSE_HAMMON` (`diffuse_hammon`), and `DIFFUSE_EON` (`diffuse_eon`) to `BaseMaterial3D::DiffuseMode`, `render_mode_defines` (Forward+, Mobile, and GLES3), `scene_forward_lights_inc.glsl`, and `drivers/gles3/shaders/scene.glsl` (with `SHADING_MODE_PER_VERTEX` fallback to `DIFFUSE_LAMBERT` and divide-by-zero/non-negativity guards across `D_GGX`/`V_GGX_anisotropic` and `LIGHT_BACKLIGHT_USED`). Hammon (2017) fast Smith–GGX visibility (`V_GGX`) was already present.
- **Tasks:**
  - [x] Add `DIFFUSE_CHAN` (`diffuse_chan`), `DIFFUSE_HAMMON` (`diffuse_hammon`), and `DIFFUSE_EON` (`diffuse_eon`) to `BaseMaterial3D::DiffuseMode`, `render_mode_defines` (Forward+ and Mobile), and `scene_forward_lights_inc.glsl`.
  - [x] Implement Chan (2018) multiscattering diffuse + grazing retroreflective bump `f_b` (UE5 Substrate opaque slab baseline).
  - [x] Implement Hammon (2017) GGX+Smith diffuse matched to the primary specular microsurface.
  - [x] Implement EON (2025) Fujii Oren–Nayar + analytical multiple-scattering compensation `f_ms` using directional albedos `E_F` / `E_F_avg`.
- **Verification:**
  - White-furnace test across roughness `0.0–1.0` confirms energy conservation (`<= 1.0`, no high-roughness darkening for EON/Chan).
  - Compare grazing retroreflection against Burley/Lambert on rough dielectric swatches.

---

## Phase 1 — Moderate Engine Enhancements (Forward+ / Storage / Importers)

### 1.1 Compact `DecalData` struct (240 B -> 64 B) — Done (PR #34, `0f7043e6`; #41 fixed; follow-up #45 for benchmarks)
- **Priority:** P2 | **Effort:** M | **Risk:** Medium | **Depends on:** —
- **Knowledge bank:** `atlas/pipeline/clustered-decals-and-autodiff.md`, `vault/algorithms/clustered_forward_decals.md#L3-L19`
- **Status:** Merged via PR #34 (`0f7043e6`) and fixed for #41. `static_assert(sizeof(DecalData) == 64)` (`texture_storage.h:394`); Gram-Schmidt QR transform packing (`TextureStorage::pack_decal_transform` in `texture_storage.cpp`, 48-bit smallest-three quaternion + explicit `neg_det` reflection bit + 3 fp16 dimensionless shear ratios + `inv_ext` + unorm8 `normal_fade`/`albedo_mix` + fp16 `emission_energy`), atlas-rect SSBO (binding 21, `scene_forward_clustered_inc.glsl:329`) replacing per-decal UV rects. Wired in Forward+ and Mobile RD shaders (`EXPLICIT_FP16` verified); GLES3 keeps the legacy path. Regression tests added in `tests/servers/rendering/test_decal_data.cpp`.
- **Tasks:**
  - [x] Pack orientation into a quaternion, compress extents/UV rect/modulation/fade into a 64 B struct (CPU packing in `texture_storage.cpp`, unpack in `decal_data_inc.glsl` / scene shaders).
  - [x] **Blocker (audit, #41): fix mirrored-decal regression.** Explicit `neg_det` reflection sign bit decoupled from `inv_ext_y` sign; consistent QR reconstruction verified for 1-axis flips, 3-axis flips, negative extents, UVs, upper/lower fade, `decal_up`, and normal-map transforms.
  - [x] **Important (audit, #41): shear & tiny extents.** Full affine/shear support restored within the 64 B budget via QR decomposition (`M = Q * U`, storing 3 dimensionless fp16 shear ratios `shear_xy, shear_xz, shear_yz`); replaced `is_zero_approx(ext.*)` with finiteness checks so tiny valid decals (e.g. `1e-6`) are preserved while singular/non-finite transforms are rejected.
  - [x] **Nit (audit, #41): atlas-rect `0xFFFF` cap warning & coverage.** Extracted `TextureStorage::pack_decal_atlas_rects` (`DECAL_ATLAS_MAX_RECTS = 0xFFFF`), emitting an explicit `WARN_PRINT` with exact overflow counts on cap breach, skipping fully-overflowed decals in `update_decal_buffer`, and covering empty/normal/exact-cap/overflow cases in `tests/servers/rendering/test_decal_data.cpp`.
  - [ ] Measure clustered decal bandwidth before/after with 256+ overlapping decals (tracked in #45).
- **Verification:**
  - `sizeof(DecalData) == 64` (CPU `static_assert` + `test_decal_data.cpp`) and Forward+/Mobile (`EXPLICIT_FP16`) SPIR-V shader compilation verified.
  - Parity against `Transform3D::affine_inverse()` verified in `tests/servers/rendering/test_decal_data.cpp` for mirrored (1-axis/3-axis/`det < 0`), sheared (`det > 0` and `det < 0`), tiny-extent decals, and `0xFFFF` atlas-rect cap/overflow warning behavior, plus runtime Vulkan (`llvmpipe`) rendered scene verification.

### 1.2 Upgrade `ClusterBuilderRD` culling — Done (PR #35, `a0394bbf`; #42 resolved; benchmark tracked in #45)
- **Priority:** P1 | **Effort:** M–L | **Risk:** Medium | **Depends on:** —
- **Knowledge bank:** `atlas/visibility/clustered-forward-plus.md`, `vault/algorithms/clustered_forward_plus.md#L62-L66`
- **Status:** Merged via PR #35 (`a0394bbf`) and follow-up #42. Culling moved to compute mark → compact → indirect-cull (`cluster_builder_rd.cpp`, `cluster_mark.glsl` / `cluster_compact.glsl` / `cluster_cull.glsl` / `cluster_math_inc.glsl`; legacy `cluster_render.glsl` / `cluster_store.glsl` deleted): analytic spot cone-vs-AABB/sphere sector test, analytic OBB-vs-AABB (3+3 face axes only — conservative, no edge–edge SAT crosses), 1D Drobot Z-bins (packed min/max light id per type × Z slice), sparse occupied-cluster compaction (`MODE_SPARSE`), and 54-bin normal-cone culling (cone cap 1.55 rad, `cluster_math_inc.glsl:56-185`). Scene-wide gating lifted (#42): decals only disable normal-cone culling per-cluster when a normal-modifying decal overlaps that cluster (`cluster_cull.glsl`), cone-incompatible and vertex-lit opaque materials fall back per-material to the unfiltered `cluster_buffer`, and partial Tier-0 depth prepass (PR #36) coexists with sparse compaction (Tier-0 uses `opaque_cluster_buffer`; Tiers 1–3 bind unfiltered `cluster_buffer`). Transparent (`RENDER_LIST_ALPHA`), volumetric fog, multiview, and reflection probes intentionally retain the unfiltered frustum path. Forward+ only (`ClusterBuilderRD` unused by Mobile).
- **Tasks:**
  - [x] Replace naive spotlight sphere culling with cone-sphere / conservative proxy rasterization (analytic cone-sector vs AABB test).
  - [x] Add Drobot Z-binning to reduce per-pixel light-list iteration (1D bins uploaded in cull state).
  - [x] Add sparse occupied-cluster compaction (skip empty clusters using depth bounds).
  - [x] Add 54-bin normal-cone culling for directional/backface rejection — narrowed from scene-wide to per-cluster (for normal-modifying decals) and per-material (for RIM/toon/SSS/backlight/clearcoat/custom-light and vertex-lit materials) via `ClusterBuilderRD::resolve_filter_decision()` and lazy `RENDER_PASS_UNIFORM_SET` fallback.
  - [x] Resolve PR #35 × PR #36 partial-prepass mutual exclusion — partial Tier-0 depth prepass now runs sparse depth compaction for Tier-0 opaque surfaces while routing non-Tier-0 surfaces (Tiers 1–3) to the unfiltered cluster buffer.
- **Verification:**
  - GPU timestamp delta on light-dense scenes (100+ spot/omni lights) at 1080p/1440p/4K — **not measured** (tracked in #45).
  - Unit tests (`tests/servers/rendering/test_cluster_builder.cpp`) cover exponential/ortho Z-slicing, 10k-sample Monte Carlo normal-cone conservativeness, spot/OBB tests, per-cluster decal normal-modification encoding, `ClusterBuilderRD::resolve_filter_decision()` gating matrix (decals, mixed/all-incompatible materials, partial-prepass tiers, multiview/reflection-probe/fog/alpha), and SPIR-V compilation of all compute shader variants.

### 1.3 GPU Two-Pass Hi-Z occlusion culling & 4-tier basepass ordering — Done with caveats (PR #36, `c789d580`; follow-ups #43, #45; depends on 1.2, satisfied)
- **Priority:** P1 | **Effort:** L | **Risk:** Medium–High | **Depends on:** 1.2
- **Knowledge bank:** `atlas/visibility/occlusion-culling.md`, `atlas/pipeline/frame-optimization-methodology.md`, `vault/algorithms/gpu_optimization_methodology.md#L89-L139`
- **Status:** Merged via PR #36 (`c789d580`). New `hiz_culling_rd.{cpp,h}` + `hiz_downsample.glsl` / `hiz_cull.glsl` (Reverse-Z min-reduction pyramid), two-pass indirect culling (Pass 1 tests last-frame-visible instances against the prior-frame pyramid/VP; Pass 2 rebuilds Hi-Z from Pass 1 depth and retests culled AABBs, `hiz_cull.glsl:152-188`), camera-cut history invalidation (`hiz_culling_rd.cpp:535-591`), and a 4-tier basepass classifier/sorter (near alpha-test → small opaque → far alpha-test → prepassed `EQUAL` Tier 0). **Opt-in, off by default:** `rendering/occlusion_culling/gpu_hiz_culling/enable=false` (`project_settings.cpp:1853`), Forward+ only, opaque list only (transparent/alpha/motion bypass Hi-Z). CPU Embree culling is unchanged when disabled.
- **Tasks:**
  - [x] Build a reusable per-frame Hi-Z pyramid (min-reduced Reverse-Z downsample; Pass 2 rebuilds from Pass 1 depth).
  - [x] Implement Two-Pass GPU Hi-Z culling: Phase 1 (prior-frame VP/AABB) → rebuild Hi-Z → Phase 2 retests culled AABBs and draws newly visible instances via indirect buffers.
  - [x] Reorder basepass into 4 tiers: near alpha-test (depth-write ON) → small opaque → far alpha-test → prepassed `EQUAL` — **conditional**: classification/sort run only under `allow_partial_depth_prepass` (`render_forward_clustered.cpp:2093`); the gate at `:2081` collapses tiers whenever SSAO/SSR/SSIL/SSCS/VoxelGI/SDFGI/stencil/normal-texture is used.
  - [ ] Keep velocity output in basepass (never in vertex-only depth prepass; ~28.5% prepass saving) — **Blocker (audit): claim is false when `using_motion_pass`:** `render_forward_clustered.cpp:2633` strips `COLOR_PASS_FLAG_MOTION_VECTORS` from the opaque pass and velocity is written in a separate direct-draw `RENDER_LIST_MOTION` pass after the basepass (`:2716-2744`) for all motion elements including Hi-Z-culled ones; correctness then relies on the depth test, not Hi-Z.
  - [ ] Lift tier-collapse gates and the first-frame/camera-cut Pass-2 skip (`render_forward_clustered.cpp:2437`) so tiers/Hi-Z do not silently no-op in common configurations; also drop the double pyramid build in the no-prepass path (rebuild at `:2678`, again at finalize `:2754`).
- **Verification:**
  - Zero popping artifacts on fast camera turns / teleportation (reset history on cut) — history invalidation is implemented and CPU-tested (`test_hiz_culling.cpp`: mipmap count, odd-size 2×2 downsample, two-pass disocclusion, camera-cut, tier classification, SPIR-V compiles); **no popping, GPU indirect-draw, motion-pass, or end-to-end tier test**, and no test binary was run for this audit.
  - GPU occlusion + basepass timings beat CPU Embree on high-instance scenes — **not measured**.

### 1.4 Core transparency (OIT) & D-Buffer decal options
- **Priority:** P2 | **Effort:** M–L | **Risk:** Medium | **Depends on:** 1.3
- **Knowledge bank:** `atlas/visibility/transparency-and-foliage.md`
- **Status:** Open PR #39 (unaudited stitch branch, not merged into `custom` HEAD `6225409aed`) implements this section; checkboxes stay open pending audit (same precedent as §1.1–1.3/§1.5).
- **Current Godot state:**
  - Supports `alpha_to_coverage` / `alpha_to_coverage_and_one` (`shader_types.cpp:201,259-260`) and clustered decals (no D-Buffer penalty).
  - Zero WBOIT / MBOIT / PPLL / k-buffer support.
- **Tasks:**
  - [ ] Add optional WBOIT or bounded MBOIT transparent pass in `render_forward_clustered.cpp`.
  - [ ] Add optional half/quarter-res bilateral upsample path for high-overlap smoke/particles.
  - [ ] (Optional) Add D-Buffer decal mode **only** when full depth prepass is already enabled (`d-buffer-deferred-decals` vs `partial-depth-prepass`).
- **Verification:**
  - No silent fragment drops (avoid unbounded PPLL pools) and stable sorting on dense overlapping foliage/VFX.

### 1.5 Lightmap baking & GI decode upgrades — Done (PR #37, `a1b375f9`; follow-up #44; DFAO eval in #46)
- **Priority:** P2 | **Effort:** M | **Risk:** Medium | **Depends on:** —
- **Knowledge bank:** `atlas/lighting/baked-lighting.md`, `atlas/lighting/global-illumination.md`, `atlas/lighting/cryengine-vendor-agnostic-rt.md`, `vault/derivations/baked_lighting_and_lightmaps.md#L3-L130`
- **Status:** Merged via PR #37 (`a1b375f9`) and follow-up #44. Genuine: `>= 4 px` UV2 chart gutters scaled by supersampling/denoiser range (`lightmapper_rd.cpp:345-377`); BC6H (`FORMAT_BPTC_RGBFU`) direct encode + `.dds` save (`lightmapper_rd.cpp:2462-2469`, `lightmap_gi.cpp:877,938-939`) with explicit `FORMAT_BPTC_RGBFU` detection, detailed fallback warning, and layered-texture vertical-slice import; HL2 RNM (3-slice) and true Ambient Dice (6-slice upper-hemisphere icosahedron $\cos^2/\cos^4$ RBF partition of unity) bake (`lm_compute.glsl`) and decode in Forward Clustered, Mobile (`EXPLICIT_FP16`-safe), and GLES3 (`scene.glsl`); RD `VoxelGI` GPU RID getters (octree/data/SDF, with explicit `ERR_FAIL_V_MSG` gating in GLES3 where `RenderingDevice` does not exist); `CompositorEffect` `suppress_builtin_gi` / `COMPOSITOR_EFFECT_FLAG_SUPPRESS_BUILTIN_GI` wired across Forward Clustered and Forward Mobile (`CompositorEffect` is RD-only, not executed in GLES3).
- **Tasks:**
  - [x] Add `BC6H` HDR lightmap export in `lightmapper_rd.cpp` enforcing `>= 4 px` UV2 chart gutters (`unpadded-uv2-bc6h-lightmap`), explicit `FORMAT_BPTC_RGBFU` detection, and clear EXR fallback warning.
  - [x] Add optional HL2 RNM directional lightmap encoding and decode in `scene_forward_gi_inc.glsl` (+ Mobile/GLES3 decode).
  - [x] Add **true** Ambient Dice encoding/decode (6-slice upper-hemisphere icosahedron $\cos^2/\cos^4$ RBF partition of unity in `lightmapper_rd` / `lm_compute.glsl`, Forward Clustered, Mobile `EXPLICIT_FP16`, and GLES3).
  - [x] Expose read handles for internal `VoxelGI` octree/data/SDF buffers via `RenderingServer` RID getters (RD; ClassDB-bound; explicitly gated with `ERR_FAIL_V_MSG` in GLES3).
  - [ ] Let plugins add per-voxel triangle refs (write path) — RD `octree_buffer`/`data_buffer` RIDs are exposed as storage buffers for custom compute shaders; voxelizer triangle-ref write-back remains deferred.
  - [x] Add a `CompositorEffect` flag to suppress built-in diffuse/specular GI output when a plugin supplies its own GI (eliminates double-lighting) — wired in Forward Clustered and Forward Mobile (GLES3 has no `CompositorEffect` pipeline).
  - [x] Extend `SUPPRESS_BUILTIN_GI` to Mobile (and document GLES3 RD-only scope).
  - [ ] Evaluate mesh distance-field ambient occlusion (DFAO) for dynamic sky occlusion as a VoxelGI/SDFGI complement (`vault/derivations/distance_field_ambient_occlusion.md#L1-L13`, Wright 2015): FP16 mesh SDF atlas + camera-centered clipmaps, 9-cone visibility/bent-normal reconstruction; note thin-feature and moving-geometry update limits (evaluation tracked in #46).
- **Verification:**
  - `tests/scene/test_lightmap_gi.cpp` covers HL2 RNM and Ambient Dice basis/partition-of-unity/white-furnace/RMS-error/dominant-directionality tests, `SceneTree` reload for both RNM and Ambient Dice, UV2 chart gutter padding & BC6H 4×4 block separation guards, explicit `FORMAT_BPTC_RGBFU` vs other compressed/HDR format detection, BC6H DDS vertical slice round-trip, VoxelGI RID getters, and `CompositorEffect` `suppress_builtin_gi` flag propagation; all shader permutations (`lm_compute.glsl`, `scene_forward_clustered.glsl`, `scene_forward_mobile.glsl` with/without `EXPLICIT_FP16`, and GLES3 `scene.glsl`) validated with `glslangValidator`.

### 1.6 Working color space upgrade (BT.2020 / ACEScg)
- **Priority:** P2 | **Effort:** M | **Risk:** Medium | **Depends on:** 0.5
- **Knowledge bank:** `atlas/shading/pbr-filtering.md`
- **Status:** Open PR #38 (unaudited stitch branch, not merged into `custom` HEAD `6225409aed`) implements this section; checkboxes stay open pending audit.
- **Current Godot state:**
  - Shading and `tonemap.glsl` operate in linear sRGB / Rec.709 primaries.
- **Tasks:**
  - [ ] Add configurable working primaries (`REC709`, `REC2020`, `ACESCG`) in ProjectSettings.
  - [ ] Insert input/output gamut conversion matrices at texture decode / sky / light color upload / tonemap boundary.
- **Verification:**
  - Saturated lights and ACES/AgX highlights preserve hue without premature gamut clipping.

### 1.7 Separate diffuse-only SSSS RT / Kulla-Conty `f_ms` / Checkerboard upscaler hooks
- **Priority:** P2 | **Effort:** M | **Risk:** Low–Medium | **Depends on:** —
- **Knowledge bank:** `atlas/shading/character-shading-and-perceptual-realism.md`, `atlas/shading/multiple-scattering-microfacet.md`, `atlas/post-process/upsampling-and-reconstruction.md`
- **Status:** Open PR #40 (unaudited stitch branch, not merged into `custom` HEAD `6225409aed`) implements this section; checkboxes stay open pending audit.
- **Current Godot state:**
  - SSSS compute pass (`shaders/effects/subsurface_scattering.glsl:9-80`) runs on combined buffers; no separate diffuse-only RT.
  - `integrate_dfg.glsl:97-101` + `scene_forward_clustered_inc.glsl:508-516` uses Turquin split-sum energy compensation, not Kulla-Conty reciprocal `f_ms`.
  - `spatial_upscaler.h` supports FSR1/2 & MetalFX, no 2×2 Q-buffer checkerboard.
- **Tasks:**
  - [ ] Add optional diffuse-only SSSS render target + stencil mask so specular pore/lipid highlights are never blurred (`combined-diffuse-specular-sss-blur`).
  - [ ] Add optional Kulla-Conty 32×32 `R_sF1` (`F0 = 1.0`) + 1D `R_sF1_avg` LUT energy-compensation lobe (`baked-f0-in-directional-albedo-lut`).
  - [ ] Add optional 2×2 Q-buffer checkerboard mode and plugin hook in `spatial_upscaler.h`.
- **Verification:**
  - Skin specular remains crisp under SSSS; white-furnace rough metal energy stays ~1.0.

### 1.8 Slope-space detail-normal blending in built-in `BaseMaterial3D` (#51)
- **Priority:** P2 | **Effort:** S | **Risk:** Low | **Depends on:** —
- **Knowledge bank:** `atlas/shading/tangent-space-and-normal-blending.md`, `vault/derivations/tangent_space_and_normal_blending.md#L15-L28`
- **Current Godot state:**
  - Built-in detail-normal blending linearly mixes unit normals (`scene/resources/material.cpp:2091-2092`: `NORMAL_MAP = mix(NORMAL_MAP, detail_norm, detail_mask_tex.r)`), which attenuates bump amplitude whenever one layer is flat `(0,0,1)`.
  - Slope-space `(x/z, y/z, 1)` blending is currently only available to custom-shader authors (Plugin matrix, L367), not built-in materials.
- **Tasks:**
  - [ ] Replace linear `mix()` detail/base normal blending in `material.cpp` codegen with slope-space blending (division-free additive form `f_add` where applicable), preserving exact flat-layer identity and negative-weight bump inversion.
  - [ ] Keep tangent handedness `sigma` out of the slope blend (reconstruct `b = sigma * (n x t)` as today); do not use `normalize(lerp(n1, n2, t))` for additive detail layering.
- **Verification:**
  - Flat `(0,0,1)` detail layer leaves base-map slopes bit-identical; two non-flat layers blend without the amplitude shrinkage of linear mixing.

---

## Phase 2 — Frame Graph, GPU Drivers & Frame Pacing

### 2.1 Vulkan Synchronization2 (`vkCmdPipelineBarrier2`) & split barriers
- **Priority:** P1 | **Effort:** M | **Risk:** Medium | **Depends on:** —
- **Knowledge bank:** `atlas/pipeline/frame-graph-and-gpu-sync.md`, `atlas/pipeline/shader-occupancy-and-sync.md`
- **Current Godot state:**
  - `drivers/vulkan/rendering_device_driver_vulkan.cpp:3104,3114` still invokes legacy `vkCmdPipelineBarrier` (`Sync2` struct only declared at `:937`).
  - D3D12 already supports Enhanced Barriers (`drivers/d3d12/rendering_device_driver_d3d12.cpp:944-948,1534-1536,2173-2204,6466`).
- **Tasks:**
  - [ ] Enable `VK_KHR_synchronization2` / Vulkan 1.3 `vkCmdPipelineBarrier2` with fine-grained stage/access masks.
  - [ ] Add `BEGIN_ONLY` / `END_ONLY` split barrier primitives matching D3D12 Enhanced Barriers.
  - [ ] Eliminate redundant `COMMON` / `ALL_COMMANDS` fallback barriers.
- **Verification:**
  - Zero Vulkan validation layer (`VK_LAYER_KHRONOS_validation` syncval) errors.
  - Measurable reduction in barrier wait bubbles in RenderDoc / RGP / Nsight Graphics.

### 2.2 Expose & extend `RenderingDeviceGraph` (multi-queue async compute)
- **Priority:** P2 | **Effort:** L | **Risk:** High | **Depends on:** 2.1
- **Knowledge bank:** `atlas/pipeline/frame-graph-and-gpu-sync.md`, `vault/algorithms/frame_graph_sync_and_radix_sort.md#L3-L13`
- **Current Godot state:**
  - `RenderingDevice::draw_graph` (`servers/rendering/rendering_device.h:1764`, `rendering_device_graph.h:49,183,898-949`) is C++-internal and single-interval.
- **Tasks:**
  - [ ] Replace single `[first, last]` resource lifespan intervals with per-queue `First[Q]` / `Last[Q]` + `CrossQueueDeps` for `(2+2)` sub-poset aliasing (`single-interval-lifespan` vs `multi-queue-frame-graph`).
  - [ ] Expose controlled pass-registration / barrier-hint APIs to ClassDB/GDExtension so `CompositorEffect` plugins participate cleanly in aliasing and async compute.
- **Verification:**
  - Validation layers pass with concurrent graphics + async compute queues.
  - Transient VRAM aliasing reduces peak allocation with zero hazard corruption.

### 2.3 Fast PSO libraries (`VK_EXT_GPL` & `ID3D12PipelineLibrary`)
- **Priority:** P1 | **Effort:** M–L | **Risk:** Medium | **Depends on:** —
- **Knowledge bank:** `atlas/pipeline/frame-pacing-and-pso.md`
- **Current Godot state:**
  - Has ubershader fallback + disk `pipeline_cache_create`/`serialize` (`rendering_device_driver_vulkan.cpp:1656,5363-5442`, `rendering_device_driver_d3d12.cpp:4448-4460`).
  - Zero `VK_EXT_graphics_pipeline_library` or `ID3D12PipelineLibrary` support.
- **Tasks:**
  - [ ] Split Vulkan PSO creation into 4 GPL parts (vertex input, pre-rasterization, fragment shader, fragment output) with fast link path.
  - [ ] Wire `ID3D12PipelineLibrary` on D3D12 alongside existing disk cache.
  - [ ] Background-prewarm specialized pipelines while ubershader draws immediately (`synchronous-cold-pso-compile`).
- **Verification:**
  - First-seen material stutter (99th percentile frame time) drops significantly on cold cache.

### 2.4 Vulkan `VK_EXT_device_generated_commands` (DGC)
- **Priority:** P2 | **Effort:** M–L | **Risk:** Medium | **Depends on:** 2.1
- **Knowledge bank:** `atlas/pipeline/cpu-submission-and-frame-telemetry.md`
- **Current Godot state:**
  - D3D12 maps indirect draws/dispatches to `ExecuteIndirect` (`drivers/d3d12/rendering_device_driver_d3d12.cpp:5125-5174`).
  - Vulkan has no `VK_EXT_device_generated_commands` support.
- **Tasks:**
  - [ ] Add `VK_EXT_device_generated_commands` capability query, indirect command layout creation, and preprocess/execute path in `RenderingDeviceDriverVulkan`.
- **Verification:**
  - Multi-PSO GPU-driven draw submission matches D3D12 `ExecuteIndirect` parity.

### 2.5 Public SM 6.6 `ResourceDescriptorHeap` bindless API
- **Priority:** P2 | **Effort:** M | **Risk:** Medium | **Depends on:** —
- **Knowledge bank:** `atlas/pipeline/frame-pacing-and-pso.md`, `atlas/pipeline/hardware-rt-pipeline-and-sbt.md`
- **Current Godot state:**
  - `ResourceDescriptorHeap` is only used internally for spirv2dxil BDA (`rendering_device_driver_d3d12.cpp:1095`).
- **Tasks:**
  - [ ] Expose bindless global descriptor table indexing in `RenderingDevice` (matching Vulkan descriptor indexing / D3D12 SM 6.6 / Metal argument buffers).
  - [ ] Eliminate per-instance CPU SBT / descriptor churn in dynamic RT scenes (`dxr-lrs-per-instance-cpu` vs `large-dynamic-scene-sbt`).
- **Verification:**
  - Bindless stress test with 10,000+ textures/materials runs with constant descriptor set binds.

### 2.6 Low-latency swapchain & pre-VSync JIT submit offset
- **Priority:** P2 | **Effort:** S–M | **Risk:** Low–Medium | **Depends on:** —
- **Knowledge bank:** `atlas/pipeline/frame-pacing-and-pso.md`, `atlas/pipeline/shader-occupancy-and-sync.md`
- **Tasks:**
  - [ ] Enable `DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT` on D3D12.
  - [ ] Add configurable pre-VSync submit offset to avoid `1.5–2.0 ms` GPU idle bubbles (`vsync-wait-before-submit`).
- **Verification:**
  - Frame-pacing graph shows reduced wait-on-present latency at 60/90/120 Hz.

### 2.7 Hardware `SamplerFeedback`, SVT & NTBC
- **Priority:** P3 | **Effort:** L | **Risk:** High | **Depends on:** 2.5
- **Knowledge bank:** `atlas/pipeline/memory-and-textures.md`, `atlas/pipeline/froxels-lod-vt-and-gpu-arch.md`, `atlas/pipeline/open-world-racing-pipelines.md`
- **Tasks:**
  - [ ] Implement DX12 `SamplerFeedback` (`MinMip` / `MipRegionUsed`) in `drivers/d3d12/`.
  - [ ] Build engine-level Streaming Virtual Texturing (SVT) feedback ring buffer with `2–4 px` physical tile border gutters (supports zero-TAA crisp HW filtering).
  - [ ] Investigate NTBC/NTC neural texture decode compute pass.

### 2.8 VR Forward+ extensions (RDM, VRSAA, autonomous pose-resubmit)
- **Priority:** P3 | **Effort:** L | **Risk:** Medium–High | **Depends on:** 2.6
- **Knowledge bank:** `atlas/pipeline/vr-forward-plus-source2.md`
- **Current Godot state:**
  - Native `VK_KHR_multiview`, OpenXR `XR_KHR_visibility_mask` (`modules/openxr/extensions/openxr_visibility_mask_extension.cpp:187-213`), foveated `XRVRS` (`openxr_interface.cpp:973-985,1716-1718`).
- **Tasks:**
  - [ ] Add Checkerboard Radial Density Masking (RDM).
  - [ ] Add VRSAA (`4x SSAA + 2x2 Tier 2 VRS`).
  - [ ] Add autonomous pose-resubmit render thread with pre-VSync offset (do not rely solely on rotation reprojection at 90 Hz).

---

## Phase 3 — Major Renderer Architecture Overhauls

### 3.1 Automatic Scene-Graph BLAS/TLAS & Material Table Sync
- **Priority:** P1 (for RT GI/shadows) | **Effort:** XL | **Risk:** High | **Depends on:** 2.5
- **Knowledge bank:** `atlas/lighting/hybrid-ray-tracing.md`, `atlas/lighting/restir-and-radiance-caches.md`, `atlas/pipeline/wavefront-gpu-path-tracing.md`
- **Current Godot state:**
  - Low-level RT APIs (`blas_*`, `tlas_*`, `hit_sbt_*`, `trace_rays`) are already bound in `servers/rendering/rendering_device.cpp:9398-9459` (implemented on Vulkan, D3D12, and Metal).
  - However, `renderer_rd/` does **not** automatically populate BLAS/TLAS for `MeshInstance3D` scene geometry (`effects/fsr2.cpp:522` sets `raytracingSupported = false`).
- **Tasks:**
  - [ ] Build BLAS lazily/incrementally for static & skinned meshes in `MeshStorage` (with compaction & refit for dynamic/deforming geometry).
  - [ ] Maintain a single per-frame TLAS in `RendererSceneCull` / `RendererSceneRenderRD` with bindless material/geometry metadata buffers.
  - [ ] Expose TLAS handle via `RenderSceneBuffersRD` / `RenderDataRD` so `CompositorEffect` plugins (ReSTIR GI, SHaRC, DDGI, HWRT shadows/reflections) can trace the live scene without duplicating geometry.
  - [ ] Enforce integer-ULP `offset_ray` along geometric normal (`wavefront-ray-offset` vs `fixed-world-space-ray-epsilon`).
  - [ ] Add Hanika geometric shadow-terminator origin offset (`Δk` barycentric offset with `min(0, ·)` clamp, coarse tessellation) plus Wald far-field intersection origin shift as a shared RT helper, paired with microfacet shadowing falloff for normal-mapped bump terminators (`vault/algorithms/rt_precision_cones_and_reservoirs.md#L3-L14`) — distinct from `offset_ray` above; raster fragment shaders lack receiver barycentrics, so this lives in the RT path/plugins, not `shadow_normal_bias` (tracked in #21).
  - [ ] Provide merged-SDF fallback path for kitbashed overlapping meshes (`hwrt-kitbashed-overlapping-meshes`).
- **Verification:**
  - Dynamic/static TLAS updates stay under budget with zero validation hazards; custom RT `CompositorEffect` traces live scene meshes.

### 3.2 Mesh & Task Shader Support (Vulkan / D3D12 / Metal)
- **Priority:** P2 | **Effort:** XL | **Risk:** High | **Depends on:** 2.1, 2.4
- **Knowledge bank:** `atlas/visibility/virtualized-geometry.md`, `atlas/lighting/virtual-shadow-maps.md`
- **Current Godot state:**
  - Absent across `servers/rendering/` and all drivers (only debug stage-name bit checks at `drivers/vulkan/rendering_device_driver_vulkan.cpp:488-491`).
- **Tasks:**
  - [ ] Add `SHADER_STAGE_TASK` / `SHADER_STAGE_MESH` to `RenderingDevice`, SPIR-V reflection, and Vulkan (`VK_EXT_mesh_shader`), D3D12 (`DispatchMesh`), and Metal (`object`/`mesh` stages).
  - [ ] Add meshlet generation/packing hook in `ImporterMesh` / `meshoptimizer` pipeline.
- **Verification:**
  - Cross-backend meshlet triangle test draws correctly on Vulkan, D3D12, and Metal.

### 3.3 Virtual Shadow Maps (VSM) & MSM / LiSPSM / SDSM
- **Priority:** P2 | **Effort:** XL | **Risk:** High | **Depends on:** 3.2 (or compute SW fallback)
- **Knowledge bank:** `atlas/lighting/virtual-shadow-maps.md`, `atlas/lighting/shadow-mapping.md`, `vault/algorithms/virtual_shadow_maps.md#L3-L37`
- **Current Godot state:**
  - Zero VSM/MSM implementation. Hardcoded directional 4-split CSM & positional atlas in `LightStorage` (`rendering_server_default.h:560-565,797-799`, `light_storage.cpp:822-851,1213-1261`).
- **Tasks:**
  - [ ] Implement sparse 128×128 VPT/PPT page table, physical page pool (`atomicMin`), and HPB page-marking pass (dilate page marking by PCF/PCSS filter radius per `vsm-pcf-filtering`).
  - [ ] Add separate invalidation handling for WPO/animated foliage (`uncached-vsm-wpo-foliage`).
  - [ ] Add optional depth-range remapping / MSM for dense overlapping foliage (`unremapped-vsm-dense-foliage`).
  - [ ] Add sampling path in `shaders/scene_forward_lights_inc.glsl`.

### 3.4 Virtualized Geometry (Cluster-DAG / Visibility Buffer)
- **Priority:** P3 | **Effort:** XL | **Risk:** Very High | **Depends on:** 1.3, 3.2
- **Knowledge bank:** `atlas/visibility/virtualized-geometry.md`
- **Tasks:**
  - [ ] Offline cluster-DAG builder with screen-space LOD error metrics.
  - [ ] 32–64 bpp Visibility Buffer rasterizer (HW mesh shaders + compute SW fallback for sub-pixel clusters) with weighted SW/HW overdraw heatmap profiler (`virtualized-geometry-sw-raster`).
  - [ ] Compute barycentric material shading pass replacing traditional vertex/fragment basepass for virtualized meshes.

### 3.5 Extensible `RenderingMethod` / Deferred+ / `deferred-msaa` / Fox 96 bpp
- **Priority:** P3 | **Effort:** XL | **Risk:** Very High | **Depends on:** 2.2
- **Knowledge bank:** `atlas/shading/deferred-msaa.md`, `atlas/pipeline/compact-deferred-fox-engine.md`, `atlas/pipeline/renderer-architecture-tradeoffs.md`, `vault/algorithms/compact_deferred_fox_engine.md#L3-L83`
- **Current Godot state:**
  - `RenderingMethod` (`servers/rendering/rendering_method.h:49`) and `RendererCompositor` (`servers/rendering/renderer_compositor.h:52`) are C++-only internal interfaces.
  - Forward+ MRT attachments (`RB_TEX_SPECULAR`, `RB_TEX_NORMAL_ROUGHNESS`, `RB_TEX_VOXEL_GI`, `RB_TEX_VELOCITY` + `_MSAA` variants) are hardcoded (`render_forward_clustered.cpp:60-88,175-258`).
- **Tasks:**
  - [ ] Decouple MRT layout & pass descriptors into a configurable renderer profile (avoiding hardcoded `COLOR_PASS_FLAG_*` explosion).
  - [ ] Add optional **Fox Engine 96 bpp compact deferred** mode (albedo-omitted G-buffer + Material-ID LUT + dual HDR diff/spec + stencil-volume lighting).
  - [ ] Add optional **`deferred-msaa`** mode (edge-classified two-pass pixel/sample-frequency lighting, avoiding alpha-tested depth prepass and pixel-freq AO overwrite).
  - [ ] Add optional explicit per-material BRDF G-buffer IDs / Realis 13-MRT & deferred stencil-bounded `R8_UNORM` shadow mask.

---

## Plugin / Addon / GDExtension Matrix (Do NOT Fork Core For These)

| Subsystem | Items | Mechanism | Hook / Flags |
| :--- | :--- | :--- | :--- |
| **Material BRDFs** | Automotive car paint (Beer-Lambert, Belcour 2/3-lobe, orange peel, flakes/glints), dual-lobe skin, Chiang `R/TT/TRT/TRRT+` hair BCSDF, Snell eye, KSK diffuse, Chan (2018) / Hammon (2017) / EON (2025) diffuse (per-material override), Charlie sheen, Ashikhmin velvet, thin-film iridescence (`<= 1 um`), exact Fresnel/TIR/BTDF, slope-space `(x/z, y/z, 1)` detail normals, wet porosity/puddles/ripples/streaks | `SHADER_SPATIAL` (`fragment` / `light`) | Per-material shader override |
| **Sky / Fog / Math** | Analytic solar disk, volumetric clouds, local fog volumes, Monte Carlo / MIS / QMC helpers, tight cutouts, ordered-dither LODs, oblique near-plane / frustum-extraction math | `SHADER_SKY` / `SHADER_FOG` / GDScript / C# | Standard scene resources |
| **Asset Pipeline** | Texture Sets packer (coverage-preserving alpha-mip generation is already core, opt-in: `mipmaps/preserve_alpha_test_coverage` at `resource_importer_texture.cpp:283`, default off, via `Image::generate_mipmaps` `core/io/image.cpp:2269-2299`) | EditorImportPlugin | Offline import |
| **Adaptive Control** | Closed-loop DRS hysteresis (`Viewport.scaling_3d_scale`), VR 3-rule quality ladder (1.4× cap), amortized 1–2 face/frame cubemap scheduler, geometry clipmaps, headlight volumetric cones | GDScript / C# Addon | Runtime node/controller |
| **Atmosphere / AO** | Hillaire (2020) `256×64` / `32×32` / `192×108` / `32³` LUTs; custom GTAO | `GDExtension` + `CompositorEffect` | `POST_SKY` / `PRE_TRANSPARENT` / `PRE_OPAQUE` (`needs_normal_roughness`) |
| **Post-Process** | Post-tonemap FXAA, compute SMAA T2x, tile motion blur, Karis dual-filter bloom, standalone CAS/RCAS, post-AA CA, TPDF dither | `GDExtension` + `CompositorEffect` | `POST_TRANSPARENT` (`access_resolved_color`, `needs_motion_vectors`) |
| **Reflections / VFX** | Stochastic GGX SSSR + PCC override; standalone WBOIT / half-res bilateral VFX; custom 64 B clustered decals | `GDExtension` + `CompositorEffect` | `POST_OPAQUE` / `PRE_TRANSPARENT` (`needs_normal_roughness`, `needs_separate_specular`) |
| **Compute / SWRT** | Onesweep radix sort (2 MB ring); standalone TVB 2.0 compute rasterizer / 2-pass HZB (note Metal 64-bit LDS atomic gap); 3D DDA / SVO / SVDAG / `BVH8` SWRT; 2D/screen-space Radiance Cascades (with bilinear start-point fix); SVOGI voxel-cone GI as non-RT dynamic-GI plugin (bank replaces leaky LPV/SH-flux with SVOGI, `vault/algorithms/cryengine_svogi_and_ssdo.md#L15-L52`; depends on §1.5 GI-suppression hooks; evaluation tracked in #52) | `GDExtension` + `RenderingDevice` | Compute queues + `compute_list_dispatch_indirect` |
| **Standalone HWRT** | Wavefront GPU path tracer, Guo 2018 random-walk BSDF, Heitz/Dupuy VNDF, hero-wavelength spectral (`C=4`), experimental ReSTIR GI / SHaRC / ReGIR / ray cones | `GDExtension` + `RenderingDevice` RT | 4.9 `blas_*` / `tlas_*` / `raytracing_list_*` / `trace_rays` (plugin owns scene sync until **3.1** lands) |

---

## Mandatory Conflict Guardrails (`indices/conflicts.tsv`)

| Subsystem | Incompatible Pair | Rule / Mitigation | Primary Key |
| :--- | :--- | :--- | :--- |
| **AA / Post** | `morphological-and-temporal-aa` vs `hdr-pre-tonemap-fxaa` | **Resolved in PR #27 (`fxaa.glsl` post-tonemap sRGB pass).** Keep FXAA post-tonemap. | `Lottes2011` |
| **AA / Post** | `morphological-and-temporal-aa` vs `unbounded-history-taa` | **Resolved in PR #31 (finite 2-frame SMAA S2x/4x resolve + TAA mutual-exclusion guardrail).** Do not stack SMAA T2x/4x on infinite-history EMA TAA. | `Jimenez2012` |
| **AA / Post** | `upsampling-and-reconstruction` vs `stacked-sharpening-passes` | Do not stack custom CAS/RCAS on top of FSR 1/2 RCAS. | `AMDFidelityFXCAS` |
| **AA / Post** | `post-processing-and-color` vs `pre-aa-chromatic-aberration` | **Resolved in PR #31 (`chromatic_aberration.glsl` post-AA pass).** Run CA strictly post-AA. | `Jimenez2014` |
| **AA / Post** | `post-processing-and-color` vs `raw-additive-bloom` | **Resolved in PR #31 (`karis_bloom.glsl` optional energy-normalized dual-filter bloom).** Use energy-normalized dual-filter bloom. | `Jimenez2014` |
| **AA / Post** | `stochastic-dither-alpha` vs `native-edge-sharpness-zero-taa` | Stochastic alpha-test introduces screen-space stipple noise; temporal accumulation can itself introduce motion smear — validate dithered foliage against the reconstruction filter (bank `fix/gemini-audit-followup` re-keyed Karis2014 → Yang2020). | `Yang2020` |
| **AA / Post** | `zero-taa-pipeline` vs `undersampled-stochastic-ssr` | Stochastic SSR requires temporal accumulation. | `Kaplanyan2016` |
| **Shading** | `specular-aa-ndf-filtering` vs `global-roughness-clamping` | **Resolved in PR #30 (Tokuyoshi Eq. 4/5 inline `alpha^2` filtering).** Use variance-driven additive clamping, not global clamp. | `Kaplanyan2016` |
| **Shading** | `specular-aa-ndf-filtering` vs `bc5-normal-compression-with-unnormalized-toksvig` | **Resolved in PR #30 (`roughness/strength` + `roughness/threshold` pre-bake in `ResourceImporterTexture`).** Pre-bake variance into roughness mipmaps for static BC5 assets. | `Olano2010` |
| **Shading** | `multiple-scattering-microfacet` vs `baked-f0-in-directional-albedo-lut` | Keep `R_sF1` at `F0 = 1.0`. | `Kulla2017` |
| **Shading** | `automotive-car-paint` vs `naive-additive-clear-coat` | **Resolved in PR #29 / PR #32.** Attenuate base by coat transmittance & exit `(1 - F_o)`. | `Weidlich2007` |
| **Shading** | `character-shading-and-perceptual-realism` vs `combined-diffuse-specular-sss-blur` | Blur diffuse irradiance only, never combined specular. | `Jimenez2015` |
| **Shading** | `chiang-hair-bcsdf` vs `omitted-hair-trrt-residual-lobe` | Retain `p >= 3` `TRRT+` residual lobe for light hair. | `Chiang2016` |
| **Lighting / GI** | `ao-on-direct-lighting` vs `physically-based-lighting` | Never multiply SSAO/GTAO onto direct light. | `Jimenez2016` |
| **Lighting / GI** | `restir-gi-spatial-reuse` vs `mirror-specular-lobes` | Disable spatial reuse below roughness `0.1`. | `Ouyang2021` |
| **Lighting / GI** | `raw-rgb-denoiser-blur` vs `svgf-denoiser` | Demodulate diffuse albedo before A-Trous / ReBLUR. | `Schied2017` |
| **Lighting / GI** | `hwrt-kitbashed-overlapping-meshes` vs `swrt-global-sdf` | Use merged SDF fallback for overlapping kitbashed meshes. | `Wright2022` |
| **Lighting / GI** | `naive-bilinear-rc-thin-occluders` vs `radiance-cascades-gi` | Apply bilinear start-point fix across thin walls. | `Osborne2024` |
| **Lighting / GI** | `unculled-fullscreen-swrt` vs `swrt-compute-dispatch` | Tile-classify and indirect-dispatch to skip sky/matte pixels. | `Aila2009` |
| **Lighting / GI** | `wavefront-ray-offset` vs `fixed-world-space-ray-epsilon` | Use integer-ULP `offset_ray` along geometric normal. | `Wachter2019` |
| **Lighting / GI** | `unpadded-uv2-bc6h-lightmap` vs `bc6h-4x4-block-compression` | **Resolved in PR #37 (`lightmapper_rd.cpp:345-377`, `>= 4 px` gutters scaled by supersampling).** Keep gutters for BC6H export. | `KhronosDataFormat14` |
| **Lighting / GI** | `rgbm-hardware-bilinear` vs `hdr-lightmap-filtering` | Avoid HW bilinear filtering on nonlinear `RGBM`. | `KhronosDataFormat14` |
| **Lighting / GI** | `ign-volumetric-fog-jitter` vs `conservative-aa-pipeline` | Use spatio-temporal blue noise instead of raw IGN. | `Hillaire2015` |
| **Lighting / GI** | `baked-solar-disk-in-sky-lut` vs `sky-view-lut-192x108` | Render solar disk analytically outside sky-view LUT. | `Hillaire2020` |
| **Lighting / GI** | `naive-high-res-froxel-grid` vs `60fps-console-budget` | Stay near `160×90×64` (14.7 MB) rather than `240×135×128+`. | `Hillaire2015` |
| **Visibility** | `clustered-forward-plus` vs `bounding-sphere-spotlight-clustering` | **Resolved in PR #35 (analytic spot cone-sector culling + 54-bin normal cones in compute).** Caveat: cones/sparse filtering are scene-wide gated (full prepass + normal-roughness, no decals/incompatible materials, disabled by partial Tier-0 prepass) — see §1.2. | `Drobot2017` |
| **Visibility** | `depth-prepass-velocity-output` vs `vertex-only-depth-prepass` | Keep velocity out of the vertex-only depth prepass. **Audit caveat (PR #36):** when `using_motion_pass`, velocity is stripped from the opaque basepass and written in a separate `RENDER_LIST_MOTION` pass (`render_forward_clustered.cpp:2633,2716-2744`) — not "in basepass"; see §1.3 blocker. | `Vulkan13Spec` |
| **Visibility** | `alpha-test-dual-prepass` vs `basepass-first-alpha-tested-foliage` | Prefer basepass-first with depth-write ON (>=13% faster). | `Vulkan13Spec` |
| **Visibility** | `vsm-pcf-filtering` vs `single-pixel-page-marking` | Dilate page marking by PCF/PCSS filter radius. | `Fernando2005` |
| **Visibility** | `uncached-vsm-wpo-foliage` vs `virtual-shadow-map-caching` | Separate/throttle WPO invalidation of 128×128 VSM pages. | `Karis2021` |
| **Pipeline** | `hardware-msaa` vs `fat-deferred-gbuffer` | Do not pair MSAA with 192–256 b classic deferred G-buffers. | `Olsson2012` |
| **Pipeline** | `deferred-msaa` vs `alpha-tested-depth-prepass` | Cutout alpha-test in MSAA prepass defeats Early-Z. | `Lauritzen2010` |
| **Pipeline** | `deferred-msaa` vs `pixel-frequency-ao-post-overwrite` | Preserve sample-frequency edge consistency. | `Lauritzen2010` |
| **Pipeline** | `single-interval-lifespan` vs `multi-queue-frame-graph` | Use per-queue `First`/`Last[Q]` + `CrossQueueDeps`. | `Vulkan13Spec` |
| **Pipeline** | `shader-occupancy-and-sync` vs `legacy-common-state-barriers` | Replace Vulkan legacy barriers with Sync2. | `D3D12EnhancedBarriers` |
| **Pipeline** | `shader-occupancy-and-sync` vs `vsync-wait-before-submit` | Use waitable swapchain + pre-VSync submit offset. | `Vlachos2015` |
| **Pipeline** | `dxr-lrs-per-instance-cpu` vs `large-dynamic-scene-sbt` | Prefer bindless global descriptor tables over per-instance SBT updates. | `DXRSpec` |
| **Pipeline** | `tvb2-lds-64bit-atomics` vs `apple-metal-tbdr` | Metal lacks 64-bit LDS atomics (~7.8× slower bin raster). | `Burns2013` |
| **Pipeline** | `vr-2.0x-8x-msaa-stereo` vs `4gb-vram-budget` | Cap stereo render scale at `1.4×` (684 MB vs 1,396 MB). | `Vlachos2016` |
| **Pipeline** | `fullscreen-quad-clear` vs `hardware-render-target-clear` | Prefer hardware clears (26 us vs 281 us quad clear). | `Schultz2014` |
