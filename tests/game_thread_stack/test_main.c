/* Run with: python tests/game_thread_stack/run.py
 *
 * Guest memory is one reserved span with the default stack and the main
 * thread's TIB committed in it. The routine stands in for the title's. */
#include "kernel.h"
#include <stdio.h>
#include <stdlib.h>
#include "xbox_memory_layout.h"
#include "kernel_bridge.h"

RECOMP_TLS uint32_t g_esp;
RECOMP_TLS uint32_t g_fs_base = XBOX_TIB_MAIN;
ptrdiff_t g_xbox_mem_offset;

#define GUEST_SPAN   0x100000000ull
#define PAGE         4096u
#define CTX1         0x11111111u
#define CTX2         0x22222222u
#define ENTRY_ESP    (XBOX_STACK_TOP - 64)      /* the entry point's, some calls in */
#define GAME_ESP     (XBOX_SYSTEM_BASE + 0x12340u)
#define SYSTEM_END   (XBOX_SYSTEM_BASE + XBOX_SYSTEM_SIZE)
#define FRAME        (3 * sizeof(uint32_t))     /* the return address and two arguments */
#define STACK_LIMIT  BRIDGE_MEM32(XBOX_TIB_MAIN + 0x08)

#define CHECK(test) do { if (!(test)) { \
    fprintf(stderr, "game_thread_stack line %d: %s failed\n", __LINE__, #test); \
    exit(EXIT_FAILURE); \
} } while (0)

static uint32_t s_entered;

static void routine(void)
{
    s_entered = g_esp;
    CHECK(BRIDGE_MEM32(g_esp) == 0);
    CHECK(BRIDGE_MEM32(g_esp + 4) == CTX1);
    CHECK(BRIDGE_MEM32(g_esp + 8) == CTX2);
    CHECK(xbox_OnMainStack(g_esp));
    /* As a lifted routine goes: a frame below, then ret 8. */
    g_esp -= PAGE;
    BRIDGE_MEM32(g_esp) = CTX1;
    g_esp += PAGE + FRAME;
}

static void commit(uint32_t va, uint32_t bytes)
{
    CHECK(VirtualAlloc(XBOX_TO_NATIVE_NONNULL(va), bytes, MEM_COMMIT, PAGE_READWRITE));
}

int main(void)
{
#ifdef _WIN32
    /* The span shows a free place. Windows commits only in a reservation, and
     * the system region is to be free, so reserve the title's part alone. */
    void *span = VirtualAlloc(NULL, GUEST_SPAN, MEM_RESERVE, PAGE_NOACCESS);
    CHECK(span && VirtualFree(span, 0, MEM_RELEASE));
    g_xbox_mem_offset = (ptrdiff_t)span;
    CHECK(VirtualAlloc(span, XBOX_HEAP_BASE, MEM_RESERVE, PAGE_NOACCESS));
#else
    void *span = win32_reserve_address_space(NULL, GUEST_SPAN);
    CHECK(span);
    g_xbox_mem_offset = (ptrdiff_t)span;
#endif
    commit(XBOX_TIB_MAIN, PAGE);
    commit(XBOX_STACK_BASE, XBOX_STACK_SIZE);
    STACK_LIMIT = XBOX_STACK_BASE;

    g_esp = ENTRY_ESP;
    kernel_run_game_thread(routine, CTX1, CTX2);
    CHECK(s_entered == ENTRY_ESP - FRAME && g_esp == ENTRY_ESP);
    CHECK(STACK_LIMIT == XBOX_STACK_BASE);
    CHECK(xbox_OnMainStack(XBOX_STACK_BASE) && !xbox_OnMainStack(XBOX_STACK_BASE - 4));
    CHECK(xbox_OnMainStack(XBOX_STACK_TOP - 4) && !xbox_OnMainStack(XBOX_STACK_TOP));
    CHECK(!xbox_OnMainStack(GAME_ESP));

    CHECK(!xbox_SetGameThreadEsp(0));
    CHECK(!xbox_SetGameThreadEsp(ENTRY_ESP));
    CHECK(!xbox_SetGameThreadEsp(XBOX_SYSTEM_BASE));
    CHECK(!xbox_SetGameThreadEsp(GAME_ESP + 1));
    CHECK(!xbox_SetGameThreadEsp(SYSTEM_END - FRAME + 4));
    CHECK(!xbox_OnMainStack(GAME_ESP));
    CHECK(xbox_SetGameThreadEsp(GAME_ESP));
    CHECK(!xbox_SetGameThreadEsp(GAME_ESP + 4));

    CHECK(BRIDGE_MEM32(XBOX_SYSTEM_BASE) == 0 && BRIDGE_MEM32(SYSTEM_END - 4) == 0);
    kernel_run_game_thread(routine, CTX1, CTX2);
    CHECK(s_entered == GAME_ESP && g_esp == ENTRY_ESP);
    CHECK(STACK_LIMIT == XBOX_SYSTEM_BASE);
    CHECK(xbox_OnMainStack(XBOX_SYSTEM_BASE) && !xbox_OnMainStack(XBOX_SYSTEM_BASE - 4));
    CHECK(xbox_OnMainStack(SYSTEM_END - 4) && !xbox_OnMainStack(SYSTEM_END));
    CHECK(xbox_OnMainStack(ENTRY_ESP));

    printf("game_thread_stack: all cases pass\n");
    return EXIT_SUCCESS;
}
