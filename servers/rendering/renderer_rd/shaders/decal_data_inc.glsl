struct DecalData {
	float pos_x;
	float pos_y;
	float pos_z;
	uint mask;

	float inv_ext_x;
	float inv_ext_y;
	float inv_ext_z;
	uint shear_xy_xz;

	uint quat_ab;
	uint quat_c_shear_yz;
	uint atlas_albedo_normal;
	uint atlas_orm_emission;

	uint modulate_rg;
	uint modulate_ba;
	uint upper_lower_fade;
	uint packed_fade_mix_energy;
};

vec4 decal_unpack_quat(DecalData d) {
	const float DECAL_QUAT_SCALE = 0.7071067811865475 / 16383.0;
	float a = float(bitfieldExtract(int(d.quat_ab), 0, 15)) * DECAL_QUAT_SCALE;
	float b = float(bitfieldExtract(int(d.quat_ab), 16, 15)) * DECAL_QUAT_SCALE;
	float c = float(bitfieldExtract(int(d.quat_c_shear_yz), 0, 15)) * DECAL_QUAT_SCALE;
	float w = sqrt(max(0.0, 1.0 - (a * a + b * b + c * c)));
	uint idx = ((d.quat_ab >> 15u) & 1u) | (((d.quat_ab >> 31u) & 1u) << 1u);
	vec4 q;
	if (idx == 0u) {
		q = vec4(w, a, b, c);
	} else if (idx == 1u) {
		q = vec4(a, w, b, c);
	} else if (idx == 2u) {
		q = vec4(a, b, w, c);
	} else {
		q = vec4(a, b, c, w);
	}
	return normalize(q);
}

float decal_get_normal_sign(DecalData d) {
	return ((d.quat_c_shear_yz & 0x8000u) != 0u) ? -1.0 : 1.0;
}

vec3 decal_get_shear(DecalData d) {
	return vec3(unpackHalf2x16(d.shear_xy_xz), unpackHalf2x16(d.quat_c_shear_yz).y);
}

vec2 decal_get_normal_fade_albedo_mix(DecalData d) {
	return unpackUnorm4x8(d.packed_fade_mix_energy).xy;
}

float decal_get_emission_energy(DecalData d) {
	return unpackHalf2x16(d.packed_fade_mix_energy).y;
}

vec3 decal_quat_inv_rotate(vec4 q, vec3 v) {
	vec3 t = 2.0 * cross(q.xyz, v);
	return v - q.w * t + cross(q.xyz, t);
}

mat3 decal_quat_to_mat3(vec4 q) {
	vec3 q2 = q.xyz + q.xyz;
	vec3 xx_yy_zz = q.xyz * q2;
	float xy = q.x * q2.y;
	float xz = q.x * q2.z;
	float yz = q.y * q2.z;
	float wx = q.w * q2.x;
	float wy = q.w * q2.y;
	float wz = q.w * q2.z;
	return mat3(
			vec3(1.0 - (xx_yy_zz.y + xx_yy_zz.z), xy + wz, xz - wy),
			vec3(xy - wz, 1.0 - (xx_yy_zz.x + xx_yy_zz.z), yz + wx),
			vec3(xz + wy, yz - wx, 1.0 - (xx_yy_zz.x + xx_yy_zz.y)));
}

vec3 decal_get_position(DecalData d) {
	return vec3(d.pos_x, d.pos_y, d.pos_z);
}

vec3 decal_get_inv_extents(DecalData d) {
	return vec3(d.inv_ext_x, d.inv_ext_y, d.inv_ext_z);
}

vec4 decal_get_modulate(DecalData d) {
	return vec4(unpackHalf2x16(d.modulate_rg), unpackHalf2x16(d.modulate_ba));
}
