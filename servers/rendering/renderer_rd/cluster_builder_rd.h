/**************************************************************************/
/*  cluster_builder_rd.h                                                  */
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

#pragma once

#include "servers/rendering/renderer_rd/shaders/cluster_compact.glsl.gen.h"
#include "servers/rendering/renderer_rd/shaders/cluster_cull.glsl.gen.h"
#include "servers/rendering/renderer_rd/shaders/cluster_debug.glsl.gen.h"
#include "servers/rendering/renderer_rd/shaders/cluster_mark.glsl.gen.h"
#include "servers/rendering/renderer_rd/storage_rd/material_storage.h"

class ClusterBuilderSharedDataRD {
	friend class ClusterBuilderRD;

	struct ClusterMark {
		struct PushConstant {
			uint32_t screen_size[2];
			uint32_t cluster_screen_size[2];

			uint32_t cluster_shift;
			uint32_t sample_count;
			float z_scale;
			float z_offset;

			uint32_t use_exponential;
			uint32_t use_normal_cone;
			uint32_t pad0;
			uint32_t pad1;
		};

		enum ShaderVariant {
			VARIANT_DEPTH_ONLY,
			VARIANT_DEPTH_NORMAL,
			VARIANT_MSAA_DEPTH_ONLY,
			VARIANT_MSAA_DEPTH_NORMAL,
			VARIANT_MAX,
		};

		ClusterMarkShaderRD shader_rd;
		RID shader_version;
		RID shaders[VARIANT_MAX];
		RID pipelines[VARIANT_MAX];
	} cluster_mark;

	struct ClusterCompact {
		struct PushConstant {
			uint32_t cluster_screen_size[2];
			uint32_t use_normal_cone;
			uint32_t pad;
		};

		ClusterCompactShaderRD shader_rd;
		RID shader_version;
		RID shader;
		RID pipeline;
	} cluster_compact;

	struct ClusterCull {
		enum ShaderVariant {
			VARIANT_FRUSTUM,
			VARIANT_SPARSE,
			VARIANT_MAX,
		};

		ClusterCullShaderRD shader_rd;
		RID shader_version;
		RID shaders[VARIANT_MAX];
		RID pipelines[VARIANT_MAX];
	} cluster_cull;

	struct ClusterDebug {
		struct PushConstant {
			uint32_t screen_size[2];
			uint32_t cluster_screen_size[2];

			uint32_t cluster_shift;
			uint32_t cluster_type;
			float z_near;
			float z_far;

			uint32_t orthogonal;
			uint32_t max_cluster_element_count_div_32;
			float z_scale;
			float z_offset;
		};

		ClusterDebugShaderRD cluster_debug_shader;
		RID shader_version;
		RID shader;
		RID shader_pipeline;
	} cluster_debug;

public:
	ClusterBuilderSharedDataRD();
	~ClusterBuilderSharedDataRD();
};

class ClusterBuilderRD {
public:
	static constexpr uint32_t CLUSTER_Z_SLICES = 32;
	static constexpr uint32_t NORMAL_CONE_BINS = 54;
	static constexpr float EFFECTIVE_NEAR_MIN = 0.01f;
	static constexpr float NORMAL_CONE_MARGIN_RAD = 0.06f;
	static constexpr float NORMAL_CONE_MAX_HALF_ANGLE_RAD = 1.55f;

	enum LightType {
		LIGHT_TYPE_OMNI,
		LIGHT_TYPE_SPOT,
		LIGHT_TYPE_AREA,
	};

	enum BoxType {
		BOX_TYPE_REFLECTION_PROBE,
		BOX_TYPE_DECAL,
	};

	enum ElementType {
		ELEMENT_TYPE_OMNI_LIGHT,
		ELEMENT_TYPE_SPOT_LIGHT,
		ELEMENT_TYPE_AREA_LIGHT,
		ELEMENT_TYPE_DECAL,
		ELEMENT_TYPE_REFLECTION_PROBE,
		ELEMENT_TYPE_MAX,
	};

	struct ClusterFilterConfig {
		bool is_multiview = false;
		bool is_reflection_probe = false;
		bool has_depth_prepass = false;
		bool use_partial_depth_prepass = false;
		bool has_render_buffer_data = false;
		bool has_normal_roughness = false;
		bool force_vertex_shading = false;
		bool has_opaque_normal_cone_compatible = false;
		bool has_opaque_normal_cone_incompatible = false;
		bool has_opaque_vertex_lighting = false;
		bool has_opaque_non_vertex_lighting = false;
		bool has_tier0_prepass_elements = false;
		bool has_non_tier0_opaque_elements = false;
		bool has_alpha_elements = false;
		bool using_volumetric_fog = false;
	};

	struct ClusterFilterDecision {
		bool use_depth_cluster_filtering = false;
		bool use_normal_cone_culling = false;
		bool build_unfiltered_clusters = false;
		bool opaque_needs_unfiltered_fallback = false;
		bool fallback_for_normal_cone_incompatible = false;
		bool fallback_for_vertex_lighting = false;
		bool fallback_for_non_tier0 = false;
	};

	// Pure math & gating helpers exposed for unit testing and shared CPU/GPU parity.
	static void compute_slice_params(float p_z_near, float p_z_far, bool p_orthogonal, float &r_z_scale, float &r_z_offset, bool &r_use_exponential);
	static uint32_t compute_z_slice(float p_depth, float p_z_scale, float p_z_offset, bool p_use_exponential);
	static float compute_depth_from_slice(uint32_t p_slice, float p_z_scale, float p_z_offset, float p_z_far, bool p_use_exponential);
	static uint32_t quantize_normal_54(const Vector3 &p_normal);
	static void build_normal_cone_54(uint32_t p_mask_lo, uint32_t p_mask_hi, Vector3 &r_axis, float &r_sin_half_angle);
	static bool test_spot_cone_aabb(const Vector3 &p_apex, const Vector3 &p_dir, float p_range, float p_cos_half_angle, float p_sin_half_angle, const Vector3 &p_aabb_min, const Vector3 &p_aabb_max);
	static bool test_obb_aabb(const Vector3 &p_center, float p_bound_radius, const Vector3 &p_ax, const Vector3 &p_ay, const Vector3 &p_az, const Vector3 &p_extents, const Vector3 &p_aabb_min, const Vector3 &p_aabb_max);
	static bool test_light_behind_normal_cone(const Vector3 &p_light_pos, float p_proj_bias, float p_dist_bias, const Vector3 &p_aabb_min, const Vector3 &p_aabb_max, const Vector3 &p_cone_axis, float p_cone_sin_half_angle);
	static float encode_decal_bound_radius(float p_bound_radius, bool p_modifies_normal);
	static bool decal_bound_radius_modifies_normal(float p_encoded_radius);
	static ClusterFilterDecision resolve_filter_decision(const ClusterFilterConfig &p_config);

private:
	ClusterBuilderSharedDataRD *shared = nullptr;

	struct RenderElementData {
		float pos_radius[4];
		float dir_cos_or_axis_x[4];
		float sin_or_axis_y[4];
		float axis_z_ext_z[4];
	};
	static_assert(sizeof(RenderElementData) == 64, "RenderElementData must be 64 bytes (4x vec4).");

	struct MarkStateUniform {
		float inv_projection[16];
	};

	struct CullStateUniform {
		float inv_projection[16];

		uint32_t screen_size[2];
		uint32_t cluster_screen_size[2];

		uint32_t cluster_size;
		uint32_t max_cluster_element_count_div_32;
		float z_scale;
		float z_offset;

		float z_far;
		uint32_t use_exponential;
		uint32_t use_normal_cone;
		uint32_t total_clusters;

		uint32_t type_offsets[4];
		uint32_t type_offset_4;
		uint32_t pad0;
		uint32_t pad1;
		uint32_t pad2;

		uint32_t z_bins[ELEMENT_TYPE_MAX * CLUSTER_Z_SLICES];
	};
	static_assert(sizeof(CullStateUniform) == 64 + 48 + 32 + (ELEMENT_TYPE_MAX * CLUSTER_Z_SLICES * 4), "CullStateUniform must match std140 layout.");

	uint32_t cluster_count_by_type[ELEMENT_TYPE_MAX] = {};
	uint32_t max_elements_by_type = 0;

	// CPU staging array organized as [ELEMENT_TYPE_MAX][max_elements_by_type].
	RenderElementData *render_elements = nullptr;
	uint32_t render_element_count = 0;
	uint32_t render_element_max = 0;

	// 1D Drobot Z-bins: packed min_id | (max_id << 16) per (type, z_slice).
	uint32_t z_bins[ELEMENT_TYPE_MAX * CLUSTER_Z_SLICES] = {};

	Transform3D view_xform;
	Projection projection;
	Projection inv_projection;
	float z_far = 0.0f;
	float z_near = 0.0f;
	float z_scale = 0.0f;
	float z_offset = 0.0f;
	bool camera_orthogonal = false;
	bool use_exponential_z = false;

	uint32_t cluster_size = 32;

	Size2i screen_size;
	Size2i cluster_screen_size;

	RID cluster_buffer; // Unfiltered frustum cluster buffer (transparent, volumetric fog, multiview, reflection probes).
	RID opaque_cluster_buffer; // Depth-compacted + normal-cone-filtered cluster buffer (mono opaque pass).
	RID element_buffer;
	RID tile_occupancy_buffer;
	RID cluster_normal_mask_buffer;
	RID active_clusters_buffer;
	RID active_cluster_cones_buffer;
	RID indirect_dispatch_buffer;

	uint32_t cluster_buffer_size = 0;
	uint32_t tile_occupancy_buffer_size = 0;
	uint32_t cluster_normal_mask_buffer_size = 0;

	RID mark_state_uniform;
	RID cull_state_uniform;

	RID mark_set0_uniform_set;
	RID compact_uniform_set;
	RID cull_frustum_uniform_set;
	RID cull_sparse_uniform_set;

	RID debug_uniform_set;
	RID debug_opaque_uniform_set;

	bool has_opaque_cluster_buffer = false;

	void _clear();

	_FORCE_INLINE_ void _update_z_bins(ElementType p_type, uint32_t p_orig_index, float p_z_min, float p_z_max) {
		if (p_z_max < 0.0f || p_z_min > z_far) {
			return;
		}
		uint32_t slice_from = compute_z_slice(MAX(p_z_min, 0.0f), z_scale, z_offset, use_exponential_z);
		uint32_t slice_to = compute_z_slice(MIN(p_z_max, z_far), z_scale, z_offset, use_exponential_z);
		uint32_t base = uint32_t(p_type) * CLUSTER_Z_SLICES;
		for (uint32_t s = slice_from; s <= slice_to; s++) {
			uint32_t packed = z_bins[base + s];
			uint32_t cur_min = packed & 0xFFFFu;
			uint32_t cur_max = packed >> 16;
			if (cur_max == 0) {
				cur_min = p_orig_index;
				cur_max = p_orig_index + 1;
			} else {
				cur_min = MIN(cur_min, p_orig_index);
				cur_max = MAX(cur_max, p_orig_index + 1);
			}
			z_bins[base + s] = cur_min | (cur_max << 16);
		}
	}

public:
	void setup(Size2i p_screen_size, uint32_t p_max_elements, RID p_depth_buffer, RID p_depth_buffer_sampler, RID p_color_buffer);

	void begin(const Transform3D &p_view_transform, const Projection &p_cam_projection, bool p_flip_y);

	_FORCE_INLINE_ void add_light(LightType p_type, const Transform3D &p_transform, float p_radius, float p_spot_aperture, const Vector2 &p_area_size, float p_light_size = 0.0f) {
		ElementType elem_type = ELEMENT_TYPE_OMNI_LIGHT;
		if (p_type == LIGHT_TYPE_SPOT) {
			elem_type = ELEMENT_TYPE_SPOT_LIGHT;
		} else if (p_type == LIGHT_TYPE_AREA) {
			elem_type = ELEMENT_TYPE_AREA_LIGHT;
		}

		uint32_t orig_index = cluster_count_by_type[elem_type];
		if (orig_index == max_elements_by_type) {
			return; // Max number elements reached.
		}

		RenderElementData &e = render_elements[uint32_t(elem_type) * max_elements_by_type + orig_index];
		Transform3D xform = view_xform * p_transform;

		float radius = xform.basis.get_uniform_scale();
		if (radius < 0.98f || radius > 1.02f) {
			xform.basis.orthonormalize();
		}
		radius *= p_radius;

		if (p_type == LIGHT_TYPE_OMNI) {
			e.pos_radius[0] = xform.origin.x;
			e.pos_radius[1] = xform.origin.y;
			e.pos_radius[2] = xform.origin.z;
			e.pos_radius[3] = radius;

			e.dir_cos_or_axis_x[0] = 0.0f;
			e.dir_cos_or_axis_x[1] = 0.0f;
			e.dir_cos_or_axis_x[2] = 0.0f;
			e.dir_cos_or_axis_x[3] = 0.0f;
			e.sin_or_axis_y[0] = 0.0f;
			e.sin_or_axis_y[1] = MAX(0.0f, p_light_size);
			e.sin_or_axis_y[2] = 0.0f;
			e.sin_or_axis_y[3] = 0.0f;
			e.axis_z_ext_z[0] = 0.0f;
			e.axis_z_ext_z[1] = 0.0f;
			e.axis_z_ext_z[2] = 0.0f;
			e.axis_z_ext_z[3] = 0.0f;

			float depth = -xform.origin.z;
			_update_z_bins(elem_type, orig_index, depth - radius, depth + radius);
		} else if (p_type == LIGHT_TYPE_SPOT) {
			// Exact analytic spherical-sector cone parameters for ALL apertures (0..180 deg).
			Vector3 spot_dir = (-xform.basis.get_column(Vector3::AXIS_Z)).normalized();
			float half_angle = Math::deg_to_rad(CLAMP(p_spot_aperture, 0.01f, 180.0f));
			float cos_a = Math::cos(half_angle);
			float sin_a = Math::sin(half_angle);

			e.pos_radius[0] = xform.origin.x;
			e.pos_radius[1] = xform.origin.y;
			e.pos_radius[2] = xform.origin.z;
			e.pos_radius[3] = radius;

			e.dir_cos_or_axis_x[0] = spot_dir.x;
			e.dir_cos_or_axis_x[1] = spot_dir.y;
			e.dir_cos_or_axis_x[2] = spot_dir.z;
			e.dir_cos_or_axis_x[3] = cos_a;

			e.sin_or_axis_y[0] = sin_a;
			e.sin_or_axis_y[1] = MAX(0.0f, p_light_size);
			e.sin_or_axis_y[2] = 0.0f;
			e.sin_or_axis_y[3] = 0.0f;

			e.axis_z_ext_z[0] = 0.0f;
			e.axis_z_ext_z[1] = 0.0f;
			e.axis_z_ext_z[2] = 0.0f;
			e.axis_z_ext_z[3] = 0.0f;

			// Exact view-space Z bounds of spherical sector along view-forward (0, 0, -1).
			float cos_phi = CLAMP(-spot_dir.z, -1.0f, 1.0f);
			float phi = Math::acos(cos_phi);
			float sin_phi = Math::sqrt(MAX(0.0f, 1.0f - cos_phi * cos_phi));

			float max_dot = (phi <= half_angle) ? 1.0f : (cos_phi * cos_a + sin_phi * sin_a);
			float min_dot = (phi + half_angle >= float(Math::PI)) ? -1.0f : (cos_phi * cos_a - sin_phi * sin_a);

			float apex_depth = -xform.origin.z;
			float elem_z_min = apex_depth + MIN(0.0f, min_dot) * radius;
			float elem_z_max = apex_depth + MAX(0.0f, max_dot) * radius;
			_update_z_bins(elem_type, orig_index, elem_z_min, elem_z_max);
		} else { /* LIGHT_TYPE_AREA */
			Vector3 extents = Vector3(p_area_size.x / 2.0f + radius, p_area_size.y / 2.0f + radius, radius / 2.0f);

			Vector3 ax = xform.basis.get_column(Vector3::AXIS_X).normalized();
			Vector3 ay = xform.basis.get_column(Vector3::AXIS_Y).normalized();
			Vector3 az = xform.basis.get_column(Vector3::AXIS_Z).normalized();
			xform.origin -= az * extents.z; // Translate center to center of OBB.

			float bound_radius = extents.length();
			e.pos_radius[0] = xform.origin.x;
			e.pos_radius[1] = xform.origin.y;
			e.pos_radius[2] = xform.origin.z;
			e.pos_radius[3] = bound_radius;

			e.dir_cos_or_axis_x[0] = ax.x;
			e.dir_cos_or_axis_x[1] = ax.y;
			e.dir_cos_or_axis_x[2] = ax.z;
			e.dir_cos_or_axis_x[3] = extents.x;

			e.sin_or_axis_y[0] = ay.x;
			e.sin_or_axis_y[1] = ay.y;
			e.sin_or_axis_y[2] = ay.z;
			e.sin_or_axis_y[3] = extents.y;

			e.axis_z_ext_z[0] = az.x;
			e.axis_z_ext_z[1] = az.y;
			e.axis_z_ext_z[2] = az.z;
			e.axis_z_ext_z[3] = extents.z;

			float depth = -xform.origin.z;
			float box_depth = Math::abs(ax.z) * extents.x + Math::abs(ay.z) * extents.y + Math::abs(az.z) * extents.z;
			_update_z_bins(elem_type, orig_index, depth - box_depth, depth + box_depth);
		}

		cluster_count_by_type[elem_type]++;
		render_element_count++;
	}

	static _FORCE_INLINE_ void compute_box_obb(const Transform3D &p_view_box_xform, const Vector3 &p_half_size, Vector3 &r_ax, Vector3 &r_ay, Vector3 &r_az, Vector3 &r_extents, float &r_bound_radius, float &r_box_depth) {
		// Build a true orthonormal OBB enclosing all 8 corners of the (possibly sheared) box.
		const Vector3 hx = p_view_box_xform.basis.get_column(Vector3::AXIS_X) * p_half_size.x;
		const Vector3 hy = p_view_box_xform.basis.get_column(Vector3::AXIS_Y) * p_half_size.y;
		const Vector3 hz = p_view_box_xform.basis.get_column(Vector3::AXIS_Z) * p_half_size.z;

		Basis ortho = p_view_box_xform.basis.orthonormalized();
		r_ax = ortho.get_column(Vector3::AXIS_X);
		r_ay = ortho.get_column(Vector3::AXIS_Y);
		r_az = ortho.get_column(Vector3::AXIS_Z);
		if (!r_ax.is_finite() || r_ax.length_squared() < 0.5f) {
			r_ax = Vector3(1, 0, 0);
		}
		if (!r_ay.is_finite() || r_ay.length_squared() < 0.5f) {
			r_ay = Vector3(0, 1, 0);
		}
		if (!r_az.is_finite() || r_az.length_squared() < 0.5f) {
			r_az = Vector3(0, 0, 1);
		}

		// For orthogonal transforms this equals |hx|, |hy|, |hz|; for sheared transforms it tightly encloses all corners.
		r_extents = Vector3(
				Math::abs(r_ax.dot(hx)) + Math::abs(r_ax.dot(hy)) + Math::abs(r_ax.dot(hz)),
				Math::abs(r_ay.dot(hx)) + Math::abs(r_ay.dot(hy)) + Math::abs(r_ay.dot(hz)),
				Math::abs(r_az.dot(hx)) + Math::abs(r_az.dot(hy)) + Math::abs(r_az.dot(hz)));
		r_bound_radius = r_extents.length();
		r_box_depth = Math::abs(hx.z) + Math::abs(hy.z) + Math::abs(hz.z);
	}

	_FORCE_INLINE_ void add_box(BoxType p_box_type, const Transform3D &p_transform, const Vector3 &p_half_size, bool p_modifies_normal = false) {
		ElementType elem_type = (p_box_type == BOX_TYPE_DECAL) ? ELEMENT_TYPE_DECAL : ELEMENT_TYPE_REFLECTION_PROBE;
		uint32_t orig_index = cluster_count_by_type[elem_type];
		if (orig_index == max_elements_by_type) {
			return; // Max number elements reached.
		}

		RenderElementData &e = render_elements[uint32_t(elem_type) * max_elements_by_type + orig_index];
		Transform3D xform = view_xform * p_transform;

		Vector3 ax, ay, az, extents;
		float bound_radius = 0.0f;
		float box_depth = 0.0f;
		compute_box_obb(xform, p_half_size, ax, ay, az, extents, bound_radius, box_depth);

		e.pos_radius[0] = xform.origin.x;
		e.pos_radius[1] = xform.origin.y;
		e.pos_radius[2] = xform.origin.z;
		e.pos_radius[3] = (p_box_type == BOX_TYPE_DECAL) ? encode_decal_bound_radius(bound_radius, p_modifies_normal) : bound_radius;

		e.dir_cos_or_axis_x[0] = ax.x;
		e.dir_cos_or_axis_x[1] = ax.y;
		e.dir_cos_or_axis_x[2] = ax.z;
		e.dir_cos_or_axis_x[3] = extents.x;

		e.sin_or_axis_y[0] = ay.x;
		e.sin_or_axis_y[1] = ay.y;
		e.sin_or_axis_y[2] = ay.z;
		e.sin_or_axis_y[3] = extents.y;

		e.axis_z_ext_z[0] = az.x;
		e.axis_z_ext_z[1] = az.y;
		e.axis_z_ext_z[2] = az.z;
		e.axis_z_ext_z[3] = extents.z;

		float depth = -xform.origin.z;
		_update_z_bins(elem_type, orig_index, depth - box_depth, depth + box_depth);

		cluster_count_by_type[elem_type]++;
		render_element_count++;
	}

	_FORCE_INLINE_ uint32_t get_cluster_count_by_type(ElementType p_element_type) const {
		DEV_ASSERT(p_element_type < ELEMENT_TYPE_MAX);
		return cluster_count_by_type[p_element_type];
	}

	void bake_cluster(RID p_depth_texture = RID(), RID p_normal_roughness_texture = RID(), uint32_t p_msaa_samples = 1, bool p_build_unfiltered_fallback = true);
	void debug(ElementType p_element);

	RID get_cluster_buffer() const;
	RID get_opaque_cluster_buffer() const;
	uint32_t get_cluster_size() const;
	uint32_t get_max_cluster_elements() const;
	float get_cluster_z_scale() const;
	float get_cluster_z_offset() const;
	bool is_exponential_z() const;

	void set_shared(ClusterBuilderSharedDataRD *p_shared);

	ClusterBuilderRD();
	~ClusterBuilderRD();
};
