#version 450
#include "shadow.glsl"

layout(location=0) in vec2 texcoord;
layout(binding=0) uniform sampler2D images[4];
#ifdef SKY_VISIBILITY
layout(constant_id=0) const bool eligible = false;
layout(location=0) out float visibility;
#endif

void main()
{
	if (coverage.x != 0 && texture(images[0], texcoord).a <= 127.0 / 255.0) discard;
	if (coverage.y > 0)
	{
		/* The ordered mask stays in light texels as camouflage changes. */
		ivec3 shift = ivec3(0, 1, 2);
		ivec3 x = (ivec3(gl_FragCoord.x) >> shift) & 1;
		ivec3 y = (ivec3(gl_FragCoord.y) >> shift) & 1;
		float rank = dot(vec3((x ^ y) * 2 + y), vec3(16, 4, 1));
		if (rank + 0.5 < 64.0 * coverage.y) discard;
	}
#ifdef SKY_VISIBILITY
	visibility = eligible ? gl_FragCoord.z : -gl_FragCoord.z;
#endif
}
