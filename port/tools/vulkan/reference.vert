#version 450

layout(location = 0) in vec2 position;
layout(location = 8) in vec2 coordinates;
layout(location = 0) out vec2 uv;
layout(push_constant) uniform Draw
{
	vec4 row[4];
	vec4 colour;
};

void main()
{
	vec4 v = vec4(position, 0.0, 1.0);
	gl_Position = vec4(dot(v, row[0]), dot(v, row[1]), dot(v, row[2]), dot(v, row[3]));
	uv = coordinates;
}
