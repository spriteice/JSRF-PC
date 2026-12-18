/* What the parts of src/kernel/kernel_sched.c and kernel_thread.c that
 * run.py cuts out need around them: the guest lock's reports and the counts
 * the freeze report prints, as stubs. The picture's count and the game's
 * frame (nv2a_gl_progress, nv2a_gl_flips) are in test_main.c, after the
 * freeze watch's weak declarations of them. */
#define _GNU_SOURCE
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include "platform/recomp_log.h"
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "xbox_winnt.h"
#include "kernel/kernel.h"
#include "kernel_bridge.h"
#include "xbox_memory_layout.h"
#include "platform/host_info.h"

/* The guest lock's own reports, on the report thread: each says nothing
 * here, and none of them takes the guest lock in the bridge either. */
void xbox_guest_lock_report(void) {}
void xbox_guest_lock_stats(void) {}
void xbox_guest_cs_report(void) {}
void recomp_fp_report(void);
void recomp_fp_report(void) {}

/* What the minute's [MEM] lines read (kernel_memory_minute, on the report
 * thread): nothing held, as no case runs a minute. The stacks line is its
 * own case's (kernel_memory_stacks), with a spawned thread's stack 512 KB,
 * and the guest's esp as the dispatch sees it at a call. */
RECOMP_TLS uint32_t g_esp;
double host_info_seconds(void) { return 0.0; }
void xbox_heap_report(double seconds) { (void)seconds; }
/* This fixture exercises thread reporting without a mapped guest heap. */
int xbox_mmtrace_on(void) { return 0; }
void xbox_mirror_report(void) {}
NTSTATUS __stdcall xbox_MmQueryStatistics(PXBOX_MM_STATISTICS stats)
{
    (void)stats;
    return STATUS_UNSUCCESSFUL;
}
void xbox_ContiguousUsage(uint32_t *live, uint32_t *peak, uint32_t *high, uint32_t *blocks)
{
    *live = 0; *peak = 0; *high = 0; *blocks = 0;
}
uint32_t xbox_ThreadStackSize(void) { return 512u * 1024u; }

/* The counts the freeze report prints. */
void kernel_apu_counts(unsigned *raised, unsigned *claimed)
{
    *raised = 0; *claimed = 0;
}
void kernel_dpc_counts(unsigned long *queued, unsigned long *run, long *waiting)
{
    *queued = 0; *run = 0; *waiting = 0;
}
void kernel_vblank_counts(unsigned long *raised, unsigned long *claimed,
                          unsigned long *declined, uint32_t *enabled)
{
    *raised = 0; *claimed = 0; *declined = 0; *enabled = 0;
}
void kernel_swm_counts(unsigned long *raised, unsigned long *waiting, int *in_flight,
                       uint32_t *param, uint32_t *intr, uint32_t *fifo)
{
    *raised = 0; *waiting = 0; *in_flight = 0; *param = 0; *intr = 0; *fifo = 0;
}
