/**************************************************************************/
/*  test_transparency_dbuffer.cpp                                         */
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

TEST_FORCE_LINK(test_transparency_dbuffer)

#ifdef FORWARD_RD_ENABLED

#include "core/io/file_access.h"
#include "core/math/color.h"
#include "core/math/math_funcs.h"
#include "core/math/vector4.h"

#include "modules/modules_enabled.gen.h"
#ifdef MODULE_GLSLANG_ENABLED
#include "modules/glslang/shader_compile.h"
#endif
#include "servers/rendering/renderer_rd/forward_clustered/scene_shader_forward_clustered.h"
#include "servers/rendering/renderer_rd/forward_clustered/transparency_dbuffer_rd.h"
#include "servers/rendering/renderer_rd/storage_rd/material_storage.h"
#include "servers/rendering/renderer_rd/storage_rd/texture_storage.h"

namespace TestTransparencyDBuffer {

using RendererRD::MaterialStorage;
using RendererRD::TextureStorage;
using RendererRD::TransparencyDBufferRD;
using RendererSceneRenderImplementation::SceneShaderForwardClustered;

TEST_CASE("[TransparencyDBuffer] DecalData remains strictly 64 bytes") {
	static_assert(TextureStorage::DECAL_DATA_BYTE_SIZE == 64, "DecalData must remain 64 bytes");
	CHECK(TextureStorage::DECAL_DATA_BYTE_SIZE == 64);
}

TEST_CASE("[TransparencyDBuffer] WBOIT weight clamping and FP16 overflow safety across 60 overlapping layers") {
	// Near-camera HDR fragments: verify 60 overlapping layers stay strictly finite and below RGBA16F max (65504).
	Vector4 total_accum(0.0f, 0.0f, 0.0f, 0.0f);
	float revealage = 1.0f;

	for (int i = 0; i < 60; i++) {
		Vector4 frag_accum;
		float frag_rev = 0.0f;
		Color hdr_layer(16.0f, 8.0f, 4.0f, 0.5f);
		float depth = 0.1f + 0.05f * float(i);
		TransparencyDBufferRD::compute_wboit_fragment(hdr_layer, depth, frag_accum, frag_rev);

		CHECK(Math::is_finite(frag_accum.x));
		CHECK(Math::is_finite(frag_accum.y));
		CHECK(Math::is_finite(frag_accum.z));
		CHECK(Math::is_finite(frag_accum.w));
		CHECK(frag_accum.x <= TransparencyDBufferRD::WBOIT_MAX_ACCUM_PER_FRAG);
		CHECK(frag_accum.w <= TransparencyDBufferRD::WBOIT_MAX_ACCUM_PER_FRAG);

		total_accum += frag_accum;
		revealage *= (1.0f - frag_rev);
	}

	CHECK(total_accum.x < TransparencyDBufferRD::FP16_MAX_FINITE);
	CHECK(total_accum.y < TransparencyDBufferRD::FP16_MAX_FINITE);
	CHECK(total_accum.z < TransparencyDBufferRD::FP16_MAX_FINITE);
	CHECK(total_accum.w < TransparencyDBufferRD::FP16_MAX_FINITE);

	Color resolved = TransparencyDBufferRD::resolve_wboit_pixel(total_accum, revealage, Color(0.1f, 0.2f, 0.3f, 1.0f));
	CHECK(Math::is_finite(resolved.r));
	CHECK(Math::is_finite(resolved.g));
	CHECK(Math::is_finite(resolved.b));
	CHECK(resolved.r > 0.0f);

	// Sanitize NaN/Inf inputs cleanly.
	Vector4 nan_accum;
	float nan_rev = 0.0f;
	TransparencyDBufferRD::compute_wboit_fragment(Color(NAN, INFINITY, -5.0f, NAN), NAN, nan_accum, nan_rev);
	CHECK(Math::is_finite(nan_accum.x));
	CHECK(Math::is_finite(nan_accum.y));
	CHECK(Math::is_finite(nan_accum.z));
	CHECK(Math::is_finite(nan_accum.w));
	CHECK(nan_rev == 0.0f);
}

TEST_CASE("[TransparencyDBuffer] WBOIT is order-independent across arbitrary layer permutations") {
	struct Layer {
		Color color;
		float depth;
	};
	const Layer layers[4] = {
		{ Color(1.0f, 0.1f, 0.1f, 0.4f), 2.0f },
		{ Color(0.1f, 1.0f, 0.1f, 0.3f), 5.0f },
		{ Color(0.1f, 0.1f, 1.0f, 0.5f), 9.0f },
		{ Color(1.0f, 1.0f, 0.2f, 0.25f), 15.0f },
	};
	const Color bg(0.2f, 0.2f, 0.2f, 1.0f);

	auto accumulate_order = [&](const int p_order[4]) -> Color {
		Vector4 accum(0.0f, 0.0f, 0.0f, 0.0f);
		float rev = 1.0f;
		for (int i = 0; i < 4; i++) {
			Vector4 fa;
			float fr = 0.0f;
			const Layer &l = layers[p_order[i]];
			TransparencyDBufferRD::compute_wboit_fragment(l.color, l.depth, fa, fr);
			accum += fa;
			rev *= (1.0f - fr);
		}
		return TransparencyDBufferRD::resolve_wboit_pixel(accum, rev, bg);
	};

	const int order_fwd[4] = { 0, 1, 2, 3 };
	const int order_rev[4] = { 3, 2, 1, 0 };
	const int order_mix[4] = { 2, 0, 3, 1 };

	Color c_fwd = accumulate_order(order_fwd);
	Color c_rev = accumulate_order(order_rev);
	Color c_mix = accumulate_order(order_mix);

	CHECK(Math::is_equal_approx(c_fwd.r, c_rev.r, 1e-4f));
	CHECK(Math::is_equal_approx(c_fwd.g, c_rev.g, 1e-4f));
	CHECK(Math::is_equal_approx(c_fwd.b, c_rev.b, 1e-4f));
	CHECK(Math::is_equal_approx(c_fwd.r, c_mix.r, 1e-4f));
	CHECK(Math::is_equal_approx(c_fwd.g, c_mix.g, 1e-4f));
	CHECK(Math::is_equal_approx(c_fwd.b, c_mix.b, 1e-4f));

	// Closer layer (red at z=2) should contribute more strongly than farther layer (blue at z=9).
	CHECK(c_fwd.r > c_fwd.b);
}

TEST_CASE("[TransparencyDBuffer] Transparent routing preserves legacy SCREEN_TEXTURE, custom blend modes, and A2C") {
	const int mix = MaterialStorage::ShaderData::BLEND_MODE_MIX;
	const int add = MaterialStorage::ShaderData::BLEND_MODE_ADD;
	const int sub = MaterialStorage::ShaderData::BLEND_MODE_SUB;
	const int mul = MaterialStorage::ShaderData::BLEND_MODE_MUL;
	const int premul = MaterialStorage::ShaderData::BLEND_MODE_PREMULTIPLIED_ALPHA;
	const int a2c_off = SceneShaderForwardClustered::ShaderData::ALPHA_ANTIALIASING_OFF;
	const int a2c = SceneShaderForwardClustered::ShaderData::ALPHA_ANTIALIASING_ALPHA_TO_COVERAGE;
	const int a2c_one = SceneShaderForwardClustered::ShaderData::ALPHA_ANTIALIASING_ALPHA_TO_COVERAGE_AND_TO_ONE;

	// Disabled WBOIT routes nothing to WBOIT.
	CHECK_FALSE(TransparencyDBufferRD::should_route_to_wboit(false, false, mix, a2c_off, false, false, false, false));

	// Standard BLEND_MODE_MIX transparent mesh routes to WBOIT when enabled.
	CHECK(TransparencyDBufferRD::should_route_to_wboit(true, false, mix, a2c_off, false, false, false, false));

	// Refractive SCREEN_TEXTURE stays on RENDER_LIST_ALPHA.
	CHECK_FALSE(TransparencyDBufferRD::should_route_to_wboit(true, true, mix, a2c_off, false, false, false, false));

	// Custom blend modes stay on RENDER_LIST_ALPHA.
	CHECK_FALSE(TransparencyDBufferRD::should_route_to_wboit(true, false, add, a2c_off, false, false, false, false));
	CHECK_FALSE(TransparencyDBufferRD::should_route_to_wboit(true, false, sub, a2c_off, false, false, false, false));
	CHECK_FALSE(TransparencyDBufferRD::should_route_to_wboit(true, false, mul, a2c_off, false, false, false, false));
	CHECK_FALSE(TransparencyDBufferRD::should_route_to_wboit(true, false, premul, a2c_off, false, false, false, false));

	// A2C / A2C+one MSAA cutout modes stay on RENDER_LIST_ALPHA.
	CHECK_FALSE(TransparencyDBufferRD::should_route_to_wboit(true, false, mix, a2c, false, false, false, false));
	CHECK_FALSE(TransparencyDBufferRD::should_route_to_wboit(true, false, mix, a2c_one, false, false, false, false));

	// Explicit depth/stencil/overdraw modes stay on RENDER_LIST_ALPHA.
	CHECK_FALSE(TransparencyDBufferRD::should_route_to_wboit(true, false, mix, a2c_off, true, false, false, false));
	CHECK_FALSE(TransparencyDBufferRD::should_route_to_wboit(true, false, mix, a2c_off, false, true, false, false));
	CHECK_FALSE(TransparencyDBufferRD::should_route_to_wboit(true, false, mix, a2c_off, false, false, true, false));
	CHECK_FALSE(TransparencyDBufferRD::should_route_to_wboit(true, false, mix, a2c_off, false, false, false, true));

	// Reduced-res VFX routing: only eligible BLEND_MODE_MIX particles.
	CHECK_FALSE(TransparencyDBufferRD::should_route_to_reduced_res_vfx(TransparencyDBufferRD::REDUCED_VFX_DISABLED, true, false, mix, a2c_off, false, false, false, false));
	CHECK(TransparencyDBufferRD::should_route_to_reduced_res_vfx(TransparencyDBufferRD::REDUCED_VFX_HALF_RES, true, false, mix, a2c_off, false, false, false, false));
	CHECK(TransparencyDBufferRD::should_route_to_reduced_res_vfx(TransparencyDBufferRD::REDUCED_VFX_QUARTER_RES, true, false, mix, a2c_off, false, false, false, false));
	CHECK_FALSE(TransparencyDBufferRD::should_route_to_reduced_res_vfx(TransparencyDBufferRD::REDUCED_VFX_HALF_RES, false, false, mix, a2c_off, false, false, false, false));
	CHECK_FALSE(TransparencyDBufferRD::should_route_to_reduced_res_vfx(TransparencyDBufferRD::REDUCED_VFX_HALF_RES, true, true, mix, a2c_off, false, false, false, false));
	CHECK_FALSE(TransparencyDBufferRD::should_route_to_reduced_res_vfx(TransparencyDBufferRD::REDUCED_VFX_HALF_RES, true, false, add, a2c_off, false, false, false, false));
}

TEST_CASE("[TransparencyDBuffer] Reduced-res VFX dimensions and joint bilateral edge preservation") {
	CHECK(TransparencyDBufferRD::compute_reduced_vfx_size(Size2i(1920, 1080), TransparencyDBufferRD::REDUCED_VFX_DISABLED) == Size2i(1920, 1080));
	CHECK(TransparencyDBufferRD::compute_reduced_vfx_size(Size2i(1920, 1080), TransparencyDBufferRD::REDUCED_VFX_HALF_RES) == Size2i(960, 540));
	CHECK(TransparencyDBufferRD::compute_reduced_vfx_size(Size2i(1920, 1080), TransparencyDBufferRD::REDUCED_VFX_QUARTER_RES) == Size2i(480, 270));
	// Small/odd dimensions clamp safely to >= 1.
	CHECK(TransparencyDBufferRD::compute_reduced_vfx_size(Size2i(3, 1), TransparencyDBufferRD::REDUCED_VFX_QUARTER_RES) == Size2i(1, 1));

	// Joint bilateral weight: coplanar neighbor has high weight; across foreground silhouette depth jump has ~0 weight.
	float w_coplanar = TransparencyDBufferRD::compute_bilateral_weight(1.0f, 0.02f, 1.0f, 0.5f);
	float w_edge_jump = TransparencyDBufferRD::compute_bilateral_weight(1.0f, 10.0f, 1.0f, 0.5f);
	CHECK(w_coplanar > 0.5f);
	CHECK(w_edge_jump < 1e-6f);
	CHECK(w_coplanar > w_edge_jump * 1e5f);
}

TEST_CASE("[TransparencyDBuffer] Prepass-gated D-Buffer decal activation guardrails") {
	// Activates ONLY when setting enabled + full depth prepass + NOT partial prepass + has decals + normal viewport.
	CHECK(TransparencyDBufferRD::can_activate_dbuffer_decals(true, true, false, true, false, true));

	// Must NOT activate when setting disabled.
	CHECK_FALSE(TransparencyDBufferRD::can_activate_dbuffer_decals(false, true, false, true, false, true));
	// Must NOT activate when depth prepass is disabled.
	CHECK_FALSE(TransparencyDBufferRD::can_activate_dbuffer_decals(true, false, false, true, false, true));
	// Must NOT activate when partial depth prepass is active (conflicts.tsv guardrail).
	CHECK_FALSE(TransparencyDBufferRD::can_activate_dbuffer_decals(true, true, true, true, false, true));
	// Must NOT activate when there are no decals in the scene.
	CHECK_FALSE(TransparencyDBufferRD::can_activate_dbuffer_decals(true, true, false, false, false, true));
	// Must NOT activate for reflection probes or missing render buffer data.
	CHECK_FALSE(TransparencyDBufferRD::can_activate_dbuffer_decals(true, true, false, true, true, true));
	CHECK_FALSE(TransparencyDBufferRD::can_activate_dbuffer_decals(true, true, false, true, false, false));
}

#ifdef MODULE_GLSLANG_ENABLED
static String expand_glsl_includes(const String &p_path, int p_depth = 0) {
	if (p_depth > 8) {
		return String();
	}
	String src = FileAccess::get_file_as_string(p_path);
	if (src.is_empty()) {
		return src;
	}
	String base_dir = p_path.get_base_dir();
	Vector<String> lines = src.split("\n");
	String out;
	for (int i = 0; i < lines.size(); i++) {
		String trimmed = lines[i].strip_edges();
		if (trimmed.begins_with("#include \"")) {
			int end_q = trimmed.find("\"", 10);
			if (end_q != -1) {
				String inc_rel = trimmed.substr(10, end_q - 10);
				String inc_path = base_dir.path_join(inc_rel).simplify_path();
				out += expand_glsl_includes(inc_path, p_depth + 1) + "\n";
				continue;
			}
		}
		out += lines[i] + "\n";
	}
	return out;
}

static void check_stage_compiles(const String &p_path, RenderingDeviceCommons::ShaderStage p_stage, const String &p_marker, const String &p_next_marker, const String &p_defines = String()) {
	String full_src = expand_glsl_includes(p_path);
	REQUIRE_MESSAGE(!full_src.is_empty(), "Failed to read shader: ", p_path);

	int idx = full_src.find(p_marker);
	REQUIRE(idx != -1);
	int start = idx + p_marker.length();
	int end = p_next_marker.is_empty() ? -1 : full_src.find(p_next_marker, start);
	String stage_src = (end == -1) ? full_src.substr(start) : full_src.substr(start, end - start);
	if (stage_src.contains("#VERSION_DEFINES")) {
		stage_src = stage_src.replace("#VERSION_DEFINES", p_defines);
	}

	String err;
	Vector<uint8_t> spv = compile_glslang_shader(
			p_stage,
			stage_src,
			RenderingDeviceCommons::SHADER_LANGUAGE_VULKAN_VERSION_1_2,
			RenderingDeviceCommons::SHADER_SPIRV_VERSION_1_5,
			&err);
	if (spv.is_empty()) {
		FAIL_CHECK("SPIR-V compile failed for ", p_path, " [", p_marker, " ", p_defines, "]:\n", err);
	} else {
		CHECK(spv.size() > 0);
	}
}

TEST_CASE("[TransparencyDBuffer] SPIR-V compilation of WBOIT, bilateral VFX, and D-Buffer shaders") {
	String dir = "servers/rendering/renderer_rd/shaders/forward_clustered";
	if (!FileAccess::exists(dir.path_join("wboit_composite.glsl"))) {
		dir = String(__FILE__).get_base_dir().path_join("../../../servers/rendering/renderer_rd/shaders/forward_clustered").simplify_path();
	}

	// WBOIT composite (mono + multiview)
	check_stage_compiles(dir.path_join("wboit_composite.glsl"), RenderingDeviceCommons::SHADER_STAGE_VERTEX, "#[vertex]", "#[fragment]", "");
	check_stage_compiles(dir.path_join("wboit_composite.glsl"), RenderingDeviceCommons::SHADER_STAGE_FRAGMENT, "#[fragment]", "", "");
	check_stage_compiles(dir.path_join("wboit_composite.glsl"), RenderingDeviceCommons::SHADER_STAGE_VERTEX, "#[vertex]", "#[fragment]", "#define USE_MULTIVIEW");
	check_stage_compiles(dir.path_join("wboit_composite.glsl"), RenderingDeviceCommons::SHADER_STAGE_FRAGMENT, "#[fragment]", "", "#define USE_MULTIVIEW");

	// VFX depth downsample (mono + multiview)
	check_stage_compiles(dir.path_join("vfx_depth_downsample.glsl"), RenderingDeviceCommons::SHADER_STAGE_VERTEX, "#[vertex]", "#[fragment]", "");
	check_stage_compiles(dir.path_join("vfx_depth_downsample.glsl"), RenderingDeviceCommons::SHADER_STAGE_FRAGMENT, "#[fragment]", "", "");
	check_stage_compiles(dir.path_join("vfx_depth_downsample.glsl"), RenderingDeviceCommons::SHADER_STAGE_VERTEX, "#[vertex]", "#[fragment]", "#define USE_MULTIVIEW");
	check_stage_compiles(dir.path_join("vfx_depth_downsample.glsl"), RenderingDeviceCommons::SHADER_STAGE_FRAGMENT, "#[fragment]", "", "#define USE_MULTIVIEW");

	// VFX bilateral upsample (mono + multiview)
	check_stage_compiles(dir.path_join("vfx_bilateral_upsample.glsl"), RenderingDeviceCommons::SHADER_STAGE_VERTEX, "#[vertex]", "#[fragment]", "");
	check_stage_compiles(dir.path_join("vfx_bilateral_upsample.glsl"), RenderingDeviceCommons::SHADER_STAGE_FRAGMENT, "#[fragment]", "", "");
	check_stage_compiles(dir.path_join("vfx_bilateral_upsample.glsl"), RenderingDeviceCommons::SHADER_STAGE_VERTEX, "#[vertex]", "#[fragment]", "#define USE_MULTIVIEW");
	check_stage_compiles(dir.path_join("vfx_bilateral_upsample.glsl"), RenderingDeviceCommons::SHADER_STAGE_FRAGMENT, "#[fragment]", "", "#define USE_MULTIVIEW");

	// D-Buffer decal compute shader
	check_stage_compiles(dir.path_join("d_buffer_decal.glsl"), RenderingDeviceCommons::SHADER_STAGE_COMPUTE, "#[compute]", "", "");

	// Forward+ scene fragment shader: default path (with D-Buffer sampling) and MODE_WBOIT (mono + multiview).
	String scene_full = expand_glsl_includes(dir.path_join("scene_forward_clustered.glsl"));
	REQUIRE(!scene_full.is_empty());
	int frag_idx = scene_full.find("#[fragment]");
	REQUIRE(frag_idx != -1);
	String scene_frag = scene_full.substr(frag_idx + String("#[fragment]").length());
	scene_frag = scene_frag.replace("#MATERIAL_UNIFORMS", "");
	scene_frag = scene_frag.replace("#GLOBALS", "");
	scene_frag = scene_frag.replace("#CODE : FRAGMENT", "");

	const String scene_base_defines =
			"#define MAX_ROUGHNESS_LOD 7.0\n"
			"#define SDFGI_OCT_SIZE 8\n"
			"#define MAX_DIRECTIONAL_LIGHT_DATA_STRUCTS 8\n"
			"#define MAX_LIGHTMAP_TEXTURES 8\n"
			"#define MAX_LIGHTMAPS 8\n"
			"#define MATERIAL_UNIFORM_SET 2\n";

	const char *scene_variants[3] = {
		"",
		"#define MODE_WBOIT\n#define ALPHA_USED\n",
		"#define MODE_WBOIT\n#define ALPHA_USED\n#define USE_MULTIVIEW\n",
	};
	for (int i = 0; i < 3; i++) {
		String src = scene_frag.replace("#VERSION_DEFINES", scene_base_defines + scene_variants[i]);
		String err;
		Vector<uint8_t> spv = compile_glslang_shader(
				RenderingDeviceCommons::SHADER_STAGE_FRAGMENT,
				src,
				RenderingDeviceCommons::SHADER_LANGUAGE_VULKAN_VERSION_1_2,
				RenderingDeviceCommons::SHADER_SPIRV_VERSION_1_5,
				&err);
		if (spv.is_empty()) {
			FAIL_CHECK("SPIR-V compile failed for scene_forward_clustered.glsl [variant ", i, "]:\n", err);
		} else {
			CHECK(spv.size() > 0);
		}
	}
}
#endif

} // namespace TestTransparencyDBuffer

#endif // FORWARD_RD_ENABLED
