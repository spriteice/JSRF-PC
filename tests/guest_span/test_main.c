/* Run with: python tests/guest_span/run.py
 *
 * xbox_guest_span (src/kernel/xbox_memory_layout.h), the check hand-written
 * code makes before it follows a pointer read from the game's data:
 *
 *   1. The first 64 KB hold no object: a pointer there is a null or a small
 *      number, and is refused; from XBOX_GUEST_LOW it is taken.
 *   2. The bytes must all be in the guest's RAM: to its last byte, and not
 *      one past it, nor a pointer past it, nor a count that wraps round.
 *   3. The RAM is the run's (xbox_SetTotalRam, as JSRF_RAM_MB sets it), not
 *      the console's 64 MB: with 128 MB, a pointer above 64 MB is taken.
 *   4. xbox_guest_span_in takes the caller's limit even when the run differs.
 */
#include <stdio.h>

#include "xbox_memory_layout.h"

size_t g_xbox_total_ram = XBOX_TOTAL_RAM;

static int s_failures;

static void check(int ok, const char *what)
{
    if (!ok) {
        printf("guest_span: %s\n", what);
        s_failures++;
    }
}

int main(void)
{
    const uint32_t ram = 64u << 20;

    check(xbox_guest_ram() == ram, "the RAM's end isn't 64 MB by default");

    /* 1. */
    check(!xbox_guest_span(0, 4), "a null taken");
    check(!xbox_guest_span(XBOX_GUEST_LOW - 4, 4), "a pointer below 64 KB taken");
    check(xbox_guest_span(XBOX_GUEST_LOW, 4), "a pointer at 64 KB refused");

    /* 2. */
    check(xbox_guest_span(ram - 4, 4), "the RAM's last word refused");
    check(xbox_guest_span(ram - 0x240u, 0x240u), "an object ending at the RAM's end refused");
    check(!xbox_guest_span(ram - 3, 4), "a word past the RAM's end taken");
    check(xbox_guest_span(ram, 0), "no bytes at the RAM's end refused");
    check(!xbox_guest_span(ram, 4), "a pointer at the RAM's end taken");
    check(!xbox_guest_span(0x80000000u, 4), "a pointer past the RAM taken");
    check(!xbox_guest_span(0xFFFFFFF0u, 0x20u), "a span that wraps round taken");
    check(!xbox_guest_span(XBOX_GUEST_LOW, 0xFFFFFFFFu), "a count past the RAM taken");

    /* 3. */
    g_xbox_total_ram = XBOX_DEVKIT_RAM;
    check(xbox_guest_ram() == (128u << 20), "the RAM's end isn't the run's");
    check(xbox_guest_span(100u << 20, 0x1000u), "a pointer above 64 MB refused with 128 MB of RAM");
    check(!xbox_guest_span((128u << 20) - 2, 4), "a word past 128 MB taken");

    /* A caller's test RAM can be much smaller than the run's. */
    const uint32_t low = XBOX_GUEST_LOW, top = low + 4u;
    check(!xbox_guest_span_in(0, low, 1), "empty RAM accepted");
    check(!xbox_guest_span_in(top, low - 1, 1), "below the first object");
    check(xbox_guest_span_in(top, low, 4), "last word of small RAM refused");
    check(!xbox_guest_span_in(top, low, 5), "small RAM overrun");
    check(xbox_guest_span_in(top, top, 0), "empty range at end refused");
    check(!xbox_guest_span_in(top, top + 1, 0), "empty range past end accepted");
    check(!xbox_guest_span_in(UINT32_MAX, UINT32_MAX - 3, 4), "address wrapped");
    check(!xbox_guest_span_in(top, low, 4ull * 0x40000001u), "table length truncated");
    check(xbox_guest_span_in(XBOX_DEVKIT_RAM, 100u << 20, 4), "devkit range refused");
    check(!xbox_guest_span_in(ram, 100u << 20, 4), "run size overrode caller's RAM");

    if (!s_failures)
        printf("guest_span: all cases pass\n");
    return s_failures != 0;
}
