#version 450

layout(location = 0) in vec2 uv;
layout(location = 0) out vec4 result;
layout(set = 0, binding = 0) uniform sampler2D tex0;
layout(push_constant) uniform Draw
{
	vec4 row[4];
	vec4 colour;
};

void main()
{
	vec4 t0 = texture(tex0, uv);
	result = vec4(t0.rgb * colour.rgb, t0.a);
}
