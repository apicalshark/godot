#ifndef CLUSTER_MATH_INC_GLSL
#define CLUSTER_MATH_INC_GLSL

#define CLUSTER_Z_SLICES 32u

#define CLUSTER_ELEMENT_TYPE_OMNI_LIGHT 0u
#define CLUSTER_ELEMENT_TYPE_SPOT_LIGHT 1u
#define CLUSTER_ELEMENT_TYPE_AREA_LIGHT 2u
#define CLUSTER_ELEMENT_TYPE_DECAL 3u
#define CLUSTER_ELEMENT_TYPE_REFLECTION_PROBE 4u
#define CLUSTER_ELEMENT_TYPE_MAX 5u

#define CLUSTER_NORMAL_CONE_MARGIN 0.06
#define CLUSTER_NORMAL_CONE_MAX_HALF_ANGLE 1.55

struct ClusterRenderElement {
	// Omni: xyz = view-space position, w = radius
	// Spot: xyz = view-space apex, w = range
	// Area/Decal/ReflectionProbe (OBB): xyz = view-space center, w = bounding radius (length(extents))
	vec4 pos_radius;
	// Spot: xyz = view-space unit direction, w = cos(half_angle)
	// OBB:  xyz = view-space unit axis X, w = half_extent.x
	vec4 dir_cos_or_axis_x;
	// Omni: y = soft-shadow light size, xzw = unused
	// Spot: x = sin(half_angle), y = soft-shadow light size, zw = unused
	// OBB:  xyz = view-space unit axis Y, w = half_extent.y
	vec4 sin_or_axis_y;
	// Spot: unused
	// OBB:  xyz = view-space unit axis Z, w = half_extent.z
	vec4 axis_z_ext_z;
};

uint cluster_slice_from_depth(float p_depth, float p_z_scale, float p_z_offset, bool p_exponential) {
	float slice_f = p_exponential ? (log(max(p_depth, 1e-6)) * p_z_scale + p_z_offset) : (p_depth * p_z_scale + p_z_offset);
	return uint(clamp(floor(slice_f), 0.0, float(CLUSTER_Z_SLICES - 1u)));
}

float cluster_depth_from_slice(uint p_slice, float p_z_scale, float p_z_offset, float p_z_far, bool p_exponential) {
	if (p_slice == 0u) {
		return 0.0;
	}
	if (p_slice >= CLUSTER_Z_SLICES) {
		return p_z_far;
	}
	if (p_exponential) {
		return exp((float(p_slice) - p_z_offset) / p_z_scale);
	}
	return (float(p_slice) - p_z_offset) / p_z_scale;
}

uint cluster_normal_to_bin54(vec3 p_n) {
	vec3 a = abs(p_n);
	uint face;
	float u;
	float v;
	if (a.x >= a.y && a.x >= a.z) {
		float inv = 1.0 / max(a.x, 1e-6);
		face = (p_n.x >= 0.0) ? 0u : 1u;
		u = p_n.y * inv;
		v = p_n.z * inv;
	} else if (a.y >= a.z) {
		float inv = 1.0 / max(a.y, 1e-6);
		face = (p_n.y >= 0.0) ? 2u : 3u;
		u = p_n.x * inv;
		v = p_n.z * inv;
	} else {
		float inv = 1.0 / max(a.z, 1e-6);
		face = (p_n.z >= 0.0) ? 4u : 5u;
		u = p_n.x * inv;
		v = p_n.y * inv;
	}

	uint iu = uint(clamp(floor((u * 0.5 + 0.5) * 3.0), 0.0, 2.0));
	uint iv = uint(clamp(floor((v * 0.5 + 0.5) * 3.0), 0.0, 2.0));
	return face * 9u + iv * 3u + iu;
}

vec3 cluster_bin54_face_dir(uint p_face, float p_u, float p_v) {
	vec3 d;
	if (p_face == 0u) {
		d = vec3(1.0, p_u, p_v);
	} else if (p_face == 1u) {
		d = vec3(-1.0, p_u, p_v);
	} else if (p_face == 2u) {
		d = vec3(p_u, 1.0, p_v);
	} else if (p_face == 3u) {
		d = vec3(p_u, -1.0, p_v);
	} else if (p_face == 4u) {
		d = vec3(p_u, p_v, 1.0);
	} else {
		d = vec3(p_u, p_v, -1.0);
	}
	return normalize(d);
}

// Converts a 54-bin normal occupancy mask into a conservative bounding normal cone:
// xyz = unit cone axis (view space), w = sin(half_angle). w >= 1.0 disables normal-cone culling.
vec4 cluster_normal_mask54_to_cone(uvec2 p_mask) {
	uint m0 = p_mask.x;
	uint m1 = p_mask.y & 0x3FFFFFu;
	if ((m0 | m1) == 0u) {
		return vec4(0.0, 0.0, 1.0, 1.0);
	}

	const float cell_step = 2.0 / 3.0;
	const float cell_half = 1.0 / 3.0;

	vec3 axis_sum = vec3(0.0);

	uint bits = m0;
	while (bits != 0u) {
		uint b = findLSB(bits);
		bits &= bits - 1u;
		uint face = b / 9u;
		uint rem = b - face * 9u;
		uint iv = rem / 3u;
		uint iu = rem - iv * 3u;
		float u = -1.0 + float(iu) * cell_step + cell_half;
		float v = -1.0 + float(iv) * cell_step + cell_half;
		axis_sum += cluster_bin54_face_dir(face, u, v);
	}

	bits = m1;
	while (bits != 0u) {
		uint b = 32u + findLSB(bits);
		bits &= bits - 1u;
		uint face = b / 9u;
		uint rem = b - face * 9u;
		uint iv = rem / 3u;
		uint iu = rem - iv * 3u;
		float u = -1.0 + float(iu) * cell_step + cell_half;
		float v = -1.0 + float(iv) * cell_step + cell_half;
		axis_sum += cluster_bin54_face_dir(face, u, v);
	}

	float sum_len_sq = dot(axis_sum, axis_sum);
	if (sum_len_sq < 1e-6) {
		return vec4(0.0, 0.0, 1.0, 1.0);
	}

	vec3 axis = axis_sum * inversesqrt(sum_len_sq);
	float min_cos = 1.0;

	bits = m0;
	while (bits != 0u) {
		uint b = findLSB(bits);
		bits &= bits - 1u;
		uint face = b / 9u;
		uint rem = b - face * 9u;
		uint iv = rem / 3u;
		uint iu = rem - iv * 3u;
		float u0 = -1.0 + float(iu) * cell_step;
		float v0 = -1.0 + float(iv) * cell_step;
		float u1 = u0 + cell_step;
		float v1 = v0 + cell_step;
		min_cos = min(min_cos, dot(axis, cluster_bin54_face_dir(face, u0, v0)));
		min_cos = min(min_cos, dot(axis, cluster_bin54_face_dir(face, u1, v0)));
		min_cos = min(min_cos, dot(axis, cluster_bin54_face_dir(face, u0, v1)));
		min_cos = min(min_cos, dot(axis, cluster_bin54_face_dir(face, u1, v1)));
	}

	bits = m1;
	while (bits != 0u) {
		uint b = 32u + findLSB(bits);
		bits &= bits - 1u;
		uint face = b / 9u;
		uint rem = b - face * 9u;
		uint iv = rem / 3u;
		uint iu = rem - iv * 3u;
		float u0 = -1.0 + float(iu) * cell_step;
		float v0 = -1.0 + float(iv) * cell_step;
		float u1 = u0 + cell_step;
		float v1 = v0 + cell_step;
		min_cos = min(min_cos, dot(axis, cluster_bin54_face_dir(face, u0, v0)));
		min_cos = min(min_cos, dot(axis, cluster_bin54_face_dir(face, u1, v0)));
		min_cos = min(min_cos, dot(axis, cluster_bin54_face_dir(face, u0, v1)));
		min_cos = min(min_cos, dot(axis, cluster_bin54_face_dir(face, u1, v1)));
	}

	float half_angle = acos(clamp(min_cos, -1.0, 1.0)) + CLUSTER_NORMAL_CONE_MARGIN;
	if (half_angle >= CLUSTER_NORMAL_CONE_MAX_HALF_ANGLE) {
		return vec4(axis, 1.0);
	}

	return vec4(axis, sin(half_angle));
}

bool cluster_sphere_intersects_aabb(vec3 p_center, float p_radius, vec3 p_aabb_min, vec3 p_aabb_max) {
	vec3 closest = clamp(p_center, p_aabb_min, p_aabb_max);
	vec3 delta = p_center - closest;
	return dot(delta, delta) <= p_radius * p_radius;
}

// Conservative analytic intersection between a spotlight spherical sector (apex, dir, range, cos_a, sin_a)
// and a view-space cluster AABB. Handles all apertures in (0, pi) including > 60 deg and >= 90 deg,
// as well as near-plane intersections.
bool cluster_spot_intersects_aabb(vec3 p_apex, vec3 p_dir, float p_range, float p_cos_a, float p_sin_a, vec3 p_aabb_min, vec3 p_aabb_max) {
	if (!cluster_sphere_intersects_aabb(p_apex, p_range, p_aabb_min, p_aabb_max)) {
		return false;
	}

	// Base cap plane test along spotlight axis.
	vec3 min_along_dir = mix(p_aabb_max, p_aabb_min, greaterThan(p_dir, vec3(0.0)));
	if (dot(min_along_dir - p_apex, p_dir) > p_range) {
		return false;
	}

	vec3 c = 0.5 * (p_aabb_min + p_aabb_max);
	float r = 0.5 * length(p_aabb_max - p_aabb_min);
	vec3 v = c - p_apex;
	float v_len_sq = dot(v, v);
	float v1 = dot(v, p_dir);
	float perp_sq = max(v_len_sq - v1 * v1, 0.0);

	if (p_cos_a >= 0.0) {
		// Half-angle <= 90 degrees: reject AABBs wholly behind the apex plane.
		vec3 max_along_dir = mix(p_aabb_min, p_aabb_max, greaterThan(p_dir, vec3(0.0)));
		if (dot(max_along_dir - p_apex, p_dir) < 0.0) {
			return false;
		}

		// Exact cone-vs-sphere distance test.
		float dist_closest = p_cos_a * sqrt(perp_sq) - v1 * p_sin_a;
		if (dist_closest > r) {
			return false;
		}
		if (v1 < -r * p_sin_a && v_len_sq > r * r) {
			return false;
		}
	} else {
		// Half-angle > 90 degrees: reject only if cluster sphere lies wholly inside the complement cone (-dir, pi - half_angle).
		float v1_c = -v1;
		float cos_c = -p_cos_a;
		if (v1_c > r && (cos_c * sqrt(perp_sq) - v1_c * p_sin_a) < -r) {
			return false;
		}
	}

	return true;
}

// Conservative SAT OBB-vs-AABB test (6 face axes + bounding sphere fast reject).
bool cluster_obb_intersects_aabb(vec3 p_center, float p_bound_radius, vec3 p_ax, vec3 p_ay, vec3 p_az, vec3 p_ext, vec3 p_aabb_min, vec3 p_aabb_max) {
	if (!cluster_sphere_intersects_aabb(p_center, p_bound_radius, p_aabb_min, p_aabb_max)) {
		return false;
	}

	vec3 aabb_center = 0.5 * (p_aabb_min + p_aabb_max);
	vec3 aabb_ext = 0.5 * (p_aabb_max - p_aabb_min);
	vec3 t = p_center - aabb_center;

	// 3 AABB axes (view-space X, Y, Z).
	vec3 obb_proj_on_aabb = abs(p_ax) * p_ext.x + abs(p_ay) * p_ext.y + abs(p_az) * p_ext.z;
	if (any(greaterThan(abs(t), aabb_ext + obb_proj_on_aabb))) {
		return false;
	}

	// 3 OBB axes.
	if (abs(dot(t, p_ax)) > p_ext.x + dot(aabb_ext, abs(p_ax))) {
		return false;
	}
	if (abs(dot(t, p_ay)) > p_ext.y + dot(aabb_ext, abs(p_ay))) {
		return false;
	}
	if (abs(dot(t, p_az)) > p_ext.z + dot(aabb_ext, abs(p_az))) {
		return false;
	}

	return true;
}

// Returns true iff a light at p_light_pos (with axial projection bias p_light_proj_bias and
// radial extent p_light_dist_bias) lies wholly behind all normals in p_normal_cone for every
// point inside the cluster AABB [p_aabb_min, p_aabb_max].
bool cluster_light_behind_normal_cone(vec3 p_light_pos, float p_light_proj_bias, float p_light_dist_bias, vec3 p_aabb_min, vec3 p_aabb_max, vec4 p_normal_cone) {
	float sin_half_angle = p_normal_cone.w;
	if (sin_half_angle >= 0.999) {
		return false;
	}

	vec3 axis = p_normal_cone.xyz;
	vec3 min_corner = mix(p_aabb_max, p_aabb_min, greaterThan(axis, vec3(0.0)));
	float max_proj = dot(p_light_pos - min_corner, axis) + p_light_proj_bias;
	if (max_proj >= 0.0) {
		return false;
	}

	vec3 far_delta = max(abs(p_light_pos - p_aabb_min), abs(p_light_pos - p_aabb_max));
	float max_dist = length(far_delta) + p_light_dist_bias;
	return max_proj < -sin_half_angle * max_dist;
}

#endif // CLUSTER_MATH_INC_GLSL
