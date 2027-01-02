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

#include "modules/modules_enabled.gen.h"
#ifdef MODULE_GLSLANG_ENABLED
#include "modules/glslang/shader_compile.h"
#endif
#include "servers/rendering/rendering_device_commons.h"
#include "servers/rendering/shader_compiler.h"
#include "servers/rendering/storage/variant_converters.h"
#include "servers/rendering/working_color_space.h"

#include <cmath>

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

TEST_CASE("[WorkingColorSpace] ShaderCompiler source_color texture gamut conversion") {
	ProjectSettings *ps = ProjectSettings::get_singleton();
	REQUIRE(ps != nullptr);
	const Variant prev_setting = ps->get_setting("rendering/color_space/working_primaries");

	const String test_shader =
			"shader_type spatial;\n"
			"uniform sampler2D albedo_tex : source_color;\n"
			"uniform sampler2D roughness_tex;\n"
			"void fragment() {\n"
			"	vec4 a = texture(albedo_tex, UV);\n"
			"	vec4 r = texture(roughness_tex, UV);\n"
			"	ivec2 sz = textureSize(albedo_tex, 0);\n"
			"	ALBEDO = a.rgb * r.rgb + vec3(float(sz.x) * 0.0);\n"
			"}\n";

	auto compile_with_space = [&](int p_space) -> String {
		ps->set_setting("rendering/color_space/working_primaries", p_space);
		ShaderCompiler::DefaultIdentifierActions default_actions;
		default_actions.convert_source_color_textures = true;
		ShaderCompiler compiler;
		compiler.initialize(default_actions);
		ShaderCompiler::IdentifierActions actions;
		ShaderCompiler::GeneratedCode gen_code;
		Error err = compiler.compile(RSE::SHADER_SPATIAL, test_shader, &actions, "", gen_code);
		CHECK(err == OK);
		return gen_code.code.has("fragment") ? gen_code.code["fragment"] : String();
	};

	// Rec.709: zero extra matrix math or wrapper calls.
	String frag_709 = compile_with_space(RenderingDeviceCommons::WORKING_COLOR_SPACE_REC709);
	CHECK(!frag_709.is_empty());
	CHECK(!frag_709.contains("rec709_to_rec2020_rgba"));
	CHECK(!frag_709.contains("rec709_to_acescg_rgba"));

	// Rec.2020: wraps source_color texture() only; non-source_color and textureSize() remain unwrapped.
	String frag_2020 = compile_with_space(RenderingDeviceCommons::WORKING_COLOR_SPACE_REC2020);
	CHECK(frag_2020.contains("rec709_to_rec2020_rgba(texture("));
	CHECK(!frag_2020.contains("rec709_to_acescg_rgba"));
	CHECK(!frag_2020.contains("rec709_to_rec2020_rgba(textureSize("));
	// Only one wrapper call (albedo_tex), not roughness_tex.
	CHECK(frag_2020.count("rec709_to_rec2020_rgba(") == 1);

	// ACEScg: wraps source_color texture() only; non-source_color and textureSize() remain unwrapped.
	String frag_acescg = compile_with_space(RenderingDeviceCommons::WORKING_COLOR_SPACE_ACESCG);
	CHECK(frag_acescg.contains("rec709_to_acescg_rgba(texture("));
	CHECK(!frag_acescg.contains("rec709_to_rec2020_rgba"));
	CHECK(!frag_acescg.contains("rec709_to_acescg_rgba(textureSize("));
	CHECK(frag_acescg.count("rec709_to_acescg_rgba(") == 1);

	// Restore ProjectSettings to previous value.
	ps->set_setting("rendering/color_space/working_primaries", prev_setting);
}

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
				"	out_col = vec4(c + r1.rgb + r2.rgb, l);\n"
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
}
#endif

} // namespace TestWorkingColorSpace
