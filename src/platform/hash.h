/* Non-cryptographic hashes shared by the engine, port and JSRF-PC Tools. */
#ifndef PLATFORM_HASH_H
#define PLATFORM_HASH_H

#include <stddef.h>
#include <stdint.h>

#define FNV32_OFFSET 2166136261u
#define FNV32_PRIME  16777619u
#define FNV64_OFFSET 0xCBF29CE484222325ull
#define FNV64_PRIME  0x100000001B3ull

/* One XOR and multiply, wrapping at the hash width. Some keys mix a
 * whole word in one step. Standard FNV-1a takes one step per byte. */
static inline uint32_t fnv1a32_step(uint32_t h, uint32_t value)
{
    return (h ^ value) * FNV32_PRIME;
}

static inline uint64_t fnv1a64_step(uint64_t h, uint64_t value)
{
    return (h ^ value) * FNV64_PRIME;
}

/* Start with the offset basis or pass the result of the previous span. */
static inline uint32_t fnv1a32(uint32_t h, const void *data, size_t n)
{
    const unsigned char *p = (const unsigned char *)data;
    while (n--) h = fnv1a32_step(h, *p++);
    return h;
}

static inline uint64_t fnv1a64(uint64_t h, const void *data, size_t n)
{
    const unsigned char *p = (const unsigned char *)data;
    while (n--) h = fnv1a64_step(h, *p++);
    return h;
}

/* Mission progress in recordings always uses the low byte first. */
static inline uint32_t fnv1a32_le32(uint32_t h, uint32_t word)
{
    int i;
    for (i = 0; i < 4; i++) h = fnv1a32_step(h, (word >> (8 * i)) & 0xFFu);
    return h;
}

/* Callers select the slot bits after multiplication. Pointer keys use
 * the 32-bit multiplier but retain the full pointer-width product. */
#define HASH_KNUTH32 2654435761u

static inline uint32_t hash_mul32(uint32_t key)
{
    return key * HASH_KNUTH32;
}

static inline uintptr_t hash_mul_ptr(uintptr_t key)
{
    return key * HASH_KNUTH32;
}

static inline uint64_t hash_mul64(uint64_t key)
{
    return key * 0x9E3779B97F4A7C15ull;
}

#endif
