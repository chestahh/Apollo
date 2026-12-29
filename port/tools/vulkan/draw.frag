#version 450
#ifdef HALO_VULKAN
#extension GL_EXT_samplerless_texture_functions : require
#extension GL_EXT_control_flow_attributes : require
#endif
#define VARYING in
#include "draw.glsl"

#ifdef HALO_VULKAN
/* The live pipeline knows the NV2A program. Keep changing colours,
matrices and texture sizes in the uniform block. IDs follow draw_state
from modes through the last combiner, in order. */
layout(constant_id=0) const uint features = 0;
const bool llvmpipe = (features & 8192u) != 0;
const bool nvidia = (features & (1u << 22)) != 0;
layout(constant_id=1) const uint modes = 0;
WORDS(operation, 2)
WORDS(mapping_flags, 6)
WORDS(stage0, 10)
WORDS(stage1, 14)
WORDS(stage2, 18)
WORDS(stage3, 22)
WORDS(stage4, 26)
WORDS(stage5, 30)
WORDS(stage6, 34)
WORDS(stage7, 38)
#undef WORDS

layout(binding=0) uniform sampler2D images[4];
layout(binding=1) uniform sampler3D volumes[4];
layout(binding=2) uniform samplerCube cubes[4];
layout(binding=5) uniform textureCube shadow_depth[2];
layout(binding=6) uniform texture2D maps[6];
const uint receiver = (features >> 25) & 3u;
const bool spots = (features & (1u << 29)) != 0;
const bool test_shadow = (features & (1u << 30)) != 0;
#else
layout(constant_id=0) const bool llvmpipe = false;
#define operation pixel
#define mapping_flags flags
#define modes control.w
layout(binding=0) uniform sampler2D surface;
layout(binding=1) uniform sampler3D volume;
layout(binding=2) uniform samplerCube environment;
#endif
layout(location=0) out vec4 colour;

/* Register numbers are the PS input bytes' low nibbles. */
vec4 reg[16];
vec4 dots;

vec4 signed_bytes(vec4 x)
{
	vec4 bytes = floor(x * 255 + 0.5);
	return mix(bytes, bytes - 256, greaterThanEqual(bytes, vec4(128))) / 127;
}

vec4 stage_input(int i)
{
	uint source = i == 3 ? (operation.w >> 20) & 3 : i == 2 ? (operation.w >> 16) & 1 : 0;
	return reg[8 + source];
}

#include "dot.glsl"

float stage_dot(int i)
{
	vec4 v = stage_input(i);
	uint mapping = (mapping_flags.x >> (4 * (i - 1))) & 7;
#ifdef HALO_VULKAN
	/* NVIDIA GL rounds the signed components after the
	   subtraction, then scales each product as it accumulates the normal.
	   Reassociating the scale moves water reflections across cube texels. */
	if (mapping == 1 && nvidia)
	{
		vec3 normal = fma(v.xyz, vec3(255), vec3(-128));
		precise vec3 p = fma(texcoord[i].xyz, normal, vec3(0));
		const float scale = 1.0 / 127;
		return fma(p.z, scale, fma(p.y, scale, p.x * scale));
	}
#endif
	if (mapping == 1) v = (v * 255 - 128) / 127;
	else if (mapping == 3) v = signed_bytes(v);
	else if (mapping != 0) v = v * 2 - 1;
	return dot3(texcoord[i].xyz, v.xyz);
}

/* Linear 2D textures use texel coordinates. Scale the final sample
position, after projection, a bump offset or a dependent lookup. */
vec2 sample_position(int i, vec2 position)
{
#ifdef HALO_VULKAN
	return position * uv_scale[i].xy;
#else
	return position;
#endif
}

vec4 texture_stage(int i, uint mode)
{
#ifdef HALO_VULKAN
#define surface images[i]
#define volume volumes[i]
#define environment cubes[i]
#define textureLod(s,coord,lod) texture(s,coord)
#endif
	vec4 uv = texcoord[i];
#ifdef HALO_VULKAN
	/* The bottom-edge rule changes coverage, but the fan still
	samples at the original pixel centre. */
	if (llvmpipe && formats.w != 0) uv += dFdy(uv) * edge_offset;
#endif
	float w = uv.w;
#ifdef HALO_VULKAN
	if ((features & (256u << i)) != 0) w = 1;
#endif
	vec3 p = uv.xyz / (w != 0 ? w : 1);
	if (mode == 1)
	{
		p.xy = sample_position(i, p.xy);
		vec4 value;
#ifdef HALO_VULKAN
		uint repeat_axes = (features >> (14 + 2*i)) & 3u;
		if (repeat_axes != 0)
		{
			/* Adding one to a negative coordinate can round onto
			   a subtexel tie. Preserve the side of the tie. */
			precise vec2 wrapped = p.xy + 1;
			precise vec2 lost = p.xy - (wrapped - 1);
			vec2 adjusted = p.xy + sign(lost) * exp2(-24.0);
			bvec2 axes = notEqual(uvec2(repeat_axes) & uvec2(1,2), uvec2(0));
			vec2 subtexel = wrapped * vec2(textureSize(surface, 0)) * 512;
			vec2 uv = mix(p.xy, adjusted, equal(fract(subtexel), vec2(0)));
			uv = mix(p.xy, uv, lessThan(abs(p.xy+0.25), vec2(0.25)));
			p.xy = mix(p.xy, uv, axes);
		}
#endif
		value = textureLod(surface, p.xy, 0);
#ifdef HALO_VULKAN
		if ((features & (16u << i)) != 0)
		{
			vec2 edge = min(p.xy, 1 - p.xy) * vec2(textureSize(surface, 0));
			vec2 outside = clamp(0.5 - edge, 0, 1) * uv_scale[i].zw;
			float weight = outside.x + (1 - outside.x) * outside.y;
			value += weight * unpackUnorm4x8(border_colour[i]).bgra;
		}
		if (i == 0 && (features & 1) != 0) value = value.aaar;
		if (i == 0 && (features & 4) != 0)
		{
			ivec2 size = textureSize(images[0], 0);
			ivec2 pixel = clamp(ivec2(floor(p.xy * vec2(size))), ivec2(0), size - 1);
			float threshold = texelFetch(images[0], pixel, 0).r;
			if (threshold > 0) value.rb = vec2(threshold);
		}
#endif
		return value;
	}
	if (mode == 2)
	{
		vec4 value = textureLod(volume, p, 0);
#ifdef HALO_VULKAN
		if ((features & (16u << i)) != 0)
		{
			vec3 edge = min(p, 1 - p) * vec3(textureSize(volume, 0));
			vec3 inside = 1 - clamp(0.5 - edge, 0, 1) * uv_scale[i].xyz;
			value += (1 - inside.x * inside.y * inside.z) * unpackUnorm4x8(border_colour[i]).bgra;
		}
#endif
		return value;
	}
	if (mode == 3) return textureLod(environment, uv.xyz, 0);
	if (mode == 4) return clamp(uv, 0, 1);
	if (mode == 5)
	{
		for (int j = 0; j < 4; j++)
			if ((uv[j] >= 0) == ((mapping_flags.y & (1 << (4*i+j))) != 0)) discard;
	}
	if (mode == 6 || mode == 7)
	{
		vec4 previous = reg[7 + i];
		vec2 offset = mat2(bump[i].xy, bump[i].zw) * signed_bytes(previous).xy;
		vec4 value = textureLod(surface, sample_position(i, uv.xy + offset), 0);
		if (mode == 7)
			value.rgb *= clamp(luminance[i].x * previous.b + luminance[i].y, 0, 1);
		return value;
	}
	if (mode == 15 || mode == 16)
	{
		vec4 source = stage_input(i);
		return textureLod(surface, sample_position(i, mode == 15 ? source.ar : source.gb), 0);
	}
	if (mode >= 9 && i > 0)
	{
		dots[i] = stage_dot(i);
		if (mode == 9) return textureLod(surface, sample_position(i, vec2(dots[i-1], dots[i])), 0);
#if !defined(HALO_VULKAN) || defined(REPLACE_DEPTH)
		if (mode == 10)
		{
			float z = dots[i] > 0 ? clamp(dots[i-1] / dots[i] / 16777215, 0, 1) : 1;
			gl_FragDepth = control.z != 0 ? 1 - z : z;
		}
#endif
		if (mode == 11) dots.w = stage_dot(3);
		if (mode == 11 || mode == 14) return textureLod(environment, dots.yzw, 0);
		if (mode == 13) return textureLod(volume, dots.yzw, 0);
		if (mode == 12 || mode == 18)
		{
			vec3 n = dots.yzw;
			vec3 e = mode == 12 ? vec3(texcoord[1].w, texcoord[2].w, texcoord[3].w) : c0[0].xyz;
			precise vec3 reflected = 2*n*dot3(n,e)/max(dot3(n,n),1e-20) - e;
			return textureLod(environment, reflected, 0);
		}
	}
	return vec4(0);
}

#ifdef HALO_VULKAN
#undef textureLod
#undef surface
#undef volume
#undef environment
#endif

vec3 channel(uint field, bool alpha)
{
	vec4 v = reg[field & 15];
	if ((field & 16) != 0) return v.aaa;
	return alpha ? v.bbb : v.rgb;
}

vec3 operand(uint field, bool alpha)
{
	vec3 v = channel(field, alpha);
	vec3 positive = max(v, 0);
	switch ((field >> 5) & 7)
	{
	case 0: return positive;
	case 1: return 1 - clamp(v, 0, 1);
	case 2: return positive * 2 - 1;
	case 3: return 1 - positive * 2;
	case 4: return positive - 0.5;
	case 5: return 0.5 - positive;
	case 6: return v;
	}
	return -v;
}

mat3 combine(uint inputs, uint outputs, bool alpha)
{
	vec3 a = operand(inputs >> 24, alpha);
	vec3 b = operand(inputs >> 16, alpha);
	vec3 c = operand(inputs >> 8, alpha);
	vec3 d = operand(inputs, alpha);
	uint bits = outputs >> 12;
	vec3 ab = !alpha && (bits & 2) != 0 ? vec3(dot3(a,b)) : a*b;
	vec3 cd = !alpha && (bits & 1) != 0 ? vec3(dot3(c,d)) : c*d;
	bool mux = (operation.x & 256) != 0 ? reg[12].a >= 0.5 : (int(reg[12].a * 255 + 0.5) & 1) != 0;
	mat3 result = mat3(ab, cd, (bits & 4) != 0 ? (mux ? cd : ab) : ab + cd);
#ifdef HALO_VULKAN
	/* On llvmpipe, GL factors a common multiplier before rounding.
	   Summing the products instead changes half-way alpha values in water. */
	uint weight = (inputs >> 8) & 255;
	if (llvmpipe && (bits & 7) == 0 && (inputs >> 24) == weight)
		result[2] = a * (b + d);
	/* NVIDIA GL rounds the reflection before adding the diffuse
	   product. The scope blur weights its third sample the same way. */
	bool sum = nvidia && !alpha && (bits & 7) == 0;
	if (sum && ((receiver == 3 && inputs == 0x08040b1du) || inputs == 0xcc118b11u))
	{
		precise vec3 weighted = fma(a, b, cd);
		result[2] = weighted;
	}
	/* In the scope blur, GL subtracts the first half bias after
	   adding the two samples and rounds the unblurred term first. */
	if (sum && inputs == 0x89208a20u)
	{
		precise vec3 biased = (max(reg[9].rgb, 0) + c) - 0.5;
		result[2] = biased;
	}
	/* NVIDIA GL forms the ground detail term (1 - weight) * b
	   with one rounding. The scope uses a different weight for ab. */
	if (sum && (inputs == 0x380a1809u || inputs == 0x3809180cu))
	{
		precise vec3 first = inputs == 0x380a1809u ? fma(-min(c, 1), b, b) : ab;
		precise vec3 weighted = fma(c, d, first);
		result[2] = weighted;
	}
	/* NVIDIA GL rounds the weighted difference first when blending
	   detail maps or applying the model's colour mask. */
	bool detail = sum && (inputs == 0x3a0a1a09u || inputs == 0x3c201c01u);
	if (nvidia && (alpha || detail) && (bits & 4) == 0 && weight < 32 && (inputs >> 24) == (weight | 32))
	{
		precise vec3 delta = c * (d - b);
		result[2] = b + delta;
	}
#endif
	for (int i = 0; i < 3; i++)
	{
		switch (bits & 56)
		{
		case 8: result[i] -= 0.5; break;
		case 16: result[i] *= 2; break;
		case 24: result[i] = result[i] * 2 - 1; break;
		case 32: result[i] *= 4; break;
		case 48: result[i] *= 0.5; break;
		}
		result[i] = clamp(result[i], -1, 1);
	}
	return result;
}

void write_registers(mat3 values, uint outputs, bool alpha)
{
	for (int i = 0; i < 3; i++)
	{
		uint index = (outputs >> (i == 0 ? 4 : i == 1 ? 0 : 8)) & 15;
		if (index == 0) continue;
		if (!alpha) reg[index].rgb = values[i];
		if (alpha || (i < 2 && (outputs & (0x80000 >> i)) != 0))
			reg[index].a = values[i].b;
	}
}

vec3 final_input(uint field)
{
	vec3 v = clamp(channel(field, false), 0, 1);
	return (field & 32) != 0 ? 1 - v : v;
}

void sample_stage(int i)
{
	uint mode = (modes >> (5 * i)) & 31;
	if (mode == 0) return;
	vec4 value = texture_stage(i, mode);
	uvec4 bits = (uvec4(mapping_flags.z) >> (4 * i)) & uvec4(2,4,8,1);
	reg[8+i] = mix(value, signed_bytes(value), notEqual(bits, uvec4(0)));
	if ((mapping_flags.w & (1 << i)) != 0 && reg[8+i].a == 0) discard;
}

void run_combiner(uint i, uvec4 stage)
{
	reg[1] = c0[(operation.x & 0x1000) != 0 ? i : 0];
	reg[2] = c1[(operation.x & 0x10000) != 0 ? i : 0];
	mat3 rgb = combine(stage.x, stage.y, false);
	mat3 alpha = combine(stage.z, stage.w, true);
	write_registers(rgb, stage.y, false);
	write_registers(alpha, stage.w, true);
}

#ifdef HALO_VULKAN
const uint model_lights = (features >> 23) & 3u;
#include "local_shadow.glsl"

/* NVIDIA GL fuses the normal's dot product in X, Y, Z order but
rounds each distant light's colour before adding ambient light. */
float distant_facing(vec3 n, vec3 direction)
{
	if (nvidia && receiver == 3 && (lighting.w & 15) != 0)
		return fma(n.z, direction.z, fma(n.y, direction.y, n.x * direction.x));
	return dot(n, direction);
}

/* Match the model programs' c[-82] translucency, c[-79..-74]
point lights and c[-73..-69] distant and ambient light. */
vec3 model_lighting()
{
	vec3 n = world_normal.xyz * (world_normal.w * inversesqrt(max(dot(world_normal.xyz, world_normal.xyz), 1.0e-24)));
	float facing = distant_facing(n, -c[23].xyz);
	vec2 distant = vec2(1);
	if (receiver == 3)
		for (uint i = 0; i < 2; i++)
			if ((lighting.w & (4u << i)) != 0)
				distant[i] = environment_visibility(maps[i], environment_frame[i], world_position);
	vec4 sunlight = vec4(0);
	if (receiver == 3 && (lighting.w & 16) != 0) sunlight = sun_light(world_position, n, false, 0);
	float first = max(max(facing, -facing * c[14].z), 0);
	float second = max(distant_facing(n, -c[25].xyz), 0);
	vec3 light;
	if (nvidia && receiver == 3 && (lighting.w & 15) != 0)
	{
		precise vec3 base = c[27].xyz + first * c[24].xyz * distant.x * (1 - sunlight.a)
			+ second * c[26].xyz * distant.y * (1 - sunlight.a);
		light = base;
	}
	else light = c[27].xyz + first * c[24].xyz * distant.x * (1 - sunlight.a)
		+ second * c[26].xyz * distant.y * (1 - sunlight.a);
	if (spots && (spot_mask & 3) != 0) light *= fixture_visibility(world_position, n, false);
	light += sunlight.rgb;
	float beam = spots && spot_flash_slots != 0 ? beam_visibility(world_position) : 1;
	if (model_lights == 2)
		for (uint i = 0; i < 2; i++)
		{
			uint first = 17 + 3 * i;
			vec3 delta = c[first].xyz - world_position;
			float distance_squared = dot(delta, delta);
			vec3 l = delta * inversesqrt(max(distance_squared, 1.0e-12));
			float intensity = max(1 - distance_squared * c[first].w, 0);
			if ((lighting.y & (1u << i)) != 0)
				intensity = intensity * intensity * plasma_visibility(i, world_position);
			float cone = clamp(dot(l, -c[first+1].xyz) * c[first+1].w + c[first+2].w, 0, 1);
			float strength = intensity * clamp(dot(l, n), 0, 1);
			if (spots && (spot_flash_slots & (1 << i)) != 0) strength *= beam;
			if (receiver == 3 && (lighting.w & (1u << i)) != 0)
				strength *= local_visibility(shadow_depth[i], light_position[i], world_position - light_position[i].xyz,
					strength != 0 && cone != 0);
			light += strength * cone * c[first+2].xyz;
		}
	return clamp(light, 0, 1);
}
#endif

void shade()
{
#if !defined(HALO_VULKAN) || defined(REPLACE_DEPTH)
	gl_FragDepth = gl_FragCoord.z;
#endif
#ifndef HALO_VULKAN
	if (control.y != 0)
	{
		int stripe = int(gl_FragCoord.x) / 32;
		vec4 value = stripe == 0 ? diffuse : stripe == 1 ? specular :
			stripe == 6 ? clip_position : stripe == 7 ? fog : texcoord[stripe-2];
		colour = value * 0.25 + 0.5;
		return;
	}
#endif
	for (int i = 0; i < 16; i++) reg[i] = vec4(0);
	dots = vec4(0);
	reg[3].a = 1;
#ifdef HALO_VULKAN
	/* An inverted fog input must read zero with fog disabled, even
	   when the vertex program wrote a distance for the beam. */
	float factor = fog.x;
	if (fog_colour.w == 0) factor = 1;
	else if (fog_colour.w == 1) factor = exp(-fog_parameters.z * fog.x);
	else if (fog_colour.w == 2) factor = exp(-fog_parameters.z * fog_parameters.z * fog.x * fog.x);
	else if (fog_colour.w == 3)
		factor = (fog_parameters.y - fog.x) / max(fog_parameters.y - fog_parameters.x, 1.e-6);
	reg[3] = vec4(fog_colour.rgb, clamp(factor, 0, 1));
#endif
	reg[4] = diffuse;
	reg[5] = specular;
	/* Sample the material before the sun's per-fragment branches.
	   Foliage alpha needs the original quad for its mip gradients. */
	sample_stage(0);
	sample_stage(1);
	sample_stage(2);
	sample_stage(3);
#ifdef HALO_VULKAN
	if (model_lights != 0) reg[4].rgb = model_lighting();
	if ((receiver == 1 && !test_shadow) || receiver == 2)
	{
		vec3 delta = (texcoord[receiver].xyz - vec3(0.5)) * shadow_extent.x;
		bool lit = any(notEqual(reg[8 + receiver], vec4(0)));
		if (test_shadow) lit = lit && reg[11].b > 0.5 && any(greaterThan(reg[9].rgb, vec3(0)));
		reg[8 + receiver] *= local_visibility(shadow_depth[0], light_position[0], delta, lit);
	}
#endif
	reg[12].a = reg[8].a;
#ifdef HALO_VULKAN
	uint count = operation.x & 255;
	if (count > 0) run_combiner(0, stage0);
	if (count > 1) run_combiner(1, stage1);
	if (count > 2) run_combiner(2, stage2);
	if (count > 3) run_combiner(3, stage3);
	if (receiver == 1 && test_shadow)
	{
		/* Stage 5 sums three copies of the squared highlight times
		   the attenuation. Match GL's rounding margin and keep the
		   derivatives ahead of the discard. */
		float highlight = max(reg[13].a, 0);
		float scale = stage4.y == 0x210cdu ? 4 : 2;
		float bound = min(1, dot(vec3(max(reg[12].a, 0)), max(reg[9].rgb, vec3(0))) * scale);
		bool skip = 3.001 * bound * highlight * highlight * 255 < float(alpha_test.z) + 0.5;
		vec3 delta = (texcoord[1].xyz - vec3(0.5)) * shadow_extent.x;
		reg[9] *= local_visibility(shadow_depth[0], light_position[0], delta, !skip);
		if (skip) discard;
	}
	if (count > 4) run_combiner(4, stage4);
	if (count > 5) run_combiner(5, stage5);
	if (count > 6) run_combiner(6, stage6);
	if (count > 7) run_combiner(7, stage7);
#else
	for (uint i = 0; i < (operation.x & 255); i++)
		run_combiner(i, combiner[i]);
#endif
	uint abcd = operation.y, efg = operation.z;
	if ((abcd | efg) == 0)
	{
		colour = reg[12];
		return;
	}
	reg[1] = final_colour[0];
	reg[2] = final_colour[1];
	reg[15].rgb = final_input(efg >> 24) * final_input(efg >> 16);
	reg[14].rgb = final_input(5 | ((efg >> 1) & 32)) + final_input(12 | (efg & 32));
	if ((efg & 128) != 0) reg[14] = clamp(reg[14], 0, 1);
	vec3 a = final_input(abcd >> 24);
	colour.rgb = a * final_input(abcd >> 16) + (1-a) * final_input(abcd >> 8) + final_input(abcd);
	colour.a = final_input(efg >> 8).b;
}

#ifdef HALO_VULKAN
/* Each linear tap combines adjacent texels with the weights of
the Xbox shadow filter. A half-scale pass only averages the centre. */
vec3 shadow_blur()
{
	vec2 uv = gl_FragCoord.xy * uv_scale[0].xy;
	float width = 2.0 * uv_scale[1].z;
	vec3 sum = texture(images[0], uv).rgb * width;
	for (int pair = 0; pair < int(uv_scale[1].z); pair++)
	{
		float step1 = float(2 * pair + 1);
		float weight1 = width - step1;
		float weight2 = max(weight1 - 1.0, 0.0);
		float weight = weight1 + weight2;
		vec2 delta = uv_scale[1].xy * (step1 + weight2 / weight);
		sum += (texture(images[0], uv + delta).rgb + texture(images[0], uv - delta).rgb) * weight;
	}
	return sum / (width * width);
}
#endif

void main()
{
#ifdef HALO_VULKAN
	if ((features & 4096u) != 0)
	{
		colour = vec4(shadow_blur(), 1);
		return;
	}
#endif
	shade();
#ifdef HALO_VULKAN
	if (spots && receiver == 0) colour.rgb *= beam_visibility(world_position);
	if ((features & 2) != 0) colour.a = mix(1, colour.a, reg[8].g);
	colour = clamp(colour, 0, 1);
	if ((features & 8) != 0)
	{
		uint a = uint(colour.a * 255 + 0.5);
		uint bit = a < alpha_test.z ? 1 : a == alpha_test.z ? 2 : 4;
		if ((alpha_test.y & bit) == 0) discard;
	}
#endif
}
