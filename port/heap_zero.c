/* Called from RtlAllocateHeap in recomp_manual.c so a reference capture
 * starts each block with the same bytes as the native port. */
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include "heap_zero.h"

extern ptrdiff_t g_xbox_mem_offset;

static int capture;

/* Read once, before any guest thread can allocate. */
__attribute__((constructor))
static void heap_zero_init(void)
{
    const char *strict = getenv("JSRF_PLAY_STRICT");
    capture = strict && !strcmp(strict, "1") && getenv("JSRF_CAPTURE_DIR");
}

int heap_zero_on(void)
{
    return capture;
}

void heap_zero_block(uint32_t block, uint32_t size)
{
    if (heap_zero_on() && block && size)
        memset((uint8_t *)g_xbox_mem_offset + block, 0, size);
}
