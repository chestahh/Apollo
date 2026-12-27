/*
VULKAN_PROBE.H

One offscreen device and the work still in flight on its graphics queue.
*/

/* ---------- headers */

#ifndef VULKAN_PROBE_H
#define VULKAN_PROBE_H

#include "nv2a.h"

#define VK_NO_PROTOTYPES
#include <vulkan/vulkan_core.h>

/* ---------- constants */

#define FRAME_COUNT 3
#define AUTOMATIC_DEVICE UINT32_MAX

#define TARGET_WIDTH 256
#define TARGET_HEIGHT 128
#define MAX_TARGET_WIDTH 320
#define MAX_TARGET_HEIGHT 192
#define COLOUR_FORMAT VK_FORMAT_R8G8B8A8_UNORM
#define COLOUR_USAGE (VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT)
#define DEPTH_USAGE VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT
#define TEXTURE_USAGE (VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT)
#define TEXTURE_FORMAT(mode) ((mode) == probe_soft ? VK_FORMAT_R32_SFLOAT : COLOUR_FORMAT)
#define MAX_DRAW_PROGRAMS 2

enum probe_mode
{
	probe_queue,
	probe_clear,
	probe_triangle,
	probe_depth,
	probe_reference,
	probe_soft,
	probe_nv2a,
	probe_draws
};

/* ---------- structures */

struct nv2a_pipeline
{
	struct nv2a_program program;
	VkPipeline pipeline;
};

struct vulkan_probe
{
	enum probe_mode mode;
	int reversed, resize;
	VkSampleCountFlagBits samples;
	const char *capture;
	struct draw_batch *draws;
	VkPhysicalDeviceMemoryProperties memory;
	VkFormat depth_format;
	void *loader;
	VkInstance instance;
	VkDebugUtilsMessengerEXT messenger;
	uint32_t errors;
	VkPhysicalDevice physical;
	VkDriverId driver;
	uint32_t family;
	VkDevice device;
	VkQueue queue;
	VkPipelineLayout layout;
	VkPipeline pipeline;
	VkDescriptorSetLayout texture_layout;
	VkDescriptorPool texture_pool;
	VkSampler sampler;
	struct nv2a_program programs[MAX_DRAW_PROGRAMS];
	struct nv2a_pipeline pipelines[MAX_DRAW_PROGRAMS];
	unsigned program_count, misses, hits;
	PFN_vkGetDeviceProcAddr get_device_proc;
};

/* ---------- prototypes */

int vulkan_success(const char *operation, VkResult result);
unsigned vulkan_texture_size(const struct vulkan_probe *probe);
int vulkan_open(struct vulkan_probe *probe, int validate, uint32_t requested, int list);
void vulkan_close(struct vulkan_probe *probe);
int vulkan_submit_frames(struct vulkan_probe *probe, uint32_t count);

#endif
