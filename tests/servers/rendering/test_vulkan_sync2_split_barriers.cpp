/**************************************************************************/
/*  test_vulkan_sync2_split_barriers.cpp                                  */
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

TEST_FORCE_LINK(test_vulkan_sync2_split_barriers)

#include "modules/modules_enabled.gen.h"

#if defined(RD_ENABLED)

#include "core/os/os.h"
#include "core/templates/local_vector.h"
#include "servers/rendering/rendering_device.h"
#include "servers/rendering/rendering_device_driver.h"
#include "servers/rendering/rendering_device_graph.h"

#if defined(VULKAN_ENABLED)
#ifdef VK_USE_PLATFORM_XLIB_KHR
#define Window X11Window
#endif
#include "drivers/vulkan/rendering_context_driver_vulkan.h"
#include "drivers/vulkan/rendering_device_driver_vulkan.h"
#ifdef VK_USE_PLATFORM_XLIB_KHR
#undef Window
#endif
#endif

namespace TestVulkanSync2SplitBarriers {

TEST_CASE("[RenderingDeviceDriver] Barrier structs and BarrierPhase defaults") {
	RDD::MemoryAccessBarrier mb;
	CHECK(mb.src_stages.is_empty());
	CHECK(mb.dst_stages.is_empty());
	CHECK(mb.src_access.is_empty());
	CHECK(mb.dst_access.is_empty());

	RDD::BufferBarrier bb;
	CHECK(bb.src_stages.is_empty());
	CHECK(bb.dst_stages.is_empty());
	CHECK(bb.offset == 0);
	CHECK(bb.size == 0);

	RDD::TextureBarrier tb;
	CHECK(tb.src_stages.is_empty());
	CHECK(tb.dst_stages.is_empty());
	CHECK(tb.prev_layout == RDD::TEXTURE_LAYOUT_UNDEFINED);
	CHECK(tb.next_layout == RDD::TEXTURE_LAYOUT_UNDEFINED);

	RDD::AccelerationStructureBarrier asb;
	CHECK(asb.src_stages.is_empty());
	CHECK(asb.dst_stages.is_empty());
	CHECK(asb.src_access.is_empty());
	CHECK(asb.dst_access.is_empty());

	CHECK(RDD::BARRIER_PHASE_FULL != RDD::BARRIER_PHASE_BEGIN_ONLY);
	CHECK(RDD::BARRIER_PHASE_BEGIN_ONLY != RDD::BARRIER_PHASE_END_ONLY);
	CHECK(RDD::BARRIER_PHASE_FULL != RDD::BARRIER_PHASE_END_ONLY);
}

#if defined(VULKAN_ENABLED)

static bool run_multi_pass_overlap_scene(bool p_disable_sync2, Vector<uint8_t> &r_output_pixels, bool &r_split_barriers_supported) {
	const String prev_env = OS::get_singleton()->get_environment("GODOT_VULKAN_DISABLE_SYNC2");
	OS::get_singleton()->set_environment("GODOT_VULKAN_DISABLE_SYNC2", p_disable_sync2 ? "1" : "0");

	RenderingContextDriverVulkan *rcd = memnew(RenderingContextDriverVulkan);
	if (rcd->initialize() != OK || rcd->device_get_count() == 0) {
		memdelete(rcd);
		OS::get_singleton()->set_environment("GODOT_VULKAN_DISABLE_SYNC2", prev_env);
		return false;
	}

	RenderingDevice *rd = memnew(RenderingDevice);
	if (rd->initialize(rcd) != OK) {
		memdelete(rd);
		memdelete(rcd);
		OS::get_singleton()->set_environment("GODOT_VULKAN_DISABLE_SYNC2", prev_env);
		return false;
	}

	RenderingDeviceDriver *driver = rd->get_device_driver();
	r_split_barriers_supported = driver != nullptr && driver->api_trait_get(RDD::API_TRAIT_SPLIT_BARRIERS_SUPPORTED) != 0;

	RD::TextureFormat fmt;
	fmt.width = 16;
	fmt.height = 16;
	fmt.format = RD::DATA_FORMAT_R8G8B8A8_UNORM;
	fmt.usage_bits = RD::TEXTURE_USAGE_CAN_COPY_FROM_BIT | RD::TEXTURE_USAGE_CAN_COPY_TO_BIT | RD::TEXTURE_USAGE_CAN_UPDATE_BIT | RD::TEXTURE_USAGE_SAMPLING_BIT;

	RID tex_producer = rd->texture_create(fmt, RD::TextureView());
	RID tex_unrelated = rd->texture_create(fmt, RD::TextureView());
	RID tex_consumer = rd->texture_create(fmt, RD::TextureView());
	REQUIRE(tex_producer.is_valid());
	REQUIRE(tex_unrelated.is_valid());
	REQUIRE(tex_consumer.is_valid());

	// Run 5 frames to verify pooled VkEvent recycling across frame lifecycles.
	for (int frame_idx = 0; frame_idx < 5; frame_idx++) {
		const Color producer_color(0.25f * float(frame_idx + 1) / 5.0f, 0.5f, 0.75f, 1.0f);
		const Color unrelated_color(1.0f, 0.0f, 0.0f, 1.0f);

		// Producer Pass A writes tex_producer (COPY_DST_OPTIMAL).
		rd->texture_clear(tex_producer, producer_color, 0, 1, 0, 1);

		// Unrelated Pass B writes tex_unrelated (overlaps split barrier window for tex_producer).
		rd->texture_clear(tex_unrelated, unrelated_color, 0, 1, 0, 1);

		// Consumer Pass C copies tex_producer (COPY_SRC_OPTIMAL) -> tex_consumer (COPY_DST_OPTIMAL).
		rd->texture_copy(tex_producer, tex_consumer, Vector3(0, 0, 0), Vector3(0, 0, 0), Vector3(16, 16, 1), 0, 0, 0, 0);

		rd->submit();
		rd->sync();
	}

	r_output_pixels = rd->texture_get_data(tex_consumer, 0);

	rd->free_rid(tex_consumer);
	rd->free_rid(tex_unrelated);
	rd->free_rid(tex_producer);
	memdelete(rd);
	memdelete(rcd);
	OS::get_singleton()->set_environment("GODOT_VULKAN_DISABLE_SYNC2", prev_env);
	return true;
}

TEST_CASE("[Vulkan][Sync2] Multi-pass split barriers and forced legacy fallback parity") {
	Vector<uint8_t> sync2_pixels;
	bool sync2_split_supported = false;
	if (!run_multi_pass_overlap_scene(false, sync2_pixels, sync2_split_supported)) {
		MESSAGE("Skipping Vulkan GPU test: no Vulkan device available.");
		return;
	}

	Vector<uint8_t> legacy_pixels;
	bool legacy_split_supported = true;
	REQUIRE(run_multi_pass_overlap_scene(true, legacy_pixels, legacy_split_supported));

	CHECK_FALSE(legacy_split_supported);
	CHECK(sync2_pixels.size() == 16 * 16 * 4);
	CHECK(sync2_pixels.size() == legacy_pixels.size());

	// Verify exact bit-identical output between Sync2 split-barrier path and legacy fallback path.
	bool all_match = true;
	for (int i = 0; i < sync2_pixels.size(); i++) {
		if (sync2_pixels[i] != legacy_pixels[i]) {
			all_match = false;
			break;
		}
	}
	CHECK(all_match);

	// Verify the final frame's producer_color (0.25, 0.5, 0.75, 1.0) was faithfully written and copied.
	CHECK(Math::abs(int(sync2_pixels[0]) - 64) <= 1);
	CHECK(Math::abs(int(sync2_pixels[1]) - 128) <= 1);
	CHECK(Math::abs(int(sync2_pixels[2]) - 191) <= 1);
	CHECK(sync2_pixels[3] == 255);
}

TEST_CASE("[Vulkan][Sync2] Direct command_pipeline_barrier FULL and BEGIN_ONLY/END_ONLY event pooling") {
	const String prev_env = OS::get_singleton()->get_environment("GODOT_VULKAN_DISABLE_SYNC2");
	OS::get_singleton()->set_environment("GODOT_VULKAN_DISABLE_SYNC2", "0");

	RenderingContextDriverVulkan *rcd = memnew(RenderingContextDriverVulkan);
	if (rcd->initialize() != OK || rcd->device_get_count() == 0) {
		memdelete(rcd);
		OS::get_singleton()->set_environment("GODOT_VULKAN_DISABLE_SYNC2", prev_env);
		MESSAGE("Skipping Vulkan direct barrier test: no Vulkan device available.");
		return;
	}

	RenderingDeviceDriver *rdd = rcd->driver_create();
	REQUIRE(rdd != nullptr);
	REQUIRE(rdd->initialize(0, 2) == OK);

	const bool split_supported = rdd->api_trait_get(RDD::API_TRAIT_SPLIT_BARRIERS_SUPPORTED) != 0;
	RDD::CommandQueueFamilyID qfam = rdd->command_queue_family_get(RDD::COMMAND_QUEUE_FAMILY_GRAPHICS_BIT);
	REQUIRE(bool(qfam));
	RDD::CommandQueueID queue = rdd->command_queue_create(qfam, true);
	RDD::CommandPoolID pool = rdd->command_pool_create(qfam, RDD::COMMAND_BUFFER_TYPE_PRIMARY);
	RDD::CommandBufferID cmd = rdd->command_buffer_create(pool);
	RDD::FenceID fence = rdd->fence_create();

	RDD::BufferID buf = rdd->buffer_create(256, RDD::BUFFER_USAGE_TRANSFER_TO_BIT | RDD::BUFFER_USAGE_TRANSFER_FROM_BIT | RDD::BUFFER_USAGE_STORAGE_BIT, RDD::MEMORY_ALLOCATION_TYPE_GPU, 0);
	REQUIRE(bool(buf));

	// Execute 3 submissions reusing the same command buffer and pooled VkEvents.
	for (int iter = 0; iter < 3; iter++) {
		REQUIRE(rdd->command_pool_reset(pool));
		REQUIRE(rdd->command_buffer_begin(cmd));

		rdd->command_clear_buffer(cmd, buf, 0, 256);

		RDD::BufferBarrier bb;
		bb.buffer = buf;
		bb.src_stages = RDD::PIPELINE_STAGE_COPY_BIT;
		bb.dst_stages = RDD::PIPELINE_STAGE_COMPUTE_SHADER_BIT;
		bb.src_access = RDD::BARRIER_ACCESS_COPY_WRITE_BIT;
		bb.dst_access = RDD::BARRIER_ACCESS_SHADER_READ_BIT;
		bb.offset = 0;
		bb.size = 256;

		// Split barrier BEGIN_ONLY -> END_ONLY with token 1.
		rdd->command_pipeline_barrier(cmd, RDD::PIPELINE_STAGE_COPY_BIT, RDD::PIPELINE_STAGE_COMPUTE_SHADER_BIT, {}, bb, {}, {}, RDD::BARRIER_PHASE_BEGIN_ONLY, 1);
		rdd->command_pipeline_barrier(cmd, RDD::PIPELINE_STAGE_COPY_BIT, RDD::PIPELINE_STAGE_COMPUTE_SHADER_BIT, {}, bb, {}, {}, RDD::BARRIER_PHASE_END_ONLY, 1);

		// FULL barrier with per-barrier stage masks.
		RDD::MemoryAccessBarrier mb;
		mb.src_stages = RDD::PIPELINE_STAGE_COMPUTE_SHADER_BIT;
		mb.dst_stages = RDD::PIPELINE_STAGE_COPY_BIT;
		mb.src_access = RDD::BARRIER_ACCESS_SHADER_READ_BIT;
		mb.dst_access = RDD::BARRIER_ACCESS_COPY_WRITE_BIT;
		rdd->command_pipeline_barrier(cmd, {}, {}, mb, {}, {}, {}, RDD::BARRIER_PHASE_FULL, 0);

		rdd->command_buffer_end(cmd);

		REQUIRE(rdd->command_queue_execute_and_present(queue, {}, cmd, {}, fence, {}) == OK);
		REQUIRE(rdd->fence_wait(fence) == OK);
	}

	// Verify Sync2 was active on Vulkan 1.3+ / VK_KHR_synchronization2 capable drivers.
	CHECK(split_supported);

	rdd->buffer_free(buf);
	rdd->fence_free(fence);
	rdd->command_pool_free(pool);
	rdd->command_queue_free(queue);
	rcd->driver_free(rdd);
	memdelete(rcd);
	OS::get_singleton()->set_environment("GODOT_VULKAN_DISABLE_SYNC2", prev_env);
}

static RDD::RenderPassID dummy_render_pass_create(RDD *p_driver, VectorView<RDD::AttachmentLoadOp> p_load_ops, VectorView<RDD::AttachmentStoreOp> p_store_ops, void *p_user_data) {
	return RDD::RenderPassID();
}

static bool run_graph_split_barrier_test(bool p_disable_sync2, bool p_include_unrelated_pass, uint32_t &r_split_barrier_count, bool &r_split_supported) {
	const String prev_env = OS::get_singleton()->get_environment("GODOT_VULKAN_DISABLE_SYNC2");
	OS::get_singleton()->set_environment("GODOT_VULKAN_DISABLE_SYNC2", p_disable_sync2 ? "1" : "0");

	RenderingContextDriverVulkan *rcd = memnew(RenderingContextDriverVulkan);
	if (rcd->initialize() != OK || rcd->device_get_count() == 0) {
		memdelete(rcd);
		OS::get_singleton()->set_environment("GODOT_VULKAN_DISABLE_SYNC2", prev_env);
		return false;
	}

	RenderingDeviceDriver *rdd = rcd->driver_create();
	REQUIRE(rdd != nullptr);
	REQUIRE(rdd->initialize(0, 2) == OK);
	r_split_supported = rdd->api_trait_get(RDD::API_TRAIT_SPLIT_BARRIERS_SUPPORTED) != 0;

	RDD::CommandQueueFamilyID qfam = rdd->command_queue_family_get(RDD::COMMAND_QUEUE_FAMILY_GRAPHICS_BIT);
	REQUIRE(bool(qfam));
	RDD::CommandQueueID queue = rdd->command_queue_create(qfam, true);
	RDD::CommandPoolID pool = rdd->command_pool_create(qfam, RDD::COMMAND_BUFFER_TYPE_PRIMARY);
	RDD::CommandBufferID cmd = rdd->command_buffer_create(pool);
	RDD::FenceID fence = rdd->fence_create();

	RDD::TextureFormat fmt;
	fmt.width = 16;
	fmt.height = 16;
	fmt.format = RDD::DATA_FORMAT_R8G8B8A8_UNORM;
	fmt.usage_bits = RDD::TEXTURE_USAGE_CAN_COPY_FROM_BIT | RDD::TEXTURE_USAGE_CAN_COPY_TO_BIT | RDD::TEXTURE_USAGE_SAMPLING_BIT;
	RDD::TextureView view;
	view.format = fmt.format;

	RDD::TextureID tex_producer = rdd->texture_create(fmt, view);
	RDD::TextureID tex_unrelated = rdd->texture_create(fmt, view);
	RDD::TextureID tex_consumer = rdd->texture_create(fmt, view);
	REQUIRE(bool(tex_producer));
	REQUIRE(bool(tex_unrelated));
	REQUIRE(bool(tex_consumer));

	RenderingDeviceGraph graph;
	graph.initialize(rdd, &dummy_render_pass_create, 1, qfam, 0);

	RDD::TextureSubresourceRange color_range;
	color_range.aspect = RDD::TEXTURE_ASPECT_COLOR_BIT;
	color_range.base_mipmap = 0;
	color_range.mipmap_count = 1;
	color_range.base_layer = 0;
	color_range.layer_count = 1;

	RenderingDeviceGraph::ResourceTracker *tr_producer = RenderingDeviceGraph::resource_tracker_create();
	RenderingDeviceGraph::ResourceTracker *tr_unrelated = RenderingDeviceGraph::resource_tracker_create();
	RenderingDeviceGraph::ResourceTracker *tr_consumer = RenderingDeviceGraph::resource_tracker_create();
	tr_producer->texture_driver_id = tex_producer;
	tr_producer->texture_subresources = color_range;
	tr_producer->texture_size = Size2i(16, 16);
	tr_unrelated->texture_driver_id = tex_unrelated;
	tr_unrelated->texture_subresources = color_range;
	tr_unrelated->texture_size = Size2i(16, 16);
	tr_consumer->texture_driver_id = tex_consumer;
	tr_consumer->texture_subresources = color_range;
	tr_consumer->texture_size = Size2i(16, 16);

	REQUIRE(rdd->command_pool_reset(pool));
	REQUIRE(rdd->command_buffer_begin(cmd));
	graph.begin();

	// Pass A: Clear tex_producer (level 0).
	graph.add_texture_clear_color(tex_producer, tr_producer, Color(0.25f, 0.5f, 0.75f, 1.0f), color_range);
	if (p_include_unrelated_pass) {
		// Pass B: Unrelated clear on tex_unrelated (level 0, executes after Pass A and before Pass C).
		graph.add_texture_clear_color(tex_unrelated, tr_unrelated, Color(1.0f, 0.0f, 0.0f, 1.0f), color_range);
	}
	// Pass C: Copy tex_producer -> tex_consumer (level 1, depends on Pass A).
	RDD::TextureCopyRegion region;
	region.src_subresources.aspect = RDD::TEXTURE_ASPECT_COLOR_BIT;
	region.src_subresources.layer_count = 1;
	region.dst_subresources.aspect = RDD::TEXTURE_ASPECT_COLOR_BIT;
	region.dst_subresources.layer_count = 1;
	region.size = Vector3i(16, 16, 1);
	graph.add_texture_copy(tex_producer, tr_producer, tex_consumer, tr_consumer, region);

	RenderingDeviceGraph::CommandBufferPool cmd_pool;
	graph.end(true, false, cmd, cmd_pool);
	r_split_barrier_count = graph.get_last_scheduled_split_barrier_count();

	rdd->command_buffer_end(cmd);
	REQUIRE(rdd->command_queue_execute_and_present(queue, {}, cmd, {}, fence, {}) == OK);
	REQUIRE(rdd->fence_wait(fence) == OK);

	RenderingDeviceGraph::resource_tracker_free(tr_consumer);
	RenderingDeviceGraph::resource_tracker_free(tr_unrelated);
	RenderingDeviceGraph::resource_tracker_free(tr_producer);
	rdd->texture_free(tex_consumer);
	rdd->texture_free(tex_unrelated);
	rdd->texture_free(tex_producer);
	rdd->fence_free(fence);
	rdd->command_pool_free(pool);
	rdd->command_queue_free(queue);
	rcd->driver_free(rdd);
	memdelete(rcd);
	OS::get_singleton()->set_environment("GODOT_VULKAN_DISABLE_SYNC2", prev_env);
	return true;
}

TEST_CASE("[Vulkan][Sync2] RenderingDeviceGraph schedules split barriers only across unrelated passes when Sync2 is enabled") {
	uint32_t split_count_overlap = 0;
	bool sync2_supported = false;
	if (!run_graph_split_barrier_test(false, true, split_count_overlap, sync2_supported)) {
		MESSAGE("Skipping RenderingDeviceGraph split-barrier test: no Vulkan device available.");
		return;
	}

	// With Sync2 enabled and an unrelated pass between producer and consumer, at least one split barrier must be scheduled.
	REQUIRE(sync2_supported);
	CHECK(split_count_overlap >= 1);

	// Adjacent producer -> consumer (no intervening unrelated pass) must NOT be split.
	uint32_t split_count_adjacent = 99;
	bool adjacent_supported = false;
	REQUIRE(run_graph_split_barrier_test(false, false, split_count_adjacent, adjacent_supported));
	CHECK(adjacent_supported);
	CHECK(split_count_adjacent == 0);

	// With Sync2 disabled (legacy fallback), split barriers must NOT be scheduled even with an intervening pass.
	uint32_t split_count_legacy = 99;
	bool legacy_supported = true;
	REQUIRE(run_graph_split_barrier_test(true, true, split_count_legacy, legacy_supported));
	CHECK_FALSE(legacy_supported);
	CHECK(split_count_legacy == 0);
}

#endif // VULKAN_ENABLED

} // namespace TestVulkanSync2SplitBarriers

#endif // RD_ENABLED
