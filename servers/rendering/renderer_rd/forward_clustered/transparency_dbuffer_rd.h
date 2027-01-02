/**************************************************************************/
/*  transparency_dbuffer_rd.h                                             */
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

#include "core/math/color.h"
#include "core/math/projection.h"
#include "core/math/vector2i.h"
#include "core/math/vector4.h"
#include "servers/rendering/renderer_rd/pipeline_cache_rd.h"
#include "servers/rendering/renderer_rd/shaders/forward_clustered/d_buffer_decal.glsl.gen.h"
#include "servers/rendering/renderer_rd/shaders/forward_clustered/vfx_bilateral_upsample.glsl.gen.h"
#include "servers/rendering/renderer_rd/shaders/forward_clustered/vfx_depth_downsample.glsl.gen.h"
#include "servers/rendering/renderer_rd/shaders/forward_clustered/wboit_composite.glsl.gen.h"
#include "servers/rendering/rendering_device.h"

namespace RendererRD {

class TransparencyDBufferRD {
public:
	enum ReducedVfxMode {
		REDUCED_VFX_DISABLED = 0,
		REDUCED_VFX_HALF_RES = 1,
		REDUCED_VFX_QUARTER_RES = 2,
	};

	static constexpr float WBOIT_MAX_WEIGHT = 256.0f;
	static constexpr float WBOIT_MIN_WEIGHT = 1e-2f;
	static constexpr float WBOIT_MAX_ACCUM_PER_FRAG = 1024.0f;
	static constexpr float FP16_MAX_FINITE = 65504.0f;

	// Pure deterministic helpers shared with unit tests.
	static float compute_wboit_weight(float p_abs_view_z, float p_alpha);
	static void compute_wboit_fragment(const Color &p_color, float p_abs_view_z, Vector4 &r_accum, float &r_revealage);
	static Color resolve_wboit_pixel(const Vector4 &p_accum, float p_revealage, const Color &p_background);

	static void accumulate_dbuffer_channel(Vector3 &r_accum, float &r_weight, const Vector3 &p_value, float p_alpha);
	static Vector3 apply_dbuffer_premultiplied(const Vector3 &p_surface, const Vector3 &p_accum, float p_weight);

	static Size2i compute_reduced_vfx_size(const Size2i &p_internal_size, ReducedVfxMode p_mode);
	static int get_reduced_vfx_scale_shift(ReducedVfxMode p_mode);
	static bool should_recreate_vfx_buffers(bool p_has_existing, const Size2i &p_current_size, const Size2i &p_requested_size);
	static float compute_bilateral_weight(float p_spatial_dist_sq, float p_depth_diff, float p_spatial_sigma, float p_depth_sigma);

	static bool should_route_to_wboit(bool p_wboit_enabled, bool p_uses_screen_texture, int p_blend_mode, int p_alpha_antialiasing_mode, bool p_uses_depth_prepass_alpha, bool p_depth_draw_always, bool p_stencil_enabled, bool p_is_overdraw_debug);
	static bool should_route_to_reduced_res_vfx(ReducedVfxMode p_mode, bool p_is_particles, bool p_uses_screen_texture, int p_blend_mode, int p_alpha_antialiasing_mode, bool p_uses_depth_prepass_alpha, bool p_depth_draw_always, bool p_stencil_enabled, bool p_is_overdraw_debug);
	static bool can_activate_dbuffer_decals(bool p_setting_enabled, bool p_depth_prepass, bool p_partial_prepass, bool p_has_decals, bool p_decals_compatible, bool p_is_multiview, bool p_is_reflection_probe, bool p_has_rb_data, bool p_has_render_region = false);
	static bool can_use_normal_cone_culling_with_decals(bool p_has_decals, bool p_using_dbuffer_decals, bool p_has_normal_decals);
	static bool can_dispatch_dbuffer_decals(bool p_using_dbuffer_decals, bool p_has_valid_cluster_buffer);

	void init();
	void cleanup();

	void composite_wboit(RID p_dest_framebuffer, RID p_accum_texture, RID p_revealage_texture, bool p_multiview, const Rect2 &p_region = Rect2());

	void downsample_vfx_depth(RID p_dest_framebuffer, RID p_source_depth, const Size2i &p_src_size, const Size2i &p_dst_size, int p_scale_shift, float p_z_near, float p_z_far, bool p_is_orthogonal, bool p_multiview);

	void bilateral_upsample_vfx(RID p_dest_framebuffer, RID p_vfx_color, RID p_vfx_linear_depth, RID p_full_depth, const Size2i &p_full_size, const Size2i &p_low_size, float p_spatial_sigma, float p_depth_sigma, float p_z_near, float p_z_far, bool p_is_orthogonal, bool p_multiview, const Rect2 &p_region = Rect2());

	struct DBufferDecalParams {
		Projection inv_projection;
		Size2i screen_size;
		uint32_t cluster_shift = 5;
		uint32_t cluster_width = 1;
		uint32_t cluster_type_size = 0;
		uint32_t max_cluster_element_count_div_32 = 16;
		bool cluster_use_exponential = false;
		bool decal_use_mipmaps = false;
		float cluster_z_scale = 1.0f;
		float cluster_z_offset = 0.0f;
		uint32_t working_color_space = 0;
	};

	void project_dbuffer_decals(RID p_depth_texture, RID p_cluster_buffer, RID p_decal_buffer, RID p_decal_atlas_rects, RID p_decal_atlas, RID p_decal_atlas_srgb, RID p_decal_sampler, RID p_dbuffer_albedo, RID p_dbuffer_normal, RID p_dbuffer_orm, const DBufferDecalParams &p_params);

	TransparencyDBufferRD() = default;
	~TransparencyDBufferRD();

private:
	enum VariantMode {
		VARIANT_MONO = 0,
		VARIANT_MULTIVIEW = 1,
		VARIANT_MAX = 2,
	};

	struct VfxDepthDownsamplePushConstant {
		int32_t src_size[2];
		int32_t dst_size[2];
		int32_t scale_shift;
		float z_near;
		float z_far;
		uint32_t is_orthogonal;
	};

	struct VfxBilateralUpsamplePushConstant {
		int32_t full_size[2];
		int32_t low_size[2];
		float inv_two_sigma_s_sq;
		float inv_two_sigma_z_sq;
		float z_near;
		float z_far;
		uint32_t is_orthogonal;
		uint32_t pad0;
		uint32_t pad1;
		uint32_t pad2;
	};

	struct DBufferDecalPushConstant {
		float inv_projection[16];
		int32_t screen_size[2];
		uint32_t cluster_shift;
		uint32_t cluster_width;

		uint32_t cluster_type_size;
		uint32_t max_cluster_element_count_div_32;
		uint32_t cluster_use_exponential;
		uint32_t decal_use_mipmaps;

		float cluster_z_scale;
		float cluster_z_offset;
		uint32_t working_color_space;
		uint32_t pad1;
	};

	bool initialized = false;
	RID nearest_sampler;

	WboitCompositeShaderRD wboit_composite_shader;
	RID wboit_composite_version;
	PipelineCacheRD wboit_composite_pipelines[VARIANT_MAX];

	VfxDepthDownsampleShaderRD vfx_depth_downsample_shader;
	RID vfx_depth_downsample_version;
	PipelineCacheRD vfx_depth_downsample_pipelines[VARIANT_MAX];

	VfxBilateralUpsampleShaderRD vfx_bilateral_upsample_shader;
	RID vfx_bilateral_upsample_version;
	PipelineCacheRD vfx_bilateral_upsample_pipelines[VARIANT_MAX];

	DBufferDecalShaderRD dbuffer_decal_shader;
	RID dbuffer_decal_version;
	RID dbuffer_decal_pipeline;
};

} // namespace RendererRD
