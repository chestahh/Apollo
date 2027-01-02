/*
PREPARE.INL

Remember the game pipelines a map used. The driver cache can speed up
compilation, but it cannot tell us which combinations to ask for at load.
*/

#define PREPARE_VERSION 2
#define PREPARE_BYTES offsetof(struct pipeline, handle)

static struct
{
	char *path;
	unsigned count, saved;
	int complete, overflow;
	struct pipeline *entries[1024];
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

/* Keep the map's material variants even when the player never saw
   them. A second visit then needs no synthetic material draws. */
static void record_pipeline(struct pipeline *entry)
{
	if (!prepare.path || entry->recorded) return;
	if (prepare.count == SDL_arraysize(prepare.entries))
	{
		prepare.overflow = 1;
		return;
	}
	entry->recorded = 1;
	prepare.entries[prepare.count++] = entry;
}

static void save_recipes(void)
{
	unsigned char *data;
	unsigned i;

	if (!prepare.complete || prepare.saved == prepare.count) return;
	data = SDL_malloc(prepare.count * PREPARE_BYTES);
	if (!data) return;
	for (i = 0; i < prepare.count; i++)
		memcpy(data + i * PREPARE_BYTES, prepare.entries[i], PREPARE_BYTES);
	if (write_cache_file(prepare.path, PREPARE_VERSION, data, prepare.count * PREPARE_BYTES))
		prepare.saved = prepare.count;
	SDL_free(data);
}

void vulkan_finish_materials(void)
{
	unsigned i;

	vulkan_finish_preparation();
	if (!prepare.path || !prepare.count || prepare.overflow) return;
	for (i = 0; i < prepare.count; i++)
		if (!prepare.entries[i]->handle) return;
	prepare.complete = 1;
	save_recipes();
	if (pipeline_cache.handle) write_pipeline_cache();
	platform_log("Vulkan: prepared %u map pipelines", prepare.count);
}

void vulkan_prepare_end(void)
{
	unsigned i;

	vulkan_finish_preparation();
	save_recipes();
	for (i = 0; i < prepare.count; i++) prepare.entries[i]->recorded = 0;
	SDL_free(prepare.path);
	SDL_zero(prepare);

	/* Only pipelines never used by a command buffer can be freed here. */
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
}

int vulkan_prepare_map(const char *root, const char *name, unsigned variant)
{
	char *directory;
	unsigned char *data;
	unsigned count, restored = 0, live = 0;
	size_t bytes = 0, i;

	vulkan_prepare_end();
	if (!pipeline_cache.handle || !root || !*root || !name || !*name) return 0;
	if (SDL_asprintf(&directory, "%s/shader_cache", root) < 0) return 0;
	if (SDL_CreateDirectory(directory))
		SDL_asprintf(&prepare.path, "%s/vulkan-%08x-%08x.recipes", directory, SDL_crc32(0, name, SDL_strlen(name)), variant);
	SDL_free(directory);
	if (!prepare.path) return 0;
	data = read_cache_file(prepare.path, PREPARE_VERSION, SDL_arraysize(prepare.entries) * PREPARE_BYTES, &bytes);
	if (!data || bytes % PREPARE_BYTES)
	{
		SDL_free(data);
		return 0;
	}
	count = bytes / PREPARE_BYTES;
	for (i = 0; i < count; i++)
	{
		struct pipeline *entry = prepare_pipeline(data + i * PREPARE_BYTES, pipeline_cache.cache_control);

		if (!entry) break;
		if (!entry->prepared) live++;
		record_pipeline(entry);
		map_loading_cached_programs(i, count);
	}
	SDL_free(data);
	vulkan_finish_preparation();
	if (i != count || prepare.overflow) return 0;
	for (i = 0; i < prepare.count; i++)
	{
		struct pipeline *entry = prepare.entries[i];

		if (!entry->handle) return 0;
		if (entry->prepared && entry->cache_only) restored++;
	}
	prepare.complete = 1;
	prepare.saved = count;
	if (live + restored < count) write_pipeline_cache();
	map_loading_cached_programs(count, count);
	platform_log("Vulkan: reused the map list (%u pipelines, %u cache-only hits)", count, restored);
	return 1;
}
