/**
 * guest_callers.c - The guest's callers, read from its stack
 *
 * A lifted call pushes its guest return address before it jumps, as the
 * console's call does, so a guest thread's stack holds the chain of calls that
 * reached where it stands. The game's functions keep no frame pointer (FPO),
 * so there is no ebp chain to walk: the chain is found by scanning the stack
 * for return addresses.
 *
 * A word is one when it lies in the title's executable sections and the bytes
 * before it are a near call that ends there: E8 and its offset, or FF /2
 * through a register or memory. The section bounds alone are not enough: an
 * XBE can mark every section executable, its .rdata and .data among them, so a
 * pointer to a string or a global would pass for a caller. The call before it
 * is what a return address has and data, all but by chance, has not.
 *
 * Still approximate: a call that has returned leaves its return address on
 * the stack, and it reads as a caller until something overwrites it.
 */
#include "guest_callers.h"

#include <stddef.h>
#include <string.h>

#include "platform/recomp_log.h"

extern ptrdiff_t g_xbox_mem_offset;
extern uint32_t g_xbox_code_lo, g_xbox_code_hi;

static uint8_t code_byte(uint32_t va)
{
    return *(const uint8_t *)((uintptr_t)va + g_xbox_mem_offset);
}

/* How long a call through a register or memory (FF /2) is, from its ModRM
 * byte and, where it has one, its SIB byte. */
static uint32_t indirect_call_length(uint8_t modrm, uint8_t sib)
{
    unsigned mod = modrm >> 6, rm = modrm & 7u;
    if (mod == 3)
        return 2;                                   /* call eax */
    if (mod == 0) {
        if (rm == 5)
            return 6;                               /* call [abs32] */
        if (rm == 4)
            return (sib & 7u) == 5 ? 7 : 3;         /* call [eax*4+abs32], call [eax+ecx] */
        return 2;                                   /* call [eax] */
    }
    if (mod == 1)
        return rm == 4 ? 4 : 3;                     /* call [esp+8], call [eax+8] */
    return rm == 4 ? 7 : 6;                         /* the same, with a 32-bit offset */
}

int xbox_is_return_address(uint32_t va)
{
    uint32_t k;

    if (!g_xbox_mem_offset || g_xbox_code_hi <= g_xbox_code_lo ||
        va <= g_xbox_code_lo || va >= g_xbox_code_hi)
        return 0;
    if (va - g_xbox_code_lo >= 5 && code_byte(va - 5) == 0xE8)
        return 1;                                   /* call rel32 */
    for (k = 2; k <= 7 && va - g_xbox_code_lo >= k; k++) {
        uint8_t modrm;
        if (code_byte(va - k) != 0xFF)
            continue;
        modrm = code_byte(va - k + 1);
        if (((modrm >> 3) & 7u) == 2 && indirect_call_length(modrm, code_byte(va - k + 2)) == k)
            return 1;
    }
    return 0;
}

int xbox_guest_callers(uint32_t esp, int first, int words, uint32_t *va, int *at, int most)
{
    int n = 0, k;

    if (!esp || !g_xbox_mem_offset || g_xbox_code_hi <= g_xbox_code_lo)
        return 0;
    for (k = first; k < first + words && n < most; k++) {
        uint32_t v, word = esp + 4u * (uint32_t)k;   /* k may be -1: esp - 4 */
        memcpy(&v, (const uint8_t *)((uintptr_t)word + g_xbox_mem_offset), sizeof v);
        if (xbox_is_return_address(v)) {
            va[n] = v;
            if (at)
                at[n] = k;
            n++;
        }
    }
    return n;
}

void xbox_log_guest_callers(uint32_t esp, int words, int most)
{
    int from, shown = 0;

    for (from = 0; from < words && shown < most; from += 32) {
        uint32_t va[32];
        int at[32], k;
        int n = xbox_guest_callers(esp, from, words - from < 32 ? words - from : 32, va, at,
                                   most - shown < 32 ? most - shown : 32);
        for (k = 0; k < n; k++)
            recomp_log_text(RL_INFO, KERNEL, "    [esp+%-4d] 0x%08X\n", at[k] * 4, va[k]);
        shown += n;
    }
}
