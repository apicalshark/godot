#[vertex]

#version 450

#VERSION_DEFINES

layout(location = 0) out vec2 uv_interp;

void main() {
	vec2 vertex_base;
	if (gl_VertexIndex == 0) {
		vertex_base = vec2(-1.0, -1.0);
	} else if (gl_VertexIndex == 1) {
		vertex_base = vec2(-1.0, 3.0);
	} else {
		vertex_base = vec2(3.0, -1.0);
	}
	gl_Position = vec4(vertex_base, 0.0, 1.0);
	uv_interp = clamp(vertex_base, vec2(0.0, 0.0), vec2(1.0, 1.0)) * 2.0;
}

#[fragment]

#version 450

#VERSION_DEFINES

layout(location = 0) in vec2 uv_interp;

layout(set = 0, binding = 0) uniform sampler2D current_spatial_color;
layout(set = 0, binding = 1) uniform sampler2D prev_spatial_color;
layout(set = 0, binding = 2) uniform sampler2D current_velocity;
layout(set = 0, binding = 3) uniform sampler2D prev_velocity;
layout(set = 0, binding = 4) uniform sampler2D edge_mask;

#define FLAG_USE_8_BIT_DEBANDING (1u << 0)
#define FLAG_USE_10_BIT_DEBANDING (1u << 1)
#define FLAG_USE_TPDF_DITHERING (1u << 2)
#define FLAG_FIRST_FRAME (1u << 3)

layout(push_constant, std430) uniform Params {
	vec2 inv_size;
	float velocity_sensitivity; // K = 30.0 (Jimenez 2012)
	uint flags;

	uint frame_index;
	uint pad[3];
}
params;

layout(location = 0) out vec4 frag_color;

vec3 rgb_to_ycocg(vec3 rgb) {
	float y = 0.25 * rgb.r + 0.5 * rgb.g + 0.25 * rgb.b;
	float co = 0.5 * rgb.r - 0.5 * rgb.b;
	float cg = -0.25 * rgb.r + 0.5 * rgb.g - 0.25 * rgb.b;
	return vec3(y, co, cg);
}

vec3 ycocg_to_rgb(vec3 ycocg) {
	float tmp = ycocg.x - ycocg.z;
	return vec3(tmp + ycocg.y, ycocg.x + ycocg.z, tmp - ycocg.y);
}

vec3 screen_space_dither(vec2 frag_coord, float bit_alignment_divisor) {
	vec3 dither = vec3(dot(vec2(171.0, 231.0), frag_coord));
	dither.rgb = fract(dither.rgb / vec3(103.0, 71.0, 97.0));
	return (dither.rgb - 0.5) / bit_alignment_divisor;
}

#include "tpdf_dither_inc.glsl"

void main() {
	vec4 curr = textureLod(current_spatial_color, uv_interp, 0.0);

	if (!bool(params.flags & FLAG_FIRST_FRAME)) {
		vec2 v_curr = textureLod(current_velocity, uv_interp, 0.0).rg;
		vec2 prev_uv = uv_interp + v_curr;

		if (all(greaterThanEqual(prev_uv, vec2(0.0))) && all(lessThanEqual(prev_uv, vec2(1.0)))) {
			vec2 v_prev = textureLod(prev_velocity, prev_uv, 0.0).rg;
			vec3 prev = textureLod(prev_spatial_color, prev_uv, 0.0).rgb;

			// 3x3 YCoCg neighborhood clamp to suppress residual ghosting on animated materials / disocclusions.
			vec3 y_min = rgb_to_ycocg(curr.rgb);
			vec3 y_max = y_min;
			for (int dy = -1; dy <= 1; dy++) {
				for (int dx = -1; dx <= 1; dx++) {
					if (dx == 0 && dy == 0) {
						continue;
					}
					vec3 n = rgb_to_ycocg(textureLod(current_spatial_color, uv_interp + vec2(float(dx), float(dy)) * params.inv_size, 0.0).rgb);
					y_min = min(y_min, n);
					y_max = max(y_max, n);
				}
			}
			vec3 prev_clamped = clamp(ycocg_to_rgb(clamp(rgb_to_ycocg(prev), y_min, y_max)), vec3(0.0), vec3(1.0));

			// Jimenez (2012) finite 2-frame velocity-weighted resolve:
			// w = 0.5 * max(0, 1 - K * | ||v_c|| - ||v_p|| | ), K = 30.
			float speed_diff = abs(length(v_curr) - length(v_prev));
			float weight = 0.5 * max(0.0, 1.0 - params.velocity_sensitivity * speed_diff);

			// Edge-isolated / responsive AA weighting with 5-tap cross dilation of SMAA's left/top edge mask
			// so both sides of horizontal and vertical edges receive symmetric full temporal weight (up to 50% blend),
			// while non-edge interior pixels retain a 0.25x weight multiplier (up to 12.5% blend) to suppress
			// residual subpixel shimmer from the 2-frame diagonal jitter without noticeably softening interior textures.
			vec2 e0 = textureLod(edge_mask, uv_interp, 0.0).rg;
			vec2 e1 = textureLod(edge_mask, uv_interp + vec2(params.inv_size.x, 0.0), 0.0).rg;
			vec2 e2 = textureLod(edge_mask, uv_interp - vec2(params.inv_size.x, 0.0), 0.0).rg;
			vec2 e3 = textureLod(edge_mask, uv_interp + vec2(0.0, params.inv_size.y), 0.0).rg;
			vec2 e4 = textureLod(edge_mask, uv_interp - vec2(0.0, params.inv_size.y), 0.0).rg;
			vec2 edges = max(e0, max(max(e1, e2), max(e3, e4)));
			float edge_strength = max(edges.r, edges.g);
			weight *= mix(0.25, 1.0, step(0.01, edge_strength));

			curr.rgb = mix(curr.rgb, prev_clamped, weight);
		}
	}

	if (bool(params.flags & FLAG_USE_8_BIT_DEBANDING)) {
		if (bool(params.flags & FLAG_USE_TPDF_DITHERING)) {
			curr.rgb += tpdf_dither(gl_FragCoord.xy, 255.0, params.frame_index);
		} else {
			curr.rgb += screen_space_dither(gl_FragCoord.xy, 255.0);
		}
	} else if (bool(params.flags & FLAG_USE_10_BIT_DEBANDING)) {
		if (bool(params.flags & FLAG_USE_TPDF_DITHERING)) {
			curr.rgb += tpdf_dither(gl_FragCoord.xy, 1023.0, params.frame_index);
		} else {
			curr.rgb += screen_space_dither(gl_FragCoord.xy, 1023.0);
		}
	}

	frag_color = curr;
}
