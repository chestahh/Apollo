/* std140 offsets match draw_state in nv2a_draw.h */
layout(std140, set=0, binding=3) uniform State
{
	uvec4 control;
	uvec4 pixel;
	uvec4 flags;
	uvec4 combiner[8];
	vec4 c[192];
	vec4 c0[8];
	vec4 c1[8];
	vec4 final_colour[2];
	vec4 bump[4];
	vec4 luminance[4];
	uvec4 code[136];
#ifdef HALO_VULKAN
	vec4 scale, offset, uv_scale[4], fog_colour;
	uvec4 alpha_test;
	uvec4 border_colour;
	uvec4 formats;
	uvec4 lighting;
	vec4 occlusion[2];
	vec4 light_position[2];
	vec4 shadow_extent;
	mat4 environment_frame[2];
	vec4 fog_parameters;
#include "spot_state.glsl"
#endif
};

layout(location=0) VARYING vec4 diffuse;
layout(location=1) VARYING vec4 specular;
layout(location=2) VARYING vec4 texcoord[4];
layout(location=6) VARYING vec4 clip_position;
layout(location=7) VARYING vec4 fog;

#ifdef HALO_VULKAN
layout(location=8) VARYING vec4 world_normal;
layout(location=9) VARYING vec3 world_position;
layout(location=10) VARYING float edge_offset;
layout(binding=4) uniform sampler3D visibility_field[2];

float plasma_visibility(uint slot, vec3 position)
{
	vec4 tr = occlusion[slot];
	if (tr.w == 0) return 1;
	vec3 uv = (position - tr.xyz) * tr.w + vec3(0.5);
	if (any(lessThan(uv, vec3(0))) || any(greaterThan(uv, vec3(1)))) return 1;
	return slot == 0 ? textureLod(visibility_field[0], uv, 0).r : textureLod(visibility_field[1], uv, 0).r;
}

/* Four consecutive 32-bit specialisation constants. */
#define WORDS(name, first) \
	layout(constant_id=first) const uint name##X = 0; \
	layout(constant_id=first+1) const uint name##Y = 0; \
	layout(constant_id=first+2) const uint name##Z = 0; \
	layout(constant_id=first+3) const uint name##W = 0; \
	const uvec4 name = uvec4(name##X, name##Y, name##Z, name##W);
#endif
