/*
NV2A_SPIRV.C

Write SPIR-V 1.0 directly from the decoded draw. The instruction numbers
and operand order follow the Khronos SPIR-V unified specification.
*/

/* ---------- headers */

#include "nv2a.h"

#include <string.h>

/* ---------- constants */

enum
{
	op_memory_model = 14, op_entry_point = 15, op_execution_mode = 16, op_capability = 17,
	op_type_void = 19, op_type_float = 22, op_type_vector = 23, op_type_image = 25,
	op_type_sampled_image = 27, op_type_struct = 30, op_type_pointer = 32, op_type_function = 33,
	op_function = 54, op_function_end = 56, op_variable = 59, op_load = 61, op_store = 62,
	op_decorate = 71, op_member_decorate = 72, op_vector_shuffle = 79,
	op_composite_construct = 80, op_composite_extract = 81, op_image_sample_implicit_lod = 87,
	op_fmul = 133, op_dot = 148, op_label = 248, op_return = 253
};

enum
{
	uniform_constant = 0, input = 1, output = 3, push_constant = 9,
	block = 2, built_in = 11, location = 30, binding = 33, descriptor_set = 34, offset = 35
};

/* (IDs are local to each module. The four row and dot IDs are consecutive.) */
enum
{
	main_id = 1, void_id, function_type, float_id, vec2, vec4, constants_type, constants_pointer,
	constants, parameters, uv_pointer, uv, coordinates, coordinate_pointer, uv_value, label,
	position_pointer, vertex, vertex_value, clip_pointer, clip, clip_value, row, dot = row + 4,
	image_type = dot + 4, sampler_type, sampler_pointer, texture, sampler, texel,
	colour_pointer, colour, tint, product, result, id_bound
};

/* ---------- macros */

#define EMIT(...) \
	do { \
		const uint32_t instruction[] = { __VA_ARGS__ }; \
		unsigned size = sizeof(instruction) / sizeof(instruction[0]); \
		if (size > limit - module->count) \
			return 0; \
		memcpy(module->words + module->count, instruction, sizeof(instruction)); \
		module->words[module->count] |= size << 16; \
		module->count += size; \
	} while (0)

/* ---------- private code */

static int write_module(
	const struct nv2a_program *program,
	struct spirv_module *module,
	unsigned limit,
	int fragment)
{
	uint32_t name = 0;
	unsigned i;

	module->words[0] = 0x07230203;
	module->words[1] = 0x00010000;
	module->words[2] = 0;
	module->words[3] = id_bound;
	module->words[4] = 0;
	module->count = 5;
	memcpy(&name, "main", sizeof(name));
	EMIT(op_capability, 1);
	EMIT(op_memory_model, 0, 1);
	if (fragment)
	{
		EMIT(op_entry_point, 4, main_id, name, 0, uv, colour);
		EMIT(op_execution_mode, main_id, 7);
		EMIT(op_decorate, texture, descriptor_set, 0);
		EMIT(op_decorate, texture, binding, 0);
		EMIT(op_decorate, colour, location, 0);
	}
	else
	{
		EMIT(op_entry_point, 0, main_id, name, 0, vertex, coordinates, clip, uv);
		EMIT(op_decorate, vertex, location, 0);
		EMIT(op_decorate, coordinates, location, 8);
		EMIT(op_decorate, clip, built_in, 0);
	}
	EMIT(op_decorate, uv, location, 0);
	EMIT(op_decorate, constants_type, block);
	for (i = 0; i < 5; i++)
		EMIT(op_member_decorate, constants_type, i, offset, i * 16);

	EMIT(op_type_void, void_id);
	EMIT(op_type_function, function_type, void_id);
	EMIT(op_type_float, float_id, 32);
	EMIT(op_type_vector, vec2, float_id, 2);
	EMIT(op_type_vector, vec4, float_id, 4);
	EMIT(op_type_struct, constants_type, vec4, vec4, vec4, vec4, vec4);
	EMIT(op_type_pointer, constants_pointer, push_constant, constants_type);
	EMIT(op_variable, constants_pointer, constants, push_constant);
	EMIT(op_type_pointer, uv_pointer, fragment ? input : output, vec2);
	EMIT(op_variable, uv_pointer, uv, fragment ? input : output);
	if (fragment)
	{
		EMIT(op_type_image, image_type, float_id, 1, 0, 0, 0, 1, 0);
		EMIT(op_type_sampled_image, sampler_type, image_type);
		EMIT(op_type_pointer, sampler_pointer, uniform_constant, sampler_type);
		EMIT(op_variable, sampler_pointer, texture, uniform_constant);
		EMIT(op_type_pointer, colour_pointer, output, vec4);
		EMIT(op_variable, colour_pointer, colour, output);
	}
	else
	{
		EMIT(op_type_pointer, position_pointer, input, vec4);
		EMIT(op_variable, position_pointer, vertex, input);
		EMIT(op_type_pointer, coordinate_pointer, input, vec2);
		EMIT(op_variable, coordinate_pointer, coordinates, input);
		EMIT(op_type_pointer, clip_pointer, output, vec4);
		EMIT(op_variable, clip_pointer, clip, output);
	}

	EMIT(op_function, void_id, main_id, 0, function_type);
	EMIT(op_label, label);
	EMIT(op_load, constants_type, parameters, constants);
	if (fragment)
	{
		EMIT(op_load, vec2, coordinates, uv);
		EMIT(op_load, sampler_type, sampler, texture);
		EMIT(op_image_sample_implicit_lod, vec4, texel, sampler, coordinates);
		if (program->modulate)
		{
			EMIT(op_composite_extract, vec4, tint, parameters, 4);
			EMIT(op_fmul, vec4, product, texel, tint);
			EMIT(op_vector_shuffle, vec4, result, product, texel, 0, 1, 2, 7);
		}
		EMIT(op_store, colour, program->modulate ? result : texel);
	}
	else
	{
		/* (the two-component vertex fetch supplies z = 0 and w = 1, so dot is DPH) */
		EMIT(op_load, vec4, vertex_value, vertex);
		for (i = 0; i < 4; i++)
		{
			EMIT(op_composite_extract, vec4, row + i, parameters, program->row[i]);
			EMIT(op_dot, float_id, dot + i, vertex_value, row + i);
		}
		EMIT(op_composite_construct, vec4, clip_value, dot, dot + 1, dot + 2, dot + 3);
		EMIT(op_store, clip, clip_value);
		EMIT(op_load, vec2, uv_value, coordinates);
		EMIT(op_store, uv, uv_value);
	}
	EMIT(op_return);
	EMIT(op_function_end);
	return 1;
}

/* ---------- public code */

int nv2a_translate(
	const struct nv2a_program *program,
	struct spirv_module *vertex_module,
	struct spirv_module *fragment_module,
	unsigned limit)
{
	unsigned i;

	vertex_module->count = fragment_module->count = 0;
	if (limit < 5 || limit > SPIRV_WORD_LIMIT || program->modulate > 1)
		return 0;
	for (i = 0; i < 4; i++)
		if (program->row[i] >= 4)
			return 0;
	if (!write_module(program, vertex_module, limit, 0) || !write_module(program, fragment_module, limit, 1))
	{
		vertex_module->count = fragment_module->count = 0;
		return 0;
	}
	return 1;
}
