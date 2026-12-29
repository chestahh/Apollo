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

void capture_effect(const char *name, int target, int window)
{
	extern long game_time_get(void);
	extern unsigned char game_time_initialized(void);
	static unsigned index;
	long tick;
	char path[512];

	if (!strcmp(name, "sky")) capture_particle_count = 0;
	if (!game_time_initialized()) return;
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
		unsigned width, height;
		char file[600];
		void *pixels;
		FILE *out;

		if (!entry) abort();
		width = entry->target.gl_width;
		height = entry->target.gl_height;
		pixels = malloc(width * height * 4);
		if (!pixels) abort();
		draw_flush();
		glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &read);
		glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &draw);
		render_target_resolve(&entry->target);
		glBindFramebuffer(GL_READ_FRAMEBUFFER, framebuffer_get(entry->target.texture, 0));
		glReadPixels(0, 0, width, height, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
		glBindFramebuffer(GL_READ_FRAMEBUFFER, read);
		glBindFramebuffer(GL_DRAW_FRAMEBUFFER, draw);
		if (glGetError() != GL_NO_ERROR) abort();
		snprintf(file, sizeof(file), "%s-%ux%u.rgba", path, width, height);
		out = fopen(file, "wb");
		if (!out || fwrite(pixels, width * height * 4, 1, out) != 1 || fclose(out)) abort();
		free(pixels);
	}
#endif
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
