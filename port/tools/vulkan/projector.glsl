/* struct vulkan_projection */
layout(std140, binding=3) uniform Projection
{
	mat4 frame, camera, projection;
	vec4 viewport, colour;
	float radius;
	int reversed, filter_mode, sunlight;
	vec4 reach_min, reach_max;
#include "spot_state.glsl"
};
