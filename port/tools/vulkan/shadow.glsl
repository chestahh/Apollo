/* One pose per caster. All six faces use reversed floating-point depth. */
layout(std140, binding=3) uniform Caster
{
	vec4 light;
	vec4 coverage;
	vec4 uv_transform[2];
	mat4 bones[64];
	mat4 projection;
};
