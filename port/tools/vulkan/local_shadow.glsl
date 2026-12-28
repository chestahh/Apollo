#include "projection.glsl"

/* The two distant lights project the model and its attachments into
their own bounds. Keep the Hard filter's weighted visibility sum. */
float environment_visibility(texture2D depth, mat4 frame, vec3 position)
{
	vec3 q = projected_position(frame, position, shadow_extent.y);
	vec3 p = vec3(q.xy * 0.5 + 0.5, 0.5 - 0.5 * q.z);
	vec3 dx = dFdx(p), dy = dFdy(p);
	if (any(greaterThan(abs(q), vec3(1)))) return 1;
	float det = dx.x * dy.y - dx.y * dy.x;
	vec2 gradient = abs(det) > 1.e-12 ?
		vec2(dx.z * dy.y - dy.z * dx.y, dx.x * dy.z - dy.x * dx.z) / det : vec2(0);
	ivec2 size = textureSize(depth, 0);
	vec2 f = fract(p.xy * vec2(size) - 0.5), base = p.xy - f / vec2(size);
	float result = 0;
	for (int tap = 0; tap < 4; tap++)
	{
		int x = tap & 1, y = tap >> 1;
		vec2 uv = base + vec2(x, y) / vec2(size);
		float z = p.z + dot(uv - p.xy, gradient);
		float visible = 1 - projected_occlusion(depth, uv, z, gradient);
		result += visible * (x == 0 ? 1 - f.x : f.x) * (y == 0 ? 1 - f.y : f.y);
	}
	return result;
}

/* Compare at the intersection of each texel ray and the receiver
plane. Reversed perspective depth zero is an empty ray. */
vec4 local_compare(vec4 raw, float radius, vec4 ray_length, float distance,
	float numerator, vec4 denominator, vec3 normal)
{
	vec4 plane = mix(vec4(distance), numerator / denominator * ray_length,
		greaterThan(abs(denominator), vec4(0.000001)));
	vec4 z = min((plane - max(vec4(0.0005), plane * 0.00001)) / radius, 1);
	vec4 stored = min(0.00001 * ray_length / (0.00001 + raw * (radius - 0.00001)), 1);
	vec4 lit = step(z, stored);
	if (dot(normal, normal) > 0.5)
		lit = mix(lit, vec4(1), lessThanEqual(numerator * denominator, vec4(0)));
	return lit;
}

vec3 texel_ray(vec3 ray, float size)
{
	vec3 a = abs(ray);
	float major = max(a.x, max(a.y, a.z));
	vec3 d = ray / major;
	vec3 q = (clamp(floor((d * 0.5 + 0.5) * size), vec3(0), vec3(size - 1)) + 0.5) * (2 / size) - 1;
	bool x = a.x == major, y = !x && a.y == major;
	return mix(q, sign(d), bvec3(x, y, !x && !y));
}

/* Order the four neighbours along the two minor world axes. */
vec4 local_gather(samplerCube depth, vec3 centre, vec3 axis)
{
	vec4 texels = textureGather(depth, centre).wzxy;
	if (axis.x != 0) return axis.x > 0 ? texels.wyzx : texels.zxwy;
	if (axis.y != 0) return axis.y > 0 ? texels : texels.zwxy;
	return axis.z > 0 ? texels.zwxy : texels.wzyx;
}

float local_visibility(samplerCube depth, vec4 light, vec3 d, bool contributes)
{
	vec3 n = cross(dFdx(d), dFdy(d));
	float nl = length(n);
	n = nl > 1.0e-20 ? n / nl : vec3(0);
	float distance = length(d);
	if (!contributes || distance < 0.00001 || distance >= light.w) return 1;
	vec3 a = abs(d);
	float major = max(a.x, max(a.y, a.z));
	vec3 direction = d / major, u = vec3(0), v = vec3(0);
	vec2 coord;
	if (a.x >= a.y && a.x >= a.z) { u.y = 1; v.z = 1; coord = direction.yz; }
	else if (a.y >= a.z) { u.x = 1; v.z = 1; coord = direction.xz; }
	else { u.x = 1; v.y = 1; coord = direction.xy; }
	float size = float(textureSize(depth, 0).x), half_size = size * 0.5, numerator = dot(d, n);
	vec3 axis = direction - u * coord.x - v * coord.y;
	u /= half_size;
	v /= half_size;
	vec2 pos = coord * half_size + half_size - 0.5;
	vec2 f = fract(pos);
	vec4 samples;
	if (all(greaterThanEqual(pos, vec2(0))) && all(lessThan(pos, vec2(size - 1))))
	{
		vec2 cell = floor(pos) + 0.5 - half_size;
		vec3 q = sign(axis) + u * cell.x + v * cell.y;
		vec4 raw = local_gather(depth, q + 0.5 * (u + v), axis);
		vec4 denominator = vec4(dot(q, n), dot(q + u, n), dot(q + v, n), dot(q + u + v, n));
		vec4 lengths = vec4(length(q), length(q + u), length(q + v), length(q + u + v));
		samples = local_compare(raw, light.w, lengths, distance, numerator, denominator, n);
	}
	else
	{
		/* Each tap at a seam can select a different face. */
		vec3 base = direction - (u * f.x + v * f.y);
		for (int i = 0; i < 4; i++)
		{
			vec3 ray = base;
			if ((i & 1) != 0) ray += u;
			if (i >= 2) ray += v;
			vec3 q = texel_ray(ray, size);
			vec4 raw = vec4(textureLod(depth, q, 0).r);
			samples[i] = local_compare(raw, light.w, vec4(length(q)), distance,
				numerator, vec4(dot(q, n)), n).x;
		}
	}
	return mix(mix(samples.x, samples.y, f.x), mix(samples.z, samples.w, f.x), f.y);
}
