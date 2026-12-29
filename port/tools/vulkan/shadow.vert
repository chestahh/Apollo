#version 450
#include "shadow.glsl"

layout(location=0) in vec3 position;
layout(location=1) in vec2 nodes;
layout(location=2) in float weight;
layout(location=3) in vec2 uv;
layout(location=0) out vec2 texcoord;
layout(constant_id=0) const bool llvmpipe = false;
const bool nvidia = false;
#define SHADOW_CASTER
#include "projection.glsl"

/* Mesa GL adds the translation last. Adding it first changes depth
   on shallow triangles even with the same bone matrices. */
vec4 transform_node(mat4 m)
{
	if (!llvmpipe) return m * vec4(position, 1);
	precise vec4 p = m[0] * position.x + m[1] * position.y + m[2] * position.z + m[3];
	return p;
}

void main()
{
	int face = int(coverage.z);
	if (face == 6)
	{
		/* Test whether nearby opaque casters enclose the light. */
		vec2 corner = vec2((gl_VertexIndex << 1) & 2, gl_VertexIndex & 2);
		gl_Position = vec4(corner * 2 - 1, 0.00004, 1);
		return;
	}
	vec4 a = transform_node(bones[int(nodes.y)]), b = transform_node(bones[int(nodes.x)]);
	vec4 p;
	if (llvmpipe)
	{
		/* Match the subtraction in Mesa GL's two-node blend. */
		precise vec4 blended = a + (b - a) * weight;
		p = blended;
	}
	else p = mix(a, b, weight);
	texcoord = vec2(dot(vec4(uv, 0, 1), uv_transform[0]), dot(vec4(uv, 0, 1), uv_transform[1]));
	if (face == 7)
	{
		if (light.w < 0)
		{
			gl_Position = spot_clip(projection, p.xyz);
			return;
		}
		vec3 q = projected_position(projection, p.xyz, light.w);
		gl_Position = vec4(q.xy, 0.5 - 0.5 * q.z, 1);
		return;
	}
	vec3 d = p.xyz - light.xyz;
	vec3 v;
	if (face == 0) v = vec3(-d.z, -d.y, d.x);
	else if (face == 1) v = vec3(d.z, -d.y, -d.x);
	else if (face == 2) v = vec3(d.x, d.z, d.y);
	else if (face == 3) v = vec3(d.x, -d.z, -d.y);
	else if (face == 4) v = vec3(d.x, -d.y, d.z);
	else v = vec3(-d.x, -d.y, -d.z);
	const float near_plane = 0.00001;
	gl_Position = vec4(v.xy, near_plane * (light.w - v.z) / (light.w - near_plane), v.z);
}
