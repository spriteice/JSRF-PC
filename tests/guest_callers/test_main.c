/* Run with: python tests/guest_callers/run.py
 *
 * The guest's callers read from its stack (src/kernel/guest_callers.c), in a
 * guest memory the test writes:
 *
 *   1. A return address: inside the title's code, just after a near call of
 *      each form the game's code uses (E8 and its offset, and FF /2 through
 *      a register, through memory, with an offset of 8 or 32 bits, with a
 *      SIB byte, and an absolute address). After a jmp, a push or a far call
 *      through memory, after no call at all, at the code's ends or outside
 *      it, or before the title's code is known, a word is not one.
 *   2. The scan: the words from esp + 4 * first, innermost first, which word
 *      each was in, as many as asked for, and none with no stack.
 *   3. The log: a line each, "    [esp+N   ] 0xVA" with N in bytes, past
 *      the 32 words it reads at a time, as many as asked for. run.py
 *      checks the lines.
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stddef.h>

#include "guest_callers.h"
#include "platform/recomp_log.h"

ptrdiff_t g_xbox_mem_offset;
uint32_t g_xbox_code_lo, g_xbox_code_hi;

#define CODE_LO  0x00011000u
#define CODE_HI  0x00020000u
#define STACK    0x00100000u
#define RAM      0x00200000u

static uint8_t *s_ram;
static int s_failures;

static void check(int ok, const char *what)
{
    if (!ok) {
        printf("guest_callers: %s\n", what);
        s_failures++;
    }
}

/* Write an instruction's bytes at va; returns the address after it. */
static uint32_t put(uint32_t va, const uint8_t *bytes, size_t n)
{
    memcpy(s_ram + va, bytes, n);
    return va + (uint32_t)n;
}

static void word(uint32_t va, uint32_t value)
{
    memcpy(s_ram + va, &value, 4);
}

int main(void)
{
    static const struct { const char *what; uint8_t bytes[8]; size_t n; int call; } forms[] = {
        { "call rel32",             { 0xE8, 0x10, 0x20, 0x00, 0x00 }, 5, 1 },
        { "call eax",               { 0xFF, 0xD0 }, 2, 1 },
        { "call [eax]",             { 0xFF, 0x10 }, 2, 1 },
        { "call [eax+8]",           { 0xFF, 0x50, 0x08 }, 3, 1 },
        { "call [esp]",             { 0xFF, 0x14, 0x24 }, 3, 1 },
        { "call [esp+8]",           { 0xFF, 0x54, 0x24, 0x08 }, 4, 1 },
        { "call [abs32]",           { 0xFF, 0x15, 0x00, 0x30, 0x1C, 0x00 }, 6, 1 },
        { "call [eax+disp32]",      { 0xFF, 0x90, 0x00, 0x01, 0x00, 0x00 }, 6, 1 },
        { "call [esp+disp32]",      { 0xFF, 0x94, 0x24, 0x00, 0x01, 0x00, 0x00 }, 7, 1 },
        { "call [eax*4+abs32]",     { 0xFF, 0x14, 0x85, 0x00, 0x30, 0x1C, 0x00 }, 7, 1 },
        { "jmp [eax]",              { 0xFF, 0x20 }, 2, 0 },
        { "push [eax+8]",           { 0xFF, 0x70, 0x08 }, 3, 0 },
        { "call far [abs32]",       { 0xFF, 0x1D, 0x00, 0x30, 0x1C, 0x00 }, 6, 0 },
        { "mov eax, 1",             { 0xB8, 0x01, 0x00, 0x00, 0x00 }, 5, 0 },
    };
    uint32_t after[sizeof forms / sizeof forms[0]], va[8];
    int at[8], n;
    size_t i;
    char what[96];

    s_ram = calloc(1, RAM);
    if (!s_ram)
        return 1;

    /* Before the title's code is known, nothing is a return address. */
    after[0] = put(CODE_LO + 0x100, forms[0].bytes, forms[0].n);
    check(!xbox_is_return_address(after[0]), "a word counted before the guest's memory is known");
    g_xbox_mem_offset = (ptrdiff_t)(uintptr_t)s_ram;
    check(!xbox_is_return_address(after[0]), "a word counted before the title's code is known");
    g_xbox_code_lo = CODE_LO;
    g_xbox_code_hi = CODE_HI;

    /* 1. Each form in its own 16 bytes, the rest zero. */
    for (i = 0; i < sizeof forms / sizeof forms[0]; i++) {
        after[i] = put(CODE_LO + 0x100 + 16 * (uint32_t)i, forms[i].bytes, forms[i].n);
        snprintf(what, sizeof what, "after %s: %s", forms[i].what,
                 forms[i].call ? "not a return address" : "a return address");
        check(xbox_is_return_address(after[i]) == forms[i].call, what);
    }
    check(!xbox_is_return_address(CODE_LO + 0x400), "a word after no call counted");
    check(!xbox_is_return_address(CODE_LO), "the code's first byte counted");
    put(CODE_HI - 5, forms[0].bytes, 5);
    check(!xbox_is_return_address(CODE_HI), "the code's end counted");
    put(0x00030000u - 5, forms[0].bytes, 5);
    check(!xbox_is_return_address(0x00030000u), "a word past the code counted");
    put(CODE_LO, forms[0].bytes, 5);
    check(xbox_is_return_address(CODE_LO + 5), "after a call at the code's first byte: not counted");
    put(CODE_LO + 0x1000, forms[1].bytes, 2);    /* FF D0 at the start, read no further back */
    check(xbox_is_return_address(CODE_LO + 0x1002), "after call eax: not counted");

    /* 2. The scan, from esp - 4. */
    word(STACK - 4, after[0]);          /* -1: call rel32 */
    word(STACK + 0, CODE_LO + 0x400);   /*  0: in the code, after no call */
    word(STACK + 4, 0x00030000u);       /*  1: past the code */
    word(STACK + 8, after[6]);          /*  2: call [abs32] */
    word(STACK + 12, after[3]);         /*  3: call [eax+8] */
    word(STACK + 16, after[0]);         /*  4: call rel32 again */
    word(STACK + 20, after[10]);        /*  5: after a jmp */
    n = xbox_guest_callers(STACK, -1, 7, va, at, 8);
    check(n == 4, "the scan found other than 4");
    check(n == 4 && va[0] == after[0] && at[0] == -1 && va[1] == after[6] && at[1] == 2 &&
          va[2] == after[3] && at[2] == 3 && va[3] == after[0] && at[3] == 4,
          "the scan's callers or their words are wrong");
    n = xbox_guest_callers(STACK, -1, 7, va, NULL, 2);
    check(n == 2 && va[0] == after[0] && va[1] == after[6], "the scan went past most, or wrong without at");
    n = xbox_guest_callers(STACK, 0, 3, va, at, 8);
    check(n == 1 && va[0] == after[6] && at[0] == 2, "the scan from esp read esp - 4, or past its words");
    check(xbox_guest_callers(0, 0, 7, va, at, 8) == 0, "a scan with no stack found callers");

    /* 3. The log: three from esp (esp - 4 is not read), then one at word 40
     * of a second 32, and with most 2 only two. run.py checks the lines. */
    word(STACK + 160, after[9]);
    recomp_log_text(RL_INFO, TEST, "guest_callers: the log, all\n");
    xbox_log_guest_callers(STACK, 64, 10);
    recomp_log_text(RL_INFO, TEST, "guest_callers: the log, most 2\n");
    xbox_log_guest_callers(STACK, 64, 2);
    recomp_log_text(RL_INFO, TEST, "guest_callers: the log, end\n");

    printf("guest_callers: after call rel32 %08X, call [abs32] %08X, call [eax+8] %08X, "
           "call [eax*4+abs32] %08X\n", after[0], after[6], after[3], after[9]);
    if (!s_failures)
        printf("guest_callers: all cases pass\n");
    free(s_ram);
    return s_failures != 0;
}
