/**************************************************************************/
/*  motion_blur.cpp                                                       */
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

#include "motion_blur.h"

#include "servers/rendering/renderer_rd/effects/copy_effects.h"
#include "servers/rendering/renderer_rd/storage_rd/material_storage.h"
#include "servers/rendering/renderer_rd/uniform_set_cache_rd.h"

using namespace RendererRD;

#define RB_SCOPE_MOTION_BLUR SNAME("MotionBlur")
#define RB_TILE_MAX SNAME("tile_max")
#define RB_NEIGHBOR_MAX SNAME("neighbor_max")
#define RB_OUTPUT SNAME("output")

MotionBlur::MotionBlur() {
	Vector<String> modes;
	modes.push_back("\n");

	tile_max_shader.initialize(modes);
	tile_max_version = tile_max_shader.version_create();
	tile_max_pipeline.create_compute_pipeline(tile_max_shader.version_get_shader(tile_max_version, 0));

	neighbor_max_shader.initialize(modes);
	neighbor_max_version = neighbor_max_shader.version_create();
	neighbor_max_pipeline.create_compute_pipeline(neighbor_max_shader.version_get_shader(neighbor_max_version, 0));

	gather_shader.initialize(modes);
	gather_version = gather_shader.version_create();
	gather_pipeline.create_compute_pipeline(gather_shader.version_get_shader(gather_version, 0));
}

MotionBlur::~MotionBlur() {
	tile_max_pipeline.free();
	tile_max_shader.version_free(tile_max_version);

	neighbor_max_pipeline.free();
	neighbor_max_shader.version_free(neighbor_max_version);

	gather_pipeline.free();
	gather_shader.version_free(gather_version);
}

bool MotionBlur::process(Ref<RenderSceneBuffersRD> p_render_buffers, const Settings &p_settings) {
	if (p_render_buffers.is_null() || p_settings.intensity <= 0.001f) {
		return false;
	}

	if (!p_render_buffers->has_velocity_buffer(false)) {
		// Graceful degradation on Mobile or when basepass motion vectors are unavailable.
		return false;
	}

	UniformSetCacheRD *uniform_set_cache = UniformSetCacheRD::get_singleton();
	ERR_FAIL_NULL_V(uniform_set_cache, false);
	MaterialStorage *material_storage = MaterialStorage::get_singleton();
	ERR_FAIL_NULL_V(material_storage, false);
	CopyEffects *copy_effects = CopyEffects::get_singleton();
	ERR_FAIL_NULL_V(copy_effects, false);

	Size2i internal_size = p_render_buffers->get_internal_size();
	if (internal_size.x <= 0 || internal_size.y <= 0) {
		return false;
	}

	Size2i tile_size(
			MAX((internal_size.x + TILE_K - 1) / TILE_K, 1),
			MAX((internal_size.y + TILE_K - 1) / TILE_K, 1));
	uint32_t view_count = p_render_buffers->get_view_count();

	uint32_t tile_usage = RD::TEXTURE_USAGE_SAMPLING_BIT | RD::TEXTURE_USAGE_STORAGE_BIT;
	if (!p_render_buffers->has_texture(RB_SCOPE_MOTION_BLUR, RB_TILE_MAX)) {
		p_render_buffers->create_texture(RB_SCOPE_MOTION_BLUR, RB_TILE_MAX, RD::DATA_FORMAT_R16G16_SFLOAT, tile_usage, RD::TEXTURE_SAMPLES_1, tile_size, view_count, 1, true, true);
	}
	if (!p_render_buffers->has_texture(RB_SCOPE_MOTION_BLUR, RB_NEIGHBOR_MAX)) {
		p_render_buffers->create_texture(RB_SCOPE_MOTION_BLUR, RB_NEIGHBOR_MAX, RD::DATA_FORMAT_R16G16_SFLOAT, tile_usage, RD::TEXTURE_SAMPLES_1, tile_size, view_count, 1, true, true);
	}
	if (!p_render_buffers->has_texture(RB_SCOPE_MOTION_BLUR, RB_OUTPUT)) {
		p_render_buffers->create_texture(RB_SCOPE_MOTION_BLUR, RB_OUTPUT, RD::DATA_FORMAT_R16G16B16A16_SFLOAT, tile_usage, RD::TEXTURE_SAMPLES_1, internal_size, view_count, 1, true, true);
	}

	RID linear_sampler = material_storage->sampler_rd_get_default(RSE::CANVAS_ITEM_TEXTURE_FILTER_LINEAR, RSE::CANVAS_ITEM_TEXTURE_REPEAT_DISABLED);
	RID nearest_sampler = material_storage->sampler_rd_get_default(RSE::CANVAS_ITEM_TEXTURE_FILTER_NEAREST, RSE::CANVAS_ITEM_TEXTURE_REPEAT_DISABLED);

	RID tile_max_s = tile_max_shader.version_get_shader(tile_max_version, 0);
	RID neighbor_max_s = neighbor_max_shader.version_get_shader(neighbor_max_version, 0);
	RID gather_s = gather_shader.version_get_shader(gather_version, 0);
	ERR_FAIL_COND_V(tile_max_s.is_null() || neighbor_max_s.is_null() || gather_s.is_null(), false);

	// Clamp max velocity to single-tile NeighborMax reach (TILE_K = 16 px) to prevent clipping at tile boundaries.
	const float max_velocity_px = float(TILE_K);

	RD::get_singleton()->draw_command_begin_label("Tile Motion Blur (McGuire 2012)");

	for (uint32_t v = 0; v < view_count; v++) {
		RID color_tex = p_render_buffers->get_internal_texture(v);
		RID depth_tex = p_render_buffers->get_depth_texture(v);
		RID velocity_tex = p_render_buffers->get_velocity_buffer(false, v);
		RID tile_max_tex = p_render_buffers->get_texture_slice(RB_SCOPE_MOTION_BLUR, RB_TILE_MAX, v, 0);
		RID neighbor_max_tex = p_render_buffers->get_texture_slice(RB_SCOPE_MOTION_BLUR, RB_NEIGHBOR_MAX, v, 0);
		RID output_tex = p_render_buffers->get_texture_slice(RB_SCOPE_MOTION_BLUR, RB_OUTPUT, v, 0);

		if (color_tex.is_null() || depth_tex.is_null() || velocity_tex.is_null()) {
			continue;
		}

		// Pass 1: TileMax
		{
			TileMaxPushConstant pc = {};
			pc.full_size[0] = internal_size.x;
			pc.full_size[1] = internal_size.y;
			pc.tile_size[0] = tile_size.x;
			pc.tile_size[1] = tile_size.y;
			pc.intensity = p_settings.intensity;
			pc.max_velocity_px = max_velocity_px;
			pc.tile_k = TILE_K;

			RD::Uniform u_vel(RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, 0, Vector<RID>({ nearest_sampler, velocity_tex }));
			RD::Uniform u_dst(RD::UNIFORM_TYPE_IMAGE, 0, tile_max_tex);

			RD::ComputeListID cl = RD::get_singleton()->compute_list_begin();
			RD::get_singleton()->compute_list_bind_compute_pipeline(cl, tile_max_pipeline.get_rid());
			RD::get_singleton()->compute_list_bind_uniform_set(cl, uniform_set_cache->get_cache(tile_max_s, 0, u_vel), 0);
			RD::get_singleton()->compute_list_bind_uniform_set(cl, uniform_set_cache->get_cache(tile_max_s, 1, u_dst), 1);
			RD::get_singleton()->compute_list_set_push_constant(cl, &pc, sizeof(TileMaxPushConstant));
			RD::get_singleton()->compute_list_dispatch_threads(cl, tile_size.x, tile_size.y, 1);
			RD::get_singleton()->compute_list_end();
		}

		// Pass 2: NeighborMax
		{
			NeighborMaxPushConstant pc = {};
			pc.tile_size[0] = tile_size.x;
			pc.tile_size[1] = tile_size.y;

			RD::Uniform u_tile(RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, 0, Vector<RID>({ nearest_sampler, tile_max_tex }));
			RD::Uniform u_dst(RD::UNIFORM_TYPE_IMAGE, 0, neighbor_max_tex);

			RD::ComputeListID cl = RD::get_singleton()->compute_list_begin();
			RD::get_singleton()->compute_list_bind_compute_pipeline(cl, neighbor_max_pipeline.get_rid());
			RD::get_singleton()->compute_list_bind_uniform_set(cl, uniform_set_cache->get_cache(neighbor_max_s, 0, u_tile), 0);
			RD::get_singleton()->compute_list_bind_uniform_set(cl, uniform_set_cache->get_cache(neighbor_max_s, 1, u_dst), 1);
			RD::get_singleton()->compute_list_set_push_constant(cl, &pc, sizeof(NeighborMaxPushConstant));
			RD::get_singleton()->compute_list_dispatch_threads(cl, tile_size.x, tile_size.y, 1);
			RD::get_singleton()->compute_list_end();
		}

		// Pass 3: Depth-weighted Gather with configurable shutter bias & blue-noise spatiotemporal dithering
		{
			GatherPushConstant pc = {};
			pc.full_size[0] = internal_size.x;
			pc.full_size[1] = internal_size.y;
			pc.tile_size[0] = tile_size.x;
			pc.tile_size[1] = tile_size.y;
			pc.intensity = p_settings.intensity;
			pc.shutter_bias = CLAMP(p_settings.shutter_bias, -0.5f, 0.5f);
			pc.max_velocity_px = max_velocity_px;
			int clamped_samples = CLAMP(p_settings.samples, 5, 31);
			if ((clamped_samples & 1) == 0) {
				clamped_samples = MIN(clamped_samples + 1, 31);
			}
			pc.samples = clamped_samples;
			pc.z_near = p_settings.z_near;
			pc.z_far = p_settings.z_far;
			pc.frame_index = p_settings.frame_index;
			pc.flags = p_settings.orthogonal ? 1u : 0u;
			pc.tile_k = TILE_K;

			RD::Uniform u_color(RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, 0, Vector<RID>({ linear_sampler, color_tex }));
			RD::Uniform u_depth(RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, 1, Vector<RID>({ nearest_sampler, depth_tex }));
			RD::Uniform u_vel(RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, 2, Vector<RID>({ nearest_sampler, velocity_tex }));
			RD::Uniform u_nmax(RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, 3, Vector<RID>({ nearest_sampler, neighbor_max_tex }));
			RD::Uniform u_dst(RD::UNIFORM_TYPE_IMAGE, 0, output_tex);

			RD::ComputeListID cl = RD::get_singleton()->compute_list_begin();
			RD::get_singleton()->compute_list_bind_compute_pipeline(cl, gather_pipeline.get_rid());
			RD::get_singleton()->compute_list_bind_uniform_set(cl, uniform_set_cache->get_cache(gather_s, 0, u_color, u_depth, u_vel, u_nmax), 0);
			RD::get_singleton()->compute_list_bind_uniform_set(cl, uniform_set_cache->get_cache(gather_s, 1, u_dst), 1);
			RD::get_singleton()->compute_list_set_push_constant(cl, &pc, sizeof(GatherPushConstant));
			RD::get_singleton()->compute_list_dispatch_threads(cl, internal_size.x, internal_size.y, 1);
			RD::get_singleton()->compute_list_end();
		}

		// Copy motion-blurred linear HDR result back into internal color buffer for downstream DoF, Bloom, and Tonemap.
		copy_effects->copy_to_rect(output_tex, color_tex, Rect2i(0, 0, internal_size.x, internal_size.y));
	}

	RD::get_singleton()->draw_command_end_label();
	return true;
}
