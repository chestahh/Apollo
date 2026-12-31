/*
NV2A_DRAW.H

Bounded offscreen draws. The input holds the guest words. The upload
holds the operands and vertex data the shaders will read after submission.
*/

#ifndef APOLLO_NV2A_DRAW_H
#define APOLLO_NV2A_DRAW_H

/* ---------- headers */

#include <stdint.h>

/* ---------- constants */

#define DRAW_INSTRUCTIONS 136
#define DRAW_VERTICES 8
#define DRAW_ATTRIBUTES 16
#define DRAW_TEXELS 64
#define DRAW_TEXTURE_BYTES 512
#define DRAW_LIMIT 1024

enum draw_resource { draw_vertices, draw_indices, draw_texture, draw_palette };
enum draw_source { draw_nonindexed, draw_indexed, draw_immediate };
enum draw_topology { draw_points, draw_lines, draw_triangles, draw_topology_count };

/* ---------- structures */

struct draw_vertex
{
	float value[DRAW_ATTRIBUTES][4];
};

struct draw_state
{
	uint32_t length, diagnostic, reversed, modes;
	uint32_t stages, abcd, efg, inputs;
	uint32_t mapping, compare, signs, kill;
	uint32_t combiner[8][4];
	float c[192][4];
	float c0[8][4], c1[8][4], final[2][4];
	float bump[4][4], luminance[4][4];
	uint32_t program[DRAW_INSTRUCTIONS][4];
};

struct draw_input
{
	uint32_t primitive, source, base, count;
	uint32_t format, texture, address, owner;
	struct draw_state state;
	float transforms[3][4][4];
	uint16_t indices[DRAW_VERTICES];
	struct draw_vertex vertices[DRAW_VERTICES];
	uint8_t pixels[DRAW_TEXTURE_BYTES];
	uint32_t palette[256];
};

struct draw_geometry
{
	struct draw_vertex vertices[DRAW_VERTICES];
	uint16_t indices[DRAW_VERTICES * 3];
};

struct draw_range
{
	unsigned first, count, vertices;
	enum draw_topology topology;
	int indexed;
};

struct draw_upload
{
	struct draw_state state;
	struct draw_geometry geometry;
	uint32_t pixels[DRAW_TEXELS * 9];
};

/* ---------- prototypes */

int nv2a_attribute(unsigned type, const void *bytes, float *value);
void *nv2a_lock(struct draw_input *draw, enum draw_resource resource, unsigned offset, unsigned size, unsigned flags);
int nv2a_draw_valid(const struct draw_input *draw);
unsigned nv2a_compile_state(const struct draw_state *state, struct draw_state *compiled);
int nv2a_geometry(const struct draw_input *draw, struct draw_geometry *geometry, struct draw_range *range);
int nv2a_texture(unsigned format, const uint8_t *source, unsigned bytes,
	const uint32_t *palette, uint32_t *pixels);
int nv2a_texture_supported(unsigned format);

#endif
