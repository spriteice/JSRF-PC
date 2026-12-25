/**
 * kernel_game_thread.c - The title's main thread: its stack and its start
 *
 * The title's entry point makes its main thread, and bridge_
 * PsCreateSystemThreadEx (kernel_bridge.c) runs that thread's routine on the
 * thread the entry point was called on. By default it goes on along the entry
 * point's stack (XBOX_STACK_TOP). The console's kernel gave the thread a stack
 * of its own instead, in its system region from XBOX_SYSTEM_BASE, far above
 * the title's memory.
 *
 * A title can tell the two apart. JSRF's swept sphere test (sub_0001BE50)
 * reads the addresses of its own arguments as floats where the sweep passes
 * through a triangle: large negative numbers on the console's stack, next to
 * nothing on the default one, and the sweep then stops somewhere else. A port
 * that needs the console's answer gives the thread's stack the console's
 * place with xbox_SetGameThreadEsp.
 */

#include "kernel.h"
#include "xbox_memory_layout.h"
#include "kernel_bridge.h"

/* What the routine finds on its stack: its return address, then its two
 * arguments, which it pops itself (stdcall). */
#define START_FRAME_WORDS 3
#define START_FRAME_BYTES (START_FRAME_WORDS * sizeof(uint32_t))
/* The stack's lower limit in the thread's TIB (fs:[8]). */
#define TIB_STACK_LIMIT 0x08

/* esp as the main thread's routine is entered, or 0 for the entry point's
 * stack. Set before the title starts. */
static uint32_t s_entry_esp;

BOOL xbox_SetGameThreadEsp(uint32_t entry_esp)
{
    const uint32_t end = XBOX_SYSTEM_BASE + XBOX_SYSTEM_SIZE;

    if (s_entry_esp || entry_esp % sizeof(uint32_t) || entry_esp <= XBOX_SYSTEM_BASE
            || entry_esp > end - START_FRAME_BYTES)
        return FALSE;
    if (!VirtualAlloc(XBOX_TO_NATIVE_NONNULL(XBOX_SYSTEM_BASE), XBOX_SYSTEM_SIZE,
                      MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE))
        return FALSE;
    s_entry_esp = entry_esp;
    return TRUE;
}

BOOL xbox_OnMainStack(uint32_t va)
{
    if (va >= XBOX_STACK_BASE && va < XBOX_STACK_TOP)
        return TRUE;
    return s_entry_esp && va >= XBOX_SYSTEM_BASE
        && va < XBOX_SYSTEM_BASE + XBOX_SYSTEM_SIZE;
}

void kernel_run_game_thread(recomp_func_t fn, uint32_t ctx1, uint32_t ctx2)
{
    const uint32_t esp0 = g_esp;

    if (s_entry_esp) {
        g_esp = s_entry_esp + START_FRAME_BYTES;
        BRIDGE_MEM32(XBOX_FS_BASE + TIB_STACK_LIMIT) = XBOX_SYSTEM_BASE;
    }
    g_esp -= 4; BRIDGE_MEM32(g_esp) = ctx2;
    g_esp -= 4; BRIDGE_MEM32(g_esp) = ctx1;
    g_esp -= 4; BRIDGE_MEM32(g_esp) = 0;   /* dummy return address */
    fn();
    g_esp = esp0;
}
