#[compute]
#version 450

#VERSION_DEFINES

// References:
// https://www.gamedevs.org/uploads/real-shading-in-unreal-engine-4.pdf
// https://google.github.io/filament/Filament.html
// https://learnopengl.com/PBR/IBL/Specular-IBL
// Kulla & Conty 2017, "Revisiting Physically Based Shading at Imageworks"

#ifdef MODE_KULLA_CONTY_RSF1_AVG

layout(local_size_x = 32, local_size_y = 1, local_size_z = 1) in;

layout(r16f, set = 0, binding = 0) uniform restrict writeonly image2D avg_image;
layout(r16f, set = 0, binding = 1) uniform restrict readonly image2D rsf1_image;

#define KC_SIZE 32

void main() {
	int alpha_idx = int(gl_GlobalInvocationID.x);
	if (alpha_idx >= KC_SIZE) {
		return;
	}

	// Cosine-weighted hemisphere average: R_sF1_avg(alpha) = 2 * integral_0^1 R_sF1(mu, alpha) * mu dmu
	// Using trapezoidal rule over endpoint-mapped texels mu_i = i / (KC_SIZE - 1).
	float avg = 0.0;
	for (int i = 0; i < KC_SIZE; ++i) {
		float mu = float(i) / float(KC_SIZE - 1);
		float rsf1 = imageLoad(rsf1_image, ivec2(i, alpha_idx)).r;
		float w = (i == 0 || i == KC_SIZE - 1) ? 0.5 : 1.0;
		avg += w * rsf1 * mu;
	}
	avg = clamp(2.0 * avg / float(KC_SIZE - 1), 0.0, 0.9999);
	imageStore(avg_image, ivec2(alpha_idx, 0), vec4(avg, 0.0, 0.0, 1.0));
}

#else // !MODE_KULLA_CONTY_RSF1_AVG

layout(local_size_x = 8, local_size_y = 8, local_size_z = 1) in;

#ifdef MODE_KULLA_CONTY_RSF1
layout(r16f, set = 0, binding = 0) uniform restrict writeonly image2D current_image;
#define KC_SIZE 32
#else
layout(rg16f, set = 0, binding = 0) uniform restrict writeonly image2D current_image;
#endif

#define M_PI 3.14159265359
#define SAMPLE_COUNT 1024
#define SIZE 128

#define saturate(x) clamp(x, 0, 1)

// http://holger.dammertz.org/stuff/notes_HammersleyOnHemisphere.html
// efficient VanDerCorpus calculation
float radical_inverse_vdc(uint bits) {
	bits = (bits << 16u) | (bits >> 16u);
	bits = ((bits & 0x55555555u) << 1u) | ((bits & 0xAAAAAAAAu) >> 1u);
	bits = ((bits & 0x33333333u) << 2u) | ((bits & 0xCCCCCCCCu) >> 2u);
	bits = ((bits & 0x0F0F0F0Fu) << 4u) | ((bits & 0xF0F0F0F0u) >> 4u);
	bits = ((bits & 0x00FF00FFu) << 8u) | ((bits & 0xFF00FF00u) >> 8u);
	return float(bits) * 2.3283064365386963e-10; // / 0x100000000
}

vec2 hammersley(uint i, float n) {
	return vec2(float(i) / n, radical_inverse_vdc(i));
}

vec3 importance_sample_ggx_alpha(vec2 Xi, vec3 N, float alpha) {
	float phi = 2.0 * M_PI * Xi.x;
	float cosTheta = sqrt((1.0 - Xi.y) / (1.0 + (alpha * alpha - 1.0) * Xi.y));
	float sinTheta = sqrt(max(1.0 - cosTheta * cosTheta, 0.0));

	// from spherical coordinates to cartesian coordinates - halfway vector
	vec3 H;
	H.x = cos(phi) * sinTheta;
	H.y = sin(phi) * sinTheta;
	H.z = cosTheta;

	// from tangent-space H vector to world-space sample vector
	vec3 up = abs(N.z) < 0.999 ? vec3(0.0, 0.0, 1.0) : vec3(1.0, 0.0, 0.0);
	vec3 tangent = normalize(cross(up, N));
	vec3 bitangent = cross(N, tangent);

	vec3 sampleVec = tangent * H.x + bitangent * H.y + N * H.z;
	return normalize(sampleVec);
}

#ifdef MODE_KULLA_CONTY_RSF1

// Matches Godot's V_GGX visibility term in scene_forward_lights_inc.glsl so f_ss + f_ms conserves energy.
float v_ggx_hammon(float NdotL, float NdotV, float alpha) {
	return 0.5 / max(mix(2.0 * NdotL * NdotV, NdotL + NdotV, alpha), 1e-6);
}

float integrate_kulla_conty_rsf1(float n_dot_v, float alpha) {
	vec3 v = vec3(sqrt(max(1.0 - n_dot_v * n_dot_v, 0.0)), 0.0, n_dot_v);
	vec3 n = vec3(0.0, 0.0, 1.0);
	float accum = 0.0;

	for (uint i = 0; i < SAMPLE_COUNT; ++i) {
		vec2 Xi = hammersley(i, float(SAMPLE_COUNT));
		vec3 h = importance_sample_ggx_alpha(Xi, n, alpha);
		vec3 l = normalize(2.0 * dot(v, h) * h - v);

		float n_dot_l = saturate(l.z);
		float n_dot_h = saturate(h.z);
		float v_dot_h = saturate(dot(v, h));

		if (n_dot_l > 0.0 && n_dot_h > 1e-5) {
			float V = v_ggx_hammon(n_dot_l, n_dot_v, alpha);
			accum += (4.0 * V * n_dot_l * v_dot_h) / n_dot_h;
		}
	}

	return clamp(accum / float(SAMPLE_COUNT), 0.0, 1.0);
}

void main() {
	ivec2 pos = ivec2(gl_GlobalInvocationID.xy);
	if (pos.x >= KC_SIZE || pos.y >= KC_SIZE) {
		return;
	}
	float mu = clamp(float(pos.x) / float(KC_SIZE - 1), 1e-4, 1.0);
	float alpha = mix(0.045, 1.0, float(pos.y) / float(KC_SIZE - 1));
	float rsf1 = integrate_kulla_conty_rsf1(mu, alpha);
	imageStore(current_image, pos, vec4(rsf1, 0.0, 0.0, 1.0));
}

#else // Default Filament 128x128 DFG LUT

vec3 importance_sample_ggx(vec2 Xi, vec3 N, float roughness) {
	return importance_sample_ggx_alpha(Xi, N, roughness * roughness);
}

float geometry_schlick_ggx(float NdotV, float roughness) {
	// note that we use a different k for IBL
	float a = roughness;
	float k = (a * a) / 2.0;

	float nom = NdotV;
	float denom = NdotV * (1.0 - k) + k;

	return nom / denom;
}

float geometry_smith(vec3 N, vec3 V, vec3 L, float roughness) {
	float NdotV = saturate(dot(N, V));
	float NdotL = saturate(dot(N, L));
	float ggx2 = geometry_schlick_ggx(NdotV, roughness);
	float ggx1 = geometry_schlick_ggx(NdotL, roughness);

	return ggx1 * ggx2;
}

vec2 integrate_brdf(float n_dot_v, float roughness) {
	vec3 v = vec3(sqrt(1.0 - n_dot_v * n_dot_v), 0, n_dot_v);
	vec3 n = vec3(0.0f, 0.0f, 1.0f);
	float A = 0.0f;
	float B = 0.0f;
	float C = 0.0f;

	for (uint i = 0; i < SAMPLE_COUNT; ++i) {
		vec2 Xi = hammersley(i, SAMPLE_COUNT);
		vec3 h = importance_sample_ggx(Xi, n, roughness);
		vec3 l = normalize(2.0 * dot(v, h) * h - v);

		float n_dot_l = saturate(l.z);
		float n_dot_h = saturate(h.z);
		float v_dot_h = saturate(dot(v, h));

		if (n_dot_l > 0.0) {
			float G = geometry_smith(n, v, l, roughness);
			float G_Vis = (G * v_dot_h) / (n_dot_h * n_dot_v);
			float Fc = pow(1.0 - v_dot_h, 5.0);

			// LDFG term for multiscattering
			// https://google.github.io/filament/Filament.html#toc5.3.4.7
			A += Fc * G_Vis;
			B += G_Vis;
		}
	}

	A /= float(SAMPLE_COUNT);
	B /= float(SAMPLE_COUNT);

	return vec2(A, B);
}

void main() {
	ivec2 pos = ivec2(gl_GlobalInvocationID.xy);
	float roughness = float(SIZE - pos.y + 0.5f) / SIZE;
	float NdotV = float(pos.x + 0.5f) / SIZE;
	vec2 brdf = integrate_brdf(NdotV, roughness);
	imageStore(current_image, pos, vec4(brdf, 0.0, 1.0));
}

#endif // MODE_KULLA_CONTY_RSF1
#endif // MODE_KULLA_CONTY_RSF1_AVG
