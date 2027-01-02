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
	ivec2 src_size;
	ivec2 dst_size;
	int scale_shift;
	float z_near;
	float z_far;
	uint is_orthogonal;
}
params;

#ifdef USE_MULTIVIEW
layout(location = 0) in vec3 uv_interp;
layout(set = 0, binding = 0) uniform sampler2DArray source_depth;
#else
layout(location = 0) in vec2 uv_interp;
layout(set = 0, binding = 0) uniform sampler2D source_depth;
#endif

layout(location = 0) out float linear_depth_out;

float linearize_reverse_z(float p_depth) {
	if (params.is_orthogonal != 0u) {
		return mix(params.z_far, params.z_near, p_depth);
	}
	// Godot Reverse-Z perspective projection:
	// ndc_z = (z_near * z_far) / (z_view * (z_far - z_near)) + z_near / (z_far - z_near) (approx)
	// Exact inverse for Reverse-Z with near -> 1.0, far -> 0.0:
	float denom = max(params.z_near + p_depth * (params.z_far - params.z_near), 1e-6);
	return (params.z_near * params.z_far) / denom;
}

void main() {
	ivec2 dst_coord = ivec2(gl_FragCoord.xy);
	ivec2 safe_dst_size = max(params.dst_size, ivec2(1));
	// Proportional source-interval mapping matches both the reduced-res viewport transform
	// and vfx_bilateral_upsample.glsl on odd viewport dimensions (exact 2x2 / 4x4 on even sizes).
	ivec2 src_start = (dst_coord * params.src_size) / safe_dst_size;
	ivec2 src_end = ((dst_coord + ivec2(1)) * params.src_size + safe_dst_size - ivec2(1)) / safe_dst_size;
	src_end = min(max(src_start + ivec2(1), src_end), params.src_size);

	// Conservative Reverse-Z minimum (farthest depth in the block) prevents premature
	// clipping of soft particles near foreground silhouettes; bilateral upsample handles edge rejection.
	float min_depth = 1.0;
	for (int sy = src_start.y; sy < src_end.y; sy++) {
		for (int sx = src_start.x; sx < src_end.x; sx++) {
			ivec2 sc = clamp(ivec2(sx, sy), ivec2(0), params.src_size - ivec2(1));
#ifdef USE_MULTIVIEW
			float d = texelFetch(source_depth, ivec3(sc, int(uv_interp.z)), 0).r;
#else
			float d = texelFetch(source_depth, sc, 0).r;
#endif
			min_depth = min(min_depth, d);
		}
	}

	gl_FragDepth = min_depth;
	linear_depth_out = linearize_reverse_z(min_depth);
}
