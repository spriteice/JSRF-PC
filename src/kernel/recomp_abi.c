/* The recompiled code's ABI check (RECOMP_ABI_CHECK) and the native half of
 * the guest's setjmp and longjmp. Moved from xbox_memory_layout.c as it
 * was. */

#include "xbox_memory_layout.h"
#include "platform/switches.h"
#include <stdlib.h>
#include <unistd.h>
#include "kernel.h"
#include <stdio.h>
#include <time.h>
#include <string.h>
#include <setjmp.h>
#include <signal.h>
#include "platform/recomp_log.h"

#ifdef RECOMP_ABI_CHECK
/* Report a lifted function that returned without restoring ebx/esi/edi.
 *
 * Those are callee-saved on x86, and the recompiler keeps them in globals, so
 * a function whose epilogue was never lifted corrupts its caller rather than
 * itself -- an error with no crash and no message, just less work silently
 * done. Ranked by hit count so the routine breaking a hot loop stands out from
 * the one-offs; -DRECOMP_ABI_CHECK only, since it costs three compares on
 * every indirect call.
 */
extern volatile uint32_t g_icall_trace[16];
extern volatile uint32_t g_icall_trace_idx;

/*
 * Both switches, and the repair.
 *
 * RECOMP_ABI_CHECK=1 turns the comparison on. RECOMP_ABI_RESTORE=1 also puts
 * the three registers back, which is less papering over the bug than
 * asserting what the architecture already promises: ebx, esi and edi are
 * callee-saved under every convention this title uses, so a caller is
 * entitled to find them unchanged, and a lifted callee that loses one has
 * broken a contract rather than done something unusual. Restoring them turns
 * a pointer that goes wrong several frames later into nothing at all -- and
 * that is exactly the shape of the crash that kills a run in twenty: a table
 * walk keeps its cursor in esi, calls a virtual on each entry, and one of
 * those calls comes back with esi holding something else.
 *
 * A repair and not a cure: esp is deliberately left alone, because whether
 * the callee or the caller pops the arguments is a property of the
 * convention and there is no single right answer at the call site. A callee
 * that returns with esp wrong has damaged its caller's stack, and the summary
 * below is what names it so the lifter can be fixed properly.
 */
int g_recomp_abi_check;
int g_recomp_abi_restore;
uint64_t g_recomp_abi_repairs;      /* counted by the macro, not here */
static uint64_t g_abi_events;

enum { ABI_SLOTS = 32 };
static uint32_t g_abi_seen[ABI_SLOTS];
static uint64_t g_abi_hits[ABI_SLOTS];
static int      g_abi_count;

/* Printed from atexit and also every so often as the run goes.
 *
 * atexit alone is no use here: a run under test is killed rather than exited,
 * and a killed process runs no atexit handlers, so the one line that says
 * what the repair actually did was never seen. The periodic copy costs a
 * comparison on a path that is already rare. */
static void recomp_abi_summary(void)
{
    int i, j;
    uint64_t save[ABI_SLOTS];
    if (!g_abi_count)
        return;
    for (i = 0; i < g_abi_count; i++)
        save[i] = g_abi_hits[i];
    recomp_log(RL_ERROR, ABI, " %llu calls came back with a callee-saved register "
                    "changed; %llu repaired. By callee:\n",
            (unsigned long long)g_abi_events,
            (unsigned long long)g_recomp_abi_repairs);
    /* Ranked: one routine in a hot loop and twenty one-off oddities are the
     * same list unsorted, and only the first is worth a morning. */
    for (j = 0; j < g_abi_count && j < 12; j++) {
        int best = -1;
        for (i = 0; i < g_abi_count; i++)
            if (g_abi_hits[i] && (best < 0 || g_abi_hits[i] > g_abi_hits[best]))
                best = i;
        if (best < 0) break;
        recomp_log_text(RL_INFO, ABI, "        sub_%08X  %llu time(s)\n",
                g_abi_seen[best], (unsigned long long)g_abi_hits[best]);
        g_abi_hits[best] = 0;
    }
    for (i = 0; i < g_abi_count; i++)
        g_abi_hits[i] = save[i];
}

__attribute__((constructor))
static void recomp_abi_switches(void)
{
    if (sw_given(SW_RECOMP_ABI_RESTORE)) {
        g_recomp_abi_restore = 1;
        g_recomp_abi_check = 1;
    }
    if (sw_given(SW_RECOMP_ABI_CHECK))
        g_recomp_abi_check = 1;
    if (g_recomp_abi_check)
        atexit(recomp_abi_summary);
}

void recomp_abi_violation_log(uint32_t va, uint32_t ebx0, uint32_t esi0,
                              uint32_t edi0, uint32_t esp0)
{
    enum { SLOTS = ABI_SLOTS };
    uint32_t *seen = g_abi_seen;
    uint64_t *hits = g_abi_hits;
    int count = g_abi_count;
    int i;

    g_abi_events++;

    for (i = 0; i < count; i++)
        if (seen[i] == va)
            break;
    if (i == count) {
        if (count == SLOTS)
            return;
        seen[count] = va;
        hits[count] = 0;
        g_abi_count = ++count;
        recomp_log(RL_ERROR, ABI, " sub_%08X:%s%s%s%s\n"
                        "      ebx %08X->%08X esi %08X->%08X"
                        " edi %08X->%08X esp %08X->%08X\n",
                va,
                g_ebx != ebx0 ? " ebx" : "",
                g_esi != esi0 ? " esi" : "",
                g_edi != edi0 ? " edi" : "",
                g_esp < esp0 + 4 ? " esp(epilogue never ran)" : "",
                ebx0, g_ebx, esi0, g_esi, edi0, g_edi, esp0, g_esp);
        /* esp coming back too HIGH means some callee popped arguments that
         * were never pushed -- a convention mismatch the one-sided invariant
         * above cannot see. The most recent indirect targets are the usual
         * suspects, so name them. */
        {
            int t;
            recomp_log_text(RL_INFO, ABI, "      esp delta %+d, recent icall targets:",
                    (int)(g_esp - esp0));
            for (t = 4; t >= 1; t--)
                recomp_log_more(" %08X",
                        g_icall_trace[(g_icall_trace_idx - t) & 15]);
            recomp_log_more("%c", '\n');
        }
    }
    hits[i]++;
    /* Every so often, not only at exit: see the note on recomp_abi_summary. */
    if ((g_abi_events % 256) == 0)
        recomp_abi_summary();
}
#endif

/* ---- non-local jumps ---------------------------------------------------
 *
 * The native half of the guest's setjmp/longjmp. See recomp_types.h for why a
 * guest-only longjmp is not enough; in short, the recompiled frames are C
 * frames and something has to unwind them.
 *
 * Keyed by guest buffer address, per thread. Buffers nest, so jumping to an
 * outer one discards every inner entry -- those frames are gone.
 */
#define RECOMP_JMPBUF_SLOTS 32

typedef struct {
    uint32_t buf_va;
    jmp_buf  native;
} recomp_jmp_slot;

static RECOMP_TLS recomp_jmp_slot s_jmp[RECOMP_JMPBUF_SLOTS];
static RECOMP_TLS int             s_jmp_used;

jmp_buf *recomp_setjmp_slot(uint32_t buf_va)
{
    int i;

    for (i = 0; i < s_jmp_used; i++)
        if (s_jmp[i].buf_va == buf_va)
            return &s_jmp[i].native;      /* the same buffer, re-armed */
    if (s_jmp_used >= RECOMP_JMPBUF_SLOTS)
        s_jmp_used = RECOMP_JMPBUF_SLOTS - 1;   /* keep the deepest */
    s_jmp[s_jmp_used].buf_va = buf_va;
    return &s_jmp[s_jmp_used++].native;
}

int recomp_guest_longjmp(uint32_t buf_va, uint32_t value)
{
    const uint8_t *mem = (const uint8_t *)xbox_GetMemoryOffset();
    int i;

    for (i = s_jmp_used - 1; i >= 0; i--) {
        if (s_jmp[i].buf_va != buf_va)
            continue;

        /* The callee-saved registers and the stack, exactly as the CRT's
         * longjmp restores them: esp is the setjmp-time esp plus the return
         * address that setjmp's own ret would have popped. */
        g_ebx = *(const uint32_t *)(mem + buf_va + 0x04);
        g_edi = *(const uint32_t *)(mem + buf_va + 0x08);
        g_esi = *(const uint32_t *)(mem + buf_va + 0x0C);
        g_esp = *(const uint32_t *)(mem + buf_va + 0x10) + 4;

        /* ebp is a C local in every translated function, and a local modified
         * after setjmp is indeterminate once longjmp lands. Hand the resumed
         * frame its saved value back through the globals it already reads. */
        g_seh_ebp = *(const uint32_t *)(mem + buf_va + 0x00);
        g_ebp     = g_seh_ebp;

        s_jmp_used = i + 1;   /* the inner buffers died with their frames */
        longjmp(s_jmp[i].native, value ? (int)value : 1);
    }
    return 0;
}
