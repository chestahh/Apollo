#version 450
#extension GL_EXT_samplerless_texture_functions : require

#include "projector.glsl"
layout(binding=6) uniform texture2D maps[6];
layout(constant_id=0) const bool nvidia = false;
layout(constant_id=1) const bool llvmpipe = false;
layout(constant_id=2) const bool sun_projector = false;
layout(constant_id=3) const int sun_multisampled = 0;
layout(location=0) out vec4 result;

#include "dot.glsl"

/* Reconstruct the receiver plane from the closest depth neighbours.
At a silhouette the adjacent row can still supply the missing slope. */
vec3 scene_position(ivec2 p, float d, out vec3 normal)
{
	ivec2 last = textureSize(maps[0], 0) - 1;
	vec2 back = d - vec2(texelFetch(maps[0], max(p - ivec2(1, 0), ivec2(0)), 0).r,
		texelFetch(maps[0], max(p - ivec2(0, 1), ivec2(0)), 0).r);
	vec2 ahead = vec2(texelFetch(maps[0], min(p + ivec2(1, 0), last), 0).r,
		texelFetch(maps[0], min(p + ivec2(0, 1), last), 0).r) - d;
	bvec2 use_back = lessThan(abs(back), abs(ahead));
	vec2 slope = mix(ahead, back, use_back);
	if (any(lessThan(back * ahead, vec2(0))))
	{
		ivec2 step_xy = ivec2(use_back.x ? -1 : 1, use_back.y ? -1 : 1);
		float corner = texelFetch(maps[0], clamp(p + step_xy, ivec2(0), last), 0).r;
		vec2 other = (corner - d - slope.yx * vec2(step_xy.yx)) * vec2(step_xy);
		if (back.x * ahead.x < 0 && abs(other.x) < abs(slope.x)) slope.x = other.x;
		if (back.y * ahead.y < 0 && abs(other.y) < abs(slope.y)) slope.y = other.y;
	}
	vec2 scale = vec2(projection[0][0], projection[1][1]);
	vec2 pixel = (gl_FragCoord.xy - viewport.xy) / viewport.zw * vec2(-2, 2);
	/* NVIDIA GL subtracts the projection centre before the viewport
	   shift. The centre is off-axis for each split view. */
	precise vec2 centered = pixel - projection[2].xy;
	vec2 ray = (nvidia ? centered + vec2(1, -1) : pixel + vec2(1, -1) - projection[2].xy) / scale;
	/* NVIDIA GL subtracts the sample before adding one. Rounding the
	   projection term first moves shadow edges even at identical depth. */
	precise float denominator = reversed == 0 ? d + projection[2][2] :
		nvidia ? 1 + (projection[2][2] - d) : (1 + projection[2][2]) - d;
	float z = -projection[3][2] / denominator;
	vec2 n = slope * viewport.zw * scale * vec2(0.5, -0.5) * ((reversed != 0 ? -z : z) / projection[3][2]);
	if (llvmpipe)
	{
		vec2 xy = ray * z;
		precise vec3 t = camera[0].xyz * n.x + camera[1].xyz * n.y + camera[2].xyz * (1 - dot(n, ray));
		precise vec4 w = camera[0] * xy.x + camera[1] * xy.y + camera[2] * z + camera[3];
		normal = t * inversesqrt(dot3(t, t));
		return w.xyz;
	}
	if (nvidia)
	{
		/* GL distributes the camera's Z axis over 1 - dot(n, ray).
		   Rounding the subtraction first changes the sun's facing term. */
		vec3 axis = camera[2].xyz;
		precise float slope_dot = fma(n.y, ray.y, n.x * ray.x);
		precise vec3 t = fma(camera[0].xyz, vec3(n.x), camera[1].xyz * n.y)
			+ fma(axis, vec3(-slope_dot), axis);
		normal = normalize(t);
		/* Round the view-space sum before adding the eye position. */
		vec2 xy = ray * z;
		precise vec3 world = fma(axis, vec3(z), fma(camera[0].xyz, vec3(xy.x),
			camera[1].xyz * xy.y)) + camera[3].xyz;
		return world;
	}
	else normal = normalize(mat3(camera) * vec3(n, 1 - dot(n, ray)));
	return (camera * vec4(ray * z, z, 1)).xyz;
}

#include "projection.glsl"
#define SCENE_RECEIVER
vec2 scene_shadow_gradient(vec3 normal, vec3 u, vec3 v, vec3 depth)
{
	vec3 vx = cross(v, normal), uy = cross(normal, u);
	float det = dot3(u, vx);
	return abs(det) > 1.e-12 ? vec2(dot3(depth, vx), dot3(depth, uy)) / det : vec2(0);
}

#include "shadow_filter.glsl"

void main()
{
	ivec2 p = ivec2(gl_FragCoord.xy);
	float d = texelFetch(maps[0], p, 0).r;
	if (reversed != 0 ? d <= 0 : d >= 1) discard;
	vec3 normal;
	vec3 world = scene_position(p, d, normal);
	if (sun_projector)
	{
		result = sun_light(world, normal, true, dot(camera[3].xyz - world, camera[2].xyz));
		return;
	}
	if (spot_mask != 0)
	{
		result = vec4(fixture_visibility(world, normal, true), 1);
		return;
	}
	vec3 q = projected_position(frame, world, radius);
	if (any(greaterThan(abs(q.xy), vec2(1))) || q.z < -1 || q.z > 4) discard;
	vec2 uv = q.xy * 0.5 + 0.5;
	float depth = 0.5 - 0.5 * q.z;
	vec2 gradient = scene_shadow_gradient(normal, frame[0].xyz, frame[1].xyz, -frame[2].xyz);
	float shadow;
	if (filter_mode != 0) shadow = shadow_environment(maps[1], uv, depth, gradient, filter_mode);
	else
	{
		vec2 size = vec2(textureSize(maps[1], 0)), f = fract(uv * size - 0.5), base = uv - f / size;
		vec4 taps;
		for (int i = 0; i < 4; i++)
		{
			vec2 sample_uv = base + vec2(i & 1, i >> 1) / size;
			taps[i] = projected_occlusion(maps[1], sample_uv, depth + dot(sample_uv - uv, gradient), gradient);
		}
		shadow = shadow_filter4(taps, f);
	}
	if (sunlight != 0) shadow *= sun_fallback(world);
	float fade = clamp(1 - q.z / 4, 0, 1) * clamp(1 + q.z * 2, 0, 1);
	float facing = max(dot3(normal, -frame[2].xyz), 0);
	result = vec4(mix(vec3(1), colour.xyz, shadow * fade * facing), 1);
}
