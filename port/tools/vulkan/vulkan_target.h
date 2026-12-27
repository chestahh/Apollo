/*
VULKAN_TARGET.H

The offscreen resources belong to one fenced slot. The immutable pipelines
are shared across slots.
*/

#ifndef VULKAN_TARGET_H
#define VULKAN_TARGET_H

/* ---------- headers */

#include "vulkan_probe.h"

#include "nv2a_draw.h"

#include <stddef.h>
#include <stdio.h>

/* ---------- constants */

#define LOAD_DEVICE(destination, name) \
	do { \
		(destination) = (PFN_##name)probe->get_device_proc(probe->device, #name); \
		if (!(destination)) \
		{ \
			fprintf(stderr, "Vulkan device did not supply %s\n", #name); \
			return 0; \
		} \
	} while (0)

/* ---------- structures */

struct draw_batch
{
	struct draw_input *input;
	FILE *output;
	VkPipeline pipeline[draw_topology_count];
	unsigned topologies;
	unsigned states, geometries, textures;
};

struct draw_mirror
{
	struct draw_input *previous;
	int valid;
	struct draw_range range;
	int texture_dirty;
};

struct vulkan_buffer
{
	VkBuffer buffer;
	VkDeviceMemory memory;
	void *mapped;
	int coherent;
};

struct vulkan_image
{
	VkImage image;
	VkDeviceMemory memory;
	VkImageView view;
};

struct vulkan_target
{
	VkExtent2D extent;
	struct vulkan_image colour, depth, multisample, texture, cube, volume;
	struct draw_mirror mirror;
	VkDescriptorSet descriptor;
	struct vulkan_buffer upload, geometry, readback;
	uint32_t serial;
};

struct triangle_vertex
{
	float position[2];
	uint8_t colour[4];
};

struct triangle_data
{
	struct triangle_vertex vertices[4];
	uint16_t indices[6];
};

/* ---------- prototypes */

int vulkan_read_draws(struct draw_batch *batch, const char *path, uint32_t *count);
int vulkan_prepare_draw(struct draw_batch *batch, struct vulkan_target *target, VkBufferCopy *copy);

int vulkan_load_resources(struct vulkan_probe *probe);
int vulkan_create_target(struct vulkan_probe *probe, struct vulkan_target *target);
int vulkan_resize_target(struct vulkan_probe *probe, struct vulkan_target *target, VkExtent2D extent);
void vulkan_destroy_target(VkDevice device, struct vulkan_target *target);

int vulkan_load_rendering(struct vulkan_probe *probe);
int vulkan_record_target(struct vulkan_probe *probe, struct vulkan_target *target, VkCommandBuffer commands);
int vulkan_check_target(struct vulkan_probe *probe, struct vulkan_target *target);

int vulkan_create_sampler(struct vulkan_probe *probe);
void vulkan_destroy_sampler(struct vulkan_probe *probe);
int vulkan_bind_texture(struct vulkan_probe *probe, struct vulkan_target *target);
void vulkan_write_texture(struct vulkan_probe *probe, struct vulkan_target *target);
void vulkan_draw_texture(struct vulkan_probe *probe, struct vulkan_target *target, VkCommandBuffer commands);
int vulkan_expected_texture(struct vulkan_probe *probe, uint32_t serial, unsigned x, unsigned y, uint8_t *rgba);

int vulkan_create_triangle(struct vulkan_probe *probe);
void vulkan_destroy_triangle(struct vulkan_probe *probe);
int vulkan_upload_triangle(struct vulkan_probe *probe, struct vulkan_target *target, VkCommandBuffer commands);
void vulkan_draw_triangle(struct vulkan_probe *probe, struct vulkan_target *target, VkCommandBuffer commands);

#endif
