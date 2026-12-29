#version 450

#include "projector.glsl"

layout(constant_id=0) const bool volume = false;

void main()
{
	if (!volume)
	{
		vec2 corner = vec2((gl_VertexIndex << 1) & 2, gl_VertexIndex & 2);
		gl_Position = vec4(corner * 2 - 1, 0, 1);
		return;
	}

	/* Keep only the exit faces, even when the eye is inside. The depth
	   test rejects surfaces beyond the reach of either sun map. */
	const int corners[6] = int[6](0, 1, 2, 2, 1, 3);
	int face = gl_VertexIndex / 6, axis = face / 2, upper = face % 2;
	vec3 eye = transpose(mat3(frame)) * (camera[3].xyz - frame[3].xyz) / radius;
	if ((upper == 0 && eye[axis] < reach_min[axis]) || (upper == 1 && eye[axis] > reach_max[axis]))
	{
		gl_Position = vec4(2, 2, 0, 1);
		return;
	}
	int corner = corners[gl_VertexIndex % 6];
	vec3 t;
	t[axis] = float(upper);
	t[(axis + 1) % 3] = float(corner & 1);
	t[(axis + 2) % 3] = float(corner >> 1);
	vec3 q = mix(reach_min.xyz, reach_max.xyz, t);
	q.z /= dot(frame[2].xyz, frame[2].xyz);
	vec3 world = frame[3].xyz + mat3(frame) * q * radius;
	gl_Position = projection * vec4(transpose(mat3(camera)) * (world - camera[3].xyz), 1);
	gl_Position.xy += vec2(reach_min.w, reach_max.w) * gl_Position.w;
	gl_Position.y = -gl_Position.y;
	if (reversed != 0) gl_Position.z = gl_Position.w - gl_Position.z;
}
