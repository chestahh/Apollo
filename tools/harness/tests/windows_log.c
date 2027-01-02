/*
WINDOWS_LOG.C

Open the previous launch's log with and without a console.
*/

#include "harness.h"

#define HALO_VULKAN
static int log_open;
#include "log.inc"

int main(int argc, char **argv)
{
	open_game_log(argv[1]);
	if (!log_open)
	{
		/* A closed stream raises the Windows runtime's invalid parameter exception. */
		return fputs("no log\n", stderr) == EOF;
	}
	fprintf(stderr, "game started\n");
	return 0;
}
