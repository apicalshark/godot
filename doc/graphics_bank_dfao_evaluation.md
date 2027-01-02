# Technical Evaluation: Mesh Distance-Field Ambient Occlusion (DFAO) for Dynamic Sky Occlusion

- **Issue:** `apicalshark/godot#46` (`GRAPHICS_BANK_TODO.md` §1.5)
- **Baseline:** Godot 4.9.0-dev (`custom` branch)
- **Primary Reference:** Daniel Wright (2015), *Dynamic Occlusion with Signed Distance Fields* (SIGGRAPH Advances in Real-Time Rendering); knowledge-bank derivation `apicalshark/academic-graphics-bank/vault/derivations/distance_field_ambient_occlusion.md` (`@Wright2015`).

---

## 1. Executive Recommendation

**Recommendation: Do NOT build Wright (2015)-style per-mesh DFAO into Godot's core `RendererRD::GI` right now.**

Instead, pursue a **two-track strategy**:

1. **Short-term (Low Risk / High ROI): Improve Godot's existing `SDFGI` + `SSAO` sky-occlusion path and expose `CompositorEffect` bent-normal/sky-occlusion hooks** rather than introducing a second parallel distance-field asset pipeline (per-mesh FP16 SDF baking, 3D atlas allocator, rigid-instance tile culling, and separate global clipmaps).
2. **Medium-term (If dynamic sky occlusion without `SDFGI` is explicitly needed): Prototype DFAO as a `GDExtension` + `CompositorEffect` plugin** (using `PRE_OPAQUE` / `POST_OPAQUE` callbacks and the existing `COMPOSITOR_EFFECT_FLAG_SUPPRESS_BUILTIN_GI` infrastructure) before committing to permanent `Mesh`/`RenderingServer` serialization and core shader permutations.
3. **Long-term Strategic Alignment:** `GRAPHICS_BANK_TODO.md` Phase **3.1** already plans automatic scene-graph **BLAS/TLAS & Material Table Sync** on top of Godot 4.9's native Vulkan/D3D12/Metal `RenderingDevice` ray-tracing APIs (`blas_*`, `tlas_*`, `raytracing_list_trace_rays` at `servers/rendering/rendering_device.h:1638`). On RT-capable desktop/console hardware, short-range sky-visibility rays + bent normals against the live TLAS avoid every structural limit of dense mesh SDFs (thin-feature loss, skinning/deformation, non-uniform scale, two-sided foliage, and large FP16 mesh SDF atlases). DFAO is therefore best viewed as a **non-HWRT fallback** or **plugin-level outdoor sky-occlusion feature**, not a mandatory core replacement for `SDFGI` or future HWRT GI.

### Decision Matrix

| Option | Core Blast Radius | Est. VRAM Overhead | Dynamic Rigid Sky Occlusion | Thin Features & Deforming Meshes | Best Fit |
| :--- | :---: | :---: | :---: | :---: | :--- |
| **A. Core DFAO (`RendererRD::GI` + `Mesh` SDF baker)** | **Very High** (importer, `MeshStorage`, `RenderingServer`, `GI`, Forward+ shaders) | **Est. +98–300 MiB** (assumed 64–256 MiB FP16 mesh atlas + 4× `128³` clipmaps + screen/tile buffers; see §2.2A) | **Strong** (per-mesh rigid SDFs + bent normals up to ~10 m+) | **Poor** (voxelized mesh SDFs fail on thin/skinned/scaled meshes) | Only if shipping large open-world outdoor games on **non-HWRT** GPUs where `SDFGI` static-only updates are unacceptable |
| **B. Plugin DFAO (`GDExtension` + `CompositorEffect`)** | **Low** (optional narrow hook for screen-space bent normal / sky AO buffer) | **Est. +98–300 MiB** (opt-in per project; same assumed atlas variants) | **Strong** (same algorithm, isolated lifecycle) | **Poor** (same algorithmic limits) | **Recommended path if DFAO is pursued** — validates quality/cost on real scenes without bloating core |
| **C. Enhance Existing `SDFGI` + `SSAO` Stack** | **Low–Medium** (scoped to `gi.{h,cpp}`, `sdfgi_*.glsl`, `scene_forward_clustered.glsl`) | **Planning est. 0 to +16 MiB** (reuses existing `128³` cascades; optional screen-space bent-normal target) | **Partial** (static geometry only in cascades unless dynamic splatting added; `SSAO` covers near-field dynamic) | **Moderate** (`SDFGI` cascades are coarse `R8_UNORM`, but `SSAO` handles fine/skinned near-field) | **Recommended immediate core investment** |
| **D. HWRT Sky Occlusion (Post-Phase 3.1 TLAS)** | **Low** (once Phase 3.1 TLAS lands) | **Low** (shared scene TLAS + est. `~8 MiB` half-res `RGBA16F` temporal screen targets @ 1080p) | **Excellent** (exact triangles, animated/skinned via BLAS refit) | **Excellent** (exact alpha-test foliage & thin walls) | **Long-term core target** on Vulkan/D3D12/Metal RT GPUs |

---

## 2. Comparison Against Godot's Current GI & AO Stack

Godot's Forward+ renderer (`RendererSceneRenderRD` / `RenderForwardClustered`) already implements three complementary indirect-lighting / occlusion systems: **`SDFGI`**, **`VoxelGI`**, and **`SSAO`/`SSIL`**. Below is a codebase-grounded comparison against Wright (2015) DFAO.

### 2.1 Architectural & Codebase Comparison

| Dimension | Wright (2015) DFAO | Godot `SDFGI` | Godot `VoxelGI` | Godot `SSAO` / `SSIL` |
| :--- | :--- | :--- | :--- | :--- |
| **Core Implementation** | Per-mesh dense FP16 SDF atlas + 4 camera-centered `128³` global SDF clipmaps | `RendererRD::GI::SDFGI` (`gi.h:556–706`, `gi.cpp:414–2620`) | `RendererRD::GI::VoxelGI` (`gi.h:68–151`, `gi.cpp:52–395` storage, `gi.cpp:2621–3514` `VoxelGIInstance`, `gi.cpp:4288–4328` lifecycle) | `RendererRD::SSEffects` (`ss_effects.h`, `ss_effects.cpp:537–1458`: `downsample_depth` `:537`, `SSIL` `:663–1079`, `SSAO` `:1080–1458`) |
| **Distance Representation** | **Signed** FP16 (`R16_SFLOAT`) per-mesh atlas (`~50³` example) + 4× `128³` global clipmaps (clipmap format not specified in bank; `R16_SFLOAT` assumed in §2.2A) | **Unsigned** 8-bit (`R8_UNORM`, `gi.cpp:434`, `sdfgi_preprocess.glsl:957–968`: `0` solid, `(1 + dist)/255`) across 1–8× `128³` cascades (`Environment` default **`4`**, `environment.h:160`, `environment.cpp:1568`; `gi.h:663` initializes `num_cascades = 6` before `gi.cpp:419` overwrites it from `Environment`) | Static sparse octree (`32 B/node` + `16 B/node` data, `gi.cpp:94–102`) + optional `R8_UNORM` 3D `sdf_texture` (`gi.cpp:104–116`) + 3D radiance mipmap volume (`gi.cpp:2640`) | Screen-space 5-mip `R16_SFLOAT` linear depth (`ss_effects.cpp:549`) — no world-space SDF |
| **Sky Occlusion & Bent Normal** | 9 hemispherical cones (~10 m range) → scalar sky visibility + **bent normal** for sky IBL & specular occlusion | Probe-based (`17³` probes/cascade: `PROBE_DIVISOR = 16` at `gi.h:563`, `probe_axis_count = PROBE_DIVISOR + 1` at `gi.cpp:427`): `sdfgi_integrate.glsl:189–291` traces Vogel rays (default 16/frame over 30-frame history) against `sdf_cascades`, samples `sky_irradiance` mip 2 on miss (`:278–281`), stores 16-coeff SH → `6×6` octahedral `E5B9G9R9` probes (`:350–433`). **No bent normal output.** | 4- or 6-cone voxel cone tracing (`gi.glsl:556–586`) inside bounded AABB volumes (`MAX_VOXEL_GI_INSTANCES = 8`, `gi.h:449`). Optional `blend_ambient` (`gi.glsl:589–591`). **No bent normal.** | `SSAO` outputs scalar `R8_UNORM` visibility (`ao = min(ao, ssao)`, `scene_forward_clustered.glsl:2237–2245`). `SSIL` outputs `RGBA16F` bounce + occlusion alpha (`:2409–2417`). **No bent normal.** |
| **Shader Integration Point** | Sky-occlusion variant modulates sky diffuse IBL via bent normal + specular occlusion without multiplying direct lights (Wright §3 separately supports direct-light soft-shadow tracing) | `gi.glsl:192–482` (deferred GI buffers `RB_TEX_AMBIENT`/`RB_TEX_REFLECTION`) or inline forward (`scene_forward_clustered.glsl:2084–2154`) | `gi.glsl:531–605` or inline forward (`scene_forward_clustered.glsl:2156–2189`) | `scene_forward_clustered.glsl:2237–2245` (`SSAO`), `:2350–2363` (Jimenez 2016 multi-bounce AO), `:2409–2417` (`SSIL`), `:2455` (`ao_light_affect`) |
| **Bent-Normal Specular Occlusion** | Native (DFAO bent normal + visibility cone) | Uses ambient-luminance heuristic (`scene_forward_clustered.glsl:2397–2404`) unless material supplies `BENT_NORMAL_MAP_USED` (`:2365–2395`, Oat & Sander 2006 / Jimenez 2016 spherical-cap intersection) | Same luminance heuristic | Same luminance heuristic |
| **Dynamic Moving Objects** | **Rigid meshes supported directly** via per-object SDF transforms + tile culling; global clipmap updated on movement | **Static geometry only** (gated on `InstanceData::FLAG_USES_BAKED_LIGHT` at `renderer_scene_cull.cpp:3336–3337`; flag set at `:1875–1877`, region merge at `:3712–3733`). Moving objects do not cast SDFGI occlusion. | Supports dynamic object rasterization into `dynamic_maps` (`gi.h:122–135`, `gi.cpp:2621`), bounded to probe AABB | Fully dynamic (screen-space depth buffer), but misses off-screen/back-facing occluders |
| **Renderer Support** | Compute-capable GPUs (Forward+ / Deferred) | **Forward+ only** (`render_forward_mobile.cpp:1902–1904` is an empty stub) | **Forward+ only** (Mobile binds dummy/unused or lacks compute GI pass) | **Forward+ only** (Mobile `_pre_opaque_render` at `render_forward_mobile.cpp:802–860` runs shadows only with no `ss_effects` calls, and `scene_forward_mobile.glsl` has no `ao_buffer`) |

> **Key Codebase Observation:** `scene_forward_clustered.glsl:1759–1762` and `:2365–2395` **already implement** both bent-normal sky/IBL lookup (`indirect_normal = bent_normal_vector`) and Oat & Sander (2006) / Jimenez (2016) cone-to-cone spherical-cap specular occlusion, currently gated solely on per-material `BENT_NORMAL_MAP_USED`. A screen-space bent-normal buffer from DFAO (or GTAO/bent-normal SSAO) could plug directly into `indirect_normal` and the `:2365–2395` specular-occlusion path with minimal fragment-shader math changes.

### 2.2 Quantitative VRAM Footprint Comparison (1080p Baseline)

All Godot figures below are derived directly from the texture/buffer formats in `gi.cpp`, `ss_effects.cpp`, and `gi.h`, using exact binary units (`1 KiB = 1,024 B`, `1 MiB = 1,048,576 B`).

#### A. Wright (2015) DFAO Budget (Illustrative Planning Estimates)

Wright (2015) / `distance_field_ambient_occlusion.md` §1 specifies an **FP16 mesh SDF atlas** (giving a `50³` example ≈ `250,000 B` raw before border padding) and **4× `128³` global distance-field clipmaps**, without specifying fixed atlas dimensions, clipmap texel format, or tile-buffer sizes. The table below evaluates two **assumed illustrative Godot configuration variants** (Conservative vs. Large Open-World) using exact binary arithmetic on those assumed dimensions:

| Resource | Assumed Format & Dimensions | Memory (MiB) | Notes |
| :--- | :--- | ---: | :--- |
| Per-mesh SDF 3D atlas (Conservative variant) | `R16_SFLOAT`, assumed `256×256×512` | `64.0` | Assumed dims (not in Wright/bank). Uniform grid packing of `52³` bricks (`50³` + 1-texel pad = `274.6 KiB` each) fits `4×4×9 = 144` meshes before allocator fragmentation (`250,000 B` / `244.1 KiB` raw per `50³` mesh in bank §1) |
| Per-mesh SDF 3D atlas (Large Open-World variant) | `R16_SFLOAT`, assumed `512×512×512` | `256.0` | Assumed upper-cap streaming atlas; uniform grid packing of `52³` bricks fits `9×9×9 = 729` meshes before fragmentation |
| Global distance-field clipmaps (4 cascades) | Assumed `R16_SFLOAT`, `4 × 128³` | `16.0` | Bank §1 specifies `4 × 128³` (FP16 is stated only for mesh volumes); `8.0 MiB` if quantized to `R8_UNORM` (loses interior sign & sub-voxel accuracy) |
| Half-res AO + bent normal (current + history) | `RGBA16F`, `960×540 × 2` | `7.9` | `8,294,400 B` (`7.91 MiB`); temporal reconstruction buffer + ping-pong |
| Full-res upsampled AO + bent normal | `RGBA8` (`7.91 MiB`, Conservative variant) or `RGBA16F` (`15.82 MiB`, Large variant), `1920×1080` | `7.9` / `15.8` | Format variant choice (`RGBA8` oct/xyz normal + AO vs. `RGBA16F`) |
| Screen-tile object cull lists + object metadata SSBO | `uint16`/`uint32` tile lists + per-instance transform/bounds | `2.0` / `4.0` | **Planning estimate** (unsourced; depends on tile size and max active rigid SDF instances) |
| **Total DFAO VRAM (Conservative / Large variant)** | — | **`~97.8` / `~299.7 MiB`** | **Two distinct assumed config variants** (`64 + 16 + 7.9 + 7.9 + 2.0` vs. `256 + 16 + 7.9 + 15.8 + 4.0`), **dominated by the assumed mesh SDF atlas** |

#### B. Godot's Existing `SDFGI` Budget (`Environment` Default: `sdfgi_cascades = 4` vs. `6`-Cascade Config)

`scene/resources/environment.h:160` defaults `sdfgi_cascades = 4` (range `1–8`, `scene/resources/environment.cpp:1568`). Although `gi.h:663` initializes `int num_cascades = 6;`, `GI::SDFGI::create` (`gi.cpp:419`) immediately overwrites it with `environment_get_sdfgi_cascades(p_env)`. Both the **4-cascade default** and the **6-cascade** configuration are shown below (`cascade_size = 128`, `history_size = 30`, `solid_cell_ratio = 0.25`):

| Resource (`gi.cpp` line) | Format & Dimensions | 4 Cascades (Default, MiB) | 6 Cascades (MiB) |
| :--- | :--- | ---: | ---: |
| `cascade.sdf_tex` (`:434, 552`) | `R8_UNORM`, `128³ × N` | `8.0` | `12.0` |
| `cascade.light_data` (`:481, 554`) | `R32_UINT` / `E5B9G9R9`, `128³ × N` | `32.0` | `48.0` |
| `cascade.light_aniso_0_tex` (`:486, 556`) | `R8G8B8A8_UNORM`, `128³ × N` | `32.0` | `48.0` |
| `cascade.light_aniso_1_tex` (`:488, 557`) | `R8G8_UNORM`, `128³ × N` | `16.0` | `24.0` |
| `cascade.solid_cell_buffer` (`:429, 589`) | `16 B × (128³ × 0.25) × N` | `32.0` | `48.0` |
| `cascade.lightprobe_history_tex` (`:503, 579`) | `RGBA16_SINT` (`8 B`), `289 × 272 × 30 × N` | `72.0` | `108.0` |
| `cascade.lightprobe_average_tex` (`:507, 583`) | `RGBA32_SINT` (`16 B`), `289 × 272 × N` | `4.8` | `7.2` |
| Shared `occlusion_data` (`:474–478, 542`) | `R16_UINT` / `RGBA4`, `256 × 128 × (128 × N)` | `32.0` | `48.0` |
| Shared `lightprobe_data` (`:516–524`) | `R32_UINT` / `E5B9G9R9`, `(289×8) × (17×8) × (2N)` | `9.6` | `14.4` |
| Shared `ambient_texture` (`:531–537`) | `RGBA16F`, `289 × 17 × N` | `0.15` | `0.22` |
| Shared voxelization / JFA / scroll scratch (`:442–471, 510–511`) | `render_albedo` (`4.0`) + `emission` (`8.0`) + `aniso` (`8.0`) + `geom_facing` (`8.0`) + `occlusion[8]` (`16.0`) + `sdf[2]` (`16.0`) + `sdf_half[2]` (`2.0`) + probe scroll (`19.2`, `20,123,648 B`) | `81.2` | `81.2` |
| Screen GI buffers (`GI::process_gi`, `:4008–4009`) | `RGBA16F × 2` (`ambient` + `reflection`), 1080p half-res (full-res: `31.6`) | `7.9` | `7.9` |
| **Total `SDFGI` VRAM (half-res GI)** | Excludes small per-cascade `lights_buffer` / `cascades_ubo` (< 1 MiB) | **`~327.6 MiB`** | **`~446.9 MiB`** |
| **Total `SDFGI` VRAM (full-res GI)** | Excludes small per-cascade `lights_buffer` / `cascades_ubo` (< 1 MiB) | **`~351.3 MiB`** | **`~470.6 MiB`** |

#### C. Godot's Existing `VoxelGI` & `SSAO`/`SSIL` Budgets (1080p, Default `half_size` Mode)

| System | Key Buffers (`gi.cpp`, `ss_effects.cpp`) | Memory (MiB) |
| :--- | :--- | ---: |
| **`VoxelGI` (per active volume)** | Verified fixed 3D textures when `octree_size = 128³` (configurable per volume): `R8_UNORM` `sdf_texture` (`2.0 MiB`, `gi.cpp:104–116`) + `RGBA8` mipmapped radiance `texture` (`9.1 MiB`, `gi.cpp:2640–2649`). Plus scene-dependent sparse buffers: `octree_buffer` (`32 B/node`) + `data_buffer` (`16 B/node`, where `cell_count = p_octree_cells.size() / 32`, `gi.cpp:94–102`), `write_buffer` (`16 B × sum(level_counts)`, `gi.cpp:2655–2660`), and per-level `dynamic_maps` | **`11.1 MiB` fixed 3D textures @ `128³` + scene-dependent sparse octree/dynamic buffers** |
| **`SSAO` (1080p, default `ssao_half_size = true`)** | Shared `RB_LINEAR_DEPTH` (`R16F`, `960×540`, 4 layers, 5 mips = `5.3 MiB`) + quarter-res `R8G8` 4-layer `RB_DEINTERLEAVED`/`PONG` (`480×270 × 4 × 2` = `2.0 MiB`) + eighth-res `R8` `RB_IMPORTANCE_MAP`/`PONG` (`240×135 × 2` = `0.06 MiB`) + full-res `R8` `RB_FINAL` (`1920×1080` = `2.0 MiB`, `ss_effects.cpp:549, 1136–1159`) | **`~9.3 MiB`** (`~4.0 MiB` excl. shared depth) |
| **`SSIL` (1080p, default `ssil_half_size = true`)** | `RB_LAST_FRAME` (`RGBA16F`, `1920×1080`, 6 mips = `21.1 MiB`) + `RB_FINAL` (`RGBA16F`, `1920×1080` = `15.8 MiB`) + quarter-res `RGBA16F` 4-layer deinterleaved/pong (`480×270 × 4 × 2` = `7.9 MiB`) + `R8` edges/importance (`0.55 MiB`, `ss_effects.cpp:419, 721–753`) | **`~45.4 MiB`** (`~50.6 MiB` incl. shared depth) |

**VRAM Takeaway:** Running DFAO (estimated `~97.8 MiB` Conservative / `~299.7 MiB` Large variant) *on top of* `SDFGI` pushes GI/AO VRAM to **`~425–627 MiB`** at the default 4 cascades (**`~545–747 MiB`** at 6 cascades) before textures, shadow maps, and framebuffers — untenable on 4–6 GiB GPUs and Steam Deck-class APUs. DFAO only makes VRAM sense as a **replacement for `SDFGI` in sky-dominated scenes** (where DFAO + SSAO totals `~107–309 MiB`, lower than `SDFGI`'s `~327.6 MiB` default / `~446.9 MiB` 6-cascade footprint) or with an aggressive mesh-atlas cap (`<= 64 MiB`).

### 2.3 Frame-Time Breakdown & Hardware Scaling

Wright (2015) reports **3.44 ms on AMD Radeon HD 7870** (1080p; public GPU spec: ~2.56 TFLOPS FP32, 153.6 GB/s, not cited in the bank derivation) and **3.7 ms on PS4** (public GPU spec: ~1.84 TFLOPS, 176 GB/s) under presentation test conditions. Individual rounded pass timings from `vault/derivations/distance_field_ambient_occlusion.md` are shown alongside **unmeasured planning extrapolations** for modern hardware (no modern GPU was benchmarked):

| Pass | HD 7870 (1080p, Wright 2015 — Sourced) | Share of Total | Bottleneck | Unmeasured Projection: Mid-Range Desktop (e.g. RTX 3060 / RX 6600, 1440p) | Unmeasured Projection: Handheld iGPU (e.g. Steam Deck / RDNA2, 800p–1080p) |
| :--- | ---: | ---: | :--- | ---: | ---: |
| Object frustum culling | `0.03 ms` | 0.9% | Compute / AABB test | `~0.01 ms` | `~0.02 ms` |
| Compute normal | `0.23 ms` | 6.7% | Depth bandwidth | `~0.08 ms` (skip if reading Godot's `normal_roughness_buffer`) | `~0.12 ms` (skip with `normal_roughness_buffer`) |
| Build tile list | `0.29 ms` | 8.4% | Tile-vs-OBB / atomics | `~0.12 ms` | `~0.25 ms` |
| **Trace object cones (9 cones)** | **`1.68 ms`** | **48.8%** | **3D texture cache + divergent loops** | **`~0.65–1.10 ms`** | **`~1.40–2.20 ms`** |
| Trace global field (4 clipmaps) | `0.29 ms` | 8.4% | 3D texture sampling | `~0.12–0.20 ms` | `~0.25–0.40 ms` |
| Combine cones | `0.14 ms` | 4.1% | ALU / BW | `~0.05 ms` | `~0.10 ms` |
| Geometry-aware upsample | `0.17 ms` | 4.9% | Depth/normal bilateral | `~0.08 ms` | `~0.15 ms` |
| Update history (temporal) | `0.31 ms` | 9.0% | Motion reprojection + clamp | `~0.14 ms` | `~0.25 ms` |
| Upsample AO | `0.31 ms` | 9.0% | Full-res bilateral | `~0.15 ms` | `~0.25 ms` |
| **Total (reported / projected)** | **`3.44 ms`** (PS4: `3.7 ms`) | **100%** | **~50% in object cone trace** | **`~1.3–2.0 ms`** (1440p; assumes `Compute normal` skipped via `normal_roughness_buffer`) | **`~2.6–3.6 ms`** (800p–1080p; assumes `Compute normal` skipped via `normal_roughness_buffer`) |

> **Critical Scaling Caveat:** The `Trace object cones` pass (`1.68 ms`, ~49% of total) is **3D texture-cache and warp-divergence bound**, not pure FP32 ALU bound. Consequently, the unmeasured projections above assume it scales closer to memory-bandwidth / L1-texture-cache throughput (roughly ~2–3× from HD 7870 to RTX 3060) than raw TFLOPS (roughly ~5×), while 1440p has 1.78× more pixels than 1080p. Note also that Godot Forward+ already writes `normal_roughness_buffer` during the depth prepass when GI/SSAO is active (`render_forward_clustered.cpp:2081, 2591`), which eliminates the `0.23 ms` normal-reconstruction pass — **but** enabling `normal_roughness_buffer` or `PRE_OPAQUE` depth reads **collapses the 4-tier partial depth prepass** (`render_forward_clustered.cpp:2081`, `!ce_pre_opaque_depth && !ce_needs_normal_roughness`), adding hidden basepass/prepass cost on scenes using PR #36's partial prepass.

### 2.4 Quality Trade-offs vs. `SDFGI` + `SSAO`

- **Where DFAO wins:**
  - **Dynamic rigid occluders:** Moving crates, vehicles, doors, and destructible walls cast smooth sky occlusion immediately with **zero runtime rebaking for rigid transforms** or cascade revoxelization stalls (after offline mesh SDF baking per §4.2, and subject to §3.1 thin-feature limits).
  - **True bent normals:** Directional sky IBL sampling along the bent normal + spherical-cap specular occlusion (`scene_forward_clustered.glsl:2365–2395`) eliminates the "glowing dark interior" / light-leaking artifacts common with scalar SSAO.
  - **No probe-grid light leaking:** Tracing per-pixel (at half-res) directly against mesh SDFs avoids `SDFGI`'s `17³` probe spacing and 4-bit `occlusion_texture` quantization (`gi.cpp:476, sdfgi_preprocess.glsl:976`).
- **Where `SDFGI` / `VoxelGI` win:**
  - **Multi-bounce colored GI:** DFAO is **sky occlusion only** (uncolored visibility + bent normal, no emissive meshes, no colored diffuse bounce, no dynamic local-light indirect bounce). `SDFGI` and `VoxelGI` provide full colored diffuse + specular indirect bounce.
  - **Zero per-mesh asset baking:** `SDFGI` voxelizes arbitrary scene geometry on the GPU on demand; DFAO requires offline/background SDF generation per `Mesh` resource and disk/VRAM storage.

---

## 3. Technical Limits & Mitigations

### 3.1 Thin-Feature Loss

- **Root Cause:** A dense `50³` FP16 mesh SDF over a 10 m building has `~20 cm` voxel spacing; walls, railings, trim, or cardboard-thin props thinner than ~1.5–2 voxels either vanish or fail Wright's backface-majority inside/outside classification (`> 50%` backface ray hits = interior, `distance_field_ambient_occlusion.md` §5). In the `4 × 128³` global clipmaps (the bank derivation gives `4 × 128³` clipmaps and `~10 m` near-field cone range without fixed clipmap extents), outer cascades cover progressively larger world volumes at coarser voxel spacing, so thin features disappear even faster.
- **Comparison with Godot `SDFGI`:** Godot's `SDFGI` suffers from the *same* voxel-grid thin-feature loss (`128³` unsigned `R8_UNORM` cascades, `gi.cpp:434`), worsened by its half-size `64³` JFA initialization (`gi.cpp:2223–2295`) and lack of interior sign.
- **Mitigations:**
  1. **Adaptive per-mesh resolution** scaled by surface area / bounding-box extent (`16³` to `64³` capped, with non-cubic aspect-ratio-preserving dimensions, e.g., `64×16×64` for flat roofs/floors).
  2. **Open-surface / two-sided flag** during SDF generation (store unsigned distance + thickness bias instead of flipping sign on non-watertight shells).
  3. **Near-field `SSAO` handoff:** Keep Godot's existing `SSAO` (or GTAO) active for `0.0–1.5 m` micro-occlusion and blend `min(ssao, dfao)` so thin props and contact crevices remain grounded.

### 3.2 Moving-Geometry Update Strategy

- **Two-Tier Strategy (Wright 2015):**
  1. **Near-field (`0–10 m`, Object Cone Trace):** Rigid moving `MeshInstance3D`s require **zero SDF rebaking**. Only their world-to-local transform (`mat3x4` + uniform scale) and world AABB are updated in the per-frame instance SSBO; the `Build tile list` compute pass bins them into screen tiles, and `Trace object cones` transforms each cone sample into the mesh's local SDF atlas space.
  2. **Mid/Far-field (`> 10 m`, 4× `128³` Global Clipmaps):** Composited by splatting mesh SDFs (`min(global_d, mesh_d)`) into dirty sub-volumes of the `128³` clipmaps:
     - **Camera movement:** Toroidal/scrolling clipmap update (analogous to Godot's `SDFGI::update` dirty-slab logic in `gi.cpp:1194–1249`, but splatting pre-baked mesh SDFs instead of rasterizing triangles + running Jump Flood: 6 half-size `64³` JFA passes at `step_size` 32→1 + upscale + 1 full-size `128³` fixup pass, `gi.cpp:2230–2295`).
     - **Dynamic rigid movement:** Invalidate only the union of the moved object's previous-frame and current-frame AABBs (throttled to a per-frame voxel-update budget, e.g., 1–2 dirty tiles/frame, excluding fast-moving small dynamic props from the global clipmap so they participate only in the object-cone pass).
- **Why this beats `SDFGI` for dynamic rigid scenes:** `SDFGI::render_region` (`gi.cpp:2065–2387`) must re-rasterize triangles into `render_albedo`/`render_geom_facing` and run multi-pass Jump Flood (`PRE_PROCESS_JUMP_FLOOD_*`, `gi.cpp:2230–2295`) for an entire cascade whenever `dirty_volume > safe_volume / 2` — i.e., when dirty regions exceed **⅓ of the total cascade volume** (`gi.cpp:1243–1246`; the code comment loosely says "more than half"), which is why `SDFGI` excludes dynamic objects altogether (gated on `FLAG_USES_BAKED_LIGHT` at `renderer_scene_cull.cpp:3336–3337`).

### 3.3 Two-Sided Foliage Handling

- **Problem:** Alpha-tested leaves/grass cards are open, zero-thickness, two-sided surfaces. Baking them as solid closed SDFs produces blobby black silhouettes and severe self-occlusion; omitting them leaves forests flat and unoccluded.
- **Mitigations (Wright 2015 & Godot-specific):**
  1. **Partial occlusion (`two_sided_occlusion_scale`):** Flag foliage meshes (`CULL_DISABLED` / alpha-scissor materials) during SDF bake so cone tracing caps their maximum per-step occlusion contribution to a tunable partial scale (e.g., proposed `0.5–0.75` instead of `1.0`; bank §2/§5 specifies partial occlusion without a fixed constant) and skips interior sign termination.
  2. **Conservative-depth / distance bias:** Offset the SDF surface outward or clamp minimum distance on foliage cards so back-facing/coplanar leaves do not self-shadow their own shaded side.
  3. **Distance-field LOD proxy:** Generate the mesh SDF from a simplified canopy/crown proxy (or `shadow_mesh` / coarse LOD in `MeshStorage::Mesh::shadow_mesh`, `mesh_storage.h:173`) rather than individual leaf quads.
  4. **Wind / WPO animation:** Vertex-shader wind displacement is invisible to static mesh SDFs; restrict foliage DFAO to low-frequency canopy occlusion and rely on `SSAO` + per-vertex baked AO for high-frequency leaf flutter.

### 3.4 Non-Uniform Scaling, Skinning, and Deformation

| Transform / Deformation Type | Failure Mode in Standard Mesh SDF | Mitigation |
| :--- | :--- | :--- |
| **Non-uniform scaling** (e.g., `(1, 4, 1)` pillar) | Transforming a query point by `inv(M)` distorts Euclidean distances; `d_local * min(scale)` underestimates distance (extra cone steps) while `d_local * max(scale)` overestimates (light leaking / missed hits). | For moderate aspect ratios (`max/min <= 2.0`), scale returned local distance by `min(sx, sy, sz)` (conservative lower bound). For extreme non-uniform scales (`> 2.0`), either bake a dedicated scaled SDF instance or fall back to global-clipmap splatting with conservative bounds. |
| **Skeletal skinning** (`Mesh::has_bone_weights`, `mesh_storage.h:162`) | Static bind-pose SDF does not follow animated limbs/torsos. | **Capsule proxy AO** (attach analytic capsules to `Skeleton3D` bones and evaluate analytic cone-vs-capsule occlusion in a lightweight pass) + `SSAO` for fine folds. Never bake per-frame mesh SDFs for skinned characters. |
| **Blend shapes / morphs / WPO** (`Mesh::blend_shape_count`, `mesh_storage.h:156`) | Rest-pose SDF diverges from deformed surface. | Exclude heavily deforming meshes from DFAO casters; rely on `SSAO` (and screen-space contact shadows) for unsupported casters (`distance_field_ambient_occlusion.md` §5). |

### 3.5 Renderer Feasibility: Forward+ vs. Mobile vs. Compatibility (GLES3)

| Renderer | Feasibility | Concrete Codebase Constraints |
| :--- | :---: | :--- |
| **Forward+ (`RenderForwardClustered`)** | **Feasible** | Full compute pipeline, `normal_roughness_buffer`, resolved depth, `ao_buffer`, `CompositorEffect` all 5 hooks (`render_forward_clustered.cpp:2554–2975`), `COMPOSITOR_EFFECT_FLAG_SUPPRESS_BUILTIN_GI` (`:1870`). Main caveat: reading depth/normal before opaque disables partial depth prepass (`:2081`). |
| **Mobile (`RenderForwardMobile`)** | **Not Recommended (High Cost / TBDR Hazard)** | Mobile has **no** `SDFGI` (`render_forward_mobile.cpp:1902–1904`), **no** `SSAO`/`SSIL` (Mobile `_pre_opaque_render` at `:802–860` runs shadows only with no `ss_effects` calls, and `scene_forward_mobile.glsl` has no `ao_buffer`), and no `normal_roughness_buffer` prepass. While PR #28 wired all 5 `CompositorEffect` hooks (`:1198–1458`), running a DFAO pass at `POST_OPAQUE`/`POST_SKY` forces a **TBDR subpass resolve/store**, and MSAA resolved depth is explicitly unsupported (`:928–930`). Furthermore, 9-cone 3D-texture tracing (projected `1.4–2.2 ms` even on RDNA2 iGPUs) plus `~98+ MiB` of 3D FP16 textures exceeds mobile thermal and memory budgets. If sky occlusion is needed on Mobile, **global-clipmap-only** (no per-object cone loop) or **lightmap + baked vertex/bent-normal AO** is far more appropriate. |
| **Compatibility (`GLES3`)** | **Infeasible** | OpenGL ES 3.0 / WebGL 2 has no compute shaders, no `RenderingDevice`, no `CompositorEffect`, and no `R16F` 3D image load/store. |

---

## 4. Concrete Integration Blueprint & Phased Prototype Plan (If Pursued)

If a future project or milestone decides to prototype DFAO for Godot Forward+, the architecture below minimizes core risk while staying aligned with Godot's `RenderingDevice` and `RendererRD` patterns.

### 4.1 Core Data Structures

1. **Per-Mesh SDF Metadata (`MeshStorage::Mesh`, `servers/rendering/renderer_rd/storage_rd/mesh_storage.h:156–179`):**
   ```cpp
   struct DistanceFieldData {
       Vector3i resolution;        // e.g. 32..64 per axis (aspect-ratio scaled, +1 border texel)
       AABB local_bounds;          // padded mesh-space AABB
       Vector3i atlas_offset;      // allocation coordinate in 3D FP16 atlas
       float distance_bias = 0.0f; // conservative offset for two-sided foliage
       uint32_t flags = 0;         // bit 0: two_sided, bit 1: valid, bit 2: streaming
       uint32_t atlas_page = 0;
   };
   ```
   - Stored optionally on `ImporterMesh` / `ArrayMesh` (serialized as compressed `R16_SFLOAT` or quantized `R8_SNORM` + `[min_d, max_d]` range on disk, expanded to `R16_SFLOAT` in the GPU 3D atlas).
2. **GPU 3D Mesh SDF Atlas & Global Clipmaps (Proposed Layout):**
   - **Mesh SDF Atlas:** Single `RD::TEXTURE_TYPE_3D` (`DATA_FORMAT_R16_SFLOAT`, proposed configurable `256×256×512` = 64 MiB up to `512×512×512` = 256 MiB) managed by a 3D bin-packing / brick-slab allocator.
   - **Global Clipmaps:** `4 × 128³` `RD::TEXTURE_TYPE_3D` (proposed `DATA_FORMAT_R16_SFLOAT`, 16 MiB total; or `R8_UNORM` at 8 MiB) with toroidal/scrolling camera-centered offsets and a dirty-AABB update queue.
3. **Per-Frame Instance & Tile-Cull Buffers (SSBOs):**
   - `DFAOObjectData` (64 B aligned): `mat3x4 world_to_local`, `vec4 local_bounds_min_scale`, `vec4 local_bounds_max_flags`, `vec4 atlas_uv_scale_bias`.
   - Screen-tile cull list (at 16×16 full-res = 8×8 half-res tiles): `tile_object_counts[]` + `tile_object_indices[]`.

### 4.2 `RenderingServer` & Offline/Async Baking Hooks

- **Editor Import (`ResourceImporterScene` / `Mesh`):** Opt-in `meshes/generate_distance_field` import flag (default `false`), with `distance_field_resolution_scale` and `two_sided_foliage` toggle.
- **Baker Implementation (Proposal):** Compute-shader or CPU BVH — Godot already embeds **Embree** in `modules/raycast/` (`raycast_occlusion_cull.h/.cpp`) and `thirdparty/embree/` for occlusion culling, which could be reused for an offline DFAO baker — casting probe rays per voxel to compute minimum surface distance and apply Wright's `> 50%` backface-hit inside/outside classification (`distance_field_ambient_occlusion.md` §5; ray count is a baker quality tuning parameter not fixed by the derivation).
- **`RenderingServer` API (if promoted to core):**
  - `mesh_set_distance_field(RID p_mesh, const Vector3i &p_res, const AABB &p_bounds, const PackedByteArray &p_fp16_data, uint32_t p_flags)`
  - `environment_set_dfao(...)` or `SkyOcclusion` sub-section in `Environment` resource.

### 4.3 `CompositorEffect` Plugin vs. Core `RendererRD::GI` Hook

| Integration Point | Mechanism | Pros | Cons |
| :--- | :--- | :--- | :--- |
| **Plugin Path (`GDExtension` + `CompositorEffect`)** | Run DFAO compute passes in `PRE_OPAQUE` (after depth/normal prepass) or `POST_OPAQUE`. Write AO + bent normal to a plugin-owned texture. | Zero core shader bloat; fast iteration; works with `COMPOSITOR_EFFECT_FLAG_SUPPRESS_BUILTIN_GI`. | Cannot easily feed the bent normal into `scene_forward_clustered.glsl`'s sky IBL lookup (`:1817`) and specular occlusion (`:2365–2395`) during the opaque basepass without a core shader hook; `POST_OPAQUE` can only approximate sky darkening post-hoc (cannot re-evaluate IBL along bent normal accurately without albedo/roughness/specular separation). |
| **Hybrid Minimal Core Hook (Recommended if Prototyping)** | Keep SDF baking, atlas, clipmaps, and 9-cone tracing in a `GDExtension` `CompositorEffect` (`PRE_OPAQUE`), and add **one** optional `RenderSceneBuffersRD` texture slot (`RB_TEX_SKY_OCCLUSION` = `RGBA16F`: `rgb = bent_normal`, `a = sky_ao`) read in `scene_forward_clustered.glsl:1759` and `:2365`. | Preserves full PBR correctness (bent-normal sky IBL + Oat & Sander specular occlusion + Jimenez multi-bounce AO) with <100 lines of core C++/GLSL. | Requires `PRE_OPAQUE` depth + normal prepass (disables 4-tier partial prepass at `render_forward_clustered.cpp:2081`). |
| **Full Core `RendererRD::GI` Integration** | Add `GI::DFAO` alongside `GI::SDFGI` in `gi.{h,cpp}`, dispatch in `_pre_opaque_render` alongside `_process_ssao` (`render_forward_clustered.cpp:1759, 2591`). | Native `Environment` UX, automatic `RendererSceneCull` instance sync, VRS/multiview parity. | High permanent maintenance burden across `MeshStorage`, `ImporterMesh`, `RenderingServer`, and Forward+ shader variants; overlaps with Phase 3.1 HWRT. |

### 4.4 Phased Prototype Plan (Planning Estimates & Proposed Gates)

*(Durations and go/no-go thresholds below are engineering planning estimates / proposed acceptance gates, not measured results.)*

1. **Phase A — Global-Clipmap-Only Sky Occlusion Prototype (Est. 1–2 weeks, Low Risk):**
   - Before building a per-mesh SDF atlas, test **9-cone bent-normal sky occlusion** tracing Godot's **existing `SDFGI` `128³` cascades** (`sdf_cascades[0..3]`) in a standalone `CompositorEffect` or experimental `gi.glsl` toggle.
   - Measures real-world bent-normal quality gain, specular-occlusion improvement (`scene_forward_clustered.glsl:2365–2395`), and half-res bilateral/temporal cost on target hardware with **zero new 3D atlas/clipmap VRAM** (requiring only the half-res AO/bent-normal screen targets, `~7.9 MiB` @ 1080p) and **zero asset baking**.
2. **Phase B — Offline Mesh SDF Baker & `GDExtension` DFAO Plugin (Est. 3–4 weeks):**
   - Add an `EditorImportPlugin` (e.g., reusing Embree from `modules/raycast/` or a compute baker) producing dense FP16 mesh SDFs + 3D atlas upload.
   - Implement the full Wright (2015) 9-pass compute pipeline (frustum cull → tile list → 9-cone object trace → 4-clipmap global trace → combine → temporal history → bilateral upsample) in a `GDExtension` `CompositorEffect` using the minimal `RB_TEX_SKY_OCCLUSION` hook.
   - Benchmark GPU timestamps (RenderDoc / RGP / Nsight) at 1080p & 1440p on mid-range desktop and handheld iGPU against `SDFGI` + `SSAO` and `SSAO` + `SSIL`.
3. **Phase C — Proposed Go / No-Go Gate for Core Promotion:**
   - **Promote to core `RendererRD::GI` ONLY IF** measured prototype benchmarks satisfy these proposed gates: (a) total DFAO frame time `<= 1.5 ms` at 1440p on mid-range desktop (`<= 2.5 ms` at 1080p on handheld), (b) atlas VRAM `<= 128 MiB` on representative outdoor scenes, (c) two-sided foliage & thin-wall artifacts are acceptable without excessive per-asset tuning, **and** (d) Phase 3.1 HWRT sky occlusion is not already covering the target hardware tier.
   - Otherwise, keep DFAO as an optional `GDExtension` plugin and focus core GI work on `SDFGI` optimization (e.g., reducing `lightprobe_history_tex`'s `72.0 MiB` default 4-cascade / `108.0 MiB` 6-cascade footprint, adding bent-normal output to `SSAO`/GTAO) and Phase 3.1 HWRT BLAS/TLAS scene sync.
