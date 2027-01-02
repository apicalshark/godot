// Shared modern tonemappers (Khronos PBR Neutral, GT / Uchimura) and perceptual ICtCp highlight display mapping.
// Included by both tonemap.glsl and tonemap_mobile.glsl; expects `params.output_max_value` and `params.tonemapper_params`.

// Khronos PBR Neutral tone mapper with paper-white-preserving HDR peak scaling.
// Reference: https://github.com/KhronosGroup/ToneMapping/tree/main/PBR_Neutral
vec3 tonemap_khronos_pbr_neutral(vec3 color) {
	const float start_compression = 0.8 - 0.04;
	const float desaturation = 0.15;

	// Keep the Fresnel toe offset fixed in paper-white units so SDR shadows and midtones
	// are identical between SDR (output_max_value = 1.0) and HDR displays.
	float x = min(color.r, min(color.g, color.b));
	float offset = x < 0.08 ? x - 6.25 * x * x : 0.04;
	color -= offset;

	float peak_scale = max(params.output_max_value, 1.0);
	float ks = start_compression * peak_scale;
	float peak = max(color.r, max(color.g, color.b));
	if (peak < ks) {
		return color;
	}

	float d = peak_scale - ks;
	float new_peak = peak_scale - d * d / (peak + d - ks);
	color *= new_peak / peak;

	float g = 1.0 - 1.0 / (desaturation * (peak - new_peak) / peak_scale + 1.0);
	return mix(color, vec3(new_peak), g);
}

// GT / Uchimura (2017/2018) parametric tone curve.
vec3 tonemap_gt_uchimura(vec3 color) {
	const float P = params.tonemapper_params.x;
	const float S0 = params.tonemapper_params.y;
	const float S1 = params.tonemapper_params.z;
	const float CP = params.tonemapper_params.w;
	const float m = 0.22;
	const float c = 1.33;

	vec3 w0 = vec3(1.0) - smoothstep(vec3(0.0), vec3(m), color);
	vec3 w2 = step(vec3(S0), color);
	vec3 w1 = vec3(1.0) - w0 - w2;

	// Guard pow() base strictly > 0 to avoid NaN on GPUs lowering pow(0, c) to exp2(c * log2(0)).
	vec3 T = mix(vec3(0.0), m * pow(max(color / m, vec3(1e-6)), vec3(c)), greaterThan(color, vec3(0.0)));
	vec3 L = color;
	vec3 S = vec3(P) - (P - S1) * exp(CP * (color - S0));

	return T * w0 + L * w1 + S * w2;
}

// ST 2084 PQ OETF / EOTF helpers for ICtCp highlight display mapping.
vec3 pq_oetf(vec3 x) {
	const float m1 = 0.1593017578125;
	const float m2 = 78.84375;
	const float c1 = 0.8359375;
	const float c2 = 18.8515625;
	const float c3 = 18.6875;
	vec3 y = mix(vec3(0.0), pow(max(x, vec3(1e-10)), vec3(m1)), greaterThan(x, vec3(0.0)));
	return pow(max((c1 + c2 * y) / (1.0 + c3 * y), vec3(1e-10)), vec3(m2));
}

float pq_oetf_scalar(float x) {
	const float m1 = 0.1593017578125;
	const float m2 = 78.84375;
	const float c1 = 0.8359375;
	const float c2 = 18.8515625;
	const float c3 = 18.6875;
	float y = (x > 0.0) ? pow(max(x, 1e-10), m1) : 0.0;
	return pow(max((c1 + c2 * y) / (1.0 + c3 * y), 1e-10), m2);
}

vec3 pq_eotf(vec3 x) {
	const float m1 = 0.1593017578125;
	const float m2 = 78.84375;
	const float c1 = 0.8359375;
	const float c2 = 18.8515625;
	const float c3 = 18.6875;
	vec3 p = mix(vec3(0.0), pow(max(x, vec3(1e-10)), vec3(1.0 / m2)), greaterThan(x, vec3(0.0)));
	vec3 num = max(p - c1, vec3(0.0));
	return mix(vec3(0.0), pow(max(num / max(c2 - c3 * p, vec3(1e-6)), vec3(1e-10)), vec3(1.0 / m1)), greaterThan(num, vec3(0.0)));
}

vec3 working_to_ictcp(vec3 rgb, uint working_color_space) {
	mat3 rgb_to_lms;
	if (working_color_space == WORKING_COLOR_SPACE_REC2020) {
		// Exact ITU-R BT.2100 Rec.2020 -> Dolby LMS matrix (column-major).
		rgb_to_lms = mat3(
				vec3(0.41210938, 0.16674805, 0.02416992),
				vec3(0.52392578, 0.72045898, 0.07543945),
				vec3(0.06396484, 0.11279297, 0.90039062));
	} else if (working_color_space == WORKING_COLOR_SPACE_ACESCG) {
		// Exact combined ACEScg -> Rec.2020 -> Dolby LMS matrix (column-major, row-sum normalized to 1.0).
		rgb_to_lms = mat3(
				vec3(0.42126067, 0.16887903, 0.02011157),
				vec3(0.51644698, 0.71756700, 0.05252983),
				vec3(0.06229234, 0.11355397, 0.92735860));
	} else {
		// Exact combined Rec.709 -> Rec.2020 -> Dolby LMS matrix (column-major, D65 row-sum normalized to 1.0).
		rgb_to_lms = mat3(
				vec3(0.29580935, 0.15624898, 0.03513566),
				vec3(0.62310130, 0.72732572, 0.15657473),
				vec3(0.08108934, 0.11642530, 0.80828961));
	}
	// Scale linear scene white (1.0) to 100 nits in ST 2084 [0..10000 nits].
	vec3 lms = max(rgb_to_lms * rgb, vec3(0.0)) * 0.01;
	vec3 lms_pq = pq_oetf(lms);

	const mat3 lms_to_ictcp = mat3(
			vec3(0.5, 1.61376953, 4.37817383),
			vec3(0.5, -3.32348633, -4.24560547),
			vec3(0.0, 1.70971680, -0.13256836));
	return lms_to_ictcp * lms_pq;
}

vec3 ictcp_to_working(vec3 ictcp, uint working_color_space) {
	const mat3 ictcp_to_lms = mat3(
			vec3(1.0, 1.0, 1.0),
			vec3(0.00860904, -0.00860904, 0.56003134),
			vec3(0.11102963, -0.11102963, -0.32062717));
	vec3 lms_pq = ictcp_to_lms * ictcp;
	vec3 lms = pq_eotf(lms_pq) * 100.0;

	mat3 lms_to_rgb;
	if (working_color_space == WORKING_COLOR_SPACE_REC2020) {
		// Exact inverse of Rec.2020 -> LMS (column-major).
		lms_to_rgb = mat3(
				vec3(3.43660669, -0.79132956, -0.02594990),
				vec3(-2.50645212, 1.98360045, -0.09891371),
				vec3(0.06984542, -0.19227090, 1.12486361));
	} else if (working_color_space == WORKING_COLOR_SPACE_ACESCG) {
		// Exact inverse of ACEScg -> LMS (column-major).
		lms_to_rgb = mat3(
				vec3(3.33467838, -0.78036563, -0.02811549),
				vec3(-2.40519539, 1.96905562, -0.05937498),
				vec3(0.07051702, -0.18868999, 1.08749047));
	} else {
		// Exact inverse of Rec.709 -> LMS (column-major).
		lms_to_rgb = mat3(
				vec3(6.17336274, -1.32431150, -0.01181690),
				vec3(-5.32038057, 2.56022642, -0.26467203),
				vec3(0.14701783, -0.23591492, 1.27648894));
	}
	return max(lms_to_rgb * lms, vec3(0.0));
}

// Perceptual ICtCp luma-chroma highlight display mapping.
// Preserves hue and full chromaticity for in-gamut SDR midtones while smoothly rolling HDR highlights
// toward neutral white of matching peak luminance (avoiding pure-primary luminance collapse).
vec3 apply_ictcp_highlight_mapping(vec3 color_in, vec3 color_tonemapped, uint working_color_space) {
	vec3 cin = max(color_in, vec3(0.0));
	vec3 ctm = max(color_tonemapped, vec3(0.0));
	vec3 ictcp_in = working_to_ictcp(cin, working_color_space);
	vec3 ictcp_tm = working_to_ictcp(ctm, working_color_space);

	float peak = max(params.output_max_value, 1.0);
	float i_max = pq_oetf_scalar(peak * 0.01);
	float max_in = max(cin.r, max(cin.g, cin.b));
	float max_tm = max(ctm.r, max(ctm.g, ctm.b));

	// HDR-excess-gated shoulder desaturation: strictly 0.0 for all in-gamut SDR colors (max_in <= peak),
	// smoothly ramping for HDR highlights above display peak.
	float hdr_excess = max(max_in - peak, 0.0) / peak;
	float hdr_gate = smoothstep(0.0, 0.5, hdr_excess);
	float i_shoulder = smoothstep(0.85 * i_max, i_max, ictcp_tm.x) * hdr_gate;
	float desat_t = max(hdr_excess / (hdr_excess + 4.0), i_shoulder * 0.35);

	vec2 chroma_in = ictcp_in.yz;
	vec2 chroma_tm = ictcp_tm.yz;
	float len_in = length(chroma_in);
	float len_tm = length(chroma_tm);
	vec2 chroma_out = (len_in > 1e-5) ? (chroma_in * (min(len_in, len_tm) / len_in) * (1.0 - desat_t)) : vec2(0.0);

	// Blend PQ intensity toward neutral white of matching peak as chroma attenuates so bright primaries roll
	// smoothly toward white rather than darkening toward gray.
	float i_white = pq_oetf_scalar(max_tm * 0.01);
	float i_out = mix(ictcp_tm.x, i_white, desat_t);

	vec3 rgb = ictcp_to_working(vec3(i_out, chroma_out), working_color_space);
	// Luminance-preserving gamut clip to [0, peak] to prevent channel overshoot after chroma restoration.
	float max_c = max(rgb.r, max(rgb.g, rgb.b));
	if (max_c > peak) {
		vec3 luma_weights = working_color_space_luminance_weights(working_color_space);
		float luma = clamp(dot(rgb, luma_weights), 0.0, peak);
		float t = (peak - luma) / max(max_c - luma, 1e-5);
		rgb = mix(vec3(luma), rgb, clamp(t, 0.0, 1.0));
	}
	return clamp(rgb, vec3(0.0), vec3(peak));
}
