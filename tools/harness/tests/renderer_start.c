/*
RENDERER_START.C

Exercise the desktop renderer choice with a window that can fail
on either attempt. No graphics device or visible dialogs.
*/

#include "harness.h"
#include <setjmp.h>
#include "types.inc"

typedef int BOOL;
enum { _window_color_none, SDL_MESSAGEBOX_ERROR, SDL_MESSAGEBOX_WARNING, SDL_MESSAGEBOX_INFORMATION };

static struct vulkan_error error;
static jmp_buf done;
static const char *mode;
static const char *choice = "auto";
static int platform_vulkan, platform_window_color, platform_window, platform_gl_context;
static int renderer_restart_pending, restart_on_exit, quit;
static int attempts, answer, questions, notices, saved, logged, warnings, errors, stopped;

#define IS(name) (!strcmp(mode, name))
#define config_string(key) choice
#define config_boolean(key) (!strcmp(key, "debug.hidden_window") ? IS("hidden") || IS("hidden-fatal") : IS("already-shown"))
#define SDL_strcasecmp strcmp
#define SDL_GetError() "window failed"
#define SDL_strlcpy(to, from, size) snprintf(to, size, "%s", from)
#define SDL_ShowSimpleMessageBox(flags, title, text, owner) show(flags, text)
#define platform_log(...) ((void)0)
#define platform_sdl_initialize() TRUE
#define platform_video_shutdown() (platform_window = 0)
#define driver_threading_context(vendor) ((void)0)
#define vulkan_settings(text, size) ((void)0)
#define getenv(name) ((IS("override") || IS("save-override")) ? choice : NULL)
#define platform_request_quit() (quit++)

static const struct vulkan_error *vulkan_startup_error(void)
{
	return &error;
}

static int platform_video_initialize(unsigned long width, unsigned long height)
{
	CHECK(!platform_window, "old window still open");
	if (attempts) CHECK(platform_window_color == _window_color_none, "old window format");
	platform_window_color = 1;
	platform_window = 1;
	attempts++;
	if (platform_vulkan)
		return IS("auto") || IS("vulkan");
	return !IS("opengl-failed");
}

static BOOL start_gl(void)
{
	CHECK(platform_window && !platform_vulkan, "wrong window for OpenGL");
	platform_gl_context = TRUE;
	return !IS("buffers-failed");
}

static int vulkan_log_error(const struct vulkan_error *failure, const char *stage)
{
	CHECK(strstr(failure->details, "test detail"), "missing detail");
	logged++;
	return !IS("unwritable");
}

static int platform_ask(const char *title, const char *text, const char *const *labels, int count, int default_index)
{
	if (!strncmp(mode, "save-", 5))
	{
		CHECK(saved && !quit && count == 2 && default_index == 1 && !strcmp(labels[0], "Restart now") &&
			!strcmp(labels[1], "Later") && strstr(text, "leaves your current game"), "wrong restart offer");
		questions++;
		return IS("save-later");
	}
	CHECK(logged && !platform_window, "prompt before logging or closing the window");
	CHECK(count == 3 && default_index == 2 && !strcmp(labels[0], "Just this once") &&
		!strcmp(labels[1], "Always") && !strcmp(labels[2], "Cancel"), "wrong startup choices");
	CHECK(strstr(text, "Vulkan failed to start due to ") && strstr(text, "Switch to OpenGL?"), "%s", text);
	if (IS("unwritable"))
		CHECK(strstr(text, "couldn't write halo.log"), "promised an unavailable log");
	else
		CHECK(strstr(text, "More details can be found in halo.log."), "no log location");
	questions++;
	return answer;
}

static int show(int flags, const char *text)
{
	if (flags == SDL_MESSAGEBOX_INFORMATION)
	{
		CHECK(!strcmp(text, "Your device doesn't support Vulkan. OpenCE will use OpenGL."), "%s", text);
		notices++;
	}
	else if (flags == SDL_MESSAGEBOX_WARNING)
		warnings++;
	else
	{
		if (IS("fatal"))
			CHECK(logged && !strcmp(text, "Fatal error: Vulkan crashed due to a lost device. "
				"More details can be found in halo.log. Restart your game and try again."), "%s", text);
		errors++;
	}
	return TRUE;
}

static int config_write_boolean(const char *key, int value)
{
	CHECK(!strcmp(key, "display.vulkan_notice_shown") && value && notices, "wrong notice flag");
	return TRUE;
}

static int config_write(const char *key, const char *value)
{
	if (!strncmp(mode, "save-", 5))
	{
		CHECK(!strcmp(key, "display.renderer") && !IS("save-override"), "unexpected save");
		if (IS("save-read-only")) return FALSE;
		choice = value;
		saved++;
		return TRUE;
	}
	CHECK(attempts == 2 && platform_gl_context && !IS("buffers-failed"), "saved before OpenGL started");
	CHECK(!strcmp(key, "display.renderer") && !strcmp(value, "opengl"), "wrong choice");
	if (IS("read-only")) return FALSE;
	saved++;
	return TRUE;
}

static void __attribute__((noreturn)) stop(int status)
{
	CHECK(status == EXIT_FAILURE, "wrong failure status");
	stopped = 1;
	longjmp(done, 1);
}

#define exit stop
#include "under_test.inc"
#undef exit

int main(int argc, char **argv)
{
	static enum platform_renderer renderer;

	mode = argv[1];
	if (!strncmp(mode, "save-", 5))
	{
		int failed = IS("save-override") || IS("save-read-only");
		int offer = IS("save-auto") || IS("save-opengl") || IS("save-vulkan") || IS("save-later");
		int active = IS("save-opengl") || IS("save-running");
		const char *value = active ? "opengl" : "vulkan";

		platform_vulkan = active;
		if (IS("save-auto") || IS("save-unsupported") || IS("save-running"))
		{
			choice = active ? "vulkan" : "opengl";
			value = "auto";
		}
		if (IS("save-unchanged")) value = choice;
		error.unsupported = IS("save-unsupported");
		CHECK(platform_renderer_save(value) == !failed && !questions, "wrong save result");
		renderer_restart_offer();
		renderer_restart_offer();
		CHECK(warnings == failed && saved == (!failed && !IS("save-unchanged")), "wrong save count");
		CHECK(questions == offer && quit == (offer && !IS("save-later")) && quit == restart_on_exit, "wrong restart");
		CHECK(platform_vulkan == active, "switched during play");
		return 0;
	}
	if (IS("opengl")) choice = "opengl";
	if (IS("forced-unsupported") || IS("vulkan")) choice = "vulkan";
	platform_vulkan = !IS("opengl");
	error.unsupported = IS("unsupported") || IS("already-shown") || IS("forced-unsupported");
	strcpy(error.details, "test detail");
	if (IS("fatal") || IS("hidden-fatal"))
	{
		strcpy(error.reason, "a lost device");
		vulkan_fatal_error(&error);
		CHECK(logged == 1 && errors == IS("fatal") && !attempts && !questions && !saved, "wrong fatal action");
		return 0;
	}
	if (IS("always") || IS("read-only") || IS("override") || IS("opengl-failed") || IS("buffers-failed")) answer = 1;
	if (IS("cancel")) answer = 2;
	if (IS("closed")) answer = -1;
	if (!setjmp(done)) renderer = platform_start_renderer(640, 480, start_gl);
	CHECK(saved == IS("always"), "unexpected preference change");
	CHECK(warnings == (IS("override") || IS("read-only")), "wrong save warning");
	CHECK(notices == IS("unsupported"), "wrong notice count");
	if (IS("opengl") || IS("auto") || IS("vulkan"))
	{
		CHECK(renderer == (IS("opengl") ? _platform_renderer_opengl : _platform_renderer_vulkan), "wrong renderer");
		CHECK(attempts == 1 && !questions && !logged && !stopped, "retried a working renderer");
		return 0;
	}
	CHECK(questions == !(IS("unsupported") || IS("already-shown") || IS("hidden")), "wrong question count");
	CHECK(stopped == (IS("closed") || IS("cancel") || IS("hidden") || IS("opengl-failed") || IS("buffers-failed")), "wrong exit");
	CHECK(attempts == (IS("closed") || IS("cancel") || IS("hidden") ? 1 : 2), "wrong startup attempts");
	CHECK(stopped || renderer == _platform_renderer_opengl, "wrong recovery");
	CHECK(errors == (IS("opengl-failed") || IS("buffers-failed")), "wrong error count");
	return 0;
}
