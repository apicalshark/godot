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
#include "servers/rendering/shader_types.h"

namespace TestSpecularAA {

// Matches Forward+ and Mobile shader NDF variance filtering in squared linear GGX roughness space
// with unit-disk orthographic projection of normal derivatives.
static float filter_ndf_roughness(float p_roughness, const Vector3 &p_normal, const Vector3 &p_dndu, const Vector3 &p_dndv, float p_amount, float p_limit, bool p_less_conservative) {
	Vector3 dndu = p_dndu - p_normal * p_dndu.dot(p_normal);
	Vector3 dndv = p_dndv - p_normal * p_dndv.dot(p_normal);
	float factor = p_less_conservative ? 1.0f : 2.0f;
	float variance = p_amount * (dndu.dot(dndu) + dndv.dot(dndv));
	float kernel_roughness2 = MIN(factor * variance, p_limit);
	if (kernel_roughness2 > 0.0f) {
		float alpha_lin = p_roughness * p_roughness;
		float filtered_alpha2 = MIN(1.0f, alpha_lin * alpha_lin + kernel_roughness2);
		return Math::sqrt(Math::sqrt(filtered_alpha2));
	}
	return p_roughness;
}

static float filter_clearcoat_roughness(float p_cc_roughness, const Vector3 &p_geo_normal, const Vector3 &p_dndu, const Vector3 &p_dndv, float p_amount, float p_limit, bool p_less_conservative) {
	Vector3 dndu = p_dndu - p_geo_normal * p_dndu.dot(p_geo_normal);
	Vector3 dndv = p_dndv - p_geo_normal * p_dndv.dot(p_geo_normal);
	float factor = p_less_conservative ? 1.0f : 2.0f;
	float variance = p_amount * (dndu.dot(dndu) + dndv.dot(dndv));
	float kernel_roughness2 = MIN(factor * variance, p_limit);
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
	const Vector3 flat_n(0.0f, 1.0f, 0.0f);
	const Vector3 zero_dn(0.0f, 0.0f, 0.0f);

	for (float base_r : { 0.0f, 0.05f, 0.1f, 0.25f, 0.5f, 1.0f }) {
		float r_eq4 = filter_ndf_roughness(base_r, flat_n, zero_dn, zero_dn, 0.25f, 0.18f, false);
		float r_eq5 = filter_ndf_roughness(base_r, flat_n, zero_dn, zero_dn, 0.25f, 0.18f, true);
		CHECK_MESSAGE(r_eq4 == base_r, "Flat plane must have exact zero roughness inflation in Eq. 4 mode.");
		CHECK_MESSAGE(r_eq5 == base_r, "Flat plane must have exact zero roughness inflation in Eq. 5 mode.");
	}
}

TEST_CASE("[SpecularAA] Unit-disk projection bounds grazing variance and Eq. 4 vs Eq. 5") {
	// Low-roughness surface (alpha = 0.01 -> perceptual roughness = 0.1) with steep curvature.
	const float base_r = 0.1f;
	const Vector3 n = Vector3(0.0f, 0.0f, 1.0f);
	// Large finite difference between grazing/steep neighboring normals (angle ~ 85 deg).
	const Vector3 n_neighbor = Vector3(Math::sin(1.48f), 0.0f, Math::cos(1.48f)).normalized();
	const Vector3 dn = n_neighbor - n;

	// Unit-disk orthographic projection removes radial component along n, keeping ||dn_disk||^2 <= 1.0.
	const Vector3 dn_disk = dn - n * dn.dot(n);
	CHECK(dn_disk.length_squared() <= 1.0f + 1e-5f);
	CHECK(dn_disk.length_squared() < dn.length_squared());

	// Filter in Eq. 4 (2*sigma^2) vs Eq. 5 (1*sigma^2) using unclamped small variance.
	const Vector3 small_dn(0.2f, 0.0f, 0.0f);
	float r_eq4 = filter_ndf_roughness(base_r, n, small_dn, Vector3(), 0.25f, 0.18f, false);
	float r_eq5 = filter_ndf_roughness(base_r, n, small_dn, Vector3(), 0.25f, 0.18f, true);
	CHECK(r_eq5 > base_r);
	CHECK(r_eq4 > r_eq5);

	// Verify exact squared linear GGX space (alpha^2) addition.
	float alpha_base = base_r * base_r;
	float expected_alpha2_eq5 = alpha_base * alpha_base + 0.25f * 0.04f;
	float expected_alpha2_eq4 = alpha_base * alpha_base + 2.0f * 0.25f * 0.04f;
	CHECK(Math::is_equal_approx(r_eq5, Math::sqrt(Math::sqrt(expected_alpha2_eq5)), 1e-5f));
	CHECK(Math::is_equal_approx(r_eq4, Math::sqrt(Math::sqrt(expected_alpha2_eq4)), 1e-5f));
}

TEST_CASE("[SpecularAA] Clearcoat filters from vertex normal independently of normal map") {
	const Vector3 flat_vertex_n(0.0f, 1.0f, 0.0f);
	const Vector3 zero_dn(0.0f, 0.0f, 0.0f);
	const Vector3 bumpy_dn(0.4f, 0.0f, 0.3f);

	// Flat geometry with bumpy normal map: base roughness increases, clearcoat_roughness stays exact.
	float base_filtered = filter_ndf_roughness(0.15f, flat_vertex_n, bumpy_dn, zero_dn, 0.25f, 0.18f, false);
	float cc_flat = filter_clearcoat_roughness(0.1f, flat_vertex_n, zero_dn, zero_dn, 0.25f, 0.18f, false);
	CHECK(base_filtered > 0.15f);
	CHECK(cc_flat == 0.1f);

	// Curved geometry: clearcoat_roughness increases monotonically and stays in [0, 1].
	float cc_curved = filter_clearcoat_roughness(0.1f, flat_vertex_n, Vector3(0.08f, 0.0f, 0.0f), zero_dn, 0.25f, 0.18f, false);
	CHECK(cc_curved > 0.1f);
	CHECK(cc_curved <= 1.0f);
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
		float r_filtered = filter_ndf_roughness(base_roughness, n, dndu, dndv, 0.25f, 0.18f, false);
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

TEST_CASE("[SpecularAA] Shader types, ProjectSettings, and BaseMaterial3D controls") {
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

	// Verify ProjectSettings registration.
	ProjectSettings *ps = ProjectSettings::get_singleton();
	REQUIRE(ps != nullptr);
	CHECK(ps->has_setting("rendering/anti_aliasing/screen_space_roughness_limiter/mode"));
	CHECK(int(ps->get_setting("rendering/anti_aliasing/screen_space_roughness_limiter/mode")) == 0);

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
