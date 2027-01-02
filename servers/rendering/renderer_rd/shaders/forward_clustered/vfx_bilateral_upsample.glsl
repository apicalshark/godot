#[vertex]

#version 450

#VERSION_DEFINES

#ifdef USE_MULTIVIEW
#extension GL_EXT_multiview : enable
#define ViewIndex gl_ViewIndex
layout(location = 0) out vec3 uv_interp;
#else
layout(location = 0) out vec2 uv_interp;
#endif

void main() {
	vec2 pos = vec2((gl_VertexIndex << 1) & 2, gl_VertexIndex & 2);
	uv_interp.xy = pos;
#ifdef USE_MULTIVIEW
	uv_interp.z = float(ViewIndex);
#endif
	gl_Position = vec4(pos * 2.0 - 1.0, 0.0, 1.0);
}

#[fragment]

#version 450

#VERSION_DEFINES

layout(push_constant, std430) uniform Params {
	ivec2 full_size;
	ivec2 low_size;
	float inv_two_sigma_s_sq;
	float inv_two_sigma_z_sq;
	float z_near;
	float z_far;
	uint is_orthogonal;
	uint pad0;
	uint pad1;
	uint pad2;
}
params;

#ifdef USE_MULTIVIEW
layout(location = 0) in vec3 uv_interp;
layout(set = 0, binding = 0) uniform sampler2DArray vfx_color_tex;
layout(set = 0, binding = 1) uniform sampler2DArray vfx_linear_depth_tex;
layout(set = 0, binding = 2) uniform sampler2DArray full_depth_tex;
#else
layout(location = 0) in vec2 uv_interp;
layout(set = 0, binding = 0) uniform sampler2D vfx_color_tex;
layout(set = 0, binding = 1) uniform sampler2D vfx_linear_depth_tex;
layout(set = 0, binding = 2) uniform sampler2D full_depth_tex;
#endif

layout(location = 0) out vec4 frag_color;

float linearize_reverse_z(float p_depth) {
	if (params.is_orthogonal != 0u) {
		return mix(params.z_far, params.z_near, p_depth);
	}
	float denom = max(params.z_near + p_depth * (params.z_far - params.z_near), 1e-6);
	return (params.z_near * params.z_far) / denom;
}

void main() {
	ivec2 full_coord = ivec2(gl_FragCoord.xy);
#ifdef USE_MULTIVIEW
	int view_idx = int(uv_interp.z);
	float full_depth = texelFetch(full_depth_tex, ivec3(full_coord, view_idx), 0).r;
#else
	float full_depth = texelFetch(full_depth_tex, full_coord, 0).r;
#endif
	float z_hi = linearize_reverse_z(full_depth);

	// Continuous coordinate in low-resolution texel center space.
	vec2 low_coord_f = (vec2(full_coord) + 0.5) * (vec2(params.low_size) / vec2(params.full_size)) - 0.5;
	ivec2 center = ivec2(round(low_coord_f));

	vec4 color_sum = vec4(0.0);
	float weight_sum = 0.0;

	vec4 closest_color = vec4(0.0);
	float min_depth_diff = 1e30;

	for (int dy = -1; dy <= 1; dy++) {
		for (int dx = -1; dx <= 1; dx++) {
			ivec2 sample_coord = clamp(center + ivec2(dx, dy), ivec2(0), params.low_size - ivec2(1));
#ifdef USE_MULTIVIEW
			vec4 sample_color = texelFetch(vfx_color_tex, ivec3(sample_coord, view_idx), 0);
			float z_lo = texelFetch(vfx_linear_depth_tex, ivec3(sample_coord, view_idx), 0).r;
#else
			vec4 sample_color = texelFetch(vfx_color_tex, sample_coord, 0);
			float z_lo = texelFetch(vfx_linear_depth_tex, sample_coord, 0).r;
#endif
			vec2 spatial_delta = low_coord_f - vec2(sample_coord);
			float spatial_dist_sq = dot(spatial_delta, spatial_delta);
			float depth_diff = abs(z_hi - z_lo);

			if (depth_diff < min_depth_diff) {
				min_depth_diff = depth_diff;
				closest_color = sample_color;
			}

			// Joint bilateral weight:
			// w_i = exp(-||x - x_i||^2 / (2 * sigma_s^2)) * exp(-|z_hi - z_lo|^2 / (2 * sigma_z^2))
			float w_spatial = exp(-spatial_dist_sq * params.inv_two_sigma_s_sq);
			float w_depth = exp(-(depth_diff * depth_diff) * params.inv_two_sigma_z_sq);
			float w = w_spatial * w_depth;

			color_sum += sample_color * w;
			weight_sum += w;
		}
	}

	vec4 result = (weight_sum > 1e-6) ? (color_sum / weight_sum) : closest_color;
	if (any(isnan(result)) || any(isinf(result))) {
		result = vec4(0.0);
	}
	if (result.a <= 1e-5 && dot(result.rgb, result.rgb) <= 1e-10) {
		discard;
	}

	// Premultiplied-over blend state (ONE, ONE_MINUS_SRC_ALPHA) on destination framebuffer.
	frag_color = vec4(max(result.rgb, vec3(0.0)), clamp(result.a, 0.0, 1.0));
}
