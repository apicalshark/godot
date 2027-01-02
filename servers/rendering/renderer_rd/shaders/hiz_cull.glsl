#[compute]

#version 450

#VERSION_DEFINES

layout(local_size_x = 64, local_size_y = 1, local_size_z = 1) in;

#define CULL_FLAG_ALWAYS_VISIBLE (1u << 0)
#define CULL_FLAG_SEED_OCCLUDER (1u << 1)

struct HiZCullItem {
	vec3 aabb_min;
	uint vertex_or_index_count;
	vec3 aabb_max;
	uint instance_count;
	vec3 prev_aabb_min;
	uint flags;
	vec3 prev_aabb_max;
	uint pad;
};

layout(set = 0, binding = 0, std140) uniform CullParams {
	mat4 view_proj[2];
	mat4 prev_view_proj[2];
	ivec2 hiz_size;
	uint hiz_mip_count;
	uint view_count;
	uint item_count;
	uint pass_index;
	uint history_valid;
	uint use_occluder_seeding;
	ivec2 render_region_min;
	ivec2 render_region_size;
}
params;

layout(set = 0, binding = 1, std430) readonly buffer CullItems {
	HiZCullItem items[];
}
cull_items;

layout(set = 0, binding = 2, std430) buffer VisibilityBuffer {
	uint data[];
}
visibility;

layout(set = 0, binding = 3, std430) writeonly buffer IndirectCommands {
	uint data[];
}
indirect_commands;

layout(set = 0, binding = 4) uniform sampler2D hiz_view0;
layout(set = 0, binding = 5) uniform sampler2D hiz_view1;

float sample_hiz(uint view_index, ivec2 coord, int mip) {
	if (view_index == 0u) {
		return texelFetch(hiz_view0, coord, mip).x;
	}
	return texelFetch(hiz_view1, coord, mip).x;
}

// Conservative Reverse-Z AABB vs Hi-Z occlusion test.
// Returns true if the AABB is visible (or conservatively cannot be proven occluded).
bool test_aabb_visible_in_view(vec3 bmin, vec3 bmax, mat4 vp, uint view_index, bool treat_offscreen_as_culled) {
	vec2 ndc_min = vec2(1e30);
	vec2 ndc_max = vec2(-1e30);
	float max_z = 0.0; // Nearest depth in Reverse-Z (near = 1.0, far = 0.0).

	for (int i = 0; i < 8; i++) {
		vec3 corner = vec3(
				((i & 1) != 0) ? bmax.x : bmin.x,
				((i & 2) != 0) ? bmax.y : bmin.y,
				((i & 4) != 0) ? bmax.z : bmin.z);
		vec4 clip = vp * vec4(corner, 1.0);

		// Conservatively accept any AABB that touches or crosses the camera/near plane.
		if (clip.w <= 0.0 || clip.z >= clip.w) {
			return true;
		}

		vec3 ndc = clip.xyz / clip.w;
		ndc_min = min(ndc_min, ndc.xy);
		ndc_max = max(ndc_max, ndc.xy);
		max_z = max(max_z, ndc.z);
	}

	// Completely outside the view frustum of the tested pyramid.
	if (ndc_max.x < -1.0 || ndc_min.x > 1.0 || ndc_max.y < -1.0 || ndc_min.y > 1.0) {
		return !treat_offscreen_as_culled;
	}

	vec2 uv_min = clamp(ndc_min * 0.5 + 0.5, vec2(0.0), vec2(1.0));
	vec2 uv_max = clamp(ndc_max * 0.5 + 0.5, vec2(0.0), vec2(1.0));

	vec2 px_min = vec2(params.render_region_min) + uv_min * vec2(params.render_region_size);
	vec2 px_max = vec2(params.render_region_min) + uv_max * vec2(params.render_region_size);
	vec2 px_size = max(px_max - px_min, vec2(1.0));

	vec2 hiz_uv_min = clamp(px_min / vec2(params.hiz_size), vec2(0.0), vec2(1.0));
	vec2 hiz_uv_max = clamp(px_max / vec2(params.hiz_size), vec2(0.0), vec2(1.0));

	int max_mip = max(int(params.hiz_mip_count) - 1, 0);
	int mip = clamp(int(ceil(log2(max(px_size.x, px_size.y)))), 0, max_mip);

	ivec2 mip_size = max(ivec2(1), params.hiz_size >> mip);
	ivec2 reg_min = clamp(params.render_region_min >> mip, ivec2(0), mip_size - ivec2(1));
	ivec2 reg_max = clamp((params.render_region_min + params.render_region_size - ivec2(1)) >> mip, reg_min, mip_size - ivec2(1));
	ivec2 t_min = clamp(ivec2(floor(hiz_uv_min * vec2(mip_size))), reg_min, reg_max);
	ivec2 t_max = clamp(ivec2(floor(hiz_uv_max * vec2(mip_size))), reg_min, reg_max);

	// Guard against odd-dimension mip shrinkage where footprint spans > 2 texels.
	if ((t_max.x - t_min.x) > 1 || (t_max.y - t_min.y) > 1) {
		mip = min(mip + 1, max_mip);
		mip_size = max(ivec2(1), params.hiz_size >> mip);
		reg_min = clamp(params.render_region_min >> mip, ivec2(0), mip_size - ivec2(1));
		reg_max = clamp((params.render_region_min + params.render_region_size - ivec2(1)) >> mip, reg_min, mip_size - ivec2(1));
		t_min = clamp(ivec2(floor(hiz_uv_min * vec2(mip_size))), reg_min, reg_max);
		t_max = clamp(ivec2(floor(hiz_uv_max * vec2(mip_size))), reg_min, reg_max);
	}

	float d00 = sample_hiz(view_index, ivec2(t_min.x, t_min.y), mip);
	float d10 = sample_hiz(view_index, ivec2(t_max.x, t_min.y), mip);
	float d01 = sample_hiz(view_index, ivec2(t_min.x, t_max.y), mip);
	float d11 = sample_hiz(view_index, ivec2(t_max.x, t_max.y), mip);

	// Farthest (minimum in Reverse-Z) depth across the conservative 2x2 footprint.
	float z_occ = min(min(d00, d10), min(d01, d11));

	// Occluded iff the AABB's nearest depth is strictly farther than the farthest occluder depth.
	const float DEPTH_EPSILON = 1e-6;
	return (max_z + DEPTH_EPSILON) >= z_occ;
}

void write_indirect_command(uint idx, uint count, uint inst_count) {
	uint base = idx * 5u;
	indirect_commands.data[base + 0u] = count;
	indirect_commands.data[base + 1u] = inst_count;
	indirect_commands.data[base + 2u] = 0u;
	indirect_commands.data[base + 3u] = 0u;
	indirect_commands.data[base + 4u] = 0u;
}

void main() {
	uint id = gl_GlobalInvocationID.x;
	if (id >= params.item_count) {
		return;
	}

	HiZCullItem item = cull_items.items[id];
	bool always_visible = (item.flags & CULL_FLAG_ALWAYS_VISIBLE) != 0u;
	bool is_seed_occluder = (item.flags & CULL_FLAG_SEED_OCCLUDER) != 0u;

	if (params.pass_index == 0u) {
		// Pass 1: test against prior-frame Hi-Z pyramid using prior-frame transforms.
		// On first frame or camera cut (history_valid == 0), if occluder seeding is active,
		// draw Tier 4 large occluders in Pass 1 to seed the current-frame Hi-Z pyramid and
		// defer remaining geometry to Pass 2 so occluded geometry is still culled on cut frames.
		bool visible = false;
		if (always_visible) {
			visible = true;
		} else if (params.history_valid == 0u) {
			visible = (params.use_occluder_seeding != 0u) ? is_seed_occluder : true;
		} else {
			for (uint v = 0u; v < params.view_count; v++) {
				// Items offscreen in the prior frame are deferred to Pass 2 so newly turned-in
				// geometry is tested against the current frame's Hi-Z with zero popping.
				if (test_aabb_visible_in_view(item.prev_aabb_min, item.prev_aabb_max, params.prev_view_proj[v], v, true)) {
					visible = true;
					break;
				}
			}
		}

		visibility.data[id] = visible ? 1u : 0u;
		write_indirect_command(id, item.vertex_or_index_count, visible ? item.instance_count : 0u);
	} else {
		// Pass 2: retest only instances culled/deferred in Pass 1 against the current-frame Hi-Z pyramid.
		if ((params.history_valid == 0u && params.use_occluder_seeding == 0u) || visibility.data[id] != 0u) {
			write_indirect_command(id, item.vertex_or_index_count, 0u);
			return;
		}

		bool visible = always_visible;
		if (!visible) {
			for (uint v = 0u; v < params.view_count; v++) {
				if (test_aabb_visible_in_view(item.aabb_min, item.aabb_max, params.view_proj[v], v, false)) {
					visible = true;
					break;
				}
			}
		}

		write_indirect_command(id, item.vertex_or_index_count, visible ? item.instance_count : 0u);
	}
}
