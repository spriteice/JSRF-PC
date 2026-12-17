/* The runtime's x87 trig helpers (templates/runtime/recomp_types.h:
 * recomp_x87_sin, _cos, _tan and _sincos), as the generated code calls them,
 * for each operand run.py gives: one double a line on stdin, as its 64 bits
 * in hex. For each, one line out: the operand and the five values (sin, cos,
 * tan, and sincos's sine and cosine), each as its 64 bits in hex. run.py
 * holds them to model.py's values. */
#include <inttypes.h>
#include <stdio.h>
#include <string.h>
#include "recomp_types.h"

static uint64_t bits(double d)
{
    uint64_t u;
    memcpy(&u, &d, sizeof u);
    return u;
}

/* Exercise the register helpers with the optimised engine toolchains too.
 * Conformance runs in a 32-bit process. These checks use fixed bit patterns
 * and cross a C call boundary with a live extended register. */
RECOMP_TLS RecompFp g_fp_stack[8];

static __attribute__((noinline)) void add_tail(void)
{
    g_fp_stack[7] = recomp_fp_add(recomp_fp_from_double(1.0),
                                 recomp_fp_from_double(0x1p-60), 0x037f);
}

static uint16_t host_cw(void)
{
    uint16_t cw;
    __asm__ __volatile__("fnstcw %0" : "=m"(cw));
    return cw;
}

static int check_registers(void)
{
    uint16_t before = host_cw();
    RecompFp one = recomp_fp_from_double(1.0);
    RecompFp pi = recomp_fp_fldpi(0x027f);
    RecompFp tiny = recomp_fp_div(recomp_fp_from_double(0x1p-1022),
                                  recomp_fp_from_double(1.5), 0x027f);
    uint64_t mant;
    if (recomp_f80_store(pi, &mant) != 0x4000 || mant != UINT64_C(0xc90fdaa22168c235))
        return __LINE__;
    if (bits(recomp_fp_to_double(tiny, 0x027f)) != UINT64_C(0x000aaaaaaaaaaaaa))
        return __LINE__;
    if (recomp_fist(recomp_fp_from_int(INT64_MAX), 0x027f, 64) != INT64_MAX)
        return __LINE__;
    add_tail();
    if (RECOMP_FCMP(g_fp_stack[7], one) != 1) return __LINE__;
    if (recomp_fp_to_double(recomp_fp_sub(g_fp_stack[7], one, 0x027f), 0x027f) != 0x1p-60)
        return __LINE__;
    if (recomp_fp_to_float(g_fp_stack[7], 0x067f) != 1.0f ||
        recomp_fp_to_float(g_fp_stack[7], 0x0a7f) != 0x1.000002p0f)
        return __LINE__;
    if (host_cw() != before) return __LINE__;
    return 0;
}

int main(void)
{
    uint64_t in;
    int n = 0;
    int failed = check_registers();
    if (failed) {
        fprintf(stderr, "x87 register check failed on line %d\n", failed);
        return 1;
    }

    while (scanf("%" SCNx64, &in) == 1) {
        double x, s, c;
        memcpy(&x, &in, sizeof x);
        s = recomp_x87_sincos(x, &c);
        printf("%016" PRIx64 " %016" PRIx64 " %016" PRIx64 " %016" PRIx64
               " %016" PRIx64 " %016" PRIx64 "\n", in, bits(recomp_x87_sin(x)),
               bits(recomp_x87_cos(x)), bits(recomp_x87_tan(x)), bits(s), bits(c));
        n++;
    }
    return n ? 0 : 1;
}
