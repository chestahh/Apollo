/*
PREPARE.INL

Remember the game pipelines a map used. The driver cache can speed up
compilation, but it cannot tell us which combinations to ask for at load.
*/

#define PREPARE_VERSION 1
#define PREPARE_BYTES offsetof(struct pipeline, handle)

static struct
{
	char *path;
	unsigned count;
	struct pipeline *entries[512];
} prepare;

/* A recipe ends before the first handle. Never restore pointers, byte
   counts or compiler state. Rebuild the counts as for a live draw. */
static int valid_recipe(const struct vulkan_pipeline *key)
{
	const struct vulkan_layout *layout = &key->layout;
	unsigned i;

	if (key->attached > 1 || key->topology > VK_PRIMITIVE_TOPOLOGY_TRIANGLE_FAN ||
		key->cull > VK_CULL_MODE_BACK_BIT || key->colour > 15 || key->blend > 1 ||
		key->source > VK_BLEND_FACTOR_SRC_ALPHA_SATURATE || key->destination > VK_BLEND_FACTOR_SRC_ALPHA_SATURATE ||
		key->operation > VK_BLEND_OP_MAX || key->depth > 1 || key->write > 1 || key->compare > VK_COMPARE_OP_ALWAYS ||
		key->surface > 1 || key->format > screen_index(DEEP_COLOUR) || key->coverage > 1 ||
		layout->count > DRAW_ATTRIBUTES) return 0;
	if (key->samples == 1)
	{
		if (key->coverage) return 0;
	}
	else
	{
		if (key->samples != 2 && key->samples != 4 && key->samples != 8) return 0;
		if (supported_sample_count(key->samples) != key->samples) return 0;
	}
	for (i = 0; i < layout->count; i++)
		if (layout->stride[i] > 2048 || (layout->stride[i] & 3)) return 0;
	for (i = 0; layout->count && i < DRAW_ATTRIBUTES; i++)
	{
		unsigned format = layout->attribute[i].format;

		if (layout->attribute[i].binding >= layout->count || layout->attribute[i].offset > 2047 ||
			!vulkan_vertex_format(format)) return 0;
		switch (format)
		{
		case VK_FORMAT_R32_SFLOAT:
		case VK_FORMAT_R32G32_SFLOAT:
		case VK_FORMAT_R32G32B32_SFLOAT:
		case VK_FORMAT_R32G32B32A32_SFLOAT:
		case VK_FORMAT_R8G8_UNORM:
		case VK_FORMAT_R16_SNORM:
		case VK_FORMAT_R16G16_SNORM:
		case VK_FORMAT_R16G16B16A16_SNORM:
		case VK_FORMAT_R8G8B8A8_UNORM:
			break;
		default:
			return 0;
		}
	}
	return 1;
}

static struct pipeline *prepare_pipeline(const unsigned char *data, int cache_only)
{
	struct pipeline recipe, *entry;
	struct draw_state state = {0};

	memcpy(&recipe, data, PREPARE_BYTES);
	state.length = recipe.instructions[0] & 65535;
	if (state.length > VULKAN_SHORT_PROGRAM + 1 || !valid_recipe(&recipe.key)) return NULL;
	memcpy(&state.modes, recipe.program + 1, offsetof(struct draw_state, c) - offsetof(struct draw_state, modes));
	if ((state.stages & 255) > SDL_arraysize(state.combiner)) return NULL;
	memcpy(state.program, recipe.instructions + 1, sizeof(recipe.instructions) - sizeof(uint32_t));
	entry = find_pipeline(&recipe.key, &state, recipe.instructions[0], recipe.program[0]);
	if (!entry->compiler && !entry->handle)
	{
		entry->cache_only = cache_only;
		prepare_game_pipeline(entry, 1);
	}
	return entry;
}

void vulkan_prepare_end(void)
{
	unsigned char *data;
	unsigned i;

	/* A real draw takes ownership of a prepared pipeline. Only those
	   never referenced by a command buffer can be freed immediately. */
	vulkan_finish_preparation();
	for (i = 0; i < SDL_arraysize(pipelines); i++)
	{
		struct pipeline **link = &pipelines[i];

		while (*link)
		{
			struct pipeline *entry = *link;

			if (entry->prepared)
			{
				*link = entry->next;
				vkDestroyPipeline(device, entry->handle, NULL);
				SDL_free(entry);
			}
			else link = &entry->next;
		}
	}
	if (!prepare.path) return;
	data = prepare.count ? SDL_malloc(prepare.count * PREPARE_BYTES) : NULL;
	for (i = 0; i < prepare.count; i++)
	{
		if (data) memcpy(data + i * PREPARE_BYTES, prepare.entries[i], PREPARE_BYTES);
		prepare.entries[i]->recorded = 0;
	}
	if (data)
	{
		write_cache_file(prepare.path, PREPARE_VERSION, data, prepare.count * PREPARE_BYTES);
		SDL_free(data);
	}
	SDL_free(prepare.path);
	SDL_zero(prepare);
}

void vulkan_prepare_map(const char *root, const char *name, int compile)
{
	char *directory;
	unsigned char *data;
	struct pipeline *entries[SDL_arraysize(prepare.entries)];
	unsigned count = 0, loaded = 0;
	size_t bytes = 0, i;

	vulkan_prepare_end();
	/* As with OpenGL's map list, load cached programs before the first
	   view that needs them. Only shader preparation may compile misses. */
	if (!compile && (!pipeline_cache.handle || !pipeline_cache.cache_control)) return;
	if (!root || !*root || !name || !*name) return;
	if (SDL_asprintf(&directory, "%s/shader_cache", root) < 0) return;
	if (SDL_CreateDirectory(directory))
		SDL_asprintf(&prepare.path, "%s/vulkan-%08x.recipes", directory, SDL_crc32(0, name, SDL_strlen(name)));
	SDL_free(directory);
	if (!prepare.path) return;
	data = read_cache_file(prepare.path, PREPARE_VERSION, SDL_arraysize(prepare.entries) * PREPARE_BYTES, &bytes);
	if (data && !(bytes % PREPARE_BYTES))
	{
		for (i = 0; i < bytes; i += PREPARE_BYTES)
		{
			struct pipeline *entry;

			map_loading_cached_programs(i / PREPARE_BYTES, bytes / PREPARE_BYTES);
			entry = prepare_pipeline(data + i, !compile);
			if (entry) entries[count++] = entry;
		}
		vulkan_finish_preparation();
		for (i = 0; i < count; i++)
			if (entries[i]->handle) loaded++;
		map_loading_cached_programs(count, count);
	}
	SDL_free(data);
	if (compile) SDL_Log("Vulkan: prepared %u recorded pipelines", loaded);
	else SDL_Log("Vulkan: restored %u cached pipelines", loaded);
}
