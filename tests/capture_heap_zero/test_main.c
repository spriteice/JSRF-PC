/* A block in guest memory with a pattern on both sides. */
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "heap_zero.h"

ptrdiff_t g_xbox_mem_offset;

#define CHECK(test) do { if (!(test)) { \
    fprintf(stderr, "capture_heap_zero line %d: %s failed\n", __LINE__, #test); \
    return EXIT_FAILURE; \
} } while (0)

int main(int argc, char **argv)
{
    enum { BLOCK = 16, SIZE = 13, PATTERN = 0xA5 };
    uint8_t ram[BLOCK + SIZE + 1];
    g_xbox_mem_offset = (ptrdiff_t)ram;
    memset(ram, PATTERN, sizeof ram);
    CHECK(argc == 2);
    int capture = !strcmp(argv[1], "on");
    CHECK(heap_zero_on() == capture);

    heap_zero_block(0, SIZE);
    heap_zero_block(BLOCK, 0);
    for (size_t i = 0; i < sizeof ram; i++)
        CHECK(ram[i] == PATTERN);

    heap_zero_block(BLOCK, SIZE);
    for (size_t i = 0; i < BLOCK; i++)
        CHECK(ram[i] == PATTERN);
    for (size_t i = BLOCK; i < BLOCK + SIZE; i++)
        CHECK(ram[i] == (capture ? 0 : PATTERN));
    CHECK(ram[BLOCK + SIZE] == PATTERN);
    return 0;
}
