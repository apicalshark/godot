struct DecalData {
	float pos_x;
	float pos_y;
	float pos_z;
	uint mask;

	float inv_ext_x;
	float inv_ext_y;
	float inv_ext_z;
	uint packed_normal_fade_albedo_mix;

	uint quat_xy;
	uint quat_zw;
	uint atlas_albedo_normal;
	uint atlas_orm_emission;

	uint modulate_rg;
	uint modulate_ba;
	uint upper_lower_fade;
	float emission_energy;
};

vec4 decal_unpack_quat(DecalData d) {
	vec4 q = vec4(unpackSnorm2x16(d.quat_xy), unpackSnorm2x16(d.quat_zw));
	return normalize(q);
}

vec3 decal_quat_rotate(vec4 q, vec3 v) {
	vec3 t = 2.0 * cross(q.xyz, v);
	return v + q.w * t + cross(q.xyz, t);
}

vec3 decal_quat_inv_rotate(vec4 q, vec3 v) {
	vec3 t = 2.0 * cross(q.xyz, v);
	return v - q.w * t + cross(q.xyz, t);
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
