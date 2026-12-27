/*
NV2A_GEOMETRY.C

Expand vertex elements to the float registers seen by the shader. Keep
the guest index values so a mirrored range can use a negative base vertex.
*/

/* ---------- headers */

#include "nv2a_draw.h"
#ifdef HALO_VULKAN
#include "xgpu.h"
#else
#include "draw_formats.h"
#endif

#include <string.h>

/* ---------- private code */

int nv2a_attribute(unsigned type, const void *bytes, float *value)
{
	const uint8_t *data = bytes;
	unsigned count = type >> 4, i;
	uint32_t packed;

	value[0] = value[1] = value[2] = 0;
	value[3] = 1;
	if (type == D3DVSDT_NORMPACKED3)
	{
		memcpy(&packed, bytes, 4);
		value[0] = ((int32_t)(packed << 21) >> 21) / 1023.0f;
		value[1] = ((int32_t)(packed << 10) >> 21) / 1023.0f;
		value[2] = ((int32_t)packed >> 22) / 511.0f;
		return 1;
	}
	if (type == D3DVSDT_D3DCOLOR)
	{
		for (i = 0; i < 4; i++)
			value[i] = data[i < 3 ? 2 - i : 3] / 255.0f;
		return 1;
	}
	if (type == D3DVSDT_FLOAT2H)
		count = 3;
	if (!count || count > 4)
		return 0;
	for (i = 0; i < count; i++)
	{
		int16_t component;

		switch (type & 15)
		{
		case D3DVSDT_FLOAT1 & 15:
			memcpy(&value[i], data + i * 4, 4);
			break;
		case D3DVSDT_SHORT1 & 15:
		case D3DVSDT_NORMSHORT1 & 15:
			memcpy(&component, data + i * 2, 2);
			if ((type & 15) == (D3DVSDT_SHORT1 & 15))
				value[i] = (float)component;
			else
				value[i] = component == -32768 ? -1 : component / 32767.0f;
			break;
		case D3DVSDT_PBYTE1 & 15:
			value[i] = data[i] / 255.0f;
			break;
		default:
			return 0;
		}
	}
	return 1;
}

static void transform(float *position, const float matrix[4][4])
{
	float v[4];
	unsigned i;

	memcpy(v, position, sizeof(v));
	for (i = 0; i < 4; i++)
		position[i] = v[0] * matrix[0][i] + v[1] * matrix[1][i] + v[2] * matrix[2][i] + v[3] * matrix[3][i];
}

static int indices(const struct draw_input *draw, uint16_t *out, struct draw_range *range)
{
	uint16_t v[DRAW_VERTICES];
	unsigned i, n = draw->count, low = DRAW_VERTICES, high = 0, count = 0;

	for (i = 0; i < n; i++)
	{
		v[i] = draw->source == draw_indexed ? draw->indices[i] : (uint16_t)i;
		if (v[i] < low)
			low = v[i];
		if (v[i] > high)
			high = v[i];
	}
	range->first = low;
	range->vertices = high - low + 1;
	range->topology = draw_triangles;
	range->indexed = 1;
	switch (draw->primitive)
	{
	case D3DPT_POINTLIST:
	case D3DPT_LINELIST:
	case D3DPT_TRIANGLELIST:
		if (draw->primitive == D3DPT_POINTLIST)
			range->topology = draw_points;
		if (draw->primitive == D3DPT_LINELIST)
			range->topology = draw_lines;
		range->indexed = draw->source == draw_indexed;
		memcpy(out, v, n * sizeof(*v));
		count = n;
		break;
	case D3DPT_LINELOOP:
	case D3DPT_LINESTRIP:
		range->topology = draw_lines;
		for (i = 1; i < n + (draw->primitive == D3DPT_LINELOOP); i++)
		{
			out[count++] = v[i - 1];
			out[count++] = v[i % n];
		}
		break;
	case D3DPT_TRIANGLESTRIP:
	case D3DPT_QUADSTRIP:
	case D3DPT_TRIANGLEFAN:
	case D3DPT_POLYGON:
		for (i = 2; i < n; i++)
		{
			unsigned fan = draw->primitive == D3DPT_TRIANGLEFAN || draw->primitive == D3DPT_POLYGON;

			out[count++] = v[fan ? 0 : i - 2 + (i & 1)];
			out[count++] = v[fan ? i - 1 : i - 1 - (i & 1)];
			out[count++] = v[i];
		}
		break;
	case D3DPT_QUADLIST:
		for (i = 0; i + 3 < n; i += 4)
		{
			out[count++] = v[i];
			out[count++] = v[i + 1];
			out[count++] = v[i + 2];
			out[count++] = v[i];
			out[count++] = v[i + 2];
			out[count++] = v[i + 3];
		}
		break;
	}
	range->count = count;
	return count != 0;
}

/* ---------- public code */

int nv2a_geometry(const struct draw_input *draw, struct draw_geometry *geometry, struct draw_range *range)
{
	struct draw_vertex current = {0};
	unsigned i, j;

	if (!nv2a_draw_valid(draw) || !indices(draw, geometry->indices, range))
		return 0;
	for (i = 0; i < DRAW_ATTRIBUTES; i++)
		current.value[i][3] = 1;
	for (i = 0; i < range->vertices; i++)
	{
		const struct draw_vertex *src = &draw->vertices[draw->base + range->first + i];
		struct draw_vertex *dst = &geometry->vertices[i];

		if (draw->source == draw_immediate)
		{
			/* (register zero emits the current values, including earlier writes) */
			unsigned mask = draw->indices[i];

			if (!(mask & 1))
				return 0;
			for (j = 0; j < DRAW_ATTRIBUTES; j++)
				if (mask & (1u << j))
					memcpy(current.value[j], src->value[j], sizeof(current.value[j]));
			*dst = current;
		}
		else
		{
			*dst = *src;
			if (!nv2a_attribute(draw->format, src->value[3], dst->value[3]))
				return 0;
		}
		if (!draw->state.length)
			for (j = 0; j < 3; j++)
				transform(dst->value[0], draw->transforms[j]);
	}
	return 1;
}
