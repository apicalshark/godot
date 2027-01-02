#[compute]

#version 450

#VERSION_DEFINES

// True 2x2 Q-buffer checkerboard reconstruction:
// - Quarter-pixel-count (ceil(W/2) x ceil(H/2)) 2x MSAA Q-buffer (50% total sample count) rendered with
//   alternating (0.0, 0.0) / (+0.5, 0.0) Q-buffer pixel jitter on even/odd frames.
// - Vulkan standard 2x MSAA sample locations (sample 1 = (0.25, 0.25), sample 0 = (0.75, 0.75)) align
//   directly with target pixel centers where ((x + y) & 1) == frame_parity.
// - Reads unresolved 2x MSAA samples directly via sampler2DMS (with sampler2D fallback when MSAA is disabled).
// - Static pixels combine current frame samples with previous frame complementary samples.
// - Dynamic / disoccluded pixels fall back to 4-neighbor (N, S, E, W) directional spatial filtering.
// - Writes ping-pong history color (RGBA16F) and linearized depth (R32F) directly via imageStore.

#include "../working_color_space_inc.glsl"

layout(local_size_x = 8, local_size_y = 8, local_size_z = 1) in;

#ifdef USE_MSAA
layout(set = 0, binding = 0) uniform sampler2DMS current_color;
layout(set = 0, binding = 2) uniform sampler2DMS current_depth;
layout(set = 0, binding = 4) uniform sampler2DMS velocity_buffer;
#else
layout(set = 0, binding = 0) uniform sampler2D current_color;
layout(set = 0, binding = 2) uniform sampler2D current_depth;
layout(set = 0, binding = 4) uniform sampler2D velocity_buffer;
#endif
layout(set = 0, binding = 1) uniform sampler2D history_color;
layout(set = 0, binding = 3) uniform sampler2D history_depth;

layout(rgba16f, set = 1, binding = 0) uniform restrict writeonly image2D output_image;
layout(rgba16f, set = 1, binding = 1) uniform restrict writeonly image2D history_color_out;
layout(r32f, set = 1, binding = 2) uniform restrict writeonly image2D history_depth_out;

layout(push_constant, std430) uniform Params {
	ivec2 target_size;
	ivec2 qbuffer_size;

	float z_near;
	float z_far;
	uint frame_parity;
	uint has_history;

	float depth_threshold;
	float velocity_shear_threshold;
	uint orthogonal;
	uint working_color_space;
}
params;

float linearize_depth(float raw_depth) {
	float d = raw_depth * 2.0 - 1.0;
	if (params.orthogonal != 0u) {
		return -(d * (params.z_far - params.z_near) - (params.z_far + params.z_near)) * 0.5;
	}
	return 2.0 * params.z_near * params.z_far / max(params.z_far + params.z_near + d * (params.z_far - params.z_near), 1e-5);
}

ivec2 qbuffer_coord(ivec2 target_coord) {
	// With phase 0 jitter = (0, 0) and phase 1 jitter = (+0.5, 0) Q-px, target pixel (x, y)
	// projects to Q-buffer pixel ((x + frame_parity) >> 1, y >> 1).
	return clamp(ivec2((target_coord.x + int(params.frame_parity)) >> 1, target_coord.y >> 1), ivec2(0), params.qbuffer_size - ivec2(1));
}

int qbuffer_sample_index(ivec2 target_coord) {
	// Vulkan standard 2x MSAA sample locations: sample 1 = (0.25, 0.25) [even y], sample 0 = (0.75, 0.75) [odd y].
	return 1 - (target_coord.y & 1);
}

vec4 fetch_qbuffer_color(ivec2 target_coord) {
	ivec2 q_coord = qbuffer_coord(target_coord);
#ifdef USE_MSAA
	return texelFetch(current_color, q_coord, qbuffer_sample_index(target_coord));
#else
	return texelFetch(current_color, q_coord, 0);
#endif
}

float fetch_qbuffer_depth(ivec2 target_coord) {
	ivec2 q_coord = qbuffer_coord(target_coord);
#ifdef USE_MSAA
	return linearize_depth(texelFetch(current_depth, q_coord, qbuffer_sample_index(target_coord)).r);
#else
	return linearize_depth(texelFetch(current_depth, q_coord, 0).r);
#endif
}

vec2 fetch_qbuffer_velocity(ivec2 target_coord) {
	ivec2 q_coord = qbuffer_coord(target_coord);
#ifdef USE_MSAA
	return texelFetch(velocity_buffer, q_coord, qbuffer_sample_index(target_coord)).rg;
#else
	return texelFetch(velocity_buffer, q_coord, 0).rg;
#endif
}

float luminance(vec3 c) {
	return dot(c, working_color_space_luminance_weights(params.working_color_space));
}

void write_outputs(ivec2 dst_coord, vec4 color, float linear_depth) {
	imageStore(output_image, dst_coord, color);
	imageStore(history_color_out, dst_coord, color);
	imageStore(history_depth_out, dst_coord, vec4(linear_depth, 0.0, 0.0, 1.0));
}

void main() {
	ivec2 dst_coord = ivec2(gl_GlobalInvocationID.xy);
	if (any(greaterThanEqual(dst_coord, params.target_size))) {
		return;
	}

	uint pixel_parity = uint((dst_coord.x + dst_coord.y) & 1);
	if (pixel_parity == params.frame_parity) {
		// This pixel was directly shaded in the current frame's 2x2 quincunx pass.
		vec4 direct_sample = fetch_qbuffer_color(dst_coord);
		float direct_depth = fetch_qbuffer_depth(dst_coord);
		write_outputs(dst_coord, direct_sample, direct_depth);
		return;
	}

	// Missing complementary pixel: gather 4 orthogonal neighbors (N, S, E, W) from current frame.
	vec4 c_n = fetch_qbuffer_color(dst_coord + ivec2(0, -1));
	vec4 c_s = fetch_qbuffer_color(dst_coord + ivec2(0, 1));
	vec4 c_w = fetch_qbuffer_color(dst_coord + ivec2(-1, 0));
	vec4 c_e = fetch_qbuffer_color(dst_coord + ivec2(1, 0));

	float d_n = fetch_qbuffer_depth(dst_coord + ivec2(0, -1));
	float d_s = fetch_qbuffer_depth(dst_coord + ivec2(0, 1));
	float d_w = fetch_qbuffer_depth(dst_coord + ivec2(-1, 0));
	float d_e = fetch_qbuffer_depth(dst_coord + ivec2(1, 0));
	float curr_depth = 0.25 * (d_n + d_s + d_w + d_e);

	// Edge-directed 4-neighbor spatial fallback (prefers lower luminance gradient axis).
	float grad_h = abs(luminance(c_w.rgb) - luminance(c_e.rgb));
	float grad_v = abs(luminance(c_n.rgb) - luminance(c_s.rgb));
	float w_h = 1.0 / (grad_h + 0.01);
	float w_v = 1.0 / (grad_v + 0.01);
	vec4 spatial_color = (w_h * (c_w + c_e) + w_v * (c_n + c_s)) / (2.0 * (w_h + w_v));

	if (params.has_history == 0u) {
		write_outputs(dst_coord, spatial_color, curr_depth);
		return;
	}

	// Reproject using motion vectors from the 4 directly shaded orthogonal neighbors (picking closest-depth neighbor).
	vec2 vel_n = fetch_qbuffer_velocity(dst_coord + ivec2(0, -1));
	vec2 vel_s = fetch_qbuffer_velocity(dst_coord + ivec2(0, 1));
	vec2 vel_w = fetch_qbuffer_velocity(dst_coord + ivec2(-1, 0));
	vec2 vel_e = fetch_qbuffer_velocity(dst_coord + ivec2(1, 0));

	vec2 vel_c = vel_n;
	float min_d = d_n;
	if (d_s < min_d) {
		min_d = d_s;
		vel_c = vel_s;
	}
	if (d_w < min_d) {
		min_d = d_w;
		vel_c = vel_w;
	}
	if (d_e < min_d) {
		vel_c = vel_e;
	}

	// Detect motion-vector edge shear across the 4 shaded neighbors.
	float shear = max(
			max(length(vel_n - vel_s), length(vel_w - vel_e)),
			max(length(vel_c - vel_n), length(vel_c - vel_w)));

	vec2 uv = (vec2(dst_coord) + 0.5) / vec2(params.target_size);
	vec2 prev_uv = uv + vel_c;

	bool out_of_bounds = any(lessThan(prev_uv, vec2(0.0))) || any(greaterThan(prev_uv, vec2(1.0)));
	bool disoccluded = out_of_bounds || (shear > params.velocity_shear_threshold);

	if (!disoccluded) {
		float prev_depth = textureLod(history_depth, prev_uv, 0.0).r;
		float rel_depth_diff = abs(curr_depth - prev_depth) / max(min(curr_depth, prev_depth), 0.1);
		if (rel_depth_diff > params.depth_threshold) {
			disoccluded = true;
		}
	}

	if (disoccluded) {
		write_outputs(dst_coord, spatial_color, curr_depth);
		return;
	}

	// Static / valid temporal reprojection: combine previous frame's complementary sample directly,
	// with mild neighborhood bounds clamping only under non-zero motion.
	vec4 hist = textureLod(history_color, prev_uv, 0.0);
	float motion_len = length(vel_c * vec2(params.target_size));
	if (motion_len > 0.25) {
		vec3 min_c = min(min(c_n.rgb, c_s.rgb), min(c_w.rgb, c_e.rgb));
		vec3 max_c = max(max(c_n.rgb, c_s.rgb), max(c_w.rgb, c_e.rgb));
		hist.rgb = clamp(hist.rgb, min_c, max_c);
	}

	write_outputs(dst_coord, hist, curr_depth);
}
