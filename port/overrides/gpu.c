/* Overrides of D3D's work with the GPU: KickOff, how far the GPU is behind
 * the title, and the wait for it to reach a point. Moved from
 * port/recomp_manual.c as it was. */

#include "overrides.h"

/* ---- sub_001912A0: D3D's KickOff -------------------------------------------
 *
 * Hands the push buffer to the GPU: sets the write-combine flush bit
 * (+0x100410, 0x10000), spins until the GPU clears it, then writes the new
 * DMA_PUT. The GPU here is the ack thread in xbox_memory_layout.c, which
 * polled every 200 us, so each kickoff waited out a poll: in the DJ K scene
 * the game thread spent 84% of its time in this spin and the scene ran at
 * 42-56 fps. While KickOff runs the ack thread now polls without sleeping,
 * and it is woken once more for the new DMA_PUT. RECOMP_NV2A_KICK=0 = old. */
extern void xbox_nv2a_kick(void);
extern void xbox_nv2a_hurry(int on);
extern void sub_001912A0_gen(void);
void sub_001912A0(void)
{
    xbox_nv2a_hurry(1);
    sub_001912A0_gen();
    xbox_nv2a_hurry(0);
    xbox_nv2a_kick();
}

/* ---- sub_001910E0: how far the GPU is behind the title (test only) ---------
 *
 * D3D's make-space path (0x00191440) inserts NOP(5), kicks, and asks this how
 * much of the push buffer the GPU still has to run before it reaches that
 * point: under 32 KB it spins; 32 KB or more it sleeps until the GPU raises
 * software method 5 -- the branch that froze the game for good while nothing
 * delivered software methods (kernel_pgraph_tick in src/kernel/nv2a_intr.c).
 * Taken only when the GPU thread happens to be far behind, so only now and
 * then.
 *
 * JSRF_TEST_MAKESPACE_WAIT=1 takes it every time: the answer to the call from
 * 0x001914C6 is never below 32 KB. With the software methods delivered the
 * game plays on; with RECOMP_NV2A_SWM=0 it stops at the first make-space --
 * the 3 October freeze, on demand. */
#define MAKESPACE_CALL   0x001914C6u  /* the call whose answer the test keeps up */
#define MAKESPACE_ROOM   0x8000u      /* 32 KB: an answer below it takes the sleeping branch */
extern void sub_001910E0_gen(void);
void sub_001910E0(void)
{
    const char *e = sw_text(SW_JSRF_TEST_MAKESPACE_WAIT);
    const int force = (e && e[0] == '1') ? 1 : 0;
    uint32_t from = GARG(0);
    sub_001910E0_gen();
    if (force && from == MAKESPACE_CALL && g_eax < MAKESPACE_ROOM) {
        static unsigned long n;
        if (n++ < 3)
            recomp_log("  [TEST] make-space: sleeping branch forced (#%lu)\n", n);
        g_eax = MAKESPACE_ROOM;
    }
}

/* ---- sub_00191440: D3D's wait for the GPU to reach a point -----------------
 *
 * (time, flag), stdcall. D3D numbers the work it hands the GPU, and fences in
 * the push buffer write those numbers to one word. This returns once the word
 * has reached `time`. Short of it, D3D puts in a fence for `time` if there is
 * none yet (sub_00191390), finds where that fence is (sub_00191150), and asks
 * how much of the push buffer the GPU still has to read to get there
 * (sub_001910E0): 32 KB or more, it sleeps until the GPU raises NOP(5) there;
 * less, it spins on the word, as the console's GPU reads that much in
 * microseconds.
 *
 * Here the GPU is a thread paced to the frame rate, and the game queues a
 * frame or more ahead of it, so the spin lasted until that thread came back
 * from frame pacing's sleep: 55 to 71% of the game thread's time in the
 * garage and the menus on the Ally X. So this takes the game's steps up to
 * the spin, the same calls in the same order, and where it would spin it
 * sleeps with the guest lock given up, until the GPU thread writes the
 * number (nv2a_pb_wait_fence, in xboxrecomp's nv2a_pb_exec.c). The game's
 * own code then runs: it finds the word there and returns, or, where the
 * thread can't sleep, spins as before. RECOMP_FENCE_WAIT=0 spins always. */
#define D3D_NEWEST         0x030u      /* the newest number handed out */
#define D3D_FENCE_WORD     0x034u      /* the address of the word the fences write */
#define D3D_WAIT_FAR       0x8000u     /* from this far on, D3D sleeps on NOP(5) */
#define D3D_FENCE_FOR_RET  0x0019146Fu /* where sub_00191390 returns to */
#define D3D_FIND_RET       0x00191478u /* where sub_00191150 returns to */
#define D3D_HOW_FAR_RET    0x00191489u /* where sub_001910E0 returns to */
extern void sub_00191440_gen(void);
extern void sub_00191390(void);
extern void sub_00191150(void);
extern int nv2a_pb_wait_fence(uint32_t va, uint32_t top, uint32_t time);
/* The long wait, the game's own (32 KB or more away), timed for the
 * executor's report (b3's baseline, the performance review's M5): what D3D
 * waited for against where the walk was, and for how long. */
extern void nv2a_pb_long_wait(uint32_t top, uint32_t time, uint32_t word, uint32_t behind,
                              long long t0_us, long long t1_us);
extern long long host_info_us(void);
void sub_00191440(void)
{
    uint32_t time = GARG(1), dev = MEM32(D3D_DEVICE);
    uint32_t top = MEM32(dev + D3D_NEWEST), behind = 0, word = 0;
    long long t0 = 0;
    if (top - time < top - MEM32(MEM32(dev + D3D_FENCE_WORD))) {
        uint32_t sv_eax = g_eax, sv_ecx = g_ecx, sv_edx = g_edx, none = 0, at;
        if (time == top)
            guest_call_cdecl(sub_00191390, D3D_FENCE_FOR_RET, 1, &none);
        g_eax = time;
        at = guest_call_cdecl(sub_00191150, D3D_FIND_RET, 0, NULL);
        g_ecx = dev;
        g_edx = at;
        if (at) {
            behind = guest_call_cdecl(sub_001910E0, D3D_HOW_FAR_RET, 0, NULL);
            if (behind < D3D_WAIT_FAR) {
                nv2a_pb_wait_fence(MEM32(dev + D3D_FENCE_WORD), MEM32(dev + D3D_NEWEST), time);
            } else {
                word = MEM32(MEM32(dev + D3D_FENCE_WORD));
                t0 = host_info_us();
            }
        }
        g_eax = sv_eax; g_ecx = sv_ecx; g_edx = sv_edx;
    }
    sub_00191440_gen();
    if (t0) nv2a_pb_long_wait(MEM32(dev + D3D_NEWEST), time, word, behind, t0, host_info_us());
}

