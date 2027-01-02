/**************************************************************************/
/*  test_cluster_builder.cpp                                              */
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

TEST_FORCE_LINK(test_cluster_builder)

#include "core/io/file_access.h"
#include "core/math/math_funcs.h"
#include "core/math/vector3.h"

#include "modules/modules_enabled.gen.h"
#ifdef MODULE_GLSLANG_ENABLED
#include "modules/glslang/shader_compile.h"
#endif
#include "servers/rendering/renderer_rd/cluster_builder_rd.h"

namespace TestClusterBuilder {

TEST_CASE("[ClusterBuilder] Exponential and orthographic depth slicing") {
	float z_scale = 0.0f;
	float z_offset = 0.0f;
	bool use_exp = false;

	// Perspective exponential slicing.
	const float z_near = 0.05f;
	const float z_far = 1000.0f;
	ClusterBuilderRD::compute_slice_params(z_near, z_far, false, z_scale, z_offset, use_exp);
	CHECK(use_exp);
	CHECK(z_scale > 0.0f);

	// Values closer than near clamp to slice 0; values at/beyond far clamp to slice 31.
	CHECK(ClusterBuilderRD::compute_z_slice(0.0f, z_scale, z_offset, true) == 0u);
	CHECK(ClusterBuilderRD::compute_z_slice(z_near * 0.5f, z_scale, z_offset, true) == 0u);
	CHECK(ClusterBuilderRD::compute_z_slice(z_far, z_scale, z_offset, true) == 31u);
	CHECK(ClusterBuilderRD::compute_z_slice(z_far * 2.0f, z_scale, z_offset, true) == 31u);

	// Slice boundaries must be strictly increasing and round-trip cleanly.
	float prev_d = 0.0f;
	for (uint32_t s = 0; s < ClusterBuilderRD::CLUSTER_Z_SLICES; s++) {
		float d0 = ClusterBuilderRD::compute_depth_from_slice(s, z_scale, z_offset, z_far, true);
		float d1 = ClusterBuilderRD::compute_depth_from_slice(s + 1, z_scale, z_offset, z_far, true);
		CHECK(d1 > d0);
		if (s > 0) {
			CHECK(d0 >= prev_d);
		}
		float mid = 0.5f * (d0 + d1);
		if (s == 0) {
			mid = MAX(mid, z_near * 1.01f);
		}
		uint32_t mapped = ClusterBuilderRD::compute_z_slice(mid, z_scale, z_offset, true);
		CHECK(mapped == s);
		prev_d = d1;
	}

	// Orthographic linear slicing.
	ClusterBuilderRD::compute_slice_params(0.05f, 200.0f, true, z_scale, z_offset, use_exp);
	CHECK_FALSE(use_exp);
	CHECK(ClusterBuilderRD::compute_z_slice(0.0f, z_scale, z_offset, false) == 0u);
	CHECK(ClusterBuilderRD::compute_z_slice(100.0f, z_scale, z_offset, false) == 16u);
	CHECK(ClusterBuilderRD::compute_z_slice(200.0f, z_scale, z_offset, false) == 31u);
}

TEST_CASE("[ClusterBuilder] 54-bin normal quantization and conservative normal-cone culling") {
	// Verify all 54 bins are reachable across the unit sphere.
	uint64_t seen_mask = 0;
	for (int face = 0; face < 6; face++) {
		for (int iv = 0; iv < 3; iv++) {
			for (int iu = 0; iu < 3; iu++) {
				float u = -1.0f + (float(iu) + 0.5f) * (2.0f / 3.0f);
				float v = -1.0f + (float(iv) + 0.5f) * (2.0f / 3.0f);
				Vector3 n;
				if (face == 0) {
					n = Vector3(1.0f, u, v);
				} else if (face == 1) {
					n = Vector3(-1.0f, u, v);
				} else if (face == 2) {
					n = Vector3(u, 1.0f, v);
				} else if (face == 3) {
					n = Vector3(u, -1.0f, v);
				} else if (face == 4) {
					n = Vector3(u, v, 1.0f);
				} else {
					n = Vector3(u, v, -1.0f);
				}
				n.normalize();
				uint32_t bin = ClusterBuilderRD::quantize_normal_54(n);
				CHECK(bin < ClusterBuilderRD::NORMAL_CONE_BINS);
				seen_mask |= (uint64_t(1) << bin);
			}
		}
	}
	CHECK(seen_mask == ((uint64_t(1) << 54) - 1));

	// Single-bin normal cone facing +Z (camera-facing wall).
	uint32_t front_bin = ClusterBuilderRD::quantize_normal_54(Vector3(0.0f, 0.0f, 1.0f));
	uint32_t lo = (front_bin < 32) ? (1u << front_bin) : 0u;
	uint32_t hi = (front_bin >= 32) ? (1u << (front_bin - 32)) : 0u;
	Vector3 cone_axis;
	float cone_sin = 1.0f;
	ClusterBuilderRD::build_normal_cone_54(lo, hi, cone_axis, cone_sin);
	CHECK(cone_axis.dot(Vector3(0.0f, 0.0f, 1.0f)) > 0.99f);
	CHECK(cone_sin < 0.7f);

	const Vector3 aabb_min(-1.0f, -1.0f, -10.5f);
	const Vector3 aabb_max(1.0f, 1.0f, -9.5f);

	// Light well behind the wall (-Z side) must be rejected.
	CHECK(ClusterBuilderRD::test_light_behind_normal_cone(Vector3(0.0f, 0.0f, -15.0f), 0.0f, 0.0f, aabb_min, aabb_max, cone_axis, cone_sin));

	// Light in front of the wall (+Z side) must NOT be rejected.
	CHECK_FALSE(ClusterBuilderRD::test_light_behind_normal_cone(Vector3(0.0f, 0.0f, -5.0f), 0.0f, 0.0f, aabb_min, aabb_max, cone_axis, cone_sin));

	// Light at grazing angle (just behind the plane but within cone half-angle) must NOT be rejected.
	CHECK_FALSE(ClusterBuilderRD::test_light_behind_normal_cone(Vector3(10.0f, 0.0f, -10.6f), 0.0f, 0.0f, aabb_min, aabb_max, cone_axis, cone_sin));

	// Opposing normals (+Z and -Z) in the same cluster must disable normal-cone culling conservatively.
	uint32_t back_bin = ClusterBuilderRD::quantize_normal_54(Vector3(0.0f, 0.0f, -1.0f));
	uint32_t opp_lo = lo | ((back_bin < 32) ? (1u << back_bin) : 0u);
	uint32_t opp_hi = hi | ((back_bin >= 32) ? (1u << (back_bin - 32)) : 0u);
	ClusterBuilderRD::build_normal_cone_54(opp_lo, opp_hi, cone_axis, cone_sin);
	CHECK(cone_sin >= 0.999f);
	CHECK_FALSE(ClusterBuilderRD::test_light_behind_normal_cone(Vector3(0.0f, 0.0f, -15.0f), 0.0f, 0.0f, aabb_min, aabb_max, cone_axis, cone_sin));

	// Wide/close area light counterexample: cluster at (0, 0, -10) with cone axis +Z and sin(half_angle) = 0.5 (30 deg);
	// area light centered at (0, 0, -11) with ext.x = 10 parallel to the wall (proj_bias = 0, dist_bias = 10).
	// Corner q = (10, 0, -11) illuminates valid cone normal (0.5, 0, 0.866) with dot(n, q - p) > 0, so it MUST NOT be culled.
	const Vector3 wall_pt(0.0f, 0.0f, -10.0f);
	CHECK_FALSE(ClusterBuilderRD::test_light_behind_normal_cone(Vector3(0.0f, 0.0f, -11.0f), 0.0f, 10.0f, wall_pt, wall_pt, Vector3(0.0f, 0.0f, 1.0f), 0.5f));
	// An area light genuinely far behind the wall (e.g. centered at z = -30, ext = (2, 2, 1), bound_radius = 3) must still be culled.
	CHECK(ClusterBuilderRD::test_light_behind_normal_cone(Vector3(0.0f, 0.0f, -30.0f), 1.0f, 3.0f, wall_pt, wall_pt, Vector3(0.0f, 0.0f, 1.0f), 0.5f));

	// Soft-shadow omni/spot light counterexample: size = 1.0, light_length = 1.0, dot(N, L) = -0.2, tight cone sin_half_angle = 0.0.
	// Shading computes A = 1 - 1/sqrt(1 + (1/1)^2) = 0.2929, NdotL = A + dot(N, L) = +0.0929 > 0 (lit).
	// Passing light_size as proj_bias guarantees it is NOT culled, while a light far behind (z = -15) is still culled.
	{
		const Vector3 soft_light_pos = wall_pt + Vector3(Math::sqrt(1.0f - 0.04f), 0.0f, -0.2f);
		CHECK_FALSE(ClusterBuilderRD::test_light_behind_normal_cone(soft_light_pos, 1.0f, 0.0f, wall_pt, wall_pt, Vector3(0.0f, 0.0f, 1.0f), 0.0f));
		CHECK(ClusterBuilderRD::test_light_behind_normal_cone(Vector3(0.0f, 0.0f, -15.0f), 1.0f, 0.0f, wall_pt, wall_pt, Vector3(0.0f, 0.0f, 1.0f), 0.0f));
	}

	// Seeded deterministic Monte Carlo conservativeness check (10,000 trials) for point, soft-shadow, and rotated area lights (0 false negatives).
	uint32_t rng_state = 0x12345678u;
	auto next_f = [&rng_state]() -> float {
		rng_state = rng_state * 1664525u + 1013904223u;
		return float(rng_state >> 8) * (1.0f / 16777216.0f);
	};
	auto next_range = [&next_f](float p_lo, float p_hi) -> float {
		return p_lo + (p_hi - p_lo) * next_f();
	};

	uint32_t point_culled = 0;
	uint32_t soft_culled = 0;
	uint32_t area_culled = 0;
	for (int trial = 0; trial < 10000; trial++) {
		Vector3 n(next_range(-1.0f, 1.0f), next_range(-1.0f, 1.0f), next_range(-1.0f, 1.0f));
		if (n.length_squared() < 1e-4f) {
			continue;
		}
		n.normalize();
		uint32_t b = ClusterBuilderRD::quantize_normal_54(n);
		uint32_t m_lo = (b < 32) ? (1u << b) : 0u;
		uint32_t m_hi = (b >= 32) ? (1u << (b - 32)) : 0u;
		Vector3 axis;
		float sin_ha = 1.0f;
		ClusterBuilderRD::build_normal_cone_54(m_lo, m_hi, axis, sin_ha);

		Vector3 c_min(next_range(-5.0f, 5.0f), next_range(-5.0f, 5.0f), next_range(-20.0f, -2.0f));
		Vector3 c_max = c_min + Vector3(next_range(0.1f, 2.0f), next_range(0.1f, 2.0f), next_range(0.1f, 2.0f));
		Vector3 p(next_range(c_min.x, c_max.x), next_range(c_min.y, c_max.y), next_range(c_min.z, c_max.z));

		// Point light test.
		Vector3 light_pos = p + Vector3(next_range(-10.0f, 10.0f), next_range(-10.0f, 10.0f), next_range(-10.0f, 10.0f));
		bool culled = ClusterBuilderRD::test_light_behind_normal_cone(light_pos, 0.0f, 0.0f, c_min, c_max, axis, sin_ha);
		if (culled) {
			point_culled++;
			CHECK(n.dot(light_pos - p) <= 1e-4f);
		}

		// Soft-shadow omni/spot light test (size > 0 passed as proj_bias).
		float light_size = next_range(0.05f, 3.0f);
		if (ClusterBuilderRD::test_light_behind_normal_cone(light_pos, light_size, 0.0f, c_min, c_max, axis, sin_ha)) {
			soft_culled++;
			Vector3 rel = light_pos - p;
			float d = rel.length();
			if (d > 1e-5f) {
				float t = light_size / MAX(0.001f, d);
				float a = MAX(1.0f - 1.0f / Math::sqrt(1.0f + t * t), 0.0f);
				CHECK(a + n.dot(rel / d) <= 1e-4f);
			}
		}

		// Rotated area light OBB test (random orthonormal basis).
		Vector3 ax(next_range(-1.0f, 1.0f), next_range(-1.0f, 1.0f), next_range(-1.0f, 1.0f));
		Vector3 tmp(next_range(-1.0f, 1.0f), next_range(-1.0f, 1.0f), next_range(-1.0f, 1.0f));
		if (ax.length_squared() < 1e-4f || tmp.length_squared() < 1e-4f) {
			continue;
		}
		ax.normalize();
		Vector3 az = ax.cross(tmp);
		if (az.length_squared() < 1e-4f) {
			continue;
		}
		az.normalize();
		Vector3 ay = az.cross(ax);

		Vector3 ext(next_range(0.2f, 6.0f), next_range(0.2f, 6.0f), next_range(0.1f, 2.0f));
		float proj_bias = Math::abs(ax.dot(axis)) * ext.x + Math::abs(ay.dot(axis)) * ext.y + Math::abs(az.dot(axis)) * ext.z;
		float dist_bias = ext.length();
		if (ClusterBuilderRD::test_light_behind_normal_cone(light_pos, proj_bias, dist_bias, c_min, c_max, axis, sin_ha)) {
			area_culled++;
			// Every rotated OBB corner q must have dot(n, q - p) <= 0.
			for (int cx = -1; cx <= 1; cx += 2) {
				for (int cy = -1; cy <= 1; cy += 2) {
					for (int cz = -1; cz <= 1; cz += 2) {
						Vector3 q = light_pos + ax * (cx * ext.x) + ay * (cy * ext.y) + az * (cz * ext.z);
						CHECK(n.dot(q - p) <= 1e-4f);
					}
				}
			}
		}
	}
	CHECK(point_culled > 500u);
	CHECK(soft_culled > 200u);
	CHECK(area_culled > 50u);
}

TEST_CASE("[ClusterBuilder] Analytic spotlight spherical-sector cone culling across all apertures") {
	const Vector3 apex(0.0f, 0.0f, -10.0f);
	const Vector3 dir(0.0f, 0.0f, -1.0f);
	const float range = 10.0f;

	// Test narrow (15 deg), medium (45 deg), wide (75 deg > 60 deg threshold), hemispherical (90 deg), and ultra-wide (120 deg).
	for (float deg : { 15.0f, 45.0f, 75.0f, 90.0f, 120.0f }) {
		float rad = Math::deg_to_rad(deg);
		float cos_a = Math::cos(rad);
		float sin_a = Math::sin(rad);

		// AABB directly inside the spotlight cone must always pass.
		CHECK(ClusterBuilderRD::test_spot_cone_aabb(apex, dir, range, cos_a, sin_a, Vector3(-0.5f, -0.5f, -15.5f), Vector3(0.5f, 0.5f, -14.5f)));

		// AABB touching the apex (near-plane / camera-inside-cone case) must always pass.
		CHECK(ClusterBuilderRD::test_spot_cone_aabb(apex, dir, range, cos_a, sin_a, Vector3(-0.5f, -0.5f, -10.2f), Vector3(0.5f, 0.5f, -9.8f)));

		// AABB beyond the light's range must always be rejected.
		CHECK_FALSE(ClusterBuilderRD::test_spot_cone_aabb(apex, dir, range, cos_a, sin_a, Vector3(-0.5f, -0.5f, -22.0f), Vector3(0.5f, 0.5f, -21.0f)));

		// Conservative check: any point inside the spherical sector must be accepted when wrapped in a small AABB.
		for (int i = 0; i < 16; i++) {
			float frac_r = 0.2f + 0.75f * (float(i % 4) / 3.0f);
			float frac_a = 0.95f * (float(i / 4) / 3.0f);
			float a = rad * frac_a;
			Vector3 pt = apex + Vector3(Math::sin(a), 0.0f, -Math::cos(a)) * (range * frac_r);
			CHECK(ClusterBuilderRD::test_spot_cone_aabb(apex, dir, range, cos_a, sin_a, pt - Vector3(0.1f, 0.1f, 0.1f), pt + Vector3(0.1f, 0.1f, 0.1f)));
		}
	}

	// Narrow spotlight (15 deg): AABB inside bounding sphere of radius 10 but far off-axis must be rejected (no sphere flooding).
	{
		float rad = Math::deg_to_rad(15.0f);
		CHECK_FALSE(ClusterBuilderRD::test_spot_cone_aabb(apex, dir, range, Math::cos(rad), Math::sin(rad), Vector3(5.0f, -0.5f, -12.0f), Vector3(6.0f, 0.5f, -11.0f)));
		// Behind apex must be rejected.
		CHECK_FALSE(ClusterBuilderRD::test_spot_cone_aabb(apex, dir, range, Math::cos(rad), Math::sin(rad), Vector3(-0.5f, -0.5f, -6.0f), Vector3(0.5f, 0.5f, -5.0f)));
	}

	// Wide spotlight (75 deg > old 60 deg sphere fallback): AABB behind apex must still be rejected!
	{
		float rad = Math::deg_to_rad(75.0f);
		CHECK_FALSE(ClusterBuilderRD::test_spot_cone_aabb(apex, dir, range, Math::cos(rad), Math::sin(rad), Vector3(-0.5f, -0.5f, -6.0f), Vector3(0.5f, 0.5f, -5.0f)));
	}

	// Ultra-wide spotlight (120 deg): AABB directly behind apex inside the 60 deg dark complement cone must be rejected.
	{
		float rad = Math::deg_to_rad(120.0f);
		CHECK_FALSE(ClusterBuilderRD::test_spot_cone_aabb(apex, dir, range, Math::cos(rad), Math::sin(rad), Vector3(-0.3f, -0.3f, -5.3f), Vector3(0.3f, 0.3f, -4.7f)));
	}
}

TEST_CASE("[ClusterBuilder] Analytic OBB-vs-AABB SAT culling") {
	// 45-degree rotated thin decal box around (0, 0, -10).
	const float s = Math::sqrt(0.5f);
	const Vector3 ax(s, s, 0.0f);
	const Vector3 ay(-s, s, 0.0f);
	const Vector3 az(0.0f, 0.0f, 1.0f);
	const Vector3 ext(4.0f, 0.25f, 0.5f);
	const Vector3 center(0.0f, 0.0f, -10.0f);
	const float bound_r = ext.length();

	// Overlapping AABB at center passes.
	CHECK(ClusterBuilderRD::test_obb_aabb(center, bound_r, ax, ay, az, ext, Vector3(-0.5f, -0.5f, -10.5f), Vector3(0.5f, 0.5f, -9.5f)));

	// AABB inside the OBB's bounding sphere and axis-aligned bounds, but separated along rotated ay axis, is rejected.
	CHECK_FALSE(ClusterBuilderRD::test_obb_aabb(center, bound_r, ax, ay, az, ext, Vector3(-2.0f, 1.5f, -10.2f), Vector3(-1.5f, 2.0f, -9.8f)));
}

TEST_CASE("[ClusterBuilder] Sheared OBB in add_box encloses all 8 corners") {
	const Transform3D view_xform = Transform3D(Basis::from_euler(Vector3(-0.25f, 0.4f, 0.1f)), Vector3(1.5f, -2.0f, 8.0f)).affine_inverse();
	const Vector3 half_size(0.9f, 1.0f, 0.9f);

	const Basis test_bases[] = {
		// Orthogonal rotated + scaled (sanity check).
		Basis::from_euler(Vector3(0.3f, -0.7f, 0.2f)) * Basis::from_scale(Vector3(1.5f, 0.8f, 2.0f)),
		// 2D sheared (non-uniform parent scale + 45-deg rotated child).
		Basis::from_scale(Vector3(2.5f, 1.0f, 0.5f)) * Basis(Vector3(0, 1, 0), Math::PI * 0.25f),
		// Mirrored + 2D sheared (det < 0).
		Basis::from_scale(Vector3(-2.5f, 1.0f, 0.5f)) * Basis(Vector3(0, 1, 0), Math::PI * 0.25f),
		// 3D compound shear (det > 0 and det < 0).
		Basis::from_scale(Vector3(3.0f, 0.5f, 2.0f)) * Basis::from_euler(Vector3(0.5f, 0.7f, 0.9f)),
		Basis::from_scale(Vector3(-3.0f, 0.5f, 2.0f)) * Basis::from_euler(Vector3(0.5f, 0.7f, 0.9f)),
	};

	for (const Basis &b : test_bases) {
		const Transform3D box_world(b, Vector3(-1.0f, 0.5f, -3.0f));
		const Transform3D box_view = view_xform * box_world;

		Vector3 ax, ay, az, extents;
		float bound_radius = 0.0f;
		float box_depth = 0.0f;
		ClusterBuilderRD::compute_box_obb(box_view, half_size, ax, ay, az, extents, bound_radius, box_depth);

		// Frame axes must be orthonormal.
		CHECK(Math::is_equal_approx(ax.length(), 1.0f, 1e-4f));
		CHECK(Math::is_equal_approx(ay.length(), 1.0f, 1e-4f));
		CHECK(Math::is_equal_approx(az.length(), 1.0f, 1e-4f));
		CHECK(Math::abs(ax.dot(ay)) < 1e-4f);
		CHECK(Math::abs(ax.dot(az)) < 1e-4f);
		CHECK(Math::abs(ay.dot(az)) < 1e-4f);

		// Every one of the 8 sheared corners must lie inside the OBB, bounding sphere, Z-bounds, and pass SAT.
		const float center_depth = -box_view.origin.z;
		for (int sx = -1; sx <= 1; sx += 2) {
			for (int sy = -1; sy <= 1; sy += 2) {
				for (int sz = -1; sz <= 1; sz += 2) {
					const Vector3 corner = box_view.xform(Vector3(sx * half_size.x, sy * half_size.y, sz * half_size.z));
					const Vector3 rel = corner - box_view.origin;

					CHECK(Math::abs(ax.dot(rel)) <= extents.x + 1e-4f);
					CHECK(Math::abs(ay.dot(rel)) <= extents.y + 1e-4f);
					CHECK(Math::abs(az.dot(rel)) <= extents.z + 1e-4f);
					CHECK(rel.length() <= bound_radius + 1e-4f);
					CHECK(Math::abs((-corner.z) - center_depth) <= box_depth + 1e-4f);

					// A small cluster AABB centered on the sheared corner must NOT be culled by test_obb_aabb.
					const Vector3 eps(0.02f, 0.02f, 0.02f);
					CHECK(ClusterBuilderRD::test_obb_aabb(box_view.origin, bound_radius, ax, ay, az, extents, corner - eps, corner + eps));
				}
			}
		}
	}
}

TEST_CASE("[ClusterBuilder] Per-cluster decal normal-modification encoding") {
	// Albedo/ORM/emission-only decal keeps non-negative bound radius and does not disable normal cones.
	const float enc_no_normal = ClusterBuilderRD::encode_decal_bound_radius(3.5f, false);
	CHECK_FALSE(ClusterBuilderRD::decal_bound_radius_modifies_normal(enc_no_normal));
	CHECK(Math::is_equal_approx(Math::abs(enc_no_normal), 3.5f));

	// Normal-modifying decal encodes negative sign bit while preserving magnitude for OBB bounding-sphere test.
	const float enc_normal = ClusterBuilderRD::encode_decal_bound_radius(3.5f, true);
	CHECK(ClusterBuilderRD::decal_bound_radius_modifies_normal(enc_normal));
	CHECK(Math::is_equal_approx(Math::abs(enc_normal), 3.5f));

	// Even a degenerate zero-radius normal-modifying decal encodes strictly negative so shader sign check holds.
	const float enc_tiny = ClusterBuilderRD::encode_decal_bound_radius(0.0f, true);
	CHECK(ClusterBuilderRD::decal_bound_radius_modifies_normal(enc_tiny));
	CHECK(enc_tiny < 0.0f);

	// Verify per-cluster decal isolation semantics matching cluster_cull.glsl:
	// Two front-facing clusters (normal = +Z) with a back-facing light at z = -12.0 (behind both clusters at z in [-10, -8]).
	// Cluster A overlaps a normal-modifying decal; Cluster B overlaps an albedo-only decal; Cluster C has no decal.
	const Vector3 cluster_a_min(-2.0f, -1.0f, -10.0f);
	const Vector3 cluster_a_max(0.0f, 1.0f, -8.0f);
	const Vector3 cluster_b_min(2.0f, -1.0f, -10.0f);
	const Vector3 cluster_b_max(4.0f, 1.0f, -8.0f);
	const Vector3 cluster_c_min(6.0f, -1.0f, -10.0f);
	const Vector3 cluster_c_max(8.0f, 1.0f, -8.0f);

	const Vector3 ax(1.0f, 0.0f, 0.0f);
	const Vector3 ay(0.0f, 1.0f, 0.0f);
	const Vector3 az(0.0f, 0.0f, 1.0f);
	const Vector3 decal_ext(0.8f, 0.8f, 0.8f);
	const float decal_r = decal_ext.length();

	const float normal_decal_enc = ClusterBuilderRD::encode_decal_bound_radius(decal_r, true);
	const float albedo_decal_enc = ClusterBuilderRD::encode_decal_bound_radius(decal_r, false);
	const Vector3 normal_decal_center(-1.0f, 0.0f, -9.0f); // Overlaps Cluster A only.
	const Vector3 albedo_decal_center(3.0f, 0.0f, -9.0f); // Overlaps Cluster B only.

	uint32_t bin = ClusterBuilderRD::quantize_normal_54(Vector3(0.0f, 0.0f, 1.0f));
	uint32_t mask_lo = (bin < 32u) ? (1u << bin) : 0u;
	uint32_t mask_hi = (bin >= 32u) ? (1u << (bin - 32u)) : 0u;
	Vector3 cone_axis;
	float base_cone_sin = 1.0f;
	ClusterBuilderRD::build_normal_cone_54(mask_lo, mask_hi, cone_axis, base_cone_sin);
	CHECK(base_cone_sin < 0.999f);

	const Vector3 back_light_pos(-1.0f, 0.0f, -13.0f);
	const Vector3 back_light_b(3.0f, 0.0f, -13.0f);
	const Vector3 back_light_c(7.0f, 0.0f, -13.0f);

	auto eval_cluster_cull = [&](const Vector3 &p_min, const Vector3 &p_max, const Vector3 &p_light) -> bool {
		float cone_sin = base_cone_sin;
		if (ClusterBuilderRD::test_obb_aabb(normal_decal_center, Math::abs(normal_decal_enc), ax, ay, az, decal_ext, p_min, p_max) &&
				ClusterBuilderRD::decal_bound_radius_modifies_normal(normal_decal_enc)) {
			cone_sin = 1.0f;
		}
		if (ClusterBuilderRD::test_obb_aabb(albedo_decal_center, Math::abs(albedo_decal_enc), ax, ay, az, decal_ext, p_min, p_max) &&
				ClusterBuilderRD::decal_bound_radius_modifies_normal(albedo_decal_enc)) {
			cone_sin = 1.0f;
		}
		return ClusterBuilderRD::test_light_behind_normal_cone(p_light, 0.0f, 0.0f, p_min, p_max, cone_axis, cone_sin);
	};

	// Cluster A (normal-modifying decal): normal-cone culling disabled -> back light NOT culled.
	CHECK_FALSE(eval_cluster_cull(cluster_a_min, cluster_a_max, back_light_pos));
	// Cluster B (albedo-only decal): normal-cone culling stays active -> back light IS culled.
	CHECK(eval_cluster_cull(cluster_b_min, cluster_b_max, back_light_b));
	// Cluster C (no decal): normal-cone culling stays active -> back light IS culled.
	CHECK(eval_cluster_cull(cluster_c_min, cluster_c_max, back_light_c));
}

TEST_CASE("[ClusterBuilder] Narrowed normal-cone, per-material, and partial-prepass gating") {
	auto make_standard_full_prepass_cfg = []() {
		ClusterBuilderRD::ClusterFilterConfig cfg;
		cfg.has_depth_prepass = true;
		cfg.has_render_buffer_data = true;
		cfg.has_normal_roughness = true;
		cfg.has_opaque_normal_cone_compatible = true;
		cfg.has_opaque_non_vertex_lighting = true;
		return cfg;
	};

	// Standard mono opaque scene with full depth + normal-roughness prepass (including scenes with decals):
	// both sparse depth filtering and 54-bin normal-cone culling stay active without building unfiltered clusters.
	{
		ClusterBuilderRD::ClusterFilterConfig cfg = make_standard_full_prepass_cfg();
		ClusterBuilderRD::ClusterFilterDecision d = ClusterBuilderRD::resolve_filter_decision(cfg);
		CHECK(d.use_depth_cluster_filtering);
		CHECK(d.use_normal_cone_culling);
		CHECK_FALSE(d.opaque_needs_unfiltered_fallback);
		CHECK_FALSE(d.build_unfiltered_clusters);
	}

	// Mixed scene: standard PBR opaque + RIM/toon/SSS/clearcoat/custom-light opaque material.
	// Normal-cone culling remains ON for compatible opaque surfaces; incompatible surfaces fall back per-material.
	{
		ClusterBuilderRD::ClusterFilterConfig cfg = make_standard_full_prepass_cfg();
		cfg.has_opaque_normal_cone_incompatible = true;
		ClusterBuilderRD::ClusterFilterDecision d = ClusterBuilderRD::resolve_filter_decision(cfg);
		CHECK(d.use_depth_cluster_filtering);
		CHECK(d.use_normal_cone_culling);
		CHECK(d.opaque_needs_unfiltered_fallback);
		CHECK(d.fallback_for_normal_cone_incompatible);
		CHECK_FALSE(d.fallback_for_vertex_lighting);
		CHECK_FALSE(d.fallback_for_non_tier0);
		CHECK(d.build_unfiltered_clusters);
	}

	// All-incompatible scene (e.g. 100% toon-shaded): skip normal-cone pass, keep sparse depth filtering with no fallback needed.
	{
		ClusterBuilderRD::ClusterFilterConfig cfg = make_standard_full_prepass_cfg();
		cfg.has_opaque_normal_cone_compatible = false;
		cfg.has_opaque_normal_cone_incompatible = true;
		ClusterBuilderRD::ClusterFilterDecision d = ClusterBuilderRD::resolve_filter_decision(cfg);
		CHECK(d.use_depth_cluster_filtering);
		CHECK_FALSE(d.use_normal_cone_culling);
		CHECK_FALSE(d.opaque_needs_unfiltered_fallback);
		CHECK_FALSE(d.fallback_for_normal_cone_incompatible);
		CHECK_FALSE(d.build_unfiltered_clusters);
	}

	// Mixed fragment-lit + per-material vertex-lit opaque surfaces: sparse depth + normal cones remain ON for fragment-lit
	// surfaces while vertex-lit surfaces fall back per-material to unfiltered clusters.
	{
		ClusterBuilderRD::ClusterFilterConfig cfg = make_standard_full_prepass_cfg();
		cfg.has_opaque_vertex_lighting = true;
		ClusterBuilderRD::ClusterFilterDecision d = ClusterBuilderRD::resolve_filter_decision(cfg);
		CHECK(d.use_depth_cluster_filtering);
		CHECK(d.use_normal_cone_culling);
		CHECK(d.opaque_needs_unfiltered_fallback);
		CHECK(d.fallback_for_vertex_lighting);
		CHECK(d.build_unfiltered_clusters);
	}

	// Global force_vertex_shading or all-vertex-lit opaque disables sparse depth filtering cleanly.
	{
		ClusterBuilderRD::ClusterFilterConfig cfg = make_standard_full_prepass_cfg();
		cfg.force_vertex_shading = true;
		ClusterBuilderRD::ClusterFilterDecision d = ClusterBuilderRD::resolve_filter_decision(cfg);
		CHECK_FALSE(d.use_depth_cluster_filtering);
		CHECK_FALSE(d.use_normal_cone_culling);
		CHECK(d.build_unfiltered_clusters);
	}
	{
		ClusterBuilderRD::ClusterFilterConfig cfg = make_standard_full_prepass_cfg();
		cfg.has_opaque_non_vertex_lighting = false;
		cfg.has_opaque_normal_cone_compatible = false;
		cfg.has_opaque_vertex_lighting = true;
		ClusterBuilderRD::ClusterFilterDecision d = ClusterBuilderRD::resolve_filter_decision(cfg);
		CHECK_FALSE(d.use_depth_cluster_filtering);
		CHECK_FALSE(d.use_normal_cone_culling);
		CHECK(d.build_unfiltered_clusters);
	}

	// Partial Tier-0 depth prepass (PR #36) + sparse cluster filtering (PR #35) coexistence:
	// Case A: Tier 0 + Tiers 1-3 both present -> Tier 0 uses sparse depth clusters, Tiers 1-3 fall back to unfiltered.
	{
		ClusterBuilderRD::ClusterFilterConfig cfg = make_standard_full_prepass_cfg();
		cfg.use_partial_depth_prepass = true;
		cfg.has_normal_roughness = false;
		cfg.has_tier0_prepass_elements = true;
		cfg.has_non_tier0_opaque_elements = true;
		ClusterBuilderRD::ClusterFilterDecision d = ClusterBuilderRD::resolve_filter_decision(cfg);
		CHECK(d.use_depth_cluster_filtering);
		CHECK_FALSE(d.use_normal_cone_culling);
		CHECK(d.opaque_needs_unfiltered_fallback);
		CHECK(d.fallback_for_non_tier0);
		CHECK(d.build_unfiltered_clusters);
	}

	// Case B: Partial prepass where all opaque surfaces qualify for Tier 0 -> sparse depth clusters only, no unfiltered needed.
	{
		ClusterBuilderRD::ClusterFilterConfig cfg = make_standard_full_prepass_cfg();
		cfg.use_partial_depth_prepass = true;
		cfg.has_normal_roughness = false;
		cfg.has_tier0_prepass_elements = true;
		cfg.has_non_tier0_opaque_elements = false;
		ClusterBuilderRD::ClusterFilterDecision d = ClusterBuilderRD::resolve_filter_decision(cfg);
		CHECK(d.use_depth_cluster_filtering);
		CHECK_FALSE(d.opaque_needs_unfiltered_fallback);
		CHECK_FALSE(d.fallback_for_non_tier0);
		CHECK_FALSE(d.build_unfiltered_clusters);
	}

	// Case C: Partial prepass with zero Tier-0 opaque consumers -> skip sparse compaction cleanly, use unfiltered clusters.
	{
		ClusterBuilderRD::ClusterFilterConfig cfg = make_standard_full_prepass_cfg();
		cfg.use_partial_depth_prepass = true;
		cfg.has_normal_roughness = false;
		cfg.has_tier0_prepass_elements = false;
		cfg.has_non_tier0_opaque_elements = true;
		ClusterBuilderRD::ClusterFilterDecision d = ClusterBuilderRD::resolve_filter_decision(cfg);
		CHECK_FALSE(d.use_depth_cluster_filtering);
		CHECK_FALSE(d.use_normal_cone_culling);
		CHECK(d.build_unfiltered_clusters);
	}

	// Case D: Partial prepass + Tiers 1-3 + per-material vertex-lit opaque surface -> both fallbacks active.
	{
		ClusterBuilderRD::ClusterFilterConfig cfg = make_standard_full_prepass_cfg();
		cfg.use_partial_depth_prepass = true;
		cfg.has_normal_roughness = false;
		cfg.has_tier0_prepass_elements = true;
		cfg.has_non_tier0_opaque_elements = true;
		cfg.has_opaque_vertex_lighting = true;
		ClusterBuilderRD::ClusterFilterDecision d = ClusterBuilderRD::resolve_filter_decision(cfg);
		CHECK(d.use_depth_cluster_filtering);
		CHECK_FALSE(d.use_normal_cone_culling);
		CHECK(d.opaque_needs_unfiltered_fallback);
		CHECK(d.fallback_for_non_tier0);
		CHECK(d.fallback_for_vertex_lighting);
		CHECK_FALSE(d.fallback_for_normal_cone_incompatible);
		CHECK(d.build_unfiltered_clusters);
	}

	// No depth prepass at all -> sparse depth filtering and normal cones disabled cleanly.
	{
		ClusterBuilderRD::ClusterFilterConfig cfg = make_standard_full_prepass_cfg();
		cfg.has_depth_prepass = false;
		ClusterBuilderRD::ClusterFilterDecision d = ClusterBuilderRD::resolve_filter_decision(cfg);
		CHECK_FALSE(d.use_depth_cluster_filtering);
		CHECK_FALSE(d.use_normal_cone_culling);
		CHECK_FALSE(d.opaque_needs_unfiltered_fallback);
		CHECK(d.build_unfiltered_clusters);
	}

	// Transparent / volumetric fog require unfiltered clusters while keeping sparse + normal cones active for opaque.
	{
		ClusterBuilderRD::ClusterFilterConfig cfg = make_standard_full_prepass_cfg();
		cfg.has_alpha_elements = true;
		ClusterBuilderRD::ClusterFilterDecision d = ClusterBuilderRD::resolve_filter_decision(cfg);
		CHECK(d.use_depth_cluster_filtering);
		CHECK(d.use_normal_cone_culling);
		CHECK_FALSE(d.opaque_needs_unfiltered_fallback);
		CHECK(d.build_unfiltered_clusters);
	}
	{
		ClusterBuilderRD::ClusterFilterConfig cfg = make_standard_full_prepass_cfg();
		cfg.using_volumetric_fog = true;
		ClusterBuilderRD::ClusterFilterDecision d = ClusterBuilderRD::resolve_filter_decision(cfg);
		CHECK(d.use_depth_cluster_filtering);
		CHECK(d.use_normal_cone_culling);
		CHECK_FALSE(d.opaque_needs_unfiltered_fallback);
		CHECK(d.build_unfiltered_clusters);
	}

	// Multiview and reflection probes always take the unfiltered path.
	{
		ClusterBuilderRD::ClusterFilterConfig cfg = make_standard_full_prepass_cfg();
		cfg.is_multiview = true;
		ClusterBuilderRD::ClusterFilterDecision d = ClusterBuilderRD::resolve_filter_decision(cfg);
		CHECK_FALSE(d.use_depth_cluster_filtering);
		CHECK_FALSE(d.use_normal_cone_culling);
		CHECK(d.build_unfiltered_clusters);
	}
	{
		ClusterBuilderRD::ClusterFilterConfig cfg = make_standard_full_prepass_cfg();
		cfg.is_reflection_probe = true;
		ClusterBuilderRD::ClusterFilterDecision d = ClusterBuilderRD::resolve_filter_decision(cfg);
		CHECK_FALSE(d.use_depth_cluster_filtering);
		CHECK_FALSE(d.use_normal_cone_culling);
		CHECK(d.build_unfiltered_clusters);
	}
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

static void check_compute_shader_compiles(const String &p_path, const String &p_defines = String()) {
	String full_src = expand_glsl_includes(p_path);
	REQUIRE_MESSAGE(!full_src.is_empty(), "Failed to read shader: ", p_path);

	int idx = full_src.find("#[compute]");
	REQUIRE(idx != -1);
	String stage_src = full_src.substr(idx + 10);
	if (stage_src.contains("#VERSION_DEFINES")) {
		stage_src = stage_src.replace("#VERSION_DEFINES", p_defines);
	}

	String err;
	Vector<uint8_t> spv = compile_glslang_shader(
			RenderingDeviceCommons::SHADER_STAGE_COMPUTE,
			stage_src,
			RenderingDeviceCommons::SHADER_LANGUAGE_VULKAN_VERSION_1_2,
			RenderingDeviceCommons::SHADER_SPIRV_VERSION_1_5,
			&err);
	if (spv.is_empty()) {
		FAIL_CHECK("SPIR-V compile failed for ", p_path, " [", p_defines, "]:\n", err);
	} else {
		CHECK(spv.size() > 0);
	}
}

TEST_CASE("[ClusterBuilder] SPIR-V compilation of compute cluster culling shaders") {
	String dir = "servers/rendering/renderer_rd/shaders";
	if (!FileAccess::exists(dir.path_join("cluster_mark.glsl"))) {
		dir = String(__FILE__).get_base_dir().path_join("../../../servers/rendering/renderer_rd/shaders").simplify_path();
	}
	check_compute_shader_compiles(dir.path_join("cluster_mark.glsl"));
	check_compute_shader_compiles(dir.path_join("cluster_mark.glsl"), "#define USE_NORMAL_ROUGHNESS");
	check_compute_shader_compiles(dir.path_join("cluster_mark.glsl"), "#define USE_MSAA");
	check_compute_shader_compiles(dir.path_join("cluster_mark.glsl"), "#define USE_MSAA\n#define USE_NORMAL_ROUGHNESS");
	check_compute_shader_compiles(dir.path_join("cluster_compact.glsl"));
	check_compute_shader_compiles(dir.path_join("cluster_cull.glsl"));
	check_compute_shader_compiles(dir.path_join("cluster_cull.glsl"), "#define MODE_SPARSE");
	check_compute_shader_compiles(dir.path_join("cluster_debug.glsl"));
	check_compute_shader_compiles(dir.path_join("environment/volumetric_fog_process.glsl"), "#define MODE_DENSITY\n#define MAX_DIRECTIONAL_LIGHT_DATA_STRUCTS 8\n#define MAX_SKY_LOD 4.0");
	check_compute_shader_compiles(dir.path_join("environment/volumetric_fog_process.glsl"), "#define MODE_DENSITY\n#define ENABLE_SDFGI\n#define MAX_DIRECTIONAL_LIGHT_DATA_STRUCTS 8\n#define MAX_SKY_LOD 4.0");
}
#endif

} // namespace TestClusterBuilder
