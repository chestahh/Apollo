/*
VULKAN_PROBE.C

Exercise the desktop Vulkan queue without a window, map or game process.
*/

/* ---------- headers */

#include "vulkan_target.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if !defined(_M_IX86) && !defined(__i386__)
#error Build the desktop probe for 32-bit x86.
#endif

#ifdef __linux__
/* (the game's -malign-double would change the stride of the driver's heap array) */
_Static_assert(sizeof(VkMemoryHeap) == 12, "Use Linux i386 alignment for Vulkan");
#endif

/* ---------- private code */

static int read_number(
	const char *text,
	uint32_t *value)
{
	char *end;
	unsigned long number;

	if (*text < '0' || *text > '9')
		return 0;
	errno = 0;
	number = strtoul(text, &end, 10);
	if (errno || *end || number >= UINT32_MAX)
		return 0;
	*value = (uint32_t)number;
	return 1;
}

/* ---------- public code */

int main(
	int argc,
	char **argv)
{
	struct vulkan_probe probe = {0};
	struct draw_batch batch = {0};
	const char *draws = NULL;
	uint32_t requested = AUTOMATIC_DEVICE, samples = 0;
	uint32_t count = 3 * FRAME_COUNT;
	int list = 0, validate = 0, frames = 0;
	int i, success;

	for (i = 1; i < argc; i++)
	{
		if (!strcmp(argv[i], "--validate"))
			validate = 1;
		else if (!strcmp(argv[i], "--list"))
			list = 1;
		else if (!strcmp(argv[i], "--clear") && probe.mode == probe_queue)
			probe.mode = probe_clear;
		else if (!strcmp(argv[i], "--triangle") && probe.mode == probe_queue)
			probe.mode = probe_triangle;
		else if ((!strcmp(argv[i], "--depth") || !strcmp(argv[i], "--reversed-depth")) &&
			probe.mode == probe_queue)
		{
			probe.mode = probe_depth;
			probe.reversed = !strcmp(argv[i], "--reversed-depth");
		}
		else if (!strcmp(argv[i], "--reference") && probe.mode == probe_queue)
			probe.mode = probe_reference;
		else if (!strcmp(argv[i], "--soft") && probe.mode == probe_queue)
			probe.mode = probe_soft;
		else if (!strcmp(argv[i], "--draws") && i + 1 < argc && probe.mode == probe_queue)
		{
			probe.mode = probe_draws;
			draws = argv[++i];
		}
		else if (!strcmp(argv[i], "--nv2a") && i + 1 < argc &&
			(probe.mode == probe_queue || probe.mode == probe_nv2a) && probe.program_count < MAX_DRAW_PROGRAMS)
		{
			if (!strncmp(argv[i + 1], "--", 2))
				goto usage;
			probe.mode = probe_nv2a;
			if (!nv2a_read_draw(argv[++i], &probe.programs[probe.program_count], NULL))
				return EXIT_FAILURE;
			probe.program_count++;
		}
		else if (!strcmp(argv[i], "--samples") && !samples && i + 1 < argc)
		{
			if (!read_number(argv[++i], &samples) ||
				(samples != 1 && samples != 2 && samples != 4 && samples != 8))
				goto usage;
		}
		else if (!strcmp(argv[i], "--resize"))
			probe.resize = 1;
		else if (!strcmp(argv[i], "--capture") && !probe.capture && i + 1 < argc)
		{
			probe.capture = argv[++i];
			if (!*probe.capture || !strncmp(probe.capture, "--", 2))
				goto usage;
		}
		else if (!strcmp(argv[i], "--device") && i + 1 < argc)
		{
			if (!read_number(argv[++i], &requested))
				goto usage;
		}
		else if (!strcmp(argv[i], "--frames") && i + 1 < argc)
		{
			if (!read_number(argv[++i], &count) || !count)
				goto usage;
			frames = 1;
		}
		else
			goto usage;
	}
	if ((list && (requested != AUTOMATIC_DEVICE || frames || probe.mode != probe_queue)) ||
		(probe.capture && probe.mode == probe_queue) ||
		((samples || probe.resize) && probe.mode != probe_depth))
		goto usage;

	if (draws)
	{
		if (frames || !probe.capture || !strcmp(draws, probe.capture))
			goto usage;
		if (!vulkan_read_draws(&batch, draws, &count))
			return EXIT_FAILURE;
		probe.draws = &batch;
		batch.output = fopen(probe.capture, "wb");
		if (!batch.output)
		{
			perror(probe.capture);
			free(batch.input);
			return EXIT_FAILURE;
		}
	}
	probe.samples = (VkSampleCountFlagBits)(samples ? samples : 1);
	success = vulkan_open(&probe, validate, requested, list);
	if (success && !list)
		success = vulkan_submit_frames(&probe, count);
	vulkan_close(&probe);
	if (batch.output && fclose(batch.output))
		success = 0;
	free(batch.input);
	if (validate)
		printf("validation errors: %u\n", probe.errors);
	return success && !probe.errors ? EXIT_SUCCESS : EXIT_FAILURE;

usage:
	fprintf(stderr, "usage: vulkan_probe [--validate] [--list | [--device INDEX] [--frames COUNT]"
		" [--clear | --triangle | --depth | --reversed-depth | --reference | --soft | --draws FILE | --nv2a DRAW [--nv2a DRAW]]"
		" [--samples 1|2|4|8]"
		" [--resize] [--capture FILE]]\n");
	return EXIT_FAILURE;
}
