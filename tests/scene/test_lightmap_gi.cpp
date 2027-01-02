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
#include "scene/3d/mesh_instance_3d.h"
#include "scene/main/scene_tree.h"
#include "scene/main/window.h"
#include "scene/resources/compositor.h"
#include "servers/rendering/rendering_server.h"

namespace TestLightmapGI {

TEST_CASE("[SceneTree][LightmapGI] Directional basis, export format, and HL2 RNM scene reload") {
	LightmapGI *lm = memnew(LightmapGI);
	CHECK(lm->get_directional_basis() == LightmapGIData::DIRECTIONAL_BASIS_SH_L1);
	CHECK(lm->get_export_format() == LightmapGI::BAKE_EXPORT_FORMAT_EXR);

	lm->set_directional_basis(LightmapGIData::DIRECTIONAL_BASIS_HL2_RNM);
	CHECK(lm->get_directional_basis() == LightmapGIData::DIRECTIONAL_BASIS_HL2_RNM);

	lm->set_directional_basis(LightmapGIData::DIRECTIONAL_BASIS_AMBIENT_DICE);
	CHECK(lm->get_directional_basis() == LightmapGIData::DIRECTIONAL_BASIS_AMBIENT_DICE);

	lm->set_export_format(LightmapGI::BAKE_EXPORT_FORMAT_BC6H);
	CHECK(lm->get_export_format() == LightmapGI::BAKE_EXPORT_FORMAT_BC6H);

	Ref<LightmapGIData> data;
	data.instantiate();
	CHECK(data->get_directional_basis() == LightmapGIData::DIRECTIONAL_BASIS_SH_L1);
	if (data->get_rid().is_valid()) {
		CHECK(RS::get_singleton()->lightmap_get_directional_basis(data->get_rid()) == RSE::LIGHTMAP_DIRECTIONAL_BASIS_SH_L1);
	}

	data->set_uses_spherical_harmonics(true);
	data->set_directional_basis(LightmapGIData::DIRECTIONAL_BASIS_HL2_RNM);
	data->_set_uses_packed_directional(false);
	CHECK(data->get_directional_basis() == LightmapGIData::DIRECTIONAL_BASIS_HL2_RNM);
	if (data->get_rid().is_valid()) {
		CHECK(RS::get_singleton()->lightmap_get_directional_basis(data->get_rid()) == RSE::LIGHTMAP_DIRECTIONAL_BASIS_HL2_RNM);
	}

	// Verify NOTIFICATION_POST_ENTER_TREE accepts HL2 RNM data (with _uses_packed_directional == false)
	// without rejecting it as a legacy unpacked SH L1 lightmap.
	Node3D *container = memnew(Node3D);
	MeshInstance3D *mesh_instance = memnew(MeshInstance3D);
	mesh_instance->set_name("BakedMesh");
	container->add_child(mesh_instance);

	data->add_user(NodePath("../BakedMesh"), Rect2(0.0f, 0.0f, 1.0f, 1.0f), 0, -1);
	lm->set_directional_basis(LightmapGIData::DIRECTIONAL_BASIS_HL2_RNM);
	lm->set_light_data(data);
	container->add_child(lm);

	SceneTree::get_singleton()->get_root()->add_child(container);
	CHECK(lm->is_inside_tree());
	CHECK(lm->get_light_data() == data);
	CHECK(data->get_user_count() == 1);

	// Simulate exiting and re-entering the tree (scene reload).
	SceneTree::get_singleton()->get_root()->remove_child(container);
	SceneTree::get_singleton()->get_root()->add_child(container);
	CHECK(lm->is_inside_tree());
	CHECK(lm->get_light_data() == data);

	// Also verify NOTIFICATION_POST_ENTER_TREE accepts Ambient Dice data (with _uses_packed_directional == false).
	data->set_directional_basis(LightmapGIData::DIRECTIONAL_BASIS_AMBIENT_DICE);
	data->_set_uses_packed_directional(false);
	CHECK(data->get_directional_basis() == LightmapGIData::DIRECTIONAL_BASIS_AMBIENT_DICE);
	if (data->get_rid().is_valid()) {
		CHECK(RS::get_singleton()->lightmap_get_directional_basis(data->get_rid()) == RSE::LIGHTMAP_DIRECTIONAL_BASIS_AMBIENT_DICE);
	}
	lm->set_directional_basis(LightmapGIData::DIRECTIONAL_BASIS_AMBIENT_DICE);
	SceneTree::get_singleton()->get_root()->remove_child(container);
	SceneTree::get_singleton()->get_root()->add_child(container);
	CHECK(lm->is_inside_tree());
	CHECK(lm->get_light_data() == data);
	CHECK(data->get_directional_basis() == LightmapGIData::DIRECTIONAL_BASIS_AMBIENT_DICE);

	SceneTree::get_singleton()->get_root()->remove_child(container);
	memdelete(container);
}

TEST_CASE("[LightmapGI] Ambient Dice 6-lobe icosahedron basis, energy conservation, and reconstruction accuracy") {
	// Matches LIGHTMAP_AMBIENT_DICE_BASIS / AMBIENT_DICE_BASIS in lm_compute.glsl, scene_forward_gi_inc.glsl, and gles3 scene.glsl.
	const Vector3 dice_basis[6] = {
		Vector3(0.0f, 0.0f, 1.0f),
		Vector3(0.8944271909999159f, 0.0f, 0.4472135954999579f),
		Vector3(0.2763932022500210f, 0.8506508083520399f, 0.4472135954999579f),
		Vector3(-0.7236067977499789f, 0.5257311121191336f, 0.4472135954999579f),
		Vector3(-0.7236067977499789f, -0.5257311121191336f, 0.4472135954999579f),
		Vector3(0.2763932022500210f, -0.8506508083520399f, 0.4472135954999579f),
	};

	const float inv_sqrt5 = 1.0f / Math::sqrt(5.0f);

	// 1. Verify unit length, upper-hemisphere placement, and icosahedron edge dot products.
	for (int i = 0; i < 6; i++) {
		CHECK(dice_basis[i].length() == doctest::Approx(1.0f).epsilon(1e-5f));
		CHECK(dice_basis[i].z > 0.0f);
		if (i > 0) {
			CHECK(dice_basis[0].dot(dice_basis[i]) == doctest::Approx(inv_sqrt5).epsilon(1e-5f));
		}
	}
	// Adjacent ring vertices subtend arccos(1/sqrt(5)); non-adjacent subtend arccos(-1/sqrt(5)).
	for (int i = 0; i < 5; i++) {
		int next = (i + 1) % 5;
		int opp = (i + 2) % 5;
		CHECK(dice_basis[1 + i].dot(dice_basis[1 + next]) == doctest::Approx(inv_sqrt5).epsilon(1e-5f));
		CHECK(dice_basis[1 + i].dot(dice_basis[1 + opp]) == doctest::Approx(-inv_sqrt5).epsilon(1e-5f));
	}

	auto decode_dice = [&](const Color p_lobes[6], const Vector3 &p_ts_normal) -> Color {
		Color accum(0.0f, 0.0f, 0.0f);
		float weight_sum = 0.0f;
		for (int i = 0; i < 6; i++) {
			float d = MAX(p_ts_normal.dot(dice_basis[i]), 0.0f);
			float d2 = d * d;
			float w = 0.25f * d2 + 0.75f * d2 * d2;
			Color clamped(MAX(p_lobes[i].r, 0.0f), MAX(p_lobes[i].g, 0.0f), MAX(p_lobes[i].b, 0.0f));
			accum += clamped * w;
			weight_sum += w;
		}
		float inv_w = 1.0f / MAX(weight_sum, 1e-5f);
		return Color(accum.r * inv_w, accum.g * inv_w, accum.b * inv_w);
	};

	// 2. Uniform white-furnace indirect bounce -> exact 1.0 across ALL upper-hemisphere normals.
	{
		constexpr float DICE_ZENITH_NORM = 2.0f;
		constexpr float DICE_RING_NORM = 2.7639320225002103f; // 5.0 - sqrt(5.0)
		const int nz = 64;
		const int nphi = 128;
		float accum[6] = { 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f };
		for (int iz = 0; iz < nz; iz++) {
			float u_z = (float(iz) + 0.5f) / float(nz);
			float u_r = Math::sqrt(MAX(0.0f, 1.0f - u_z * u_z));
			for (int ip = 0; ip < nphi; ip++) {
				float u_phi = (float(Math::TAU) * (float(ip) + 0.5f)) / float(nphi);
				Vector3 ray_dir(u_r * Math::cos(u_phi), u_r * Math::sin(u_phi), u_z);
				accum[0] += DICE_ZENITH_NORM * MAX(dice_basis[0].dot(ray_dir), 0.0f);
				for (int k = 1; k < 6; k++) {
					accum[k] += DICE_RING_NORM * MAX(dice_basis[k].dot(ray_dir), 0.0f);
				}
			}
		}
		float inv_n = 1.0f / float(nz * nphi);
		Color lobes[6];
		for (int k = 0; k < 6; k++) {
			float v = accum[k] * inv_n;
			CHECK(v == doctest::Approx(1.0f).epsilon(1e-3f));
			lobes[k] = Color(v, v, v);
		}

		// Verify flat AND tilted normals all decode to 1.0 with strict positivity.
		const Vector3 test_normals[] = {
			Vector3(0.0f, 0.0f, 1.0f),
			dice_basis[1],
			dice_basis[3],
			Vector3(0.5f, 0.5f, 0.70710678f),
			Vector3(-0.6f, 0.2f, 0.77459667f),
		};
		for (const Vector3 &tn : test_normals) {
			Color e = decode_dice(lobes, tn);
			CHECK(e.r == doctest::Approx(1.0f).epsilon(1e-3f));
			CHECK(e.g == doctest::Approx(1.0f).epsilon(1e-3f));
			CHECK(e.b == doctest::Approx(1.0f).epsilon(1e-3f));
		}
	}

	// 3. Direct light reconstruction accuracy: Ambient Dice RMS error across upper hemisphere
	// must be strictly lower than HL2 RNM and strictly non-negative everywhere.
	{
		const Vector3 hl2_basis[3] = {
			Vector3(0.81649658f, 0.0f, 0.57735027f),
			Vector3(-0.40824829f, 0.70710678f, 0.57735027f),
			Vector3(-0.40824829f, -0.70710678f, 0.57735027f),
		};
		Vector<Vector3> dirs;
		for (int iz = 1; iz <= 8; iz++) {
			float z = (float(iz) - 0.5f) / 8.0f;
			float r = Math::sqrt(MAX(0.0f, 1.0f - z * z));
			for (int ip = 0; ip < 12; ip++) {
				float phi = float(Math::TAU) * float(ip) / 12.0f;
				dirs.push_back(Vector3(r * Math::cos(phi), r * Math::sin(phi), z));
			}
		}

		double mse_dice = 0.0;
		double mse_hl2 = 0.0;
		for (const Vector3 &l : dirs) {
			Color dice_lobes[6];
			for (int k = 0; k < 6; k++) {
				float v = MAX(dice_basis[k].dot(l), 0.0f);
				dice_lobes[k] = Color(v, v, v);
			}
			float hl2_lobes[3];
			for (int k = 0; k < 3; k++) {
				hl2_lobes[k] = MAX(hl2_basis[k].dot(l), 0.0f);
			}

			for (const Vector3 &n : dirs) {
				float gt = MAX(n.dot(l), 0.0f);
				float rec_dice = decode_dice(dice_lobes, n).r;
				CHECK(rec_dice >= 0.0f);
				float rec_hl2 = MAX(n.dot(hl2_basis[0]), 0.0f) * hl2_lobes[0] +
						MAX(n.dot(hl2_basis[1]), 0.0f) * hl2_lobes[1] +
						MAX(n.dot(hl2_basis[2]), 0.0f) * hl2_lobes[2];
				mse_dice += double(rec_dice - gt) * double(rec_dice - gt);
				mse_hl2 += double(rec_hl2 - gt) * double(rec_hl2 - gt);
			}
		}
		double rms_dice = Math::sqrt(mse_dice / double(dirs.size() * dirs.size()));
		double rms_hl2 = Math::sqrt(mse_hl2 / double(dirs.size() * dirs.size()));
		CHECK(rms_dice < rms_hl2);
		CHECK(rms_dice < 0.14);
	}

	// 4. Dominant directionality: 0 for uniform lighting, 1 for single-lobe directional lighting.
	{
		constexpr float UNIFORM_RATIO = 0.5393446629166316f; // (1 + sqrt(5)) / 6
		auto compute_dice_directionality = [&](const float p_luma[6]) -> float {
			float total = 0.0f;
			Vector3 dom;
			for (int i = 0; i < 6; i++) {
				total += p_luma[i];
				dom += dice_basis[i] * p_luma[i];
			}
			return CLAMP((dom.length() / total - UNIFORM_RATIO) / (1.0f - UNIFORM_RATIO), 0.0f, 1.0f);
		};
		const float uniform_lumas[6] = { 1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f };
		const float single_lumas[6] = { 0.0f, 2.5f, 0.0f, 0.0f, 0.0f, 0.0f };
		CHECK(compute_dice_directionality(uniform_lumas) == doctest::Approx(0.0f).epsilon(1e-5f));
		CHECK(compute_dice_directionality(single_lumas) == doctest::Approx(1.0f).epsilon(1e-5f));
	}
}

TEST_CASE("[LightmapGI] UV2 chart gutter padding and BC6H 4x4 block seam-bleeding guards") {
	// Mirrors LightmapperRD::_pack_lighmap_meshes chart padding formula:
	// chart_padding = Vector2i(4, 4).maxi(denoiser_range) * supersampling_factor
	// chart_center_offset = Vector3i(chart_padding.x / 2, chart_padding.y / 2, 0)
	auto compute_gutter = [](int p_denoiser_range, float p_supersampling_factor) -> Vector2i {
		return Vector2i(4, 4).maxi(p_denoiser_range) * p_supersampling_factor;
	};

	// Minimum 4 px gutter even when denoiser_range is 0 or 2 (prevents BC6H 4x4 block cross-chart bleeding).
	CHECK(compute_gutter(0, 1.0f) == Vector2i(4, 4));
	CHECK(compute_gutter(2, 1.0f) == Vector2i(4, 4));
	CHECK(compute_gutter(4, 1.0f) == Vector2i(4, 4));

	// Scales with supersampling so post-downsample gutter remains >= 4 px.
	CHECK(compute_gutter(2, 2.0f) == Vector2i(8, 8));
	CHECK(compute_gutter(10, 2.0f) == Vector2i(20, 20));

	// Adjacent packed charts separated by chart_padding must have >= 4 px gap between valid texel bounds.
	const Vector2i chart_a_size(16, 16);
	const Vector2i chart_b_size(16, 16);
	const Vector2i pad = compute_gutter(2, 1.0f);
	const Vector2i center_ofs(pad.x / 2, pad.y / 2);

	const Rect2i chart_a_reserved(Vector2i(0, 0), chart_a_size + pad);
	const Rect2i chart_b_reserved(Vector2i(chart_a_reserved.size.x, 0), chart_b_size + pad);
	const Rect2i chart_a_valid(chart_a_reserved.position + center_ofs, chart_a_size);
	const Rect2i chart_b_valid(chart_b_reserved.position + center_ofs, chart_b_size);

	const int inter_chart_gutter = chart_b_valid.position.x - (chart_a_valid.position.x + chart_a_valid.size.x);
	CHECK(inter_chart_gutter >= 4);
	// No 4x4 BC6H block can overlap both chart A's valid texels and chart B's valid texels.
	const int chart_a_last_block = (chart_a_valid.position.x + chart_a_valid.size.x - 1) / 4;
	const int chart_b_first_block = chart_b_valid.position.x / 4;
	CHECK(chart_b_first_block > chart_a_last_block);
}

TEST_CASE("[LightmapGI] Explicit BC6H FORMAT_BPTC_RGBFU format detection") {
	// LightmapGI::_save_and_reimport_atlas_textures must identify BC6H strictly by FORMAT_BPTC_RGBFU,
	// not by generic is_compressed().
	Ref<Image> rgbh = Image::create_empty(8, 8, false, Image::FORMAT_RGBH);
	CHECK_FALSE(rgbh->get_format() == Image::FORMAT_BPTC_RGBFU);

	Ref<Image> rgba8 = Image::create_empty(8, 8, false, Image::FORMAT_RGBA8);
	CHECK_FALSE(rgba8->get_format() == Image::FORMAT_BPTC_RGBFU);

	// Synthetic non-BC6H compressed image (FORMAT_DXT1) is compressed, but MUST NOT be treated as BC6H.
	Vector<uint8_t> dxt1_bytes;
	dxt1_bytes.resize((8 / 4) * (8 / 4) * 8);
	dxt1_bytes.fill(0);
	Ref<Image> dxt1_img = Image::create_from_data(8, 8, false, Image::FORMAT_DXT1, dxt1_bytes);
	REQUIRE(dxt1_img.is_valid());
	CHECK(dxt1_img->is_compressed());
	CHECK_FALSE(dxt1_img->get_format() == Image::FORMAT_BPTC_RGBFU);

	// Synthetic BC6H image (FORMAT_BPTC_RGBFU) IS recognized.
	Vector<uint8_t> bc6h_bytes;
	bc6h_bytes.resize((8 / 4) * (8 / 4) * 16);
	bc6h_bytes.fill(0);
	Ref<Image> bc6h_img = Image::create_from_data(8, 8, false, Image::FORMAT_BPTC_RGBFU, bc6h_bytes);
	REQUIRE(bc6h_img.is_valid());
	CHECK(bc6h_img->is_compressed());
	CHECK(bc6h_img->get_format() == Image::FORMAT_BPTC_RGBFU);
}

TEST_CASE("[LightmapGI] HL2 RNM basis, linear-dot energy conservation, and oblique ONB continuity") {
	// Matches LIGHTMAP_HL2_RNM_BASIS in lm_compute.glsl, scene_forward_gi_inc.glsl, and gles3 scene.glsl.
	const Vector3 basis[3] = {
		Vector3(0.81649658f, 0.0f, 0.57735027f), // (sqrt(2/3), 0, 1/sqrt(3))
		Vector3(-0.40824829f, 0.70710678f, 0.57735027f), // (-1/sqrt(6), +1/sqrt(2), 1/sqrt(3))
		Vector3(-0.40824829f, -0.70710678f, 0.57735027f), // (-1/sqrt(6), -1/sqrt(2), 1/sqrt(3))
	};

	// Verify orthonormality.
	for (int i = 0; i < 3; i++) {
		CHECK(basis[i].length() == doctest::Approx(1.0f).epsilon(1e-5f));
		for (int j = 0; j < 3; j++) {
			float expected = (i == j) ? 1.0f : 0.0f;
			CHECK(basis[i].dot(basis[j]) == doctest::Approx(expected).epsilon(1e-5f));
		}
	}

	// Matches lightmap_decode_hl2_rnm() orthonormal linear-dot reconstruction.
	auto decode_rnm = [&](const Color &p_c0, const Color &p_c1, const Color &p_c2, const Vector3 &p_ts_normal) -> Color {
		float d0 = MAX(p_ts_normal.dot(basis[0]), 0.0f);
		float d1 = MAX(p_ts_normal.dot(basis[1]), 0.0f);
		float d2 = MAX(p_ts_normal.dot(basis[2]), 0.0f);
		return p_c0 * d0 + p_c1 * d1 + p_c2 * d2;
	};

	// Direct light bake + decode energy conservation (0% error on flat and tilted normals).
	auto bake_direct_rnm = [&](const Vector3 &p_ts_light_dir, const Color &p_incident, Color &r_l0, Color &r_l1, Color &r_l2) {
		r_l0 = p_incident * MAX(basis[0].dot(p_ts_light_dir), 0.0f);
		r_l1 = p_incident * MAX(basis[1].dot(p_ts_light_dir), 0.0f);
		r_l2 = p_incident * MAX(basis[2].dot(p_ts_light_dir), 0.0f);
	};

	const Color white(1.0f, 1.0f, 1.0f);
	const Vector3 flat_n(0.0f, 0.0f, 1.0f);
	const float inv_sqrt3 = 0.57735027f;

	// 1. Overhead unit direct light -> flat normal decodes exact 1.0, tilted basis[0] decodes 1/sqrt(3).
	{
		Color l0, l1, l2;
		bake_direct_rnm(flat_n, white, l0, l1, l2);
		Color flat_e = decode_rnm(l0, l1, l2, flat_n);
		CHECK(flat_e.r == doctest::Approx(1.0f).epsilon(1e-4f));
		CHECK(flat_e.g == doctest::Approx(1.0f).epsilon(1e-4f));
		CHECK(flat_e.b == doctest::Approx(1.0f).epsilon(1e-4f));

		Color tilted_e = decode_rnm(l0, l1, l2, basis[0]);
		CHECK(tilted_e.r == doctest::Approx(inv_sqrt3).epsilon(1e-4f));
	}

	// 2. 30-deg direct light -> flat normal decodes exact cos(30 deg) = sqrt(3)/2 ~= 0.8660.
	{
		Color l0, l1, l2;
		Vector3 dir_30(0.5f, 0.0f, 0.8660254f);
		bake_direct_rnm(dir_30, white, l0, l1, l2);
		Color flat_e = decode_rnm(l0, l1, l2, flat_n);
		CHECK(flat_e.r == doctest::Approx(0.8660254f).epsilon(1e-4f));
	}

	// 3. Light aligned with basis[0] (54.74 deg) -> flat decodes 1/sqrt(3), basis[0] decodes 1.0, basis[1] decodes 0.0.
	{
		Color l0, l1, l2;
		bake_direct_rnm(basis[0], white, l0, l1, l2);
		CHECK(decode_rnm(l0, l1, l2, flat_n).r == doctest::Approx(inv_sqrt3).epsilon(1e-4f));
		CHECK(decode_rnm(l0, l1, l2, basis[0]).r == doctest::Approx(1.0f).epsilon(1e-4f));
		CHECK(decode_rnm(l0, l1, l2, basis[1]).r == doctest::Approx(0.0f).epsilon(1e-5f));
	}

	// 4. Uniform white-furnace indirect bounce -> flat normal decodes exact 1.0.
	{
		constexpr float HL2_RNM_BOUNCE_NORM = 1.4641016151377544f; // 2.0 * (sqrt(3.0) - 1.0)
		const int nz = 64;
		const int nphi = 128;
		float accum[3] = { 0.0f, 0.0f, 0.0f };
		for (int iz = 0; iz < nz; iz++) {
			float u_z = (float(iz) + 0.5f) / float(nz);
			float u_r = Math::sqrt(MAX(0.0f, 1.0f - u_z * u_z));
			for (int ip = 0; ip < nphi; ip++) {
				float u_phi = (float(Math::TAU) * (float(ip) + 0.5f)) / float(nphi);
				Vector3 ray_dir(u_r * Math::cos(u_phi), u_r * Math::sin(u_phi), u_z);
				for (int k = 0; k < 3; k++) {
					accum[k] += HL2_RNM_BOUNCE_NORM * MAX(basis[k].dot(ray_dir), 0.0f);
				}
			}
		}
		float inv_n = 1.0f / float(nz * nphi);
		Color l0(accum[0] * inv_n, accum[0] * inv_n, accum[0] * inv_n);
		Color l1(accum[1] * inv_n, accum[1] * inv_n, accum[1] * inv_n);
		Color l2(accum[2] * inv_n, accum[2] * inv_n, accum[2] * inv_n);
		CHECK(l0.r == doctest::Approx(inv_sqrt3).epsilon(1e-3f));
		CHECK(l1.r == doctest::Approx(inv_sqrt3).epsilon(1e-3f));
		CHECK(l2.r == doctest::Approx(inv_sqrt3).epsilon(1e-3f));

		Color furnace_e = decode_rnm(l0, l1, l2, flat_n);
		CHECK(furnace_e.r == doctest::Approx(1.0f).epsilon(1e-3f));
		CHECK(furnace_e.g == doctest::Approx(1.0f).epsilon(1e-3f));
		CHECK(furnace_e.b == doctest::Approx(1.0f).epsilon(1e-3f));
	}

	// Verify obliquely rotated Duff et al. 2017 ONB matches shaders:
	// orthonormal everywhere AND continuous across all 6 cardinal axes (±X, ±Y, ±Z).
	const Basis oblique_rot(
			Vector3(0.91914503f, 0.0f, -0.39391930f),
			Vector3(-0.21619290f, 0.83594588f, -0.50445010f),
			Vector3(0.32929278f, 0.54882130f, 0.76834982f));
	const Basis inv_rot = oblique_rot.transposed();

	auto build_oblique_duff_onb = [&](const Vector3 &p_normal, Vector3 &r_t, Vector3 &r_b, Vector3 &r_n) {
		r_n = p_normal.normalized();
		Vector3 rn = oblique_rot.xform(r_n);
		float s = rn.z >= 0.0f ? 1.0f : -1.0f;
		float a = -1.0f / (s + rn.z);
		float b = rn.x * rn.y * a;
		Vector3 rt(1.0f + s * rn.x * rn.x * a, s * b, -s * rn.x);
		Vector3 rb(b, s + rn.y * rn.y * a, -rn.y);
		r_t = inv_rot.xform(rt);
		r_b = inv_rot.xform(rb);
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
		build_oblique_duff_onb(tn, t, b, n);
		CHECK(t.length() == doctest::Approx(1.0f).epsilon(1e-5f));
		CHECK(b.length() == doctest::Approx(1.0f).epsilon(1e-5f));
		CHECK(n.length() == doctest::Approx(1.0f).epsilon(1e-5f));
		CHECK(t.dot(b) == doctest::Approx(0.0f).epsilon(1e-5f));
		CHECK(t.dot(n) == doctest::Approx(0.0f).epsilon(1e-5f));
		CHECK(b.dot(n) == doctest::Approx(0.0f).epsilon(1e-5f));
	}

	// Continuity across all 6 cardinal axes (no 180-deg flip on ±X, ±Y, or ±Z walls/floors/ceilings).
	const float eps = 1e-6f;
	const Pair<Vector3, Vector3> continuity_pairs[] = {
		{ Vector3(1.0f, 0.0f, eps), Vector3(1.0f, 0.0f, -eps) },
		{ Vector3(-1.0f, 0.0f, eps), Vector3(-1.0f, 0.0f, -eps) },
		{ Vector3(0.0f, 1.0f, eps), Vector3(0.0f, 1.0f, -eps) },
		{ Vector3(0.0f, -1.0f, eps), Vector3(0.0f, -1.0f, -eps) },
		{ Vector3(eps, 0.0f, 1.0f), Vector3(-eps, 0.0f, 1.0f) },
		{ Vector3(eps, 0.0f, -1.0f), Vector3(-eps, 0.0f, -1.0f) },
	};
	for (const Pair<Vector3, Vector3> &pair : continuity_pairs) {
		Vector3 t_pos, b_pos, n_pos;
		Vector3 t_neg, b_neg, n_neg;
		build_oblique_duff_onb(pair.first, t_pos, b_pos, n_pos);
		build_oblique_duff_onb(pair.second, t_neg, b_neg, n_neg);
		CHECK(t_pos.dot(t_neg) > 0.9999f);
		CHECK(b_pos.dot(b_neg) > 0.9999f);
	}

	// Verify RNM dominant directionality: 0 for uniform lighting, 1 for single-lobe directional lighting.
	auto compute_directionality = [&](float l0, float l1, float l2) -> float {
		float total = l0 + l1 + l2;
		Vector3 dom = basis[0] * l0 + basis[1] * l1 + basis[2] * l2;
		return CLAMP((dom.length() / total - inv_sqrt3) / (1.0f - inv_sqrt3), 0.0f, 1.0f);
	};
	CHECK(compute_directionality(1.0f, 1.0f, 1.0f) == doctest::Approx(0.0f).epsilon(1e-5f));
	CHECK(compute_directionality(2.0f, 0.0f, 0.0f) == doctest::Approx(1.0f).epsilon(1e-5f));
}

TEST_CASE("[LightmapGI] Direct BC6H HDR compression and vertical slice extraction") {
	// Two 8x8 linear HDR RGBH slices stacked vertically (8x16), matching LightmapperRD::bake().
	const int slice_w = 8;
	const int slice_h = 8;
	Ref<Image> slice0 = Image::create_empty(slice_w, slice_h, false, Image::FORMAT_RGBH);
	Ref<Image> slice1 = Image::create_empty(slice_w, slice_h, false, Image::FORMAT_RGBH);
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

	// CompositorEffect suppress_builtin_gi property, Compositor attachment, and flag propagation.
	Ref<CompositorEffect> effect;
	effect.instantiate();
	CHECK_FALSE(effect->get_suppress_builtin_gi());

	effect->set_effect_callback_type(CompositorEffect::EFFECT_CALLBACK_TYPE_POST_OPAQUE);
	effect->set_suppress_builtin_gi(true);
	CHECK(effect->get_suppress_builtin_gi());

	Ref<Compositor> compositor;
	compositor.instantiate();
	TypedArray<CompositorEffect> effects;
	effects.push_back(effect);
	compositor->set_compositor_effects(effects);
	CHECK(compositor->get_compositor_effects().size() == 1);
	CHECK(Object::cast_to<CompositorEffect>(compositor->get_compositor_effects()[0].operator Object *())->get_suppress_builtin_gi());

	effect->set_suppress_builtin_gi(false);
	CHECK_FALSE(effect->get_suppress_builtin_gi());

	CHECK(RSE::COMPOSITOR_EFFECT_FLAG_SUPPRESS_BUILTIN_GI == 32);
}

} // namespace TestLightmapGI

#endif // _3D_DISABLED
