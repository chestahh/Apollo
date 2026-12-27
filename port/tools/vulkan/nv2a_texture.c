/*
NV2A_TEXTURE.C

Decode one guest level for the draw fixture. The generated include uses
the same swizzle, colour and DXT routines as xbox_textures.c.
*/

/* ---------- headers */

#include "nv2a_draw.h"

#include <stdlib.h>
#include <string.h>

typedef unsigned long DWORD, D3DCOLOR;
typedef int BOOL;
#define TRUE 1
#define FALSE 0

#include "draw_texels.inl"

/* ---------- public code */

int nv2a_texture_supported(unsigned format)
{
	return format < sizeof(known_format) && known_format[format];
}

int nv2a_texture(unsigned format, const uint8_t *source, unsigned bytes,
	const uint32_t *palette, uint32_t *pixels)
{
	struct xgpu_texture_description description = {0};
	struct format_information info;
	unsigned long texels[DRAW_TEXELS], colours[256];
	unsigned i;

	if (!nv2a_texture_supported(format))
		return 0;
	info = format_information(format);
	description.width = description.height = 8;
	description.depth = 1;
	description.format = format;
	description.linear = info.linear;
	description.pitch = info.linear ? 64 : 8 * info.bytes;
	if (kind_compressed(info.kind))
	{
		if (bytes < 4u * info.bytes)
			return 0;
		dxt_decode_level(info.kind, source, 8, 8, 1, texels);
	}
	else
	{
		if (palette && info.kind == _texel_p8)
			memcpy(colours, palette, sizeof(colours));
		else
			palette = NULL;
		if (bytes < 8 * description.pitch ||
			!decode_level(&description, 0, source, palette ? colours : NULL, texels))
			return 0;
	}
	for (i = 0; i < DRAW_TEXELS; i++)
	{
		unsigned long c = texels[i];

		pixels[i] = (c & 0xff00ff00) | ((c >> 16) & 255) | ((c & 255) << 16);
	}
	return 1;
}
