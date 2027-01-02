/*
D3D8_VK.INL

Consume the state kept by the Xbox device at Clear, Draw and Present.
Only Vulkan enumerants cross the boundary to the native device.
*/

static unsigned vulkan_surface(const D3DSurface *surface)
{
	unsigned long width, height;
	unsigned shadow_scale = 0, slot = 0;
	BOOL depth;

	if (!surface || !surface->Data) return 0;
	surface_dimensions(surface, &width, &height, &depth);
	{
		float scale[2] = { 1, 1 };

		if ((width == (unsigned long)halo_screen_width() && height == SCREEN_HEIGHT) ||
			(!depth && width == SECONDARY_TARGET_WIDTH && height == SECONDARY_TARGET_HEIGHT))
			memcpy(scale, screen_scale, sizeof(scale));
		else if (!depth && surface_is_shadow_map(surface))
		{
			shadow_scale = shadow_scale_of(surface->Data);
			slot = shadow_slot_of(surface->Data);
			scale[0] = scale[1] = (float)shadow_scale;
		}
		if (surface == device.render_target) memcpy(target_scale, scale, sizeof(scale));
		width = scaled_pixel((float)width, scale[0]);
		height = scaled_pixel((float)height, scale[1]);
	}
	if (!depth && surface->Data == device.back_buffer.Data)
		return vulkan_screen(surface->Data, width, height, hdr.active, hdr.dithering || hdr.ten_bit_window);
	return vulkan_target(surface->Data, width, height, depth != FALSE, shadow_scale, slot);
}

/* Bloom, tone mapping and AA use the same part of the back buffer.
   A transfer must stay inside the image even at the edge of a view. */
static unsigned vulkan_screen_view(int view[4], short x0, short y0, short x1, short y1)
{
	long width = halo_screen_width();

	view[0] = scaled_pixel(x0 < 0 ? 0 : x0, screen_scale[0]);
	view[1] = scaled_pixel(y0 < 0 ? 0 : y0, screen_scale[1]);
	view[2] = scaled_pixel(x1 > width ? width : x1, screen_scale[0]);
	view[3] = scaled_pixel(y1 > SCREEN_HEIGHT ? SCREEN_HEIGHT : y1, screen_scale[1]);
	if (view[2] <= view[0] || view[3] <= view[1]) return 0;
	return vulkan_surface(&device.back_buffer);
}

static int vulkan_targets(void)
{
	unsigned colour;

	if (!vulkan_ready || !device.viewport.Width || !device.viewport.Height) return FALSE;
	colour = vulkan_surface(device.render_target);
	if (!colour) return FALSE;
	target_samples = vulkan_bind_samples(colour, vulkan_surface(device.depth_stencil),
		device.render_target->Data == device.back_buffer.Data ||
		(device.depth_stencil && device.depth_stencil->Data == device.depth_buffer.Data), anti_aliasing_samples);
	return TRUE;
}

static unsigned vulkan_blend(DWORD blend)
{
	static const unsigned factors[] = {
		VK_BLEND_FACTOR_SRC_COLOR, VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR,
		VK_BLEND_FACTOR_SRC_ALPHA, VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA,
		VK_BLEND_FACTOR_DST_ALPHA, VK_BLEND_FACTOR_ONE_MINUS_DST_ALPHA,
		VK_BLEND_FACTOR_DST_COLOR, VK_BLEND_FACTOR_ONE_MINUS_DST_COLOR, VK_BLEND_FACTOR_SRC_ALPHA_SATURATE
	};

	if (blend >= D3DBLEND_SRCCOLOR && blend <= D3DBLEND_SRCALPHASAT)
		return factors[blend - D3DBLEND_SRCCOLOR];
	if (blend >= D3DBLEND_CONSTANTCOLOR && blend <= D3DBLEND_INVCONSTANTALPHA)
		return VK_BLEND_FACTOR_CONSTANT_COLOR + blend - D3DBLEND_CONSTANTCOLOR;
	return blend == D3DBLEND_ONE ? VK_BLEND_FACTOR_ONE : VK_BLEND_FACTOR_ZERO;
}

static unsigned vulkan_stencil(DWORD op)
{
	switch (op)
	{
	case D3DSTENCILOP_ZERO: return VK_STENCIL_OP_ZERO;
	case D3DSTENCILOP_REPLACE: return VK_STENCIL_OP_REPLACE;
	case D3DSTENCILOP_INCRSAT: return VK_STENCIL_OP_INCREMENT_AND_CLAMP;
	case D3DSTENCILOP_DECRSAT: return VK_STENCIL_OP_DECREMENT_AND_CLAMP;
	case D3DSTENCILOP_INVERT: return VK_STENCIL_OP_INVERT;
	case D3DSTENCILOP_INCR: return VK_STENCIL_OP_INCREMENT_AND_WRAP;
	case D3DSTENCILOP_DECR: return VK_STENCIL_OP_DECREMENT_AND_WRAP;
	default: return VK_STENCIL_OP_KEEP;
	}
}

static void vulkan_viewport(int viewport[4])
{
	viewport[0] = target_pixel((float)device.viewport.X, 0);
	viewport[1] = target_pixel((float)device.viewport.Y, 1);
	viewport[2] = target_pixel((float)(device.viewport.X + device.viewport.Width), 0) - viewport[0];
	viewport[3] = target_pixel((float)(device.viewport.Y + device.viewport.Height), 1) - viewport[1];
}

int vulkan_shadow_view(int viewport[4], float pixel_center[2])
{
	if (!device.depth_stencil || !vulkan_targets()) return 0;
	pixel_center[0] = target_scale[0] * (0.5f + UI_OFFSET);
	pixel_center[1] = target_scale[1] * 0.5f;
	vulkan_viewport(viewport);
	return viewport[2] > 0 && viewport[3] > 0;
}

static void vulkan_raster(struct vulkan_draw *draw)
{
	const DWORD *rs = D3D__RenderState;
	struct vulkan_pipeline *key = &draw->pipeline;
	DWORD write = rs[D3DRS_COLORWRITEENABLE];
	DWORD op = rs[D3DRS_BLENDOP];

	vulkan_viewport(draw->viewport);
	draw->near_z = xgpu_reversed_depth ? 1 - device.viewport.MaxZ : device.viewport.MinZ;
	draw->far_z = xgpu_reversed_depth ? 1 - device.viewport.MinZ : device.viewport.MaxZ;
	key->depth = (device.depth_stencil || material_preparing) && rs[D3DRS_ZENABLE];
	key->write = key->depth && rs[D3DRS_ZWRITEENABLE];
	key->compare = rs[D3DRS_ZFUNC] & 7;
	if (xgpu_reversed_depth)
		key->compare = ((key->compare & 1) << 2) | (key->compare & 2) | (key->compare >> 2);
	if (rs[D3DRS_SOLIDOFFSETENABLE])
	{
		draw->slope = dword_to_float(rs[D3DRS_POLYGONOFFSETZSLOPESCALE]);
		draw->slope *= target_scale[0] > target_scale[1] ? target_scale[0] : target_scale[1];
		draw->units = dword_to_float(rs[D3DRS_POLYGONOFFSETZOFFSET]);
		if (xgpu_reversed_depth)
		{
			draw->slope = -draw->slope;
			draw->units = 0;
		}
	}
	draw->stencil.enabled = device.depth_stencil && rs[D3DRS_STENCILENABLE];
	draw->stencil.test = rs[D3DRS_STENCILFUNC] & 7;
	draw->stencil.fail = vulkan_stencil(rs[D3DRS_STENCILFAIL]);
	draw->stencil.zfail = vulkan_stencil(rs[D3DRS_STENCILZFAIL]);
	draw->stencil.pass = vulkan_stencil(rs[D3DRS_STENCILPASS]);
	draw->reference = rs[D3DRS_STENCILREF];
	draw->read_mask = rs[D3DRS_STENCILMASK];
	draw->write_mask = rs[D3DRS_STENCILWRITEMASK];
	/* The environment projector multiplies only world receivers. Bit
	   zero still distinguishes the stock shadow exclusions. */
	if (device.depth_stencil && modern_environment_marking())
	{
		draw->stencil.enabled = 1;
		if (!rs[D3DRS_STENCILENABLE]) draw->stencil.test = VK_COMPARE_OP_ALWAYS;
		draw->stencil.fail = draw->stencil.zfail = VK_STENCIL_OP_KEEP;
		draw->stencil.pass = VK_STENCIL_OP_REPLACE;
		draw->reference = (draw->reference & 127) | 128;
		draw->read_mask = rs[D3DRS_STENCILENABLE] ? draw->read_mask & 127 : 0;
		draw->write_mask = 128;
	}
	key->colour = ((write & D3DCOLORWRITEENABLE_RED) ? 1 : 0) | ((write & D3DCOLORWRITEENABLE_GREEN) ? 2 : 0) |
		((write & D3DCOLORWRITEENABLE_BLUE) ? 4 : 0) | ((write & D3DCOLORWRITEENABLE_ALPHA) ? 8 : 0);
	key->blend = rs[D3DRS_ALPHABLENDENABLE] != 0;
	key->source = vulkan_blend(rs[D3DRS_SRCBLEND]);
	key->destination = vulkan_blend(rs[D3DRS_DESTBLEND]);
	key->operation = op == D3DBLENDOP_SUBTRACT ? VK_BLEND_OP_SUBTRACT :
		op == D3DBLENDOP_REVSUBTRACT ? VK_BLEND_OP_REVERSE_SUBTRACT :
		op == D3DBLENDOP_MIN ? VK_BLEND_OP_MIN : op == D3DBLENDOP_MAX ? VK_BLEND_OP_MAX : VK_BLEND_OP_ADD;
	color_to_vec4(rs[D3DRS_BLENDCOLOR], draw->blend);
	if (rs[D3DRS_CULLMODE] != D3DCULL_NONE)
		key->cull = rs[D3DRS_CULLMODE] == D3DCULL_CW ? VK_CULL_MODE_BACK_BIT : VK_CULL_MODE_FRONT_BIT;
}

static void vulkan_stage(struct vulkan_draw *draw, struct vulkan_state *state, unsigned i)
{
	const DWORD *ts = D3D__TextureState[i];
	struct vulkan_sampler *sampler = &draw->sampler[i];
	D3DBaseTexture *texture = device.textures[i];
	struct xgpu_texture_description description = {0};
	unsigned j, mode = (state->shader.modes >> (5 * i)) & 31;
	BOOL rendered;

	state->uv[i][0] = state->uv[i][1] = 1;
	if (!texture || !texture->Data || !mode || mode == 4 || mode == 5 || mode == 17) return;
	state->shader.signs |= (ts[D3DTSS_COLORSIGN] >> 28) << (4 * i);
	if (ts[D3DTSS_ALPHAKILL] == D3DTALPHAKILL_ENABLE) state->shader.kill |= 1 << i;
	/* A loading pass has bitmap headers only. The address is a
	   placeholder and must never enter the texture cache. */
	if (material_preparing) return;
	/* As in xgpu_render_target_find, a selected shadow takes precedence
	over an ordinary surface at the same Xbox address. */
	draw->texture[i] = shadow_scale ?
		vulkan_target_find(texture->Data, shadow_scale_of(texture->Data), shadow_slot_of(texture->Data)) : 0;
	if (!draw->texture[i]) draw->texture[i] = vulkan_target_find(texture->Data, 0, 0);
	rendered = draw->texture[i] != 0;
	if (rendered)
	{
		xgpu_texture_describe(texture->Format, texture->Size, &description);
		if (!description.linear && !description.cube_map && description.levels > 1 &&
			description.levels <= MIP_COMPOSITE_LEVELS)
		{
			unsigned ids[MIP_COMPOSITE_LEVELS], level;

			ids[0] = draw->texture[i];
			for (level = 1; level < description.levels; level++)
			{
				unsigned address = texture->Data + xgpu_texture_level_offset(&description, level);

				ids[level] = vulkan_target_find(address, 0, 0);
				if (!ids[level]) break;
			}
			draw->texture[i] = vulkan_target_mips(ids, description.levels, description.width, description.height);
		}
		else description.levels = 1;
	}
	else
	{
		GLenum target;
		long picture = drawing_mod_hud ? hud_hires_mod_file((const unsigned long *)texture) : -1;
		const D3DCOLOR *palette = device.palettes[i] && device.palettes[i]->Data ?
			(const D3DCOLOR *)PLATFORM_PHYSICAL_TO_VIRTUAL(device.palettes[i]->Data) : NULL;

		draw->texture[i] = xgpu_texture_get((const DWORD *)texture, palette, &target, &description);
		if (picture >= 0 && draw->texture[i] && target == GL_TEXTURE_2D && description.format != D3DFMT_P8)
		{
			GLuint replacement = hud_hires_mod_texture(picture, description.width, description.height, &description.levels);

			if (replacement)
			{
				draw->texture[i] = replacement;
				description.hires = TRUE;
				description.ce_meter_channels = description.hires_coverage = description.hires_point_threshold = FALSE;
			}
		}
	}
	if (description.linear && description.width && description.height)
	{
		state->uv[i][0] = 1.0f / description.width;
		state->uv[i][1] = 1.0f / description.height;
	}
	for (j = 0; j < 3; j++)
	{
		DWORD mode = ts[D3DTSS_ADDRESSU + j];

		sampler->address[j] = mode == D3DTADDRESS_MIRROR ? VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT :
			mode == D3DTADDRESS_WRAP ? VK_SAMPLER_ADDRESS_MODE_REPEAT :
			mode == D3DTADDRESS_BORDER ? VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER : VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
	}
	sampler->mag = ts[D3DTSS_MAGFILTER] != D3DTEXF_POINT;
	sampler->min = ts[D3DTSS_MINFILTER] != D3DTEXF_POINT;
	sampler->mip = description.levels > 1 ? ts[D3DTSS_MIPFILTER] : D3DTEXF_NONE;
	sampler->bias = dword_to_float(ts[D3DTSS_MIPMAPLODBIAS]);
	sampler->minimum_lod = ts[D3DTSS_MAXMIPLEVEL];
	if (ts[D3DTSS_BORDERCOLOR] == 0xffffffff) sampler->border = VK_BORDER_COLOR_FLOAT_OPAQUE_WHITE;
	if (ts[D3DTSS_BORDERCOLOR] == 0xff000000) sampler->border = VK_BORDER_COLOR_FLOAT_OPAQUE_BLACK;
	if (description.hires)
	{
		sampler->mag = sampler->min = VK_FILTER_LINEAR;
		sampler->mip = D3DTEXF_LINEAR;
		sampler->bias = 0;
		sampler->minimum_lod = 0;
	}
	else
	{
		/* As in configure_sampler, the display preference can raise
		the level requested by the game for eligible mipmapped textures. */
		if (ts[D3DTSS_MINFILTER] == D3DTEXF_ANISOTROPIC)
			sampler->anisotropy = ts[D3DTSS_MAXANISOTROPY];
		if (sampler->mip && !rendered && description.format != D3DFMT_P8 &&
			(ts[D3DTSS_MINFILTER] == D3DTEXF_LINEAR || ts[D3DTSS_MINFILTER] == D3DTEXF_ANISOTROPIC))
		{
			DWORD level = anisotropic_filtering();

			if (level > sampler->anisotropy) sampler->anisotropy = level;
		}
		if (sampler->anisotropy > vulkan_max_anisotropy()) sampler->anisotropy = vulkan_max_anisotropy();
	}
	/* The loading screen leaves a grey border on stage 1. The next
	light can sample it on any of the three attenuation volume axes. */
	if (!sampler->border && ts[D3DTSS_BORDERCOLOR] && (mode == 1 || mode == 2) && sampler->min && sampler->mag)
	{
		if (mode == 2) state->uv[i][0] = state->uv[i][1] = 0;
		for (j = 0; j < (mode == 2 ? 3 : 2); j++)
			if (sampler->address[j] == VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER)
			{
				/* Adding the border after filtering rounds differently
				   on both the radar mask and the light volumes. */
				if (vulkan_custom_border())
				{
					sampler->custom = ts[D3DTSS_BORDERCOLOR];
					break;
				}
				state->border[i] = ts[D3DTSS_BORDERCOLOR];
				state->uv[i][mode == 2 ? j : 2 + j] = 1;
			}
	}
	if (!i)
	{
		if (description.ce_meter_channels) state->alpha[3] = 1;
		if (description.hires_coverage && D3D__RenderState[D3DRS_ALPHABLENDENABLE] &&
			D3D__RenderState[D3DRS_SRCBLEND] == D3DBLEND_CONSTANTCOLOR &&
			D3D__RenderState[D3DRS_DESTBLEND] == D3DBLEND_SRCALPHA)
			state->alpha[3] |= description.hires_point_threshold ? 6 : 2;
	}
	state->shader.bump[i][0] = dword_to_float(ts[D3DTSS_BUMPENVMAT00]);
	state->shader.bump[i][1] = dword_to_float(ts[D3DTSS_BUMPENVMAT01]);
	state->shader.bump[i][2] = dword_to_float(ts[D3DTSS_BUMPENVMAT10]);
	state->shader.bump[i][3] = dword_to_float(ts[D3DTSS_BUMPENVMAT11]);
	state->shader.luminance[i][0] = dword_to_float(ts[D3DTSS_BUMPENVLSCALE]);
	state->shader.luminance[i][1] = dword_to_float(ts[D3DTSS_BUMPENVLOFFSET]);
}

/* Decoded operands use bits 0..17. Mark the reads of the skinned
normal and position before the program overwrites their registers. */
static void vulkan_model_instructions(struct draw_state *state, const struct vertex_shader_object *program)
{
	struct nv2a_vertex_lighting lighting;
	const unsigned xyzw = 27u << 9;
	unsigned i;

	int model = nv2a_vertex_shader_lighting(program->instructions, state->length, &lighting);

	/* Models scale and offset their reflection in oD1. Particles
	   do the same for their secondary colour. Keep the original
	   factor in ADD's unused B operand if MUL left it intact. */
	for (i = 1; i < state->length; i++)
	{
		const uint32_t *mul = state->program[i - 1];
		uint32_t *add = state->program[i];
		unsigned temp = (mul[0] >> 20) & 15;
		unsigned source = add[2] & 255;

		/* The distant lights accumulate in a temporary even when
		   neither point light needs a plasma visibility test. */
		if (model && (add[0] & 15) == 4 && (source == 32 + 24 || source == 32 + 26))
			add[2] |= 1u << 19;

		if (temp < 12 && mul[0] == ((15u << 24) | (temp << 20) | 2) &&
			mul[1] >= xyzw && mul[1] < xyzw + 12 && mul[1] != xyzw + temp &&
			(add[0] & ~(15u << 20)) == ((15u << 12) | (4u << 7) | 3) && add[1] == xyzw + temp &&
			((model && mul[2] == xyzw + 32 + 15 && add[3] == xyzw + 32 + 16) ||
			 (mul[2] == xyzw + 32 + 14 && add[3] == xyzw + 32 + 13)))
			add[2] = mul[1] | (1u << 18);
	}
	if (!model) return;
	state->program[lighting.normal_instruction][1] |= (1 + lighting.normal_register) << 24;
	if (lighting.position_instruction == ~0UL) return;
	state->program[lighting.position_instruction][3] |= (1 + lighting.position_register) << 24;
	if (lighting.lights == 2)
		for (i = lighting.position_instruction + 1; i < state->length; i++)
		{
			int slot = plasma_model_vertex_slot(program->instructions + i * 4);
			if (slot >= 0) state->program[i][2] |= (1 + slot) << 24;
		}
}

/* Cache only the translation of the instruction words. A new device
can reuse a shader ID, so always check the input before using a translation. */
static unsigned vulkan_instructions(struct draw_state *state, const struct vertex_shader_object *program)
{
	static struct
	{
		uint32_t input[DRAW_INSTRUCTIONS][4], output[DRAW_INSTRUCTIONS][4];
		unsigned length, unit_w;
	} cache[16];
	unsigned slot = program->id % (sizeof(cache) / sizeof(cache[0]));
	unsigned bytes = program->instruction_count * sizeof(state->program[0]);

	state->length = program->instruction_count;
	if (cache[slot].length == state->length && !memcmp(cache[slot].input, program->instructions, bytes))
		memcpy(state->program, cache[slot].output, bytes);
	else
	{
		memcpy(state->program, program->instructions, bytes);
		memcpy(cache[slot].input, state->program, bytes);
		cache[slot].unit_w = nv2a_compile_state(state, state);
		vulkan_model_instructions(state, program);
		memcpy(cache[slot].output, state->program, bytes);
		cache[slot].length = state->length;
	}
	return cache[slot].unit_w;
}

/* Collision fields are immutable for one view. Keep the resolved
textures across materials, including when a light changes slots. */
static unsigned vulkan_model_volume(const DWORD *resource)
{
	static struct { const DWORD *resource; unsigned texture; } resolved[16];
	static unsigned long view;
	static unsigned count;
	unsigned long current = plasma_occlusion_view_serial();
	struct xgpu_texture_description description;
	GLenum target;
	unsigned i, texture;

	if (view != current)
	{
		view = current;
		count = 0;
	}
	for (i = 0; i < count; i++)
		if (resolved[i].resource == resource) return resolved[i].texture;
	texture = xgpu_texture_get(resource, NULL, &target, &description);
	if (!texture || target != GL_TEXTURE_3D) return 0;
	if (count < sizeof(resolved) / sizeof(resolved[0]))
	{
		resolved[count].resource = resource;
		resolved[count++].texture = texture;
	}
	return texture;
}

static void vulkan_model_lighting(struct vulkan_draw *draw, struct vulkan_state *state,
	const struct vertex_shader_object *program)
{
	unsigned mask = program->plasma_model ? plasma_model_lighting_mask() : 0;
	int stage = modern_shadows_world_stage();
	int spots = program->shadow_model && modern_spot_model_active();
	int i;

	if (program->shadow_model && (modern_shadows_model_mask() || modern_environment_model_active() || spots))
	{
		stage = 3;
		state->lighting[0] = program->plasma_lighting.lights;
		vulkan_model_shadows(draw, state);
	}
	else if (program->lighting.lights && per_pixel_lighting()) state->lighting[0] = program->lighting.lights;
	if (spots || stage == 4) vulkan_spot_shadows(draw, state, spots);
	if (stage > 0 && stage <= 3)
	{
		for (i = 0; i < (stage == 3 ? 2 : 1); i++)
		{
			draw->shadow[i] = vulkan_shadow_receiver(i, state->light[i]);
			if (draw->shadow[i]) state->lighting[3] |= 1u << i;
		}
		if (state->lighting[3] || spots || draw->sun) state->lighting[2] = stage;
		state->extent[0] = modern_shadows_world_extent();
	}
	/* A model can leave a light's shadow during a burst. Keep its
	   pipeline and let the mask select the active shadows per draw. */
	if (!state->lighting[2] && stage != 4 && state->lighting[0] && program->shadow_model && modern_shadows_enabled())
		state->lighting[2] = 3;
	/* The flashlight's world pass has a spot map but no model receiver. */
	if (state->lighting[2] || draw->spots) draw->shadow_filter = modern_shadows_filter();
	state->lighting[1] = mask;
	for (i = 0; mask && i < 2; i++)
		if (mask & (1u << i))
		{
			float *transform = state->occlusion[i];
			const DWORD *resource = plasma_occlusion_model_texture(i, transform);
			if (resource) draw->volume[i] = vulkan_model_volume(resource);
			if (!draw->volume[i]) transform[3] = 0;
		}
}

static int vulkan_program(struct vulkan_draw *draw, struct vulkan_state *state)
{
	const DWORD *rs = D3D__RenderState;
	struct vertex_shader_object *program = device.fixed_function ? NULL : current_program();
	struct draw_state *raw = &state->shader;
	unsigned i;

	if (!device.fixed_function)
	{
		if (!program || !program->instructions || program->instruction_count > DRAW_INSTRUCTIONS) return FALSE;
		state->formats[2] = vulkan_instructions(raw, program);
		if (!material_preparing) vulkan_model_lighting(draw, state, program);
	}
	raw->reversed = xgpu_reversed_depth;
	/* Four five-bit texture modes. The next bit selects the HDR alpha
	pass in draw.frag, after the game's alpha test. */
	raw->modes = rs[D3DRS_PSTEXTUREMODES] & 0xfffff;
	raw->stages = rs[D3DRS_PSCOMBINERCOUNT];
	if ((raw->stages & 255) > 8) return FALSE;
	raw->abcd = rs[D3DRS_PSFINALCOMBINERINPUTSABCD];
	raw->efg = rs[D3DRS_PSFINALCOMBINERINPUTSEFG];
	raw->mapping = rs[D3DRS_PSDOTMAPPING];
	raw->compare = rs[D3DRS_PSCOMPAREMODE];
	raw->inputs = rs[D3DRS_PSINPUTTEXTURE];
	for (i = 0; i < 8; i++)
	{
		raw->combiner[i][0] = rs[D3DRS_PSRGBINPUTS0 + i];
		raw->combiner[i][1] = rs[D3DRS_PSRGBOUTPUTS0 + i];
		raw->combiner[i][2] = rs[D3DRS_PSALPHAINPUTS0 + i];
		raw->combiner[i][3] = rs[D3DRS_PSALPHAOUTPUTS0 + i];
		color_to_vec4(rs[D3DRS_PSCONSTANT0_0 + i], raw->c0[i]);
		color_to_vec4(rs[D3DRS_PSCONSTANT1_0 + i], raw->c1[i]);
	}
	color_to_vec4(rs[D3DRS_PSFINALCOMBINERCONSTANT0], raw->final[0]);
	color_to_vec4(rs[D3DRS_PSFINALCOMBINERCONSTANT1], raw->final[1]);
	memcpy(raw->c, device.constants, sizeof(raw->c));
	memcpy(state->scale, device.viewport_scale, 16);
	memcpy(state->offset, device.viewport_offset, 16);
	/* The viewport uses xyz. Keep the UI shift and the Xbox depth bias
	in the spare components. Floating point polygon units vary with Z. */
	state->offset[3] = (float)UI_OFFSET;
	state->scale[3] = xgpu_reversed_depth && rs[D3DRS_SOLIDOFFSETENABLE] && state->scale[2] != 0 ?
		-dword_to_float(rs[D3DRS_POLYGONOFFSETZOFFSET]) / state->scale[2] : 0;
	if (!state->scale[2]) state->scale[2] = 1;
	state->alpha[0] = rs[D3DRS_ALPHATESTENABLE];
	state->alpha[1] = rs[D3DRS_ALPHAFUNC] & 7;
	state->alpha[2] = rs[D3DRS_ALPHAREF] & 255;
	color_to_vec4(rs[D3DRS_FOGCOLOR], state->fog);
	state->fog[3] = rs[D3DRS_FOGENABLE] ? (rs[D3DRS_FOGTABLEMODE] ? (float)rs[D3DRS_FOGTABLEMODE] : 4.f) : 0.f;
	state->fog_parameters[0] = dword_to_float(rs[D3DRS_FOGSTART]);
	state->fog_parameters[1] = dword_to_float(rs[D3DRS_FOGEND]);
	state->fog_parameters[2] = dword_to_float(rs[D3DRS_FOGDENSITY]);
	for (i = 0; i < 4; i++) vulkan_stage(draw, state, i);
	/* The low five bits select the shadow maps. Capture the material
	   flag while the MCC environment shader is still active. */
	if (mcc_environment_shader_active()) state->lighting[3] |= 32;
	/* Use the GL combiner checks before skipping an unlit world
	   receiver or deferring the shadow until the highlight is known. */
	if (state->lighting[2] == 1 || state->lighting[2] == 2)
	{
		struct nv2a_pixel_shader_key key = {0};

		memcpy(key.combiner_state, rs, sizeof(key.combiner_state));
		key.modern_shadow = state->lighting[2];
		key.alpha_test_function = state->alpha[0] ? rs[D3DRS_ALPHAFUNC] : 0;
		key.alpha_test_samples = target_samples > 1 && !rs[D3DRS_ALPHABLENDENABLE];
		key.coverage_alpha = (state->alpha[3] & 2) != 0;
		key.mcc_bump_attenuation = (state->lighting[3] & 32) != 0;
		if (nv2a_world_shadow_test(&key)) state->alpha[3] |= 1u << 30;
	}
	return TRUE;
}

/* Use the device's vertex fetch for the common aligned declarations.
Keep the expanded path for uncommon formats and generated indices. */
static unsigned vulkan_format(unsigned type)
{
	switch (type)
	{
	case D3DVSDT_FLOAT1: return VK_FORMAT_R32_SFLOAT;
	case D3DVSDT_FLOAT2: return VK_FORMAT_R32G32_SFLOAT;
	case D3DVSDT_FLOAT3: case D3DVSDT_FLOAT2H: return VK_FORMAT_R32G32B32_SFLOAT;
	case D3DVSDT_FLOAT4: return VK_FORMAT_R32G32B32A32_SFLOAT;
	case D3DVSDT_PBYTE2: return VK_FORMAT_R8G8_UNORM;
	case D3DVSDT_NORMSHORT1: return VK_FORMAT_R16_SNORM;
	case D3DVSDT_NORMSHORT2: return VK_FORMAT_R16G16_SNORM;
	case D3DVSDT_NORMSHORT4: return VK_FORMAT_R16G16B16A16_SNORM;
	case D3DVSDT_NORMPACKED3: case D3DVSDT_PBYTE4: case D3DVSDT_D3DCOLOR:
		return VK_FORMAT_R8G8B8A8_UNORM;
	}
	return 0;
}

static void vulkan_upload_range(unsigned binding, const void *data, unsigned bytes)
{
	unsigned long address = (unsigned long)data;
	unsigned long generation = memory_watch_protected_generation(address, bytes);

	if (vulkan_stream(binding, data, bytes, generation))
		stats.streamed_bytes += bytes;
	else
	{
		/* Wait until a large range repeats before protecting its pages.
		Constant registers and frequently rewritten streams stay writable. */
		if (!generation && bytes >= 4096 && platform_is_contiguous((void *)data))
			memory_watch_protect(address, bytes);
		stats.mirrored_bytes += bytes;
	}
}

static void vulkan_constants(struct vulkan_layout *layout, int upload)
{
	unsigned i, constants = DRAW_ATTRIBUTES;

	/* A zero stride supplies the current register value for every vertex. */
	for (i = 0; i < DRAW_ATTRIBUTES; i++)
		if (!layout->attribute[i].format)
		{
			if (constants == DRAW_ATTRIBUTES) constants = layout->count++;
			layout->attribute[i].binding = constants;
			layout->attribute[i].format = VK_FORMAT_R32G32B32A32_SFLOAT;
			layout->attribute[i].offset = i * 16;
		}
	if (constants != DRAW_ATTRIBUTES && upload)
		vulkan_upload_range(constants, device.attributes, sizeof(device.attributes));
}

/* As in D3DDevice_End, pack only the registers written since Begin. */
static unsigned vulkan_immediate_layout(struct vulkan_layout *layout, unsigned written, unsigned *registers)
{
	unsigned count = 0, i;

	layout->count = 1;
	for (i = 0; i < DRAW_ATTRIBUTES; i++)
		if ((written & (1u << i)) || !i)
		{
			layout->attribute[i].format = VK_FORMAT_R32G32B32A32_SFLOAT;
			layout->attribute[i].offset = count * 16;
			registers[count++] = i;
		}
	layout->stride[0] = count * 16;
	return count;
}

static unsigned vulkan_immediate(struct vulkan_layout *layout, unsigned size, unsigned elements, uint16_t **indices)
{
	unsigned registers[DRAW_ATTRIBUTES], count, i, j;
	float *packed;

	count = vulkan_immediate_layout(layout, device.immediate_written, registers);
	vulkan_constants(layout, !material_preparing);
	packed = vulkan_vertices(size, layout->stride[0], elements, indices);
	for (i = 0; i < size; i++)
	{
		for (j = 0; j < count; j++)
		{
			unsigned reg = registers[j];
			const float *value = device.immediate_written & (1u << reg) ?
				device.immediate_vertices + (i * DRAW_ATTRIBUTES + reg) * 4 : device.attributes[reg];

			/* Never read positions back from write-combined upload memory. */
			if (!reg && device.fixed_function)
			{
				float position[4];

				memcpy(position, value, sizeof(position));
				fixed_function_transform(position);
				memcpy(packed, position, sizeof(position));
			}
			else memcpy(packed + j * 4, value, 16);
		}
		packed += count * 4;
	}
	return size * layout->stride[0];
}

static BOOL vulkan_streams(struct vulkan_draw *draw, struct vulkan_state *state, unsigned first,
	unsigned size, const WORD *source, unsigned elements, unsigned low)
{
	struct vulkan_layout layout = {0};
	unsigned binding[16] = {0}, width[16] = {0};
	unsigned i, packed = 0, colours = 0;

	for (i = 0; i < device.vertex_shader->element_count; i++)
	{
		const struct vertex_element *e = &device.vertex_shader->elements[i];
		unsigned stream = e->stream, stride = device.streams[stream].stride;
		unsigned format;

		if (e->type == D3DVSDT_NONE || (!material_preparing && !device.streams[stream].data)) continue;
		if (material_preparing) stride = 0;
		format = vulkan_format(e->type);
		if (!vulkan_vertex_format(format) || (e->offset & (e->bytes == 2 ? 1 : 3)) ||
			(stride & 3) || stride > 2048 ||
			e->offset > 2047 || layout.attribute[e->reg].format) return FALSE;
		if (!binding[stream])
		{
			layout.stride[layout.count] = stride;
			binding[stream] = ++layout.count;
		}
		layout.attribute[e->reg].binding = binding[stream] - 1;
		layout.attribute[e->reg].format = format;
		layout.attribute[e->reg].offset = e->offset;
		if (width[stream] < e->offset + e->bytes) width[stream] = e->offset + e->bytes;
		if (e->type == D3DVSDT_NORMPACKED3) packed |= 1u << e->reg;
		if (e->type == D3DVSDT_D3DCOLOR) colours |= 1u << e->reg;
	}
	vulkan_constants(&layout, !material_preparing);
	if (material_preparing)
	{
		for (i = 0; i < 16; i++)
			if (binding[i]) layout.stride[binding[i] - 1] = (width[i] + 3) & ~3u;
		draw->pipeline.layout = layout;
		return TRUE;
	}
	for (i = 0; i < 16; i++)
		if (binding[i])
		{
			const unsigned char *base = PLATFORM_PHYSICAL_TO_VIRTUAL(device.streams[i].data);
			unsigned stride = device.streams[i].stride;

			vulkan_upload_range(binding[i] - 1, base + first * stride, (size - 1) * stride + width[i]);
		}
	if (source) vulkan_upload_range(DRAW_ATTRIBUTES, source, elements * sizeof(*source));
	vulkan_range(size, elements, -(int)low);
	state->formats[0] = packed;
	state->formats[1] = colours;
	draw->pipeline.layout = layout;
	return TRUE;
}

/* The first visible sun needs all five passes in one frame. Prepare the
   stock combiners from rasterizer_xbox_lights.c without drawing a flare
   or changing the device. A different shader or layout still has its own key. */
static void vulkan_prepare_sun_glow(void)
{
	static const struct
	{
		unsigned written, colour, depth, blend, modes, stages, abcd, efg;
		uint32_t combiner[2][4];
	} passes[] = {
		{0x001, 8, 0, 0, 0, 1, 0, 0x1100, {{0}}},
		{0x011, 8, 1, 0, 1, 1, 0, 0x1c00, {{0, 0, 0x18200000, 0x200c0}}},
		{0x011, 15, 0, 0, 0x21, 1, 0x18, 0x1c00, {{0, 0, 0x19110000, 0x100c0}}},
		{0x011, 7, 0, 1, 0x8421, 2, 0xc, 0, {{0xaa00ba0, 0xc00, 0x8a009a0, 0xc00}, {0x1c110c11, 0xc00}}},
		{0x211, 7, 0, 1, 1, 2, 0xc080000, 0x1400, {{0, 0, 0x48200000, 0xc0}, {0x3c011c02, 0xc00}}}
	};
	unsigned long billboard, blur;
	unsigned i, registers[DRAW_ATTRIBUTES];

	if (!material_sun_glow_shaders(&billboard, &blur)) return;
	map_loading_cached_programs(0, SDL_arraysize(passes));
	for (i = 0; i < SDL_arraysize(passes); i++)
	{
		struct vulkan_draw draw = {0};
		struct vulkan_state state = {0};
		struct vulkan_pipeline *key = &draw.pipeline;
		int screen = i != 2 && i != 3;
		const struct vertex_shader_object *program = vertex_shader_from_handle(screen ? billboard : blur);

		if (!program) continue;
		state.formats[2] = vulkan_instructions(&state.shader, program);
		state.shader.modes = passes[i].modes;
		state.shader.stages = passes[i].stages;
		state.shader.abcd = passes[i].abcd;
		state.shader.efg = passes[i].efg;
		memcpy(state.shader.combiner, passes[i].combiner, sizeof(passes[i].combiner));
		vulkan_immediate_layout(&key->layout, passes[i].written, registers);
		vulkan_constants(&key->layout, FALSE);
		key->attached = screen;
		key->topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_FAN;
		key->cull = VK_CULL_MODE_FRONT_BIT;
		key->colour = passes[i].colour;
		key->depth = passes[i].depth;
		key->compare = xgpu_reversed_depth ? VK_COMPARE_OP_GREATER_OR_EQUAL : VK_COMPARE_OP_LESS_OR_EQUAL;
		key->blend = passes[i].blend;
		key->source = i == 3 ? VK_BLEND_FACTOR_DST_ALPHA : VK_BLEND_FACTOR_SRC_ALPHA;
		key->destination = i == 3 ? VK_BLEND_FACTOR_ZERO : VK_BLEND_FACTOR_ONE;
		vulkan_prepare_material(&draw, &state, screen && hdr.active, screen && (hdr.dithering || hdr.ten_bit_window),
			screen ? anti_aliasing_samples : 1);
		map_loading_cached_programs(i + 1, SDL_arraysize(passes));
	}
	vulkan_finish_preparation();
}

/* Material preparation supplies a model declaration but no geometry.
   Prepare the packed strip layout and leave any other stride or topology
   to the recorded pipelines or the first real draw. */
static void vulkan_material_draw(void)
{
	const struct vertex_shader_object *program = current_program();
	struct vulkan_draw draw = {0};
	struct vulkan_state state = {0};
	int deep = hdr.dithering || hdr.ten_bit_window;

	if (!device.vertex_shader || device.fixed_function || !vulkan_program(&draw, &state)) return;
	draw.pipeline.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP;
	draw.pipeline.attached = 1;
	vulkan_raster(&draw);
	if (!vulkan_streams(&draw, &state, 0, 0, NULL, 0, 0)) return;
	if (material_preparing & MATERIAL_PREPARE_STOCK)
	{
		if (per_pixel_lighting()) state.lighting[0] = program->lighting.lights;
		vulkan_prepare_material(&draw, &state, hdr.active, deep, anti_aliasing_samples);
	}
	if ((material_preparing & MATERIAL_PREPARE_SHADOWS) && program->shadow_model)
	{
		state.lighting[0] = program->plasma_lighting.lights;
		state.lighting[2] = 3;
		draw.shadow_filter = modern_shadows_filter();
		/* A view can lose its last fixture or flashlight during play.
		   Prepare the same material without the spot map as well. */
		vulkan_prepare_material(&draw, &state, hdr.active, deep, anti_aliasing_samples);
		if (config_boolean("display.environment_fixtures") || config_boolean("display.flashlight_shadows"))
		{
			draw.spots = 1;
			vulkan_prepare_material(&draw, &state, hdr.active, deep, anti_aliasing_samples);
		}
	}
}

static void vulkan_submit_geometry(struct vulkan_draw *draw, struct vulkan_state *state)
{
	vulkan_submit(draw, state);
	if (hdr.active && device.render_target->Data == device.back_buffer.Data && hdr_alpha_clamp_required())
	{
		/* Keep the same geometry, depth and stencil tests and discards.
		Only the back buffer's alpha can change in the second pass. */
		draw->pipeline.colour = VK_COLOR_COMPONENT_A_BIT;
		draw->pipeline.operation = VK_BLEND_OP_MIN;
		draw->pipeline.write = 0;
		draw->write_mask = 0;
		state->shader.modes |= 1u << 20;
		vulkan_submit(draw, state);
	}
}

static void vulkan_draw_vertices(D3DPRIMITIVETYPE type, unsigned first, unsigned count, const WORD *source, BOOL immediate)
{
	static const unsigned topology[] = {
		0, VK_PRIMITIVE_TOPOLOGY_POINT_LIST, VK_PRIMITIVE_TOPOLOGY_LINE_LIST,
		VK_PRIMITIVE_TOPOLOGY_LINE_STRIP, VK_PRIMITIVE_TOPOLOGY_LINE_STRIP,
		VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP,
		VK_PRIMITIVE_TOPOLOGY_TRIANGLE_FAN, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST,
		VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_FAN
	};
	static const unsigned quad[] = { 0, 1, 2, 0, 2, 3 };
	struct vulkan_draw draw = {0};
	struct vulkan_state state = {0};
	struct draw_vertex *vertices;
	uint16_t *indices;
	unsigned long low = 0, high;
	unsigned size = count, elements = source ? count : 0, i, j;

	if (!count || count > 0x100000 || type < D3DPT_POINTLIST || type >= D3DPT_MAX || !vulkan_targets()) return;
	if (!immediate && !device.vertex_shader) return;
	if (!vulkan_program(&draw, &state)) return;
	if (surface_bloom_lightmap == _surface_bloom_sand) state.alpha[3] |= 1u << 31;
	draw.pipeline.topology = topology[type];
	vulkan_raster(&draw);
	if (source)
	{
		unsigned long generation = memory_watch_protected_generation((unsigned long)source, count * sizeof(*source));

		index_extent(source, count, generation, generation != 0, &low, &high);
		size = high - low + 1;
		if (first > 0xffffffffu - low) return;
		first += low;
	}
	if (type == D3DPT_QUADLIST) elements = count / 4 * 6;
	if (type == D3DPT_LINELOOP) elements = count + 1;
	if (elements && size > 65536) return;
	if (!immediate)
	{
		for (j = 0; j < device.vertex_shader->element_count; j++)
		{
			const struct vertex_element *e = &device.vertex_shader->elements[j];
			unsigned long long end;

			if (e->reg >= DRAW_ATTRIBUTES || e->stream >= 16) return;
			if (!device.streams[e->stream].data || e->type == D3DVSDT_NONE) continue;
			end = (unsigned long long)device.streams[e->stream].data + e->offset + e->bytes +
				((unsigned long long)first + size - 1) * device.streams[e->stream].stride;
			if (end > PLATFORM_CONTIGUOUS_SIZE) return;
		}
	}
	if (immediate)
		stats.streamed_bytes += vulkan_immediate(&draw.pipeline.layout, size, elements, &indices);
	else if (type == D3DPT_QUADLIST || type == D3DPT_LINELOOP ||
		!vulkan_streams(&draw, &state, first, size, source, elements, low))
	{
		vertices = vulkan_vertices(size, sizeof(*vertices), elements, &indices);
		stats.streamed_bytes += size * sizeof(*vertices);
		for (i = 0; i < size; i++)
		{
			struct draw_vertex *v = &vertices[i];

			memcpy(v->value, device.attributes, sizeof(v->value));
			for (j = 0; j < device.vertex_shader->element_count; j++)
			{
				const struct vertex_element *e = &device.vertex_shader->elements[j];
				const unsigned char *base;

				if (!device.streams[e->stream].data || e->type == D3DVSDT_NONE) continue;
				base = PLATFORM_PHYSICAL_TO_VIRTUAL(device.streams[e->stream].data);
				if (!nv2a_attribute(e->type, base + (i + first) * device.streams[e->stream].stride + e->offset,
					v->value[e->reg])) return;
			}
		}
	}
	else indices = NULL;
	if (indices)
	{
		for (i = 0; i < elements; i++)
		{
			unsigned index = type == D3DPT_QUADLIST ? (i / 6) * 4 + quad[i % 6] : i == count ? 0 : i;

			indices[i] = source ? source[index] - low : index;
		}
		stats.streamed_bytes += elements * sizeof(*indices);
	}
	vulkan_submit_geometry(&draw, &state);
	if (immediate) stats.immediate_draws++;
	else stats.draws++;
}

static void vulkan_clear_rect(DWORD flags, float *rgba, float z, DWORD stencil, int x, int y, int w, int h)
{
	unsigned channels = (flags & D3DCLEAR_TARGET) >> 4;
	unsigned mask = (flags & (D3DCLEAR_ZBUFFER | D3DCLEAR_STENCIL)) << 1;

	int right = target_pixel((float)(x + w), 0);
	int bottom = target_pixel((float)(y + h), 1);

	x = target_pixel((float)x, 0);
	y = target_pixel((float)y, 1);
	w = right - x;
	h = bottom - y;
	if (w <= 0 || h <= 0) return;
	vulkan_clear(mask | (channels == 15), rgba, xgpu_reversed_depth ? 1 - z : z, stencil, x, y, w, h);
	if (channels && channels != 15)
	{
		struct vulkan_draw draw = {0};
		struct vulkan_state state = {0};
		struct draw_vertex *vertices;
		uint16_t *indices;
		int i;

		draw.viewport[0] = x;
		draw.viewport[1] = y;
		draw.viewport[2] = w;
		draw.viewport[3] = h;
		draw.far_z = 1;
		draw.pipeline.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
		draw.pipeline.colour = channels;
		state.shader.abcd = 4 << 8;
		state.shader.efg = 0x14 << 8;
		vertices = vulkan_vertices(3, sizeof(*vertices), 0, &indices);
		memset(vertices, 0, 3 * sizeof(*vertices));
		for (i = 0; i < 3; i++)
		{
			vertices[i].value[0][0] = i == 1 ? 3 : -1;
			vertices[i].value[0][1] = i == 2 ? 3 : -1;
			vertices[i].value[0][3] = 1;
			memcpy(vertices[i].value[3], rgba, 16);
		}
		vulkan_submit(&draw, &state);
	}
}
