#include "platform/hash.h"
#include <stdio.h>

#define CHECK(expr) do { if (!(expr)) { fprintf(stderr, "FAIL: %s\n", #expr); return 1; } } while (0)

int main(void)
{
    static const unsigned char data[] = { 0, 0x80, 0xFF, 1 };
    size_t split;

    CHECK(fnv1a32(FNV32_OFFSET, NULL, 0) == 0x811C9DC5u);
    CHECK(fnv1a64(FNV64_OFFSET, NULL, 0) == 0xCBF29CE484222325ull);
    CHECK(fnv1a32(0, data, sizeof data) == 0x4C572984u);
    CHECK(fnv1a64(0, data, sizeof data) == 0x54BA190273FC70A4ull);
    for (split = 0; split <= sizeof data; split++) {
        uint32_t h32 = fnv1a32(FNV32_OFFSET, data, split);
        uint64_t h64 = fnv1a64(FNV64_OFFSET, data, split);
        CHECK(fnv1a64_bytes(FNV64_OFFSET, data, split) == h64);
        CHECK(fnv1a32(h32, data + split, sizeof data - split) == 0xBEE9E795u);
        CHECK(fnv1a64(h64, data + split, sizeof data - split) == 0xF8E5B57D2A399515ull);
        CHECK(fnv1a64_bytes(h64, data + split, sizeof data - split) == 0xF8E5B57D2A399515ull);
    }

    /* Same bits as data. The recording and draw-distance keys differ. */
    CHECK(fnv1a32_le32(FNV32_OFFSET, 0x01FF8000u) == 0xBEE9E795u);
    CHECK(fnv1a32_step(FNV32_OFFSET, 0x01FF8000u) == 0xAA87DD1Fu);
    CHECK(fnv1a64_step(FNV64_OFFSET, 0xFEDCBA9876543210ull) == 0xD37C9B4FFE9F3D0Full);

    CHECK(hash_mul32(0x89ABCDEFu) == 0x2478593Fu);
    CHECK(hash_mul64(0x1234567889ABCDEFull) == 0x15284A1C9AEDA89Bull);
    CHECK(hash_mul_ptr((uintptr_t)0x1234567889ABCDEFull) == (uintptr_t)0x4BEC5F6C2478593Full);

    /* The byte loops advance pointers inside the step expressions. */
    const unsigned char *p = data;
    uint32_t seed = FNV32_OFFSET;
    CHECK(fnv1a32_step(seed++, *p++) == 0x050C5D1Fu);
    CHECK(seed == FNV32_OFFSET + 1 && p == data + 1);
    CHECK(fnv1a64_step(FNV64_OFFSET, *p++) == fnv1a64_bytes(FNV64_OFFSET, data + 1, 1));
    CHECK(p == data + 2);
    CHECK(hash_mul32(*p++) == hash_mul32(0xFFu));
    CHECK(p == data + 3);
    return 0;
}
