#version 450

layout(location = 0) in vec2 position;
layout(location = 0) out vec4 vertex_colour;
layout(push_constant) uniform Layer
{
	vec4 colour;
	vec4 bounds;
	float depth;
} layer;

void main()
{
	vec2 corner = mix(layer.bounds.xy, layer.bounds.zw, greaterThan(position, vec2(0.0)));
	gl_Position = vec4(corner, layer.depth, 1.0);
	vertex_colour = layer.colour;
}
