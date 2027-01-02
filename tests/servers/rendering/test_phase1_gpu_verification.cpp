/**************************************************************************/
/*  test_phase1_gpu_verification.cpp                                      */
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

#include "tests/test_macros.h"

TEST_FORCE_LINK(test_phase1_gpu_verification)

#include "modules/modules_enabled.gen.h"

#if defined(RD_ENABLED) && defined(VULKAN_ENABLED) && defined(MODULE_GLSLANG_ENABLED)

#include "core/io/dir_access.h"
#include "core/io/file_access.h"
#include "core/io/image.h"
#include "core/math/aabb.h"
#include "core/math/basis.h"
#include "core/math/math_funcs.h"
#include "core/math/projection.h"
#include "core/math/quaternion.h"
#include "core/math/transform_3d.h"
#include "core/math/vector3.h"
#include "core/os/os.h"
#include "core/templates/local_vector.h"
#ifdef VK_USE_PLATFORM_XLIB_KHR
#define Window X11Window
#endif
#include "drivers/vulkan/rendering_context_driver_vulkan.h"
#ifdef VK_USE_PLATFORM_XLIB_KHR
#undef Window
#endif
#include "servers/rendering/renderer_rd/cluster_builder_rd.h"
#include "servers/rendering/rendering_device.h"

#include "modules/glslang/shader_compile.h"

#ifdef FORWARD_RD_ENABLED
#include "servers/rendering/renderer_rd/forward_clustered/hiz_culling_rd.h"
#endif

#include <cstring>

namespace TestPhase1GPUVerification {

// ============================================================================
// Shared Headless Vulkan RenderingDevice Harness & Shader Helpers
// ============================================================================

struct HeadlessRDContext {
	RenderingContextDriverVulkan *rcd = nullptr;
	RenderingDevice *rd = nullptr;
	LocalVector<RID> tracked_rids;

	bool init() {
		rcd = memnew(RenderingContextDriverVulkan);
		if (rcd->initialize() != OK || rcd->device_get_count() == 0) {
			memdelete(rcd);
			rcd = nullptr;
			return false;
		}

		rd = memnew(RenderingDevice);
		if (rd->initialize(rcd) != OK) {
			memdelete(rd);
			rd = nullptr;
			memdelete(rcd);
			rcd = nullptr;
			return false;
		}
		return true;
	}

	RID track(RID p_rid) {
		if (p_rid.is_valid()) {
			tracked_rids.push_back(p_rid);
		}
		return p_rid;
	}

	void cleanup() {
		if (rd) {
			// Free in reverse creation order (pipelines/uniform sets before shaders/buffers/textures).
			for (int i = int(tracked_rids.size()) - 1; i >= 0; i--) {
				if (tracked_rids[i].is_valid()) {
					rd->free_rid(tracked_rids[i]);
				}
			}
			tracked_rids.clear();
			memdelete(rd);
			rd = nullptr;
		}
		if (rcd) {
			memdelete(rcd);
			rcd = nullptr;
		}
	}

	~HeadlessRDContext() {
		cleanup();
	}
};

static String get_rd_shaders_dir() {
	String dir = "servers/rendering/renderer_rd/shaders";
	if (!FileAccess::exists(dir.path_join("decal_data_inc.glsl"))) {
		dir = String(__FILE__).get_base_dir().path_join("../../../servers/rendering/renderer_rd/shaders").simplify_path();
	}
	return dir;
}

static String expand_glsl_includes(const String &p_path, int p_depth = 0) {
	if (p_depth > 8) {
		return String();
	}
	String src = FileAccess::get_file_as_string(p_path);
	if (src.is_empty()) {
		return src;
	}
	String base_dir = p_path.get_base_dir();
	Vector<String> lines = src.split("\n");
	String out;
	for (int i = 0; i < lines.size(); i++) {
		String trimmed = lines[i].strip_edges();
		if (trimmed.begins_with("#include \"")) {
			int end_q = trimmed.find("\"", 10);
			if (end_q != -1) {
				String inc_rel = trimmed.substr(10, end_q - 10);
				String inc_path = base_dir.path_join(inc_rel).simplify_path();
				out += expand_glsl_includes(inc_path, p_depth + 1) + "\n";
				continue;
			}
		}
		out += lines[i] + "\n";
	}
	return out;
}

static RID create_compute_shader_from_source(HeadlessRDContext &p_ctx, const String &p_stage_src, const String &p_name) {
	String err;
	Vector<uint8_t> spv = compile_glslang_shader(
			RenderingDeviceCommons::SHADER_STAGE_COMPUTE,
			p_stage_src,
			RenderingDeviceCommons::SHADER_LANGUAGE_VULKAN_VERSION_1_2,
			RenderingDeviceCommons::SHADER_SPIRV_VERSION_1_5,
			&err);
	REQUIRE_MESSAGE(!spv.is_empty(), "SPIR-V compile failed for ", p_name, ":\n", err);

	Vector<RD::ShaderStageSPIRVData> stages;
	RD::ShaderStageSPIRVData stage;
	stage.shader_stage = RD::SHADER_STAGE_COMPUTE;
	stage.spirv = spv;
	stages.push_back(stage);

	RID shader = p_ctx.rd->shader_create_from_spirv(stages, p_name);
	REQUIRE_MESSAGE(shader.is_valid(), "RD shader_create_from_spirv failed for ", p_name);
	return p_ctx.track(shader);
}

static RID create_compute_shader_from_file(HeadlessRDContext &p_ctx, const String &p_path, const String &p_defines, const String &p_name) {
	String full_src = expand_glsl_includes(p_path);
	REQUIRE_MESSAGE(!full_src.is_empty(), "Failed to read shader file: ", p_path);

	int idx = full_src.find("#[compute]");
	REQUIRE_MESSAGE(idx != -1, "Missing #[compute] marker in ", p_path);
	String stage_src = full_src.substr(idx + 10);
	if (stage_src.contains("#VERSION_DEFINES")) {
		stage_src = stage_src.replace("#VERSION_DEFINES", p_defines);
	}
	return create_compute_shader_from_source(p_ctx, stage_src, p_name);
}

static void store_projection_column_major(const Projection &p_proj, float *r_out16) {
	for (int col = 0; col < 4; col++) {
		for (int row = 0; row < 4; row++) {
			r_out16[col * 4 + row] = float(p_proj.columns[col][row]);
		}
	}
}

static Projection make_reverse_z_perspective(float p_fov_deg, float p_aspect, float p_near, float p_far, bool p_flip_y = false) {
	Projection proj;
	proj.set_perspective(p_fov_deg, p_aspect, p_near, p_far);
	Projection correction;
	correction.set_depth_correction(p_flip_y);
	return correction * proj;
}

static float project_reverse_z_depth(const Projection &p_proj, float p_view_z) {
	Vector4 clip = p_proj.xform(Vector4(0.0f, 0.0f, p_view_z, 1.0f));
	return float(clip.z / clip.w);
}

static String get_phase1_dump_dir() {
	if (!OS::get_singleton()) {
		return String();
	}
	String dir = OS::get_singleton()->get_environment("PHASE1_DUMP_DIR");
	if (!dir.is_empty()) {
		DirAccess::make_dir_recursive_absolute(dir);
	}
	return dir;
}

static Color heat_color(float p_t) {
	float t = CLAMP(p_t, 0.0f, 1.0f);
	// Dark blue -> cyan -> green -> yellow -> red colormap.
	if (t < 0.25f) {
		float u = t / 0.25f;
		return Color(0.04f, 0.08f + 0.52f * u, 0.22f + 0.70f * u, 1.0f);
	} else if (t < 0.5f) {
		float u = (t - 0.25f) / 0.25f;
		return Color(0.04f, 0.60f + 0.35f * u, 0.92f * (1.0f - u) + 0.15f * u, 1.0f);
	} else if (t < 0.75f) {
		float u = (t - 0.5f) / 0.25f;
		return Color(0.04f + 0.96f * u, 0.95f, 0.15f * (1.0f - u), 1.0f);
	}
	float u = (t - 0.75f) / 0.25f;
	return Color(1.0f, 0.95f * (1.0f - u) + 0.12f * u, 0.05f, 1.0f);
}

// ============================================================================
// 1. DecalData (#34) GPU Verification
// ============================================================================

struct DecalDataGPU {
	float pos_x;
	float pos_y;
	float pos_z;
	uint32_t mask;

	float inv_ext_x;
	float inv_ext_y;
	float inv_ext_z;
	uint32_t packed_normal_fade_albedo_mix;

	uint32_t quat_xy;
	uint32_t quat_zw;
	uint32_t atlas_albedo_normal;
	uint32_t atlas_orm_emission;

	uint32_t modulate_rg;
	uint32_t modulate_ba;
	uint32_t upper_lower_fade;
	float emission_energy;
};
static_assert(sizeof(DecalDataGPU) == 64, "DecalDataGPU must be exactly 64 bytes (std430).");

struct DecalQueryInput {
	float vertex[4]; // xyz = view-space sample point, w = decal_index (as uint bits or float)
	float geo_normal[4]; // xyz = view-space surface normal, w = unused
	float raw_normal_tex[4]; // xy = [0,1] normal map texel, zw = unused
};
static_assert(sizeof(DecalQueryInput) == 48, "DecalQueryInput std430 stride.");

struct DecalVerifyOutput {
	float uv_local[4]; // xyz = unpacked uv_local, w = inside (1.0 or 0.0)
	float fade_and_mix[4]; // x = combined fade, y = albedo_mix, z = emission_energy, w = normal_sign
	float decal_up_and_mask[4]; // xyz = decal_up, w = uintBitsToFloat(mask)
	float decoded_normal[4]; // xyz = view-space decoded decal normal, w = struct_stride_bytes
	float albedo_uv_and_orm[4]; // xy = atlas albedo UV, zw = atlas ORM UV
	float normal_uv_and_em[4]; // xy = atlas normal UV, zw = atlas emission UV
	float modulate[4]; // rgba unpacked modulate
};
static_assert(sizeof(DecalVerifyOutput) == 112, "DecalVerifyOutput std430 stride.");

static uint16_t pack_snorm16_ref(float p_value) {
	int32_t v = (int32_t)Math::round(CLAMP(p_value, -1.0f, 1.0f) * 32767.0f);
	return (uint16_t)(int16_t)v;
}

static uint32_t pack_snorm2x16_ref(float p_x, float p_y) {
	return uint32_t(pack_snorm16_ref(p_x)) | (uint32_t(pack_snorm16_ref(p_y)) << 16);
}

static uint32_t pack_half2x16_ref(float p_x, float p_y) {
	constexpr float HALF_MAX = 65504.0f;
	const float cx = Math::is_nan(p_x) ? 0.0f : CLAMP(p_x, -HALF_MAX, HALF_MAX);
	const float cy = Math::is_nan(p_y) ? 0.0f : CLAMP(p_y, -HALF_MAX, HALF_MAX);
	return uint32_t(Math::make_half_float(cx)) | (uint32_t(Math::make_half_float(cy)) << 16);
}

// Mirrors TextureStorage::update_decal_buffer CPU packing (texture_storage.cpp:4386-4440).
static DecalDataGPU pack_decal_cpu(
		const Transform3D &p_view_xform,
		const Vector3 &p_size,
		uint32_t p_mask,
		float p_normal_fade,
		float p_albedo_mix,
		uint16_t p_albedo_idx,
		uint16_t p_normal_idx,
		uint16_t p_orm_idx,
		uint16_t p_emission_idx,
		const Color &p_modulate_linear,
		float p_upper_fade,
		float p_lower_fade,
		float p_emission_energy) {
	constexpr float HALF_MAX = 65504.0f;
	constexpr float HALF_MIN_NORMAL = 6.103515625e-5f;
	auto clamp_fade_exp = [](float p_fade) -> float {
		if (!(p_fade > 0.0f)) {
			return 0.0f;
		}
		return CLAMP(p_fade, HALF_MIN_NORMAL, HALF_MAX);
	};

	DecalDataGPU dd = {};
	Vector3 decal_extents = p_size * 0.5f;
	Vector3 ext = p_view_xform.basis.get_scale() * decal_extents;
	Basis rot_basis = p_view_xform.basis.orthonormalized();
	if (rot_basis.determinant() < 0) {
		rot_basis.scale(Vector3(-1, -1, -1));
	}
	Quaternion q = rot_basis.get_quaternion().normalized();

	dd.pos_x = float(p_view_xform.origin.x);
	dd.pos_y = float(p_view_xform.origin.y);
	dd.pos_z = float(p_view_xform.origin.z);
	dd.mask = p_mask;

	dd.inv_ext_x = 0.5f / float(ext.x);
	dd.inv_ext_y = 1.0f / float(ext.y);
	dd.inv_ext_z = 0.5f / float(ext.z);
	dd.packed_normal_fade_albedo_mix = pack_half2x16_ref(CLAMP(p_normal_fade, 0.0f, 0.9995f), p_albedo_mix);

	dd.quat_xy = pack_snorm2x16_ref(float(q.x), float(q.y));
	dd.quat_zw = pack_snorm2x16_ref(float(q.z), float(q.w));

	dd.atlas_albedo_normal = uint32_t(p_albedo_idx) | (uint32_t(p_normal_idx) << 16);
	dd.atlas_orm_emission = uint32_t(p_orm_idx) | (uint32_t(p_emission_idx) << 16);

	dd.modulate_rg = pack_half2x16_ref(p_modulate_linear.r, p_modulate_linear.g);
	dd.modulate_ba = pack_half2x16_ref(p_modulate_linear.b, p_modulate_linear.a);
	dd.upper_lower_fade = pack_half2x16_ref(clamp_fade_exp(p_upper_fade), clamp_fade_exp(p_lower_fade));
	dd.emission_energy = p_emission_energy;

	return dd;
}

TEST_CASE("[Phase1GPU][DecalData] GPU std430 layout, unpack, atlas-rect SSBO, fade/normal, and mirrored transforms") {
	HeadlessRDContext ctx;
	if (!ctx.init()) {
		MESSAGE("Skipping [Phase1GPU][DecalData]: no headless Vulkan/Lavapipe RenderingDevice available.");
		return;
	}
	MESSAGE("Running [Phase1GPU][DecalData] on RD device: ", ctx.rd->get_device_name());

	// Inline compute shader that directly includes the production decal_data_inc.glsl
	// and executes the exact unpack math from scene_forward_clustered.glsl:1599-1681.
	const String decal_inc_path = get_rd_shaders_dir().path_join("decal_data_inc.glsl");
	const String decal_inc_src = expand_glsl_includes(decal_inc_path);
	REQUIRE_MESSAGE(!decal_inc_src.is_empty(), "Failed to load decal_data_inc.glsl");

	const String compute_src = String(
									   "#version 450\n"
									   "layout(local_size_x = 64, local_size_y = 1, local_size_z = 1) in;\n") +
			decal_inc_src +
			String(
					"struct DecalQueryInput {\n"
					"	vec4 vertex_and_idx;\n"
					"	vec4 geo_normal;\n"
					"	vec4 raw_normal_tex;\n"
					"};\n"
					"struct DecalVerifyOutput {\n"
					"	vec4 uv_local_and_inside;\n"
					"	vec4 fade_and_mix;\n"
					"	vec4 decal_up_and_mask;\n"
					"	vec4 decoded_normal_and_stride;\n"
					"	vec4 albedo_uv_and_orm;\n"
					"	vec4 normal_uv_and_em;\n"
					"	vec4 modulate;\n"
					"};\n"
					"layout(push_constant, std430) uniform Params { uint query_count; uint pad0; uint pad1; uint pad2; } params;\n"
					"layout(set = 0, binding = 0, std430) readonly buffer Decals { DecalData data[]; } decals;\n"
					"layout(set = 0, binding = 1, std430) readonly buffer DecalAtlasRects { vec4 data[]; } decal_atlas_rects;\n"
					"layout(set = 0, binding = 2, std430) readonly buffer Queries { DecalQueryInput data[]; } queries;\n"
					"layout(set = 0, binding = 3, std430) writeonly buffer Outputs { DecalVerifyOutput data[]; } outputs;\n"
					"layout(set = 0, binding = 4, std430) readonly buffer RawDecalWords { uint words[]; } raw_words;\n"
					"void main() {\n"
					"	uint qid = gl_GlobalInvocationID.x;\n"
					"	if (qid >= params.query_count) { return; }\n"
					"	DecalQueryInput q = queries.data[qid];\n"
					"	uint decal_index = floatBitsToUint(q.vertex_and_idx.w);\n"
					"	vec3 vertex = q.vertex_and_idx.xyz;\n"
					"	vec3 geo_normal = normalize(q.geo_normal.xyz);\n"
					"	DecalData decal = decals.data[decal_index];\n"
					"	vec4 decal_quat = decal_unpack_quat(decal);\n"
					"	vec3 decal_pos = decal_get_position(decal);\n"
					"	vec3 decal_inv_extents = decal_get_inv_extents(decal);\n"
					"	vec3 uv_local = decal_quat_inv_rotate(decal_quat, vertex - decal_pos) * decal_inv_extents + vec3(0.5, 0.0, 0.5);\n"
					"	bool inside = !(any(lessThan(uv_local, vec3(0.0, -1.0, 0.0))) || any(greaterThan(uv_local, vec3(1.0))));\n"
					"	mat3 decal_rot = decal_quat_to_mat3(decal_quat);\n"
					"	vec2 upper_lower_fade = unpackHalf2x16(decal.upper_lower_fade);\n"
					"	float fade = inside ? pow(max(0.0, 1.0 - (uv_local.y > 0.0 ? uv_local.y : -uv_local.y)), uv_local.y > 0.0 ? upper_lower_fade.x : upper_lower_fade.y) : 0.0;\n"
					"	vec2 normal_fade_albedo_mix = unpackHalf2x16(decal.packed_normal_fade_albedo_mix);\n"
					"	float normal_sign = decal_inv_extents.y < 0.0 ? -1.0 : 1.0;\n"
					"	vec3 decal_up = decal_rot[1] * normal_sign;\n"
					"	if (inside && normal_fade_albedo_mix.x > 0.0) {\n"
					"		fade *= smoothstep(min(normal_fade_albedo_mix.x, 0.9995), 1.0, dot(geo_normal, decal_up) * 0.5 + 0.5);\n"
					"	}\n"
					"	vec3 decal_normal = vec3(q.raw_normal_tex.xy * vec2(2.0, -2.0) - vec2(1.0, -1.0), 0.0);\n"
					"	decal_normal.z = sqrt(max(0.0, 1.0 - dot(decal_normal.xy, decal_normal.xy)));\n"
					"	decal_normal = (decal_rot * decal_normal.xzy) * normal_sign;\n"
					"	uint albedo_idx = decal.atlas_albedo_normal & 0xFFFFu;\n"
					"	uint normal_idx = decal.atlas_albedo_normal >> 16u;\n"
					"	uint orm_idx = decal.atlas_orm_emission & 0xFFFFu;\n"
					"	uint emission_idx = decal.atlas_orm_emission >> 16u;\n"
					"	vec2 uv_albedo = (albedo_idx != 0u) ? (uv_local.xz * decal_atlas_rects.data[albedo_idx].zw + decal_atlas_rects.data[albedo_idx].xy) : vec2(-1.0);\n"
					"	vec2 uv_normal = (normal_idx != 0u) ? (uv_local.xz * decal_atlas_rects.data[normal_idx].zw + decal_atlas_rects.data[normal_idx].xy) : vec2(-1.0);\n"
					"	vec2 uv_orm = (orm_idx != 0u) ? (uv_local.xz * decal_atlas_rects.data[orm_idx].zw + decal_atlas_rects.data[orm_idx].xy) : vec2(-1.0);\n"
					"	vec2 uv_em = (emission_idx != 0u) ? (uv_local.xz * decal_atlas_rects.data[emission_idx].zw + decal_atlas_rects.data[emission_idx].xy) : vec2(-1.0);\n"
					"	// Verify GPU std430 struct stride is exactly 16 uints (64 bytes): raw_words[decal_index*16 + 3] must equal decal.mask.\n"
					"	float stride_ok = (raw_words.words[decal_index * 16u + 3u] == decal.mask && raw_words.words[decal_index * 16u + 15u] == floatBitsToUint(decal.emission_energy)) ? 64.0 : -1.0;\n"
					"	outputs.data[qid].uv_local_and_inside = vec4(uv_local, inside ? 1.0 : 0.0);\n"
					"	outputs.data[qid].fade_and_mix = vec4(fade, normal_fade_albedo_mix.y, decal.emission_energy, normal_sign);\n"
					"	outputs.data[qid].decal_up_and_mask = vec4(decal_up, uintBitsToFloat(decal.mask));\n"
					"	outputs.data[qid].decoded_normal_and_stride = vec4(decal_normal, stride_ok);\n"
					"	outputs.data[qid].albedo_uv_and_orm = vec4(uv_albedo, uv_orm);\n"
					"	outputs.data[qid].normal_uv_and_em = vec4(uv_normal, uv_em);\n"
					"	outputs.data[qid].modulate = decal_get_modulate(decal);\n"
					"}\n");

	RID shader = create_compute_shader_from_source(ctx, compute_src, "phase1_decal_verify");
	RID pipeline = ctx.track(ctx.rd->compute_pipeline_create(shader));
	REQUIRE(pipeline.is_valid());

	// Atlas-rect SSBO (index 0 = unused sentinel, indices 1..4 = distinct sub-rects).
	const float atlas_rects[5][4] = {
		{ 0.0f, 0.0f, 0.0f, 0.0f },
		{ 0.125f, 0.25f, 0.25f, 0.5f }, // 1: albedo
		{ 0.5f, 0.0f, 0.25f, 0.25f }, // 2: normal
		{ 0.75f, 0.5f, 0.125f, 0.25f }, // 3: orm
		{ 0.0f, 0.75f, 0.5f, 0.125f }, // 4: emission
	};

	// Build 6 test decals covering rotated/scaled, fade/bounds, unused atlas slots, and mirrored negative scales.
	LocalVector<Transform3D> view_xforms;
	LocalVector<Vector3> decal_sizes;
	LocalVector<DecalDataGPU> decals;

	// Decal 0: Rotated + non-uniform positive local scale + all 4 atlas rects.
	{
		Transform3D xf(Basis(Vector3(0.3f, 0.7f, -0.2f).normalized(), 0.9f).scaled_local(Vector3(2.0f, 1.5f, 3.0f)), Vector3(1.5f, -0.5f, -6.0f));
		Vector3 sz(2.0f, 2.0f, 2.0f);
		view_xforms.push_back(xf);
		decal_sizes.push_back(sz);
		decals.push_back(pack_decal_cpu(xf, sz, 0xA5A50001u, 0.4f, 0.75f, 1, 2, 3, 4, Color(0.8f, 0.5f, 0.25f, 0.9f), 0.5f, 2.0f, 3.5f));
	}
	// Decal 1: Identity transform, albedo + emission only (normal=0, orm=0) for upper/lower fade and out-of-bounds checks.
	{
		Transform3D xf(Basis(), Vector3(0.0f, 0.0f, -4.0f));
		Vector3 sz(4.0f, 2.0f, 4.0f);
		view_xforms.push_back(xf);
		decal_sizes.push_back(sz);
		decals.push_back(pack_decal_cpu(xf, sz, 0x000000FFu, 0.5f, 1.0f, 1, 0, 0, 4, Color(1.0f, 1.0f, 1.0f, 1.0f), 0.5f, 2.0f, 1.25f));
	}
	// Decal 2: Mirrored X (-1, 1, 1) + rotation.
	{
		Transform3D xf(Basis(Vector3(0.0f, 1.0f, 0.0f), 0.6f).scaled_local(Vector3(-2.0f, 1.5f, 2.5f)), Vector3(-2.0f, 1.0f, -8.0f));
		Vector3 sz(2.0f, 2.0f, 2.0f);
		view_xforms.push_back(xf);
		decal_sizes.push_back(sz);
		decals.push_back(pack_decal_cpu(xf, sz, 0x11223344u, 0.3f, 0.8f, 1, 2, 0, 0, Color(0.4f, 0.6f, 0.8f, 1.0f), 1.0f, 1.0f, 0.0f));
	}
	// Decal 3: Mirrored Y (1, -1, 1) + rotation.
	{
		Transform3D xf(Basis(Vector3(1.0f, 0.0f, 0.0f), 0.4f).scaled_local(Vector3(1.5f, -2.0f, 1.5f)), Vector3(3.0f, 0.5f, -7.0f));
		Vector3 sz(2.0f, 2.0f, 2.0f);
		view_xforms.push_back(xf);
		decal_sizes.push_back(sz);
		decals.push_back(pack_decal_cpu(xf, sz, 0x55667788u, 0.25f, 0.9f, 1, 2, 3, 0, Color(0.9f, 0.2f, 0.1f, 0.5f), 0.5f, 1.5f, 0.0f));
	}
	// Decal 4: Mirrored Z (1, 1, -1).
	{
		Transform3D xf(Basis().scaled_local(Vector3(2.0f, 2.0f, -3.0f)), Vector3(0.0f, 2.0f, -5.0f));
		Vector3 sz(2.0f, 2.0f, 2.0f);
		view_xforms.push_back(xf);
		decal_sizes.push_back(sz);
		decals.push_back(pack_decal_cpu(xf, sz, 0x99AABBCCu, 0.0f, 1.0f, 1, 2, 3, 4, Color(0.5f, 0.5f, 0.5f, 1.0f), 1.0f, 1.0f, 2.0f));
	}
	// Decal 5: Triple-negative scale (-1, -1, -1) + oblique rotation.
	{
		Transform3D xf(Basis(Vector3(1.0f, 1.0f, 0.0f).normalized(), 1.1f).scaled_local(Vector3(-1.5f, -2.5f, -2.0f)), Vector3(-1.0f, -1.0f, -9.0f));
		Vector3 sz(2.0f, 2.0f, 2.0f);
		view_xforms.push_back(xf);
		decal_sizes.push_back(sz);
		decals.push_back(pack_decal_cpu(xf, sz, 0xDEADBEEFu, 0.2f, 0.6f, 1, 2, 3, 4, Color(0.3f, 0.7f, 0.9f, 0.8f), 0.75f, 1.25f, 4.0f));
	}
	// Decal 6: Sheared parent transform (tracks known #41 / §1.1 shear-discard delta without failing).
	{
		Basis sheared(Vector3(1.0f, 0.0f, 0.0f), Vector3(0.0f, 1.0f, 0.0f), Vector3(0.5f, 0.0f, 1.0f));
		Transform3D xf(sheared, Vector3(0.0f, 0.0f, -6.0f));
		Vector3 sz(2.0f, 2.0f, 2.0f);
		view_xforms.push_back(xf);
		decal_sizes.push_back(sz);
		decals.push_back(pack_decal_cpu(xf, sz, 0x77770006u, 0.0f, 1.0f, 1, 0, 0, 0, Color(1.0f, 1.0f, 1.0f, 1.0f), 1.0f, 1.0f, 0.0f));
	}

	auto make_query = [](uint32_t p_decal_idx, const Vector3 &p_vertex, const Vector3 &p_geo_normal, const Vector2 &p_raw_normal) {
		DecalQueryInput q = {};
		q.vertex[0] = float(p_vertex.x);
		q.vertex[1] = float(p_vertex.y);
		q.vertex[2] = float(p_vertex.z);
		memcpy(&q.vertex[3], &p_decal_idx, sizeof(uint32_t));
		q.geo_normal[0] = float(p_geo_normal.x);
		q.geo_normal[1] = float(p_geo_normal.y);
		q.geo_normal[2] = float(p_geo_normal.z);
		q.raw_normal_tex[0] = float(p_raw_normal.x);
		q.raw_normal_tex[1] = float(p_raw_normal.y);
		return q;
	};

	// Helper to place a sample point at exact local coordinates (lx in [-1,1], ly in [-1,1], lz in [-1,1]).
	auto local_to_view = [&](uint32_t p_idx, const Vector3 &p_local_unit) {
		Vector3 half_sz = decal_sizes[p_idx] * 0.5f;
		return view_xforms[p_idx].xform(p_local_unit * half_sz);
	};

	LocalVector<DecalQueryInput> queries;
	// Q0: Decal 0 interior point, aligned normal, flat normal map (0.5, 0.5 -> tangent (0,0,1)).
	queries.push_back(make_query(0, local_to_view(0, Vector3(0.4f, 0.3f, -0.5f)), view_xforms[0].basis.get_column(1).normalized(), Vector2(0.5f, 0.5f)));
	// Q1: Decal 1 upper fade (uv_local.y = +0.5), aligned normal.
	queries.push_back(make_query(1, local_to_view(1, Vector3(0.0f, 0.5f, 0.0f)), Vector3(0.0f, 1.0f, 0.0f), Vector2(0.5f, 0.5f)));
	// Q2: Decal 1 lower fade (uv_local.y = -0.5), aligned normal.
	queries.push_back(make_query(1, local_to_view(1, Vector3(0.0f, -0.5f, 0.0f)), Vector3(0.0f, 1.0f, 0.0f), Vector2(0.5f, 0.5f)));
	// Q3: Decal 1 opposite normal (geo_normal = -Y -> normal fade should extinguish to 0).
	queries.push_back(make_query(1, local_to_view(1, Vector3(0.0f, 0.0f, 0.0f)), Vector3(0.0f, -1.0f, 0.0f), Vector2(0.5f, 0.5f)));
	// Q4: Decal 1 out of bounds (x outside [-1,1]).
	queries.push_back(make_query(1, local_to_view(1, Vector3(1.5f, 0.0f, 0.0f)), Vector3(0.0f, 1.0f, 0.0f), Vector2(0.5f, 0.5f)));
	// Q5..Q8: Mirrored decals 2, 3, 4, 5 interior points with aligned normals and flat normal map.
	for (uint32_t d = 2; d <= 5; d++) {
		Vector3 up = view_xforms[d].basis.get_column(1).normalized();
		queries.push_back(make_query(d, local_to_view(d, Vector3(0.3f, 0.25f, -0.4f)), up, Vector2(0.5f, 0.5f)));
	}
	// Q9 & Q10: Non-flat tangent-space normal map (0.75, 0.25) on positive-scale Decal 0 and Mirrored-X Decal 2.
	queries.push_back(make_query(0, local_to_view(0, Vector3(0.1f, 0.1f, 0.1f)), view_xforms[0].basis.get_column(1).normalized(), Vector2(0.75f, 0.25f)));
	queries.push_back(make_query(2, local_to_view(2, Vector3(0.1f, 0.1f, 0.1f)), view_xforms[2].basis.get_column(1).normalized(), Vector2(0.75f, 0.25f)));
	// Q11: Sheared parent Decal 6 interior point (measures known shear-discard delta).
	queries.push_back(make_query(6, local_to_view(6, Vector3(0.0f, 0.0f, 0.5f)), Vector3(0.0f, 1.0f, 0.0f), Vector2(0.5f, 0.5f)));

	// Upload GPU buffers.
	RID decal_buf = ctx.track(ctx.rd->storage_buffer_create(decals.size() * sizeof(DecalDataGPU), Vector<uint8_t>()));
	ctx.rd->buffer_update(decal_buf, 0, decals.size() * sizeof(DecalDataGPU), decals.ptr());

	RID atlas_buf = ctx.track(ctx.rd->storage_buffer_create(sizeof(atlas_rects), Vector<uint8_t>()));
	ctx.rd->buffer_update(atlas_buf, 0, sizeof(atlas_rects), atlas_rects);

	RID query_buf = ctx.track(ctx.rd->storage_buffer_create(queries.size() * sizeof(DecalQueryInput), Vector<uint8_t>()));
	ctx.rd->buffer_update(query_buf, 0, queries.size() * sizeof(DecalQueryInput), queries.ptr());

	RID output_buf = ctx.track(ctx.rd->storage_buffer_create(queries.size() * sizeof(DecalVerifyOutput), Vector<uint8_t>()));

	Vector<RD::Uniform> uniforms;
	uniforms.push_back(RD::Uniform(RD::UNIFORM_TYPE_STORAGE_BUFFER, 0, decal_buf));
	uniforms.push_back(RD::Uniform(RD::UNIFORM_TYPE_STORAGE_BUFFER, 1, atlas_buf));
	uniforms.push_back(RD::Uniform(RD::UNIFORM_TYPE_STORAGE_BUFFER, 2, query_buf));
	uniforms.push_back(RD::Uniform(RD::UNIFORM_TYPE_STORAGE_BUFFER, 3, output_buf));
	uniforms.push_back(RD::Uniform(RD::UNIFORM_TYPE_STORAGE_BUFFER, 4, decal_buf));
	RID uniform_set = ctx.track(ctx.rd->uniform_set_create(uniforms, shader, 0));
	REQUIRE(uniform_set.is_valid());

	uint32_t pc_data[4] = { uint32_t(queries.size()), 0u, 0u, 0u };
	RD::ComputeListID cl = ctx.rd->compute_list_begin();
	ctx.rd->compute_list_bind_compute_pipeline(cl, pipeline);
	ctx.rd->compute_list_bind_uniform_set(cl, uniform_set, 0);
	ctx.rd->compute_list_set_push_constant(cl, pc_data, sizeof(pc_data));
	ctx.rd->compute_list_dispatch_threads(cl, queries.size(), 1, 1);
	ctx.rd->compute_list_end();
	ctx.rd->submit();
	ctx.rd->sync();

	Vector<uint8_t> out_bytes = ctx.rd->buffer_get_data(output_buf);
	REQUIRE(out_bytes.size() == int(queries.size() * sizeof(DecalVerifyOutput)));
	const DecalVerifyOutput *out = reinterpret_cast<const DecalVerifyOutput *>(out_bytes.ptr());

	// Verify GPU std430 stride == 64 bytes on every query.
	for (uint32_t i = 0; i < queries.size(); i++) {
		CHECK(out[i].decoded_normal[3] == doctest::Approx(64.0f));
	}

	// Helper to compute exact CPU reference uv_local using full affine_inverse().
	auto ref_uv_local = [&](uint32_t p_decal_idx, const Vector3 &p_vertex) {
		Vector3 local = view_xforms[p_decal_idx].affine_inverse().xform(p_vertex);
		Vector3 half_sz = decal_sizes[p_decal_idx] * 0.5f;
		return Vector3(
				local.x / (2.0f * half_sz.x) + 0.5f,
				local.y / half_sz.y,
				local.z / (2.0f * half_sz.z) + 0.5f);
	};

	// Q0: Rotated + non-uniform scale + atlas rects + modulate + mask + emission.
	{
		Vector3 expected_uv = ref_uv_local(0, Vector3(queries[0].vertex[0], queries[0].vertex[1], queries[0].vertex[2]));
		CHECK(out[0].uv_local[3] == doctest::Approx(1.0f));
		CHECK(out[0].uv_local[0] == doctest::Approx(expected_uv.x).epsilon(0.002f));
		CHECK(out[0].uv_local[1] == doctest::Approx(expected_uv.y).epsilon(0.002f));
		CHECK(out[0].uv_local[2] == doctest::Approx(expected_uv.z).epsilon(0.002f));

		// Atlas rect UV lookups.
		CHECK(out[0].albedo_uv_and_orm[0] == doctest::Approx(out[0].uv_local[0] * atlas_rects[1][2] + atlas_rects[1][0]).epsilon(0.001f));
		CHECK(out[0].albedo_uv_and_orm[1] == doctest::Approx(out[0].uv_local[2] * atlas_rects[1][3] + atlas_rects[1][1]).epsilon(0.001f));
		CHECK(out[0].normal_uv_and_em[0] == doctest::Approx(out[0].uv_local[0] * atlas_rects[2][2] + atlas_rects[2][0]).epsilon(0.001f));
		CHECK(out[0].normal_uv_and_em[1] == doctest::Approx(out[0].uv_local[2] * atlas_rects[2][3] + atlas_rects[2][1]).epsilon(0.001f));
		CHECK(out[0].albedo_uv_and_orm[2] == doctest::Approx(out[0].uv_local[0] * atlas_rects[3][2] + atlas_rects[3][0]).epsilon(0.001f));
		CHECK(out[0].albedo_uv_and_orm[3] == doctest::Approx(out[0].uv_local[2] * atlas_rects[3][3] + atlas_rects[3][1]).epsilon(0.001f));
		CHECK(out[0].normal_uv_and_em[2] == doctest::Approx(out[0].uv_local[0] * atlas_rects[4][2] + atlas_rects[4][0]).epsilon(0.001f));
		CHECK(out[0].normal_uv_and_em[3] == doctest::Approx(out[0].uv_local[2] * atlas_rects[4][3] + atlas_rects[4][1]).epsilon(0.001f));

		// Modulate, albedo_mix, emission_energy, mask.
		CHECK(out[0].modulate[0] == doctest::Approx(0.8f).epsilon(0.005f));
		CHECK(out[0].modulate[1] == doctest::Approx(0.5f).epsilon(0.005f));
		CHECK(out[0].modulate[2] == doctest::Approx(0.25f).epsilon(0.005f));
		CHECK(out[0].modulate[3] == doctest::Approx(0.9f).epsilon(0.005f));
		CHECK(out[0].fade_and_mix[1] == doctest::Approx(0.75f).epsilon(0.005f));
		CHECK(out[0].fade_and_mix[2] == doctest::Approx(3.5f).epsilon(0.001f));
		uint32_t mask_out = 0;
		memcpy(&mask_out, &out[0].decal_up_and_mask[3], sizeof(uint32_t));
		CHECK(mask_out == 0xA5A50001u);

		// Flat tangent-space normal decodes to decal's +Y axis in view space.
		Vector3 expected_up = view_xforms[0].basis.get_column(1).normalized();
		CHECK(out[0].decoded_normal[0] == doctest::Approx(expected_up.x).epsilon(0.003f));
		CHECK(out[0].decoded_normal[1] == doctest::Approx(expected_up.y).epsilon(0.003f));
		CHECK(out[0].decoded_normal[2] == doctest::Approx(expected_up.z).epsilon(0.003f));
	}

	// Q1 & Q2: Upper (exp=0.5) vs Lower (exp=2.0) vertical fade + unused normal/ORM atlas slots return sentinel -1.
	{
		CHECK(out[1].fade_and_mix[0] == doctest::Approx(Math::pow(0.5f, 0.5f)).epsilon(0.003f));
		CHECK(out[2].fade_and_mix[0] == doctest::Approx(Math::pow(0.5f, 2.0f)).epsilon(0.003f));
		CHECK(out[1].normal_uv_and_em[0] == doctest::Approx(-1.0f));
		CHECK(out[1].albedo_uv_and_orm[2] == doctest::Approx(-1.0f));
	}

	// Q3: Opposite normal fades to 0.0; Q4: Out-of-bounds rejected.
	CHECK(out[3].fade_and_mix[0] == doctest::Approx(0.0f).epsilon(1e-5f));
	CHECK(out[4].uv_local[3] == doctest::Approx(0.0f));

	// Q5..Q8: Mirrored / negative-scale transforms (decals 2..5).
	float max_uv_err = 0.0f;
	float max_normal_err = 0.0f;
	{
		Vector3 expected_uv0 = ref_uv_local(0, Vector3(queries[0].vertex[0], queries[0].vertex[1], queries[0].vertex[2]));
		max_uv_err = MAX(max_uv_err, Math::abs(out[0].uv_local[0] - float(expected_uv0.x)));
		max_uv_err = MAX(max_uv_err, Math::abs(out[0].uv_local[1] - float(expected_uv0.y)));
		max_uv_err = MAX(max_uv_err, Math::abs(out[0].uv_local[2] - float(expected_uv0.z)));
	}
	for (uint32_t i = 0; i < 4; i++) {
		uint32_t qid = 5 + i;
		uint32_t d = 2 + i;
		Vector3 v(queries[qid].vertex[0], queries[qid].vertex[1], queries[qid].vertex[2]);
		Vector3 expected_uv = ref_uv_local(d, v);
		Vector3 expected_up = view_xforms[d].basis.get_column(1).normalized();

		max_uv_err = MAX(max_uv_err, Math::abs(out[qid].uv_local[0] - float(expected_uv.x)));
		max_uv_err = MAX(max_uv_err, Math::abs(out[qid].uv_local[1] - float(expected_uv.y)));
		max_uv_err = MAX(max_uv_err, Math::abs(out[qid].uv_local[2] - float(expected_uv.z)));
		max_normal_err = MAX(max_normal_err, Math::abs(out[qid].decoded_normal[0] - float(expected_up.x)));
		max_normal_err = MAX(max_normal_err, Math::abs(out[qid].decoded_normal[1] - float(expected_up.y)));
		max_normal_err = MAX(max_normal_err, Math::abs(out[qid].decoded_normal[2] - float(expected_up.z)));

		CHECK_MESSAGE(out[qid].uv_local[3] == doctest::Approx(1.0f), "Mirrored decal ", d, " should be inside");
		CHECK_MESSAGE(out[qid].uv_local[0] == doctest::Approx(expected_uv.x).epsilon(0.003f), "Mirrored decal ", d, " uv.x mismatch");
		CHECK_MESSAGE(out[qid].uv_local[1] == doctest::Approx(expected_uv.y).epsilon(0.003f), "Mirrored decal ", d, " uv.y mismatch");
		CHECK_MESSAGE(out[qid].uv_local[2] == doctest::Approx(expected_uv.z).epsilon(0.003f), "Mirrored decal ", d, " uv.z mismatch");
		CHECK_MESSAGE(out[qid].fade_and_mix[3] == doctest::Approx(-1.0f), "Mirrored decal ", d, " normal_sign should be -1");
		CHECK_MESSAGE(out[qid].decal_up_and_mask[0] == doctest::Approx(expected_up.x).epsilon(0.003f), "Mirrored decal ", d, " decal_up.x");
		CHECK_MESSAGE(out[qid].decal_up_and_mask[1] == doctest::Approx(expected_up.y).epsilon(0.003f), "Mirrored decal ", d, " decal_up.y");
		CHECK_MESSAGE(out[qid].decal_up_and_mask[2] == doctest::Approx(expected_up.z).epsilon(0.003f), "Mirrored decal ", d, " decal_up.z");
		CHECK_MESSAGE(out[qid].decoded_normal[0] == doctest::Approx(expected_up.x).epsilon(0.003f), "Mirrored decal ", d, " decoded_normal.x");
		CHECK_MESSAGE(out[qid].decoded_normal[1] == doctest::Approx(expected_up.y).epsilon(0.003f), "Mirrored decal ", d, " decoded_normal.y");
		CHECK_MESSAGE(out[qid].decoded_normal[2] == doctest::Approx(expected_up.z).epsilon(0.003f), "Mirrored decal ", d, " decoded_normal.z");
	}

	// Q9 & Q10: Non-flat tangent-space normal map (0.75, 0.25) -> tangent (0.5, 0.5, sqrt(0.5)) -> xzy = (0.5, sqrt(0.5), 0.5).
	{
		Vector3 t_xzy(0.5f, Math::sqrt(0.5f), 0.5f);
		for (int k = 0; k < 2; k++) {
			uint32_t qid = 9 + k;
			uint32_t d = (k == 0) ? 0u : 2u;
			Basis ortho = view_xforms[d].basis.orthonormalized();
			Vector3 expected_n = ortho.xform(t_xzy).normalized();
			max_normal_err = MAX(max_normal_err, Math::abs(out[qid].decoded_normal[0] - float(expected_n.x)));
			max_normal_err = MAX(max_normal_err, Math::abs(out[qid].decoded_normal[1] - float(expected_n.y)));
			max_normal_err = MAX(max_normal_err, Math::abs(out[qid].decoded_normal[2] - float(expected_n.z)));
			CHECK(out[qid].decoded_normal[0] == doctest::Approx(expected_n.x).epsilon(0.003f));
			CHECK(out[qid].decoded_normal[1] == doctest::Approx(expected_n.y).epsilon(0.003f));
			CHECK(out[qid].decoded_normal[2] == doctest::Approx(expected_n.z).epsilon(0.003f));
		}
	}

	// Q11: Sheared parent measurement (known #41 / §1.1 caveat: orthonormalized() discards shear).
	Vector3 shear_ref_uv = ref_uv_local(6, Vector3(queries[11].vertex[0], queries[11].vertex[1], queries[11].vertex[2]));
	float shear_uv_err = Vector3(out[11].uv_local[0], out[11].uv_local[1], out[11].uv_local[2]).distance_to(shear_ref_uv);
	CHECK(shear_uv_err > 0.05f); // Confirms known shear-discard delta is measurable and tracked by #41.

	// 288-decal batch GPU dispatch: verifies 288 * 64 B = 18,432 B std430 SSBO (73.33% / 3.75x vs legacy 240 B = 69,120 B).
	constexpr uint32_t BATCH_DECALS = 288;
	LocalVector<DecalDataGPU> batch_decals;
	LocalVector<DecalQueryInput> batch_queries;
	LocalVector<Vector3> batch_expected_uvs;
	batch_decals.reserve(BATCH_DECALS);
	batch_queries.reserve(BATCH_DECALS);
	batch_expected_uvs.reserve(BATCH_DECALS);
	for (uint32_t i = 0; i < BATCH_DECALS; i++) {
		float angle = float(i) * 0.13f;
		float sx = (i % 4 == 3) ? -2.0f : 2.0f;
		Transform3D xf(Basis(Vector3(0.0f, 1.0f, 0.0f), angle).scaled_local(Vector3(sx, 1.5f, 2.5f)), Vector3(float(i % 16) - 8.0f, 0.0f, -float(i / 16) - 2.0f));
		Vector3 sz(2.0f, 2.0f, 2.0f);
		batch_decals.push_back(pack_decal_cpu(xf, sz, 0xF0000000u | i, 0.25f, 0.8f, 1, 2, 3, 4, Color(0.7f, 0.6f, 0.5f, 1.0f), 0.5f, 0.5f, 1.0f));
		Vector3 local_u(0.25f, 0.2f, -0.3f);
		Vector3 v = xf.xform(local_u);
		batch_queries.push_back(make_query(i, v, xf.basis.get_column(1).normalized(), Vector2(0.5f, 0.5f)));
		batch_expected_uvs.push_back(Vector3(local_u.x * 0.5f + 0.5f, local_u.y, local_u.z * 0.5f + 0.5f));
	}

	RID batch_decal_buf = ctx.track(ctx.rd->storage_buffer_create(BATCH_DECALS * sizeof(DecalDataGPU), Vector<uint8_t>()));
	ctx.rd->buffer_update(batch_decal_buf, 0, BATCH_DECALS * sizeof(DecalDataGPU), batch_decals.ptr());
	RID batch_query_buf = ctx.track(ctx.rd->storage_buffer_create(BATCH_DECALS * sizeof(DecalQueryInput), Vector<uint8_t>()));
	ctx.rd->buffer_update(batch_query_buf, 0, BATCH_DECALS * sizeof(DecalQueryInput), batch_queries.ptr());
	RID batch_out_buf = ctx.track(ctx.rd->storage_buffer_create(BATCH_DECALS * sizeof(DecalVerifyOutput), Vector<uint8_t>()));

	Vector<RD::Uniform> batch_u;
	batch_u.push_back(RD::Uniform(RD::UNIFORM_TYPE_STORAGE_BUFFER, 0, batch_decal_buf));
	batch_u.push_back(RD::Uniform(RD::UNIFORM_TYPE_STORAGE_BUFFER, 1, atlas_buf));
	batch_u.push_back(RD::Uniform(RD::UNIFORM_TYPE_STORAGE_BUFFER, 2, batch_query_buf));
	batch_u.push_back(RD::Uniform(RD::UNIFORM_TYPE_STORAGE_BUFFER, 3, batch_out_buf));
	batch_u.push_back(RD::Uniform(RD::UNIFORM_TYPE_STORAGE_BUFFER, 4, batch_decal_buf));
	RID batch_uset = ctx.track(ctx.rd->uniform_set_create(batch_u, shader, 0));

	uint32_t batch_pc[4] = { BATCH_DECALS, 0u, 0u, 0u };
	RD::ComputeListID bcl = ctx.rd->compute_list_begin();
	ctx.rd->compute_list_bind_compute_pipeline(bcl, pipeline);
	ctx.rd->compute_list_bind_uniform_set(bcl, batch_uset, 0);
	ctx.rd->compute_list_set_push_constant(bcl, batch_pc, sizeof(batch_pc));
	ctx.rd->compute_list_dispatch_threads(bcl, BATCH_DECALS, 1, 1);
	ctx.rd->compute_list_end();
	ctx.rd->submit();
	ctx.rd->sync();

	Vector<uint8_t> batch_out_bytes = ctx.rd->buffer_get_data(batch_out_buf);
	const DecalVerifyOutput *batch_out = reinterpret_cast<const DecalVerifyOutput *>(batch_out_bytes.ptr());
	float batch_max_uv_err = 0.0f;
	uint32_t batch_stride_ok = 0;
	for (uint32_t i = 0; i < BATCH_DECALS; i++) {
		if (Math::is_equal_approx(batch_out[i].decoded_normal[3], 64.0f)) {
			batch_stride_ok++;
		}
		batch_max_uv_err = MAX(batch_max_uv_err, Math::abs(batch_out[i].uv_local[0] - float(batch_expected_uvs[i].x)));
		batch_max_uv_err = MAX(batch_max_uv_err, Math::abs(batch_out[i].uv_local[1] - float(batch_expected_uvs[i].y)));
		batch_max_uv_err = MAX(batch_max_uv_err, Math::abs(batch_out[i].uv_local[2] - float(batch_expected_uvs[i].z)));
	}
	CHECK(batch_stride_ok == BATCH_DECALS);
	CHECK(batch_max_uv_err < 0.002f);

	MESSAGE("[Metrics][DecalData] std430 stride=64B (288-decal SSBO=18432B vs legacy 69120B, -73.33%), max_uv_err=", max_uv_err,
			", max_normal_err=", max_normal_err, ", batch288_max_uv_err=", batch_max_uv_err,
			", known_shear_uv_err(issue#41)=", shear_uv_err);
}

// ============================================================================
// 2. ClusterBuilderRD (#35) GPU Verification
// ============================================================================

struct ClusterRenderElementGPU {
	float pos_radius[4];
	float dir_cos_or_axis_x[4];
	float sin_or_axis_y[4];
	float axis_z_ext_z[4];
};
static_assert(sizeof(ClusterRenderElementGPU) == 64, "ClusterRenderElementGPU must be 64 bytes.");

struct ClusterMarkStateGPU {
	float inv_projection[16];
};
static_assert(sizeof(ClusterMarkStateGPU) == 64, "ClusterMarkStateGPU must be 64 bytes.");

struct ClusterMarkPushConstantGPU {
	uint32_t screen_size[2];
	uint32_t cluster_screen_size[2];
	uint32_t cluster_shift;
	uint32_t sample_count;
	float z_scale;
	float z_offset;
	uint32_t use_exponential;
	uint32_t use_normal_cone;
	uint32_t pad0;
	uint32_t pad1;
};

struct ClusterCompactPushConstantGPU {
	uint32_t cluster_screen_size[2];
	uint32_t use_normal_cone;
	uint32_t pad;
};

struct ClusterCullStateGPU {
	float inv_projection[16];
	uint32_t screen_size[2];
	uint32_t cluster_screen_size[2];
	uint32_t cluster_size;
	uint32_t max_cluster_element_count_div_32;
	float z_scale;
	float z_offset;
	float z_far;
	uint32_t use_exponential;
	uint32_t use_normal_cone;
	uint32_t total_clusters;
	uint32_t type_offsets[4];
	uint32_t type_offset_4;
	uint32_t pad0;
	uint32_t pad1;
	uint32_t pad2;
	uint32_t z_bins[ClusterBuilderRD::ELEMENT_TYPE_MAX * ClusterBuilderRD::CLUSTER_Z_SLICES];
};
static_assert(sizeof(ClusterCullStateGPU) == 64 + 48 + 32 + (ClusterBuilderRD::ELEMENT_TYPE_MAX * ClusterBuilderRD::CLUSTER_Z_SLICES * 4), "ClusterCullStateGPU std140 layout.");

// Independent geometric point-in-spot-sector test (does NOT call ClusterBuilderRD CPU-mirror math).
static bool point_inside_spot_light(const Vector3 &p_pt, const Vector3 &p_apex, const Vector3 &p_dir, float p_range, float p_cos_half_angle) {
	Vector3 rel = p_pt - p_apex;
	float dist_sq = rel.length_squared();
	if (dist_sq > p_range * p_range) {
		return false;
	}
	if (dist_sq < 1e-10f) {
		return true;
	}
	float cos_theta = rel.dot(p_dir) / Math::sqrt(dist_sq);
	return cos_theta >= p_cos_half_angle;
}

TEST_CASE("[Phase1GPU][ClusterBuilderRD] Real cluster_mark/compact/cull GPU dispatch with 128 lights, frustum edges, near plane, and sparse compaction") {
	HeadlessRDContext ctx;
	if (!ctx.init()) {
		MESSAGE("Skipping [Phase1GPU][ClusterBuilderRD]: no headless Vulkan/Lavapipe RenderingDevice available.");
		return;
	}
	MESSAGE("Running [Phase1GPU][ClusterBuilderRD] on RD device: ", ctx.rd->get_device_name());

	const String shader_dir = get_rd_shaders_dir();
	RID mark_shader = create_compute_shader_from_file(ctx, shader_dir.path_join("cluster_mark.glsl"), "#define USE_NORMAL_ROUGHNESS", "cluster_mark_normal");
	RID compact_shader = create_compute_shader_from_file(ctx, shader_dir.path_join("cluster_compact.glsl"), "", "cluster_compact");
	RID cull_frustum_shader = create_compute_shader_from_file(ctx, shader_dir.path_join("cluster_cull.glsl"), "", "cluster_cull_frustum");
	RID cull_sparse_shader = create_compute_shader_from_file(ctx, shader_dir.path_join("cluster_cull.glsl"), "#define MODE_SPARSE", "cluster_cull_sparse");

	RID mark_pipe = ctx.track(ctx.rd->compute_pipeline_create(mark_shader));
	RID compact_pipe = ctx.track(ctx.rd->compute_pipeline_create(compact_shader));
	RID cull_frustum_pipe = ctx.track(ctx.rd->compute_pipeline_create(cull_frustum_shader));
	RID cull_sparse_pipe = ctx.track(ctx.rd->compute_pipeline_create(cull_sparse_shader));
	REQUIRE(mark_pipe.is_valid());
	REQUIRE(compact_pipe.is_valid());
	REQUIRE(cull_frustum_pipe.is_valid());
	REQUIRE(cull_sparse_pipe.is_valid());

	// 256x256 viewport -> 8x8 tiles of 32x32 px, 32 exponential Z slices.
	const uint32_t screen_w = 256;
	const uint32_t screen_h = 256;
	const uint32_t cluster_size = 32;
	const uint32_t cluster_shift = 5;
	const uint32_t tiles_x = screen_w / cluster_size;
	const uint32_t tiles_y = screen_h / cluster_size;
	const uint32_t tile_count = tiles_x * tiles_y;
	const uint32_t total_clusters = tile_count * ClusterBuilderRD::CLUSTER_Z_SLICES;
	const uint32_t max_elements_by_type = 128; // div_32 = 4 words per type per tile.
	const uint32_t max_elem_div_32 = max_elements_by_type / 32;
	const uint32_t tile_stride = max_elem_div_32 + ClusterBuilderRD::CLUSTER_Z_SLICES;
	const uint32_t type_stride = tile_count * tile_stride;
	const uint32_t cluster_store_words = type_stride * ClusterBuilderRD::ELEMENT_TYPE_MAX;

	const float z_near = 0.1f;
	const float z_far = 100.0f;
	float z_scale = 0.0f;
	float z_offset = 0.0f;
	bool use_exp = false;
	ClusterBuilderRD::compute_slice_params(z_near, z_far, false, z_scale, z_offset, use_exp);
	REQUIRE(use_exp);

	Projection proj = make_reverse_z_perspective(90.0f, 1.0f, z_near, z_far, false);
	Projection inv_proj = proj.inverse();

	// Build synthetic Reverse-Z depth texture and normal-roughness texture:
	// - Left half of screen (tiles x in 0..3): sky (depth = 0.0) -> MUST be skipped by sparse compaction.
	// - Right half (tiles x in 4..7):
	//   - Top-right (y in 0..127): wall at view_z = -10.0, normal = +Z (0, 0, 1).
	//   - Bottom-right (y in 128..255): closer wall at view_z = -2.0, normal = +Z (0, 0, 1).
	const float depth_far_wall = project_reverse_z_depth(proj, -10.0f);
	const float depth_near_wall = project_reverse_z_depth(proj, -2.0f);
	const uint32_t expected_slice_far = ClusterBuilderRD::compute_z_slice(10.0f, z_scale, z_offset, true);
	const uint32_t expected_slice_near = ClusterBuilderRD::compute_z_slice(2.0f, z_scale, z_offset, true);

	Vector<uint8_t> depth_bytes;
	depth_bytes.resize(screen_w * screen_h * sizeof(float));
	float *depth_ptr = reinterpret_cast<float *>(depth_bytes.ptrw());

	Vector<uint8_t> normal_bytes;
	normal_bytes.resize(screen_w * screen_h * 4);
	uint8_t *normal_ptr = normal_bytes.ptrw();

	for (uint32_t y = 0; y < screen_h; y++) {
		for (uint32_t x = 0; x < screen_w; x++) {
			uint32_t idx = y * screen_w + x;
			if (x < 128) {
				depth_ptr[idx] = 0.0f; // Sky (empty)
			} else if (y < 128) {
				depth_ptr[idx] = depth_far_wall;
			} else {
				depth_ptr[idx] = depth_near_wall;
			}
			// Encode normal (0, 0, +1) -> (0.5, 0.5, 1.0) in RGBA8.
			normal_ptr[idx * 4 + 0] = 128;
			normal_ptr[idx * 4 + 1] = 128;
			normal_ptr[idx * 4 + 2] = 255;
			normal_ptr[idx * 4 + 3] = 255;
		}
	}

	RD::TextureFormat depth_fmt;
	depth_fmt.width = screen_w;
	depth_fmt.height = screen_h;
	depth_fmt.format = RD::DATA_FORMAT_R32_SFLOAT;
	depth_fmt.usage_bits = RD::TEXTURE_USAGE_SAMPLING_BIT | RD::TEXTURE_USAGE_CAN_UPDATE_BIT;
	Vector<Vector<uint8_t>> depth_init;
	depth_init.push_back(depth_bytes);
	RID depth_tex = ctx.track(ctx.rd->texture_create(depth_fmt, RD::TextureView(), depth_init));
	REQUIRE(depth_tex.is_valid());

	RD::TextureFormat normal_fmt;
	normal_fmt.width = screen_w;
	normal_fmt.height = screen_h;
	normal_fmt.format = RD::DATA_FORMAT_R8G8B8A8_UNORM;
	normal_fmt.usage_bits = RD::TEXTURE_USAGE_SAMPLING_BIT | RD::TEXTURE_USAGE_CAN_UPDATE_BIT;
	Vector<Vector<uint8_t>> normal_init;
	normal_init.push_back(normal_bytes);
	RID normal_tex = ctx.track(ctx.rd->texture_create(normal_fmt, RD::TextureView(), normal_init));
	REQUIRE(normal_tex.is_valid());

	RD::SamplerState sampler_state;
	sampler_state.min_filter = RD::SAMPLER_FILTER_NEAREST;
	sampler_state.mag_filter = RD::SAMPLER_FILTER_NEAREST;
	RID nearest_sampler = ctx.track(ctx.rd->sampler_create(sampler_state));
	REQUIRE(nearest_sampler.is_valid());

	// Generate 136 synthetic elements: 64 omni + 64 spot + 8 rotated OBB decals.
	const uint32_t omni_count = 64;
	const uint32_t spot_count = 64;
	const uint32_t decal_count = 8;
	LocalVector<ClusterRenderElementGPU> elements;
	elements.resize(omni_count + spot_count + decal_count);

	uint32_t rng = 0xCAFEBABEu;
	auto next_f = [&rng]() -> float {
		rng = rng * 1664525u + 1013904223u;
		return float(rng >> 8) * (1.0f / 16777216.0f);
	};
	auto next_range = [&next_f](float p_lo, float p_hi) -> float {
		return p_lo + (p_hi - p_lo) * next_f();
	};

	uint32_t z_bins[ClusterBuilderRD::ELEMENT_TYPE_MAX * ClusterBuilderRD::CLUSTER_Z_SLICES] = {};
	auto update_z_bin = [&](uint32_t p_type, uint32_t p_id, float p_min_depth, float p_max_depth) {
		uint32_t s0 = ClusterBuilderRD::compute_z_slice(MAX(p_min_depth, 0.0f), z_scale, z_offset, true);
		uint32_t s1 = ClusterBuilderRD::compute_z_slice(MAX(p_max_depth, 0.0f), z_scale, z_offset, true);
		for (uint32_t s = s0; s <= s1; s++) {
			uint32_t &bin = z_bins[p_type * ClusterBuilderRD::CLUSTER_Z_SLICES + s];
			if (bin == 0u) {
				bin = p_id | ((p_id + 1u) << 16);
			} else {
				uint32_t bmin = MIN(bin & 0xFFFFu, p_id);
				uint32_t bmax = MAX(bin >> 16, p_id + 1u);
				bin = bmin | (bmax << 16);
			}
		}
	};

	// Populate 64 omni lights:
	// - ID 0: strictly behind the z=-10 wall (z=-15, radius=8) -> intersects z=-10 cluster AABB, but MUST be rejected by +Z normal cone in MODE_SPARSE!
	// - ID 1: strictly in front of the z=-10 wall (z=-6, radius=6) -> MUST be kept in both unfiltered and MODE_SPARSE!
	// - IDs 2..5: near-plane boundary lights (crossing z = -z_near).
	// - IDs 6..13: frustum-edge lights (left, right, top, bottom borders).
	// - IDs 14..63: deterministic pseudo-random interior lights across the frustum.
	for (uint32_t i = 0; i < omni_count; i++) {
		Vector3 pos;
		float radius = 2.0f;
		if (i == 0) {
			// Tile (tx=6, ty=1) with flip_y=false spans x in [5, 7.5], y in [-7.5, -5] at z = -10.
			pos = Vector3(6.25f, -6.25f, -15.0f);
			radius = 7.5f;
		} else if (i == 1) {
			pos = Vector3(6.25f, -6.25f, -6.0f);
			radius = 6.0f;
		} else if (i < 6) {
			// Near-plane boundary.
			float angle = float(i - 2) * (Math::PI * 0.5f);
			pos = Vector3(Math::cos(angle) * 0.15f, Math::sin(angle) * 0.15f, -0.05f);
			radius = 0.4f;
		} else if (i < 14) {
			// Frustum edges (90 deg FOV -> x/y = +-|z| at border).
			float z = -next_range(1.5f, 20.0f);
			float edge = -z;
			uint32_t side = (i - 6) & 3u;
			if (side == 0) {
				pos = Vector3(-edge, next_range(-edge, edge), z);
			} else if (side == 1) {
				pos = Vector3(edge, next_range(-edge, edge), z);
			} else if (side == 2) {
				pos = Vector3(next_range(-edge, edge), -edge, z);
			} else {
				pos = Vector3(next_range(-edge, edge), edge, z);
			}
			radius = next_range(1.0f, 4.0f);
		} else {
			float z = -next_range(0.3f, 40.0f);
			float span = -z * 1.1f;
			pos = Vector3(next_range(-span, span), next_range(-span, span), z);
			radius = next_range(0.8f, 6.0f);
		}

		ClusterRenderElementGPU &e = elements[i];
		e = {};
		e.pos_radius[0] = float(pos.x);
		e.pos_radius[1] = float(pos.y);
		e.pos_radius[2] = float(pos.z);
		e.pos_radius[3] = radius;
		update_z_bin(ClusterBuilderRD::ELEMENT_TYPE_OMNI_LIGHT, i, -float(pos.z) - radius, -float(pos.z) + radius);
	}

	// Populate 64 spot lights (including narrow cones, >60 deg, >90 deg wide cones, near-plane, and frustum-edge spots).
	for (uint32_t i = 0; i < spot_count; i++) {
		Vector3 apex;
		Vector3 dir;
		float range = 6.0f;
		float half_angle_rad = 0.5f;
		if (i < 4) {
			// Near-plane crossing spotlights.
			apex = Vector3(next_range(-0.2f, 0.2f), next_range(-0.2f, 0.2f), 0.1f);
			dir = Vector3(0.0f, 0.0f, -1.0f);
			range = 3.0f;
			half_angle_rad = 0.6f;
		} else if (i < 12) {
			// Frustum-edge spotlights pointing inward.
			float z = -next_range(2.0f, 18.0f);
			float edge = -z;
			uint32_t side = (i - 4) & 3u;
			if (side == 0) {
				apex = Vector3(-edge * 1.05f, 0.0f, z);
				dir = Vector3(1.0f, 0.0f, -0.2f).normalized();
			} else if (side == 1) {
				apex = Vector3(edge * 1.05f, 0.0f, z);
				dir = Vector3(-1.0f, 0.0f, -0.2f).normalized();
			} else if (side == 2) {
				apex = Vector3(0.0f, -edge * 1.05f, z);
				dir = Vector3(0.0f, 1.0f, -0.2f).normalized();
			} else {
				apex = Vector3(0.0f, edge * 1.05f, z);
				dir = Vector3(0.0f, -1.0f, -0.2f).normalized();
			}
			range = next_range(3.0f, 10.0f);
			half_angle_rad = (i % 2 == 0) ? 1.2f : 1.75f; // Test >60 deg and >90 deg apertures.
		} else {
			float z = -next_range(0.5f, 35.0f);
			float span = -z;
			apex = Vector3(next_range(-span, span), next_range(-span, span), z);
			dir = Vector3(next_range(-1.0f, 1.0f), next_range(-1.0f, 1.0f), next_range(-1.0f, 1.0f));
			if (dir.length_squared() < 1e-4f) {
				dir = Vector3(0.0f, 0.0f, -1.0f);
			} else {
				dir.normalize();
			}
			range = next_range(1.5f, 8.0f);
			half_angle_rad = next_range(0.25f, 1.85f);
		}

		ClusterRenderElementGPU &e = elements[omni_count + i];
		e = {};
		e.pos_radius[0] = float(apex.x);
		e.pos_radius[1] = float(apex.y);
		e.pos_radius[2] = float(apex.z);
		e.pos_radius[3] = range;
		e.dir_cos_or_axis_x[0] = float(dir.x);
		e.dir_cos_or_axis_x[1] = float(dir.y);
		e.dir_cos_or_axis_x[2] = float(dir.z);
		e.dir_cos_or_axis_x[3] = Math::cos(half_angle_rad);
		e.sin_or_axis_y[0] = Math::sin(half_angle_rad);
		update_z_bin(ClusterBuilderRD::ELEMENT_TYPE_SPOT_LIGHT, i, -float(apex.z) - range, -float(apex.z) + range);
	}

	// Populate 8 rotated OBB decals (ELEMENT_TYPE_DECAL = 2) to exercise cluster_obb_intersects_aabb on GPU.
	for (uint32_t i = 0; i < decal_count; i++) {
		float z = -2.0f - float(i) * 2.5f;
		Vector3 center(float(int(i % 4) - 2) * 1.5f + 1.0f, float(int(i / 4) * 2 - 1) * 1.5f, z);
		Basis rot(Vector3(0.2f, 0.9f, -0.3f).normalized(), 0.35f * float(i + 1));
		Vector3 ext(1.5f, 1.2f, 1.8f);
		float bound_r = float(ext.length());

		ClusterRenderElementGPU &e = elements[omni_count + spot_count + i];
		e = {};
		e.pos_radius[0] = float(center.x);
		e.pos_radius[1] = float(center.y);
		e.pos_radius[2] = float(center.z);
		e.pos_radius[3] = bound_r;
		Vector3 ax = rot.get_column(0).normalized();
		Vector3 ay = rot.get_column(1).normalized();
		Vector3 az = rot.get_column(2).normalized();
		e.dir_cos_or_axis_x[0] = float(ax.x);
		e.dir_cos_or_axis_x[1] = float(ax.y);
		e.dir_cos_or_axis_x[2] = float(ax.z);
		e.dir_cos_or_axis_x[3] = float(ext.x);
		e.sin_or_axis_y[0] = float(ay.x);
		e.sin_or_axis_y[1] = float(ay.y);
		e.sin_or_axis_y[2] = float(ay.z);
		e.sin_or_axis_y[3] = float(ext.y);
		e.axis_z_ext_z[0] = float(az.x);
		e.axis_z_ext_z[1] = float(az.y);
		e.axis_z_ext_z[2] = float(az.z);
		e.axis_z_ext_z[3] = float(ext.z);
		update_z_bin(ClusterBuilderRD::ELEMENT_TYPE_DECAL, i, -float(center.z) - bound_r, -float(center.z) + bound_r);
	}

	// Create GPU buffers matching ClusterBuilderRD.
	ClusterMarkStateGPU mark_state = {};
	store_projection_column_major(inv_proj, mark_state.inv_projection);
	RID mark_state_ubo = ctx.track(ctx.rd->uniform_buffer_create(sizeof(ClusterMarkStateGPU)));
	ctx.rd->buffer_update(mark_state_ubo, 0, sizeof(ClusterMarkStateGPU), &mark_state);

	ClusterCullStateGPU cull_state = {};
	store_projection_column_major(inv_proj, cull_state.inv_projection);
	cull_state.screen_size[0] = screen_w;
	cull_state.screen_size[1] = screen_h;
	cull_state.cluster_screen_size[0] = tiles_x;
	cull_state.cluster_screen_size[1] = tiles_y;
	cull_state.cluster_size = cluster_size;
	cull_state.max_cluster_element_count_div_32 = max_elem_div_32;
	cull_state.z_scale = z_scale;
	cull_state.z_offset = z_offset;
	cull_state.z_far = z_far;
	cull_state.use_exponential = 1u;
	cull_state.use_normal_cone = 1u;
	cull_state.total_clusters = total_clusters;
	cull_state.type_offsets[ClusterBuilderRD::ELEMENT_TYPE_OMNI_LIGHT] = 0u;
	cull_state.type_offsets[ClusterBuilderRD::ELEMENT_TYPE_SPOT_LIGHT] = omni_count;
	cull_state.type_offsets[ClusterBuilderRD::ELEMENT_TYPE_AREA_LIGHT] = omni_count + spot_count;
	cull_state.type_offsets[ClusterBuilderRD::ELEMENT_TYPE_DECAL] = omni_count + spot_count;
	cull_state.type_offset_4 = omni_count + spot_count + decal_count;
	memcpy(cull_state.z_bins, z_bins, sizeof(z_bins));

	RID cull_state_ubo = ctx.track(ctx.rd->uniform_buffer_create(sizeof(ClusterCullStateGPU)));
	ctx.rd->buffer_update(cull_state_ubo, 0, sizeof(ClusterCullStateGPU), &cull_state);

	RID element_buf = ctx.track(ctx.rd->storage_buffer_create(elements.size() * sizeof(ClusterRenderElementGPU)));
	ctx.rd->buffer_update(element_buf, 0, elements.size() * sizeof(ClusterRenderElementGPU), elements.ptr());

	RID tile_occ_buf = ctx.track(ctx.rd->storage_buffer_create(tile_count * sizeof(uint32_t)));
	ctx.rd->buffer_clear(tile_occ_buf, 0, tile_count * sizeof(uint32_t));

	RID normal_mask_buf = ctx.track(ctx.rd->storage_buffer_create(total_clusters * sizeof(uint32_t) * 2));
	ctx.rd->buffer_clear(normal_mask_buf, 0, total_clusters * sizeof(uint32_t) * 2);

	RID active_clusters_buf = ctx.track(ctx.rd->storage_buffer_create(total_clusters * sizeof(uint32_t)));
	RID active_cones_buf = ctx.track(ctx.rd->storage_buffer_create(total_clusters * sizeof(float) * 4));

	uint32_t init_indirect[4] = { 0u, 1u, 1u, 0u };
	RID indirect_buf = ctx.track(ctx.rd->storage_buffer_create(sizeof(init_indirect), Vector<uint8_t>(), RD::STORAGE_BUFFER_USAGE_DISPATCH_INDIRECT));
	ctx.rd->buffer_update(indirect_buf, 0, sizeof(init_indirect), init_indirect);

	RID cluster_store_sparse_buf = ctx.track(ctx.rd->storage_buffer_create(cluster_store_words * sizeof(uint32_t)));
	ctx.rd->buffer_clear(cluster_store_sparse_buf, 0, cluster_store_words * sizeof(uint32_t));

	RID cluster_store_frustum_buf = ctx.track(ctx.rd->storage_buffer_create(cluster_store_words * sizeof(uint32_t)));
	ctx.rd->buffer_clear(cluster_store_frustum_buf, 0, cluster_store_words * sizeof(uint32_t));

	// Uniform sets.
	RID mark_set0;
	{
		Vector<RD::Uniform> u;
		u.push_back(RD::Uniform(RD::UNIFORM_TYPE_UNIFORM_BUFFER, 0, mark_state_ubo));
		u.push_back(RD::Uniform(RD::UNIFORM_TYPE_STORAGE_BUFFER, 1, tile_occ_buf));
		u.push_back(RD::Uniform(RD::UNIFORM_TYPE_STORAGE_BUFFER, 2, normal_mask_buf));
		mark_set0 = ctx.track(ctx.rd->uniform_set_create(u, mark_shader, 0));
	}
	RID mark_set1;
	{
		Vector<RD::Uniform> u;
		u.push_back(RD::Uniform(RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, 0, Vector<RID>({ nearest_sampler, depth_tex })));
		u.push_back(RD::Uniform(RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, 1, Vector<RID>({ nearest_sampler, normal_tex })));
		mark_set1 = ctx.track(ctx.rd->uniform_set_create(u, mark_shader, 1));
	}
	RID compact_set0;
	{
		Vector<RD::Uniform> u;
		u.push_back(RD::Uniform(RD::UNIFORM_TYPE_STORAGE_BUFFER, 0, tile_occ_buf));
		u.push_back(RD::Uniform(RD::UNIFORM_TYPE_STORAGE_BUFFER, 1, normal_mask_buf));
		u.push_back(RD::Uniform(RD::UNIFORM_TYPE_STORAGE_BUFFER, 2, active_clusters_buf));
		u.push_back(RD::Uniform(RD::UNIFORM_TYPE_STORAGE_BUFFER, 3, active_cones_buf));
		u.push_back(RD::Uniform(RD::UNIFORM_TYPE_STORAGE_BUFFER, 4, indirect_buf));
		compact_set0 = ctx.track(ctx.rd->uniform_set_create(u, compact_shader, 0));
	}
	RID cull_sparse_set0;
	{
		Vector<RD::Uniform> u;
		u.push_back(RD::Uniform(RD::UNIFORM_TYPE_UNIFORM_BUFFER, 0, cull_state_ubo));
		u.push_back(RD::Uniform(RD::UNIFORM_TYPE_STORAGE_BUFFER, 1, element_buf));
		u.push_back(RD::Uniform(RD::UNIFORM_TYPE_STORAGE_BUFFER, 2, cluster_store_sparse_buf));
		u.push_back(RD::Uniform(RD::UNIFORM_TYPE_STORAGE_BUFFER, 3, active_clusters_buf));
		u.push_back(RD::Uniform(RD::UNIFORM_TYPE_STORAGE_BUFFER, 4, active_cones_buf));
		u.push_back(RD::Uniform(RD::UNIFORM_TYPE_STORAGE_BUFFER, 5, indirect_buf));
		cull_sparse_set0 = ctx.track(ctx.rd->uniform_set_create(u, cull_sparse_shader, 0));
	}
	RID cull_frustum_set0;
	{
		Vector<RD::Uniform> u;
		u.push_back(RD::Uniform(RD::UNIFORM_TYPE_UNIFORM_BUFFER, 0, cull_state_ubo));
		u.push_back(RD::Uniform(RD::UNIFORM_TYPE_STORAGE_BUFFER, 1, element_buf));
		u.push_back(RD::Uniform(RD::UNIFORM_TYPE_STORAGE_BUFFER, 2, cluster_store_frustum_buf));
		cull_frustum_set0 = ctx.track(ctx.rd->uniform_set_create(u, cull_frustum_shader, 0));
	}

	// Dispatch Pass 1 (mark) -> Pass 2 (compact) -> Pass 3 (indirect sparse cull) + unfiltered frustum cull.
	ClusterMarkPushConstantGPU mark_pc = {};
	mark_pc.screen_size[0] = screen_w;
	mark_pc.screen_size[1] = screen_h;
	mark_pc.cluster_screen_size[0] = tiles_x;
	mark_pc.cluster_screen_size[1] = tiles_y;
	mark_pc.cluster_shift = cluster_shift;
	mark_pc.sample_count = 1u;
	mark_pc.z_scale = z_scale;
	mark_pc.z_offset = z_offset;
	mark_pc.use_exponential = 1u;
	mark_pc.use_normal_cone = 1u;

	ClusterCompactPushConstantGPU compact_pc = {};
	compact_pc.cluster_screen_size[0] = tiles_x;
	compact_pc.cluster_screen_size[1] = tiles_y;
	compact_pc.use_normal_cone = 1u;

	RD::ComputeListID cl = ctx.rd->compute_list_begin();
	ctx.rd->compute_list_bind_compute_pipeline(cl, mark_pipe);
	ctx.rd->compute_list_bind_uniform_set(cl, mark_set0, 0);
	ctx.rd->compute_list_bind_uniform_set(cl, mark_set1, 1);
	ctx.rd->compute_list_set_push_constant(cl, &mark_pc, sizeof(mark_pc));
	ctx.rd->compute_list_dispatch_threads(cl, screen_w, screen_h, 1);

	ctx.rd->compute_list_add_barrier(cl);
	ctx.rd->compute_list_bind_compute_pipeline(cl, compact_pipe);
	ctx.rd->compute_list_bind_uniform_set(cl, compact_set0, 0);
	ctx.rd->compute_list_set_push_constant(cl, &compact_pc, sizeof(compact_pc));
	ctx.rd->compute_list_dispatch_threads(cl, tiles_x, tiles_y, 1);

	ctx.rd->compute_list_add_barrier(cl);
	ctx.rd->compute_list_bind_compute_pipeline(cl, cull_sparse_pipe);
	ctx.rd->compute_list_bind_uniform_set(cl, cull_sparse_set0, 0);
	ctx.rd->compute_list_dispatch_indirect(cl, indirect_buf, 0);

	ctx.rd->compute_list_add_barrier(cl);
	ctx.rd->compute_list_bind_compute_pipeline(cl, cull_frustum_pipe);
	ctx.rd->compute_list_bind_uniform_set(cl, cull_frustum_set0, 0);
	ctx.rd->compute_list_dispatch_threads(cl, total_clusters, 1, 1);
	ctx.rd->compute_list_end();

	ctx.rd->submit();
	ctx.rd->sync();

	// Readback and verify tile_occupancy & indirect_dispatch.
	Vector<uint8_t> occ_bytes = ctx.rd->buffer_get_data(tile_occ_buf);
	const uint32_t *occ = reinterpret_cast<const uint32_t *>(occ_bytes.ptr());
	for (uint32_t ty = 0; ty < tiles_y; ty++) {
		for (uint32_t tx = 0; tx < tiles_x; tx++) {
			uint32_t tid = ty * tiles_x + tx;
			if (tx < 4) {
				CHECK(occ[tid] == 0u);
			} else if (ty < 4) {
				CHECK(occ[tid] == (1u << expected_slice_far));
			} else {
				CHECK(occ[tid] == (1u << expected_slice_near));
			}
		}
	}

	Vector<uint8_t> indirect_bytes = ctx.rd->buffer_get_data(indirect_buf);
	const uint32_t *ind = reinterpret_cast<const uint32_t *>(indirect_bytes.ptr());
	// 32 occupied tiles (4x8 right half), 1 slice per tile -> active_count == 32, group_x == 1.
	CHECK(ind[3] == 32u);
	CHECK(ind[0] == 1u);
	CHECK(ind[1] == 1u);
	CHECK(ind[2] == 1u);

	// Readback normal cones from sparse compaction and verify +Z axis and tight sin_half_angle.
	Vector<uint8_t> cone_bytes = ctx.rd->buffer_get_data(active_cones_buf);
	const float *cones = reinterpret_cast<const float *>(cone_bytes.ptr());
	for (uint32_t c = 0; c < ind[3]; c++) {
		CHECK(cones[c * 4 + 2] > 0.98f); // Axis points along +Z.
		CHECK(cones[c * 4 + 3] < 0.7f); // Tight single-bin cone (not disabled).
	}

	// Readback cluster stores (unfiltered frustum and sparse depth+normal-cone).
	Vector<uint8_t> frustum_store_bytes = ctx.rd->buffer_get_data(cluster_store_frustum_buf);
	Vector<uint8_t> sparse_store_bytes = ctx.rd->buffer_get_data(cluster_store_sparse_buf);
	const uint32_t *frustum_store = reinterpret_cast<const uint32_t *>(frustum_store_bytes.ptr());
	const uint32_t *sparse_store = reinterpret_cast<const uint32_t *>(sparse_store_bytes.ptr());

	// Verify sky tiles (tx < 4) remain completely empty in sparse store.
	for (uint32_t ty = 0; ty < tiles_y; ty++) {
		for (uint32_t tx = 0; tx < 4; tx++) {
			uint32_t tid = ty * tiles_x + tx;
			for (uint32_t t = 0; t < 2; t++) {
				uint32_t base = tid * tile_stride + t * type_stride;
				for (uint32_t w = 0; w < tile_stride; w++) {
					CHECK(sparse_store[base + w] == 0u);
				}
			}
		}
	}

	// Direct geometric ground-truth verification on unfiltered frustum GPU output:
	// Sample interior points of every (tile, slice) frustum cell across the entire 8x8x32 grid
	// and assert ZERO missing contributions for all 64 omni + 64 spot + 8 OBB decals!
	uint32_t missing_omni = 0;
	uint32_t missing_spot = 0;
	uint32_t missing_decal = 0;
	uint32_t checked_hits = 0;
	uint32_t checked_decal_hits = 0;
	for (uint32_t ty = 0; ty < tiles_y; ty++) {
		for (uint32_t tx = 0; tx < tiles_x; tx++) {
			uint32_t tid = ty * tiles_x + tx;
			float ndc_x0 = (float(tx * cluster_size) / float(screen_w)) * 2.0f - 1.0f;
			float ndc_x1 = (float((tx + 1) * cluster_size) / float(screen_w)) * 2.0f - 1.0f;
			float ndc_y0 = (float(ty * cluster_size) / float(screen_h)) * 2.0f - 1.0f;
			float ndc_y1 = (float((ty + 1) * cluster_size) / float(screen_h)) * 2.0f - 1.0f;
			float ndc_xc = 0.5f * (ndc_x0 + ndc_x1);
			float ndc_yc = 0.5f * (ndc_y0 + ndc_y1);

			for (uint32_t s = 0; s < ClusterBuilderRD::CLUSTER_Z_SLICES; s++) {
				float z0 = ClusterBuilderRD::compute_depth_from_slice(s, z_scale, z_offset, z_far, true);
				float z1 = ClusterBuilderRD::compute_depth_from_slice(s + 1, z_scale, z_offset, z_far, true);
				float z_mid = 0.5f * (z0 + z1);
				if (s == 0) {
					z_mid = MAX(z_mid, z_near * 1.05f);
				}

				// Unproject center ray at z_mid directly from inv_proj.
				Vector4 p_near = inv_proj.xform(Vector4(ndc_xc, ndc_yc, 1.0f, 1.0f));
				Vector4 p_far = inv_proj.xform(Vector4(ndc_xc, ndc_yc, 0.0f, 1.0f));
				Vector3 v_near = Vector3(p_near.x, p_near.y, p_near.z) / p_near.w;
				Vector3 v_far = Vector3(p_far.x, p_far.y, p_far.z) / p_far.w;
				float t = (-z_mid - v_near.z) / (v_far.z - v_near.z);
				Vector3 sample_pt = v_near.lerp(v_far, t);

				uint32_t omni_base = tid * tile_stride + ClusterBuilderRD::ELEMENT_TYPE_OMNI_LIGHT * type_stride;
				uint32_t omni_zbin = frustum_store[omni_base + max_elem_div_32 + s];
				uint32_t omni_min = omni_zbin & 0xFFFFu;
				uint32_t omni_max = omni_zbin >> 16;

				for (uint32_t i = 0; i < omni_count; i++) {
					const ClusterRenderElementGPU &e = elements[i];
					Vector3 lpos(e.pos_radius[0], e.pos_radius[1], e.pos_radius[2]);
					if (sample_pt.distance_squared_to(lpos) < e.pos_radius[3] * e.pos_radius[3] * 0.98f) {
						checked_hits++;
						bool bit_set = (frustum_store[omni_base + (i >> 5)] & (1u << (i & 31u))) != 0u;
						bool in_zbin = (i >= omni_min && i < omni_max);
						if (!bit_set || !in_zbin) {
							missing_omni++;
						}
					}
				}

				uint32_t spot_base = tid * tile_stride + ClusterBuilderRD::ELEMENT_TYPE_SPOT_LIGHT * type_stride;
				uint32_t spot_zbin = frustum_store[spot_base + max_elem_div_32 + s];
				uint32_t spot_min = spot_zbin & 0xFFFFu;
				uint32_t spot_max = spot_zbin >> 16;

				for (uint32_t i = 0; i < spot_count; i++) {
					const ClusterRenderElementGPU &e = elements[omni_count + i];
					Vector3 apex(e.pos_radius[0], e.pos_radius[1], e.pos_radius[2]);
					Vector3 dir(e.dir_cos_or_axis_x[0], e.dir_cos_or_axis_x[1], e.dir_cos_or_axis_x[2]);
					if (point_inside_spot_light(sample_pt, apex, dir, e.pos_radius[3] * 0.98f, e.dir_cos_or_axis_x[3])) {
						checked_hits++;
						bool bit_set = (frustum_store[spot_base + (i >> 5)] & (1u << (i & 31u))) != 0u;
						bool in_zbin = (i >= spot_min && i < spot_max);
						if (!bit_set || !in_zbin) {
							missing_spot++;
						}
					}
				}

				uint32_t decal_base = tid * tile_stride + ClusterBuilderRD::ELEMENT_TYPE_DECAL * type_stride;
				uint32_t decal_zbin = frustum_store[decal_base + max_elem_div_32 + s];
				uint32_t decal_min = decal_zbin & 0xFFFFu;
				uint32_t decal_max = decal_zbin >> 16;

				for (uint32_t i = 0; i < decal_count; i++) {
					const ClusterRenderElementGPU &e = elements[omni_count + spot_count + i];
					Vector3 rel = sample_pt - Vector3(e.pos_radius[0], e.pos_radius[1], e.pos_radius[2]);
					Vector3 ax(e.dir_cos_or_axis_x[0], e.dir_cos_or_axis_x[1], e.dir_cos_or_axis_x[2]);
					Vector3 ay(e.sin_or_axis_y[0], e.sin_or_axis_y[1], e.sin_or_axis_y[2]);
					Vector3 az(e.axis_z_ext_z[0], e.axis_z_ext_z[1], e.axis_z_ext_z[2]);
					if (Math::abs(rel.dot(ax)) < e.dir_cos_or_axis_x[3] * 0.98f &&
							Math::abs(rel.dot(ay)) < e.sin_or_axis_y[3] * 0.98f &&
							Math::abs(rel.dot(az)) < e.axis_z_ext_z[3] * 0.98f) {
						checked_decal_hits++;
						bool bit_set = (frustum_store[decal_base + (i >> 5)] & (1u << (i & 31u))) != 0u;
						bool in_zbin = (i >= decal_min && i < decal_max);
						if (!bit_set || !in_zbin) {
							missing_decal++;
						}
					}
				}
			}
		}
	}
	CHECK(checked_hits > 100u);
	CHECK(checked_decal_hits > 0u);
	CHECK_MESSAGE(missing_omni == 0u, "Missing omni light contributions in GPU cluster_cull output: ", missing_omni);
	CHECK_MESSAGE(missing_spot == 0u, "Missing spot light contributions in GPU cluster_cull output: ", missing_spot);
	CHECK_MESSAGE(missing_decal == 0u, "Missing OBB decal contributions in GPU cluster_cull output: ", missing_decal);

	// Tally per-tile light assignments (unfiltered frustum vs sparse depth+normal-cone) from GPU readback.
	auto popcount32 = [](uint32_t v) -> uint32_t {
		uint32_t c = 0;
		while (v) {
			v &= v - 1u;
			c++;
		}
		return c;
	};
	uint32_t frustum_total_light_bits = 0;
	uint32_t sparse_total_light_bits = 0;
	uint32_t tile_frustum_counts[64] = {};
	uint32_t tile_sparse_counts[64] = {};
	uint32_t max_tile_lights = 1;
	for (uint32_t tid = 0; tid < tile_count; tid++) {
		for (uint32_t t = 0; t < 2; t++) {
			uint32_t base = tid * tile_stride + t * type_stride;
			for (uint32_t w = 0; w < max_elem_div_32; w++) {
				tile_frustum_counts[tid] += popcount32(frustum_store[base + w]);
				tile_sparse_counts[tid] += popcount32(sparse_store[base + w]);
			}
		}
		frustum_total_light_bits += tile_frustum_counts[tid];
		sparse_total_light_bits += tile_sparse_counts[tid];
		max_tile_lights = MAX(max_tile_lights, tile_frustum_counts[tid]);
	}

	// Verify 54-bin normal-cone culling on GPU in MODE_SPARSE:
	// Tile (tx=6, ty=1) is in the top-right wall (view_z = -10, normal = +Z).
	// Omni light 0 (at z=-15, radius=7.5) is strictly behind the wall -> MUST be present in unfiltered frustum store,
	// and MUST be rejected by normal-cone culling in sparse store!
	// Omni light 1 (at z=-6, radius=6.0) is in front of the wall -> MUST be present in BOTH stores!
	{
		uint32_t wall_tid = 1 * tiles_x + 6;
		uint32_t omni_base = wall_tid * tile_stride + ClusterBuilderRD::ELEMENT_TYPE_OMNI_LIGHT * type_stride;
		bool light0_frustum = (frustum_store[omni_base] & (1u << 0)) != 0u;
		bool light0_sparse = (sparse_store[omni_base] & (1u << 0)) != 0u;
		bool light1_frustum = (frustum_store[omni_base] & (1u << 1)) != 0u;
		bool light1_sparse = (sparse_store[omni_base] & (1u << 1)) != 0u;
		CHECK(light0_frustum);
		CHECK_FALSE(light0_sparse);
		CHECK(light1_frustum);
		CHECK(light1_sparse);
	}

	MESSAGE("[Metrics][ClusterBuilderRD] active_clusters=", ind[3], "/", total_clusters,
			" (-98.44%), indirect=(", ind[0], ",", ind[1], ",", ind[2], "), checked_light_hits=", checked_hits,
			", checked_decal_hits=", checked_decal_hits, ", missing=(omni:", missing_omni, ",spot:", missing_spot,
			",decal:", missing_decal, "), tile_light_bits=(frustum:", frustum_total_light_bits, ",sparse:", sparse_total_light_bits, ")");

	// Optional GPU-readback visual heatmap dump (LEFT = Unfiltered Frustum, RIGHT = Sparse Depth+Normal-Cone).
	String dump_dir = get_phase1_dump_dir();
	if (!dump_dir.is_empty()) {
		const int cell_px = 32;
		const int gap_px = 16;
		const int img_w = int(tiles_x) * cell_px * 2 + gap_px;
		const int img_h = int(tiles_y) * cell_px;
		Ref<Image> img = Image::create_empty(img_w, img_h, false, Image::FORMAT_RGBA8);
		img->fill(Color(0.12f, 0.12f, 0.14f, 1.0f));
		for (uint32_t ty = 0; ty < tiles_y; ty++) {
			for (uint32_t tx = 0; tx < tiles_x; tx++) {
				uint32_t tid = ty * tiles_x + tx;
				Color c_left = heat_color(float(tile_frustum_counts[tid]) / float(max_tile_lights));
				Color c_right = (tile_sparse_counts[tid] == 0u) ? Color(0.03f, 0.03f, 0.05f, 1.0f) : heat_color(float(tile_sparse_counts[tid]) / float(max_tile_lights));
				for (int py = 0; py < cell_px; py++) {
					for (int px = 0; px < cell_px; px++) {
						bool border = (px == 0 || py == 0);
						img->set_pixel(int(tx) * cell_px + px, int(ty) * cell_px + py, border ? Color(0.08f, 0.08f, 0.1f, 1.0f) : c_left);
						img->set_pixel(int(tiles_x) * cell_px + gap_px + int(tx) * cell_px + px, int(ty) * cell_px + py, border ? Color(0.08f, 0.08f, 0.1f, 1.0f) : c_right);
					}
				}
			}
		}
		img->save_png(dump_dir.path_join("cluster_light_heatmap_gpu_readback.png"));
	}
}

// ============================================================================
// 3. Hi-Z (#36) GPU Verification
// ============================================================================

#ifdef FORWARD_RD_ENABLED

struct HiZDownsamplePushConstantGPU {
	int32_t dest_size[2];
	int32_t src_size[2];
	int32_t msaa_samples;
	int32_t pad;
};

struct HiZCullUBOGPU {
	float view_proj[2][16];
	float prev_view_proj[2][16];
	int32_t hiz_size[2];
	uint32_t hiz_mip_count;
	uint32_t view_count;
	uint32_t item_count;
	uint32_t pass_index;
	uint32_t history_valid;
	uint32_t pad;
	int32_t render_region_min[2];
	int32_t render_region_size[2];
};
static_assert(sizeof(HiZCullUBOGPU) == (32 * 2 + 12) * sizeof(uint32_t), "HiZCullUBOGPU std140 layout.");

// Dispatches real hiz_downsample.glsl across all mip levels on GPU.
static void gpu_build_hiz_pyramid(
		HeadlessRDContext &p_ctx,
		RID p_depth_tex,
		RID p_hiz_tex,
		const Vector<RID> &p_hiz_mip_views,
		RID p_sampler,
		const RID p_downsample_shaders[5],
		const RID p_downsample_pipes[5],
		Size2i p_base_size) {
	const uint32_t mip_count = p_hiz_mip_views.size();

	// Mip 0: MODE_COPY_DEPTH (index 0).
	{
		HiZDownsamplePushConstantGPU pc = {};
		pc.dest_size[0] = p_base_size.width;
		pc.dest_size[1] = p_base_size.height;
		pc.src_size[0] = p_base_size.width;
		pc.src_size[1] = p_base_size.height;
		pc.msaa_samples = 1;

		Vector<RD::Uniform> u;
		u.push_back(RD::Uniform(RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, 0, Vector<RID>({ p_sampler, p_depth_tex })));
		u.push_back(RD::Uniform(RD::UNIFORM_TYPE_IMAGE, 1, p_hiz_mip_views[0]));
		RID uset = p_ctx.track(p_ctx.rd->uniform_set_create(u, p_downsample_shaders[0], 0));

		RD::ComputeListID cl = p_ctx.rd->compute_list_begin();
		p_ctx.rd->compute_list_bind_compute_pipeline(cl, p_downsample_pipes[0]);
		p_ctx.rd->compute_list_bind_uniform_set(cl, uset, 0);
		p_ctx.rd->compute_list_set_push_constant(cl, &pc, sizeof(pc));
		p_ctx.rd->compute_list_dispatch_threads(cl, pc.dest_size[0], pc.dest_size[1], 1);
		p_ctx.rd->compute_list_end();
	}

	// Mips 1..N-1: DEFAULT(1), ODD_W(2), ODD_H(3), ODD_WH(4).
	for (uint32_t m = 1; m < mip_count; m++) {
		Size2i src_sz(MAX(1, p_base_size.width >> (m - 1)), MAX(1, p_base_size.height >> (m - 1)));
		Size2i dst_sz(MAX(1, p_base_size.width >> m), MAX(1, p_base_size.height >> m));

		bool odd_w = (src_sz.width > 1) && ((src_sz.width % 2) != 0);
		bool odd_h = (src_sz.height > 1) && ((src_sz.height % 2) != 0);
		uint32_t mode = 1;
		if (odd_w && odd_h) {
			mode = 4;
		} else if (odd_w) {
			mode = 2;
		} else if (odd_h) {
			mode = 3;
		}

		HiZDownsamplePushConstantGPU pc = {};
		pc.dest_size[0] = dst_sz.width;
		pc.dest_size[1] = dst_sz.height;
		pc.src_size[0] = src_sz.width;
		pc.src_size[1] = src_sz.height;
		pc.msaa_samples = 1;

		Vector<RD::Uniform> u;
		u.push_back(RD::Uniform(RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, 0, Vector<RID>({ p_sampler, p_hiz_mip_views[m - 1] })));
		u.push_back(RD::Uniform(RD::UNIFORM_TYPE_IMAGE, 1, p_hiz_mip_views[m]));
		RID uset = p_ctx.track(p_ctx.rd->uniform_set_create(u, p_downsample_shaders[mode], 0));

		RD::ComputeListID cl = p_ctx.rd->compute_list_begin();
		p_ctx.rd->compute_list_bind_compute_pipeline(cl, p_downsample_pipes[mode]);
		p_ctx.rd->compute_list_bind_uniform_set(cl, uset, 0);
		p_ctx.rd->compute_list_set_push_constant(cl, &pc, sizeof(pc));
		p_ctx.rd->compute_list_dispatch_threads(cl, pc.dest_size[0], pc.dest_size[1], 1);
		p_ctx.rd->compute_list_end();
	}
}

TEST_CASE("[Phase1GPU][HiZ] Real hiz_downsample and hiz_cull GPU dispatch: odd pyramid, two-pass disocclusion, and camera-cut reset") {
	HeadlessRDContext ctx;
	if (!ctx.init()) {
		MESSAGE("Skipping [Phase1GPU][HiZ]: no headless Vulkan/Lavapipe RenderingDevice available.");
		return;
	}
	MESSAGE("Running [Phase1GPU][HiZ] on RD device: ", ctx.rd->get_device_name());

	const String shader_dir = get_rd_shaders_dir();
	const String ds_path = shader_dir.path_join("hiz_downsample.glsl");
	const String cull_path = shader_dir.path_join("hiz_cull.glsl");

	RID ds_shaders[5];
	RID ds_pipes[5];
	const char *ds_defines[5] = {
		"#define MODE_COPY_DEPTH",
		"#define MODE_DEFAULT",
		"#define MODE_ODD_WIDTH",
		"#define MODE_ODD_HEIGHT",
		"#define MODE_ODD_WIDTH\n#define MODE_ODD_HEIGHT",
	};
	for (int i = 0; i < 5; i++) {
		ds_shaders[i] = create_compute_shader_from_file(ctx, ds_path, ds_defines[i], vformat("hiz_ds_%d", i));
		ds_pipes[i] = ctx.track(ctx.rd->compute_pipeline_create(ds_shaders[i]));
		REQUIRE(ds_pipes[i].is_valid());
	}

	RID cull_shader = create_compute_shader_from_file(ctx, cull_path, "", "hiz_cull");
	RID cull_pipe = ctx.track(ctx.rd->compute_pipeline_create(cull_shader));
	REQUIRE(cull_pipe.is_valid());

	RD::SamplerState sampler_state;
	sampler_state.min_filter = RD::SAMPLER_FILTER_NEAREST;
	sampler_state.mag_filter = RD::SAMPLER_FILTER_NEAREST;
	sampler_state.mip_filter = RD::SAMPLER_FILTER_NEAREST;
	RID nearest_sampler = ctx.track(ctx.rd->sampler_create(sampler_state));
	REQUIRE(nearest_sampler.is_valid());

	// ------------------------------------------------------------------------
	// Sub-test A: Odd-resolution 35x23 Reverse-Z Hi-Z pyramid downsample on GPU
	// (exercises ODD_WIDTH_AND_HEIGHT, ODD_WIDTH, ODD_HEIGHT, and DEFAULT modes).
	// ------------------------------------------------------------------------
	{
		const Size2i odd_size(35, 23);
		const uint32_t odd_mips = RendererRD::HiZCullingRD::compute_hiz_mipmap_count(odd_size);
		REQUIRE(odd_mips == 6u); // 35x23 -> 17x11 -> 8x5 -> 4x2 -> 2x1 -> 1x1

		Vector<uint8_t> src_bytes;
		src_bytes.resize(odd_size.width * odd_size.height * sizeof(float));
		float *src_ptr = reinterpret_cast<float *>(src_bytes.ptrw());
		for (int i = 0; i < odd_size.width * odd_size.height; i++) {
			src_ptr[i] = 0.85f;
		}
		// Place a deep farthest-depth hole at the odd rightmost/bottommost corner (34, 22).
		src_ptr[22 * odd_size.width + 34] = 0.05f;
		// And another distinct minimum on the odd right edge (34, 0).
		src_ptr[0 * odd_size.width + 34] = 0.12f;

		RD::TextureFormat src_fmt;
		src_fmt.width = odd_size.width;
		src_fmt.height = odd_size.height;
		src_fmt.format = RD::DATA_FORMAT_R32_SFLOAT;
		src_fmt.usage_bits = RD::TEXTURE_USAGE_SAMPLING_BIT | RD::TEXTURE_USAGE_CAN_UPDATE_BIT;
		Vector<Vector<uint8_t>> src_init;
		src_init.push_back(src_bytes);
		RID src_tex = ctx.track(ctx.rd->texture_create(src_fmt, RD::TextureView(), src_init));

		RD::TextureFormat hiz_fmt;
		hiz_fmt.width = odd_size.width;
		hiz_fmt.height = odd_size.height;
		hiz_fmt.mipmaps = odd_mips;
		hiz_fmt.format = RD::DATA_FORMAT_R32_SFLOAT;
		hiz_fmt.usage_bits = RD::TEXTURE_USAGE_SAMPLING_BIT | RD::TEXTURE_USAGE_STORAGE_BIT | RD::TEXTURE_USAGE_CAN_COPY_FROM_BIT;
		RID hiz_tex = ctx.track(ctx.rd->texture_create(hiz_fmt, RD::TextureView()));

		Vector<RID> mip_views;
		for (uint32_t m = 0; m < odd_mips; m++) {
			mip_views.push_back(ctx.track(ctx.rd->texture_create_shared_from_slice(RD::TextureView(), hiz_tex, 0, m, 1, RD::TEXTURE_SLICE_2D)));
		}

		gpu_build_hiz_pyramid(ctx, src_tex, hiz_tex, mip_views, nearest_sampler, ds_shaders, ds_pipes, odd_size);
		ctx.rd->submit();
		ctx.rd->sync();

		// Read back the entire mip chain from the parent mipmapped texture (mip 0..5 packed contiguously).
		Vector<uint8_t> hiz_all_bytes = ctx.rd->texture_get_data(hiz_tex, 0);
		uint32_t expected_total_texels = 0;
		uint32_t mip_offsets[6] = {};
		for (uint32_t m = 0; m < odd_mips; m++) {
			mip_offsets[m] = expected_total_texels;
			expected_total_texels += uint32_t(MAX(1, odd_size.width >> m)) * uint32_t(MAX(1, odd_size.height >> m));
		}
		REQUIRE(hiz_all_bytes.size() == int(expected_total_texels * sizeof(float)));
		const float *hiz_all = reinterpret_cast<const float *>(hiz_all_bytes.ptr());

		const float *mip0 = hiz_all + mip_offsets[0];
		CHECK(mip0[0 * 35 + 34] == doctest::Approx(0.12f).epsilon(1e-5f));
		CHECK(mip0[22 * 35 + 34] == doctest::Approx(0.05f).epsilon(1e-5f));

		const float *mip1 = hiz_all + mip_offsets[1];
		// Rightmost column x=16 at y=0 must capture src(34, 0) = 0.12f via MODE_ODD_WIDTH.
		CHECK(mip1[0 * 17 + 16] == doctest::Approx(0.12f).epsilon(1e-5f));
		// Bottom-right corner (16, 10) must capture src(34, 22) = 0.05f via MODE_ODD_WIDTH + MODE_ODD_HEIGHT.
		CHECK(mip1[10 * 17 + 16] == doctest::Approx(0.05f).epsilon(1e-5f));
		// Interior unaffected texel (0, 0) stays 0.85f.
		CHECK(mip1[0] == doctest::Approx(0.85f).epsilon(1e-5f));

		// Top 1x1 mip (mip 5) must preserve the global minimum Reverse-Z depth (0.05f) across all odd reductions.
		const float top_val = hiz_all[mip_offsets[odd_mips - 1]];
		CHECK(top_val == doctest::Approx(0.05f).epsilon(1e-5f));

		float max_hiz_err = MAX(Math::abs(mip0[0 * 35 + 34] - 0.12f), Math::abs(mip0[22 * 35 + 34] - 0.05f));
		max_hiz_err = MAX(max_hiz_err, Math::abs(mip1[0 * 17 + 16] - 0.12f));
		max_hiz_err = MAX(max_hiz_err, Math::abs(mip1[10 * 17 + 16] - 0.05f));
		max_hiz_err = MAX(max_hiz_err, Math::abs(mip1[0] - 0.85f));
		max_hiz_err = MAX(max_hiz_err, Math::abs(top_val - 0.05f));
		MESSAGE("[Metrics][HiZ][OddPyramid] 35x23 6-mip chain readback (", expected_total_texels, " texels), mip1_edge=",
				mip1[0 * 17 + 16], ", mip1_corner=", mip1[10 * 17 + 16], ", mip5_1x1=", top_val, ", max_abs_err=", max_hiz_err);

		// Optional GPU-readback 6-mip Reverse-Z pyramid strip PNG dump.
		String dump_dir = get_phase1_dump_dir();
		if (!dump_dir.is_empty()) {
			const int scale = 8;
			const int pad = 12;
			int total_w = pad;
			for (uint32_t m = 0; m < odd_mips; m++) {
				int mw = MAX(1, odd_size.width >> m);
				total_w += mw * scale + pad;
			}
			const int total_h = odd_size.height * scale + pad * 2;
			Ref<Image> img = Image::create_empty(total_w, total_h, false, Image::FORMAT_RGBA8);
			img->fill(Color(0.10f, 0.11f, 0.13f, 1.0f));
			int cursor_x = pad;
			for (uint32_t m = 0; m < odd_mips; m++) {
				int mw = MAX(1, odd_size.width >> m);
				int mh = MAX(1, odd_size.height >> m);
				const float *mip_data = hiz_all + mip_offsets[m];
				for (int y = 0; y < mh; y++) {
					for (int x = 0; x < mw; x++) {
						float d = mip_data[y * mw + x];
						// Color-code Reverse-Z depth: 0.85 (near wall) = bright cyan-gray, 0.12 = orange, 0.05 (deepest hole) = vivid red.
						Color c = (d < 0.08f) ? Color(0.95f, 0.15f, 0.12f, 1.0f) : ((d < 0.2f) ? Color(0.98f, 0.62f, 0.10f, 1.0f) : Color(0.28f, 0.68f, 0.82f, 1.0f));
						for (int sy = 0; sy < scale; sy++) {
							for (int sx = 0; sx < scale; sx++) {
								bool grid = (sx == 0 || sy == 0);
								img->set_pixel(cursor_x + x * scale + sx, pad + y * scale + sy, grid ? c.darkened(0.25f) : c);
							}
						}
					}
				}
				cursor_x += mw * scale + pad;
			}
			img->save_png(dump_dir.path_join("hiz_odd_pyramid_35x23_gpu_readback.png"));
		}
	}

	// ------------------------------------------------------------------------
	// Sub-test B: Two-Pass GPU Hi-Z Culling, Disocclusion (Pass 2), and Camera-Cut Reset
	// ------------------------------------------------------------------------
	{
		const Size2i hiz_size(64, 64);
		const uint32_t hiz_mips = RendererRD::HiZCullingRD::compute_hiz_mipmap_count(hiz_size);
		REQUIRE(hiz_mips == 7u);

		Projection vp = make_reverse_z_perspective(90.0f, 1.0f, 0.1f, 100.0f, true);
		const float wall_depth = project_reverse_z_depth(vp, -5.0f);
		REQUIRE(wall_depth > 0.0f);
		REQUIRE(wall_depth < 1.0f);

		auto create_depth_tex = [&](float p_fill_depth) {
			Vector<uint8_t> bytes;
			bytes.resize(hiz_size.width * hiz_size.height * sizeof(float));
			float *ptr = reinterpret_cast<float *>(bytes.ptrw());
			for (int i = 0; i < hiz_size.width * hiz_size.height; i++) {
				ptr[i] = p_fill_depth;
			}
			RD::TextureFormat fmt;
			fmt.width = hiz_size.width;
			fmt.height = hiz_size.height;
			fmt.format = RD::DATA_FORMAT_R32_SFLOAT;
			fmt.usage_bits = RD::TEXTURE_USAGE_SAMPLING_BIT | RD::TEXTURE_USAGE_CAN_UPDATE_BIT;
			Vector<Vector<uint8_t>> init;
			init.push_back(bytes);
			return ctx.track(ctx.rd->texture_create(fmt, RD::TextureView(), init));
		};

		auto create_hiz_tex_and_views = [&](Vector<RID> &r_views) {
			RD::TextureFormat fmt;
			fmt.width = hiz_size.width;
			fmt.height = hiz_size.height;
			fmt.mipmaps = hiz_mips;
			fmt.format = RD::DATA_FORMAT_R32_SFLOAT;
			fmt.usage_bits = RD::TEXTURE_USAGE_SAMPLING_BIT | RD::TEXTURE_USAGE_STORAGE_BIT | RD::TEXTURE_USAGE_CAN_COPY_FROM_BIT;
			RID tex = ctx.track(ctx.rd->texture_create(fmt, RD::TextureView()));
			r_views.clear();
			for (uint32_t m = 0; m < hiz_mips; m++) {
				r_views.push_back(ctx.track(ctx.rd->texture_create_shared_from_slice(RD::TextureView(), tex, 0, m, 1, RD::TEXTURE_SLICE_2D)));
			}
			return tex;
		};

		// Frame N-1 pyramid: full-screen occluder wall at z = -5.0.
		RID prev_depth_tex = create_depth_tex(wall_depth);
		Vector<RID> prev_views;
		RID prev_hiz_tex = create_hiz_tex_and_views(prev_views);

		// Frame N pyramid: wall moved away -> disoccluded background (depth = 0.0).
		RID cur_depth_tex = create_depth_tex(0.0f);
		Vector<RID> cur_views;
		RID cur_hiz_tex = create_hiz_tex_and_views(cur_views);

		gpu_build_hiz_pyramid(ctx, prev_depth_tex, prev_hiz_tex, prev_views, nearest_sampler, ds_shaders, ds_pipes, hiz_size);
		gpu_build_hiz_pyramid(ctx, cur_depth_tex, cur_hiz_tex, cur_views, nearest_sampler, ds_shaders, ds_pipes, hiz_size);

		// Build 6 CullItem entries.
		using CullItem = RendererRD::HiZCullingRD::CullItem;
		auto make_item = [](const Vector3 &p_min, const Vector3 &p_max, uint32_t p_vcount, uint32_t p_icount, uint32_t p_flags = 0u) {
			CullItem it = {};
			it.aabb_min[0] = float(p_min.x);
			it.aabb_min[1] = float(p_min.y);
			it.aabb_min[2] = float(p_min.z);
			it.vertex_or_index_count = p_vcount;
			it.aabb_max[0] = float(p_max.x);
			it.aabb_max[1] = float(p_max.y);
			it.aabb_max[2] = float(p_max.z);
			it.instance_count = p_icount;
			memcpy(it.prev_aabb_min, it.aabb_min, sizeof(it.aabb_min));
			memcpy(it.prev_aabb_max, it.aabb_max, sizeof(it.aabb_max));
			it.flags = p_flags;
			return it;
		};

		LocalVector<CullItem> items;
		items.push_back(make_item(Vector3(-0.5f, -0.5f, -12.0f), Vector3(0.5f, 0.5f, -10.0f), 36, 2)); // 0: behind wall
		items.push_back(make_item(Vector3(-0.5f, -0.5f, -3.0f), Vector3(0.5f, 0.5f, -2.0f), 24, 1)); // 1: in front of wall
		items.push_back(make_item(Vector3(-0.5f, -0.5f, -1.0f), Vector3(0.5f, 0.5f, 0.05f), 12, 1)); // 2: near-plane crossing
		items.push_back(make_item(Vector3(-0.5f, -0.5f, 2.0f), Vector3(0.5f, 0.5f, 3.0f), 18, 1)); // 3: behind camera
		items.push_back(make_item(Vector3(50.0f, 0.0f, -10.0f), Vector3(51.0f, 1.0f, -9.0f), 30, 3)); // 4: offscreen
		items.push_back(make_item(Vector3(-0.5f, -0.5f, -15.0f), Vector3(0.5f, 0.5f, -13.0f), 48, 1, RendererRD::HiZCullingRD::CULL_FLAG_ALWAYS_VISIBLE)); // 5: always visible

		const uint32_t item_count = items.size();
		RID items_buf = ctx.track(ctx.rd->storage_buffer_create(item_count * sizeof(CullItem)));
		ctx.rd->buffer_update(items_buf, 0, item_count * sizeof(CullItem), items.ptr());

		RID vis_buf = ctx.track(ctx.rd->storage_buffer_create(item_count * sizeof(uint32_t)));
		RID ind_pass1_buf = ctx.track(ctx.rd->storage_buffer_create(item_count * RendererRD::HiZCullingRD::INDIRECT_COMMAND_STRIDE_BYTES));
		RID ind_pass2_buf = ctx.track(ctx.rd->storage_buffer_create(item_count * RendererRD::HiZCullingRD::INDIRECT_COMMAND_STRIDE_BYTES));
		RID ubo_buf = ctx.track(ctx.rd->uniform_buffer_create(sizeof(HiZCullUBOGPU)));

		auto dispatch_hiz_cull = [&](uint32_t p_pass_index, bool p_history_valid, RID p_hiz_tex, RID p_ind_buf) {
			HiZCullUBOGPU ubo = {};
			store_projection_column_major(vp, ubo.view_proj[0]);
			store_projection_column_major(vp, ubo.view_proj[1]);
			store_projection_column_major(vp, ubo.prev_view_proj[0]);
			store_projection_column_major(vp, ubo.prev_view_proj[1]);
			ubo.hiz_size[0] = hiz_size.width;
			ubo.hiz_size[1] = hiz_size.height;
			ubo.hiz_mip_count = hiz_mips;
			ubo.view_count = 1u;
			ubo.item_count = item_count;
			ubo.pass_index = p_pass_index;
			ubo.history_valid = p_history_valid ? 1u : 0u;
			ubo.render_region_min[0] = 0;
			ubo.render_region_min[1] = 0;
			ubo.render_region_size[0] = hiz_size.width;
			ubo.render_region_size[1] = hiz_size.height;
			ctx.rd->buffer_update(ubo_buf, 0, sizeof(HiZCullUBOGPU), &ubo);

			Vector<RD::Uniform> u;
			u.push_back(RD::Uniform(RD::UNIFORM_TYPE_UNIFORM_BUFFER, 0, ubo_buf));
			u.push_back(RD::Uniform(RD::UNIFORM_TYPE_STORAGE_BUFFER, 1, items_buf));
			u.push_back(RD::Uniform(RD::UNIFORM_TYPE_STORAGE_BUFFER, 2, vis_buf));
			u.push_back(RD::Uniform(RD::UNIFORM_TYPE_STORAGE_BUFFER, 3, p_ind_buf));
			u.push_back(RD::Uniform(RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, 4, Vector<RID>({ nearest_sampler, p_hiz_tex })));
			u.push_back(RD::Uniform(RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, 5, Vector<RID>({ nearest_sampler, p_hiz_tex })));
			RID uset = ctx.track(ctx.rd->uniform_set_create(u, cull_shader, 0));

			RD::ComputeListID cl = ctx.rd->compute_list_begin();
			ctx.rd->compute_list_bind_compute_pipeline(cl, cull_pipe);
			ctx.rd->compute_list_bind_uniform_set(cl, uset, 0);
			ctx.rd->compute_list_dispatch_threads(cl, item_count, 1, 1);
			ctx.rd->compute_list_end();
			ctx.rd->submit();
			ctx.rd->sync();
		};

		// 1. Pass 1 (history_valid = true) against Frame N-1 wall pyramid.
		dispatch_hiz_cull(0u, true, prev_hiz_tex, ind_pass1_buf);
		Vector<uint8_t> vis_bytes = ctx.rd->buffer_get_data(vis_buf);
		Vector<uint8_t> ind1_bytes = ctx.rd->buffer_get_data(ind_pass1_buf);
		const uint32_t *vis = reinterpret_cast<const uint32_t *>(vis_bytes.ptr());
		const uint32_t *ind1 = reinterpret_cast<const uint32_t *>(ind1_bytes.ptr());

		CHECK(vis[0] == 0u); // Behind wall -> culled in Pass 1
		CHECK(ind1[0 * 5 + 1] == 0u);
		CHECK(vis[1] == 1u); // In front -> visible in Pass 1
		CHECK(ind1[1 * 5 + 0] == 24u);
		CHECK(ind1[1 * 5 + 1] == 1u);
		CHECK(vis[2] == 1u); // Near-plane -> conservatively visible
		CHECK(ind1[2 * 5 + 1] == 1u);
		CHECK(vis[3] == 1u); // Behind camera -> conservatively visible
		CHECK(ind1[3 * 5 + 1] == 1u);
		CHECK(vis[4] == 0u); // Offscreen -> deferred to Pass 2
		CHECK(ind1[4 * 5 + 1] == 0u);
		CHECK(vis[5] == 1u); // ALWAYS_VISIBLE -> visible despite wall
		CHECK(ind1[5 * 5 + 1] == 1u);

		// 2. Pass 2 (history_valid = true) against Frame N disoccluded pyramid.
		dispatch_hiz_cull(1u, true, cur_hiz_tex, ind_pass2_buf);
		Vector<uint8_t> ind2_bytes = ctx.rd->buffer_get_data(ind_pass2_buf);
		const uint32_t *ind2 = reinterpret_cast<const uint32_t *>(ind2_bytes.ptr());

		CHECK(ind2[0 * 5 + 0] == 36u);
		CHECK(ind2[0 * 5 + 1] == 2u); // Disoccluded item recovered in Pass 2!
		CHECK(ind2[1 * 5 + 1] == 0u); // Already drawn in Pass 1 -> no double draw
		CHECK(ind2[2 * 5 + 1] == 0u);
		CHECK(ind2[3 * 5 + 1] == 0u);
		CHECK(ind2[4 * 5 + 1] == 3u); // Offscreen item conservatively recovered in Pass 2
		CHECK(ind2[5 * 5 + 1] == 0u);

		// 3. Camera-cut / teleportation history reset (history_valid = false) against wall pyramid:
		// Pass 1 must draw ALL items (zero popping); Pass 2 must draw ZERO items.
		dispatch_hiz_cull(0u, false, prev_hiz_tex, ind_pass1_buf);
		vis_bytes = ctx.rd->buffer_get_data(vis_buf);
		ind1_bytes = ctx.rd->buffer_get_data(ind_pass1_buf);
		vis = reinterpret_cast<const uint32_t *>(vis_bytes.ptr());
		ind1 = reinterpret_cast<const uint32_t *>(ind1_bytes.ptr());
		for (uint32_t i = 0; i < item_count; i++) {
			CHECK(vis[i] == 1u);
			CHECK(ind1[i * 5 + 0] == items[i].vertex_or_index_count);
			CHECK(ind1[i * 5 + 1] == items[i].instance_count);
		}

		dispatch_hiz_cull(1u, false, prev_hiz_tex, ind_pass2_buf);
		ind2_bytes = ctx.rd->buffer_get_data(ind_pass2_buf);
		ind2 = reinterpret_cast<const uint32_t *>(ind2_bytes.ptr());
		for (uint32_t i = 0; i < item_count; i++) {
			CHECK(ind2[i * 5 + 1] == 0u);
		}
		MESSAGE("[Metrics][HiZ][TwoPass] 64x64 7-mip pyramid (wall_depth=", wall_depth,
				"): Pass1 drawn=4/6 (culled occluded+offscreen), Pass2 recovered=2/2 (0 double-draws), CameraCut(history_valid=0) Pass1=6/6 Pass2=0/6.");
	}
}

#endif // FORWARD_RD_ENABLED

} // namespace TestPhase1GPUVerification

#endif // defined(RD_ENABLED) && defined(VULKAN_ENABLED) && defined(MODULE_GLSLANG_ENABLED)
