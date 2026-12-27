/*
VULKAN_RENDER.C

Render to one slot, copy the colour attachment to a tightly packed buffer
and compare it with the CPU result after the slot's fence signals.
*/

/* ---------- headers */

#include "vulkan_target.h"

#include <string.h>

/* ---------- private variables */

static PFN_vkCmdPipelineBarrier2 vkCmdPipelineBarrier2;
static PFN_vkCmdBeginRendering vkCmdBeginRendering;
static PFN_vkCmdEndRendering vkCmdEndRendering;
static PFN_vkCmdCopyBufferToImage vkCmdCopyBufferToImage;
static PFN_vkCmdCopyImageToBuffer vkCmdCopyImageToBuffer;
static PFN_vkInvalidateMappedMemoryRanges vkInvalidateMappedMemoryRanges;

/* ---------- private code */

static void image_barrier(
	VkImageMemoryBarrier2 *barrier,
	VkImage image,
	VkImageAspectFlags aspects,
	VkImageLayout layout,
	VkPipelineStageFlags2 stage,
	VkAccessFlags2 access)
{
	barrier->sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2;
	barrier->srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	barrier->dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	barrier->image = image;
	barrier->subresourceRange.aspectMask = aspects;
	barrier->subresourceRange.levelCount = 1;
	barrier->subresourceRange.layerCount = 1;
	barrier->newLayout = layout;
	barrier->dstStageMask = stage;
	barrier->dstAccessMask = access;
}

static void upload_texture(
	struct vulkan_probe *probe,
	struct vulkan_target *target,
	VkCommandBuffer commands,
	VkImage image,
	unsigned offset,
	unsigned layers,
	unsigned depth)
{
	VkImageMemoryBarrier2 barrier = {0};
	VkDependencyInfo dependency = {0};
	VkBufferImageCopy copy = {0};

	image_barrier(&barrier, image, VK_IMAGE_ASPECT_COLOR_BIT,
		VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT);
	dependency.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO;
	barrier.subresourceRange.layerCount = layers;
	dependency.imageMemoryBarrierCount = 1;
	dependency.pImageMemoryBarriers = &barrier;
	vkCmdPipelineBarrier2(commands, &dependency);
	copy.bufferOffset = offset;
	copy.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
	copy.imageSubresource.layerCount = layers;
	copy.imageExtent.width = copy.imageExtent.height = vulkan_texture_size(probe);
	copy.imageExtent.depth = depth;
	vkCmdCopyBufferToImage(commands, target->upload.buffer, image,
		VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copy);
	barrier.oldLayout = barrier.newLayout;
	barrier.srcStageMask = barrier.dstStageMask;
	barrier.srcAccessMask = barrier.dstAccessMask;
	barrier.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
	barrier.dstStageMask = VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT;
	barrier.dstAccessMask = VK_ACCESS_2_SHADER_SAMPLED_READ_BIT;
	vkCmdPipelineBarrier2(commands, &dependency);
}

static void begin_target(
	struct vulkan_probe *probe,
	struct vulkan_target *target,
	VkCommandBuffer commands)
{
	VkImageMemoryBarrier2 images[3] = {0};
	VkDependencyInfo dependency = {0};
	VkRenderingAttachmentInfo colour = {0}, depth = {0};
	VkRenderingInfo rendering = {0};

	/* (the slot fence is complete and both attachments discard the previous frame) */
	image_barrier(&images[0], target->colour.image, VK_IMAGE_ASPECT_COLOR_BIT,
		VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
		VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT);
	image_barrier(&images[1], target->depth.image, VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT,
		VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL,
		VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT,
		VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT);
	dependency.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO;
	dependency.imageMemoryBarrierCount = 2;
	if (target->multisample.image)
	{
		images[2] = images[0];
		images[2].image = target->multisample.image;
		images[2].dstAccessMask |= VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT;
		dependency.imageMemoryBarrierCount++;
	}
	dependency.pImageMemoryBarriers = images;
	vkCmdPipelineBarrier2(commands, &dependency);

	colour.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
	colour.imageView = target->colour.view;
	colour.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
	colour.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
	colour.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
	colour.clearValue.color.float32[0] = (12 + target->serial % 61) / 255.0f;
	colour.clearValue.color.float32[1] = 26.0f / 255.0f;
	colour.clearValue.color.float32[2] = 52.0f / 255.0f;
	colour.clearValue.color.float32[3] = 1.0f;

	if (probe->mode == probe_depth)
	{
		colour.clearValue.color.float32[0] = (8 + 8 * (target->serial % 8)) / 255.0f;
		colour.clearValue.color.float32[1] = 24.0f / 255.0f;
		colour.clearValue.color.float32[2] = 48.0f / 255.0f;
	}
	if (target->multisample.image)
	{
		colour.imageView = target->multisample.view;
		colour.storeOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
		colour.resolveMode = VK_RESOLVE_MODE_AVERAGE_BIT;
		colour.resolveImageView = target->colour.view;
		colour.resolveImageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
	}

	depth.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
	depth.imageView = target->depth.view;
	depth.imageLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
	depth.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
	depth.storeOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
	depth.clearValue.depthStencil.depth = probe->reversed ||
		(probe->draws && target->mirror.previous->state.reversed) ? 0.0f : 1.0f;
	rendering.sType = VK_STRUCTURE_TYPE_RENDERING_INFO;
	rendering.renderArea.extent = target->extent;
	rendering.layerCount = 1;
	rendering.colorAttachmentCount = 1;
	rendering.pColorAttachments = &colour;
	rendering.pDepthAttachment = &depth;
	rendering.pStencilAttachment = &depth;
	vkCmdBeginRendering(commands, &rendering);
}

static void copy_colour(
	struct vulkan_target *target,
	VkCommandBuffer commands)
{
	VkImageMemoryBarrier2 image = {0};
	VkDependencyInfo dependency = {0};
	VkBufferImageCopy copy = {0};
	VkMemoryBarrier2 host = {0};

	image_barrier(&image, target->colour.image, VK_IMAGE_ASPECT_COLOR_BIT,
		VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_READ_BIT);
	image.oldLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
	image.srcStageMask = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT;
	image.srcAccessMask = VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT;
	dependency.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO;
	dependency.imageMemoryBarrierCount = 1;
	dependency.pImageMemoryBarriers = &image;
	vkCmdPipelineBarrier2(commands, &dependency);

	copy.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
	copy.imageSubresource.layerCount = 1;
	copy.imageExtent.width = target->extent.width;
	copy.imageExtent.height = target->extent.height;
	copy.imageExtent.depth = 1;
	vkCmdCopyImageToBuffer(commands, target->colour.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
		target->readback.buffer, 1, &copy);

	host.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2;
	host.srcStageMask = VK_PIPELINE_STAGE_2_COPY_BIT;
	host.srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
	host.dstStageMask = VK_PIPELINE_STAGE_2_HOST_BIT;
	host.dstAccessMask = VK_ACCESS_2_HOST_READ_BIT;
	dependency.imageMemoryBarrierCount = 0;
	dependency.memoryBarrierCount = 1;
	dependency.pMemoryBarriers = &host;
	vkCmdPipelineBarrier2(commands, &dependency);
}

static int capture_pixels(
	const char *path,
	const uint8_t *pixels,
	size_t bytes)
{
	FILE *file = fopen(path, "wb");
	int success;

	if (!file)
	{
		perror(path);
		return 0;
	}
	success = fwrite(pixels, 1, bytes, file) == bytes;
	if (fclose(file) || !success)
	{
		fprintf(stderr, "Failed to write RGBA capture %s\n", path);
		return 0;
	}
	return 1;
}

static void expected_layers(
	const struct vulkan_target *target,
	unsigned samples,
	unsigned x,
	unsigned y,
	uint8_t *rgba)
{
	static const uint8_t violet[] = {112, 72, 232, 255};
	static const uint8_t orange[] = {248, 120, 48, 255};
	static const uint8_t cyan[] = {48, 224, 200, 255};
	uint8_t background[] = {8, 24, 48, 255};
	unsigned w = target->extent.width, h = target->extent.height;
	unsigned edge = 5 * w / 8, i;
	int first_row = y >= h / 8 && y < 7 * h / 8;
	int second = x >= 3 * w / 8 && x < 7 * w / 8 && y >= h / 4 && y < 3 * h / 4;
	const uint8_t *inside, *outside;

	background[0] += 8 * (target->serial % 8);
	inside = second && y >= 3 * h / 8 && y < 5 * h / 8 ? cyan : violet;
	outside = second ? orange : background;
	if (first_row && x == edge && samples > 1)
	{
		/* (one sample lies inside. All channel differences divide evenly.) */
		for (i = 0; i < 4; i++)
			rgba[i] = (inside[i] + (samples - 1) * outside[i]) / samples;
	}
	else
		memcpy(rgba, first_row && x >= w / 8 && x < edge ? inside : outside, 4);
}

/* ---------- public code */

int vulkan_load_rendering(
	struct vulkan_probe *probe)
{
	LOAD_DEVICE(vkCmdPipelineBarrier2, vkCmdPipelineBarrier2);
	LOAD_DEVICE(vkCmdBeginRendering, vkCmdBeginRendering);
	LOAD_DEVICE(vkCmdEndRendering, vkCmdEndRendering);
	LOAD_DEVICE(vkCmdCopyBufferToImage, vkCmdCopyBufferToImage);
	LOAD_DEVICE(vkCmdCopyImageToBuffer, vkCmdCopyImageToBuffer);
	LOAD_DEVICE(vkInvalidateMappedMemoryRanges, vkInvalidateMappedMemoryRanges);
	return 1;
}

int vulkan_record_target(
	struct vulkan_probe *probe,
	struct vulkan_target *target,
	VkCommandBuffer commands)
{
	if (probe->mode != probe_clear && !vulkan_upload_triangle(probe, target, commands))
		return 0;
	if (probe->draws)
	{
		if (target->mirror.texture_dirty)
		{
			unsigned start = offsetof(struct draw_upload, pixels);
			unsigned stride = DRAW_TEXELS * sizeof(uint32_t);

			upload_texture(probe, target, commands, target->texture.image, start, 1, 1);
			upload_texture(probe, target, commands, target->volume.image, start + stride, 1, 2);
			upload_texture(probe, target, commands, target->cube.image, start + 3 * stride, 6, 1);
		}
	}
	else if (target->texture.image)
		upload_texture(probe, target, commands, target->texture.image, sizeof(struct triangle_data), 1, 1);
	begin_target(probe, target, commands);
	if (probe->mode != probe_clear)
		vulkan_draw_triangle(probe, target, commands);
	vkCmdEndRendering(commands);
	copy_colour(target, commands);
	return 1;
}

int vulkan_check_target(
	struct vulkan_probe *probe,
	struct vulkan_target *target)
{
	VkMappedMemoryRange range = {0};
	const uint8_t *pixels = target->readback.mapped;
	const uint8_t *actual;
	uint8_t clear[4] = {12, 26, 52, 255};
	uint8_t shaded[4] = {0, 0, 0, 255};
	const uint8_t *expected;
	unsigned red;
	unsigned x, y;

	if (!target->readback.coherent)
	{
		range.sType = VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE;
		range.memory = target->readback.memory;
		range.size = VK_WHOLE_SIZE;
		if (!vulkan_success("vkInvalidateMappedMemoryRanges",
			vkInvalidateMappedMemoryRanges(probe->device, 1, &range)))
			return 0;
	}
	if (probe->draws)
	{
		unsigned bytes = TARGET_WIDTH * TARGET_HEIGHT * 4;
		FILE *output = probe->draws->output;

		return !fseek(output, target->serial * bytes, SEEK_SET) && fwrite(pixels, 1, bytes, output) == bytes;
	}
	clear[0] += target->serial % 61;
	for (y = 0; y < target->extent.height; y++)
	{
		for (x = 0; x < target->extent.width; x++)
		{
			expected = clear;
			if (probe->mode == probe_depth)
			{
				expected_layers(target, probe->samples, x, y, shaded);
				expected = shaded;
			}
			else if (target->texture.image && vulkan_expected_texture(probe, target->serial, x, y, shaded))
				expected = shaded;
			else if (probe->mode == probe_triangle && x >= 32 && y >= 16 && x + 2 * y <= 254)
			{
				/* (the edge x + 2y = 256 misses every pixel centre. Red and blue
				   vary by two thirds per column, so rounding never has a tie.) */
				red = (2 * (x - 32) + 2) / 3;
				shaded[0] = 112 + red;
				shaded[1] = 41 + 2 * (y - 16) + target->serial % 17;
				shaded[2] = 235 - red;
				expected = shaded;
			}
			actual = pixels + 4 * (y * target->extent.width + x);
			if (memcmp(actual, expected, 4))
			{
				fprintf(stderr, "Frame %u pixel (%u,%u) expected %u %u %u %u, got %u %u %u %u\n",
					target->serial, x, y, expected[0], expected[1], expected[2], expected[3],
					actual[0], actual[1], actual[2], actual[3]);
				return 0;
			}
		}
	}
	return !probe->capture || target->serial || capture_pixels(probe->capture, pixels,
		(size_t)target->extent.width * target->extent.height * 4);
}
