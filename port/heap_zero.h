/* The game's RtlAllocateHeap in a reference capture. */
#ifndef JSRF_HEAP_ZERO_H
#define JSRF_HEAP_ZERO_H

#include <stdint.h>

int heap_zero_on(void);
void heap_zero_block(uint32_t block, uint32_t size);

#endif
