// Shared Triangular Probability Density Function (TPDF) dithering helper (+/- 1 LSB, zero mean).
// Uses Jimenez (2014) Interleaved Gradient Noise with golden-ratio temporal offset.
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
