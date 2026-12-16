/**
 * Manual function overrides and ICALL diagnostics
 *
 * This file provides:
 *   - recomp_lookup_manual()  : intercept specific Xbox VAs with hand-written code
 *   - recomp_icall_fail_log() : log when an indirect call target can't be resolved
 *   - ICALL trace ring buffer  : globals used by the RECOMP_ICALL macro
 *
 * The recomp pipeline generates an auto-dispatch table (recomp_lookup) that
 * resolves most function addresses. recomp_lookup_manual() is called FIRST,
 * giving you a chance to override any function with a custom implementation.
 *
 * An override goes here only to trace a function (wrap the generated
 * version), or when the game function's own logic is the root cause
 * (docs/project-rules.md, Where code goes 6). A function the lifter got
 * wrong is fixed in the recompiler (tools/recomp), and a crash is fixed
 * where it starts: nothing is stubbed out, and no call is intercepted here
 * to make up for a bug in another layer.
 */
#include "overrides.h"
/* ── Manual function overrides ─────────────────────────────── */

/*
 * Return a function pointer to override the given Xbox VA, or NULL
 * to fall through to the auto-generated dispatch table.
 *
 * This is called on every indirect call (RECOMP_ICALL) and every
 * direct call through the dispatch table, so keep it fast. A chain
 * of if-statements on uint32_t compiles to a simple comparison
 * sequence; for large override tables, consider a sorted array
 * with binary search.
 *
 * Examples of common override patterns:
 *
 *   // Trace wrapper: log entry/exit around the generated function
 *   extern void sub_00012345(void);
 *   static void traced_sub_00012345(void) {
 *       recomp_log(RL_INFO, TRACE, " sub_00012345 entered, eax=0x%08X\n", g_eax);
 *       sub_00012345();
 *       recomp_log(RL_INFO, TRACE, " sub_00012345 returned, eax=0x%08X\n", g_eax);
 *   }
 *
 *   // Stub: skip a function entirely (return 0 in eax)
 *   static void stub_00067890(void) {
 *       g_eax = 0;
 *   }
 *
 *   // Fix: replace a broken lifted function with correct C
 *   static void fixed_sub_000ABCDE(void) {
 *       // Read arguments from stack/registers per calling convention
 *       uint32_t arg1 = g_ecx;
 *       uint32_t arg2 = MEM32(g_esp + 4);
 *       // ... correct implementation ...
 *       g_eax = result;
 *   }
 */
int g_icall_verbose;
/* In-memory ring of indirect calls: what was called, from where, and what it
 * did to esp. Dumped by the crash handler; never printed live (printing from
 * inside guest code perturbs the run). */
#define ICALLV_RING 256
static struct { uint32_t va, esp0, esp1, eax, ra; } g_icallv[ICALLV_RING];
static unsigned g_icallv_n;
void recomp_icallv_record(uint32_t va, uint32_t esp0, uint32_t esp1, uint32_t eax, uint32_t ra)
{
    unsigned i = g_icallv_n++ & (ICALLV_RING - 1);
    g_icallv[i].va = va; g_icallv[i].esp0 = esp0; g_icallv[i].esp1 = esp1; g_icallv[i].eax = eax; g_icallv[i].ra = ra;
}
void recomp_icallv_dump(void)
{
    unsigned n = g_icallv_n < ICALLV_RING ? g_icallv_n : ICALLV_RING;
    recomp_log(RL_INFO, ICALLV, " last %u indirect calls (oldest first):\n", n);
    for (unsigned k = 0; k < n; k++) {
        unsigned i = (g_icallv_n - n + k) & (ICALLV_RING - 1);
        recomp_log_text(RL_INFO, ICALL, "   %08X from %08X esp %08X->%08X (%+d) eax=%08X\n",
                g_icallv[i].va, g_icallv[i].ra, g_icallv[i].esp0, g_icallv[i].esp1,
                (int)(g_icallv[i].esp1 - g_icallv[i].esp0), g_icallv[i].eax);
    }
}
recomp_func_t recomp_lookup_manual(uint32_t xbox_va)
{
    (void)xbox_va;
    return (recomp_func_t)0;
}

/* ── ICALL failure logging ─────────────────────────────────── */

/*
 * Called when RECOMP_ICALL cannot resolve a target address.
 * This usually means one of:
 *   - A vtable dispatch to an address not in the dispatch table
 *   - A function pointer loaded from uninitialized or corrupt memory
 *   - A kernel thunk address that the bridge doesn't handle
 *
 * During early bring-up you will see many of these. Most are harmless
 * (the ICALL macro pops the dummy return address and continues).
 * Focus on the ones that cause crashes or incorrect behavior.
 *
 * Said in full the first 4 times for an address, then once every 1000: a
 * missing callback runs every frame, and 1590 copies of the same 18 lines
 * made a player's log 1.4 MB without saying anything the first copy had not.
 */
void recomp_icall_fail_log(uint32_t va)
{
    enum { SLOTS = 64 };
    static uint32_t seen[SLOTS];
    static uint64_t hits[SLOTS];
    static int nseen;
    uint64_t n = 0;
    int k;
    for (k = 0; k < nseen && seen[k] != va; k++)
        ;
    if (k == nseen && nseen < SLOTS) { seen[k] = va; hits[k] = 0; nseen++; }
    if (k < nseen) n = ++hits[k];
    if (n > 4 && n % 1000) return;

    recomp_log(RL_ERROR, ICALL, " Failed to resolve VA 0x%08X (total calls: %llu)\n",
            va, (unsigned long long)g_icall_count);
    if (n > 4) {
        recomp_log_text(RL_INFO, ICALL, "  (%llu times for this address)\n", (unsigned long long)n);
        return;
    }

    /* Dump last 16 call targets from the ring buffer */
    recomp_log_text(RL_INFO, ICALL, "  Recent ICALL targets:\n");
    for (int i = 0; i < ICALL_TRACE_SIZE; i++) {
        int idx = (g_icall_trace_idx - ICALL_TRACE_SIZE + i) & (ICALL_TRACE_SIZE - 1);
        if (g_icall_trace[idx])
            recomp_log_text(RL_INFO, ICALL, "    [%2d] 0x%08X\n", i, g_icall_trace[idx]);
    }
}

/* An indirect call whose target is not code: a null or wild function pointer.
 *
 * Skipping these is right -- calling a data address is worse -- but skipping
 * them *silently* is not. They almost always arrive inside a loop, so the
 * symptom is a hang with no output rather than a diagnosable null vtable call.
 *
 * Rate-limited per address: a spin can produce millions of these, and the
 * useful information is which addresses occur, not how often.
 */
#define ICALL_OBJECT_WORDS 16     /* the object's words shown, four a line */
#define ICALL_STACK_WORDS  256    /* the guest stack's words read for its callers */
#define ICALL_CALLERS      16     /* the callers shown */
void recomp_icall_not_code_log(uint32_t va)
{
    enum { SLOTS = 16 };
    static uint32_t seen[SLOTS];
    static uint64_t hits[SLOTS];
    static int count;
    int i;

    for (i = 0; i < count; i++)
        if (seen[i] == va)
            break;
    if (i == count) {
        if (count == SLOTS)
            return;
        seen[count] = va;
        hits[count] = 0;
        count++;
    }
    hits[i]++;
    /* Where from: the return address the lifted call pushed is at [esp]. */
    {
        enum { SITES = 64 };    /* the call sites said, each once */
        static uint32_t sites[SITES]; static int nsites;
        uint32_t ra = *(uint32_t *)((uint8_t *)g_xbox_mem_offset + g_esp);
        int k; for (k = 0; k < nsites; k++) if (sites[k] == ra) break;
        if (k == nsites && nsites < SITES) {
            sites[nsites++] = ra;
            recomp_log(RL_INFO, ICALL, " not-code target 0x%08X called from site 0x%08X\n", va, ra);
        }
    }
    /* Report at 1, 10, 100, 1000 ... rather than once. A single line says a
     * wild pointer was skipped; the progression says it is being skipped in a
     * loop, which is the difference between a curiosity and the reason the
     * title is hung. */
    {
        uint64_t n = hits[i];
        while (n >= 10 && n % 10 == 0)
            n /= 10;
        if (n != 1)
            return;
    }
    recomp_log(RL_INFO, ICALL, " target 0x%08X is not code -- skipped %llu time(s) "
                    "(null or wild function pointer, at call #%llu)\n",
            va, (unsigned long long)hits[i],
            (unsigned long long)g_icall_count);

    /*
     * The first one, in full.
     *
     * This line turned out to be the precursor to the crash that kills a run
     * now and then: a scene-graph walk calls a virtual on every node it
     * visits, one node's vtable slot reads as zero, the call is skipped, and
     * a few instructions later the walk dereferences a sibling pointer of
     * 0x8B28246C and dies. Waiting for the fault to report it is the wrong
     * end of the problem -- by then the object is three frames of registers
     * away. Here, the object is still in ecx and its vtable is still in eax.
     *
     * Once per address, and only the first time, so a wild pointer inside a
     * loop cannot turn this into the log.
     */
    if (hits[i] == 1) {
        uint32_t obj = g_ecx, vtbl = g_eax;
        recomp_log_i(RL_INFO, ICALL, " this=0x%08X vtable=0x%08X "
                "esi=0x%08X edi=0x%08X esp=0x%08X\n",
                obj, vtbl, g_esi, g_edi, g_esp);
        if (g_xbox_mem_offset && xbox_guest_span(obj, ICALL_OBJECT_WORDS * 4)) {
            const uint32_t *o = (const uint32_t *)
                                ((uintptr_t)g_xbox_mem_offset + obj);
            int k;
            recomp_log_i(RL_INFO, ICALL, " the object it was called on:\n");
            for (k = 0; k < ICALL_OBJECT_WORDS; k += 4)
                recomp_log_text(RL_INFO, ICALL, "    +%02X: %08X %08X %08X %08X\n",
                        k * 4, o[k], o[k+1], o[k+2], o[k+3]);
        }
        if (g_xbox_mem_offset && g_esp) {
            recomp_log_i(RL_INFO, ICALL, " guest stack (return addresses):\n");
            xbox_log_guest_callers(g_esp, ICALL_STACK_WORDS, ICALL_CALLERS);
        }
    }
}

/* ── RCPSS and RSQRTSS ───────────────────────────────────────────────────
 *
 * The runtime works out the Xbox's answers (recomp_rcpss and recomp_rsqrtss
 * in recomp_types.h). One line at the start says whether this processor's
 * own instructions give the same: they do on Intel's, and not on AMD's, where
 * the game ran differently before (known bug 60). */
void recomp_sse_approx_log(void);
void recomp_sse_approx_log(void)
{
#if defined(_M_IX86) || defined(_M_X64) || defined(__i386__) || defined(__x86_64__)
    unsigned checked, differ = recomp_sse_approx_host_differs(&checked);
    if (differ)
        recomp_log(RL_INFO, SSE, " rcpss and rsqrtss: the Xbox's answers, worked out; this "
                "processor's own differ at %u of %u inputs checked\n", differ, checked);
    else
        recomp_log(RL_INFO, SSE, " rcpss and rsqrtss: the Xbox's answers, worked out; this "
                "processor's own give the same at all %u inputs checked\n", checked);
#else
    recomp_log(RL_INFO, SSE, " rcpss and rsqrtss: the Xbox's answers, worked out\n");
#endif
}

/* ── Untranslated instructions ───────────────────────────────────────────
 *
 * The lifter emits RECOMP_UNIMPL(text, va) at every instruction it has no
 * translation for, in place of the bare comment it used to leave. The
 * instruction is still a no-op; this only stops the omission being silent.
 * RECOMP_UNIMPL_TRAP=1 aborts at the first hit, at the guest address of the
 * cause rather than wherever the damage surfaces. */
#define UNIMPL_SAID_MOST 50     /* the untranslated instructions said, before the log stops */
void recomp_unimpl(const char *text, uint32_t va)
{
    static int printed;
    const char *trap = sw_text(SW_RECOMP_UNIMPL_TRAP);
    int stop = trap && *trap && *trap != '0';

    if (printed < UNIMPL_SAID_MOST || stop) {
        printed++;
        recomp_log(RL_ERROR, UNIMPL,
                " untranslated instruction REACHED: `%s` at 0x%08X"
                " (a no-op; set RECOMP_UNIMPL_TRAP=1 to stop here)\n",
                text, va);
    }
    if (stop) { recomp_log_end(); abort(); }
}


