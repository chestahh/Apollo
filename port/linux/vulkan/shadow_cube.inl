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
static struct image *caster_target;
static float caster_projection[16];
static unsigned caster_face;
static int rigid_pose_bound;
static float rigid_pose[16], rigid_light[4];

static void shadow_programs(void)
{
	struct pipeline entry = {0};
	struct vulkan_pipeline *key = &entry.key;
	enum pipeline_kind kind;

	if (shadow_vertex) return;
	shadow_vertex = shader("shadow.vert.spv");
	shadow_fragment = shader("shadow.frag.spv");
	entry.instructions[0] = driver_id == VK_DRIVER_ID_MESA_LLVMPIPE;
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
	for (kind = shadow_opaque; kind < shadow_pipeline_count; kind++)
	{
		key->write = kind != shadow_enclosure;
		CHECK(create_pipeline(&entry, 0, 0, kind));
		shadow_pipelines[kind] = entry.handle;
	}

	/* Prepare the ground receiver with the casters during map loading. */
	SDL_memset(&entry, 0, sizeof(entry));
	projector_vertex = shader("projector.vert.spv");
	projector_fragment = shader("projector.frag.spv");
	key->topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
	key->attached = key->stencil = key->blend = 1;
	key->test = VK_COMPARE_OP_EQUAL;
	key->colour = 7;
	key->source = VK_BLEND_FACTOR_ZERO;
	key->destination = VK_BLEND_FACTOR_SRC_COLOR;
	entry.program[0] = driver_id == VK_DRIVER_ID_NVIDIA_PROPRIETARY;
	entry.program[1] = driver_id == VK_DRIVER_ID_MESA_LLVMPIPE;
	CHECK(create_pipeline(&entry, 2 * sizeof(entry.program[0]), 0, projector_pipeline));
	projector = entry.handle;
}

static unsigned shadow_image(unsigned side, int cube)
{
	VkImageViewCreateInfo view = { VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO };
	struct image *image;
	unsigned id, i;
	VkResult result;

	if (!side || side > max_2d) return 0;
	id = vulkan_texture();
	image = images[id];
	result = try_create_image(id, VK_FORMAT_D32_SFLOAT, cube ? 2 : 0, 1, side, side, 1, 1);
	if (result != VK_SUCCESS) goto failed;
	view.image = image->image;
	view.viewType = VK_IMAGE_VIEW_TYPE_2D;
	view.format = VK_FORMAT_D32_SFLOAT;
	view.subresourceRange = image->range;
	view.subresourceRange.layerCount = 1;
	for (i = 0; cube && i < 6; i++)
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
	SDL_Log("Vulkan: cannot create %u pixel shadow map (%d)", side, result);
	return 0;
}

unsigned vulkan_shadow_cube(unsigned side)
{
	return shadow_image(side, 1);
}

unsigned vulkan_shadow_map(unsigned side)
{
	return shadow_image(side, 0);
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

static void begin_shadow_face(int clear)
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
	command = enqueue(start_pass);
	command->data.pass.colour = VK_NULL_HANDLE;
	command->data.pass.depth = caster_target->kind == 2 ? caster_target->faces[caster_face] : caster_target->view;
	command->data.pass.size.width = caster_target->size.width;
	command->data.pass.size.height = caster_target->size.height;
	command->data.pass.clear = clear;
	rendering = 1;
}

void vulkan_shadow_face(unsigned cube, unsigned face, int clear)
{
	end_rendering();
	caster_target = images[cube];
	caster_face = face;
	rigid_pose_bound = 0;
	if (clear) begin_shadow_face(1);
}

void vulkan_shadow_project(unsigned target, const float projection[16])
{
	memcpy(caster_projection, projection, sizeof(caster_projection));
	vulkan_shadow_face(target, 0, 1);
}

void vulkan_shadow_cast(const struct vulkan_mesh *mesh, const float *light, const float *pose,
	unsigned nodes, unsigned alpha, const float *uv, float camouflage, int probe)
{
	struct recorded_draw *item;
	VkBuffer buffer = VK_NULL_HANDLE;
	VkDeviceSize offset = 0;
	VkDescriptorSet set = VK_NULL_HANDLE;
	enum pipeline_kind variant = probe ? shadow_enclosure : alpha || camouflage > 0 ? shadow_cutout : shadow_opaque;
	int rigid = mesh && nodes == 1 && !alpha && !camouflage;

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
	begin_shadow_face(0);
	item = queue_draw(shadow_pipelines[variant], set, offset);
	item->bindings = 1;
	item->buffers[0] = mesh ? mesh->buffer : buffer;
	item->offsets[0] = mesh ? mesh->vertices : offset;
	item->elements = mesh ? mesh->elements : 0;
	item->vertices = 3;
	if (mesh)
	{
		item->indices = mesh->buffer;
		item->index_offset = mesh->indices;
		item->base = 0;
	}
	memset(&item->state, 0, sizeof(item->state));
	item->state.viewport.width = item->state.viewport.height = (float)caster_target->size.width;
	item->state.viewport.maxDepth = 1;
}

void vulkan_shadow_end(void)
{
	end_rendering();
	caster_target = NULL;
}

/* All projected objects in a view use the depth from before the first
   projection. Sample only depth, keeping stencil on the game target. */
int vulkan_shadow_snapshot(unsigned *scene, int copied)
{
	struct image *image = images[*scene];
	struct command *command;
	VkImageCopy copy = {0};

	if (!depth || !colour) return 0;
	if (!image || image->size.width != depth->size.width || image->size.height != depth->size.height)
	{
		vulkan_delete(*scene);
		*scene = vulkan_texture();
		image = images[*scene];
		if (try_create_image(*scene, DEPTH, 0, 1, depth->size.width, depth->size.height, 1, 0) != VK_SUCCESS)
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
	VkDescriptorSet set;
	VkBuffer buffer;
	VkDeviceSize offset;

	if (!rect[2] || !rect[3]) return;
	draw.environment[0] = scene;
	draw.environment[1] = shadow;
	memcpy(reserve(sizeof(*projection), &buffer, &offset), projection, sizeof(*projection));
	set = draw_set(&draw, buffer, sizeof(*projection));
	colour->written = ++target_write;
	begin_rendering();
	item = queue_draw(projector, set, offset);
	item->bindings = 1;
	item->buffers[0] = buffer;
	item->offsets[0] = offset;
	item->vertices = 3;
	item->elements = 0;
	/* The triangle has no varyings. Its viewport is the conservative
	   scissor, while position reconstruction uses the full game view. */
	memset(&item->state, 0, sizeof(item->state));
	item->state.viewport.x = (float)rect[0];
	item->state.viewport.y = (float)rect[1];
	item->state.viewport.width = (float)rect[2];
	item->state.viewport.height = (float)rect[3];
	item->state.viewport.maxDepth = 1;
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

int vulkan_shadow_result(unsigned query)
{
	unsigned slot = query % SDL_arraysize(shadow_results);

	vulkan_visibility_read();
	return query && shadow_results[slot].number == query ? shadow_results[slot].visible : 1;
}
