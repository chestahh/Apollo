/*
VULKAN_RESOURCES.C

Each slot owns its attachments until the fence signals. Dedicated
allocations let us bind at offset zero and keep independent host writes
in separate noncoherent atoms.
*/

/* ---------- headers */

#include "vulkan_target.h"

#include <stdlib.h>

/* ---------- private variables */

static PFN_vkCreateImage vkCreateImage;
static PFN_vkGetImageMemoryRequirements vkGetImageMemoryRequirements;
static PFN_vkBindImageMemory vkBindImageMemory;
static PFN_vkCreateImageView vkCreateImageView;
static PFN_vkCreateBuffer vkCreateBuffer;
static PFN_vkGetBufferMemoryRequirements vkGetBufferMemoryRequirements;
static PFN_vkBindBufferMemory vkBindBufferMemory;
static PFN_vkAllocateMemory vkAllocateMemory;
static PFN_vkMapMemory vkMapMemory;
static PFN_vkUnmapMemory vkUnmapMemory;
static PFN_vkFreeMemory vkFreeMemory;
static PFN_vkDestroyImageView vkDestroyImageView;
static PFN_vkDestroyImage vkDestroyImage;
static PFN_vkDestroyBuffer vkDestroyBuffer;

/* ---------- private code */

static int allocate_memory(
	struct vulkan_probe *probe,
	VkBuffer buffer,
	VkImage image,
	VkMemoryPropertyFlags required,
	VkMemoryPropertyFlags preferred,
	VkDeviceMemory *memory,
	int *coherent)
{
	VkMemoryRequirements requirements;
	VkMemoryDedicatedAllocateInfo dedicated = {0};
	VkMemoryAllocateInfo info = {0};
	VkDeviceMemory allocation;
	uint32_t i, selected = UINT32_MAX;
	VkMemoryPropertyFlags flags;

	if (buffer)
		vkGetBufferMemoryRequirements(probe->device, buffer, &requirements);
	else
		vkGetImageMemoryRequirements(probe->device, image, &requirements);
	if ((required & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT) && requirements.size > SIZE_MAX)
	{
		fprintf(stderr, "Mapped allocation exceeds the 32-bit address space\n");
		return 0;
	}
	for (i = 0; i < probe->memory.memoryTypeCount; i++)
	{
		flags = probe->memory.memoryTypes[i].propertyFlags;
		if (!(requirements.memoryTypeBits & (1u << i)) || (flags & required) != required)
			continue;
		if (selected == UINT32_MAX)
			selected = i;
		if ((flags & preferred) == preferred)
		{
			selected = i;
			break;
		}
	}
	if (selected == UINT32_MAX)
	{
		fprintf(stderr, "No compatible memory type for flags %#x and mask %#x\n",
			required, requirements.memoryTypeBits);
		return 0;
	}
	dedicated.sType = VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO;
	dedicated.buffer = buffer;
	dedicated.image = image;
	info.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
	info.pNext = &dedicated;
	info.allocationSize = requirements.size;
	info.memoryTypeIndex = selected;
	if (!vulkan_success("vkAllocateMemory", vkAllocateMemory(probe->device, &info, NULL, &allocation)))
		return 0;
	*memory = allocation;
	if (coherent)
		*coherent = probe->memory.memoryTypes[selected].propertyFlags & VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
	return 1;
}

static int create_buffer(
	struct vulkan_probe *probe,
	struct vulkan_buffer *buffer,
	VkDeviceSize size,
	VkBufferUsageFlags usage,
	VkMemoryPropertyFlags required,
	VkMemoryPropertyFlags preferred)
{
	VkBufferCreateInfo info = {0};
	VkDevice device = probe->device;
	VkBuffer handle;
	void *mapped;

	info.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
	info.size = size;
	info.usage = usage;
	info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
	if (!vulkan_success("vkCreateBuffer", vkCreateBuffer(device, &info, NULL, &handle)))
		return 0;
	buffer->buffer = handle;
	if (!allocate_memory(probe, handle, VK_NULL_HANDLE, required, preferred, &buffer->memory, &buffer->coherent) ||
		!vulkan_success("vkBindBufferMemory", vkBindBufferMemory(device, handle, buffer->memory, 0)))
		return 0;
	if (required & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT)
	{
		if (!vulkan_success("vkMapMemory", vkMapMemory(device, buffer->memory, 0, VK_WHOLE_SIZE, 0, &mapped)))
			return 0;
		buffer->mapped = mapped;
	}
	return 1;
}

static int create_image(
	struct vulkan_probe *probe,
	struct vulkan_image *target,
	VkExtent2D extent,
	VkSampleCountFlagBits samples,
	VkFormat format,
	VkImageUsageFlags usage,
	VkImageAspectFlags aspects,
	VkImageViewType type)
{
	VkImageCreateInfo info = {0};
	VkImageViewCreateInfo view = {0};
	VkDevice device = probe->device;
	VkImage image;
	VkImageView handle;

	info.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
	info.imageType = type == VK_IMAGE_VIEW_TYPE_3D ? VK_IMAGE_TYPE_3D : VK_IMAGE_TYPE_2D;
	if (type == VK_IMAGE_VIEW_TYPE_CUBE)
		info.flags = VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT;
	info.format = format;
	info.extent.width = extent.width;
	info.extent.height = extent.height;
	info.extent.depth = type == VK_IMAGE_VIEW_TYPE_3D ? 2 : 1;
	info.mipLevels = 1;
	info.arrayLayers = type == VK_IMAGE_VIEW_TYPE_CUBE ? 6 : 1;
	info.samples = samples;
	info.tiling = VK_IMAGE_TILING_OPTIMAL;
	info.usage = usage;
	info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
	info.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
	if (!vulkan_success("vkCreateImage", vkCreateImage(device, &info, NULL, &image)))
		return 0;
	target->image = image;
	if (!allocate_memory(probe, VK_NULL_HANDLE, image, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0,
			&target->memory, NULL) ||
		!vulkan_success("vkBindImageMemory", vkBindImageMemory(device, image, target->memory, 0)))
		return 0;
	view.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
	view.image = image;
	view.viewType = type;
	view.format = format;
	view.subresourceRange.aspectMask = aspects;
	view.subresourceRange.levelCount = 1;
	view.subresourceRange.layerCount = info.arrayLayers;
	if (!vulkan_success("vkCreateImageView", vkCreateImageView(device, &view, NULL, &handle)))
		return 0;
	target->view = handle;
	return 1;
}

static void destroy_buffer(
	VkDevice device,
	struct vulkan_buffer *buffer)
{
	if (buffer->mapped)
		vkUnmapMemory(device, buffer->memory);
	vkDestroyBuffer(device, buffer->buffer, NULL);
	vkFreeMemory(device, buffer->memory, NULL);
}

static void destroy_image(
	VkDevice device,
	struct vulkan_image *image)
{
	vkDestroyImageView(device, image->view, NULL);
	vkDestroyImage(device, image->image, NULL);
	vkFreeMemory(device, image->memory, NULL);
}

static void destroy_attachments(
	VkDevice device,
	struct vulkan_target *target)
{
	destroy_buffer(device, &target->readback);
	destroy_image(device, &target->depth);
	destroy_image(device, &target->multisample);
	destroy_image(device, &target->colour);
}

/* ---------- public code */

int vulkan_load_resources(
	struct vulkan_probe *probe)
{
	LOAD_DEVICE(vkCreateImage, vkCreateImage);
	LOAD_DEVICE(vkGetImageMemoryRequirements, vkGetImageMemoryRequirements);
	LOAD_DEVICE(vkBindImageMemory, vkBindImageMemory);
	LOAD_DEVICE(vkCreateImageView, vkCreateImageView);
	LOAD_DEVICE(vkCreateBuffer, vkCreateBuffer);
	LOAD_DEVICE(vkGetBufferMemoryRequirements, vkGetBufferMemoryRequirements);
	LOAD_DEVICE(vkBindBufferMemory, vkBindBufferMemory);
	LOAD_DEVICE(vkAllocateMemory, vkAllocateMemory);
	LOAD_DEVICE(vkMapMemory, vkMapMemory);
	LOAD_DEVICE(vkUnmapMemory, vkUnmapMemory);
	LOAD_DEVICE(vkFreeMemory, vkFreeMemory);
	LOAD_DEVICE(vkDestroyImageView, vkDestroyImageView);
	LOAD_DEVICE(vkDestroyImage, vkDestroyImage);
	LOAD_DEVICE(vkDestroyBuffer, vkDestroyBuffer);
	return 1;
}

int vulkan_resize_target(
	struct vulkan_probe *probe,
	struct vulkan_target *target,
	VkExtent2D extent)
{
	struct vulkan_target next = {0};
	VkDeviceSize bytes;

	if (!extent.width || !extent.height || extent.width > MAX_TARGET_WIDTH || extent.height > MAX_TARGET_HEIGHT)
	{
		fprintf(stderr, "Invalid offscreen extent %ux%u\n", extent.width, extent.height);
		return 0;
	}
	if (target->extent.width == extent.width && target->extent.height == extent.height)
		return 1;
	bytes = (VkDeviceSize)extent.width * extent.height * 4;
	if (!create_image(probe, &next.colour, extent, VK_SAMPLE_COUNT_1_BIT,
			COLOUR_FORMAT, COLOUR_USAGE, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_VIEW_TYPE_2D) ||
		!create_image(probe, &next.depth, extent, probe->samples, probe->depth_format, DEPTH_USAGE,
			VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT, VK_IMAGE_VIEW_TYPE_2D) ||
		(probe->samples != VK_SAMPLE_COUNT_1_BIT &&
			!create_image(probe, &next.multisample, extent, probe->samples, COLOUR_FORMAT,
				VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_VIEW_TYPE_2D)) ||
		!create_buffer(probe, &next.readback, bytes, VK_BUFFER_USAGE_TRANSFER_DST_BIT,
			VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT, VK_MEMORY_PROPERTY_HOST_CACHED_BIT))
	{
		destroy_attachments(probe->device, &next);
		return 0;
	}

	/* (leave the old target usable until every replacement has succeeded) */
	destroy_attachments(probe->device, target);
	target->extent = extent;
	target->colour = next.colour;
	target->multisample = next.multisample;
	target->depth = next.depth;
	target->readback = next.readback;
	return 1;
}

int vulkan_create_target(
	struct vulkan_probe *probe,
	struct vulkan_target *target)
{
	VkExtent2D extent = {TARGET_WIDTH, TARGET_HEIGHT};
	unsigned geometry = sizeof(struct triangle_data), upload = geometry;
	VkBufferUsageFlags usage = VK_BUFFER_USAGE_INDEX_BUFFER_BIT | VK_BUFFER_USAGE_VERTEX_BUFFER_BIT;
	unsigned size = vulkan_texture_size(probe);

	if (!vulkan_resize_target(probe, target, extent))
		return 0;
	if (probe->mode == probe_clear)
		return 1;
	if (size)
	{
		extent.width = extent.height = size;
		upload += extent.width * extent.height * 4;
		if (!create_image(probe, &target->texture, extent, VK_SAMPLE_COUNT_1_BIT,
				TEXTURE_FORMAT(probe->mode), TEXTURE_USAGE, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_VIEW_TYPE_2D))
			return 0;
	}
	if (probe->draws)
	{
		target->mirror.previous = malloc(sizeof(struct draw_input));
		if (!target->mirror.previous)
			return 0;
		upload = sizeof(struct draw_upload);
		geometry = offsetof(struct draw_upload, pixels);
		usage |= VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT;
		if (!create_image(probe, &target->volume, extent, VK_SAMPLE_COUNT_1_BIT, COLOUR_FORMAT,
				TEXTURE_USAGE, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_VIEW_TYPE_3D) ||
			!create_image(probe, &target->cube, extent, VK_SAMPLE_COUNT_1_BIT, COLOUR_FORMAT,
				TEXTURE_USAGE, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_VIEW_TYPE_CUBE))
			return 0;
	}
	return create_buffer(probe, &target->upload, upload,
			VK_BUFFER_USAGE_TRANSFER_SRC_BIT, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT,
			VK_MEMORY_PROPERTY_HOST_COHERENT_BIT) &&
		create_buffer(probe, &target->geometry, geometry,
			VK_BUFFER_USAGE_TRANSFER_DST_BIT | usage, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0) &&
		(!size || vulkan_bind_texture(probe, target));
}

void vulkan_destroy_target(
	VkDevice device,
	struct vulkan_target *target)
{
	free(target->mirror.previous);
	destroy_image(device, &target->volume);
	destroy_image(device, &target->cube);
	destroy_image(device, &target->texture);
	destroy_buffer(device, &target->geometry);
	destroy_buffer(device, &target->upload);
	destroy_attachments(device, target);
}
