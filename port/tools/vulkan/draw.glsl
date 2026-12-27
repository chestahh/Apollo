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
#endif
};

layout(location=0) VARYING vec4 diffuse;
layout(location=1) VARYING vec4 specular;
layout(location=2) VARYING vec4 texcoord[4];
layout(location=6) VARYING vec4 clip_position;
layout(location=7) VARYING vec4 fog;

#ifdef HALO_VULKAN
/* Four consecutive 32-bit specialisation constants. */
#define WORDS(name, first) \
	layout(constant_id=first) const uint name##X = 0; \
	layout(constant_id=first+1) const uint name##Y = 0; \
	layout(constant_id=first+2) const uint name##Z = 0; \
	layout(constant_id=first+3) const uint name##W = 0; \
	const uvec4 name = uvec4(name##X, name##Y, name##Z, name##W);
#endif
