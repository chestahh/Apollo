#include "projection.glsl"
const int local_filter = int((features >> 27) & 3u);
/* All three maps use the level's filter. As in OpenGL's hard model
   shader, let the compiler remove the soft blocker searches. The
   separate ground projector still reads the filter from its block. */
#define spot_soft local_filter
#define sun_soft local_filter
#include "shadow_filter.glsl"
#undef sun_soft
#undef spot_soft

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
	/* Mesa 26 llvmpipe gives different blocker counts for a specialised
	   disk even with identical depth maps. Use GL's uniform filter there. */
	if (local_filter != 0)
	{
		int filter_mode = llvmpipe ? int(shadow_extent.z) : local_filter;
		vec2 counts = shadow_environment_samples(depth, p.xy, p.z, gradient, filter_mode);
		/* NVIDIA GL folds the division into the model's visibility
		   calculation. The world projector uses the blocked fraction. */
		if (nvidia) return fma(-counts.x, 1.0 / counts.y, 1.0);
		return 1 - counts.x / counts.y;
	}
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
	float numerator, vec4 denominator, vec3 normal, out vec4 stored)
{
	bvec4 valid = greaterThan(abs(denominator), vec4(0.000001));
	vec4 divisor = mix(vec4(1), denominator, valid);
	vec4 plane;
	if (nvidia)
	{
		/* GL divides before multiplying by the ray length on the
		   receiver and by the near distance on the caster. A change
		   of one bit can reverse the result of a whole Hard tap. */
		precise vec4 projected = (numerator / divisor) * ray_length;
		precise vec4 radial = (ray_length / fma(raw, vec4(radius - 0.00001), vec4(0.00001))) * 0.00001;
		plane = mix(vec4(distance), projected, valid);
		stored = min(radial, 1);
	}
	else
	{
		plane = mix(vec4(distance), numerator / divisor * ray_length, valid);
		stored = min(0.00001 * ray_length / (0.00001 + raw * (radius - 0.00001)), 1);
	}
	vec4 z = min((plane - max(vec4(0.0005), plane * 0.00001)) / radius, 1);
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
vec4 local_gather(textureCube depth, vec3 centre, vec3 axis)
{
	vec4 texels = textureGather(samplerCube(depth, shadow_sampler), centre).wzxy;
	if (axis.x != 0) return axis.x > 0 ? texels.wyzx : texels.zxwy;
	if (axis.y != 0) return axis.y > 0 ? texels : texels.zwxy;
	return axis.z > 0 ? texels.zwxy : texels.wzyx;
}

float local_sample(textureCube depth, vec3 q, float radius, float distance, float numerator,
	vec3 n, out float blocker)
{
	vec4 stored;
	float lit = local_compare(vec4(textureLod(samplerCube(depth, shadow_sampler), q, 0).r), radius, vec4(length(q)), distance,
		numerator, vec4(dot(q, n)), n, stored).x;
	blocker = stored.x * radius;
	return lit;
}

vec4 local_face(textureCube depth, float radius, vec2 pos, float half_size, vec3 axis,
	vec3 u, vec3 v, float distance, float numerator, vec3 n)
{
	vec2 cell = floor(pos) + 0.5 - half_size;
	vec3 q = sign(axis) + u * cell.x + v * cell.y;
	vec4 raw = local_gather(depth, q + 0.5 * (u + v), axis);
	vec4 denominator = vec4(dot(q, n), dot(q + u, n), dot(q + v, n), dot(q + u + v, n));
	vec4 lengths = vec4(length(q), length(q + u), length(q + v), length(q + u + v)), stored;
	return local_compare(raw, radius, lengths, distance, numerator, denominator, n, stored);
}

void local_blocker(textureCube depth, vec3 q, float radius, float distance, float numerator,
	vec3 n, inout float sum, inout float blockers)
{
	float hit;
	if (local_sample(depth, q, radius, distance, numerator, n, hit) == 0)
	{
		sum += hit;
		blockers++;
	}
}

float local_visibility(textureCube depth, vec4 light, vec3 d, bool contributes)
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
	/* Average radial blocker distances before projecting the emitter
	   onto the receiver. A missing blocker leaves a single Hard tap. */
	float radius = 0, limit = shadow_limit(local_filter);
	bool interior = receiver != 3 && max(abs(coord.x), abs(coord.y)) * half_size < half_size - (limit + 1);
	if (local_filter != 0)
	{
		float sum = 0, blockers = 0;
		/* With a texel of clearance the disk stays on one face. Issue
		   the probes together without repeating the face selection. */
		if (interior)
		{
			/* d / major can round away from one. */
			float scale = max(abs(axis.x), max(abs(axis.y), abs(axis.z)));
			[[unroll]] for (int i = 0; i < shadow_taps(local_filter); i++)
			{
				vec2 probe = limit * shadow_disk(i, local_filter);
				vec2 ray = (coord + probe / half_size) / scale;
				vec2 cell = floor((ray * 0.5 + 0.5) * size) + 0.5 - half_size;
				vec3 q = sign(axis) + u * cell.x + v * cell.y;
				local_blocker(depth, q, light.w, distance, numerator, n, sum, blockers);
			}
		}
		else
		{
			for (int i = 0; i < shadow_taps(local_filter); i++)
			{
				vec2 probe = limit * shadow_disk(i, local_filter);
				vec3 q = texel_ray(direction + u * probe.x + v * probe.y, size);
				local_blocker(depth, q, light.w, distance, numerator, n, sum, blockers);
			}
		}
		if (blockers > 0)
		{
			float mean = sum / blockers, emitter = clamp(light.w * .018, .004, .04);
			radius = clamp(half_size / major * emitter * (distance - mean) / max(mean, .00001), 0, limit);
		}
	}
	int taps = radius > 0 ? shadow_taps(local_filter) : 1;
	float lit = 0;
	/* Overlap the thirteen gathers on world surfaces. Keep the
	   loop for models, which can receive two different lights. */
	if (local_filter == 2 && interior && taps > 1)
	{
		[[unroll]] for (int i = 0; i < 13; i++)
		{
			precise vec2 offset = radius * shadow_disk(i, local_filter);
			vec2 pos = coord * half_size + half_size - 0.5 + offset;
			vec4 samples = local_face(depth, light.w, pos, half_size, axis, u, v, distance, numerator, n);
			lit += shadow_filter4(samples, fract(pos));
		}
		return lit / float(taps);
	}
	for (int i = 0; i < taps; i++)
	{
		precise vec2 offset = radius * shadow_disk(i, local_filter);
		vec2 pos = coord * half_size + half_size - 0.5 + offset;
		vec2 f = fract(pos);
		vec4 samples;
		if (all(greaterThanEqual(pos, vec2(0))) && all(lessThan(pos, vec2(size - 1))))
			samples = local_face(depth, light.w, pos, half_size, axis, u, v, distance, numerator, n);
		else
		{
			/* Each tap at a seam can select a different face. */
			vec3 base = direction + u * offset.x + v * offset.y - (u * f.x + v * f.y);
			for (int j = 0; j < 4; j++)
			{
				vec3 ray = base;
				if ((j & 1) != 0) ray += u;
				if (j >= 2) ray += v;
				float hit;
				samples[j] = local_sample(depth, texel_ray(ray, size), light.w, distance, numerator, n, hit);
			}
		}
		lit += shadow_filter4(samples, f);
	}
	return lit / float(taps);
}
