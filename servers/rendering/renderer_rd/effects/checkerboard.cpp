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

using namespace RendererRD;

#define RB_SCOPE_CHECKERBOARD SNAME("checkerboard")
#define RB_TEX_CB_HISTORY_COLOR SNAME("history_color")
#define RB_TEX_CB_HISTORY_DEPTH SNAME("history_depth")

CheckerboardEffect::CheckerboardEffect() {
	Vector<String> modes;
	modes.push_back("\n");

	shader.initialize(modes);
	shader_version = shader.version_create();
	pipeline.create_compute_pipeline(shader.version_get_shader(shader_version, 0));
}

CheckerboardEffect::~CheckerboardEffect() {
	pipeline.free();
	shader.version_free(shader_version);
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
	uint32_t view_count = rb->get_view_count();

	bool has_history = rb->has_texture(RB_SCOPE_CHECKERBOARD, RB_TEX_CB_HISTORY_COLOR) && rb->has_texture(RB_SCOPE_CHECKERBOARD, RB_TEX_CB_HISTORY_DEPTH);
	if (!has_history) {
		RD::DataFormat color_format = rb->get_base_data_format();
		RD::DataFormat depth_format = rb->get_depth_format(false, false, rb->get_can_be_storage());
		uint32_t color_usage = RD::TEXTURE_USAGE_SAMPLING_BIT | RD::TEXTURE_USAGE_CAN_COPY_TO_BIT | RD::TEXTURE_USAGE_CAN_COPY_FROM_BIT | RD::TEXTURE_USAGE_STORAGE_BIT;
		uint32_t depth_usage = RD::TEXTURE_USAGE_SAMPLING_BIT | RD::TEXTURE_USAGE_CAN_COPY_TO_BIT | RD::TEXTURE_USAGE_CAN_COPY_FROM_BIT;

		rb->create_texture(RB_SCOPE_CHECKERBOARD, RB_TEX_CB_HISTORY_COLOR, color_format, color_usage, RD::TEXTURE_SAMPLES_1, target_size, view_count, 1);
		rb->create_texture(RB_SCOPE_CHECKERBOARD, RB_TEX_CB_HISTORY_DEPTH, depth_format, depth_usage, RD::TEXTURE_SAMPLES_1, qbuffer_size, view_count, 1);
	}

	RID history_color = rb->get_texture_slice(RB_SCOPE_CHECKERBOARD, RB_TEX_CB_HISTORY_COLOR, p_params.view, 0);
	RID history_depth = rb->get_texture_slice(RB_SCOPE_CHECKERBOARD, RB_TEX_CB_HISTORY_DEPTH, p_params.view, 0);

	RID linear_sampler = material_storage->sampler_rd_get_default(RSE::CANVAS_ITEM_TEXTURE_FILTER_LINEAR, RSE::CANVAS_ITEM_TEXTURE_REPEAT_DISABLED);
	RID nearest_sampler = material_storage->sampler_rd_get_default(RSE::CANVAS_ITEM_TEXTURE_FILTER_NEAREST, RSE::CANVAS_ITEM_TEXTURE_REPEAT_DISABLED);

	PushConstant push_constant;
	push_constant.target_size[0] = target_size.x;
	push_constant.target_size[1] = target_size.y;
	push_constant.qbuffer_size[0] = qbuffer_size.x;
	push_constant.qbuffer_size[1] = qbuffer_size.y;
	push_constant.z_near = p_params.z_near;
	push_constant.z_far = p_params.z_far;
	push_constant.frame_parity = p_params.frame_parity & 1u;
	push_constant.has_history = has_history ? 1u : 0u;
	push_constant.depth_threshold = 0.05f;
	push_constant.velocity_shear_threshold = 0.02f;
	push_constant.orthogonal = p_params.orthogonal ? 1u : 0u;
	push_constant.pad = 0u;

	RID shader_rid = shader.version_get_shader(shader_version, 0);
	ERR_FAIL_COND(shader_rid.is_null());

	RD::Uniform u_current_color(RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, 0, Vector<RID>({ nearest_sampler, p_params.current_color }));
	RD::Uniform u_history_color(RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, 1, Vector<RID>({ linear_sampler, history_color }));
	RD::Uniform u_current_depth(RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, 2, Vector<RID>({ nearest_sampler, p_params.current_depth }));
	RD::Uniform u_history_depth(RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, 3, Vector<RID>({ nearest_sampler, history_depth }));
	RD::Uniform u_velocity(RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, 4, Vector<RID>({ nearest_sampler, p_params.velocity }));
	RD::Uniform u_output(RD::UNIFORM_TYPE_IMAGE, 0, Vector<RID>({ p_params.output }));

	RD::ComputeListID compute_list = RD::get_singleton()->compute_list_begin();
	RD::get_singleton()->compute_list_bind_compute_pipeline(compute_list, pipeline.get_rid());
	RD::get_singleton()->compute_list_bind_uniform_set(compute_list, uniform_set_cache->get_cache(shader_rid, 0, u_current_color, u_history_color, u_current_depth, u_history_depth, u_velocity), 0);
	RD::get_singleton()->compute_list_bind_uniform_set(compute_list, uniform_set_cache->get_cache(shader_rid, 1, u_output), 1);
	RD::get_singleton()->compute_list_set_push_constant(compute_list, &push_constant, sizeof(PushConstant));
	RD::get_singleton()->compute_list_dispatch_threads(compute_list, target_size.x, target_size.y, 1);
	RD::get_singleton()->compute_list_end();

	// Persist reconstructed output and current depth as next frame's temporal history.
	RD::get_singleton()->texture_copy(p_params.output, history_color, Vector3(0, 0, 0), Vector3(0, 0, 0), Vector3(target_size.x, target_size.y, 1), 0, 0, 0, 0);
	RD::get_singleton()->texture_copy(p_params.current_depth, history_depth, Vector3(0, 0, 0), Vector3(0, 0, 0), Vector3(qbuffer_size.x, qbuffer_size.y, 1), 0, 0, 0, 0);
}
