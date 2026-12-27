/*
GL_REFERENCE.C

Use the desktop GL translators without loading the game or its assets.
*/

/* ---------- headers */

#include "xgpu.h"
#include "modern_shadows.h"
#include "port_config.h"
#include "nv2a.h"
#include "nv2a_draw.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---------- globals */

BOOL xgpu_reversed_depth;

/* ---------- public code */

int config_boolean(const char *name)
{
	(void)name;
	return 0;
}

const char *config_string(const char *name)
{
	(void)name;
	return "";
}

void modern_shadow_emit(struct xgpu_text *text, int receiver, int filter, int coverage)
{
	(void)text;
	(void)receiver;
	(void)filter;
	(void)coverage;
	abort();
}

void modern_spot_emit(struct xgpu_text *text, int coverage)
{
	(void)text;
	(void)coverage;
	abort();
}

static int emit_draw(const struct draw_input *draw)
{
	struct nv2a_pixel_shader_key key = {0};
	const struct draw_state *state = &draw->state;
	DWORD instructions[DRAW_INSTRUCTIONS * 4];
	DWORD *rs = key.combiner_state;
	char *vertex, *fragment;
	unsigned i;
	int success;

	if (!nv2a_draw_valid(draw))
		return 0;
	xgpu_reversed_depth = state->reversed;
	key.texture_modes = state->modes;
	for (i = 0; i < 4; i++)
	{
		unsigned mode = (state->modes >> (5 * i)) & 31;

		key.sampler_type[i] = mode == 2 || mode == 13 ? _xgpu_sampler_3d :
			mode == 3 || mode == 11 || mode == 12 || mode == 14 || mode == 18 ?
			_xgpu_sampler_cube : _xgpu_sampler_2d;
		key.color_sign[i] = (state->signs >> (4 * i)) & 15;
		key.alpha_kill[i] = (state->kill >> i) & 1;
	}
	rs[D3DRS_PSCOMBINERCOUNT] = state->stages;
	rs[D3DRS_PSFINALCOMBINERINPUTSABCD] = state->abcd;
	rs[D3DRS_PSFINALCOMBINERINPUTSEFG] = state->efg;
	rs[D3DRS_PSINPUTTEXTURE] = state->inputs;
	rs[D3DRS_PSDOTMAPPING] = state->mapping;
	rs[D3DRS_PSCOMPAREMODE] = state->compare;
	for (i = 0; i < 8; i++)
	{
		rs[D3DRS_PSRGBINPUTS0 + i] = state->combiner[i][0];
		rs[D3DRS_PSRGBOUTPUTS0 + i] = state->combiner[i][1];
		rs[D3DRS_PSALPHAINPUTS0 + i] = state->combiner[i][2];
		rs[D3DRS_PSALPHAOUTPUTS0 + i] = state->combiner[i][3];
	}
	memcpy(instructions, state->program, sizeof(instructions));
	vertex = state->length ? nv2a_vertex_shader_to_glsl(instructions, state->length, 0, NULL, FALSE) :
		nv2a_fixed_function_glsl();
	fragment = nv2a_pixel_shader_to_glsl(&key);
	success = vertex && fragment;
	if (success)
		printf("// draw\n%s\n// fragment\n%s\n", vertex, fragment);
	free(vertex);
	free(fragment);
	return success;
}

static int emit_batch(const char *path)
{
	FILE *file = fopen(path, "rb");
	struct draw_input draw;
	unsigned i = 0;
	size_t bytes;

	if (!file)
		return 1;
	while ((bytes = fread(&draw, 1, sizeof(draw), file)) == sizeof(draw))
		if (++i > DRAW_LIMIT || !emit_draw(&draw))
			break;
	if (ferror(file) || !i || bytes)
	{
		fclose(file);
		return 1;
	}
	fclose(file);
	return 0;
}

int main(int argc, char **argv)
{
	struct nv2a_pixel_shader_key key = {0};
	struct nv2a_program program;
	uint32_t words[NV2A_DRAW_WORDS];
	const uint32_t *pixel = words + NV2A_PROGRAM_WORDS;
	DWORD instructions[NV2A_PROGRAM_WORDS - 1];
	char *vertex, *fragment;

	if (argc == 3 && !strcmp(argv[1], "--draws"))
		return emit_batch(argv[2]);
	if (argc != 2 || !nv2a_read_draw(argv[1], &program, words))
		return 1;
	memcpy(instructions, words + 1, sizeof(instructions));
	key.sampler_type[0] = _xgpu_sampler_2d;
	key.texture_modes = pixel[0];
	key.combiner_state[D3DRS_PSFINALCOMBINERINPUTSABCD] = pixel[1];
	key.combiner_state[D3DRS_PSFINALCOMBINERINPUTSEFG] = pixel[2];
	vertex = nv2a_vertex_shader_to_glsl(instructions, words[0] >> 16, 0, NULL, FALSE);
	fragment = nv2a_pixel_shader_to_glsl(&key);
	if (!vertex || !fragment)
		return 1;
	printf("%s\n// fragment\n%s", vertex, fragment);
	free(vertex);
	free(fragment);
	return 0;
}
