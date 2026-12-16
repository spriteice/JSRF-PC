/* Non-cryptographic hashes shared by the engine, port and JSRF-PC Tools. */
#ifndef PLATFORM_HASH_H
#define PLATFORM_HASH_H

#include <stddef.h>
#include <stdint.h>

#define FNV32_OFFSET 2166136261u
#define FNV32_PRIME  16777619u
#define FNV64_OFFSET 0xCBF29CE484222325ull
#define FNV64_PRIME  0x100000001B3ull

/* Keep the single-step operations as expressions. Even an inlined call
 * changes register allocation in the engine. Cast each operand once at
 * the hash width. Some keys mix a whole word in one step. */
#define fnv1a32_step(h, value) (((uint32_t)(h) ^ (uint32_t)(value)) * FNV32_PRIME)
#define fnv1a64_step(h, value) ((uint64_t)(((uint64_t)(h) ^ (uint64_t)(value)) * FNV64_PRIME))

/* Start with the offset basis or pass the result of the previous span.
 * Keep the heap's typed pointer and the shader cache's raw data entry
 * points at the same call depth. Another wrapper changes Clang's output.
 * This private loop consumes only the functions' local variables. */
#define FNV1A_SPAN(step, h, p, n) do { while ((n)--) (h) = step(h, *(p)++); } while (0)

static inline uint32_t fnv1a32(uint32_t h, const void *data, size_t n)
{
    const unsigned char *p = (const unsigned char *)data;
    FNV1A_SPAN(fnv1a32_step, h, p, n);
    return h;
}

static inline uint64_t fnv1a64_bytes(uint64_t h, const uint8_t *p, size_t n)
{
    FNV1A_SPAN(fnv1a64_step, h, p, n);
    return h;
}

static inline uint64_t fnv1a64(uint64_t h, const void *data, size_t n)
{
    const unsigned char *p = (const unsigned char *)data;
    FNV1A_SPAN(fnv1a64_step, h, p, n);
    return h;
}

#undef FNV1A_SPAN

/* Mission progress in recordings always uses the low byte first. Keep
 * the two assignments separate for GCC's unrolled mission hash. */
static inline uint32_t fnv1a32_le32(uint32_t h, uint32_t word)
{
    int i;
    for (i = 0; i < 4; i++) {
        h ^= (word >> (8 * i)) & 0xFFu;
        h *= FNV32_PRIME;
    }
    return h;
}

/* Callers select the slot bits after multiplication. Pointer keys use
 * the 32-bit multiplier but retain the full pointer-width product. */
#define HASH_KNUTH32 2654435761u
#define hash_mul32(key)   ((uint32_t)(key) * HASH_KNUTH32)
#define hash_mul_ptr(key) ((uintptr_t)(key) * HASH_KNUTH32)
#define hash_mul64(key)   ((uint64_t)((uint64_t)(key) * 0x9E3779B97F4A7C15ull))

#endif
