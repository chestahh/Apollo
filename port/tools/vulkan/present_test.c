/*
PRESENT_TEST.C

Exercise the live SDL device with no game data. Two draws use the same
images with different constants. Copy the centre of the result before
retiring the targets and check both colours after submission.
*/

#include <stdlib.h>
#include <SDL3/SDL.h>
#include <vulkan/vulkan_core.h>
#include "vulkan_game.h"

static SDL_Window *window;
static unsigned mask, cube;

static void close_window(void)
{
	SDL_DestroyWindow(window);
	SDL_Quit();
}

static void stripe(unsigned x, unsigned channel, unsigned group)
{
	struct vulkan_draw draw = {0};
	struct vulkan_state state = {0};
	struct draw_vertex *vertices;
	uint16_t *indices;
	unsigned i, coordinate = x ? 10 : 9;

	draw.viewport[0] = x;
	draw.viewport[2] = draw.viewport[3] = 32;
	draw.far_z = 1;
	draw.pipeline.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
	draw.pipeline.colour = 15;
	state.shader.abcd = 1 << 8;
	state.shader.efg = 0x11 << 8;
	state.shader.final[0][channel] = state.shader.final[0][3] = 1;
	if (group & 1)
	{
		/* Both draws reuse the same addresses. The second one must not
		overwrite the first one's vertices or indices before submission. */
		static float positions[4][2];
		static uint16_t corners[6];
		unsigned base = x ? 2 : 1;
		static const unsigned order[] = { 0, 1, 2, 2, 1, 3 };

		/* Only the combiner input changes between these two programs.
		A pipeline hit on the other stripe's program produces black. */
		state.shader.stages = 1;
		state.shader.combiner[0][0] = ((x ? 2 : 1) << 24) | (0x20 << 16);
		state.shader.combiner[0][1] = 12 << 4;
		state.shader.abcd = 12 << 8;
		if (x) state.shader.c1[0][channel] = 1;
		else state.shader.c0[0][channel] = 1;
		draw.viewport[0] = 0;
		draw.viewport[2] = 64;
		draw.pipeline.layout.count = 1;
		draw.pipeline.layout.stride[0] = sizeof(positions[0]);
		for (i = 0; i < DRAW_ATTRIBUTES; i++)
			draw.pipeline.layout.attribute[i].format = VK_FORMAT_R32G32_SFLOAT;
		for (i = 0; i < 4; i++)
		{
			positions[i][0] = (float)(i & 1) - (x ? 0 : 1);
			positions[i][1] = i < 2 ? -1 : 1;
		}
		for (i = 0; i < 6; i++) corners[i] = base + order[i];
		vulkan_stream(0, positions, sizeof(positions), x ? 2 : 1);
		if (x)
		{
			/* Both versions at this address must still be reusable. */
			for (i = 0; i < 4; i++) positions[i][0] -= 1;
			if (vulkan_stream(0, positions, sizeof(positions), 0)) exit(1);
			for (i = 0; i < 4; i++) positions[i][0] += 1;
		}
		if (vulkan_stream(0, positions, sizeof(positions), x ? 2 : 1)) exit(1);
		vulkan_stream(DRAW_ATTRIBUTES, corners, sizeof(corners), 0);
		if (vulkan_stream(DRAW_ATTRIBUTES, corners, sizeof(corners), 0)) exit(1);
		vulkan_range(4, 6, -(int)base);
		vulkan_submit(&draw, &state);
		return;
	}
	/* The second stage reads (alpha, red) from the first. 0.75 texels
	is in the white half of the mask. Without scaling it samples black. */
	draw.texture[1] = mask;
	state.shader.modes = 4 | (15 << 5);
	state.uv[0][0] = state.uv[0][1] = state.uv[1][1] = 1;
	state.uv[1][0] = 0.5f;
	state.shader.abcd = (9 << 24) | (1 << 16);
	draw.pipeline.depth = 1;
	draw.pipeline.compare = VK_COMPARE_OP_LESS;
	/* Move v0 to position and v9 or v10 to the first texture coordinate.
	The last instruction must work on both sides of the short program
	limit. Only its source register changes between the two stripes. */
	state.scale[0] = state.scale[1] = state.scale[2] = 1;
	state.offset[0] = state.offset[1] = 0.5f;
	state.shader.length = VULKAN_SHORT_PROGRAM + (group != 0);
	state.shader.program[0][0] = 1 | (15 << 12);
	state.shader.program[0][1] = 16 | (0x1b << 9);
	state.shader.program[state.shader.length - 1][0] = 1 | (9 << 7) | (15 << 12);
	state.shader.program[state.shader.length - 1][1] = (16 + coordinate) | (0x1b << 9);
	if (group == 2)
	{
		/* Sample close enough to the edge of the white +X face that
		filtering across faces would mix in black from +Y. */
		draw.texture[3] = cube;
		draw.sampler[3].min = draw.sampler[3].mag = VK_FILTER_LINEAR;
		state.shader.modes |= 3 << 15;
		state.shader.program[1][0] = 1 | (12 << 7) | (15 << 12);
		state.shader.program[1][1] = (16 + coordinate) | (0x1b << 9);
		state.shader.stages = 1;
		state.shader.combiner[0][0] = (9 << 24) | (11 << 16);
		state.shader.combiner[0][1] = 12 << 4;
		state.shader.abcd = (12 << 24) | (1 << 16);
	}
	vertices = vulkan_vertices(3, sizeof(*vertices), 0, &indices);
	SDL_memset(vertices, 0, 3 * sizeof(*vertices));
	for (i = 0; i < 3; i++)
	{
		vertices[i].value[0][0] = i == 1 ? 3 : -1;
		vertices[i].value[0][1] = i == 2 ? 3 : -1;
		vertices[i].value[0][3] = 1;
		vertices[i].value[coordinate][0] = 0.5f;
		vertices[i].value[coordinate][1] = 0.4375f;
		vertices[i].value[coordinate][3] = 0.75f;
		vertices[i].value[x ? 9 : 10][3] = 1;
	}
	vulkan_submit(&draw, &state);

	/* Neither black draw may cover the stripe. The first fails the
	alpha test. DOT_ZW replaces the second draw's zero depth with one. */
	state.shader.final[0][channel] = 0;
	state.alpha[0] = 1;
	vulkan_submit(&draw, &state);
	state.alpha[0] = 0;
	state.shader.modes |= 10 << 10;
	vulkan_submit(&draw, &state);
}

static int check_picture(const char *path, unsigned first)
{
	SDL_Surface *picture = SDL_LoadBMP(path);
	int x, y, valid = picture && picture->w == 32 && picture->h == 32;

	for (y = 0; valid && y < 32; y++)
		for (x = 0; valid && x < 32; x++)
		{
			Uint8 rgb[3], alpha;
			unsigned channel = (first + (x >= 16)) % 3;

			valid = SDL_ReadSurfacePixel(picture, x, y, rgb, rgb + 1, rgb + 2, &alpha) &&
				rgb[channel] == 255 && !rgb[(channel + 1) % 3] && !rgb[(channel + 2) % 3];
		}
	SDL_DestroySurface(picture);
	if (!valid) SDL_Log("Incorrect feedback image: %s", path);
	return valid;
}

int main(int argc, char **argv)
{
	static const int sizes[][2] = { { 320, 240 }, { 640, 360 }, { 256, 384 }, { 320, 240 } };
	static const uint32_t texels[] = { 0xffffffff, 0xff000000 };
	static const unsigned char meter[] = { 3, 3, 3, 0 }, rgba[] = { 0, 1, 2, 3 };
	static const uint32_t fill[] = { 0xff000000, 0x000000ff };
	/* BC2. The first two texels are transparent white and opaque black. */
	static const uint32_t blank[4] = {0}, colour[] = { 0xf0, 0, 0xffff, 4 };
	unsigned i;

	if (argc != 2 || !SDL_Init(SDL_INIT_VIDEO)) return 1;
	window = SDL_CreateWindow("Vulkan presentation", 320, 240, SDL_WINDOW_VULKAN | SDL_WINDOW_HIDDEN);
	if (!window) return 1;
	atexit(close_window);
	if (!vulkan_initialize(window, SDL_atoi(argv[1]), 1)) return 1;
	mask = vulkan_texture();
	/* Read the fill order from alpha. Later reuse the texture name
	for ordinary artwork with the opposite values in RGB. */
	vulkan_texture_channels(mask, meter);
	vulkan_upload(mask, 0, 0, 1, 0, 2, 1, 1, 0, 0, 0, fill);
	cube = vulkan_texture();
	for (i = 0; i < 6; i++)
		vulkan_upload(cube, 2, i, 1, 0, 1, 1, 1, 0, 0, 0, &texels[i != 0]);
	for (i = 0; i < 120; i++)
	{
		unsigned source, feedback, depth;
		const char *path = i % 30 == 29 ? "feedback.bmp" : NULL;

		if (!(i % 30))
		{
			const int *size = sizes[i / 30];

			if (!SDL_SetWindowSize(window, size[0], size[1])) return 1;
			SDL_PumpEvents();
			vulkan_swap_interval((i / 30) % 2);
		}
		if (i == 60)
		{
			vulkan_texture_channels(mask, rgba);
			vulkan_upload(mask, 0, 0, 1, 0, 2, 1, 1, 3, 0, 0, blank);
			vulkan_upload(mask, 0, 0, 1, 0, 2, 1, 1, 3, 0, 0, colour);
		}
		if (i % 7 == 0)
		{
			vulkan_reset_targets();
			if (vulkan_target_find(1) || vulkan_target_find(2) || vulkan_target_find(3)) return 1;
		}
		source = vulkan_target(1, 64, 32, 0);
		depth = vulkan_target(2, 64, 32, 1);
		feedback = vulkan_target(3, 32, 32, 0);
		vulkan_bind(source, depth);
		vulkan_clear(VK_IMAGE_ASPECT_DEPTH_BIT, NULL, 0.5f, 0, 0, 0, 64, 32);
		stripe(0, (i + i / 30) % 3, i / 30);
		stripe(32, (i + i / 30 + 1) % 3, i / 30);
		vulkan_copy(source, feedback, 32);
		vulkan_back_buffer(feedback, path);
		vulkan_present();
		if (path && !check_picture(path, (i + i / 30) % 3)) return 1;
	}
	vulkan_delete(cube);
	vulkan_delete(mask);
	return 0;
}
