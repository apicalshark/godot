/**************************************************************************/
/*  test_decal_data.cpp                                                   */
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

TEST_FORCE_LINK(test_decal_data)

#ifdef RD_ENABLED

#include "core/math/math_funcs.h"
#include "core/math/transform_3d.h"
#include "servers/rendering/renderer_rd/storage_rd/texture_storage.h"

#include <cmath>
#include <cstddef>
#include <limits>

namespace TestDecalData {

using DecalData = RendererRD::TextureStorage::DecalData;

namespace {

int32_t bitfield_extract_s15(uint32_t p_bits, uint32_t p_offset) {
	const uint32_t v = (p_bits >> p_offset) & 0x7FFFu;
	return (v & 0x4000u) ? int32_t(v | 0xFFFF8000u) : int32_t(v);
}

Quaternion unpack_quat(const DecalData &p_d) {
	constexpr float DECAL_QUAT_SCALE = 0.7071067811865475f / 16383.0f;
	const float a = float(bitfield_extract_s15(p_d.quat_ab, 0)) * DECAL_QUAT_SCALE;
	const float b = float(bitfield_extract_s15(p_d.quat_ab, 16)) * DECAL_QUAT_SCALE;
	const float c = float(bitfield_extract_s15(p_d.quat_c_shear_yz, 0)) * DECAL_QUAT_SCALE;
	const float w = Math::sqrt(MAX(0.0f, 1.0f - (a * a + b * b + c * c)));
	const uint32_t idx = ((p_d.quat_ab >> 15u) & 1u) | (((p_d.quat_ab >> 31u) & 1u) << 1u);
	Quaternion q;
	if (idx == 0u) {
		q = Quaternion(w, a, b, c);
	} else if (idx == 1u) {
		q = Quaternion(a, w, b, c);
	} else if (idx == 2u) {
		q = Quaternion(a, b, w, c);
	} else {
		q = Quaternion(a, b, c, w);
	}
	return q.normalized();
}

float unpack_normal_sign(const DecalData &p_d) {
	return ((p_d.quat_c_shear_yz & 0x8000u) != 0u) ? -1.0f : 1.0f;
}

Vector3 unpack_shear(const DecalData &p_d) {
	return Vector3(
			Math::half_to_float(uint16_t(p_d.shear_xy_xz & 0xFFFFu)),
			Math::half_to_float(uint16_t(p_d.shear_xy_xz >> 16u)),
			Math::half_to_float(uint16_t(p_d.quat_c_shear_yz >> 16u)));
}

Vector3 quat_inv_rotate(const Quaternion &p_q, const Vector3 &p_v) {
	const Vector3 q_xyz(p_q.x, p_q.y, p_q.z);
	const Vector3 t = 2.0f * q_xyz.cross(p_v);
	return p_v - p_q.w * t + q_xyz.cross(t);
}

Basis quat_to_mat3(const Quaternion &p_q) {
	const Vector3 q_xyz(p_q.x, p_q.y, p_q.z);
	const Vector3 q2 = q_xyz + q_xyz;
	const Vector3 xx_yy_zz = q_xyz * q2;
	const float xy = p_q.x * q2.y;
	const float xz = p_q.x * q2.z;
	const float yz = p_q.y * q2.z;
	const float wx = p_q.w * q2.x;
	const float wy = p_q.w * q2.y;
	const float wz = p_q.w * q2.z;
	Basis b;
	b.set_column(0, Vector3(1.0f - (xx_yy_zz.y + xx_yy_zz.z), xy + wz, xz - wy));
	b.set_column(1, Vector3(xy - wz, 1.0f - (xx_yy_zz.x + xx_yy_zz.z), yz + wx));
	b.set_column(2, Vector3(xz + wy, yz - wx, 1.0f - (xx_yy_zz.x + xx_yy_zz.y)));
	return b;
}

void verify_decal_parity(const Transform3D &p_camera_xform, const Transform3D &p_decal_xform, const Vector3 &p_decal_extents, float p_uv_tol = 2e-4f, float p_vec_tol = 2e-4f) {
	const Transform3D camera_inv = p_camera_xform.affine_inverse();
	const Transform3D view_xform = camera_inv * p_decal_xform;

	DecalData dd = {};
	REQUIRE(RendererRD::TextureStorage::pack_decal_transform(view_xform, p_decal_extents, dd));

	// Reference mat4 path (pre-PR #34):
	Transform3D scale_xform;
	scale_xform.basis.scale(p_decal_extents);
	Transform3D uv_xform;
	uv_xform.origin = Vector3(-1.0f, 0.0f, -1.0f);
	uv_xform.basis.scale(Vector3(2.0f, 1.0f, 2.0f));
	const Transform3D to_decal_ref = (view_xform * scale_xform * uv_xform).affine_inverse();

	const Vector3 ref_up = camera_inv.basis.xform(p_decal_xform.basis.get_column(Vector3::AXIS_Y).normalized());
	const Basis ref_normal_xform = camera_inv.basis * p_decal_xform.basis.orthonormalized();

	// Unpack using the exact shader math:
	const Quaternion q = unpack_quat(dd);
	const Vector3 decal_pos(dd.pos_x, dd.pos_y, dd.pos_z);
	const Vector3 decal_inv_ext(dd.inv_ext_x, dd.inv_ext_y, dd.inv_ext_z);
	const Vector3 shear = unpack_shear(dd);
	const Basis decal_rot = quat_to_mat3(q);
	const float normal_sign = unpack_normal_sign(dd);

	// Test multiple sample points covering +Y (upper_fade) and -Y (lower_fade) and off-center XZ.
	const Vector3 local_samples[] = {
		Vector3(0.0f, 0.0f, 0.0f),
		Vector3(0.35f, 0.6f, -0.4f),
		Vector3(-0.7f, -0.5f, 0.25f),
		Vector3(0.8f, 0.9f, 0.8f),
		Vector3(-0.9f, -0.85f, -0.75f),
	};

	const Transform3D box_to_view = view_xform * scale_xform;
	for (const Vector3 &s : local_samples) {
		const Vector3 view_pt = box_to_view.xform(s);
		const Vector3 uv_ref = to_decal_ref.xform(view_pt);

		const Vector3 decal_local = quat_inv_rotate(q, view_pt - decal_pos);
		const Vector3 sheared(
				decal_local.x + shear.x * decal_local.y + shear.y * decal_local.z,
				decal_local.y + shear.z * decal_local.z,
				decal_local.z);
		const Vector3 uv_packed = sheared * decal_inv_ext + Vector3(0.5f, 0.0f, 0.5f);

		CHECK(Math::abs(uv_packed.x - uv_ref.x) < p_uv_tol);
		CHECK(Math::abs(uv_packed.y - uv_ref.y) < p_uv_tol);
		CHECK(Math::abs(uv_packed.z - uv_ref.z) < p_uv_tol);

		// Upper vs lower fade side selection must match strictly when away from Y=0.
		if (Math::abs(uv_ref.y) > 0.05f) {
			CHECK((uv_packed.y > 0.0f) == (uv_ref.y > 0.0f));
			const float upper_fade = 0.25f;
			const float lower_fade = 2.5f;
			const float fade_ref = Math::pow(1.0f - Math::abs(uv_ref.y), uv_ref.y > 0.0f ? upper_fade : lower_fade);
			const float fade_packed = Math::pow(1.0f - Math::abs(uv_packed.y), uv_packed.y > 0.0f ? upper_fade : lower_fade);
			CHECK(Math::abs(fade_packed - fade_ref) < 2e-3f);
		}
	}

	// Verify ddx/ddy derivatives.
	const Vector3 vertex_ddx = box_to_view.basis.xform(Vector3(0.05f, -0.03f, 0.04f));
	const Vector3 ref_ddx_3 = to_decal_ref.basis.xform(vertex_ddx);
	const Vector3 ddx_local = decal_rot.transposed().xform(vertex_ddx);
	const Vector2 packed_ddx(
			(ddx_local.x + shear.x * ddx_local.y + shear.y * ddx_local.z) * decal_inv_ext.x,
			ddx_local.z * decal_inv_ext.z);
	CHECK(Math::abs(packed_ddx.x - ref_ddx_3.x) < p_uv_tol);
	CHECK(Math::abs(packed_ddx.y - ref_ddx_3.z) < p_uv_tol);

	// Verify decal_up (normal_fade direction).
	const Vector3 packed_up = (decal_rot.get_column(1) - shear.x * decal_rot.get_column(0)).normalized() * normal_sign;
	CHECK(packed_up.distance_to(ref_up) < p_vec_tol);

	// Verify decal_normal (normal-map view-space transform).
	const Vector3 sample_normal_xzy = Vector3(0.3f, 0.8f, -0.5f).normalized();
	const Vector3 ref_normal = ref_normal_xform.xform(sample_normal_xzy);
	const Vector3 packed_normal = decal_rot.xform(sample_normal_xzy) * normal_sign;
	CHECK(packed_normal.distance_to(ref_normal) < p_vec_tol);
}

} // namespace

TEST_CASE("[DecalData] Struct size and fade/mix/energy packing invariants") {
	CHECK(sizeof(DecalData) == 64);
	CHECK(offsetof(DecalData, pos_x) == 0);
	CHECK(offsetof(DecalData, pos_y) == 4);
	CHECK(offsetof(DecalData, pos_z) == 8);
	CHECK(offsetof(DecalData, mask) == 12);
	CHECK(offsetof(DecalData, inv_ext_x) == 16);
	CHECK(offsetof(DecalData, inv_ext_y) == 20);
	CHECK(offsetof(DecalData, inv_ext_z) == 24);
	CHECK(offsetof(DecalData, shear_xy_xz) == 28);
	CHECK(offsetof(DecalData, quat_ab) == 32);
	CHECK(offsetof(DecalData, quat_c_shear_yz) == 36);
	CHECK(offsetof(DecalData, atlas_albedo_normal) == 40);
	CHECK(offsetof(DecalData, atlas_orm_emission) == 44);
	CHECK(offsetof(DecalData, modulate_rg) == 48);
	CHECK(offsetof(DecalData, modulate_ba) == 52);
	CHECK(offsetof(DecalData, upper_lower_fade) == 56);
	CHECK(offsetof(DecalData, packed_fade_mix_energy) == 60);

	// normal_fade = 1.0 must clamp strictly below 1.0 to avoid smoothstep(1.0, 1.0, x) UB.
	const uint32_t packed_max = RendererRD::TextureStorage::pack_decal_fade_mix_energy(1.0f, 1.0f, 16.5f);
	const float nf_max = float(packed_max & 0xFFu) / 255.0f;
	const float am_max = float((packed_max >> 8u) & 0xFFu) / 255.0f;
	const float ee_max = Math::half_to_float(uint16_t(packed_max >> 16u));
	CHECK(nf_max < 1.0f);
	CHECK(nf_max > 0.99f);
	CHECK(am_max == 1.0f);
	CHECK(Math::is_equal_approx(ee_max, 16.5f));

	// Zero values round-trip cleanly.
	const uint32_t packed_zero = RendererRD::TextureStorage::pack_decal_fade_mix_energy(0.0f, 0.0f, 0.0f);
	CHECK(packed_zero == 0u);

	// NaN values sanitize to 0 instead of propagating NaN into the shader.
	const float nan_val = std::numeric_limits<float>::quiet_NaN();
	const uint32_t packed_nan = RendererRD::TextureStorage::pack_decal_fade_mix_energy(nan_val, nan_val, nan_val);
	CHECK(packed_nan == 0u);
}

TEST_CASE("[DecalData] Mirrored (det < 0) parent transforms match affine_inverse") {
	const Transform3D cam_identity;
	const Transform3D cam_rotated(Basis::from_euler(Vector3(0.3f, -0.8f, 0.2f)), Vector3(2.0f, -1.5f, 4.0f));
	const Vector3 ext(1.2f, 0.8f, 1.7f);

	SUBCASE("1-axis flips (X, Y, Z)") {
		verify_decal_parity(cam_identity, Transform3D(Basis::from_scale(Vector3(-1.0f, 1.0f, 1.0f)), Vector3(1, 2, 3)), ext);
		verify_decal_parity(cam_identity, Transform3D(Basis::from_scale(Vector3(1.0f, -1.0f, 1.0f)), Vector3(1, 2, 3)), ext);
		verify_decal_parity(cam_identity, Transform3D(Basis::from_scale(Vector3(1.0f, 1.0f, -1.0f)), Vector3(1, 2, 3)), ext);
	}

	SUBCASE("3-axis flip (-1, -1, -1)") {
		verify_decal_parity(cam_identity, Transform3D(Basis::from_scale(Vector3(-1.0f, -1.0f, -1.0f)), Vector3(-2, 0.5f, 1)), ext);
		verify_decal_parity(cam_rotated, Transform3D(Basis::from_scale(Vector3(-2.0f, -0.5f, -3.0f)), Vector3(-2, 0.5f, 1)), ext, 5e-4f, 5e-4f);
	}

	SUBCASE("Rotated + non-uniform negative scale under rotated camera") {
		const Basis b = Basis::from_euler(Vector3(0.4f, 1.1f, -0.6f)) * Basis::from_scale(Vector3(-2.5f, 1.3f, 0.7f));
		verify_decal_parity(cam_rotated, Transform3D(b, Vector3(0.5f, -3.0f, -2.0f)), ext);
	}

	SUBCASE("Negative decal extents preserve independent normal_sign") {
		verify_decal_parity(cam_rotated, Transform3D(Basis::from_euler(Vector3(0.2f, 0.5f, -0.3f)), Vector3(0, 1, -2)), Vector3(1.0f, -1.0f, 1.0f));
	}
}

TEST_CASE("[DecalData] Sheared parent transforms match affine_inverse") {
	const Transform3D cam_rotated(Basis::from_euler(Vector3(-0.25f, 0.6f, 0.15f)), Vector3(-1.0f, 2.0f, 3.5f));
	const Vector3 ext(0.9f, 1.4f, 2.2f);

	SUBCASE("Non-uniformly scaled parent + rotated child (det > 0)") {
		const Basis parent_scale = Basis::from_scale(Vector3(2.5f, 0.75f, 1.0f));
		const Basis child_rot = Basis(Vector3(0, 0, 1), Math::PI / 4.0f);
		verify_decal_parity(cam_rotated, Transform3D(parent_scale * child_rot, Vector3(1.0f, 0.0f, -1.5f)), ext);
	}

	SUBCASE("Mirrored non-uniformly scaled parent + rotated child (det < 0)") {
		const Basis parent_scale = Basis::from_scale(Vector3(-2.5f, 0.75f, 1.0f));
		const Basis child_rot = Basis(Vector3(0, 0, 1), Math::PI / 4.0f);
		verify_decal_parity(cam_rotated, Transform3D(parent_scale * child_rot, Vector3(1.0f, 0.0f, -1.5f)), ext);
	}

	SUBCASE("3D compound shear (det > 0 and det < 0)") {
		const Basis child_rot = Basis::from_euler(Vector3(0.5f, 0.7f, 0.9f));
		const Basis shear_pos = Basis::from_scale(Vector3(3.0f, 0.5f, 2.0f)) * child_rot;
		const Basis shear_neg = Basis::from_scale(Vector3(-3.0f, 0.5f, 2.0f)) * child_rot;
		verify_decal_parity(cam_rotated, Transform3D(shear_pos, Vector3(2.0f, -1.0f, 0.5f)), ext, 5e-4f, 5e-4f);
		verify_decal_parity(cam_rotated, Transform3D(shear_neg, Vector3(2.0f, -1.0f, 0.5f)), ext, 5e-4f, 5e-4f);
	}
}

TEST_CASE("[DecalData] Tiny valid extents are preserved and degenerate transforms are rejected") {
	const Transform3D cam_identity;

	// Tiny extents below CMP_EPSILON (1e-5) must not be silently dropped.
	// Use origin near zero so float32 ULP at 1.0 (~1.2e-7) does not dominate 1e-6 local coordinates.
	verify_decal_parity(cam_identity, Transform3D(Basis::from_scale(Vector3(1e-4f, 1e-4f, 1e-4f)), Vector3(0.0f, 0.0f, 0.0f)), Vector3(0.01f, 0.01f, 0.01f));
	verify_decal_parity(cam_identity, Transform3D(Basis::from_scale(Vector3(-1e-4f, 2e-4f, 1e-4f)), Vector3(0.0f, 0.0f, 0.0f)), Vector3(0.005f, 0.005f, 0.005f));

	// Ultra-tiny sheared extents (1e-20 scale) where u11 * u22 would underflow float32 must still pack cleanly.
	{
		DecalData ultra_tiny = {};
		const Basis tiny_shear = Basis::from_scale(Vector3(2.0f, 1.0f, 0.5f)) * Basis::from_euler(Vector3(0.3f, 0.5f, 0.2f));
		CHECK(RendererRD::TextureStorage::pack_decal_transform(Transform3D(tiny_shear, Vector3(0.0f, 0.0f, 0.0f)), Vector3(1e-20f, 1e-20f, 1e-20f), ultra_tiny));
		CHECK(Math::is_finite(ultra_tiny.inv_ext_x));
		CHECK(Math::is_finite(ultra_tiny.inv_ext_y));
		CHECK(Math::is_finite(ultra_tiny.inv_ext_z));
	}

	DecalData dd = {};
	// Zero scale on any axis must be rejected.
	CHECK_FALSE(RendererRD::TextureStorage::pack_decal_transform(Transform3D(Basis::from_scale(Vector3(0.0f, 1.0f, 1.0f)), Vector3()), Vector3(1, 1, 1), dd));
	// Zero extent on any axis must be rejected.
	CHECK_FALSE(RendererRD::TextureStorage::pack_decal_transform(Transform3D(), Vector3(1.0f, 0.0f, 1.0f), dd));
	// Rank-deficient (collinear columns) basis must be rejected.
	Basis singular;
	singular.set_column(0, Vector3(1, 0, 0));
	singular.set_column(1, Vector3(2, 0, 0));
	singular.set_column(2, Vector3(0, 0, 1));
	CHECK_FALSE(RendererRD::TextureStorage::pack_decal_transform(Transform3D(singular, Vector3()), Vector3(1, 1, 1), dd));
	// Non-finite origin must be rejected.
	const float inf_val = std::numeric_limits<float>::infinity();
	CHECK_FALSE(RendererRD::TextureStorage::pack_decal_transform(Transform3D(Basis(), Vector3(inf_val, 0.0f, 0.0f)), Vector3(1, 1, 1), dd));
}

struct DecalWarningDetector {
	ErrorHandlerList eh;
	int warning_count = 0;

	DecalWarningDetector() {
		eh.errfunc = _on_error;
		eh.userdata = this;
		add_error_handler(&eh);
	}

	~DecalWarningDetector() {
		remove_error_handler(&eh);
	}

	void clear() {
		warning_count = 0;
	}

	static void _on_error(void *p_self, const char *p_func, const char *p_file, int p_line, const char *p_error, const char *p_errorexp, bool p_editor_notify, ErrorHandlerType p_type) {
		if (p_type == ERR_HANDLER_WARNING) {
			static_cast<DecalWarningDetector *>(p_self)->warning_count++;
		}
	}
};

TEST_CASE("[DecalData] Atlas-rect table 0xFFFF cap, sentinel, and overflow warning") {
	constexpr uint32_t MAX_RECTS = RendererRD::TextureStorage::DECAL_ATLAS_MAX_RECTS;
	CHECK(MAX_RECTS == 0xFFFFu);

	DecalWarningDetector warnings;

	SUBCASE("Empty input produces only the zero sentinel without warning") {
		Vector<Rect2> uv_rects;
		Vector<uint16_t> rect_indices;
		Vector<uint8_t> rects_bytes;

		CHECK(RendererRD::TextureStorage::pack_decal_atlas_rects(uv_rects, rect_indices, rects_bytes));
		CHECK(warnings.warning_count == 0);
		CHECK(rect_indices.is_empty());
		REQUIRE(rects_bytes.size() == int(4 * sizeof(float)));

		const float *rects = reinterpret_cast<const float *>(rects_bytes.ptr());
		CHECK(rects[0] == 0.0f);
		CHECK(rects[1] == 0.0f);
		CHECK(rects[2] == 0.0f);
		CHECK(rects[3] == 0.0f);
	}

	SUBCASE("Small input assigns 1-based indices and preserves exact UV rects") {
		Vector<Rect2> uv_rects;
		uv_rects.push_back(Rect2(0.1f, 0.2f, 0.3f, 0.4f));
		uv_rects.push_back(Rect2(0.5f, 0.25f, 0.125f, 0.0625f));
		uv_rects.push_back(Rect2(0.0f, 0.75f, 0.5f, 0.25f));

		Vector<uint16_t> rect_indices;
		Vector<uint8_t> rects_bytes;
		CHECK(RendererRD::TextureStorage::pack_decal_atlas_rects(uv_rects, rect_indices, rects_bytes));
		CHECK(warnings.warning_count == 0);
		REQUIRE(rect_indices.size() == 3);
		REQUIRE(rects_bytes.size() == int((1 + 3) * 4 * sizeof(float)));

		const float *rects = reinterpret_cast<const float *>(rects_bytes.ptr());
		CHECK(rects[0] == 0.0f);
		CHECK(rects[1] == 0.0f);
		CHECK(rects[2] == 0.0f);
		CHECK(rects[3] == 0.0f);

		for (int i = 0; i < 3; i++) {
			CHECK(rect_indices[i] == uint16_t(i + 1));
			const float *entry = rects + rect_indices[i] * 4;
			CHECK(entry[0] == uv_rects[i].position.x);
			CHECK(entry[1] == uv_rects[i].position.y);
			CHECK(entry[2] == uv_rects[i].size.x);
			CHECK(entry[3] == uv_rects[i].size.y);
		}
	}

	SUBCASE("Exact 0xFFFF cap fits without warning or uint16 wrap-around") {
		Vector<Rect2> uv_rects;
		uv_rects.resize(MAX_RECTS);
		Rect2 *uv_ptr = uv_rects.ptrw();
		for (uint32_t i = 0; i < MAX_RECTS; i++) {
			uv_ptr[i] = Rect2(float(i) / 65536.0f, 0.25f, 0.001f, 0.002f);
		}

		Vector<uint16_t> rect_indices;
		Vector<uint8_t> rects_bytes;
		CHECK(RendererRD::TextureStorage::pack_decal_atlas_rects(uv_rects, rect_indices, rects_bytes));
		CHECK(warnings.warning_count == 0);
		REQUIRE(rect_indices.size() == int(MAX_RECTS));
		REQUIRE(rects_bytes.size() == int((1 + MAX_RECTS) * 4 * sizeof(float)));

		CHECK(rect_indices[0] == 1u);
		CHECK(rect_indices[MAX_RECTS - 1] == 0xFFFFu);

		const float *rects = reinterpret_cast<const float *>(rects_bytes.ptr());
		const float *last_entry = rects + 0xFFFFu * 4;
		CHECK(last_entry[0] == uv_rects[MAX_RECTS - 1].position.x);
		CHECK(last_entry[1] == uv_rects[MAX_RECTS - 1].position.y);
		CHECK(last_entry[2] == uv_rects[MAX_RECTS - 1].size.x);
		CHECK(last_entry[3] == uv_rects[MAX_RECTS - 1].size.y);
	}

	SUBCASE("Exceeding 0xFFFF emits a warning, caps the buffer, and maps overflow entries to index 0") {
		constexpr uint32_t OVERFLOW_COUNT = 3;
		Vector<Rect2> uv_rects;
		uv_rects.resize(MAX_RECTS + OVERFLOW_COUNT);
		Rect2 *uv_ptr = uv_rects.ptrw();
		for (uint32_t i = 0; i < MAX_RECTS + OVERFLOW_COUNT; i++) {
			uv_ptr[i] = Rect2(float(i % 1024) / 1024.0f, 0.5f, 0.01f, 0.02f);
		}

		Vector<uint16_t> rect_indices;
		Vector<uint8_t> rects_bytes;
		ERR_PRINT_OFF;
		const bool all_fit = RendererRD::TextureStorage::pack_decal_atlas_rects(uv_rects, rect_indices, rects_bytes);
		ERR_PRINT_ON;

		CHECK_FALSE(all_fit);
		CHECK(warnings.warning_count == 1);
		REQUIRE(rect_indices.size() == int(MAX_RECTS + OVERFLOW_COUNT));
		REQUIRE(rects_bytes.size() == int((1 + MAX_RECTS) * 4 * sizeof(float)));

		// Sentinel entry 0 must remain vec4(0.0).
		const float *rects = reinterpret_cast<const float *>(rects_bytes.ptr());
		CHECK(rects[0] == 0.0f);
		CHECK(rects[1] == 0.0f);
		CHECK(rects[2] == 0.0f);
		CHECK(rects[3] == 0.0f);

		// Entries within the cap retain valid 1..0xFFFF indices and rects.
		CHECK(rect_indices[0] == 1u);
		CHECK(rect_indices[MAX_RECTS - 1] == 0xFFFFu);
		const float *last_valid = rects + 0xFFFFu * 4;
		CHECK(last_valid[0] == uv_rects[MAX_RECTS - 1].position.x);
		CHECK(last_valid[1] == uv_rects[MAX_RECTS - 1].position.y);
		CHECK(last_valid[2] == uv_rects[MAX_RECTS - 1].size.x);
		CHECK(last_valid[3] == uv_rects[MAX_RECTS - 1].size.y);

		// Overflow entries map to sentinel index 0 (skipped by shader `!= 0u` guards).
		for (uint32_t i = MAX_RECTS; i < MAX_RECTS + OVERFLOW_COUNT; i++) {
			CHECK(rect_indices[i] == 0u);
		}
	}
}

TEST_CASE("[DecalData] Compact decal buffer indexing stays aligned when decals are skipped") {
	using Candidate = RendererRD::TextureStorage::DecalPackCandidate;

	const Transform3D camera_inv = Transform3D(Basis::from_euler(Vector3(0.1f, -0.2f, 0.05f)), Vector3(0.0f, 3.0f, 5.0f)).affine_inverse();

	auto make_valid_candidate = [](const Transform3D &p_xform, const Vector3 &p_extents, uint16_t p_albedo_idx, uint16_t p_emission_idx, uint32_t p_mask) {
		Candidate c;
		c.transform = p_xform;
		c.extents = p_extents;
		c.has_albedo_or_emission = true;
		c.albedo_idx = p_albedo_idx;
		c.emission_idx = p_emission_idx;
		c.cull_mask = p_mask;
		c.modulate_linear = Color(1.0f, 1.0f, 1.0f, 1.0f);
		c.fade = 1.0f;
		return c;
	};

	// Interleave all 3 skip reasons (no texture, degenerate transform/extent, atlas-overflow 0/0) with valid decals.
	Vector<Candidate> inputs;
	// [0] Skip: no albedo and no emission texture.
	{
		Candidate c = make_valid_candidate(Transform3D(Basis(), Vector3(-3.0f, 0.0f, 0.0f)), Vector3(1, 1, 1), 0, 0, 0x10u);
		c.has_albedo_or_emission = false;
		inputs.push_back(c);
	}
	// [1] Valid #0: normal decal -> compact index 0.
	inputs.push_back(make_valid_candidate(Transform3D(Basis(), Vector3(-2.0f, 0.0f, 0.0f)), Vector3(1, 1, 1), 11, 0, 0x11u));
	// [2] Skip: degenerate zero-scale transform.
	inputs.push_back(make_valid_candidate(Transform3D(Basis::from_scale(Vector3(0.0f, 1.0f, 1.0f)), Vector3(-1.0f, 0.0f, 0.0f)), Vector3(1, 1, 1), 12, 0, 0x12u));
	// [3] Valid #1: mirrored decal -> compact index 1.
	inputs.push_back(make_valid_candidate(Transform3D(Basis::from_scale(Vector3(-1.0f, 1.0f, 1.0f)), Vector3(0.0f, 0.0f, 0.0f)), Vector3(1.5f, 1.0f, 1.5f), 22, 0, 0x22u));
	// [4] Skip: atlas-overflow (albedo/emission RIDs valid, but both resolved to sentinel index 0).
	inputs.push_back(make_valid_candidate(Transform3D(Basis(), Vector3(1.0f, 0.0f, 0.0f)), Vector3(1, 1, 1), 0, 0, 0x14u));
	// [5] Valid #2: emission-only sheared decal -> compact index 2.
	{
		const Basis sheared = Basis::from_scale(Vector3(1.6f, 1.0f, 0.7f)) * Basis(Vector3(0, 1, 0), Math::PI * 0.25f);
		inputs.push_back(make_valid_candidate(Transform3D(sheared, Vector3(2.0f, 0.0f, 0.0f)), Vector3(0.9f, 1.0f, 0.9f), 0, 33, 0x33u));
	}
	// [6] Skip: zero-extent decal.
	inputs.push_back(make_valid_candidate(Transform3D(Basis(), Vector3(3.0f, 0.0f, 0.0f)), Vector3(1.0f, 0.0f, 1.0f), 44, 0, 0x44u));

	Vector<DecalData> out_decals;
	out_decals.resize(inputs.size());
	memset(out_decals.ptrw(), 0xCC, sizeof(DecalData) * out_decals.size());

	// Track simulated ForwardID mapping and ClusterBuilderRD::add_box sequential index.
	Vector<int32_t> mapped_forward_index;
	mapped_forward_index.resize(inputs.size());
	for (int i = 0; i < mapped_forward_index.size(); i++) {
		mapped_forward_index.write[i] = -1;
	}
	uint32_t cluster_decal_count = 0;
	Vector<uint32_t> added_source_indices;

	const uint32_t out_count = RendererRD::TextureStorage::compact_decal_buffer(
			uint32_t(inputs.size()),
			camera_inv,
			out_decals.ptrw(),
			[&](uint32_t p_i, Candidate &r_candidate) -> bool {
				r_candidate = inputs[p_i];
				return r_candidate.has_albedo_or_emission;
			},
			[&](uint32_t p_i, uint32_t p_out_index, const Transform3D &p_xform, const Vector3 &p_extents) {
				// ClusterBuilderRD::add_box assigns sequential index `cluster_decal_count++`.
				// It must match `p_out_index` 1:1 with zero drift after skipped decals.
				CHECK(p_out_index == cluster_decal_count);
				CHECK(p_xform == inputs[p_i].transform);
				CHECK(p_extents == inputs[p_i].extents);
				mapped_forward_index.write[p_i] = int32_t(p_out_index);
				added_source_indices.push_back(p_i);
				cluster_decal_count++;
			});

	REQUIRE(out_count == 3u);
	CHECK(cluster_decal_count == 3u);
	REQUIRE(added_source_indices.size() == 3);
	CHECK(added_source_indices[0] == 1u);
	CHECK(added_source_indices[1] == 3u);
	CHECK(added_source_indices[2] == 5u);

	// Skipped decals must never be mapped to ForwardIDs; valid decals map to compact 0, 1, 2.
	CHECK(mapped_forward_index[0] == -1);
	CHECK(mapped_forward_index[1] == 0);
	CHECK(mapped_forward_index[2] == -1);
	CHECK(mapped_forward_index[3] == 1);
	CHECK(mapped_forward_index[4] == -1);
	CHECK(mapped_forward_index[5] == 2);
	CHECK(mapped_forward_index[6] == -1);

	// Compact DecalData slots [0..2] must match the 3 valid inputs [1, 3, 5] with no zeroed gaps.
	CHECK(out_decals[0].mask == 0x11u);
	CHECK((out_decals[0].atlas_albedo_normal & 0xFFFFu) == 11u);
	CHECK((out_decals[0].atlas_orm_emission >> 16u) == 0u);

	CHECK(out_decals[1].mask == 0x22u);
	CHECK((out_decals[1].atlas_albedo_normal & 0xFFFFu) == 22u);
	CHECK((out_decals[1].atlas_orm_emission >> 16u) == 0u);

	CHECK(out_decals[2].mask == 0x33u);
	CHECK((out_decals[2].atlas_albedo_normal & 0xFFFFu) == 0u);
	CHECK((out_decals[2].atlas_orm_emission >> 16u) == 33u);

	// All-skipped batch must return 0 so no 0-byte buffer upload occurs.
	Vector<Candidate> all_skipped;
	all_skipped.push_back(inputs[0]);
	all_skipped.push_back(inputs[2]);
	all_skipped.push_back(inputs[4]);
	all_skipped.push_back(inputs[6]);
	uint32_t all_skipped_added = 0;
	const uint32_t zero_count = RendererRD::TextureStorage::compact_decal_buffer(
			uint32_t(all_skipped.size()),
			camera_inv,
			out_decals.ptrw(),
			[&](uint32_t p_i, Candidate &r_candidate) -> bool {
				r_candidate = all_skipped[p_i];
				return r_candidate.has_albedo_or_emission;
			},
			[&](uint32_t, uint32_t, const Transform3D &, const Vector3 &) {
				all_skipped_added++;
			});
	CHECK(zero_count == 0u);
	CHECK(all_skipped_added == 0u);
}

} // namespace TestDecalData

#endif // RD_ENABLED
