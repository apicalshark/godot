#[compute]

#version 450

#VERSION_DEFINES

#include "../cluster_data_inc.glsl"
#include "../decal_data_inc.glsl"
#include "../working_color_space_inc.glsl"

layout(local_size_x = 8, local_size_y = 8, local_size_z = 1) in;

layout(push_constant, std430) uniform Params {
	mat4 inv_projection;
	ivec2 screen_size;
	uint cluster_shift;
	uint cluster_width;

	uint cluster_type_size;
	uint max_cluster_element_count_div_32;
	uint cluster_use_exponential;
	uint decal_use_mipmaps;

	float cluster_z_scale;
	float cluster_z_offset;
	uint working_color_space;
	uint pad1;
}
params;

layout(set = 0, binding = 0) uniform sampler2D depth_tex;
layout(set = 0, binding = 1, std430) restrict readonly buffer ClusterBuffer {
	uint data[];
}
cluster_buffer;
layout(set = 0, binding = 2, std430) restrict readonly buffer Decals {
	DecalData data[];
}
decals;
layout(set = 0, binding = 3, std430) restrict readonly buffer DecalAtlasRects {
	vec4 data[];
}
decal_atlas_rects;
layout(set = 0, binding = 4) uniform texture2D decal_atlas;
layout(set = 0, binding = 5) uniform texture2D decal_atlas_srgb;
layout(set = 0, binding = 6) uniform sampler decal_sampler;

layout(rgba16f, set = 0, binding = 7) uniform restrict writeonly image2D dbuffer_albedo;
layout(rgba8, set = 0, binding = 8) uniform restrict writeonly image2D dbuffer_normal;
layout(rgba8, set = 0, binding = 9) uniform restrict writeonly image2D dbuffer_orm;

vec3 reconstruct_view_pos(ivec2 p_coord, float p_depth) {
	vec2 uv = (vec2(p_coord) + 0.5) / vec2(params.screen_size);
	vec4 clip = vec4(uv * 2.0 - 1.0, p_depth, 1.0);
	vec4 view = params.inv_projection * clip;
	return view.xyz / max(abs(view.w), 1e-6) * (view.w < 0.0 ? -1.0 : 1.0);
}

void cluster_get_item_range(uint p_offset, out uint item_min, out uint item_max, out uint item_from, out uint item_to) {
	uint item_min_max = cluster_buffer.data[p_offset];
	item_min = item_min_max & 0xFFFFu;
	item_max = item_min_max >> 16;

	item_from = item_min >> 5;
	item_to = (item_max == 0u) ? 0u : ((item_max - 1u) >> 5) + 1u;
}

uint cluster_get_range_clip_mask(uint i, uint z_min, uint z_max) {
	int local_min = clamp(int(z_min) - int(i) * 32, 0, 31);
	int mask_width = min(int(z_max) - int(z_min), 32 - local_min);
	return bitfieldInsert(uint(0), uint(0xFFFFFFFF), local_min, mask_width);
}

void main() {
	ivec2 pos = ivec2(gl_GlobalInvocationID.xy);
	if (any(greaterThanEqual(pos, params.screen_size))) {
		return;
	}

	float depth = texelFetch(depth_tex, pos, 0).r;
	if (depth <= 0.0) {
		imageStore(dbuffer_albedo, pos, vec4(0.0));
		imageStore(dbuffer_normal, pos, vec4(0.5, 0.5, 1.0, 0.0));
		imageStore(dbuffer_orm, pos, vec4(0.0));
		return;
	}

	vec3 vertex = reconstruct_view_pos(pos, depth);

	// Reconstruct view-space derivatives and geometric normal using 4-tap minimum-depth-delta
	// neighbors to avoid 1px silhouette normal_fade artifacts across depth discontinuities.
	ivec2 pos_r = min(pos + ivec2(1, 0), params.screen_size - ivec2(1));
	ivec2 pos_l = max(pos - ivec2(1, 0), ivec2(0));
	ivec2 pos_d = min(pos + ivec2(0, 1), params.screen_size - ivec2(1));
	ivec2 pos_u = max(pos - ivec2(0, 1), ivec2(0));

	float depth_r = texelFetch(depth_tex, pos_r, 0).r;
	float depth_l = texelFetch(depth_tex, pos_l, 0).r;
	float depth_d = texelFetch(depth_tex, pos_d, 0).r;
	float depth_u = texelFetch(depth_tex, pos_u, 0).r;

	bool use_r = (depth_r > 0.0) && (depth_l <= 0.0 || abs(depth_r - depth) <= abs(depth - depth_l));
	bool use_d = (depth_d > 0.0) && (depth_u <= 0.0 || abs(depth_d - depth) <= abs(depth - depth_u));

	vec3 vertex_ddx = use_r ? (reconstruct_view_pos(pos_r, depth_r) - vertex) : ((depth_l > 0.0) ? (vertex - reconstruct_view_pos(pos_l, depth_l)) : vec3(0.0));
	vec3 vertex_ddy = use_d ? (reconstruct_view_pos(pos_d, depth_d) - vertex) : ((depth_u > 0.0) ? (vertex - reconstruct_view_pos(pos_u, depth_u)) : vec3(0.0));

	vec3 cross_n = cross(vertex_ddy, vertex_ddx);
	float cross_len = length(cross_n);
	vec3 geo_normal = (cross_len > 1e-6) ? (cross_n / cross_len) : vec3(0.0, 0.0, 1.0);

	uvec2 cluster_pos = uvec2(pos) >> params.cluster_shift;
	uint cluster_offset = (params.cluster_width * cluster_pos.y + cluster_pos.x) * (params.max_cluster_element_count_div_32 + 32u);

	float cluster_z_f = (params.cluster_use_exponential != 0u) ? (log(max(-vertex.z, 1e-6)) * params.cluster_z_scale + params.cluster_z_offset) : (-vertex.z * params.cluster_z_scale + params.cluster_z_offset);
	uint cluster_z = uint(clamp(floor(cluster_z_f), 0.0, 31.0));

	uint cluster_decal_offset = cluster_offset + params.cluster_type_size * 3u;
	uint item_min;
	uint item_max;
	uint item_from;
	uint item_to;

	cluster_get_item_range(cluster_decal_offset + params.max_cluster_element_count_div_32 + cluster_z, item_min, item_max, item_from, item_to);

	vec3 accum_albedo = vec3(0.0);
	float out_albedo_w = 0.0;

	vec3 accum_normal = vec3(0.0);
	float out_normal_w = 0.0;

	vec3 accum_orm = vec3(0.0);
	float out_orm_w = 0.0;

	for (uint i = item_from; i < item_to; i++) {
		uint mask = cluster_buffer.data[cluster_decal_offset + i];
		mask &= cluster_get_range_clip_mask(i, item_min, item_max);

		while (mask != 0u) {
			uint bit = findMSB(mask);
			mask &= ~(1u << bit);

			uint decal_index = 32u * i + bit;
			DecalData decal = decals.data[decal_index];
			if (decal.mask == 0u) {
				continue;
			}

			vec4 decal_quat = decal_unpack_quat(decal);
			vec3 decal_pos = decal_get_position(decal);
			vec3 decal_inv_extents = decal_get_inv_extents(decal);
			vec3 decal_shear = decal_get_shear(decal);

			vec3 decal_local = decal_quat_inv_rotate(decal_quat, vertex - decal_pos);
			vec3 uv_local = vec3(
									decal_local.x + decal_shear.x * decal_local.y + decal_shear.y * decal_local.z,
									decal_local.y + decal_shear.z * decal_local.z,
									decal_local.z) *
							decal_inv_extents +
					vec3(0.5, 0.0, 0.5);
			if (any(lessThan(uv_local, vec3(0.0, -1.0, 0.0))) || any(greaterThan(uv_local, vec3(1.0)))) {
				continue;
			}

			mat3 decal_rot = decal_quat_to_mat3(decal_quat);
			vec2 upper_lower_fade = unpackHalf2x16(decal.upper_lower_fade);
			float fade = pow(1.0 - (uv_local.y > 0.0 ? uv_local.y : -uv_local.y), uv_local.y > 0.0 ? upper_lower_fade.x : upper_lower_fade.y);

			vec2 normal_fade_albedo_mix = decal_get_normal_fade_albedo_mix(decal);
			float normal_sign = decal_get_normal_sign(decal);

			if (normal_fade_albedo_mix.x > 0.0) {
				vec3 decal_up = normalize(decal_rot[1] - decal_shear.x * decal_rot[0]) * normal_sign;
				fade *= smoothstep(normal_fade_albedo_mix.x, 1.0, dot(geo_normal, decal_up) * 0.5 + 0.5);
			}

			vec3 ddx_local = vertex_ddx * decal_rot;
			vec3 ddy_local = vertex_ddy * decal_rot;
			vec2 ddx = vec2(ddx_local.x + decal_shear.x * ddx_local.y + decal_shear.y * ddx_local.z, ddx_local.z) * decal_inv_extents.xz;
			vec2 ddy = vec2(ddy_local.x + decal_shear.x * ddy_local.y + decal_shear.y * ddy_local.z, ddy_local.z) * decal_inv_extents.xz;

			vec4 decal_modulate = decal_get_modulate(decal);
			uint albedo_rect_idx = decal.atlas_albedo_normal & 0xFFFFu;
			if (albedo_rect_idx != 0u) {
				vec4 albedo_rect = decal_atlas_rects.data[albedo_rect_idx];
				vec4 decal_albedo;
				if (params.decal_use_mipmaps != 0u) {
					decal_albedo = textureGrad(sampler2D(decal_atlas_srgb, decal_sampler), uv_local.xz * albedo_rect.zw + albedo_rect.xy, ddx * albedo_rect.zw, ddy * albedo_rect.zw);
				} else {
					decal_albedo = textureLod(sampler2D(decal_atlas_srgb, decal_sampler), uv_local.xz * albedo_rect.zw + albedo_rect.xy, 0.0);
				}
				decal_albedo.rgb = working_color_space_from_rec709(decal_albedo.rgb, params.working_color_space);
				decal_albedo *= decal_modulate;
				decal_albedo.a *= fade;

				float a_mix = clamp(decal_albedo.a * normal_fade_albedo_mix.y, 0.0, 1.0);
				if (a_mix > 0.0) {
					accum_albedo = accum_albedo * (1.0 - a_mix) + decal_albedo.rgb * a_mix;
					out_albedo_w = 1.0 - (1.0 - out_albedo_w) * (1.0 - a_mix);
				}

				float base_a = clamp(decal_albedo.a, 0.0, 1.0);
				uint normal_rect_idx = decal.atlas_albedo_normal >> 16u;
				if (normal_rect_idx != 0u && base_a > 0.0) {
					vec4 normal_rect = decal_atlas_rects.data[normal_rect_idx];
					vec3 decal_normal;
					if (params.decal_use_mipmaps != 0u) {
						decal_normal = textureGrad(sampler2D(decal_atlas, decal_sampler), uv_local.xz * normal_rect.zw + normal_rect.xy, ddx * normal_rect.zw, ddy * normal_rect.zw).xyz;
					} else {
						decal_normal = textureLod(sampler2D(decal_atlas, decal_sampler), uv_local.xz * normal_rect.zw + normal_rect.xy, 0.0).xyz;
					}
					decal_normal.xy = decal_normal.xy * vec2(2.0, -2.0) - vec2(1.0, -1.0);
					decal_normal.z = sqrt(max(0.0, 1.0 - dot(decal_normal.xy, decal_normal.xy)));
					decal_normal = normalize((decal_rot * decal_normal.xzy) * normal_sign);

					accum_normal = accum_normal * (1.0 - base_a) + decal_normal * base_a;
					out_normal_w = 1.0 - (1.0 - out_normal_w) * (1.0 - base_a);
				}

				uint orm_rect_idx = decal.atlas_orm_emission & 0xFFFFu;
				if (orm_rect_idx != 0u && base_a > 0.0) {
					vec4 orm_rect = decal_atlas_rects.data[orm_rect_idx];
					vec3 decal_orm;
					if (params.decal_use_mipmaps != 0u) {
						decal_orm = textureGrad(sampler2D(decal_atlas, decal_sampler), uv_local.xz * orm_rect.zw + orm_rect.xy, ddx * orm_rect.zw, ddy * orm_rect.zw).xyz;
					} else {
						decal_orm = textureLod(sampler2D(decal_atlas, decal_sampler), uv_local.xz * orm_rect.zw + orm_rect.xy, 0.0).xyz;
					}
					accum_orm = accum_orm * (1.0 - base_a) + decal_orm * base_a;
					out_orm_w = 1.0 - (1.0 - out_orm_w) * (1.0 - base_a);
				}
			}
		}
	}

	// Store premultiplied HDR albedo in RGBA16F (preserves decal_modulate > 1.0 and avoids 8-bit banding).
	imageStore(dbuffer_albedo, pos, vec4(max(accum_albedo, vec3(0.0)), clamp(out_albedo_w, 0.0, 1.0)));

	float norm_len = length(accum_normal);
	vec3 final_normal = (norm_len > 1e-5) ? (accum_normal / norm_len) : vec3(0.0, 0.0, 1.0);
	imageStore(dbuffer_normal, pos, vec4(final_normal * 0.5 + 0.5, clamp(out_normal_w, 0.0, 1.0)));

	vec3 final_orm = (out_orm_w > 1e-5) ? (accum_orm / out_orm_w) : vec3(0.0);
	imageStore(dbuffer_orm, pos, vec4(clamp(final_orm, vec3(0.0), vec3(1.0)), clamp(out_orm_w, 0.0, 1.0)));
}
