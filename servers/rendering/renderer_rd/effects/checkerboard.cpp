/**************************************************************************/
/*  checkerboard.cpp                                                      */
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

#include "checkerboard.h"

#include "servers/rendering/renderer_rd/storage_rd/material_storage.h"
#include "servers/rendering/renderer_rd/uniform_set_cache_rd.h"
#include "servers/rendering/working_color_space.h"

using namespace RendererRD;

#define RB_SCOPE_CHECKERBOARD SNAME("checkerboard")
#define RB_TEX_CB_HISTORY_COLOR_0 SNAME("history_color_0")
#define RB_TEX_CB_HISTORY_COLOR_1 SNAME("history_color_1")
#define RB_TEX_CB_HISTORY_DEPTH_0 SNAME("history_depth_0")
#define RB_TEX_CB_HISTORY_DEPTH_1 SNAME("history_depth_1")

CheckerboardEffect::CheckerboardEffect() {
	Vector<String> modes;
	modes.push_back("\n");
	modes.push_back("\n#define USE_MSAA\n");

	shader.initialize(modes);
	shader_version = shader.version_create();
	for (int i = 0; i < MODE_MAX; i++) {
		pipelines[i].create_compute_pipeline(shader.version_get_shader(shader_version, i));
	}
}

CheckerboardEffect::~CheckerboardEffect() {
	for (int i = 0; i < MODE_MAX; i++) {
		pipelines[i].free();
	}
	shader.version_free(shader_version);
}

bool CheckerboardEffect::ensure_history(Ref<RenderSceneBuffersRD> p_render_buffers) {
	ERR_FAIL_COND_V(p_render_buffers.is_null(), false);

	bool has_history = p_render_buffers->has_texture(RB_SCOPE_CHECKERBOARD, RB_TEX_CB_HISTORY_COLOR_0) &&
			p_render_buffers->has_texture(RB_SCOPE_CHECKERBOARD, RB_TEX_CB_HISTORY_COLOR_1) &&
			p_render_buffers->has_texture(RB_SCOPE_CHECKERBOARD, RB_TEX_CB_HISTORY_DEPTH_0) &&
			p_render_buffers->has_texture(RB_SCOPE_CHECKERBOARD, RB_TEX_CB_HISTORY_DEPTH_1);
	if (!has_history) {
		Size2i target_size = p_render_buffers->get_target_size();
		uint32_t view_count = p_render_buffers->get_view_count();
		RD::DataFormat color_format = p_render_buffers->get_base_data_format();
		RD::DataFormat depth_format = RD::DATA_FORMAT_R32_SFLOAT;
		uint32_t usage = RD::TEXTURE_USAGE_SAMPLING_BIT | RD::TEXTURE_USAGE_STORAGE_BIT;

		p_render_buffers->create_texture(RB_SCOPE_CHECKERBOARD, RB_TEX_CB_HISTORY_COLOR_0, color_format, usage, RD::TEXTURE_SAMPLES_1, target_size, view_count, 1);
		p_render_buffers->create_texture(RB_SCOPE_CHECKERBOARD, RB_TEX_CB_HISTORY_COLOR_1, color_format, usage, RD::TEXTURE_SAMPLES_1, target_size, view_count, 1);
		p_render_buffers->create_texture(RB_SCOPE_CHECKERBOARD, RB_TEX_CB_HISTORY_DEPTH_0, depth_format, usage, RD::TEXTURE_SAMPLES_1, target_size, view_count, 1);
		p_render_buffers->create_texture(RB_SCOPE_CHECKERBOARD, RB_TEX_CB_HISTORY_DEPTH_1, depth_format, usage, RD::TEXTURE_SAMPLES_1, target_size, view_count, 1);
	}

	return has_history;
}

void CheckerboardEffect::process(const Parameters &p_params) {
	ERR_FAIL_COND(p_params.render_buffers.is_null());
	ERR_FAIL_COND(p_params.current_color.is_null() || p_params.current_depth.is_null() || p_params.velocity.is_null() || p_params.output.is_null());

	UniformSetCacheRD *uniform_set_cache = UniformSetCacheRD::get_singleton();
	ERR_FAIL_NULL(uniform_set_cache);
	MaterialStorage *material_storage = MaterialStorage::get_singleton();
	ERR_FAIL_NULL(material_storage);

	Ref<RenderSceneBuffersRD> rb = p_params.render_buffers;
	Size2i target_size = rb->get_target_size();
	Size2i qbuffer_size = rb->get_internal_size();

	// Ensure textures exist even if caller did not pre-call ensure_history(), while preserving caller's frame-wide has_history flag.
	bool existed_before = ensure_history(rb);
	bool has_history = p_params.has_history && existed_before;

	uint32_t write_slot = p_params.frame_parity & 1u;
	StringName read_color_name = (write_slot == 0u) ? RB_TEX_CB_HISTORY_COLOR_1 : RB_TEX_CB_HISTORY_COLOR_0;
	StringName write_color_name = (write_slot == 0u) ? RB_TEX_CB_HISTORY_COLOR_0 : RB_TEX_CB_HISTORY_COLOR_1;
	StringName read_depth_name = (write_slot == 0u) ? RB_TEX_CB_HISTORY_DEPTH_1 : RB_TEX_CB_HISTORY_DEPTH_0;
	StringName write_depth_name = (write_slot == 0u) ? RB_TEX_CB_HISTORY_DEPTH_0 : RB_TEX_CB_HISTORY_DEPTH_1;

	RID history_color_in = rb->get_texture_slice(RB_SCOPE_CHECKERBOARD, read_color_name, p_params.view, 0);
	RID history_color_out = rb->get_texture_slice(RB_SCOPE_CHECKERBOARD, write_color_name, p_params.view, 0);
	RID history_depth_in = rb->get_texture_slice(RB_SCOPE_CHECKERBOARD, read_depth_name, p_params.view, 0);
	RID history_depth_out = rb->get_texture_slice(RB_SCOPE_CHECKERBOARD, write_depth_name, p_params.view, 0);

	RID linear_sampler = material_storage->sampler_rd_get_default(RSE::CANVAS_ITEM_TEXTURE_FILTER_LINEAR, RSE::CANVAS_ITEM_TEXTURE_REPEAT_DISABLED);
	RID nearest_sampler = material_storage->sampler_rd_get_default(RSE::CANVAS_ITEM_TEXTURE_FILTER_NEAREST, RSE::CANVAS_ITEM_TEXTURE_REPEAT_DISABLED);

	PushConstant push_constant;
	push_constant.target_size[0] = target_size.x;
	push_constant.target_size[1] = target_size.y;
	push_constant.qbuffer_size[0] = qbuffer_size.x;
	push_constant.qbuffer_size[1] = qbuffer_size.y;
	push_constant.z_near = p_params.z_near;
	push_constant.z_far = p_params.z_far;
	push_constant.frame_parity = write_slot;
	push_constant.has_history = has_history ? 1u : 0u;
	push_constant.depth_threshold = 0.05f;
	push_constant.velocity_shear_threshold = 0.02f;
	push_constant.orthogonal = p_params.orthogonal ? 1u : 0u;
	push_constant.working_color_space = uint32_t(WorkingColorSpaceUtil::get_working_color_space());

	Mode mode = p_params.use_msaa ? MODE_MSAA : MODE_DEFAULT;
	RID shader_rid = shader.version_get_shader(shader_version, mode);
	ERR_FAIL_COND(shader_rid.is_null());

	RD::Uniform u_current_color(RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, 0, Vector<RID>({ nearest_sampler, p_params.current_color }));
	RD::Uniform u_history_color(RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, 1, Vector<RID>({ linear_sampler, history_color_in }));
	RD::Uniform u_current_depth(RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, 2, Vector<RID>({ nearest_sampler, p_params.current_depth }));
	RD::Uniform u_history_depth(RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, 3, Vector<RID>({ nearest_sampler, history_depth_in }));
	RD::Uniform u_velocity(RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, 4, Vector<RID>({ nearest_sampler, p_params.velocity }));
	RD::Uniform u_output(RD::UNIFORM_TYPE_IMAGE, 0, Vector<RID>({ p_params.output }));
	RD::Uniform u_history_color_out(RD::UNIFORM_TYPE_IMAGE, 1, Vector<RID>({ history_color_out }));
	RD::Uniform u_history_depth_out(RD::UNIFORM_TYPE_IMAGE, 2, Vector<RID>({ history_depth_out }));

	RD::ComputeListID compute_list = RD::get_singleton()->compute_list_begin();
	RD::get_singleton()->compute_list_bind_compute_pipeline(compute_list, pipelines[mode].get_rid());
	RD::get_singleton()->compute_list_bind_uniform_set(compute_list, uniform_set_cache->get_cache(shader_rid, 0, u_current_color, u_history_color, u_current_depth, u_history_depth, u_velocity), 0);
	RD::get_singleton()->compute_list_bind_uniform_set(compute_list, uniform_set_cache->get_cache(shader_rid, 1, u_output, u_history_color_out, u_history_depth_out), 1);
	RD::get_singleton()->compute_list_set_push_constant(compute_list, &push_constant, sizeof(PushConstant));
	RD::get_singleton()->compute_list_dispatch_threads(compute_list, target_size.x, target_size.y, 1);
	RD::get_singleton()->compute_list_end();
}
