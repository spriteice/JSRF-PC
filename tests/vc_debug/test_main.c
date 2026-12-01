/* Run with: python tests/vc_debug/run.py
 *
 * Says what nv2a_vc_debug_switch makes of the environment it is run with: the
 * switch that would turn the vertex cache off, or none. */
#include <stdio.h>
#include "nv2a_vc_debug.h"

int main(void)
{
    const char *why = nv2a_vc_debug_switch();
    printf("[TEST] nv2a_vc_debug_switch: %s\n", why ? why : "none");
    return 0;
}
