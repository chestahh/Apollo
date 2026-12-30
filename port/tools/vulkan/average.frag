#version 450
#extension GL_EXT_samplerless_texture_functions : require

layout(binding=6) uniform texture2DMS colours;
layout(std140, binding=3) uniform Average { float maximum; };
layout(location=0) out vec4 result;

void main()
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
		result = mix(normal, small, lessThan(abs(mean), vec4(1.0 / 16384.0)));
		return;
	}
	uvec4 sum = uvec4(roundEven(a * maximum) + roundEven(b * maximum));
	uvec4 bias = uvec4(1);
	if (maximum == 255)
	{
		/* Across all 256 by 256 pairs NVIDIA GL rounds 8-bit ties
		   down except at sums 31, 63, ... 223. Deep colour rounds up. */
		bias = uvec4(equal(sum & 31u, uvec4(31))) * uvec4(lessThan(sum, uvec4(255)));
	}
	result = vec4((sum + bias) >> 1u) / maximum;
}
