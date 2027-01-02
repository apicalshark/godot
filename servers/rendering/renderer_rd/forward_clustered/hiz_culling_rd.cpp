/**************************************************************************/
/*  hiz_culling_rd.cpp                                                    */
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

#include "hiz_culling_rd.h"

#include "servers/rendering/renderer_rd/storage_rd/material_storage.h"
#include "servers/rendering/renderer_rd/uniform_set_cache_rd.h"

#include <cmath>

using namespace RendererRD;

static _FORCE_INLINE_ void _store_projection_matrix(const Projection &p_mtx, float *p_array) {
	for (int i = 0; i < 4; i++) {
		for (int j = 0; j < 4; j++) {
			p_array[i * 4 + j] = p_mtx.columns[i][j];
		}
	}
}

void HiZCullingRD::ViewportBuffers::ensure_capacity(uint32_t p_count) {
	if (p_count == 0) {
		return;
	}
	RD *rd = RD::get_singleton();
	ERR_FAIL_NULL(rd);

	if (cull_ubo.is_null()) {
		cull_ubo = rd->uniform_buffer_create(sizeof(CullUBO));
	}

	if (p_count <= capacity && cull_items_buffer.is_valid()) {
		return;
	}

	if (cull_items_buffer.is_valid()) {
		rd->free_rid(cull_items_buffer);
	}
	if (visibility_buffer.is_valid()) {
		rd->free_rid(visibility_buffer);
	}
	if (indirect_pass1_buffer.is_valid()) {
		rd->free_rid(indirect_pass1_buffer);
	}
	if (indirect_pass2_buffer.is_valid()) {
		rd->free_rid(indirect_pass2_buffer);
	}

	capacity = MAX(256u, Math::next_power_of_2(p_count));

	cull_items_buffer = rd->storage_buffer_create(capacity * sizeof(CullItem));
	visibility_buffer = rd->storage_buffer_create(capacity * sizeof(uint32_t));
	indirect_pass1_buffer = rd->storage_buffer_create(capacity * INDIRECT_COMMAND_STRIDE_BYTES, Vector<uint8_t>(), RD::STORAGE_BUFFER_USAGE_DISPATCH_INDIRECT);
	indirect_pass2_buffer = rd->storage_buffer_create(capacity * INDIRECT_COMMAND_STRIDE_BYTES, Vector<uint8_t>(), RD::STORAGE_BUFFER_USAGE_DISPATCH_INDIRECT);
}

void HiZCullingRD::ViewportBuffers::free() {
	RD *rd = RD::get_singleton();
	if (!rd) {
		return;
	}
	if (cull_items_buffer.is_valid()) {
		rd->free_rid(cull_items_buffer);
		cull_items_buffer = RID();
	}
	if (visibility_buffer.is_valid()) {
		rd->free_rid(visibility_buffer);
		visibility_buffer = RID();
	}
	if (indirect_pass1_buffer.is_valid()) {
		rd->free_rid(indirect_pass1_buffer);
		indirect_pass1_buffer = RID();
	}
	if (indirect_pass2_buffer.is_valid()) {
		rd->free_rid(indirect_pass2_buffer);
		indirect_pass2_buffer = RID();
	}
	if (cull_ubo.is_valid()) {
		rd->free_rid(cull_ubo);
		cull_ubo = RID();
	}
	capacity = 0;
}

HiZCullingRD::HiZCullingRD() {
}

HiZCullingRD::~HiZCullingRD() {
	cleanup();
}

void HiZCullingRD::init() {
	if (initialized) {
		return;
	}

	{
		Vector<String> modes;
		modes.push_back("\n#define MODE_COPY_DEPTH\n");
		modes.push_back("\n#define MODE_COPY_DEPTH_MSAA\n");
		modes.push_back("\n");
		modes.push_back("\n#define MODE_ODD_WIDTH\n");
		modes.push_back("\n#define MODE_ODD_HEIGHT\n");
		modes.push_back("\n#define MODE_ODD_WIDTH\n#define MODE_ODD_HEIGHT\n");

		downsample_shader.initialize(modes);
		downsample_shader_version = downsample_shader.version_create();

		for (int i = 0; i < DOWNSAMPLE_MAX; i++) {
			downsample_pipelines[i].create_compute_pipeline(downsample_shader.version_get_shader(downsample_shader_version, i));
		}
	}

	{
		Vector<String> modes;
		modes.push_back("\n");
		cull_shader.initialize(modes);
		cull_shader_version = cull_shader.version_create();
		cull_pipeline.create_compute_pipeline(cull_shader.version_get_shader(cull_shader_version, 0));
	}

	initialized = true;
}

void HiZCullingRD::cleanup() {
	if (!initialized) {
		return;
	}

	for (int i = 0; i < DOWNSAMPLE_MAX; i++) {
		downsample_pipelines[i].free();
	}
	if (downsample_shader_version.is_valid()) {
		downsample_shader.version_free(downsample_shader_version);
		downsample_shader_version = RID();
	}

	cull_pipeline.free();
	if (cull_shader_version.is_valid()) {
		cull_shader.version_free(cull_shader_version);
		cull_shader_version = RID();
	}

	initialized = false;
}

void HiZCullingRD::build_hiz_pyramid(Ref<RenderSceneBuffersRD> p_render_buffers, uint64_t p_frame) {
	ERR_FAIL_COND(p_render_buffers.is_null());
	if (!initialized) {
		init();
	}

	UniformSetCacheRD *uniform_set_cache = UniformSetCacheRD::get_singleton();
	ERR_FAIL_NULL(uniform_set_cache);
	MaterialStorage *material_storage = MaterialStorage::get_singleton();
	ERR_FAIL_NULL(material_storage);

	p_render_buffers->ensure_hiz();
	if (!p_render_buffers->has_hiz()) {
		return;
	}

	Size2i base_size = p_render_buffers->get_internal_size();
	uint32_t mip_count = p_render_buffers->get_hiz_mipmap_count();
	uint32_t view_count = p_render_buffers->get_view_count();
	if (base_size.width <= 0 || base_size.height <= 0 || mip_count == 0) {
		return;
	}

	RID nearest_sampler = material_storage->sampler_rd_get_default(RSE::CANVAS_ITEM_TEXTURE_FILTER_NEAREST_WITH_MIPMAPS, RSE::CANVAS_ITEM_TEXTURE_REPEAT_DISABLED);
	RD *rd = RD::get_singleton();

	static const int texture_multisamples[RSE::VIEWPORT_MSAA_MAX] = { 1, 2, 4, 8 };
	const RSE::ViewportMSAA msaa = p_render_buffers->get_msaa_3d();
	const bool use_msaa = msaa != RSE::VIEWPORT_MSAA_DISABLED;
	const int msaa_samples = texture_multisamples[msaa];

	rd->draw_command_begin_label("Build Reverse-Z Hi-Z Pyramid");

	for (uint32_t v = 0; v < view_count; v++) {
		RID depth_tex = use_msaa ? p_render_buffers->get_depth_msaa(v) : p_render_buffers->get_depth_texture(v);

		// Mip 0: copy full-res depth into Hi-Z mip 0 (per-pixel min() across all MSAA samples when MSAA is enabled).
		{
			RID dest = p_render_buffers->get_hiz_slice(v, 0, 1);
			DownsamplePushConstant pc;
			pc.dest_size[0] = base_size.width;
			pc.dest_size[1] = base_size.height;
			pc.src_size[0] = base_size.width;
			pc.src_size[1] = base_size.height;
			pc.msaa_samples = msaa_samples;
			pc.pad = 0;

			DownsampleMode copy_mode = use_msaa ? DOWNSAMPLE_COPY_DEPTH_MSAA : DOWNSAMPLE_COPY_DEPTH;
			RID shader = downsample_shader.version_get_shader(downsample_shader_version, copy_mode);
			RD::Uniform u_source(RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, 0, Vector<RID>{ nearest_sampler, depth_tex });
			RD::Uniform u_dest(RD::UNIFORM_TYPE_IMAGE, 1, dest);

			RD::ComputeListID cl = rd->compute_list_begin();
			rd->compute_list_bind_compute_pipeline(cl, downsample_pipelines[copy_mode].get_rid());
			rd->compute_list_bind_uniform_set(cl, uniform_set_cache->get_cache(shader, 0, u_source, u_dest), 0);
			rd->compute_list_set_push_constant(cl, &pc, sizeof(pc));
			rd->compute_list_dispatch_threads(cl, pc.dest_size[0], pc.dest_size[1], 1);
			rd->compute_list_end();
		}

		// Mips 1..N-1: Reverse-Z minimum reduction with conservative odd-dimension handling.
		for (uint32_t m = 1; m < mip_count; m++) {
			RID source = p_render_buffers->get_hiz_slice(v, m - 1, 1);
			RID dest = p_render_buffers->get_hiz_slice(v, m, 1);

			Size2i parent_size(MAX(1, base_size.width >> (m - 1)), MAX(1, base_size.height >> (m - 1)));
			Size2i dst_size(MAX(1, base_size.width >> m), MAX(1, base_size.height >> m));

			bool is_width_odd = (parent_size.width > 1) && ((parent_size.width % 2) != 0);
			bool is_height_odd = (parent_size.height > 1) && ((parent_size.height % 2) != 0);

			DownsampleMode mode;
			if (is_width_odd && is_height_odd) {
				mode = DOWNSAMPLE_ODD_WIDTH_AND_HEIGHT;
			} else if (is_width_odd) {
				mode = DOWNSAMPLE_ODD_WIDTH;
			} else if (is_height_odd) {
				mode = DOWNSAMPLE_ODD_HEIGHT;
			} else {
				mode = DOWNSAMPLE_DEFAULT;
			}

			DownsamplePushConstant pc;
			pc.dest_size[0] = dst_size.width;
			pc.dest_size[1] = dst_size.height;
			pc.src_size[0] = parent_size.width;
			pc.src_size[1] = parent_size.height;
			pc.msaa_samples = 1;
			pc.pad = 0;

			RID shader = downsample_shader.version_get_shader(downsample_shader_version, mode);
			RD::Uniform u_source(RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, 0, Vector<RID>{ nearest_sampler, source });
			RD::Uniform u_dest(RD::UNIFORM_TYPE_IMAGE, 1, dest);

			RD::ComputeListID cl = rd->compute_list_begin();
			rd->compute_list_bind_compute_pipeline(cl, downsample_pipelines[mode].get_rid());
			rd->compute_list_bind_uniform_set(cl, uniform_set_cache->get_cache(shader, 0, u_source, u_dest), 0);
			rd->compute_list_set_push_constant(cl, &pc, sizeof(pc));
			rd->compute_list_dispatch_threads(cl, pc.dest_size[0], pc.dest_size[1], 1);
			rd->compute_list_end();
		}
	}

	rd->draw_command_end_label();
	p_render_buffers->set_hiz_built_frame(p_frame);
}

void HiZCullingRD::upload_cull_items(ViewportBuffers &p_buffers, const LocalVector<CullItem> &p_items) {
	if (p_items.is_empty()) {
		return;
	}
	p_buffers.ensure_capacity(p_items.size());
	RD::get_singleton()->buffer_update(p_buffers.cull_items_buffer, 0, p_items.size() * sizeof(CullItem), p_items.ptr());
}

void HiZCullingRD::dispatch_cull_pass(
		Ref<RenderSceneBuffersRD> p_render_buffers,
		ViewportBuffers &p_buffers,
		uint32_t p_item_count,
		uint32_t p_pass_index,
		bool p_history_valid,
		const Projection *p_view_projections,
		const Transform3D &p_cam_transform,
		const Projection *p_prev_view_projections,
		const Transform3D &p_prev_cam_transform,
		const Vector2 &p_taa_jitter,
		const Vector2 &p_prev_taa_jitter,
		const Rect2 &p_render_region,
		bool p_use_occluder_seeding) {
	if (p_item_count == 0) {
		return;
	}
	ERR_FAIL_COND(p_render_buffers.is_null());
	if (!initialized) {
		init();
	}

	UniformSetCacheRD *uniform_set_cache = UniformSetCacheRD::get_singleton();
	ERR_FAIL_NULL(uniform_set_cache);
	MaterialStorage *material_storage = MaterialStorage::get_singleton();
	ERR_FAIL_NULL(material_storage);

	p_render_buffers->ensure_hiz();
	ERR_FAIL_COND(!p_render_buffers->has_hiz());

	p_buffers.ensure_capacity(p_item_count);

	const uint32_t view_count = MIN(p_render_buffers->get_view_count(), 2u);
	const Size2i hiz_size = p_render_buffers->get_internal_size();
	const uint32_t mip_count = p_render_buffers->get_hiz_mipmap_count();

	Projection correction;
	correction.set_depth_correction(true);
	correction.add_jitter_offset(p_taa_jitter);

	Projection prev_correction;
	prev_correction.set_depth_correction(true);
	prev_correction.add_jitter_offset(p_prev_taa_jitter);

	Transform3D cam_inv = p_cam_transform.affine_inverse();
	Transform3D prev_cam_inv = p_prev_cam_transform.affine_inverse();

	CullUBO ubo = {};
	for (uint32_t v = 0; v < view_count; v++) {
		Projection vp = (correction * p_view_projections[v]) * Projection(cam_inv);
		Projection prev_vp = (prev_correction * p_prev_view_projections[v]) * Projection(prev_cam_inv);
		_store_projection_matrix(vp, ubo.view_proj[v]);
		_store_projection_matrix(prev_vp, ubo.prev_view_proj[v]);
	}
	if (view_count == 1) {
		memcpy(ubo.view_proj[1], ubo.view_proj[0], sizeof(ubo.view_proj[0]));
		memcpy(ubo.prev_view_proj[1], ubo.prev_view_proj[0], sizeof(ubo.prev_view_proj[0]));
	}

	ubo.hiz_size[0] = hiz_size.width;
	ubo.hiz_size[1] = hiz_size.height;
	ubo.hiz_mip_count = mip_count;
	ubo.view_count = view_count;
	ubo.item_count = p_item_count;
	ubo.pass_index = p_pass_index;
	ubo.history_valid = p_history_valid ? 1u : 0u;
	ubo.use_occluder_seeding = p_use_occluder_seeding ? 1u : 0u;

	if (p_render_region == Rect2() || p_render_region.size.x <= 0.0f || p_render_region.size.y <= 0.0f) {
		ubo.render_region_min[0] = 0;
		ubo.render_region_min[1] = 0;
		ubo.render_region_size[0] = hiz_size.width;
		ubo.render_region_size[1] = hiz_size.height;
	} else {
		const int32_t rx0 = CLAMP(int32_t(Math::floor(p_render_region.position.x)), 0, MAX(hiz_size.width - 1, 0));
		const int32_t ry0 = CLAMP(int32_t(Math::floor(p_render_region.position.y)), 0, MAX(hiz_size.height - 1, 0));
		const int32_t rx1 = CLAMP(int32_t(Math::ceil(p_render_region.position.x + p_render_region.size.x)), rx0 + 1, hiz_size.width);
		const int32_t ry1 = CLAMP(int32_t(Math::ceil(p_render_region.position.y + p_render_region.size.y)), ry0 + 1, hiz_size.height);
		ubo.render_region_min[0] = rx0;
		ubo.render_region_min[1] = ry0;
		ubo.render_region_size[0] = rx1 - rx0;
		ubo.render_region_size[1] = ry1 - ry0;
	}

	RD *rd = RD::get_singleton();
	rd->buffer_update(p_buffers.cull_ubo, 0, sizeof(CullUBO), &ubo);

	RID nearest_sampler = material_storage->sampler_rd_get_default(RSE::CANVAS_ITEM_TEXTURE_FILTER_NEAREST_WITH_MIPMAPS, RSE::CANVAS_ITEM_TEXTURE_REPEAT_DISABLED);
	RID hiz_v0 = p_render_buffers->get_hiz_texture(0);
	RID hiz_v1 = (view_count > 1) ? p_render_buffers->get_hiz_texture(1) : hiz_v0;
	RID indirect_buf = (p_pass_index == 0) ? p_buffers.indirect_pass1_buffer : p_buffers.indirect_pass2_buffer;

	RID shader = cull_shader.version_get_shader(cull_shader_version, 0);
	RD::Uniform u_params(RD::UNIFORM_TYPE_UNIFORM_BUFFER, 0, p_buffers.cull_ubo);
	RD::Uniform u_items(RD::UNIFORM_TYPE_STORAGE_BUFFER, 1, p_buffers.cull_items_buffer);
	RD::Uniform u_vis(RD::UNIFORM_TYPE_STORAGE_BUFFER, 2, p_buffers.visibility_buffer);
	RD::Uniform u_indirect(RD::UNIFORM_TYPE_STORAGE_BUFFER, 3, indirect_buf);
	RD::Uniform u_hiz0(RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, 4, Vector<RID>{ nearest_sampler, hiz_v0 });
	RD::Uniform u_hiz1(RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, 5, Vector<RID>{ nearest_sampler, hiz_v1 });

	rd->draw_command_begin_label(p_pass_index == 0 ? "GPU Hi-Z Cull Pass 1" : "GPU Hi-Z Cull Pass 2");

	RD::ComputeListID cl = rd->compute_list_begin();
	rd->compute_list_bind_compute_pipeline(cl, cull_pipeline.get_rid());
	rd->compute_list_bind_uniform_set(cl, uniform_set_cache->get_cache(shader, 0, u_params, u_items, u_vis, u_indirect, u_hiz0, u_hiz1), 0);
	rd->compute_list_dispatch_threads(cl, p_item_count, 1, 1);
	rd->compute_list_end();

	rd->draw_command_end_label();
}

// ============================================================================
// Pure CPU-testable helpers (exact mirrors of GPU shader & temporal policies).
// ============================================================================

uint32_t HiZCullingRD::compute_hiz_mipmap_count(const Size2i &p_size) {
	return RenderSceneBuffersRD::compute_hiz_mipmap_count(p_size);
}

float HiZCullingRD::downsample_hiz_2x2_reverse_z(const float *p_src, int p_src_w, int p_src_h, int p_dst_x, int p_dst_y) {
	auto fetch = [&](int x, int y) -> float {
		int cx = CLAMP(x, 0, p_src_w - 1);
		int cy = CLAMP(y, 0, p_src_h - 1);
		return p_src[cy * p_src_w + cx];
	};

	const int sx = p_dst_x * 2;
	const int sy = p_dst_y * 2;
	float depth = fetch(sx + 0, sy + 0);
	depth = MIN(depth, fetch(sx + 1, sy + 0));
	depth = MIN(depth, fetch(sx + 0, sy + 1));
	depth = MIN(depth, fetch(sx + 1, sy + 1));

	const bool odd_w = (p_src_w > 1) && ((p_src_w % 2) != 0);
	const bool odd_h = (p_src_h > 1) && ((p_src_h % 2) != 0);

	if (odd_w) {
		depth = MIN(depth, fetch(sx + 2, sy + 0));
		depth = MIN(depth, fetch(sx + 2, sy + 1));
	}
	if (odd_h) {
		depth = MIN(depth, fetch(sx + 0, sy + 2));
		depth = MIN(depth, fetch(sx + 1, sy + 2));
	}
	if (odd_w && odd_h) {
		depth = MIN(depth, fetch(sx + 2, sy + 2));
	}
	return depth;
}

bool HiZCullingRD::test_aabb_visible_reverse_z(const AABB &p_aabb, const Projection &p_view_proj, const Vector<Vector<float>> &p_hiz_mips, const Size2i &p_hiz_size, bool p_treat_offscreen_as_culled, const Rect2 &p_render_region) {
	if (p_hiz_mips.is_empty() || p_hiz_size.width <= 0 || p_hiz_size.height <= 0) {
		return true;
	}

	const Vector3 bmin = p_aabb.position;
	const Vector3 bmax = p_aabb.position + p_aabb.size;

	Vector2 ndc_min(1e30f, 1e30f);
	Vector2 ndc_max(-1e30f, -1e30f);
	float max_z = 0.0f;

	for (int i = 0; i < 8; i++) {
		Vector3 corner(
				(i & 1) ? bmax.x : bmin.x,
				(i & 2) ? bmax.y : bmin.y,
				(i & 4) ? bmax.z : bmin.z);
		Vector4 clip = p_view_proj.xform(Vector4(corner.x, corner.y, corner.z, 1.0f));
		if (clip.w <= 0.0f || clip.z >= clip.w) {
			return true;
		}
		float inv_w = 1.0f / clip.w;
		Vector2 ndc_xy(clip.x * inv_w, clip.y * inv_w);
		float ndc_z = clip.z * inv_w;
		ndc_min.x = MIN(ndc_min.x, ndc_xy.x);
		ndc_min.y = MIN(ndc_min.y, ndc_xy.y);
		ndc_max.x = MAX(ndc_max.x, ndc_xy.x);
		ndc_max.y = MAX(ndc_max.y, ndc_xy.y);
		max_z = MAX(max_z, ndc_z);
	}

	if (ndc_max.x < -1.0f || ndc_min.x > 1.0f || ndc_max.y < -1.0f || ndc_min.y > 1.0f) {
		return !p_treat_offscreen_as_culled;
	}

	Vector2 uv_min(CLAMP(ndc_min.x * 0.5f + 0.5f, 0.0f, 1.0f), CLAMP(ndc_min.y * 0.5f + 0.5f, 0.0f, 1.0f));
	Vector2 uv_max(CLAMP(ndc_max.x * 0.5f + 0.5f, 0.0f, 1.0f), CLAMP(ndc_max.y * 0.5f + 0.5f, 0.0f, 1.0f));

	Vector2 region_min(0.0f, 0.0f);
	Vector2 region_size(float(p_hiz_size.width), float(p_hiz_size.height));
	if (p_render_region != Rect2() && p_render_region.size.x > 0.0f && p_render_region.size.y > 0.0f) {
		const float rx0 = float(CLAMP(int32_t(Math::floor(p_render_region.position.x)), 0, MAX(p_hiz_size.width - 1, 0)));
		const float ry0 = float(CLAMP(int32_t(Math::floor(p_render_region.position.y)), 0, MAX(p_hiz_size.height - 1, 0)));
		const float rx1 = float(CLAMP(int32_t(Math::ceil(p_render_region.position.x + p_render_region.size.x)), int32_t(rx0) + 1, p_hiz_size.width));
		const float ry1 = float(CLAMP(int32_t(Math::ceil(p_render_region.position.y + p_render_region.size.y)), int32_t(ry0) + 1, p_hiz_size.height));
		region_min = Vector2(rx0, ry0);
		region_size = Vector2(rx1 - rx0, ry1 - ry0);
	}

	Vector2 px_min = region_min + uv_min * region_size;
	Vector2 px_max = region_min + uv_max * region_size;
	Vector2 px_size(
			MAX(px_max.x - px_min.x, 1.0f),
			MAX(px_max.y - px_min.y, 1.0f));

	Vector2 hiz_uv_min(CLAMP(px_min.x / float(p_hiz_size.width), 0.0f, 1.0f), CLAMP(px_min.y / float(p_hiz_size.height), 0.0f, 1.0f));
	Vector2 hiz_uv_max(CLAMP(px_max.x / float(p_hiz_size.width), 0.0f, 1.0f), CLAMP(px_max.y / float(p_hiz_size.height), 0.0f, 1.0f));

	int max_mip = MAX(int(p_hiz_mips.size()) - 1, 0);
	int mip = CLAMP(int(std::ceil(std::log2(MAX(px_size.x, px_size.y)))), 0, max_mip);

	const int reg_min_x = int(region_min.x);
	const int reg_min_y = int(region_min.y);
	const int reg_end_x = reg_min_x + int(region_size.x) - 1;
	const int reg_end_y = reg_min_y + int(region_size.y) - 1;

	auto compute_bounds = [&](int p_mip, int &r_mw, int &r_mh, int &r_x0, int &r_y0, int &r_x1, int &r_y1) {
		r_mw = MAX(1, p_hiz_size.width >> p_mip);
		r_mh = MAX(1, p_hiz_size.height >> p_mip);
		const int rmin_x = CLAMP(reg_min_x >> p_mip, 0, r_mw - 1);
		const int rmin_y = CLAMP(reg_min_y >> p_mip, 0, r_mh - 1);
		const int rmax_x = CLAMP(reg_end_x >> p_mip, rmin_x, r_mw - 1);
		const int rmax_y = CLAMP(reg_end_y >> p_mip, rmin_y, r_mh - 1);
		r_x0 = CLAMP(int(std::floor(hiz_uv_min.x * float(r_mw))), rmin_x, rmax_x);
		r_y0 = CLAMP(int(std::floor(hiz_uv_min.y * float(r_mh))), rmin_y, rmax_y);
		r_x1 = CLAMP(int(std::floor(hiz_uv_max.x * float(r_mw))), rmin_x, rmax_x);
		r_y1 = CLAMP(int(std::floor(hiz_uv_max.y * float(r_mh))), rmin_y, rmax_y);
	};

	int mw, mh, x0, y0, x1, y1;
	compute_bounds(mip, mw, mh, x0, y0, x1, y1);
	if ((x1 - x0) > 1 || (y1 - y0) > 1) {
		mip = MIN(mip + 1, max_mip);
		compute_bounds(mip, mw, mh, x0, y0, x1, y1);
	}

	const Vector<float> &mip_data = p_hiz_mips[mip];
	float d00 = mip_data[y0 * mw + x0];
	float d10 = mip_data[y0 * mw + x1];
	float d01 = mip_data[y1 * mw + x0];
	float d11 = mip_data[y1 * mw + x1];
	float z_occ = MIN(MIN(d00, d10), MIN(d01, d11));

	constexpr float DEPTH_EPSILON = 1e-6f;
	return (max_z + DEPTH_EPSILON) >= z_occ;
}

bool HiZCullingRD::detect_camera_cut(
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
		uint32_t p_prev_view_count) {
	if (!p_history_valid || p_last_frame == UINT64_MAX) {
		return true;
	}
	if (p_frame != p_last_frame + 1) {
		return true;
	}
	if (p_view_count != p_prev_view_count || p_cam_orthogonal != p_prev_cam_orthogonal) {
		return true;
	}

	// If the viewport switched cameras or reset prev_cam_transform so it no longer matches
	// the transform that produced the stored Hi-Z pyramid, treat as a camera cut.
	if (p_prev_cam_transform.origin.distance_squared_to(p_stored_prev_transform.origin) > 1e-3f) {
		return true;
	}
	Vector3 stored_fwd = -p_stored_prev_transform.basis.get_column(Vector3::AXIS_Z).normalized();
	Vector3 prev_fwd = -p_prev_cam_transform.basis.get_column(Vector3::AXIS_Z).normalized();
	if (stored_fwd.dot(prev_fwd) < 0.99f) {
		return true;
	}

	// Detect camera teleport (> 5m instant jump in a single frame).
	constexpr real_t TELEPORT_DIST_SQ = 25.0;
	if (p_cam_transform.origin.distance_squared_to(p_prev_cam_transform.origin) > TELEPORT_DIST_SQ) {
		return true;
	}

	// Detect instant camera orientation cut (> 90 deg forward or up snap in a single frame).
	Vector3 cur_fwd = -p_cam_transform.basis.get_column(Vector3::AXIS_Z).normalized();
	Vector3 cur_up = p_cam_transform.basis.get_column(Vector3::AXIS_Y).normalized();
	Vector3 prev_up = p_prev_cam_transform.basis.get_column(Vector3::AXIS_Y).normalized();
	if (cur_fwd.dot(prev_fwd) < 0.0f || cur_up.dot(prev_up) < 0.0f) {
		return true;
	}

	// Detect large FOV / projection scale discontinuity (> 25% jump in a single frame).
	float cur_scale_y = Math::abs(p_cam_projection.columns[1][1]);
	float prev_scale_y = Math::abs(p_prev_cam_projection.columns[1][1]);
	if (Math::abs(cur_scale_y - prev_scale_y) > 0.25f * MAX(cur_scale_y, 1e-4f)) {
		return true;
	}

	return false;
}

HiZCullingRD::BasepassTier HiZCullingRD::classify_basepass_tier(
		bool p_is_alpha_test,
		bool p_excludes_partial_prepass,
		float p_screen_coverage,
		float p_prepass_min_coverage,
		float p_near_alpha_min_coverage,
		bool p_use_partial_prepass) {
	if (p_is_alpha_test) {
		return (p_screen_coverage >= p_near_alpha_min_coverage) ? BASEPASS_TIER_NEAR_ALPHA_TEST : BASEPASS_TIER_FAR_ALPHA_TEST;
	}
	if (!p_excludes_partial_prepass && (!p_use_partial_prepass || p_screen_coverage >= p_prepass_min_coverage)) {
		return BASEPASS_TIER_PREPASSED_OPAQUE;
	}
	return BASEPASS_TIER_SMALL_OPAQUE;
}

HiZCullingRD::TwoPassCullResult HiZCullingRD::simulate_two_pass_cull_item(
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
		const Rect2 &p_render_region) {
	TwoPassCullResult result;
	const bool always_visible = (p_cull_flags & CULL_FLAG_ALWAYS_VISIBLE) != 0u;
	const bool is_seed_occluder = (p_cull_flags & CULL_FLAG_SEED_OCCLUDER) != 0u;

	// Pass 1 (mirrors hiz_cull.glsl pass_index == 0u).
	if (always_visible) {
		result.pass1_visible = true;
	} else if (!p_history_valid) {
		result.pass1_visible = p_use_occluder_seeding ? is_seed_occluder : true;
	} else {
		result.pass1_visible = test_aabb_visible_reverse_z(p_prev_aabb, p_prev_view_proj, p_prev_hiz_mips, p_hiz_size, true, p_render_region);
	}

	// Pass 2 (mirrors hiz_cull.glsl pass_index == 1u).
	if ((!p_history_valid && !p_use_occluder_seeding) || result.pass1_visible) {
		result.pass2_visible = false;
	} else {
		result.pass2_visible = always_visible || test_aabb_visible_reverse_z(p_cur_aabb, p_cur_view_proj, p_cur_hiz_mips, p_hiz_size, false, p_render_region);
	}

	return result;
}

HiZCullingRD::TierPrepassPolicy HiZCullingRD::evaluate_tier_and_prepass_policy(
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
		bool p_used_opaque_stencil) {
	TierPrepassPolicy policy;
	// Only effects that genuinely consume full pre-opaque depth, normal/roughness, voxelgi, or
	// opaque stencil buffers before the basepass require a full depth prepass.
	policy.requires_full_depth_prepass = p_is_reflection_probe ||
			p_using_ssao ||
			p_using_ssr ||
			p_using_sscs ||
			p_using_ssil ||
			p_using_voxelgi ||
			p_using_sdfgi ||
			p_ce_pre_opaque_depth ||
			p_ce_needs_normal_roughness ||
			p_debug_normal_buffer ||
			p_used_normal_texture ||
			p_used_opaque_stencil;
	policy.use_partial_depth_prepass = p_partial_prepass_setting && p_depth_prepass_enabled && !policy.requires_full_depth_prepass;
	// Decouple 4-tier basepass classification/ordering from partial Tier 0 prepass so 4-tier
	// sorting remains active under SSAO/SSR/SSIL/SSCS/GI/stencil/normal-texture and no-prepass.
	policy.use_basepass_tiers = (p_partial_prepass_setting || p_gpu_hiz_setting) && !p_is_reflection_probe;
	return policy;
}

HiZCullingRD::HiZFramePlan HiZCullingRD::plan_hiz_frame_passes(
		bool p_use_gpu_hiz_culling,
		bool p_hiz_history_valid,
		bool p_depth_pre_pass,
		bool p_use_partial_depth_prepass,
		bool p_use_basepass_tiers,
		uint32_t p_tier4_count,
		uint32_t p_opaque_element_count) {
	HiZFramePlan plan;
	if (!p_use_gpu_hiz_culling || p_opaque_element_count == 0u) {
		return plan;
	}

	// On first frame or camera cut, use Tier 4 large occluders to seed the Hi-Z pyramid in Pass 1
	// and run Pass 2 against the fresh current-frame Hi-Z pyramid so occluded Tiers 1-3 are still culled.
	plan.use_occluder_seeding = !p_hiz_history_valid && p_use_basepass_tiers && p_tier4_count > 0u && p_tier4_count < p_opaque_element_count;
	plan.run_pass2 = p_hiz_history_valid || plan.use_occluder_seeding;

	if (p_depth_pre_pass) {
		plan.build_hiz_after_prepass_pass1 = plan.run_pass2;
		// When partial prepass runs with occluder seeding (no prior history), all Tier 4 occluders
		// already executed in Pass 1 prepass, so Pass 2 prepass has no remaining Tier 4 work.
		plan.run_pass2_depth_prepass = plan.run_pass2 && !(p_use_partial_depth_prepass && !p_hiz_history_valid);
		plan.build_hiz_after_basepass_pass1 = false;
		plan.build_hiz_at_finalize = true;
	} else {
		// No-prepass path: build the Hi-Z pyramid exactly once per frame.
		// When Pass 2 runs, the pyramid built after Pass 1 is conservatively <= final Reverse-Z depth
		// and directly seeds next frame's Pass 1 without a redundant finalize rebuild.
		plan.build_hiz_after_prepass_pass1 = false;
		plan.run_pass2_depth_prepass = false;
		plan.build_hiz_after_basepass_pass1 = plan.run_pass2;
		plan.build_hiz_at_finalize = !plan.run_pass2;
	}

	return plan;
}

HiZCullingRD::BasepassMotionPolicy HiZCullingRD::evaluate_basepass_motion_policy(
		bool p_motion_vectors_required,
		bool p_is_fsr2,
		bool p_is_mfx) {
	BasepassMotionPolicy policy;
	// §1.3 invariant: always keep velocity output in the opaque basepass (never in depth prepass,
	// and never stripped into a separate direct-draw RENDER_LIST_MOTION pass that bypasses Hi-Z).
	policy.keep_velocity_in_basepass = p_motion_vectors_required;
	policy.use_separate_motion_pass = false;
	policy.clear_velocity_to_invalid_sentinel = p_motion_vectors_required && p_is_fsr2;
	policy.fill_background_motion_vectors = p_motion_vectors_required && p_is_mfx;
	return policy;
}
