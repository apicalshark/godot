/**************************************************************************/
/*  test_working_color_space.cpp                                          */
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

TEST_FORCE_LINK(test_working_color_space)

#include "core/config/project_settings.h"
#include "core/io/file_access.h"
#include "scene/resources/material.h"

#include "modules/modules_enabled.gen.h"
#ifdef MODULE_GLSLANG_ENABLED
#include "modules/glslang/shader_compile.h"
#endif
#include "servers/rendering/rendering_device_commons.h"
#include "servers/rendering/rendering_server.h"
#include "servers/rendering/shader_compiler.h"
#include "servers/rendering/storage/variant_converters.h"
#include "servers/rendering/working_color_space.h"
#ifdef RD_ENABLED
#include "servers/rendering/renderer_rd/storage_rd/material_storage.h"
#endif

#include <cmath>
#include <cstring>

namespace TestWorkingColorSpace {

TEST_CASE("[WorkingColorSpace] ProjectSettings registration and enum defaults") {
	ProjectSettings *ps = ProjectSettings::get_singleton();
	REQUIRE(ps != nullptr);
	CHECK(ps->has_setting("rendering/color_space/working_primaries"));
	CHECK(int(ps->get_setting("rendering/color_space/working_primaries")) == int(RenderingDeviceCommons::WORKING_COLOR_SPACE_REC709));
	CHECK(WorkingColorSpaceUtil::get_working_color_space() == RenderingDeviceCommons::WORKING_COLOR_SPACE_REC709);

	// Verify enum values match ProjectSettings hint ordering.
	CHECK(int(RenderingDeviceCommons::WORKING_COLOR_SPACE_REC709) == 0);
	CHECK(int(RenderingDeviceCommons::WORKING_COLOR_SPACE_REC2020) == 1);
	CHECK(int(RenderingDeviceCommons::WORKING_COLOR_SPACE_ACESCG) == 2);
}

TEST_CASE("[WorkingColorSpace] Rec.709 bit-compatibility and wide-gamut round-trip accuracy") {
	const Color test_colors[] = {
		Color(0.0f, 0.0f, 0.0f, 1.0f),
		Color(1.0f, 1.0f, 1.0f, 1.0f),
		Color(1.0f, 0.0f, 0.0f, 0.5f),
		Color(0.0f, 1.0f, 0.0f, 0.25f),
		Color(0.0f, 0.0f, 1.0f, 0.75f),
		Color(0.18f, 0.5f, 0.82f, 0.9f),
		Color(12.0f, 0.5f, 0.05f, 1.0f),
	};

	// 1. Rec.709 is an exact bit-for-bit identity.
	for (const Color &c : test_colors) {
		Color to_w = WorkingColorSpaceUtil::rec709_linear_to_working(c, RenderingDeviceCommons::WORKING_COLOR_SPACE_REC709);
		Color from_w = WorkingColorSpaceUtil::working_to_rec709_linear(c, RenderingDeviceCommons::WORKING_COLOR_SPACE_REC709);
		CHECK(to_w.r == c.r);
		CHECK(to_w.g == c.g);
		CHECK(to_w.b == c.b);
		CHECK(to_w.a == c.a);
		CHECK(from_w.r == c.r);
		CHECK(from_w.g == c.g);
		CHECK(from_w.b == c.b);
		CHECK(from_w.a == c.a);
	}

	// 2. Rec.2020 and ACEScg round-trip accuracy, white point preservation, and alpha invariance.
	const RenderingDeviceCommons::WorkingColorSpace wide_spaces[] = {
		RenderingDeviceCommons::WORKING_COLOR_SPACE_REC2020,
		RenderingDeviceCommons::WORKING_COLOR_SPACE_ACESCG,
	};
	for (RenderingDeviceCommons::WorkingColorSpace space : wide_spaces) {
		for (const Color &c : test_colors) {
			Color w = WorkingColorSpaceUtil::rec709_linear_to_working(c, space);
			Color rt = WorkingColorSpaceUtil::working_to_rec709_linear(w, space);
			CHECK(w.a == c.a);
			CHECK(rt.a == c.a);
			CHECK(rt.r == doctest::Approx(c.r).epsilon(1e-4f));
			CHECK(rt.g == doctest::Approx(c.g).epsilon(1e-4f));
			CHECK(rt.b == doctest::Approx(c.b).epsilon(1e-4f));
		}

		// White (1, 1, 1) maps to (1, 1, 1).
		Color white_w = WorkingColorSpaceUtil::rec709_linear_to_working(Color(1.0f, 1.0f, 1.0f, 1.0f), space);
		CHECK(white_w.r == doctest::Approx(1.0f).epsilon(1e-5f));
		CHECK(white_w.g == doctest::Approx(1.0f).epsilon(1e-5f));
		CHECK(white_w.b == doctest::Approx(1.0f).epsilon(1e-5f));

		// Rec.709 primaries lie strictly inside Rec.2020 and ACEScg (all channels >= 0).
		for (const Color &primary : { Color(1.0f, 0.0f, 0.0f), Color(0.0f, 1.0f, 0.0f), Color(0.0f, 0.0f, 1.0f) }) {
			Color pw = WorkingColorSpaceUtil::rec709_linear_to_working(primary, space);
			CHECK(pw.r > 0.0f);
			CHECK(pw.g > 0.0f);
			CHECK(pw.b > 0.0f);
		}
	}

	// 3. Working-primary luminance weights.
	const Vector3 luma_709 = WorkingColorSpaceUtil::get_working_luminance_weights(RenderingDeviceCommons::WORKING_COLOR_SPACE_REC709);
	const Vector3 luma_2020 = WorkingColorSpaceUtil::get_working_luminance_weights(RenderingDeviceCommons::WORKING_COLOR_SPACE_REC2020);
	const Vector3 luma_acescg = WorkingColorSpaceUtil::get_working_luminance_weights(RenderingDeviceCommons::WORKING_COLOR_SPACE_ACESCG);

	CHECK(luma_709 == Vector3(0.2126f, 0.7152f, 0.0722f));
	CHECK((luma_709.x + luma_709.y + luma_709.z) == doctest::Approx(1.0f).epsilon(1e-5f));
	CHECK((luma_2020.x + luma_2020.y + luma_2020.z) == doctest::Approx(1.0f).epsilon(1e-5f));
	CHECK((luma_acescg.x + luma_acescg.y + luma_acescg.z) == doctest::Approx(1.0f).epsilon(1e-5f));

	// Rec.709 and Rec.2020 share the D65 white point, so luminance Y is preserved across the transform.
	for (const Color &c : test_colors) {
		Color c2020 = WorkingColorSpaceUtil::rec709_linear_to_working(c, RenderingDeviceCommons::WORKING_COLOR_SPACE_REC2020);
		float y_709 = luma_709.dot(Vector3(c.r, c.g, c.b));
		float y_2020 = luma_2020.dot(Vector3(c2020.r, c2020.g, c2020.b));
		CHECK(y_2020 == doctest::Approx(y_709).epsilon(1e-3f));
	}

	// 4. Variant converter writes converted linear working primaries for source_color uniforms.
	const Color srgb_red(1.0f, 0.0f, 0.0f, 0.75f);
	Vector4 vec_709 = convert_to_vector<Vector4>(srgb_red, true, RenderingDeviceCommons::WORKING_COLOR_SPACE_REC709);
	Vector4 vec_2020 = convert_to_vector<Vector4>(srgb_red, true, RenderingDeviceCommons::WORKING_COLOR_SPACE_REC2020);
	Vector4 vec_acescg = convert_to_vector<Vector4>(srgb_red, true, RenderingDeviceCommons::WORKING_COLOR_SPACE_ACESCG);

	CHECK(vec_709.x == doctest::Approx(1.0f));
	CHECK(vec_709.y == doctest::Approx(0.0f));
	CHECK(vec_709.z == doctest::Approx(0.0f));
	CHECK(vec_709.w == doctest::Approx(0.75f));

	CHECK(vec_2020.x == doctest::Approx(0.62740390f).epsilon(1e-5f));
	CHECK(vec_2020.y == doctest::Approx(0.06909729f).epsilon(1e-5f));
	CHECK(vec_2020.z == doctest::Approx(0.01639144f).epsilon(1e-5f));
	CHECK(vec_2020.w == doctest::Approx(0.75f));

	CHECK(vec_acescg.x == doctest::Approx(0.61309740f).epsilon(1e-5f));
	CHECK(vec_acescg.y == doctest::Approx(0.07019372f).epsilon(1e-5f));
	CHECK(vec_acescg.z == doctest::Approx(0.02061559f).epsilon(1e-5f));
	CHECK(vec_acescg.w == doctest::Approx(0.75f));

	// Non-linear_color (raw Vec4 / non-source_color) must NOT be converted.
	Vector4 vec_raw = convert_to_vector<Vector4>(srgb_red, false, RenderingDeviceCommons::WORKING_COLOR_SPACE_REC2020);
	CHECK(vec_raw.x == doctest::Approx(1.0f));
	CHECK(vec_raw.y == doctest::Approx(0.0f));
	CHECK(vec_raw.z == doctest::Approx(0.0f));
}

TEST_CASE("[SceneTree][WorkingColorSpace] ShaderCompiler source_color texture gamut conversion") {
	ProjectSettings *ps = ProjectSettings::get_singleton();
	REQUIRE(ps != nullptr);
	const Variant prev_setting = ps->get_setting("rendering/color_space/working_primaries");

	REQUIRE(RenderingServer::get_singleton() != nullptr);
	const StringName global_tint_name = SNAME("test_wcs_global_tint");
	RenderingServer::get_singleton()->global_shader_parameter_add(global_tint_name, RSE::GLOBAL_VAR_TYPE_COLOR, Color(1.0f, 0.0f, 0.0f, 1.0f));

	const String test_shader =
			"shader_type spatial;\n"
			"uniform sampler2D albedo_tex : source_color, hint_default_white;\n"
			"uniform sampler2D emission_tex : hint_default_black, source_color;\n"
			"uniform sampler2DArray array_tex : source_color;\n"
			"uniform samplerCube cube_tex : source_color;\n"
			"uniform isampler2D int_tex : source_color;\n"
			"uniform sampler2D roughness_tex;\n"
			"global uniform vec4 test_wcs_global_tint : source_color;\n"
			"instance uniform vec4 inst_tint : source_color;\n"
			"vec4 sample_helper(sampler2D s, vec2 uv) {\n"
			"	return texture(s, uv);\n"
			"}\n"
			"vec4 sample_data_helper(sampler2D s, vec2 uv) {\n"
			"	return texture(s, uv);\n"
			"}\n"
			"void vertex() {\n"
			"	vec4 vcol = texture(albedo_tex, UV);\n"
			"	COLOR *= vcol;\n"
			"}\n"
			"void fragment() {\n"
			"	vec4 a = texture(albedo_tex, UV);\n"
			"	vec4 a_lod = textureLod(albedo_tex, UV, 1.0);\n"
			"	vec4 a_grad = textureGrad(albedo_tex, UV, dFdx(UV), dFdy(UV));\n"
			"	vec4 a_proj = textureProj(albedo_tex, vec3(UV, 1.0));\n"
			"	vec4 a_fetch = texelFetch(albedo_tex, ivec2(0, 0), 0);\n"
			"	vec4 a_gather = textureGather(albedo_tex, UV, 0);\n"
			"	vec4 a_arr = texture(array_tex, vec3(UV, 0.0));\n"
			"	vec4 a_cube = texture(cube_tex, NORMAL);\n"
			"	vec4 a_helper = sample_helper(emission_tex, UV);\n"
			"	ivec4 i_val = texture(int_tex, UV);\n"
			"	vec4 r = texture(roughness_tex, UV);\n"
			"	vec4 r_helper = sample_data_helper(roughness_tex, UV);\n"
			"	ivec2 sz = textureSize(albedo_tex, 0);\n"
			"	ALBEDO = (a.rgb + a_lod.rgb + a_grad.rgb + a_proj.rgb + a_fetch.rgb + a_gather.rgb + a_arr.rgb + a_cube.rgb + a_helper.rgb) * r.rgb * r_helper.rgb * test_wcs_global_tint.rgb * inst_tint.rgb + vec3(float(sz.x + i_val.x) * 0.0);\n"
			"}\n";

	auto compile_shader = [&](int p_space, bool p_convert_source_color) -> ShaderCompiler::GeneratedCode {
		ps->set_setting("rendering/color_space/working_primaries", p_space);
		ShaderCompiler::DefaultIdentifierActions default_actions;
		default_actions.base_uniform_string = "material.";
		default_actions.default_filter = ShaderLanguage::FILTER_LINEAR_MIPMAP;
		default_actions.default_repeat = ShaderLanguage::REPEAT_ENABLE;
		default_actions.convert_source_color_textures = p_convert_source_color;
		default_actions.global_buffer_array_variable = "global_shader_uniforms.data";
		default_actions.instance_uniform_index_variable = "instance_offset";
		ShaderCompiler compiler;
		compiler.initialize(default_actions);
		HashMap<StringName, ShaderLanguage::ShaderNode::Uniform> compiled_uniforms;
		ShaderCompiler::IdentifierActions actions;
		actions.uniforms = &compiled_uniforms;
		actions.entry_point_stages["vertex"] = ShaderCompiler::STAGE_VERTEX;
		actions.entry_point_stages["fragment"] = ShaderCompiler::STAGE_FRAGMENT;
		actions.entry_point_stages["light"] = ShaderCompiler::STAGE_FRAGMENT;
		ShaderCompiler::GeneratedCode gen_code;
		Error err = compiler.compile(RSE::SHADER_SPATIAL, test_shader, &actions, "", gen_code);
		CHECK(err == OK);
		return gen_code;
	};

	// Rec.709: zero extra matrix math or wrapper calls across all stages and helpers.
	{
		ShaderCompiler::GeneratedCode gen_709 = compile_shader(RenderingDeviceCommons::WORKING_COLOR_SPACE_REC709, true);
		String all_709 = gen_709.code["vertex"] + gen_709.code["fragment"] + gen_709.stage_globals[ShaderCompiler::STAGE_FRAGMENT];
		CHECK(!gen_709.code["fragment"].is_empty());
		CHECK(!all_709.contains("rec709_to_rec2020_rgba"));
		CHECK(!all_709.contains("rec709_to_acescg_rgba"));
	}

	// Rec.2020 and ACEScg: verify exact wrapping across all sampling ops, stages, helpers, and global/instance uniforms.
	const Pair<int, String> wide_cases[] = {
		{ RenderingDeviceCommons::WORKING_COLOR_SPACE_REC2020, "rec709_to_rec2020_rgba" },
		{ RenderingDeviceCommons::WORKING_COLOR_SPACE_ACESCG, "rec709_to_acescg_rgba" },
	};
	for (const auto &wc : wide_cases) {
		ShaderCompiler::GeneratedCode gen = compile_shader(wc.first, true);
		const String &fn = wc.second;
		const String &vert = gen.code["vertex"];
		const String &frag = gen.code["fragment"];
		const String &globals = gen.stage_globals[ShaderCompiler::STAGE_FRAGMENT];

		// Vertex-stage source_color sampling is wrapped.
		CHECK(vert.contains(fn + "(texture(sampler2D(m_albedo_tex"));
		CHECK(vert.count(fn + "(") == 1);

		// Fragment-stage RGB sampling functions on source_color float samplers are wrapped.
		CHECK(frag.contains(fn + "(texture(sampler2D(m_albedo_tex"));
		CHECK(frag.contains(fn + "(textureLod(sampler2D(m_albedo_tex"));
		CHECK(frag.contains(fn + "(textureGrad(sampler2D(m_albedo_tex"));
		CHECK(frag.contains(fn + "(textureProj(sampler2D(m_albedo_tex"));
		CHECK(frag.contains(fn + "(texelFetch(sampler2D(m_albedo_tex"));
		CHECK(frag.contains(fn + "(texture(sampler2DArray(m_array_tex"));
		CHECK(frag.contains(fn + "(texture(samplerCube(m_cube_tex"));

		// Non-color queries and non-float samplers must NEVER be wrapped.
		CHECK(!frag.contains(fn + "(textureSize("));
		CHECK(!frag.contains(fn + "(textureGather("));
		CHECK(!frag.contains(fn + "(texture(isampler2D("));
		CHECK(!frag.contains(fn + "(texture(sampler2D(m_roughness_tex"));

		// Global and instance source_color uniforms are wrapped in 3D shaders.
		CHECK(frag.contains(fn + "((global_shader_uniforms.data["));

		// Exact count in fragment(): 7 texture samples + 2 global/instance source_color uniforms = 9.
		CHECK(frag.count(fn + "(") == 9);

		// Helper function receiving source_color sampler wraps its texture() call; data helper does NOT.
		CHECK(globals.contains(fn + "(texture(sampler2D(m_s"));
		CHECK(globals.count(fn + "(") == 1);

		// When convert_source_color_textures is false (e.g. 2D CanvasItem), nothing is wrapped.
		ShaderCompiler::GeneratedCode gen_2d = compile_shader(wc.first, false);
		String all_2d = gen_2d.code["vertex"] + gen_2d.code["fragment"] + gen_2d.stage_globals[ShaderCompiler::STAGE_FRAGMENT];
		CHECK(!all_2d.contains(fn));
	}

	// Restore ProjectSettings and remove temporary global shader parameter.
	RenderingServer::get_singleton()->global_shader_parameter_remove(global_tint_name);
	ps->set_setting("rendering/color_space/working_primaries", prev_setting);
}

TEST_CASE("[SceneTree][WorkingColorSpace] Mixed source_color and data samplers in helper functions and BaseMaterial3D triplanar") {
	ProjectSettings *ps = ProjectSettings::get_singleton();
	REQUIRE(ps != nullptr);
	const Variant prev_setting = ps->get_setting("rendering/color_space/working_primaries");
	REQUIRE(RenderingServer::get_singleton() != nullptr);

	auto compile_spatial = [&](int p_space, const String &p_code, bool p_convert_source_color, ShaderCompiler::GeneratedCode &r_gen_code) -> Error {
		ps->set_setting("rendering/color_space/working_primaries", p_space);
		ShaderCompiler::DefaultIdentifierActions default_actions;
		default_actions.base_uniform_string = "material.";
		default_actions.default_filter = ShaderLanguage::FILTER_LINEAR_MIPMAP;
		default_actions.default_repeat = ShaderLanguage::REPEAT_ENABLE;
		default_actions.convert_source_color_textures = p_convert_source_color;
		ShaderCompiler compiler;
		compiler.initialize(default_actions);
		HashMap<StringName, ShaderLanguage::ShaderNode::Uniform> compiled_uniforms;
		ShaderCompiler::IdentifierActions actions;
		actions.uniforms = &compiled_uniforms;
		actions.entry_point_stages["vertex"] = ShaderCompiler::STAGE_VERTEX;
		actions.entry_point_stages["fragment"] = ShaderCompiler::STAGE_FRAGMENT;
		actions.entry_point_stages["light"] = ShaderCompiler::STAGE_FRAGMENT;
		return compiler.compile(RSE::SHADER_SPATIAL, p_code, &actions, "", r_gen_code);
	};

	// 1. BaseMaterial3D with FLAG_UV1_USE_TRIPLANAR calls triplanar_texture() with both source_color (texture_albedo)
	//    and data textures (texture_metallic, texture_roughness). Must compile cleanly across Rec.709, Rec.2020, and ACEScg.
	{
		Ref<StandardMaterial3D> mat;
		mat.instantiate();
		mat->set_flag(BaseMaterial3D::FLAG_UV1_USE_TRIPLANAR, true);
		String triplanar_code = RenderingServer::get_singleton()->shader_get_code(mat->get_shader_rid());
		REQUIRE(!triplanar_code.is_empty());
		REQUIRE(triplanar_code.contains("triplanar_texture(texture_albedo"));
		REQUIRE(triplanar_code.contains("triplanar_texture(texture_metallic"));
		REQUIRE(triplanar_code.contains("triplanar_texture(texture_roughness"));

		// Rec.709 (default): compiles with zero hidden bool parameters or conversion wrappers.
		{
			ShaderCompiler::GeneratedCode gen_709;
			CHECK(compile_spatial(RenderingDeviceCommons::WORKING_COLOR_SPACE_REC709, triplanar_code, true, gen_709) == OK);
			String all_709 = gen_709.stage_globals[ShaderCompiler::STAGE_FRAGMENT] + gen_709.code["fragment"];
			CHECK(!all_709.contains("wcs_sc_"));
			CHECK(!all_709.contains("rec709_to_rec2020_rgba"));
			CHECK(!all_709.contains("rec709_to_acescg_rgba"));
		}

		// Rec.2020 and ACEScg: compiles with hidden bool parameter on triplanar_texture, passing true for albedo and false for metallic/roughness.
		const Pair<int, String> wide_cases[] = {
			{ RenderingDeviceCommons::WORKING_COLOR_SPACE_REC2020, "rec709_to_rec2020_rgba_cond" },
			{ RenderingDeviceCommons::WORKING_COLOR_SPACE_ACESCG, "rec709_to_acescg_rgba_cond" },
		};
		for (const auto &wc : wide_cases) {
			ShaderCompiler::GeneratedCode gen;
			CHECK(compile_spatial(wc.first, triplanar_code, true, gen) == OK);
			const String &globals = gen.stage_globals[ShaderCompiler::STAGE_FRAGMENT];
			const String &frag = gen.code["fragment"];
			CHECK(globals.contains("bool wcs_sc_p_sampler"));
			CHECK(globals.count(wc.second + "(texture(sampler2D(m_p_sampler") == 3);
			CHECK(frag.contains("m_triplanar_texture(m_texture_albedo, true,"));
			CHECK(frag.contains("m_triplanar_texture(m_texture_metallic, false,"));
			CHECK(frag.contains("m_triplanar_texture(m_texture_roughness, false,"));
		}

		// ORMMaterial3D with FLAG_UV1_USE_TRIPLANAR: texture_albedo (source_color) + texture_orm (data).
		Ref<ORMMaterial3D> orm_mat;
		orm_mat.instantiate();
		orm_mat->set_flag(BaseMaterial3D::FLAG_UV1_USE_TRIPLANAR, true);
		String orm_triplanar_code = RenderingServer::get_singleton()->shader_get_code(orm_mat->get_shader_rid());
		REQUIRE(!orm_triplanar_code.is_empty());
		REQUIRE(orm_triplanar_code.contains("triplanar_texture(texture_albedo"));
		REQUIRE(orm_triplanar_code.contains("triplanar_texture(texture_orm"));

		{
			ShaderCompiler::GeneratedCode gen_709;
			CHECK(compile_spatial(RenderingDeviceCommons::WORKING_COLOR_SPACE_REC709, orm_triplanar_code, true, gen_709) == OK);
			String all_709 = gen_709.stage_globals[ShaderCompiler::STAGE_FRAGMENT] + gen_709.code["fragment"];
			CHECK(!all_709.contains("wcs_sc_"));
			CHECK(!all_709.contains("rec709_to_rec2020_rgba"));
			CHECK(!all_709.contains("rec709_to_acescg_rgba"));
		}

		for (const auto &wc : wide_cases) {
			ShaderCompiler::GeneratedCode gen;
			CHECK(compile_spatial(wc.first, orm_triplanar_code, true, gen) == OK);
			const String &globals = gen.stage_globals[ShaderCompiler::STAGE_FRAGMENT];
			const String &frag = gen.code["fragment"];
			CHECK(globals.contains("bool wcs_sc_p_sampler"));
			CHECK(globals.count(wc.second + "(texture(sampler2D(m_p_sampler") == 3);
			CHECK(frag.contains("m_triplanar_texture(m_texture_albedo, true,"));
			CHECK(frag.contains("m_triplanar_texture(m_texture_orm, false,"));
		}
	}

	// 2. Custom spatial shader passing both a source_color sampler and a data sampler into the same helper (including nested helper forwarding).
	{
		const String mixed_helper_shader =
				"shader_type spatial;\n"
				"uniform sampler2D color_tex : source_color;\n"
				"uniform sampler2D data_tex;\n"
				"vec4 sample_inner(sampler2D s, vec2 uv) {\n"
				"	return texture(s, uv);\n"
				"}\n"
				"vec4 sample_outer(sampler2D s, vec2 uv) {\n"
				"	return sample_inner(s, uv);\n"
				"}\n"
				"void fragment() {\n"
				"	vec4 c = sample_outer(color_tex, UV);\n"
				"	vec4 d = sample_outer(data_tex, UV);\n"
				"	ALBEDO = c.rgb * d.r;\n"
				"}\n";

		// Rec.709: compiles with zero overhead.
		{
			ShaderCompiler::GeneratedCode gen_709;
			CHECK(compile_spatial(RenderingDeviceCommons::WORKING_COLOR_SPACE_REC709, mixed_helper_shader, true, gen_709) == OK);
			String all_709 = gen_709.stage_globals[ShaderCompiler::STAGE_FRAGMENT] + gen_709.code["fragment"];
			CHECK(!all_709.contains("wcs_sc_"));
			CHECK(!all_709.contains("rec709_to_"));
		}

		// Rec.2020 and ACEScg: compiles, propagates hidden bool through nested helper, and skips conversion when convert_source_color_textures == false.
		const Pair<int, String> wide_cases[] = {
			{ RenderingDeviceCommons::WORKING_COLOR_SPACE_REC2020, "rec709_to_rec2020_rgba_cond" },
			{ RenderingDeviceCommons::WORKING_COLOR_SPACE_ACESCG, "rec709_to_acescg_rgba_cond" },
		};
		for (const auto &wc : wide_cases) {
			ShaderCompiler::GeneratedCode gen;
			CHECK(compile_spatial(wc.first, mixed_helper_shader, true, gen) == OK);
			const String &globals = gen.stage_globals[ShaderCompiler::STAGE_FRAGMENT];
			const String &frag = gen.code["fragment"];
			CHECK(globals.count("bool wcs_sc_s") == 2);
			CHECK(globals.contains("m_sample_inner(m_s, wcs_sc_s, m_uv)"));
			CHECK(globals.contains(wc.second + "(texture(sampler2D(m_s"));
			CHECK(frag.contains("m_sample_outer(m_color_tex, true,"));
			CHECK(frag.contains("m_sample_outer(m_data_tex, false,"));

			// Disabled convert_source_color_textures (e.g. 2D CanvasItem): compiles with zero hidden params or wrappers.
			ShaderCompiler::GeneratedCode gen_2d;
			CHECK(compile_spatial(wc.first, mixed_helper_shader, false, gen_2d) == OK);
			String all_2d = gen_2d.stage_globals[ShaderCompiler::STAGE_FRAGMENT] + gen_2d.code["fragment"];
			CHECK(!all_2d.contains("wcs_sc_"));
			CHECK(!all_2d.contains("rec709_to_"));

#ifdef MODULE_GLSLANG_ENABLED
			// Verify the emitted GLSL (nested mixed-sampler helpers + conditional wrapper) compiles cleanly to SPIR-V 1.5.
			String inc_src = FileAccess::get_file_as_string("servers/rendering/renderer_rd/shaders/working_color_space_inc.glsl");
			REQUIRE(!inc_src.is_empty());
			String spv_src =
					"#version 450\n"
					"#define MATERIAL_UNIFORM_SET 1\n"
					"layout(set = 0, binding = 0) uniform sampler SAMPLER_LINEAR_WITH_MIPMAPS_REPEAT;\n"
					"layout(location = 0) in vec2 m_UV;\n"
					"layout(location = 0) out vec4 out_col;\n" +
					inc_src +
					globals +
					"void main() {\n"
					"	vec3 m_ALBEDO = vec3(0.0);\n" +
					frag +
					"	out_col = vec4(m_ALBEDO, 1.0);\n"
					"}\n";
			String err;
			Vector<uint8_t> spv = compile_glslang_shader(
					RenderingDeviceCommons::SHADER_STAGE_FRAGMENT,
					spv_src,
					RenderingDeviceCommons::SHADER_LANGUAGE_VULKAN_VERSION_1_2,
					RenderingDeviceCommons::SHADER_SPIRV_VERSION_1_5,
					&err);
			if (spv.is_empty()) {
				FAIL_CHECK("SPIR-V compile failed for mixed-sampler helper shader:\n", err);
			} else {
				CHECK(spv.size() > 0);
			}
#endif
		}
	}

	ps->set_setting("rendering/color_space/working_primaries", prev_setting);
}

TEST_CASE("[SceneTree][WorkingColorSpace] Vertex COLOR conversion in BaseMaterial3D vs custom spatial shaders") {
	ProjectSettings *ps = ProjectSettings::get_singleton();
	REQUIRE(ps != nullptr);
	const Variant prev_setting = ps->get_setting("rendering/color_space/working_primaries");
	REQUIRE(RenderingServer::get_singleton() != nullptr);

	// 1. Verify neither Forward+ nor Mobile scene shader templates unconditionally rotate COLOR after #CODE : VERTEX.
	const String clustered_src = FileAccess::get_file_as_string("servers/rendering/renderer_rd/shaders/forward_clustered/scene_forward_clustered.glsl");
	const String mobile_src = FileAccess::get_file_as_string("servers/rendering/renderer_rd/shaders/forward_mobile/scene_forward_mobile.glsl");
	REQUIRE(!clustered_src.is_empty());
	REQUIRE(!mobile_src.is_empty());
	CHECK(!clustered_src.contains("working_color_space_from_rec709(color_interp.rgb"));
	CHECK(!mobile_src.contains("working_color_space_from_rec709(color_highp.rgb"));

	// 2. Verify BaseMaterial3D converts COLOR.rgb once when FLAG_ALBEDO_FROM_VERTEX_COLOR is enabled,
	//    applied AFTER FLAG_SRGB_VERTEX_COLOR linearization, guarded by !OUTPUT_IS_SRGB, and skipped when disabled or in Rec.709.
	const Pair<int, String> mat_cases[] = {
		{ RenderingDeviceCommons::WORKING_COLOR_SPACE_REC709, "" },
		{ RenderingDeviceCommons::WORKING_COLOR_SPACE_REC2020, "0.62740390" },
		{ RenderingDeviceCommons::WORKING_COLOR_SPACE_ACESCG, "0.61309740" },
	};
	for (const auto &mc : mat_cases) {
		ps->set_setting("rendering/color_space/working_primaries", mc.first);

		// (a) FLAG_ALBEDO_FROM_VERTEX_COLOR = true, FLAG_SRGB_VERTEX_COLOR = true.
		Ref<StandardMaterial3D> mat_srgb_vc;
		mat_srgb_vc.instantiate();
		mat_srgb_vc->set_flag(BaseMaterial3D::FLAG_ALBEDO_FROM_VERTEX_COLOR, true);
		mat_srgb_vc->set_flag(BaseMaterial3D::FLAG_SRGB_VERTEX_COLOR, true);
		String code_srgb_vc = RenderingServer::get_singleton()->shader_get_code(mat_srgb_vc->get_shader_rid());
		REQUIRE(!code_srgb_vc.is_empty());

		if (mc.first == RenderingDeviceCommons::WORKING_COLOR_SPACE_REC709) {
			CHECK(!code_srgb_vc.contains("Vertex Color Working Primaries Conversion"));
		} else {
			int srgb_pos = code_srgb_vc.find("lessThan(COLOR.rgb, vec3(0.04045))");
			int wcs_pos = code_srgb_vc.find("Vertex Color Working Primaries Conversion");
			CHECK(srgb_pos != -1);
			CHECK(wcs_pos != -1);
			CHECK(wcs_pos > srgb_pos);
			CHECK(code_srgb_vc.contains(mc.second));
			CHECK(code_srgb_vc.count("Vertex Color Working Primaries Conversion") == 1);
		}

		// (b) FLAG_ALBEDO_FROM_VERTEX_COLOR = true, FLAG_SRGB_VERTEX_COLOR = false (already-linear Rec.709 vertex colors).
		Ref<StandardMaterial3D> mat_lin_vc;
		mat_lin_vc.instantiate();
		mat_lin_vc->set_flag(BaseMaterial3D::FLAG_ALBEDO_FROM_VERTEX_COLOR, true);
		mat_lin_vc->set_flag(BaseMaterial3D::FLAG_SRGB_VERTEX_COLOR, false);
		String code_lin_vc = RenderingServer::get_singleton()->shader_get_code(mat_lin_vc->get_shader_rid());
		REQUIRE(!code_lin_vc.is_empty());
		if (mc.first == RenderingDeviceCommons::WORKING_COLOR_SPACE_REC709) {
			CHECK(!code_lin_vc.contains("Vertex Color Working Primaries Conversion"));
		} else {
			CHECK(code_lin_vc.count("Vertex Color Working Primaries Conversion") == 1);
			CHECK(code_lin_vc.contains(mc.second));
		}

		// (c) FLAG_ALBEDO_FROM_VERTEX_COLOR = false: COLOR must NOT be converted even in wide gamut.
		Ref<StandardMaterial3D> mat_no_vc;
		mat_no_vc.instantiate();
		mat_no_vc->set_flag(BaseMaterial3D::FLAG_ALBEDO_FROM_VERTEX_COLOR, false);
		mat_no_vc->set_flag(BaseMaterial3D::FLAG_SRGB_VERTEX_COLOR, false);
		String code_no_vc = RenderingServer::get_singleton()->shader_get_code(mat_no_vc->get_shader_rid());
		REQUIRE(!code_no_vc.is_empty());
		CHECK(!code_no_vc.contains("Vertex Color Working Primaries Conversion"));
	}

	// 3. Custom spatial shaders:
	//    (i) Writing a source_color texture/uniform to COLOR in vertex() is converted ONCE (at source_color read), never double-converted.
	//    (ii) Using COLOR as raw non-color weights (e.g. terrain splatmap weights) emits ZERO gamut conversions.
	const String custom_source_color_shader =
			"shader_type spatial;\n"
			"uniform sampler2D tint_tex : source_color;\n"
			"uniform vec4 tint_col : source_color;\n"
			"void vertex() {\n"
			"	COLOR = texture(tint_tex, UV) * tint_col;\n"
			"}\n"
			"void fragment() {\n"
			"	ALBEDO = COLOR.rgb;\n"
			"}\n";

	const String custom_weights_shader =
			"shader_type spatial;\n"
			"void vertex() {\n"
			"	COLOR = vec4(0.6, 0.3, 0.1, 1.0);\n"
			"}\n"
			"void fragment() {\n"
			"	ALBEDO = COLOR.rgb;\n"
			"}\n";

	auto compile_spatial = [&](int p_space, const String &p_code) -> ShaderCompiler::GeneratedCode {
		ps->set_setting("rendering/color_space/working_primaries", p_space);
		ShaderCompiler::DefaultIdentifierActions default_actions;
		default_actions.base_uniform_string = "material.";
		default_actions.default_filter = ShaderLanguage::FILTER_LINEAR_MIPMAP;
		default_actions.default_repeat = ShaderLanguage::REPEAT_ENABLE;
		default_actions.convert_source_color_textures = true;
		ShaderCompiler compiler;
		compiler.initialize(default_actions);
		HashMap<StringName, ShaderLanguage::ShaderNode::Uniform> compiled_uniforms;
		ShaderCompiler::IdentifierActions actions;
		actions.uniforms = &compiled_uniforms;
		actions.entry_point_stages["vertex"] = ShaderCompiler::STAGE_VERTEX;
		actions.entry_point_stages["fragment"] = ShaderCompiler::STAGE_FRAGMENT;
		ShaderCompiler::GeneratedCode gen_code;
		Error err = compiler.compile(RSE::SHADER_SPATIAL, p_code, &actions, "", gen_code);
		CHECK(err == OK);
		return gen_code;
	};

	const Pair<int, String> wide_cases[] = {
		{ RenderingDeviceCommons::WORKING_COLOR_SPACE_REC2020, "rec709_to_rec2020_rgba" },
		{ RenderingDeviceCommons::WORKING_COLOR_SPACE_ACESCG, "rec709_to_acescg_rgba" },
	};
	for (const auto &wc : wide_cases) {
		// source_color texture write to COLOR in vertex() -> exactly 1 conversion (the texture sample; uniform is CPU-converted).
		ShaderCompiler::GeneratedCode gen_sc = compile_spatial(wc.first, custom_source_color_shader);
		CHECK(gen_sc.code["vertex"].count(wc.second + "(") == 1);
		CHECK(!gen_sc.code["fragment"].contains(wc.second));

		// Raw non-color weights in COLOR -> 0 gamut conversions in both vertex() and fragment().
		ShaderCompiler::GeneratedCode gen_w = compile_spatial(wc.first, custom_weights_shader);
		CHECK(!gen_w.code["vertex"].contains(wc.second));
		CHECK(!gen_w.code["fragment"].contains(wc.second));
		CHECK(!gen_w.code["vertex"].contains("working_color_space"));
		CHECK(!gen_w.code["fragment"].contains("working_color_space"));
	}

	ps->set_setting("rendering/color_space/working_primaries", prev_setting);
}

#ifdef RD_ENABLED
TEST_CASE("[WorkingColorSpace] 2D HDR materials keep Rec.709 linear while 3D materials use working primaries") {
	struct TestMaterialData : public RendererRD::MaterialStorage::MaterialData {
		void set_render_priority(int p_priority) override {}
		void set_next_pass(RID p_pass) override {}
		bool update_parameters(const HashMap<StringName, Variant> &p_parameters, bool p_uniform_dirty, bool p_textures_dirty) override { return false; }
	};

	ProjectSettings *ps = ProjectSettings::get_singleton();
	REQUIRE(ps != nullptr);
	const Variant prev_setting = ps->get_setting("rendering/color_space/working_primaries");

	HashMap<StringName, ShaderLanguage::ShaderNode::Uniform> uniforms;

	// Uniform 0: user-provided source_color vec4.
	ShaderLanguage::ShaderNode::Uniform u_param;
	u_param.order = 0;
	u_param.type = ShaderLanguage::TYPE_VEC4;
	u_param.hint = ShaderLanguage::ShaderNode::Uniform::HINT_SOURCE_COLOR;
	u_param.scope = ShaderLanguage::ShaderNode::Uniform::SCOPE_LOCAL;
	uniforms[SNAME("user_color")] = u_param;

	// Uniform 1: default-value source_color vec4 (pure sRGB red).
	ShaderLanguage::ShaderNode::Uniform u_default;
	u_default.order = 1;
	u_default.type = ShaderLanguage::TYPE_VEC4;
	u_default.hint = ShaderLanguage::ShaderNode::Uniform::HINT_SOURCE_COLOR;
	u_default.scope = ShaderLanguage::ShaderNode::Uniform::SCOPE_LOCAL;
	u_default.default_value.resize(4);
	u_default.default_value.write[0].real = 1.0f;
	u_default.default_value.write[1].real = 0.0f;
	u_default.default_value.write[2].real = 0.0f;
	u_default.default_value.write[3].real = 0.8f;
	uniforms[SNAME("default_color")] = u_default;

	const uint32_t offsets[2] = { 0, 16 };
	HashMap<StringName, Variant> params;
	params[SNAME("user_color")] = Color(1.0f, 0.0f, 0.0f, 0.5f);

	TestMaterialData mat_data;

	for (int space : { int(RenderingDeviceCommons::WORKING_COLOR_SPACE_REC2020), int(RenderingDeviceCommons::WORKING_COLOR_SPACE_ACESCG) }) {
		ps->set_setting("rendering/color_space/working_primaries", space);

		// 2D HDR (p_use_linear_color = true, p_use_working_color_space = false): MUST stay in Rec.709 linear.
		uint8_t buf_2d[32] = {};
		mat_data.update_uniform_buffer(uniforms, offsets, params, buf_2d, sizeof(buf_2d), true, false);
		float out_2d[8] = {};
		memcpy(out_2d, buf_2d, sizeof(out_2d));

		CHECK(out_2d[0] == doctest::Approx(1.0f).epsilon(1e-5f));
		CHECK(out_2d[1] == doctest::Approx(0.0f).epsilon(1e-5f));
		CHECK(out_2d[2] == doctest::Approx(0.0f).epsilon(1e-5f));
		CHECK(out_2d[3] == doctest::Approx(0.5f).epsilon(1e-5f));
		CHECK(out_2d[4] == doctest::Approx(1.0f).epsilon(1e-5f));
		CHECK(out_2d[5] == doctest::Approx(0.0f).epsilon(1e-5f));
		CHECK(out_2d[6] == doctest::Approx(0.0f).epsilon(1e-5f));
		CHECK(out_2d[7] == doctest::Approx(0.8f).epsilon(1e-5f));

		// 3D material (p_use_linear_color = true, p_use_working_color_space = true): MUST convert to working primaries.
		uint8_t buf_3d[32] = {};
		mat_data.update_uniform_buffer(uniforms, offsets, params, buf_3d, sizeof(buf_3d), true, true);
		float out_3d[8] = {};
		memcpy(out_3d, buf_3d, sizeof(out_3d));

		Color expected = WorkingColorSpaceUtil::srgb_to_working_linear(Color(1.0f, 0.0f, 0.0f, 0.5f), RenderingDeviceCommons::WorkingColorSpace(space));
		CHECK(out_3d[0] == doctest::Approx(expected.r).epsilon(1e-5f));
		CHECK(out_3d[1] == doctest::Approx(expected.g).epsilon(1e-5f));
		CHECK(out_3d[2] == doctest::Approx(expected.b).epsilon(1e-5f));
		CHECK(out_3d[3] == doctest::Approx(0.5f).epsilon(1e-5f));
		CHECK(out_3d[4] == doctest::Approx(expected.r).epsilon(1e-5f));
		CHECK(out_3d[5] == doctest::Approx(expected.g).epsilon(1e-5f));
		CHECK(out_3d[6] == doctest::Approx(expected.b).epsilon(1e-5f));
		CHECK(out_3d[7] == doctest::Approx(0.8f).epsilon(1e-5f));
	}

	ps->set_setting("rendering/color_space/working_primaries", prev_setting);
}
#endif

#ifdef MODULE_GLSLANG_ENABLED
static String resolve_glsl_includes(const String &p_dir, const String &p_code, int p_depth = 0) {
	if (p_depth > 8) {
		return p_code;
	}
	Vector<String> lines = p_code.split("\n");
	String out;
	for (int i = 0; i < lines.size(); i++) {
		String trimmed = lines[i].strip_edges();
		if (trimmed.begins_with("#include \"") && trimmed.ends_with("\"")) {
			String inc_rel = trimmed.substr(10, trimmed.length() - 11);
			String inc_path = p_dir.path_join(inc_rel);
			if (FileAccess::exists(inc_path)) {
				String inc_code = FileAccess::get_file_as_string(inc_path);
				out += resolve_glsl_includes(inc_path.get_base_dir(), inc_code, p_depth + 1) + "\n";
				continue;
			}
		}
		out += lines[i] + "\n";
	}
	return out;
}

static void check_glsl_shader_compiles(const String &p_path, const String &p_defines = "") {
	REQUIRE_MESSAGE(FileAccess::exists(p_path), "Shader file not found: ", p_path);
	String raw = FileAccess::get_file_as_string(p_path);
	String base_dir = p_path.get_base_dir();

	auto extract_stage = [&](const String &p_tag) -> String {
		int idx = raw.find(p_tag);
		if (idx == -1) {
			return "";
		}
		int start = idx + p_tag.length();
		int next_v = raw.find("#[vertex]", start);
		int next_f = raw.find("#[fragment]", start);
		int next_c = raw.find("#[compute]", start);
		int end = raw.length();
		if (next_v != -1 && next_v < end) {
			end = next_v;
		}
		if (next_f != -1 && next_f < end) {
			end = next_f;
		}
		if (next_c != -1 && next_c < end) {
			end = next_c;
		}
		String stage_src = resolve_glsl_includes(base_dir, raw.substr(start, end - start));
		// Strip Godot shader template placeholders (#CODE, #GLOBALS, #MATERIAL_UNIFORMS, #LIGHT_CODE, #USE_*).
		{
			Vector<String> lines = stage_src.split("\n");
			String cleaned;
			for (int i = 0; i < lines.size(); i++) {
				String t = lines[i].strip_edges();
				if (t.begins_with("#CODE") || t == "#GLOBALS" || t == "#MATERIAL_UNIFORMS" || t.begins_with("#LIGHT_CODE") || t.begins_with("#USE_")) {
					continue;
				}
				cleaned += lines[i] + "\n";
			}
			stage_src = cleaned;
		}
		if (stage_src.contains("#VERSION_DEFINES")) {
			stage_src = stage_src.replace("#VERSION_DEFINES", p_defines);
		} else if (!p_defines.is_empty()) {
			int ver_pos = stage_src.find("#version");
			if (ver_pos != -1) {
				int nl = stage_src.find("\n", ver_pos);
				if (nl != -1) {
					stage_src = stage_src.substr(0, nl + 1) + p_defines + "\n" + stage_src.substr(nl + 1);
				}
			}
		}
		return stage_src;
	};

	const Pair<String, RenderingDeviceCommons::ShaderStage> stages[] = {
		{ "#[vertex]", RenderingDeviceCommons::SHADER_STAGE_VERTEX },
		{ "#[fragment]", RenderingDeviceCommons::SHADER_STAGE_FRAGMENT },
		{ "#[compute]", RenderingDeviceCommons::SHADER_STAGE_COMPUTE },
	};

	for (const auto &st : stages) {
		String src = extract_stage(st.first);
		if (src.is_empty()) {
			continue;
		}
		String err;
		Vector<uint8_t> spv = compile_glslang_shader(
				st.second,
				src,
				RenderingDeviceCommons::SHADER_LANGUAGE_VULKAN_VERSION_1_2,
				RenderingDeviceCommons::SHADER_SPIRV_VERSION_1_5,
				&err);
		if (spv.is_empty()) {
			FAIL_CHECK("SPIR-V compile failed for ", p_path, " (", st.first, ") [", p_defines, "]:\n", err);
		} else {
			CHECK(spv.size() > 0);
		}
	}
}

TEST_CASE("[WorkingColorSpace] SPIR-V compilation of working color space, tonemap, bloom, and blit shaders") {
	const String shaders_dir = "servers/rendering/renderer_rd/shaders";
	const String effects_dir = shaders_dir.path_join("effects");

	// Direct compile check of working_color_space_inc.glsl helper functions.
	{
		String inc_path = shaders_dir.path_join("working_color_space_inc.glsl");
		REQUIRE(FileAccess::exists(inc_path));
		String inc_src = FileAccess::get_file_as_string(inc_path);
		String harness =
				"#version 450\n"
				"layout(location = 0) in vec4 in_col;\n"
				"layout(location = 0) out vec4 out_col;\n" +
				inc_src +
				"void main() {\n"
				"	vec3 c = in_col.rgb;\n"
				"	c = REC2020_TO_REC709_MAT * (REC709_TO_REC2020_MAT * c);\n"
				"	c = ACESCG_TO_REC709_MAT * (REC709_TO_ACESCG_MAT * c);\n"
				"	c = ACESCG_TO_REC2020_MAT * c;\n"
				"	c = working_color_space_to_rec709(working_color_space_from_rec709(c, WORKING_COLOR_SPACE_REC2020), WORKING_COLOR_SPACE_REC2020);\n"
				"	c = working_color_space_to_rec709(working_color_space_from_rec709(c, WORKING_COLOR_SPACE_ACESCG), WORKING_COLOR_SPACE_ACESCG);\n"
				"	float l = dot(c, working_color_space_luminance_weights(WORKING_COLOR_SPACE_ACESCG));\n"
				"	vec4 r1 = rec709_to_rec2020_rgba(in_col);\n"
				"	vec4 r2 = rec709_to_acescg_rgba(in_col);\n"
				"	vec4 r3 = rec709_to_rec2020_rgba_cond(in_col, true);\n"
				"	vec4 r4 = rec709_to_acescg_rgba_cond(in_col, false);\n"
				"	out_col = vec4(c + r1.rgb + r2.rgb + r3.rgb + r4.rgb, l);\n"
				"}\n";
		String err;
		Vector<uint8_t> spv = compile_glslang_shader(
				RenderingDeviceCommons::SHADER_STAGE_FRAGMENT,
				harness,
				RenderingDeviceCommons::SHADER_LANGUAGE_VULKAN_VERSION_1_2,
				RenderingDeviceCommons::SHADER_SPIRV_VERSION_1_5,
				&err);
		if (spv.is_empty()) {
			FAIL_CHECK("SPIR-V compile failed for working_color_space_inc.glsl harness:\n", err);
		} else {
			CHECK(spv.size() > 0);
		}
	}

	// Blit shader variants.
	check_glsl_shader_compiles(shaders_dir.path_join("blit.glsl"));
	check_glsl_shader_compiles(shaders_dir.path_join("blit.glsl"), "#define USE_LAYER");

	// Tonemapper variants (Forward+ and Mobile).
	check_glsl_shader_compiles(effects_dir.path_join("tonemap.glsl"));
	check_glsl_shader_compiles(effects_dir.path_join("tonemap.glsl"), "#define USE_GLOW_FILTER_BICUBIC");
	check_glsl_shader_compiles(effects_dir.path_join("tonemap.glsl"), "#define USE_MULTIVIEW");
	check_glsl_shader_compiles(effects_dir.path_join("tonemap.glsl"), "#define USE_MULTIVIEW\n#define USE_GLOW_FILTER_BICUBIC");
	check_glsl_shader_compiles(effects_dir.path_join("tonemap_mobile.glsl"));
	check_glsl_shader_compiles(effects_dir.path_join("tonemap_mobile.glsl"), "#define SUBPASS");
	check_glsl_shader_compiles(effects_dir.path_join("tonemap_mobile.glsl"), "#define USE_MULTIVIEW");
	check_glsl_shader_compiles(effects_dir.path_join("tonemap_mobile.glsl"), "#define SUBPASS\n#define USE_MULTIVIEW");

	// Karis bloom and raster blur variants.
	check_glsl_shader_compiles(effects_dir.path_join("karis_bloom.glsl"), "#define MODE_DOWNSAMPLE_FIRST");
	check_glsl_shader_compiles(effects_dir.path_join("karis_bloom.glsl"), "#define MODE_DOWNSAMPLE_FIRST\n#define USE_AUTO_EXPOSURE");
	check_glsl_shader_compiles(effects_dir.path_join("karis_bloom.glsl"), "#define MODE_DOWNSAMPLE");
	check_glsl_shader_compiles(effects_dir.path_join("karis_bloom.glsl"), "#define MODE_UPSAMPLE");
	check_glsl_shader_compiles(effects_dir.path_join("blur_raster.glsl"), "#define MODE_KARIS_DOWNSAMPLE_FIRST");
	check_glsl_shader_compiles(effects_dir.path_join("blur_raster.glsl"), "#define MODE_KARIS_DOWNSAMPLE_FIRST\n#define USE_AUTO_EXPOSURE");
	check_glsl_shader_compiles(effects_dir.path_join("blur_raster.glsl"), "#define MODE_KARIS_DOWNSAMPLE");
	check_glsl_shader_compiles(effects_dir.path_join("blur_raster.glsl"), "#define MODE_KARIS_UPSAMPLE");

	// SSR compress and resolve shaders.
	check_glsl_shader_compiles(effects_dir.path_join("screen_space_reflection.glsl"));
	check_glsl_shader_compiles(effects_dir.path_join("screen_space_reflection_resolve.glsl"));

	// Sky and Volumetric Fog shaders.
	const String env_dir = shaders_dir.path_join("environment");
	check_glsl_shader_compiles(env_dir.path_join("sky.glsl"), "#define MAX_DIRECTIONAL_LIGHT_DATA_STRUCTS 8\n#define MATERIAL_UNIFORM_SET 2\n#define SAMPLERS_BINDING_FIRST_INDEX 0");
	check_glsl_shader_compiles(env_dir.path_join("volumetric_fog.glsl"), "#define MAX_DIRECTIONAL_LIGHT_DATA_STRUCTS 8\n#define MATERIAL_UNIFORM_SET 2\n#define SAMPLERS_BINDING_FIRST_INDEX 0");

	// Forward+ (Clustered) and Mobile scene shaders (vertex + fragment with COLOR_USED, decals, lightmaps, SSR).
	const String common_scene_defines =
			"#define MAX_ROUGHNESS_LOD 5.0\n"
			"#define MAX_DIRECTIONAL_LIGHT_DATA_STRUCTS 8\n"
			"#define MAX_LIGHTMAP_TEXTURES 8\n"
			"#define MAX_LIGHTMAPS 8\n"
			"#define MATERIAL_UNIFORM_SET 3\n"
			"#define SDFGI_OCT_SIZE 8\n"
			"#define MAX_FORWARD_LIGHTS 8\n"
			"#define COLOR_USED\n";
	check_glsl_shader_compiles(shaders_dir.path_join("forward_clustered/scene_forward_clustered.glsl"), common_scene_defines);
	check_glsl_shader_compiles(shaders_dir.path_join("forward_clustered/scene_forward_clustered.glsl"), common_scene_defines + "#define USE_LIGHTMAP\n#define USE_LIGHTMAP_CAPTURE\n");
	check_glsl_shader_compiles(shaders_dir.path_join("forward_mobile/scene_forward_mobile.glsl"), common_scene_defines);
	check_glsl_shader_compiles(shaders_dir.path_join("forward_mobile/scene_forward_mobile.glsl"), common_scene_defines + "#define EXPLICIT_FP16\n#define USE_LIGHTMAP\n");
}
#endif

} // namespace TestWorkingColorSpace
