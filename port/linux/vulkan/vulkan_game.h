/*
VULKAN_GAME.H

The desktop device sees a snapshot of each draw. No guest address or
pointer to a D3D object survives submission.
*/

#ifndef VULKAN_GAME_H
#define VULKAN_GAME_H

#include "nv2a_draw.h"

struct SDL_Window;
struct SDL_Surface;
struct modern_shadow_vertex;
struct vulkan_mesh;

#define VULKAN_SHORT_PROGRAM 48

struct vulkan_spots
{
	float frames[3][16], colors[3][4], origins[3][4], crops[2][4];
	int mask, flash_slots, filter, padding;
};

struct vulkan_sun
{
	float frame[16], color_radius[4], region[16], eye[4], detail[4], close[4], contact[4];
	float strength;
	int filter, padding[2];
	unsigned maps[4];
};

struct vulkan_state
{
	struct draw_state shader;
	float scale[4], offset[4], uv[4][4], fog[4];
	uint32_t alpha[4];
	uint32_t border[4];
	uint32_t formats[4];
	uint32_t lighting[4];
	float occlusion[2][4];
	float light[2][4];
	float extent[4];
	float environment[2][16];
	float fog_parameters[4];
	struct vulkan_spots spots;
	struct vulkan_sun sun;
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
	unsigned depth, write, compare;
	unsigned surface, format, samples, coverage;
	struct vulkan_layout layout;
};

struct vulkan_sampler
{
	unsigned address[3], min, mag, mip, minimum_lod, anisotropy, border, custom;
	float bias;
};

struct vulkan_stencil_state
{
	unsigned char enabled, test, fail, pass, zfail;
};

struct vulkan_draw
{
	struct vulkan_stencil_state stencil;
	struct vulkan_pipeline pipeline;
	struct vulkan_sampler sampler[4];
	unsigned texture[4];
	int viewport[4];
	unsigned volume[2];
	unsigned shadow[2];
	unsigned shadow_filter;
	unsigned environment[2];
	const struct vulkan_sun *sun;
	unsigned spots;
	float near_z, far_z, slope, units, blend[4];
	unsigned reference, read_mask, write_mask;
};

int vulkan_initialize(struct SDL_Window *window, int frames_in_flight, int statistics, int bits, int interval);
struct vulkan_error
{
	int unsupported;
	char reason[96];
	char details[1536];
};
const struct vulkan_error *vulkan_startup_error(void);
void vulkan_fatal_error(const struct vulkan_error *error);
const char *vulkan_device_name(void);
void vulkan_open_cache(const char *root);
int vulkan_prepare_map(const char *root, const char *name, unsigned variant);
void vulkan_finish_materials(void);
void vulkan_prepare_end(void);
void vulkan_finish_preparation(void);
void vulkan_prepare_material(struct vulkan_draw *draw, const struct vulkan_state *state, int hdr, int deep, unsigned samples);
unsigned vulkan_max_anisotropy(void);
int vulkan_custom_border(void);
void vulkan_swap_interval(int interval);
void vulkan_present(void);
int vulkan_window_bits(void);
int vulkan_output(float scale, int dither, int rectangle[4]);
void vulkan_fill(const int corners[4], const float color[3], const float ring[4]);
int vulkan_surface_begin(unsigned target);
void vulkan_surface_end(void);
void vulkan_post_reset(void);
void vulkan_depth_mode(int reversed);
unsigned vulkan_prepare_samples(unsigned requested);
unsigned vulkan_bind_samples(unsigned colour, unsigned depth, int screen, unsigned samples);
void vulkan_bloom_reset(void);
int vulkan_bloom(unsigned target, const int corners[4], float gain);
void vulkan_tone_map(unsigned target, const int corners[4], float gain, const float tone[4]);
typedef int (*vulkan_smaa_lookup)(int area, void *texels, unsigned bytes);
void vulkan_anti_alias(unsigned target, const int corners[4], vulkan_smaa_lookup lookup);
unsigned vulkan_screen(unsigned address, unsigned width, unsigned height, int hdr, int deep);
int vulkan_hdr_supported(void);
void vulkan_visibility_begin(void);
void vulkan_visibility_end(unsigned slot, uint64_t test, float area);
/* The device owns both arrays. Keep them alive through the next read. */
void vulkan_visibility_after_swap(unsigned *samples, uint64_t *counted);
void vulkan_visibility_read(void);
void vulkan_back_buffer(unsigned texture, const char *capture);
void vulkan_screenshot(void (*save)(struct SDL_Surface *surface));
unsigned vulkan_target(unsigned address, unsigned width, unsigned height, int depth, unsigned scale, unsigned slot);
unsigned vulkan_target_find(unsigned address, unsigned scale, unsigned slot);
void vulkan_evict_shadows(unsigned maximum_scale);
int vulkan_shadow_blur(unsigned source, unsigned destination);
void vulkan_reset_targets(void);
void vulkan_bind(unsigned colour, unsigned depth);
void vulkan_copy(unsigned source, unsigned destination, unsigned width);
void vulkan_clear(unsigned mask, const float *colour, float depth, unsigned stencil, int x, int y, int w, int h);
int vulkan_vertex_format(unsigned format);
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
unsigned vulkan_shadow_cube(unsigned side);
unsigned vulkan_shadow_map(unsigned side);
unsigned vulkan_shadow_spots(unsigned side, unsigned layers);
unsigned vulkan_shadow_atlas(unsigned width, unsigned height, int visibility);
void vulkan_shadow_tile(unsigned target, unsigned visibility, const float projection[16],
	int x, int y, int side, int clear, int whole);
void vulkan_shadow_bsp(const struct vulkan_mesh *mesh, const float *light, const float *pose,
	unsigned nodes, unsigned alpha, const float *uv, const unsigned char *owners, int sky);
void vulkan_shadow_project(unsigned target, const float projection[16], unsigned layer, int clear);
int vulkan_shadow_view(int viewport[4], float pixel_center[2]);
int vulkan_shadow_snapshot(unsigned *scene, int copied, int reversed);
struct vulkan_projection
{
	float frame[16], camera[16], projection[16];
	float viewport[4], colour[4], radius;
	int reversed, filter, sunlight;
	float reach_min[4], reach_max[4];
	struct vulkan_spots spots;
	struct vulkan_sun sun;
};
void vulkan_shadow_receive(unsigned scene, unsigned shadow, const int rect[4], const struct vulkan_projection *projection);
struct vulkan_mesh *vulkan_shadow_mesh(const struct modern_shadow_vertex *vertices, unsigned count,
	const uint16_t *indices, unsigned elements);
void vulkan_shadow_release_meshes(void);
void vulkan_shadow_copy(unsigned src, unsigned dst, unsigned face, unsigned count,
	int x, int y, unsigned w, unsigned h);
void vulkan_shadow_face(unsigned cube, unsigned face, int clear);
void vulkan_shadow_cast(const struct vulkan_mesh *mesh, const float *light, const float *pose,
	unsigned nodes, unsigned alpha, const float *uv, float camouflage, int probe);
void vulkan_shadow_end(void);
unsigned vulkan_shadow_query_end(void);
int vulkan_shadow_result(unsigned query);
unsigned vulkan_shadow_receiver(int slot, float light[4]);
void vulkan_model_shadows(struct vulkan_draw *draw, struct vulkan_state *state);
void vulkan_spot_shadows(struct vulkan_draw *draw, struct vulkan_state *state, int model);
unsigned vulkan_target_mips(const unsigned *targets, unsigned levels, unsigned width, unsigned height);

#endif
