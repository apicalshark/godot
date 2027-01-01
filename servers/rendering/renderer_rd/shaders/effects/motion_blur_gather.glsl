#[compute]

#version 450

#VERSION_DEFINES

layout(local_size_x = 8, local_size_y = 8, local_size_z = 1) in;

layout(set = 0, binding = 0) uniform sampler2D source_color;
layout(set = 0, binding = 1) uniform sampler2D source_depth;
layout(set = 0, binding = 2) uniform sampler2D source_velocity;
layout(set = 0, binding = 3) uniform sampler2D source_neighbor_max;
layout(rgba16f, set = 1, binding = 0) uniform restrict writeonly image2D dest_color;

layout(push_constant, std430) uniform Params {
	ivec2 full_size;
	ivec2 tile_size;

	float intensity;
	float shutter_bias;
	float max_velocity_px;
	int samples;

	float z_near;
	float z_far;
	uint frame_index;
	uint flags; // bit 0: orthogonal projection

	int tile_k;
	uint pad[3];
}
params;

#define FLAG_ORTHOGONAL (1u << 0)
#define SOFT_Z_EXTENT 0.1

float linearize_depth(float d) {
	// Godot uses Reverse-Z: near = 1.0, far = 0.0.
	if (bool(params.flags & FLAG_ORTHOGONAL)) {
		return mix(params.z_far, params.z_near, d);
	}
	return (params.z_near * params.z_far) / max(params.z_near + d * (params.z_far - params.z_near), 1e-6);
}

// Soft depth comparison: returns 1 when za is strictly closer than zb (smaller linear depth).
// Extent scales proportionally with depth so silhouettes stay sharp both near and far.
float soft_depth_compare(float za, float zb) {
	float soft_z = max(SOFT_Z_EXTENT * min(za, zb), 0.01);
	return clamp(1.0 - (za - zb) / soft_z, 0.0, 1.0);
}

float cone(float dist_px, float speed_px) {
	return clamp(1.0 - dist_px / max(speed_px, 1e-4), 0.0, 1.0);
}

float cylinder(float dist_px, float speed_px) {
	if (speed_px <= 1e-4) {
		return 0.0;
	}
	return 1.0 - smoothstep(0.95 * speed_px, 1.05 * speed_px, dist_px);
}

vec3 sanitize_color(vec3 c) {
	c = mix(c, vec3(0.0), isnan(c));
	c = mix(c, mix(vec3(0.0), vec3(65504.0), greaterThan(c, vec3(0.0))), isinf(c));
	return clamp(c, vec3(0.0), vec3(65504.0));
}

vec2 sanitize_velocity(vec2 v) {
	v = mix(v, vec2(0.0), isnan(v));
	v = mix(v, vec2(0.0), isinf(v));
	return v;
}

// Jimenez (2014) Interleaved Gradient Noise with golden-ratio temporal offset (blue-noise-like).
float spatiotemporal_blue_noise(vec2 pos, uint frame_index) {
	const vec3 magic = vec3(0.06711056, 0.00583715, 52.9829189);
	vec2 temporal = vec2(float(frame_index & 63u) * 5.588238, float(frame_index & 63u) * 7.131943);
	return fract(magic.z * fract(dot(pos + temporal, magic.xy)));
}

void main() {
	ivec2 px = ivec2(gl_GlobalInvocationID.xy);
	if (any(greaterThanEqual(px, params.full_size))) {
		return;
	}

	vec2 full_size_f = vec2(params.full_size);
	vec2 inv_size = 1.0 / full_size_f;
	vec2 uv = (vec2(px) + vec2(0.5)) * inv_size;

	vec4 center_color = texelFetch(source_color, px, 0);
	center_color.rgb = sanitize_color(center_color.rgb);

	ivec2 tile_pos = clamp(px / max(params.tile_k, 1), ivec2(0), params.tile_size - ivec2(1));
	vec2 v_n = sanitize_velocity(texelFetch(source_neighbor_max, tile_pos, 0).rg);
	float speed_n = length(v_n);

	// Fast early-exit for static tiles.
	if (speed_n < 0.5) {
		imageStore(dest_color, px, center_color);
		return;
	}

	float z_x = linearize_depth(texelFetch(source_depth, px, 0).r);
	vec2 v_x = sanitize_velocity(texelFetch(source_velocity, px, 0).rg) * full_size_f * params.intensity;
	float speed_x = min(length(v_x), params.max_velocity_px);

	// Center pixel weight (McGuire 2012).
	float weight_sum = 1.0 / max(speed_x, 0.5);
	vec3 color_sum = center_color.rgb * weight_sum;

	float jitter = spatiotemporal_blue_noise(vec2(px), params.frame_index);
	int sample_count = clamp(params.samples, 5, 31) | 1;
	float inv_samples = 1.0 / float(sample_count);

	for (int i = 0; i < sample_count; i++) {
		// Biased gather interval: [-0.5, +0.5] shifted by +shutter_bias.
		// Godot's velocity points backward (prev_uv = uv + velocity, so v_n points behind the object).
		// Because this is a gather filter, pixels behind the object (at obj + v_n) must sample along -v_n
		// to pull the object's color into the trail. Thus shutter_bias = -0.5 (trailing) gives t in [-1, 0]
		// (gathering along -v_n -> visible trail behind the object), and +0.5 (leading) gives t in [0, +1]
		// (gathering along +v_n -> visible streak ahead of the object).
		float t = ((float(i) + jitter) * inv_samples - 0.5) + params.shutter_bias;
		vec2 offset_px = v_n * t;
		float dist_px = length(offset_px);

		vec2 sample_uv = clamp(uv + offset_px * inv_size, vec2(0.0), vec2(1.0));
		ivec2 sample_px = clamp(ivec2(sample_uv * full_size_f), ivec2(0), params.full_size - ivec2(1));

		vec3 c_y = sanitize_color(textureLod(source_color, sample_uv, 0.0).rgb);
		float z_y = linearize_depth(texelFetch(source_depth, sample_px, 0).r);
		vec2 v_y = sanitize_velocity(texelFetch(source_velocity, sample_px, 0).rg) * full_size_f * params.intensity;
		float speed_y = min(length(v_y), params.max_velocity_px);

		// Foreground / background soft depth classification (prevents background bleeding over foreground silhouettes).
		float f = soft_depth_compare(z_y, z_x);
		float b = soft_depth_compare(z_x, z_y);

		float alpha_y = f * cone(dist_px, speed_y) +
				b * cone(dist_px, speed_x) +
				cylinder(dist_px, speed_y) * cylinder(dist_px, speed_x) * 2.0;

		color_sum += c_y * alpha_y;
		weight_sum += alpha_y;
	}

	vec3 result = color_sum / max(weight_sum, 1e-5);
	// Preserve center_color.a unchanged (e.g., when transparent_bg is enabled).
	imageStore(dest_color, px, vec4(result, center_color.a));
}
