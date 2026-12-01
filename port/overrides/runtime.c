/* Overrides of the game's own runtime, and a call of the game's code made
 * from here: its heap, its spin thread, its fatal error handler, the frame's
 * walk of the task tree and a pass of the main loop, _chkstk, each file it
 * opens, its unaligned locked operations, and the snapshot trigger. Moved
 * from port/recomp_manual.c as it was. */

#include "overrides.h"
#include "playback.h"
#include "pad.h"   /* pad_now, the clock the test hooks share */

/* ---- the game's heap: a block freed twice ----------------------------------
 * The block freed last, freed again with nothing handed out between, is a
 * double free: said once, with the caller, and the game's own RtlFreeHeap
 * then runs, as it would on the console. A check, not a stop: the game goes
 * on (src/platform/recomp_check.h). An allocation that hands the block out
 * again ends the watch on it. */
static uint32_t g_last_freed;
extern void sub_001497DC_gen(void);
extern void sub_00149F5E_gen(void);
extern void sub_0014A12E_gen(void);
void sub_001497DC(void) { /* RtlAllocateHeap(heap, flags, size) */
    sub_001497DC_gen();
    if (g_eax == g_last_freed) g_last_freed = 0;
}
void sub_00149F5E(void) { /* RtlFreeHeap(heap, flags, ptr) */
    uint32_t p = GARG(3);
    RECOMP_CHECK(!p || p != g_last_freed, "the block at %08X freed again, from %08X", p, GARG(0));
    g_last_freed = p;
    sub_00149F5E_gen();
}
void sub_0014A12E(void) { /* RtlReAllocateHeap(heap, flags, ptr, size) */
    sub_0014A12E_gen();
    if (g_eax == g_last_freed) g_last_freed = 0;   /* handed out again */
}
/* ---- sub_0013B180: JSRF's spin thread --------------------------------------
 * `while (!g_exit) g_counter++;` at raised priority: it never blocks and calls
 * nothing, so under the guest scheduler lock it would hold the CPU forever.
 * It touches nothing shared, so run it outside the lock. */
#define CRI_THREAD_EXIT    0x0025EFC0u   /* set when the loop's thread is to end */
#define CRI_THREAD_COUNTER 0x0025EFA8u   /* the loop's counter, which nothing reads the rate of */
#define CRI_THREAD_NAP_NS  2000000L      /* 2 ms between the loop's passes */
extern void sub_0013B180_gen(void);
void sub_0013B180(void)
{
    extern void xbox_guest_lock_mark_idle(void);
    xbox_guest_lock_mark_idle();
    /* The loop itself, natively, with a sleep: the guest spins
     * `while (!exit) counter++` at raised priority, which on a two-core host
     * starved every other thread. Nothing reads the counter's rate. */
    {
        uint8_t *m = (uint8_t *)g_xbox_mem_offset;
        volatile uint32_t *exit_flag = (volatile uint32_t *)(m + CRI_THREAD_EXIT);
        volatile uint32_t *counter = (volatile uint32_t *)(m + CRI_THREAD_COUNTER);
        while (!*exit_flag) {
            (*counter)++;
            struct timespec ts = { 0, CRI_THREAD_NAP_NS };
            nanosleep(&ts, NULL);
        }
    }
    sub_0013B180_gen();   /* sees the flag set: goes straight to ExitThread */
}

/* ---- sub_00012770: the "fatal error" handler (writes JSRF_FATAL.ERR) ------
 * Bring-up diagnostic: dump the guest call chain that reached it. */
#define FATAL_STACK_WORDS 400     /* the guest stack's words read for its callers, all shown */
extern void sub_00012770_gen(void);
void sub_00012770(void)
{
    recomp_log("[FATALX] sub_00012770 reached, ecx=%08X -- guest callers on its stack:\n", g_ecx);
    xbox_log_guest_callers(g_esp, FATAL_STACK_WORDS, FATAL_STACK_WORDS);
    sub_00012770_gen();
}

/* ---- sub_00011070: the frame's walk of the task tree -----------------------
 * A guest address that can be a node: in RAM and dword aligned. */
#define TASK_CHILD    0x28u    /* a node's first child */
#define TASK_NEXT     0x30u    /* the next node at its depth */
#define TASK_READ     0x34u    /* the node's words read: to its next */
#define TASK_UPDATE   0x04u    /* in its vtable: the update entry */
#define TASK_DRAW     0x0Cu    /* in its vtable: the draw entry */
#define TASK_DEPTH    32       /* the deepest the dump goes */
#define TASK_NODES    4000     /* the most nodes the dump takes at one depth */
extern void sub_00011070_gen(void);
static int jsrf_node_ok(uint32_t p) { return xbox_guest_span(p, TASK_READ) && (p & 3) == 0; }
/* JSRF_TASK_DUMP="t1,t2,..." (test only): at each time, one [TASK] line per
 * node of the task tree the frame walks -- depth, address, vtable, its update
 * and draw entries, and the words at +4 (flags: bit 31 set = not updated),
 * +8 and +0xC -- so two runs can be set side by side to see which tasks one
 * of them has switched off. */
static void jsrf_dump_tree(uint32_t node, int depth)
{
    uint8_t *m = (uint8_t *)g_xbox_mem_offset;
    int guard = 0;
    while (node && jsrf_node_ok(node) && guard++ < TASK_NODES) {
        const uint32_t *w = (const uint32_t *)(m + node);
        uint32_t vt = w[0], upd = 0, drw = 0;
        if (jsrf_node_ok(vt)) { upd = *(uint32_t *)(m + vt + TASK_UPDATE); drw = *(uint32_t *)(m + vt + TASK_DRAW); }
        recomp_log("[TASK] %*s%08X vt %08X upd %08X drw %08X f4 %08X f8 %08X fC %08X f10 %08X f14 %08X f18 %08X f1C %08X f20 %08X f24 %08X\n",
                depth * 2, "", node, vt, upd, drw, w[1], w[2], w[3], w[4], w[5], w[6], w[7], w[8], w[9]);
        if (depth < TASK_DEPTH && w[TASK_CHILD / 4]) jsrf_dump_tree(w[TASK_CHILD / 4], depth + 1);
        node = w[TASK_NEXT / 4];
    }
}
void sub_00011070(void)
{
    static int depth;
    static double dump_t[16]; static int ndump = -1, idump;
    if (ndump < 0) {
        const char *e = sw_text(SW_JSRF_TASK_DUMP);
        ndump = 0;
        while (e && *e && ndump < 16) {
            char *end; double v = strtod(e, &end);
            if (end == e) break;
            dump_t[ndump++] = v;
            e = (*end == ',') ? end + 1 : end;
        }
    }
    if (depth == 0 && idump < ndump && g_ecx && pad_now() >= dump_t[idump]) {
        idump++;
        recomp_log("[TASK] ---- t=%.1f root %08X ----\n", pad_now(), g_ecx);
        jsrf_dump_tree(g_ecx, 0);
    }
    depth++;
    sub_00011070_gen();
    depth--;
}

/* The player's character and its position, as the camera's update last saw
 * them (below), for the graffiti spots' log. */
float s_player_pos[3];
uint32_t s_player_va;

/* ---- each file the game opens (the kernel's hook) --------------------------- */
unsigned s_game_frames;   /* sound-manager updates: one per game frame */
void xbox_file_open_hook(const char *path)
{
    /* When each ADX stream is opened, on the wall clock and the game's own
     * frame count: a cutscene timed in frames drifts from its voice track
     * whenever the game runs below 60 fps, and this is how that shows. */
    if (strstr(path, "Z_ADX") && strstr(path, ".adx"))
        recomp_log("[ADXOPEN] t=%.2f frame %u %s\n", pad_now(), s_game_frames, path);
}

/* ---- sub_0017CAB0: _chkstk -- report absurd frame sizes */
#define CHKSTK_ABSURD      0x10000   /* a frame larger than 64 KB */
#define CHKSTK_SAID_MOST   10
#define CHKSTK_STACK_WORDS 60        /* the guest stack's words read for its callers, all shown */
extern void sub_0017CAB0_gen(void);
void sub_0017CAB0(void)
{
    static int n;
    if (g_eax > CHKSTK_ABSURD && n++ < CHKSTK_SAID_MOST) {
        uint8_t *m = (uint8_t *)g_xbox_mem_offset;
        recomp_log("[CHKSTK] size=0x%X esp=%08X ret=%08X\n", g_eax, g_esp, *(uint32_t *)(m + g_esp));
        xbox_log_guest_callers(g_esp, CHKSTK_STACK_WORDS, CHKSTK_STACK_WORDS);
    }
    sub_0017CAB0_gen();
}

/* A call of the game's code as its own code makes one (cdecl: the arguments
 * pushed last first, then the return address ra), with the registers and
 * the x87 stack's top put back after: what it left in eax, and in *st0, when
 * given, the float it left on top of the x87 stack. */
uint32_t guest_call(void (*fn)(void), uint32_t ra, int nargs, const uint32_t *args, double *st0)
{
    uint8_t *m = (uint8_t *)g_xbox_mem_offset;
    uint32_t sv[8], ret;
    int top = g_fp_top, i;
    sv[0] = g_eax; sv[1] = g_ecx; sv[2] = g_edx; sv[3] = g_ebx;
    sv[4] = g_esp; sv[5] = g_ebp; sv[6] = g_esi; sv[7] = g_edi;
    for (i = nargs - 1; i >= 0; i--) { g_esp -= 4; *(uint32_t *)(m + g_esp) = args[i]; }
    g_esp -= 4; *(uint32_t *)(m + g_esp) = ra;
    fn();
    ret = g_eax;
    if (st0) *st0 = g_fp_stack[g_fp_top & 7];
    g_eax = sv[0]; g_ecx = sv[1]; g_edx = sv[2]; g_ebx = sv[3];
    g_esp = sv[4]; g_ebp = sv[5]; g_esi = sv[6]; g_edi = sv[7];
    g_fp_top = top;
    return ret;
}
uint32_t guest_call_cdecl(void (*fn)(void), uint32_t ra, int nargs, const uint32_t *args)
{
    return guest_call(fn, ra, nargs, args, NULL);
}

/* ---- sub_00013A80: one pass of the game's main loop (a count, and a test
 * only log) ------
 * Each pass is counted, at its start, for what the port draws once a pass
 * (the graffiti soul indicator, after the gauge, below).
 * JSRF_FRAME_LOG=1: once a second, how many passes ran, how many of them
 * presented and how many waited a vblank, and the vblank counter the game
 * keeps. Input playback keys the pad to these passes, the game's own frames
 * (port/playback.c). */
#define GM_NO_PRESENT    0x74u        /* the game manager's: set, no Present this pass */
#define GM_VBLANK_WAIT   0x94u        /* set, the pass waits a vblank */
#define VBLANK_COUNT     0x00265174u  /* the vblanks the game has counted */
unsigned s_loop_passes;  /* the main loop's passes so far */
extern void sub_00013A80_gen(void);
void sub_00013A80(void)
{
    const int on = sw_given(SW_JSRF_FRAME_LOG); static unsigned n, nopres, waitv; static double next; static uint32_t v0;
    uint8_t *m = (uint8_t *)g_xbox_mem_offset;
    uint32_t o = g_ecx;
    uint32_t w94 = xbox_guest_span(o, GM_VBLANK_WAIT + 4u) ? *(uint32_t *)(m + o + GM_VBLANK_WAIT) : 0;
    s_game_thread = 1;
    s_loop_passes++;
    playback_pass();
    photo_frame(o);             /* before the pass takes up the holds asked for */
    sub_00013A80_gen();
    if (!on || !xbox_guest_span(o, GM_VBLANK_WAIT + 4u)) return;
    n++;
    if (*(uint32_t *)(m + o + GM_NO_PRESENT)) nopres++;
    if (w94) waitv++;
    if (pad_now() >= next) {
        uint32_t v = *(uint32_t *)(m + VBLANK_COUNT);
        recomp_log("[FRAMES] t=%.1f passes %u, no-present %u, vblank-wait %u, vblanks %u, sound updates %u\n",
                pad_now(), n, nopres, waitv, v - v0, s_game_frames);
        n = nopres = waitv = 0; v0 = v; next = pad_now() + 1.0;
    }
}

extern void sub_00030490_gen(void);
void sub_00030490(void) { mission_hook(".bin"); sub_00030490_gen(); }
extern void sub_00030690_gen(void);
void sub_00030690(void) { mission_hook(".dat"); sub_00030690_gen(); }

/* ---- unaligned locked operations ---------------------------------------
 *
 * See RECOMP_ATOMIC_ADD32 in recomp_types.h. x86 allows a lock-prefixed
 * read-modify-write at any address; ARM's exclusive-load instructions do not,
 * and raise SIGBUS instead. The guest depends on these being atomic across
 * its threads, so the misaligned case is serialised under a lock rather than
 * quietly becoming non-atomic.
 *
 * Striped by address so that the rare unaligned refcount does not become a
 * contention point for every other one, and memcpy rather than a cast because
 * an unaligned uint32_t lvalue is undefined even where the hardware allows
 * the access.
 */
#include <pthread.h>

#define RECOMP_UNALIGNED_LOCKS 64
static pthread_mutex_t g_unaligned_locks[RECOMP_UNALIGNED_LOCKS] = {
#define M15 PTHREAD_MUTEX_INITIALIZER, PTHREAD_MUTEX_INITIALIZER, \
            PTHREAD_MUTEX_INITIALIZER, PTHREAD_MUTEX_INITIALIZER,
    M15 M15 M15 M15 M15 M15 M15 M15
    M15 M15 M15 M15 M15 M15 M15 M15
#undef M15
};

static pthread_mutex_t *unaligned_lock_for(const void *p)
{
    uintptr_t a = (uintptr_t)p >> 2;
    a ^= a >> 11;
    return &g_unaligned_locks[a & (RECOMP_UNALIGNED_LOCKS - 1)];
}

uint32_t recomp_atomic_add32_unaligned(void *p, uint32_t v)
{
    pthread_mutex_t *m = unaligned_lock_for(p);
    uint32_t old, neu;
    pthread_mutex_lock(m);
    memcpy(&old, p, 4);
    neu = old + v;
    memcpy(p, &neu, 4);
    pthread_mutex_unlock(m);
    return old;
}

uint32_t recomp_atomic_cas32_unaligned(void *p, uint32_t cmp, uint32_t val)
{
    pthread_mutex_t *m = unaligned_lock_for(p);
    uint32_t old;
    pthread_mutex_lock(m);
    memcpy(&old, p, 4);
    if (old == cmp) memcpy(p, &val, 4);
    pthread_mutex_unlock(m);
    return old;
}

/* ---- the snapshot trigger, for any wrapped function ------------------------
 *
 * JSRF_SNAP_VA=<va>        which wrapped function to capture (default the
 *                          poser, 0x5F0F0)
 * JSRF_SNAP=<flip>[:<k>]   the k-th matching call at or after that flip, or
 * JSRF_SNAP=@<sec>[:<k>]   ... at or after that many seconds after launch
 * JSRF_SNAP_ARG=<n>=<val>  only calls whose n-th stack argument is <val>
 * JSRF_SNAP_DIR=<dir>      where snap_in.bin / snap_out.bin go            */
static struct {
    int init, have_arg, done;
    uint32_t va, flip, k, argi, argv, seen;
    double sec;
    const char *dir;
} SN;

double jsrf_now(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec + ts.tv_nsec * 1e-9 - jsrf_t0;
}

int jsrf_snap_begin(uint32_t va)
{
    uint32_t fl;
    if (!SN.init) {
        const char *v = sw_text(SW_JSRF_SNAP_VA), *s = sw_text(SW_JSRF_SNAP);
        const char *a = sw_text(SW_JSRF_SNAP_ARG);
        SN.va = v ? (uint32_t)strtoul(v, 0, 0) : POSER;
        SN.sec = -1; SN.k = 1;
        if (s) {
            char *e;
            if (*s == '@') { SN.sec = strtod(s + 1, &e); SN.flip = UINT32_MAX; }
            else SN.flip = (uint32_t)strtoul(s, &e, 0);
            if (*e == ':') SN.k = (uint32_t)strtoul(e + 1, 0, 0);
        }
        if (a) {
            char *e;
            SN.argi = (uint32_t)strtoul(a, &e, 0);
            if (*e == '=') { SN.argv = (uint32_t)strtoul(e + 1, 0, 0); SN.have_arg = 1; }
        }
        SN.dir = sw_text(SW_JSRF_SNAP_DIR);
        if (!SN.dir) SN.dir = ".";
        SN.init = 1;
    }
    if (SN.done || !SN.flip || va != SN.va) return 0;
    fl = nv2a_gl_flips();
    if (SN.sec >= 0) {
        double now = jsrf_now();
        if (now < SN.sec) return 0;
        SN.flip = fl; SN.sec = -1;
        recomp_log("[SNAP] armed at flip %u (%.1f s after launch) for sub_%08X call #%u\n",
                fl, now, va, SN.k);
    }
    if (fl < SN.flip) return 0;
    if (SN.have_arg && GARG(SN.argi) != SN.argv) return 0;
    if (++SN.seen != SN.k) return 0;
    recomp_log("[SNAP] capturing sub_%08X call #%u at flip %u: esp=%08X from=%08X"
            " args %08X %08X %08X %08X %08X\n", va, SN.seen, fl, g_esp, GARG(0),
            GARG(1), GARG(2), GARG(3), GARG(4), GARG(5));
    jsrf_snap_write(SN.dir, "snap_in.bin", va, 0, fl, SN.seen);
    return 1;
}

void jsrf_snap_end(uint32_t va)
{
    jsrf_snap_write(SN.dir, "snap_out.bin", va, 1, nv2a_gl_flips(), SN.seen);
    SN.done = 1;
    recomp_log("[SNAP] written: %s/snap_in.bin, snap_out.bin\n", SN.dir);
}

