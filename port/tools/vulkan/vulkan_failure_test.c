/*
VULKAN_FAILURE_TEST.C

Limit live allocations and inject submission errors. All successful
operations reach the driver so validation can check object lifetimes.
*/

/* ---------- headers */

#include "vulkan_target.h"
#include "draw_formats.h"

#include <stdio.h>
#include <string.h>

/* ---------- private variables */

static PFN_vkGetDeviceProcAddr get_proc;
static PFN_vkQueueSubmit2 submit;
static PFN_vkCreateEvent create_event;
static PFN_vkAllocateMemory allocate_memory;
static PFN_vkFreeMemory free_memory;
static PFN_vkCreateGraphicsPipelines create_pipelines;
static uint32_t pipelines;
static int fail_second_pipeline;
static uint32_t creations, allocations, submissions, live, limit;
static VkResult submit_error;

/* ---------- private code */

static VkResult VKAPI_CALL fail_second_event(
	VkDevice device,
	const VkEventCreateInfo *info,
	const VkAllocationCallbacks *allocator,
	VkEvent *event)
{
	if (++creations == 2)
		return VK_ERROR_OUT_OF_HOST_MEMORY;
	return create_event(device, info, allocator, event);
}

static VkResult VKAPI_CALL limited_allocate(
	VkDevice device,
	const VkMemoryAllocateInfo *info,
	const VkAllocationCallbacks *allocator,
	VkDeviceMemory *memory)
{
	VkResult result;

	allocations++;
	if (live >= limit)
		return VK_ERROR_OUT_OF_DEVICE_MEMORY;
	result = allocate_memory(device, info, allocator, memory);
	if (result == VK_SUCCESS)
		live++;
	return result;
}

static void VKAPI_CALL count_free(
	VkDevice device,
	VkDeviceMemory memory,
	const VkAllocationCallbacks *allocator)
{
	if (memory)
		live--;
	free_memory(device, memory, allocator);
}

static VkResult VKAPI_CALL fail_first_reuse(
	VkQueue queue,
	uint32_t count,
	const VkSubmitInfo2 *info,
	VkFence fence)
{
	if (++submissions == FRAME_COUNT + 1 && submit_error != VK_SUCCESS)
		return submit_error;
	return submit(queue, count, info, fence);
}

static VkResult VKAPI_CALL count_pipelines(
	VkDevice device,
	VkPipelineCache cache,
	uint32_t count,
	const VkGraphicsPipelineCreateInfo *info,
	const VkAllocationCallbacks *allocator,
	VkPipeline *handles)
{
	pipelines += count;
	if (fail_second_pipeline && pipelines == 2)
	{
		memset(handles, 0, count * sizeof(*handles));
		return VK_ERROR_OUT_OF_DEVICE_MEMORY;
	}
	return create_pipelines(device, cache, count, info, allocator, handles);
}

static PFN_vkVoidFunction VKAPI_CALL test_proc(
	VkDevice device,
	const char *name)
{
	if (!strcmp(name, "vkCreateEvent"))
		return (PFN_vkVoidFunction)fail_second_event;
	if (!strcmp(name, "vkAllocateMemory"))
		return (PFN_vkVoidFunction)limited_allocate;
	if (!strcmp(name, "vkFreeMemory"))
		return (PFN_vkVoidFunction)count_free;
	if (!strcmp(name, "vkQueueSubmit2"))
		return (PFN_vkVoidFunction)fail_first_reuse;
	if (!strcmp(name, "vkCreateGraphicsPipelines"))
		return (PFN_vkVoidFunction)count_pipelines;
	return get_proc(device, name);
}

static int check_resize(
	struct vulkan_probe *probe)
{
	struct vulkan_target target = {0};
	VkExtent2D empty = {0, 1}, excessive = {UINT32_MAX, UINT32_MAX}, next = {127, 73};
	VkImage colour, depth;
	void *mapped;
	int success = 0;

	limit = 5;
	if (!vulkan_create_target(probe, &target))
		goto done;
	colour = target.colour.image;
	depth = target.depth.image;
	mapped = target.readback.mapped;
	allocations = 0;
	if (vulkan_resize_target(probe, &target, empty) ||
		vulkan_resize_target(probe, &target, excessive) ||
		!vulkan_resize_target(probe, &target, target.extent) || allocations)
		goto done;

	/* (two replacement images fit, but their readback buffer does not) */
	limit = 7;
	if (vulkan_resize_target(probe, &target, next) || live != 5 || allocations != 3 ||
		target.colour.image != colour || target.depth.image != depth ||
		target.readback.mapped != mapped || target.extent.width != TARGET_WIDTH ||
		target.extent.height != TARGET_HEIGHT)
		goto done;
	limit = 8;
	success = vulkan_resize_target(probe, &target, next) && live == 5 &&
		target.extent.width == next.width && target.extent.height == next.height;

done:
	vulkan_destroy_target(probe->device, &target);
	return success && !live;
}

static int check_draw_failures(struct vulkan_probe *probe)
{
	static struct draw_input input;
	struct draw_batch batch = {0};
	int success;

	/* (lose the second pipeline, then the cube image in the second
	   slot. Neither case may leave a descriptor or allocation live.) */
	probe->mode = probe_draws;
	batch.input = &input;
	batch.topologies = (1u << draw_points) | (1u << draw_triangles);
	probe->draws = &batch;
	pipelines = submissions = 0;
	fail_second_pipeline = 1;
	success = !vulkan_submit_frames(probe, 1) && !live && !submissions && pipelines == 2 &&
		!batch.pipeline[draw_points] && !probe->texture_pool && !probe->layout;
	fail_second_pipeline = 0;
	allocations = 0;
	limit = 13;
	success = success && !vulkan_submit_frames(probe, 1) && allocations == 14 &&
		!live && !submissions && !batch.pipeline[draw_triangles] && !probe->sampler && !probe->layout;
	probe->draws = NULL;
	return success;
}

static int check_failures(
	struct vulkan_probe *probe)
{
	uint32_t i;

	get_proc = probe->get_device_proc;
	create_event = (PFN_vkCreateEvent)get_proc(probe->device, "vkCreateEvent");
	submit = (PFN_vkQueueSubmit2)get_proc(probe->device, "vkQueueSubmit2");
	allocate_memory = (PFN_vkAllocateMemory)get_proc(probe->device, "vkAllocateMemory");
	free_memory = (PFN_vkFreeMemory)get_proc(probe->device, "vkFreeMemory");
	create_pipelines = (PFN_vkCreateGraphicsPipelines)get_proc(probe->device, "vkCreateGraphicsPipelines");
	if (!create_event || !submit || !allocate_memory || !free_memory || !create_pipelines)
		return 0;

	creations = allocations = submissions = 0;
	probe->mode = probe_queue;
	probe->get_device_proc = test_proc;
	if (vulkan_submit_frames(probe, FRAME_COUNT) || creations != 2 || submissions)
		return 0;
	probe->mode = probe_triangle;
	limit = 4;
	if (vulkan_submit_frames(probe, FRAME_COUNT) || allocations != 5 || live || submissions)
		return 0;
	limit = 5 * FRAME_COUNT;
	submit_error = VK_ERROR_OUT_OF_DEVICE_MEMORY;
	if (vulkan_submit_frames(probe, FRAME_COUNT + 2) || submissions != FRAME_COUNT + 1 || live)
		return 0;

	probe->mode = probe_nv2a;
	probe->program_count = 0;
	if (vulkan_submit_frames(probe, 1))
		return 0;
	probe->program_count = MAX_DRAW_PROGRAMS + 1;
	if (vulkan_submit_frames(probe, 1))
		return 0;
	if (!nv2a_read_draw("build/vulkan/modulate.bin", &probe->programs[0], NULL) ||
		!nv2a_read_draw("build/vulkan/texture.bin", &probe->programs[1], NULL))
		return 0;
	probe->program_count = 2;
	/* (fail the second texture allocation after a complete descriptor set) */
	allocations = submissions = 0;
	limit = 9;
	if (vulkan_submit_frames(probe, FRAME_COUNT) || allocations != 10 || live || submissions ||
		probe->texture_pool || probe->sampler || probe->layout)
		return 0;
	limit = 6 * FRAME_COUNT;
	/* (the first pipeline is still in flight when the second misses) */
	pipelines = 0;
	fail_second_pipeline = 1;
	if (vulkan_submit_frames(probe, FRAME_COUNT) || submissions != 1 || pipelines != 2 || live ||
		probe->pipeline || probe->misses || probe->texture_pool)
		return 0;
	fail_second_pipeline = 0;
	submissions = 0;
	if (vulkan_submit_frames(probe, FRAME_COUNT + 2) || submissions != FRAME_COUNT + 1 || live ||
		probe->texture_layout || probe->pipeline || probe->misses)
		return 0;
	submit_error = VK_SUCCESS;
	pipelines = 0;
	if (!vulkan_submit_frames(probe, 2 * FRAME_COUNT) || pipelines != 2 || live ||
		!check_draw_failures(probe))
		return 0;

	probe->mode = probe_depth;
	if (!vulkan_load_resources(probe) || !check_resize(probe))
		return 0;
	submissions = 0;
	probe->resize = 1;
	limit = 5 * FRAME_COUNT + 2;
	if (vulkan_submit_frames(probe, FRAME_COUNT + 1) || submissions != FRAME_COUNT || live)
		return 0;
	limit++;
	/* (exercise flush and invalidate even when all host memory is coherent) */
	for (i = 0; i < probe->memory.memoryTypeCount; i++)
		probe->memory.memoryTypes[i].propertyFlags &= ~VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
	if (!vulkan_submit_frames(probe, 6 * FRAME_COUNT) || live)
		return 0;

	/* (after device loss the next batch must start on a fresh device) */
	submissions = 0;
	submit_error = VK_ERROR_DEVICE_LOST;
	return !vulkan_submit_frames(probe, FRAME_COUNT + 2) && submissions == FRAME_COUNT + 1 && !live;
}

/* Exercise a live mapping across repeated submissions of the same header.
   A read-only lock can still be a decal write. */
static int check_locks(void)
{
	static struct draw_input draw, previous;
	static struct draw_upload upload;
	struct vulkan_target target = {0};
	struct draw_batch batch = {0};
	VkBufferCopy copy = {0};
	float *colour;
	uint16_t *index;
	uint32_t *entry;
	uint8_t *texel;

	draw.primitive = D3DPT_TRIANGLELIST;
	draw.format = D3DVSDT_FLOAT4;
	draw.source = draw_indexed;
	draw.texture = 0x0b;
	draw.count = 3;
	draw.indices[1] = 1;
	draw.indices[2] = 2;
	draw.owner = 1;
	draw.address = 4092;
	batch.input = &draw;
	target.upload.mapped = &upload;
	target.mirror.previous = &previous;
	if (nv2a_lock(&draw, draw_vertices, UINT32_MAX, 1, 0) ||
		nv2a_lock(&draw, draw_indices, 1, UINT32_MAX, 0) ||
		nv2a_lock(&draw, draw_texture, sizeof(draw.pixels), 0, 0) ||
		nv2a_lock(&draw, draw_palette, sizeof(draw.palette) - 1, 2, 0))
		return 0;
	if (!vulkan_prepare_draw(&batch, &target, &copy) || copy.size != offsetof(struct draw_upload, pixels) ||
		!vulkan_prepare_draw(&batch, &target, &copy) || copy.size || target.mirror.texture_dirty)
		return 0;
	colour = nv2a_lock(&draw, draw_vertices, offsetof(struct draw_vertex, value[3]), 4, D3DLOCK_READONLY);
	index = nv2a_lock(&draw, draw_indices, 2, 2, 0);
	entry = nv2a_lock(&draw, draw_palette, 255 * 4, 4, 0);
	texel = nv2a_lock(&draw, draw_texture, 0, 0, 0);
	if (!colour || !index || !entry || !texel)
		return 0;
	*colour = 0.75f;
	if (!vulkan_prepare_draw(&batch, &target, &copy) || copy.size != sizeof(upload.geometry) ||
		upload.geometry.vertices[0].value[3][0] != *colour || target.mirror.texture_dirty)
		return 0;
	*index = 3;
	if (!vulkan_prepare_draw(&batch, &target, &copy) || upload.geometry.indices[1] != 3 ||
		target.mirror.range.vertices != 4 || !copy.size)
		return 0;
	*texel = 255;
	*entry = 0xff123456;
	if (!vulkan_prepare_draw(&batch, &target, &copy) || copy.size || upload.pixels[0] != 0xff563412)
		return 0;
	*entry = 0xffabcdef;
	if (!vulkan_prepare_draw(&batch, &target, &copy) || copy.size || upload.pixels[0] != 0xffefcdab)
		return 0;
	draw.state.c[16][0] = 1;
	if (!vulkan_prepare_draw(&batch, &target, &copy) || copy.size != sizeof(upload.state) ||
		copy.srcOffset || target.mirror.texture_dirty || upload.state.c[16][0] != 1)
		return 0;
	draw.owner++;
	if (!vulkan_prepare_draw(&batch, &target, &copy) || !target.mirror.texture_dirty || !copy.size)
		return 0;
	draw.address += 4;
	return vulkan_prepare_draw(&batch, &target, &copy) && target.mirror.texture_dirty &&
		copy.size == sizeof(upload.geometry) && batch.states == 2 && batch.geometries == 5 && batch.textures == 5;
}

static int check_projection(void)
{
	struct draw_state state = {0}, compiled;
	unsigned i;

	if (nv2a_compile_state(&state, &compiled)) return 0;
	/* MOV oT0.w, v0 followed by MOV oT0.xy, v0. The second write
	must not reinstate the default W. Repeat for each coordinate. */
	state.length = 2;
	for (i = 0; i < 4; i++)
	{
		unsigned dest = 0x800 | ((9 + i) << 3);

		state.program[0][0] = state.program[1][0] = 0;
		state.program[0][1] = state.program[1][1] = 1 << 21;
		state.program[0][2] = state.program[1][2] = (2 << 26) | (2 << 11);
		state.program[0][3] = (2 << 28) | 0x1000 | dest;
		state.program[1][3] = (2 << 28) | 0xc000 | dest | 1;
		if (nv2a_compile_state(&state, &compiled) != (15u ^ (1u << i))) return 0;
		state.program[0][3] = (2 << 28) | 0x2000 | dest;
		if (nv2a_compile_state(&state, &state) != 15) return 0;
	}
	return 1;
}

/* ---------- public code */

int main(void)
{
	int i, success;

	if (!check_projection())
	{
		fprintf(stderr, "Incorrect vertex texture projection mask\n");
		return 1;
	}
	if (!check_locks())
	{
		fprintf(stderr, "Resource lock or mirror check failed\n");
		return 1;
	}
	for (i = 0; i < 2; i++)
	{
		struct vulkan_probe probe = {0};

		probe.mode = probe_nv2a;
		probe.samples = VK_SAMPLE_COUNT_1_BIT;
		success = vulkan_open(&probe, 1, AUTOMATIC_DEVICE, 0) && check_failures(&probe);
		vulkan_close(&probe);
		if (!success || probe.errors)
			return 1;
	}
	printf("verified allocation limits, resize rollback, submission failures and simulated device loss\n");
	return 0;
}
