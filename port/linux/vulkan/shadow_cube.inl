/*
SHADOW_CUBE.INL

Shadow depth passes on the desktop device. The light owner decides
which faces to preserve and which casters belong in each view.
*/

struct vulkan_mesh
{
	VkBuffer buffer;
	VkDeviceSize vertices, indices;
	unsigned elements;
	struct vulkan_mesh *next;
};

struct caster
{
	float light[4], coverage[4], uv[8], bones[64 * 16], projection[16];
};

static struct vulkan_mesh *caster_meshes;
static struct stream *caster_streams;
static struct image *caster_target, *caster_visibility;
static VkRect2D caster_tile;
static float caster_projection[16];
static unsigned caster_face;
static int rigid_pose_bound;
static float rigid_pose[16], rigid_light[4];

static void receiver_programs(unsigned format);

static void shadow_programs(void)
{
	struct pipeline entry = {0};
	struct vulkan_pipeline *key = &entry.key;
	VkFormatProperties spot;
	enum pipeline_kind kind;

	if (shadow_vertex) return;
	shadow_vertex = shader("shadow.vert.spv");
	shadow_fragment = shader("shadow.frag.spv");
	sky_fragment = shader("shadow.sky.frag.spv");
	entry.instructions[0] = driver_id == VK_DRIVER_ID_MESA_LLVMPIPE;
	entry.instructions[1] = driver_id == VK_DRIVER_ID_NVIDIA_PROPRIETARY;
	key->topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
	key->depth = key->write = 1;
	key->compare = VK_COMPARE_OP_GREATER;
	key->layout.count = 1;
	key->layout.stride[0] = sizeof(struct modern_shadow_vertex);
	key->layout.attribute[0].format = VK_FORMAT_R32G32B32_SFLOAT;
	key->layout.attribute[1].format = key->layout.attribute[3].format = VK_FORMAT_R32G32_SFLOAT;
	key->layout.attribute[2].format = VK_FORMAT_R32_SFLOAT;
	key->layout.attribute[1].offset = offsetof(struct modern_shadow_vertex, nodes);
	key->layout.attribute[2].offset = offsetof(struct modern_shadow_vertex, weight);
	key->layout.attribute[3].offset = offsetof(struct modern_shadow_vertex, uv);
	/* The spot array needs 24-bit depth. A device without that
	   attachment can still create the local and sun pipelines. */
	vkGetPhysicalDeviceFormatProperties(gpu, SPOT_DEPTH, &spot);
	for (kind = shadow_opaque; kind < shadow_pipeline_count; kind++)
	{
		if ((kind == spot_opaque || kind == spot_cutout) &&
			!(spot.optimalTilingFeatures & VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT)) continue;
		key->write = kind != shadow_enclosure;
		key->colour = kind == sky_visible || kind == sky_hidden;
		entry.program[0] = kind == sky_visible;
		CHECK(create_pipeline(&entry, key->colour ? sizeof(entry.program[0]) : 0, sizeof(entry.instructions[1]), kind));
		shadow_pipelines[kind] = entry.handle;
	}

	/* Prepare the ground receiver with the casters during map loading. */
	SDL_memset(&entry, 0, sizeof(entry));
	projector_vertex = shader("projector.vert.spv");
	projector_fragment = shader("projector.frag.spv");
	receiver_programs(colour ? attachment_index(colour->format) : 0);
}

static void receiver_programs(unsigned format)
{
	struct pipeline entry = {0};
	struct vulkan_pipeline *key = &entry.key;

	if (projector[format]) return;
	key->format = format / 4;
	key->samples = sample_count(colour);
	key->topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
	key->attached = key->blend = 1;
	key->colour = 7;
	key->source = VK_BLEND_FACTOR_ZERO;
	key->destination = VK_BLEND_FACTOR_SRC_COLOR;
	entry.program[0] = driver_id == VK_DRIVER_ID_NVIDIA_PROPRIETARY;
	entry.program[1] = driver_id == VK_DRIVER_ID_MESA_LLVMPIPE;
	CHECK(create_pipeline(&entry, 2 * sizeof(entry.program[0]), 0, projector_pipeline));
	projector[format] = entry.handle;
	key->source = VK_BLEND_FACTOR_DST_COLOR;
	key->destination = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
	entry.program[2] = 1;
	entry.program[3] = key->samples > 1;
	key->depth = depth_clamp;
	key->compare = VK_COMPARE_OP_GREATER_OR_EQUAL;
	CHECK(create_pipeline(&entry, 4 * sizeof(entry.program[0]), 0, projector_pipeline));
	sun_projector[format][0] = entry.handle;
	if (depth_clamp)
	{
		key->compare = VK_COMPARE_OP_LESS_OR_EQUAL;
		CHECK(create_pipeline(&entry, 4 * sizeof(entry.program[0]), 0, projector_pipeline));
		sun_projector[format][1] = entry.handle;
	}
}

static unsigned shadow_image(unsigned width, unsigned height, int cube, unsigned layers, int visibility)
{
	VkImageViewCreateInfo view = { VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO };
	struct image *image;
	unsigned id, i;
	VkResult result;

	if (!width || !height || width > max_2d || height > max_2d || width > max_shadow || height > max_shadow) return 0;
	id = vulkan_texture();
	image = images[id];
	view.format = visibility ? VK_FORMAT_R32_SFLOAT : layers ? SPOT_DEPTH : VK_FORMAT_D32_SFLOAT;
	result = try_create_image(id, view.format, layers ? 3 : cube ? 2 : 0, 1, width, height, layers ? layers : 1, 1);
	if (result != VK_SUCCESS) goto failed;
	view.image = image->image;
	view.viewType = VK_IMAGE_VIEW_TYPE_2D;
	view.subresourceRange = image->range;
	view.subresourceRange.layerCount = 1;
	for (i = 0; (cube || layers) && i < image->range.layerCount; i++)
	{
		view.subresourceRange.baseArrayLayer = i;
		result = vkCreateImageView(device, &view, NULL, &image->faces[i]);
		if (result != VK_SUCCESS)
		{
			image->faces[i] = VK_NULL_HANDLE;
			goto failed;
		}
	}
	shadow_programs();
	return id;

failed:
	/* This map was never submitted. Return the allocation to the driver
	   before the light owner falls back to unshadowed lighting. */
	destroy_image(image);
	images[id] = NULL;
	SDL_Log("Vulkan: cannot create %u x %u shadow map (%d)", width, height, result);
	return 0;
}

unsigned vulkan_shadow_cube(unsigned side)
{
	return shadow_image(side, side, 1, 0, 0);
}

unsigned vulkan_shadow_map(unsigned side)
{
	return shadow_image(side, side, 0, 0, 0);
}

unsigned vulkan_shadow_spots(unsigned side, unsigned layers)
{
	if (layers != 1 && layers != 5) return 0;
	return shadow_image(side, side, 0, layers, 0);
}

unsigned vulkan_shadow_atlas(unsigned width, unsigned height, int visibility)
{
	return shadow_image(width, height, 0, 0, visibility);
}

struct vulkan_mesh *vulkan_shadow_mesh(const struct modern_shadow_vertex *vertices, unsigned count,
	const uint16_t *indices, unsigned elements)
{
	struct vulkan_mesh *mesh = SDL_malloc(sizeof(*mesh));
	unsigned size = count * sizeof(*vertices);
	unsigned char *mapped;

	if (!mesh) return NULL;
	mapped = reserve_stream(&caster_streams, size + elements * sizeof(*indices), &mesh->buffer, &mesh->vertices, STREAM_SIZE);
	memcpy(mapped, vertices, size);
	memcpy(mapped + size, indices, elements * sizeof(*indices));
	mesh->elements = elements;
	mesh->indices = mesh->vertices + size;
	mesh->next = caster_meshes;
	caster_meshes = mesh;
	return mesh;
}

void vulkan_shadow_release_meshes(void)
{
	while (caster_meshes)
	{
		struct vulkan_mesh *mesh = caster_meshes;

		caster_meshes = mesh->next;
		SDL_free(mesh);
	}
	/* Recorded draws own offsets into these buffers until the fence. */
	while (caster_streams)
	{
		struct stream *stream = caster_streams;

		caster_streams = stream->next;
		stream->next = frame->retired_meshes;
		frame->retired_meshes = stream;
	}
}

void vulkan_shadow_copy(unsigned src, unsigned dst, unsigned face, unsigned count,
	int x, int y, unsigned w, unsigned h)
{
	struct image *source = images[src], *destination = images[dst];
	VkImageCopy copy = {0};
	unsigned faces = ((1u << count) - 1) << face;
	struct command *command;

	copy.srcSubresource.aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT;
	copy.srcSubresource.baseArrayLayer = face;
	copy.srcSubresource.layerCount = count;
	copy.dstSubresource = copy.srcSubresource;
	copy.srcOffset.x = copy.dstOffset.x = x;
	copy.srcOffset.y = copy.dstOffset.y = y;
	copy.extent.width = w;
	copy.extent.height = h;
	copy.extent.depth = 1;
	end_rendering();
	if (source->layout != VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL)
		transition(source, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
	/* A view cube may be reused without a receiver sampling it first. */
	if (destination->layout != VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL || (destination->face_writes & faces))
	{
		transition(destination, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
		destination->face_writes = 0;
	}
	destination->face_writes |= faces;
	command = enqueue(copy_image);
	command->data.copy.source = source->image;
	command->data.copy.destination = destination->image;
	command->data.copy.region = copy;
}

static void begin_shadow_face(int clear, int whole)
{
	struct command *command;
	unsigned bit = 1u << caster_face;

	if (rendering) return;
	/* Different faces have disjoint layers. Wait for previous depth writes
	   only when reopening a face or changing the whole cube's layout. */
	if (caster_target->layout != VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL ||
		(caster_target->face_writes & bit))
	{
		transition(caster_target, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL);
		caster_target->face_writes = 0;
	}
	caster_target->face_writes |= bit;
	if (caster_visibility) transition(caster_visibility, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
	command = enqueue(start_pass);
	command->data.pass.colour = caster_visibility ? caster_visibility->view : VK_NULL_HANDLE;
	command->data.pass.mask = VK_NULL_HANDLE;
	command->data.pass.depth = caster_target->kind ? caster_target->faces[caster_face] : caster_target->view;
	command->data.pass.stencil = 0;
	command->data.pass.area = caster_tile;
	if (whole)
		command->data.pass.area = (VkRect2D){{0, 0}, {caster_target->size.width, caster_target->size.height}};
	command->data.pass.clear = clear;
	rendering = 1;
}

void vulkan_shadow_face(unsigned cube, unsigned face, int clear)
{
	end_rendering();
	caster_target = images[cube];
	caster_visibility = NULL;
	caster_tile = (VkRect2D){{0, 0}, {caster_target->size.width, caster_target->size.height}};
	caster_face = face;
	rigid_pose_bound = 0;
	if (clear) begin_shadow_face(1, 0);
}

void vulkan_shadow_project(unsigned target, const float projection[16], unsigned layer, int clear)
{
	memcpy(caster_projection, projection, sizeof(caster_projection));
	vulkan_shadow_face(target, layer, clear);
}

void vulkan_shadow_tile(unsigned target, unsigned visibility, const float projection[16],
	int x, int y, int side, int clear, int whole)
{
	vulkan_shadow_project(target, projection, 0, 0);
	if (visibility) caster_visibility = images[visibility];
	caster_tile = (VkRect2D){{x, y}, {side, side}};
	if (clear) begin_shadow_face(1, whole);
}

static void shadow_cast(const struct vulkan_mesh *mesh, const float *light, const float *pose,
	unsigned nodes, unsigned alpha, const float *uv, float camouflage, int probe, const unsigned char *owners, int sky)
{
	struct recorded_draw *item;
	VkBuffer buffer = VK_NULL_HANDLE;
	VkDeviceSize offset = 0;
	VkDescriptorSet set = VK_NULL_HANDLE;
	enum pipeline_kind variant = probe ? shadow_enclosure : alpha || camouflage > 0 ? shadow_cutout : shadow_opaque;
	int rigid = mesh && nodes == 1 && !alpha && !camouflage;
	unsigned count = mesh ? mesh->elements : 0;
	unsigned first = 0, end = count;

	/* Sky ownership is per complete triangle. GL ignores a trailing
	   index or pair of indices in a triangle list. */
	if (owners)
	{
		count -= count % 3;
		if (!count) return;
	}
	if (caster_target->kind == 3) variant = variant == shadow_cutout ? spot_cutout : spot_opaque;
	/* Consecutive opaque BSP parts share one transform. Compare the
	   original floats without reading back the mapped uniform buffer. */
	if (!rigid || !rigid_pose_bound || memcmp(rigid_pose, pose, sizeof(rigid_pose)) ||
		memcmp(rigid_light, light, sizeof(rigid_light)))
	{
		struct vulkan_draw draw = {0};
		struct caster *caster = (struct caster *)reserve(sizeof(*caster), &buffer, &offset);

		if (mesh)
		{
			memcpy(caster->light, light, sizeof(caster->light));
			memcpy(caster->bones, pose, nodes * 16 * sizeof(float));
		}
		caster->coverage[0] = alpha != 0;
		caster->coverage[1] = camouflage;
		caster->coverage[2] = mesh ? (float)caster_face : 6;
		if (caster_target->kind != 2)
		{
			caster->coverage[2] = 7;
			memcpy(caster->projection, caster_projection, sizeof(caster_projection));
		}
		if (alpha)
		{
			memcpy(caster->uv, uv, sizeof(caster->uv));
			draw.texture[0] = alpha;
			draw.sampler[0].min = draw.sampler[0].mag = VK_FILTER_LINEAR;
		}
		set = draw_set(&draw, buffer, sizeof(*caster));
		rigid_pose_bound = rigid;
		if (rigid)
		{
			memcpy(rigid_pose, pose, sizeof(rigid_pose));
			memcpy(rigid_light, light, sizeof(rigid_light));
		}
	}
	/* A new cutout texture or a query reset can end the depth pass. */
	begin_shadow_face(0, 0);
	do
	{
		/* Preserve the BSP's triangle order at equal depths. Only
		   adjacent triangles belonging to the same sky can share a draw. */
		if (owners)
		{
			int lit = owners[first / 3] == sky;
			variant = lit ? sky_visible : sky_hidden;
			end = first + 3;
			while (end < count && (owners[end / 3] == sky) == lit) end += 3;
		}
		item = queue_draw(shadow_pipelines[variant], set, offset);
		item->bindings = 1;
		item->buffers[0] = mesh ? mesh->buffer : buffer;
		item->offsets[0] = mesh ? mesh->vertices % sizeof(struct modern_shadow_vertex) : offset;
		item->elements = end - first;
		item->vertices = 3;
		if (mesh)
		{
			item->indices = mesh->buffer;
			item->index_offset = mesh->indices + first * sizeof(unsigned short);
			item->base = (int)(mesh->vertices / sizeof(struct modern_shadow_vertex));
		}
		memset(&item->state, 0, sizeof(item->state));
		item->state.viewport.x = (float)caster_tile.offset.x;
		item->state.viewport.y = (float)caster_tile.offset.y;
		item->state.viewport.width = item->state.viewport.height = (float)caster_tile.extent.width;
		item->state.viewport.maxDepth = 1;
		first = end;
		set = VK_NULL_HANDLE;
	}
	while (first < count);
}

void vulkan_shadow_cast(const struct vulkan_mesh *mesh, const float *light, const float *pose,
	unsigned nodes, unsigned alpha, const float *uv, float camouflage, int probe)
{
	shadow_cast(mesh, light, pose, nodes, alpha, uv, camouflage, probe, NULL, 0);
}

void vulkan_shadow_bsp(const struct vulkan_mesh *mesh, const float *light, const float *pose,
	unsigned nodes, unsigned alpha, const float *uv, const unsigned char *owners, int sky)
{
	shadow_cast(mesh, light, pose, nodes, alpha, uv, 0, 0, owners, sky);
}

void vulkan_shadow_end(void)
{
	end_rendering();
	caster_target = caster_visibility = NULL;
}

/* All projected objects in a view use the depth from before the first
   projection. Sample only depth, keeping stencil on the game target. */
/* A model and a wall can share a pixel. Sample both aspects so only
   world samples contribute to the projected shadow. */
static int resolve_world_depth(unsigned *scene, int copied, int reversed)
{
	struct image *c = colour, *z = depth, *src = images[z->multisample];
	struct post_state state = {0};
	unsigned w = src->size.width, h = src->size.height;

	if (copied && images[*scene] && images[*scene]->format == VK_FORMAT_R32_SFLOAT &&
		images[*scene]->size.width == w && images[*scene]->size.height == h) return 1;
	if (!post_image(scene, VK_FORMAT_R32_SFLOAT, w, h)) return 0;
	if (!src->faces[0])
	{
		VkImageViewCreateInfo view = { VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO };

		view.image = src->image;
		view.format = src->format;
		view.viewType = VK_IMAGE_VIEW_TYPE_2D;
		view.subresourceRange = src->range;
		view.subresourceRange.aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT;
		CHECK(vkCreateImageView(device, &view, NULL, &src->faces[0]));
		view.subresourceRange.aspectMask = VK_IMAGE_ASPECT_STENCIL_BIT;
		CHECK(vkCreateImageView(device, &view, NULL, &src->faces[1]));
	}
	if (!resolve_fragment) resolve_fragment = shader("resolve.frag.spv");
	state.metrics[0] = reversed ? 0 : 1;
	post_draw(post_resolve_depth, *scene, z->multisample, 0, 0, 0, 0, w, h, &state);
	end_rendering();
	colour = c;
	depth = z;
	return 1;
}

int vulkan_shadow_snapshot(unsigned *scene, int copied, int reversed)
{
	struct image *image = images[*scene];
	struct command *command;
	VkImageCopy copy = {0};

	if (!depth || !colour) return 0;
	if (depth->multisample) return resolve_world_depth(scene, copied, reversed);
	if (!image || image->format != depth_format || image->size.width != depth->size.width || image->size.height != depth->size.height)
	{
		vulkan_delete(*scene);
		*scene = vulkan_texture();
		image = images[*scene];
		if (try_create_image(*scene, depth_format, 0, 1, depth->size.width, depth->size.height, 1, 0) != VK_SUCCESS)
		{
			destroy_image(image);
			images[*scene] = NULL;
			*scene = 0;
			return 0;
		}
	}
	else if (copied) return 1;
	transition(depth, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
	transition(image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
	copy.srcSubresource.aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT;
	copy.srcSubresource.layerCount = 1;
	copy.dstSubresource = copy.srcSubresource;
	copy.extent = image->size;
	command = enqueue(copy_image);
	command->data.copy.source = depth->image;
	command->data.copy.destination = image->image;
	command->data.copy.region = copy;
	return 1;
}

void vulkan_shadow_receive(unsigned scene, unsigned shadow, const int rect[4], const struct vulkan_projection *projection)
{
	struct vulkan_draw draw = {0};
	struct recorded_draw *item;
	int sun = projection->sunlight == 1;
	unsigned format = attachment_index(colour->format);
	VkDescriptorSet set;
	VkBuffer buffer;
	VkDeviceSize offset;

	if (!rect[2] || !rect[3]) return;
	draw.environment[0] = scene;
	if (projection->spots.mask) draw.spots = shadow;
	else draw.environment[1] = shadow;
	if (projection->sunlight) draw.sun = &projection->sun;
	memcpy(reserve(sizeof(*projection), &buffer, &offset), projection, sizeof(*projection));
	set = draw_set(&draw, buffer, sizeof(*projection));
	colour->written = ++target_write;
	begin_rendering();
	receiver_programs(format);
	item = queue_draw(sun ? sun_projector[format][depth_clamp && projection->reversed] : projector[format], set, offset);
	item->bindings = 1;
	item->buffers[0] = buffer;
	item->offsets[0] = offset;
	item->vertices = sun && depth_clamp ? 36 : 3;
	item->elements = 0;
	/* The volume uses the full game viewport. For other lights the
	   triangle covers just the conservative scissor. */
	memset(&item->state, 0, sizeof(item->state));
	item->state.viewport.x = (float)rect[0];
	item->state.viewport.y = (float)rect[1];
	item->state.viewport.width = (float)rect[2];
	item->state.viewport.height = (float)rect[3];
	item->state.viewport.maxDepth = 1;
	item->state.stencil.enabled = 1;
	item->state.stencil.test = VK_COMPARE_OP_EQUAL;
	item->state.reference = 128;
	item->state.read_mask = 129;
}

/* Reuse the nonblocking visibility batches. If a later probe has
already taken the slot, redraw rather than accepting an old result. */
unsigned vulkan_shadow_query_end(void)
{
	unsigned slot;

	if (!active_test) return 0;
	if (!++shadow_query) shadow_query++;
	slot = shadow_query % SDL_arraysize(shadow_results);
	shadow_results[slot].number = shadow_query;
	shadow_results[slot].visible = 2;
	vulkan_visibility_end(UINT32_MAX, shadow_query, 1);
	return shadow_query;
}
