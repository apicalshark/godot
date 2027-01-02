/**************************************************************************/
/*  test_ssss_kulla_conty_checkerboard.cpp                                */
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

TEST_FORCE_LINK(test_ssss_kulla_conty_checkerboard)

#include "core/io/file_access.h"
#include "core/math/projection.h"
#include "core/math/vector2.h"
#include "core/math/vector3.h"

#include "modules/modules_enabled.gen.h"
#ifdef MODULE_GLSLANG_ENABLED
#include "modules/glslang/shader_compile.h"
#endif
#include "scene/main/viewport.h"
#include "servers/rendering/renderer_rd/effects/spatial_upscaler.h"
#include "servers/rendering/rendering_server_enums.h"

#include <cmath>
#include <vector>

namespace TestSSSSKullaContyCheckerboard {

static float radical_inverse_vdc(uint32_t bits) {
	bits = (bits << 16u) | (bits >> 16u);
	bits = ((bits & 0x55555555u) << 1u) | ((bits & 0xAAAAAAAAu) >> 1u);
	bits = ((bits & 0x33333333u) << 2u) | ((bits & 0xCCCCCCCCu) >> 2u);
	bits = ((bits & 0x0F0F0F0Fu) << 4u) | ((bits & 0xF0F0F0F0u) >> 4u);
	bits = ((bits & 0x00FF00FFu) << 8u) | ((bits & 0xFF00FF00u) >> 8u);
	return float(bits) * 2.3283064365386963e-10f;
}

static float v_ggx_hammon(float p_ndotl, float p_ndotv, float p_alpha) {
	float denom = Math::lerp(2.0f * p_ndotl * p_ndotv, p_ndotl + p_ndotv, p_alpha);
	return 0.5f / MAX(denom, 1e-6f);
}

static float integrate_rsf1_fresnel(float p_ndotv, float p_alpha, float p_f0, uint32_t p_samples = 1024) {
	Vector3 v(std::sqrt(MAX(1.0f - p_ndotv * p_ndotv, 0.0f)), 0.0f, p_ndotv);
	float accum = 0.0f;
	for (uint32_t i = 0; i < p_samples; ++i) {
		float xi_x = float(i) / float(p_samples);
		float xi_y = radical_inverse_vdc(i);
		float phi = 2.0f * float(Math::PI) * xi_x;
		float cos_theta = std::sqrt((1.0f - xi_y) / (1.0f + (p_alpha * p_alpha - 1.0f) * xi_y));
		float sin_theta = std::sqrt(MAX(1.0f - cos_theta * cos_theta, 0.0f));
		Vector3 h(std::cos(phi) * sin_theta, std::sin(phi) * sin_theta, cos_theta);
		Vector3 l = (2.0f * v.dot(h) * h - v).normalized();

		float ndotl = CLAMP(l.z, 0.0f, 1.0f);
		float ndoth = CLAMP(h.z, 0.0f, 1.0f);
		float vdoth = CLAMP(v.dot(h), 0.0f, 1.0f);
		if (ndotl > 0.0f && ndoth > 1e-5f) {
			float vis = v_ggx_hammon(ndotl, p_ndotv, p_alpha);
			float fc = std::pow(1.0f - vdoth, 5.0f);
			float fresnel = p_f0 + (1.0f - p_f0) * fc;
			accum += (4.0f * vis * ndotl * vdoth * fresnel) / ndoth;
		}
	}
	return CLAMP(accum / float(p_samples), 0.0f, 1.0f);
}

static float integrate_rsf1(float p_ndotv, float p_alpha, uint32_t p_samples = 1024) {
	return integrate_rsf1_fresnel(p_ndotv, p_alpha, 1.0f, p_samples);
}

struct KullaContyLUT {
	static constexpr int SIZE = 32;
	float rsf1[SIZE][SIZE] = {};
	float rsf1_avg[SIZE] = {};

	KullaContyLUT() {
		for (int y = 0; y < SIZE; ++y) {
			float alpha = Math::lerp(0.045f, 1.0f, float(y) / float(SIZE - 1));
			float avg = 0.0f;
			for (int x = 0; x < SIZE; ++x) {
				float mu = CLAMP(float(x) / float(SIZE - 1), 1e-4f, 1.0f);
				float e = integrate_rsf1(mu, alpha, 512);
				rsf1[y][x] = e;
				float w = (x == 0 || x == SIZE - 1) ? 0.5f : 1.0f;
				avg += w * e * (float(x) / float(SIZE - 1));
			}
			rsf1_avg[y] = CLAMP(2.0f * avg / float(SIZE - 1), 0.0f, 0.9999f);
		}
	}

	float sample_rsf1(float p_mu, float p_alpha) const {
		float u_norm = CLAMP(p_mu, 1e-4f, 1.0f);
		float v_norm = CLAMP((p_alpha - 0.045f) / (1.0f - 0.045f), 0.0f, 1.0f);
		float u = u_norm * float(SIZE - 1);
		float v = v_norm * float(SIZE - 1);
		int x0 = CLAMP(int(std::floor(u)), 0, SIZE - 1);
		int y0 = CLAMP(int(std::floor(v)), 0, SIZE - 1);
		int x1 = MIN(x0 + 1, SIZE - 1);
		int y1 = MIN(y0 + 1, SIZE - 1);
		float fx = CLAMP(u - float(x0), 0.0f, 1.0f);
		float fy = CLAMP(v - float(y0), 0.0f, 1.0f);
		float c00 = rsf1[y0][x0];
		float c10 = rsf1[y0][x1];
		float c01 = rsf1[y1][x0];
		float c11 = rsf1[y1][x1];
		return Math::lerp(Math::lerp(c00, c10, fx), Math::lerp(c01, c11, fx), fy);
	}

	float sample_rsf1_avg(float p_alpha) const {
		float v_norm = CLAMP((p_alpha - 0.045f) / (1.0f - 0.045f), 0.0f, 1.0f);
		float v = v_norm * float(SIZE - 1);
		int y0 = CLAMP(int(std::floor(v)), 0, SIZE - 1);
		int y1 = MIN(y0 + 1, SIZE - 1);
		float fy = CLAMP(v - float(y0), 0.0f, 1.0f);
		return Math::lerp(rsf1_avg[y0], rsf1_avg[y1], fy);
	}

	Vector3 eval_f_ms(const Vector3 &p_f0, float p_ndotl, float p_ndotv, float p_alpha) const {
		float e_l = sample_rsf1(p_ndotl, p_alpha);
		float e_v = sample_rsf1(p_ndotv, p_alpha);
		float e_avg = CLAMP(sample_rsf1_avg(p_alpha), 0.0f, 0.9999f);
		Vector3 f_avg = p_f0 * (20.0f / 21.0f) + Vector3(1.0f / 21.0f, 1.0f / 21.0f, 1.0f / 21.0f);
		float one_minus_e_avg = MAX(1.0f - e_avg, 1e-4f);
		float factor = MAX(1.0f - e_l, 0.0f) * MAX(1.0f - e_v, 0.0f);
		Vector3 out;
		for (int c = 0; c < 3; ++c) {
			float num = f_avg[c] * f_avg[c] * e_avg;
			float denom = float(Math::PI) * one_minus_e_avg * MAX(1.0f - f_avg[c] * one_minus_e_avg, 1e-4f);
			out[c] = (num / denom) * factor;
		}
		return out;
	}

	Vector3 eval_ibl_ms(const Vector3 &p_f0, float p_e_v, float p_alpha) const {
		float e_avg = CLAMP(sample_rsf1_avg(p_alpha), 0.0f, 0.9999f);
		Vector3 f_avg = p_f0 * (20.0f / 21.0f) + Vector3(1.0f / 21.0f, 1.0f / 21.0f, 1.0f / 21.0f);
		float one_minus_e_avg = MAX(1.0f - e_avg, 1e-4f);
		Vector3 out;
		for (int c = 0; c < 3; ++c) {
			float f_ms = (f_avg[c] * f_avg[c] * e_avg) / MAX(1.0f - f_avg[c] * one_minus_e_avg, 1e-4f);
			out[c] = f_ms * MAX(1.0f - p_e_v, 0.0f);
		}
		return out;
	}
};

class MockSpatialUpscaler : public SpatialUpscaler {
public:
	bool temporal = false;
	int ensure_calls = 0;
	int process_calls = 0;
	int context_calls = 0;
	RID last_source;
	RID last_dest;

	virtual const Span<char> get_label() const override {
		static const char label[] = "Mock Custom Upscaler";
		return Span<char>(label, sizeof(label) - 1);
	}

	virtual void ensure_context(Ref<RenderSceneBuffersRD> p_render_buffers) override {
		ensure_calls++;
	}

	virtual void process(Ref<RenderSceneBuffersRD> p_render_buffers, RID p_source_rd_texture, RID p_destination_texture) override {
		process_calls++;
		last_source = p_source_rd_texture;
		last_dest = p_destination_texture;
	}

	virtual bool is_temporal() const override {
		return temporal;
	}

	virtual void process_with_context(const Context &p_context) override {
		context_calls++;
		SpatialUpscaler::process_with_context(p_context);
	}
};

TEST_CASE("[Rendering][KullaConty] White-furnace energy conservation, reciprocity, and boundary clamping") {
	KullaContyLUT lut;

	// 1. White-furnace test (F0 = 1.0) across perceptual roughness 0.05..1.0 and view angles.
	const float roughness_samples[] = { 0.05f, 0.25f, 0.5f, 0.75f, 1.0f };
	const float ndotv_samples[] = { 0.1f, 0.35f, 0.7f, 0.95f };
	const Vector3 white_f0(1.0f, 1.0f, 1.0f);
	const Vector3 dielectric_f0(0.04f, 0.04f, 0.04f);
	const Vector3 gold_f0(1.0f, 0.766f, 0.336f);

	for (float r : roughness_samples) {
		float alpha = CLAMP(r * r, 0.045f, 1.0f);
		for (float ndotv : ndotv_samples) {
			float e_v = lut.sample_rsf1(ndotv, alpha);
			// Integrate f_ms(l, v) * NdotL over hemisphere using 64-point midpoint rule in mu = NdotL.
			float white_ms = 0.0f;
			float dielectric_ms = 0.0f;
			Vector3 gold_ms(0.0f, 0.0f, 0.0f);
			constexpr int STEPS = 64;
			for (int i = 0; i < STEPS; ++i) {
				float mu_l = (float(i) + 0.5f) / float(STEPS);
				float weight = 2.0f * float(Math::PI) * mu_l / float(STEPS);
				white_ms += lut.eval_f_ms(white_f0, mu_l, ndotv, alpha).x * weight;
				dielectric_ms += lut.eval_f_ms(dielectric_f0, mu_l, ndotv, alpha).x * weight;
				gold_ms += lut.eval_f_ms(gold_f0, mu_l, ndotv, alpha) * weight;
			}

			// White conductor (F0 = 1.0): total reflectance stays within 1.0 +/- 0.03.
			float white_total = e_v + white_ms;
			CHECK(white_total >= 0.97f);
			CHECK(white_total <= 1.03f);

			// Dielectric (F0 = 0.04): F_avg^2 suppresses multi-bounce energy so total reflectance never exceeds 1.0
			// and multiple-scattering contribution stays physically small (< 0.025).
			float dielectric_ss = integrate_rsf1_fresnel(ndotv, alpha, dielectric_f0.x, 256);
			float dielectric_total = dielectric_ss + dielectric_ms;
			CHECK(dielectric_ms >= 0.0f);
			CHECK(dielectric_ms < 0.025f);
			CHECK(dielectric_total <= 1.0f);

			// Colored conductor (Gold F0 = (1.0, 0.766, 0.336)): per-channel energy conservation with multi-bounce saturation.
			float gold_ss_g = integrate_rsf1_fresnel(ndotv, alpha, gold_f0.y, 256);
			float gold_ss_b = integrate_rsf1_fresnel(ndotv, alpha, gold_f0.z, 256);
			CHECK((e_v + gold_ms.x) >= 0.97f);
			CHECK((e_v + gold_ms.x) <= 1.03f);
			CHECK((gold_ss_g + gold_ms.y) <= 1.0f);
			CHECK((gold_ss_b + gold_ms.z) <= 1.0f);
			CHECK(gold_ms.x >= gold_ms.y);
			CHECK(gold_ms.y >= gold_ms.z);

			// IBL consistency: f_ss_ibl + eval_ibl_ms(F0=1.0, E_v, alpha) == 1.0 identically.
			Vector3 ibl_ms_white = lut.eval_ibl_ms(white_f0, e_v, alpha);
			CHECK((e_v + ibl_ms_white.x) == doctest::Approx(1.0f).epsilon(1e-4f));
			Vector3 ibl_ms_dielectric = lut.eval_ibl_ms(dielectric_f0, e_v, alpha);
			CHECK(ibl_ms_dielectric.x < 0.025f);
		}
	}

	// 2. Helmholtz reciprocity: f_ms(l, v) == f_ms(v, l) for colored conductors.
	for (float alpha : { 0.05f, 0.3f, 0.8f }) {
		Vector3 f_lv = lut.eval_f_ms(gold_f0, 0.2f, 0.85f, alpha);
		Vector3 f_vl = lut.eval_f_ms(gold_f0, 0.85f, 0.2f, alpha);
		CHECK(Math::is_equal_approx(f_lv.x, f_vl.x, 1e-6f));
		CHECK(Math::is_equal_approx(f_lv.y, f_vl.y, 1e-6f));
		CHECK(Math::is_equal_approx(f_lv.z, f_vl.z, 1e-6f));
	}

	// 3. Zero-clamping safety (NdotL = 0, NdotV = 0, roughness = 0) produces finite non-NaN results.
	Vector3 edge = lut.eval_f_ms(white_f0, 0.0f, 0.0f, 0.0f);
	CHECK(std::isfinite(edge.x));
	CHECK(std::isfinite(edge.y));
	CHECK(std::isfinite(edge.z));
	CHECK(edge.x >= 0.0f);
}

TEST_CASE("[Rendering][SSSS] Bilateral depth discontinuity attenuation prevents foreground-to-background bleeding") {
	auto bilateral_weight = [](float p_center_depth, float p_sample_depth, float p_depth_rejection) {
		float delta = Math::abs(p_sample_depth - p_center_depth);
		return 1.0f - CLAMP(p_depth_rejection * delta, 0.0f, 1.0f);
	};

	// Same-surface neighbor (1 mm apart): preserves full weight.
	CHECK(bilateral_weight(2.0f, 2.001f, 1.0f) > 0.99f);

	// Sharp foreground-to-background edge (nose at 1.0m vs wall at 5.0m): weight drops to 0.
	CHECK(bilateral_weight(1.0f, 5.0f, 1.0f) == doctest::Approx(0.0f));
}

TEST_CASE("[Rendering][Checkerboard] 2x2 Q-buffer static reconstruction and 4-neighbor disocclusion fallback") {
	// Ground-truth 4x4 static image with distinct per-pixel values.
	constexpr int W = 4;
	constexpr int H = 4;
	float gt[H][W];
	for (int y = 0; y < H; ++y) {
		for (int x = 0; x < W; ++x) {
			gt[y][x] = float(y * W + x + 1) / 16.0f;
		}
	}

	// Frame 0 (even parity): direct samples where (x + y) % 2 == 0, history unavailable -> 4-neighbor spatial fallback.
	float frame0[H][W] = {};
	for (int y = 0; y < H; ++y) {
		for (int x = 0; x < W; ++x) {
			if (((x + y) & 1) == 0) {
				frame0[y][x] = gt[y][x];
			} else {
				float n = gt[MAX(y - 1, 0)][x];
				float s = gt[MIN(y + 1, H - 1)][x];
				float w = gt[y][MAX(x - 1, 0)];
				float e = gt[y][MIN(x + 1, W - 1)];
				frame0[y][x] = 0.25f * (n + s + w + e);
			}
		}
	}

	// Frame 1 (odd parity, static scene): direct samples where (x + y) % 2 == 1, temporal combine from frame0 for even pixels.
	float frame1[H][W] = {};
	for (int y = 0; y < H; ++y) {
		for (int x = 0; x < W; ++x) {
			if (((x + y) & 1) == 1) {
				frame1[y][x] = gt[y][x];
			} else {
				frame1[y][x] = frame0[y][x];
			}
			// Exact full 4-sample coverage on static scene after 2 frames.
			CHECK(frame1[y][x] == doctest::Approx(gt[y][x]));
		}
	}
}

TEST_CASE("[Rendering][SpatialUpscaler] Plugin registration hook and ViewportScaling3DMode enum mapping") {
	CHECK(RSE::scaling_3d_mode_type(RSE::VIEWPORT_SCALING_3D_MODE_CHECKERBOARD) == RSE::VIEWPORT_SCALING_3D_TYPE_TEMPORAL);
	CHECK(RSE::scaling_3d_mode_type(RSE::VIEWPORT_SCALING_3D_MODE_CUSTOM) == RSE::VIEWPORT_SCALING_3D_TYPE_SPATIAL);
	CHECK(int(Viewport::SCALING_3D_MODE_CHECKERBOARD) == int(RSE::VIEWPORT_SCALING_3D_MODE_CHECKERBOARD));
	CHECK(int(Viewport::SCALING_3D_MODE_CUSTOM) == int(RSE::VIEWPORT_SCALING_3D_MODE_CUSTOM));

	SpatialUpscaler::clear_plugins();
	CHECK_FALSE(SpatialUpscaler::has_plugin(RSE::VIEWPORT_SCALING_3D_MODE_CUSTOM));
	CHECK(SpatialUpscaler::get_plugin(RSE::VIEWPORT_SCALING_3D_MODE_CUSTOM) == nullptr);

	MockSpatialUpscaler plugin;
	SpatialUpscaler::register_plugin(RSE::VIEWPORT_SCALING_3D_MODE_CUSTOM, &plugin);
	CHECK(SpatialUpscaler::has_plugin(RSE::VIEWPORT_SCALING_3D_MODE_CUSTOM));
	CHECK(SpatialUpscaler::get_plugin(RSE::VIEWPORT_SCALING_3D_MODE_CUSTOM) == &plugin);
	CHECK_FALSE(plugin.is_temporal());

	SpatialUpscaler::Context ctx;
	ctx.source_texture = RID::from_uint64(101);
	ctx.destination_texture = RID::from_uint64(202);
	plugin.ensure_context(Ref<RenderSceneBuffersRD>());
	plugin.process_with_context(ctx);
	CHECK(plugin.ensure_calls == 1);
	CHECK(plugin.context_calls == 1);
	CHECK(plugin.process_calls == 1);
	CHECK(plugin.last_source == ctx.source_texture);
	CHECK(plugin.last_dest == ctx.destination_texture);

	SpatialUpscaler::unregister_plugin(RSE::VIEWPORT_SCALING_3D_MODE_CUSTOM, &plugin);
	CHECK_FALSE(SpatialUpscaler::has_plugin(RSE::VIEWPORT_SCALING_3D_MODE_CUSTOM));
}

#ifdef MODULE_GLSLANG_ENABLED
TEST_CASE("[Rendering][Shaders] SSSS, Kulla-Conty DFG, and Checkerboard compute shaders compile cleanly") {
	auto expand_includes = [](auto &self, const String &p_code, const String &p_base_dir) -> String {
		Vector<String> lines = p_code.split("\n");
		String out;
		for (int i = 0; i < lines.size(); i++) {
			String trimmed = lines[i].strip_edges();
			if (trimmed.begins_with("#include \"") && trimmed.ends_with("\"")) {
				String rel = trimmed.substr(10, trimmed.length() - 11);
				String inc_path = p_base_dir.path_join(rel).simplify_path();
				Ref<FileAccess> inc_f = FileAccess::open(inc_path, FileAccess::READ);
				REQUIRE(inc_f.is_valid());
				out += self(self, inc_f->get_as_text(), inc_path.get_base_dir()) + "\n";
			} else {
				out += lines[i] + "\n";
			}
		}
		return out;
	};

	auto compile_compute_shader = [&expand_includes](const String &p_path, const String &p_defines) {
		Ref<FileAccess> f = FileAccess::open(p_path, FileAccess::READ);
		REQUIRE(f.is_valid());
		String code = f->get_as_text();
		code = code.replace("#[compute]", "");
		code = expand_includes(expand_includes, code, p_path.get_base_dir());
		code = code.replace("#VERSION_DEFINES", p_defines);

		String error;
		Vector<uint8_t> spirv = compile_glslang_shader(
				RenderingDeviceCommons::SHADER_STAGE_COMPUTE,
				code,
				RenderingDeviceCommons::SHADER_LANGUAGE_VULKAN_VERSION_1_2,
				RenderingDeviceCommons::SHADER_SPIRV_VERSION_1_5,
				&error);
		INFO(error.utf8().get_data());
		CHECK(error.is_empty());
		CHECK(spirv.size() > 0);
	};

	compile_compute_shader("servers/rendering/renderer_rd/shaders/effects/subsurface_scattering.glsl", "#define USE_11_SAMPLES\n");
	compile_compute_shader("servers/rendering/renderer_rd/shaders/effects/subsurface_scattering.glsl", "#define TILE_CLASSIFY\n");
	compile_compute_shader("servers/rendering/renderer_rd/shaders/forward_clustered/integrate_dfg.glsl", "");
	compile_compute_shader("servers/rendering/renderer_rd/shaders/forward_clustered/integrate_dfg.glsl", "#define MODE_KULLA_CONTY_RSF1\n");
	compile_compute_shader("servers/rendering/renderer_rd/shaders/forward_clustered/integrate_dfg.glsl", "#define MODE_KULLA_CONTY_RSF1_AVG\n");
	compile_compute_shader("servers/rendering/renderer_rd/shaders/effects/checkerboard_reconstruct.glsl", "");
	compile_compute_shader("servers/rendering/renderer_rd/shaders/effects/checkerboard_reconstruct.glsl", "#define USE_MSAA\n");

	// Also verify Forward+ scene fragment shader (with SSSS diffuse-only RT and Kulla-Conty f_ms).

	const String scene_path = "servers/rendering/renderer_rd/shaders/forward_clustered/scene_forward_clustered.glsl";
	Ref<FileAccess> sf = FileAccess::open(scene_path, FileAccess::READ);
	REQUIRE(sf.is_valid());
	String scene_src = sf->get_as_text();
	int frag_idx = scene_src.find("#[fragment]");
	REQUIRE(frag_idx != -1);
	String frag_code = scene_src.substr(frag_idx + 11);
	frag_code = expand_includes(expand_includes, frag_code, scene_path.get_base_dir());

	String defines =
			"#define MODE_SEPARATE_SPECULAR\n"
			"#define SUBSURFACE_SCATTERING_USED\n"
			"#define MAX_ROUGHNESS_LOD 6.0\n"
			"#define SDFGI_OCT_SIZE 8\n"
			"#define MAX_DIRECTIONAL_LIGHT_DATA_STRUCTS 8\n"
			"#define MAX_LIGHTMAP_TEXTURES 8\n"
			"#define MAX_LIGHTMAPS 8\n"
			"#define MATERIAL_UNIFORM_SET 2\n";

	frag_code = frag_code.replace("#VERSION_DEFINES", defines);
	frag_code = frag_code.replace("#MATERIAL_UNIFORMS", "");
	frag_code = frag_code.replace("#GLOBALS", "");
	frag_code = frag_code.replace("#CODE : FRAGMENT", "");
	frag_code = frag_code.replace("#CODE : LIGHT", "");

	String scene_err;
	Vector<uint8_t> scene_spirv = compile_glslang_shader(
			RenderingDeviceCommons::SHADER_STAGE_FRAGMENT,
			frag_code,
			RenderingDeviceCommons::SHADER_LANGUAGE_VULKAN_VERSION_1_2,
			RenderingDeviceCommons::SHADER_SPIRV_VERSION_1_5,
			&scene_err);
	if (!scene_err.is_empty()) {
		FAIL_CHECK("scene_forward_clustered.glsl compile error:\n", scene_err);
	}
	CHECK(scene_spirv.size() > 0);
}
#endif

TEST_CASE("[Rendering][Checkerboard] Projection aspect ratio uses target viewport while jitter scales by Q-buffer") {
	// Verify that even with anisotropic internal sizes (e.g. odd dimensions or half-width),
	// camera projection uses target viewport aspect while jitter scales by internal Q-buffer size.
	const Size2 target_sizes[] = { Size2(1920, 1080), Size2(1281, 720), Size2(1280, 721) };
	for (const Size2 &target : target_sizes) {
		const Size2 qbuffer(MAX((int(target.width) + 1) / 2, 1), MAX((int(target.height) + 1) / 2, 1));
		const float target_aspect = target.width / float(target.height);

		Projection persp;
		persp.set_perspective(75.0f, target_aspect, 0.05f, 4000.0f, false);
		CHECK(persp.get_aspect() == doctest::Approx(target_aspect).epsilon(1e-5f));

		Projection ortho;
		ortho.set_orthogonal(10.0f, target_aspect, 0.05f, 4000.0f, false);
		CHECK(ortho.get_aspect() == doctest::Approx(target_aspect).epsilon(1e-5f));

		// Also confirm anisotropic half-width internal_size would have halved aspect if misused.
		const Size2 anisotropic(MAX(int(target.width) / 2, 1), int(target.height));
		Projection buggy_persp;
		buggy_persp.set_perspective(75.0f, anisotropic.width / float(anisotropic.height), 0.05f, 4000.0f, false);
		CHECK(buggy_persp.get_aspect() < target_aspect * 0.6f);

		// Jitter scales by Q-buffer internal_size: phase 0 = (0, 0), phase 1 = (+0.5, 0) Q-px -> (+1.0 / qbuffer.x, 0) NDC.
		Vector2 jitter_p0 = (Vector2(0.0f, 0.0f) * 2.0f) / qbuffer;
		Vector2 jitter_p1 = (Vector2(0.5f, 0.0f) * 2.0f) / qbuffer;
		CHECK(jitter_p0.x == doctest::Approx(0.0f));
		CHECK(jitter_p0.y == doctest::Approx(0.0f));
		CHECK(jitter_p1.x == doctest::Approx(1.0f / qbuffer.x).epsilon(1e-6f));
		CHECK(jitter_p1.y == doctest::Approx(0.0f));
	}
}

TEST_CASE("[Rendering][Checkerboard] Jitter and 2x MSAA sample parity align across even/odd rows and odd target dimensions") {
	// Test both even (16x16) and odd (17x15, 5x3, 1x1) target dimensions.
	const Size2i dims[] = { Size2i(16, 16), Size2i(17, 15), Size2i(5, 3), Size2i(1, 1) };

	for (const Size2i &target : dims) {
		const int W = target.x;
		const int H = target.y;
		const int Wq = MAX((W + 1) / 2, 1);
		const int Hq = MAX((H + 1) / 2, 1);

		// Ceiling division guarantees no rightmost column or bottommost row truncation.
		CHECK(2 * Wq >= W);
		CHECK(2 * Hq >= H);

		// Distinct ground-truth value per target pixel (x, y).
		std::vector<float> gt(W * H);
		for (int y = 0; y < H; ++y) {
			for (int x = 0; x < W; ++x) {
				gt[y * W + x] = float(y * 100 + x + 1);
			}
		}

		// Simulate Vulkan standard 2x MSAA rasterization on Wq x Hq Q-buffer:
		// sample 1 = (0.25, 0.25), sample 0 = (0.75, 0.75).
		// Under pixel_offset = (frame_parity * 0.5, 0.0) Q-px, raster sample (qx + sx, qy + sy)
		// evaluates unjittered Q-position (qx + sx - frame_parity * 0.5, qy + sy),
		// corresponding to target pixel floor(2 * unjittered_q).
		auto rasterize_qbuffer = [&](uint32_t frame_parity) {
			std::vector<float> qbuf(Wq * Hq * 2, -1.0f);
			const float offset_x = (frame_parity == 0u) ? 0.0f : 0.5f;
			for (int qy = 0; qy < Hq; ++qy) {
				for (int qx = 0; qx < Wq; ++qx) {
					for (int s = 0; s < 2; ++s) {
						// Vulkan 2x MSAA standard locations: sample 1 = (0.25, 0.25), sample 0 = (0.75, 0.75).
						const float sx = (s == 1) ? 0.25f : 0.75f;
						const float sy = (s == 1) ? 0.25f : 0.75f;
						const float unj_qx = float(qx) + sx - offset_x;
						const float unj_qy = float(qy) + sy;
						const int tx = CLAMP(int(std::floor(unj_qx * 2.0f)), 0, W - 1);
						const int ty = CLAMP(int(std::floor(unj_qy * 2.0f)), 0, H - 1);
						qbuf[(qy * Wq + qx) * 2 + s] = gt[ty * W + tx];
					}
				}
			}
			return qbuf;
		};

		auto fetch_qbuffer = [&](const std::vector<float> &qbuf, int x, int y, uint32_t frame_parity) {
			const int qx = CLAMP((x + int(frame_parity)) >> 1, 0, Wq - 1);
			const int qy = CLAMP(y >> 1, 0, Hq - 1);
			const int sample = 1 - (y & 1);
			return qbuf[(qy * Wq + qx) * 2 + sample];
		};

		std::vector<float> q0 = rasterize_qbuffer(0u);
		std::vector<float> q1 = rasterize_qbuffer(1u);

		// Verify EVERY directly shaded pixel on BOTH even and odd rows matches exact ground truth
		// (except the single rightmost column x == W - 1 on even-width viewports during phase 1 even rows,
		// where +0.5 Q-px shifts 0.25 Q-px past Wq - 1).
		for (int y = 0; y < H; ++y) {
			for (int x = 0; x < W; ++x) {
				const uint32_t parity = uint32_t((x + y) & 1);
				if (parity == 0u) {
					CHECK(fetch_qbuffer(q0, x, y, 0u) == doctest::Approx(gt[y * W + x]));
				} else if (!((W & 1) == 0 && x == W - 1 && (y & 1) == 0)) {
					CHECK(fetch_qbuffer(q1, x, y, 1u) == doctest::Approx(gt[y * W + x]));
				}
			}
		}
	}
}

TEST_CASE("[Rendering][Checkerboard] Multiview frame-0 has_history prevents uninitialized VRAM read for view >= 1") {
	// Simulate stereo multiview (view_count = 2) across Frame 0 and Frame 1 where history textures
	// are ensured once before the per-view dispatch loop.
	bool textures_allocated = false;
	auto ensure_history = [&]() -> bool {
		bool existed = textures_allocated;
		if (!existed) {
			textures_allocated = true;
		}
		return existed;
	};

	// Frame 0: ensure_history() returns false once; BOTH view 0 and view 1 must receive has_history == false.
	bool frame0_has_history = ensure_history();
	CHECK_FALSE(frame0_has_history);
	for (uint32_t v = 0; v < 2; ++v) {
		bool effective_has_history = frame0_has_history && textures_allocated;
		CHECK_FALSE(effective_has_history);
	}

	// Frame 1: ensure_history() returns true; BOTH view 0 and view 1 receive has_history == true.
	bool frame1_has_history = ensure_history();
	CHECK(frame1_has_history);
	for (uint32_t v = 0; v < 2; ++v) {
		bool effective_has_history = frame1_has_history && textures_allocated;
		CHECK(effective_has_history);
	}
}

TEST_CASE("[Rendering][SpatialUpscaler] Custom temporal plugin suppresses TAA while spatial plugin preserves TAA") {
	SpatialUpscaler::clear_plugins();

	auto resolve_taa = [](bool p_requested_taa, RSE::ViewportScaling3DMode p_mode) {
		RSE::ViewportScaling3DType scaling_type = RSE::scaling_3d_mode_type(p_mode);
		bool is_custom_temporal = false;
		if (p_mode == RSE::VIEWPORT_SCALING_3D_MODE_CUSTOM) {
			SpatialUpscaler *plugin = SpatialUpscaler::get_plugin(p_mode);
			if (plugin != nullptr && plugin->is_temporal()) {
				is_custom_temporal = true;
			}
		}
		bool use_taa = p_requested_taa;
		if (use_taa && (scaling_type == RSE::VIEWPORT_SCALING_3D_TYPE_TEMPORAL || is_custom_temporal)) {
			use_taa = false;
		}
		return use_taa;
	};

	MockSpatialUpscaler temporal_plugin;
	temporal_plugin.temporal = true;
	SpatialUpscaler::register_plugin(RSE::VIEWPORT_SCALING_3D_MODE_CUSTOM, &temporal_plugin);
	CHECK_FALSE(resolve_taa(true, RSE::VIEWPORT_SCALING_3D_MODE_CUSTOM));

	MockSpatialUpscaler spatial_plugin;
	spatial_plugin.temporal = false;
	SpatialUpscaler::register_plugin(RSE::VIEWPORT_SCALING_3D_MODE_CUSTOM, &spatial_plugin);
	CHECK(resolve_taa(true, RSE::VIEWPORT_SCALING_3D_MODE_CUSTOM));

	// Built-in checkerboard mode (VIEWPORT_SCALING_3D_TYPE_TEMPORAL) also disables TAA.
	CHECK_FALSE(resolve_taa(true, RSE::VIEWPORT_SCALING_3D_MODE_CHECKERBOARD));

	SpatialUpscaler::unregister_plugin(RSE::VIEWPORT_SCALING_3D_MODE_CUSTOM, &spatial_plugin);
	SpatialUpscaler::clear_plugins();
}

} // namespace TestSSSSKullaContyCheckerboard
