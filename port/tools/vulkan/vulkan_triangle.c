/*
VULKAN_TRIANGLE.C

The triangle and depth checks share one indexed vertex stream. The first vertex is
outside the triangle so skipping the index buffer changes coverage.
*/

/* ---------- headers */

#include "vulkan_target.h"

#include <stddef.h>
#include <stdlib.h>
#include <string.h>

/* ---------- structures */

struct layer_constants
{
	float colour[4];
	float bounds[4];
	float depth;
};

/* ---------- private variables */

static PFN_vkCreateShaderModule vkCreateShaderModule;
static PFN_vkDestroyShaderModule vkDestroyShaderModule;
static PFN_vkCreatePipelineLayout vkCreatePipelineLayout;
static PFN_vkDestroyPipelineLayout vkDestroyPipelineLayout;
static PFN_vkCreateGraphicsPipelines vkCreateGraphicsPipelines;
static PFN_vkDestroyPipeline vkDestroyPipeline;
static PFN_vkFlushMappedMemoryRanges vkFlushMappedMemoryRanges;
static PFN_vkCmdCopyBuffer vkCmdCopyBuffer;
static PFN_vkCmdPipelineBarrier2 vkCmdPipelineBarrier2;
static PFN_vkCmdBindPipeline vkCmdBindPipeline;
static PFN_vkCmdBindVertexBuffers vkCmdBindVertexBuffers;
static PFN_vkCmdBindIndexBuffer vkCmdBindIndexBuffer;
static PFN_vkCmdDraw vkCmdDraw;
static PFN_vkCmdDrawIndexed vkCmdDrawIndexed;
static PFN_vkCmdSetDepthCompareOp vkCmdSetDepthCompareOp;
static PFN_vkCmdSetViewport vkCmdSetViewport;
static PFN_vkCmdSetScissor vkCmdSetScissor;
static PFN_vkCmdSetStencilOp vkCmdSetStencilOp;
static PFN_vkCmdSetStencilReference vkCmdSetStencilReference;
static PFN_vkCmdPushConstants vkCmdPushConstants;

/* ---------- private code */

static int create_module(
	VkDevice device,
	const uint32_t *words,
	unsigned bytes,
	VkShaderModule *module)
{
	VkShaderModuleCreateInfo info = {0};
	VkShaderModule handle;

	info.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
	info.codeSize = bytes;
	info.pCode = words;
	if (!vulkan_success("vkCreateShaderModule", vkCreateShaderModule(device, &info, NULL, &handle)))
		return 0;
	*module = handle;
	return 1;
}

static int load_shader(
	VkDevice device,
	const char *path,
	VkShaderModule *module)
{
	FILE *file;
	long size;
	uint32_t *words = NULL;
	int success = 0;

	file = fopen(path, "rb");
	if (!file)
	{
		perror(path);
		return 0;
	}
	if (fseek(file, 0, SEEK_END) || (size = ftell(file)) < 20 || size > 65536 ||
		size % 4 || fseek(file, 0, SEEK_SET))
		goto done;
	words = malloc(size);
	if (!words || fread(words, 1, size, file) != (size_t)size || words[0] != 0x07230203)
		goto done;
	success = create_module(device, words, size, module);

done:
	if (!success)
		fprintf(stderr, "Cannot load shader %s\n", path);
	free(words);
	fclose(file);
	return success;
}

static int create_pipeline(
	struct vulkan_probe *probe,
	VkShaderModule vertex,
	VkShaderModule fragment,
	enum draw_topology topology)
{
	VkPipelineShaderStageCreateInfo stages[2] = {0};
	VkSpecializationMapEntry entry = {0, 0, sizeof(VkBool32)};
	VkBool32 reverse_dot_order = probe->driver == VK_DRIVER_ID_MESA_LLVMPIPE;
	VkSpecializationInfo specialization = {1, &entry, sizeof(reverse_dot_order), &reverse_dot_order};
	VkVertexInputBindingDescription binding = {0};
	VkVertexInputAttributeDescription attributes[DRAW_ATTRIBUTES] = {0};
	VkPipelineVertexInputStateCreateInfo input = {0};
	VkPipelineInputAssemblyStateCreateInfo assembly = {0};
	VkPipelineViewportStateCreateInfo viewport_state = {0};
	VkViewport viewport = {0};
	VkRect2D scissor = {0};
	VkPipelineRasterizationLineStateCreateInfoEXT lines = {0};
	VkPipelineRasterizationStateCreateInfo raster = {0};
	VkPipelineMultisampleStateCreateInfo samples = {0};
	VkPipelineDepthStencilStateCreateInfo depth = {0};
	VkPipelineColorBlendAttachmentState attachment = {0};
	VkPipelineColorBlendStateCreateInfo blend = {0};
	VkPipelineRenderingCreateInfo rendering = {0};
	VkGraphicsPipelineCreateInfo info = {0};
	VkFormat format = COLOUR_FORMAT;
	VkPipelineDynamicStateCreateInfo dynamic = {0};
	VkDynamicState states[] = {
		VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR,
		VK_DYNAMIC_STATE_STENCIL_OP, VK_DYNAMIC_STATE_STENCIL_REFERENCE
	};

	stages[0].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
	stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
	stages[0].module = vertex;
	stages[0].pName = "main";
	stages[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
	stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
	stages[1].module = fragment;
	stages[1].pName = "main";

	binding.stride = sizeof(struct triangle_vertex);
	binding.inputRate = VK_VERTEX_INPUT_RATE_VERTEX;
	attributes[0].format = VK_FORMAT_R32G32_SFLOAT;
	attributes[1].location = 1;
	attributes[1].format = VK_FORMAT_R8G8B8A8_UNORM;
	attributes[1].offset = offsetof(struct triangle_vertex, colour);
	input.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;
	input.vertexBindingDescriptionCount = 1;
	input.pVertexBindingDescriptions = &binding;
	input.vertexAttributeDescriptionCount = 2;
	input.pVertexAttributeDescriptions = attributes;
	assembly.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
	assembly.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
	viewport.width = TARGET_WIDTH;
	viewport.height = TARGET_HEIGHT;
	if (probe->texture_layout)
	{
		attributes[1].location = 8;
		attributes[1].format = VK_FORMAT_R8G8_UNORM;
		viewport.y = TARGET_HEIGHT;
		viewport.height = -viewport.height;
	}
	if (probe->draws)
	{
		unsigned i;

		stages[1].pSpecializationInfo = &specialization;
		binding.stride = sizeof(struct draw_vertex);
		input.vertexAttributeDescriptionCount = DRAW_ATTRIBUTES;
		for (i = 0; i < DRAW_ATTRIBUTES; i++)
		{
			attributes[i].location = i;
			attributes[i].format = VK_FORMAT_R32G32B32A32_SFLOAT;
			attributes[i].offset = i * 4 * sizeof(float);
		}
		if (topology == draw_points)
			assembly.topology = VK_PRIMITIVE_TOPOLOGY_POINT_LIST;
		if (topology == draw_lines)
		{
			assembly.topology = VK_PRIMITIVE_TOPOLOGY_LINE_LIST;
			lines.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_LINE_STATE_CREATE_INFO_EXT;
			lines.lineRasterizationMode = VK_LINE_RASTERIZATION_MODE_BRESENHAM_EXT;
			raster.pNext = &lines;
			/* (break exact endpoint ties to the upper left. In particular,
			   a descending line and its reverse must keep opposite ends.) */
			viewport.x = -1.0f / 64;
			viewport.y -= 1.0f / 128;
		}
		depth.depthTestEnable = depth.depthWriteEnable = VK_TRUE;
		states[0] = VK_DYNAMIC_STATE_DEPTH_COMPARE_OP;
		dynamic.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO;
		dynamic.dynamicStateCount = 1;
		dynamic.pDynamicStates = states;
		info.pDynamicState = &dynamic;
	}
	viewport.maxDepth = 1.0f;
	scissor.extent.width = TARGET_WIDTH;
	scissor.extent.height = TARGET_HEIGHT;
	viewport_state.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
	viewport_state.viewportCount = 1;
	viewport_state.pViewports = &viewport;
	viewport_state.scissorCount = 1;
	viewport_state.pScissors = &scissor;
	raster.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
	raster.polygonMode = VK_POLYGON_MODE_FILL;
	raster.cullMode = VK_CULL_MODE_NONE;
	raster.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
	raster.lineWidth = 1.0f;
	samples.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
	samples.rasterizationSamples = probe->samples;
	depth.sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO;
	if (probe->mode == probe_depth)
	{
		input.vertexAttributeDescriptionCount = 1;
		depth.depthTestEnable = VK_TRUE;
		depth.depthWriteEnable = VK_TRUE;
		depth.depthCompareOp = probe->reversed ? VK_COMPARE_OP_GREATER : VK_COMPARE_OP_LESS;
		depth.stencilTestEnable = VK_TRUE;
		depth.front.compareMask = 0xff;
		depth.front.writeMask = 0xff;
		depth.back = depth.front;
		dynamic.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO;
		dynamic.dynamicStateCount = sizeof(states) / sizeof(states[0]);
		dynamic.pDynamicStates = states;
		info.pDynamicState = &dynamic;
	}
	attachment.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
		VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
	blend.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
	blend.attachmentCount = 1;
	blend.pAttachments = &attachment;
	rendering.sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO;
	rendering.colorAttachmentCount = 1;
	rendering.pColorAttachmentFormats = &format;
	rendering.depthAttachmentFormat = probe->depth_format;
	rendering.stencilAttachmentFormat = probe->depth_format;
	info.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
	info.pNext = &rendering;
	info.stageCount = 2;
	info.pStages = stages;
	info.pVertexInputState = &input;
	info.pInputAssemblyState = &assembly;
	info.pViewportState = &viewport_state;
	info.pRasterizationState = &raster;
	info.pMultisampleState = &samples;
	info.pDepthStencilState = &depth;
	info.pColorBlendState = &blend;
	info.layout = probe->layout;
	return vulkan_success("vkCreateGraphicsPipelines", vkCreateGraphicsPipelines(probe->device,
		VK_NULL_HANDLE, 1, &info, NULL, probe->draws ? &probe->draws->pipeline[topology] : &probe->pipeline));
}

/* (one device, layout, vertex declaration and set of attachment formats per run.
   Only the decoded shader pair varies. A hit skips translation and pipeline creation.) */
static int select_pipeline(
	struct vulkan_probe *probe,
	const struct nv2a_program *program)
{
	struct spirv_module vertex_code, fragment_code;
	VkShaderModule vertex = VK_NULL_HANDLE, fragment = VK_NULL_HANDLE;
	struct nv2a_pipeline *entry;
	unsigned i;
	int success;

	for (i = 0; i < probe->misses; i++)
	{
		entry = &probe->pipelines[i];
		if (program->modulate == entry->program.modulate &&
			!memcmp(program->row, entry->program.row, sizeof(program->row)))
		{
			probe->pipeline = entry->pipeline;
			probe->hits++;
			return 1;
		}
	}
	if (probe->misses >= MAX_DRAW_PROGRAMS ||
		!nv2a_translate(program, &vertex_code, &fragment_code, SPIRV_WORD_LIMIT))
	{
		fprintf(stderr, "Cannot translate NV2A draw %u, modulate %u\n", probe->misses, program->modulate);
		return 0;
	}
	success = create_module(probe->device, vertex_code.words, vertex_code.count * sizeof(uint32_t), &vertex) &&
		create_module(probe->device, fragment_code.words, fragment_code.count * sizeof(uint32_t), &fragment) &&
		create_pipeline(probe, vertex, fragment, draw_triangles);
	vkDestroyShaderModule(probe->device, fragment, NULL);
	vkDestroyShaderModule(probe->device, vertex, NULL);
	if (success)
	{
		entry = &probe->pipelines[probe->misses++];
		entry->program = *program;
		entry->pipeline = probe->pipeline;
	}
	return success;
}

/* ---------- public code */

int vulkan_create_triangle(
	struct vulkan_probe *probe)
{
	VkPipelineLayoutCreateInfo info = {0};
	VkPipelineLayout layout;
	VkPushConstantRange range = {0};
	const char *path = "build/vulkan/triangle.vert.spv";
	const char *pixel = "build/vulkan/triangle.frag.spv";
	VkShaderModule vertex = VK_NULL_HANDLE, fragment = VK_NULL_HANDLE;
	int success;

	LOAD_DEVICE(vkCreateShaderModule, vkCreateShaderModule);
	LOAD_DEVICE(vkDestroyShaderModule, vkDestroyShaderModule);
	LOAD_DEVICE(vkCreatePipelineLayout, vkCreatePipelineLayout);
	LOAD_DEVICE(vkDestroyPipelineLayout, vkDestroyPipelineLayout);
	LOAD_DEVICE(vkCreateGraphicsPipelines, vkCreateGraphicsPipelines);
	LOAD_DEVICE(vkDestroyPipeline, vkDestroyPipeline);
	LOAD_DEVICE(vkFlushMappedMemoryRanges, vkFlushMappedMemoryRanges);
	LOAD_DEVICE(vkCmdCopyBuffer, vkCmdCopyBuffer);
	LOAD_DEVICE(vkCmdPipelineBarrier2, vkCmdPipelineBarrier2);
	LOAD_DEVICE(vkCmdBindPipeline, vkCmdBindPipeline);
	LOAD_DEVICE(vkCmdBindVertexBuffers, vkCmdBindVertexBuffers);
	LOAD_DEVICE(vkCmdBindIndexBuffer, vkCmdBindIndexBuffer);
	LOAD_DEVICE(vkCmdDrawIndexed, vkCmdDrawIndexed);
	if (probe->draws)
	{
		LOAD_DEVICE(vkCmdDraw, vkCmdDraw);
		LOAD_DEVICE(vkCmdSetDepthCompareOp, vkCmdSetDepthCompareOp);
	}

	if (probe->mode == probe_depth)
	{
		LOAD_DEVICE(vkCmdSetViewport, vkCmdSetViewport);
		LOAD_DEVICE(vkCmdSetScissor, vkCmdSetScissor);
		LOAD_DEVICE(vkCmdSetStencilOp, vkCmdSetStencilOp);
		LOAD_DEVICE(vkCmdSetStencilReference, vkCmdSetStencilReference);
		LOAD_DEVICE(vkCmdPushConstants, vkCmdPushConstants);
		path = "build/vulkan/layers.vert.spv";
		range.stageFlags = VK_SHADER_STAGE_VERTEX_BIT;
		range.size = sizeof(struct layer_constants);
		info.pushConstantRangeCount = 1;
		info.pPushConstantRanges = &range;
	}
	else if (vulkan_texture_size(probe))
	{
		if (!vulkan_create_sampler(probe))
			return 0;
		info.setLayoutCount = 1;
		info.pSetLayouts = &probe->texture_layout;
		if (probe->draws)
		{
			path = "build/vulkan/draw.vert.spv";
			pixel = "build/vulkan/draw.frag.spv";
		}
		else
		{
			range.stageFlags = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
			range.size = sizeof(struct nv2a_constants);
			info.pushConstantRangeCount = 1;
			info.pPushConstantRanges = &range;
			path = "build/vulkan/reference.vert.spv";
			pixel = probe->mode == probe_soft ? "build/vulkan/soft.frag.spv" : "build/vulkan/reference.frag.spv";
		}
	}
	info.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
	if (!vulkan_success("vkCreatePipelineLayout", vkCreatePipelineLayout(probe->device, &info, NULL, &layout)))
	{
		vulkan_destroy_triangle(probe);
		return 0;
	}
	probe->layout = layout;
	if (probe->mode == probe_nv2a)
		return 1;
	success = load_shader(probe->device, path, &vertex) && load_shader(probe->device, pixel, &fragment);
	if (probe->draws)
	{
		enum draw_topology topology;

		for (topology = draw_points; success && topology < draw_topology_count; topology++)
			if (probe->draws->topologies & (1u << topology))
				success = create_pipeline(probe, vertex, fragment, topology);
	}
	else if (success)
		success = create_pipeline(probe, vertex, fragment, draw_triangles);
	vkDestroyShaderModule(probe->device, fragment, NULL);
	vkDestroyShaderModule(probe->device, vertex, NULL);
	if (!success)
		vulkan_destroy_triangle(probe);
	return success;
}

void vulkan_destroy_triangle(
	struct vulkan_probe *probe)
{
	unsigned i;

	if (probe->draws)
	{
		for (i = 0; i < draw_topology_count; i++)
		{
			vkDestroyPipeline(probe->device, probe->draws->pipeline[i], NULL);
			probe->draws->pipeline[i] = VK_NULL_HANDLE;
		}
	}
	else if (probe->mode == probe_nv2a)
	{
		for (i = 0; i < probe->misses; i++)
		{
			vkDestroyPipeline(probe->device, probe->pipelines[i].pipeline, NULL);
			probe->pipelines[i].pipeline = VK_NULL_HANDLE;
		}
		probe->misses = probe->hits = 0;
	}
	else
		vkDestroyPipeline(probe->device, probe->pipeline, NULL);
	vkDestroyPipelineLayout(probe->device, probe->layout, NULL);
	if (probe->texture_layout)
		vulkan_destroy_sampler(probe);
	probe->pipeline = VK_NULL_HANDLE;
	probe->layout = VK_NULL_HANDLE;
}

int vulkan_upload_triangle(
	struct vulkan_probe *probe,
	struct vulkan_target *target,
	VkCommandBuffer commands)
{
	struct triangle_data data = {
		{
			{{ 0.75f,  0.75f}, {255,   0,   0, 255}},
			{{-0.75f,  0.75f}, {112, 232, 235, 255}},
			{{-0.75f, -0.75f}, {112,  40, 235, 255}},
			{{ 0.75f, -0.75f}, {240,  40, 107, 255}}
		},
		{2, 3, 1, 1, 3, 0}
	};
	VkMappedMemoryRange range = {0};
	VkBufferCopy copy = {0};
	VkMemoryBarrier2 barrier = {0};
	VkDependencyInfo dependency = {0};
	unsigned i;

	if (probe->mode == probe_nv2a && !select_pipeline(probe, &probe->programs[target->serial % probe->program_count]))
		return 0;
	if (probe->draws)
	{
		if (!vulkan_prepare_draw(probe->draws, target, &copy))
			return 0;
	}
	else if (target->texture.image)
	{
		for (i = 0; i < 4; i++)
		{
			struct triangle_vertex *vertex = &data.vertices[i];

			vertex->position[0] = vertex->position[0] > 0 ? 1 : -1;
			vertex->position[1] = vertex->position[1] > 0 ? 1 : -1;
			vertex->colour[0] = vertex->position[0] > 0 ? 255 : 0;
			vertex->colour[1] = vertex->position[1] > 0 ? 0 : 255;
		}
		vulkan_write_texture(probe, target);
	}
	else
	{
		for (i = 1; i <= 3; i++)
			data.vertices[i].colour[1] += target->serial % 17;
	}
	if (!probe->draws)
	{
		memcpy(target->upload.mapped, &data, sizeof(data));
		copy.size = sizeof(data);
	}
	if (!target->upload.coherent)
	{
		range.sType = VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE;
		range.memory = target->upload.memory;
		range.size = VK_WHOLE_SIZE;
		if (!vulkan_success("vkFlushMappedMemoryRanges",
			vkFlushMappedMemoryRanges(probe->device, 1, &range)))
			return 0;
	}

	if (!copy.size)
		return 1;
	vkCmdCopyBuffer(commands, target->upload.buffer, target->geometry.buffer, 1, &copy);
	barrier.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2;
	barrier.srcStageMask = VK_PIPELINE_STAGE_2_COPY_BIT;
	barrier.srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
	barrier.dstStageMask = VK_PIPELINE_STAGE_2_VERTEX_INPUT_BIT;
	barrier.dstAccessMask = VK_ACCESS_2_VERTEX_ATTRIBUTE_READ_BIT | VK_ACCESS_2_INDEX_READ_BIT;
	if (probe->draws)
	{
		barrier.dstStageMask |= VK_PIPELINE_STAGE_2_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT;
		barrier.dstAccessMask |= VK_ACCESS_2_UNIFORM_READ_BIT;
	}
	dependency.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO;
	dependency.memoryBarrierCount = 1;
	dependency.pMemoryBarriers = &barrier;
	vkCmdPipelineBarrier2(commands, &dependency);
	return 1;
}

static void draw_layer(
	struct vulkan_probe *probe,
	VkCommandBuffer commands,
	VkExtent2D extent,
	unsigned left,
	unsigned top,
	float right,
	unsigned bottom,
	float depth,
	unsigned red,
	unsigned green,
	unsigned blue)
{
	struct layer_constants constants;

	if (left >= right || top >= bottom)
		return;
	/* (keep the fractional edge inside the viewport so viewport clipping
	   cannot remove a partially covered column) */
	constants.bounds[0] = 2.0f * left / extent.width - 1.0f;
	constants.bounds[1] = 2.0f * top / extent.height - 1.0f;
	constants.bounds[2] = 2.0f * right / extent.width - 1.0f;
	constants.bounds[3] = 2.0f * bottom / extent.height - 1.0f;
	constants.colour[0] = red / 255.0f;
	constants.colour[1] = green / 255.0f;
	constants.colour[2] = blue / 255.0f;
	constants.colour[3] = 1.0f;
	constants.depth = probe->reversed ? 1.0f - depth : depth;
	vkCmdPushConstants(commands, probe->layout, VK_SHADER_STAGE_VERTEX_BIT, 0, sizeof(constants), &constants);
	vkCmdDrawIndexed(commands, 6, 1, 0, 0, 0);
}

static void draw_layers(
	struct vulkan_probe *probe,
	VkCommandBuffer commands,
	VkExtent2D extent)
{
	VkViewport viewport = {0};
	VkRect2D scissor = {0};
	unsigned w = extent.width, h = extent.height;
	float edge = (float)(5 * w / 8);

	/* (cover one extra sample per row so each resolve has a different colour) */
	if (probe->samples > VK_SAMPLE_COUNT_1_BIT)
		edge += 1.0f / probe->samples;
	viewport.width = (float)w;
	viewport.height = (float)h;
	viewport.maxDepth = 1.0f;
	vkCmdSetViewport(commands, 0, 1, &viewport);
	scissor.extent = extent;
	vkCmdSetScissor(commands, 0, 1, &scissor);
	vkCmdSetStencilReference(commands, VK_STENCIL_FACE_FRONT_AND_BACK, 1);
	vkCmdSetStencilOp(commands, VK_STENCIL_FACE_FRONT_AND_BACK, VK_STENCIL_OP_KEEP,
		VK_STENCIL_OP_REPLACE, VK_STENCIL_OP_INCREMENT_AND_CLAMP, VK_COMPARE_OP_ALWAYS);
	draw_layer(probe, commands, extent, w / 8, h / 8, edge, 7 * h / 8, 0.5f, 112, 72, 232);
	draw_layer(probe, commands, extent, 3 * w / 8, h / 4, (float)(7 * w / 8), 3 * h / 4, 0.75f, 248, 120, 48);

	/* (only the samples where the second layer failed depth have stencil 2) */
	vkCmdSetStencilReference(commands, VK_STENCIL_FACE_FRONT_AND_BACK, 2);
	vkCmdSetStencilOp(commands, VK_STENCIL_FACE_FRONT_AND_BACK, VK_STENCIL_OP_KEEP,
		VK_STENCIL_OP_KEEP, VK_STENCIL_OP_KEEP, VK_COMPARE_OP_EQUAL);
	draw_layer(probe, commands, extent, 0, 3 * h / 8, (float)w, 5 * h / 8, 0.25f, 48, 224, 200);
}

void vulkan_draw_triangle(
	struct vulkan_probe *probe,
	struct vulkan_target *target,
	VkCommandBuffer commands)
{
	VkDeviceSize offset = 0;

	if (probe->draws)
	{
		const struct draw_range *range = &target->mirror.range;

		vkCmdBindPipeline(commands, VK_PIPELINE_BIND_POINT_GRAPHICS, probe->draws->pipeline[range->topology]);
		vkCmdSetDepthCompareOp(commands, target->mirror.previous->state.reversed ?
			VK_COMPARE_OP_GREATER : VK_COMPARE_OP_LESS);
		offset = offsetof(struct draw_upload, geometry.vertices);
		vkCmdBindVertexBuffers(commands, 0, 1, &target->geometry.buffer, &offset);
		vulkan_draw_texture(probe, target, commands);
		if (range->indexed)
		{
			vkCmdBindIndexBuffer(commands, target->geometry.buffer,
				offsetof(struct draw_upload, geometry.indices), VK_INDEX_TYPE_UINT16);
			vkCmdDrawIndexed(commands, range->count, 1, 0, -(int)range->first, 0);
		}
		else
			vkCmdDraw(commands, range->count, 1, 0, 0);
		return;
	}
	vkCmdBindPipeline(commands, VK_PIPELINE_BIND_POINT_GRAPHICS, probe->pipeline);
	vkCmdBindVertexBuffers(commands, 0, 1, &target->geometry.buffer, &offset);
	vkCmdBindIndexBuffer(commands, target->geometry.buffer, offsetof(struct triangle_data, indices),
		VK_INDEX_TYPE_UINT16);
	if (probe->mode == probe_depth)
		draw_layers(probe, commands, target->extent);
	else if (target->texture.image)
		vulkan_draw_texture(probe, target, commands);
	else
		vkCmdDrawIndexed(commands, 3, 1, 0, 0, 0);
}
