#include "harness.h"
/* display.hdr's half-float back buffer (d3d8_gl.c): the draws that are drawn
again to stop alpha at one, as the Xbox's 8 bits did. One pixel stands for
the buffer; the fake GL blends into it as OpenGL does, stopping nothing. */

typedef unsigned long DWORD;
typedef int BOOL, GLint, GLsizei;
typedef unsigned int GLenum;
enum { GL_FALSE, GL_TRUE, GL_MIN = 0x8007 };
#include "states.inc"

struct pixel { float color, alpha; };
static struct pixel target;
static float drawn_color, drawn_alpha;
static int draws, clamp_pass, depth_writes, stencil_writes;
static struct { GLenum equation; int color, alpha, depth, stencil; } gl;
static struct { GLenum blend_equation; int color_mask, depth_mask, stencil_write_mask; } gl_state;
struct surface { DWORD Data; };
static struct { BOOL visibility_test_active; struct surface *render_target, back_buffer; } device;
static BOOL target_unclamped;
static DWORD D3D__RenderState[256];
struct nv2a_pixel_shader_key { unsigned char source_blend, hdr_alpha_clamp; };

static void glUniform1i(GLint location, GLint value)
{
	CHECK(location == 7, "not the program's alpha_clamp_pass");
	clamp_pass = value;
}
static void glBlendEquation(GLenum equation) { gl.equation = equation; }
static void glColorMask(int red, int green, int blue, int alpha)
{
	CHECK(red == green && green == blue, "a part of the colour");
	gl.color = red;
	gl.alpha = alpha;
}
static void glDepthMask(int mask) { gl.depth = mask; }
static void glStencilMask(int mask) { gl.stencil = mask; }

static float factor(DWORD name, float source, float destination)
{
	switch (name)
	{
	case D3DBLEND_ZERO: return 0.0f;
	case D3DBLEND_SRCCOLOR: case D3DBLEND_SRCALPHA: return source;
	case D3DBLEND_INVSRCALPHA: return 1.0f - source;
	case D3DBLEND_DESTCOLOR: return destination;
	default: return 1.0f;
	}
}

static void draw(void)
{
	float color = clamp_pass ? 1.0f : drawn_color, alpha = clamp_pass ? 1.0f : drawn_alpha;
	DWORD source = D3D__RenderState[D3DRS_SRCBLEND], destination = D3D__RenderState[D3DRS_DESTBLEND];

	draws++;
	depth_writes += gl.depth != 0;
	stencil_writes += gl.stencil != 0;
	if (gl.equation == GL_MIN)
	{
		color = color < target.color ? color : target.color;
		alpha = alpha < target.alpha ? alpha : target.alpha;
	}
	else
	{
		color = color * factor(source, color, target.color) + target.color * factor(destination, color, target.color);
		alpha = alpha * factor(source, alpha, target.alpha) + target.alpha * factor(destination, alpha, target.alpha);
	}
	if (gl.color)
		target.color = color;
	if (gl.alpha)
		target.alpha = alpha;
}
static void glDrawArrays(GLenum mode, GLint first, GLsizei count) { draw(); }
static void glDrawElements(GLenum mode, GLsizei count, GLenum type, const void *indices) { draw(); }
static void glDrawElementsBaseVertex(GLenum mode, GLsizei count, GLenum type, const void *indices, GLint base)
{
	draw();
}
#include "clamp.inc"

/* Record the two submissions before the local draw state goes away. */
enum { VK_COLOR_COMPONENT_A_BIT = 8, VK_BLEND_OP_MIN = 3 };
static struct { BOOL active; } hdr;
struct vulkan_draw
{
	struct { unsigned colour, operation, write; } pipeline;
	unsigned write_mask;
};
struct vulkan_state { struct { unsigned modes; } shader; };

static void vulkan_submit(const struct vulkan_draw *item, const struct vulkan_state *state)
{
	if (!draws)
	{
		CHECK(item->pipeline.colour == 15 && !item->pipeline.operation && item->pipeline.write &&
			item->write_mask == 127 && state->shader.modes == 1, "changed the original draw");
	}
	else
	{
		CHECK(item->pipeline.colour == VK_COLOR_COMPONENT_A_BIT && item->pipeline.operation == VK_BLEND_OP_MIN,
			"expected minimum into alpha alone");
		CHECK(!item->pipeline.write && !item->write_mask, "second draw wrote depth or stencil");
		CHECK(state->shader.modes == (1u << 20 | 1), "lost the texture mode or the alpha pass");
	}
	draws++;
}
#include "submit.inc"

/* prepare_draw's part: whether the draw is one drawn again */
static BOOL prepare(unsigned char source_blend)
{
	struct nv2a_pixel_shader_key key = { source_blend, 0 };

#include "key.inc"
	if (key.hdr_alpha_clamp)
		alpha_clamp_uniform = 7;
	return key.hdr_alpha_clamp;
}

static void state(DWORD source, DWORD destination)
{
	D3D__RenderState[D3DRS_ALPHABLENDENABLE] = TRUE;
	D3D__RenderState[D3DRS_COLORWRITEENABLE] = D3DCOLORWRITEENABLE_ALL;
	D3D__RenderState[D3DRS_BLENDOP] = D3DBLENDOP_ADD;
	D3D__RenderState[D3DRS_SRCBLEND] = source;
	D3D__RenderState[D3DRS_DESTBLEND] = destination;
	D3D__RenderState[D3DRS_BLENDCOLOR] = 0xffffffff;
	target_unclamped = TRUE;
	device.visibility_test_active = FALSE;
	gl_state.blend_equation = gl.equation = D3DBLENDOP_ADD;
	gl_state.color_mask = 15;
	gl.color = gl.alpha = TRUE;
	gl_state.depth_mask = gl.depth = TRUE;
	gl_state.stencil_write_mask = gl.stencil = 0x7f;
}

int main(int argc, char **argv)
{
	const char *case_name = argc > 1 ? argv[1] : "";
	int index;

	CASE("vulkan")
	{
		struct surface surface;

		device.render_target = &surface;
		device.back_buffer.Data = 1;
		for (index = 0; index < 5; index++)
		{
			struct vulkan_draw item = { { 15, 0, 1 }, 127 };
			struct vulkan_state shader = { { 1 } };

			state(D3DBLEND_DESTCOLOR, index == 4 ? D3DBLEND_ZERO : D3DBLEND_SRCCOLOR);
			hdr.active = index != 1;
			surface.Data = index == 2 ? 2 : 1;
			device.visibility_test_active = index == 3;
			draws = 0;
			vulkan_submit_geometry(&item, &shader);
			CHECK(draws == (index ? 1 : 2), "%d Vulkan draws for case %d", draws, index);
		}
	}
	else CASE("decals")
	{
		/* a vehicle's tread marks, one laid over another by each kind of draw */
		state(D3DBLEND_DESTCOLOR, D3DBLEND_SRCCOLOR);
		target.color = 0.5f;
		target.alpha = 0.75f;
		drawn_color = 0.75f;
		drawn_alpha = 1.0f;
		for (index = 0; index < 12; index++)
		{
			CHECK(prepare(0), "the double multiply is not drawn again");
			if (index % 3 == 0)
				draw_arrays(0, 0, 3);
			else if (index % 3 == 1)
				draw_elements(0, 3, 0, NULL);
			else
				draw_elements_base_vertex(0, 3, 0, NULL, 0);
			CHECK(target.alpha == 1.0f, "alpha is %f after decal %d", target.alpha, index + 1);
		}
		/* 0.5 times 2 * 0.75, twelve times: the light past white stays */
		CHECK(target.color > 64.8f && target.color < 65.0f, "the colour is %f", target.color);
		CHECK(draws == 24, "%d draws", draws);
		CHECK(depth_writes == 12 && stencil_writes == 12, "the second pass wrote depth or stencil");
		/* alpha already under one is the blend's own */
		target.alpha = 0.25f;
		prepare(0);
		draw_arrays(0, 0, 3);
		CHECK(target.alpha == 0.5f, "alpha under one became %f", target.alpha);
	}
	else CASE("state")
	{
		/* the masks and the equation as the draw had them, whichever they are */
		for (index = 0; index < 8; index++)
		{
			state(D3DBLEND_DESTCOLOR, D3DBLEND_SRCCOLOR);
			gl_state.color_mask = index & 1 ? 15 : 8;
			gl.color = index & 1;
			gl_state.depth_mask = gl.depth = (index & 2) != 0;
			gl_state.stencil_write_mask = gl.stencil = index & 4 ? 0x7f : 0;
			prepare(0);
			draw_arrays(0, 0, 3);
			CHECK(gl.equation == gl_state.blend_equation && !clamp_pass, "the blend was not put back");
			CHECK(gl.color == (index & 1) && gl.alpha, "the colour mask was not put back");
			CHECK(gl.depth == gl_state.depth_mask, "the depth mask was not put back");
			CHECK(gl.stencil == gl_state.stencil_write_mask, "the stencil mask was not put back");
		}
	}
	else CASE("which")
	{
		/* the game's blends: past one from alphas of at most one, or not */
		state(D3DBLEND_DESTCOLOR, D3DBLEND_SRCCOLOR);
		CHECK(prepare(0), "double multiply");
		state(D3DBLEND_ONE, D3DBLEND_ONE);
		CHECK(prepare(0), "add");
		state(D3DBLEND_SRCALPHA, D3DBLEND_INVSRCALPHA);
		CHECK(!prepare(0), "alpha blend");
		state(D3DBLEND_DESTCOLOR, D3DBLEND_ZERO);
		CHECK(!prepare(0), "multiply");
		draws = 0;
		draw_arrays(0, 0, 3);
		CHECK(draws == 1, "the draw after one drawn again was drawn again too");
		/* and not where it cannot matter, or would do harm */
		state(D3DBLEND_DESTCOLOR, D3DBLEND_SRCCOLOR);
		CHECK(!prepare(1), "a program without the pass");
		target_unclamped = FALSE;
		CHECK(!prepare(0), "a buffer of 8 bits");
		target_unclamped = TRUE;
		device.visibility_test_active = TRUE;
		CHECK(!prepare(0), "a visibility test would count it");
		device.visibility_test_active = FALSE;
		D3D__RenderState[D3DRS_COLORWRITEENABLE] = D3DCOLORWRITEENABLE_ALL & ~D3DCOLORWRITEENABLE_ALPHA;
		CHECK(!prepare(0), "alpha is not written");
		D3D__RenderState[D3DRS_COLORWRITEENABLE] = D3DCOLORWRITEENABLE_ALL;
		D3D__RenderState[D3DRS_ALPHABLENDENABLE] = FALSE;
		CHECK(!prepare(0), "nothing is blended");
	}
	else
		CHECK(0, "unknown case %s", case_name);
	return 0;
}
