/**************************************************************************/
/*  motion_blur.h                                                         */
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
#include "servers/rendering/renderer_rd/shaders/effects/motion_blur_gather.glsl.gen.h"
#include "servers/rendering/renderer_rd/shaders/effects/motion_blur_neighbor_max.glsl.gen.h"
#include "servers/rendering/renderer_rd/shaders/effects/motion_blur_tile_max.glsl.gen.h"
#include "servers/rendering/renderer_rd/storage_rd/render_scene_buffers_rd.h"

namespace RendererRD {

class MotionBlur {
private:
	static constexpr int TILE_K = 16;

	struct TileMaxPushConstant {
		int32_t full_size[2];
		int32_t tile_size[2];

		float intensity;
		float max_velocity_px;
		int32_t tile_k;
		uint32_t pad;
	};

	struct NeighborMaxPushConstant {
		int32_t tile_size[2];
		uint32_t pad[2];
	};

	struct GatherPushConstant {
		int32_t full_size[2];
		int32_t tile_size[2];

		float intensity;
		float shutter_bias;
		float max_velocity_px;
		int32_t samples;

		float z_near;
		float z_far;
		uint32_t frame_index;
		uint32_t flags;

		int32_t tile_k;
		uint32_t pad[3];
	};

	MotionBlurTileMaxShaderRD tile_max_shader;
	RID tile_max_version;
	PipelineDeferredRD tile_max_pipeline;

	MotionBlurNeighborMaxShaderRD neighbor_max_shader;
	RID neighbor_max_version;
	PipelineDeferredRD neighbor_max_pipeline;

	MotionBlurGatherShaderRD gather_shader;
	RID gather_version;
	PipelineDeferredRD gather_pipeline;

public:
	struct Settings {
		float intensity = 0.5f;
		float shutter_bias = 0.0f;
		int samples = 11;
		float z_near = 0.05f;
		float z_far = 4000.0f;
		bool orthogonal = false;
		uint32_t frame_index = 0;
	};

	MotionBlur();
	~MotionBlur();

	// Runs three-pass McGuire (2012) tile-based motion blur (TileMax -> NeighborMax -> Gather).
	// Returns true if motion blur ran and updated the internal color buffer, or false if it degraded gracefully (e.g. missing velocity buffer on Mobile).
	bool process(Ref<RenderSceneBuffersRD> p_render_buffers, const Settings &p_settings);
};

} // namespace RendererRD
