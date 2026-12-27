/*
NV2A_DECODE.C

Decode the subset used by vertex_shader_table[58]. See operand_fields and
nv2a_vertex_shader_to_glsl for the input fields and the clip position kept
before the viewport conversion. Reject any other instruction shape.
*/

/* ---------- headers */

#include "nv2a.h"

#include <stdio.h>
#include <string.h>

/* ---------- private code */

/* the operand selector combines the temporary number and the two-bit source */
enum
{
	temporary = 1, input = 2, constant = 3,
	reciprocal = (1 << 2) | temporary, position = (12 << 2) | temporary,
	xyzw = 0x1b, wwww = 0xff
};

static int operands(
	const uint32_t *instruction,
	unsigned a,
	unsigned b,
	unsigned c,
	unsigned swizzle)
{
	uint32_t inputs = instruction[2], outputs = instruction[3];

	return (instruction[1] & 511) == xyzw &&
		(inputs >> 26) == a && ((inputs >> 17) & 511) == (b == reciprocal ? 0 : xyzw) &&
		((inputs >> 11) & 63) == b && ((inputs >> 2) & 511) == swizzle &&
		(((inputs & 3) << 4) | (outputs >> 28)) == c;
}

static int instruction_valid(
	const uint32_t *instruction,
	unsigned index,
	struct nv2a_program *program)
{
	uint32_t control = instruction[1], output = instruction[3];
	unsigned operation = control >> 21;
	unsigned attribute = (control >> 9) & 15;
	unsigned row = (control >> 13) & 255;
	unsigned mask = (output >> 12) & 15;
	unsigned destination = (output >> 3) & 255;

	if (instruction[0] || !(output & 0x800) || (output & 7) != (index == 6) ||
		((output >> 16) & 0xfff) != (index == 5 ? 0x78 : 0x70))
		return 0;
	if (index < 4)
	{
		/* (DPH writes one component of oPos from v0 and c[row]) */
		program->row[index] = row;
		return operation == 6 && attribute == 0 && (index < 2 ? row < 2 : row == index) &&
			!destination && mask == (8u >> index) && operands(instruction, input, constant, input, xyzw);
	}
	if (index == 4)
		return operation == 1 && attribute == 8 && !row && destination == 9 && mask == 12 &&
			operands(instruction, input, input, input, xyzw);
	/* (MUL/RCC then MAD. The fixture's viewport constants cancel the screen conversion.) */
	if (attribute || destination || mask != 14)
		return 0;
	if (index == 5)
		return operation == (2 | (3 << 4)) && row == 58 &&
			operands(instruction, position, constant, position, wwww);
	return operation == 4 && row == 59 && operands(instruction, position, reciprocal, constant, xyzw);
}

/* ---------- public code */

int nv2a_read_draw(
	const char *path,
	struct nv2a_program *program,
	uint32_t *raw)
{
	uint32_t words[NV2A_DRAW_WORDS];
	const uint32_t *pixel = words + NV2A_PROGRAM_WORDS;
	struct nv2a_program decoded;
	FILE *file;
	unsigned i;
	int valid;

	file = fopen(path, "rb");
	if (!file)
	{
		perror(path);
		return 0;
	}
	valid = fread(words, 1, sizeof(words), file) == sizeof(words) && fgetc(file) == EOF && !ferror(file);
	fclose(file);
	if (!valid || words[0] != ((7u << 16) | 0x2078))
	{
		fprintf(stderr, "%s: invalid NV2A draw length or program header\n", path);
		return 0;
	}
	for (i = 0; i < 7; i++)
	{
		if (!instruction_valid(words + 1 + 4 * i, i, &decoded))
		{
			fprintf(stderr, "%s: unsupported NV2A instruction %u\n", path, i);
			return 0;
		}
	}
	if (decoded.row[0] == decoded.row[1])
	{
		fprintf(stderr, "%s: repeated position row\n", path);
		return 0;
	}
	/* (PROJECT2D on stage zero. RGB is t0 * c0 or just t0. G selects t0.a.) */
	if (pixel[0] != 1 || (pixel[1] != 0x08010000 && pixel[1] != 8) || pixel[2] != 0x1800)
	{
		fprintf(stderr, "%s: unsupported texture or final combiner %08x %08x %08x\n",
			path, pixel[0], pixel[1], pixel[2]);
		return 0;
	}
	if (raw)
		memcpy(raw, words, sizeof(words));
	decoded.modulate = pixel[1] == 0x08010000;
	*program = decoded;
	return 1;
}
