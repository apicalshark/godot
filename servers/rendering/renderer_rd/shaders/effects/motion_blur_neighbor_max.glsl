#[compute]

#version 450

#VERSION_DEFINES

layout(local_size_x = 8, local_size_y = 8, local_size_z = 1) in;

layout(set = 0, binding = 0) uniform sampler2D source_tile_max;
layout(rg16f, set = 1, binding = 0) uniform restrict writeonly image2D dest_neighbor_max;

layout(push_constant, std430) uniform Params {
	ivec2 tile_size;
	uint pad[2];
}
params;

void main() {
	ivec2 tile_pos = ivec2(gl_GlobalInvocationID.xy);
	if (any(greaterThanEqual(tile_pos, params.tile_size))) {
		return;
	}

	vec2 max_vel = vec2(0.0);
	float max_len2 = 0.0;

	for (int dy = -1; dy <= 1; dy++) {
		for (int dx = -1; dx <= 1; dx++) {
			ivec2 p = clamp(tile_pos + ivec2(dx, dy), ivec2(0), params.tile_size - ivec2(1));
			vec2 v = texelFetch(source_tile_max, p, 0).rg;
			float len2 = dot(v, v);
			if (len2 > max_len2) {
				max_len2 = len2;
				max_vel = v;
			}
		}
	}

	imageStore(dest_neighbor_max, tile_pos, vec4(max_vel, 0.0, 0.0));
}
