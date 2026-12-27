/*
NV2A.H

The first textured draw uses four vertex constants and one final colour.
*/

#ifndef APOLLO_NV2A_H
#define APOLLO_NV2A_H

/* ---------- headers */

#include <stdint.h>

/* ---------- constants */

#define NV2A_PROGRAM_WORDS (1 + 7 * 4)
#define NV2A_DRAW_WORDS (NV2A_PROGRAM_WORDS + 3)
#define SPIRV_WORD_LIMIT 512

/* ---------- structures */

struct nv2a_program
{
	uint32_t row[4];
	uint32_t modulate;
};

struct nv2a_constants
{
	float row[4][4];
	float colour[4];
};

struct spirv_module
{
	uint32_t words[SPIRV_WORD_LIMIT];
	unsigned count;
};

/* ---------- prototypes */

int nv2a_read_draw(const char *path, struct nv2a_program *program, uint32_t *raw);
int nv2a_translate(const struct nv2a_program *program, struct spirv_module *vertex,
	struct spirv_module *fragment, unsigned limit);

#endif
