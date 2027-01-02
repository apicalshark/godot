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

#ifdef USE_MULTIVIEW
layout(location = 0) in vec3 uv_interp;
layout(set = 0, binding = 0) uniform sampler2DArray wboit_accum_tex;
layout(set = 0, binding = 1) uniform sampler2DArray wboit_revealage_tex;
#else
layout(location = 0) in vec2 uv_interp;
layout(set = 0, binding = 0) uniform sampler2D wboit_accum_tex;
layout(set = 0, binding = 1) uniform sampler2D wboit_revealage_tex;
#endif

layout(location = 0) out vec4 frag_color;

void main() {
#ifdef USE_MULTIVIEW
	ivec3 coord = ivec3(ivec2(gl_FragCoord.xy), int(uv_interp.z));
	vec4 accum = texelFetch(wboit_accum_tex, coord, 0);
	float revealage = texelFetch(wboit_revealage_tex, coord, 0).r;
#else
	ivec2 coord = ivec2(gl_FragCoord.xy);
	vec4 accum = texelFetch(wboit_accum_tex, coord, 0);
	float revealage = texelFetch(wboit_revealage_tex, coord, 0).r;
#endif

	// Sanitize any unexpected non-finite values defensively.
	if (isnan(revealage) || isinf(revealage)) {
		revealage = 1.0;
	}
	revealage = clamp(revealage, 0.0, 1.0);

	if (revealage >= 0.9999) {
		discard;
	}

	if (any(isnan(accum)) || any(isinf(accum))) {
		accum = vec4(0.0);
	}

	vec3 avg_color = accum.rgb / max(accum.a, 1e-5);
	avg_color = clamp(avg_color, vec3(0.0), vec3(65504.0));

	// Hardware blend state is (SRC_ALPHA, ONE_MINUS_SRC_ALPHA):
	// C_final = avg_color * (1.0 - revealage) + C_bg * revealage
	frag_color = vec4(avg_color, 1.0 - revealage);
}
