/* Moving the first rounding can put a receiver in the adjacent texel.
   Mesa GL adds X, Y, Z. NVIDIA GL fuses Y, X, Z on the receiver. */
float projected_component(vec3 axis, vec3 delta)
{
	if (llvmpipe)
	{
		precise vec3 p = axis * delta;
		precise float result = p.x + p.y + p.z;
		return result;
	}
	return fma(axis.z, delta.z, fma(axis.x, delta.x, axis.y * delta.y));
}

vec3 projected_position(mat4 transform, vec3 position, float extent)
{
	vec3 delta = position - transform[3].xyz;
	if (nvidia || llvmpipe)
		return vec3(projected_component(transform[0].xyz, delta), projected_component(transform[1].xyz, delta),
			projected_component(transform[2].xyz, delta)) / extent;
	return transpose(mat3(transform)) * delta / extent;
}

/* Mesa GL adds translation last for both casters and receivers.
   A different order moves the stored depth and the receiver bias. */
vec4 spot_clip(mat4 frame, vec3 p)
{
	if (llvmpipe)
	{
		precise vec4 clip = frame[0] * p.x + frame[1] * p.y + frame[2] * p.z + frame[3];
		return clip;
	}
	if (nvidia)
	{
		precise vec4 clip = fma(frame[2], vec4(p.z), fma(frame[0], vec4(p.x), frame[1] * p.y)) + frame[3];
		return clip;
	}
	return frame * vec4(p, 1);
}

#ifndef SHADOW_CASTER
float projected_occlusion(texture2D depth, vec2 uv, float z, vec2 gradient)
{
	ivec2 size = textureSize(depth, 0), coord = ivec2(floor(uv * vec2(size)));
	if (any(lessThan(coord, ivec2(0))) || any(greaterThanEqual(coord, size))) return 0;
	vec2 center = (vec2(coord) + 0.5) / vec2(size);
	float stored = texelFetch(depth, coord, 0).r;
	return stored > 0 && stored > z + dot(center - uv, gradient) + 0.0001 ? 1 : 0;
}
#endif
