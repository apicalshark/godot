// Shared working primary color space constants, 3x3 gamut conversion matrices, and luminance weights.
// Keep enum values in sync with `RenderingDeviceCommons::WorkingColorSpace`.

#define WORKING_COLOR_SPACE_REC709 0u
#define WORKING_COLOR_SPACE_REC2020 1u
#define WORKING_COLOR_SPACE_ACESCG 2u

// Exact CIE 1931 Rec.709 (D65) -> Rec.2020 (D65) linear gamut matrix (column-major).
const mat3 REC709_TO_REC2020_MAT = mat3(
		vec3(0.62740390, 0.06909729, 0.01639144),
		vec3(0.32928304, 0.91954040, 0.08801331),
		vec3(0.04331307, 0.01136232, 0.89559525));

// Exact CIE 1931 Rec.2020 (D65) -> Rec.709 (D65) linear gamut matrix (column-major).
const mat3 REC2020_TO_REC709_MAT = mat3(
		vec3(1.66049100, -0.12455047, -0.01815076),
		vec3(-0.58764114, 1.13289990, -0.10057890),
		vec3(-0.07284986, -0.00834942, 1.11872966));

// Exact Rec.709 (D65) -> ACEScg / AP1 (D60) with Bradford chromatic adaptation (column-major).
const mat3 REC709_TO_ACESCG_MAT = mat3(
		vec3(0.61309740, 0.07019372, 0.02061559),
		vec3(0.33952315, 0.91635388, 0.10956977),
		vec3(0.04737945, 0.01345240, 0.86981463));

// Exact ACEScg / AP1 (D60) -> Rec.709 (D65) with Bradford chromatic adaptation (column-major).
const mat3 ACESCG_TO_REC709_MAT = mat3(
		vec3(1.70505099, -0.13025642, -0.02400336),
		vec3(-0.62179212, 1.14080474, -0.12896898),
		vec3(-0.08325887, -0.01054832, 1.15297233));

// Exact ACEScg / AP1 (D60) -> Rec.2020 (D65) with Bradford chromatic adaptation (column-major).
const mat3 ACESCG_TO_REC2020_MAT = mat3(
		vec3(1.02582475, -0.00223437, -0.00501335),
		vec3(-0.02005319, 1.00458650, -0.02529007),
		vec3(-0.00577156, -0.00235213, 1.03030342));

vec4 rec709_to_rec2020_rgba(vec4 color) {
	return vec4(REC709_TO_REC2020_MAT * color.rgb, color.a);
}

vec4 rec709_to_acescg_rgba(vec4 color) {
	return vec4(REC709_TO_ACESCG_MAT * color.rgb, color.a);
}

vec4 rec709_to_rec2020_rgba_cond(vec4 color, bool convert) {
	return convert ? rec709_to_rec2020_rgba(color) : color;
}

vec4 rec709_to_acescg_rgba_cond(vec4 color, bool convert) {
	return convert ? rec709_to_acescg_rgba(color) : color;
}

vec3 working_color_space_from_rec709(vec3 color, uint working_space) {
	if (working_space == WORKING_COLOR_SPACE_REC2020) {
		return REC709_TO_REC2020_MAT * color;
	} else if (working_space == WORKING_COLOR_SPACE_ACESCG) {
		return REC709_TO_ACESCG_MAT * color;
	}
	return color;
}

vec3 working_color_space_to_rec709(vec3 color, uint working_space) {
	if (working_space == WORKING_COLOR_SPACE_REC2020) {
		return REC2020_TO_REC709_MAT * color;
	} else if (working_space == WORKING_COLOR_SPACE_ACESCG) {
		return ACESCG_TO_REC709_MAT * color;
	}
	return color;
}

vec3 working_color_space_luminance_weights(uint working_space) {
	if (working_space == WORKING_COLOR_SPACE_REC2020) {
		return vec3(0.26270021, 0.67799807, 0.05930172);
	} else if (working_space == WORKING_COLOR_SPACE_ACESCG) {
		return vec3(0.27222872, 0.67408177, 0.05368952);
	}
	return vec3(0.2126, 0.7152, 0.0722);
}
