/* Guest object bounds, independent of the runtime's memory mapping. */
#ifndef XBOX_GUEST_SPAN_H
#define XBOX_GUEST_SPAN_H

#include <stdint.h>

/* The first 64 KB hold no game objects. */
#define XBOX_GUEST_LOW 0x00010000u

/* ram is the exclusive end. Keep computed lengths wide until the check,
 * including the offset from the original object to the field being read. */
static inline int xbox_guest_span_in(uint32_t ram, uint32_t va, uint64_t bytes)
{
    return va >= XBOX_GUEST_LOW && va <= ram && bytes <= ram - va;
}

#endif
