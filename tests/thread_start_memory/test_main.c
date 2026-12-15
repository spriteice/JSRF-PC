/* Known bug 101. Run the real thread bridge and heap with two schedules.
 * In "early" each worker enters its guest routine before the next spawn.
 * In "reverse" all workers wait at bridge_thread_main's first hook, then
 * enter one at a time, last created first. Keep them alive until the next
 * guest allocation so stack reuse can't change the comparison.
 */
#include "kernel.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifndef _WIN32
#include <unistd.h>   /* _exit */
#endif
#include "xbox_memory_layout.h"
#include "kernel_bridge.h"

#define WORKERS     5
#define STACK_SIZE  (512u * 1024u)   /* XBOX_THREAD_STACK_SIZE, a worker's guest stack */
#define TIB_SIZE    4500u            /* a TIB with JSRF's TLS, as the logs give it */
#define GAME_VA     0x00010000u      /* the routines' guest addresses, made up */
#define WORKER_VA   0x00010010u
#define WAIT_MS     15000
#define PAGE_BYTES  4096u
#define HANDLE_VA   0x00002000u

static void fail(const char *what)
{
    printf("FAIL: %s\n", what);
    fflush(stdout);
    _exit(1);
}

/* ---- what the runtime gives the heap and the bridge ---------------------- */

size_t g_xbox_total_ram = 0x04000000u;   /* the heap runs to 64 MB */
size_t g_xbox_map_size;
size_t xbox_GetMappedSize(void) { return g_xbox_total_ram; }
void xbox_log(int level, const char *subsystem, const char *fmt, ...)
{
    (void)level; (void)subsystem; (void)fmt;
}
void xbox_kernel_call_waited(int waited) { (void)waited; }

RECOMP_TLS uint32_t g_eax, g_ecx, g_edx, g_esp;
RECOMP_TLS uint32_t g_ebx, g_esi, g_edi;
RECOMP_TLS uint32_t g_fs_base = XBOX_TIB_MAIN, g_seh_ebp;
ptrdiff_t g_xbox_mem_offset;
uint32_t g_xbox_code_lo, g_xbox_code_hi;

/* ---- the guest lock: a plain one, held by the game and each worker ------- */

static CRITICAL_SECTION s_guest_lock;
static RECOMP_TLS int t_holds;

void xbox_guest_lock_acquire(void) { EnterCriticalSection(&s_guest_lock); t_holds = 1; }
void xbox_guest_lock_release(void) { t_holds = 0; LeaveCriticalSection(&s_guest_lock); }
int xbox_guest_lock_drop(void)
{
    int held = t_holds;
    if (held) xbox_guest_lock_release();
    return held;
}
void xbox_guest_lock_retake(int held) { if (held) xbox_guest_lock_acquire(); }
int xbox_guest_lock_idle_takes_lock(void) { return 0; }
void xbox_guest_lock_mark_idle(void) { }
void guest_lock_hand_over_to_resumed(void) { }
uint32_t gcs_caller(void) { return 0; }

/* Stand in for xbox_memory_layout.c's loader with the same allocation
 * sizes and alignments. Let the production heap choose every address. */
static DWORD s_creator;
static int s_spawning;
static struct {
    uint32_t top, tib;
    HANDLE gate, thread;
} s_workers[WORKERS];
static HANDLE s_ready, s_finish;
static int s_reverse;
static uint32_t s_next;

uint32_t xbox_AllocThreadStack(void)
{
    uint32_t base;
    if (GetCurrentThreadId() != s_creator || !t_holds || s_workers[s_spawning].top)
        fail("expected one stack on the creator under the guest lock");
    base = xbox_HeapAlloc(STACK_SIZE, PAGE_BYTES, XBOX_HEAP_RUNTIME);
    if (!base) fail("stack allocation failed");
    s_workers[s_spawning].top = base + STACK_SIZE - 16;
    return s_workers[s_spawning].top;
}

uint32_t xbox_ThreadStackSize(void) { return STACK_SIZE; }

void xbox_FreeThreadStack(uint32_t top)
{
    xbox_HeapFree(top + 16 - STACK_SIZE, XBOX_HEAP_RUNTIME);
}

uint32_t xbox_AllocThreadTib(void)
{
    uint32_t tib;
    if (GetCurrentThreadId() != s_creator || !t_holds || s_workers[s_spawning].tib)
        fail("expected one TIB on the creator under the guest lock");
    tib = xbox_HeapAlloc(TIB_SIZE, 16, XBOX_HEAP_RUNTIME);
    if (!tib || tib != s_workers[s_spawning].top + 16)
        fail("TIB did not immediately follow its stack");
    s_workers[s_spawning].tib = tib;
    return tib;
}

static void wait_for(HANDLE event, const char *what)
{
    if (WaitForSingleObject(event, WAIT_MS) != WAIT_OBJECT_0)
        fail(what);
}

void kthread_starting(uint32_t routine, uint32_t ctx1)
{
    if (routine != WORKER_VA || ctx1 >= WORKERS) fail("invalid worker");
    wait_for(s_workers[ctx1].gate, "worker start gate");
}

static void worker(void)
{
    uint32_t n = BRIDGE_MEM32(g_esp + 4);    /* StartContext1 */
    if (n >= WORKERS || GetCurrentThreadId() == s_creator)
        fail("expected a spawned worker");
    /* Two context words and a return address on the guest stack. */
    if (g_esp + 12 != s_workers[n].top || g_fs_base != s_workers[n].tib)
        fail("worker received the wrong guest stack or TIB");
    xbox_guest_lock_release();
    SetEvent(s_ready);
    wait_for(s_finish, "worker finish gate");
    xbox_guest_lock_acquire();
}

/* One PsCreateSystemThreadEx, as the game's code makes it: ten arguments on
 * the guest stack, StartContext1 the worker's number. */
static void spawn(uint32_t routine, uint32_t n)
{
    uint32_t sp = g_esp, i;
    g_esp -= 64;
    for (i = 0; i < 10; i++) BRIDGE_MEM32(g_esp + i * 4) = 0;
    if (routine == WORKER_VA) BRIDGE_MEM32(g_esp) = HANDLE_VA;
    BRIDGE_MEM32(g_esp + 5 * 4) = n;          /* StartContext1 */
    BRIDGE_MEM32(g_esp + 9 * 4) = routine;    /* StartRoutine */
    bridge_PsCreateSystemThreadEx();
    g_esp = sp;
}

static void start_worker(int n)
{
    xbox_guest_lock_release();
    SetEvent(s_workers[n].gate);
    wait_for(s_ready, "worker did not enter its guest routine");
    xbox_guest_lock_acquire();
}

/* The first bridge call runs the game inline. Subsequent calls spawn. */
static void game(void)
{
    /* On this fresh heap the next page after each 4,500-byte TIB is two
     * pages past its start. Check that footprint even if both runs agree. */
    const uint32_t stride = STACK_SIZE + 2 * PAGE_BYTES;
    int n;
    for (n = 0; n < WORKERS; n++) {
        s_spawning = n;
        spawn(WORKER_VA, (uint32_t)n);
        s_workers[n].thread = bridge_take_handle(BRIDGE_MEM32(HANDLE_VA));
        if (!s_workers[n].thread) fail("missing worker handle");
        if (!s_reverse) start_worker(n);
    }
    if (s_reverse)
        for (n = WORKERS - 1; n >= 0; n--) start_worker(n);

    s_next = xbox_HeapAlloc(PAGE_BYTES, PAGE_BYTES, XBOX_HEAP_VIRTUAL);
    if (s_next != XBOX_HEAP_BASE + WORKERS * stride)
        fail("unexpected page for the allocation after the workers");
}

recomp_func_t recomp_lookup(uint32_t xbox_va)
{
    return xbox_va == GAME_VA ? game : xbox_va == WORKER_VA ? worker : NULL;
}
recomp_func_t recomp_lookup_manual(uint32_t xbox_va) { (void)xbox_va; return NULL; }

int main(int argc, char **argv)
{
    void *ram = calloc(1, XBOX_HEAP_TOP);
    int i;

    if (argc != 2 || (strcmp(argv[1], "early") && strcmp(argv[1], "reverse")))
        fail("expected early or reverse");
    s_reverse = !strcmp(argv[1], "reverse");
    if (!ram) fail("no memory for the guest");
    g_xbox_mem_offset = (ptrdiff_t)(uintptr_t)ram;
    xbox_HeapInit();
    InitializeCriticalSection(&s_guest_lock);
    s_creator = GetCurrentThreadId();
    s_ready = CreateEventA(NULL, FALSE, FALSE, NULL);
    s_finish = CreateEventA(NULL, TRUE, FALSE, NULL);
    if (!s_ready || !s_finish) fail("creating worker events");
    for (i = 0; i < WORKERS; i++) {
        s_workers[i].gate = CreateEventA(NULL, FALSE, FALSE, NULL);
        if (!s_workers[i].gate) fail("creating start gate");
    }

    g_esp = XBOX_STACK_TOP - 256;
    xbox_guest_lock_acquire();
    spawn(GAME_VA, 0);
    xbox_guest_lock_release();
    SetEvent(s_finish);
    for (i = 0; i < WORKERS; i++) {
        wait_for(s_workers[i].thread, "worker did not exit");
        CloseHandle(s_workers[i].thread);
        CloseHandle(s_workers[i].gate);
    }
    CloseHandle(s_ready);
    CloseHandle(s_finish);
    DeleteCriticalSection(&s_guest_lock);
    free(ram);

    printf("guest addresses");
    for (i = 0; i < WORKERS; i++)
        printf(" %08X/%08X", s_workers[i].top, s_workers[i].tib);
    printf(" next=%08X\n", s_next);
    return 0;
}
