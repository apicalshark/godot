#[compute]

#version 450

#VERSION_DEFINES

#include "../working_color_space_inc.glsl"

layout(local_size_x = 8, local_size_y = 8, local_size_z = 1) in;

layout(set = 0, binding = 0) uniform sampler2D source_color;
#ifdef MODE_UPSAMPLE
layout(set = 1, binding = 0) uniform sampler2D higher_mip_color;
#elif defined(USE_AUTO_EXPOSURE)
layout(set = 1, binding = 0) uniform sampler2D source_auto_exposure;
#endif
layout(rgba16f, set = 2, binding = 0) uniform restrict writeonly image2D dest_color;

layout(push_constant, std430) uniform Params {
	vec2 dest_pixel_size;
	vec2 source_pixel_size;

	ivec2 dest_size;
	float filter_radius;
	float luminance_cap;

	float exposure;
	float luminance_multiplier;
	float auto_exposure_scale;
	float upsample_weight;

	uint working_color_space;
	uint pad[3];
}
params;

float karis_weight(vec3 color, vec3 luma_weights) {
	float luma = dot(max(color, vec3(0.0)), luma_weights);
	return 1.0 / (1.0 + luma);
}

vec3 cap_hdr_hue_preserving(vec3 color, float cap) {
	float max_comp = max(color.r, max(color.g, color.b));
	if (max_comp > cap && max_comp > 1e-5) {
		color *= cap / max_comp;
	}
	return color;
}

vec3 sample_src(vec2 uv) {
	vec3 c = textureLod(source_color, uv, 0.0).rgb;
	// Explicitly sanitize NaN/Inf in HDR source buffer (portable across Vulkan drivers).
	c = mix(c, vec3(0.0), isnan(c));
	c = mix(c, mix(vec3(0.0), vec3(65504.0), greaterThan(c, vec3(0.0))), isinf(c));
	return clamp(c, vec3(0.0), vec3(65504.0));
}

void main() {
	ivec2 pos = ivec2(gl_GlobalInvocationID.xy);
	if (any(greaterThanEqual(pos, params.dest_size))) {
		return;
	}

	vec2 uv = (vec2(pos) + vec2(0.5)) * params.dest_pixel_size;
	vec2 s = params.source_pixel_size;

#if defined(MODE_DOWNSAMPLE_FIRST) || defined(MODE_DOWNSAMPLE)
	// Jimenez (2014) 13-tap overlapping downsample across a 4x4 footprint.
	vec3 a = sample_src(uv + vec2(-2.0, -2.0) * s);
	vec3 b = sample_src(uv + vec2(0.0, -2.0) * s);
	vec3 c = sample_src(uv + vec2(2.0, -2.0) * s);

	vec3 d = sample_src(uv + vec2(-1.0, -1.0) * s);
	vec3 e = sample_src(uv + vec2(1.0, -1.0) * s);

	vec3 f = sample_src(uv + vec2(-2.0, 0.0) * s);
	vec3 g = sample_src(uv);
	vec3 h = sample_src(uv + vec2(2.0, 0.0) * s);

	vec3 i = sample_src(uv + vec2(-1.0, 1.0) * s);
	vec3 j = sample_src(uv + vec2(1.0, 1.0) * s);

	vec3 k = sample_src(uv + vec2(-2.0, 2.0) * s);
	vec3 l = sample_src(uv + vec2(0.0, 2.0) * s);
	vec3 m = sample_src(uv + vec2(2.0, 2.0) * s);

	vec3 group0 = (d + e + i + j) * 0.25;
	vec3 group1 = (a + b + f + g) * 0.25;
	vec3 group2 = (b + c + g + h) * 0.25;
	vec3 group3 = (f + g + k + l) * 0.25;
	vec3 group4 = (g + h + l + m) * 0.25;

#ifdef MODE_DOWNSAMPLE_FIRST
	// Apply exposure, auto-exposure, and luminance multiplier before Karis weighting so firefly clamp matches display luminance.
	float scale = params.exposure * params.luminance_multiplier;
#ifdef USE_AUTO_EXPOSURE
	scale /= max(texelFetch(source_auto_exposure, ivec2(0, 0), 0).r * params.luminance_multiplier / max(params.auto_exposure_scale, 1e-5), 1e-5);
#endif
	group0 = cap_hdr_hue_preserving(group0 * scale, params.luminance_cap);
	group1 = cap_hdr_hue_preserving(group1 * scale, params.luminance_cap);
	group2 = cap_hdr_hue_preserving(group2 * scale, params.luminance_cap);
	group3 = cap_hdr_hue_preserving(group3 * scale, params.luminance_cap);
	group4 = cap_hdr_hue_preserving(group4 * scale, params.luminance_cap);

	// Partial Karis luminance weighting w_i = 1 / (1 + luma(b_i)) to suppress single-pixel HDR fireflies.
	vec3 luma_weights = working_color_space_luminance_weights(params.working_color_space);
	float w0 = 0.5 * karis_weight(group0, luma_weights);
	float w1 = 0.125 * karis_weight(group1, luma_weights);
	float w2 = 0.125 * karis_weight(group2, luma_weights);
	float w3 = 0.125 * karis_weight(group3, luma_weights);
	float w4 = 0.125 * karis_weight(group4, luma_weights);
	float w_sum = max(w0 + w1 + w2 + w3 + w4, 1e-5);

	vec3 result = (group0 * w0 + group1 * w1 + group2 * w2 + group3 * w3 + group4 * w4) / w_sum;
	result /= max(params.luminance_multiplier, 1e-5);
#else
	vec3 result = group0 * 0.5 + (group1 + group2 + group3 + group4) * 0.125;
#endif

	imageStore(dest_color, pos, vec4(result, 1.0));
#endif // DOWNSAMPLE

#ifdef MODE_UPSAMPLE
	// Jimenez (2014) 3x3 tent filter ([1, 2, 1; 2, 4, 2; 1, 2, 1] / 16) with configurable radius.
	vec2 d = s * params.filter_radius;
	vec3 c0 = sample_src(uv + vec2(-d.x, -d.y));
	vec3 c1 = sample_src(uv + vec2(0.0, -d.y));
	vec3 c2 = sample_src(uv + vec2(d.x, -d.y));
	vec3 c3 = sample_src(uv + vec2(-d.x, 0.0));
	vec3 c4 = sample_src(uv);
	vec3 c5 = sample_src(uv + vec2(d.x, 0.0));
	vec3 c6 = sample_src(uv + vec2(-d.x, d.y));
	vec3 c7 = sample_src(uv + vec2(0.0, d.y));
	vec3 c8 = sample_src(uv + vec2(d.x, d.y));

	vec3 tent = (c0 + c2 + c6 + c8) * (1.0 / 16.0) +
			(c1 + c3 + c5 + c7) * (2.0 / 16.0) +
			c4 * (4.0 / 16.0);

	vec3 higher = textureLod(higher_mip_color, uv, 0.0).rgb;
	// Energy-preserving running average across pyramid levels so uniform radiance L stays 1.0 * L.
	vec3 result = mix(higher, tent, clamp(params.upsample_weight, 0.0, 1.0));

	imageStore(dest_color, pos, vec4(result, 1.0));
#endif // MODE_UPSAMPLE
}
