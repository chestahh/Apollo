#version 450
#extension GL_EXT_samplerless_texture_functions : require

layout(binding=6) uniform texture2DMS colours;
layout(constant_id=0) const int pass = 18;
layout(std140, binding=3) uniform Average
{
	vec4 rectangle;
	float scale, steps;
	vec4 tone;
	vec4 bounds;
};
layout(location=0) out vec4 result;

vec4 average_colour(float maximum)
{
	ivec2 p = ivec2(gl_FragCoord.xy);
	vec4 a = texelFetch(colours, p, 0);
	vec4 b = texelFetch(colours, p, 1);

	if (maximum == 0)
	{
		/* NVIDIA's half-float attachment truncates. Round the average
		   up at a tie, using the fixed spacing below the smallest normal. */
		vec4 mean = (a + b) * 0.5;
		vec4 normal = uintBitsToFloat((floatBitsToUint(mean) + 4096u) & ~8191u);
		vec4 small = floor(abs(mean) * 16777216.0 + 0.5) * sign(mean) / 16777216.0;
		return mix(normal, small, lessThan(abs(mean), vec4(1.0 / 16384.0)));
	}
	uvec4 sum = uvec4(roundEven(a * maximum) + roundEven(b * maximum));
	uvec4 bias = uvec4(1);
	if (maximum == 255)
	{
		/* Across all 256 by 256 pairs NVIDIA GL rounds 8-bit ties
		   down except at sums 31, 63, ... 223. Deep colour rounds up. */
		bias = uvec4(equal(sum & 31u, uvec4(31))) * uvec4(lessThan(sum, uvec4(255)));
	}
	vec4 digits = vec4((sum + bias) >> 1u);
	if (pass == 19)
	{
		/* Match the 16-bit normalised texture read before dithering.
		   Multiplying by a rounded 1/65535 misses 512 values. Split the
		   quotient into an exact power-of-two scale and its remainder. */
		precise vec4 high = digits * (1.0 / 65536.0);
		return fma(high, vec4(1.0 / 65535.0), high);
	}
	return digits / maximum;
}

vec3 window_colour(vec2 position)
{
	return average_colour(65535.0).rgb;
}
#define window_pixel vec2(gl_FragCoord.x, bounds.x - gl_FragCoord.y)
#include "present.glsl"

void main()
{
	if (pass == 19) present();
	else result = average_colour(rectangle.x);
}
