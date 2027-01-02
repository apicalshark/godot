#[compute]

#version 450

#VERSION_DEFINES

// 2x2 Q-buffer checkerboard reconstruction:
// - Half-width (W/2 x H) 2x MSAA quincunx Q-buffer rendered with alternating
//   1-target-pixel horizontal offset (-0.25 / +0.25 Q-buffer pixels) on even/odd frames.
// - Reads unresolved 2x MSAA samples directly via sampler2DMS (with sampler2D fallback when MSAA is disabled).
// - Static pixels combine current frame samples with previous frame complementary samples.
// - Dynamic / disoccluded pixels fall back to 4-neighbor (N, S, E, W) directional spatial filtering.
// - Writes ping-pong history color (RGBA16F) and linearized depth (R32F) directly via imageStore.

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
	uint pad;
}
params;

float linearize_depth(float raw_depth) {
	float d = raw_depth * 2.0 - 1.0;
	if (params.orthogonal != 0u) {
		return -(d * (params.z_far - params.z_near) - (params.z_far + params.z_near)) * 0.5;
	}
	return 2.0 * params.z_near * params.z_far / max(params.z_far + params.z_near + d * (params.z_far - params.z_near), 1e-5);
}

int qbuffer_sample_index(ivec2 target_coord) {
	// Vulkan standard 2x MSAA sample locations: sample 1 = (0.25, 0.25) [left / even x], sample 0 = (0.75, 0.75) [right / odd x].
	return 1 - (target_coord.x & 1);
}

vec4 fetch_qbuffer_color(ivec2 target_coord) {
	ivec2 q_coord = clamp(ivec2(target_coord.x >> 1, target_coord.y), ivec2(0), params.qbuffer_size - ivec2(1));
#ifdef USE_MSAA
	return texelFetch(current_color, q_coord, qbuffer_sample_index(target_coord));
#else
	return texelFetch(current_color, q_coord, 0);
#endif
}

float fetch_qbuffer_depth(ivec2 target_coord) {
	ivec2 q_coord = clamp(ivec2(target_coord.x >> 1, target_coord.y), ivec2(0), params.qbuffer_size - ivec2(1));
#ifdef USE_MSAA
	return linearize_depth(texelFetch(current_depth, q_coord, qbuffer_sample_index(target_coord)).r);
#else
	return linearize_depth(texelFetch(current_depth, q_coord, 0).r);
#endif
}

vec2 fetch_qbuffer_velocity(ivec2 target_coord) {
	ivec2 q_coord = clamp(ivec2(target_coord.x >> 1, target_coord.y), ivec2(0), params.qbuffer_size - ivec2(1));
#ifdef USE_MSAA
	return texelFetch(velocity_buffer, q_coord, qbuffer_sample_index(target_coord)).rg;
#else
	return texelFetch(velocity_buffer, q_coord, 0).rg;
#endif
}

float luminance(vec3 c) {
	return dot(c, vec3(0.2126, 0.7152, 0.0722));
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

	// Reproject using motion vectors from orthogonal neighbors / center Q-buffer cell.
	vec2 vel_c = fetch_qbuffer_velocity(dst_coord);
	vec2 vel_n = fetch_qbuffer_velocity(dst_coord + ivec2(0, -1));
	vec2 vel_s = fetch_qbuffer_velocity(dst_coord + ivec2(0, 1));
	vec2 vel_w = fetch_qbuffer_velocity(dst_coord + ivec2(-1, 0));
	vec2 vel_e = fetch_qbuffer_velocity(dst_coord + ivec2(1, 0));

	// Detect motion-vector edge shear across the 2x2 neighborhood.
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
