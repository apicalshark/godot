/**************************************************************************/
/*  working_color_space.h                                                 */
/**************************************************************************/
/*                         This file is part of:                          */
/*                             GODOT ENGINE                               */
/*                        https://godotengine.org                         */
/**************************************************************************/
/* Copyright (c) 2014-present Godot Engine contributors (see AUTHORS.md). */
/* Copyright (c) 2007-2014 Juan Linietsky, Ariel Manzur.                  */
/*                                                                        */
/* Permission is hereby granted, free of charge, to any person obtaining  */
/* a copy of this software and associated documentation files (the        */
/* "Software"), to deal in the Software without restriction, including    */
/* without limitation the rights to use, copy, modify, merge, publish,    */
/* distribute, sublicense, and/or sell copies of the Software, and to     */
/* permit persons to whom the Software is furnished to do so, subject to  */
/* the following conditions:                                              */
/*                                                                        */
/* The above copyright notice and this permission notice shall be         */
/* included in all copies or substantial portions of the Software.        */
/*                                                                        */
/* THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND,        */
/* EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF     */
/* MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. */
/* IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY   */
/* CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT,   */
/* TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE      */
/* SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.                 */
/**************************************************************************/

#pragma once

#include "core/config/project_settings.h"
#include "core/math/color.h"
#include "core/math/vector3.h"
#include "servers/rendering/rendering_device_commons.h"

namespace WorkingColorSpaceUtil {

inline RenderingDeviceCommons::WorkingColorSpace get_working_color_space() {
	if (ProjectSettings::get_singleton() && ProjectSettings::get_singleton()->has_setting("rendering/color_space/working_primaries")) {
		int value = GLOBAL_GET("rendering/color_space/working_primaries");
		if (value == RenderingDeviceCommons::WORKING_COLOR_SPACE_REC2020) {
			return RenderingDeviceCommons::WORKING_COLOR_SPACE_REC2020;
		}
		if (value == RenderingDeviceCommons::WORKING_COLOR_SPACE_ACESCG) {
			return RenderingDeviceCommons::WORKING_COLOR_SPACE_ACESCG;
		}
	}
	return RenderingDeviceCommons::WORKING_COLOR_SPACE_REC709;
}

// Converts linear Rec.709 / sRGB primaries into the requested working primary color space.
// Rec.709 is a zero-cost no-op. Alpha is preserved unchanged.
inline Color rec709_linear_to_working(const Color &p_linear, RenderingDeviceCommons::WorkingColorSpace p_space) {
	if (p_space == RenderingDeviceCommons::WORKING_COLOR_SPACE_REC709) {
		return p_linear;
	}
	if (p_space == RenderingDeviceCommons::WORKING_COLOR_SPACE_REC2020) {
		// Exact CIE 1931 Rec.709 (D65) -> Rec.2020 (D65) linear gamut matrix.
		const float r = 0.62740390f * p_linear.r + 0.32928304f * p_linear.g + 0.04331307f * p_linear.b;
		const float g = 0.06909729f * p_linear.r + 0.91954040f * p_linear.g + 0.01136232f * p_linear.b;
		const float b = 0.01639144f * p_linear.r + 0.08801331f * p_linear.g + 0.89559525f * p_linear.b;
		return Color(r, g, b, p_linear.a);
	}
	if (p_space == RenderingDeviceCommons::WORKING_COLOR_SPACE_ACESCG) {
		// Exact Rec.709 (D65) -> ACEScg / AP1 (D60) with Bradford chromatic adaptation.
		const float r = 0.61309740f * p_linear.r + 0.33952315f * p_linear.g + 0.04737945f * p_linear.b;
		const float g = 0.07019372f * p_linear.r + 0.91635388f * p_linear.g + 0.01345240f * p_linear.b;
		const float b = 0.02061559f * p_linear.r + 0.10956977f * p_linear.g + 0.86981463f * p_linear.b;
		return Color(r, g, b, p_linear.a);
	}
	return p_linear;
}

// Converts linear working primaries back to linear Rec.709 / sRGB primaries.
inline Color working_to_rec709_linear(const Color &p_working, RenderingDeviceCommons::WorkingColorSpace p_space) {
	if (p_space == RenderingDeviceCommons::WORKING_COLOR_SPACE_REC709) {
		return p_working;
	}
	if (p_space == RenderingDeviceCommons::WORKING_COLOR_SPACE_REC2020) {
		// Exact CIE 1931 Rec.2020 (D65) -> Rec.709 (D65) linear gamut matrix.
		const float r = 1.66049100f * p_working.r - 0.58764114f * p_working.g - 0.07284986f * p_working.b;
		const float g = -0.12455047f * p_working.r + 1.13289990f * p_working.g - 0.00834942f * p_working.b;
		const float b = -0.01815076f * p_working.r - 0.10057890f * p_working.g + 1.11872966f * p_working.b;
		return Color(r, g, b, p_working.a);
	}
	if (p_space == RenderingDeviceCommons::WORKING_COLOR_SPACE_ACESCG) {
		// Exact ACEScg / AP1 (D60) -> Rec.709 (D65) with Bradford chromatic adaptation.
		const float r = 1.70505099f * p_working.r - 0.62179212f * p_working.g - 0.08325887f * p_working.b;
		const float g = -0.13025642f * p_working.r + 1.14080474f * p_working.g - 0.01054832f * p_working.b;
		const float b = -0.02400336f * p_working.r - 0.12896898f * p_working.g + 1.15297233f * p_working.b;
		return Color(r, g, b, p_working.a);
	}
	return p_working;
}

inline Color srgb_to_working_linear(const Color &p_srgb, RenderingDeviceCommons::WorkingColorSpace p_space = get_working_color_space()) {
	return rec709_linear_to_working(p_srgb.srgb_to_linear(), p_space);
}

inline Vector3 get_working_luminance_weights(RenderingDeviceCommons::WorkingColorSpace p_space) {
	if (p_space == RenderingDeviceCommons::WORKING_COLOR_SPACE_REC2020) {
		return Vector3(0.26270021f, 0.67799807f, 0.05930172f);
	}
	if (p_space == RenderingDeviceCommons::WORKING_COLOR_SPACE_ACESCG) {
		return Vector3(0.27222872f, 0.67408177f, 0.05368952f);
	}
	return Vector3(0.2126f, 0.7152f, 0.0722f);
}

// Returns a column-major GLSL/Godot-shader mat3 literal converting linear Rec.709 RGB
// to the requested working primary color space, or nullptr for Rec.709 (no-op).
inline const char *get_rec709_to_working_glsl_mat3(RenderingDeviceCommons::WorkingColorSpace p_space) {
	if (p_space == RenderingDeviceCommons::WORKING_COLOR_SPACE_REC2020) {
		return "mat3(\n"
			   "\t\t\t\tvec3(0.62740390, 0.06909729, 0.01639144),\n"
			   "\t\t\t\tvec3(0.32928304, 0.91954040, 0.08801331),\n"
			   "\t\t\t\tvec3(0.04331307, 0.01136232, 0.89559525))";
	}
	if (p_space == RenderingDeviceCommons::WORKING_COLOR_SPACE_ACESCG) {
		return "mat3(\n"
			   "\t\t\t\tvec3(0.61309740, 0.07019372, 0.02061559),\n"
			   "\t\t\t\tvec3(0.33952315, 0.91635388, 0.10956977),\n"
			   "\t\t\t\tvec3(0.04737945, 0.01345240, 0.86981463))";
	}
	return nullptr;
}

} // namespace WorkingColorSpaceUtil
