/*
VULKAN_GAME.H

The desktop device sees a snapshot of each draw. No guest address or
pointer to a D3D object survives submission.
*/

#ifndef VULKAN_GAME_H
#define VULKAN_GAME_H

#include "nv2a_draw.h"

struct SDL_Window;

#define VULKAN_SHORT_PROGRAM 48

struct vulkan_state
{
	struct draw_state shader;
	float scale[4], offset[4], uv[4][4], fog[4];
	uint32_t alpha[4];
	uint32_t border[4];
	uint32_t formats[4];
};

struct vulkan_layout
{
	unsigned count, stride[DRAW_ATTRIBUTES];
	struct
	{
		unsigned binding, format, offset;
	} attribute[DRAW_ATTRIBUTES];
};

struct vulkan_pipeline
{
	unsigned attached, topology, cull, colour, blend, source, destination, operation;
	unsigned depth, write, compare, stencil, test, fail, pass, zfail;
	struct vulkan_layout layout;
};

struct vulkan_sampler
{
	unsigned address[3], min, mag, mip, minimum_lod, anisotropy, border;
	float bias;
};

struct vulkan_draw
{
	struct vulkan_pipeline pipeline;
	struct vulkan_sampler sampler[4];
	unsigned texture[4], viewport[4];
	float near_z, far_z, slope, units, blend[4];
	unsigned reference, read_mask, write_mask;
};

int vulkan_initialize(struct SDL_Window *window, int frames_in_flight, int statistics);
unsigned vulkan_max_anisotropy(void);
void vulkan_swap_interval(int interval);
void vulkan_present(void);
void vulkan_visibility_begin(void);
void vulkan_visibility_end(unsigned slot, uint64_t test, float area);
void vulkan_visibility_read(unsigned *samples, uint64_t *counted);
void vulkan_back_buffer(unsigned texture, const char *capture);
unsigned vulkan_target(unsigned address, unsigned width, unsigned height, int depth, unsigned scale, unsigned slot);
unsigned vulkan_target_find(unsigned address, unsigned scale, unsigned slot);
void vulkan_evict_shadows(unsigned maximum_scale);
int vulkan_shadow_blur(unsigned source, unsigned destination);
void vulkan_reset_targets(void);
void vulkan_bind(unsigned colour, unsigned depth);
void vulkan_copy(unsigned source, unsigned destination, unsigned width);
void vulkan_clear(unsigned mask, const float *colour, float depth, unsigned stencil, int x, int y, int w, int h);
int vulkan_vertex_format(unsigned format);
int vulkan_bottom_edge_rule(void);
unsigned vulkan_stream(unsigned slot, const void *source, unsigned bytes, unsigned generation);
void vulkan_range(unsigned count, unsigned elements, int base);
void *vulkan_vertices(unsigned count, unsigned stride, unsigned indices, uint16_t **out);
void vulkan_submit(const struct vulkan_draw *draw, const struct vulkan_state *state);

unsigned vulkan_texture(void);
void vulkan_texture_channels(unsigned texture, const unsigned char *channels);
unsigned vulkan_limit(int volume);
void vulkan_delete(unsigned texture);
void vulkan_upload(unsigned texture, unsigned kind, unsigned face, unsigned levels, unsigned level,
	unsigned width, unsigned height, unsigned depth, unsigned format, unsigned x, unsigned y,
	const void *data);
void vulkan_mipmap(unsigned texture);
unsigned vulkan_target_mips(const unsigned *targets, unsigned levels, unsigned width, unsigned height);

#endif
