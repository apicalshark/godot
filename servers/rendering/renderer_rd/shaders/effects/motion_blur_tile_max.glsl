#[compute]

#version 450

#VERSION_DEFINES

layout(local_size_x = 8, local_size_y = 8, local_size_z = 1) in;

layout(set = 0, binding = 0) uniform sampler2D source_velocity;
layout(rg16f, set = 1, binding = 0) uniform restrict writeonly image2D dest_tile_max;

layout(push_constant, std430) uniform Params {
	ivec2 full_size;
	ivec2 tile_size;

	float intensity;
	float max_velocity_px;
	int tile_k;
	uint pad;
}
params;

vec2 sanitize_velocity(vec2 v) {
	return mix(v, vec2(0.0), bvec2(isnan(v.x) || isinf(v.x), isnan(v.y) || isinf(v.y)));
}

void main() {
	ivec2 tile_pos = ivec2(gl_GlobalInvocationID.xy);
	if (any(greaterThanEqual(tile_pos, params.tile_size))) {
		return;
	}

	ivec2 start_px = tile_pos * params.tile_k;
	ivec2 end_px = min(start_px + ivec2(params.tile_k), params.full_size);

	vec2 max_vel = vec2(0.0);
	float max_len2 = 0.0;

	vec2 full_size_f = vec2(params.full_size);
	for (int y = start_px.y; y < end_px.y; y++) {
		for (int x = start_px.x; x < end_px.x; x++) {
			vec2 v_uv = sanitize_velocity(texelFetch(source_velocity, ivec2(x, y), 0).rg);
			vec2 v_px = sanitize_velocity(v_uv * full_size_f * params.intensity);
			float len2 = dot(v_px, v_px);
			if (!isnan(len2) && !isinf(len2) && len2 > max_len2) {
				max_len2 = len2;
				max_vel = v_px;
			}
		}
	}

	float len = sqrt(max_len2);
	if (len > params.max_velocity_px && !isinf(len)) {
		max_vel *= params.max_velocity_px / len;
	}

	imageStore(dest_tile_max, tile_pos, vec4(max_vel, 0.0, 0.0));
}
