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

int main(void)
{
    uint64_t in;
    int n = 0;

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
