// Functions related to gi/sdfgi and directional lightmaps for our forward renderers

// Valve HL2 Radiosity Normal Mapping (RNM) orthonormal tangent-space basis.
// Tilted arctan(sqrt(2)) ~= 54.74 deg away from the geometric surface normal (+z).
const vec3 LIGHTMAP_HL2_RNM_BASIS[3] = vec3[](
		vec3(0.816496580927726, 0.0, 0.5773502691896257), // (sqrt(2/3), 0, 1/sqrt(3))
		vec3(-0.408248290463863, 0.7071067811865475, 0.5773502691896257), // (-1/sqrt(6), +1/sqrt(2), 1/sqrt(3))
		vec3(-0.408248290463863, -0.7071067811865475, 0.5773502691896257) // (-1/sqrt(6), -1/sqrt(2), 1/sqrt(3))
);

// Fixed oblique rotation R in SO(3) whose z-equator (rn.z == 0) avoids all
// 6 cardinal axes (±X, ±Y, ±Z), 45-deg diagonals, and cube diagonals.
// Rows: r0 = (7, 0, -3)/sqrt(58), r1 = (-15, 58, -35)/sqrt(4814), r2 = (3, 5, 7)/sqrt(83).
const mat3 LIGHTMAP_RNM_OBLIQUE_ROT = mat3(
		vec3(0.9191450300180578, -0.2161929009092708, 0.32929277996907086),
		vec3(0.0, 0.8359458835158471, 0.5488212999484515),
		vec3(-0.39391929857916763, -0.5044501021216319, 0.7683498199278321));

// Duff et al. 2017, "Building an Orthonormal Basis, Revisited" (JCGT), evaluated
// in the obliquely rotated frame so no axis-aligned wall, floor, or ceiling lands
// on the sign-flip discontinuity at z == 0.
mat3 lightmap_rnm_build_tangent_frame(vec3 p_geo_normal) {
	vec3 n = normalize(p_geo_normal);
	vec3 rn = LIGHTMAP_RNM_OBLIQUE_ROT * n;
	float s = rn.z >= 0.0 ? 1.0 : -1.0;
	float a = -1.0 / (s + rn.z);
	float b = rn.x * rn.y * a;
	vec3 rt = vec3(1.0 + s * rn.x * rn.x * a, s * b, -s * rn.x);
	vec3 rb = vec3(b, s + rn.y * rn.y * a, -rn.y);
	mat3 inv_rot = transpose(LIGHTMAP_RNM_OBLIQUE_ROT);
	return mat3(inv_rot * rt, inv_rot * rb, n);
}

// Reconstructs strictly non-negative diffuse irradiance from 3 HL2 RNM RGB slices
// using orthonormal linear-dot reconstruction (Mitchell et al. 2006).
vec3 lightmap_decode_hl2_rnm(vec3 p_geo_normal, vec3 p_shading_normal, vec3 p_l0, vec3 p_l1, vec3 p_l2) {
	mat3 tbn = lightmap_rnm_build_tangent_frame(p_geo_normal);
	vec3 n_t = vec3(
			dot(p_shading_normal, tbn[0]),
			dot(p_shading_normal, tbn[1]),
			dot(p_shading_normal, tbn[2]));

	float d0 = max(0.0, dot(n_t, LIGHTMAP_HL2_RNM_BASIS[0]));
	float d1 = max(0.0, dot(n_t, LIGHTMAP_HL2_RNM_BASIS[1]));
	float d2 = max(0.0, dot(n_t, LIGHTMAP_HL2_RNM_BASIS[2]));

	vec3 c0 = max(p_l0, vec3(0.0));
	vec3 c1 = max(p_l1, vec3(0.0));
	vec3 c2 = max(p_l2, vec3(0.0));

	return d0 * c0 + d1 * c1 + d2 * c2;
}

// Reconstructs a dominant light direction (in lightmap space) and normalized directionality [0, 1]
// from the 3 HL2 RNM irradiance lobes for directional lightmap specular approximation.
bool lightmap_rnm_dominant_direction(vec3 p_geo_normal, vec3 p_l0, vec3 p_l1, vec3 p_l2, out vec3 r_lightmap_dir, out float r_directionality) {
	const vec3 luminance_weights = vec3(0.2126, 0.7152, 0.0722);
	float l0_luma = dot(max(p_l0, vec3(0.0)), luminance_weights);
	float l1_luma = dot(max(p_l1, vec3(0.0)), luminance_weights);
	float l2_luma = dot(max(p_l2, vec3(0.0)), luminance_weights);
	float total_luma = l0_luma + l1_luma + l2_luma;

	if (total_luma <= 1e-5) {
		r_lightmap_dir = p_geo_normal;
		r_directionality = 0.0;
		return false;
	}

	vec3 dom_dir_t = l0_luma * LIGHTMAP_HL2_RNM_BASIS[0] + l1_luma * LIGHTMAP_HL2_RNM_BASIS[1] + l2_luma * LIGHTMAP_HL2_RNM_BASIS[2];
	float dom_len = length(dom_dir_t);
	if (dom_len <= 1e-5) {
		r_lightmap_dir = p_geo_normal;
		r_directionality = 0.0;
		return false;
	}

	mat3 tbn = lightmap_rnm_build_tangent_frame(p_geo_normal);
	r_lightmap_dir = normalize(tbn * (dom_dir_t / dom_len));
	// Uniform lighting yields dom_len / total_luma = 1 / sqrt(3); a single lobe yields 1.0.
	const float inv_sqrt3 = 0.5773502691896257;
	r_directionality = clamp((dom_len / total_luma - inv_sqrt3) / (1.0 - inv_sqrt3), 0.0, 1.0);
	return r_directionality > 1e-5;
}

// Upper-hemisphere 6-vertex regular icosahedron basis for Ambient Dice (Iwanicki & Sloan 2017):
// 1 zenith vertex + 5 upper pentagonal ring vertices tilted arctan(2) ~= 63.435 deg from +Z.
const vec3 LIGHTMAP_AMBIENT_DICE_BASIS[6] = vec3[](
		vec3(0.0, 0.0, 1.0),
		vec3(0.8944271909999159, 0.0, 0.4472135954999579),
		vec3(0.2763932022500210, 0.8506508083520399, 0.4472135954999579),
		vec3(-0.7236067977499789, 0.5257311121191336, 0.4472135954999579),
		vec3(-0.7236067977499789, -0.5257311121191336, 0.4472135954999579),
		vec3(0.2763932022500210, -0.8506508083520399, 0.4472135954999579));

// Reconstructs strictly non-negative diffuse irradiance from 6 Ambient Dice RGB slices
// using a normalized cos^2/cos^4 hemispherical RBF partition of unity.
vec3 lightmap_decode_ambient_dice(vec3 p_geo_normal, vec3 p_shading_normal, vec3 p_l0, vec3 p_l1, vec3 p_l2, vec3 p_l3, vec3 p_l4, vec3 p_l5) {
	mat3 tbn = lightmap_rnm_build_tangent_frame(p_geo_normal);
	vec3 n_t = vec3(
			dot(p_shading_normal, tbn[0]),
			dot(p_shading_normal, tbn[1]),
			dot(p_shading_normal, tbn[2]));

	vec3 lobes[6] = vec3[](
			max(p_l0, vec3(0.0)),
			max(p_l1, vec3(0.0)),
			max(p_l2, vec3(0.0)),
			max(p_l3, vec3(0.0)),
			max(p_l4, vec3(0.0)),
			max(p_l5, vec3(0.0)));

	vec3 accum = vec3(0.0);
	float weight_sum = 0.0;
	for (int i = 0; i < 6; i++) {
		float d = max(0.0, dot(n_t, LIGHTMAP_AMBIENT_DICE_BASIS[i]));
		float d2 = d * d;
		float w = 0.25 * d2 + 0.75 * d2 * d2;
		accum += w * lobes[i];
		weight_sum += w;
	}

	return accum / max(weight_sum, 1e-5);
}

// Reconstructs a dominant light direction (in lightmap space) and normalized directionality [0, 1]
// from the 6 Ambient Dice irradiance lobes for directional lightmap specular approximation.
bool lightmap_ambient_dice_dominant_direction(vec3 p_geo_normal, vec3 p_l0, vec3 p_l1, vec3 p_l2, vec3 p_l3, vec3 p_l4, vec3 p_l5, out vec3 r_lightmap_dir, out float r_directionality) {
	const vec3 luminance_weights = vec3(0.2126, 0.7152, 0.0722);
	float lumas[6] = float[](
			dot(max(p_l0, vec3(0.0)), luminance_weights),
			dot(max(p_l1, vec3(0.0)), luminance_weights),
			dot(max(p_l2, vec3(0.0)), luminance_weights),
			dot(max(p_l3, vec3(0.0)), luminance_weights),
			dot(max(p_l4, vec3(0.0)), luminance_weights),
			dot(max(p_l5, vec3(0.0)), luminance_weights));

	float total_luma = 0.0;
	vec3 dom_dir_t = vec3(0.0);
	for (int i = 0; i < 6; i++) {
		total_luma += lumas[i];
		dom_dir_t += lumas[i] * LIGHTMAP_AMBIENT_DICE_BASIS[i];
	}

	if (total_luma <= 1e-5) {
		r_lightmap_dir = p_geo_normal;
		r_directionality = 0.0;
		return false;
	}

	float dom_len = length(dom_dir_t);
	if (dom_len <= 1e-5) {
		r_lightmap_dir = p_geo_normal;
		r_directionality = 0.0;
		return false;
	}

	mat3 tbn = lightmap_rnm_build_tangent_frame(p_geo_normal);
	r_lightmap_dir = normalize(tbn * (dom_dir_t / dom_len));
	// Isotropic lighting yields dom_len / total_luma = (1 + sqrt(5)) / 6 ~= 0.53934466; a single lobe yields 1.0.
	const float isotropic_ratio = 0.5393446629166316;
	r_directionality = clamp((dom_len / total_luma - isotropic_ratio) / (1.0 - isotropic_ratio), 0.0, 1.0);
	return r_directionality > 1e-5;
}

#ifndef FORWARD_MOBILE_LIGHTMAP_ONLY

//standard voxel cone trace
vec4 voxel_cone_trace(texture3D probe, vec3 cell_size, vec3 pos, vec3 direction, float tan_half_angle, float max_distance, float p_bias) {
	float dist = p_bias;
	vec4 color = vec4(0.0);

	while (dist < max_distance && color.a < 0.95) {
		float diameter = max(1.0, 2.0 * tan_half_angle * dist);
		vec3 uvw_pos = (pos + dist * direction) * cell_size;
		float half_diameter = diameter * 0.5;
		//check if outside, then break
		if (any(greaterThan(abs(uvw_pos - 0.5), vec3(0.5f + half_diameter * cell_size)))) {
			break;
		}
		vec4 scolor = textureLod(sampler3D(probe, DEFAULT_SAMPLER_LINEAR_WITH_MIPMAPS_CLAMP), uvw_pos, log2(diameter));
		float a = (1.0 - color.a);
		color += a * scolor;
		dist += half_diameter;
	}

	return color;
}

vec4 voxel_cone_trace_45_degrees(texture3D probe, vec3 cell_size, vec3 pos, vec3 direction, float tan_half_angle, float max_distance, float p_bias) {
	float dist = p_bias;
	vec4 color = vec4(0.0);
	float radius = max(0.5, tan_half_angle * dist);
	float lod_level = log2(radius * 2.0);

	while (dist < max_distance && color.a < 0.95) {
		vec3 uvw_pos = (pos + dist * direction) * cell_size;

		//check if outside, then break
		if (any(greaterThan(abs(uvw_pos - 0.5), vec3(0.5f + radius * cell_size)))) {
			break;
		}
		vec4 scolor = textureLod(sampler3D(probe, DEFAULT_SAMPLER_LINEAR_WITH_MIPMAPS_CLAMP), uvw_pos, lod_level);
		lod_level += 1.0;

		float a = (1.0 - color.a);
		scolor *= a;
		color += scolor;
		dist += radius;
		radius = max(0.5, tan_half_angle * dist);
	}

	return color;
}

void voxel_gi_compute(uint index, vec3 position, vec3 normal, vec3 ref_vec, mat3 normal_xform, float roughness, vec3 ambient, vec3 environment, inout vec4 out_spec, inout vec4 out_diff) {
	position = (voxel_gi_instances.data[index].xform * vec4(position, 1.0)).xyz;
	ref_vec = normalize((voxel_gi_instances.data[index].xform * vec4(ref_vec, 0.0)).xyz);
	normal = normalize((voxel_gi_instances.data[index].xform * vec4(normal, 0.0)).xyz);

	position += normal * voxel_gi_instances.data[index].normal_bias;

	//this causes corrupted pixels, i have no idea why..
	if (any(bvec2(any(lessThan(position, vec3(0.0))), any(greaterThan(position, voxel_gi_instances.data[index].bounds))))) {
		return;
	}

	vec3 blendv = abs(position / voxel_gi_instances.data[index].bounds * 2.0 - 1.0);
	float blend = clamp(1.0 - max(blendv.x, max(blendv.y, blendv.z)), 0.0, 1.0);
	//float blend=1.0;

	float max_distance = length(voxel_gi_instances.data[index].octree_size);
	vec3 cell_size = 1.0 / voxel_gi_instances.data[index].octree_size;

	//radiance

#define MAX_CONE_DIRS 4

	vec3 cone_dirs[MAX_CONE_DIRS] = vec3[](
			vec3(0.707107, 0.0, 0.707107),
			vec3(0.0, 0.707107, 0.707107),
			vec3(-0.707107, 0.0, 0.707107),
			vec3(0.0, -0.707107, 0.707107));

	float cone_weights[MAX_CONE_DIRS] = float[](0.25, 0.25, 0.25, 0.25);
	float cone_angle_tan = 0.98269;

	vec3 light = vec3(0.0);

	for (int i = 0; i < MAX_CONE_DIRS; i++) {
		vec3 dir = normalize((voxel_gi_instances.data[index].xform * vec4(normal_xform * cone_dirs[i], 0.0)).xyz);

		vec4 cone_light = voxel_cone_trace_45_degrees(voxel_gi_textures[index], cell_size, position, dir, cone_angle_tan, max_distance, voxel_gi_instances.data[index].bias);

		if (voxel_gi_instances.data[index].blend_ambient) {
			cone_light.rgb = mix(ambient, cone_light.rgb, min(1.0, cone_light.a / 0.95));
		}

		light += cone_weights[i] * cone_light.rgb;
	}

	light *= voxel_gi_instances.data[index].dynamic_range * voxel_gi_instances.data[index].exposure_normalization;
	out_diff += vec4(light * blend, blend);

	//irradiance
	vec4 irr_light = voxel_cone_trace(voxel_gi_textures[index], cell_size, position, ref_vec, tan(roughness * 0.5 * M_PI * 0.99), max_distance, voxel_gi_instances.data[index].bias);
	if (voxel_gi_instances.data[index].blend_ambient) {
		irr_light.rgb = mix(environment, irr_light.rgb, min(1.0, irr_light.a / 0.95));
	}
	irr_light.rgb *= voxel_gi_instances.data[index].dynamic_range * voxel_gi_instances.data[index].exposure_normalization;
	//irr_light=vec3(0.0);

	out_spec += vec4(irr_light.rgb * blend, blend);
}

vec2 octahedron_wrap(vec2 v) {
	vec2 signVal;
	signVal.x = v.x >= 0.0 ? 1.0 : -1.0;
	signVal.y = v.y >= 0.0 ? 1.0 : -1.0;
	return (1.0 - abs(v.yx)) * signVal;
}

vec2 octahedron_encode(vec3 n) {
	// https://twitter.com/Stubbesaurus/status/937994790553227264
	n /= (abs(n.x) + abs(n.y) + abs(n.z));
	n.xy = n.z >= 0.0 ? n.xy : octahedron_wrap(n.xy);
	n.xy = n.xy * 0.5 + 0.5;
	return n.xy;
}

void sdfgi_process(uint cascade, vec3 cascade_pos, vec3 cam_pos, vec3 cam_normal, vec3 cam_specular_normal, bool use_specular, float roughness, out vec3 diffuse_light, out vec3 specular_light, out float blend) {
	cascade_pos += cam_normal * sdfgi.normal_bias;

	vec3 base_pos = floor(cascade_pos);
	//cascade_pos += mix(vec3(0.0),vec3(0.01),lessThan(abs(cascade_pos-base_pos),vec3(0.01))) * cam_normal;
	ivec3 probe_base_pos = ivec3(base_pos);

	vec4 diffuse_accum = vec4(0.0);
	vec3 specular_accum;

	ivec3 tex_pos = ivec3(probe_base_pos.xy, int(cascade));
	tex_pos.x += probe_base_pos.z * sdfgi.probe_axis_size;
	tex_pos.xy = tex_pos.xy * (SDFGI_OCT_SIZE + 2) + ivec2(1);

	vec3 diffuse_posf = (vec3(tex_pos) + vec3(octahedron_encode(cam_normal) * float(SDFGI_OCT_SIZE), 0.0)) * sdfgi.lightprobe_tex_pixel_size;

	vec3 specular_posf;

	if (use_specular) {
		specular_accum = vec3(0.0);
		specular_posf = (vec3(tex_pos) + vec3(octahedron_encode(cam_specular_normal) * float(SDFGI_OCT_SIZE), 0.0)) * sdfgi.lightprobe_tex_pixel_size;
	}

	vec4 light_accum = vec4(0.0);
	float weight_accum = 0.0;

	for (uint j = 0; j < 8; j++) {
		ivec3 offset = (ivec3(j) >> ivec3(0, 1, 2)) & ivec3(1, 1, 1);
		ivec3 probe_posi = probe_base_pos;
		probe_posi += offset;

		// Compute weight

		vec3 probe_pos = vec3(probe_posi);
		vec3 probe_to_pos = cascade_pos - probe_pos;
		vec3 probe_dir = normalize(-probe_to_pos);

		vec3 trilinear = vec3(1.0) - abs(probe_to_pos);
		float weight = trilinear.x * trilinear.y * trilinear.z * max(0.005, dot(cam_normal, probe_dir));

		// Compute lightprobe occlusion

		if (sdfgi.use_occlusion) {
			ivec3 occ_indexv = abs((sdfgi.cascades[cascade].probe_world_offset + probe_posi) & ivec3(1, 1, 1)) * ivec3(1, 2, 4);
			vec4 occ_mask = mix(vec4(0.0), vec4(1.0), equal(ivec4(occ_indexv.x | occ_indexv.y), ivec4(0, 1, 2, 3)));

			vec3 occ_pos = clamp(cascade_pos, probe_pos - sdfgi.occlusion_clamp, probe_pos + sdfgi.occlusion_clamp) * sdfgi.probe_to_uvw;
			occ_pos.z += float(cascade);
			if (occ_indexv.z != 0) { //z bit is on, means index is >=4, so make it switch to the other half of textures
				occ_pos.x += 1.0;
			}

			occ_pos *= sdfgi.occlusion_renormalize;
			float occlusion = dot(textureLod(sampler3D(sdfgi_occlusion_cascades, SAMPLER_LINEAR_CLAMP), occ_pos, 0.0), occ_mask);

			weight *= max(occlusion, 0.01);
		}

		// Compute lightprobe texture position

		vec3 diffuse;
		vec3 pos_uvw = diffuse_posf;
		pos_uvw.xy += vec2(offset.xy) * sdfgi.lightprobe_uv_offset.xy;
		pos_uvw.x += float(offset.z) * sdfgi.lightprobe_uv_offset.z;
		diffuse = textureLod(sampler2DArray(sdfgi_lightprobe_texture, SAMPLER_LINEAR_CLAMP), pos_uvw, 0.0).rgb;

		diffuse_accum += vec4(diffuse * weight * sdfgi.cascades[cascade].exposure_normalization, weight);

		if (use_specular) {
			vec3 specular = vec3(0.0);
			vec3 pos_uvw = specular_posf;
			pos_uvw.xy += vec2(offset.xy) * sdfgi.lightprobe_uv_offset.xy;
			pos_uvw.x += float(offset.z) * sdfgi.lightprobe_uv_offset.z;
			if (roughness < 0.99) {
				specular = textureLod(sampler2DArray(sdfgi_lightprobe_texture, SAMPLER_LINEAR_CLAMP), pos_uvw + vec3(0, 0, float(sdfgi.max_cascades)), 0.0).rgb;
			}
			if (roughness > 0.5) {
				specular = mix(specular, textureLod(sampler2DArray(sdfgi_lightprobe_texture, SAMPLER_LINEAR_CLAMP), pos_uvw, 0.0).rgb, (roughness - 0.5) * 2.0);
			}

			specular_accum += specular * weight * sdfgi.cascades[cascade].exposure_normalization;
		}
	}

	if (diffuse_accum.a > 0.0) {
		diffuse_accum.rgb /= diffuse_accum.a;
	}

	diffuse_light = diffuse_accum.rgb;

	if (use_specular) {
		if (diffuse_accum.a > 0.0) {
			specular_accum /= diffuse_accum.a;
		}

		specular_light = specular_accum;
	}

	{
		//process blend
		float blend_from = (float(sdfgi.probe_axis_size - 1) / 2.0) - 2.5;
		float blend_to = blend_from + 2.0;

		vec3 inner_pos = cam_pos * sdfgi.cascades[cascade].to_probe;

		float len = length(inner_pos);

		inner_pos = abs(normalize(inner_pos));
		len *= max(inner_pos.x, max(inner_pos.y, inner_pos.z));

		if (len >= blend_from) {
			blend = smoothstep(blend_from, blend_to, len);
		} else {
			blend = 0.0;
		}
	}
}

#endif // !FORWARD_MOBILE_LIGHTMAP_ONLY
