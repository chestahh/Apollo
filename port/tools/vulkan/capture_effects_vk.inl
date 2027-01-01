/* Compiled only in build_capture.py's private copy of vulkan.c.
Keep the transfer destinations separate from all live vertex bindings. */
struct snapshot
{
	char file[600];
	VkBuffer buffer;
	VkDeviceMemory memory;
	VkDeviceSize bytes;
};

static struct snapshot snapshots[128];
static unsigned snapshot_count;

static struct snapshot *snapshot_new(const char *path, unsigned width, unsigned height, unsigned stride, const char *ext)
{
	struct snapshot *shot;
	VkBufferCreateInfo info = { VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO };
	VkMemoryRequirements needs;

	if (snapshot_count == SDL_arraysize(snapshots)) abort();
	shot = &snapshots[snapshot_count++];
	SDL_snprintf(shot->file, sizeof(shot->file), "%s-%ux%u.%s", path, width, height, ext);
	info.size = shot->bytes = width * height * stride;
	info.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
	CHECK(vkCreateBuffer(device, &info, NULL, &shot->buffer));
	vkGetBufferMemoryRequirements(device, shot->buffer, &needs);
	CHECK(allocate(&needs, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
		VK_NULL_HANDLE, &shot->memory));
	CHECK(vkBindBufferMemory(device, shot->buffer, shot->memory, 0));
	return shot;
}

static void capture_image(unsigned id, const char *path, unsigned width, unsigned height, unsigned stride, const char *ext)
{
	struct image *src = images[id];
	struct snapshot *shot = snapshot_new(path, width, height, stride, ext);
	VkBufferImageCopy copy = {0};
	int unresolved = src->unresolved;

	copy.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
	copy.imageSubresource.layerCount = 1;
	copy.imageExtent = (VkExtent3D){width, height, 1};
	transition(src, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
	record_commands(frame);
	copy_to_host(commands, src->image, src->layout, shot->buffer, &copy);
	/* Reading the intermediate pixels can resolve the very samples
	   that the window shader is meant to read directly. */
	src->unresolved = unresolved;
}

void capture_effect_vk(unsigned id, const char *path)
{
	struct image *src = images[id];
	unsigned stride = src->format == COLOUR ? 4 : 8;
	capture_image(id, path, src->size.width, src->size.height, stride, stride == 4 ? "rgba" : "half");
}

static void capture_post_vk(const char *stage, unsigned id, unsigned width, unsigned height)
{
	extern int capture_post_path(char *, const char *);
	char path[512];
	unsigned stride = images[id]->format == VK_FORMAT_R8_UNORM ? 1 : images[id]->format == COLOUR ? 4 : 8;

	if (capture_post_path(path, stage)) capture_image(id, path, width, height, stride, "post");
}

static void capture_window_vk(void)
{
	extern int capture_post_path(char *, const char *);
	char path[512];
	const char *format;

	frame->window_snapshot = NULL;
	if (!frame->back_buffer || !capture_post_path(path, "window")) return;
	format = window_bits == 16 ? "rgba16f" : window_bits == 10 ?
		(window_format == VK_FORMAT_A2B10G10R10_UNORM_PACK32 ? "rgb10" : "bgr10") :
		(window_format == COLOUR ? "rgba8" : "bgra8");
	frame->window_snapshot = snapshot_new(path, extent.width, extent.height, window_bits == 16 ? 8 : 4, format);
}

static void copy_window_vk(struct frame *slot, VkImageMemoryBarrier *image)
{
	VkBufferImageCopy copy = {0};

	if (!slot->window_snapshot) return;
	image->newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
	image->dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
	vkCmdPipelineBarrier(slot->commands, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
		0, 0, NULL, 0, NULL, 1, image);
	copy.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
	copy.imageSubresource.layerCount = 1;
	copy.imageExtent = (VkExtent3D){extent.width, extent.height, 1};
	copy_to_host(slot->commands, image->image, image->newLayout, slot->window_snapshot->buffer, &copy);
	image->oldLayout = image->newLayout;
	image->srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
}

static void save_snapshots(void)
{
	if (!snapshot_count) return;
	CHECK(vkWaitForFences(device, 1, &frame->done, VK_TRUE, UINT64_MAX));
	while (snapshot_count)
	{
		struct snapshot *shot = &snapshots[--snapshot_count];
		void *data;

		CHECK(vkMapMemory(device, shot->memory, 0, VK_WHOLE_SIZE, 0, &data));
		if (!SDL_SaveFile(shot->file, data, (size_t)shot->bytes)) abort();
		vkDestroyBuffer(device, shot->buffer, NULL);
		vkFreeMemory(device, shot->memory, NULL);
	}
}
