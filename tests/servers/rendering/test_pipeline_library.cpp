/**************************************************************************/
/*  test_pipeline_library.cpp                                             */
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

#include "tests/test_macros.h"

TEST_FORCE_LINK(test_pipeline_library)

#include "modules/modules_enabled.gen.h"

#if defined(RD_ENABLED) && defined(VULKAN_ENABLED) && defined(MODULE_GLSLANG_ENABLED)

#include "core/io/image.h"
#include "core/os/os.h"
#include "core/templates/local_vector.h"
#ifdef VK_USE_PLATFORM_XLIB_KHR
#define Window X11Window
#endif
#include "drivers/vulkan/rendering_context_driver_vulkan.h"
#ifdef VK_USE_PLATFORM_XLIB_KHR
#undef Window
#endif
#include "servers/rendering/renderer_rd/pipeline_hash_map_rd.h"
#include "servers/rendering/rendering_device.h"

#include "modules/glslang/shader_compile.h"

namespace TestPipelineLibrary {

struct HeadlessRDContext {
	RenderingContextDriverVulkan *rcd = nullptr;
	RenderingDevice *rd = nullptr;
	LocalVector<RID> tracked_rids;

	bool init() {
		rcd = memnew(RenderingContextDriverVulkan);
		if (rcd->initialize() != OK || rcd->device_get_count() == 0) {
			memdelete(rcd);
			rcd = nullptr;
			return false;
		}

		rd = memnew(RenderingDevice);
		if (rd->initialize(rcd) != OK) {
			memdelete(rd);
			rd = nullptr;
			memdelete(rcd);
			rcd = nullptr;
			return false;
		}
		return true;
	}

	RID track(RID p_rid) {
		if (p_rid.is_valid()) {
			tracked_rids.push_back(p_rid);
		}
		return p_rid;
	}

	void cleanup() {
		if (rd) {
			for (int i = int(tracked_rids.size()) - 1; i >= 0; i--) {
				if (tracked_rids[i].is_valid()) {
					rd->free_rid(tracked_rids[i]);
				}
			}
			tracked_rids.clear();
			memdelete(rd);
			rd = nullptr;
		}
		if (rcd) {
			memdelete(rcd);
			rcd = nullptr;
		}
	}

	~HeadlessRDContext() {
		cleanup();
	}
};

static RID compile_graphics_shader(RenderingDevice *p_rd, const String &p_vert_glsl, const String &p_frag_glsl, const String &p_name) {
	String vert_err;
	Vector<uint8_t> vert_spirv = p_rd->shader_compile_spirv_from_source(RD::SHADER_STAGE_VERTEX, p_vert_glsl, RD::SHADER_LANGUAGE_GLSL, &vert_err, false);
	if (vert_spirv.is_empty() || !vert_err.is_empty()) {
		return RID();
	}

	String frag_err;
	Vector<uint8_t> frag_spirv = p_rd->shader_compile_spirv_from_source(RD::SHADER_STAGE_FRAGMENT, p_frag_glsl, RD::SHADER_LANGUAGE_GLSL, &frag_err, false);
	if (frag_spirv.is_empty() || !frag_err.is_empty()) {
		return RID();
	}

	Vector<RD::ShaderStageSPIRVData> stages;
	RD::ShaderStageSPIRVData vs;
	vs.shader_stage = RD::SHADER_STAGE_VERTEX;
	vs.spirv = vert_spirv;
	stages.push_back(vs);

	RD::ShaderStageSPIRVData fs;
	fs.shader_stage = RD::SHADER_STAGE_FRAGMENT;
	fs.spirv = frag_spirv;
	stages.push_back(fs);

	return p_rd->shader_create_from_spirv(stages, p_name);
}

static const char *TEST_VERT_GLSL = R"GLSL(
#version 450
layout(location = 0) in vec2 a_pos;
layout(location = 0) out vec2 v_uv;
void main() {
	v_uv = a_pos * 0.5 + 0.5;
	gl_Position = vec4(a_pos, 0.0, 1.0);
}
)GLSL";

static const char *TEST_FRAG_GLSL = R"GLSL(
#version 450
layout(constant_id = 0) const int COLOR_VARIANT = 0;
layout(location = 0) in vec2 v_uv;
layout(location = 0) out vec4 out_color;
void main() {
	if (COLOR_VARIANT == 0) {
		out_color = vec4(v_uv.x, v_uv.y, 0.25, 1.0);
	} else if (COLOR_VARIANT == 1) {
		out_color = vec4(0.2, 0.85, 0.4, 1.0);
	} else {
		out_color = vec4(0.9, 0.3, 0.15, 1.0);
	}
}
)GLSL";

static Vector<uint8_t> render_quad_with_pipeline(RenderingDevice *p_rd, RID p_fb, RID p_pipeline, RID p_va, RID p_color_tex) {
	Vector<Color> clear_colors;
	clear_colors.push_back(Color(0.0, 0.0, 0.0, 1.0));
	RD::DrawListID dl = p_rd->draw_list_begin(p_fb, RD::DRAW_CLEAR_COLOR_0, clear_colors);
	p_rd->draw_list_bind_render_pipeline(dl, p_pipeline);
	p_rd->draw_list_bind_vertex_array(dl, p_va);
	p_rd->draw_list_draw(dl, false, 1);
	p_rd->draw_list_end();
	p_rd->swap_buffers(true);
	return p_rd->texture_get_data(p_color_tex, 0);
}

TEST_CASE("[RenderingDevice][PipelineLibrary] Vulkan GPL 4-part fast-link, LTO rebuild, and pixel parity") {
	HeadlessRDContext ctx;
	if (!ctx.init()) {
		MESSAGE("Skipping Vulkan GPL test: no Vulkan ICD available.");
		return;
	}

	RenderingDevice *rd = ctx.rd;
	const uint32_t W = 64;
	const uint32_t H = 64;

	RID shader = ctx.track(compile_graphics_shader(rd, TEST_VERT_GLSL, TEST_FRAG_GLSL, "gpl_test_shader"));
	REQUIRE(shader.is_valid());

	RD::TextureFormat tf;
	tf.width = W;
	tf.height = H;
	tf.format = RD::DATA_FORMAT_R8G8B8A8_UNORM;
	tf.usage_bits = RD::TEXTURE_USAGE_COLOR_ATTACHMENT_BIT | RD::TEXTURE_USAGE_CAN_COPY_FROM_BIT;
	RID color_tex = ctx.track(rd->texture_create(tf, RD::TextureView()));
	REQUIRE(color_tex.is_valid());

	Vector<RID> fb_textures;
	fb_textures.push_back(color_tex);
	RID fb = ctx.track(rd->framebuffer_create(fb_textures));
	REQUIRE(fb.is_valid());
	RD::FramebufferFormatID fb_format = rd->framebuffer_get_format(fb);

	const float quad_verts[12] = {
		-1.0f, -1.0f, 1.0f, -1.0f, -1.0f, 1.0f,
		1.0f, -1.0f, 1.0f, 1.0f, -1.0f, 1.0f
	};
	Vector<uint8_t> vb_bytes;
	vb_bytes.resize(sizeof(quad_verts));
	memcpy(vb_bytes.ptrw(), quad_verts, sizeof(quad_verts));
	RID vb = ctx.track(rd->vertex_buffer_create(vb_bytes.size(), vb_bytes));
	REQUIRE(vb.is_valid());

	Vector<RD::VertexAttribute> attribs;
	RD::VertexAttribute va_attr;
	va_attr.location = 0;
	va_attr.offset = 0;
	va_attr.format = RD::DATA_FORMAT_R32G32_SFLOAT;
	va_attr.stride = sizeof(float) * 2;
	attribs.push_back(va_attr);
	RD::VertexFormatID vf = rd->vertex_format_create(attribs);

	Vector<RID> vbs;
	vbs.push_back(vb);
	RID va = ctx.track(rd->vertex_array_create(6, vf, vbs));
	REQUIRE(va.is_valid());

	RD::PipelineRasterizationState rast;
	RD::PipelineMultisampleState ms;
	RD::PipelineDepthStencilState ds;
	RD::PipelineColorBlendState blend = RD::PipelineColorBlendState::create_disabled(1);

	Ref<Image> composite;
	const bool save_screenshot = OS::get_singleton()->has_environment("GODOT_GPL_TEST_SAVE_SCREENSHOT");
	if (save_screenshot) {
		composite = Image::create_empty(W * 3 + 16, H * 2 + 12, false, Image::FORMAT_RGBA8);
		composite->fill(Color(0.12f, 0.12f, 0.14f, 1.0f));
	}

	// Test multiple specialization constant variants for both fast-link and LTO-optimized paths.
	for (int variant = 0; variant < 3; variant++) {
		Vector<RD::PipelineSpecializationConstant> spec;
		RD::PipelineSpecializationConstant sc;
		sc.constant_id = 0;
		sc.type = RD::PIPELINE_SPECIALIZATION_CONSTANT_TYPE_INT;
		sc.int_value = variant;
		spec.push_back(sc);

		RID fast_pipe = ctx.track(rd->render_pipeline_create(shader, fb_format, vf, RD::RENDER_PRIMITIVE_TRIANGLES, rast, ms, ds, blend, 0, 0, spec));
		REQUIRE(fast_pipe.is_valid());

		RID lto_pipe;
		{
			RD::PipelineOptimizeScope opt_scope(true);
			lto_pipe = ctx.track(rd->render_pipeline_create(shader, fb_format, vf, RD::RENDER_PRIMITIVE_TRIANGLES, rast, ms, ds, blend, 0, 0, spec));
		}
		REQUIRE(lto_pipe.is_valid());

		Vector<uint8_t> fast_pixels = render_quad_with_pipeline(rd, fb, fast_pipe, va, color_tex);
		Vector<uint8_t> lto_pixels = render_quad_with_pipeline(rd, fb, lto_pipe, va, color_tex);
		REQUIRE(fast_pixels.size() == int(W * H * 4));
		REQUIRE(lto_pixels.size() == int(W * H * 4));
		CHECK(memcmp(fast_pixels.ptr(), lto_pixels.ptr(), fast_pixels.size()) == 0);

		if (variant == 0) {
			// Verify non-zero gradient rendered cleanly (center pixel ~(128, 128, 64, 255)).
			int center_idx = ((H / 2) * W + (W / 2)) * 4;
			CHECK(fast_pixels[center_idx + 0] > 100);
			CHECK(fast_pixels[center_idx + 1] > 100);
			CHECK(fast_pixels[center_idx + 2] > 50);
			CHECK(fast_pixels[center_idx + 3] == 255);
		}

		if (save_screenshot) {
			Ref<Image> fast_img = Image::create_from_data(W, H, false, Image::FORMAT_RGBA8, fast_pixels);
			Ref<Image> lto_img = Image::create_from_data(W, H, false, Image::FORMAT_RGBA8, lto_pixels);
			int x_off = 4 + variant * (W + 4);
			composite->blit_rect(fast_img, Rect2i(0, 0, W, H), Point2i(x_off, 4));
			composite->blit_rect(lto_img, Rect2i(0, 0, W, H), Point2i(x_off, H + 8));
		}
	}

	if (save_screenshot) {
		composite->save_png("/tmp/vulkan_gpl_parity.png");
	}
}

TEST_CASE("[RenderingDevice][PipelineLibrary] Vulkan GPL combinatorial 4-part reuse and timing") {
	HeadlessRDContext ctx;
	if (!ctx.init()) {
		MESSAGE("Skipping Vulkan GPL combinatorial test: no Vulkan ICD available.");
		return;
	}

	RenderingDevice *rd = ctx.rd;
	if (!rd->is_pipeline_fast_link_supported()) {
		MESSAGE("Skipping Vulkan GPL combinatorial test: device does not expose VK_EXT_graphics_pipeline_library.");
		return;
	}

	RID shader = ctx.track(compile_graphics_shader(rd, TEST_VERT_GLSL, TEST_FRAG_GLSL, "gpl_combo_shader"));
	REQUIRE(shader.is_valid());

	RD::TextureFormat tf;
	tf.width = 32;
	tf.height = 32;
	tf.format = RD::DATA_FORMAT_R8G8B8A8_UNORM;
	tf.usage_bits = RD::TEXTURE_USAGE_COLOR_ATTACHMENT_BIT;
	RID color_tex = ctx.track(rd->texture_create(tf, RD::TextureView()));
	Vector<RID> fb_textures;
	fb_textures.push_back(color_tex);
	RID fb = ctx.track(rd->framebuffer_create(fb_textures));
	RD::FramebufferFormatID fb_format = rd->framebuffer_get_format(fb);

	Vector<RD::VertexAttribute> attribs;
	RD::VertexAttribute va_attr;
	va_attr.location = 0;
	va_attr.offset = 0;
	va_attr.format = RD::DATA_FORMAT_R32G32_SFLOAT;
	va_attr.stride = sizeof(float) * 2;
	attribs.push_back(va_attr);
	RD::VertexFormatID vf = rd->vertex_format_create(attribs);

	RD::PipelineMultisampleState ms;
	RD::PipelineDepthStencilState ds;

	const RD::PolygonCullMode cull_modes[3] = {
		RD::POLYGON_CULL_DISABLED,
		RD::POLYGON_CULL_FRONT,
		RD::POLYGON_CULL_BACK,
	};
	const RD::PipelineColorBlendState blend_states[2] = {
		RD::PipelineColorBlendState::create_disabled(1),
		RD::PipelineColorBlendState::create_blend(1),
	};

	uint64_t t0 = OS::get_singleton()->get_ticks_usec();
	for (int c = 0; c < 3; c++) {
		RD::PipelineRasterizationState rast;
		rast.cull_mode = cull_modes[c];
		for (int b = 0; b < 2; b++) {
			for (int variant = 0; variant < 3; variant++) {
				Vector<RD::PipelineSpecializationConstant> spec;
				RD::PipelineSpecializationConstant sc;
				sc.constant_id = 0;
				sc.type = RD::PIPELINE_SPECIALIZATION_CONSTANT_TYPE_INT;
				sc.int_value = variant;
				spec.push_back(sc);

				RID pipe = ctx.track(rd->render_pipeline_create(shader, fb_format, vf, RD::RENDER_PRIMITIVE_TRIANGLES, rast, ms, ds, blend_states[b], 0, 0, spec));
				REQUIRE(pipe.is_valid());
			}
		}
	}
	uint64_t fast_link_us = OS::get_singleton()->get_ticks_usec() - t0;

	uint64_t t1 = OS::get_singleton()->get_ticks_usec();
	{
		RD::PipelineOptimizeScope opt_scope(true);
		for (int c = 0; c < 3; c++) {
			RD::PipelineRasterizationState rast;
			rast.cull_mode = cull_modes[c];
			for (int b = 0; b < 2; b++) {
				for (int variant = 0; variant < 3; variant++) {
					Vector<RD::PipelineSpecializationConstant> spec;
					RD::PipelineSpecializationConstant sc;
					sc.constant_id = 0;
					sc.type = RD::PIPELINE_SPECIALIZATION_CONSTANT_TYPE_INT;
					sc.int_value = variant;
					spec.push_back(sc);

					RID pipe = ctx.track(rd->render_pipeline_create(shader, fb_format, vf, RD::RENDER_PRIMITIVE_TRIANGLES, rast, ms, ds, blend_states[b], 0, 0, spec));
					REQUIRE(pipe.is_valid());
				}
			}
		}
	}
	uint64_t lto_us = OS::get_singleton()->get_ticks_usec() - t1;

	MESSAGE("[Metrics][VulkanGPL] 18 combinatorial pipelines on ", rd->get_device_name().utf8().get_data(), ": fast_link=", fast_link_us, "us, lto=", lto_us, "us");
}

struct MockPipelineKey {
	int variant = 0;
	uint32_t hash() const { return uint32_t(variant + 100); }
};

struct MockPipelineOwner {
	RenderingDevice *rd = nullptr;
	RID shader;
	RD::FramebufferFormatID fb_format = RD::INVALID_FORMAT_ID;
	RD::VertexFormatID vf = RD::INVALID_FORMAT_ID;
	PipelineHashMapRD<MockPipelineKey, MockPipelineOwner, void (MockPipelineOwner::*)(MockPipelineKey)> hash_map;

	void create_pipeline(MockPipelineKey p_key) {
		RD::PipelineRasterizationState rast;
		RD::PipelineMultisampleState ms;
		RD::PipelineDepthStencilState ds;
		RD::PipelineColorBlendState blend = RD::PipelineColorBlendState::create_disabled(1);

		Vector<RD::PipelineSpecializationConstant> spec;
		RD::PipelineSpecializationConstant sc;
		sc.constant_id = 0;
		sc.type = RD::PIPELINE_SPECIALIZATION_CONSTANT_TYPE_INT;
		sc.int_value = p_key.variant;
		spec.push_back(sc);

		RID pipe = rd->render_pipeline_create(shader, fb_format, vf, RD::RENDER_PRIMITIVE_TRIANGLES, rast, ms, ds, blend, 0, 0, spec);
		if (pipe.is_valid()) {
			hash_map.add_compiled_pipeline(p_key.hash(), pipe);
		}
	}
};

TEST_CASE("[RenderingDevice][PipelineLibrary] PipelineHashMapRD async LTO optimization swap") {
	HeadlessRDContext ctx;
	if (!ctx.init()) {
		MESSAGE("Skipping PipelineHashMapRD LTO swap test: no Vulkan ICD available.");
		return;
	}

	RenderingDevice *rd = ctx.rd;
	if (!rd->is_pipeline_fast_link_supported()) {
		MESSAGE("Skipping LTO swap assertion: Vulkan device does not expose VK_EXT_graphics_pipeline_library.");
		return;
	}

	RID shader = ctx.track(compile_graphics_shader(rd, TEST_VERT_GLSL, TEST_FRAG_GLSL, "gpl_hashmap_shader"));
	REQUIRE(shader.is_valid());

	RD::TextureFormat tf;
	tf.width = 32;
	tf.height = 32;
	tf.format = RD::DATA_FORMAT_R8G8B8A8_UNORM;
	tf.usage_bits = RD::TEXTURE_USAGE_COLOR_ATTACHMENT_BIT | RD::TEXTURE_USAGE_CAN_COPY_FROM_BIT;
	RID color_tex = ctx.track(rd->texture_create(tf, RD::TextureView()));
	Vector<RID> fb_textures;
	fb_textures.push_back(color_tex);
	RID fb = ctx.track(rd->framebuffer_create(fb_textures));
	RD::FramebufferFormatID fb_format = rd->framebuffer_get_format(fb);

	Vector<RD::VertexAttribute> attribs;
	RD::VertexAttribute va_attr;
	va_attr.location = 0;
	va_attr.offset = 0;
	va_attr.format = RD::DATA_FORMAT_R32G32_SFLOAT;
	va_attr.stride = sizeof(float) * 2;
	attribs.push_back(va_attr);
	RD::VertexFormatID vf = rd->vertex_format_create(attribs);

	MockPipelineOwner owner;
	owner.rd = rd;
	owner.shader = shader;
	owner.fb_format = fb_format;
	owner.vf = vf;
	owner.hash_map.set_creation_object_and_function(&owner, &MockPipelineOwner::create_pipeline);

	MockPipelineKey key;
	key.variant = 1;
	RID fast_rid = owner.hash_map.get_pipeline(key, key.hash(), true, RSE::PIPELINE_SOURCE_DRAW);
	REQUIRE(fast_rid.is_valid());

	// Wait up to 2 seconds for the background LTO optimization task to complete and swap into hash_map.
	RID swapped_rid = fast_rid;
	for (int attempt = 0; attempt < 200; attempt++) {
		OS::get_singleton()->delay_usec(10000);
		swapped_rid = owner.hash_map.get_pipeline(key, key.hash(), false, RSE::PIPELINE_SOURCE_DRAW);
		if (swapped_rid.is_valid() && swapped_rid != fast_rid) {
			break;
		}
	}

	CHECK(swapped_rid.is_valid());
	CHECK(swapped_rid != fast_rid);

	// Advance frames so deferred disposal frees the superseded fast-linked pipeline cleanly.
	rd->swap_buffers(true);
	rd->swap_buffers(true);
	owner.hash_map.clear_pipelines();
	rd->swap_buffers(true);
}

} // namespace TestPipelineLibrary

#endif // RD_ENABLED && VULKAN_ENABLED && MODULE_GLSLANG_ENABLED
