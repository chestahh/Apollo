/*
VULKAN_FRAMES.C

Each submission sets its slot's event. Checking it after the fence
distinguishes a recorded command from a submission with no work.
*/

/* ---------- headers */

#include "vulkan_target.h"

/* ---------- structures */

struct vulkan_frame
{
	struct vulkan_target target;
	VkCommandPool pool;
	VkCommandBuffer commands;
	VkFence fence;
	VkEvent event;
	uint32_t resizes;
	int pending;
};

/* ---------- private variables */

static PFN_vkCreateCommandPool create_pool;
static PFN_vkAllocateCommandBuffers allocate_commands;
static PFN_vkCreateFence create_fence;
static PFN_vkCreateEvent create_event;
static PFN_vkBeginCommandBuffer begin_commands;
static PFN_vkCmdSetEvent2 set_event;
static PFN_vkEndCommandBuffer end_commands;
static PFN_vkQueueSubmit2 submit;
static PFN_vkWaitForFences wait_fences;
static PFN_vkGetEventStatus event_status;
static PFN_vkResetCommandPool reset_pool;
static PFN_vkResetEvent reset_event;
static PFN_vkResetFences reset_fences;
static PFN_vkDeviceWaitIdle wait_idle;
static PFN_vkDestroyEvent destroy_event;
static PFN_vkDestroyFence destroy_fence;
static PFN_vkDestroyCommandPool destroy_pool;

/* ---------- private code */

static int create_frame(
	struct vulkan_probe *probe,
	struct vulkan_frame *frame)
{
	VkCommandPoolCreateInfo pool = {0};
	VkCommandBufferAllocateInfo commands = {0};
	VkFenceCreateInfo fence = {0};
	VkEventCreateInfo event = {0};
	VkCommandPool command_pool;
	VkFence completion;
	VkEvent marker;

	pool.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
	pool.queueFamilyIndex = probe->family;
	if (!vulkan_success("vkCreateCommandPool", create_pool(probe->device, &pool, NULL, &command_pool)))
		return 0;
	frame->pool = command_pool;
	commands.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
	commands.commandPool = frame->pool;
	commands.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
	commands.commandBufferCount = 1;
	fence.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
	event.sType = VK_STRUCTURE_TYPE_EVENT_CREATE_INFO;
	if (!vulkan_success("vkAllocateCommandBuffers",
		allocate_commands(probe->device, &commands, &frame->commands)))
		return 0;
	if (!vulkan_success("vkCreateFence", create_fence(probe->device, &fence, NULL, &completion)))
		return 0;
	frame->fence = completion;
	if (!vulkan_success("vkCreateEvent", create_event(probe->device, &event, NULL, &marker)))
		return 0;
	frame->event = marker;
	return probe->mode == probe_queue || vulkan_create_target(probe, &frame->target);
}

static int finish_frame(
	struct vulkan_probe *probe,
	struct vulkan_frame *frame)
{
	VkResult result;

	if (!vulkan_success("vkWaitForFences", wait_fences(probe->device, 1, &frame->fence, VK_TRUE, UINT64_MAX)))
		return 0;
	frame->pending = 0;
	result = event_status(probe->device, frame->event);
	if (result != VK_EVENT_SET)
	{
		fprintf(stderr, "Expected a set event after fence completion (VkResult %d)\n", result);
		return 0;
	}
	return probe->mode == probe_queue || vulkan_check_target(probe, &frame->target);
}

static VkExtent2D test_extent(
	uint32_t serial)
{
	static const VkExtent2D extents[] = {
		{TARGET_WIDTH, TARGET_HEIGHT}, {127, 73}, {1, 1}, {8, 8}, {MAX_TARGET_WIDTH, MAX_TARGET_HEIGHT}
	};

	return extents[(serial / FRAME_COUNT) % (sizeof(extents) / sizeof(extents[0]))];
}

static int submit_frame(
	struct vulkan_probe *probe,
	struct vulkan_frame *frame,
	uint32_t serial)
{
	VkCommandBufferBeginInfo begin = {0};
	VkDependencyInfo dependency = {0};
	VkCommandBufferSubmitInfo commands = {0};
	VkSubmitInfo2 info = {0};
	int reuse = frame->pending;

	if (reuse && (!finish_frame(probe, frame) ||
		!vulkan_success("vkResetCommandPool", reset_pool(probe->device, frame->pool, 0)) ||
		!vulkan_success("vkResetEvent", reset_event(probe->device, frame->event))))
		return 0;

	/* (other slots may still be using their previous attachments) */
	if (probe->resize)
	{
		VkExtent2D extent = test_extent(serial);
		VkExtent2D previous = frame->target.extent;

		if (!vulkan_resize_target(probe, &frame->target, extent))
			return 0;
		if (frame->target.extent.width != extent.width || frame->target.extent.height != extent.height)
		{
			fprintf(stderr, "Frame %u did not switch to %ux%u\n", serial, extent.width, extent.height);
			return 0;
		}
		if (previous.width != extent.width || previous.height != extent.height)
			frame->resizes++;
	}

	begin.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
	begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
	if (!vulkan_success("vkBeginCommandBuffer", begin_commands(frame->commands, &begin)))
		return 0;
	if (probe->mode != probe_queue)
	{
		frame->target.serial = serial;
		if (!vulkan_record_target(probe, &frame->target, frame->commands))
			return 0;
	}
	dependency.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO;
	set_event(frame->commands, frame->event, &dependency);
	if (!vulkan_success("vkEndCommandBuffer", end_commands(frame->commands)))
		return 0;

	commands.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO;
	commands.commandBuffer = frame->commands;
	info.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO_2;
	info.commandBufferInfoCount = 1;
	info.pCommandBufferInfos = &commands;
	if (reuse && !vulkan_success("vkResetFences", reset_fences(probe->device, 1, &frame->fence)))
		return 0;
	if (!vulkan_success("vkQueueSubmit2", submit(probe->queue, 1, &info, frame->fence)))
		return 0;
	frame->pending = 1;
	return 1;
}

/* ---------- public code */

int vulkan_submit_frames(
	struct vulkan_probe *probe,
	uint32_t count)
{
	VkDevice device = probe->device;
	struct vulkan_frame frames[FRAME_COUNT] = {0};
	struct vulkan_frame *frame;
	uint32_t i, resizes = 0;
	int draw = probe->mode != probe_queue && probe->mode != probe_clear;
	int success = 0;

	if (probe->mode == probe_nv2a && (!probe->program_count || probe->program_count > MAX_DRAW_PROGRAMS))
	{
		fprintf(stderr, "Invalid NV2A program count %u\n", probe->program_count);
		return 0;
	}
	LOAD_DEVICE(create_pool, vkCreateCommandPool);
	LOAD_DEVICE(allocate_commands, vkAllocateCommandBuffers);
	LOAD_DEVICE(create_fence, vkCreateFence);
	LOAD_DEVICE(create_event, vkCreateEvent);
	LOAD_DEVICE(begin_commands, vkBeginCommandBuffer);
	LOAD_DEVICE(set_event, vkCmdSetEvent2);
	LOAD_DEVICE(end_commands, vkEndCommandBuffer);
	LOAD_DEVICE(submit, vkQueueSubmit2);
	LOAD_DEVICE(wait_fences, vkWaitForFences);
	LOAD_DEVICE(event_status, vkGetEventStatus);
	LOAD_DEVICE(reset_pool, vkResetCommandPool);
	LOAD_DEVICE(reset_event, vkResetEvent);
	LOAD_DEVICE(reset_fences, vkResetFences);
	LOAD_DEVICE(wait_idle, vkDeviceWaitIdle);
	LOAD_DEVICE(destroy_event, vkDestroyEvent);
	LOAD_DEVICE(destroy_fence, vkDestroyFence);
	LOAD_DEVICE(destroy_pool, vkDestroyCommandPool);

	if (probe->mode != probe_queue && (!vulkan_load_resources(probe) || !vulkan_load_rendering(probe)))
		return 0;

	if (draw && !vulkan_create_triangle(probe))
		return 0;
	for (i = 0; i < FRAME_COUNT; i++)
		if (!create_frame(probe, &frames[i]))
			goto done;
	for (i = 0; i < count; i++)
		if (!submit_frame(probe, &frames[i % FRAME_COUNT], i))
			goto done;
	for (i = 0; i < FRAME_COUNT; i++)
	{
		if (frames[i].pending && !finish_frame(probe, &frames[i]))
			goto done;
		resizes += frames[i].resizes;
	}
	if (probe->resize)
		printf("verified %u slot resizes\n", resizes);
	if (probe->mode == probe_nv2a)
		printf("verified %u NV2A frames, pipeline misses=%u hits=%u\n", count, probe->misses, probe->hits);
	else if (probe->draws)
		printf("read back %u draws, uploads %u states %u geometries %u textures\n",
			count, probe->draws->states, probe->draws->geometries, probe->draws->textures);
	else if (probe->mode == probe_depth)
		printf("verified %u %s depth/stencil frames at %ux, every RGBA pixel matched\n",
			count, probe->reversed ? "reversed" : "forward", probe->samples);
	else if (probe->mode != probe_queue)
		printf("verified %u %s frames at %ux%u, every RGBA pixel matched\n",
			count, probe->mode == probe_reference ? "reference" : probe->mode == probe_soft ? "soft" :
				probe->mode == probe_triangle ? "triangle" : "clear", TARGET_WIDTH, TARGET_HEIGHT);
	printf("verified %u submissions across %u slots\n", count, FRAME_COUNT);
	success = 1;

done:
	/* (after a failed submit the reset fence may never signal) */
	if (!success)
		vulkan_success("vkDeviceWaitIdle", wait_idle(device));
	for (i = 0; i < FRAME_COUNT; i++)
	{
		frame = &frames[i];
		destroy_pool(device, frame->pool, NULL);
		destroy_event(device, frame->event, NULL);
		destroy_fence(device, frame->fence, NULL);
		if (probe->mode != probe_queue)
			vulkan_destroy_target(device, &frame->target);
	}
	if (draw)
		vulkan_destroy_triangle(probe);
	return success;
}
