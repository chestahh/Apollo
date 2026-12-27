/*
NV2A_DRAW.C

Lower the instruction fields used by nv2a_vsh.c to register selectors.
Constants and guest addresses stay out of the compiled program.
*/

/* ---------- headers */

#include "nv2a_draw.h"

#include <stddef.h>
#include <string.h>

/* ---------- constants */

enum { temporary = 1, attribute, constant };

_Static_assert(offsetof(struct draw_state, c) == 176 && sizeof(struct draw_state) == 5840,
	"Draw block must match std140");

/* ---------- private code */

static int source_valid(unsigned selector)
{
	return (selector & 3) && ((selector & 3) != temporary || selector >> 2 <= 12);
}

static int vertex_valid(const uint32_t *words, unsigned last)
{
	uint32_t op = words[1], inputs = words[2], writes = words[3];
	unsigned destination = (writes >> 3) & 255;

	if (words[0] || op >> 28 || ((op >> 21) & 15) > 13 || ((op >> 13) & 255) >= 192 ||
		((writes >> 20) & 15) > 12 || (writes & 1) != last || !source_valid(inputs >> 26) ||
		!source_valid((inputs >> 11) & 63) || !source_valid(((inputs & 3) << 4) | (writes >> 28)))
		return 0;
	if (!(writes & 0xf000))
		return 1;
	return (writes & 0x800) && destination <= 12 && destination != 1 && destination != 2;
}

static unsigned source_operand(unsigned selector, unsigned swizzle, unsigned op, unsigned relative)
{
	unsigned index = selector >> 2;

	if ((selector & 3) == attribute)
		index = 16 + ((op >> 9) & 15);
	else if ((selector & 3) == constant)
		index = 32 + ((op >> 13) & 255) + 256 * relative;
	return index | (swizzle << 9);
}

static int output_valid(unsigned outputs)
{
	unsigned i;

	for (i = 0; i < 3; i++, outputs >>= 4)
	{
		unsigned reg = outputs & 15;

		if (reg && reg != 4 && reg != 5 && (reg < 8 || reg > 13))
			return 0;
	}
	return outputs < 256;
}

/* subtract consecutive rows before the dot product, as in nv2a_vsh.c,
so distant surfaces retain their separation in reversed depth */
static void mark_reversed_depth(struct draw_state *state)
{
	uint32_t *z = NULL;
	unsigned i, w = 0;

	for (i = 0; i < state->length; i++)
	{
		uint32_t *code = state->program[i];
		unsigned bits = code[0], mac = bits & 15, ilu = (bits >> 4) & 7;
		unsigned position = ((bits >> 7) & 15) == 0 ? (bits >> 12) & 3 : 0;
		unsigned writes = 0, row = code[2] & 255;

		if (ilu == 3 && (code[3] & 255) == 12)
		{
			if (z && w == (z[2] & 255) + 1)
				z[0] |= 0x80000000u;
			return;
		}
		if (((bits >> 20) & 15) == 12)
		{
			if (!mac && ilu && ((bits >> 16) & 3))
				return;
			if (mac && mac != 13)
				writes = (bits >> 24) & 3;
		}
		if (position && (bits & 2048))
			return;
		writes |= position;
		if (!writes)
			continue;
		if ((mac != 6 && mac != 7) || row < 32 || row >= 223 || (code[2] >> 8) != (0x1b << 1) ||
			writes == 3)
			return;
		if (writes == 2)
			z = code;
		else
		{
			if (!z || code[1] != z[1])
				return;
			w = row;
		}
	}
}

/* ---------- public code */

/* like D3DVertexBuffer_Lock, the guest keeps a CPU pointer and can write
under D3DLOCK_READONLY. The slot compares the bytes at submission. */
void *nv2a_lock(
	struct draw_input *draw,
	enum draw_resource resource,
	unsigned offset,
	unsigned size,
	unsigned flags)
{
	void *data;
	unsigned capacity;

	(void)flags;
	switch (resource)
	{
	case draw_vertices:
		data = draw->vertices;
		capacity = sizeof(draw->vertices);
		break;
	case draw_indices:
		data = draw->indices;
		capacity = sizeof(draw->indices);
		break;
	case draw_texture:
		data = draw->pixels;
		capacity = sizeof(draw->pixels);
		break;
	case draw_palette:
		data = draw->palette;
		capacity = sizeof(draw->palette);
		break;
	default:
		return NULL;
	}
	if (offset >= capacity || size > capacity - offset)
		return NULL;
	return (uint8_t *)data + offset;
}

int nv2a_draw_valid(const struct draw_input *draw)
{
	const struct draw_state *state = &draw->state;
	unsigned i;

	if (draw->primitive < 1 || draw->primitive > 10 || draw->source > draw_immediate ||
		!draw->count || draw->count > DRAW_VERTICES || draw->base >= DRAW_VERTICES ||
		state->length > DRAW_INSTRUCTIONS || state->diagnostic > 1 || state->reversed > 1 ||
		state->modes >> 20 || (state->stages & ~0x111ffu) || (state->stages & 255) > 8 ||
		(state->inputs & ~0x310000u) || (state->mapping & ~0x777u) ||
		state->signs >> 16 || state->kill >> 4 || state->compare >> 16)
		return 0;
	for (i = 0; i < draw->count; i++)
		if ((draw->source == draw_indexed ? draw->indices[i] : i) >= DRAW_VERTICES - draw->base)
			return 0;
	for (i = 0; i < state->length; i++)
		if (!vertex_valid(state->program[i], i + 1 == state->length))
			return 0;
	for (i = 0; i < 4; i++)
	{
		unsigned mode = (state->modes >> (5 * i)) & 31;

		if (mode > 18 || mode == 8 || (mode >= 6 && !i) ||
			((mode == 9 || mode == 10 || mode == 11) && i < 2) ||
			((mode == 12 || mode == 13 || mode == 14 || mode == 18) && i != 3))
			return 0;
	}
	if ((state->inputs >> 20) == 3)
		return 0;
	for (i = 0; i < (state->stages & 255); i++)
		if (!output_valid(state->combiner[i][1]) || !output_valid(state->combiner[i][3]))
			return 0;
	return 1;
}

/* Return the mask of oT0 through oT3 whose W stays at one.
Fixed-function draws take W from the vertex attributes. */
unsigned nv2a_compile_state(const struct draw_state *state, struct draw_state *compiled)
{
	unsigned i, unit_w = state->length ? 15 : 0;

	/* The live device fills the upload directly. Read each instruction
	before overwriting it with the decoded operands. */
	if (compiled != state)
		memcpy(compiled, state, offsetof(struct draw_state, program));
	for (i = 0; i < state->length; i++)
	{
		const uint32_t *words = state->program[i];
		uint32_t *code = compiled->program[i];
		unsigned op = words[1], inputs = words[2], output = words[3];
		unsigned relative = (output >> 1) & 1;
		unsigned dest = (output & 0xf000) ? (output >> 3) & 15 : 0;

		if ((output & 0x1000) && dest >= 9 && dest <= 12)
			unit_w &= ~(1u << (dest - 9));
		code[0] = (op >> 21) | (dest << 7) | ((output & 4) << 9) | (output & 0x0ffff000);
		code[1] = source_operand(inputs >> 26, op & 511, op, relative);
		code[2] = source_operand((inputs >> 11) & 63, (inputs >> 17) & 511, op, relative);
		code[3] = source_operand(((inputs & 3) << 4) | (output >> 28), (inputs >> 2) & 511, op, relative);
	}
	mark_reversed_depth(compiled);
	return unit_w;
}
