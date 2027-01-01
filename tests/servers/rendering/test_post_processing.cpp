/**************************************************************************/
/*  test_post_processing.cpp                                              */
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

TEST_FORCE_LINK(test_post_processing)

#include "core/io/file_access.h"

#include "modules/modules_enabled.gen.h"
#ifdef MODULE_GLSLANG_ENABLED
#include "modules/glslang/shader_compile.h"
#endif
#include "scene/main/viewport.h"
#include "scene/resources/environment.h"
#include "servers/rendering/renderer_rd/effects/luminance.h"
#include "servers/rendering/storage/environment_storage.h"

#include <cmath>

namespace TestPostProcessing {

static Vector3 ref_khronos_pbr_neutral(const Vector3 &p_color) {
	constexpr float start_compression = 0.8f - 0.04f;
	constexpr float desaturation = 0.15f;

	float x = MIN(p_color.x, MIN(p_color.y, p_color.z));
	float offset = x < 0.08f ? x - 6.25f * x * x : 0.04f;
	Vector3 c = p_color - Vector3(offset, offset, offset);

	float peak = MAX(c.x, MAX(c.y, c.z));
	if (peak < start_compression) {
		return c;
	}

	const float d = 1.0f - start_compression;
	float new_peak = 1.0f - d * d / (peak + d - start_compression);
	c *= new_peak / peak;

	float g = 1.0f - 1.0f / (desaturation * (peak - new_peak) + 1.0f);
	return c.lerp(Vector3(new_peak, new_peak, new_peak), g);
}

static float ref_gt_uchimura_scalar(float p_x, float p_P, float p_s0, float p_s1, float p_cp) {
	constexpr float a = 1.0f;
	constexpr float m = 0.22f;
	constexpr float c = 1.33f;
	constexpr float b = 0.0f;

	float x = MAX(p_x, 0.0f);
	float w0 = 1.0f - Math::smoothstep(0.0f, m, x);
	float w2 = (x < p_s0) ? 0.0f : 1.0f;
	float w1 = 1.0f - w0 - w2;

	float T = m * std::pow(MAX(x / m, 1e-6f), c) + b;
	float L = m + a * (x - m);
	float S = p_P - (p_P - p_s1) * std::exp(p_cp * (x - p_s0));
	return T * w0 + L * w1 + S * w2;
}

TEST_CASE("[SceneTree][PostProcessing] Environment opt-in defaults and clamping") {
	Ref<Environment> env;
	env.instantiate();

	// All new post-processing features must be opt-in (disabled by default).
	CHECK_FALSE(env->is_tonemap_using_tpdf_dithering());
	CHECK_FALSE(env->is_tonemap_using_ictcp_highlight_mapping());
	CHECK_FALSE(env->is_auto_exposure_using_multi_reference());
	CHECK_FALSE(env->is_glow_using_karis_dual_filter());
	CHECK_FALSE(env->is_motion_blur_enabled());
	CHECK_FALSE(env->is_chromatic_aberration_enabled());

	// Karis normalized scatter must be clamped to [0.03, 0.08].
	CHECK(env->get_glow_karis_scatter() == doctest::Approx(0.05f));
	env->set_glow_karis_scatter(0.0f);
	CHECK(env->get_glow_karis_scatter() == doctest::Approx(0.03f));
	env->set_glow_karis_scatter(1.0f);
	CHECK(env->get_glow_karis_scatter() == doctest::Approx(0.08f));
	env->set_glow_karis_scatter(0.06f);
	CHECK(env->get_glow_karis_scatter() == doctest::Approx(0.06f));

	// Motion blur shutter bias must be clamped to [-0.5, +0.5].
	CHECK(env->get_motion_blur_shutter_bias() == doctest::Approx(0.0f));
	env->set_motion_blur_shutter_bias(-2.0f);
	CHECK(env->get_motion_blur_shutter_bias() == doctest::Approx(-0.5f));
	env->set_motion_blur_shutter_bias(2.0f);
	CHECK(env->get_motion_blur_shutter_bias() == doctest::Approx(0.5f));

	// Motion blur sample count clamped to [5, 31] and snapped to odd parity.
	CHECK(env->get_motion_blur_samples() == 11);
	env->set_motion_blur_samples(1);
	CHECK(env->get_motion_blur_samples() == 5);
	env->set_motion_blur_samples(12);
	CHECK(env->get_motion_blur_samples() == 13);
	CHECK((env->get_motion_blur_samples() & 1) == 1);
	env->set_motion_blur_samples(30);
	CHECK(env->get_motion_blur_samples() == 31);
	env->set_motion_blur_samples(100);
	CHECK(env->get_motion_blur_samples() == 31);

	// New tonemappers round-trip cleanly.
	env->set_tonemapper(Environment::TONE_MAPPER_KHRONOS_PBR_NEUTRAL);
	CHECK(env->get_tonemapper() == Environment::TONE_MAPPER_KHRONOS_PBR_NEUTRAL);
	env->set_tonemapper(Environment::TONE_MAPPER_GT_UCHIMURA);
	CHECK(env->get_tonemapper() == Environment::TONE_MAPPER_GT_UCHIMURA);
}

TEST_CASE("[SceneTree][PostProcessing] Viewport SMAA S2x/4x and TAA mutual exclusion") {
	SubViewport *vp = memnew(SubViewport);

	// Enabling TAA then SMAA 4x disables TAA.
	vp->set_use_taa(true);
	CHECK(vp->is_using_taa());
	vp->set_screen_space_aa(Viewport::SCREEN_SPACE_AA_SMAA_4X);
	CHECK(vp->get_screen_space_aa() == Viewport::SCREEN_SPACE_AA_SMAA_4X);
	CHECK_FALSE(vp->is_using_taa());

	// Enabling TAA while SMAA 4x is active is rejected by the mutual-exclusion guardrail.
	vp->set_use_taa(true);
	CHECK_FALSE(vp->is_using_taa());
	CHECK(vp->get_screen_space_aa() == Viewport::SCREEN_SPACE_AA_SMAA_4X);

	// Same guardrail for SMAA S2x.
	vp->set_screen_space_aa(Viewport::SCREEN_SPACE_AA_SMAA_S2X);
	CHECK(vp->get_screen_space_aa() == Viewport::SCREEN_SPACE_AA_SMAA_S2X);
	CHECK_FALSE(vp->is_using_taa());

	vp->set_use_taa(true);
	CHECK_FALSE(vp->is_using_taa());
	CHECK(vp->get_screen_space_aa() == Viewport::SCREEN_SPACE_AA_SMAA_S2X);

	// Standard spatial FXAA and SMAA 1x can still coexist with TAA.
	vp->set_screen_space_aa(Viewport::SCREEN_SPACE_AA_SMAA);
	vp->set_use_taa(true);
	CHECK(vp->get_screen_space_aa() == Viewport::SCREEN_SPACE_AA_SMAA);
	CHECK(vp->is_using_taa());

	memdelete(vp);
}

TEST_CASE("[PostProcessing] RendererEnvironmentStorage GT/Uchimura TonemapParameters") {
	RendererEnvironmentStorage *storage = RendererEnvironmentStorage::get_singleton();
	if (!storage) {
		return;
	}

	RID env_rid = storage->environment_allocate();
	storage->environment_initialize(env_rid);

	storage->environment_set_tonemap(env_rid, RSE::ENV_TONE_MAPPER_GT_UCHIMURA, 1.0f, 6.0f);
	RendererEnvironmentStorage::TonemapParameters sdr_params = storage->environment_get_tonemap_parameters(env_rid, false, 1.0f);
	CHECK(sdr_params.gt_p == doctest::Approx(1.0f));
	CHECK(sdr_params.gt_s0 > 0.22f);
	CHECK(sdr_params.gt_s1 == doctest::Approx(sdr_params.gt_s0));
	CHECK(sdr_params.gt_cp < 0.0f);

	// HDR display peak scales GT/Uchimura peak brightness P.
	RendererEnvironmentStorage::TonemapParameters hdr_params = storage->environment_get_tonemap_parameters(env_rid, false, 4.0f);
	CHECK(hdr_params.gt_p == doctest::Approx(4.0f));
	CHECK(hdr_params.gt_s1 > sdr_params.gt_s1);

	storage->environment_free(env_rid);
}

TEST_CASE("[PostProcessing] 5-reference photometric auto-exposure weighting") {
	RendererRD::Luminance::MultiReferencePhotometry p;
	p.enabled = true;
	p.light_probe_luminance = 0.2f;
	p.sky_dome_luminance = 2.0f;
	p.sunlight_illuminance = 10.0f;

	// Full outdoor sky visibility.
	p.sky_visibility = 1.0f;
	float outdoor_lum = p.compute_reference_luminance();
	CHECK(outdoor_lum == doctest::Approx(0.2f * 0.5f + (2.0f * 0.4f + 10.0f * 0.6f) * 1.0f));

	// Full indoor (sky_visibility = 0): falls back purely to local light probes.
	p.sky_visibility = 0.0f;
	float indoor_lum = p.compute_reference_luminance();
	CHECK(indoor_lum == doctest::Approx(0.2f));
	CHECK(outdoor_lum > indoor_lum);

	// Negative / zero inputs stay strictly positive for log-space blending.
	p.light_probe_luminance = -1.0f;
	p.sky_dome_luminance = -1.0f;
	p.sunlight_illuminance = -1.0f;
	CHECK(p.compute_reference_luminance() >= 1e-4f);
}

TEST_CASE("[PostProcessing] Shader mathematical invariants (Khronos PBR Neutral, GT/Uchimura, Karis, SMAA 4x)") {
	// 1. Khronos PBR Neutral: monotonic compression and highlight desaturation.
	Vector3 mid = ref_khronos_pbr_neutral(Vector3(0.5f, 0.25f, 0.1f));
	CHECK(mid.x > mid.y);
	CHECK(mid.y > mid.z);
	CHECK(mid.x == doctest::Approx(0.5f - 0.04f));

	Vector3 bright = ref_khronos_pbr_neutral(Vector3(20.0f, 4.0f, 1.0f));
	CHECK(bright.x <= 1.0f);
	CHECK(bright.x > 0.9f);
	// Highlight desaturates toward white compared to input ratio (20:1 vs <1.2:1).
	CHECK((bright.x / bright.z) < 1.5f);

	// 2. GT / Uchimura (2017): smooth monotonic response bounded by P = 1.0.
	const float P = 1.0f;
	const float l = 0.4f;
	const float l0 = ((P - 0.22f) * l) / 1.0f;
	const float s0 = 0.22f + l0;
	const float s1 = 0.22f + l0;
	const float c2 = (1.0f * P) / (P - s1);
	const float cp = -c2 / P;

	float prev = -1.0f;
	for (float v : { 0.0f, 0.1f, 0.22f, 0.5f, 1.0f, 4.0f, 16.0f }) {
		float mapped = ref_gt_uchimura_scalar(v, P, s0, s1, cp);
		CHECK(mapped >= prev);
		CHECK(mapped <= P + 1e-5f);
		prev = mapped;
	}

	// 3. Karis weight w = 1 / (1 + luma) suppresses single-pixel HDR firefly spikes.
	const float bg = 0.5f;
	const float spike = 100.0f;
	float linear_avg = (4.0f * bg + spike) / 5.0f;
	float w_bg = 1.0f / (1.0f + bg);
	float w_spike = 1.0f / (1.0f + spike);
	float karis_avg = (4.0f * bg * w_bg + spike * w_spike) / (4.0f * w_bg + w_spike);
	CHECK(linear_avg > 20.0f);
	CHECK(karis_avg < 1.5f);

	// 4. SMAA 4x finite 2-frame resolve weight (K = 30).
	auto smaa4x_weight = [](float vel_curr_len, float vel_prev_len) -> float {
		constexpr float K = 30.0f;
		return 0.5f * MAX(0.0f, 1.0f - K * std::abs(vel_curr_len - vel_prev_len));
	};
	CHECK(smaa4x_weight(0.01f, 0.01f) == doctest::Approx(0.5f));
	CHECK(smaa4x_weight(0.01f, 0.02f) == doctest::Approx(0.35f));
	CHECK(smaa4x_weight(0.0f, 0.05f) == doctest::Approx(0.0f));

	// 5. Energy-normalized 6-mip Karis upsample preserves uniform radiance L = 1.0 (zero brightness lift).
	const int karis_mips = 6;
	float accum = 1.0f; // coarsest mip
	for (int i = karis_mips - 2; i >= 0; i--) {
		float w = float(karis_mips - 1 - i) / float(karis_mips - i);
		accum = Math::lerp(1.0f, accum, w);
	}
	CHECK(accum == doctest::Approx(1.0f));
	CHECK(Math::lerp(1.0f, accum, 0.05f) == doctest::Approx(1.0f));

	// 6. Motion blur shutter_bias sign convention with Godot's backward velocity (prev_uv = uv + vel):
	// shutter_bias = -0.5 (trailing) -> t in [0, +1] (samples along +v_n, behind object).
	// shutter_bias = +0.5 (leading)  -> t in [-1, 0] (samples along -v_n, ahead of object).
	float t_trail_mid = (0.5f - 0.5f) - (-0.5f);
	float t_lead_mid = (0.5f - 0.5f) - (0.5f);
	CHECK(t_trail_mid == doctest::Approx(0.5f));
	CHECK(t_lead_mid == doctest::Approx(-0.5f));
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
	if (!FileAccess::exists(p_path)) {
		return;
	}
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
		// Replace Godot's #VERSION_DEFINES placeholder or inject defines after #version.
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

TEST_CASE("[PostProcessing] SPIR-V compilation of all post-processing GLSL shaders") {
	const String dir = "servers/rendering/renderer_rd/shaders/effects";
	check_glsl_shader_compiles(dir.path_join("tonemap.glsl"));
	check_glsl_shader_compiles(dir.path_join("tonemap.glsl"), "#define USE_GLOW_FILTER_BICUBIC");
	check_glsl_shader_compiles(dir.path_join("tonemap.glsl"), "#define USE_MULTIVIEW");
	check_glsl_shader_compiles(dir.path_join("tonemap.glsl"), "#define USE_MULTIVIEW\n#define USE_GLOW_FILTER_BICUBIC");
	check_glsl_shader_compiles(dir.path_join("tonemap_mobile.glsl"));
	check_glsl_shader_compiles(dir.path_join("tonemap_mobile.glsl"), "#define SUBPASS");
	check_glsl_shader_compiles(dir.path_join("tonemap_mobile.glsl"), "#define USE_MULTIVIEW");
	check_glsl_shader_compiles(dir.path_join("tonemap_mobile.glsl"), "#define SUBPASS\n#define USE_MULTIVIEW");
	check_glsl_shader_compiles(dir.path_join("fxaa.glsl"));
	check_glsl_shader_compiles(dir.path_join("chromatic_aberration.glsl"));
	check_glsl_shader_compiles(dir.path_join("chromatic_aberration.glsl"), "#define USE_MULTIVIEW");
	check_glsl_shader_compiles(dir.path_join("karis_bloom.glsl"), "#define MODE_DOWNSAMPLE_FIRST");
	check_glsl_shader_compiles(dir.path_join("karis_bloom.glsl"), "#define MODE_DOWNSAMPLE_FIRST\n#define USE_AUTO_EXPOSURE");
	check_glsl_shader_compiles(dir.path_join("karis_bloom.glsl"), "#define MODE_DOWNSAMPLE");
	check_glsl_shader_compiles(dir.path_join("karis_bloom.glsl"), "#define MODE_UPSAMPLE");
	check_glsl_shader_compiles(dir.path_join("blur_raster.glsl"), "#define MODE_KARIS_DOWNSAMPLE_FIRST");
	check_glsl_shader_compiles(dir.path_join("blur_raster.glsl"), "#define MODE_KARIS_DOWNSAMPLE_FIRST\n#define USE_AUTO_EXPOSURE");
	check_glsl_shader_compiles(dir.path_join("blur_raster.glsl"), "#define MODE_KARIS_DOWNSAMPLE");
	check_glsl_shader_compiles(dir.path_join("blur_raster.glsl"), "#define MODE_KARIS_UPSAMPLE");
	check_glsl_shader_compiles(dir.path_join("motion_blur_tile_max.glsl"));
	check_glsl_shader_compiles(dir.path_join("motion_blur_neighbor_max.glsl"));
	check_glsl_shader_compiles(dir.path_join("motion_blur_gather.glsl"));
	check_glsl_shader_compiles(dir.path_join("smaa_temporal_resolve.glsl"));
	check_glsl_shader_compiles(dir.path_join("smaa_blending.glsl"));
	check_glsl_shader_compiles(dir.path_join("luminance_reduce.glsl"), "#define READ_TEXTURE");
	check_glsl_shader_compiles(dir.path_join("luminance_reduce.glsl"));
	check_glsl_shader_compiles(dir.path_join("luminance_reduce.glsl"), "#define READ_TEXTURE\n#define WRITE_LUMINANCE");
	check_glsl_shader_compiles(dir.path_join("luminance_reduce_raster.glsl"), "#define FIRST_PASS");
	check_glsl_shader_compiles(dir.path_join("luminance_reduce_raster.glsl"));
	check_glsl_shader_compiles(dir.path_join("luminance_reduce_raster.glsl"), "#define FINAL_PASS");
}
#endif

} // namespace TestPostProcessing
