/* Storage for the production register and memory accessors. Each test
 * supplies the guest memory and sets its size before calling a hook. */
#include "overrides.h"

ptrdiff_t g_xbox_mem_offset;
size_t g_xbox_total_ram;
RECOMP_TLS uint32_t g_eax, g_ecx, g_edx, g_ebx, g_esp, g_ebp, g_esi, g_edi;
RECOMP_TLS int g_fp_top;
RECOMP_TLS RecompFp g_fp_stack[8];
RECOMP_TLS int s_game_thread;
double jsrf_t0;

_Noreturn void unexpected_call(const char *name)
{
    fprintf(stderr, "unexpected call: %s\n", name);
    exit(1);
}
