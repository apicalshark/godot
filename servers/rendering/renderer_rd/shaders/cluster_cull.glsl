#[compute]

#version 450

#VERSION_DEFINES

#include "cluster_math_inc.glsl"

layout(local_size_x = 64, local_size_y = 1, local_size_z = 1) in;

layout(set = 0, binding = 0, std140) uniform State {
	mat4 inv_projection;

	uvec2 screen_size;
	uvec2 cluster_screen_size;

	uint cluster_size;
	uint max_cluster_element_count_div_32;
	float z_scale;
	float z_offset;

	float z_far;
	uint use_exponential;
	uint use_normal_cone;
	uint total_clusters;

	// Base offsets in RenderElements buffer for each ElementType (0..4).
	uvec4 type_offsets_0123;
	uint type_offset_4;
	uint pad0;
	uint pad1;
	uint pad2;

	// 1D Drobot Z-bins: [type * 32 + slice] packs min_id | (max_id << 16).
	// Stored as 40 uvec4s = 160 uints (5 types * 32 slices).
	uvec4 z_bins[40];
}
state;

layout(set = 0, binding = 1, std430) buffer restrict readonly RenderElements {
	ClusterRenderElement data[];
}
render_elements;

layout(set = 0, binding = 2, std430) buffer restrict ClusterStore {
	uint data[];
}
cluster_store;

#ifdef MODE_SPARSE
layout(set = 0, binding = 3, std430) buffer restrict readonly ActiveClusters {
	uint data[];
}
active_clusters;

layout(set = 0, binding = 4, std430) buffer restrict readonly ActiveClusterCones {
	vec4 data[];
}
active_cluster_cones;

layout(set = 0, binding = 5, std430) buffer restrict readonly IndirectDispatch {
	uint group_x;
	uint group_y;
	uint group_z;
	uint active_count;
}
indirect_dispatch;
#endif

uint get_type_offset(uint p_type) {
	if (p_type == 0u) {
		return state.type_offsets_0123.x;
	} else if (p_type == 1u) {
		return state.type_offsets_0123.y;
	} else if (p_type == 2u) {
		return state.type_offsets_0123.z;
	} else if (p_type == 3u) {
		return state.type_offsets_0123.w;
	}
	return state.type_offset_4;
}

uint get_z_bin(uint p_type, uint p_slice) {
	uint idx = p_type * CLUSTER_Z_SLICES + p_slice;
	uvec4 v = state.z_bins[idx >> 2];
	uint comp = idx & 3u;
	if (comp == 0u) {
		return v.x;
	} else if (comp == 1u) {
		return v.y;
	} else if (comp == 2u) {
		return v.z;
	}
	return v.w;
}

vec3 unproject_ndc_to_view(vec2 p_ndc_xy, float p_ndc_z) {
	vec4 p = state.inv_projection * vec4(p_ndc_xy, p_ndc_z, 1.0);
	return p.xyz / p.w;
}

void compute_cluster_aabb(uvec2 p_tile, uint p_slice, out vec3 r_aabb_min, out vec3 r_aabb_max) {
	vec2 inv_screen = 1.0 / vec2(state.screen_size);
	vec2 px_min = vec2(p_tile * state.cluster_size);
	vec2 px_max = vec2(min((p_tile + uvec2(1u)) * state.cluster_size, state.screen_size));

	vec2 ndc_min = px_min * inv_screen * 2.0 - 1.0;
	vec2 ndc_max = px_max * inv_screen * 2.0 - 1.0;

	bool is_exp = state.use_exponential != 0u;
	float z0 = cluster_depth_from_slice(p_slice, state.z_scale, state.z_offset, state.z_far, is_exp);
	float z1 = cluster_depth_from_slice(p_slice + 1u, state.z_scale, state.z_offset, state.z_far, is_exp);
	float view_z0 = -z0;
	float view_z1 = -z1;

	vec2 corners[4] = vec2[4](
			vec2(ndc_min.x, ndc_min.y),
			vec2(ndc_max.x, ndc_min.y),
			vec2(ndc_min.x, ndc_max.y),
			vec2(ndc_max.x, ndc_max.y));

	r_aabb_min = vec3(1e30);
	r_aabb_max = vec3(-1e30);

	for (int i = 0; i < 4; i++) {
		// Reverse-Z: NDC z = 1.0 is near plane, NDC z = 0.0 is far plane.
		vec3 p_near = unproject_ndc_to_view(corners[i], 1.0);
		vec3 p_far = unproject_ndc_to_view(corners[i], 0.0);
		float dz = p_far.z - p_near.z;
		float inv_dz = (abs(dz) > 1e-6) ? (1.0 / dz) : 0.0;

		float t0 = (view_z0 - p_near.z) * inv_dz;
		float t1 = (view_z1 - p_near.z) * inv_dz;
		vec3 q0 = mix(p_near, p_far, t0);
		vec3 q1 = mix(p_near, p_far, t1);

		r_aabb_min = min(r_aabb_min, min(q0, q1));
		r_aabb_max = max(r_aabb_max, max(q0, q1));
	}
}

void main() {
	uint idx = gl_GlobalInvocationID.x;

	uvec2 tile;
	uint slice;
	vec4 normal_cone = vec4(0.0, 0.0, 1.0, 1.0);

#ifdef MODE_SPARSE
	if (idx >= indirect_dispatch.active_count) {
		return;
	}
	uint packed = active_clusters.data[idx];
	tile = uvec2(packed & 0xFFFu, (packed >> 12) & 0xFFFu);
	slice = (packed >> 24) & 0x1Fu;
	if (state.use_normal_cone != 0u) {
		normal_cone = active_cluster_cones.data[idx];
	}
#else
	if (idx >= state.total_clusters) {
		return;
	}
	uint tile_idx_flat = idx >> 5;
	slice = idx & 0x1Fu;
	tile.y = tile_idx_flat / state.cluster_screen_size.x;
	tile.x = tile_idx_flat - tile.y * state.cluster_screen_size.x;
#endif

	vec3 aabb_min;
	vec3 aabb_max;
	compute_cluster_aabb(tile, slice, aabb_min, aabb_max);

	uint tile_idx = tile.y * state.cluster_screen_size.x + tile.x;
	uint tile_count = state.cluster_screen_size.x * state.cluster_screen_size.y;
	uint tile_stride = state.max_cluster_element_count_div_32 + CLUSTER_Z_SLICES;
	uint type_stride = tile_count * tile_stride;

	// Process decals before lights so any normal-modifying decal overlapping this cluster
	// can conservatively disable normal-cone culling for lights in this cluster only.
	const uint elem_type_order[CLUSTER_ELEMENT_TYPE_MAX] = uint[CLUSTER_ELEMENT_TYPE_MAX](
			CLUSTER_ELEMENT_TYPE_DECAL,
			CLUSTER_ELEMENT_TYPE_REFLECTION_PROBE,
			CLUSTER_ELEMENT_TYPE_OMNI_LIGHT,
			CLUSTER_ELEMENT_TYPE_SPOT_LIGHT,
			CLUSTER_ELEMENT_TYPE_AREA_LIGHT);

	for (uint type_iter = 0u; type_iter < CLUSTER_ELEMENT_TYPE_MAX; type_iter++) {
		uint elem_type = elem_type_order[type_iter];
		uint z_bin = get_z_bin(elem_type, slice);
		uint bin_min = z_bin & 0xFFFFu;
		uint bin_max = z_bin >> 16;

		if (bin_min >= bin_max) {
			continue;
		}

		uint base_elem = get_type_offset(elem_type);
		uint dst_offset = tile_idx * tile_stride + elem_type * type_stride;

		uint item_min = 0xFFFFu;
		uint item_max = 0u;

		uint word_from = bin_min >> 5;
		uint word_to = ((bin_max - 1u) >> 5) + 1u;

		for (uint word = word_from; word < word_to; word++) {
			uint id_start = max(bin_min, word << 5);
			uint id_end = min(bin_max, (word + 1u) << 5);
			uint word_mask = 0u;

			for (uint id = id_start; id < id_end; id++) {
				ClusterRenderElement elem = render_elements.data[base_elem + id];
				bool visible = false;

				if (elem_type == CLUSTER_ELEMENT_TYPE_OMNI_LIGHT) {
					visible = cluster_sphere_intersects_aabb(elem.pos_radius.xyz, elem.pos_radius.w, aabb_min, aabb_max);
#ifdef MODE_SPARSE
					if (visible && cluster_light_behind_normal_cone(elem.pos_radius.xyz, elem.sin_or_axis_y.y, 0.0, aabb_min, aabb_max, normal_cone)) {
						visible = false;
					}
#endif
				} else if (elem_type == CLUSTER_ELEMENT_TYPE_SPOT_LIGHT) {
					visible = cluster_spot_intersects_aabb(
							elem.pos_radius.xyz,
							elem.dir_cos_or_axis_x.xyz,
							elem.pos_radius.w,
							elem.dir_cos_or_axis_x.w,
							elem.sin_or_axis_y.x,
							aabb_min,
							aabb_max);
#ifdef MODE_SPARSE
					if (visible && cluster_light_behind_normal_cone(elem.pos_radius.xyz, elem.sin_or_axis_y.y, 0.0, aabb_min, aabb_max, normal_cone)) {
						visible = false;
					}
#endif
				} else {
					vec3 ax = elem.dir_cos_or_axis_x.xyz;
					vec3 ay = elem.sin_or_axis_y.xyz;
					vec3 az = elem.axis_z_ext_z.xyz;
					vec3 ext = vec3(elem.dir_cos_or_axis_x.w, elem.sin_or_axis_y.w, elem.axis_z_ext_z.w);
					float bound_radius = abs(elem.pos_radius.w);
					visible = cluster_obb_intersects_aabb(elem.pos_radius.xyz, bound_radius, ax, ay, az, ext, aabb_min, aabb_max);
#ifdef MODE_SPARSE
					if (visible && elem_type == CLUSTER_ELEMENT_TYPE_DECAL && elem.pos_radius.w < 0.0) {
						// A normal-modifying decal overlaps this cluster: disable normal-cone culling
						// for lights in this cluster only so perturbed normals never miss lights.
						normal_cone.w = 1.0;
					} else if (visible && elem_type == CLUSTER_ELEMENT_TYPE_AREA_LIGHT) {
						float proj_bias = abs(dot(ax, normal_cone.xyz)) * ext.x + abs(dot(ay, normal_cone.xyz)) * ext.y + abs(dot(az, normal_cone.xyz)) * ext.z;
						if (cluster_light_behind_normal_cone(elem.pos_radius.xyz, proj_bias, bound_radius, aabb_min, aabb_max, normal_cone)) {
							visible = false;
						}
					}
#endif
				}

				if (visible) {
					word_mask |= 1u << (id & 31u);
					item_min = min(item_min, id);
					item_max = max(item_max, id + 1u);
				}
			}

			if (word_mask != 0u) {
				atomicOr(cluster_store.data[dst_offset + word], word_mask);
			}
		}

		if (item_max > 0u) {
			cluster_store.data[dst_offset + state.max_cluster_element_count_div_32 + slice] = item_min | (item_max << 16);
		}
	}
}
