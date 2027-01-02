/**************************************************************************/
/*  checkerboard.h                                                        */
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

#include "servers/rendering/renderer_rd/pipeline_deferred_rd.h"
#include "servers/rendering/renderer_rd/shaders/effects/checkerboard_reconstruct.glsl.gen.h"
#include "servers/rendering/renderer_rd/storage_rd/render_scene_buffers_rd.h"

namespace RendererRD {

class CheckerboardEffect {
private:
	struct PushConstant {
		int32_t target_size[2];
		int32_t qbuffer_size[2];

		float z_near;
		float z_far;
		uint32_t frame_parity;
		uint32_t has_history;

		float depth_threshold;
		float velocity_shear_threshold;
		uint32_t orthogonal;
		uint32_t working_color_space;
	};

	enum Mode {
		MODE_DEFAULT,
		MODE_MSAA,
		MODE_MAX,
	};

	CheckerboardReconstructShaderRD shader;
	RID shader_version;
	PipelineDeferredRD pipelines[MODE_MAX];

public:
	struct Parameters {
		Ref<RenderSceneBuffersRD> render_buffers;
		uint32_t view = 0;
		RID current_color;
		RID current_depth;
		RID velocity;
		RID output;
		float z_near = 0.05f;
		float z_far = 4000.0f;
		uint32_t frame_parity = 0;
		bool has_history = false;
		bool orthogonal = false;
		bool use_msaa = false;
	};

	CheckerboardEffect();
	~CheckerboardEffect();

	// Ensures ping-pong history textures exist for all views and returns true if they already existed prior to this frame.
	bool ensure_history(Ref<RenderSceneBuffersRD> p_render_buffers);
	void process(const Parameters &p_params);
};

} // namespace RendererRD
