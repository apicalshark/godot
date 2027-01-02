/**************************************************************************/
/*  spatial_upscaler.h                                                    */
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

#include "core/math/vector2.h"
#include "core/object/ref_counted.h"
#include "servers/rendering/rendering_server_enums.h"

class RenderSceneBuffersRD;

class SpatialUpscaler {
public:
	struct Context {
		Ref<RenderSceneBuffersRD> render_buffers;
		RID source_texture;
		RID destination_texture;
		RID depth_texture;
		RID velocity_texture;
		uint32_t view_index = 0;
		uint32_t frame_index = 0;
		Vector2 jitter;
		bool is_temporal = false;
	};

	virtual const Span<char> get_label() const = 0;
	virtual void ensure_context(Ref<RenderSceneBuffersRD> p_render_buffers) = 0;
	virtual void process(Ref<RenderSceneBuffersRD> p_render_buffers, RID p_source_rd_texture, RID p_destination_texture) = 0;

	virtual bool is_temporal() const { return false; }
	virtual void process_with_context(const Context &p_context);

	static void register_plugin(RSE::ViewportScaling3DMode p_mode, SpatialUpscaler *p_upscaler);
	static void unregister_plugin(RSE::ViewportScaling3DMode p_mode, SpatialUpscaler *p_upscaler = nullptr);
	static SpatialUpscaler *get_plugin(RSE::ViewportScaling3DMode p_mode);
	static bool has_plugin(RSE::ViewportScaling3DMode p_mode);
	static void clear_plugins();

	SpatialUpscaler() = default;
	virtual ~SpatialUpscaler() = default;
};
