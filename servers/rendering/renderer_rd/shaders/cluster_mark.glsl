#[compute]

#version 450

#VERSION_DEFINES

#include "cluster_math_inc.glsl"

layout(local_size_x = 8, local_size_y = 8, local_size_z = 1) in;

layout(push_constant, std430) uniform Params {
	uvec2 screen_size;
	uvec2 cluster_screen_size;

	uint cluster_shift;
	uint sample_count;
	float z_scale;
	float z_offset;

	uint use_exponential;
	uint use_normal_cone;
	uint pad0;
	uint pad1;
}
params;

layout(set = 0, binding = 0, std140) uniform State {
	mat4 inv_projection;
}
state;

layout(set = 0, binding = 1, std430) buffer restrict TileOccupancy {
	uint data[];
}
tile_occupancy;

layout(set = 0, binding = 2, std430) buffer restrict ClusterNormalMasks {
	uvec2 data[];
}
cluster_normal_masks;

#ifdef USE_MSAA
layout(set = 1, binding = 0) uniform sampler2DMS depth_buffer;
#ifdef USE_NORMAL_ROUGHNESS
layout(set = 1, binding = 1) uniform sampler2DMS normal_roughness_buffer;
#endif
#else
layout(set = 1, binding = 0) uniform sampler2D depth_buffer;
#ifdef USE_NORMAL_ROUGHNESS
layout(set = 1, binding = 1) uniform sampler2D normal_roughness_buffer;
#endif
#endif

shared uint s_tile_mask;

float linearize_reverse_z_depth(float p_depth) {
	vec4 pos = state.inv_projection * vec4(0.0, 0.0, p_depth, 1.0);
	return -pos.z / pos.w;
}

void main() {
	uvec2 pixel = gl_GlobalInvocationID.xy;

	// Since cluster_size is 32 and local_size is 8x8, all threads in a workgroup belong to the same 32x32 tile.
	if (gl_LocalInvocationIndex == 0u) {
		s_tile_mask = 0u;
	}
	barrier();

	if (all(lessThan(pixel, params.screen_size))) {
		uvec2 tile = pixel >> params.cluster_shift;
		uint tile_idx = tile.y * params.cluster_screen_size.x + tile.x;
		uint local_mask = 0u;

#ifdef USE_MSAA
		int samples = int(params.sample_count);
		for (int s = 0; s < samples; s++) {
			float depth = texelFetch(depth_buffer, ivec2(pixel), s).r;
			if (depth <= 0.0) {
				continue;
			}

			float view_z = linearize_reverse_z_depth(depth);
			uint slice = cluster_slice_from_depth(view_z, params.z_scale, params.z_offset, params.use_exponential != 0u);
			local_mask |= (1u << slice);

#ifdef USE_NORMAL_ROUGHNESS
			if (params.use_normal_cone != 0u) {
				vec3 n = texelFetch(normal_roughness_buffer, ivec2(pixel), s).xyz * 2.0 - 1.0;
				float len_sq = dot(n, n);
				if (len_sq > 1e-6) {
					n *= inversesqrt(len_sq);
					uint bin = cluster_normal_to_bin54(n);
					uint cluster_3d_idx = tile_idx * CLUSTER_Z_SLICES + slice;
					if (bin < 32u) {
						atomicOr(cluster_normal_masks.data[cluster_3d_idx].x, 1u << bin);
					} else {
						atomicOr(cluster_normal_masks.data[cluster_3d_idx].y, 1u << (bin - 32u));
					}
				}
			}
#endif
		}
#else
		float depth = texelFetch(depth_buffer, ivec2(pixel), 0).r;
		if (depth > 0.0) {
			float view_z = linearize_reverse_z_depth(depth);
			uint slice = cluster_slice_from_depth(view_z, params.z_scale, params.z_offset, params.use_exponential != 0u);
			local_mask |= (1u << slice);

#ifdef USE_NORMAL_ROUGHNESS
			if (params.use_normal_cone != 0u) {
				vec3 n = texelFetch(normal_roughness_buffer, ivec2(pixel), 0).xyz * 2.0 - 1.0;
				float len_sq = dot(n, n);
				if (len_sq > 1e-6) {
					n *= inversesqrt(len_sq);
					uint bin = cluster_normal_to_bin54(n);
					uint cluster_3d_idx = tile_idx * CLUSTER_Z_SLICES + slice;
					if (bin < 32u) {
						atomicOr(cluster_normal_masks.data[cluster_3d_idx].x, 1u << bin);
					} else {
						atomicOr(cluster_normal_masks.data[cluster_3d_idx].y, 1u << (bin - 32u));
					}
				}
			}
#endif
		}
#endif

		if (local_mask != 0u) {
			atomicOr(s_tile_mask, local_mask);
		}
	}

	barrier();

	if (gl_LocalInvocationIndex == 0u && s_tile_mask != 0u) {
		uvec2 tile = (gl_WorkGroupID.xy * gl_WorkGroupSize.xy) >> params.cluster_shift;
		if (all(lessThan(tile, params.cluster_screen_size))) {
			uint tile_idx = tile.y * params.cluster_screen_size.x + tile.x;
			atomicOr(tile_occupancy.data[tile_idx], s_tile_mask);
		}
	}
}
