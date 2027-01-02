/**************************************************************************/
/*  hiz_culling_rd.h                                                      */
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

#pragma once

#include "core/math/aabb.h"
#include "core/math/projection.h"
#include "core/math/transform_3d.h"
#include "core/templates/local_vector.h"
#include "servers/rendering/renderer_rd/pipeline_deferred_rd.h"
#include "servers/rendering/renderer_rd/shaders/hiz_cull.glsl.gen.h"
#include "servers/rendering/renderer_rd/shaders/hiz_downsample.glsl.gen.h"
#include "servers/rendering/renderer_rd/storage_rd/render_scene_buffers_rd.h"
#include "servers/rendering/rendering_device.h"

namespace RendererRD {

class HiZCullingRD {
public:
	static constexpr uint32_t INDIRECT_COMMAND_WORDS = 5;
	static constexpr uint32_t INDIRECT_COMMAND_STRIDE_BYTES = INDIRECT_COMMAND_WORDS * sizeof(uint32_t);
	static constexpr uint32_t CULL_FLAG_ALWAYS_VISIBLE = 1u << 0;
	static constexpr uint32_t CULL_FLAG_SEED_OCCLUDER = 1u << 1;

	// 4-tier basepass ordering for RENDER_LIST_OPAQUE.
	// Tier 0 (partial depth prepass) renders the exact elements assigned to BASEPASS_TIER_PREPASSED_OPAQUE.
	enum BasepassTier : uint8_t {
		BASEPASS_TIER_NEAR_ALPHA_TEST = 0, // Tier 1: near alpha-tested (GREATER_EQUAL, depth write ON)
		BASEPASS_TIER_SMALL_OPAQUE = 1, // Tier 2: small or distant non-alpha opaque (GREATER_EQUAL, depth write ON)
		BASEPASS_TIER_FAR_ALPHA_TEST = 2, // Tier 3: distant alpha-tested (GREATER_EQUAL, depth write ON)
		BASEPASS_TIER_PREPASSED_OPAQUE = 3, // Tier 4: prepassed large near occluders (EQUAL, depth write OFF)
		BASEPASS_TIER_MAX = 4
	};

	struct TierPrepassPolicy {
		bool requires_full_depth_prepass = false;
		bool use_partial_depth_prepass = false;
		bool use_basepass_tiers = false;
	};

	struct HiZFramePlan {
		bool use_occluder_seeding = false;
		bool run_pass2 = false;
		bool run_pass2_depth_prepass = false;
		bool build_hiz_after_prepass_pass1 = false;
		bool build_hiz_after_basepass_pass1 = false;
		bool build_hiz_at_finalize = false;

		uint32_t total_hiz_builds() const {
			return uint32_t(build_hiz_after_prepass_pass1) + uint32_t(build_hiz_after_basepass_pass1) + uint32_t(build_hiz_at_finalize);
		}
	};

	struct BasepassMotionPolicy {
		bool keep_velocity_in_basepass = false;
		bool use_separate_motion_pass = false;
		bool clear_velocity_to_invalid_sentinel = false;
		bool fill_background_motion_vectors = false;
	};

	struct TwoPassCullResult {
		bool pass1_visible = false;
		bool pass2_visible = false;
	};

	struct CullItem {
		float aabb_min[3];
		uint32_t vertex_or_index_count;
		float aabb_max[3];
		uint32_t instance_count;
		float prev_aabb_min[3];
		uint32_t flags;
		float prev_aabb_max[3];
		uint32_t pad;
	};
	static_assert(sizeof(CullItem) == 64, "CullItem must match std430 HiZCullItem layout (64 bytes).");

	struct ViewportBuffers {
		RID cull_items_buffer;
		RID visibility_buffer;
		RID indirect_pass1_buffer;
		RID indirect_pass2_buffer;
		RID cull_ubo;
		uint32_t capacity = 0;

		void ensure_capacity(uint32_t p_count);
		void free();
	};

private:
	enum DownsampleMode {
		DOWNSAMPLE_COPY_DEPTH,
		DOWNSAMPLE_COPY_DEPTH_MSAA,
		DOWNSAMPLE_DEFAULT,
		DOWNSAMPLE_ODD_WIDTH,
		DOWNSAMPLE_ODD_HEIGHT,
		DOWNSAMPLE_ODD_WIDTH_AND_HEIGHT,
		DOWNSAMPLE_MAX
	};

	struct DownsamplePushConstant {
		int32_t dest_size[2];
		int32_t src_size[2];
		int32_t msaa_samples;
		int32_t pad;
	};

	struct CullUBO {
		float view_proj[2][16];
		float prev_view_proj[2][16];
		int32_t hiz_size[2];
		uint32_t hiz_mip_count;
		uint32_t view_count;
		uint32_t item_count;
		uint32_t pass_index;
		uint32_t history_valid;
		uint32_t use_occluder_seeding;
		int32_t render_region_min[2];
		int32_t render_region_size[2];
	};
	static_assert(sizeof(CullUBO) == (32 * 2 + 12) * sizeof(uint32_t), "CullUBO must match std140 CullParams layout.");

	HizDownsampleShaderRD downsample_shader;
	RID downsample_shader_version;
	PipelineDeferredRD downsample_pipelines[DOWNSAMPLE_MAX];

	HizCullShaderRD cull_shader;
	RID cull_shader_version;
	PipelineDeferredRD cull_pipeline;

	bool initialized = false;

public:
	HiZCullingRD();
	~HiZCullingRD();

	void init();
	void cleanup();

	// Builds (or rebuilds) the Reverse-Z min-depth Hi-Z pyramid in RenderSceneBuffersRD
	// from the current depth buffer (computing per-pixel min() directly over depth_msaa when MSAA is active).
	void build_hiz_pyramid(Ref<RenderSceneBuffersRD> p_render_buffers, uint64_t p_frame);

	// Uploads per-draw CullItem structs to the viewport's GPU culling buffer.
	void upload_cull_items(ViewportBuffers &p_buffers, const LocalVector<CullItem> &p_items);

	// Dispatches Pass 1 (p_pass_index == 0) or Pass 2 (p_pass_index == 1) GPU Hi-Z culling
	// and writes indirect draw commands (zero CPU readback).
	void dispatch_cull_pass(
			Ref<RenderSceneBuffersRD> p_render_buffers,
			ViewportBuffers &p_buffers,
			uint32_t p_item_count,
			uint32_t p_pass_index,
			bool p_history_valid,
			const Projection *p_view_projections,
			const Transform3D &p_cam_transform,
			const Projection *p_prev_view_projections,
			const Transform3D &p_prev_cam_transform,
			const Vector2 &p_taa_jitter = Vector2(),
			const Vector2 &p_prev_taa_jitter = Vector2(),
			const Rect2 &p_render_region = Rect2(),
			bool p_use_occluder_seeding = false);

	// Pure CPU-testable helpers mirroring the GPU shaders and temporal/tier policies.
	static uint32_t compute_hiz_mipmap_count(const Size2i &p_size);
	static float downsample_hiz_2x2_reverse_z(const float *p_src, int p_src_w, int p_src_h, int p_dst_x, int p_dst_y);
	static bool test_aabb_visible_reverse_z(const AABB &p_aabb, const Projection &p_view_proj, const Vector<Vector<float>> &p_hiz_mips, const Size2i &p_hiz_size, bool p_treat_offscreen_as_culled, const Rect2 &p_render_region = Rect2());
	static TwoPassCullResult simulate_two_pass_cull_item(
			const AABB &p_prev_aabb,
			const AABB &p_cur_aabb,
			const Projection &p_prev_view_proj,
			const Projection &p_cur_view_proj,
			const Vector<Vector<float>> &p_prev_hiz_mips,
			const Vector<Vector<float>> &p_cur_hiz_mips,
			const Size2i &p_hiz_size,
			bool p_history_valid,
			bool p_use_occluder_seeding,
			uint32_t p_cull_flags,
			const Rect2 &p_render_region = Rect2());
	static bool detect_camera_cut(
			bool p_history_valid,
			uint64_t p_frame,
			uint64_t p_last_frame,
			const Transform3D &p_cam_transform,
			const Transform3D &p_prev_cam_transform,
			const Transform3D &p_stored_prev_transform,
			const Projection &p_cam_projection,
			const Projection &p_prev_cam_projection,
			bool p_cam_orthogonal,
			bool p_prev_cam_orthogonal,
			uint32_t p_view_count,
			uint32_t p_prev_view_count);
	static BasepassTier classify_basepass_tier(
			bool p_is_alpha_test,
			bool p_excludes_partial_prepass,
			float p_screen_coverage,
			float p_prepass_min_coverage,
			float p_near_alpha_min_coverage,
			bool p_use_partial_prepass);
	static TierPrepassPolicy evaluate_tier_and_prepass_policy(
			bool p_partial_prepass_setting,
			bool p_gpu_hiz_setting,
			bool p_depth_prepass_enabled,
			bool p_is_reflection_probe,
			bool p_using_ssao,
			bool p_using_ssr,
			bool p_using_sscs,
			bool p_using_ssil,
			bool p_using_voxelgi,
			bool p_using_sdfgi,
			bool p_ce_pre_opaque_depth,
			bool p_ce_needs_normal_roughness,
			bool p_debug_normal_buffer,
			bool p_used_normal_texture,
			bool p_used_opaque_stencil);
	static HiZFramePlan plan_hiz_frame_passes(
			bool p_use_gpu_hiz_culling,
			bool p_hiz_history_valid,
			bool p_depth_pre_pass,
			bool p_use_partial_depth_prepass,
			bool p_use_basepass_tiers,
			uint32_t p_tier4_count,
			uint32_t p_opaque_element_count);
	static BasepassMotionPolicy evaluate_basepass_motion_policy(
			bool p_motion_vectors_required,
			bool p_is_fsr2,
			bool p_is_mfx);
};

} // namespace RendererRD
