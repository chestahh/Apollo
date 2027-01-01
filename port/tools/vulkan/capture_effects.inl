/* Compiled only in build_capture.py's private copy of d3d8_gl.c. */
unsigned capture_particle_count;

int capture_fire(void)
{
	return getenv("HALO_CAPTURE_FIRE") != NULL;
}

int capture_flashlight(void)
{
	return getenv("HALO_CAPTURE_FLASHLIGHT") != NULL;
}

int capture_scope(void)
{
	return getenv("HALO_CAPTURE_SCOPE") != NULL;
}

int capture_actor(const char *name)
{
	const char *actor = getenv("HALO_CAPTURE_ACTOR");
	return actor && !strcmp(actor, name);
}

extern unsigned char game_time_menu_scene(void);

int capture_post_path(char *path, const char *stage)
{
	extern long game_time_get(void);
	extern unsigned char game_time_initialized(void);
	static unsigned index;

	if (!getenv("HALO_CAPTURE_POST") || !game_time_initialized() || game_time_get() != 100) return 0;
	if (getenv("HALO_CAPTURE_TRANSITIONS") && game_time_menu_scene()) return 0;
	snprintf(path, 512, "%s/b%03u-%s", config_string("debug.screenshot_directory"), index++, stage);
	return 1;
}

#ifndef HALO_VULKAN
static void capture_window_gl(int width, int height)
{
	char path[512], file[600];
	unsigned stride = hdr.float_window ? 8 : 4;
	GLenum type = hdr.float_window ? GL_HALF_FLOAT : hdr.ten_bit_window ? GL_UNSIGNED_INT_2_10_10_10_REV : GL_UNSIGNED_BYTE;
	unsigned char *pixels;
	FILE *output;
	int row;

	if (!capture_post_path(path, "window")) return;
	snprintf(file, sizeof(file), "%s-%dx%d.%s", path, width, height,
		hdr.float_window ? "rgba16f" : hdr.ten_bit_window ? "rgb10" : "rgba8");
	pixels = malloc(width * height * stride);
	output = fopen(file, "wb");
	if (!pixels || !output) abort();
	glReadPixels(0, 0, width, height, GL_RGBA, type, pixels);
	for (row = height - 1; row >= 0; row--)
		if (fwrite(pixels + row * width * stride, stride, width, output) != width) abort();
	fclose(output);
	free(pixels);
}

void capture_post_gl(const char *stage, GLuint texture, unsigned width, unsigned height, GLenum format)
{
	char path[512], file[600];
	GLuint framebuffer;
	GLint read;
	unsigned stride = format == GL_R8 ? 1 : format == GL_RGBA8 ? 4 : 8;
	GLenum type = stride < 8 ? GL_UNSIGNED_BYTE : format == GL_RGBA16F ? GL_HALF_FLOAT : GL_UNSIGNED_SHORT;
	void *pixels;
	FILE *out;

	if (!capture_post_path(path, stage)) return;
	pixels = malloc(width * height * stride);
	if (!pixels) abort();
	glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &read);
	glGenFramebuffers(1, &framebuffer);
	glBindFramebuffer(GL_READ_FRAMEBUFFER, framebuffer);
	glFramebufferTexture2D(GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, texture, 0);
	glPixelStorei(GL_PACK_ALIGNMENT, 1);
	glReadPixels(0, 0, width, height, stride == 1 ? GL_RED : GL_RGBA, type, pixels);
	glPixelStorei(GL_PACK_ALIGNMENT, 4);
	glBindFramebuffer(GL_READ_FRAMEBUFFER, read);
	glDeleteFramebuffers(1, &framebuffer);
	if (glGetError() != GL_NO_ERROR) abort();
	snprintf(file, sizeof(file), "%s-%ux%u.post", path, width, height);
	out = fopen(file, "wb");
	if (!out || fwrite(pixels, width * height * stride, 1, out) != 1 || fclose(out)) abort();
	free(pixels);
}
#endif

void capture_effect(const char *name, int target, int window)
{
	extern long game_time_get(void);
	extern unsigned char game_time_initialized(void);
	static unsigned index;
	long tick;
	char path[512];

	if (!strcmp(name, "sky")) capture_particle_count = 0;
	if (!game_time_initialized()) return;
	if (getenv("HALO_CAPTURE_TRANSITIONS") && game_time_menu_scene()) return;
	tick = game_time_get();
	/* Compare consecutive frames during zoom and a view on either side.
	   A blur difference can disappear before the final flash. */
	if (tick != 100 && (!getenv("HALO_CAPTURE_SUN") || (tick != 60 && tick != 99 && tick != 140))) return;
	if (!strcmp(name, "particles")) platform_log("particle sprites %u", capture_particle_count);
	snprintf(path, sizeof(path), "%s/p%03u-%d-%d-%s", config_string("debug.screenshot_directory"),
		index++, target, window, name);
#ifdef HALO_VULKAN
	{
		extern void capture_effect_vk(unsigned id, const char *path);
		capture_effect_vk(vulkan_surface(device.render_target), path);
	}
#else
	{
		struct render_target_entry *entry = render_target_get(device.render_target);
		GLint read, draw;
		unsigned width, height, stride;
		GLenum type;
		char file[600];
		void *pixels;
		FILE *out;

		if (!entry) abort();
		width = entry->target.gl_width;
		height = entry->target.gl_height;
		stride = entry->target.format == GL_RGBA8 ? 4 : 8;
		type = stride == 4 ? GL_UNSIGNED_BYTE : entry->target.format == GL_RGBA16F ? GL_HALF_FLOAT : GL_UNSIGNED_SHORT;
		pixels = malloc(width * height * stride);
		if (!pixels) abort();
		draw_flush();
		glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &read);
		glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &draw);
		render_target_resolve(&entry->target);
		glBindFramebuffer(GL_READ_FRAMEBUFFER, framebuffer_get(entry->target.texture, 0));
		glReadPixels(0, 0, width, height, GL_RGBA, type, pixels);
		glBindFramebuffer(GL_READ_FRAMEBUFFER, read);
		glBindFramebuffer(GL_DRAW_FRAMEBUFFER, draw);
		if (glGetError() != GL_NO_ERROR) abort();
		snprintf(file, sizeof(file), "%s-%ux%u.%s", path, width, height, stride == 4 ? "rgba" : "half");
		out = fopen(file, "wb");
		if (!out || fwrite(pixels, width * height * stride, 1, out) != 1 || fclose(out)) abort();
		free(pixels);
	}
#endif
}

/* Use the same writes as the menu. Record the frame drawn with the
   previous values before choosing settings for the next frame. */
static int capture_settings(long tick)
{
	static const struct
	{
		int tick;
		const char *bloom, *aa;
		int hdr;
	} changes[] = {
		{40, "off", "off", 0},
		{60, "stronger", "msaa2x", 0},
		{70, "strong", "msaa4x", 1},
		{80, "default", "off", 0},
		{100, "default", "smaa", 0},
		{110, "default", "fxaa", 0},
		{120, "default", "off", 0},
		{140, NULL, NULL, 0}
	};
	static unsigned next;

	if (next == sizeof(changes) / sizeof(changes[0]) || tick != changes[next].tick) return 0;
	platform_log("settings %lu tick %ld bloom %s selected %d mask %d aa %s samples %d hdr %d",
		device.frame, tick, config_string("display.bloom"), config_boolean("display.surface_bloom"),
		(int)surface_bloom_enabled, config_string("display.anti_aliasing"), (int)anti_aliasing_samples, (int)hdr.active);
	if (changes[next].bloom && (!config_write("display.bloom", changes[next].bloom) ||
		!config_write("display.anti_aliasing", changes[next].aa) ||
		!config_write_boolean("display.hdr", changes[next].hdr))) abort();
	next++;
	return 1;
}

static void capture_visibility(long tick)
{
	static ULONGLONG ended[VISIBILITY_TEST_SLOTS], counted[VISIBILITY_TEST_SLOTS];
	unsigned i;

	for (i = 0; i < VISIBILITY_TEST_SLOTS; i++)
	{
		if (ended[i] == device.visibility_ended[i] && counted[i] == device.visibility_counted[i]) continue;
		ended[i] = device.visibility_ended[i];
		counted[i] = device.visibility_counted[i];
		platform_log("visibility %ld %u %u %u %u", tick, i, (unsigned)ended[i],
			(unsigned)counted[i], device.visibility_known[i]);
	}
}
