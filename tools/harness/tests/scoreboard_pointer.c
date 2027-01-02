/* The desktop scoreboard uses the whole back buffer, including the space
   outside the middle 640 pixels on a wide screen. */
#include "harness.h"
#include <math.h>

#define HALO_VULKAN 1
typedef int BOOL;
typedef int GLint;
static int vulkan_ready;
static struct { int back_buffer, gl_ready; } device;
struct render_target_entry { struct { int width, height, gl_width, gl_height; } target; };
static float screen_scale[] = { 2, 2 };

static struct render_target_entry *render_target_get(int *buffer)
{
	static struct render_target_entry entry = { { 800, 480, 1600, 960 } };

	CHECK(device.gl_ready && !vulkan_ready && buffer == &device.back_buffer, "unexpected GL lookup");
	return &entry;
}

static void surface_dimensions(int *buffer, int *w, int *h, BOOL *depth)
{
	*w = 800;
	*h = 480;
	*depth = FALSE;
}

static void platform_video_window_size(int *w, int *h) { *w = 1000; *h = 700; }
static void platform_video_drawable_size(int *w, int *h) { *w = 2000; *h = 1400; }
static int halo_screen_width(void) { return 800; }
struct platform_ui_pointer;
static BOOL platform_scoreboard_pointer(BOOL offered, struct platform_ui_pointer *state);

#include "pointer.inc"

static BOOL platform_scoreboard_pointer(BOOL offered, struct platform_ui_pointer *state)
{
	state->x = 500;
	state->y = 350;
	state->click_x = 100;
	state->click_y = 150;
	state->moved = TRUE;
	state->left_clicks = 1;
	return offered;
}

int main(void)
{
	struct halo_ui_pointer pointer;

	CHECK(!halo_scoreboard_pointer_update(TRUE, &pointer), "no device");
	for (vulkan_ready = 1; vulkan_ready >= 0; vulkan_ready--)
	{
		device.gl_ready = !vulkan_ready;
		CHECK(halo_scoreboard_pointer_update(TRUE, &pointer), "active device");
		CHECK(pointer.x == 400 && pointer.y == 240 && pointer.moved, "centre of the window");
		CHECK(pointer.click_x == 80 && pointer.click_y == 80 && pointer.left_clicks == 1, "letterboxed click");
		CHECK(!halo_scoreboard_pointer_update(FALSE, &pointer) && !pointer.left_clicks, "stale click");
	}
	return 0;
}
