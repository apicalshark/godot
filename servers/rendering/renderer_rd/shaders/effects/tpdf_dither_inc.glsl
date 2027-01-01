// Shared Triangular Probability Density Function (TPDF) dithering helper (+/- 1 LSB, zero mean).
// Uses independent PCG-hashed uniform samples r0, r1 in [0, 1) so (r0 - r1) follows a true TPDF on [-1, 1].
uint tpdf_pcg_hash(uint v) {
	uint state = v * 747796405u + 2891336453u;
	uint word = ((state >> ((state >> 28u) + 4u)) ^ state) * 277803737u;
	return (word >> 22u) ^ word;
}

vec3 tpdf_dither(vec2 frag_coord, float bit_alignment_divisor, uint frame_index) {
	uvec2 px = uvec2(max(frag_coord, vec2(0.0)));
	uint h0 = tpdf_pcg_hash(px.x ^ tpdf_pcg_hash(px.y ^ tpdf_pcg_hash(frame_index)));
	uint h1 = tpdf_pcg_hash(h0 ^ 0x9e3779b9u);
	float r0 = float(h0 & 0x00ffffffu) * (1.0 / 16777216.0);
	float r1 = float(h1 & 0x00ffffffu) * (1.0 / 16777216.0);
	return vec3(r0 - r1) / bit_alignment_divisor;
}
