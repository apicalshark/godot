# Phase 1 GPU Verification & Benchmark Harness (Issue #45)

This directory provides a reproducible local-GPU benchmark and visual parity harness for the Phase 1 rendering upgrades (PRs `#34`, `#35`, `#36`):

1. **DecalData (`#34`)**: 288 overlapping clustered decals GPU timing stress test + visual parity scene (Identity, Rotated 45°, Mirror X, Mirror Y, Mirror XYZ, and Sheared Parent).
2. **ClusterBuilderRD (`#35`)**: 128 dynamic omni/spot lights (including frustum-edge and near-plane lights) across 1080p, 1440p, and 4K with per-frame GPU/CPU timestamp reporting.
3. **Hi-Z Occlusion Culling (`#36`)**: 1,024 high-poly spheres behind a large occluder wall comparing GPU Hi-Z vs CPU Embree occlusion + basepass timings, a fast-turn (120°) & 20 m teleportation camera-cut popping check, and a TAA motion-pass end-to-end check.

---

## 1. Headless C++ `RenderingDevice` GPU Dispatch Tests

Run the automated GPU compute dispatch verification suite (executes real Vulkan/Lavapipe compute dispatches when a Vulkan ICD is present, and gracefully skips otherwise):

```bash
./bin/godot.linuxbsd.editor.x86_64 --headless --test --tc="*Phase1GPU*"
```

On Linux headless machines without a physical GPU, install Mesa Lavapipe (`mesa-vulkan-drivers`) to execute the real SPIR-V compute shaders (`decal_data_inc.glsl`, `cluster_mark.glsl`, `cluster_compact.glsl`, `cluster_cull.glsl`, `hiz_downsample.glsl`, `hiz_cull.glsl`) end-to-end on the CPU Vulkan driver.

---

## 2. Local Hardware GPU Benchmark & Visual Parity Runs

Software Lavapipe validates shader correctness, but hardware GPU timings must be collected on a target Vulkan Forward+ GPU.

### Run All Suites (1080p, 1440p, 4K)

```bash
./bin/godot.linuxbsd.editor.x86_64 \
  --path misc/benchmarks/phase1_gpu_verification \
  -- --suite=all --res=1080p,1440p,4k --frames=120 --screenshots
```

### Run Individual Suites

```bash
# DecalData: 288 overlapping decals + mirrored/sheared visual parity captures
./bin/godot.linuxbsd.editor.x86_64 \
  --path misc/benchmarks/phase1_gpu_verification \
  -- --suite=decal --res=1080p --frames=120 --screenshots

# ClusterBuilderRD: 128 omni+spot lights at 1080p, 1440p, and 4K
./bin/godot.linuxbsd.editor.x86_64 \
  --path misc/benchmarks/phase1_gpu_verification \
  -- --suite=cluster --res=1080p,1440p,4k --frames=120

# Hi-Z: CPU Embree baseline (default project.godot has gpu_hiz_culling/enable=false)
./bin/godot.linuxbsd.editor.x86_64 \
  --path misc/benchmarks/phase1_gpu_verification \
  -- --suite=hiz --hiz-mode=embree --res=1080p --frames=120 --screenshots
```

To benchmark **GPU Hi-Z** vs **CPU Embree**, set `occlusion_culling/gpu_hiz_culling/enable=true` in `misc/benchmarks/phase1_gpu_verification/project.godot` (or via Project Settings) and re-run with `--suite=hiz --hiz-mode=gpu`.

### Output & Screenshots

- Console prints `[RESULT]` lines with GPU avg / p50 / p95 ms (`RenderingServer.viewport_get_measured_render_time_gpu`), CPU avg ms, and visible draw call count.
- When `--screenshots` is passed, PNG captures are written to `user://phase1_captures/` (the full path is printed to stdout).
- Record hardware GPU measurements and parity observations on GitHub issue `#45`.
