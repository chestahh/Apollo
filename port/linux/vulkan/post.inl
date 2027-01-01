/*
POST.INL

The window's 3D view ends before the HUD. Keep the scratch images at
back buffer scale so adjacent views can reuse them without reallocating.
*/

struct post_state
{
	float metrics[4], sigma, gain, padding[2], tone[4], bounds[4];
};

static VkPipeline post_pipelines[4 * SDL_arraysize(screen_formats)][post_count];
static unsigned scene, highlights, near_scratch, wide, wide_scratch, screenshot;
static unsigned aa_colour, edges, weights, area, search;

static void post_shutdown(void)
{
	unsigned i, j;

	for (i = 0; i < SDL_arraysize(post_pipelines); i++)
		for (j = 0; j < post_count; j++) vkDestroyPipeline(device, post_pipelines[i][j], NULL);
	vkDestroyShaderModule(device, post_vertex, NULL);
	vkDestroyShaderModule(device, post_fragment, NULL);
	vkDestroyShaderModule(device, average_fragment, NULL);
}

void vulkan_surface_end(void)
{
	if (surface_target) end_rendering();
	surface_target = NULL;
}

void vulkan_bloom_reset(void)
{
	vulkan_surface_end();
	vulkan_delete(surface_mask);
	surface_mask = surface_ready = 0;
	vulkan_delete(scene);
	vulkan_delete(highlights);
	vulkan_delete(near_scratch);
	vulkan_delete(wide);
	vulkan_delete(wide_scratch);
	scene = highlights = near_scratch = wide = wide_scratch = 0;
}

void vulkan_post_reset(void)
{
	vulkan_bloom_reset();
	vulkan_delete(screenshot);
	vulkan_delete(aa_colour);
	vulkan_delete(edges);
	vulkan_delete(weights);
	screenshot = aa_colour = edges = weights = 0;
}

static int post_image(unsigned *id, VkFormat format, unsigned width, unsigned height)
{
	struct image *image = images[*id];
	VkResult status;

	if (image && image->format == format && image->size.width == width && image->size.height == height) return 1;
	vulkan_delete(*id);
	*id = vulkan_texture();
	status = try_create_image(*id, format, 0, 1, width, height, 1, 1);
	if (status == VK_SUCCESS) return 1;
	SDL_Log("Vulkan: cannot allocate %u by %u post image (%d)", width, height, status);
	destroy_image(images[*id]);
	images[*id] = NULL;
	*id = 0;
	return 0;
}

int vulkan_surface_begin(unsigned target)
{
	struct image *image = images[target];

	surface_ready = 0;
	if (!image || !post_image(&surface_mask, VK_FORMAT_R8_UNORM, image->size.width, image->size.height)) return 0;
	multisample(images[surface_mask], sample_count(image));
	end_rendering();
	surface_target = image;
	return 1;
}

static VkPipeline post_program(enum post_pass pass)
{
	struct pipeline entry = {0};
	unsigned format = attachment_index(colour ? colour->format : window_format);

	if (post_pipelines[format][pass]) return post_pipelines[format][pass];
	if (!post_vertex)
	{
		post_vertex = shader("post.vert.spv");
		post_fragment = shader("post.frag.spv");
	}
	if ((pass == post_average || pass == post_average_present) && !average_fragment)
		average_fragment = shader("average.frag.spv");
	entry.key.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
	entry.key.format = format / 4;
	entry.key.samples = sample_count(colour);
	entry.key.colour = pass == post_tone_map || pass == post_fxaa || pass == post_blend ? 7 : 15;
	if (pass == post_composite)
	{
		/* Add light in the remaining headroom and preserve the game's alpha. */
		entry.key.colour = 7;
		entry.key.blend = 1;
		entry.key.source = VK_BLEND_FACTOR_ONE_MINUS_DST_COLOR;
		entry.key.destination = VK_BLEND_FACTOR_ONE;
	}
	entry.program[0] = pass;
	entry.program[1] = driver_id == VK_DRIVER_ID_NVIDIA_PROPRIETARY;
	CHECK(create_pipeline(&entry, 2 * sizeof(entry.program[0]), 0, post_pipeline));
	post_pipelines[format][pass] = entry.handle;
	return entry.handle;
}

static void post_draw_bound(enum post_pass pass, unsigned a, unsigned b, unsigned c,
	int x, int y, int width, int height, const struct post_state *state)
{
	struct vulkan_draw draw = {0};
	struct recorded_draw *item;
	VkBuffer buffer;
	VkDeviceSize offset;
	VkDescriptorSet set;
	unsigned i;

	if (pass == post_edges || pass == post_weights)
	{
		const float zero[4] = {0};

		/* Discarded pixels must not carry the previous view's edges. */
		vulkan_clear(1, zero, 0, 0, 0, 0, colour->size.width, colour->size.height);
	}
	if (pass == post_resolve_depth || pass == post_average || pass == post_average_present) draw.environment[0] = a;
	else draw.texture[0] = a;
	draw.texture[1] = b;
	draw.texture[2] = c;
	for (i = 0; i < 3; i++)
	{
		draw.sampler[i].min = draw.sampler[i].mag = VK_FILTER_LINEAR;
		draw.sampler[i].address[0] = draw.sampler[i].address[1] = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
	}
	memcpy(reserve(sizeof(*state), &buffer, &offset), state, sizeof(*state));
	set = draw_set(&draw, buffer, sizeof(*state));
	if (colour)
	{
		if (pass != post_average) colour->written = ++target_write;
		begin_rendering();
		item = queue_draw(post_program(pass), set, offset);
	}
	else
	{
		/* Keep the draw with its frame until the presentation thread
		   knows which swapchain image it can use. */
		SDL_assert(frame->window_count < SDL_arraysize(frame->window_draw));
		item = &frame->window_draw[frame->window_count++];
		item->first = 1;
		item->pipeline = post_program(pass);
		item->set = set;
		item->uniform = (uint32_t)offset;
		y = (int)extent.height - y - height;
	}
	item->bindings = 1;
	item->buffers[0] = buffer;
	item->offsets[0] = offset;
	item->vertices = 3;
	item->elements = 0;
	SDL_memset(&item->state, 0, sizeof(item->state));
	item->state.viewport = (VkViewport){(float)x, (float)y, (float)width, (float)height, 0, 1};
}

static void post_draw(enum post_pass pass, unsigned target, unsigned a, unsigned b, unsigned c,
	int x, int y, int width, int height, const struct post_state *state)
{
	vulkan_bind(target, 0);
	post_draw_bound(pass, a, b, c, x, y, width, height, state);
}

/* A texture can need resolving inside another draw's descriptor setup.
   Bind only the single-sample view for this draw. Keep the caller's
   targets, surface mask, write serial and visibility count intact. */
static void average_colour(struct image *image)
{
	struct image *c = colour, *z = depth;
	struct image target = *image;
	struct visibility_batch *test = active_test;
	struct post_state state = {0};

	end_rendering();
	target.multisample = 0;
	colour = &target;
	depth = NULL;
	active_test = NULL;
	state.metrics[0] = image->format == HDR_COLOUR ? 0 : image->format == DEEP_COLOUR ? 65535 : 255;
	post_draw_bound(post_average, image->multisample, 0, 0, 0, 0, image->size.width, image->size.height, &state);
	end_rendering();
	image->layout = target.layout;
	active_test = test;
	colour = c;
	depth = z;
}

static void bloom_blur(unsigned target, unsigned scratch, int w, int h, float sigma)
{
	struct post_state horizontal = {{1, 0, w, h}, sigma};
	struct post_state vertical = {{0, 1, w, h}, sigma};

	post_draw(post_blur, scratch, target, 0, 0, 0, 0, w, h, &horizontal);
	post_draw(post_blur, target, scratch, 0, 0, 0, 0, w, h, &vertical);
}

int vulkan_bloom(unsigned target, const int corners[4], float gain)
{
	int x = corners[0], y = corners[1], width = corners[2] - x, height = corners[3] - y;
	int w = (width + 3) / 4, h = (height + 3) / 4, ww = (w + 3) / 4, wh = (h + 3) / 4;
	struct post_state view = {{x, y, corners[2], corners[3]}};
	struct post_state quarter = {{0, 0, w, h}};
	struct post_state composite = {{x, y, w, h}, 0, gain};
	struct image *image = images[target];
	VkFormat format = image->format;
	int hdr = format == HDR_COLOUR;
	enum post_pass extract = hdr ? post_hdr_extract : post_extract;
	unsigned across = (image->size.width + 3) / 4, down = (image->size.height + 3) / 4;
	unsigned mask = surface_ready ? surface_mask : 0;

	surface_ready = 0;
	if (width <= 0 || height <= 0) return 1;
	if (!post_image(&scene, format, across, down) || !post_image(&highlights, format, across, down) ||
		!post_image(&near_scratch, format, across, down) ||
		!post_image(&wide, format, (across + 3) / 4, (down + 3) / 4) ||
		!post_image(&wide_scratch, format, (across + 3) / 4, (down + 3) / 4)) return 0;
	/* Estimate the surrounding brightness before extracting highlights.
	   Both broad blurs use the smaller pair of images. */
	post_draw(hdr ? post_hdr_scene : post_downsample, scene, target, 0, 0, 0, 0, w, h, &view);
	post_draw(post_downsample, wide, scene, 0, 0, 0, 0, ww, wh, &quarter);
	bloom_blur(wide, wide_scratch, ww, wh, 0.040f * h / 4);
	if (mask) extract = hdr ? post_hdr_surface : post_surface;
	post_draw(extract, highlights, target, wide, mask, 0, 0, w, h, &view);
	post_draw(post_downsample, wide, highlights, 0, 0, 0, 0, ww, wh, &quarter);
	bloom_blur(wide, wide_scratch, ww, wh, 0.030f * h / 4);
	bloom_blur(highlights, near_scratch, w, h, 0.009f * h);
	if (!hdr) post_draw(post_composite, target, highlights, wide, scene, x, y, width, height, &composite);
	return 1;
}


void vulkan_tone_map(unsigned target, const int corners[4], float gain, const float tone[4])
{
	int x = corners[0], y = corners[1], width = corners[2] - x, height = corners[3] - y;
	struct post_state state = {{x, y, (width + 3) / 4, (height + 3) / 4}, 0, gain};

	if (width <= 0 || height <= 0) return;
	memcpy(state.tone, tone, sizeof(state.tone));
	post_draw(post_tone_map, target, target, gain ? wide : 0, gain ? highlights : 0, x, y, width, height, &state);
}

static int smaa_table(unsigned *id, vulkan_smaa_lookup lookup, int is_area)
{
	unsigned width = is_area ? 160 : 64, height = is_area ? 560 : 16;
	unsigned bytes = width * height * (is_area ? 2 : 1);
	void *texels;

	if (*id) return 1;
	texels = SDL_malloc(bytes);
	if (texels && lookup(is_area, texels, bytes))
	{
		*id = vulkan_texture();
		vulkan_upload(*id, 0, 0, 1, 0, width, height, 1, is_area ? 6 : 5, 0, 0, texels);
	}
	else SDL_Log("Vulkan: cannot load SMAA lookup texture");
	SDL_free(texels);
	return *id != 0;
}

/* Like color_copy, take only the current view. Sampling the whole back
buffer would let SMAA detect edges against another player's HUD. */
static int copy_view(unsigned target, int x, int y, int w, int h)
{
	struct image *src = images[target], *dst;
	struct command *command;
	VkImageSubresourceLayers layer = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
	VkOffset3D origin = {x, y, 0};

	if (!post_image(&aa_colour, src->format, src->size.width, src->size.height)) return 0;
	dst = images[aa_colour];
	if (dst->layout == VK_IMAGE_LAYOUT_UNDEFINED && (w != src->size.width || h != src->size.height))
	{
		const float zero[4] = {0};

		vulkan_bind(aa_colour, 0);
		vulkan_clear(1, zero, 0, 0, 0, 0, dst->size.width, dst->size.height);
	}
	transition(src, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
	transition(dst, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
	command = enqueue(copy_image);
	command->data.copy.source = src->image;
	command->data.copy.destination = dst->image;
	command->data.copy.region = (VkImageCopy){layer, origin, layer, origin, {w, h, 1}};
	return 1;
}

void vulkan_anti_alias(unsigned target, const int corners[4], vulkan_smaa_lookup lookup)
{
	int x = corners[0], y = corners[1], w = corners[2] - x, h = corners[3] - y;
	unsigned width = images[target]->size.width, height = images[target]->size.height;
	struct post_state state = {{1.0f / width, 1.0f / height, width, height}};

	if (w <= 0 || h <= 0) return;
	if (!copy_view(target, x, y, w, h)) return;
	if (!lookup)
	{
		state.bounds[0] = (x + 0.5f) / width;
		state.bounds[1] = (y + 0.5f) / height;
		state.bounds[2] = (corners[2] - 0.5f) / width;
		state.bounds[3] = (corners[3] - 0.5f) / height;
		post_draw(post_fxaa, target, aa_colour, 0, 0, x, y, w, h, &state);
		return;
	}
	if (!smaa_table(&area, lookup, 1) || !smaa_table(&search, lookup, 0) ||
		!post_image(&edges, VK_FORMAT_R8G8_UNORM, width, height) ||
		!post_image(&weights, COLOUR, width, height)) return;
	post_draw(post_edges, edges, aa_colour, 0, 0, x, y, w, h, &state);
	post_draw(post_weights, weights, edges, area, search, x, y, w, h, &state);
	post_draw(post_blend, target, aa_colour, weights, 0, x, y, w, h, &state);
}

int vulkan_output(float scale, int dither, int rectangle[4])
{
	struct image *src = frame->back_buffer;
	struct post_state state = {0};
	int width, height;

	if (!src || (src->format == COLOUR && window_bits == 8 && !dither)) return 0;
	width = extent.width;
	height = width * src->size.height / src->size.width;
	if (height > extent.height)
	{
		height = extent.height;
		width = height * src->size.width / src->size.height;
	}
	if (!width || !height) return 0;
	rectangle[0] = (extent.width - width) / 2;
	rectangle[1] = (extent.height - height) / 2;
	rectangle[2] = width;
	rectangle[3] = height;
	state.metrics[0] = rectangle[0];
	state.metrics[1] = rectangle[1];
	state.metrics[2] = 1.0f / width;
	state.metrics[3] = 1.0f / height;
	state.bounds[0] = extent.height;
	if (window_bits == 16) state.sigma = scale;
	else if (dither) state.gain = window_bits == 10 ? 1023.0f : 255.0f;
	/* At native resolution each window pixel reads exactly one pair.
	   Avoid writing and sampling a full intermediate image. Keep the
	   ordinary resolve for filtering, letterboxing and other formats. */
	if (src->unresolved && src->format == DEEP_COLOUR && sample_count(src) == 2 &&
		driver_id == VK_DRIVER_ID_NVIDIA_PROPRIETARY &&
		src->size.width == extent.width && src->size.height == extent.height)
		post_draw(post_average_present, 0, src->multisample, 0, 0, 0, 0, width, height, &state);
	else
		post_draw(post_present, 0, back, 0, 0, rectangle[0], rectangle[1], width, height, &state);
	return 1;
}

void vulkan_fill(const int corners[4], const float color[3], const float ring[4])
{
	struct post_state state = {0};
	int x = SDL_max(corners[0], 0), y = SDL_max(corners[1], 0);
	int w = SDL_min(corners[2], (int)extent.width) - x;
	int h = SDL_min(corners[3], (int)extent.height) - y;

	if (w <= 0 || h <= 0 || frame->window_count >= SDL_arraysize(frame->window_draw)) return;
	memcpy(state.metrics, ring, sizeof(state.metrics));
	memcpy(state.tone, color, 3 * sizeof(float));
	state.bounds[0] = extent.height;
	post_draw(post_fill, 0, 0, 0, 0, x, y, w, h, &state);
}
