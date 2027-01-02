/**************************************************************************/
/*  cluster_builder_rd.cpp                                                */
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

#include "cluster_builder_rd.h"

#include "servers/rendering/renderer_rd/uniform_set_cache_rd.h"
#include "servers/rendering/rendering_device.h"
#include "servers/rendering/rendering_server_globals.h" // IWYU pragma: keep. RENDER_TIMESTAMP macro uses RSG.

ClusterBuilderSharedDataRD::ClusterBuilderSharedDataRD() {
	RenderingDevice *rd = RD::get_singleton();

	{
		Vector<String> variants;
		variants.push_back("");
		variants.push_back("\n#define USE_NORMAL_ROUGHNESS\n");
		variants.push_back("\n#define USE_MSAA\n");
		variants.push_back("\n#define USE_MSAA\n#define USE_NORMAL_ROUGHNESS\n");

		cluster_mark.shader_rd.initialize(variants);
		cluster_mark.shader_version = cluster_mark.shader_rd.version_create();
		for (int i = 0; i < ClusterMark::VARIANT_MAX; i++) {
			cluster_mark.shaders[i] = cluster_mark.shader_rd.version_get_shader(cluster_mark.shader_version, i);
			cluster_mark.pipelines[i] = rd->compute_pipeline_create(cluster_mark.shaders[i]);
		}
	}

	{
		Vector<String> variants;
		variants.push_back("");
		cluster_compact.shader_rd.initialize(variants);
		cluster_compact.shader_version = cluster_compact.shader_rd.version_create();
		cluster_compact.shader = cluster_compact.shader_rd.version_get_shader(cluster_compact.shader_version, 0);
		cluster_compact.pipeline = rd->compute_pipeline_create(cluster_compact.shader);
	}

	{
		Vector<String> variants;
		variants.push_back("");
		variants.push_back("\n#define MODE_SPARSE\n");
		cluster_cull.shader_rd.initialize(variants);
		cluster_cull.shader_version = cluster_cull.shader_rd.version_create();
		for (int i = 0; i < ClusterCull::VARIANT_MAX; i++) {
			cluster_cull.shaders[i] = cluster_cull.shader_rd.version_get_shader(cluster_cull.shader_version, i);
			cluster_cull.pipelines[i] = rd->compute_pipeline_create(cluster_cull.shaders[i]);
		}
	}

	{
		Vector<String> versions;
		versions.push_back("");
		cluster_debug.cluster_debug_shader.initialize(versions);
		cluster_debug.shader_version = cluster_debug.cluster_debug_shader.version_create();
		cluster_debug.shader = cluster_debug.cluster_debug_shader.version_get_shader(cluster_debug.shader_version, 0);
		cluster_debug.shader_pipeline = rd->compute_pipeline_create(cluster_debug.shader);
	}
}

ClusterBuilderSharedDataRD::~ClusterBuilderSharedDataRD() {
	cluster_mark.shader_rd.version_free(cluster_mark.shader_version);
	cluster_compact.shader_rd.version_free(cluster_compact.shader_version);
	cluster_cull.shader_rd.version_free(cluster_cull.shader_version);
	cluster_debug.cluster_debug_shader.version_free(cluster_debug.shader_version);
}

/////////////////////////////
// Pure CPU math helpers (matching cluster_math_inc.glsl)

void ClusterBuilderRD::compute_slice_params(float p_z_near, float p_z_far, bool p_orthogonal, float &r_z_scale, float &r_z_offset, bool &r_use_exponential) {
	if (p_orthogonal) {
		float far_eff = MAX(p_z_far, 1e-4f);
		r_z_scale = float(CLUSTER_Z_SLICES) / far_eff;
		r_z_offset = 0.0f;
		r_use_exponential = false;
	} else {
		float near_eff = MAX(p_z_near, EFFECTIVE_NEAR_MIN);
		float far_eff = MAX(p_z_far, near_eff + 0.01f);
		float inv_log_ratio = float(CLUSTER_Z_SLICES) / Math::log(far_eff / near_eff);
		r_z_scale = inv_log_ratio;
		r_z_offset = -Math::log(near_eff) * inv_log_ratio;
		r_use_exponential = true;
	}
}

uint32_t ClusterBuilderRD::compute_z_slice(float p_depth, float p_z_scale, float p_z_offset, bool p_use_exponential) {
	float slice_f = p_use_exponential ? (Math::log(MAX(p_depth, 1e-6f)) * p_z_scale + p_z_offset) : (p_depth * p_z_scale + p_z_offset);
	return uint32_t(CLAMP(Math::floor(slice_f), 0.0f, float(CLUSTER_Z_SLICES - 1)));
}

float ClusterBuilderRD::compute_depth_from_slice(uint32_t p_slice, float p_z_scale, float p_z_offset, float p_z_far, bool p_use_exponential) {
	if (p_slice == 0) {
		return 0.0f;
	}
	if (p_slice >= CLUSTER_Z_SLICES) {
		return p_z_far;
	}
	if (p_use_exponential) {
		return Math::exp((float(p_slice) - p_z_offset) / p_z_scale);
	}
	return (float(p_slice) - p_z_offset) / p_z_scale;
}

uint32_t ClusterBuilderRD::quantize_normal_54(const Vector3 &p_normal) {
	Vector3 a = p_normal.abs();
	uint32_t face = 0;
	float u = 0.0f;
	float v = 0.0f;
	if (a.x >= a.y && a.x >= a.z) {
		float inv = 1.0f / MAX(a.x, 1e-6f);
		face = (p_normal.x >= 0.0f) ? 0u : 1u;
		u = p_normal.y * inv;
		v = p_normal.z * inv;
	} else if (a.y >= a.z) {
		float inv = 1.0f / MAX(a.y, 1e-6f);
		face = (p_normal.y >= 0.0f) ? 2u : 3u;
		u = p_normal.x * inv;
		v = p_normal.z * inv;
	} else {
		float inv = 1.0f / MAX(a.z, 1e-6f);
		face = (p_normal.z >= 0.0f) ? 4u : 5u;
		u = p_normal.x * inv;
		v = p_normal.y * inv;
	}

	uint32_t iu = uint32_t(CLAMP(Math::floor((u * 0.5f + 0.5f) * 3.0f), 0.0f, 2.0f));
	uint32_t iv = uint32_t(CLAMP(Math::floor((v * 0.5f + 0.5f) * 3.0f), 0.0f, 2.0f));
	return face * 9u + iv * 3u + iu;
}

static Vector3 _bin54_face_dir(uint32_t p_face, float p_u, float p_v) {
	Vector3 d;
	switch (p_face) {
		case 0:
			d = Vector3(1.0f, p_u, p_v);
			break;
		case 1:
			d = Vector3(-1.0f, p_u, p_v);
			break;
		case 2:
			d = Vector3(p_u, 1.0f, p_v);
			break;
		case 3:
			d = Vector3(p_u, -1.0f, p_v);
			break;
		case 4:
			d = Vector3(p_u, p_v, 1.0f);
			break;
		default:
			d = Vector3(p_u, p_v, -1.0f);
			break;
	}
	return d.normalized();
}

void ClusterBuilderRD::build_normal_cone_54(uint32_t p_mask_lo, uint32_t p_mask_hi, Vector3 &r_axis, float &r_sin_half_angle) {
	uint32_t m0 = p_mask_lo;
	uint32_t m1 = p_mask_hi & 0x3FFFFFu;
	if ((m0 | m1) == 0) {
		r_axis = Vector3(0.0f, 0.0f, 1.0f);
		r_sin_half_angle = 1.0f;
		return;
	}

	constexpr float cell_step = 2.0f / 3.0f;
	constexpr float cell_half = 1.0f / 3.0f;
	Vector3 axis_sum(0.0f, 0.0f, 0.0f);

	for (uint32_t b = 0; b < NORMAL_CONE_BINS; b++) {
		bool set = (b < 32) ? ((m0 & (1u << b)) != 0) : ((m1 & (1u << (b - 32))) != 0);
		if (!set) {
			continue;
		}
		uint32_t face = b / 9u;
		uint32_t rem = b - face * 9u;
		uint32_t iv = rem / 3u;
		uint32_t iu = rem - iv * 3u;
		float u = -1.0f + float(iu) * cell_step + cell_half;
		float v = -1.0f + float(iv) * cell_step + cell_half;
		axis_sum += _bin54_face_dir(face, u, v);
	}

	float sum_len_sq = axis_sum.length_squared();
	if (sum_len_sq < 1e-6f) {
		r_axis = Vector3(0.0f, 0.0f, 1.0f);
		r_sin_half_angle = 1.0f;
		return;
	}

	Vector3 axis = axis_sum / Math::sqrt(sum_len_sq);
	float min_cos = 1.0f;

	for (uint32_t b = 0; b < NORMAL_CONE_BINS; b++) {
		bool set = (b < 32) ? ((m0 & (1u << b)) != 0) : ((m1 & (1u << (b - 32))) != 0);
		if (!set) {
			continue;
		}
		uint32_t face = b / 9u;
		uint32_t rem = b - face * 9u;
		uint32_t iv = rem / 3u;
		uint32_t iu = rem - iv * 3u;
		float u0 = -1.0f + float(iu) * cell_step;
		float v0 = -1.0f + float(iv) * cell_step;
		float u1 = u0 + cell_step;
		float v1 = v0 + cell_step;
		min_cos = MIN(min_cos, axis.dot(_bin54_face_dir(face, u0, v0)));
		min_cos = MIN(min_cos, axis.dot(_bin54_face_dir(face, u1, v0)));
		min_cos = MIN(min_cos, axis.dot(_bin54_face_dir(face, u0, v1)));
		min_cos = MIN(min_cos, axis.dot(_bin54_face_dir(face, u1, v1)));
	}

	float half_angle = Math::acos(CLAMP(min_cos, -1.0f, 1.0f)) + NORMAL_CONE_MARGIN_RAD;
	r_axis = axis;
	if (half_angle >= NORMAL_CONE_MAX_HALF_ANGLE_RAD) {
		r_sin_half_angle = 1.0f;
	} else {
		r_sin_half_angle = Math::sin(half_angle);
	}
}

static bool _sphere_intersects_aabb(const Vector3 &p_center, float p_radius, const Vector3 &p_aabb_min, const Vector3 &p_aabb_max) {
	Vector3 closest(
			CLAMP(p_center.x, p_aabb_min.x, p_aabb_max.x),
			CLAMP(p_center.y, p_aabb_min.y, p_aabb_max.y),
			CLAMP(p_center.z, p_aabb_min.z, p_aabb_max.z));
	return (p_center - closest).length_squared() <= p_radius * p_radius;
}

bool ClusterBuilderRD::test_spot_cone_aabb(const Vector3 &p_apex, const Vector3 &p_dir, float p_range, float p_cos_half_angle, float p_sin_half_angle, const Vector3 &p_aabb_min, const Vector3 &p_aabb_max) {
	if (!_sphere_intersects_aabb(p_apex, p_range, p_aabb_min, p_aabb_max)) {
		return false;
	}

	Vector3 min_along_dir(
			p_dir.x > 0.0f ? p_aabb_min.x : p_aabb_max.x,
			p_dir.y > 0.0f ? p_aabb_min.y : p_aabb_max.y,
			p_dir.z > 0.0f ? p_aabb_min.z : p_aabb_max.z);
	if ((min_along_dir - p_apex).dot(p_dir) > p_range) {
		return false;
	}

	Vector3 c = (p_aabb_min + p_aabb_max) * 0.5f;
	float r = (p_aabb_max - p_aabb_min).length() * 0.5f;
	Vector3 v = c - p_apex;
	float v_len_sq = v.length_squared();
	float v1 = v.dot(p_dir);
	float perp_sq = MAX(v_len_sq - v1 * v1, 0.0f);

	if (p_cos_half_angle >= 0.0f) {
		Vector3 max_along_dir(
				p_dir.x > 0.0f ? p_aabb_max.x : p_aabb_min.x,
				p_dir.y > 0.0f ? p_aabb_max.y : p_aabb_min.y,
				p_dir.z > 0.0f ? p_aabb_max.z : p_aabb_min.z);
		if ((max_along_dir - p_apex).dot(p_dir) < 0.0f) {
			return false;
		}

		float dist_closest = p_cos_half_angle * Math::sqrt(perp_sq) - v1 * p_sin_half_angle;
		if (dist_closest > r) {
			return false;
		}
		if (v1 < -r * p_sin_half_angle && v_len_sq > r * r) {
			return false;
		}
	} else {
		float v1_c = -v1;
		float cos_c = -p_cos_half_angle;
		if (v1_c > r && (cos_c * Math::sqrt(perp_sq) - v1_c * p_sin_half_angle) < -r) {
			return false;
		}
	}

	return true;
}

bool ClusterBuilderRD::test_obb_aabb(const Vector3 &p_center, float p_bound_radius, const Vector3 &p_ax, const Vector3 &p_ay, const Vector3 &p_az, const Vector3 &p_extents, const Vector3 &p_aabb_min, const Vector3 &p_aabb_max) {
	if (!_sphere_intersects_aabb(p_center, p_bound_radius, p_aabb_min, p_aabb_max)) {
		return false;
	}

	Vector3 aabb_center = (p_aabb_min + p_aabb_max) * 0.5f;
	Vector3 aabb_ext = (p_aabb_max - p_aabb_min) * 0.5f;
	Vector3 t = p_center - aabb_center;

	Vector3 obb_proj_on_aabb = p_ax.abs() * p_extents.x + p_ay.abs() * p_extents.y + p_az.abs() * p_extents.z;
	if (Math::abs(t.x) > aabb_ext.x + obb_proj_on_aabb.x ||
			Math::abs(t.y) > aabb_ext.y + obb_proj_on_aabb.y ||
			Math::abs(t.z) > aabb_ext.z + obb_proj_on_aabb.z) {
		return false;
	}

	if (Math::abs(t.dot(p_ax)) > p_extents.x + aabb_ext.dot(p_ax.abs())) {
		return false;
	}
	if (Math::abs(t.dot(p_ay)) > p_extents.y + aabb_ext.dot(p_ay.abs())) {
		return false;
	}
	if (Math::abs(t.dot(p_az)) > p_extents.z + aabb_ext.dot(p_az.abs())) {
		return false;
	}

	return true;
}

bool ClusterBuilderRD::test_light_behind_normal_cone(const Vector3 &p_light_pos, float p_proj_bias, float p_dist_bias, const Vector3 &p_aabb_min, const Vector3 &p_aabb_max, const Vector3 &p_cone_axis, float p_cone_sin_half_angle) {
	if (p_cone_sin_half_angle >= 0.999f) {
		return false;
	}

	Vector3 min_corner(
			p_cone_axis.x > 0.0f ? p_aabb_min.x : p_aabb_max.x,
			p_cone_axis.y > 0.0f ? p_aabb_min.y : p_aabb_max.y,
			p_cone_axis.z > 0.0f ? p_aabb_min.z : p_aabb_max.z);
	float max_proj = (p_light_pos - min_corner).dot(p_cone_axis) + p_proj_bias;
	if (max_proj >= 0.0f) {
		return false;
	}

	Vector3 far_delta(
			MAX(Math::abs(p_light_pos.x - p_aabb_min.x), Math::abs(p_light_pos.x - p_aabb_max.x)),
			MAX(Math::abs(p_light_pos.y - p_aabb_min.y), Math::abs(p_light_pos.y - p_aabb_max.y)),
			MAX(Math::abs(p_light_pos.z - p_aabb_min.z), Math::abs(p_light_pos.z - p_aabb_max.z)));
	float max_dist = far_delta.length() + p_dist_bias;
	return max_proj < -p_cone_sin_half_angle * max_dist;
}

float ClusterBuilderRD::encode_decal_bound_radius(float p_bound_radius, bool p_modifies_normal) {
	float r = MAX(p_bound_radius, 0.0f);
	if (p_modifies_normal) {
		return -MAX(r, 1e-6f);
	}
	return r;
}

bool ClusterBuilderRD::decal_bound_radius_modifies_normal(float p_encoded_radius) {
	return p_encoded_radius < 0.0f;
}

ClusterBuilderRD::ClusterFilterDecision ClusterBuilderRD::resolve_filter_decision(const ClusterFilterConfig &p_config) {
	ClusterFilterDecision decision;

	// Depth-filtered sparse cluster compaction requires a mono main-view depth prepass and at least
	// one fragment-lit opaque consumer. Under a partial Tier 0 depth prepass, sparse compaction runs
	// on Tier 0 depth (when Tier 0 opaque consumers exist) while Tiers 1-3 use the unfiltered buffer.
	// Multiview, reflection probes, and global force_vertex_shading always take the unfiltered path.
	const bool prepass_has_depth_consumers = p_config.use_partial_depth_prepass ? p_config.has_tier0_prepass_elements : p_config.has_opaque_non_vertex_lighting;
	decision.use_depth_cluster_filtering = !p_config.is_multiview &&
			!p_config.is_reflection_probe &&
			p_config.has_depth_prepass &&
			p_config.has_render_buffer_data &&
			!p_config.force_vertex_shading &&
			prepass_has_depth_consumers;

	// 54-bin normal-cone culling runs whenever sparse depth compaction is active, a prepass
	// normal-roughness buffer is available, and at least one fragment-lit opaque surface is
	// normal-cone-compatible. Decals are handled per-cluster in cluster_cull.glsl, and
	// cone-incompatible materials (RIM/toon/SSS/backlight/clearcoat/custom-light) fall back
	// per-material to the unfiltered cluster buffer.
	decision.use_normal_cone_culling = decision.use_depth_cluster_filtering &&
			p_config.has_normal_roughness &&
			p_config.has_opaque_normal_cone_compatible;

	if (decision.use_depth_cluster_filtering) {
		decision.fallback_for_normal_cone_incompatible = decision.use_normal_cone_culling && p_config.has_opaque_normal_cone_incompatible;
		decision.fallback_for_vertex_lighting = p_config.has_opaque_vertex_lighting;
		decision.fallback_for_non_tier0 = p_config.use_partial_depth_prepass && p_config.has_non_tier0_opaque_elements;
		decision.opaque_needs_unfiltered_fallback = decision.fallback_for_normal_cone_incompatible ||
				decision.fallback_for_vertex_lighting ||
				decision.fallback_for_non_tier0;
	}

	// Unfiltered frustum clusters are required whenever sparse depth filtering is off, when
	// transparent or volumetric-fog passes need full-frustum clusters, or when any opaque surface
	// requires a conservative per-material / non-Tier-0 fallback.
	decision.build_unfiltered_clusters = !decision.use_depth_cluster_filtering ||
			decision.opaque_needs_unfiltered_fallback ||
			p_config.has_alpha_elements ||
			p_config.using_volumetric_fog;

	return decision;
}

/////////////////////////////

void ClusterBuilderRD::_clear() {
	if (cluster_buffer.is_null()) {
		return;
	}

	RenderingDevice *rd = RD::get_singleton();
	rd->free_rid(cluster_buffer);
	rd->free_rid(opaque_cluster_buffer);
	rd->free_rid(element_buffer);
	rd->free_rid(tile_occupancy_buffer);
	rd->free_rid(cluster_normal_mask_buffer);
	rd->free_rid(active_clusters_buffer);
	rd->free_rid(active_cluster_cones_buffer);
	rd->free_rid(indirect_dispatch_buffer);

	cluster_buffer = RID();
	opaque_cluster_buffer = RID();
	element_buffer = RID();
	tile_occupancy_buffer = RID();
	cluster_normal_mask_buffer = RID();
	active_clusters_buffer = RID();
	active_cluster_cones_buffer = RID();
	indirect_dispatch_buffer = RID();

	memfree(render_elements);
	render_elements = nullptr;
	render_element_max = 0;
	render_element_count = 0;

	mark_set0_uniform_set = RID();
	compact_uniform_set = RID();
	cull_frustum_uniform_set = RID();
	cull_sparse_uniform_set = RID();
	debug_uniform_set = RID();
	debug_opaque_uniform_set = RID();
	has_opaque_cluster_buffer = false;
}

void ClusterBuilderRD::setup(Size2i p_screen_size, uint32_t p_max_elements, RID p_depth_buffer, RID p_depth_buffer_sampler, RID p_color_buffer) {
	ERR_FAIL_COND(p_max_elements == 0);
	ERR_FAIL_COND(p_screen_size.x < 1);
	ERR_FAIL_COND(p_screen_size.y < 1);

	_clear();

	RenderingDevice *rd = RD::get_singleton();

	screen_size = p_screen_size;
	cluster_screen_size.width = Math::division_round_up((uint32_t)p_screen_size.width, cluster_size);
	cluster_screen_size.height = Math::division_round_up((uint32_t)p_screen_size.height, cluster_size);

	max_elements_by_type = p_max_elements;
	if (max_elements_by_type % 32) { // Needs to be aligned to 32.
		max_elements_by_type += 32 - (max_elements_by_type % 32);
	}

	uint32_t tile_count = uint32_t(cluster_screen_size.x) * uint32_t(cluster_screen_size.y);
	uint32_t total_3d_clusters = tile_count * CLUSTER_Z_SLICES;

	cluster_buffer_size = tile_count * (max_elements_by_type / 32 + CLUSTER_Z_SLICES) * ELEMENT_TYPE_MAX * sizeof(uint32_t);
	render_element_max = max_elements_by_type * ELEMENT_TYPE_MAX;

	cluster_buffer = rd->storage_buffer_create(cluster_buffer_size);
	opaque_cluster_buffer = rd->storage_buffer_create(cluster_buffer_size);

	render_elements = static_cast<RenderElementData *>(memalloc(sizeof(RenderElementData) * render_element_max));
	render_element_count = 0;

	element_buffer = rd->storage_buffer_create(sizeof(RenderElementData) * render_element_max);

	tile_occupancy_buffer_size = tile_count * sizeof(uint32_t);
	tile_occupancy_buffer = rd->storage_buffer_create(tile_occupancy_buffer_size);

	cluster_normal_mask_buffer_size = total_3d_clusters * sizeof(uint32_t) * 2;
	cluster_normal_mask_buffer = rd->storage_buffer_create(cluster_normal_mask_buffer_size);

	active_clusters_buffer = rd->storage_buffer_create(total_3d_clusters * sizeof(uint32_t));
	active_cluster_cones_buffer = rd->storage_buffer_create(total_3d_clusters * sizeof(float) * 4);
	indirect_dispatch_buffer = rd->storage_buffer_create(sizeof(uint32_t) * 4, {}, RD::STORAGE_BUFFER_USAGE_DISPATCH_INDIRECT);

	{ // Mark set 0 uniform set.
		Vector<RD::Uniform> uniforms;
		{
			RD::Uniform u;
			u.uniform_type = RD::UNIFORM_TYPE_UNIFORM_BUFFER;
			u.binding = 0;
			u.append_id(mark_state_uniform);
			uniforms.push_back(u);
		}
		{
			RD::Uniform u;
			u.uniform_type = RD::UNIFORM_TYPE_STORAGE_BUFFER;
			u.binding = 1;
			u.append_id(tile_occupancy_buffer);
			uniforms.push_back(u);
		}
		{
			RD::Uniform u;
			u.uniform_type = RD::UNIFORM_TYPE_STORAGE_BUFFER;
			u.binding = 2;
			u.append_id(cluster_normal_mask_buffer);
			uniforms.push_back(u);
		}
		mark_set0_uniform_set = rd->uniform_set_create(uniforms, shared->cluster_mark.shaders[ClusterBuilderSharedDataRD::ClusterMark::VARIANT_DEPTH_ONLY], 0);
	}

	{ // Compact uniform set.
		Vector<RD::Uniform> uniforms;
		{
			RD::Uniform u;
			u.uniform_type = RD::UNIFORM_TYPE_STORAGE_BUFFER;
			u.binding = 0;
			u.append_id(tile_occupancy_buffer);
			uniforms.push_back(u);
		}
		{
			RD::Uniform u;
			u.uniform_type = RD::UNIFORM_TYPE_STORAGE_BUFFER;
			u.binding = 1;
			u.append_id(cluster_normal_mask_buffer);
			uniforms.push_back(u);
		}
		{
			RD::Uniform u;
			u.uniform_type = RD::UNIFORM_TYPE_STORAGE_BUFFER;
			u.binding = 2;
			u.append_id(active_clusters_buffer);
			uniforms.push_back(u);
		}
		{
			RD::Uniform u;
			u.uniform_type = RD::UNIFORM_TYPE_STORAGE_BUFFER;
			u.binding = 3;
			u.append_id(active_cluster_cones_buffer);
			uniforms.push_back(u);
		}
		{
			RD::Uniform u;
			u.uniform_type = RD::UNIFORM_TYPE_STORAGE_BUFFER;
			u.binding = 4;
			u.append_id(indirect_dispatch_buffer);
			uniforms.push_back(u);
		}
		compact_uniform_set = rd->uniform_set_create(uniforms, shared->cluster_compact.shader, 0);
	}

	{ // Frustum cull uniform set.
		Vector<RD::Uniform> uniforms;
		{
			RD::Uniform u;
			u.uniform_type = RD::UNIFORM_TYPE_UNIFORM_BUFFER;
			u.binding = 0;
			u.append_id(cull_state_uniform);
			uniforms.push_back(u);
		}
		{
			RD::Uniform u;
			u.uniform_type = RD::UNIFORM_TYPE_STORAGE_BUFFER;
			u.binding = 1;
			u.append_id(element_buffer);
			uniforms.push_back(u);
		}
		{
			RD::Uniform u;
			u.uniform_type = RD::UNIFORM_TYPE_STORAGE_BUFFER;
			u.binding = 2;
			u.append_id(cluster_buffer);
			uniforms.push_back(u);
		}
		cull_frustum_uniform_set = rd->uniform_set_create(uniforms, shared->cluster_cull.shaders[ClusterBuilderSharedDataRD::ClusterCull::VARIANT_FRUSTUM], 0);
	}

	{ // Sparse cull uniform set.
		Vector<RD::Uniform> uniforms;
		{
			RD::Uniform u;
			u.uniform_type = RD::UNIFORM_TYPE_UNIFORM_BUFFER;
			u.binding = 0;
			u.append_id(cull_state_uniform);
			uniforms.push_back(u);
		}
		{
			RD::Uniform u;
			u.uniform_type = RD::UNIFORM_TYPE_STORAGE_BUFFER;
			u.binding = 1;
			u.append_id(element_buffer);
			uniforms.push_back(u);
		}
		{
			RD::Uniform u;
			u.uniform_type = RD::UNIFORM_TYPE_STORAGE_BUFFER;
			u.binding = 2;
			u.append_id(opaque_cluster_buffer);
			uniforms.push_back(u);
		}
		{
			RD::Uniform u;
			u.uniform_type = RD::UNIFORM_TYPE_STORAGE_BUFFER;
			u.binding = 3;
			u.append_id(active_clusters_buffer);
			uniforms.push_back(u);
		}
		{
			RD::Uniform u;
			u.uniform_type = RD::UNIFORM_TYPE_STORAGE_BUFFER;
			u.binding = 4;
			u.append_id(active_cluster_cones_buffer);
			uniforms.push_back(u);
		}
		{
			RD::Uniform u;
			u.uniform_type = RD::UNIFORM_TYPE_STORAGE_BUFFER;
			u.binding = 5;
			u.append_id(indirect_dispatch_buffer);
			uniforms.push_back(u);
		}
		cull_sparse_uniform_set = rd->uniform_set_create(uniforms, shared->cluster_cull.shaders[ClusterBuilderSharedDataRD::ClusterCull::VARIANT_SPARSE], 0);
	}

	if (p_color_buffer.is_valid()) {
		auto create_debug_set = [&](RID p_cluster_buf) {
			Vector<RD::Uniform> uniforms;
			{
				RD::Uniform u;
				u.uniform_type = RD::UNIFORM_TYPE_STORAGE_BUFFER;
				u.binding = 1;
				u.append_id(p_cluster_buf);
				uniforms.push_back(u);
			}
			{
				RD::Uniform u;
				u.uniform_type = RD::UNIFORM_TYPE_IMAGE;
				u.binding = 2;
				u.append_id(p_color_buffer);
				uniforms.push_back(u);
			}
			{
				RD::Uniform u;
				u.uniform_type = RD::UNIFORM_TYPE_TEXTURE;
				u.binding = 3;
				u.append_id(p_depth_buffer);
				uniforms.push_back(u);
			}
			{
				RD::Uniform u;
				u.uniform_type = RD::UNIFORM_TYPE_SAMPLER;
				u.binding = 4;
				u.append_id(p_depth_buffer_sampler);
				uniforms.push_back(u);
			}
			return rd->uniform_set_create(uniforms, shared->cluster_debug.shader, 0);
		};

		debug_uniform_set = create_debug_set(cluster_buffer);
		debug_opaque_uniform_set = create_debug_set(opaque_cluster_buffer);
	} else {
		debug_uniform_set = RID();
		debug_opaque_uniform_set = RID();
	}
}

void ClusterBuilderRD::begin(const Transform3D &p_view_transform, const Projection &p_cam_projection, bool p_flip_y) {
	view_xform = p_view_transform.affine_inverse();
	projection = p_cam_projection;
	z_near = projection.get_z_near();
	z_far = projection.get_z_far();
	camera_orthogonal = p_cam_projection.is_orthogonal();

	compute_slice_params(z_near, z_far, camera_orthogonal, z_scale, z_offset, use_exponential_z);

	Projection correction;
	correction.set_depth_correction(p_flip_y);
	projection = correction * projection;
	inv_projection = projection.inverse();

	// Reset counts and 1D Drobot Z-bins.
	render_element_count = 0;
	for (uint32_t i = 0; i < ELEMENT_TYPE_MAX; i++) {
		cluster_count_by_type[i] = 0;
	}
	memset(z_bins, 0, sizeof(z_bins));
}

void ClusterBuilderRD::bake_cluster(RID p_depth_texture, RID p_normal_roughness_texture, uint32_t p_msaa_samples, bool p_build_unfiltered_fallback) {
	RENDER_TIMESTAMP("> Bake 3D Cluster");

	RenderingDevice *rd = RD::get_singleton();
	rd->draw_command_begin_label("Bake Light Cluster");

	const bool use_sparse_depth = p_depth_texture.is_valid();
	const bool use_normal_cone = use_sparse_depth && p_normal_roughness_texture.is_valid();
	has_opaque_cluster_buffer = use_sparse_depth;

	if (use_sparse_depth) {
		rd->buffer_clear(opaque_cluster_buffer, 0, cluster_buffer_size);
	}
	if (p_build_unfiltered_fallback || !use_sparse_depth) {
		rd->buffer_clear(cluster_buffer, 0, cluster_buffer_size);
	}

	if (render_element_count > 0) {
		// Upload active elements packed contiguously per ElementType.
		uint32_t type_offsets[ELEMENT_TYPE_MAX] = {};
		uint32_t running_offset = 0;
		for (uint32_t t = 0; t < ELEMENT_TYPE_MAX; t++) {
			type_offsets[t] = running_offset;
			uint32_t count = cluster_count_by_type[t];
			if (count > 0) {
				rd->buffer_update(element_buffer, running_offset * sizeof(RenderElementData), count * sizeof(RenderElementData), &render_elements[t * max_elements_by_type]);
				running_offset += count;
			}
		}

		// Upload cull state uniform (including 1D Drobot Z-bins).
		{
			CullStateUniform state = {};
			RendererRD::MaterialStorage::store_camera(inv_projection, state.inv_projection);
			state.screen_size[0] = uint32_t(screen_size.x);
			state.screen_size[1] = uint32_t(screen_size.y);
			state.cluster_screen_size[0] = uint32_t(cluster_screen_size.x);
			state.cluster_screen_size[1] = uint32_t(cluster_screen_size.y);
			state.cluster_size = cluster_size;
			state.max_cluster_element_count_div_32 = max_elements_by_type / 32;
			state.z_scale = z_scale;
			state.z_offset = z_offset;
			state.z_far = z_far;
			state.use_exponential = use_exponential_z ? 1u : 0u;
			state.use_normal_cone = use_normal_cone ? 1u : 0u;
			state.total_clusters = uint32_t(cluster_screen_size.x) * uint32_t(cluster_screen_size.y) * CLUSTER_Z_SLICES;
			for (uint32_t t = 0; t < 4; t++) {
				state.type_offsets[t] = type_offsets[t];
			}
			state.type_offset_4 = type_offsets[4];
			memcpy(state.z_bins, z_bins, sizeof(z_bins));

			rd->buffer_update(cull_state_uniform, 0, sizeof(CullStateUniform), &state);
		}

		if (use_sparse_depth) {
			// Pass 1: Mark occupied 3D exponential clusters and 54-bin normal masks across all MSAA samples.
			RENDER_TIMESTAMP("Cluster Depth & Normal Pre-Pass");

			rd->buffer_clear(tile_occupancy_buffer, 0, tile_occupancy_buffer_size);
			if (use_normal_cone) {
				rd->buffer_clear(cluster_normal_mask_buffer, 0, cluster_normal_mask_buffer_size);
			}

			MarkStateUniform mark_state = {};
			RendererRD::MaterialStorage::store_camera(inv_projection, mark_state.inv_projection);
			rd->buffer_update(mark_state_uniform, 0, sizeof(MarkStateUniform), &mark_state);

			uint32_t init_dispatch[4] = { 0, 1, 1, 0 };
			rd->buffer_update(indirect_dispatch_buffer, 0, sizeof(init_dispatch), init_dispatch);

			const bool is_msaa = p_msaa_samples > 1;
			ClusterBuilderSharedDataRD::ClusterMark::ShaderVariant mark_variant;
			if (is_msaa) {
				mark_variant = use_normal_cone ? ClusterBuilderSharedDataRD::ClusterMark::VARIANT_MSAA_DEPTH_NORMAL : ClusterBuilderSharedDataRD::ClusterMark::VARIANT_MSAA_DEPTH_ONLY;
			} else {
				mark_variant = use_normal_cone ? ClusterBuilderSharedDataRD::ClusterMark::VARIANT_DEPTH_NORMAL : ClusterBuilderSharedDataRD::ClusterMark::VARIANT_DEPTH_ONLY;
			}

			RID sampler = RendererRD::MaterialStorage::get_singleton()->sampler_rd_get_default(RSE::CANVAS_ITEM_TEXTURE_FILTER_NEAREST, RSE::CANVAS_ITEM_TEXTURE_REPEAT_DISABLED);
			UniformSetCacheRD *uniform_set_cache = UniformSetCacheRD::get_singleton();
			RID mark_shader = shared->cluster_mark.shaders[mark_variant];
			RID mark_set1;
			if (use_normal_cone) {
				RD::Uniform u_depth(RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, 0, Vector<RID>({ sampler, p_depth_texture }));
				RD::Uniform u_normal(RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, 1, Vector<RID>({ sampler, p_normal_roughness_texture }));
				mark_set1 = uniform_set_cache->get_cache(mark_shader, 1, u_depth, u_normal);
			} else {
				RD::Uniform u_depth(RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, 0, Vector<RID>({ sampler, p_depth_texture }));
				mark_set1 = uniform_set_cache->get_cache(mark_shader, 1, u_depth);
			}

			ClusterBuilderSharedDataRD::ClusterMark::PushConstant mark_pc = {};
			mark_pc.screen_size[0] = uint32_t(screen_size.x);
			mark_pc.screen_size[1] = uint32_t(screen_size.y);
			mark_pc.cluster_screen_size[0] = uint32_t(cluster_screen_size.x);
			mark_pc.cluster_screen_size[1] = uint32_t(cluster_screen_size.y);
			mark_pc.cluster_shift = Math::get_shift_from_power_of_2(cluster_size);
			mark_pc.sample_count = MAX(p_msaa_samples, 1u);
			mark_pc.z_scale = z_scale;
			mark_pc.z_offset = z_offset;
			mark_pc.use_exponential = use_exponential_z ? 1u : 0u;
			mark_pc.use_normal_cone = use_normal_cone ? 1u : 0u;

			RD::ComputeListID compute_list = rd->compute_list_begin();
			rd->compute_list_bind_compute_pipeline(compute_list, shared->cluster_mark.pipelines[mark_variant]);
			rd->compute_list_bind_uniform_set(compute_list, mark_set0_uniform_set, 0);
			rd->compute_list_bind_uniform_set(compute_list, mark_set1, 1);
			rd->compute_list_set_push_constant(compute_list, &mark_pc, sizeof(mark_pc));
			rd->compute_list_dispatch_threads(compute_list, uint32_t(screen_size.x), uint32_t(screen_size.y), 1);

			// Pass 2: Compact occupied clusters and build conservative 54-bin normal cones.
			rd->compute_list_add_barrier(compute_list);

			ClusterBuilderSharedDataRD::ClusterCompact::PushConstant compact_pc = {};
			compact_pc.cluster_screen_size[0] = uint32_t(cluster_screen_size.x);
			compact_pc.cluster_screen_size[1] = uint32_t(cluster_screen_size.y);
			compact_pc.use_normal_cone = use_normal_cone ? 1u : 0u;

			rd->compute_list_bind_compute_pipeline(compute_list, shared->cluster_compact.pipeline);
			rd->compute_list_bind_uniform_set(compute_list, compact_uniform_set, 0);
			rd->compute_list_set_push_constant(compute_list, &compact_pc, sizeof(compact_pc));
			rd->compute_list_dispatch_threads(compute_list, uint32_t(cluster_screen_size.x), uint32_t(cluster_screen_size.y), 1);

			// Pass 3: Indirect compute culling over compacted active clusters with normal-cone rejection.
			rd->compute_list_add_barrier(compute_list);

			rd->compute_list_bind_compute_pipeline(compute_list, shared->cluster_cull.pipelines[ClusterBuilderSharedDataRD::ClusterCull::VARIANT_SPARSE]);
			rd->compute_list_bind_uniform_set(compute_list, cull_sparse_uniform_set, 0);
			rd->compute_list_dispatch_indirect(compute_list, indirect_dispatch_buffer, 0);

			rd->compute_list_end();
		}

		// Fallback unfiltered frustum compute culling for transparent, volumetric fog, multiview, and reflection probes.
		if (p_build_unfiltered_fallback || !use_sparse_depth) {
			RENDER_TIMESTAMP("Compute Frustum Cluster Culling");

			uint32_t total_clusters = uint32_t(cluster_screen_size.x) * uint32_t(cluster_screen_size.y) * CLUSTER_Z_SLICES;
			RD::ComputeListID compute_list = rd->compute_list_begin();
			rd->compute_list_bind_compute_pipeline(compute_list, shared->cluster_cull.pipelines[ClusterBuilderSharedDataRD::ClusterCull::VARIANT_FRUSTUM]);
			rd->compute_list_bind_uniform_set(compute_list, cull_frustum_uniform_set, 0);
			rd->compute_list_dispatch_threads(compute_list, total_clusters, 1, 1);
			rd->compute_list_end();
		}
	}

	RENDER_TIMESTAMP("< Bake 3D Cluster");
	rd->draw_command_end_label();
}

void ClusterBuilderRD::debug(ElementType p_element) {
	RID u_set = (has_opaque_cluster_buffer && debug_opaque_uniform_set.is_valid()) ? debug_opaque_uniform_set : debug_uniform_set;
	ERR_FAIL_COND(u_set.is_null());

	RD::ComputeListID compute_list = RD::get_singleton()->compute_list_begin();
	RD::get_singleton()->compute_list_bind_compute_pipeline(compute_list, shared->cluster_debug.shader_pipeline);
	RD::get_singleton()->compute_list_bind_uniform_set(compute_list, u_set, 0);

	ClusterBuilderSharedDataRD::ClusterDebug::PushConstant push_constant = {};
	push_constant.screen_size[0] = screen_size.x;
	push_constant.screen_size[1] = screen_size.y;
	push_constant.cluster_screen_size[0] = cluster_screen_size.x;
	push_constant.cluster_screen_size[1] = cluster_screen_size.y;
	push_constant.cluster_shift = Math::get_shift_from_power_of_2(cluster_size);
	push_constant.cluster_type = p_element;
	push_constant.orthogonal = camera_orthogonal ? 1u : 0u;
	push_constant.z_far = z_far;
	push_constant.z_near = z_near;
	push_constant.max_cluster_element_count_div_32 = max_elements_by_type / 32;
	push_constant.z_scale = z_scale;
	push_constant.z_offset = z_offset;

	RD::get_singleton()->compute_list_set_push_constant(compute_list, &push_constant, sizeof(ClusterBuilderSharedDataRD::ClusterDebug::PushConstant));
	RD::get_singleton()->compute_list_dispatch_threads(compute_list, screen_size.x, screen_size.y, 1);
	RD::get_singleton()->compute_list_end();
}

RID ClusterBuilderRD::get_cluster_buffer() const {
	return cluster_buffer;
}

RID ClusterBuilderRD::get_opaque_cluster_buffer() const {
	return has_opaque_cluster_buffer ? opaque_cluster_buffer : cluster_buffer;
}

uint32_t ClusterBuilderRD::get_cluster_size() const {
	return cluster_size;
}

uint32_t ClusterBuilderRD::get_max_cluster_elements() const {
	return max_elements_by_type;
}

float ClusterBuilderRD::get_cluster_z_scale() const {
	return z_scale;
}

float ClusterBuilderRD::get_cluster_z_offset() const {
	return z_offset;
}

bool ClusterBuilderRD::is_exponential_z() const {
	return use_exponential_z;
}

void ClusterBuilderRD::set_shared(ClusterBuilderSharedDataRD *p_shared) {
	shared = p_shared;
}

ClusterBuilderRD::ClusterBuilderRD() {
	mark_state_uniform = RD::get_singleton()->uniform_buffer_create(sizeof(MarkStateUniform));
	cull_state_uniform = RD::get_singleton()->uniform_buffer_create(sizeof(CullStateUniform));
}

ClusterBuilderRD::~ClusterBuilderRD() {
	_clear();
	RD::get_singleton()->free_rid(mark_state_uniform);
	RD::get_singleton()->free_rid(cull_state_uniform);
}
