/**************************************************************************/
/*  transparency_dbuffer_rd.cpp                                           */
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

#include "transparency_dbuffer_rd.h"

#include "core/math/math_funcs.h"
#include "servers/rendering/renderer_rd/storage_rd/material_storage.h"
#include "servers/rendering/renderer_rd/uniform_set_cache_rd.h"

using namespace RendererRD;

float TransparencyDBufferRD::compute_wboit_weight(float p_abs_view_z, float p_alpha) {
	if (!Math::is_finite(p_alpha) || !Math::is_finite(p_abs_view_z)) {
		return 0.0f;
	}
	float alpha = CLAMP(p_alpha, 0.0f, 1.0f);
	float abs_z = Math::abs(p_abs_view_z);
	float z5 = MIN(abs_z * 0.2f, 1e4f);
	float z200 = MIN(abs_z * 0.005f, 1e2f);
	float z2 = z5 * z5;
	float z6 = z200 * z200;
	z6 = z6 * z6 * z6;
	float depth_w = CLAMP(10.0f / (1e-5f + z2 + z6), WBOIT_MIN_WEIGHT, WBOIT_MAX_WEIGHT);
	return alpha * depth_w;
}

void TransparencyDBufferRD::compute_wboit_fragment(const Color &p_color, float p_abs_view_z, Vector4 &r_accum, float &r_revealage) {
	float alpha = Math::is_finite(p_color.a) ? CLAMP(p_color.a, 0.0f, 1.0f) : 0.0f;
	float r = Math::is_finite(p_color.r) ? MAX(p_color.r, 0.0f) : 0.0f;
	float g = Math::is_finite(p_color.g) ? MAX(p_color.g, 0.0f) : 0.0f;
	float b = Math::is_finite(p_color.b) ? MAX(p_color.b, 0.0f) : 0.0f;

	float w = compute_wboit_weight(p_abs_view_z, alpha);
	Vector4 raw_accum(r * alpha * w, g * alpha * w, b * alpha * w, alpha * w);
	float max_comp = MAX(MAX(raw_accum.x, raw_accum.y), MAX(raw_accum.z, raw_accum.w));
	float scale = (max_comp > WBOIT_MAX_ACCUM_PER_FRAG) ? (WBOIT_MAX_ACCUM_PER_FRAG / max_comp) : 1.0f;
	r_accum = raw_accum * scale;
	r_revealage = alpha;
}

Color TransparencyDBufferRD::resolve_wboit_pixel(const Vector4 &p_accum, float p_revealage, const Color &p_background) {
	float rev = Math::is_finite(p_revealage) ? CLAMP(p_revealage, 0.0f, 1.0f) : 1.0f;
	if (rev >= 0.9999f) {
		return p_background;
	}
	Vector4 accum = p_accum;
	if (!Math::is_finite(accum.x) || !Math::is_finite(accum.y) || !Math::is_finite(accum.z) || !Math::is_finite(accum.w)) {
		accum = Vector4(0.0f, 0.0f, 0.0f, 0.0f);
	}
	float denom = MAX(accum.w, 1e-5f);
	float avg_r = CLAMP(accum.x / denom, 0.0f, FP16_MAX_FINITE);
	float avg_g = CLAMP(accum.y / denom, 0.0f, FP16_MAX_FINITE);
	float avg_b = CLAMP(accum.z / denom, 0.0f, FP16_MAX_FINITE);
	float one_minus_r = 1.0f - rev;
	return Color(
			avg_r * one_minus_r + p_background.r * rev,
			avg_g * one_minus_r + p_background.g * rev,
			avg_b * one_minus_r + p_background.b * rev,
			one_minus_r + p_background.a * rev);
}

void TransparencyDBufferRD::accumulate_dbuffer_channel(Vector3 &r_accum, float &r_weight, const Vector3 &p_value, float p_alpha) {
	float a = CLAMP(p_alpha, 0.0f, 1.0f);
	if (a <= 0.0f) {
		return;
	}
	r_accum = r_accum * (1.0f - a) + p_value * a;
	r_weight = 1.0f - (1.0f - r_weight) * (1.0f - a);
}

Vector3 TransparencyDBufferRD::apply_dbuffer_premultiplied(const Vector3 &p_surface, const Vector3 &p_accum, float p_weight) {
	float w = CLAMP(p_weight, 0.0f, 1.0f);
	return p_surface * (1.0f - w) + p_accum;
}

int TransparencyDBufferRD::get_reduced_vfx_scale_shift(ReducedVfxMode p_mode) {
	switch (p_mode) {
		case REDUCED_VFX_HALF_RES:
			return 1;
		case REDUCED_VFX_QUARTER_RES:
			return 2;
		default:
			return 0;
	}
}

Size2i TransparencyDBufferRD::compute_reduced_vfx_size(const Size2i &p_internal_size, ReducedVfxMode p_mode) {
	if (p_internal_size.x <= 0 || p_internal_size.y <= 0) {
		return Size2i(0, 0);
	}
	int shift = get_reduced_vfx_scale_shift(p_mode);
	if (shift == 0) {
		return p_internal_size;
	}
	return Size2i(MAX(1, p_internal_size.x >> shift), MAX(1, p_internal_size.y >> shift));
}

bool TransparencyDBufferRD::should_recreate_vfx_buffers(bool p_has_existing, const Size2i &p_current_size, const Size2i &p_requested_size) {
	if (p_requested_size.x <= 0 || p_requested_size.y <= 0) {
		return false;
	}
	return !p_has_existing || p_current_size != p_requested_size;
}

float TransparencyDBufferRD::compute_bilateral_weight(float p_spatial_dist_sq, float p_depth_diff, float p_spatial_sigma, float p_depth_sigma) {
	float ss = MAX(p_spatial_sigma, 1e-3f);
	float ds = MAX(p_depth_sigma, 1e-4f);
	float w_s = Math::exp(-MAX(p_spatial_dist_sq, 0.0f) / (2.0f * ss * ss));
	float w_z = Math::exp(-(p_depth_diff * p_depth_diff) / (2.0f * ds * ds));
	return w_s * w_z;
}

bool TransparencyDBufferRD::should_route_to_wboit(bool p_wboit_enabled, bool p_uses_screen_texture, int p_blend_mode, int p_alpha_antialiasing_mode, bool p_uses_depth_prepass_alpha, bool p_depth_draw_always, bool p_stencil_enabled, bool p_is_overdraw_debug) {
	if (!p_wboit_enabled || p_is_overdraw_debug) {
		return false;
	}
	// Refractive SCREEN_TEXTURE materials and custom blend modes (blend_add, blend_sub, blend_mul,
	// blend_premul_alpha) must stay on the sorted RENDER_LIST_ALPHA pass.
	if (p_uses_screen_texture || p_blend_mode != MaterialStorage::ShaderData::BLEND_MODE_MIX) {
		return false;
	}
	// Preserve alpha_to_coverage and alpha_to_coverage_and_one MSAA cutout behavior,
	// as well as explicit depth-writing and stencil materials.
	if (p_alpha_antialiasing_mode != 0 || p_uses_depth_prepass_alpha || p_depth_draw_always || p_stencil_enabled) {
		return false;
	}
	return true;
}

bool TransparencyDBufferRD::should_route_to_reduced_res_vfx(ReducedVfxMode p_mode, bool p_is_particles, bool p_uses_screen_texture, int p_blend_mode, int p_alpha_antialiasing_mode, bool p_uses_depth_prepass_alpha, bool p_depth_draw_always, bool p_stencil_enabled, bool p_is_overdraw_debug) {
	if (p_mode == REDUCED_VFX_DISABLED || !p_is_particles || p_is_overdraw_debug) {
		return false;
	}
	if (p_uses_screen_texture || p_blend_mode != MaterialStorage::ShaderData::BLEND_MODE_MIX) {
		return false;
	}
	if (p_alpha_antialiasing_mode != 0 || p_uses_depth_prepass_alpha || p_depth_draw_always || p_stencil_enabled) {
		return false;
	}
	return true;
}

bool TransparencyDBufferRD::can_activate_dbuffer_decals(bool p_setting_enabled, bool p_depth_prepass, bool p_partial_prepass, bool p_has_decals, bool p_decals_compatible, bool p_is_multiview, bool p_is_reflection_probe, bool p_has_rb_data, bool p_has_render_region) {
	// Strict guardrails: D-Buffer decals activate ONLY when a full depth prepass is already enabled
	// (never with partial or disabled prepass), in mono full-viewport renders (multiview and sub-rect
	// render_region fall back to inline clustered decals), and only when all active decals are D-Buffer
	// compatible (no emissive decals and no non-default per-layer cull_mask).
	return p_setting_enabled && p_depth_prepass && !p_partial_prepass && p_has_decals && p_decals_compatible && !p_is_multiview && !p_is_reflection_probe && p_has_rb_data && !p_has_render_region;
}

bool TransparencyDBufferRD::can_use_normal_cone_culling_with_decals(bool p_has_decals, bool p_using_dbuffer_decals, bool p_has_normal_decals) {
	// _pre_opaque_render builds 54-bin normal cones from pre-decal depth/normal prepass before
	// D-Buffer decals are projected and blended. Only allow normal-cone culling with D-Buffer decals
	// when no visible decal modifies surface normals.
	return !p_has_decals || (p_using_dbuffer_decals && !p_has_normal_decals);
}

bool TransparencyDBufferRD::can_dispatch_dbuffer_decals(bool p_using_dbuffer_decals, bool p_has_valid_cluster_buffer) {
	return p_using_dbuffer_decals && p_has_valid_cluster_buffer;
}

void TransparencyDBufferRD::init() {
	if (initialized) {
		return;
	}

	RD *rd = RD::get_singleton();

	{
		RD::SamplerState sampler_state;
		sampler_state.mag_filter = RD::SAMPLER_FILTER_NEAREST;
		sampler_state.min_filter = RD::SAMPLER_FILTER_NEAREST;
		sampler_state.repeat_u = RD::SAMPLER_REPEAT_MODE_CLAMP_TO_EDGE;
		sampler_state.repeat_v = RD::SAMPLER_REPEAT_MODE_CLAMP_TO_EDGE;
		sampler_state.repeat_w = RD::SAMPLER_REPEAT_MODE_CLAMP_TO_EDGE;
		nearest_sampler = rd->sampler_create(sampler_state);
	}

	Vector<String> raster_modes;
	raster_modes.push_back("");
	raster_modes.push_back("\n#define USE_MULTIVIEW\n");

	// WBOIT composite pass: standard alpha blend (SRC_ALPHA, ONE_MINUS_SRC_ALPHA) over opaque color target.
	{
		wboit_composite_shader.initialize(raster_modes);
		wboit_composite_version = wboit_composite_shader.version_create();

		RD::PipelineColorBlendState blend_state;
		RD::PipelineColorBlendState::Attachment att;
		att.enable_blend = true;
		att.color_blend_op = RD::BLEND_OP_ADD;
		att.src_color_blend_factor = RD::BLEND_FACTOR_SRC_ALPHA;
		att.dst_color_blend_factor = RD::BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
		att.alpha_blend_op = RD::BLEND_OP_ADD;
		att.src_alpha_blend_factor = RD::BLEND_FACTOR_ONE;
		att.dst_alpha_blend_factor = RD::BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
		blend_state.attachments.push_back(att);

		for (int i = 0; i < VARIANT_MAX; i++) {
			wboit_composite_pipelines[i].setup(
					wboit_composite_shader.version_get_shader(wboit_composite_version, i),
					RD::RENDER_PRIMITIVE_TRIANGLES,
					RD::PipelineRasterizationState(),
					RD::PipelineMultisampleState(),
					RD::PipelineDepthStencilState(),
					blend_state,
					0);
		}
	}

	// Reduced-res VFX depth downsample pass: writes gl_FragDepth + linear depth (R32F).
	{
		vfx_depth_downsample_shader.initialize(raster_modes);
		vfx_depth_downsample_version = vfx_depth_downsample_shader.version_create();

		RD::PipelineDepthStencilState depth_state;
		depth_state.enable_depth_test = true;
		depth_state.enable_depth_write = true;
		depth_state.depth_compare_operator = RD::COMPARE_OP_ALWAYS;

		RD::PipelineColorBlendState blend_state = RD::PipelineColorBlendState::create_disabled(1);

		for (int i = 0; i < VARIANT_MAX; i++) {
			vfx_depth_downsample_pipelines[i].setup(
					vfx_depth_downsample_shader.version_get_shader(vfx_depth_downsample_version, i),
					RD::RENDER_PRIMITIVE_TRIANGLES,
					RD::PipelineRasterizationState(),
					RD::PipelineMultisampleState(),
					depth_state,
					blend_state,
					0);
		}
	}

	// Joint bilateral VFX upsample composite pass: premultiplied-over (ONE, ONE_MINUS_SRC_ALPHA).
	{
		vfx_bilateral_upsample_shader.initialize(raster_modes);
		vfx_bilateral_upsample_version = vfx_bilateral_upsample_shader.version_create();

		RD::PipelineColorBlendState blend_state;
		RD::PipelineColorBlendState::Attachment att;
		att.enable_blend = true;
		att.color_blend_op = RD::BLEND_OP_ADD;
		att.src_color_blend_factor = RD::BLEND_FACTOR_ONE;
		att.dst_color_blend_factor = RD::BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
		att.alpha_blend_op = RD::BLEND_OP_ADD;
		att.src_alpha_blend_factor = RD::BLEND_FACTOR_ONE;
		att.dst_alpha_blend_factor = RD::BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
		blend_state.attachments.push_back(att);

		for (int i = 0; i < VARIANT_MAX; i++) {
			vfx_bilateral_upsample_pipelines[i].setup(
					vfx_bilateral_upsample_shader.version_get_shader(vfx_bilateral_upsample_version, i),
					RD::RENDER_PRIMITIVE_TRIANGLES,
					RD::PipelineRasterizationState(),
					RD::PipelineMultisampleState(),
					RD::PipelineDepthStencilState(),
					blend_state,
					0);
		}
	}

	// Prepass-gated D-Buffer decal compute pass.
	{
		Vector<String> compute_modes;
		compute_modes.push_back("");
		dbuffer_decal_shader.initialize(compute_modes);
		dbuffer_decal_version = dbuffer_decal_shader.version_create();
		dbuffer_decal_pipeline = rd->compute_pipeline_create(dbuffer_decal_shader.version_get_shader(dbuffer_decal_version, 0));
	}

	initialized = true;
}

void TransparencyDBufferRD::cleanup() {
	if (!initialized) {
		return;
	}

	RD *rd = RD::get_singleton();

	for (int i = 0; i < VARIANT_MAX; i++) {
		wboit_composite_pipelines[i].clear();
		vfx_depth_downsample_pipelines[i].clear();
		vfx_bilateral_upsample_pipelines[i].clear();
	}

	wboit_composite_shader.version_free(wboit_composite_version);
	vfx_depth_downsample_shader.version_free(vfx_depth_downsample_version);
	vfx_bilateral_upsample_shader.version_free(vfx_bilateral_upsample_version);

	if (dbuffer_decal_pipeline.is_valid()) {
		rd->free_rid(dbuffer_decal_pipeline);
		dbuffer_decal_pipeline = RID();
	}
	dbuffer_decal_shader.version_free(dbuffer_decal_version);

	if (nearest_sampler.is_valid()) {
		rd->free_rid(nearest_sampler);
		nearest_sampler = RID();
	}

	initialized = false;
}

TransparencyDBufferRD::~TransparencyDBufferRD() {
	cleanup();
}

void TransparencyDBufferRD::composite_wboit(RID p_dest_framebuffer, RID p_accum_texture, RID p_revealage_texture, bool p_multiview, const Rect2 &p_region) {
	ERR_FAIL_COND(!initialized);
	ERR_FAIL_COND(p_dest_framebuffer.is_null() || p_accum_texture.is_null() || p_revealage_texture.is_null());

	RD *rd = RD::get_singleton();
	UniformSetCacheRD *uniform_set_cache = UniformSetCacheRD::get_singleton();

	int variant = p_multiview ? VARIANT_MULTIVIEW : VARIANT_MONO;
	RID shader = wboit_composite_shader.version_get_shader(wboit_composite_version, variant);
	RD::FramebufferFormatID fb_format = rd->framebuffer_get_format(p_dest_framebuffer);
	RID pipeline = wboit_composite_pipelines[variant].get_render_pipeline(RD::INVALID_ID, fb_format);

	RD::Uniform u_accum(RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, 0, Vector<RID>({ nearest_sampler, p_accum_texture }));
	RD::Uniform u_reveal(RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, 1, Vector<RID>({ nearest_sampler, p_revealage_texture }));
	RID uniform_set = uniform_set_cache->get_cache(shader, 0, u_accum, u_reveal);

	RD::DrawListID draw_list = rd->draw_list_begin(p_dest_framebuffer, RD::DRAW_DEFAULT_ALL, Vector<Color>(), 0.0f, 0u, p_region);
	rd->draw_list_bind_render_pipeline(draw_list, pipeline);
	rd->draw_list_bind_uniform_set(draw_list, uniform_set, 0);
	rd->draw_list_draw(draw_list, false, 1, 3);
	rd->draw_list_end();
}

void TransparencyDBufferRD::downsample_vfx_depth(RID p_dest_framebuffer, RID p_source_depth, const Size2i &p_src_size, const Size2i &p_dst_size, int p_scale_shift, float p_z_near, float p_z_far, bool p_is_orthogonal, bool p_multiview) {
	ERR_FAIL_COND(!initialized);
	ERR_FAIL_COND(p_dest_framebuffer.is_null() || p_source_depth.is_null());

	RD *rd = RD::get_singleton();
	UniformSetCacheRD *uniform_set_cache = UniformSetCacheRD::get_singleton();

	int variant = p_multiview ? VARIANT_MULTIVIEW : VARIANT_MONO;
	RID shader = vfx_depth_downsample_shader.version_get_shader(vfx_depth_downsample_version, variant);
	RD::FramebufferFormatID fb_format = rd->framebuffer_get_format(p_dest_framebuffer);
	RID pipeline = vfx_depth_downsample_pipelines[variant].get_render_pipeline(RD::INVALID_ID, fb_format);

	RD::Uniform u_depth(RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, 0, Vector<RID>({ nearest_sampler, p_source_depth }));
	RID uniform_set = uniform_set_cache->get_cache(shader, 0, u_depth);

	VfxDepthDownsamplePushConstant pc = {};
	pc.src_size[0] = p_src_size.x;
	pc.src_size[1] = p_src_size.y;
	pc.dst_size[0] = p_dst_size.x;
	pc.dst_size[1] = p_dst_size.y;
	pc.scale_shift = p_scale_shift;
	pc.z_near = p_z_near;
	pc.z_far = p_z_far;
	pc.is_orthogonal = p_is_orthogonal ? 1u : 0u;

	RD::DrawListID draw_list = rd->draw_list_begin(p_dest_framebuffer, RD::DRAW_DEFAULT_ALL);
	rd->draw_list_bind_render_pipeline(draw_list, pipeline);
	rd->draw_list_bind_uniform_set(draw_list, uniform_set, 0);
	rd->draw_list_set_push_constant(draw_list, &pc, sizeof(pc));
	rd->draw_list_draw(draw_list, false, 1, 3);
	rd->draw_list_end();
}

void TransparencyDBufferRD::bilateral_upsample_vfx(RID p_dest_framebuffer, RID p_vfx_color, RID p_vfx_linear_depth, RID p_full_depth, const Size2i &p_full_size, const Size2i &p_low_size, float p_spatial_sigma, float p_depth_sigma, float p_z_near, float p_z_far, bool p_is_orthogonal, bool p_multiview, const Rect2 &p_region) {
	ERR_FAIL_COND(!initialized);
	ERR_FAIL_COND(p_dest_framebuffer.is_null() || p_vfx_color.is_null() || p_vfx_linear_depth.is_null() || p_full_depth.is_null());

	RD *rd = RD::get_singleton();
	UniformSetCacheRD *uniform_set_cache = UniformSetCacheRD::get_singleton();

	int variant = p_multiview ? VARIANT_MULTIVIEW : VARIANT_MONO;
	RID shader = vfx_bilateral_upsample_shader.version_get_shader(vfx_bilateral_upsample_version, variant);
	RD::FramebufferFormatID fb_format = rd->framebuffer_get_format(p_dest_framebuffer);
	RID pipeline = vfx_bilateral_upsample_pipelines[variant].get_render_pipeline(RD::INVALID_ID, fb_format);

	RD::Uniform u_vfx_color(RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, 0, Vector<RID>({ nearest_sampler, p_vfx_color }));
	RD::Uniform u_vfx_depth(RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, 1, Vector<RID>({ nearest_sampler, p_vfx_linear_depth }));
	RD::Uniform u_full_depth(RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, 2, Vector<RID>({ nearest_sampler, p_full_depth }));
	RID uniform_set = uniform_set_cache->get_cache(shader, 0, u_vfx_color, u_vfx_depth, u_full_depth);

	float ss = MAX(p_spatial_sigma, 1e-3f);
	float ds = MAX(p_depth_sigma, 1e-4f);

	VfxBilateralUpsamplePushConstant pc = {};
	pc.full_size[0] = p_full_size.x;
	pc.full_size[1] = p_full_size.y;
	pc.low_size[0] = p_low_size.x;
	pc.low_size[1] = p_low_size.y;
	pc.inv_two_sigma_s_sq = 1.0f / (2.0f * ss * ss);
	pc.inv_two_sigma_z_sq = 1.0f / (2.0f * ds * ds);
	pc.z_near = p_z_near;
	pc.z_far = p_z_far;
	pc.is_orthogonal = p_is_orthogonal ? 1u : 0u;

	RD::DrawListID draw_list = rd->draw_list_begin(p_dest_framebuffer, RD::DRAW_DEFAULT_ALL, Vector<Color>(), 0.0f, 0u, p_region);
	rd->draw_list_bind_render_pipeline(draw_list, pipeline);
	rd->draw_list_bind_uniform_set(draw_list, uniform_set, 0);
	rd->draw_list_set_push_constant(draw_list, &pc, sizeof(pc));
	rd->draw_list_draw(draw_list, false, 1, 3);
	rd->draw_list_end();
}

void TransparencyDBufferRD::project_dbuffer_decals(RID p_depth_texture, RID p_cluster_buffer, RID p_decal_buffer, RID p_decal_atlas_rects, RID p_decal_atlas, RID p_decal_atlas_srgb, RID p_decal_sampler, RID p_dbuffer_albedo, RID p_dbuffer_normal, RID p_dbuffer_orm, const DBufferDecalParams &p_params) {
	ERR_FAIL_COND(!initialized);
	ERR_FAIL_COND(p_depth_texture.is_null() || p_cluster_buffer.is_null() || p_decal_buffer.is_null() || p_dbuffer_albedo.is_null() || p_dbuffer_normal.is_null() || p_dbuffer_orm.is_null());

	RD *rd = RD::get_singleton();
	UniformSetCacheRD *uniform_set_cache = UniformSetCacheRD::get_singleton();

	RID shader = dbuffer_decal_shader.version_get_shader(dbuffer_decal_version, 0);

	LocalVector<RD::Uniform> uniforms;
	uniforms.push_back(RD::Uniform(RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, 0, Vector<RID>({ nearest_sampler, p_depth_texture })));
	uniforms.push_back(RD::Uniform(RD::UNIFORM_TYPE_STORAGE_BUFFER, 1, p_cluster_buffer));
	uniforms.push_back(RD::Uniform(RD::UNIFORM_TYPE_STORAGE_BUFFER, 2, p_decal_buffer));
	uniforms.push_back(RD::Uniform(RD::UNIFORM_TYPE_STORAGE_BUFFER, 3, p_decal_atlas_rects));
	uniforms.push_back(RD::Uniform(RD::UNIFORM_TYPE_TEXTURE, 4, p_decal_atlas));
	uniforms.push_back(RD::Uniform(RD::UNIFORM_TYPE_TEXTURE, 5, p_decal_atlas_srgb));
	uniforms.push_back(RD::Uniform(RD::UNIFORM_TYPE_SAMPLER, 6, p_decal_sampler));
	uniforms.push_back(RD::Uniform(RD::UNIFORM_TYPE_IMAGE, 7, p_dbuffer_albedo));
	uniforms.push_back(RD::Uniform(RD::UNIFORM_TYPE_IMAGE, 8, p_dbuffer_normal));
	uniforms.push_back(RD::Uniform(RD::UNIFORM_TYPE_IMAGE, 9, p_dbuffer_orm));

	RID uniform_set = uniform_set_cache->get_cache_vec(shader, 0, uniforms);

	DBufferDecalPushConstant pc = {};
	RendererRD::MaterialStorage::store_camera(p_params.inv_projection, pc.inv_projection);
	pc.screen_size[0] = p_params.screen_size.x;
	pc.screen_size[1] = p_params.screen_size.y;
	pc.cluster_shift = p_params.cluster_shift;
	pc.cluster_width = p_params.cluster_width;
	pc.cluster_type_size = p_params.cluster_type_size;
	pc.max_cluster_element_count_div_32 = p_params.max_cluster_element_count_div_32;
	pc.cluster_use_exponential = p_params.cluster_use_exponential ? 1u : 0u;
	pc.decal_use_mipmaps = p_params.decal_use_mipmaps ? 1u : 0u;
	pc.cluster_z_scale = p_params.cluster_z_scale;
	pc.cluster_z_offset = p_params.cluster_z_offset;
	pc.working_color_space = p_params.working_color_space;

	RD::ComputeListID compute_list = rd->compute_list_begin();
	rd->compute_list_bind_compute_pipeline(compute_list, dbuffer_decal_pipeline);
	rd->compute_list_bind_uniform_set(compute_list, uniform_set, 0);
	rd->compute_list_set_push_constant(compute_list, &pc, sizeof(pc));
	rd->compute_list_dispatch_threads(compute_list, p_params.screen_size.x, p_params.screen_size.y, 1);
	rd->compute_list_end();
}
