/*
PRESENT_TEST.C

Exercise the live SDL device with no game data. Two draws use the same
images with different constants. Copy the centre of the result before
retiring the targets and check both colours after submission.
*/

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <SDL3/SDL.h>
#include <vulkan/vulkan_core.h>
#include "vulkan_game.h"
#include "../../linux/include/modern_shadows.h"
#include "../../linux/game/map_loading.h"

static SDL_Window *window;
static unsigned mask, cube;

void platform_log(const char *format, ...)
{
	va_list arguments;

	va_start(arguments, format);
	vfprintf(stderr, format, arguments);
	va_end(arguments);
	fputc('\n', stderr);
}

void vulkan_fatal_error(const struct vulkan_error *error)
{
	SDL_Log("%s", error->details);
}

/* The standalone device has no map or loading screen. */
void map_loading_cached_programs(long index, long count)
{
	(void)index;
	(void)count;
}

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

/* Redraw each stripe from a point inside itself. A white substitute
or a copy left over from the previous frame changes the colours. */
static void sample_target(unsigned image, unsigned x, unsigned level, int alpha)
{
	struct vulkan_draw draw = {0};
	struct vulkan_state state = {0};
	struct draw_vertex *vertices;
	uint16_t *indices;
	unsigned i;

	draw.texture[0] = image;
	draw.sampler[0].mip = level != 0;
	draw.sampler[0].minimum_lod = level;
	draw.viewport[0] = x;
	draw.viewport[2] = draw.viewport[3] = 32;
	draw.far_z = 1;
	draw.pipeline.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
	draw.pipeline.colour = 15;
	state.shader.modes = 1;
	state.shader.abcd = (alpha ? 0x18 : 8) << 8;
	state.uv[0][0] = state.uv[0][1] = 1;
	vertices = vulkan_vertices(3, sizeof(*vertices), 0, &indices);
	SDL_memset(vertices, 0, 3 * sizeof(*vertices));
	for (i = 0; i < 3; i++)
	{
		vertices[i].value[0][0] = i == 1 ? 3 : -1;
		vertices[i].value[0][1] = i == 2 ? 3 : -1;
		vertices[i].value[0][3] = 1;
		vertices[i].value[9][0] = x ? 0.75f : 0.25f;
		vertices[i].value[9][1] = 0.5f;
		vertices[i].value[9][3] = 1;
	}
	vulkan_submit(&draw, &state);
}

/* Draw a white plane twice as far from the light as the caster.
   Match pixel centres to the centres of the +Z face's texels. */
static void local_receiver(unsigned view, const float light[4], int side, int filter, float width,
	float height, float slope)
{
	struct vulkan_draw draw = {0};
	struct vulkan_state state = {0};
	struct draw_vertex *vertices;
	uint16_t *indices;
	int i;

	draw.viewport[2] = draw.viewport[3] = side;
	draw.far_z = 1;
	draw.pipeline.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
	draw.pipeline.colour = 15;
	draw.shadow[0] = view;
	draw.shadow_filter = filter;
	state.lighting[2] = 1;
	state.extent[0] = 8;
	SDL_memcpy(state.light[0], light, 4 * sizeof(float));
	state.shader.modes = 1 << 5;
	state.shader.abcd = 9 << 8;
	state.uv[1][0] = state.uv[1][1] = 1;
	vertices = vulkan_vertices(3, sizeof(*vertices), 0, &indices);
	SDL_memset(vertices, 0, 3 * sizeof(*vertices));
	for (i = 0; i < 3; i++)
	{
		vertices[i].value[0][0] = i == 1 ? 3 : -1;
		vertices[i].value[0][1] = i == 2 ? 3 : -1;
		vertices[i].value[0][3] = 1;
		vertices[i].value[10][0] = 0.5f + width * vertices[i].value[0][0] / 8;
		vertices[i].value[10][1] = 0.5f + width * vertices[i].value[0][1] / 8;
		vertices[i].value[10][2] = 0.5f + (height + slope * width * vertices[i].value[0][0]) / 8;
		vertices[i].value[10][3] = 1;
	}
	vulkan_submit(&draw, &state);
}

/* Cover the +Z face with a square. The texture hides its left half and
   the ordered camouflage mask discards half the remaining samples. */
static int local_shadows(void)
{
	static const struct modern_shadow_vertex vertices[] = {
		{ { -1, -1, 1 }, {0}, 1, { 0, 0 } }, { { 1, -1, 1 }, {0}, 1, { 1, 0 } },
		{ { -1,  1, 1 }, {0}, 1, { 0, 1 } }, { { 1,  1, 1 }, {0}, 1, { 1, 1 } }
	};
	static const uint16_t indices[] = { 0, 1, 2, 2, 1, 3 };
	static const float light[] = { 0, 0, 0, 4 }, black[4] = {0};
	static const float pose[] = { 1,0,0,0, 0,1,0,0, 0,0,1,0, 0,0,0,1 };
	static const float uv[] = { 1,0,0,0, 0,1,0,0 };
	static const uint32_t texels[] = { 0, 0xffffffff };
	static const unsigned expected[] = { 256, 128, 64, 128 };
	unsigned world = vulkan_shadow_cube(16), view = vulkan_shadow_cube(16);
	unsigned alpha = vulkan_texture(), target = vulkan_target(1, 16, 16, 0, 0, 0);
	struct vulkan_mesh *mesh = vulkan_shadow_mesh(vertices, 4, indices, 6);
	uint64_t counted[4] = {0};
	unsigned samples[4] = {0}, i, query;
	SDL_Surface *picture;
	int x, y, valid;

	if (!world || !view || !mesh) return 1;
	vulkan_upload(alpha, 0, 0, 1, 0, 2, 1, 1, 0, 0, 0, texels);
	/* On Windows with NVIDIA, exhaust the frame's timestamp pool
	several times before checking the visibility queries and pixels. */
	for (i = 0; i < 500; i++) vulkan_shadow_face(world, i % 6, 1);
	for (i = 0; i < 3; i++)
	{
		vulkan_shadow_face(i ? view : world, 4, 1);
		vulkan_visibility_begin();
		vulkan_shadow_cast(mesh, light, pose, 1, i ? alpha : 0, uv, i == 2 ? 0.5f : 0.f, 0);
		vulkan_visibility_end(i, 1, 1);
	}
	/* The hidden body must not leak into the untouched half of the view.
	   An equal-depth probe passes only where no depth was copied. */
	vulkan_shadow_face(view, 4, 1);
	/* The previous light never sampled its copy before the next light
	   reused that face. The two writes still need to run in order. */
	vulkan_shadow_copy(world, view, 4, 1, 0, 0, 4, 16);
	vulkan_shadow_end();
	vulkan_shadow_copy(world, view, 4, 1, 0, 0, 8, 16);
	vulkan_shadow_face(view, 4, 0);
	vulkan_visibility_begin();
	vulkan_shadow_cast(mesh, light, pose, 1, 0, NULL, 0, 1);
	vulkan_visibility_end(3, 1, 1);
	vulkan_shadow_face(world, 4, 0);
	vulkan_visibility_begin();
	vulkan_shadow_cast(mesh, light, pose, 1, 0, NULL, 0, 1);
	query = vulkan_shadow_query_end();
	vulkan_shadow_end();
	vulkan_shadow_release_meshes();
	vulkan_delete(world);
	vulkan_delete(alpha);
	vulkan_bind(target, 0);
	vulkan_clear(1, black, 0, 0, 0, 0, 16, 16);
	local_receiver(view, light, 16, 0, 2, 2, 0);
	vulkan_delete(view);
	vulkan_back_buffer(target, "local.bmp");
	vulkan_present();
	vulkan_visibility_after_swap(samples, counted);
	vulkan_visibility_read();
	/* The capture waited for the fence. Only the shadow cache may
	   use that result before the next swap. */
	if (!query || vulkan_shadow_result(query) != 0)
	{
		SDL_Log("Completed shadow test still unavailable after capture");
		return 1;
	}
	if (counted[0] || counted[1] || counted[2] || counted[3]) return 1;
	vulkan_back_buffer(target, NULL);
	vulkan_present();
	vulkan_visibility_after_swap(samples, counted);
	vulkan_visibility_read();
	for (i = 0; i < SDL_arraysize(expected); i++)
		if (!counted[i] || samples[i] != expected[i])
		{
			SDL_Log("Local shadow test %u covered %u samples, expected %u", i, samples[i], expected[i]);
			return 1;
		}
	picture = SDL_LoadBMP("local.bmp");
	valid = picture && picture->w == 16 && picture->h == 16;
	for (y = 0; valid && y < 16; y++)
		for (x = 0; valid && x < 16; x++)
		{
			Uint8 r, g, b, a;

			valid = SDL_ReadSurfacePixel(picture, x, y, &r, &g, &b, &a) &&
				r == (x < 8 ? 0 : 255) && g == r && b == r;
		}
	SDL_DestroySurface(picture);
	if (!valid) SDL_Log("Incorrect first-person shadow mask");
	return !valid || !query || vulkan_shadow_result(query) != 0;
}

/* Send scalar visibility through the same float to UNORM conversion as
   the receiver. Rounding on the CPU can differ even for a constant. */
static void reference_pixels(const float *values)
{
	struct vulkan_draw draw = {0};
	struct vulkan_state state = {0};
	struct draw_vertex *vertices;
	uint16_t *indices;
	int i;

	draw.viewport[2] = draw.viewport[3] = 64;
	draw.far_z = 1;
	draw.pipeline.topology = VK_PRIMITIVE_TOPOLOGY_POINT_LIST;
	draw.pipeline.colour = 15;
	state.shader.abcd = 4 << 8;
	vertices = vulkan_vertices(4096, sizeof(*vertices), 0, &indices);
	SDL_memset(vertices, 0, 4096 * sizeof(*vertices));
	for (i = 0; i < 4096; i++)
	{
		float (*v)[4] = vertices[i].value;

		v[0][0] = (i % 64 - 31.5f) / 32;
		v[0][1] = (31.5f - i / 64) / 32;
		v[0][3] = 1;
		v[3][0] = v[3][1] = v[3][2] = values[i];
	}
	vulkan_submit(&draw, &state);
}

/* Move the edge, tilt the receiver, touch the caster, then remove it.
   check_local.py intersects the same planes without using a gather. */
static int soft_shadows(const float *reference)
{
	static const float red[4] = { 1, 0, 0, 1 };
	static const struct modern_shadow_vertex vertices[] = {
		{ { -1, -1, 1 }, {0}, 1, {0} }, { { 0, -1, 1 }, {0}, 1, {0} },
		{ { -1,  1, 1 }, {0}, 1, {0} }, { { 0,  1, 1 }, {0}, 1, {0} }
	};
	static const uint16_t indices[] = { 0, 1, 2, 2, 1, 3 };
	static const float light[] = { 0, 0, 0, 4 };
	float pose[] = { 1,0,0,0, 0,1,0,0, 0,0,1,0, 0,0,0,1 };
	struct vulkan_mesh *mesh = vulkan_shadow_mesh(vertices, 4, indices, 6);
	unsigned cube = vulkan_shadow_cube(128), target = vulkan_target(1, 64, 64, 0, 0, 0);
	int i, filter;

	if (!mesh || !cube || !target) return 1;
	for (i = 0; i < 6; i++) vulkan_shadow_face(cube, i, 1);
	for (i = 0; i < 5; i++)
	{
		pose[0] = i == 1 ? 1.0625f : 1;
		pose[12] = pose[0] - 1;
		vulkan_shadow_face(cube, 4, 1);
		if (i != 4) vulkan_shadow_cast(mesh, light, pose, 1, 0, NULL, 0, 0);
		vulkan_shadow_end();
		for (filter = 0; filter < 3; filter++)
		{
			char path[32];

			vulkan_bind(target, 0);
			vulkan_clear(1, red, 0, 0, 0, 0, 64, 64);
			local_receiver(cube, light, 64, filter, 1, i == 3 ? 1 : 2, i == 2 ? 0.25f : 0);
			SDL_snprintf(path, sizeof(path), "local-%d-%d.bmp", i, filter);
			vulkan_back_buffer(target, path);
			vulkan_present();
			vulkan_bind(target, 0);
			vulkan_clear(1, red, 0, 0, 0, 0, 64, 64);
			reference_pixels(reference);
			reference += 4096;
			SDL_snprintf(path, sizeof(path), "reference-%d-%d.bmp", i, filter);
			vulkan_back_buffer(target, path);
			vulkan_present();
		}
	}
	vulkan_shadow_release_meshes();
	vulkan_delete(cube);
	return 0;
}

static int shadow_maps(void)
{
	static const float black[4] = { 0, 0, 0, 0.25f };
	static const float white[4] = { 1, 1, 1, 1 }, red[4] = { 1, 0, 0, 1 };
	unsigned scale;

	for (scale = 2; scale <= 8; scale *= 2)
	{
		unsigned width = 128 * scale;
		unsigned blur = scale < 4 ? scale : scale / 2;
		unsigned source = vulkan_target(1, width, width, 0, scale, 0);
		unsigned dest = vulkan_target(2, 128 * blur, 128 * blur, 0, blur, 1);
		unsigned alpha = vulkan_target(3, 32, 32, 0, 0, 0);
		SDL_Surface *picture;
		Uint8 r, g, b, a;
		int valid;
		char path[32];

		vulkan_bind(source, 0);
		vulkan_clear(1, black, 0, 0, 0, 0, width, width);
		vulkan_clear(1, white, 0, 0, 0, 0, width / 2 + 1, width - 5);
		vulkan_clear(1, red, 0, 0, width - 7, 1, 7, width - 1);
		vulkan_bind(dest, 0);
		vulkan_clear(1, black, 0, 0, 0, 0, width, width);
		if (!vulkan_shadow_blur(source, dest)) return 1;
		SDL_snprintf(path, sizeof(path), "shadow-%u.bmp", scale);
		vulkan_back_buffer(dest, path);
		vulkan_present();
		vulkan_bind(alpha, 0);
		sample_target(dest, 0, 0, 1);
		vulkan_back_buffer(alpha, "alpha.bmp");
		vulkan_present();
		picture = SDL_LoadBMP("alpha.bmp");
		valid = picture && SDL_ReadSurfacePixel(picture, 16, 16, &r, &g, &b, &a) && r == 64 && g == r && b == r;
		SDL_DestroySurface(picture);
		if (!valid)
		{
			SDL_Log("Classic blur changed alpha at scale %u", scale);
			return 1;
		}
	}
	return 0;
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

/* Keep every green texture alive while its neighbours retire. After the
   fences and deferred frees, fill the vacant slots with blue. */
static int texture_slots(void)
{
	static const uint32_t colours[] = { 0xff0000ff, 0xff00ff00, 0xffff0000 };
	unsigned source = vulkan_target(1, 64, 32, 0, 0, 0);
	unsigned result = vulkan_target(2, 32, 32, 0, 0, 0);
	unsigned textures[64], i, pass;

	for (pass = 0; pass < 2; pass++)
	{
		for (i = 0; i < SDL_arraysize(textures); i++)
		{
			if (pass && (i & 1)) continue;
			textures[i] = vulkan_texture();
			vulkan_upload(textures[i], 0, 0, 1, 0, 1, 1, 1, 0, 0, 0, &colours[pass ? 2 : i & 1]);
		}
		for (i = 0; i < SDL_arraysize(textures); i += 2)
		{
			vulkan_bind(source, 0);
			sample_target(textures[i + pass], 0, 0, 0);
			sample_target(textures[i + 1 - pass], 32, 0, 0);
			vulkan_copy(source, result, 0);
			vulkan_back_buffer(result, "slots.bmp");
			vulkan_present();
			if (!check_picture("slots.bmp", pass)) return 1;
			vulkan_delete(textures[i]);
			if (pass) vulkan_delete(textures[i + 1]);
		}
	}
	return 0;
}

int main(int argc, char **argv)
{
	static const int sizes[][2] = { { 320, 240 }, { 640, 360 }, { 256, 384 }, { 320, 240 } };
	static const uint32_t texels[] = { 0xffffffff, 0xff000000 };
	static const unsigned char meter[] = { 3, 3, 3, 0 }, rgba[] = { 0, 1, 2, 3 };
	static const uint32_t fill[] = { 0xff000000, 0x000000ff };
	/* BC2. The first two texels are transparent white and opaque black. */
	static const uint32_t blank[4] = {0}, colour[] = { 0xf0, 0, 0xffff, 4 };
	uint64_t counted[3] = {0};
	unsigned i, samples[3] = {0, 0, 1};

	if ((argc != 2 && argc != 3) || !SDL_Init(SDL_INIT_VIDEO)) return 1;
	window = SDL_CreateWindow("Vulkan presentation", 320, 240, SDL_WINDOW_VULKAN | SDL_WINDOW_HIDDEN);
	if (!window) return 1;
	atexit(close_window);
	if (!vulkan_initialize(window, SDL_atoi(argv[1]), 1, 8, 0)) return 1;
	if (!SDL_strcmp(argv[1], "--local")) return local_shadows();
	if (!SDL_strcmp(argv[1], "--textures")) return texture_slots();
	if (!SDL_strcmp(argv[1], "--soft"))
	{
		size_t bytes;
		float *reference = argc == 3 ? SDL_LoadFile(argv[2], &bytes) : NULL;
		int result = !reference || bytes != 5 * 3 * 4096 * sizeof(float) || soft_shadows(reference);

		SDL_free(reference);
		return result;
	}
	if (!SDL_strcmp(argv[1], "--shadows")) return shadow_maps();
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
		unsigned left, right, large;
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
			if (vulkan_target_find(1, 0, 0) || vulkan_target_find(2, 0, 0) || vulkan_target_find(3, 0, 0)) return 1;
		}
		source = vulkan_target(1, 64, 32, 0, 0, 0);
		depth = vulkan_target(2, 64, 32, 1, 0, 0);
		if (vulkan_target_find(2, 0, 0)) return 1;
		feedback = vulkan_target(3, 32, 32, 0, 0, 0);
		left = vulkan_target(4, 32, 32, 0, 1, 0);
		right = vulkan_target(4, 32, 32, 0, 1, 1);
		large = vulkan_target(4, 64, 64, 0, 2, 0);
		if (left == right || left == large || right == large ||
			vulkan_target_find(4, 1, 0) != left || vulkan_target_find(4, 1, 1) != right ||
			vulkan_target_find(4, 2, 0) != large) return 1;
		vulkan_bind(source, depth);
		if (!(i / 30 % 2))
		{
			/* The first test at slot zero passes no samples. The next
			one covers half a stripe and reports four samples per pixel. */
			vulkan_clear(VK_IMAGE_ASPECT_DEPTH_BIT, NULL, 0, 0, 0, 0, 64, 32);
			vulkan_visibility_begin();
			stripe(0, 0, i / 30);
			vulkan_visibility_end(0, i * 2 + 1, 1);
			vulkan_visibility_begin();
			stripe(0, 0, i / 30);
			vulkan_visibility_end(2, i + 1, 1);
			vulkan_clear(VK_IMAGE_ASPECT_DEPTH_BIT, NULL, 0.5f, 0, 0, 0, 16, 32);
			vulkan_visibility_begin();
			stripe(0, 0, i / 30);
			vulkan_visibility_end(0, i * 2 + 2, 4);
		}
		vulkan_clear(VK_IMAGE_ASPECT_DEPTH_BIT, NULL, 0.5f, 0, 0, 0, 64, 32);
		vulkan_visibility_begin();
		stripe(0, (i + i / 30) % 3, i / 30);
		stripe(32, (i + i / 30 + 1) % 3, i / 30);
		vulkan_visibility_end(1, i + 1, 1);
		if (i == 10)
		{
			unsigned j;

			/* A test larger than the pool must never publish a partial
			result over the last fully occluded one. */
			vulkan_visibility_begin();
			for (j = 0; j < 4097; j++) stripe(0, 0, 0);
			vulkan_visibility_end(2, i + 1, 1);
		}
		sample_target(source, 0, 0, 0);
		sample_target(source, 32, 0, 0);
		vulkan_copy(source, feedback, 32);
		{
			/* Black level zero, rendered stripes at level one and
			a generated level two. The stripes change every frame. */
			static const float black[4] = {0};
			unsigned levels[] = { large, feedback, 0 };
			unsigned texture;

			vulkan_bind(large, 0);
			if (i % 7 == 0 || i % 5 == 1) vulkan_clear(1, black, 0, 0, 0, 0, 64, 64);
			texture = vulkan_target_mips(levels, 3, 64, 64);
			if (texture == large || texture != vulkan_target_mips(levels, 3, 64, 64)) return 1;
			vulkan_bind(source, depth);
			sample_target(texture, 0, 1, 0);
			sample_target(texture, 32, 2, 0);
			vulkan_copy(source, feedback, 32);
		}
		if (i % 5 == 0)
		{
			vulkan_evict_shadows(1);
			if (vulkan_target_find(4, 1, 0) != left || vulkan_target_find(4, 1, 1) ||
				vulkan_target_find(4, 2, 0) || vulkan_target_find(3, 0, 0) != feedback) return 1;
		}
		vulkan_back_buffer(feedback, path);
		vulkan_present();
		vulkan_visibility_after_swap(samples, counted);
		vulkan_visibility_read();
		if ((counted[0] && ((counted[0] & 1) || samples[0] != 128)) ||
			(counted[1] && samples[1] != 2048) || counted[1] > i ||
			(counted[2] && samples[2]) ||
			(i == 119 && (counted[0] <= 120 || counted[1] <= 90 || counted[2] <= 60)))
		{
			SDL_Log("Visibility tests %u, %u and %u returned %u, %u and %u samples",
				(unsigned)counted[0], (unsigned)counted[1], (unsigned)counted[2],
				samples[0], samples[1], samples[2]);
			return 1;
		}
		if (path && !check_picture(path, (i + i / 30) % 3)) return 1;
	}
	vulkan_delete(cube);
	vulkan_delete(mask);
	return 0;
}
