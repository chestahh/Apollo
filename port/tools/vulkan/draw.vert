#version 450
#define VARYING out
#include "draw.glsl"

layout(location=0) in vec4 attribute_value[16];
#ifdef HALO_VULKAN
invariant gl_Position;
layout(constant_id=0) const uint program_flags = 0;
const bool pixel_lights = (program_flags & (1u << 18)) != 0;
const bool vertex_lights = (program_flags & (1u << 19)) != 0;
const bool nvidia = (program_flags & (1u << 21)) != 0;
uint fade_register = 16;
vec2 fade_product;
#endif

vec4 r[16];
vec4 o[16];
int address;

vec4 attribute_register(uint index)
{
	vec4 value = attribute_value[index];
#ifdef HALO_VULKAN
	/* Fetch the Xbox's 11/11/10 packed word as four bytes, preserving
	all bit patterns including ones that would be NaNs as a float. */
	if ((formats.x & (1u << index)) != 0)
	{
		uint p = packUnorm4x8(value);
		return vec4(float(int(p << 21) >> 21) / 1023, float(int(p << 10) >> 21) / 1023,
			float(int(p) >> 22) / 511, 1);
	}
	if ((formats.y & (1u << index)) != 0) return value.bgra;
#endif
	return value;
}

vec4 read_operand(uint operand)
{
	uint index = operand & 255;
	vec4 v;
	if (index < 16)
		v = index == 12 ? o[0] : r[index];
	else if (index < 32)
		v = attribute_register(index - 16);
	else
		v = c[clamp(int(index) - 32 + ((operand & 256) != 0 ? address : 0), 0, 191)];
	vec4 value = vec4(v[(operand >> 15) & 3], v[(operand >> 13) & 3],
		v[(operand >> 11) & 3], v[(operand >> 9) & 3]);
	return (operand & 0x20000) != 0 ? -value : value;
}

vec4 mac(uint op, vec4 a, vec4 b, vec4 d)
{
	switch (op)
	{
	case 1: case 13: return a;
	case 2: return a * b;
	case 3: return a + d;
	case 4: return a * b + d;
#ifdef HALO_VULKAN
	/* Accumulate from X, as in the desktop GL transforms. Letting the
	driver regroup these terms moved a weapon edge by one pixel. */
	case 5: return vec4(fma(a.z, b.z, fma(a.y, b.y, a.x * b.x)));
	case 6: return vec4(fma(a.z, b.z, fma(a.y, b.y, a.x * b.x)) + b.w);
	case 7: return vec4(fma(a.w, b.w, fma(a.z, b.z, fma(a.y, b.y, a.x * b.x))));
#else
	case 5: return vec4(dot(a.xyz, b.xyz));
	case 6: return vec4(dot(a.xyz, b.xyz) + b.w);
	case 7: return vec4(dot(a, b));
#endif
	case 8: return vec4(1, a.y * b.y, a.z, b.w);
	case 9: return min(a, b);
	case 10: return max(a, b);
	case 11: return vec4(lessThan(a, b));
	case 12: return vec4(greaterThanEqual(a, b));
	}
	return vec4(0);
}

vec4 ilu(uint op, vec4 v)
{
	float x = v.x, e;
	switch (op)
	{
	case 1: return v;
	case 2: return vec4(x == 0 ? 1.884467e19 : clamp(1.0 / x, -1.884467e19, 1.884467e19));
	case 3:
		x = 1.0 / x;
		return vec4(x > 0 ? clamp(x, 5.42101e-20, 1.884467e19) : clamp(x, -1.884467e19, -5.42101e-20));
	case 4: return vec4(x == 0 ? 1.884467e19 : min(inversesqrt(abs(x)), 1.884467e19));
	case 5: return vec4(exp2(floor(x)), fract(x), exp2(x), 1);
	case 6:
		if (x == 0) return vec4(-1e30, 1, -1e30, 1);
		e = floor(log2(abs(x)));
		return vec4(e, abs(x) / exp2(e), log2(abs(x)), 1);
	case 7: return vec4(1, max(x, 0), x > 0 ? pow(max(v.y, 0), clamp(v.w, -127.9961, 127.9961)) : 0, 1);
	}
	return vec4(0);
}

void masked_write(inout vec4 reg, uint mask, vec4 value)
{
	reg = mix(reg, value, notEqual(uvec4(mask) & uvec4(8, 4, 2, 1), uvec4(0)));
}

bool captured = false, reversed_rows = false;
float reversed_z = 0;

void execute_instruction(uvec4 instruction)
{
	uint bits = instruction.x;
	uint m = bits & 15, s = (bits >> 4) & 7, temp = (bits >> 20) & 15;
	vec4 a = read_operand(instruction.y);
	vec4 b = read_operand(instruction.z);
	vec4 d = read_operand(instruction.w);
#ifdef HALO_VULKAN
	/* The upper byte marks a model register or light slot, plus one. */
	if (pixel_lights && (instruction.y >> 24) != 0)
	{
		vec3 n = r[(instruction.y >> 24) - 1].xyz;
		world_normal = vec4(n, length(n));
	}
	if ((pixel_lights || vertex_lights) && (instruction.w >> 24) != 0)
		world_position = r[(instruction.w >> 24) - 1].xyz;
	if (vertex_lights && (instruction.z >> 24) != 0)
	{
		uint slot = (instruction.z >> 24) - 1;
		if ((lighting.y & (1u << slot)) != 0)
		{
			vec4 light = c[17 + slot * 3];
			vec3 delta = light.xyz - world_position;
			b.xyz *= max(1 - dot(delta, delta) * light.w, 0) * plasma_visibility(slot, world_position);
		}
	}
#endif
	/* Both units read the old registers before either writes. */
	vec4 product = mac(m, a, b, d);
	vec4 scalar = ilu(s, d);
#ifdef HALO_VULKAN
	/* NVIDIA GL contracts the particle fade v.w - distance * scale.
	   Preserve the factors across intervening writes to other lanes.
	   The short program's register numbers and masks are constants. */
	if (nvidia && (program_flags & 65535u) <= 48)
	{
		if (m == 3 && temp == fade_register && (bits >> 24) == 3 &&
			(instruction.y & 255) == temp && (instruction.y & 0x20000) != 0 &&
			((instruction.y >> 11) & 3) == 2 && ((instruction.w >> 11) & 3) == 3)
			product.z = fma(-fade_product.x, fade_product.y, d.z);
		if (m != 0 && m != 13 && (bits & (2u << 24)) != 0)
		{
			if (m == 2 && temp != 12)
			{
				fade_register = temp;
				fade_product = vec2(a.z, b.z);
			}
			else if (temp == fade_register) fade_register = 16;
		}
		if (s != 0 && (bits & (2u << 16)) != 0 && (m == 0 ? temp : 1) == fade_register)
			fade_register = 16;
	}
	/* NVIDIA GL rounds the model's reflection scale and offset once. */
	if (nvidia && (instruction.z & (1u << 18)) != 0)
		product = fma(b, c[15], d);
	/* GL rounds each colour accumulation once, including temporary
	   registers between the two point lights and the two distant lights.
	   Keep position and normal transforms on the invariant path. */
	uint source = instruction.z & 255;
	if (vertex_lights && m == 4 && ((instruction.z >> 24) != 0 || source == 32 + 24 || source == 32 + 26))
		product = fma(a, b, d);
#endif
	if ((bits & 0x80000000u) != 0)
	{
		uint row = (instruction.z & 255) - 32;
		vec4 delta = c[row + 1] - c[row];
		/* The mirror plane clips triangles here. Accumulate the reversed
		   row in the same order as the other position components. */
		reversed_z = mac(m, a, delta, vec4(0)).x;
		reversed_rows = true;
	}
	if (s == 3 && (instruction.w & 255) == 12)
	{
		clip_position = o[0];
		captured = true;
	}
	if (m == 13)
		address = int(clamp(floor(a.x + 0.001), -192, 192));
	else if (m != 0)
	{
		if (temp == 12) masked_write(o[0], bits >> 24, product);
		else masked_write(r[temp], bits >> 24, product);
	}
	if (s != 0)
	{
		if (m != 0) temp = 1;
		if (temp == 12) masked_write(o[0], bits >> 16, scalar);
		else masked_write(r[temp], bits >> 16, scalar);
	}
	bool from_ilu = (bits & 2048) != 0;
	if ((from_ilu ? s : m) != 0)
	{
		uint output_index = (bits >> 7) & 15;
		vec4 value = from_ilu ? scalar : product;
#ifdef HALO_VULKAN
		/* GL rounds colour and texture coordinate MADs once. Keep the
		temporary result separate for invariant position transforms. */
		if (!from_ilu && m == 4 && (output_index == 3 || output_index == 4 ||
			(output_index >= 9 && output_index <= 12)))
			value = fma(a, b, d);
#endif
		masked_write(o[output_index], bits >> 12, value);
	}
}

#ifdef HALO_VULKAN
/* Resolve short programs at pipeline creation. Longer programs use
the same instruction handler with operands from the uniform block. */
const uint length_hint = program_flags & 65535u;
#define FOUR(n) STEP(n,0) STEP(n,1) STEP(n,2) STEP(n,3)
#define PROGRAM FOUR(0) FOUR(4) FOUR(8) FOUR(12) FOUR(16) FOUR(20) \
	FOUR(24) FOUR(28) FOUR(32) FOUR(36) FOUR(40) FOUR(44)
#define STEP(n,i) WORDS(op##n##_##i, 1+4*(n+i))
PROGRAM
#undef STEP
#undef WORDS
#endif

void main()
{
	address = 0;
	for (int i = 0; i < 16; i++)
	{
		r[i] = vec4(0);
		o[i] = vec4(0, 0, 0, 1);
	}
	o[5] = o[6] = vec4(1);
	clip_position = attribute_register(0);
#ifdef HALO_VULKAN
	world_normal = vec4(0);
	world_position = vec3(0);
#endif
	if (control.x == 0)
	{
		o[3] = attribute_register(3);
		o[4] = attribute_register(4);
		for (int i = 0; i < 4; i++) o[9 + i] = attribute_register(uint(9 + i));
	}
#ifdef HALO_VULKAN
	if (length_hint <= 48)
	{
#define STEP(n,i) if (length_hint > n+i) execute_instruction(op##n##_##i);
		PROGRAM
#undef STEP
	}
	else
#endif
	{
		for (uint i = 0; i < control.x; i++) execute_instruction(code[i]);
	}
#ifdef HALO_VULKAN
	vec3 centre = vec3(0.5 + offset.w, 0.5, 0);
	if (captured)
		clip_position.xyz = (clip_position.xyz * c[58].xyz + (c[59].xyz + centre - offset.xyz) * clip_position.w) / scale.xyz;
	else if (control.x != 0)
		clip_position = vec4((o[0].xyz + centre - offset.xyz) / scale.xyz * o[0].w, o[0].w);
	if (control.z != 0)
	{
		clip_position.z = captured && reversed_rows ? (reversed_z * c[58].z +
			(scale.z - c[58].z - c[59].z + offset.z) * clip_position.w) / scale.z : clip_position.w - clip_position.z;
		clip_position.z += scale.w * clip_position.w;
	}
#else
	if (captured)
		clip_position.xyz = (clip_position.xyz * c[58].xyz +
			(c[59].xyz - vec3(127.5,63.5,0)) * clip_position.w) / vec3(128,-64,1);
	else if (control.x != 0)
		clip_position = vec4((o[0].xy + 0.5 - vec2(128,64)) / vec2(128,-64) * o[0].w, o[0].z * o[0].w, o[0].w);
	if (control.z != 0)
		clip_position.z = reversed_rows ? reversed_z * c[58].z +
			(1 - c[58].z - c[59].z) * clip_position.w : clip_position.w - clip_position.z;
#endif
	if (!(abs(clip_position.w) > 0)) clip_position = vec4(0, 0, 0, -1);
	gl_Position = control.y != 0 ? attribute_register(0) : clip_position;
#ifdef HALO_VULKAN
	if ((program_flags & (1u << 20)) != 0) world_position = attribute_register(0).xyz;
	/* Mesa's GL framebuffer includes the bottom edge. Move screen
	fans one exact raster step and track the shift for texture sampling.
	Strips move only connected endpoints past half a step. */
	bool fan = (program_flags & 65536u) != 0 && gl_Position.w == 1;
	bool edge = (program_flags & 131072u) != 0 && attribute_value[15].x < 0;
	edge_offset = 0;
	if ((fan || edge) && formats.w != 0 && gl_Position.w > 0)
	{
		float h = float(formats.w) * 0.5;
		float y = h - gl_Position.y / gl_Position.w * h;
		float centre_y = floor(y) + 0.5;
		if (fan ? y == centre_y : (centre_y == -attribute_value[15].x && abs(y - centre_y) <= 1.0 / 512.0))
		{
			gl_Position.y = (h - centre_y - (fan ? 1.0 / 256.0 : 0.002)) / h * gl_Position.w;
			if (fan) edge_offset = h - gl_Position.y * h - y;
		}
	}
#endif
	gl_PointSize = 1;
	diffuse = clamp(o[3], 0, 1);
	specular = clamp(o[4], 0, 1);
	for (int i = 0; i < 4; i++) texcoord[i] = o[9 + i];
	fog = o[5].xxxx;
}
