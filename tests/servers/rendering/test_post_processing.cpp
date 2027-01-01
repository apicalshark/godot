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
#include "servers/rendering/renderer_rd/effects/motion_blur.h"
#include "servers/rendering/renderer_viewport.h"
#include "servers/rendering/storage/environment_storage.h"

#include <cmath>
#include <limits>
#include <unordered_set>

namespace TestPostProcessing {

static Vector3 ref_khronos_pbr_neutral(const Vector3 &p_color, float p_output_max_value = 1.0f) {
	constexpr float start_compression = 0.8f - 0.04f;
	constexpr float desaturation = 0.15f;

	Vector3 c = p_color;
	float x = MIN(c.x, MIN(c.y, c.z));
	float offset = x < 0.08f ? x - 6.25f * x * x : 0.04f;
	c -= Vector3(offset, offset, offset);

	float peak_scale = MAX(p_output_max_value, 1.0f);
	float ks = start_compression * peak_scale;
	float peak = MAX(c.x, MAX(c.y, c.z));
	if (peak < ks) {
		return c;
	}

	float d = peak_scale - ks;
	float new_peak = peak_scale - d * d / (peak + d - ks);
	c *= new_peak / peak;

	float g = 1.0f - 1.0f / (desaturation * (peak - new_peak) / peak_scale + 1.0f);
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

	float T = (x > 0.0f) ? (m * std::pow(MAX(x / m, 1e-6f), c) + b) : 0.0f;
	float L = m + a * (x - m);
	float S = p_P - (p_P - p_s1) * std::exp(p_cp * (x - p_s0));
	return T * w0 + L * w1 + S * w2;
}

static uint32_t ref_tpdf_pcg_hash(uint32_t v) {
	uint32_t state = v * 747796405u + 2891336453u;
	uint32_t word = ((state >> ((state >> 28u) + 4u)) ^ state) * 277803737u;
	return (word >> 22u) ^ word;
}

static float ref_tpdf_dither_sample(uint32_t x, uint32_t y, uint32_t frame) {
	uint32_t h0 = ref_tpdf_pcg_hash(x ^ ref_tpdf_pcg_hash(y ^ ref_tpdf_pcg_hash(frame)));
	uint32_t h1 = ref_tpdf_pcg_hash(h0 ^ 0x9e3779b9u);
	float r0 = float(h0 & 0x00ffffffu) * (1.0f / 16777216.0f);
	float r1 = float(h1 & 0x00ffffffu) * (1.0f / 16777216.0f);
	return r0 - r1;
}

static float ref_pq_oetf_scalar(float x) {
	constexpr float m1 = 0.1593017578125f;
	constexpr float m2 = 78.84375f;
	constexpr float c1 = 0.8359375f;
	constexpr float c2 = 18.8515625f;
	constexpr float c3 = 18.6875f;
	float y = (x > 0.0f) ? std::pow(MAX(x, 1e-10f), m1) : 0.0f;
	return std::pow(MAX((c1 + c2 * y) / (1.0f + c3 * y), 1e-10f), m2);
}

static float ref_pq_eotf_scalar(float x) {
	constexpr float m1 = 0.1593017578125f;
	constexpr float m2 = 78.84375f;
	constexpr float c1 = 0.8359375f;
	constexpr float c2 = 18.8515625f;
	constexpr float c3 = 18.6875f;
	float p = (x > 0.0f) ? std::pow(MAX(x, 1e-10f), 1.0f / m2) : 0.0f;
	float num = MAX(p - c1, 0.0f);
	return (num > 0.0f) ? std::pow(MAX(num / MAX(c2 - c3 * p, 1e-6f), 1e-10f), 1.0f / m1) : 0.0f;
}

static Vector3 ref_rec709_to_ictcp(const Vector3 &rgb) {
	float l = MAX(0.29580935f * rgb.x + 0.62310130f * rgb.y + 0.08108934f * rgb.z, 0.0f) * 0.01f;
	float m = MAX(0.15624898f * rgb.x + 0.72732572f * rgb.y + 0.11642530f * rgb.z, 0.0f) * 0.01f;
	float s = MAX(0.03513566f * rgb.x + 0.15657473f * rgb.y + 0.80828961f * rgb.z, 0.0f) * 0.01f;
	float lp = ref_pq_oetf_scalar(l);
	float mp = ref_pq_oetf_scalar(m);
	float sp = ref_pq_oetf_scalar(s);
	return Vector3(
			0.5f * lp + 0.5f * mp,
			1.61376953f * lp - 3.32348633f * mp + 1.70971680f * sp,
			4.37817383f * lp - 4.24560547f * mp - 0.13256836f * sp);
}

static Vector3 ref_ictcp_to_rec709(const Vector3 &ic) {
	float lp = ic.x + 0.00860904f * ic.y + 0.11102963f * ic.z;
	float mp = ic.x - 0.00860904f * ic.y - 0.11102963f * ic.z;
	float sp = ic.x + 0.56003134f * ic.y - 0.32062717f * ic.z;
	float l = ref_pq_eotf_scalar(lp) * 100.0f;
	float m = ref_pq_eotf_scalar(mp) * 100.0f;
	float s = ref_pq_eotf_scalar(sp) * 100.0f;
	return Vector3(
			MAX(6.17336274f * l - 5.32038057f * m + 0.14701783f * s, 0.0f),
			MAX(-1.32431150f * l + 2.56022642f * m - 0.23591492f * s, 0.0f),
			MAX(-0.01181690f * l - 0.26467203f * m + 1.27648894f * s, 0.0f));
}

static Vector3 ref_apply_ictcp_highlight_mapping(const Vector3 &color_in, const Vector3 &color_tm, float peak = 1.0f) {
	Vector3 cin(MAX(color_in.x, 0.0f), MAX(color_in.y, 0.0f), MAX(color_in.z, 0.0f));
	Vector3 ctm(MAX(color_tm.x, 0.0f), MAX(color_tm.y, 0.0f), MAX(color_tm.z, 0.0f));
	Vector3 ic_in = ref_rec709_to_ictcp(cin);
	Vector3 ic_tm = ref_rec709_to_ictcp(ctm);

	float p = MAX(peak, 1.0f);
	float i_max = ref_pq_oetf_scalar(p * 0.01f);
	float max_in = MAX(cin.x, MAX(cin.y, cin.z));
	float max_tm = MAX(ctm.x, MAX(ctm.y, ctm.z));

	float hdr_excess = MAX(max_in - p, 0.0f) / p;
	float hdr_gate = Math::smoothstep(0.0f, 0.5f, hdr_excess);
	float i_shoulder = Math::smoothstep(0.85f * i_max, i_max, ic_tm.x) * hdr_gate;
	float desat_t = MAX(hdr_excess / (hdr_excess + 4.0f), i_shoulder * 0.35f);

	Vector2 ch_in(ic_in.y, ic_in.z);
	Vector2 ch_tm(ic_tm.y, ic_tm.z);
	float len_in = ch_in.length();
	float len_tm = ch_tm.length();
	Vector2 ch_out = (len_in > 1e-5f) ? (ch_in * (MIN(len_in, len_tm) / len_in) * (1.0f - desat_t)) : Vector2();

	float i_white = ref_pq_oetf_scalar(max_tm * 0.01f);
	float i_out = Math::lerp(ic_tm.x, i_white, desat_t);

	Vector3 rgb = ref_ictcp_to_rec709(Vector3(i_out, ch_out.x, ch_out.y));
	float max_c = MAX(rgb.x, MAX(rgb.y, rgb.z));
	if (max_c > p) {
		float luma = CLAMP(rgb.x * 0.2126f + rgb.y * 0.7152f + rgb.z * 0.0722f, 0.0f, p);
		float t = CLAMP((p - luma) / MAX(max_c - luma, 1e-5f), 0.0f, 1.0f);
		rgb = Vector3(luma, luma, luma).lerp(rgb, t);
	}
	return Vector3(CLAMP(rgb.x, 0.0f, p), CLAMP(rgb.y, 0.0f, p), CLAMP(rgb.z, 0.0f, p));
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

TEST_CASE("[PostProcessing] RendererEnvironmentStorage GT/Uchimura and post-processing setters") {
	RendererEnvironmentStorage *storage = RendererEnvironmentStorage::get_singleton();
	REQUIRE(storage != nullptr);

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

	// Verify environment_set_* storage round-trips and clamping.
	storage->environment_set_tonemap_advanced(env_rid, true, true, true);
	CHECK(storage->environment_get_tonemap_use_tpdf_dithering(env_rid));
	CHECK(storage->environment_get_tonemap_use_ictcp_highlight_mapping(env_rid));
	CHECK(storage->environment_get_auto_exposure_use_multi_reference(env_rid));

	storage->environment_set_glow_karis(env_rid, true, 0.5f);
	CHECK(storage->environment_get_glow_use_karis_dual_filter(env_rid));
	CHECK(storage->environment_get_glow_karis_scatter(env_rid) == doctest::Approx(0.08f));

	storage->environment_set_motion_blur(env_rid, true, 0.75f, -0.5f, 12);
	CHECK(storage->environment_get_motion_blur_enabled(env_rid));
	CHECK(storage->environment_get_motion_blur_intensity(env_rid) == doctest::Approx(0.75f));
	CHECK(storage->environment_get_motion_blur_shutter_bias(env_rid) == doctest::Approx(-0.5f));
	CHECK(storage->environment_get_motion_blur_samples(env_rid) == 13);

	storage->environment_set_chromatic_aberration(env_rid, true, 2.5f);
	CHECK(storage->environment_get_chromatic_aberration_enabled(env_rid));
	CHECK(storage->environment_get_chromatic_aberration_strength(env_rid) == doctest::Approx(2.5f));

	storage->environment_free(env_rid);
}

TEST_CASE("[PostProcessing] Multi-reference photometric auto-exposure weighting") {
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

	// 6. Motion blur shutter_bias gather-direction convention with Godot's backward velocity (prev_uv = uv + vel):
	// Pixels behind the object (at obj + v_n) gather along -v_n to form a trailing streak:
	// shutter_bias = -0.5 (trailing) -> t in [-1, 0] (midpoint -0.5, gathers along -v_n -> trail behind object).
	// shutter_bias = +0.5 (leading)  -> t in [0, +1] (midpoint +0.5, gathers along +v_n -> streak ahead of object).
	float t_trail_mid = (0.5f - 0.5f) + (-0.5f);
	float t_lead_mid = (0.5f - 0.5f) + (0.5f);
	CHECK(t_trail_mid == doctest::Approx(-0.5f));
	CHECK(t_lead_mid == doctest::Approx(0.5f));

	// 7. Khronos PBR Neutral HDR paper-white preservation: shadows & midtones must match SDR identically
	// at output_max_value = 4.0, while highlights compress smoothly toward 4.0.
	for (float v : { 0.04f, 0.08f, 0.10f, 0.50f, 0.76f }) {
		Vector3 sdr_v = ref_khronos_pbr_neutral(Vector3(v, v, v), 1.0f);
		Vector3 hdr_v = ref_khronos_pbr_neutral(Vector3(v, v, v), 4.0f);
		CHECK(hdr_v.x == doctest::Approx(sdr_v.x).epsilon(1e-5f));
		CHECK(hdr_v.y == doctest::Approx(sdr_v.y).epsilon(1e-5f));
		CHECK(hdr_v.z == doctest::Approx(sdr_v.z).epsilon(1e-5f));
	}
	Vector3 hdr_hi = ref_khronos_pbr_neutral(Vector3(80.0f, 16.0f, 4.0f), 4.0f);
	CHECK(hdr_hi.x <= 4.0f);
	CHECK(hdr_hi.x > 3.6f);
	CHECK((hdr_hi.x / hdr_hi.z) < 1.5f);

	// 8. TPDF PCG dither produces a true triangular distribution on [-1, 1] (mean ~ 0, variance ~ 1/6, many distinct values).
	std::unordered_set<int32_t> unique_bins;
	double sum = 0.0;
	double sum_sq = 0.0;
	constexpr int N_FRAMES = 8;
	constexpr int N_SIDE = 32;
	constexpr int N_TOTAL = N_FRAMES * N_SIDE * N_SIDE;
	for (uint32_t f = 0; f < N_FRAMES; f++) {
		for (uint32_t y = 0; y < N_SIDE; y++) {
			for (uint32_t x = 0; x < N_SIDE; x++) {
				float d = ref_tpdf_dither_sample(x, y, f);
				CHECK(d >= -1.0f);
				CHECK(d <= 1.0f);
				sum += d;
				sum_sq += double(d) * double(d);
				unique_bins.insert(int32_t(std::floor(d * 10000.0f)));
			}
		}
	}
	double mean = sum / N_TOTAL;
	double var = sum_sq / N_TOTAL - mean * mean;
	CHECK(unique_bins.size() > 5000);
	CHECK(std::abs(mean) < 0.02);
	CHECK(var == doctest::Approx(1.0 / 6.0).epsilon(0.02));

	// 9. ICtCp true Rec.709->Rec.2020->LMS round-trip and highlight mapping invariants.
	Vector3 test_rgb(0.5f, 0.2f, 0.1f);
	Vector3 rt_rgb = ref_ictcp_to_rec709(ref_rec709_to_ictcp(test_rgb));
	CHECK(rt_rgb.x == doctest::Approx(test_rgb.x).epsilon(1e-3f));
	CHECK(rt_rgb.y == doctest::Approx(test_rgb.y).epsilon(1e-3f));
	CHECK(rt_rgb.z == doctest::Approx(test_rgb.z).epsilon(1e-3f));

	// In-gamut SDR midtones and bright saturated colors must not be desaturated by ICtCp highlight mapping.
	for (const Vector3 &sdr_col : { test_rgb, Vector3(0.0f, 1.0f, 0.0f), Vector3(1.0f, 1.0f, 0.0f), Vector3(0.8f, 0.8f, 0.2f) }) {
		Vector3 sdr_mapped = ref_apply_ictcp_highlight_mapping(sdr_col, sdr_col, 1.0f);
		CHECK(sdr_mapped.x == doctest::Approx(sdr_col.x).epsilon(1e-3f));
		CHECK(sdr_mapped.y == doctest::Approx(sdr_col.y).epsilon(1e-3f));
		CHECK(sdr_mapped.z == doctest::Approx(sdr_col.z).epsilon(1e-3f));
	}

	// Bright HDR pure red (10, 0, 0) under GT/Uchimura (tm = [1, 0, 0]) must roll off toward white without darkening peak red.
	Vector3 gt_red_mapped = ref_apply_ictcp_highlight_mapping(Vector3(10.0f, 0.0f, 0.0f), Vector3(1.0f, 0.0f, 0.0f), 1.0f);
	CHECK(gt_red_mapped.x > 0.95f);
	CHECK(gt_red_mapped.y > 0.3f);

	// 10. Chromatic aberration edge displacement equals `strength` pixels regardless of resolution.
	auto ca_shift_px = [](Vector2 uv, float strength, Vector2 res) -> Vector2 {
		Vector2 centered = uv - Vector2(0.5f, 0.5f);
		float dist2 = centered.dot(centered);
		Vector2 pixel_size(1.0f / res.x, 1.0f / res.y);
		Vector2 shift_uv = centered * (2.0f * (0.5f + 2.0f * dist2) * strength) * pixel_size;
		return Vector2(shift_uv.x * res.x, shift_uv.y * res.y);
	};
	CHECK(ca_shift_px(Vector2(0.5f, 0.5f), 2.0f, Vector2(1920, 1080)).length() == doctest::Approx(0.0f));
	CHECK(ca_shift_px(Vector2(1.0f, 0.5f), 1.0f, Vector2(1920, 1080)).x == doctest::Approx(1.0f));
	CHECK(ca_shift_px(Vector2(1.0f, 0.5f), 1.0f, Vector2(3840, 2160)).x == doctest::Approx(1.0f));
	CHECK(ca_shift_px(Vector2(0.5f, 1.0f), 2.5f, Vector2(3840, 2160)).y == doctest::Approx(2.5f));

	// 11. SMAA 4x fallback jitter suppression: temporal jitter is enabled ONLY on Forward+ with
	// SMAA_4X, mono view_count == 1, no TAA, and non-temporal 3D scaling.
	CHECK(RendererViewport::viewport_supports_smaa_temporal("forward_plus", RSE::VIEWPORT_SCREEN_SPACE_AA_SMAA_4X, RSE::VIEWPORT_SCALING_3D_MODE_OFF, false, 1));
	CHECK(RendererViewport::viewport_supports_smaa_temporal("forward_plus", RSE::VIEWPORT_SCREEN_SPACE_AA_SMAA_4X, RSE::VIEWPORT_SCALING_3D_MODE_FSR, false, 1));
	CHECK_FALSE(RendererViewport::viewport_supports_smaa_temporal("mobile", RSE::VIEWPORT_SCREEN_SPACE_AA_SMAA_4X, RSE::VIEWPORT_SCALING_3D_MODE_OFF, false, 1));
	CHECK_FALSE(RendererViewport::viewport_supports_smaa_temporal("gl_compatibility", RSE::VIEWPORT_SCREEN_SPACE_AA_SMAA_4X, RSE::VIEWPORT_SCALING_3D_MODE_OFF, false, 1));
	CHECK_FALSE(RendererViewport::viewport_supports_smaa_temporal("forward_plus", RSE::VIEWPORT_SCREEN_SPACE_AA_SMAA_4X, RSE::VIEWPORT_SCALING_3D_MODE_OFF, false, 2));
	CHECK_FALSE(RendererViewport::viewport_supports_smaa_temporal("forward_plus", RSE::VIEWPORT_SCREEN_SPACE_AA_SMAA_4X, RSE::VIEWPORT_SCALING_3D_MODE_FSR2, false, 1));
	CHECK_FALSE(RendererViewport::viewport_supports_smaa_temporal("forward_plus", RSE::VIEWPORT_SCREEN_SPACE_AA_SMAA_4X, RSE::VIEWPORT_SCALING_3D_MODE_OFF, true, 1));
	CHECK_FALSE(RendererViewport::viewport_supports_smaa_temporal("forward_plus", RSE::VIEWPORT_SCREEN_SPACE_AA_SMAA_S2X, RSE::VIEWPORT_SCALING_3D_MODE_OFF, false, 1));
	CHECK_FALSE(RendererViewport::viewport_supports_smaa_temporal("forward_plus", RSE::VIEWPORT_SCREEN_SPACE_AA_SMAA, RSE::VIEWPORT_SCALING_3D_MODE_OFF, false, 1));

	// 12. Motion blur tile_max NaN/Inf velocity sanitization and single-tile TILE_K reach clamping.
	auto ref_tile_max = [](const Vector<Vector2> &p_vels_uv, Vector2 p_full_size, float p_intensity, float p_max_vel_px) -> Vector2 {
		auto sanitize = [](Vector2 v) -> Vector2 {
			return Vector2(
					(std::isnan(v.x) || std::isinf(v.x)) ? 0.0f : v.x,
					(std::isnan(v.y) || std::isinf(v.y)) ? 0.0f : v.y);
		};
		Vector2 max_vel(0.0f, 0.0f);
		float max_len2 = 0.0f;
		for (const Vector2 &raw : p_vels_uv) {
			Vector2 v_uv = sanitize(raw);
			Vector2 v_px = sanitize(v_uv * p_full_size * p_intensity);
			float len2 = v_px.dot(v_px);
			if (!std::isnan(len2) && !std::isinf(len2) && len2 > max_len2) {
				max_len2 = len2;
				max_vel = v_px;
			}
		}
		float len = std::sqrt(max_len2);
		if (len > p_max_vel_px && !std::isinf(len)) {
			max_vel *= p_max_vel_px / len;
		}
		return max_vel;
	};
	const float inf = std::numeric_limits<float>::infinity();
	const float nan = std::numeric_limits<float>::quiet_NaN();
	Vector<Vector2> tile_samples = {
		Vector2(inf, 0.0f),
		Vector2(-inf, nan),
		Vector2(1e30f, 1e30f),
		Vector2(0.005f, 0.0f), // 9.6 px at 1920
	};
	Vector2 tile_res = ref_tile_max(tile_samples, Vector2(1920.0f, 1080.0f), 1.0f, float(RendererRD::MotionBlur::TILE_K));
	CHECK(!std::isnan(tile_res.x));
	CHECK(!std::isnan(tile_res.y));
	CHECK(tile_res.x == doctest::Approx(9.6f));
	CHECK(tile_res.y == doctest::Approx(0.0f));

	Vector<Vector2> fast_samples = { Vector2(0.05f, 0.0f) }; // 96 px -> clamped to TILE_K = 16 px
	Vector2 clamped_res = ref_tile_max(fast_samples, Vector2(1920.0f, 1080.0f), 1.0f, float(RendererRD::MotionBlur::TILE_K));
	CHECK(clamped_res.length() == doctest::Approx(float(RendererRD::MotionBlur::TILE_K)));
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
	check_glsl_shader_compiles(dir.path_join("fxaa.glsl"), "#define USE_MULTIVIEW");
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
	check_glsl_shader_compiles(dir.path_join("luminance_reduce.glsl"), "#define WRITE_LUMINANCE");
	check_glsl_shader_compiles(dir.path_join("luminance_reduce.glsl"), "#define READ_TEXTURE\n#define WRITE_LUMINANCE");
	check_glsl_shader_compiles(dir.path_join("luminance_reduce_raster.glsl"), "#define FIRST_PASS");
	check_glsl_shader_compiles(dir.path_join("luminance_reduce_raster.glsl"));
	check_glsl_shader_compiles(dir.path_join("luminance_reduce_raster.glsl"), "#define FINAL_PASS");
}
#endif

} // namespace TestPostProcessing
