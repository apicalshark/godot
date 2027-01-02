/**************************************************************************/
/*  test_lightmap_gi.cpp                                                  */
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

TEST_FORCE_LINK(test_lightmap_gi)

#ifndef _3D_DISABLED

#include "core/io/image.h"
#include "scene/3d/lightmap_gi.h"
#include "scene/resources/compositor.h"
#include "servers/rendering/rendering_server.h"

namespace TestLightmapGI {

TEST_CASE("[SceneTree][LightmapGI] Directional basis and export format defaults and setters") {
	LightmapGI *lm = memnew(LightmapGI);
	CHECK(lm->get_directional_basis() == LightmapGIData::DIRECTIONAL_BASIS_SH_L1);
	CHECK(lm->get_export_format() == LightmapGI::BAKE_EXPORT_FORMAT_EXR);

	lm->set_directional_basis(LightmapGIData::DIRECTIONAL_BASIS_HL2_RNM);
	CHECK(lm->get_directional_basis() == LightmapGIData::DIRECTIONAL_BASIS_HL2_RNM);

	lm->set_directional_basis(LightmapGIData::DIRECTIONAL_BASIS_AMBIENT_DICE);
	CHECK(lm->get_directional_basis() == LightmapGIData::DIRECTIONAL_BASIS_AMBIENT_DICE);

	lm->set_export_format(LightmapGI::BAKE_EXPORT_FORMAT_BC6H);
	CHECK(lm->get_export_format() == LightmapGI::BAKE_EXPORT_FORMAT_BC6H);

	memdelete(lm);

	Ref<LightmapGIData> data;
	data.instantiate();
	CHECK(data->get_directional_basis() == LightmapGIData::DIRECTIONAL_BASIS_SH_L1);
	if (data->get_rid().is_valid()) {
		CHECK(RS::get_singleton()->lightmap_get_directional_basis(data->get_rid()) == RSE::LIGHTMAP_DIRECTIONAL_BASIS_SH_L1);
	}

	data->set_directional_basis(LightmapGIData::DIRECTIONAL_BASIS_HL2_RNM);
	CHECK(data->get_directional_basis() == LightmapGIData::DIRECTIONAL_BASIS_HL2_RNM);
	if (data->get_rid().is_valid()) {
		CHECK(RS::get_singleton()->lightmap_get_directional_basis(data->get_rid()) == RSE::LIGHTMAP_DIRECTIONAL_BASIS_HL2_RNM);
	}
}

TEST_CASE("[LightmapGI] HL2 RNM basis orthonormality and squared-dot decoding") {
	const Vector3 basis[3] = {
		Vector3(-0.40824829f, -0.70710678f, 0.57735027f),
		Vector3(-0.40824829f, 0.70710678f, 0.57735027f),
		Vector3(0.81649658f, 0.0f, 0.57735027f),
	};

	// Verify orthonormality.
	for (int i = 0; i < 3; i++) {
		CHECK(basis[i].length() == doctest::Approx(1.0f).epsilon(1e-5f));
		for (int j = 0; j < 3; j++) {
			float expected = (i == j) ? 1.0f : 0.0f;
			CHECK(basis[i].dot(basis[j]) == doctest::Approx(expected).epsilon(1e-5f));
		}
	}

	auto decode_rnm = [&](const Color &p_c0, const Color &p_c1, const Color &p_c2, const Vector3 &p_ts_normal) -> Color {
		float d0 = MAX(p_ts_normal.dot(basis[0]), 0.0f);
		float d1 = MAX(p_ts_normal.dot(basis[1]), 0.0f);
		float d2 = MAX(p_ts_normal.dot(basis[2]), 0.0f);
		float w0 = d0 * d0;
		float w1 = d1 * d1;
		float w2 = d2 * d2;
		float w_sum = w0 + w1 + w2;
		if (w_sum > 1e-5f) {
			float inv_sum = 1.0f / w_sum;
			w0 *= inv_sum;
			w1 *= inv_sum;
			w2 *= inv_sum;
		}
		return p_c0 * w0 + p_c1 * w1 + p_c2 * w2;
	};

	// Flat normal (0, 0, 1) must average the three lobes equally with weights 1/3 each.
	Color c0(3.0f, 0.0f, 0.0f);
	Color c1(0.0f, 6.0f, 0.0f);
	Color c2(0.0f, 0.0f, 9.0f);
	Color flat_decoded = decode_rnm(c0, c1, c2, Vector3(0.0f, 0.0f, 1.0f));
	CHECK(flat_decoded.r == doctest::Approx(1.0f).epsilon(1e-4f));
	CHECK(flat_decoded.g == doctest::Approx(2.0f).epsilon(1e-4f));
	CHECK(flat_decoded.b == doctest::Approx(3.0f).epsilon(1e-4f));

	// Normal aligned directly with basis[2] must evaluate exclusively to c2 (no negative ringing).
	Color aligned_decoded = decode_rnm(c0, c1, c2, basis[2]);
	CHECK(aligned_decoded.r == doctest::Approx(0.0f).epsilon(1e-5f));
	CHECK(aligned_decoded.g == doctest::Approx(0.0f).epsilon(1e-5f));
	CHECK(aligned_decoded.b == doctest::Approx(9.0f).epsilon(1e-4f));

	// Verify Duff et al. 2017 branchless ONB orthonormality across all cardinal and oblique normals.
	auto build_duff_onb = [](const Vector3 &p_normal, Vector3 &r_t, Vector3 &r_b, Vector3 &r_n) {
		r_n = p_normal.normalized();
		float s = r_n.z >= 0.0f ? 1.0f : -1.0f;
		float a = -1.0f / (s + r_n.z);
		float b = r_n.x * r_n.y * a;
		r_t = Vector3(1.0f + s * r_n.x * r_n.x * a, s * b, -s * r_n.x);
		r_b = Vector3(b, s + r_n.y * r_n.y * a, -r_n.y);
	};

	const Vector3 test_normals[] = {
		Vector3(0, 0, 1),
		Vector3(0, 0, -1),
		Vector3(0, 1, 0),
		Vector3(0, -1, 0),
		Vector3(1, 0, 0),
		Vector3(-1, 0, 0),
		Vector3(0.001f, 0.001f, 0.999999f),
		Vector3(0.001f, 0.001f, -0.999999f),
		Vector3(0.57735f, 0.57735f, 0.57735f),
	};
	for (const Vector3 &tn : test_normals) {
		Vector3 t, b, n;
		build_duff_onb(tn, t, b, n);
		CHECK(t.length() == doctest::Approx(1.0f).epsilon(1e-5f));
		CHECK(b.length() == doctest::Approx(1.0f).epsilon(1e-5f));
		CHECK(n.length() == doctest::Approx(1.0f).epsilon(1e-5f));
		CHECK(t.dot(b) == doctest::Approx(0.0f).epsilon(1e-5f));
		CHECK(t.dot(n) == doctest::Approx(0.0f).epsilon(1e-5f));
		CHECK(b.dot(n) == doctest::Approx(0.0f).epsilon(1e-5f));
	}

	// Verify RNM dominant directionality: 0 for uniform lighting, 1 for single-lobe directional lighting.
	auto compute_directionality = [&](float l0, float l1, float l2) -> float {
		float total = l0 + l1 + l2;
		Vector3 dom = basis[0] * l0 + basis[1] * l1 + basis[2] * l2;
		const float inv_sqrt3 = 0.57735027f;
		return CLAMP((dom.length() / total - inv_sqrt3) / (1.0f - inv_sqrt3), 0.0f, 1.0f);
	};
	CHECK(compute_directionality(1.0f, 1.0f, 1.0f) == doctest::Approx(0.0f).epsilon(1e-5f));
	CHECK(compute_directionality(0.0f, 0.0f, 2.0f) == doctest::Approx(1.0f).epsilon(1e-5f));
}

TEST_CASE("[LightmapGI] Direct BC6H HDR compression and vertical slice extraction") {
	// Two 8x8 linear HDR slices stacked vertically (8x16), representing a 2-slice lightmap atlas.
	const int slice_w = 8;
	const int slice_h = 8;
	Ref<Image> slice0 = Image::create_empty(slice_w, slice_h, false, Image::FORMAT_RGBAF);
	Ref<Image> slice1 = Image::create_empty(slice_w, slice_h, false, Image::FORMAT_RGBAF);
	slice0->fill(Color(2.5f, 1.0f, 0.25f, 1.0f));
	slice1->fill(Color(0.5f, 4.0f, 1.5f, 1.0f));

	Error err0 = slice0->_compress_from_channels(Image::COMPRESS_BPTC, Image::USED_CHANNELS_RGB, Image::COMPRESS_PROFILE_AUTOMATIC, Image::BPTC_FORCE_UNSIGNED);
	Error err1 = slice1->_compress_from_channels(Image::COMPRESS_BPTC, Image::USED_CHANNELS_RGB, Image::COMPRESS_PROFILE_AUTOMATIC, Image::BPTC_FORCE_UNSIGNED);
	if (err0 == ERR_UNAVAILABLE || err1 == ERR_UNAVAILABLE) {
		// BC6H encoder module not compiled in this build; skip compression assertions cleanly.
		return;
	}
	REQUIRE(err0 == OK);
	REQUIRE(err1 == OK);
	CHECK(slice0->get_format() == Image::FORMAT_BPTC_RGBFU);
	CHECK(slice1->get_format() == Image::FORMAT_BPTC_RGBFU);

	// 8x8 BC6H at 8 bpp (16 bytes per 4x4 block) = 4 blocks * 16 bytes = 64 bytes.
	const int expected_slice_bytes = (slice_w / 4) * (slice_h / 4) * 16;
	CHECK(slice0->get_data().size() == expected_slice_bytes);
	CHECK(slice1->get_data().size() == expected_slice_bytes);

	// Concatenate raw BC6H blocks vertically into an 8x16 atlas (matching LightmapGI::_save_and_reimport_atlas_textures).
	Vector<uint8_t> combined;
	combined.resize(expected_slice_bytes * 2);
	memcpy(combined.ptrw(), slice0->get_data().ptr(), expected_slice_bytes);
	memcpy(combined.ptrw() + expected_slice_bytes, slice1->get_data().ptr(), expected_slice_bytes);

	Ref<Image> atlas = Image::create_from_data(slice_w, slice_h * 2, false, Image::FORMAT_BPTC_RGBFU, combined);
	REQUIRE(atlas.is_valid());

	// Round-trip through DDS container in memory.
	Vector<uint8_t> dds_buf = atlas->save_dds_to_buffer();
	REQUIRE(!dds_buf.is_empty());

	Ref<Image> reloaded;
	reloaded.instantiate();
	CHECK(reloaded->load_dds_from_buffer(dds_buf) == OK);
	CHECK(reloaded->get_format() == Image::FORMAT_BPTC_RGBFU);
	CHECK(reloaded->get_width() == slice_w);
	CHECK(reloaded->get_height() == slice_h * 2);

	// Slice vertically by raw block offset (matching ResourceImporterLayeredTexture).
	const Vector<uint8_t> reloaded_data = reloaded->get_data();
	Vector<uint8_t> extracted1;
	extracted1.resize(expected_slice_bytes);
	memcpy(extracted1.ptrw(), reloaded_data.ptr() + expected_slice_bytes, expected_slice_bytes);

	Ref<Image> decoded1 = Image::create_from_data(slice_w, slice_h, false, Image::FORMAT_BPTC_RGBFU, extracted1);
	REQUIRE(decoded1->decompress() == OK);
	Color px1 = decoded1->get_pixel(2, 2);
	// Linear HDR values (> 1.0) must be preserved without [0, 1] clamping.
	CHECK(px1.r == doctest::Approx(0.5f).epsilon(0.1f));
	CHECK(px1.g == doctest::Approx(4.0f).epsilon(0.25f));
	CHECK(px1.b == doctest::Approx(1.5f).epsilon(0.15f));
}

TEST_CASE("[RenderingServer][GI] VoxelGI GPU RID getters and CompositorEffect GI suppression") {
	RenderingServer *rs = RenderingServer::get_singleton();
	REQUIRE(rs != nullptr);

	// Unallocated VoxelGI (or dummy renderer) must safely return invalid RIDs without CPU readback.
	RID vgi = rs->voxel_gi_create();
	CHECK_FALSE(rs->voxel_gi_get_octree_buffer(vgi).is_valid());
	CHECK_FALSE(rs->voxel_gi_get_data_buffer(vgi).is_valid());
	CHECK_FALSE(rs->voxel_gi_get_sdf_texture(vgi).is_valid());
	if (vgi.is_valid()) {
		rs->free_rid(vgi);
	}

	// CompositorEffect suppress_builtin_gi property and flag.
	Ref<CompositorEffect> effect;
	effect.instantiate();
	CHECK_FALSE(effect->get_suppress_builtin_gi());

	effect->set_suppress_builtin_gi(true);
	CHECK(effect->get_suppress_builtin_gi());

	effect->set_suppress_builtin_gi(false);
	CHECK_FALSE(effect->get_suppress_builtin_gi());

	CHECK(RSE::COMPOSITOR_EFFECT_FLAG_SUPPRESS_BUILTIN_GI == 32);
}

} // namespace TestLightmapGI

#endif // _3D_DISABLED
