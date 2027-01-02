/*
VULKAN.C

Desktop Vulkan 1.3. Keep native driver structures out of the game's
32-bit Xbox ABI. SDL owns the window and loads the Vulkan library.
*/

/* ---------- headers */

#define VK_NO_PROTOTYPES
#include <stdlib.h>
#include <setjmp.h>
#include <stddef.h>
#include <string.h>
#ifdef _WIN32
#include <windows.h>
#endif
#include <vulkan/vulkan_core.h>
#include <SDL3/SDL.h>
#include <SDL3/SDL_vulkan.h>
#include "vulkan_game.h"
#include "../include/modern_shadows.h"
#include "../game/map_loading.h"

void platform_log(const char *format, ...) __attribute__((format(printf, 1, 2)));

/* ---------- constants */

#define MAX_FRAMES 8
#define RECORD_BATCH 256
#define SET_CACHE_SIZE 1024
#define GEOMETRY_SLOTS 1024
#define GEOMETRY_PROBES 8
#define GEOMETRY_BYTES (5 * 1024 * 1024)
#define GEOMETRY_PAGE 4096
#define MAX_IMAGES 16384
#define VISIBILITY_QUERIES 4096
#define SHADOW_MARKERS (MODERN_SHADOW_LIGHTS * 6 * 3)
#define DECODED_TEXTURE_BYTES (32 * 1024 * 1024)
#define SET_COUNT 2048
#define STREAM_SIZE (8 * 1024 * 1024)
#define COLOUR VK_FORMAT_R8G8B8A8_UNORM
#define HDR_COLOUR VK_FORMAT_R16G16B16A16_SFLOAT
#define DEEP_COLOUR VK_FORMAT_R16G16B16A16_UNORM

static const VkFormat screen_formats[] = {
	COLOUR, HDR_COLOUR, DEEP_COLOUR, VK_FORMAT_R8G8_UNORM, VK_FORMAT_B8G8R8A8_UNORM,
	VK_FORMAT_A2B10G10R10_UNORM_PACK32, VK_FORMAT_A2R10G10B10_UNORM_PACK32, VK_FORMAT_R32_SFLOAT,
	VK_FORMAT_R8_UNORM
};

static unsigned screen_index(VkFormat format)
{
	unsigned i;

	for (i = 1; i < SDL_arraysize(screen_formats); i++)
		if (format == screen_formats[i]) return i;
	return 0;
}
static VkFormat depth_format = VK_FORMAT_D32_SFLOAT_S8_UINT;
#define SPOT_DEPTH VK_FORMAT_X8_D24_UNORM_PACK32
#define BOTH (VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT)

/* ---------- structures */

struct mip_chain
{
	unsigned texture, rendered;
	uint64_t written[16];
	struct mip_chain *next;
};

struct texture_block
{
	VkDeviceMemory memory;
	VkDeviceSize stride;
	uint32_t types, used;
	struct texture_block *next;
};

struct image
{
	VkImage image;
	VkImageView view;
	VkImageView faces[6];
	unsigned face_writes;
	VkDeviceMemory memory;
	VkDeviceSize allocation;
	struct texture_block *block;
	unsigned slot;
	VkImageLayout layout;
	VkImageSubresourceRange range;
	VkComponentMapping channels;
	VkExtent3D size;
	VkFormat format;
	unsigned kind, address, decoded_bytes, feedback;
	unsigned multisample, samples, unresolved;
	unsigned shadow_scale, shadow_slot, next_target;
	uint64_t written;
	struct mip_chain *mips;
	struct image *next;
};

struct stream
{
	VkBuffer buffer;
	VkDeviceMemory memory;
	unsigned char *mapped;
	unsigned used, size;
	struct stream *next;
};

struct descriptors
{
	VkDescriptorPool pool;
	VkDescriptorSet handles[SET_COUNT];
	unsigned used;
	struct descriptors *next;
};

/* Each frame slot owns its sets. Uniform offsets change on every draw,
but the buffer and the sampled images can stay the same across frames. */
struct binding_key
{
	VkBuffer buffer;
	unsigned range;
	VkImageView views[4];
	VkImageView volumes[2];
	VkImageView shadows[2];
	VkImageView environment[6];
	VkImageView spots;
	VkSampler samplers[4];
};

struct binding
{
	struct binding_key key;
	VkDescriptorSet set;
};

/* Reading mapped upload memory can be slow on a discrete GPU. Compare
against a CPU copy. A draw's bytes stay immutable until the slot's fence. */
struct geometry_range
{
	unsigned offset, size, recording;
	uintptr_t address;
	unsigned generation;
};

struct geometry_cache
{
	struct geometry_range ranges[GEOMETRY_SLOTS];
	unsigned char *copy, *mapped;
	VkBuffer buffer;
	/* At most one gap before each range and one after the last. */
	struct { unsigned offset, size; } gaps[GEOMETRY_SLOTS + 1];
	unsigned gap_count, recording;
	int full;
};

struct raster_state
{
	VkViewport viewport;
	float blend[4], units, slope;
	unsigned reference, read_mask, write_mask;
	struct vulkan_stencil_state stencil;
};

struct recorded_draw
{
	VkQueryPool queries;
	unsigned query;
	struct raster_state state;
	VkDescriptorSet set;
	VkPipeline pipeline;
	VkBuffer buffers[DRAW_ATTRIBUTES], indices;
	VkDeviceSize offsets[DRAW_ATTRIBUTES], index_offset;
	unsigned bindings, uniform, vertices, elements;
	int base, first;
};

/* A flare draws one rectangle. The transparent pixel counter can
span several draws and rendering passes. Sum their queries in order. */
struct visibility_test
{
	uint64_t number;
	unsigned slot, end;
	float area;
	unsigned samples;
};

struct visibility_batch
{
	VkQueryPool pool;
	struct frame *frame;
	struct visibility_test tests[VISIBILITY_QUERIES];
	unsigned count, queries;
	int ready;
};

enum post_pass
{
	post_downsample, post_extract, post_surface, post_blur, post_composite,
	post_hdr_scene, post_hdr_extract, post_hdr_surface, post_tone_map, post_readback,
	post_fxaa, post_edges, post_weights, post_blend, post_present, post_fill, post_readback_deep,
	post_resolve_depth, post_average, post_average_present, post_count
};

enum pipeline_kind
{
	shadow_opaque, shadow_cutout, shadow_enclosure, spot_opaque, spot_cutout, sky_hidden, sky_visible, shadow_pipeline_count,
	projector_pipeline, post_pipeline, game_pipeline
};

/* Keep handles and values only. The slot owns the buffers and retired
views until the corresponding queue submission has finished. */
enum operation
{
	start_pass, finish_pass, image_barrier, clear_attachments, draw_geometry, blit_image,
	upload_image, copy_image, resolve_image, reset_queries
};

struct command
{
	enum operation operation;
	union
	{
		struct { VkImageView colour, depth, mask; VkRect2D area; int clear, stencil, clear_mask, shadow; } pass;
		struct { VkImageMemoryBarrier image; int volume; } barrier;
		struct { VkClearAttachment values[2]; unsigned count; VkClearRect rect; } clear;
		struct recorded_draw draw;
		struct { VkImage source, destination; VkImageBlit region; } blit;
		struct { VkBuffer source; VkImage destination; VkBufferImageCopy region; } upload;
		struct { VkImage source, destination; VkImageCopy region; } copy;
		struct { VkImage source, destination; VkImageResolve region; } resolve;
		VkQueryPool queries;
	} data;
};

struct frame
{
	/* Leave room for local light passes alongside the main view. A full
	   list makes the game thread record commands before presentation. */
	struct command pending[4096];
	unsigned count, recorded;
	int recording;
	SDL_Semaphore *record_done;
	struct raster_state previous;
	VkBuffer vertices, indices;
	VkDeviceSize vertex_offset;
	VkCommandPool pool;
	VkCommandBuffer commands;
	VkQueryPool shadow_markers;
	unsigned marker_count;
	VkFence done;
	VkSemaphore acquired;
	struct image *back_buffer;
	/* The window, followed by up to eight grey steps, a square and a ring.
	   The presentation thread acquires the destination after these are set. */
	struct recorded_draw window_draw[1 + 8 + 2];
	unsigned window_count;
	VkResult result;
	const char *failed_call;
	unsigned number;
	struct stream *streams;
	struct stream *retired_meshes;
	struct geometry_cache geometry;
	struct descriptors *sets;
	struct binding bindings[SET_CACHE_SIZE];
	struct image *retired;
};

struct pipeline
{
	struct vulkan_pipeline key;
	/* The pixel program is contiguous in draw_state, up to the first
	constant. Only instructions participate in pipeline selection. */
	uint32_t program[1 + (offsetof(struct draw_state, c) - offsetof(struct draw_state, modes)) / sizeof(uint32_t)];
	uint32_t instructions[1 + 4 * VULKAN_SHORT_PROGRAM];
	VkPipeline handle;
	SDL_Thread *compiler;
	unsigned pixel_bytes, vertex_bytes;
	int recorded, prepared, cache_only;
	struct pipeline *next;
};

struct sampler
{
	struct vulkan_sampler key;
	VkSampler handle;
	struct sampler *next;
};

struct present_image
{
	VkImage image;
	VkImageView view;
	VkSemaphore ready;
};

/* ---------- private variables */

static SDL_Window *window;
static VkInstance instance;
static VkPhysicalDevice gpu;
static VkDevice device;
static VkPhysicalDeviceMemoryProperties memory_types;
static VkQueue queue;
static uint32_t family, alignment;
static unsigned max_2d, max_3d, max_shadow;
static VkSampleCountFlags supported_samples;
static float max_lod_bias;
static unsigned char vertex_formats[VK_FORMAT_R32G32B32A32_SFLOAT + 1];
static VkSurfaceKHR surface;
static VkSwapchainKHR chain;
static VkExtent2D extent;
static VkFormat window_format;
static int window_bits = 8, requested_bits = 8;
static VkSurfaceTransformFlagBitsKHR transform;
static struct present_image *present_images;
static uint32_t image_count;
static int vsync, recreate, suboptimal;
static SDL_Thread *present_thread;
static SDL_Semaphore *present_start, *present_done;
static SDL_Thread *record_thread;
static SDL_Semaphore *record_start;
static struct frame *record_queue[MAX_FRAMES];
static unsigned record_next;
static struct frame *present_queue[MAX_FRAMES];
static unsigned present_first, presenting;
static int stop_present;
static VkDescriptorSetLayout bindings;
static VkPipelineLayout layout;
static VkShaderModule vertex, fragment, fragment_depth;
static VkShaderModule post_vertex, post_fragment, surface_fragment, resolve_fragment, average_fragment;
static VkShaderModule coverage_fragment, coverage_depth, coverage_surface;
static VkShaderModule shadow_vertex, shadow_fragment, sky_fragment;
static VkPipeline shadow_pipelines[shadow_pipeline_count];
static VkShaderModule projector_vertex, projector_fragment;
static VkPipeline projector[4 * SDL_arraysize(screen_formats)], sun_projector[4 * SDL_arraysize(screen_formats)][2];
static VkBool32 depth_clamp;
static int mark_shadow_faces;
static struct pipeline *pipelines[256];
static struct pipeline *pipeline_jobs[2];
static struct sampler *samplers[64];
static struct frame frames[MAX_FRAMES], *frame;
static unsigned frame_count, max_anisotropy;
static VkBool32 provoking_vertex_last;
static int custom_border;
static VkDriverId driver_id;
static char device_name[VK_MAX_PHYSICAL_DEVICE_NAME_SIZE];
static char driver_info[VK_MAX_DRIVER_INFO_SIZE];
static uint32_t device_version;
static struct
{
	VkPipelineCache handle;
	VkPipelineCacheHeaderVersionOne header;
	uint32_t driver_version;
	VkBool32 cache_control;
	char *path;
} pipeline_cache;
static VkPipeline bound_pipeline;
static int statistics;
static unsigned draws, allocated_sets, pipeline_binds, copies, presents;
static VkCommandBuffer commands;
static struct image *images[MAX_IMAGES], *colour, *depth;
static struct texture_block *texture_blocks;
static struct image *unused_images[128];
static unsigned unused_first, unused_count;
static VkDeviceSize unused_bytes;
static unsigned decoded_bytes;
static unsigned next_image, white[3], back;
static unsigned targets[1024];
static uint64_t target_write;
static unsigned shadow_scratch[4];
static struct image *surface_target;
static unsigned surface_mask;
static int surface_ready;
static const char *capture_path;
static void (*key_screenshot)(SDL_Surface *);
static int rendering;
/* The extra slot holds the indices, if any. */
static VkBuffer geometry[DRAW_ATTRIBUTES + 1];
static VkDeviceSize geometry_offset[DRAW_ATTRIBUTES + 1];
static int base_vertex;
static unsigned vertex_count, index_count;
static struct visibility_batch visibility[3];
static unsigned oldest_batch, pending_batches;
static struct visibility_batch *active_test;
static unsigned *pending_samples;
static uint64_t *pending_counts;
static struct { unsigned number, visible; } shadow_results[256];
static unsigned shadow_query;

#define VULKAN_FUNCTIONS(X) \
	X(vkAcquireNextImageKHR) \
	X(vkAllocateCommandBuffers) \
	X(vkAllocateDescriptorSets) \
	X(vkAllocateMemory) \
	X(vkBeginCommandBuffer) \
	X(vkBindBufferMemory) \
	X(vkBindImageMemory) \
	X(vkCmdBeginQuery) \
	X(vkCmdBeginRendering) \
	X(vkCmdBindDescriptorSets) \
	X(vkCmdBindIndexBuffer) \
	X(vkCmdBindPipeline) \
	X(vkCmdBindVertexBuffers) \
	X(vkCmdBlitImage) \
	X(vkCmdClearAttachments) \
	X(vkCmdClearColorImage) \
	X(vkCmdCopyBufferToImage) \
	X(vkCmdCopyImageToBuffer) \
	X(vkCmdCopyImage) \
	X(vkCmdResolveImage) \
	X(vkCmdDraw) \
	X(vkCmdDrawIndexed) \
	X(vkCmdEndQuery) \
	X(vkCmdEndRendering) \
	X(vkCmdPipelineBarrier) \
	X(vkCmdResetQueryPool) \
	X(vkCmdWriteTimestamp) \
	X(vkCmdSetBlendConstants) \
	X(vkCmdSetDepthBias) \
	X(vkCmdSetScissor) \
	X(vkCmdSetStencilCompareMask) \
	X(vkCmdSetStencilOp) \
	X(vkCmdSetStencilTestEnable) \
	X(vkCmdSetStencilReference) \
	X(vkCmdSetStencilWriteMask) \
	X(vkCmdSetViewport) \
	X(vkCreateBuffer) \
	X(vkCreateCommandPool) \
	X(vkCreateDescriptorPool) \
	X(vkCreateDescriptorSetLayout) \
	X(vkCreateDevice) \
	X(vkCreateFence) \
	X(vkCreateQueryPool) \
	X(vkCreateGraphicsPipelines) \
	X(vkCreateImage) \
	X(vkCreateImageView) \
	X(vkCreatePipelineCache) \
	X(vkCreatePipelineLayout) \
	X(vkCreateSampler) \
	X(vkCreateSemaphore) \
	X(vkCreateShaderModule) \
	X(vkCreateSwapchainKHR) \
	X(vkDestroyBuffer) \
	X(vkDestroyCommandPool) \
	X(vkDestroyDescriptorPool) \
	X(vkDestroyDescriptorSetLayout) \
	X(vkDestroyDevice) \
	X(vkDestroyFence) \
	X(vkDestroyQueryPool) \
	X(vkDestroyImage) \
	X(vkDestroyImageView) \
	X(vkDestroyInstance) \
	X(vkDestroyPipeline) \
	X(vkDestroyPipelineCache) \
	X(vkDestroyPipelineLayout) \
	X(vkDestroySampler) \
	X(vkDestroySemaphore) \
	X(vkDestroyShaderModule) \
	X(vkDestroySwapchainKHR) \
	X(vkDeviceWaitIdle) \
	X(vkEndCommandBuffer) \
	X(vkEnumerateDeviceExtensionProperties) \
	X(vkEnumeratePhysicalDevices) \
	X(vkFreeMemory) \
	X(vkGetBufferMemoryRequirements) \
	X(vkGetPipelineCacheData) \
	X(vkGetDeviceQueue) \
	X(vkGetImageMemoryRequirements2) \
	X(vkGetPhysicalDeviceFeatures2) \
	X(vkGetPhysicalDeviceFormatProperties) \
	X(vkGetPhysicalDeviceImageFormatProperties) \
	X(vkGetPhysicalDeviceMemoryProperties) \
	X(vkGetPhysicalDeviceProperties2) \
	X(vkGetPhysicalDeviceQueueFamilyProperties) \
	X(vkGetPhysicalDeviceSurfaceCapabilitiesKHR) \
	X(vkGetPhysicalDeviceSurfaceFormatsKHR) \
	X(vkGetPhysicalDeviceSurfacePresentModesKHR) \
	X(vkGetPhysicalDeviceSurfaceSupportKHR) \
	X(vkGetSwapchainImagesKHR) \
	X(vkMapMemory) \
	X(vkQueuePresentKHR) \
	X(vkGetFenceStatus) \
	X(vkGetQueryPoolResults) \
	X(vkQueueSubmit) \
	X(vkResetCommandPool) \
	X(vkResetFences) \
	X(vkUpdateDescriptorSets) \
	X(vkWaitForFences)

#define DECLARE(name) static PFN_##name name;
VULKAN_FUNCTIONS(DECLARE)
DECLARE(vkCreateInstance)
#undef DECLARE

/* ---------- private code */

/* Before the first present there are no workers or game resources.
   Unwind device setup on the window thread before asking the player. */
static jmp_buf *starting;
static struct vulkan_error startup_error;

const struct vulkan_error *vulkan_startup_error(void)
{
	return &startup_error;
}

static void describe_error(struct vulkan_error *error, const char *reason, const char *call, int result)
{
	const char *name = "VkResult";
	char operation[512], display[256];

	switch (result)
	{
	case VK_ERROR_DEVICE_LOST:
		name = "VK_ERROR_DEVICE_LOST";
		reason = "a lost connection to the graphics device";
		break;
	case VK_ERROR_OUT_OF_DEVICE_MEMORY:
		name = "VK_ERROR_OUT_OF_DEVICE_MEMORY";
		reason = "insufficient graphics memory";
		break;
	case VK_ERROR_OUT_OF_HOST_MEMORY:
		name = "VK_ERROR_OUT_OF_HOST_MEMORY";
		reason = "insufficient system memory";
		break;
	case VK_ERROR_SURFACE_LOST_KHR:
		name = "VK_ERROR_SURFACE_LOST_KHR";
		reason = "the loss of the display surface";
		break;
	case VK_ERROR_INITIALIZATION_FAILED: name = "VK_ERROR_INITIALIZATION_FAILED"; break;
	case VK_ERROR_INCOMPATIBLE_DRIVER: name = "VK_ERROR_INCOMPATIBLE_DRIVER"; break;
	case VK_ERROR_EXTENSION_NOT_PRESENT: name = "VK_ERROR_EXTENSION_NOT_PRESENT"; break;
	case VK_ERROR_FEATURE_NOT_PRESENT: name = "VK_ERROR_FEATURE_NOT_PRESENT"; break;
	case VK_ERROR_FORMAT_NOT_SUPPORTED: name = "VK_ERROR_FORMAT_NOT_SUPPORTED"; break;
	case VK_ERROR_TOO_MANY_OBJECTS: name = "VK_ERROR_TOO_MANY_OBJECTS"; break;
	case VK_ERROR_MEMORY_MAP_FAILED: name = "VK_ERROR_MEMORY_MAP_FAILED"; break;
	case VK_ERROR_OUT_OF_POOL_MEMORY: name = "VK_ERROR_OUT_OF_POOL_MEMORY"; break;
	case VK_ERROR_FRAGMENTED_POOL: name = "VK_ERROR_FRAGMENTED_POOL"; break;
	case VK_ERROR_NATIVE_WINDOW_IN_USE_KHR: name = "VK_ERROR_NATIVE_WINDOW_IN_USE_KHR"; break;
	case VK_ERROR_UNKNOWN: name = "VK_ERROR_UNKNOWN"; break;
	case VK_INCOMPLETE: name = "VK_INCOMPLETE"; break;
	case VK_TIMEOUT: name = "VK_TIMEOUT"; break;
	}
	SDL_strlcpy(error->reason, reason, sizeof(error->reason));
	if (result)
		SDL_snprintf(operation, sizeof(operation), "%s returned %s (%d).", call, name, result);
	else
		SDL_strlcpy(operation, call, sizeof(operation));
	if (!device_version)
	{
		SDL_strlcpy(error->details, operation, sizeof(error->details));
		return;
	}
	if (!device)
		SDL_strlcpy(display, "Device creation did not finish.", sizeof(display));
	else if (!image_count)
		SDL_strlcpy(display, "The presentation images are not ready yet.", sizeof(display));
	else
		SDL_snprintf(display, sizeof(display),
			"Window: %ux%u, %d bits per channel, %u images. Frames in flight: %u. "
			"Frame being prepared: %u. Presentation thread: %s. Command thread: %s.",
			extent.width, extent.height, window_bits, image_count, frame_count, presents,
			present_thread ? "on" : "off", record_thread ? "on" : "off");
	SDL_snprintf(error->details, sizeof(error->details),
		"%s\nGPU: %s (%04x:%04x), Vulkan %u.%u.%u. Driver: %s.\n%s",
		operation, device_name, pipeline_cache.header.vendorID, pipeline_cache.header.deviceID,
		VK_API_VERSION_MAJOR(device_version), VK_API_VERSION_MINOR(device_version), VK_API_VERSION_PATCH(device_version),
		driver_info, display);
}

static void fail_with_reason(const char *reason, const char *call, int result)
{
	struct vulkan_error error = {0};

	if (starting)
	{
		describe_error(&startup_error, reason, call, result);
		longjmp(*starting, 1);
	}
	describe_error(&error, reason, call, result);
	vulkan_fatal_error(&error);
	/* Do not wait for a failed submission or a lost device at exit. */
	_Exit(EXIT_FAILURE);
}

static void failure(const char *call, VkResult result)
{
	fail_with_reason("a graphics driver error", call, result);
}

static void resource_failure(const char *resource, unsigned count)
{
	char detail[256];

	SDL_snprintf(detail, sizeof(detail), "Could not allocate %s (%u).", resource, count);
	fail_with_reason("insufficient system memory", detail, 0);
}

static void call_failed(const char *function, const char *expression, VkResult result)
{
	char detail[192];
	const char *arguments = SDL_strchr(expression, '(');

	SDL_snprintf(detail, sizeof(detail), "%s: %.*s", function,
		arguments ? (int)(arguments - expression) : (int)SDL_strlen(expression), expression);
	failure(detail, result);
}

#define CHECK(call) do { VkResult result_ = (call); if (result_ != VK_SUCCESS) call_failed(__func__, #call, result_); } while (0)

/* A failed create can overwrite its output. Startup cleanup must only
   destroy handles returned by successful calls. */
#define CREATE(function, info, handle) do { \
	VkResult result_ = function(device, &(info), NULL, &(handle)); \
	if (result_ != VK_SUCCESS) { (handle) = VK_NULL_HANDLE; call_failed(__func__, #function, result_); } \
} while (0)

static void release_images(unsigned count);

static VkResult allocate(const VkMemoryRequirements *needs, VkMemoryPropertyFlags flags,
	VkImage dedicated, VkDeviceMemory *memory)
{
	VkMemoryAllocateInfo info = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO };
	VkMemoryDedicatedAllocateInfo owner = { VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO };
	VkResult result;
	unsigned i;

	for (i = 0; i < memory_types.memoryTypeCount; i++)
		if ((needs->memoryTypeBits & (1u << i)) && (memory_types.memoryTypes[i].propertyFlags & flags) == flags)
			break;
	if (i == memory_types.memoryTypeCount) return VK_ERROR_FEATURE_NOT_PRESENT;
	info.allocationSize = needs->size;
	info.memoryTypeIndex = i;
	owner.image = dedicated;
	if (dedicated) info.pNext = &owner;
	result = vkAllocateMemory(device, &info, NULL, memory);
	if (unused_count && (result == VK_ERROR_OUT_OF_DEVICE_MEMORY || result == VK_ERROR_OUT_OF_HOST_MEMORY ||
		result == VK_ERROR_TOO_MANY_OBJECTS))
	{
		release_images(unused_count);
		result = vkAllocateMemory(device, &info, NULL, memory);
	}
	if (result != VK_SUCCESS) *memory = VK_NULL_HANDLE;
	return result;
}

/* Small textures can arrive together during a burst. Keep equal,
   aligned slots in one allocation until the last image retires. */
static VkResult allocate_texture(struct image *image, VkMemoryRequirements needs)
{
	struct texture_block *block;
	VkDeviceSize stride = SDL_max(needs.alignment, 4096);
	VkResult result;
	unsigned slot;

	/* Bound the number of partly filled blocks for odd texture sizes. */
	while (stride < needs.size) stride *= 2;
	for (block = texture_blocks; block; block = block->next)
		if (block->used != UINT32_MAX && block->stride == stride && block->types == needs.memoryTypeBits)
			break;
	if (!block)
	{
		block = SDL_malloc(sizeof(*block));
		if (!block) return VK_ERROR_OUT_OF_HOST_MEMORY;
		needs.size = stride * 32;
		result = allocate(&needs, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, VK_NULL_HANDLE, &block->memory);
		if (result != VK_SUCCESS)
		{
			SDL_free(block);
			if (result == VK_ERROR_DEVICE_LOST) return result;
			needs.size = image->allocation;
			return allocate(&needs, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, VK_NULL_HANDLE, &image->memory);
		}
		block->types = needs.memoryTypeBits;
		block->stride = stride;
		block->used = 0;
		block->next = texture_blocks;
		texture_blocks = block;
	}
	for (slot = 0; block->used & (1u << slot); slot++) {}
	block->used |= 1u << slot;
	image->block = block;
	image->slot = slot;
	image->memory = block->memory;
	image->allocation = stride;
	return VK_SUCCESS;
}

static void destroy_image(struct image *image)
{
	unsigned i;

	if (image->faces[0])
		for (i = 0; i < 6; i++) vkDestroyImageView(device, image->faces[i], NULL);
	while (image->mips)
	{
		struct mip_chain *chain = image->mips;

		image->mips = chain->next;
		SDL_free(chain);
	}
	decoded_bytes -= image->decoded_bytes;
	vkDestroyImageView(device, image->view, NULL);
	vkDestroyImage(device, image->image, NULL);
	if (image->block)
	{
		struct texture_block *block = image->block;

		block->used &= ~(1u << image->slot);
		if (!block->used)
		{
			struct texture_block **link = &texture_blocks;

			while (*link != block) link = &(*link)->next;
			*link = block->next;
			vkFreeMemory(device, block->memory, NULL);
			SDL_free(block);
		}
	}
	else vkFreeMemory(device, image->memory, NULL);
	SDL_free(image);
}

static void release_images(unsigned count)
{
	while (count-- && unused_count)
	{
		struct image *image = unused_images[unused_first];

		unused_first = (unused_first + 1) % SDL_arraysize(unused_images);
		unused_count--;
		unused_bytes -= image->allocation;
		destroy_image(image);
	}
}

static void release_streams(struct stream **list)
{
	while (*list)
	{
		struct stream *stream = *list;

		*list = stream->next;
		vkDestroyBuffer(device, stream->buffer, NULL);
		vkFreeMemory(device, stream->memory, NULL);
		SDL_free(stream);
	}
}

static unsigned char *reserve_stream(struct stream **list, unsigned bytes, VkBuffer *buffer, VkDeviceSize *offset,
	unsigned local_block);

static void begin_geometry(struct geometry_cache *cache)
{
	if (!cache->recording || cache->recording == ~0u)
	{
		SDL_memset(cache->ranges, 0, sizeof(cache->ranges));
		cache->gap_count = 1;
		cache->gaps[0].offset = 0;
		cache->gaps[0].size = GEOMETRY_BYTES;
		cache->recording = 0;
	}
	else if (cache->full)
	{
		unsigned char occupied[GEOMETRY_BYTES / GEOMETRY_PAGE] = { 0 };
		unsigned i, start;

		/* Keep the last recording's draws. Clearing them all on overflow
		makes a scene just larger than the cache upload it every frame. */
		for (i = 0; i < SDL_arraysize(cache->ranges); i++)
		{
			struct geometry_range *range = &cache->ranges[i];

			if (range->recording != cache->recording)
				range->size = 0;
			else if (range->size)
			{
				unsigned first = range->offset / GEOMETRY_PAGE;
				unsigned last = (range->offset + range->size - 1) / GEOMETRY_PAGE;

				SDL_memset(occupied + first, 1, last - first + 1);
			}
		}
		cache->gap_count = 0;
		for (i = 0; i < SDL_arraysize(occupied); i++)
		{
			if (occupied[i]) continue;
			start = i;
			while (i < SDL_arraysize(occupied) && !occupied[i]) i++;
			cache->gaps[cache->gap_count].offset = start * GEOMETRY_PAGE;
			cache->gaps[cache->gap_count++].size = (i - start) * GEOMETRY_PAGE;
		}
	}
	cache->recording++;
	cache->full = 0;
}

static void begin_frame(void)
{
	VkCommandBufferBeginInfo begin = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
	struct stream *stream;
	struct descriptors *sets;
	unsigned i;

	frame = frame == &frames[frame_count - 1] || !frame ? frames : frame + 1;
	frame->number = presents;
	CHECK(vkWaitForFences(device, 1, &frame->done, VK_TRUE, UINT64_MAX));
	/* A completed batch can outlive its slot. Never check a later
	   submission's fence when reading these results after the swap. */
	for (i = 0; i < SDL_arraysize(visibility); i++)
		if (visibility[i].frame == frame) visibility[i].frame = NULL;
	CHECK(vkResetCommandPool(device, frame->pool, 0));
	release_streams(&frame->retired_meshes);
	/* View handles may be recycled after destruction. Drop all lookups
	before that can happen. Other slots keep their pools until safe. */
	if (frame->retired)
	{
		for (i = 0; i < frame_count; i++)
			SDL_memset(frames[i].bindings, 0, sizeof(frames[i].bindings));
	}
	/* A texture cache sweep can retire a hundred allocations together.
	   Spread their destruction over frames after the fence, keeping at
	   most 32 MiB. Release decoded textures against their own budget. */
	while (frame->retired)
	{
		struct image *image = frame->retired;

		frame->retired = image->next;
		if (image->decoded_bytes || unused_count == SDL_arraysize(unused_images) ||
			unused_bytes + image->allocation > 32 * 1024 * 1024)
			destroy_image(image);
		else
		{
			unused_images[(unused_first + unused_count) % SDL_arraysize(unused_images)] = image;
			unused_count++;
			unused_bytes += image->allocation;
		}
	}
	release_images(1);
	if (frame->sets && frame->sets->used == SET_COUNT)
	{
		/* The fence covers every set in this slot. Drop the old keys
		   before rewriting the sets, including any overflow pools. */
		SDL_memset(frame->bindings, 0, sizeof(frame->bindings));
		for (sets = frame->sets; sets; sets = sets->next)
			sets->used = 0;
	}
	for (stream = frame->streams; stream; stream = stream->next)
		stream->used = stream->buffer == frame->geometry.buffer ? GEOMETRY_BYTES : 0;
	begin_geometry(&frame->geometry);
	if (!frame->geometry.buffer)
	{
		VkDeviceSize offset;

		frame->geometry.copy = SDL_malloc(GEOMETRY_BYTES);
		if (frame->geometry.copy)
			frame->geometry.mapped = reserve_stream(&frame->streams, GEOMETRY_BYTES,
				&frame->geometry.buffer, &offset, GEOMETRY_BYTES);
	}
	bound_pipeline = VK_NULL_HANDLE;
	commands = frame->commands;
	begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
	CHECK(vkBeginCommandBuffer(commands, &begin));
	frame->marker_count = 0;
}

static unsigned char *reserve_stream(struct stream **list, unsigned bytes, VkBuffer *buffer, VkDeviceSize *offset,
	unsigned local_block)
{
	struct stream *stream;

	for (stream = *list; stream; stream = stream->next)
		if (bytes <= stream->size - stream->used) break;
	if (!stream)
	{
		VkBufferCreateInfo info = { VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO };
		VkMemoryRequirements needs;
		VkMemoryPropertyFlags mapped = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
		VkResult result = VK_ERROR_FEATURE_NOT_PRESENT;

		stream = SDL_calloc(1, sizeof(*stream));
		if (!stream) resource_failure("a stream for this many bytes", bytes);
		stream->next = *list;
		*list = stream;
		info.size = stream->size = SDL_max(local_block ? local_block : STREAM_SIZE, bytes);
		info.usage = VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT |
			VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
		CREATE(vkCreateBuffer, info, stream->buffer);
		vkGetBufferMemoryRequirements(device, stream->buffer, &needs);
		/* The GPU reads cached geometry and caster meshes many times.
		   Prefer mapped device memory for these blocks. Rewriting draw
		   constants there every frame costs more CPU time. */
		if (local_block)
			result = allocate(&needs, mapped | VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, VK_NULL_HANDLE, &stream->memory);
		if (result != VK_SUCCESS && result != VK_ERROR_DEVICE_LOST)
			result = allocate(&needs, mapped, VK_NULL_HANDLE, &stream->memory);
		if (result != VK_SUCCESS) failure("vkAllocateMemory for a vertex or upload buffer", result);
		CHECK(vkBindBufferMemory(device, stream->buffer, stream->memory, 0));
		CHECK(vkMapMemory(device, stream->memory, 0, VK_WHOLE_SIZE, 0, (void **)&stream->mapped));
	}
	*buffer = stream->buffer;
	*offset = stream->used;
	stream->used = SDL_min(stream->size, (stream->used + bytes + alignment - 1) & ~(alignment - 1));
	return stream->mapped + *offset;
}

static unsigned char *reserve(unsigned bytes, VkBuffer *buffer, VkDeviceSize *offset)
{
	return reserve_stream(&frame->streams, bytes, buffer, offset, 0);
}

static void record_pass(struct frame *slot, const struct command *command)
{
	VkCommandBuffer buffer = slot->commands;
	int mark = command->data.pass.shadow && slot->shadow_markers;
	VkRenderingAttachmentInfo c = { VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO };
	VkRenderingAttachmentInfo attachments[2];
	VkRenderingAttachmentInfo z = { VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO };
	VkRenderingInfo render = { VK_STRUCTURE_TYPE_RENDERING_INFO };

	c.loadOp = z.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
	c.storeOp = z.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
	c.imageView = command->data.pass.colour;
	c.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
	render.renderArea = command->data.pass.area;
	if (command->data.pass.clear) c.loadOp = z.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
	render.layerCount = 1;
	if (c.imageView)
	{
		render.colorAttachmentCount = 1;
		attachments[0] = c;
		render.pColorAttachments = attachments;
		if (command->data.pass.mask)
		{
			attachments[1] = c;
			attachments[1].imageView = command->data.pass.mask;
			if (command->data.pass.clear_mask) attachments[1].loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
			render.colorAttachmentCount = 2;
		}
	}
	if (command->data.pass.depth)
	{
		z.imageView = command->data.pass.depth;
		z.imageLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
		render.pDepthAttachment = &z;
		if (command->data.pass.stencil) render.pStencilAttachment = &z;
	}
	/* On Windows the NVIDIA driver can spend over 100 us per shadow
	   face for several frames. A timestamp inside the pass avoids the
	   stall. Reset outside rendering and never wait for the results. */
	if (mark && !slot->marker_count)
		vkCmdResetQueryPool(buffer, slot->shadow_markers, 0, SHADOW_MARKERS);
	vkCmdBeginRendering(buffer, &render);
	if (mark)
	{
		vkCmdWriteTimestamp(buffer, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, slot->shadow_markers, slot->marker_count++);
		if (slot->marker_count == SHADOW_MARKERS) slot->marker_count = 0;
	}
}

static void record_draw(struct frame *slot, const struct recorded_draw *draw);

static VkPipelineStageFlags image_stages(VkImageLayout layout, int volume)
{
	switch (layout)
	{
	case VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL:
	case VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL:
		return VK_PIPELINE_STAGE_TRANSFER_BIT;
	case VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL:
		return VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
	case VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL:
		return VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
	case VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL:
		/* Only the visibility volumes at binding 4 are sampled in the
		   vertex shader. Let vertex work overlap other texture reads. */
		return VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | (volume ? VK_PIPELINE_STAGE_VERTEX_SHADER_BIT : 0);
	case VK_IMAGE_LAYOUT_UNDEFINED:
		return VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT;
	default:
		return VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
	}
}

/* Transition independent attachments together. Two transitions of the
   same image must stay ordered, even with no draw between them. */
static unsigned record_barriers(VkCommandBuffer buffer, const struct command *commands, unsigned count)
{
	VkImageMemoryBarrier barriers[8];
	VkPipelineStageFlags source = 0, destination = 0;
	unsigned n, i;

	for (n = 0; n < count && n < SDL_arraysize(barriers) && commands[n].operation == image_barrier; n++)
	{
		const VkImageMemoryBarrier *barrier = &commands[n].data.barrier.image;
		int volume = commands[n].data.barrier.volume;

		for (i = 0; i < n; i++)
			if (barriers[i].image == barrier->image) break;
		if (i < n) break;
		source |= image_stages(barrier->oldLayout, volume);
		destination |= image_stages(barrier->newLayout, volume);
		barriers[n] = *barrier;
	}
	vkCmdPipelineBarrier(buffer, source, destination, 0, 0, NULL, 0, NULL, n, barriers);
	return n;
}

static void record_range(struct frame *slot, unsigned end)
{
	VkCommandBuffer buffer = slot->commands;
	unsigned i;

	for (i = slot->recorded; i < end; i++)
	{
		const struct command *command = &slot->pending[i];

		switch (command->operation)
		{
		case start_pass:
			record_pass(slot, command);
			break;
		case finish_pass:
			vkCmdEndRendering(buffer);
			break;
		case image_barrier:
			i += record_barriers(buffer, command, end - i) - 1;
			break;
		case clear_attachments:
			vkCmdClearAttachments(buffer, command->data.clear.count, command->data.clear.values,
				1, &command->data.clear.rect);
			break;
		case draw_geometry:
			record_draw(slot, &command->data.draw);
			break;
		case blit_image:
			vkCmdBlitImage(buffer, command->data.blit.source, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
				command->data.blit.destination, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1,
				&command->data.blit.region, VK_FILTER_LINEAR);
			break;
		case upload_image:
			vkCmdCopyBufferToImage(buffer, command->data.upload.source, command->data.upload.destination,
				VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &command->data.upload.region);
			break;
		case copy_image:
			vkCmdCopyImage(buffer, command->data.copy.source, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
				command->data.copy.destination, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &command->data.copy.region);
			break;
		case resolve_image:
			vkCmdResolveImage(buffer, command->data.resolve.source, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
				command->data.resolve.destination, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &command->data.resolve.region);
			break;
		case reset_queries:
			vkCmdResetQueryPool(buffer, command->data.queries, 0, VISIBILITY_QUERIES);
			break;
		}
	}
	slot->recorded = end;
}

#if defined(THREAD_POWER_THROTTLING_EXECUTION_SPEED) && defined(PROCESS_POWER_THROTTLING_EXECUTION_SPEED)
static int draw_thread_speed(int active);
#endif

/* Each slot has at most one batch in the queue. The presentation thread
   waits for the last batch so the game can start filling the next slot. */
static int SDLCALL record_loop(void *unused)
{
	unsigned next = 0;

	(void)unused;
#if defined(THREAD_POWER_THROTTLING_EXECUTION_SPEED) && defined(PROCESS_POWER_THROTTLING_EXECUTION_SPEED)
	draw_thread_speed(1);
#endif
	for (;;)
	{
		struct frame *record_slot;

		SDL_WaitSemaphore(record_start);
		record_slot = record_queue[next];
		next = (next + 1) % MAX_FRAMES;
		if (!record_slot) return 0;
		record_range(record_slot, record_slot->recorded + RECORD_BATCH);
		SDL_SignalSemaphore(record_slot->record_done);
	}
}

static void finish_recording(struct frame *slot)
{
	if (!slot->recording) return;
	SDL_WaitSemaphore(slot->record_done);
	slot->recording = 0;
}

/* Drain in order before a direct transfer, on overflow or on submission. */
static void record_commands(struct frame *slot)
{
	finish_recording(slot);
	record_range(slot, slot->count);
	slot->count = slot->recorded = 0;
}

static struct command *enqueue(enum operation operation)
{
	struct command *command;

	if (frame->count == SDL_arraysize(frame->pending)) record_commands(frame);
	if (record_thread && frame->count && frame->count % RECORD_BATCH == 0)
	{
		if (frame->recording && SDL_TryWaitSemaphore(frame->record_done)) frame->recording = 0;
		if (!frame->recording)
		{
			frame->recording = 1;
			record_queue[record_next] = frame;
			record_next = (record_next + 1) % MAX_FRAMES;
			SDL_SignalSemaphore(record_start);
		}
	}
	command = &frame->pending[frame->count++];
	command->operation = operation;
	return command;
}

static void end_rendering(void)
{
	if (rendering) enqueue(finish_pass);
	rendering = 0;
}

static void barrier(const struct image *image, VkImageSubresourceRange range, VkImageLayout old, VkImageLayout next)
{
	VkImageMemoryBarrier b = { VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER };
	struct command *command;

	end_rendering();
	b.srcAccessMask = old == VK_IMAGE_LAYOUT_UNDEFINED ? 0 : VK_ACCESS_MEMORY_WRITE_BIT;
	b.dstAccessMask = VK_ACCESS_MEMORY_WRITE_BIT | VK_ACCESS_MEMORY_READ_BIT;
	b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	b.oldLayout = old;
	b.newLayout = next;
	b.image = image->image;
	b.subresourceRange = range;
	command = enqueue(image_barrier);
	command->data.barrier.image = b;
	command->data.barrier.volume = image->kind == 1;
}

static void resolve_colour(struct image *image);
static void average_colour(struct image *image);

static void transition(struct image *image, VkImageLayout next)
{
	if (image->unresolved) resolve_colour(image);
	if (image->layout == next && next == VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL) return;
	barrier(image, image->range, image->layout, next);
	image->layout = next;
}

/* Keep samples between passes. The first reader resolves the colour
   once, even if several texture stages or post passes use it. */
static void resolve_colour(struct image *image)
{
	struct image *src = images[image->multisample];
	struct command *command;
	VkImageSubresourceLayers layer = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};

	image->unresolved = 0;
	/* NVIDIA's two-sample resolve can weight one sample by 129/256
	   at some widths. The render pass resolve has the same bias. */
	if (driver_id == VK_DRIVER_ID_NVIDIA_PROPRIETARY && src->samples == 2)
	{
		average_colour(image);
		return;
	}
	transition(src, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
	transition(image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
	command = enqueue(resolve_image);
	command->data.resolve.source = src->image;
	command->data.resolve.destination = image->image;
	command->data.resolve.region = (VkImageResolve){layer, {0}, layer, {0}, image->size};
}

static unsigned sample_count(const struct image *image)
{
	return image && image->multisample ? images[image->multisample]->samples : 1;
}

/* Cache one pipeline per format and sample count (one, two, four or eight). */
static unsigned attachment_index(VkFormat format)
{
	unsigned samples = sample_count(colour);

	return 4 * screen_index(format) + (samples == 8 ? 3 : samples == 4 ? 2 : samples == 2);
}

static VkImageView attachment_view(struct image *image, VkImageLayout layout)
{
	if (image->multisample)
	{
		image->unresolved = layout == VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
		image = images[image->multisample];
	}
	transition(image, layout);
	return image->view;
}

static void begin_rendering(void)
{
	struct command *command;
	VkImageView c, z, mask;

	if (rendering) return;
	c = attachment_view(colour, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
	z = depth ? attachment_view(depth, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL) : VK_NULL_HANDLE;
	mask = surface_target == colour ? attachment_view(images[surface_mask], VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL) :
		VK_NULL_HANDLE;
	command = enqueue(start_pass);
	command->data.pass.colour = c;
	command->data.pass.mask = mask;
	command->data.pass.clear_mask = !surface_ready;
	if (surface_target == colour) surface_ready = 1;
	command->data.pass.depth = z;
	command->data.pass.area = (VkRect2D){{0, 0}, {colour->size.width, colour->size.height}};
	command->data.pass.stencil = depth != NULL;
	command->data.pass.clear = 0;
	command->data.pass.shadow = 0;
	rendering = 1;
}

static VkResult image_error(const char *call, VkResult result, const VkImageCreateInfo *info)
{
	char message[256];

	SDL_snprintf(message, sizeof(message), "%s for a %ux%ux%u image (format %d, %u layers, %u levels, %u samples)",
		call, info->extent.width, info->extent.height, info->extent.depth, info->format,
		info->arrayLayers, info->mipLevels, info->samples);
	if (result == VK_ERROR_DEVICE_LOST) failure(message, result);
	platform_log("Vulkan: %s returned %d", message, result);
	return result;
}

static VkResult try_create_image(unsigned id, VkFormat format, unsigned kind, unsigned levels,
	unsigned width, unsigned height, unsigned slices, int target)
{
	VkImageCreateInfo info = { VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO };
	VkImageViewCreateInfo view = { VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO };
	VkImageMemoryRequirementsInfo2 request = { VK_STRUCTURE_TYPE_IMAGE_MEMORY_REQUIREMENTS_INFO_2 };
	VkMemoryDedicatedRequirements dedicated = { VK_STRUCTURE_TYPE_MEMORY_DEDICATED_REQUIREMENTS };
	VkMemoryRequirements2 needs = { VK_STRUCTURE_TYPE_MEMORY_REQUIREMENTS_2 };
	struct image *image = images[id];
	VkResult result;

	image->kind = kind;
	image->format = format;
	info.imageType = kind == 1 ? VK_IMAGE_TYPE_3D : VK_IMAGE_TYPE_2D;
	info.flags = kind == 2 ? VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT : 0;
	info.format = view.format = format;
	info.extent.width = width;
	info.extent.height = height;
	info.extent.depth = kind == 3 ? 1 : slices;
	image->size = info.extent;
	info.mipLevels = image->range.levelCount = levels;
	info.arrayLayers = image->range.layerCount = kind == 2 ? 6 : kind == 3 ? slices : 1;
	image->range.aspectMask = format == depth_format ? BOTH :
		format == VK_FORMAT_D32_SFLOAT || format == SPOT_DEPTH ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT;
	info.samples = image->samples ? image->samples : VK_SAMPLE_COUNT_1_BIT;
	info.usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
	if (target) info.usage |= image->range.aspectMask & VK_IMAGE_ASPECT_DEPTH_BIT ?
		VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT : VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
	if (format == VK_FORMAT_D32_SFLOAT || format == SPOT_DEPTH || format == VK_FORMAT_R32_SFLOAT)
	{
		VkImageFormatProperties limits;

		result = vkGetPhysicalDeviceImageFormatProperties(gpu, format, info.imageType, info.tiling,
			info.usage, info.flags, &limits);
		if (result != VK_SUCCESS) return image_error("vkGetPhysicalDeviceImageFormatProperties", result, &info);
		if (width > limits.maxExtent.width || height > limits.maxExtent.height ||
			info.arrayLayers > limits.maxArrayLayers) return VK_ERROR_FORMAT_NOT_SUPPORTED;
	}
	result = vkCreateImage(device, &info, NULL, &image->image);
	if (result != VK_SUCCESS)
	{
		image->image = VK_NULL_HANDLE;
		return image_error("vkCreateImage", result, &info);
	}
	request.image = image->image;
	needs.pNext = &dedicated;
	vkGetImageMemoryRequirements2(device, &request, &needs);
	image->allocation = needs.memoryRequirements.size;
	if (!kind && !target && !dedicated.requiresDedicatedAllocation && !dedicated.prefersDedicatedAllocation &&
		image->allocation <= 128 * 1024 && needs.memoryRequirements.alignment <= 128 * 1024)
		result = allocate_texture(image, needs.memoryRequirements);
	else
		result = allocate(&needs.memoryRequirements, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT,
			dedicated.requiresDedicatedAllocation || dedicated.prefersDedicatedAllocation ?
				image->image : VK_NULL_HANDLE, &image->memory);
	if (result != VK_SUCCESS)
	{
		image->memory = VK_NULL_HANDLE;
		return image_error("Allocating device memory", result, &info);
	}
	result = vkBindImageMemory(device, image->image, image->memory, image->slot * image->allocation);
	if (result != VK_SUCCESS) return image_error("vkBindImageMemory", result, &info);
	view.image = image->image;
	view.components = image->channels;
	if (!target && format == VK_FORMAT_R8_UNORM) view.components.a = VK_COMPONENT_SWIZZLE_R;
	view.viewType = kind == 3 ? VK_IMAGE_VIEW_TYPE_2D_ARRAY : kind == 2 ? VK_IMAGE_VIEW_TYPE_CUBE :
		kind == 1 ? VK_IMAGE_VIEW_TYPE_3D : VK_IMAGE_VIEW_TYPE_2D;
	view.subresourceRange = image->range;
	if (!target && format == depth_format) view.subresourceRange.aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT;
	result = vkCreateImageView(device, &view, NULL, &image->view);
	if (result != VK_SUCCESS)
	{
		image->view = VK_NULL_HANDLE;
		return image_error("vkCreateImageView", result, &info);
	}
	return VK_SUCCESS;
}

static struct image *create_image(unsigned id, VkFormat format, unsigned kind, unsigned levels,
	unsigned width, unsigned height, unsigned slices, int target)
{
	CHECK(try_create_image(id, format, kind, levels, width, height, slices, target));
	return images[id];
}

/* ---------- textures and render targets */

unsigned vulkan_limit(int volume)
{
	return volume ? max_3d : max_2d;
}

static void new_texture(unsigned id)
{
	images[id] = SDL_calloc(1, sizeof(struct image));
	if (!images[id]) resource_failure("a texture record for slot", id);
}

unsigned vulkan_texture(void)
{
	unsigned i;

	for (i = 1; i < MAX_IMAGES; i++)
	{
		if (++next_image == MAX_IMAGES) next_image = 1;
		if (!images[next_image])
		{
			new_texture(next_image);
			return next_image;
		}
	}
	fail_with_reason("too many textures", "No free Vulkan texture slots remain.", 0);
	return 0;
}

void vulkan_delete(unsigned id)
{
	struct image *image = images[id];
	struct mip_chain *chain;

	if (!image) return;
	if (image->feedback) vulkan_delete(image->feedback);
	if (image->multisample) vulkan_delete(image->multisample);
	if (surface_target == image) vulkan_surface_end();
	for (chain = image->mips; chain; chain = chain->next) vulkan_delete(chain->texture);
	if (colour == image || depth == image)
	{
		end_rendering();
		colour = depth = NULL;
	}
	image->next = frame->retired;
	frame->retired = image;
	images[id] = NULL;
}

/* A new upload can reuse the name while a submitted frame still
samples the previous view. Keep that view until its frame retires. */
static void replace_texture(unsigned id)
{
	VkComponentMapping channels = images[id]->channels;

	vulkan_delete(id);
	new_texture(id);
	images[id]->channels = channels;
}

void vulkan_texture_channels(unsigned id, const unsigned char *channels)
{
	static const VkComponentSwizzle source[] = {
		VK_COMPONENT_SWIZZLE_R, VK_COMPONENT_SWIZZLE_G, VK_COMPONENT_SWIZZLE_B, VK_COMPONENT_SWIZZLE_A };
	VkComponentMapping mapping = { source[channels[0]], source[channels[1]], source[channels[2]], source[channels[3]] };

	if (!memcmp(&images[id]->channels, &mapping, sizeof(mapping))) return;
	if (images[id]->view) replace_texture(id);
	images[id]->channels = mapping;
}

/* A batch of Classic shadows shares one Xbox address. Each scale
and slot keeps its own pixels for the later receiver draws. */
static unsigned *target_link(unsigned address, unsigned scale, unsigned slot)
{
	unsigned hash = address ^ (address >> 10) ^ (address >> 20) ^ (scale * 31) ^ slot;
	unsigned *link = &targets[hash % SDL_arraysize(targets)];

	while (*link)
	{
		struct image *image = images[*link];

		if (image->address == address && image->shadow_scale == scale && image->shadow_slot == slot) break;
		link = &image->next_target;
	}
	return link;
}

unsigned vulkan_target_find(unsigned address, unsigned scale, unsigned slot)
{
	unsigned id = address ? *target_link(address, scale, slot) : 0;

	return id && images[id]->range.aspectMask == VK_IMAGE_ASPECT_COLOR_BIT ? id : 0;
}

static void forget_target(unsigned *link)
{
	unsigned id = *link;

	*link = images[id]->next_target;
	vulkan_delete(id);
}

void vulkan_reset_targets(void)
{
	unsigned i;

	vulkan_post_reset();
	for (i = 0; i < SDL_arraysize(targets); i++)
		while (targets[i]) forget_target(&targets[i]);
	for (i = 0; i < SDL_arraysize(shadow_scratch); i++)
	{
		vulkan_delete(shadow_scratch[i]);
		shadow_scratch[i] = 0;
	}
}

void vulkan_evict_shadows(unsigned maximum_scale)
{
	unsigned i;

	for (i = 0; i < SDL_arraysize(shadow_scratch); i++)
		if ((1u << i) > maximum_scale)
		{
			vulkan_delete(shadow_scratch[i]);
			shadow_scratch[i] = 0;
		}
	for (i = 0; i < SDL_arraysize(targets); i++)
	{
		unsigned *link = &targets[i];

		while (*link)
		{
			struct image *image = images[*link];

			if (image->shadow_slot || image->shadow_scale > maximum_scale) forget_target(link);
			else link = &image->next_target;
		}
	}
}

static unsigned render_target(unsigned address, unsigned width, unsigned height, VkFormat format,
	unsigned scale, unsigned slot)
{
	unsigned *link = target_link(address, scale, slot);
	unsigned id = *link;
	struct image *image = images[id];

	if (image && image->size.width == width && image->size.height == height &&
		image->format == format) return id;
	if (id) forget_target(link);
	id = vulkan_texture();
	image = create_image(id, format, 0, 1, width, height, 1, 1);
	image->next_target = *link;
	*link = id;
	image->address = address;
	image->written = ++target_write;
	image->shadow_scale = scale;
	image->shadow_slot = slot;
	return id;
}

unsigned vulkan_target(unsigned address, unsigned width, unsigned height, int z, unsigned scale, unsigned slot)
{
	return render_target(address, width, height, z ? depth_format : COLOUR, scale, slot);
}

unsigned vulkan_screen(unsigned address, unsigned width, unsigned height, int hdr, int deep)
{
	return render_target(address, width, height, hdr ? HDR_COLOUR : deep ? DEEP_COLOUR : COLOUR, 0, 0);
}

int vulkan_hdr_supported(void)
{
	VkFormatProperties properties;
	VkFormatFeatureFlags required = VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT | VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BLEND_BIT |
		VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT | VK_FORMAT_FEATURE_BLIT_SRC_BIT | VK_FORMAT_FEATURE_BLIT_DST_BIT;

	vkGetPhysicalDeviceFormatProperties(gpu, HDR_COLOUR, &properties);
	return (properties.optimalTilingFeatures & required) == required;
}

void vulkan_bind(unsigned c, unsigned z)
{
	if (pending_samples) vulkan_visibility_read();
	if (images[c] != colour || images[z] != depth) end_rendering();
	colour = images[c];
	depth = images[z];
}

/* Select the format before the first target or pipeline is created.
   The Xbox depth comparison and polygon offset use 24-bit units. */
void vulkan_depth_mode(int reversed)
{
	VkImageFormatProperties limits;
	VkImageUsageFlags usage = VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT |
		VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;

	if (!reversed && vkGetPhysicalDeviceImageFormatProperties(gpu, VK_FORMAT_D24_UNORM_S8_UINT,
		VK_IMAGE_TYPE_2D, VK_IMAGE_TILING_OPTIMAL, usage, 0, &limits) == VK_SUCCESS)
		depth_format = VK_FORMAT_D24_UNORM_S8_UINT;
	else if (!reversed)
		platform_log("Vulkan: 24-bit depth unavailable, using 32-bit float");
}

static unsigned supported_sample_count(unsigned requested)
{
	const VkFormat formats[] = {COLOUR, HDR_COLOUR, DEEP_COLOUR, VK_FORMAT_R8_UNORM, depth_format};
	VkSampleCountFlags counts = supported_samples;
	unsigned i;

	if (requested < 2) return 0;
	for (i = 0; i < SDL_arraysize(formats); i++)
	{
		VkImageFormatProperties limits;
		VkImageUsageFlags usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT |
			VK_IMAGE_USAGE_SAMPLED_BIT | (formats[i] == depth_format ?
			VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT : VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT);

		if (vkGetPhysicalDeviceImageFormatProperties(gpu, formats[i], VK_IMAGE_TYPE_2D,
			VK_IMAGE_TILING_OPTIMAL, usage, 0, &limits) != VK_SUCCESS) return 0;
		counts &= limits.sampleCounts;
	}
	while (requested > 1 && !(counts & requested)) requested >>= 1;
	return requested > 1 ? requested : 0;
}

/* Changing AA only replaces the sample storage. Keep the game's
   textures, including cached shadow maps and the previous front buffer. */
unsigned vulkan_prepare_samples(unsigned requested)
{
	unsigned samples = supported_sample_count(requested);
	unsigned i, id;

	if (requested != samples) platform_log("Vulkan: %ux MSAA requested, using %u", requested, samples);
	for (i = 0; i < SDL_arraysize(targets); i++)
		for (id = targets[i]; id; id = images[id]->next_target)
		{
			struct image *image = images[id];

			if (!image->multisample || sample_count(image) == samples) continue;
			end_rendering();
			if (image->unresolved) resolve_colour(image);
			vulkan_delete(image->multisample);
			image->multisample = 0;
		}
	if (surface_mask && images[surface_mask]->multisample && sample_count(images[surface_mask]) != samples)
	{
		vulkan_surface_end();
		vulkan_delete(surface_mask);
		surface_mask = surface_ready = 0;
	}
	return samples;
}

static void multisample(struct image *image, unsigned samples)
{
	unsigned id;

	if (!image || image->multisample || samples < 2) return;
	id = vulkan_texture();
	images[id]->samples = samples;
	create_image(id, image->format, 0, 1, image->size.width, image->size.height, 1, 1);
	image->multisample = id;
}

unsigned vulkan_bind_samples(unsigned c, unsigned z, int screen, unsigned samples)
{
	vulkan_bind(c, z);
	if (samples > 1 && (screen || colour->multisample || (depth && depth->multisample)))
	{
		multisample(colour, samples);
		multisample(depth, samples);
		if (colour == surface_target) multisample(images[surface_mask], samples);
	}
	return sample_count(colour);
}

void vulkan_clear(unsigned mask, const float *rgba, float z, unsigned stencil, int x, int y, int w, int h)
{
	VkClearAttachment a[2] = {0};
	VkClearRect rect = {0};
	unsigned count = 0;

	w = SDL_min(x + w, (int)colour->size.width) - SDL_max(x, 0);
	h = SDL_min(y + h, (int)colour->size.height) - SDL_max(y, 0);
	if (w <= 0 || h <= 0) return;
	rect.rect.offset.x = SDL_max(x, 0);
	rect.rect.offset.y = SDL_max(y, 0);
	rect.rect.extent.width = w;
	rect.rect.extent.height = h;
	rect.layerCount = 1;
	if (mask & 1)
	{
		colour->written = ++target_write;
		a[count].aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
		memcpy(a[count++].clearValue.color.float32, rgba, 16);
	}
	if (depth && (mask & BOTH))
	{
		a[count].aspectMask = mask & BOTH;
		a[count].clearValue.depthStencil.depth = z;
		a[count++].clearValue.depthStencil.stencil = stencil;
	}
	begin_rendering();
	if (count)
	{
		struct command *command = enqueue(clear_attachments);

		memcpy(command->data.clear.values, a, sizeof(a));
		command->data.clear.count = count;
		command->data.clear.rect = rect;
	}
}

static VkImageBlit blit_region(unsigned w, unsigned h, unsigned width, unsigned height)
{
	VkImageBlit b = {0};

	b.srcSubresource.aspectMask = b.dstSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
	b.srcSubresource.layerCount = b.dstSubresource.layerCount = 1;
	b.srcOffsets[1].x = w;
	b.srcOffsets[1].y = h;
	b.dstOffsets[1].x = width;
	b.dstOffsets[1].y = height;
	b.srcOffsets[1].z = b.dstOffsets[1].z = 1;
	return b;
}

static void queue_blit(VkImage source, VkImage destination, const VkImageBlit *region)
{
	struct command *command = enqueue(blit_image);

	command->data.blit.source = source;
	command->data.blit.destination = destination;
	command->data.blit.region = *region;
}

void vulkan_copy(unsigned source, unsigned destination, unsigned width)
{
	struct image *src = images[source], *dst = images[destination];
	VkImageBlit b = blit_region(src->size.width, src->size.height, dst->size.width, dst->size.height);

	if (width && width < src->size.width)
	{
		b.srcOffsets[0].x = (src->size.width - width) / 2;
		b.srcOffsets[1].x = b.srcOffsets[0].x + width;
	}
	transition(src, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
	transition(dst, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
	dst->written = ++target_write;
	if (statistics) copies++;
	queue_blit(src->image, dst->image, &b);
}

/* On llvmpipe, decode once at upload instead of decoding blocks on
every sample. Let the driver do the conversion so it rounds the same
way as the sampler. Count all mip levels, including textures still in
use by earlier frames. Leave larger textures compressed. */
static void decode_texture(unsigned id, VkFormat format)
{
	struct image *source = images[id], *target;
	unsigned width = source->size.width, height = source->size.height;
	unsigned levels = source->range.levelCount, i, bytes = 0;
	VkImageBlit regions[16];
	VkFormatProperties properties;

	if (levels > SDL_arraysize(regions) || width > 1024 * 1024 / height) return;
	for (i = 0; i < levels; i++)
	{
		bytes += width * height * 4;
		regions[i] = blit_region(width, height, width, height);
		regions[i].srcSubresource.mipLevel = regions[i].dstSubresource.mipLevel = i;
		width = SDL_max(width / 2, 1);
		height = SDL_max(height / 2, 1);
	}
	if (bytes > DECODED_TEXTURE_BYTES - decoded_bytes) return;
	vkGetPhysicalDeviceFormatProperties(gpu, format, &properties);
	if (!(properties.optimalTilingFeatures & VK_FORMAT_FEATURE_BLIT_SRC_BIT)) return;
	vkGetPhysicalDeviceFormatProperties(gpu, COLOUR, &properties);
	if (!(properties.optimalTilingFeatures & VK_FORMAT_FEATURE_BLIT_DST_BIT)) return;

	transition(source, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
	replace_texture(id);
	target = create_image(id, COLOUR, 0, levels, source->size.width, source->size.height, 1, 0);
	target->decoded_bytes = bytes;
	decoded_bytes += bytes;
	transition(target, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
	record_commands(frame);
	vkCmdBlitImage(commands, source->image, source->layout, target->image, target->layout,
		levels, regions, VK_FILTER_NEAREST);
}

void vulkan_upload(unsigned id, unsigned kind, unsigned face, unsigned levels, unsigned level,
	unsigned width, unsigned height, unsigned slices, unsigned format, unsigned x, unsigned y, const void *data)
{
	static const VkFormat formats[] = { COLOUR, VK_FORMAT_B8G8R8A8_UNORM, VK_FORMAT_BC1_RGBA_UNORM_BLOCK,
		VK_FORMAT_BC2_UNORM_BLOCK, VK_FORMAT_BC3_UNORM_BLOCK, VK_FORMAT_R8_UNORM, VK_FORMAT_R8G8_UNORM };
	struct image *image;
	VkBufferImageCopy copy = {0};
	VkBuffer buffer;
	unsigned bytes;
	void *mapped;
	struct command *command;

	if (!level && images[id]->decoded_bytes) replace_texture(id);
	image = images[id];
	if (!image->image)
		create_image(id, formats[format], kind, levels, width, height, slices, 0);
	if (!data) return;
	bytes = format < 2 ? width * height * 4 : ((width + 3) / 4) * ((height + 3) / 4) * (format == 2 ? 8 : 16);
	if (format == 5) bytes = width * height;
	if (format == 6) bytes = width * height * 2;
	mapped = reserve(bytes * slices, &buffer, &copy.bufferOffset);
	memcpy(mapped, data, bytes * slices);
	copy.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
	copy.imageSubresource.layerCount = 1;
	copy.imageSubresource.mipLevel = level;
	copy.imageSubresource.baseArrayLayer = face;
	copy.imageOffset.x = x;
	copy.imageOffset.y = y;
	copy.imageExtent.width = width;
	copy.imageExtent.height = height;
	copy.imageExtent.depth = slices;
	if (image->layout != VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL || (!face && !level))
		transition(image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
	end_rendering();
	command = enqueue(upload_image);
	command->data.upload.source = buffer;
	command->data.upload.destination = image->image;
	command->data.upload.region = copy;
	if (driver_id == VK_DRIVER_ID_MESA_LLVMPIPE && !kind && format >= 2 && format <= 4 && level + 1 == levels)
		decode_texture(id, formats[format]);
}

static void generate_mips(struct image *image, unsigned first)
{
	unsigned w = SDL_max(1, image->size.width >> (first - 1));
	unsigned h = SDL_max(1, image->size.height >> (first - 1));
	unsigned level;

	for (level = first; level < image->range.levelCount; level++)
	{
		VkImageSubresourceRange range = image->range;
		VkImageBlit b = blit_region(w, h, SDL_max(1, w / 2), SDL_max(1, h / 2));

		range.baseMipLevel = b.srcSubresource.mipLevel = level - 1;
		range.levelCount = 1;
		b.dstSubresource.mipLevel = level;
		barrier(image, range, image->layout, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
		record_commands(frame);
		vkCmdBlitImage(commands, image->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
			image->image, image->layout, 1, &b, VK_FILTER_LINEAR);
		barrier(image, range, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, image->layout);
		w = b.dstOffsets[1].x;
		h = b.dstOffsets[1].y;
	}
}

void vulkan_mipmap(unsigned id)
{
	generate_mips(images[id], 1);
}

/* The game can render successive levels to separate surfaces. Keep
those pixels and generate only the levels below the last one it drew. */
unsigned vulkan_target_mips(const unsigned *ids, unsigned levels, unsigned width, unsigned height)
{
	struct image *base = images[ids[0]], *texture;
	struct mip_chain *chain;
	unsigned i, count;

	if (levels < 2 || levels > SDL_arraysize(chain->written) ||
		!(SDL_max(width, height) >> (levels - 1))) return ids[0];
	for (count = 0; count < levels; count++)
	{
		struct image *source = images[ids[count]];

		if (!source || source->range.aspectMask != VK_IMAGE_ASPECT_COLOR_BIT ||
			source->size.width != SDL_max(1, width >> count) ||
			source->size.height != SDL_max(1, height >> count)) break;
	}
	if (!count) return ids[0];
	for (chain = base->mips; chain; chain = chain->next)
		if (images[chain->texture]->range.levelCount == levels) break;
	if (!chain)
	{
		chain = SDL_calloc(1, sizeof(*chain));
		if (!chain) resource_failure("rendered mip levels", levels);
		chain->next = base->mips;
		base->mips = chain;
		chain->texture = vulkan_texture();
		create_image(chain->texture, COLOUR, 0, levels, width, height, 1, 0);
	}
	for (i = 0; i < count && i < chain->rendered; i++)
		if (chain->written[i] != images[ids[i]]->written) break;
	if (i == count && count == chain->rendered) return chain->texture;
	texture = images[chain->texture];
	transition(texture, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
	for (; i < count; i++)
	{
		struct image *source = images[ids[i]];
		unsigned w = source->size.width, h = source->size.height;
		VkImageBlit region = blit_region(w, h, w, h);

		region.dstSubresource.mipLevel = i;
		transition(source, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
		queue_blit(source->image, texture->image, &region);
		chain->written[i] = source->written;
	}
	chain->rendered = count;
	generate_mips(texture, count);
	return chain->texture;
}

/* ---------- pipelines and draws */

/* Keep driver data out of the GL program files. Reject a partial write
   or a different driver before handing the bytes back to Vulkan. */
#define PIPELINE_CACHE_LIMIT (64u * 1024 * 1024)

struct cache_file
{
	uint32_t driver, version, bytes, checksum;
};

static void *read_cache_file(const char *path, unsigned version, size_t maximum, size_t *bytes)
{
	struct cache_file file;
	SDL_IOStream *stream = SDL_IOFromFile(path, "rb");
	void *data = NULL;

	if (!stream) return NULL;
	if (SDL_ReadIO(stream, &file, sizeof(file)) == sizeof(file) &&
		file.driver == driver_id && file.version == version && file.bytes && file.bytes <= maximum &&
		SDL_GetIOSize(stream) == (Sint64)(sizeof(file) + file.bytes))
	{
		data = SDL_malloc(file.bytes);
		if (data && SDL_ReadIO(stream, data, file.bytes) == file.bytes &&
			SDL_crc32(0, data, file.bytes) == file.checksum)
			*bytes = file.bytes;
		else
		{
			SDL_free(data);
			data = NULL;
		}
	}
	SDL_CloseIO(stream);
	return data;
}

/* Called once, before the first game pipeline. The driver's internal
   synchronisation also covers the decal compiler. */
void vulkan_open_cache(const char *root)
{
	VkPipelineCacheCreateInfo info = { VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO };
	const VkPipelineCacheHeaderVersionOne *header = &pipeline_cache.header;
	VkResult result;
	char *directory;

	if (pipeline_cache.path || !root || !*root) return;
	if (SDL_asprintf(&directory, "%s/shader_cache", root) < 0) return;
	if (SDL_CreateDirectory(directory))
		SDL_asprintf(&pipeline_cache.path, "%s/vulkan-%x-%x.bin", directory, header->vendorID, header->deviceID);
	SDL_free(directory);
	if (!pipeline_cache.path) return;
	info.pInitialData = read_cache_file(pipeline_cache.path, pipeline_cache.driver_version,
		PIPELINE_CACHE_LIMIT, &info.initialDataSize);
	if (info.pInitialData && (info.initialDataSize < sizeof(*header) || SDL_memcmp(info.pInitialData, header, sizeof(*header))))
	{
		SDL_free((void *)info.pInitialData);
		info.pInitialData = NULL;
		info.initialDataSize = 0;
	}
	result = vkCreatePipelineCache(device, &info, NULL, &pipeline_cache.handle);
	SDL_free((void *)info.pInitialData);
	if (result == VK_ERROR_DEVICE_LOST) failure("vkCreatePipelineCache", result);
	if (result != VK_SUCCESS && info.initialDataSize)
	{
		info.initialDataSize = 0;
		info.pInitialData = NULL;
		result = vkCreatePipelineCache(device, &info, NULL, &pipeline_cache.handle);
		if (result == VK_ERROR_DEVICE_LOST) failure("vkCreatePipelineCache", result);
	}
	if (result != VK_SUCCESS)
	{
		pipeline_cache.handle = VK_NULL_HANDLE;
		platform_log("Vulkan: pipeline cache unavailable (%d)", result);
	}
	else platform_log("Vulkan: opened pipeline cache with %u bytes", (unsigned)info.initialDataSize);
}

static int write_cache_file(const char *path, unsigned version, const void *data, size_t bytes)
{
	struct cache_file file;
	SDL_IOStream *stream;
	char *temporary;
	int saved = 0;

	if (SDL_asprintf(&temporary, "%s.%llu.tmp", path,
			(unsigned long long)SDL_GetPerformanceCounter()) >= 0)
	{
		file.driver = driver_id;
		file.version = version;
		file.bytes = (uint32_t)bytes;
		file.checksum = SDL_crc32(0, data, bytes);
		stream = SDL_IOFromFile(temporary, "wb");
		if (stream)
		{
			saved = SDL_WriteIO(stream, &file, sizeof(file)) == sizeof(file) &&
				SDL_WriteIO(stream, data, bytes) == bytes;
			saved = SDL_CloseIO(stream) && saved && SDL_RenamePath(temporary, path);
			if (!saved) SDL_RemovePath(temporary);
		}
		SDL_free(temporary);
	}
	if (!saved) platform_log("Vulkan: cannot save %s: %s", path, SDL_GetError());
	return saved;
}

static void write_pipeline_cache(void)
{
	size_t bytes = 0;
	void *data;

	if (vkGetPipelineCacheData(device, pipeline_cache.handle, &bytes, NULL) != VK_SUCCESS ||
		bytes <= sizeof(pipeline_cache.header) || bytes > PIPELINE_CACHE_LIMIT) return;
	data = SDL_malloc(bytes);
	if (!data) return;
	if (vkGetPipelineCacheData(device, pipeline_cache.handle, &bytes, data) == VK_SUCCESS &&
		bytes > sizeof(pipeline_cache.header))
		write_cache_file(pipeline_cache.path, pipeline_cache.driver_version, data, bytes);
	SDL_free(data);
}

static VkResult create_pipeline(struct pipeline *entry, unsigned size, unsigned bytes, enum pipeline_kind kind)
{
	static const VkDynamicState dynamic[] = { VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR,
		VK_DYNAMIC_STATE_DEPTH_BIAS, VK_DYNAMIC_STATE_BLEND_CONSTANTS, VK_DYNAMIC_STATE_STENCIL_COMPARE_MASK,
		VK_DYNAMIC_STATE_STENCIL_WRITE_MASK, VK_DYNAMIC_STATE_STENCIL_REFERENCE,
		VK_DYNAMIC_STATE_STENCIL_TEST_ENABLE, VK_DYNAMIC_STATE_STENCIL_OP };
	VkPipelineDynamicStateCreateInfo states = { VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO };
	VkPipelineVertexInputStateCreateInfo input = { VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO };
	VkPipelineInputAssemblyStateCreateInfo assembly = { VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO };
	VkPipelineViewportStateCreateInfo viewport = { VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO };
	VkPipelineRasterizationStateCreateInfo raster = { VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO };
	VkPipelineRasterizationProvokingVertexStateCreateInfoEXT provoking = {
		VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_PROVOKING_VERTEX_STATE_CREATE_INFO_EXT };
	VkPipelineMultisampleStateCreateInfo samples = { VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO };
	VkPipelineDepthStencilStateCreateInfo z = { VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO };
	VkPipelineColorBlendStateCreateInfo blend = { VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO };
	VkPipelineRenderingCreateInfo render = { VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO };
	VkGraphicsPipelineCreateInfo info = { VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO };
	VkPipelineColorBlendAttachmentState attachment = {0};
	VkPipelineColorBlendAttachmentState surfaces[2];
	VkFormat surface_formats[2];
	VkPipelineShaderStageCreateInfo stages[2] = {0};
	VkVertexInputAttributeDescription attributes[DRAW_ATTRIBUTES] = {0};
	VkVertexInputBindingDescription binding[DRAW_ATTRIBUTES] = {0};
	VkFormat format = screen_formats[entry->key.format];
	const struct vulkan_pipeline *key = &entry->key;
	VkSpecializationMapEntry words[SDL_max(SDL_arraysize(entry->instructions), SDL_arraysize(entry->program))];
	VkSpecializationInfo fragment_info, vertex_info;
	unsigned i;

	for (i = 0; i < DRAW_ATTRIBUTES; i++)
	{
		attributes[i].location = i;
		if (key->layout.count)
		{
			attributes[i].binding = key->layout.attribute[i].binding;
			attributes[i].format = key->layout.attribute[i].format;
			attributes[i].offset = key->layout.attribute[i].offset;
		}
		else
		{
			attributes[i].format = VK_FORMAT_R32G32B32A32_SFLOAT;
			attributes[i].offset = i * 16;
		}
	}
	input.vertexBindingDescriptionCount = key->layout.count ? key->layout.count : 1;
	for (i = 0; i < input.vertexBindingDescriptionCount; i++)
	{
		binding[i].binding = i;
		binding[i].stride = key->layout.count ? key->layout.stride[i] : sizeof(struct draw_vertex);
	}
	input.pVertexBindingDescriptions = binding;
	input.vertexAttributeDescriptionCount = kind == game_pipeline ? DRAW_ATTRIBUTES : 4;
	input.pVertexAttributeDescriptions = attributes;
	assembly.topology = key->topology;
	viewport.viewportCount = viewport.scissorCount = 1;
	raster.lineWidth = 1;
	/* On llvmpipe the provoking vertex affects interpolation even
	for smooth coordinates. GL uses the last vertex. */
	if (provoking_vertex_last)
	{
		provoking.provokingVertexMode = VK_PROVOKING_VERTEX_MODE_LAST_VERTEX_EXT;
		raster.pNext = &provoking;
	}
	raster.cullMode = key->cull;
	raster.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
	raster.depthBiasEnable = VK_TRUE;
	samples.rasterizationSamples = key->samples ? key->samples : VK_SAMPLE_COUNT_1_BIT;
	z.depthTestEnable = key->depth;
	z.depthWriteEnable = key->write;
	z.depthCompareOp = key->compare;
	attachment.colorWriteMask = key->colour;
	attachment.blendEnable = key->blend;
	attachment.srcColorBlendFactor = attachment.srcAlphaBlendFactor = key->source;
	attachment.dstColorBlendFactor = attachment.dstAlphaBlendFactor = key->destination;
	attachment.colorBlendOp = attachment.alphaBlendOp = key->operation;
	blend.attachmentCount = 1;
	blend.pAttachments = &attachment;
	states.dynamicStateCount = SDL_arraysize(dynamic);
	states.pDynamicStates = dynamic;
	stages[0].sType = stages[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
	stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
	stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
	stages[0].module = vertex;
	stages[1].module = fragment;
	/* Only DOT_ZW writes fragment depth. Keep the ordinary pipeline
	eligible for early depth testing, as in the GL pixel shader. */
	for (i = 1; i < 4; i++)
		if (((entry->program[1] >> (5 * i)) & 31) == 10) stages[1].module = fragment_depth;
	for (i = 0; i < SDL_arraysize(words); i++)
	{
		words[i].constantID = i;
		words[i].offset = i * sizeof(uint32_t);
		words[i].size = sizeof(uint32_t);
	}
	vertex_info.dataSize = sizeof(uint32_t) + bytes;
	vertex_info.mapEntryCount = vertex_info.dataSize / sizeof(uint32_t);
	vertex_info.pMapEntries = words;
	vertex_info.pData = entry->instructions;
	stages[0].pSpecializationInfo = &vertex_info;
	fragment_info.mapEntryCount = size / sizeof(uint32_t);
	fragment_info.pMapEntries = words;
	fragment_info.dataSize = size;
	fragment_info.pData = entry->program;
	stages[1].pSpecializationInfo = &fragment_info;
	stages[0].pName = stages[1].pName = "main";
	render.colorAttachmentCount = 1;
	render.pColorAttachmentFormats = &format;
	if (key->attached) render.depthAttachmentFormat = render.stencilAttachmentFormat = depth_format;
	info.pNext = &render;
	info.layout = layout;
	info.stageCount = 2;
	if (kind == post_pipeline)
	{
		stages[0].module = post_vertex;
		stages[0].pSpecializationInfo = NULL;
		stages[1].module = entry->program[0] == post_resolve_depth ? resolve_fragment :
			(entry->program[0] == post_average || entry->program[0] == post_average_present) ?
				average_fragment : post_fragment;
		input.vertexBindingDescriptionCount = input.vertexAttributeDescriptionCount = 0;
	}
	else if (kind == game_pipeline && key->surface)
	{
		stages[1].module = surface_fragment;
		surface_formats[0] = format;
		surface_formats[1] = VK_FORMAT_R8_UNORM;
		surfaces[0] = surfaces[1] = attachment;
		render.pColorAttachmentFormats = surface_formats;
		blend.pAttachments = surfaces;
		render.colorAttachmentCount = blend.attachmentCount = 2;
	}
	else if (kind == projector_pipeline)
	{
		stages[0].module = projector_vertex;
		stages[1].module = projector_fragment;
		/* Only the exit faces of the sun volume need depth clamping.
		   Without it the far plane could cut away the whole receiver. */
		raster.depthClampEnable = key->depth;
		vertex_info.pData = &raster.depthClampEnable;
		input.vertexBindingDescriptionCount = input.vertexAttributeDescriptionCount = 0;
	}
	else if (kind != game_pipeline)
	{
		stages[0].module = shadow_vertex;
		stages[1].module = shadow_fragment;
		if (kind == sky_visible || kind == sky_hidden)
		{
			stages[1].module = sky_fragment;
			format = VK_FORMAT_R32_SFLOAT;
		}
		else
		{
			stages[1].pSpecializationInfo = NULL;
			info.stageCount = kind == shadow_cutout || kind == spot_cutout ? 2 : 1;
			blend.attachmentCount = render.colorAttachmentCount = 0;
		}
		render.depthAttachmentFormat = kind == spot_opaque || kind == spot_cutout ? SPOT_DEPTH : VK_FORMAT_D32_SFLOAT;
		render.stencilAttachmentFormat = VK_FORMAT_UNDEFINED;
	}
	info.pStages = stages;
	info.pVertexInputState = &input;
	info.pInputAssemblyState = &assembly;
	info.pViewportState = &viewport;
	info.pRasterizationState = &raster;
	if (kind == game_pipeline && key->coverage)
		stages[1].module = key->surface ? coverage_surface :
			stages[1].module == fragment_depth ? coverage_depth : coverage_fragment;
	info.pMultisampleState = &samples;
	info.pDepthStencilState = &z;
	info.pColorBlendState = &blend;
	info.pDynamicState = &states;
	if (kind == game_pipeline && entry->cache_only)
		info.flags |= VK_PIPELINE_CREATE_FAIL_ON_PIPELINE_COMPILE_REQUIRED_BIT;
	return vkCreateGraphicsPipelines(device, pipeline_cache.handle, 1, &info, NULL, &entry->handle);
}

/* Mesa's GL path rounds before wrapping a power-of-two axis. Its
Vulkan path wraps first. Only linear repeat needs the subtexel correction. */
static unsigned repeat_axes(const struct vulkan_draw *draw)
{
	unsigned i, mask = 0;

	for (i = 0; i < 4; i++)
	{
		const struct image *image = images[draw->texture[i]];
		const struct vulkan_sampler *sampler = &draw->sampler[i];

		if (!image || image->kind || !sampler->min || !sampler->mag) continue;
		if (sampler->address[0] == VK_SAMPLER_ADDRESS_MODE_REPEAT && !(image->size.width & (image->size.width - 1)))
			mask |= 1u << (2 * i);
		if (sampler->address[1] == VK_SAMPLER_ADDRESS_MODE_REPEAT && !(image->size.height & (image->size.height - 1)))
			mask |= 2u << (2 * i);
	}
	return mask;
}

static struct pipeline *find_pipeline(const struct vulkan_pipeline *key, const struct draw_state *state,
	unsigned vertex_flags, unsigned features)
{
	struct pipeline *entry;
	const unsigned char *program = (const unsigned char *)state + offsetof(struct draw_state, modes);
	unsigned bytes = state->length > VULKAN_SHORT_PROGRAM ? 0 : state->length * sizeof(state->program[0]);
	unsigned count = SDL_min(state->stages & 255, SDL_arraysize(state->combiner));
	unsigned size = offsetof(struct draw_state, combiner) - offsetof(struct draw_state, modes) +
		count * sizeof(state->combiner[0]);

	/* Hash the fields that vary most. Compare the whole description and
	the active program before using any pipeline in the bucket. */
	unsigned hash = state->abcd ^ state->modes ^ (count ? state->combiner[0][0] : 0) ^ (key->layout.stride[0] << 12) ^
		(key->source << 4) ^ key->destination ^ (key->colour << 8) ^ (key->topology << 16);
	unsigned slot = (hash * 2654435761u) >> 24;

	for (entry = pipelines[slot]; entry; entry = entry->next)
		if (entry->instructions[0] == vertex_flags && entry->program[0] == features && !memcmp(key, &entry->key, sizeof(*key)) &&
			!memcmp(program, entry->program + 1, size) && !memcmp(state->program, entry->instructions + 1, bytes))
			return entry;
	entry = SDL_calloc(1, sizeof(*entry));
	if (!entry) resource_failure("pipeline", 1);
	entry->key = *key;
	entry->program[0] = features;
	memcpy(entry->program + 1, program, size);
	entry->instructions[0] = vertex_flags;
	memcpy(entry->instructions + 1, state->program, bytes);
	entry->pixel_bytes = sizeof(uint32_t) + size;
	entry->vertex_bytes = bytes;
	entry->next = pipelines[slot];
	pipelines[slot] = entry;
	return entry;
}

static int SDLCALL compile_game_pipeline(void *data)
{
	struct pipeline *entry = data;
	VkResult result = create_pipeline(entry, entry->pixel_bytes, entry->vertex_bytes, game_pipeline);

	/* Compile only the misses while the loading screen is still up. */
	if (entry->cache_only && result == VK_PIPELINE_COMPILE_REQUIRED)
	{
		entry->cache_only = 0;
		result = create_pipeline(entry, entry->pixel_bytes, entry->vertex_bytes, game_pipeline);
	}
	if (result != VK_SUCCESS)
	{
		entry->cache_only = 0;
		entry->handle = VK_NULL_HANDLE;
	}
	return result;
}

static void finish_pipeline(struct pipeline *entry)
{
	unsigned i;
	int result;

	SDL_WaitThread(entry->compiler, &result);
	if (result == VK_ERROR_DEVICE_LOST) failure("vkCreateGraphicsPipelines on the compiler thread", result);
	entry->compiler = NULL;
	for (i = 0; i < SDL_arraysize(pipeline_jobs); i++)
		if (pipeline_jobs[i] == entry) pipeline_jobs[i] = NULL;
}

/* Use the same two compiler slots for loading and for the other
   decal blends. During play never wait for a speculative variant. */
static void prepare_game_pipeline(struct pipeline *entry, int loading)
{
	unsigned i;

	if (entry->compiler || entry->handle) return;
	entry->prepared = loading;
	for (i = 0; i < SDL_arraysize(pipeline_jobs); i++)
	{
		if (pipeline_jobs[i] && SDL_GetThreadState(pipeline_jobs[i]->compiler) == SDL_THREAD_COMPLETE)
			finish_pipeline(pipeline_jobs[i]);
		if (pipeline_jobs[i]) continue;
		entry->compiler = SDL_CreateThread(compile_game_pipeline, "Vulkan pipeline", entry);
		if (!entry->compiler) break;
		pipeline_jobs[i] = entry;
		return;
	}
	if (loading && compile_game_pipeline(entry) == VK_ERROR_DEVICE_LOST)
		failure("vkCreateGraphicsPipelines during loading", VK_ERROR_DEVICE_LOST);
}

void vulkan_finish_preparation(void)
{
	unsigned i;

	for (i = 0; i < SDL_arraysize(pipeline_jobs); i++)
		if (pipeline_jobs[i]) finish_pipeline(pipeline_jobs[i]);
}

/* _rasterizer_decals_draw uses the same geometry for additive, multiply
and double multiply decals. Prepare the other two blend functions before
the first impact needs them. Only a full pipeline match can use a result. */
static void prepare_decals(const struct vulkan_pipeline *key, const struct draw_state *state,
	unsigned vertex_flags, unsigned features)
{
	static const struct
	{
		unsigned colour, source, destination, rgb0, rgb1, alpha1;
	} modes[] = {
		{7, VK_BLEND_FACTOR_ONE, VK_BLEND_FACTOR_ONE, 0x08040000, 0x340c0000, 0},
		{15, VK_BLEND_FACTOR_DST_COLOR, VK_BLEND_FACTOR_ZERO, 0x28240820, 0x340c1420, 0x341c1420},
		{15, VK_BLEND_FACTOR_DST_COLOR, VK_BLEND_FACTOR_SRC_COLOR, 0xa8240820, 0x340c14a0, 0x341c14a0}
	};
	struct vulkan_pipeline blend = *key;
	struct draw_state shader = *state;
	unsigned i;

	for (i = 0; i < SDL_arraysize(modes); i++)
	{
		struct pipeline *entry;

		blend.colour = modes[i].colour;
		blend.source = modes[i].source;
		blend.destination = modes[i].destination;
		shader.combiner[0][0] = modes[i].rgb0;
		shader.combiner[1][0] = modes[i].rgb1;
		shader.combiner[1][2] = modes[i].alpha1;
		entry = find_pipeline(&blend, &shader, vertex_flags, features);
		prepare_game_pipeline(entry, 0);
	}
}

#include "prepare.inl"

static struct pipeline *select_pipeline(const struct vulkan_pipeline *key, const struct vulkan_state *uniform,
	const struct vulkan_draw *draw)
{
	const struct draw_state *state = &uniform->shader;
	unsigned i, features = uniform->alpha[3] | (uniform->alpha[0] ? 8 : 0);
	unsigned vertex_flags = SDL_min(state->length, VULKAN_SHORT_PROGRAM + 1);

	for (i = 0; i < 4; i++)
		if (uniform->border[i]) features |= 16u << i;
	/* llvmpipe's GL linker folds an unwritten texture W to one.
	The NVIDIA GL driver interpolates it before projection. */
	if (driver_id == VK_DRIVER_ID_MESA_LLVMPIPE)
	{
		features |= (uniform->formats[2] << 8) | (1u << 13) | (repeat_axes(draw) << 14);
	}
	else if (driver_id == VK_DRIVER_ID_NVIDIA_PROPRIETARY)
	{
		features |= 1u << 22;
		vertex_flags |= 1u << 21;
	}
	features |= uniform->lighting[0] << 23;
	features |= uniform->lighting[2] << 25;
	features |= draw->shadow_filter << 27;
	if (draw->spots)
	{
		features |= 1u << 29;
		if (!uniform->lighting[2]) vertex_flags |= 1u << 20;
	}
	if (uniform->lighting[0]) vertex_flags |= 1u << 18;
	else if (uniform->lighting[1]) vertex_flags |= 1u << 19;
	return find_pipeline(key, state, vertex_flags, features);
}

static unsigned use_coverage(const struct vulkan_pipeline *key, const struct vulkan_state *state)
{
	return key->samples > 1 && !key->blend && state->alpha[0] &&
		(state->alpha[1] == 1 || state->alpha[1] == 3 || state->alpha[1] == 4 || state->alpha[1] == 6);
}

void vulkan_prepare_material(struct vulkan_draw *draw, const struct vulkan_state *state, int hdr, int deep, unsigned samples)
{
	struct vulkan_pipeline *key = &draw->pipeline;
	struct pipeline *entry;

	key->format = screen_index(hdr ? HDR_COLOUR : deep ? DEEP_COLOUR : COLOUR);
	key->samples = samples ? samples : 1;
	key->coverage = use_coverage(key, state);
	entry = select_pipeline(key, state, draw);
	prepare_game_pipeline(entry, 1);
	record_pipeline(entry);
}

static VkPipeline get_pipeline(const struct vulkan_pipeline *key, const struct vulkan_state *uniform,
	const struct vulkan_draw *draw)
{
	const struct draw_state *state = &uniform->shader;
	struct pipeline *entry = select_pipeline(key, uniform, draw);

	if (entry->compiler) finish_pipeline(entry);
	if (!entry->handle)
	{
		CHECK(create_pipeline(entry, entry->pixel_bytes, entry->vertex_bytes, game_pipeline));
		if (key->blend && key->operation == VK_BLEND_OP_ADD && state->modes == 1 &&
			(state->stages == 2 || state->stages == 3) && state->abcd == 0xc && state->efg == 0x1c00 &&
			state->combiner[0][1] == 0xc00 && state->combiner[1][1] == 0xc00 && state->combiner[1][3] == 0xc00)
			prepare_decals(key, state, entry->instructions[0], entry->program[0]);
	}
	entry->prepared = 0;
	record_pipeline(entry);
	return entry->handle;
}

int vulkan_custom_border(void)
{
	return custom_border;
}

static VkSampler get_sampler(const struct vulkan_sampler *key)
{
	VkSamplerCreateInfo info = { VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO };
	VkSamplerCustomBorderColorCreateInfoEXT border;
	struct sampler *entry;

	unsigned slot = (key->address[0] + 5 * key->address[1] + 13 * key->min +
		19 * key->mag + 23 * key->mip + key->anisotropy) % SDL_arraysize(samplers);

	for (entry = samplers[slot]; entry; entry = entry->next)
		if (!memcmp(key, &entry->key, sizeof(*key))) return entry->handle;
	entry = SDL_calloc(1, sizeof(*entry));
	if (!entry) resource_failure("sampler", 1);
	entry->key = *key;
	entry->next = samplers[slot];
	samplers[slot] = entry;
	/* Desktop GL filters within the selected face. Blending neighbouring
	faces changes the light on the level's surfaces. */
	info.flags = VK_SAMPLER_CREATE_NON_SEAMLESS_CUBE_MAP_BIT_EXT;
	info.addressModeU = key->address[0];
	info.addressModeV = key->address[1];
	info.addressModeW = key->address[2];
	info.magFilter = key->mag;
	info.minFilter = key->min;
	info.mipmapMode = key->mip > 1;
	info.maxLod = key->mip ? VK_LOD_CLAMP_NONE : 0;
	info.minLod = SDL_min(key->minimum_lod, info.maxLod);
	info.borderColor = key->border;
	if (key->custom)
	{
		float *rgba = border.customBorderColor.float32;

		border.sType = VK_STRUCTURE_TYPE_SAMPLER_CUSTOM_BORDER_COLOR_CREATE_INFO_EXT;
		border.pNext = NULL;
		border.format = VK_FORMAT_UNDEFINED;
		rgba[0] = ((key->custom >> 16) & 255) / 255.0f;
		rgba[1] = ((key->custom >> 8) & 255) / 255.0f;
		rgba[2] = (key->custom & 255) / 255.0f;
		rgba[3] = (key->custom >> 24) / 255.0f;
		info.borderColor = VK_BORDER_COLOR_FLOAT_CUSTOM_EXT;
		info.pNext = &border;
	}
	info.anisotropyEnable = key->anisotropy > 1;
	info.maxAnisotropy = (float)SDL_max(key->anisotropy, 1);
	info.mipLodBias = key->bias == key->bias ? key->bias : 0;
	/* With anisotropy NVIDIA starts blending mip levels at the integer
	LOD in Vulkan. OpenGL centres the same blend on the half level.
	At 2x, 4x and 8x or more the blend spans 2/3, 4/7 and 1/2 of a
	level respectively. Delay its start by half the remaining width. */
	if (driver_id == VK_DRIVER_ID_NVIDIA_PROPRIETARY && info.anisotropyEnable &&
		info.mipmapMode == VK_SAMPLER_MIPMAP_MODE_LINEAR)
		info.mipLodBias -= key->anisotropy == 2 ? 1.0f / 6 : key->anisotropy == 4 ? 3.0f / 14 : 0.25f;
	/* llvmpipe's GL sampler rounds the bias in steps of 1/256. Even
	a single channel step in a ripple normal moves the reflected ray. */
	if (driver_id == VK_DRIVER_ID_MESA_LLVMPIPE && info.mipLodBias > -32768 && info.mipLodBias < 32768)
	{
		float bias = info.mipLodBias * 256;

		info.mipLodBias = (int)(bias + (bias < 0 ? -0.5f : 0.5f)) / 256.0f;
	}
	info.mipLodBias = SDL_clamp(info.mipLodBias, -max_lod_bias, max_lod_bias);
	CREATE(vkCreateSampler, info, entry->handle);
	return entry->handle;
}

static VkDescriptorSet draw_set(const struct vulkan_draw *draw, VkBuffer buffer, unsigned range)
{
	VkDescriptorSetAllocateInfo alloc = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO };
	VkDescriptorImageInfo textures[3][4] = {0};
	VkDescriptorImageInfo volumes[2] = {0};
	VkDescriptorImageInfo shadows[2] = {0};
	VkDescriptorImageInfo environment[6] = {0};
	VkDescriptorImageInfo nearest = {0};
	VkDescriptorImageInfo spots = {0};
	VkWriteDescriptorSet write[9] = {0};
	VkDescriptorSet set;
	VkDescriptorBufferInfo uniform = {0};
	struct binding_key key = {0};
	struct image *sampled[4], *feedback = NULL;
	struct binding *entry;
	unsigned hash = 0;
	struct descriptors *sets, **link;
	unsigned i, j;

	key.range = uniform.range = range;
	key.buffer = uniform.buffer = buffer;
	for (i = 0; i < 4; i++)
	{
		struct image *image = images[draw->texture[i]];

		if (image && (!image->image || image->range.aspectMask == BOTH))
			image = NULL;
		/* The draw reads the pixels from before it started. Copy once
		for all stages that sample the active colour attachment. */
		if (image && image == colour)
		{
			if (!feedback)
			{
				if (!image->feedback)
				{
					image->feedback = vulkan_texture();
					create_image(image->feedback, image->format, 0, 1, image->size.width, image->size.height, 1, 0);
				}
				vulkan_copy(draw->texture[i], image->feedback, 0);
				feedback = images[image->feedback];
			}
			image = feedback;
		}
		sampled[i] = image;
		if (image)
		{
			transition(image, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
			key.views[i] = image->view;
		}
		key.samplers[i] = get_sampler(&draw->sampler[i]);
		hash = hash * 31 + draw->texture[i];
	}
	for (i = 0; i < 2; i++)
	{
		struct image *image = images[draw->volume[i]];
		if (image)
		{
			transition(image, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
			key.volumes[i] = image->view;
			hash = hash * 31 + draw->volume[i];
		}
		image = images[draw->shadow[i]];
		if (image)
		{
			transition(image, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
			key.shadows[i] = image->view;
			hash = hash * 31 + draw->shadow[i];
		}
		image = images[draw->environment[i]];
		if (image)
		{
			transition(image, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
			if (image->samples > 1 && image->format == depth_format)
			{
				/* The resolve uses both descriptor arrays as multisample
				   views. Their unused slots must have the same type. */
				for (j = 0; j < SDL_arraysize(key.shadows); j++) key.shadows[j] = image->faces[0];
				for (j = 0; j < SDL_arraysize(key.environment); j++) key.environment[j] = image->faces[1];
			}
			else if (image->samples > 1)
			{
				for (j = 0; j < SDL_arraysize(key.environment); j++) key.environment[j] = image->view;
			}
			else key.environment[i] = image->view;
			hash = hash * 31 + draw->environment[i];
		}
	}
	if (draw->sun)
		for (i = 0; i < 4; i++)
		{
			unsigned id = draw->sun->maps[i];
			struct image *image = images[id];
			if (!image) continue;
			transition(image, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
			key.environment[i + 2] = image->view;
			hash = hash * 31 + id;
		}
	if (draw->spots)
	{
		struct image *image = images[draw->spots];
		transition(image, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
		key.spots = image->view;
		hash = hash * 31 + draw->spots;
	}
	for (i = 0; i < 8; i++)
	{
		entry = &frame->bindings[(hash + i) % SET_CACHE_SIZE];
		if (!entry->set) break;
		if (!memcmp(&key, &entry->key, sizeof(key))) return entry->set;
	}
	for (i = 0; i < 4; i++)
	{
		struct image *image = sampled[i];

		for (j = 0; j < 3; j++)
		{
			textures[j][i].imageView = image && image->kind == j ? image->view : images[white[j]]->view;
			textures[j][i].imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
			textures[j][i].sampler = key.samplers[i];
		}
	}
	for (i = 0; i < 2; i++)
	{
		static const struct vulkan_sampler linear = {
			{ VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
				VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE }, VK_FILTER_LINEAR, VK_FILTER_LINEAR
		};
		volumes[i].imageView = key.volumes[i] ? key.volumes[i] : images[white[1]]->view;
		volumes[i].imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
		volumes[i].sampler = get_sampler(&linear);
		shadows[i].imageView = key.shadows[i] ? key.shadows[i] : images[white[2]]->view;
		shadows[i].imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
	}
	for (i = 0; i < SDL_arraysize(environment); i++)
	{
		environment[i].imageView = key.environment[i] ? key.environment[i] : images[white[0]]->view;
		environment[i].imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
	}
	/* Keep the full pool at the head so begin_frame sees it even
	   when this draw needs another pool before the frame ends. */
	link = &frame->sets;
	while (*link && (*link)->used == SET_COUNT) link = &(*link)->next;
	sets = *link;
	if (!sets)
	{
		VkDescriptorPoolSize counts[] = { { VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, SET_COUNT * 14 },
			{ VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, SET_COUNT * 9 },
			{ VK_DESCRIPTOR_TYPE_SAMPLER, SET_COUNT },
			{ VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, SET_COUNT } };
		VkDescriptorPoolCreateInfo info = { VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO };

		sets = SDL_calloc(1, sizeof(*sets));
		if (!sets) resource_failure("descriptors", 1);
		*link = sets;
		info.maxSets = SET_COUNT;
		info.poolSizeCount = SDL_arraysize(counts);
		info.pPoolSizes = counts;
		CREATE(vkCreateDescriptorPool, info, sets->pool);
	}
	set = sets->handles[sets->used];
	if (!set)
	{
		alloc.descriptorPool = sets->pool;
		alloc.descriptorSetCount = 1;
		alloc.pSetLayouts = &bindings;
		CHECK(vkAllocateDescriptorSets(device, &alloc, &set));
		sets->handles[sets->used] = set;
		if (statistics) allocated_sets++;
	}
	sets->used++;
	entry->key = key;
	entry->set = set;
	for (i = 0; i < 4; i++)
	{
		write[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
		write[i].dstSet = set;
		write[i].dstBinding = i;
		write[i].descriptorType = i == 3 ? VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC : VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
		write[i].descriptorCount = i == 3 ? 1 : 4;
		if (i == 3) write[i].pBufferInfo = &uniform;
		else write[i].pImageInfo = textures[i];
	}
	write[4] = write[1];
	write[4].dstBinding = 4;
	write[4].descriptorCount = 2;
	write[4].pImageInfo = volumes;
	write[5] = write[4];
	write[5].dstBinding = 5;
	write[5].descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
	write[5].pImageInfo = shadows;
	write[6] = write[5];
	write[6].dstBinding = 6;
	write[6].descriptorCount = SDL_arraysize(environment);
	write[6].pImageInfo = environment;
	spots.imageView = key.spots ? key.spots : images[white[0]]->faces[0];
	spots.imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
	write[7] = write[6];
	write[7].dstBinding = 7;
	write[7].descriptorCount = 1;
	write[7].pImageInfo = &spots;
	nearest.sampler = get_sampler(&(const struct vulkan_sampler){0});
	write[8] = write[7];
	write[8].dstBinding = 8;
	write[8].descriptorType = VK_DESCRIPTOR_TYPE_SAMPLER;
	write[8].pImageInfo = &nearest;
	vkUpdateDescriptorSets(device, SDL_arraysize(write), write, 0, NULL);
	return set;
}

int vulkan_vertex_format(unsigned format)
{
	if (!format || format >= SDL_arraysize(vertex_formats)) return 0;
	if (!vertex_formats[format])
	{
		VkFormatProperties properties;

		vkGetPhysicalDeviceFormatProperties(gpu, format, &properties);
		vertex_formats[format] = (properties.bufferFeatures & VK_FORMAT_FEATURE_VERTEX_BUFFER_BIT) ? 1 : 2;
	}
	return vertex_formats[format] == 1;
}

/* An unchanged write generation is sufficient only for the same watched
range. Compare the bytes for dynamic streams and reused addresses. */
unsigned vulkan_stream(unsigned slot, const void *source, unsigned bytes, unsigned generation)
{
	struct geometry_cache *cache = &frame->geometry;
	unsigned hash = (((uintptr_t)source >> 2) ^ bytes) * 2654435761u;
	struct geometry_range *range = NULL;
	unsigned char *mapped;

	if (bytes <= GEOMETRY_BYTES && cache->copy)
	{
		unsigned i;

		/* Several draws can share one address or hash to the same slot.
		Look for a hit before recycling a range from an older recording. */
		for (i = 0; i < GEOMETRY_PROBES; i++)
		{
			struct geometry_range *entry = &cache->ranges[((hash >> 16) + i) % GEOMETRY_SLOTS];

			if (!entry->size)
			{
				/* A reclaimed entry can precede a hit in this probe chain. */
				if (!range || range->size != bytes) range = entry;
				if (!entry->recording) break;
				continue;
			}
			if (entry->size == bytes &&
				((generation && entry->generation == generation && entry->address == (uintptr_t)source) ||
				!memcmp(cache->copy + entry->offset, source, bytes)))
			{
				entry->address = (uintptr_t)source;
				entry->generation = generation;
				entry->recording = cache->recording;
				geometry[slot] = cache->buffer;
				geometry_offset[slot] = entry->offset;
				return 0;
			}
			if (entry->recording != cache->recording && (!range || entry->size == bytes))
				range = entry;
		}
		if (!range) goto stream;
		if (range->size != bytes)
		{
			unsigned best = cache->gap_count;
			unsigned size = (bytes + 3) & ~3u;

			/* Leave the larger gaps for meshes that cannot fit elsewhere. */
			for (i = 0; i < cache->gap_count; i++)
				if (cache->gaps[i].size >= size &&
					(best == cache->gap_count || cache->gaps[i].size < cache->gaps[best].size))
					best = i;
			if (best == cache->gap_count)
			{
				cache->full = 1;
				goto stream;
			}
			range->offset = cache->gaps[best].offset;
			range->size = bytes;
			cache->gaps[best].offset += size;
			cache->gaps[best].size -= size;
			if (!cache->gaps[best].size)
				cache->gaps[best] = cache->gaps[--cache->gap_count];
		}
		range->address = (uintptr_t)source;
		range->generation = generation;
		range->recording = cache->recording;
		geometry[slot] = cache->buffer;
		geometry_offset[slot] = range->offset;
		memcpy(cache->copy + range->offset, source, bytes);
		memcpy(cache->mapped + range->offset, source, bytes);
		return bytes;
	}
stream:
	mapped = reserve(bytes, &geometry[slot], &geometry_offset[slot]);
	memcpy(mapped, source, bytes);
	return bytes;
}

void vulkan_range(unsigned count, unsigned elements, int base)
{
	vertex_count = count;
	index_count = elements;
	base_vertex = base;
}

void *vulkan_vertices(unsigned count, unsigned stride, unsigned indices, uint16_t **out)
{
	unsigned bytes = count * stride;
	unsigned char *mapped = reserve(bytes + indices * sizeof(uint16_t), geometry, geometry_offset);

	vulkan_range(count, indices, 0);
	geometry[DRAW_ATTRIBUTES] = geometry[0];
	geometry_offset[DRAW_ATTRIBUTES] = geometry_offset[0] + bytes;
	*out = (uint16_t *)(mapped + bytes);
	return mapped;
}

static void record_draw(struct frame *slot, const struct recorded_draw *draw)
{
	VkCommandBuffer buffer = slot->commands;
	const struct raster_state *state = &draw->state;
	int first = draw->first;

	if (draw->pipeline) vkCmdBindPipeline(buffer, VK_PIPELINE_BIND_POINT_GRAPHICS, draw->pipeline);
	if (draw->set)
		vkCmdBindDescriptorSets(buffer, VK_PIPELINE_BIND_POINT_GRAPHICS, layout, 0, 1, &draw->set, 1, &draw->uniform);
	/* Every pipeline uses the same dynamic states. Their values persist
	until the next command buffer, even across render target changes. */
	if (first || memcmp(&slot->previous.viewport, &state->viewport, sizeof(state->viewport)))
	{
		VkRect2D rect;

		rect.offset.x = (int)state->viewport.x;
		rect.offset.y = (int)(state->viewport.y + SDL_min(0.f, state->viewport.height));
		rect.extent.width = (unsigned)state->viewport.width;
		rect.extent.height = (unsigned)(state->viewport.height < 0 ? -state->viewport.height : state->viewport.height);
		slot->previous.viewport = state->viewport;
		vkCmdSetViewport(buffer, 0, 1, &state->viewport);
		vkCmdSetScissor(buffer, 0, 1, &rect);
	}
	if (first || memcmp(slot->previous.blend, state->blend, sizeof(state->blend)))
	{
		memcpy(slot->previous.blend, state->blend, sizeof(state->blend));
		vkCmdSetBlendConstants(buffer, state->blend);
	}
	if (first || slot->previous.units != state->units || slot->previous.slope != state->slope)
	{
		slot->previous.units = state->units;
		slot->previous.slope = state->slope;
		vkCmdSetDepthBias(buffer, state->units, 0, state->slope);
	}
	/* A model can write the first-person mask or test it in the
	   world. Both use the same material pipeline prepared at load. */
	if (first || memcmp(&slot->previous.stencil, &state->stencil, sizeof(state->stencil)))
	{
		const struct vulkan_stencil_state *stencil = &state->stencil;

		slot->previous.stencil = *stencil;
		vkCmdSetStencilTestEnable(buffer, stencil->enabled);
		vkCmdSetStencilOp(buffer, VK_STENCIL_FACE_FRONT_AND_BACK, stencil->fail, stencil->pass,
			stencil->zfail, stencil->test);
	}
	if (first || slot->previous.read_mask != state->read_mask)
	{
		slot->previous.read_mask = state->read_mask;
		vkCmdSetStencilCompareMask(buffer, VK_STENCIL_FACE_FRONT_AND_BACK, state->read_mask);
	}
	if (first || slot->previous.write_mask != state->write_mask)
	{
		slot->previous.write_mask = state->write_mask;
		vkCmdSetStencilWriteMask(buffer, VK_STENCIL_FACE_FRONT_AND_BACK, state->write_mask);
	}
	if (first || slot->previous.reference != state->reference)
	{
		slot->previous.reference = state->reference;
		vkCmdSetStencilReference(buffer, VK_STENCIL_FACE_FRONT_AND_BACK, state->reference);
	}
	/* Meshes in one shadow stream can share both bindings. Other
	   draws can replace binding zero, even when they use several. */
	if (first) slot->indices = VK_NULL_HANDLE;
	if (first || draw->bindings != 1 || slot->vertices != draw->buffers[0] || slot->vertex_offset != draw->offsets[0])
	{
		vkCmdBindVertexBuffers(buffer, 0, draw->bindings, draw->buffers, draw->offsets);
		slot->vertices = draw->buffers[0];
		slot->vertex_offset = draw->offsets[0];
	}
	if (draw->queries) vkCmdBeginQuery(buffer, draw->queries, draw->query, VK_QUERY_CONTROL_PRECISE_BIT);
	if (draw->elements)
	{
		if (slot->indices != draw->indices)
		{
			vkCmdBindIndexBuffer(buffer, draw->indices, 0, VK_INDEX_TYPE_UINT16);
			slot->indices = draw->indices;
		}
		vkCmdDrawIndexed(buffer, draw->elements, 1, (unsigned)(draw->index_offset / sizeof(uint16_t)), draw->base, 0);
	}
	else vkCmdDraw(buffer, draw->vertices, 1, 0, 0);
	if (draw->queries) vkCmdEndQuery(buffer, draw->queries, draw->query);
}

static struct recorded_draw *queue_draw(VkPipeline pipeline, VkDescriptorSet set, VkDeviceSize offset)
{
	struct recorded_draw *item;

	item = &enqueue(draw_geometry)->data.draw;
	item->queries = VK_NULL_HANDLE;
	/* If a test overruns the pool, keep the previous result for its
	slot. The prefix alone would undercount the visible pixels. */
	if (active_test && active_test->queries == VISIBILITY_QUERIES) active_test = NULL;
	if (active_test)
	{
		item->queries = active_test->pool;
		item->query = active_test->queries++;
	}
	item->first = !bound_pipeline;
	item->pipeline = pipeline == bound_pipeline ? VK_NULL_HANDLE : pipeline;
	bound_pipeline = pipeline;
	if (statistics)
	{
		if (item->pipeline) pipeline_binds++;
		draws++;
	}
	item->set = set;
	item->uniform = (uint32_t)offset;
	return item;
}

/* The fence waits for the transfer. Make its writes visible to the
   CPU before reading the coherent mapping. */
static void copy_to_host(VkCommandBuffer buffer, VkImage image, VkImageLayout layout,
	VkBuffer destination, const VkBufferImageCopy *copy)
{
	VkMemoryBarrier barrier = { VK_STRUCTURE_TYPE_MEMORY_BARRIER };

	vkCmdCopyImageToBuffer(buffer, image, layout, destination, 1, copy);
	barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
	barrier.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
	vkCmdPipelineBarrier(buffer, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT,
		0, 1, &barrier, 0, NULL, 0, NULL);
}

#include "post.inl"
#include "shadow_cube.inl"

void vulkan_submit(const struct vulkan_draw *draw, const struct vulkan_state *state)
{
	VkBuffer buffer;
	VkDeviceSize offset;
	unsigned bytes = draw->sun ? sizeof(*state) : draw->spots ? offsetof(struct vulkan_state, sun) :
		offsetof(struct vulkan_state, spots);
	unsigned char *mapped = reserve(bytes, &buffer, &offset);
	unsigned tail = offsetof(struct vulkan_state, scale);
	VkDescriptorSet set;
	struct vulkan_pipeline key = draw->pipeline;
	struct recorded_draw *item;
	struct raster_state *raster;
	VkPipeline pipeline;

	/* Specialised instructions already live in the pipeline. The
	interpreter reads only the active words. Keep the std140 offsets. */
	memcpy(mapped, state, offsetof(struct draw_state, program) +
		(state->shader.length > VULKAN_SHORT_PROGRAM ? state->shader.length * sizeof(state->shader.program[0]) : 0));
	memcpy(mapped + tail, (const unsigned char *)state + tail, bytes - tail);
	set = draw_set(draw, buffer, bytes);
	key.attached = depth != NULL;
	key.format = screen_index(colour->format);
	key.surface = colour == surface_target;
	key.samples = sample_count(colour);
	key.coverage = use_coverage(&key, state);
	if (key.coverage) ((struct vulkan_state *)mapped)->alpha[3] = key.samples;
	if (key.colour) colour->written = ++target_write;
	begin_rendering();
	pipeline = get_pipeline(&key, state, draw);
	item = queue_draw(pipeline, set, offset);
	item->bindings = key.layout.count ? key.layout.count : 1;
	memcpy(item->buffers, geometry, item->bindings * sizeof(*geometry));
	memcpy(item->offsets, geometry_offset, item->bindings * sizeof(*geometry_offset));
	item->vertices = vertex_count;
	item->elements = index_count;
	if (index_count)
	{
		item->indices = geometry[DRAW_ATTRIBUTES];
		item->index_offset = geometry_offset[DRAW_ATTRIBUTES];
		item->base = base_vertex;
	}
	raster = &item->state;
	raster->viewport.x = (float)draw->viewport[0];
	raster->viewport.y = (float)draw->viewport[1] + draw->viewport[3];
	raster->viewport.width = (float)draw->viewport[2];
	raster->viewport.height = -(float)draw->viewport[3];
	raster->viewport.minDepth = draw->near_z;
	raster->viewport.maxDepth = draw->far_z;
	memcpy(raster->blend, draw->blend, sizeof(draw->blend));
	raster->units = draw->units;
	raster->slope = draw->slope;
	raster->read_mask = draw->read_mask;
	raster->write_mask = draw->write_mask;
	raster->stencil = draw->stencil;
	raster->reference = draw->reference;
}

/* ---------- shadow maps */

/* Classic shadows use the same separable filter and RGB write mask
as xgpu_post_shadow_blur. The two passes share one scratch image per
scale, including when several objects use different slots. */
static void shadow_pass(unsigned source, unsigned destination, float scale, int vertical)
{
	struct vulkan_draw draw = {0};
	struct vulkan_state state = {0};
	struct draw_vertex *vertices;
	uint16_t *indices;
	unsigned i;

	vulkan_bind(destination, 0);
	draw.viewport[2] = colour->size.width;
	draw.viewport[3] = colour->size.height;
	draw.far_z = 1;
	draw.pipeline.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
	draw.pipeline.colour = 7;
	draw.texture[0] = source;
	draw.sampler[0].min = draw.sampler[0].mag = VK_FILTER_LINEAR;
	draw.sampler[0].address[0] = draw.sampler[0].address[1] = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER;
	state.alpha[3] = 1u << 12;
	state.uv[0][0] = 1.0f / draw.viewport[2];
	state.uv[0][1] = 1.0f / draw.viewport[3];
	state.uv[1][vertical] = state.uv[0][vertical];
	state.uv[1][2] = scale;
	vertices = vulkan_vertices(3, sizeof(*vertices), 0, &indices);
	SDL_memset(vertices, 0, 3 * sizeof(*vertices));
	for (i = 0; i < 3; i++)
	{
		vertices[i].value[0][0] = i == 1 ? 3 : -1;
		vertices[i].value[0][1] = i == 2 ? 3 : -1;
		vertices[i].value[0][3] = 1;
	}
	vulkan_submit(&draw, &state);
}

int vulkan_shadow_blur(unsigned source, unsigned destination)
{
	struct image *from = images[source], *to = images[destination];
	unsigned scale, width, slot = 0;

	if (!from || !to || !from->shadow_scale) return 0;
	scale = to->shadow_scale;
	width = to->size.width;
	if (scale < 2 || scale > 8 || width != to->size.height || from->size.width != from->size.height ||
		(from->size.width != width && from->size.width != 2 * width)) return 0;
	while ((1u << slot) < scale) slot++;
	if (shadow_scratch[slot] && images[shadow_scratch[slot]]->size.width != width)
	{
		vulkan_delete(shadow_scratch[slot]);
		shadow_scratch[slot] = 0;
	}
	if (!shadow_scratch[slot])
	{
		shadow_scratch[slot] = vulkan_texture();
		create_image(shadow_scratch[slot], COLOUR, 0, 1, width, width, 1, 1);
	}
	if (from->size.width != width)
	{
		shadow_pass(source, destination, 0.5f, 0);
		source = destination;
	}
	shadow_pass(source, shadow_scratch[slot], (float)scale, 0);
	shadow_pass(shadow_scratch[slot], destination, (float)scale, 1);
	return 1;
}

/* ---------- presentation */

static void present_blit(struct frame *slot, VkImage destination);
static void present_draw(struct frame *slot, const struct present_image *destination);

static VkResult submit_frame(struct frame *slot, int clear_window)
{
	VkSubmitInfo submit = { VK_STRUCTURE_TYPE_SUBMIT_INFO };
	VkPipelineStageFlags wait = VK_PIPELINE_STAGE_TRANSFER_BIT;
	VkPresentInfoKHR present = { VK_STRUCTURE_TYPE_PRESENT_INFO_KHR };
	uint32_t index = UINT32_MAX;
	VkResult result, acquired = VK_SUCCESS;

	record_commands(slot);
	if (slot->back_buffer || clear_window)
	{
		acquired = vkAcquireNextImageKHR(device, chain, UINT64_MAX, slot->acquired, VK_NULL_HANDLE, &index);
		if (acquired == VK_ERROR_OUT_OF_DATE_KHR)
			index = UINT32_MAX;
		else if (acquired == VK_SUCCESS || acquired == VK_SUBOPTIMAL_KHR)
		{
			if (slot->window_count || clear_window)
			{
				wait = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
				present_draw(slot, &present_images[index]);
			}
			else present_blit(slot, present_images[index].image);
		}
		else
		{
			slot->failed_call = "vkAcquireNextImageKHR";
			return acquired;
		}
	}
	result = vkEndCommandBuffer(slot->commands);
	if (result != VK_SUCCESS)
	{
		slot->failed_call = "vkEndCommandBuffer";
		return result;
	}
	if (index != UINT32_MAX)
	{
		submit.waitSemaphoreCount = submit.signalSemaphoreCount = 1;
		submit.pWaitSemaphores = &slot->acquired;
		submit.pWaitDstStageMask = &wait;
		submit.pSignalSemaphores = &present_images[index].ready;
	}
	submit.commandBufferCount = 1;
	submit.pCommandBuffers = &slot->commands;
	result = vkQueueSubmit(queue, 1, &submit, slot->done);
	if (result != VK_SUCCESS)
	{
		slot->failed_call = "vkQueueSubmit";
		return result;
	}
	if (index == UINT32_MAX) return acquired;
	present.waitSemaphoreCount = present.swapchainCount = 1;
	present.pWaitSemaphores = &present_images[index].ready;
	present.pSwapchains = &chain;
	present.pImageIndices = &index;
	result = vkQueuePresentKHR(queue, &present);
	if (result != VK_SUCCESS) slot->failed_call = "vkQueuePresentKHR";
	return result == VK_SUCCESS ? acquired : result;
}

/* Acquire, submit and present on one thread in frame order. Each slot
   keeps its source image alive through the submission fence. */
static int SDLCALL present_loop(void *unused)
{
	unsigned next = 0;

	(void)unused;
#if defined(THREAD_POWER_THROTTLING_EXECUTION_SPEED) && defined(PROCESS_POWER_THROTTLING_EXECUTION_SPEED)
	draw_thread_speed(1);
#endif
	for (;;)
	{
		struct frame *slot;

		SDL_WaitSemaphore(present_start);
		if (stop_present) return 0;
		slot = present_queue[next];
		next = (next + 1) % MAX_FRAMES;
		slot->result = submit_frame(slot, 0);
		SDL_SignalSemaphore(present_done);
	}
}

static void check_present(struct frame *slot, VkResult result)
{
	if (result == VK_ERROR_OUT_OF_DATE_KHR) recreate = 1;
	else if (result == VK_SUBOPTIMAL_KHR) suboptimal = 1;
	else if (result != VK_SUCCESS)
	{
		char call[96];

		SDL_snprintf(call, sizeof(call), "Frame %u: %s", slot->number, slot->failed_call);
		failure(call, result);
	}
}

static void finish_present(unsigned keep)
{
	while (presenting)
	{
		if (!SDL_TryWaitSemaphore(present_done))
		{
			if (presenting <= keep) break;
			/* The driver can send a message to the window's owner. */
			while (!SDL_WaitSemaphoreTimeout(present_done, 2))
				if (SDL_IsMainThread()) SDL_PumpEvents();
		}
		check_present(present_queue[present_first], present_queue[present_first]->result);
		present_first = (present_first + 1) % MAX_FRAMES;
		presenting--;
	}
}

/* ---------- visibility tests */

void vulkan_visibility_begin(void)
{
	struct visibility_batch *batch;

	vulkan_visibility_read();
	if (pending_batches == SDL_arraysize(visibility)) return;
	batch = &visibility[(oldest_batch + pending_batches) % SDL_arraysize(visibility)];
	if (batch->count == VISIBILITY_QUERIES || batch->queries == VISIBILITY_QUERIES) return;
	if (!batch->count)
	{
		batch->frame = frame;
		end_rendering();
		enqueue(reset_queries)->data.queries = batch->pool;
	}
	active_test = batch;
}

void vulkan_visibility_end(unsigned slot, uint64_t number, float area)
{
	struct visibility_test *test;

	if (!active_test) return;
	test = &active_test->tests[active_test->count++];
	test->slot = slot;
	test->number = number;
	test->area = area;
	test->end = active_test->queries;
	active_test = NULL;
}

/* Let simulation overlap a late presentation. The first target, query
   or result in the next frame completes the read on the game thread. */
void vulkan_visibility_after_swap(unsigned *samples, uint64_t *counted)
{
	pending_samples = samples;
	pending_counts = counted;
	if (presenting <= 1 || !pending_batches) vulkan_visibility_read();
}

/* The shadow cache can reuse a completed face immediately. Save the
   other results for the swap that publishes them to the game. */
static int read_queries(struct visibility_batch *batch)
{
	unsigned results[VISIBILITY_QUERIES], i, query = 0;

	if (batch->ready) return 1;
	if (batch->frame)
	{
		VkResult status = vkGetFenceStatus(device, batch->frame->done);
		if (status == VK_NOT_READY) return 0;
		if (status != VK_SUCCESS) failure("vkGetFenceStatus for visibility queries", status);
	}
	if (batch->queries)
		CHECK(vkGetQueryPoolResults(device, batch->pool, 0, batch->queries,
			sizeof(results), results, sizeof(results[0]), 0));
	for (i = 0; i < batch->count; i++)
	{
		struct visibility_test *test = &batch->tests[i];
		unsigned total = 0;

		if (test->slot == UINT32_MAX)
		{
			unsigned slot = test->number % SDL_arraysize(shadow_results);

			while (query < test->end) total |= results[query++];
			if (shadow_results[slot].number == test->number)
				shadow_results[slot].visible = total != 0;
		}
		else
		{
			while (query < test->end) total += results[query++];
			test->samples = test->area > 1 ? (unsigned)(total / test->area + 0.5f) : total;
		}
	}
	batch->ready = 1;
	return 1;
}

int vulkan_shadow_result(unsigned query)
{
	unsigned slot = query % SDL_arraysize(shadow_results), i;

	vulkan_visibility_read();
	if (!query || shadow_results[slot].number != query) return 1;
	for (i = 0; i < pending_batches && shadow_results[slot].visible == 2; i++)
		if (!read_queries(&visibility[(oldest_batch + i) % SDL_arraysize(visibility)])) break;
	return shadow_results[slot].visible;
}

/* Publish older batches in draw order. Leave the game's tests from
   the most recent swap for the next one, even if the fence signalled. */
void vulkan_visibility_read(void)
{
	unsigned next = (oldest_batch + pending_batches) % SDL_arraysize(visibility);
	struct visibility_batch *current = pending_batches < SDL_arraysize(visibility) ? &visibility[next] : NULL;

	if (!pending_samples) return;
	if (pending_batches) finish_present(1);
	while (pending_batches)
	{
		struct visibility_batch *batch = &visibility[oldest_batch];
		unsigned i;

		if (!read_queries(batch)) break;
		for (i = 0; i < batch->count; i++)
		{
			struct visibility_test *test = &batch->tests[i];

			if (test->slot == UINT32_MAX) continue;
			pending_samples[test->slot] = test->samples;
			pending_counts[test->slot] = test->number;
		}
		batch->ready = 0;
		batch->count = batch->queries = 0;
		oldest_batch = (oldest_batch + 1) % SDL_arraysize(visibility);
		pending_batches--;
	}
	if (current && (current->count || current->queries)) pending_batches++;
	pending_samples = NULL;
	pending_counts = NULL;
}

/* ---------- swapchain */

static void release_chain(void)
{
	unsigned i;

	for (i = 0; i < image_count; i++)
	{
		vkDestroyImageView(device, present_images[i].view, NULL);
		vkDestroySemaphore(device, present_images[i].ready, NULL);
	}
	SDL_free(present_images);
	present_images = NULL;
	image_count = 0;
	vkDestroySwapchainKHR(device, chain, NULL);
	chain = VK_NULL_HANDLE;
}

static int window_color(const VkSurfaceFormatKHR *format)
{
	if (format->colorSpace == VK_COLOR_SPACE_EXTENDED_SRGB_LINEAR_EXT && format->format == HDR_COLOUR)
		return 16;
	if (format->colorSpace != VK_COLOR_SPACE_SRGB_NONLINEAR_KHR) return 0;
	if (format->format == VK_FORMAT_A2B10G10R10_UNORM_PACK32 || format->format == VK_FORMAT_A2R10G10B10_UNORM_PACK32)
		return 10;
	return format->format == VK_FORMAT_B8G8R8A8_UNORM || format->format == COLOUR ? 8 : 0;
}

static void check_window_result(VkResult result, const char *operation, void *storage)
{
	if (result != VK_SUCCESS)
	{
		SDL_free(storage);
		failure(operation, result);
	}
}

static int resize(void)
{
	VkSwapchainCreateInfoKHR info = { VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR };
	VkSurfaceCapabilitiesKHR caps;
	VkExtent2D size;
	VkSurfaceFormatKHR *formats;
	VkPresentModeKHR *modes;
	VkImage *handles;
	VkSemaphoreCreateInfo semaphore = { VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO };
	int w, h;
	uint32_t i, count;

	if (!SDL_GetWindowSizeInPixels(window, &w, &h) || w <= 0 || h <= 0) return 0;
	if (!recreate && !suboptimal && chain && (unsigned)w == extent.width && (unsigned)h == extent.height) return 1;
	finish_present(0);
	CHECK(vkGetPhysicalDeviceSurfaceCapabilitiesKHR(gpu, surface, &caps));
	size = caps.currentExtent;
	if (size.width == UINT32_MAX)
	{
		size.width = SDL_clamp((unsigned)w, caps.minImageExtent.width, caps.maxImageExtent.width);
		size.height = SDL_clamp((unsigned)h, caps.minImageExtent.height, caps.maxImageExtent.height);
	}
	if (!size.width || !size.height) return 0;
	/* X11 can report a different window size for several frames. A
	usable chain with the same surface extent needs no device wait. */
	suboptimal = 0;
	if (chain && !recreate && transform == caps.currentTransform &&
		size.width == extent.width && size.height == extent.height) return 1;
	extent = size;
	transform = caps.currentTransform;
	CHECK(vkDeviceWaitIdle(device));
	release_chain();
	CHECK(vkGetPhysicalDeviceSurfaceFormatsKHR(gpu, surface, &count, NULL));
	if (!count) fail_with_reason("a display error", "The driver returned no surface formats.", 0);
	formats = SDL_calloc(count, sizeof(*formats));
	if (!formats) resource_failure("surface formats", count);
	check_window_result(vkGetPhysicalDeviceSurfaceFormatsKHR(gpu, surface, &count, formats),
		"vkGetPhysicalDeviceSurfaceFormatsKHR", formats);
	for (i = 0; i < count; i++)
		if (window_color(&formats[i]) == requested_bits) break;
	if (i == count && requested_bits != 8)
	{
		platform_log("Vulkan: no %d-bit window, using 8-bit SDR", requested_bits);
		for (i = 0; i < count; i++)
			if (window_color(&formats[i]) == 8) break;
	}
	if (i == count || !(caps.supportedUsageFlags & VK_IMAGE_USAGE_TRANSFER_DST_BIT) ||
		!(caps.supportedUsageFlags & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT))
	{
		SDL_free(formats);
		fail_with_reason("a display error", "No window format supports both image transfers and drawing.", 0);
	}
	window_bits = window_color(&formats[i]);
	window_format = formats[i].format;
	info.imageFormat = formats[i].format;
	info.imageColorSpace = formats[i].colorSpace;
	SDL_free(formats);
	info.presentMode = VK_PRESENT_MODE_FIFO_KHR;
	if (!vsync)
	{
		CHECK(vkGetPhysicalDeviceSurfacePresentModesKHR(gpu, surface, &count, NULL));
		modes = SDL_calloc(count, sizeof(*modes));
		if (!modes) resource_failure("present modes", count);
		check_window_result(vkGetPhysicalDeviceSurfacePresentModesKHR(gpu, surface, &count, modes),
			"vkGetPhysicalDeviceSurfacePresentModesKHR", modes);
		for (i = 0; i < count; i++)
			if (modes[i] == VK_PRESENT_MODE_IMMEDIATE_KHR ||
				(modes[i] == VK_PRESENT_MODE_MAILBOX_KHR && info.presentMode == VK_PRESENT_MODE_FIFO_KHR))
				info.presentMode = modes[i];
		SDL_free(modes);
	}
	info.surface = surface;
	info.minImageCount = caps.minImageCount + 1;
	if (caps.maxImageCount && info.minImageCount > caps.maxImageCount) info.minImageCount = caps.maxImageCount;
	info.imageExtent = extent;
	info.imageArrayLayers = 1;
	info.imageUsage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
	info.preTransform = caps.currentTransform;
	info.compositeAlpha = caps.supportedCompositeAlpha & -caps.supportedCompositeAlpha;
	info.clipped = VK_TRUE;
	CREATE(vkCreateSwapchainKHR, info, chain);
	CHECK(vkGetSwapchainImagesKHR(device, chain, &count, NULL));
	handles = SDL_calloc(count, sizeof(*handles));
	present_images = SDL_calloc(count, sizeof(*present_images));
	if (!handles || !present_images)
	{
		SDL_free(handles);
		resource_failure("swapchain images", count);
	}
	check_window_result(vkGetSwapchainImagesKHR(device, chain, &count, handles),
		"vkGetSwapchainImagesKHR", handles);
	image_count = count;
	for (i = 0; i < image_count; i++) present_images[i].image = handles[i];
	SDL_free(handles);
	for (i = 0; i < image_count; i++)
	{
		VkImageViewCreateInfo view = { VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO };

		view.image = present_images[i].image;
		view.viewType = VK_IMAGE_VIEW_TYPE_2D;
		view.format = window_format;
		view.subresourceRange = (VkImageSubresourceRange){VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
		CREATE(vkCreateImageView, view, present_images[i].view);
		CREATE(vkCreateSemaphore, semaphore, present_images[i].ready);
	}
	recreate = 0;
	platform_log("Vulkan: %ux%u, %d bits per channel, %u images, presentation mode %s (%d)",
		extent.width, extent.height, window_bits, image_count, info.presentMode == VK_PRESENT_MODE_IMMEDIATE_KHR ?
		"immediate" : info.presentMode == VK_PRESENT_MODE_MAILBOX_KHR ? "mailbox" : "FIFO", info.presentMode);
	return 1;
}

int vulkan_window_bits(void)
{
	return window_bits;
}

void vulkan_swap_interval(int interval)
{
	if (vsync != interval) recreate = 1;
	vsync = interval;
}

void vulkan_screenshot(void (*save)(SDL_Surface *surface))
{
	key_screenshot = save;
}

void vulkan_back_buffer(unsigned texture, const char *capture)
{
	vulkan_visibility_read();
	back = texture;
	capture_path = capture;
	frame->window_count = 0;
	frame->back_buffer = resize() ? images[texture] : NULL;
}

static void present_draw(struct frame *slot, const struct present_image *destination)
{
	VkCommandBuffer buffer = slot->commands;
	VkImageMemoryBarrier image = { VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER };
	VkRenderingInfo render = { VK_STRUCTURE_TYPE_RENDERING_INFO };
	VkRenderingAttachmentInfo target = { VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO };
	unsigned i;

	image.srcQueueFamilyIndex = image.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	image.image = destination->image;
	image.subresourceRange = (VkImageSubresourceRange){VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
	image.newLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
	image.dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
	vkCmdPipelineBarrier(buffer, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
		0, 0, NULL, 0, NULL, 1, &image);
	target.imageView = destination->view;
	target.imageLayout = image.newLayout;
	target.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
	target.clearValue.color.float32[3] = 1;
	target.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
	render.renderArea.extent = extent;
	render.layerCount = render.colorAttachmentCount = 1;
	render.pColorAttachments = &target;
	vkCmdBeginRendering(buffer, &render);
	for (i = 0; i < slot->window_count; i++) record_draw(slot, &slot->window_draw[i]);
	vkCmdEndRendering(buffer);
	image.oldLayout = image.newLayout;
	image.srcAccessMask = image.dstAccessMask;
	image.newLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
	image.dstAccessMask = 0;
	vkCmdPipelineBarrier(buffer, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,
		0, 0, NULL, 0, NULL, 1, &image);
}

static void present_blit(struct frame *slot, VkImage destination)
{
	const struct image *src = slot->back_buffer;
	VkCommandBuffer buffer = slot->commands;
	VkImageMemoryBarrier image = { VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER };
	VkImageSubresourceRange range = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
	VkClearColorValue black = { { 0, 0, 0, 1 } };
	unsigned width = extent.width, height = width * src->size.height / src->size.width;
	VkImageBlit b;

	if (height > extent.height)
	{
		height = extent.height;
		width = height * src->size.width / src->size.height;
	}
	b = blit_region(src->size.width, src->size.height, SDL_max(width, 1), SDL_max(height, 1));
	b.dstOffsets[0].x = (extent.width - width) / 2;
	b.dstOffsets[0].y = (extent.height - height) / 2;
	b.dstOffsets[1].x += b.dstOffsets[0].x;
	b.dstOffsets[1].y += b.dstOffsets[0].y;
	image.srcQueueFamilyIndex = image.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	image.image = destination;
	image.subresourceRange = range;
	/* Wait at the transfer stage before discarding the acquired image. */
	image.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
	image.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
	vkCmdPipelineBarrier(buffer, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
		0, 0, NULL, 0, NULL, 1, &image);
	image.oldLayout = image.newLayout;
	image.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
	if (width != extent.width || height != extent.height)
	{
		vkCmdClearColorImage(buffer, destination, image.newLayout, &black, 1, &range);
		vkCmdPipelineBarrier(buffer, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
			0, 0, NULL, 0, NULL, 1, &image);
	}
	vkCmdBlitImage(buffer, src->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
		destination, image.newLayout, 1, &b, VK_FILTER_LINEAR);
	image.newLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
	image.dstAccessMask = 0;
	vkCmdPipelineBarrier(buffer, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,
		0, 0, NULL, 0, NULL, 1, &image);
}

void vulkan_present(void)
{
	struct image *src = images[back];
	void *pixels = NULL;

	if ((capture_path || key_screenshot) && src->format != COLOUR)
	{
		struct post_state state = {0};

		if (post_image(&screenshot, COLOUR, src->size.width, src->size.height))
			post_draw(src->format == DEEP_COLOUR ? post_readback_deep : post_readback,
				screenshot, back, 0, 0, 0, 0, src->size.width, src->size.height, &state);
		else
		{
			SDL_SetError("Cannot allocate the screenshot image");
			if (key_screenshot) key_screenshot(NULL);
			key_screenshot = NULL;
			capture_path = NULL;
		}
	}
	if (!frame->window_count) transition(src, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
	if (capture_path || key_screenshot)
	{
		VkBufferImageCopy copy = {0};
		VkBuffer buffer;
		struct image *capture = src->format == COLOUR ? src : images[screenshot];

		transition(capture, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
		pixels = reserve(src->size.width * src->size.height * 4, &buffer, &copy.bufferOffset);
		copy.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
		copy.imageSubresource.layerCount = 1;
		copy.imageExtent = src->size;
		record_commands(frame);
		copy_to_host(commands, capture->image, capture->layout, buffer, &copy);
	}
	/* The native two-sample window draw reads the samples directly.
	   Keep the single-sample image pending for a later reader. */
	if (frame->window_count && !src->unresolved) transition(src, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
	CHECK(vkResetFences(device, 1, &frame->done));
	if (present_thread && !vsync && !pixels && frame->back_buffer)
	{
		present_queue[(present_first + presenting) % MAX_FRAMES] = frame;
		presenting++;
		SDL_SignalSemaphore(present_start);
		/* Return the next slot only after submission. begin_frame then
		   waits for its GPU fence before recycling any resources. */
		finish_present(frame_count - 1);
	}
	else
	{
		finish_present(0);
		check_present(frame, submit_frame(frame, 0));
	}
	if (pixels)
	{
		SDL_Surface *picture;

		CHECK(vkWaitForFences(device, 1, &frame->done, VK_TRUE, UINT64_MAX));
		if (capture_path)
		{
			picture = SDL_CreateSurfaceFrom(src->size.width, src->size.height, SDL_PIXELFORMAT_RGBX32, pixels, 4 * src->size.width);
			if (!picture || !SDL_SaveBMP(picture, capture_path)) SDL_Log("Vulkan screenshot: %s", SDL_GetError());
			SDL_DestroySurface(picture);
		}
		if (key_screenshot)
		{
			/* The upload stream can be uncached. Copy once before setting
			   alpha and compressing the screenshot. */
			unsigned row, bytes = 4 * src->size.width;

			picture = SDL_CreateSurface(src->size.width, src->size.height, SDL_PIXELFORMAT_RGBA32);
			if (picture)
				for (row = 0; row < src->size.height; row++)
					SDL_memcpy((unsigned char *)picture->pixels + row * picture->pitch,
						(const unsigned char *)pixels + row * bytes, bytes);
			key_screenshot(picture);
			SDL_DestroySurface(picture);
			key_screenshot = NULL;
		}
		capture_path = NULL;
	}
	presents++;
	if (statistics && presents % 60 == 0)
	{
		SDL_Log("Vulkan: 60 frames, %u draws, %u sets, %u pipeline binds, %u feedback copies",
			draws, allocated_sets, pipeline_binds, copies);
		draws = allocated_sets = pipeline_binds = copies = 0;
	}
	begin_frame();
}

/* ---------- device lifetime */

#if defined(THREAD_POWER_THROTTLING_EXECUTION_SPEED) && defined(PROCESS_POWER_THROTTLING_EXECUTION_SPEED)
/* Windows can move the threads preparing and submitting draws to slower
   cores between frames. Request high QoS for those threads only when
   the process uses automatic scheduling. Windows cannot report thread
   power throttling to the 32-bit game. */
static DWORD draw_thread;

static int draw_thread_speed(int active)
{
	THREAD_POWER_THROTTLING_STATE speed = { THREAD_POWER_THROTTLING_CURRENT_VERSION };

	if (active)
	{
		PROCESS_POWER_THROTTLING_STATE process = { PROCESS_POWER_THROTTLING_CURRENT_VERSION };

		if (!GetProcessInformation(GetCurrentProcess(), ProcessPowerThrottling, &process, sizeof(process)) ||
			(process.ControlMask & PROCESS_POWER_THROTTLING_EXECUTION_SPEED)) return 0;
		speed.ControlMask = THREAD_POWER_THROTTLING_EXECUTION_SPEED;
	}
	return SetThreadInformation(GetCurrentThread(), ThreadPowerThrottling, &speed, sizeof(speed));
}
#endif

/* the build validates each module and writes its size and checksum
into the executable. Check the complete set before creating any module */
static void load_shaders(void)
{
	static const struct
	{
		const char *name;
		VkShaderModule *module;
		unsigned bytes;
		uint32_t checksum;
	} shaders[] =
	{
#include "vulkan_shaders.inc"
	};
	VkShaderModuleCreateInfo info = { VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO };
	const char *base = SDL_GetBasePath();
	char *path, detail[512];
	SDL_IOStream *file;
	unsigned char *data;
	unsigned i, offset, size = 0;
	Sint64 length;

	for (i = 0; i < SDL_arraysize(shaders); i++)
		size += shaders[i].bytes;
	if (!base) fail_with_reason("an unreadable installation folder", SDL_GetError(), 0);
	if (SDL_asprintf(&path, "%svulkan-shaders.bin", base) < 0) resource_failure("a shader path", 1);
	file = SDL_IOFromFile(path, "rb");
	if (!file)
	{
		const char *message = SDL_GetError();
		const char *name = SDL_strstr(message, path);

		SDL_snprintf(detail, sizeof(detail), "Could not open vulkan-shaders.bin beside OpenCE%s",
			name ? name + SDL_strlen(path) : ".");
		SDL_free(path);
		fail_with_reason("missing or unreadable shaders", detail, 0);
	}
	SDL_free(path);
	length = SDL_GetIOSize(file);
	if (length != size)
	{
		SDL_snprintf(detail, sizeof(detail), "Expected %u bytes in vulkan-shaders.bin, found %lld.", size, (long long)length);
		SDL_CloseIO(file);
		fail_with_reason("an incomplete or mismatched shader file", detail, 0);
	}
	data = SDL_malloc(size);
	if (!data)
	{
		SDL_CloseIO(file);
		resource_failure("shader bytes", size);
	}
	if (SDL_ReadIO(file, data, size) != size)
	{
		SDL_snprintf(detail, sizeof(detail), "Could not read vulkan-shaders.bin. %s", SDL_GetError());
		SDL_CloseIO(file);
		SDL_free(data);
		fail_with_reason("unreadable shaders", detail, 0);
	}
	SDL_CloseIO(file);
	for (i = offset = 0; i < SDL_arraysize(shaders); i++)
	{
		uint32_t checksum = SDL_crc32(0, data + offset, shaders[i].bytes);

		if (checksum != shaders[i].checksum)
		{
			SDL_snprintf(detail, sizeof(detail), "vulkan-shaders.bin: %s has CRC32 %08x, expected %08x.",
				shaders[i].name, checksum, shaders[i].checksum);
			SDL_free(data);
			fail_with_reason("a damaged or mismatched shader", detail, 0);
		}
		offset += shaders[i].bytes;
	}
	for (i = offset = 0; i < SDL_arraysize(shaders); i++)
	{
		VkResult result;

		info.codeSize = shaders[i].bytes;
		info.pCode = (const uint32_t *)(data + offset);
		result = vkCreateShaderModule(device, &info, NULL, shaders[i].module);
		if (result != VK_SUCCESS)
		{
			*shaders[i].module = VK_NULL_HANDLE;
			SDL_snprintf(detail, sizeof(detail), "vkCreateShaderModule for %s (%u bytes)", shaders[i].name, shaders[i].bytes);
			SDL_free(data);
			fail_with_reason("a shader creation error", detail, result);
		}
		offset += shaders[i].bytes;
	}
	SDL_free(data);
}

static void shutdown_device(void)
{
	unsigned i;

	if (!device) return;
	vulkan_prepare_end();
	pending_samples = NULL;
	pending_counts = NULL;
	if (present_thread)
	{
		finish_present(0);
		stop_present = 1;
		SDL_SignalSemaphore(present_start);
		SDL_WaitThread(present_thread, NULL);
	}
	if (present_start) SDL_DestroySemaphore(present_start);
	if (present_done) SDL_DestroySemaphore(present_done);
	if (record_thread)
	{
		if (frame) finish_recording(frame);
		record_queue[record_next] = NULL;
		SDL_SignalSemaphore(record_start);
		SDL_WaitThread(record_thread, NULL);
	}
	if (record_start) SDL_DestroySemaphore(record_start);
	for (i = 0; i < frame_count; i++)
		if (frames[i].record_done) SDL_DestroySemaphore(frames[i].record_done);
	vkDeviceWaitIdle(device);
	release_images(unused_count);
	vulkan_shadow_release_meshes();
	for (i = 0; i < SDL_arraysize(shadow_pipelines); i++)
		vkDestroyPipeline(device, shadow_pipelines[i], NULL);
	vkDestroyShaderModule(device, shadow_vertex, NULL);
	for (i = 0; i < SDL_arraysize(projector); i++)
	{
		vkDestroyPipeline(device, projector[i], NULL);
		vkDestroyPipeline(device, sun_projector[i][0], NULL);
		vkDestroyPipeline(device, sun_projector[i][1], NULL);
	}
	vkDestroyShaderModule(device, projector_vertex, NULL);
	vkDestroyShaderModule(device, projector_fragment, NULL);
	projector_vertex = projector_fragment = VK_NULL_HANDLE;
	vkDestroyShaderModule(device, shadow_fragment, NULL);
	vkDestroyShaderModule(device, sky_fragment, NULL);
	shadow_vertex = shadow_fragment = sky_fragment = VK_NULL_HANDLE;
	SDL_memset(shadow_pipelines, 0, sizeof(shadow_pipelines));
	caster_target = NULL;
	release_chain();
	for (i = 0; i < SDL_arraysize(visibility); i++)
		vkDestroyQueryPool(device, visibility[i].pool, NULL);
	for (i = 0; i < frame_count; i++)
	{
		struct frame *slot = &frames[i];

		vkDestroyCommandPool(device, slot->pool, NULL);
		vkDestroyQueryPool(device, slot->shadow_markers, NULL);
		slot->shadow_markers = VK_NULL_HANDLE;
		vkDestroySemaphore(device, slot->acquired, NULL);
		vkDestroyFence(device, slot->done, NULL);
		while (slot->sets)
		{
			struct descriptors *sets = slot->sets;

			slot->sets = sets->next;
			vkDestroyDescriptorPool(device, sets->pool, NULL);
			SDL_free(sets);
		}
		SDL_free(slot->geometry.copy);
		release_streams(&slot->streams);
		release_streams(&slot->retired_meshes);
		while (slot->retired)
		{
			struct image *image = slot->retired;

			slot->retired = image->next;
			destroy_image(image);
		}
	}
	for (i = 0; i < SDL_arraysize(pipelines); i++)
	{
		while (pipelines[i])
		{
			struct pipeline *entry = pipelines[i];

			pipelines[i] = entry->next;
			if (entry->compiler) finish_pipeline(entry);
			vkDestroyPipeline(device, entry->handle, NULL);
			SDL_free(entry);
		}
	}
	for (i = 0; i < SDL_arraysize(samplers); i++)
	{
		while (samplers[i])
		{
			struct sampler *entry = samplers[i];

			samplers[i] = entry->next;
			vkDestroySampler(device, entry->handle, NULL);
			SDL_free(entry);
		}
	}
	for (i = 1; i < MAX_IMAGES; i++)
		if (images[i]) destroy_image(images[i]);
	vkDestroyShaderModule(device, vertex, NULL);
	vkDestroyShaderModule(device, fragment, NULL);
	vkDestroyShaderModule(device, fragment_depth, NULL);
	vkDestroyShaderModule(device, coverage_fragment, NULL);
	vkDestroyShaderModule(device, coverage_depth, NULL);
	vkDestroyShaderModule(device, coverage_surface, NULL);
	vkDestroyShaderModule(device, surface_fragment, NULL);
	vkDestroyShaderModule(device, resolve_fragment, NULL);
	post_shutdown();
	vkDestroyPipelineLayout(device, layout, NULL);
	vkDestroyDescriptorSetLayout(device, bindings, NULL);
	if (pipeline_cache.handle)
	{
		write_pipeline_cache();
		vkDestroyPipelineCache(device, pipeline_cache.handle, NULL);
	}
	SDL_free(pipeline_cache.path);
	SDL_zero(pipeline_cache);
	vkDestroyDevice(device, NULL);
	SDL_Vulkan_DestroySurface(instance, surface, NULL);
	vkDestroyInstance(instance, NULL);
	device = VK_NULL_HANDLE;
#if defined(THREAD_POWER_THROTTLING_EXECUTION_SPEED) && defined(PROCESS_POWER_THROTTLING_EXECUTION_SPEED)
	if (draw_thread == GetCurrentThreadId()) draw_thread_speed(0);
	draw_thread = 0;
#endif
}

/* a failed query leaves support unknown even if other GPUs lack a feature */
static int probe_error(const char *call, VkResult result)
{
	describe_error(&startup_error, "a failed graphics driver check", call, result);
	platform_log("Vulkan: %s", startup_error.details);
	return -1;
}

static int device_extensions(VkPhysicalDevice candidate)
{
	VkExtensionProperties *list;
	uint32_t count, i;
	int swapchain = 0, cube = 0;
	VkResult result;

	result = vkEnumerateDeviceExtensionProperties(candidate, NULL, &count, NULL);
	if (result != VK_SUCCESS) return probe_error("vkEnumerateDeviceExtensionProperties (count)", result);
	if (!count)
	{
		platform_log("Vulkan: the driver reports no device extensions");
		return 0;
	}
	list = SDL_calloc(count, sizeof(*list));
	if (!list) return probe_error("Allocating the device extension list", VK_ERROR_OUT_OF_HOST_MEMORY);
	result = vkEnumerateDeviceExtensionProperties(candidate, NULL, &count, list);
	if (result != VK_SUCCESS)
	{
		SDL_free(list);
		return probe_error("vkEnumerateDeviceExtensionProperties", result);
	}
	for (i = 0; i < count; i++)
	{
		if (!SDL_strcmp(list[i].extensionName, VK_KHR_SWAPCHAIN_EXTENSION_NAME)) swapchain = 1;
		if (!SDL_strcmp(list[i].extensionName, VK_EXT_NON_SEAMLESS_CUBE_MAP_EXTENSION_NAME)) cube = 1;
	}
	SDL_free(list);
	if (!swapchain) platform_log("Vulkan: missing %s", VK_KHR_SWAPCHAIN_EXTENSION_NAME);
	if (!cube) platform_log("Vulkan: missing %s", VK_EXT_NON_SEAMLESS_CUBE_MAP_EXTENSION_NAME);
	return swapchain && cube;
}

static int choose_gpu(VkPhysicalDevice candidate)
{
	VkPhysicalDevicePipelineCreationCacheControlFeatures control = {
		VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PIPELINE_CREATION_CACHE_CONTROL_FEATURES };
	VkPhysicalDeviceDriverProperties driver = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES };
	VkPhysicalDeviceCustomBorderColorPropertiesEXT borders = {
		VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_CUSTOM_BORDER_COLOR_PROPERTIES_EXT };
	VkPhysicalDeviceProperties2 properties = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2 };
	const VkPhysicalDeviceLimits *limits = &properties.properties.limits;
	VkPhysicalDeviceCustomBorderColorFeaturesEXT border = {
		VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_CUSTOM_BORDER_COLOR_FEATURES_EXT };
	VkPhysicalDeviceProvokingVertexFeaturesEXT provoking = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROVOKING_VERTEX_FEATURES_EXT };
	VkPhysicalDeviceNonSeamlessCubeMapFeaturesEXT cube = {
		VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_NON_SEAMLESS_CUBE_MAP_FEATURES_EXT };
	VkPhysicalDeviceDynamicRenderingFeatures dynamic = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DYNAMIC_RENDERING_FEATURES };
	VkPhysicalDeviceFeatures2 features = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2 };
	VkQueueFamilyProperties *queues;
	int extensions;
	uint32_t count, i;
	VkBool32 supported;
	VkResult result;
	uint32_t version;

	properties.pNext = &driver;
	driver.pNext = &borders;
	vkGetPhysicalDeviceProperties2(candidate, &properties);
	version = properties.properties.apiVersion;
	platform_log("Vulkan: checking %s (%04x:%04x), driver 0x%x, Vulkan %u.%u.%u",
		properties.properties.deviceName, properties.properties.vendorID, properties.properties.deviceID,
		properties.properties.driverVersion, VK_API_VERSION_MAJOR(version), VK_API_VERSION_MINOR(version),
		VK_API_VERSION_PATCH(version));
	if (version < VK_API_VERSION_1_3)
	{
		platform_log("Vulkan: this GPU requires a driver supporting Vulkan 1.3 or later");
		return 0;
	}
	extensions = device_extensions(candidate);
	if (extensions <= 0) return extensions;
	/* Projected model maps and the spot array use texelFetch without a sampler. */
	if (limits->maxPerStageDescriptorSampledImages < 23 || limits->maxDescriptorSetSampledImages < 23)
	{
		platform_log("Vulkan: model shadows need 23 sampled images. Limits per stage and per set: %u and %u",
			limits->maxPerStageDescriptorSampledImages, limits->maxDescriptorSetSampledImages);
		return 0;
	}
	features.pNext = &dynamic;
	dynamic.pNext = &cube;
	cube.pNext = &provoking;
	provoking.pNext = &border;
	border.pNext = &control;
	vkGetPhysicalDeviceFeatures2(candidate, &features);
	if (!dynamic.dynamicRendering || !features.features.occlusionQueryPrecise || !features.features.textureCompressionBC ||
		!features.features.shaderSampledImageArrayDynamicIndexing || !cube.nonSeamlessCubeMap)
	{
		platform_log("Vulkan: missing required features:%s%s%s%s%s",
			dynamic.dynamicRendering ? "" : " dynamicRendering",
			features.features.occlusionQueryPrecise ? "" : " occlusionQueryPrecise",
			features.features.textureCompressionBC ? "" : " textureCompressionBC",
			features.features.shaderSampledImageArrayDynamicIndexing ? "" : " shaderSampledImageArrayDynamicIndexing",
			cube.nonSeamlessCubeMap ? "" : " nonSeamlessCubeMap");
		return 0;
	}
	vkGetPhysicalDeviceQueueFamilyProperties(candidate, &count, NULL);
	queues = SDL_calloc(count, sizeof(*queues));
	if (!queues) return probe_error("Allocating the queue list", VK_ERROR_OUT_OF_HOST_MEMORY);
	vkGetPhysicalDeviceQueueFamilyProperties(candidate, &count, queues);
	for (i = 0; i < count; i++)
	{
		result = vkGetPhysicalDeviceSurfaceSupportKHR(candidate, i, surface, &supported);
		if (result != VK_SUCCESS)
		{
			SDL_free(queues);
			return probe_error("vkGetPhysicalDeviceSurfaceSupportKHR", result);
		}
		if (supported && (queues[i].queueFlags & VK_QUEUE_GRAPHICS_BIT)) break;
	}
	SDL_free(queues);
	if (i == count)
	{
		platform_log("Vulkan: no queue can both draw and present to this window");
		return 0;
	}
	SDL_zero(startup_error);
	family = i;
	max_2d = limits->maxImageDimension2D;
	supported_samples = limits->framebufferColorSampleCounts & limits->framebufferDepthSampleCounts &
		limits->framebufferStencilSampleCounts & limits->sampledImageColorSampleCounts &
		limits->sampledImageDepthSampleCounts & limits->sampledImageStencilSampleCounts;
	max_shadow = SDL_min(limits->maxFramebufferWidth, limits->maxFramebufferHeight);
	max_shadow = SDL_min(max_shadow, SDL_min(limits->maxViewportDimensions[0], limits->maxViewportDimensions[1]));
	max_3d = limits->maxImageDimension3D;
	max_lod_bias = limits->maxSamplerLodBias;
	gpu = candidate;
	driver_id = driver.driverID;
#ifdef _WIN32
	mark_shadow_faces = driver_id == VK_DRIVER_ID_NVIDIA_PROPRIETARY && limits->timestampComputeAndGraphics;
#endif
	pipeline_cache.driver_version = properties.properties.driverVersion;
	pipeline_cache.cache_control = control.pipelineCreationCacheControl;
	pipeline_cache.header.headerSize = sizeof(pipeline_cache.header);
	pipeline_cache.header.headerVersion = VK_PIPELINE_CACHE_HEADER_VERSION_ONE;
	pipeline_cache.header.vendorID = properties.properties.vendorID;
	pipeline_cache.header.deviceID = properties.properties.deviceID;
	SDL_memcpy(pipeline_cache.header.pipelineCacheUUID, properties.properties.pipelineCacheUUID, VK_UUID_SIZE);
	/* Keep the shader fallback if the device has a separate, lower
	   limit on the number of samplers with a custom colour. */
	custom_border = border.customBorderColors && border.customBorderColorWithoutFormat &&
		borders.maxCustomBorderColorSamplers >= limits->maxSamplerAllocationCount;
	provoking_vertex_last = driver_id == VK_DRIVER_ID_MESA_LLVMPIPE && provoking.provokingVertexLast;
	max_anisotropy = features.features.samplerAnisotropy ? (unsigned)limits->maxSamplerAnisotropy : 1;
	depth_clamp = features.features.depthClamp;
	alignment = SDL_max(16, limits->minUniformBufferOffsetAlignment);
	SDL_strlcpy(device_name, properties.properties.deviceName, sizeof(device_name));
	SDL_snprintf(driver_info, sizeof(driver_info), "%s %s (0x%x)", driver.driverName, driver.driverInfo,
		properties.properties.driverVersion);
	device_version = properties.properties.apiVersion;
	platform_log("Vulkan: %s, driver %s, graphics and presentation queue %u", device_name, driver_info, family);
	return 1;
}

const char *vulkan_device_name(void)
{
	return device_name;
}

unsigned vulkan_max_anisotropy(void)
{
	return max_anisotropy;
}

/* scRGB needs an extended colour space. An SDR-only loader can still
   present the tone-mapped back buffer. */
static int create_instance(PFN_vkGetInstanceProcAddr load, VkInstanceCreateInfo *info)
{
	PFN_vkEnumerateInstanceVersion version;
	PFN_vkEnumerateInstanceExtensionProperties enumerate;
	VkExtensionProperties *properties = NULL;
	const char **names = NULL;
	const char *extra = VK_EXT_SWAPCHAIN_COLOR_SPACE_EXTENSION_NAME;
	uint32_t i, count = 0;
	VkResult result;

	if (!load || !info->ppEnabledExtensionNames)
	{
		describe_error(&startup_error, "a Vulkan loader error", SDL_GetError(), 0);
		return 0;
	}
	version = (PFN_vkEnumerateInstanceVersion)load(NULL, "vkEnumerateInstanceVersion");
	i = VK_API_VERSION_1_0;
	result = version ? version(&i) : VK_SUCCESS;
	if (result != VK_SUCCESS)
	{
		probe_error("vkEnumerateInstanceVersion", result);
		SDL_SetError("%s", startup_error.details);
		return 0;
	}
	platform_log("Vulkan: loader %u.%u.%u, OpenCE requires 1.3", VK_API_VERSION_MAJOR(i),
		VK_API_VERSION_MINOR(i), VK_API_VERSION_PATCH(i));
	if (i < VK_API_VERSION_1_3)
	{
		startup_error.unsupported = 1;
		SDL_SetError("The Vulkan loader does not support Vulkan 1.3");
		return 0;
	}
	vkCreateInstance = (PFN_vkCreateInstance)load(NULL, "vkCreateInstance");
	enumerate = (PFN_vkEnumerateInstanceExtensionProperties)load(NULL, "vkEnumerateInstanceExtensionProperties");
	if (!vkCreateInstance || !enumerate)
	{
		SDL_SetError("Missing Vulkan function %s", !vkCreateInstance ? "vkCreateInstance" :
			"vkEnumerateInstanceExtensionProperties");
		return 0;
	}
	if (enumerate(NULL, &count, NULL) == VK_SUCCESS) properties = SDL_calloc(count, sizeof(*properties));
	if (properties && enumerate(NULL, &count, properties) == VK_SUCCESS)
	{
		for (i = 0; i < count; i++)
			if (!SDL_strcmp(properties[i].extensionName, extra)) break;
		if (i < count)
		{
			for (i = 0; i < info->enabledExtensionCount; i++)
				if (!SDL_strcmp(info->ppEnabledExtensionNames[i], extra)) break;
			if (i == info->enabledExtensionCount) names = SDL_calloc(i + 1, sizeof(*names));
			if (names)
			{
				memcpy(names, info->ppEnabledExtensionNames, i * sizeof(*names));
				names[i] = extra;
				info->ppEnabledExtensionNames = names;
				info->enabledExtensionCount++;
			}
		}
	}
	SDL_free(properties);
	result = vkCreateInstance(info, NULL, &instance);
	SDL_free(names);
	if (result != VK_SUCCESS)
	{
		describe_error(&startup_error, "a driver initialisation error", "vkCreateInstance", result);
		SDL_SetError("%s", startup_error.details);
	}
	return result == VK_SUCCESS;
}

int vulkan_initialize(struct SDL_Window *owner, int frames_in_flight, int log_statistics, int bits, int interval)
{
	PFN_vkGetInstanceProcAddr load = (PFN_vkGetInstanceProcAddr)SDL_Vulkan_GetVkGetInstanceProcAddr();
	VkApplicationInfo app = { VK_STRUCTURE_TYPE_APPLICATION_INFO };
	VkInstanceCreateInfo create = { VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO };
	VkDeviceQueueCreateInfo q = { VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO };
	VkDeviceCreateInfo info = { VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO };
	VkPhysicalDevicePipelineCreationCacheControlFeatures control = {
		VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PIPELINE_CREATION_CACHE_CONTROL_FEATURES };
	VkPhysicalDeviceFeatures features = {0};
	VkPhysicalDeviceDynamicRenderingFeatures dynamic = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DYNAMIC_RENDERING_FEATURES };
	VkDescriptorSetLayoutBinding slots[9] = {0};
	VkDescriptorSetLayoutCreateInfo set = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO };
	VkPipelineLayoutCreateInfo pipe = { VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO };
	const char *extensions[4] = { VK_KHR_SWAPCHAIN_EXTENSION_NAME, VK_EXT_NON_SEAMLESS_CUBE_MAP_EXTENSION_NAME };
	VkPhysicalDeviceCustomBorderColorFeaturesEXT border = {
		VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_CUSTOM_BORDER_COLOR_FEATURES_EXT };
	VkPhysicalDeviceProvokingVertexFeaturesEXT provoking = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROVOKING_VERTEX_FEATURES_EXT };
	VkPhysicalDeviceNonSeamlessCubeMapFeaturesEXT cube = {
		VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_NON_SEAMLESS_CUBE_MAP_FEATURES_EXT };
	VkPhysicalDevice *devices;
	jmp_buf startup;
	VkResult result;
	int probe_failed = 0;
	float priority = 1;
	uint32_t count, i;

	SDL_zero(startup_error);
	window = owner;
	requested_bits = bits;
	vsync = interval;
	statistics = log_statistics;
	/* With the pacing limit off, still fence streaming storage before reuse. */
	frame_count = frames_in_flight > 0 ? SDL_min(frames_in_flight, MAX_FRAMES) : 2;
	app.pApplicationName = "OpenCE";
	app.apiVersion = VK_API_VERSION_1_3;
	create.pApplicationInfo = &app;
	create.ppEnabledExtensionNames = SDL_Vulkan_GetInstanceExtensions(&create.enabledExtensionCount);
	if (!create_instance(load, &create)) return 0;
	vkDestroyInstance = (PFN_vkDestroyInstance)load(instance, "vkDestroyInstance");
#define LOAD(name) name = (PFN_##name)load(instance, #name); \
	if (!name) { SDL_SetError("Missing Vulkan function %s", #name); goto no_instance; }
	VULKAN_FUNCTIONS(LOAD)
#undef LOAD
	if (!SDL_Vulkan_CreateSurface(window, instance, NULL, &surface)) goto no_instance;
	result = vkEnumeratePhysicalDevices(instance, &count, NULL);
	if (result != VK_SUCCESS)
	{
		probe_error("vkEnumeratePhysicalDevices (count)", result);
		SDL_SetError("%s", startup_error.details);
		goto no_device;
	}
	platform_log("Vulkan: the driver reports %u physical devices", count);
	devices = SDL_calloc(count, sizeof(*devices));
	if (count && !devices) probe_failed = probe_error("Allocating the GPU list", VK_ERROR_OUT_OF_HOST_MEMORY);
	else if (count)
	{
		result = vkEnumeratePhysicalDevices(instance, &count, devices);
		if (result != VK_SUCCESS) probe_failed = probe_error("vkEnumeratePhysicalDevices", result);
		for (i = 0; result == VK_SUCCESS && i < count; i++)
		{
			int available = choose_gpu(devices[i]);

			if (available > 0) break;
			if (available < 0) probe_failed = 1;
		}
	}
	SDL_free(devices);
	if (!gpu)
	{
		startup_error.unsupported = !probe_failed;
		SDL_SetError("%s", probe_failed ? startup_error.details :
			"No compatible Vulkan 1.3 device with a graphics and presentation queue");
		goto no_device;
	}
	q.queueFamilyIndex = family;
	q.queueCount = 1;
	q.pQueuePriorities = &priority;
	info.queueCreateInfoCount = 1;
	info.pQueueCreateInfos = &q;
	info.enabledExtensionCount = 2;
	info.ppEnabledExtensionNames = extensions;
	if (provoking_vertex_last)
	{
		extensions[info.enabledExtensionCount++] = VK_EXT_PROVOKING_VERTEX_EXTENSION_NAME;
		provoking.provokingVertexLast = VK_TRUE;
		cube.pNext = &provoking;
	}
	if (custom_border)
	{
		extensions[info.enabledExtensionCount++] = VK_EXT_CUSTOM_BORDER_COLOR_EXTENSION_NAME;
		border.customBorderColors = border.customBorderColorWithoutFormat = VK_TRUE;
		border.pNext = cube.pNext;
		cube.pNext = &border;
	}
	cube.nonSeamlessCubeMap = VK_TRUE;
	if (pipeline_cache.cache_control)
	{
		control.pipelineCreationCacheControl = VK_TRUE;
		control.pNext = cube.pNext;
		cube.pNext = &control;
	}
	dynamic.pNext = &cube;
	dynamic.dynamicRendering = VK_TRUE;
	info.pNext = &dynamic;
	features.textureCompressionBC = features.shaderSampledImageArrayDynamicIndexing = VK_TRUE;
	features.occlusionQueryPrecise = VK_TRUE;
	features.samplerAnisotropy = max_anisotropy > 1;
	features.depthClamp = depth_clamp;
	info.pEnabledFeatures = &features;
	platform_log("Vulkan: creating the device, %u frames in flight, %d bits per channel requested", frame_count, requested_bits);
	result = vkCreateDevice(gpu, &info, NULL, &device);
	if (result != VK_SUCCESS)
	{
		device = VK_NULL_HANDLE;
		describe_error(&startup_error, "a device initialisation error", "vkCreateDevice", result);
		SDL_SetError("%s", startup_error.details);
		goto no_device;
	}
	if (setjmp(startup))
	{
		starting = NULL;
		shutdown_device();
		SDL_SetError("%s", startup_error.details);
		return 0;
	}
	starting = &startup;
	vkGetDeviceQueue(device, family, 0, &queue);
	vkGetPhysicalDeviceMemoryProperties(gpu, &memory_types);
	platform_log("Vulkan: loading shaders");
	load_shaders();
	for (i = 0; i < 4; i++)
	{
		slots[i].binding = i;
		slots[i].descriptorType = i == 3 ? VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC : VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
		slots[i].descriptorCount = i == 3 ? 1 : 4;
		slots[i].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
		if (i == 3) slots[i].stageFlags |= VK_SHADER_STAGE_VERTEX_BIT;
	}
	slots[4] = slots[1];
	slots[4].binding = 4;
	slots[4].descriptorCount = 2;
	slots[5] = slots[4];
	slots[5].binding = 5;
	slots[5].descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
	slots[6] = slots[5];
	slots[6].binding = 6;
	slots[6].descriptorCount = 6;
	slots[7] = slots[6];
	slots[7].binding = 7;
	slots[7].descriptorCount = 1;
	slots[8] = slots[7];
	slots[8].binding = 8;
	slots[8].descriptorType = VK_DESCRIPTOR_TYPE_SAMPLER;
	slots[4].stageFlags |= VK_SHADER_STAGE_VERTEX_BIT;
	set.bindingCount = SDL_arraysize(slots);
	set.pBindings = slots;
	CREATE(vkCreateDescriptorSetLayout, set, bindings);
	pipe.setLayoutCount = 1;
	pipe.pSetLayouts = &bindings;
	CREATE(vkCreatePipelineLayout, pipe, layout);
	for (i = 0; i < frame_count; i++)
	{
		VkCommandPoolCreateInfo pool = { VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO };
		VkCommandBufferAllocateInfo alloc = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO };
		VkSemaphoreCreateInfo semaphore = { VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO };
		VkFenceCreateInfo fence = { VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };

		pool.queueFamilyIndex = family;
		fence.flags = VK_FENCE_CREATE_SIGNALED_BIT;
		CREATE(vkCreateCommandPool, pool, frames[i].pool);
		alloc.commandPool = frames[i].pool;
		alloc.commandBufferCount = 1;
		CHECK(vkAllocateCommandBuffers(device, &alloc, &frames[i].commands));
		CREATE(vkCreateSemaphore, semaphore, frames[i].acquired);
		CREATE(vkCreateFence, fence, frames[i].done);
		if (mark_shadow_faces)
		{
			VkQueryPoolCreateInfo markers = { VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO };

			markers.queryType = VK_QUERY_TYPE_TIMESTAMP;
			markers.queryCount = SHADOW_MARKERS;
			result = vkCreateQueryPool(device, &markers, NULL, &frames[i].shadow_markers);
			if (result != VK_SUCCESS)
				frames[i].shadow_markers = VK_NULL_HANDLE;
			if (result == VK_ERROR_DEVICE_LOST) failure("vkCreateQueryPool for shadow markers", result);
		}
	}
	for (i = 0; i < SDL_arraysize(visibility); i++)
	{
		VkQueryPoolCreateInfo pool = { VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO };

		pool.queryType = VK_QUERY_TYPE_OCCLUSION;
		pool.queryCount = VISIBILITY_QUERIES;
		CREATE(vkCreateQueryPool, pool, visibility[i].pool);
	}
	platform_log("Vulkan: checking presentation");
	begin_frame();
	if (resize())
	{
		CHECK(vkResetFences(device, 1, &frame->done));
		check_present(frame, submit_frame(frame, 1));
		begin_frame();
	}
	for (i = 0; i < 3; i++)
	{
		uint32_t pixel = 0xffffffff;
		unsigned face;

		white[i] = vulkan_texture();
		for (face = 0; face < (i == 2 ? 6u : 1u); face++)
			vulkan_upload(white[i], i, face, 1, 0, 1, 1, 1, 0, 0, 0, &pixel);
		transition(images[white[i]], VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
	}
	{
		VkImageViewCreateInfo view = { VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO };
		struct image *image = images[white[0]];

		view.image = image->image;
		view.viewType = VK_IMAGE_VIEW_TYPE_2D_ARRAY;
		view.format = COLOUR;
		view.subresourceRange = image->range;
		CREATE(vkCreateImageView, view, image->faces[0]);
	}
	starting = NULL;
	atexit(shutdown_device);
	if (frame_count > 1)
	{
		present_start = SDL_CreateSemaphore(0);
		present_done = SDL_CreateSemaphore(0);
		if (present_start && present_done)
			present_thread = SDL_CreateThread(present_loop, "Vulkan present", NULL);
		record_start = SDL_CreateSemaphore(0);
		for (i = 0; i < frame_count; i++)
		{
			frames[i].record_done = SDL_CreateSemaphore(0);
			if (!frames[i].record_done) break;
		}
		if (record_start && i == frame_count)
			record_thread = SDL_CreateThread(record_loop, "Vulkan commands", NULL);
	}
#if defined(THREAD_POWER_THROTTLING_EXECUTION_SPEED) && defined(PROCESS_POWER_THROTTLING_EXECUTION_SPEED)
	if (draw_thread_speed(1)) draw_thread = GetCurrentThreadId();
#endif
	return 1;

no_device:
	SDL_Vulkan_DestroySurface(instance, surface, NULL);
no_instance:
	if (vkDestroyInstance) vkDestroyInstance(instance, NULL);
	return 0;
}
