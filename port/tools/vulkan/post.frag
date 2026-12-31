#version 450

layout(constant_id=0) const int pass = 0;
layout(constant_id=1) const bool nvidia = false;
layout(binding=0) uniform sampler2D images[4];
layout(std140, binding=3) uniform Post
{
	vec4 metrics;
	float sigma, bloom_gain;
	vec4 tone;
	vec4 bounds;
};
layout(location=0) out vec4 result;

#define color_texture images[0]
#define wide_texture images[1]
#define scene_texture images[2]
#define near_texture images[2]
#define bloom_view metrics
#define SURFACE_BLOOM
#define surface_texture images[2]
#define edges_texture images[0]
#define area_texture images[1]
#define search_texture images[2]
#define weights_texture images[1]
#define window_pixel vec2(gl_FragCoord.x, bounds.x - gl_FragCoord.y)
#define rectangle metrics
#define ring metrics
#define scale sigma
#define steps bloom_gain
vec3 window_colour(vec2 position)
{
	return textureLod(color_texture, vec2(position.x, 1.0 - position.y), 0.0).rgb;
}
#include "present.glsl"
#include "post.glsl"

void main()
{
	switch (pass)
	{
	case 0: downsample(); break;
	case 1: extract(); result.a = 0; break;
	case 2: extract(); break;
	case 3: blur(); break;
	case 4: composite(); break;
	case 5: hdr_scene(); break;
	case 6: hdr_extract(); result.a = 0; break;
	case 7: hdr_extract(); break;
	case 8: tone_map(); break;
	case 9:
		/* Match GL's byte readback at half steps, including 0.5. */
		result = roundEven(clamp(texelFetch(color_texture, ivec2(gl_FragCoord.xy), 0), 0.0, 1.0) * 255.0) / 255.0;
		break;
	case 10: fxaa(); break;
	case 11: edges(); break;
	case 12: weights(); break;
	case 13: blend(); break;
	case 14: present(); break;
	case 15: fill(); break;
	case 16:
		/* NVIDIA GL reads the high byte. Mesa rounds the normalized value. */
		result = texelFetch(color_texture, ivec2(gl_FragCoord.xy), 0);
		if (nvidia) result = floor(roundEven(result * 65535.0) / 256.0) / 255.0;
		break;
	}
}
