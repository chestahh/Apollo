#version 450

#ifdef VULKAN
layout(location = 0) in vec2 uv;
#else
in vec4 xT0;
#endif
layout(location = 0) out vec4 result;
layout(binding = 0) uniform sampler2D tex0;

#include "shadow_filter.glsl"

void main()
{
#ifndef VULKAN
	vec2 uv = xT0.xy;
#endif
	vec2 point = vec2(0.3125 + 0.375 * uv.x, 0.5);
	float depth = uv.y < 0.5 ? 0.25 : 0.5;
	vec4 blocked = vec4(shadow_environment(tex0, point, depth, vec2(0), 1),
		shadow_environment(tex0, point, depth, vec2(0), 2),
		shadow_environment(tex0, point, depth, vec2(0), 0), 1.0);
	/* (round like the scalar check before the attachment converts to UNORM) */
	result = floor(blocked * 255.0 + 0.5) / 255.0;
}
