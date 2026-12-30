#version 450
#extension GL_EXT_samplerless_texture_functions : require

layout(binding=5) uniform texture2DMS depths;
layout(binding=6) uniform utexture2DMS stencils;
layout(std140, binding=3) uniform Resolve { float clear_depth; };
layout(location=0) out float depth;

/* Distance to the pixel centre in sixteenths of a pixel, in Vulkan's
   standard sample order. */
vec2 offset(int count, int i)
{
	const vec2 two[] = vec2[](vec2(-4, -4), vec2(4, 4));
	const vec2 four[] = vec2[](vec2(2, 6), vec2(-6, 2), vec2(6, -2), vec2(-2, -6));
	const vec2 eight[] = vec2[](vec2(-1, 3), vec2(1, -3), vec2(-5, -1), vec2(3, 5),
		vec2(5, -5), vec2(7, 1), vec2(-3, -7), vec2(-7, 7));
	return (count == 2 ? two[i] : count == 4 ? four[i] : eight[i]) / 16;
}

void main()
{
	ivec2 p = ivec2(gl_FragCoord.xy), last = textureSize(depths) - 1;
	int count = textureSamples(depths);
	depth = clear_depth;
	for (int i = 0; i < count; i++)
	{
		if ((texelFetch(stencils, p, i).r & 129u) != 128u) continue;
		float d = texelFetch(depths, p, i).r;
		vec2 back = d - vec2(texelFetch(depths, max(p - ivec2(1, 0), ivec2(0)), i).r,
			texelFetch(depths, max(p - ivec2(0, 1), ivec2(0)), i).r);
		vec2 ahead = vec2(texelFetch(depths, min(p + ivec2(1, 0), last), i).r,
			texelFetch(depths, min(p + ivec2(0, 1), last), i).r) - d;
		vec2 slope = mix(ahead, back, lessThan(abs(back), abs(ahead)));
		/* GL writes gl_FragDepth. A slope across a silhouette can put the
		   centre outside the depth range of the attachment. */
		depth = clamp(d + dot(offset(count, i), slope), 0, 1);
		break;
	}
}
