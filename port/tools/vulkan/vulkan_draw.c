/*
VULKAN_DRAW.C

Each submission describes a snapshot of the CPU resources. A slot can
keep its device copy until a later snapshot changes the owner or bytes.
*/

/* ---------- headers */

#include "vulkan_target.h"

#include <stdlib.h>
#include <string.h>

/* ---------- constants */

_Static_assert(sizeof(struct draw_input) == 9664, "Unexpected draw record layout");
_Static_assert(offsetof(struct draw_upload, pixels) % 4 == 0, "Align texture copies");

/* ---------- private code */

static int geometry_changed(
	const struct draw_input *a,
	const struct draw_input *b)
{
	return a->primitive != b->primitive || a->source != b->source ||
		a->base != b->base || a->count != b->count || a->format != b->format ||
		(a->state.length == 0) != (b->state.length == 0) ||
		(!a->state.length && memcmp(a->transforms, b->transforms, sizeof(a->transforms))) ||
		memcmp(a->indices, b->indices, sizeof(a->indices)) ||
		memcmp(a->vertices, b->vertices, sizeof(a->vertices));
}

/* ---------- public code */

int vulkan_read_draws(
	struct draw_batch *batch,
	const char *path,
	uint32_t *count)
{
	FILE *file = fopen(path, "rb");
	struct draw_geometry geometry;
	struct draw_range range;
	long length;
	unsigned i = 0;

	if (!file)
	{
		perror(path);
		return 0;
	}
	if (fseek(file, 0, SEEK_END) || (length = ftell(file)) <= 0 ||
		(size_t)length > DRAW_LIMIT * sizeof(struct draw_input) || length % sizeof(struct draw_input) ||
		fseek(file, 0, SEEK_SET))
		goto failed;
	*count = length / sizeof(struct draw_input);
	batch->input = malloc(length);
	if (!batch->input || fread(batch->input, 1, length, file) != (size_t)length)
		goto failed;
	for (i = 0; i < *count; i++)
	{
		if (!nv2a_texture_supported(batch->input[i].texture) ||
			!nv2a_geometry(&batch->input[i], &geometry, &range))
			goto failed;
		batch->topologies |= 1u << range.topology;
	}
	fclose(file);
	return 1;

failed:
	fprintf(stderr, "Invalid draw batch %s at record %u\n", path, i);
	free(batch->input);
	batch->input = NULL;
	fclose(file);
	return 0;
}

int vulkan_prepare_draw(
	struct draw_batch *batch,
	struct vulkan_target *target,
	VkBufferCopy *copy)
{
	struct draw_upload *upload = target->upload.mapped;
	struct draw_mirror *mirror = &target->mirror;
	const struct draw_input *old = mirror->valid ? mirror->previous : NULL;
	const struct draw_input *draw = &batch->input[target->serial];
	int replace = !old || old->address != draw->address || old->owner != draw->owner;
	int state = !old || memcmp(&old->state, &draw->state, sizeof(draw->state));
	int geometry = replace || geometry_changed(old, draw);
	unsigned i;

	if (state)
	{
		/* (constants can change while the translated program stays in place) */
		if (!old || old->state.length != draw->state.length ||
			memcmp(old->state.program, draw->state.program, draw->state.length * sizeof(draw->state.program[0])))
			nv2a_compile_state(&draw->state, &upload->state);
		else
			memcpy(&upload->state, &draw->state, offsetof(struct draw_state, program));
		batch->states++;
	}
	if (geometry)
	{
		if (!nv2a_geometry(draw, &upload->geometry, &mirror->range))
			return 0;
		batch->geometries++;
	}
	copy->srcOffset = copy->dstOffset = state ? 0 : sizeof(upload->state);
	copy->size = (state ? sizeof(upload->state) : 0) + (geometry ? sizeof(upload->geometry) : 0);

	mirror->texture_dirty = replace || old->texture != draw->texture ||
		memcmp(old->pixels, draw->pixels, sizeof(draw->pixels)) ||
		(draw->texture == 0x0b && memcmp(old->palette, draw->palette, sizeof(draw->palette)));
	if (mirror->texture_dirty)
	{
		if (!nv2a_texture(draw->texture, draw->pixels, sizeof(draw->pixels), draw->palette, upload->pixels))
			return 0;
		/* (a wrong face or slice must change the sampled colour) */
		for (i = DRAW_TEXELS; i < DRAW_TEXELS * 9; i++)
			upload->pixels[i] = upload->pixels[i % DRAW_TEXELS] ^ (i / DRAW_TEXELS * 23);
		batch->textures++;
	}
	if (state || geometry || mirror->texture_dirty)
		*mirror->previous = *draw;
	mirror->valid = 1;
	return 1;
}
