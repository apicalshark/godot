/**************************************************************************/
/*  test_specular_aa.cpp                                                  */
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

TEST_FORCE_LINK(test_specular_aa)

#include "core/config/project_settings.h"
#include "core/math/vector3.h"
#include "scene/resources/material.h"
#include "servers/rendering/shader_compiler.h"
#include "servers/rendering/shader_types.h"

namespace TestSpecularAA {

// Reference math matching Forward+ and Mobile shader isotropic normal-derivative NDF filtering
// in squared linear GGX roughness space (alpha^2).
static float filter_ndf_roughness(float p_roughness, const Vector3 &p_dndu, const Vector3 &p_dndv, float p_amount, float p_limit, bool p_less_conservative) {
	float factor = p_less_conservative ? 1.0f : 2.0f;
	float variance = p_amount * (p_dndu.dot(p_dndu) + p_dndv.dot(p_dndv));
	float kernel_roughness2 = MIN(factor * variance, p_limit);
	if (kernel_roughness2 > 0.0f) {
		float alpha_lin = p_roughness * p_roughness;
		float filtered_alpha2 = MIN(1.0f, alpha_lin * alpha_lin + kernel_roughness2);
		return Math::sqrt(Math::sqrt(filtered_alpha2));
	}
	return p_roughness;
}

static float filter_clearcoat_roughness(float p_cc_roughness, const Vector3 &p_dndu, const Vector3 &p_dndv, float p_amount, float p_limit, bool p_less_conservative) {
	float factor = p_less_conservative ? 1.0f : 2.0f;
	float variance = p_amount * (p_dndu.dot(p_dndu) + p_dndv.dot(p_dndv));
	float cc_limit = p_limit * 0.01f;
	float kernel_roughness2 = MIN(factor * variance, cc_limit);
	if (kernel_roughness2 > 0.0f) {
		float cc_alpha = Math::lerp(0.001f, 0.1f, p_cc_roughness);
		float cc_filtered_alpha = Math::sqrt(MIN(0.01f, cc_alpha * cc_alpha + kernel_roughness2));
		return CLAMP((cc_filtered_alpha - 0.001f) / 0.099f, 0.0f, 1.0f);
	}
	return p_cc_roughness;
}

static float eval_d_ggx(float p_ndoth, float p_roughness) {
	float r = CLAMP(p_roughness, 0.045f, 1.0f);
	float alpha = r * r;
	float a = p_ndoth * alpha;
	float k = alpha / (1.0f - p_ndoth * p_ndoth + a * a);
	return k * k * (1.0f / float(Math::PI));
}

TEST_CASE("[SpecularAA] Flat plane grazing invariance") {
	// Flat plane has zero screen-space normal derivatives regardless of view/grazing angle.
	const Vector3 zero_dn(0.0f, 0.0f, 0.0f);

	for (float base_r : { 0.0f, 0.05f, 0.1f, 0.25f, 0.5f, 1.0f }) {
		float r_eq4 = filter_ndf_roughness(base_r, zero_dn, zero_dn, 0.25f, 0.18f, false);
		float r_eq5 = filter_ndf_roughness(base_r, zero_dn, zero_dn, 0.25f, 0.18f, true);
		CHECK_MESSAGE(r_eq4 == base_r, "Flat plane must have exact zero roughness inflation in Eq. 4 mode.");
		CHECK_MESSAGE(r_eq5 == base_r, "Flat plane must have exact zero roughness inflation in Eq. 5 mode.");
	}
}

TEST_CASE("[SpecularAA] Monotonic variance beyond 90 degrees and Eq. 4 vs Eq. 5") {
	const float base_r = 0.1f;
	const Vector3 n(0.0f, 0.0f, 1.0f);

	// Direct unit-sphere normal differences remain monotonic for theta > 90 deg (no tangent-plane collapse).
	const Vector3 n_90 = Vector3(1.0f, 0.0f, 0.0f);
	const Vector3 n_150 = Vector3(Math::sin(2.618f), 0.0f, Math::cos(2.618f)).normalized();
	const Vector3 n_180 = Vector3(0.0f, 0.0f, -1.0f);
	const float d90_sq = (n_90 - n).length_squared();
	const float d150_sq = (n_150 - n).length_squared();
	const float d180_sq = (n_180 - n).length_squared();
	CHECK(d150_sq > d90_sq);
	CHECK(d180_sq > d150_sq);
	CHECK(Math::is_equal_approx(d180_sq, 4.0f, 1e-5f));

	// Filter in Eq. 4 (2*sigma^2) vs Eq. 5 (1*sigma^2) using unclamped small variance.
	const Vector3 small_dn(0.2f, 0.0f, 0.0f);
	float r_eq4 = filter_ndf_roughness(base_r, small_dn, Vector3(), 0.25f, 0.18f, false);
	float r_eq5 = filter_ndf_roughness(base_r, small_dn, Vector3(), 0.25f, 0.18f, true);
	CHECK(r_eq5 > base_r);
	CHECK(r_eq4 > r_eq5);

	// Verify exact squared linear GGX space (alpha^2) addition.
	float alpha_base = base_r * base_r;
	float expected_alpha2_eq5 = alpha_base * alpha_base + 0.25f * 0.04f;
	float expected_alpha2_eq4 = alpha_base * alpha_base + 2.0f * 0.25f * 0.04f;
	CHECK(Math::is_equal_approx(r_eq5, Math::sqrt(Math::sqrt(expected_alpha2_eq5)), 1e-5f));
	CHECK(Math::is_equal_approx(r_eq4, Math::sqrt(Math::sqrt(expected_alpha2_eq4)), 1e-5f));
}

TEST_CASE("[SpecularAA] Clearcoat filters from vertex normal without premature saturation") {
	const Vector3 zero_dn(0.0f, 0.0f, 0.0f);
	const Vector3 bumpy_dn(0.4f, 0.0f, 0.3f);

	// Flat geometry with bumpy normal map: base roughness increases, clearcoat_roughness stays exact.
	float base_filtered = filter_ndf_roughness(0.15f, bumpy_dn, zero_dn, 0.25f, 0.18f, false);
	float cc_flat = filter_clearcoat_roughness(0.1f, zero_dn, zero_dn, 0.25f, 0.18f, false);
	CHECK(base_filtered > 0.15f);
	CHECK(cc_flat == 0.1f);

	// Gentle curvature (~1.7 deg normal delta -> ||dn||^2 = 0.0009): stays strictly below the
	// scaled cc_limit = saa_limit * 0.01 (0.0018), exercising an unsaturated midpoint (~0.204).
	const Vector3 gentle_dn(0.03f, 0.0f, 0.0f);
	float cc_gentle = filter_clearcoat_roughness(0.0f, gentle_dn, zero_dn, 0.25f, 0.18f, false);
	CHECK(cc_gentle > 0.1f);
	CHECK(cc_gentle < 0.35f);

	// Moderate curvature (~8 deg normal delta -> ||dn||^2 ~ 0.02): hits the scaled cc_limit
	// cap (~0.418) instead of pinning clearcoat_roughness to 1.0 under default saa_limit = 0.18.
	const Vector3 moderate_dn(0.14f, 0.0f, 0.0f);
	float cc_moderate = filter_clearcoat_roughness(0.0f, moderate_dn, zero_dn, 0.25f, 0.18f, false);
	CHECK(cc_moderate > cc_gentle);
	CHECK(cc_moderate < 0.5f);
}

TEST_CASE("[SpecularAA] Reduced temporal pixel variance on high-frequency normal-mapped mesh in motion") {
	// Simulate a glossy high-frequency normal-mapped surface translating across sub-pixel phases
	// so the surface normal sweeps across the specular half-vector peak.
	const Vector3 view_dir = Vector3(0.15f, 0.0f, 0.9887f).normalized();
	const Vector3 light_dir = Vector3(0.15f, 0.0f, 0.9887f).normalized();
	const Vector3 half_vec = (view_dir + light_dir).normalized();
	const float base_roughness = 0.08f;

	auto sample_normal = [](float u) -> Vector3 {
		float slope = 0.45f * Math::sin(u * float(Math::TAU));
		return Vector3(slope, 0.0f, 1.0f).normalized();
	};

	const int frames = 256;
	const float du = 0.35f; // High-frequency footprint per pixel.
	double sum_unfiltered = 0.0, sum_sq_unfiltered = 0.0;
	double sum_filtered = 0.0, sum_sq_filtered = 0.0;

	for (int f = 0; f < frames; f++) {
		float u = float(f) / float(frames);
		Vector3 n = sample_normal(u);
		Vector3 dndu = sample_normal(u + du) - n;
		Vector3 dndv(0.0f, 0.0f, 0.0f);

		float ndoth = MAX(0.0f, n.dot(half_vec));
		float d_unfiltered = eval_d_ggx(ndoth, base_roughness);
		float r_filtered = filter_ndf_roughness(base_roughness, dndu, dndv, 0.25f, 0.18f, false);
		float d_filtered = eval_d_ggx(ndoth, r_filtered);

		sum_unfiltered += d_unfiltered;
		sum_sq_unfiltered += double(d_unfiltered) * double(d_unfiltered);
		sum_filtered += d_filtered;
		sum_sq_filtered += double(d_filtered) * double(d_filtered);
	}

	double mean_u = sum_unfiltered / frames;
	double var_u = sum_sq_unfiltered / frames - mean_u * mean_u;
	double mean_f = sum_filtered / frames;
	double var_f = sum_sq_filtered / frames - mean_f * mean_f;

	CHECK_MESSAGE(var_f < var_u * 0.25, "Screen-space NDF filtering must substantially reduce temporal specular variance on moving high-frequency normal maps.");
}

TEST_CASE("[SpecularAA] Shader types, ShaderCompiler, ProjectSettings, and BaseMaterial3D controls") {
	// Verify spatial shader built-ins and render mode.
	ShaderTypes *st = ShaderTypes::get_singleton();
	REQUIRE(st != nullptr);
	const HashMap<StringName, ShaderLanguage::FunctionInfo> &funcs = st->get_functions(RSE::SHADER_SPATIAL);
	REQUIRE(funcs.has("fragment"));
	CHECK(funcs["fragment"].built_ins.has("SPECULAR_AA_VARIANCE"));
	CHECK(funcs["fragment"].built_ins.has("SPECULAR_AA_THRESHOLD"));

	bool found_mode = false;
	for (const ShaderLanguage::ModeInfo &mi : st->get_modes(RSE::SHADER_SPATIAL)) {
		if (mi.name == "specular_aa_disabled") {
			found_mode = true;
			break;
		}
	}
	CHECK(found_mode);

	// Verify ShaderCompiler compiles spatial shaders using the new render mode and built-ins.
	{
		ShaderCompiler::DefaultIdentifierActions default_actions;
		default_actions.render_mode_defines["specular_aa_disabled"] = "#define SPECULAR_AA_DISABLED\n";
		default_actions.renames["SPECULAR_AA_VARIANCE"] = "specular_aa_variance";
		default_actions.renames["SPECULAR_AA_THRESHOLD"] = "specular_aa_threshold";
		default_actions.usage_defines["SPECULAR_AA_VARIANCE"] = "#define SPECULAR_AA_VARIANCE_USED\n";
		default_actions.usage_defines["SPECULAR_AA_THRESHOLD"] = "#define SPECULAR_AA_THRESHOLD_USED\n";

		ShaderCompiler compiler;
		compiler.initialize(default_actions);

		ShaderCompiler::IdentifierActions actions;
		ShaderCompiler::GeneratedCode gen_code;
		const String shader_override =
				"shader_type spatial;\n"
				"void fragment() {\n"
				"	SPECULAR_AA_VARIANCE = 0.5;\n"
				"	SPECULAR_AA_THRESHOLD = 0.12;\n"
				"}\n";
		CHECK(compiler.compile(RSE::SHADER_SPATIAL, shader_override, &actions, "", gen_code) == OK);
		CHECK(gen_code.defines.has("#define SPECULAR_AA_VARIANCE_USED\n"));
		CHECK(gen_code.defines.has("#define SPECULAR_AA_THRESHOLD_USED\n"));

		ShaderCompiler::GeneratedCode gen_disabled;
		const String shader_disabled =
				"shader_type spatial;\n"
				"render_mode specular_aa_disabled;\n"
				"void fragment() {\n"
				"	ROUGHNESS = 0.2;\n"
				"}\n";
		CHECK(compiler.compile(RSE::SHADER_SPATIAL, shader_disabled, &actions, "", gen_disabled) == OK);
		CHECK(gen_disabled.defines.has("#define SPECULAR_AA_DISABLED\n"));
	}

	// Verify ProjectSettings registration.
	ProjectSettings *ps = ProjectSettings::get_singleton();
	REQUIRE(ps != nullptr);
	CHECK(ps->has_setting("rendering/anti_aliasing/screen_space_roughness_limiter/mode"));
	CHECK(int(ps->get_setting("rendering/anti_aliasing/screen_space_roughness_limiter/mode")) == 0);

	// Verify BaseMaterial3D::Flags enum compatibility (existing enum values must not shift).
	CHECK(int(BaseMaterial3D::FLAG_USE_Z_CLIP_SCALE) == 23);
	CHECK(int(BaseMaterial3D::FLAG_USE_FOV_OVERRIDE) == 24);
	CHECK(int(BaseMaterial3D::FLAG_DISABLE_SPECULAR_AA) == 25);
	CHECK(int(BaseMaterial3D::FLAG_OVERRIDE_SPECULAR_AA) == 26);

	// Verify BaseMaterial3D per-material controls.
	Ref<StandardMaterial3D> mat = memnew(StandardMaterial3D);
	CHECK_FALSE(mat->get_flag(BaseMaterial3D::FLAG_DISABLE_SPECULAR_AA));
	CHECK_FALSE(mat->get_flag(BaseMaterial3D::FLAG_OVERRIDE_SPECULAR_AA));
	CHECK(Math::is_equal_approx(mat->get_specular_aa_variance(), 0.25f));
	CHECK(Math::is_equal_approx(mat->get_specular_aa_threshold(), 0.18f));

	mat->set_flag(BaseMaterial3D::FLAG_OVERRIDE_SPECULAR_AA, true);
	mat->set_specular_aa_variance(0.5f);
	mat->set_specular_aa_threshold(0.12f);
	CHECK(mat->get_flag(BaseMaterial3D::FLAG_OVERRIDE_SPECULAR_AA));
	CHECK(Math::is_equal_approx(mat->get_specular_aa_variance(), 0.5f));
	CHECK(Math::is_equal_approx(mat->get_specular_aa_threshold(), 0.12f));

	mat->set_flag(BaseMaterial3D::FLAG_DISABLE_SPECULAR_AA, true);
	CHECK(mat->get_flag(BaseMaterial3D::FLAG_DISABLE_SPECULAR_AA));
}

} // namespace TestSpecularAA
