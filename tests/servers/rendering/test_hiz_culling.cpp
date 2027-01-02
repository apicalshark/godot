/**************************************************************************/
/*  test_hiz_culling.cpp                                                  */
/**************************************************************************/
/*                         This file is part of:                          */
/*                             GODOT ENGINE                               */
/*                        https://godotengine.org                         */
/**************************************************************************/
/* Copyright (c) 2014-present Godot Engine contributors (see AUTHORS.md). */
/* Copyright (c) 2007-2014 Juan Linietsky, Ariel Manzur.                  */
/*                                                                        */
/* Permission is hereby granted, free of charge, to any person obtaining  */
/* a copy of this software and associated documentation files (the        */
/* "Software"), to deal in the Software without restriction, including    */
/* without limitation the rights to use, copy, modify, merge, publish,    */
/* distribute, sublicense, and/or sell copies of the Software, and to     */
/* permit persons to whom the Software is furnished to do so, subject to  */
/* the following conditions:                                              */
/*                                                                        */
/* The above copyright notice and this permission notice shall be         */
/* included in all copies or substantial portions of the Software.        */
/*                                                                        */
/* THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND,        */
/* EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF     */
/* MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. */
/* IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY   */
/* CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT,   */
/* TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE      */
/* SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.                 */
/**************************************************************************/

#include "tests/test_macros.h"

TEST_FORCE_LINK(test_hiz_culling)

#ifdef FORWARD_RD_ENABLED

#include "core/io/file_access.h"
#include "core/math/aabb.h"
#include "core/math/math_funcs.h"
#include "core/math/projection.h"
#include "core/math/transform_3d.h"
#include "core/math/vector3.h"

#include "modules/modules_enabled.gen.h"
#ifdef MODULE_GLSLANG_ENABLED
#include "modules/glslang/shader_compile.h"
#endif
#include "servers/rendering/renderer_rd/forward_clustered/hiz_culling_rd.h"
#include "servers/rendering/renderer_rd/storage_rd/render_scene_buffers_rd.h"

namespace TestHiZCulling {

using RendererRD::HiZCullingRD;

static Vector<Vector<float>> build_cpu_hiz_pyramid(const Vector<float> &p_mip0, const Size2i &p_size) {
	Vector<Vector<float>> mips;
	uint32_t mip_count = HiZCullingRD::compute_hiz_mipmap_count(p_size);
	mips.resize(mip_count);
	mips.write[0] = p_mip0;

	int src_w = p_size.x;
	int src_h = p_size.y;
	for (uint32_t m = 1; m < mip_count; m++) {
		int dst_w = MAX(1, src_w >> 1);
		int dst_h = MAX(1, src_h >> 1);
		Vector<float> dst;
		dst.resize(dst_w * dst_h);
		const float *src_ptr = mips[m - 1].ptr();
		float *dst_ptr = dst.ptrw();
		for (int y = 0; y < dst_h; y++) {
			for (int x = 0; x < dst_w; x++) {
				dst_ptr[y * dst_w + x] = HiZCullingRD::downsample_hiz_2x2_reverse_z(src_ptr, src_w, src_h, x, y);
			}
		}
		mips.write[m] = dst;
		src_w = dst_w;
		src_h = dst_h;
	}
	return mips;
}

static float project_reverse_z_depth(const Projection &p_proj, float p_view_z) {
	Vector4 clip = p_proj.xform(Vector4(0.0f, 0.0f, p_view_z, 1.0f));
	return clip.z / clip.w;
}

TEST_CASE("[HiZCulling] Mipmap count calculation") {
	CHECK(RenderSceneBuffersRD::compute_hiz_mipmap_count(Size2i(0, 0)) == 0u);
	CHECK(RenderSceneBuffersRD::compute_hiz_mipmap_count(Size2i(1, 1)) == 1u);
	CHECK(RenderSceneBuffersRD::compute_hiz_mipmap_count(Size2i(2, 2)) == 2u);
	CHECK(RenderSceneBuffersRD::compute_hiz_mipmap_count(Size2i(16, 16)) == 5u);
	CHECK(RenderSceneBuffersRD::compute_hiz_mipmap_count(Size2i(1920, 1080)) == 11u);
	CHECK(RenderSceneBuffersRD::compute_hiz_mipmap_count(Size2i(1281, 721)) == 11u);
	CHECK(HiZCullingRD::compute_hiz_mipmap_count(Size2i(1920, 1080)) == RenderSceneBuffersRD::compute_hiz_mipmap_count(Size2i(1920, 1080)));
}

TEST_CASE("[HiZCulling] Reverse-Z min-depth 2x2 downsample with odd dimensions") {
	// Standard 2x2 even reduction: Reverse-Z conservative occluder depth is the MINIMUM (farthest).
	const float even_src[4] = { 0.8f, 0.5f, 0.9f, 0.3f };
	CHECK(Math::is_equal_approx(HiZCullingRD::downsample_hiz_2x2_reverse_z(even_src, 2, 2, 0, 0), 0.3f));

	// Odd width 3x2: must include column x=2 (0.1f) when downsampling to 1x1.
	const float odd_w_src[6] = {
		0.8f, 0.7f, 0.1f,
		0.9f, 0.6f, 0.5f
	};
	CHECK(Math::is_equal_approx(HiZCullingRD::downsample_hiz_2x2_reverse_z(odd_w_src, 3, 2, 0, 0), 0.1f));

	// Odd height 2x3: must include row y=2 (0.15f) when downsampling to 1x1.
	const float odd_h_src[6] = {
		0.8f, 0.7f,
		0.9f, 0.6f,
		0.4f, 0.15f
	};
	CHECK(Math::is_equal_approx(HiZCullingRD::downsample_hiz_2x2_reverse_z(odd_h_src, 2, 3, 0, 0), 0.15f));

	// Odd width and height 3x3: must include corner (2, 2) = 0.05f.
	const float odd_wh_src[9] = {
		0.8f, 0.7f, 0.6f,
		0.9f, 0.6f, 0.5f,
		0.4f, 0.3f, 0.05f
	};
	CHECK(Math::is_equal_approx(HiZCullingRD::downsample_hiz_2x2_reverse_z(odd_wh_src, 3, 3, 0, 0), 0.05f));
}

TEST_CASE("[HiZCulling] Reverse-Z AABB visibility and two-pass disocclusion") {
	// Reverse-Z perspective projection (near = 0.1 -> depth 1.0, far = 100.0 -> depth 0.0).
	Projection proj;
	proj.set_perspective(90.0f, 1.0f, 0.1f, 100.0f);
	// Convert to Vulkan Reverse-Z NDC [0, 1] matching Godot RD's scene projection.
	Projection reverse_z;
	reverse_z.columns[2][2] = -0.5f;
	reverse_z.columns[3][2] = 0.5f;
	Projection view_proj = reverse_z * proj;

	const Size2i hiz_size(16, 16);
	const float wall_depth = project_reverse_z_depth(view_proj, -5.0f);
	REQUIRE(wall_depth > 0.0f);
	REQUIRE(wall_depth < 1.0f);

	// Frame N-1: full-screen occluder wall at z = -5.0.
	Vector<float> prev_mip0;
	prev_mip0.resize(hiz_size.x * hiz_size.y);
	prev_mip0.fill(wall_depth);
	Vector<Vector<float>> prev_hiz = build_cpu_hiz_pyramid(prev_mip0, hiz_size);

	// Object behind the wall (z = -12..-10) must be occluded (culled).
	const AABB behind_wall(Vector3(-0.5f, -0.5f, -12.0f), Vector3(1.0f, 1.0f, 2.0f));
	CHECK_FALSE(HiZCullingRD::test_aabb_visible_reverse_z(behind_wall, view_proj, prev_hiz, hiz_size, true));

	// Object in front of the wall (z = -3..-2) must be visible.
	const AABB in_front_of_wall(Vector3(-0.5f, -0.5f, -3.0f), Vector3(1.0f, 1.0f, 1.0f));
	CHECK(HiZCullingRD::test_aabb_visible_reverse_z(in_front_of_wall, view_proj, prev_hiz, hiz_size, true));

	// Object intersecting the near plane must conservatively stay visible.
	const AABB near_plane_aabb(Vector3(-0.5f, -0.5f, -1.0f), Vector3(1.0f, 1.0f, 1.05f));
	CHECK(HiZCullingRD::test_aabb_visible_reverse_z(near_plane_aabb, view_proj, prev_hiz, hiz_size, true));

	// Object behind camera must conservatively stay visible (never clipped incorrectly).
	const AABB behind_camera_aabb(Vector3(-0.5f, -0.5f, 2.0f), Vector3(1.0f, 1.0f, 1.0f));
	CHECK(HiZCullingRD::test_aabb_visible_reverse_z(behind_camera_aabb, view_proj, prev_hiz, hiz_size, true));

	// Offscreen object: Pass 1 defers (culled with treat_offscreen_as_culled = true),
	// Pass 2 keeps conservatively visible (treat_offscreen_as_culled = false).
	const AABB offscreen_aabb(Vector3(50.0f, 0.0f, -10.0f), Vector3(1.0f, 1.0f, 1.0f));
	CHECK_FALSE(HiZCullingRD::test_aabb_visible_reverse_z(offscreen_aabb, view_proj, prev_hiz, hiz_size, true));
	CHECK(HiZCullingRD::test_aabb_visible_reverse_z(offscreen_aabb, view_proj, prev_hiz, hiz_size, false));

	// Two-Pass disocclusion recovery:
	// In Frame N, the occluder wall moves away, so current Hi-Z contains only background depth (0.0).
	Vector<float> cur_mip0;
	cur_mip0.resize(hiz_size.x * hiz_size.y);
	cur_mip0.fill(0.0f);
	Vector<Vector<float>> cur_hiz = build_cpu_hiz_pyramid(cur_mip0, hiz_size);

	// Pass 1 culled `behind_wall` against `prev_hiz`; Pass 2 re-tests it against `cur_hiz` and recovers it with zero popping.
	bool pass1_visible = HiZCullingRD::test_aabb_visible_reverse_z(behind_wall, view_proj, prev_hiz, hiz_size, true);
	CHECK_FALSE(pass1_visible);
	bool pass2_visible = !pass1_visible && HiZCullingRD::test_aabb_visible_reverse_z(behind_wall, view_proj, cur_hiz, hiz_size, false);
	CHECK(pass2_visible);

	// Sub-rect render_region test: place an occluder wall only in the right half [8..15, 0..15]
	// and background (0.0) in the left half [0..7, 0..15].
	Vector<float> split_mip0;
	split_mip0.resize(hiz_size.x * hiz_size.y);
	for (int y = 0; y < hiz_size.y; y++) {
		for (int x = 0; x < hiz_size.x; x++) {
			split_mip0.write[y * hiz_size.x + x] = (x >= 8) ? wall_depth : 0.0f;
		}
	}
	Vector<Vector<float>> split_hiz = build_cpu_hiz_pyramid(split_mip0, hiz_size);

	// Centered AABB behind wall is visible when rendered into the left-half region (depth 0.0),
	// and occluded when rendered into the right-half region (depth wall_depth).
	CHECK(HiZCullingRD::test_aabb_visible_reverse_z(behind_wall, view_proj, split_hiz, hiz_size, true, Rect2(0, 0, 8, 16)));
	CHECK_FALSE(HiZCullingRD::test_aabb_visible_reverse_z(behind_wall, view_proj, split_hiz, hiz_size, true, Rect2(8, 0, 8, 16)));

	// Sub-rect boundary clamp test: occluder wall in left half [0..7, 0..15] and background (0.0) in right half [8..15, 0..15].
	// A small AABB touching the right edge of the left sub-rect (uv_max.x == 1.0, mip 0) must clamp t_max.x to 7
	// and stay occluded rather than sampling texel x = 8 in the adjacent sub-rect.
	Vector<float> left_wall_mip0;
	left_wall_mip0.resize(hiz_size.x * hiz_size.y);
	for (int y = 0; y < hiz_size.y; y++) {
		for (int x = 0; x < hiz_size.x; x++) {
			left_wall_mip0.write[y * hiz_size.x + x] = (x < 8) ? wall_depth : 0.0f;
		}
	}
	Vector<Vector<float>> left_wall_hiz = build_cpu_hiz_pyramid(left_wall_mip0, hiz_size);
	const AABB right_edge_aabb(Vector3(9.8f, -0.1f, -10.1f), Vector3(0.4f, 0.2f, 0.1f));
	CHECK_FALSE(HiZCullingRD::test_aabb_visible_reverse_z(right_edge_aabb, view_proj, left_wall_hiz, hiz_size, true, Rect2(0, 0, 8, 16)));
}

TEST_CASE("[HiZCulling] Camera cut and temporal history invalidation") {
	Transform3D cam_prev;
	Transform3D cam_cur = cam_prev;
	cam_cur.origin = Vector3(0.2f, 0.0f, 0.0f);
	cam_cur.basis = Basis(Vector3(0.0f, 1.0f, 0.0f), 0.05f);

	Projection proj;
	proj.set_perspective(75.0f, 16.0f / 9.0f, 0.05f, 1000.0f);

	// Smooth frame-to-frame camera motion keeps history valid.
	CHECK_FALSE(HiZCullingRD::detect_camera_cut(true, 10, 9, cam_cur, cam_prev, cam_prev, proj, proj, false, false, 1, 1));

	// Invalid history (e.g. first frame or viewport resize).
	CHECK(HiZCullingRD::detect_camera_cut(false, 10, 9, cam_cur, cam_prev, cam_prev, proj, proj, false, false, 1, 1));

	// Non-consecutive frame gap.
	CHECK(HiZCullingRD::detect_camera_cut(true, 12, 9, cam_cur, cam_prev, cam_prev, proj, proj, false, false, 1, 1));

	// Camera teleport (> 5m).
	Transform3D cam_teleport = cam_prev;
	cam_teleport.origin = Vector3(12.0f, 0.0f, 0.0f);
	CHECK(HiZCullingRD::detect_camera_cut(true, 10, 9, cam_teleport, cam_prev, cam_prev, proj, proj, false, false, 1, 1));

	// Sudden camera snap (> 90 degrees).
	Transform3D cam_snap = cam_prev;
	cam_snap.basis = Basis(Vector3(0.0f, 1.0f, 0.0f), Math::PI * 0.75f);
	CHECK(HiZCullingRD::detect_camera_cut(true, 10, 9, cam_snap, cam_prev, cam_prev, proj, proj, false, false, 1, 1));

	// Projection / FOV jump.
	Projection proj_zoom;
	proj_zoom.set_perspective(25.0f, 16.0f / 9.0f, 0.05f, 1000.0f);
	CHECK(HiZCullingRD::detect_camera_cut(true, 10, 9, cam_cur, cam_prev, cam_prev, proj_zoom, proj, false, false, 1, 1));

	// Perspective <-> Orthographic switch.
	CHECK(HiZCullingRD::detect_camera_cut(true, 10, 9, cam_cur, cam_prev, cam_prev, proj, proj, true, false, 1, 1));

	// View count change (mono <-> stereo).
	CHECK(HiZCullingRD::detect_camera_cut(true, 10, 9, cam_cur, cam_prev, cam_prev, proj, proj, false, false, 2, 1));

	// Stored previous transform mismatch (e.g., camera swapped to a different Camera3D).
	Transform3D other_prev;
	other_prev.origin = Vector3(1.0f, 0.0f, 0.0f);
	CHECK(HiZCullingRD::detect_camera_cut(true, 10, 9, cam_cur, cam_prev, other_prev, proj, proj, false, false, 1, 1));
}

TEST_CASE("[HiZCulling] 4-Tier basepass classification and ordering") {
	const float prepass_min_cov = 0.04f;
	const float near_alpha_cov = 0.02f;

	// Partial depth prepass active:
	// Tier 1: near alpha-tested
	HiZCullingRD::BasepassTier t_near_alpha = HiZCullingRD::classify_basepass_tier(true, true, 0.05f, prepass_min_cov, near_alpha_cov, true);
	CHECK(t_near_alpha == HiZCullingRD::BASEPASS_TIER_NEAR_ALPHA_TEST);

	// Tier 2: small or distant solid opaque
	HiZCullingRD::BasepassTier t_small_opaque = HiZCullingRD::classify_basepass_tier(false, false, 0.01f, prepass_min_cov, near_alpha_cov, true);
	CHECK(t_small_opaque == HiZCullingRD::BASEPASS_TIER_SMALL_OPAQUE);

	// Tier 2: large near opaque that is excluded from partial prepass (e.g., vertex displacement or depth_test_disabled)
	HiZCullingRD::BasepassTier t_displaced_opaque = HiZCullingRD::classify_basepass_tier(false, true, 0.50f, prepass_min_cov, near_alpha_cov, true);
	CHECK(t_displaced_opaque == HiZCullingRD::BASEPASS_TIER_SMALL_OPAQUE);

	// Tier 3: distant alpha-tested
	HiZCullingRD::BasepassTier t_far_alpha = HiZCullingRD::classify_basepass_tier(true, true, 0.005f, prepass_min_cov, near_alpha_cov, true);
	CHECK(t_far_alpha == HiZCullingRD::BASEPASS_TIER_FAR_ALPHA_TEST);

	// Tier 4: large near solid opaque (rendered in Tier 0 partial prepass, then EQUAL/no-write in Tier 4)
	HiZCullingRD::BasepassTier t_prepassed = HiZCullingRD::classify_basepass_tier(false, false, 0.15f, prepass_min_cov, near_alpha_cov, true);
	CHECK(t_prepassed == HiZCullingRD::BASEPASS_TIER_PREPASSED_OPAQUE);

	// Strict 4-tier basepass ordering: Tier 1 < Tier 2 < Tier 3 < Tier 4.
	CHECK(uint8_t(t_near_alpha) < uint8_t(t_small_opaque));
	CHECK(uint8_t(t_small_opaque) < uint8_t(t_far_alpha));
	CHECK(uint8_t(t_far_alpha) < uint8_t(t_prepassed));

	// Full depth prepass fallback (use_partial_prepass == false):
	// All eligible non-alpha opaque goes to Tier 4 (EQUAL, depth write OFF), even if small.
	CHECK(HiZCullingRD::classify_basepass_tier(false, false, 0.001f, prepass_min_cov, near_alpha_cov, false) == HiZCullingRD::BASEPASS_TIER_PREPASSED_OPAQUE);
	CHECK(HiZCullingRD::classify_basepass_tier(true, true, 0.05f, prepass_min_cov, near_alpha_cov, false) == HiZCullingRD::BASEPASS_TIER_NEAR_ALPHA_TEST);
	CHECK(HiZCullingRD::classify_basepass_tier(true, true, 0.005f, prepass_min_cov, near_alpha_cov, false) == HiZCullingRD::BASEPASS_TIER_FAR_ALPHA_TEST);
}

TEST_CASE("[HiZCulling] Basepass motion-vector retention policy") {
	// Motion vectors disabled.
	HiZCullingRD::BasepassMotionPolicy none = HiZCullingRD::evaluate_basepass_motion_policy(false, false, false);
	CHECK_FALSE(none.keep_velocity_in_basepass);
	CHECK_FALSE(none.use_separate_motion_pass);
	CHECK_FALSE(none.clear_velocity_to_invalid_sentinel);
	CHECK_FALSE(none.fill_background_motion_vectors);

	// TAA / Motion Blur / SMAA 4x / debug MVs: velocity strictly in opaque basepass, clear to (0, 0).
	HiZCullingRD::BasepassMotionPolicy taa = HiZCullingRD::evaluate_basepass_motion_policy(true, false, false);
	CHECK(taa.keep_velocity_in_basepass);
	CHECK_FALSE(taa.use_separate_motion_pass);
	CHECK_FALSE(taa.clear_velocity_to_invalid_sentinel);
	CHECK_FALSE(taa.fill_background_motion_vectors);

	// FSR2 upscaling: velocity remains in opaque basepass (never stripped into direct-draw RENDER_LIST_MOTION),
	// with (-1, -1) velocity clear sentinel so uncovered sky pixels still reproject from depth.
	HiZCullingRD::BasepassMotionPolicy fsr2 = HiZCullingRD::evaluate_basepass_motion_policy(true, true, false);
	CHECK(fsr2.keep_velocity_in_basepass);
	CHECK_FALSE(fsr2.use_separate_motion_pass);
	CHECK(fsr2.clear_velocity_to_invalid_sentinel);
	CHECK_FALSE(fsr2.fill_background_motion_vectors);

	// MetalFX Temporal upscaling: velocity remains in opaque basepass; background-only depth reprojection fills sky.
	HiZCullingRD::BasepassMotionPolicy mfx = HiZCullingRD::evaluate_basepass_motion_policy(true, false, true);
	CHECK(mfx.keep_velocity_in_basepass);
	CHECK_FALSE(mfx.use_separate_motion_pass);
	CHECK_FALSE(mfx.clear_velocity_to_invalid_sentinel);
	CHECK(mfx.fill_background_motion_vectors);
}

TEST_CASE("[HiZCulling] Softened tier-collapse gating and full-prepass isolation") {
	// Clean scene with partial prepass enabled: both partial prepass and 4-tier basepass ordering are active.
	HiZCullingRD::TierPrepassPolicy clean = HiZCullingRD::evaluate_tier_and_prepass_policy(
			true, true, true, false,
			false, false, false, false, false, false, false, false, false, false, false);
	CHECK_FALSE(clean.requires_full_depth_prepass);
	CHECK(clean.use_partial_depth_prepass);
	CHECK(clean.use_basepass_tiers);

	// Each pre-opaque depth/normal/stencil consumer forces a full depth prepass,
	// WITHOUT collapsing 4-tier basepass classification/sorting.
	const bool effect_cases[11][11] = {
		{ true, false, false, false, false, false, false, false, false, false, false }, // SSAO
		{ false, true, false, false, false, false, false, false, false, false, false }, // SSR
		{ false, false, true, false, false, false, false, false, false, false, false }, // SSCS
		{ false, false, false, true, false, false, false, false, false, false, false }, // SSIL
		{ false, false, false, false, true, false, false, false, false, false, false }, // VoxelGI
		{ false, false, false, false, false, true, false, false, false, false, false }, // SDFGI
		{ false, false, false, false, false, false, true, false, false, false, false }, // CE pre-opaque depth
		{ false, false, false, false, false, false, false, true, false, false, false }, // CE normal-roughness
		{ false, false, false, false, false, false, false, false, true, false, false }, // Debug normal buffer
		{ false, false, false, false, false, false, false, false, false, true, false }, // Shader NORMAL_ROUGHNESS_TEXTURE
		{ false, false, false, false, false, false, false, false, false, false, true }, // Opaque stencil
	};
	for (int i = 0; i < 11; i++) {
		HiZCullingRD::TierPrepassPolicy p = HiZCullingRD::evaluate_tier_and_prepass_policy(
				true, true, true, false,
				effect_cases[i][0], effect_cases[i][1], effect_cases[i][2], effect_cases[i][3],
				effect_cases[i][4], effect_cases[i][5], effect_cases[i][6], effect_cases[i][7],
				effect_cases[i][8], effect_cases[i][9], effect_cases[i][10]);
		CHECK(p.requires_full_depth_prepass);
		CHECK_FALSE(p.use_partial_depth_prepass);
		CHECK(p.use_basepass_tiers);
	}

	// No-prepass path (depth_prepass_enabled == false) with Hi-Z enabled:
	// 4-tier basepass ordering still runs even without a depth prepass.
	HiZCullingRD::TierPrepassPolicy no_prepass = HiZCullingRD::evaluate_tier_and_prepass_policy(
			false, true, false, false,
			false, false, false, false, false, false, false, false, false, false, false);
	CHECK_FALSE(no_prepass.use_partial_depth_prepass);
	CHECK(no_prepass.use_basepass_tiers);

	// Reflection probes and fully disabled settings keep uniform ordering (no tiering).
	HiZCullingRD::TierPrepassPolicy probe = HiZCullingRD::evaluate_tier_and_prepass_policy(
			true, true, true, true,
			false, false, false, false, false, false, false, false, false, false, false);
	CHECK(probe.requires_full_depth_prepass);
	CHECK_FALSE(probe.use_partial_depth_prepass);
	CHECK_FALSE(probe.use_basepass_tiers);

	HiZCullingRD::TierPrepassPolicy off = HiZCullingRD::evaluate_tier_and_prepass_policy(
			false, false, true, false,
			false, false, false, false, false, false, false, false, false, false, false);
	CHECK_FALSE(off.use_partial_depth_prepass);
	CHECK_FALSE(off.use_basepass_tiers);
}

TEST_CASE("[HiZCulling] Camera-cut Pass-2 occluder seeding and single no-prepass Hi-Z build") {
	// 1. No-prepass path: must ALWAYS build Hi-Z exactly ONCE per frame (no double build).
	HiZCullingRD::HiZFramePlan no_prepass_steady = HiZCullingRD::plan_hiz_frame_passes(true, true, false, false, true, 4, 20);
	CHECK(no_prepass_steady.run_pass2);
	CHECK_FALSE(no_prepass_steady.use_occluder_seeding);
	CHECK(no_prepass_steady.build_hiz_after_basepass_pass1);
	CHECK_FALSE(no_prepass_steady.build_hiz_at_finalize);
	CHECK(no_prepass_steady.total_hiz_builds() == 1u);

	HiZCullingRD::HiZFramePlan no_prepass_cut_seeded = HiZCullingRD::plan_hiz_frame_passes(true, false, false, false, true, 4, 20);
	CHECK(no_prepass_cut_seeded.use_occluder_seeding);
	CHECK(no_prepass_cut_seeded.run_pass2);
	CHECK(no_prepass_cut_seeded.build_hiz_after_basepass_pass1);
	CHECK_FALSE(no_prepass_cut_seeded.build_hiz_at_finalize);
	CHECK(no_prepass_cut_seeded.total_hiz_builds() == 1u);

	HiZCullingRD::HiZFramePlan no_prepass_cut_no_occluders = HiZCullingRD::plan_hiz_frame_passes(true, false, false, false, true, 0, 20);
	CHECK_FALSE(no_prepass_cut_no_occluders.use_occluder_seeding);
	CHECK_FALSE(no_prepass_cut_no_occluders.run_pass2);
	CHECK_FALSE(no_prepass_cut_no_occluders.build_hiz_after_basepass_pass1);
	CHECK(no_prepass_cut_no_occluders.build_hiz_at_finalize);
	CHECK(no_prepass_cut_no_occluders.total_hiz_builds() == 1u);

	// 2. Partial depth prepass on camera cut: Tier 4 seeds Hi-Z in Pass 1 prepass, Pass 2 culls Tiers 1-3 for basepass,
	// and redundant Pass-2 prepass draw is skipped since all Tier 4 occluders already ran in Pass 1.
	HiZCullingRD::HiZFramePlan partial_cut = HiZCullingRD::plan_hiz_frame_passes(true, false, true, true, true, 4, 20);
	CHECK(partial_cut.use_occluder_seeding);
	CHECK(partial_cut.run_pass2);
	CHECK(partial_cut.build_hiz_after_prepass_pass1);
	CHECK_FALSE(partial_cut.run_pass2_depth_prepass);
	CHECK(partial_cut.build_hiz_at_finalize);

	// 3. Full depth prepass (e.g. SSAO/SSR active) on camera cut: Pass 2 prepass DOES run so visible Tiers 1-3
	// populate full depth/normal_roughness buffers before _pre_opaque_render.
	HiZCullingRD::HiZFramePlan full_cut = HiZCullingRD::plan_hiz_frame_passes(true, false, true, false, true, 4, 20);
	CHECK(full_cut.use_occluder_seeding);
	CHECK(full_cut.run_pass2);
	CHECK(full_cut.build_hiz_after_prepass_pass1);
	CHECK(full_cut.run_pass2_depth_prepass);
	CHECK(full_cut.build_hiz_at_finalize);

	// 4. All elements in Tier 4 on camera cut: Pass 1 draws everything, Pass 2 is unnecessary.
	HiZCullingRD::HiZFramePlan all_tier4_cut = HiZCullingRD::plan_hiz_frame_passes(true, false, false, false, true, 20, 20);
	CHECK_FALSE(all_tier4_cut.use_occluder_seeding);
	CHECK_FALSE(all_tier4_cut.run_pass2);
	CHECK(all_tier4_cut.total_hiz_builds() == 1u);

	// 5. Simulate GPU two-pass culling on a camera-cut frame with occluder seeding.
	Projection proj;
	proj.set_perspective(90.0f, 1.0f, 0.1f, 100.0f);
	Projection reverse_z;
	reverse_z.columns[2][2] = -0.5f;
	reverse_z.columns[3][2] = 0.5f;
	Projection view_proj = reverse_z * proj;

	const Size2i hiz_size(16, 16);
	const float wall_depth = project_reverse_z_depth(view_proj, -5.0f);
	Vector<float> empty_mip0;
	empty_mip0.resize(hiz_size.x * hiz_size.y);
	empty_mip0.fill(0.0f);
	Vector<Vector<float>> prev_hiz = build_cpu_hiz_pyramid(empty_mip0, hiz_size);

	Vector<float> seeded_mip0;
	seeded_mip0.resize(hiz_size.x * hiz_size.y);
	seeded_mip0.fill(wall_depth);
	Vector<Vector<float>> cur_hiz = build_cpu_hiz_pyramid(seeded_mip0, hiz_size);

	const AABB wall_aabb(Vector3(-5.0f, -5.0f, -5.2f), Vector3(10.0f, 10.0f, 0.4f));
	const AABB behind_wall(Vector3(-0.5f, -0.5f, -12.0f), Vector3(1.0f, 1.0f, 2.0f));
	const AABB in_front_of_wall(Vector3(-0.5f, -0.5f, -3.0f), Vector3(1.0f, 1.0f, 1.0f));

	// Tier 4 occluder wall draws in Pass 1 and is not duplicated in Pass 2.
	HiZCullingRD::TwoPassCullResult wall_res = HiZCullingRD::simulate_two_pass_cull_item(
			wall_aabb, wall_aabb, view_proj, view_proj, prev_hiz, cur_hiz, hiz_size,
			false, true, HiZCullingRD::CULL_FLAG_SEED_OCCLUDER);
	CHECK(wall_res.pass1_visible);
	CHECK_FALSE(wall_res.pass2_visible);

	// Tier 2 object behind the wall is deferred in Pass 1 and culled against the seeded Hi-Z in Pass 2.
	HiZCullingRD::TwoPassCullResult occluded_res = HiZCullingRD::simulate_two_pass_cull_item(
			behind_wall, behind_wall, view_proj, view_proj, prev_hiz, cur_hiz, hiz_size,
			false, true, 0u);
	CHECK_FALSE(occluded_res.pass1_visible);
	CHECK_FALSE(occluded_res.pass2_visible);

	// Tier 2 object in front of the wall is deferred in Pass 1 and recovered in Pass 2.
	HiZCullingRD::TwoPassCullResult visible_res = HiZCullingRD::simulate_two_pass_cull_item(
			in_front_of_wall, in_front_of_wall, view_proj, view_proj, prev_hiz, cur_hiz, hiz_size,
			false, true, 0u);
	CHECK_FALSE(visible_res.pass1_visible);
	CHECK(visible_res.pass2_visible);

	// Always-visible skinned/teleported geometry draws in Pass 1 and is not duplicated in Pass 2.
	HiZCullingRD::TwoPassCullResult skinned_res = HiZCullingRD::simulate_two_pass_cull_item(
			behind_wall, behind_wall, view_proj, view_proj, prev_hiz, cur_hiz, hiz_size,
			false, true, HiZCullingRD::CULL_FLAG_ALWAYS_VISIBLE);
	CHECK(skinned_res.pass1_visible);
	CHECK_FALSE(skinned_res.pass2_visible);

	// 6. Multi-object camera-cut scene (22 items: 4 Tier-4 walls, 10 occluded Tier-2 props,
	// 6 visible Tier-2 props, 2 always-visible skinned meshes): verify exact Pass 1/Pass 2/culled counts.
	uint32_t pass1_draws = 0;
	uint32_t pass2_draws = 0;
	uint32_t culled_items = 0;
	uint32_t double_draws = 0;
	for (int i = 0; i < 4; i++) {
		HiZCullingRD::TwoPassCullResult r = HiZCullingRD::simulate_two_pass_cull_item(
				wall_aabb, wall_aabb, view_proj, view_proj, prev_hiz, cur_hiz, hiz_size,
				false, true, HiZCullingRD::CULL_FLAG_SEED_OCCLUDER);
		pass1_draws += r.pass1_visible ? 1u : 0u;
		pass2_draws += r.pass2_visible ? 1u : 0u;
		culled_items += (!r.pass1_visible && !r.pass2_visible) ? 1u : 0u;
		double_draws += (r.pass1_visible && r.pass2_visible) ? 1u : 0u;
	}
	for (int i = 0; i < 10; i++) {
		HiZCullingRD::TwoPassCullResult r = HiZCullingRD::simulate_two_pass_cull_item(
				behind_wall, behind_wall, view_proj, view_proj, prev_hiz, cur_hiz, hiz_size,
				false, true, 0u);
		pass1_draws += r.pass1_visible ? 1u : 0u;
		pass2_draws += r.pass2_visible ? 1u : 0u;
		culled_items += (!r.pass1_visible && !r.pass2_visible) ? 1u : 0u;
		double_draws += (r.pass1_visible && r.pass2_visible) ? 1u : 0u;
	}
	for (int i = 0; i < 6; i++) {
		HiZCullingRD::TwoPassCullResult r = HiZCullingRD::simulate_two_pass_cull_item(
				in_front_of_wall, in_front_of_wall, view_proj, view_proj, prev_hiz, cur_hiz, hiz_size,
				false, true, 0u);
		pass1_draws += r.pass1_visible ? 1u : 0u;
		pass2_draws += r.pass2_visible ? 1u : 0u;
		culled_items += (!r.pass1_visible && !r.pass2_visible) ? 1u : 0u;
		double_draws += (r.pass1_visible && r.pass2_visible) ? 1u : 0u;
	}
	for (int i = 0; i < 2; i++) {
		HiZCullingRD::TwoPassCullResult r = HiZCullingRD::simulate_two_pass_cull_item(
				behind_wall, behind_wall, view_proj, view_proj, prev_hiz, cur_hiz, hiz_size,
				false, true, HiZCullingRD::CULL_FLAG_ALWAYS_VISIBLE);
		pass1_draws += r.pass1_visible ? 1u : 0u;
		pass2_draws += r.pass2_visible ? 1u : 0u;
		culled_items += (!r.pass1_visible && !r.pass2_visible) ? 1u : 0u;
		double_draws += (r.pass1_visible && r.pass2_visible) ? 1u : 0u;
	}
	CHECK(pass1_draws == 6u);
	CHECK(pass2_draws == 6u);
	CHECK(culled_items == 10u);
	CHECK(double_draws == 0u);
}

TEST_CASE("[HiZCulling] 4-Tier classification distribution across 15 effect configurations") {
	struct SurfaceSpec {
		bool alpha_test;
		bool excludes_partial_prepass;
		float coverage;
		uint32_t count;
	};
	// 100-surface representative scene: 15 near alpha-test, 45 small opaque,
	// 10 displaced large opaque, 10 far alpha-test, 20 large near solid occluders.
	const SurfaceSpec scene[5] = {
		{ true, true, 0.06f, 15u }, // Tier 1: near alpha-test
		{ false, false, 0.01f, 45u }, // Tier 2: small/distant opaque
		{ false, true, 0.25f, 10u }, // Tier 2: displaced/excluded large opaque
		{ true, true, 0.005f, 10u }, // Tier 3: distant alpha-test
		{ false, false, 0.18f, 20u }, // Tier 4: large near solid occluder
	};
	const float prepass_min_cov = 0.04f;
	const float near_alpha_cov = 0.02f;

	auto count_tiers_for_policy = [&](const HiZCullingRD::TierPrepassPolicy &p_policy, uint32_t r_counts[4]) {
		r_counts[0] = r_counts[1] = r_counts[2] = r_counts[3] = 0u;
		for (int s = 0; s < 5; s++) {
			HiZCullingRD::BasepassTier tier = p_policy.use_basepass_tiers
					? HiZCullingRD::classify_basepass_tier(
							  scene[s].alpha_test,
							  scene[s].excludes_partial_prepass,
							  scene[s].coverage,
							  prepass_min_cov,
							  near_alpha_cov,
							  true)
					: HiZCullingRD::BASEPASS_TIER_PREPASSED_OPAQUE;
			r_counts[uint8_t(tier)] += scene[s].count;
		}
	};

	// Clean + 11 pre-opaque effect consumers + No-prepass (13 active configs):
	// all preserve exact 4-tier distribution [15, 55, 10, 20] without collapsing to [0, 0, 0, 100].
	for (int cfg = 0; cfg < 13; cfg++) {
		const bool depth_prepass_enabled = (cfg != 12);
		const bool partial_setting = (cfg != 12);
		HiZCullingRD::TierPrepassPolicy policy = HiZCullingRD::evaluate_tier_and_prepass_policy(
				partial_setting, true, depth_prepass_enabled, false,
				cfg == 1, cfg == 2, cfg == 3, cfg == 4, cfg == 5, cfg == 6,
				cfg == 7, cfg == 8, cfg == 9, cfg == 10, cfg == 11);
		uint32_t counts[4];
		count_tiers_for_policy(policy, counts);
		CHECK(counts[0] == 15u);
		CHECK(counts[1] == 55u);
		CHECK(counts[2] == 10u);
		CHECK(counts[3] == 20u);
	}

	// Reflection probe and disabled configs keep uniform Tier 4 batching [0, 0, 0, 100].
	HiZCullingRD::TierPrepassPolicy probe = HiZCullingRD::evaluate_tier_and_prepass_policy(
			true, true, true, true,
			false, false, false, false, false, false, false, false, false, false, false);
	uint32_t probe_counts[4];
	count_tiers_for_policy(probe, probe_counts);
	CHECK(probe_counts[0] == 0u);
	CHECK(probe_counts[1] == 0u);
	CHECK(probe_counts[2] == 0u);
	CHECK(probe_counts[3] == 100u);

	HiZCullingRD::TierPrepassPolicy disabled = HiZCullingRD::evaluate_tier_and_prepass_policy(
			false, false, true, false,
			false, false, false, false, false, false, false, false, false, false, false);
	uint32_t disabled_counts[4];
	count_tiers_for_policy(disabled, disabled_counts);
	CHECK(disabled_counts[0] == 0u);
	CHECK(disabled_counts[1] == 0u);
	CHECK(disabled_counts[2] == 0u);
	CHECK(disabled_counts[3] == 100u);
}

#ifdef MODULE_GLSLANG_ENABLED
static String expand_glsl_includes(const String &p_path, int p_depth = 0) {
	if (p_depth > 8) {
		return String();
	}
	String src = FileAccess::get_file_as_string(p_path);
	if (src.is_empty()) {
		return src;
	}
	String base_dir = p_path.get_base_dir();
	Vector<String> lines = src.split("\n");
	String out;
	for (int i = 0; i < lines.size(); i++) {
		String trimmed = lines[i].strip_edges();
		if (trimmed.begins_with("#include \"")) {
			int end_q = trimmed.find("\"", 10);
			if (end_q != -1) {
				String inc_rel = trimmed.substr(10, end_q - 10);
				String inc_path = base_dir.path_join(inc_rel).simplify_path();
				out += expand_glsl_includes(inc_path, p_depth + 1) + "\n";
				continue;
			}
		}
		out += lines[i] + "\n";
	}
	return out;
}

static void check_compute_shader_compiles(const String &p_path, const String &p_defines = String()) {
	String full_src = expand_glsl_includes(p_path);
	REQUIRE_MESSAGE(!full_src.is_empty(), "Failed to read shader: ", p_path);

	int idx = full_src.find("#[compute]");
	REQUIRE(idx != -1);
	String stage_src = full_src.substr(idx + 10);
	if (stage_src.contains("#VERSION_DEFINES")) {
		stage_src = stage_src.replace("#VERSION_DEFINES", p_defines);
	}

	String err;
	Vector<uint8_t> spv = compile_glslang_shader(
			RenderingDeviceCommons::SHADER_STAGE_COMPUTE,
			stage_src,
			RenderingDeviceCommons::SHADER_LANGUAGE_VULKAN_VERSION_1_2,
			RenderingDeviceCommons::SHADER_SPIRV_VERSION_1_5,
			&err);
	if (spv.is_empty()) {
		FAIL_CHECK("SPIR-V compile failed for ", p_path, " [", p_defines, "]:\n", err);
	} else {
		CHECK(spv.size() >= 20);
		CHECK((spv.size() % 4) == 0);
		const uint32_t magic = uint32_t(spv[0]) | (uint32_t(spv[1]) << 8) | (uint32_t(spv[2]) << 16) | (uint32_t(spv[3]) << 24);
		CHECK(magic == 0x07230203u);
	}
}

TEST_CASE("[HiZCulling] SPIR-V compilation of Hi-Z downsample and two-pass cull shaders") {
	String dir = "servers/rendering/renderer_rd/shaders";
	if (!FileAccess::exists(dir.path_join("hiz_downsample.glsl"))) {
		dir = String(__FILE__).get_base_dir().path_join("../../../servers/rendering/renderer_rd/shaders").simplify_path();
	}
	check_compute_shader_compiles(dir.path_join("hiz_downsample.glsl"), "#define MODE_COPY_DEPTH");
	check_compute_shader_compiles(dir.path_join("hiz_downsample.glsl"), "#define MODE_COPY_DEPTH_MSAA");
	check_compute_shader_compiles(dir.path_join("hiz_downsample.glsl"), "#define MODE_DEFAULT");
	check_compute_shader_compiles(dir.path_join("hiz_downsample.glsl"), "#define MODE_ODD_WIDTH");
	check_compute_shader_compiles(dir.path_join("hiz_downsample.glsl"), "#define MODE_ODD_HEIGHT");
	check_compute_shader_compiles(dir.path_join("hiz_downsample.glsl"), "#define MODE_ODD_WIDTH\n#define MODE_ODD_HEIGHT");
	check_compute_shader_compiles(dir.path_join("hiz_cull.glsl"));
	check_compute_shader_compiles(dir.path_join("effects/motion_vectors_store.glsl"));
}
#endif

} // namespace TestHiZCulling

#endif // FORWARD_RD_ENABLED
