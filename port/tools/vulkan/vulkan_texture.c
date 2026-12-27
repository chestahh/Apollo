/*
VULKAN_TEXTURE.C

Each slot has a sampled image and a descriptor that stays bound to it.
Only the texels and draw constants change between submissions.
*/

/* ---------- headers */

#include "vulkan_target.h"

#include <stddef.h>

_Static_assert(offsetof(struct nv2a_constants, colour) == 64 && sizeof(struct nv2a_constants) == 80,
	"Draw constants must match the shader block");
_Static_assert(sizeof(struct triangle_data) % 4 == 0, "Align the texel upload");

/* ---------- private variables */

static PFN_vkCreateSampler vkCreateSampler;
static PFN_vkDestroySampler vkDestroySampler;
static PFN_vkCreateDescriptorPool vkCreateDescriptorPool;
static PFN_vkDestroyDescriptorPool vkDestroyDescriptorPool;
static PFN_vkCreateDescriptorSetLayout vkCreateDescriptorSetLayout;
static PFN_vkDestroyDescriptorSetLayout vkDestroyDescriptorSetLayout;
static PFN_vkAllocateDescriptorSets vkAllocateDescriptorSets;
static PFN_vkUpdateDescriptorSets vkUpdateDescriptorSets;
static PFN_vkCmdBindDescriptorSets vkCmdBindDescriptorSets;
static PFN_vkCmdPushConstants vkCmdPushConstants;
static PFN_vkCmdDrawIndexed vkCmdDrawIndexed;

/* ---------- public code */

unsigned vulkan_texture_size(
	const struct vulkan_probe *probe)
{
	if (probe->mode == probe_soft)
		return 64;
	if (probe->draws || probe->mode == probe_nv2a || probe->mode == probe_reference)
		return 8;
	return 0;
}

int vulkan_create_sampler(
	struct vulkan_probe *probe)
{
	VkSamplerCreateInfo sampler = {0};
	VkDescriptorSetLayoutBinding binding[4] = {0};
	unsigned i, images = probe->draws ? 3 : 1;
	VkDescriptorSetLayoutCreateInfo layout = {0};
	VkDescriptorPoolSize size[2] = {0};
	VkDescriptorPoolCreateInfo pool = {0};
	VkDescriptorSetLayout set_layout;
	VkDescriptorPool descriptor_pool;
	VkSampler handle;

	LOAD_DEVICE(vkCreateSampler, vkCreateSampler);
	LOAD_DEVICE(vkDestroySampler, vkDestroySampler);
	LOAD_DEVICE(vkCreateDescriptorSetLayout, vkCreateDescriptorSetLayout);
	LOAD_DEVICE(vkDestroyDescriptorSetLayout, vkDestroyDescriptorSetLayout);
	LOAD_DEVICE(vkCreateDescriptorPool, vkCreateDescriptorPool);
	LOAD_DEVICE(vkDestroyDescriptorPool, vkDestroyDescriptorPool);
	LOAD_DEVICE(vkAllocateDescriptorSets, vkAllocateDescriptorSets);
	LOAD_DEVICE(vkUpdateDescriptorSets, vkUpdateDescriptorSets);
	LOAD_DEVICE(vkCmdBindDescriptorSets, vkCmdBindDescriptorSets);
	LOAD_DEVICE(vkCmdPushConstants, vkCmdPushConstants);
	LOAD_DEVICE(vkCmdDrawIndexed, vkCmdDrawIndexed);

	sampler.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
	sampler.minFilter = sampler.magFilter = VK_FILTER_NEAREST;
	sampler.addressModeU = sampler.addressModeV = sampler.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
	if (!vulkan_success("vkCreateSampler", vkCreateSampler(probe->device, &sampler, NULL, &handle)))
		return 0;
	probe->sampler = handle;
	for (i = 0; i < images; i++)
	{
		binding[i].binding = i;
		binding[i].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
		binding[i].descriptorCount = 1;
		binding[i].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
	}
	binding[3].binding = 3;
	binding[3].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
	binding[3].descriptorCount = 1;
	binding[3].stageFlags = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
	layout.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
	layout.bindingCount = probe->draws ? 4 : 1;
	layout.pBindings = binding;
	if (!vulkan_success("vkCreateDescriptorSetLayout",
		vkCreateDescriptorSetLayout(probe->device, &layout, NULL, &set_layout)))
		goto failed;
	probe->texture_layout = set_layout;
	size[0].type = binding[0].descriptorType;
	size[0].descriptorCount = images * FRAME_COUNT;
	size[1].type = binding[3].descriptorType;
	size[1].descriptorCount = FRAME_COUNT;
	pool.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
	pool.maxSets = FRAME_COUNT;
	pool.poolSizeCount = probe->draws ? 2 : 1;
	pool.pPoolSizes = size;
	if (!vulkan_success("vkCreateDescriptorPool",
		vkCreateDescriptorPool(probe->device, &pool, NULL, &descriptor_pool)))
		goto failed;
	probe->texture_pool = descriptor_pool;
	return 1;

failed:
	vulkan_destroy_sampler(probe);
	return 0;
}

void vulkan_destroy_sampler(
	struct vulkan_probe *probe)
{
	vkDestroyDescriptorPool(probe->device, probe->texture_pool, NULL);
	vkDestroyDescriptorSetLayout(probe->device, probe->texture_layout, NULL);
	vkDestroySampler(probe->device, probe->sampler, NULL);
	probe->texture_pool = VK_NULL_HANDLE;
	probe->texture_layout = VK_NULL_HANDLE;
	probe->sampler = VK_NULL_HANDLE;
}

int vulkan_bind_texture(
	struct vulkan_probe *probe,
	struct vulkan_target *target)
{
	VkDescriptorSetAllocateInfo info = {0};
	VkDescriptorImageInfo image[3] = {0};
	VkDescriptorBufferInfo buffer = {0};
	VkWriteDescriptorSet write[4] = {0};
	unsigned i, count = probe->draws ? 4 : 1;

	info.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
	info.descriptorPool = probe->texture_pool;
	info.descriptorSetCount = 1;
	info.pSetLayouts = &probe->texture_layout;
	if (!vulkan_success("vkAllocateDescriptorSets", vkAllocateDescriptorSets(probe->device, &info, &target->descriptor)))
		return 0;
	image[0].imageView = target->texture.view;
	image[1].imageView = target->volume.view;
	image[2].imageView = target->cube.view;
	for (i = 0; i < count; i++)
	{
		write[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
		write[i].dstSet = target->descriptor;
		write[i].dstBinding = i;
		write[i].descriptorCount = 1;
		if (i == 3)
		{
			buffer.buffer = target->geometry.buffer;
			buffer.range = sizeof(struct draw_state);
			write[i].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
			write[i].pBufferInfo = &buffer;
		}
		else
		{
			image[i].sampler = probe->sampler;
			image[i].imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
			write[i].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
			write[i].pImageInfo = &image[i];
		}
	}
	vkUpdateDescriptorSets(probe->device, count, write, 0, NULL);
	return 1;
}

void vulkan_write_texture(
	struct vulkan_probe *probe,
	struct vulkan_target *target)
{
	unsigned size = vulkan_texture_size(probe);
	unsigned x, y;
	uint8_t *data = (uint8_t *)target->upload.mapped + sizeof(struct triangle_data);

	for (y = 0; y < size; y++)
	{
		for (x = 0; x < size; x++, data += 4)
		{
			if (probe->mode == probe_soft)
				*(float *)data = x < size / 2 ? 0.75f : 0.0f;
			else
			{
				data[0] = 32 + x * 28;
				data[1] = 16 + y * 32;
				data[2] = 80 + 4 * (target->serial % 32);
				data[3] = 255 - x * 8 - y;
			}
		}
	}
}

void vulkan_draw_texture(
	struct vulkan_probe *probe,
	struct vulkan_target *target,
	VkCommandBuffer commands)
{
	struct nv2a_constants constants = {
		{{0.75f, 0, 0, 0.125f}, {0, 0.5f, 0, -0.25f}, {0, 0, 0, 0.5f}, {0, 0, 0, 1}},
		{0.5f, 1, 0.75f, 0}
	};

	vkCmdBindDescriptorSets(commands, VK_PIPELINE_BIND_POINT_GRAPHICS, probe->layout,
		0, 1, &target->descriptor, 0, NULL);
	if (probe->draws)
		return;
	if (target->serial & 1)
		constants.colour[0] = 1;
	vkCmdPushConstants(commands, probe->layout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT,
		0, sizeof(constants), &constants);
	vkCmdDrawIndexed(commands, 6, 1, 0, 0, 0);
}

/* (a vertical step makes each bilinear comparison a one-texel ramp. All
   blockers are at the same depth, so only the disk's x offsets matter.) */
static uint8_t blocked(
	float x,
	float depth,
	int mode)
{
	static const float offsets[] = {0, 0.35f, -0.35f, 0.35f, -0.35f, 0.85f, -0.85f,
		-0.18f, 0.18f, 0.51f, -0.51f, -0.72f, 0.72f};
	float scale = mode == 1 ? 1.45f : 1.0f;
	float limit = mode == 1 ? 4.0f : 8.0f;
	float radius = (0.75f - depth) * 0.055f * 64;
	float sum = 0, coverage;
	unsigned taps = mode == 2 ? 13 : 5;
	unsigned i;

	if (!mode || x >= 32 + limit * scale * (mode == 1 ? 0.35f : 0.85f))
		taps = 1;
	for (i = 0; i < taps; i++)
	{
		coverage = 32.5f - (x + offsets[i] * radius * scale);
		sum += coverage < 0 ? 0 : coverage > 1 ? 1 : coverage;
	}
	return (uint8_t)(255 * sum / taps + 0.5f);
}

int vulkan_expected_texture(
	struct vulkan_probe *probe,
	uint32_t serial,
	unsigned x,
	unsigned y,
	uint8_t *rgba)
{
	const struct nv2a_program *program = probe->mode == probe_nv2a ?
		&probe->programs[serial % probe->program_count] : NULL;
	unsigned u, v;

	if (program && program->row[0] == 1)
	{
		if (x < 32 || x >= 160 || y < 8 || y >= 104)
			return 0;
		u = (103 - y) / 12;
		v = (159 - x) / 16;
	}
	else
	{
		if (x < 48 || x >= 240 || y < 48 || y >= 112)
			return 0;
		u = (x - 48) / 24;
		v = (y - 48) / 8;
	}
	if (probe->mode == probe_soft)
	{
		float point = 20 + (x - 48 + 0.5f) / 8;
		float depth = y < 80 ? 0.25f : 0.5f;

		rgba[0] = blocked(point, depth, 1);
		rgba[1] = blocked(point, depth, 2);
		rgba[2] = blocked(point, depth, 0);
		rgba[3] = 255;
	}
	else
	{
		int tint = !program || program->modulate;

		rgba[0] = (32 + 28 * u) / (tint && !(serial & 1) ? 2 : 1);
		rgba[1] = 16 + 32 * v;
		rgba[2] = (20 + serial % 32) * (tint ? 3 : 4);
		rgba[3] = 255 - 8 * u - v;
	}
	return 1;
}
