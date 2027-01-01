/* Keep the bytes the GPU still reads, including after the stream fills. */
#include "harness.h"
#include <stdint.h>

typedef unsigned VkBuffer;
#define SDL_memset memset
#define SDL_arraysize(a) (sizeof(a) / sizeof((a)[0]))
#include "cache.inc"

static struct { struct geometry_cache geometry; } slot, *frame = &slot;
static unsigned geometry[1], geometry_offset[1];
static unsigned char mapped[GEOMETRY_BYTES], copy[GEOMETRY_BYTES], spill[GEOMETRY_BYTES];
static unsigned char data[GEOMETRY_BYTES];

static unsigned char *reserve(unsigned bytes, VkBuffer *buffer, unsigned *offset)
{
	*buffer = 2;
	*offset = 0;
	return spill;
}

#include "stream.inc"

int main(int argc, char **argv)
{
	struct geometry_cache *cache = &frame->geometry;
	unsigned half = GEOMETRY_BYTES / 2;
	unsigned offset;

	cache->buffer = 1;
	cache->copy = copy;
	cache->mapped = mapped;
	begin_geometry(cache);
	memset(data, 1, half);
	memset(data + half, 2, half);
	vulkan_stream(0, data, half, 1);
	offset = geometry_offset[0];
	vulkan_stream(0, data + half, half, 1);
	data[0] = 3;
	vulkan_stream(0, data, 4, 0);
	CHECK(geometry[0] == 2 && mapped[offset] == 1, "overflow replaced a pending draw");
	data[0] = 1;
	begin_geometry(cache);
	CHECK(!vulkan_stream(0, data, half, 1), "overflow discarded reused geometry");
	vulkan_stream(0, data, half + 1, 0);
	begin_geometry(cache);
	data[half] = 4;
	vulkan_stream(0, data + half, half, 2);
	CHECK(geometry[0] == 1 && mapped[geometry_offset[0]] == 4, "cold range was not reclaimed");
	CHECK(!vulkan_stream(0, data, half, 1) && mapped[offset] == 1, "reclaim overwrote a live range");

	/* Two versions at the same address share a probe chain. Keep the
	second version and reclaim the first, including its partial page. */
	cache->recording = ~0u;
	begin_geometry(cache);
	CHECK(vulkan_stream(0, data, GEOMETRY_PAGE + 1, 0), "recording wrap kept old entries");
	data[0] = 5;
	vulkan_stream(0, data, GEOMETRY_PAGE + 1, 0);
	offset = geometry_offset[0];
	CHECK(offset == GEOMETRY_PAGE + 4 && mapped[0] == 1, "pending draw was overwritten");
	begin_geometry(cache);
	CHECK(!vulkan_stream(0, data, GEOMETRY_PAGE + 1, 0), "changed address contents were lost");
	vulkan_stream(0, data, GEOMETRY_BYTES, 0);
	begin_geometry(cache);
	CHECK(!vulkan_stream(0, data, GEOMETRY_PAGE + 1, 0) && geometry_offset[0] == offset,
		"reclaimed entry hid a collision");
	vulkan_stream(0, data, GEOMETRY_BYTES - 3 * GEOMETRY_PAGE, 0);
	CHECK(geometry[0] == 1 && geometry_offset[0] == 3 * GEOMETRY_PAGE,
		"free span overlapped a retained page");
	CHECK(!memcmp(mapped + offset, data, GEOMETRY_PAGE + 1), "retained bytes changed");
	vulkan_stream(0, data, GEOMETRY_PAGE, 0);
	CHECK(geometry[0] == 1 && !geometry_offset[0], "smaller free span was lost");
	cache->copy = NULL;
	CHECK(vulkan_stream(0, data, half, 1) == half && geometry[0] == 2, "missing CPU copy did not stream");
	return 0;
}
