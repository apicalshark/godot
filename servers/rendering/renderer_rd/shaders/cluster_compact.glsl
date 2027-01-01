#[compute]

#version 450

#VERSION_DEFINES

#include "cluster_math_inc.glsl"

layout(local_size_x = 8, local_size_y = 8, local_size_z = 1) in;

layout(push_constant, std430) uniform Params {
	uvec2 cluster_screen_size;
	uint use_normal_cone;
	uint pad;
}
params;

layout(set = 0, binding = 0, std430) buffer restrict readonly TileOccupancy {
	uint data[];
}
tile_occupancy;

layout(set = 0, binding = 1, std430) buffer restrict readonly ClusterNormalMasks {
	uvec2 data[];
}
cluster_normal_masks;

// Packed active cluster entry: bits [0..11] = tile_x, [12..23] = tile_y, [24..28] = z_slice.
layout(set = 0, binding = 2, std430) buffer restrict writeonly ActiveClusters {
	uint data[];
}
active_clusters;

layout(set = 0, binding = 3, std430) buffer restrict writeonly ActiveClusterCones {
	vec4 data[];
}
active_cluster_cones;

layout(set = 0, binding = 4, std430) buffer restrict IndirectDispatch {
	uint group_x;
	uint group_y;
	uint group_z;
	uint active_count;
}
indirect_dispatch;

void main() {
	uvec2 tile = gl_GlobalInvocationID.xy;
	if (any(greaterThanEqual(tile, params.cluster_screen_size))) {
		return;
	}

	uint tile_idx = tile.y * params.cluster_screen_size.x + tile.x;
	uint mask = tile_occupancy.data[tile_idx];
	if (mask == 0u) {
		return;
	}

	uint count = bitCount(mask);
	uint base_slot = atomicAdd(indirect_dispatch.active_count, count);
	uint last_slot = base_slot + count - 1u;
	atomicMax(indirect_dispatch.group_x, (last_slot >> 6) + 1u);

	uint packed_xy = (tile.x & 0xFFFu) | ((tile.y & 0xFFFu) << 12);
	uint slot = base_slot;

	while (mask != 0u) {
		uint slice = findLSB(mask);
		mask &= mask - 1u;

		active_clusters.data[slot] = packed_xy | (slice << 24);

		vec4 cone = vec4(0.0, 0.0, 1.0, 1.0);
		if (params.use_normal_cone != 0u) {
			uint cluster_3d_idx = tile_idx * CLUSTER_Z_SLICES + slice;
			cone = cluster_normal_mask54_to_cone(cluster_normal_masks.data[cluster_3d_idx]);
		}
		active_cluster_cones.data[slot] = cone;
		slot++;
	}
}
