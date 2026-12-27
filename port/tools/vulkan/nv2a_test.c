/*
NV2A_TEST.C

Export the runtime modules for spirv-val before the probe opens a device.
*/

/* ---------- headers */

#include "nv2a.h"

#include <stdio.h>
#include <string.h>

/* ---------- private code */

static int save(
	const char *path,
	const struct spirv_module *module)
{
	FILE *file = fopen(path, "wb");
	int success;

	if (!file)
	{
		perror(path);
		return 0;
	}
	success = fwrite(module->words, sizeof(uint32_t), module->count, file) == module->count;
	return fclose(file) == 0 && success;
}

/* ---------- public code */

int main(
	int argc,
	char **argv)
{
	struct nv2a_program program, previous;
	struct spirv_module vertex, fragment;
	unsigned limit;

	if ((argc != 3 && argc != 4) || !nv2a_read_draw(argv[1], &program, NULL))
		return 1;
	if (argc == 3)
	{
		previous = program;
		if (nv2a_read_draw(argv[2], &program, NULL) ||
			memcmp(previous.row, program.row, sizeof(program.row)) || previous.modulate != program.modulate)
		{
			fprintf(stderr, "A rejected draw replaced the previous program\n");
			return 1;
		}
		return 0;
	}
	if (!nv2a_translate(&program, &vertex, &fragment, SPIRV_WORD_LIMIT))
		return 1;
	limit = vertex.count > fragment.count ? vertex.count : fragment.count;
	if (nv2a_translate(&program, &vertex, &fragment, limit - 1) || vertex.count || fragment.count ||
		nv2a_translate(&program, &vertex, &fragment, SPIRV_WORD_LIMIT + 1) || vertex.count || fragment.count ||
		!nv2a_translate(&program, &vertex, &fragment, limit))
	{
		fprintf(stderr, "%s: incorrect SPIR-V output at the word limit\n", argv[1]);
		return 1;
	}
	return !(save(argv[2], &vertex) && save(argv[3], &fragment));
}
