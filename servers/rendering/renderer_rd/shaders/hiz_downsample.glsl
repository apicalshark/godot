#[compute]

#version 450

#VERSION_DEFINES

layout(local_size_x = 8, local_size_y = 8, local_size_z = 1) in;

#ifdef MODE_COPY_DEPTH_MSAA
layout(set = 0, binding = 0) uniform sampler2DMS source_msaa;
#else
layout(set = 0, binding = 0) uniform sampler2D source;
#endif
layout(r32f, set = 0, binding = 1) uniform restrict writeonly image2D dest;

layout(push_constant, std430) uniform Params {
	ivec2 dest_size;
	ivec2 src_size;
	int msaa_samples;
	int pad;
}
params;

void main() {
	ivec2 pixel_pos = ivec2(gl_GlobalInvocationID.xy);

	if (any(greaterThanEqual(pixel_pos, params.dest_size))) {
		return;
	}

#ifdef MODE_COPY_DEPTH_MSAA
	// Conservative Reverse-Z min() (farthest depth) across all MSAA subsamples so
	// partially-covered silhouette edges never produce false occlusion.
	float depth = 1.0;
	for (int s = 0; s < params.msaa_samples; s++) {
		depth = min(depth, texelFetch(source_msaa, pixel_pos, s).x);
	}
	imageStore(dest, pixel_pos, vec4(depth, 0.0, 0.0, 0.0));
#elif defined(MODE_COPY_DEPTH)
	float depth = texelFetch(source, pixel_pos, 0).x;
	imageStore(dest, pixel_pos, vec4(depth, 0.0, 0.0, 0.0));
#else
	ivec2 max_src = params.src_size - ivec2(1);
	ivec2 src_pos = pixel_pos * 2;

	// Reverse-Z Hi-Z pyramid: store the farthest depth (minimum value in Reverse-Z)
	// across the 2x2 parent footprint (plus conservative extra row/column for odd dimensions).
	float depth = texelFetch(source, min(src_pos + ivec2(0, 0), max_src), 0).x;
	depth = min(depth, texelFetch(source, min(src_pos + ivec2(1, 0), max_src), 0).x);
	depth = min(depth, texelFetch(source, min(src_pos + ivec2(0, 1), max_src), 0).x);
	depth = min(depth, texelFetch(source, min(src_pos + ivec2(1, 1), max_src), 0).x);

#ifdef MODE_ODD_WIDTH
	depth = min(depth, texelFetch(source, min(src_pos + ivec2(2, 0), max_src), 0).x);
	depth = min(depth, texelFetch(source, min(src_pos + ivec2(2, 1), max_src), 0).x);
#endif

#ifdef MODE_ODD_HEIGHT
	depth = min(depth, texelFetch(source, min(src_pos + ivec2(0, 2), max_src), 0).x);
	depth = min(depth, texelFetch(source, min(src_pos + ivec2(1, 2), max_src), 0).x);
#endif

#if defined(MODE_ODD_WIDTH) && defined(MODE_ODD_HEIGHT)
	depth = min(depth, texelFetch(source, min(src_pos + ivec2(2, 2), max_src), 0).x);
#endif

	imageStore(dest, pixel_pos, vec4(depth, 0.0, 0.0, 0.0));
#endif
}
