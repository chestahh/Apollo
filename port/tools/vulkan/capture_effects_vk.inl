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

void capture_effect_vk(unsigned id, const char *path)
{
	struct image *src = images[id];
	struct snapshot *shot;
	VkBufferImageCopy copy = {0};
	VkBufferCreateInfo info = { VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO };
	VkMemoryRequirements needs;

	if (!src || snapshot_count == SDL_arraysize(snapshots)) abort();
	shot = &snapshots[snapshot_count++];
	SDL_snprintf(shot->file, sizeof(shot->file), "%s-%ux%u.rgba", path, src->size.width, src->size.height);
	info.size = shot->bytes = src->size.width * src->size.height * 4;
	info.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
	CHECK(vkCreateBuffer(device, &info, NULL, &shot->buffer));
	vkGetBufferMemoryRequirements(device, shot->buffer, &needs);
	CHECK(allocate(&needs, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
		VK_NULL_HANDLE, &shot->memory));
	CHECK(vkBindBufferMemory(device, shot->buffer, shot->memory, 0));
	copy.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
	copy.imageSubresource.layerCount = 1;
	copy.imageExtent = src->size;
	transition(src, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
	record_commands(frame);
	vkCmdCopyImageToBuffer(commands, src->image, src->layout, shot->buffer, 1, &copy);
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
