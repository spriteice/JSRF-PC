/* Little-endian MMIO. Call a device once per affected word so that a
 * halfword store never triggers two command writes or clears other lanes. */
#ifndef JSRF_MMIO_WORD_H
#define JSRF_MMIO_WORD_H

#include <stdint.h>

typedef uint32_t (*mmio_load_word)(void *device, uint32_t offset);
typedef void (*mmio_store_word)(void *device, uint32_t offset, uint32_t bits, uint32_t lanes);

static inline uint32_t mmio_load(void *device, uint32_t off, unsigned size, mmio_load_word load)
{
    if (!size || size > 4) return 0;
    unsigned shift = 8 * (off & 3u);
    uint32_t base = off & ~3u;
    uint64_t bits = load(device, base);
    if (shift + 8 * size > 32)
        bits |= (uint64_t)load(device, base + 4) << 32;
    return (uint32_t)((bits >> shift) & (UINT32_MAX >> (32 - 8 * size)));
}

static inline void mmio_store(void *device, uint32_t off, uint32_t value, unsigned size,
                              mmio_store_word store)
{
    if (!size || size > 4) return;
    unsigned shift = 8 * (off & 3u);
    uint32_t base = off & ~3u;
    uint64_t lanes = (uint64_t)(UINT32_MAX >> (32 - 8 * size)) << shift;
    uint64_t bits = ((uint64_t)value << shift) & lanes;
    store(device, base, (uint32_t)bits, (uint32_t)lanes);
    if (lanes >> 32)
        store(device, base + 4, (uint32_t)(bits >> 32), (uint32_t)(lanes >> 32));
}

/* Return the value this write published, including the untouched lanes. */
static inline uint32_t mmio_replace(uint32_t *word, uint32_t bits, uint32_t mask)
{
    if (mask == UINT32_MAX) {
        __atomic_store_n(word, bits, __ATOMIC_RELEASE);
        return bits;
    }
    uint32_t old = __atomic_load_n(word, __ATOMIC_ACQUIRE);
    uint32_t next;
    do {
        next = (old & ~mask) | (bits & mask);
    } while (!__atomic_compare_exchange_n(word, &old, next, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE));
    return next;
}

#endif
