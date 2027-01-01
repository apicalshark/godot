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

#ifdef USE_MULTIVIEW
#extension GL_EXT_multiview : enable
#define ViewIndex gl_ViewIndex
#define SAMPLER_FORMAT sampler2DArray
#define SAMPLE_COLOR(m_uv) textureLod(source_color, vec3(clamp((m_uv), vec2(0.0), vec2(1.0)), ViewIndex), 0.0)
#else
#define SAMPLER_FORMAT sampler2D
#define SAMPLE_COLOR(m_uv) textureLod(source_color, clamp((m_uv), vec2(0.0), vec2(1.0)), 0.0)
#endif

layout(location = 0) in vec2 uv_interp;

layout(set = 0, binding = 0) uniform SAMPLER_FORMAT source_color;

#define FLAG_USE_8_BIT_DEBANDING (1 << 0)
#define FLAG_USE_10_BIT_DEBANDING (1 << 1)
#define FLAG_USE_TPDF_DITHERING (1 << 2)

layout(push_constant, std430) uniform Params {
	vec2 pixel_size;
	float strength;
	uint flags;

	uint frame_index;
	uint pad[3];
}
params;

layout(location = 0) out vec4 frag_color;

vec3 screen_space_dither(vec2 frag_coord, float bit_alignment_divisor) {
	vec3 dither = vec3(dot(vec2(171.0, 231.0), frag_coord));
	dither.rgb = fract(dither.rgb / vec3(103.0, 71.0, 97.0));
	return (dither.rgb - 0.5) / bit_alignment_divisor;
}

float interleaved_gradient_noise(vec2 pos) {
	const vec3 magic = vec3(0.06711056, 0.00583715, 52.9829189);
	return fract(magic.z * fract(dot(pos, magic.xy)));
}

vec3 tpdf_dither(vec2 frag_coord, float bit_alignment_divisor, uint frame_index) {
	vec2 temporal = vec2(float(frame_index & 63u) * 5.588238, float(frame_index & 63u) * 7.131943);
	vec2 p = frag_coord + temporal;
	float r0 = interleaved_gradient_noise(p);
	float r1 = interleaved_gradient_noise(p + vec2(47.0, 17.0));
	return vec3(r0 - r1) / bit_alignment_divisor;
}

void main() {
	// Post-AA radial chromatic aberration: shifts R outward and B inward from screen center.
	vec2 centered = uv_interp - vec2(0.5);
	float dist2 = dot(centered, centered);
	vec2 shift = centered * (params.strength * 0.015 * (0.5 + dist2));

	vec4 center = SAMPLE_COLOR(uv_interp);
	float r = SAMPLE_COLOR(uv_interp + shift).r;
	float b = SAMPLE_COLOR(uv_interp - shift).b;

	vec4 color = vec4(r, center.g, b, center.a);

	if (bool(params.flags & FLAG_USE_8_BIT_DEBANDING)) {
		if (bool(params.flags & FLAG_USE_TPDF_DITHERING)) {
			color.rgb += tpdf_dither(gl_FragCoord.xy, 255.0, params.frame_index);
		} else {
			color.rgb += screen_space_dither(gl_FragCoord.xy, 255.0);
		}
	} else if (bool(params.flags & FLAG_USE_10_BIT_DEBANDING)) {
		if (bool(params.flags & FLAG_USE_TPDF_DITHERING)) {
			color.rgb += tpdf_dither(gl_FragCoord.xy, 1023.0, params.frame_index);
		} else {
			color.rgb += screen_space_dither(gl_FragCoord.xy, 1023.0);
		}
	}

	frag_color = color;
}
