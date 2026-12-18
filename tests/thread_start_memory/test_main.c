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
#include "guest_callers.h"

#define WORKERS     5
#define STACK_SIZE  (512u * 1024u)
#define IMAGE_END   0x00288620u
#define TLS_SIZE    20u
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
int kernel_call_count(void) { return 1; }
long kernel_log_budget(void) { return 0; }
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

/* The synthetic image supplies the main TLS template. The production
 * allocator chooses every address, including both host threads' TIBs. */
static DWORD s_creator;
static struct {
    uint32_t top, tib;
    HANDLE gate, thread;
} s_workers[WORKERS];
static HANDLE s_ready, s_finish;
static int s_reverse;
static uint32_t s_next;

static uint32_t stacks[8], tibs[10];

/* Inspect the host mapping without intentionally crashing a worker.
 * The POSIX compatibility layer's VirtualQuery reports every page as RW. */
static int guard_present(uint32_t top)
{
    uintptr_t guard = (uintptr_t)XBOX_TO_NATIVE_NONNULL(top + 16 - STACK_SIZE - PAGE_BYTES);
#ifdef _WIN32
    MEMORY_BASIC_INFORMATION info;
    return VirtualQuery((void *)guard, &info, sizeof info) == sizeof info &&
           info.Protect == PAGE_NOACCESS;
#else
    FILE *maps = fopen("/proc/self/maps", "r");
    char line[512], permissions[5];
    unsigned long lo, hi;
    int found = 0;
    if (!maps) fail("cannot inspect guest stack guard");
    while (fgets(line, sizeof line, maps)) {
        if (sscanf(line, "%lx-%lx %4s", &lo, &hi, permissions) == 3 &&
            lo <= guard && guard + PAGE_BYTES <= hi) {
            found = !strncmp(permissions, "---", 3);
            break;
        }
    }
    fclose(maps);
    return found;
#endif
}

static void check_tib(uint32_t tib)
{
    uint32_t block = tib + 0x40, data = block + TLS_SIZE;
    uint32_t current = BRIDGE_FIELD32(tib, XBOX_KPCR_PREFIX, PrcbData.CurrentThread);
    if (BRIDGE_FIELD32(tib, XBOX_KPCR_PREFIX, NtTib.Self) != tib ||
        BRIDGE_FIELD32(tib, XBOX_KPCR_PREFIX, NtTib.StackBase) != data ||
        BRIDGE_MEM32(block) != data || BRIDGE_MEM32(block + 4) != 0x12345678 ||
        BRIDGE_MEM32(data) || current != data + 64 ||
        BRIDGE_FIELD32(current, XBOX_KTHREAD_PREFIX, TlsData) != current + 0x100 ||
        BRIDGE_MEM32(current + 0x100))
        fail("incorrect or stale private thread state");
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
    check_tib(g_fs_base);
    BRIDGE_MEM32(g_fs_base + 0x40 + TLS_SIZE) = 1;
    BRIDGE_MEM32(s_workers[n].top + 16 - STACK_SIZE) = 1;
    xbox_guest_lock_release();
    SetEvent(s_ready);
    wait_for(s_finish, "worker finish gate");
    if (n & 1) {
        /* Terminate without holding the fixture's guest lock. */
        bridge_PsTerminateSystemThread();
        fail("worker termination returned");
    }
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
    int n;
    /* Exhaust one resource at a time. No inline fallback, leaked stack,
     * or placeholder handle on failure. */
    spawn(WORKER_VA, 0);
    if (g_eax != (uint32_t)STATUS_INSUFFICIENT_RESOURCES || BRIDGE_MEM32(HANDLE_VA))
        fail("accepted a worker without a stack");
    for (n = 0; n < 8; n++) xbox_FreeThreadStack(stacks[n]);
    spawn(WORKER_VA, 0);
    if (g_eax != (uint32_t)STATUS_INSUFFICIENT_RESOURCES || BRIDGE_MEM32(HANDLE_VA))
        fail("accepted a worker without a TIB");
    for (n = 2; n < 10; n++) xbox_FreeThreadTib(tibs[n]);
    for (n = 0; n < WORKERS; n++) {
        s_workers[n].top = stacks[n];
        s_workers[n].tib = tibs[n + 2];
        BRIDGE_FIELD32(tibs[n + 2], XBOX_KPCR_PREFIX, NtTib.Self) = 0;
        spawn(WORKER_VA, (uint32_t)n);
        if (g_eax || !t_holds) fail("spawn failed or lost guest lock");
        check_tib(tibs[n + 2]);  /* worker still held at its start gate */
        s_workers[n].thread = bridge_take_handle(BRIDGE_MEM32(HANDLE_VA));
        if (!s_workers[n].thread) fail("missing worker handle");
        if (!s_reverse) start_worker(n);
    }
    if (s_reverse)
        for (n = WORKERS - 1; n >= 0; n--) start_worker(n);

    /* Make the first game allocation through the production Nt bridge. */
    uint32_t saved = g_esp;
    g_esp -= 5 * 4;
    BRIDGE_MEM32(HANDLE_VA) = 0;
    BRIDGE_MEM32(HANDLE_VA + 4) = 380;
    BRIDGE_MEM32(g_esp) = HANDLE_VA;
    BRIDGE_MEM32(g_esp + 4) = 0;
    BRIDGE_MEM32(g_esp + 8) = HANDLE_VA + 4;
    BRIDGE_MEM32(g_esp + 12) = MEM_RESERVE | MEM_COMMIT;
    BRIDGE_MEM32(g_esp + 16) = PAGE_READWRITE;
    bridge_NtAllocateVirtualMemory();
    s_next = BRIDGE_MEM32(HANDLE_VA);
    if (g_eax || s_next != XBOX_HEAP_BASE || BRIDGE_MEM32(HANDLE_VA + 4) != PAGE_BYTES)
        fail("unexpected page for the allocation after the workers");
    BRIDGE_MEM32(g_esp + 4) = HANDLE_VA + 4;
    BRIDGE_MEM32(g_esp + 8) = MEM_RELEASE;
    bridge_NtFreeVirtualMemory();
    if (g_eax) fail("first allocation not released");
    g_esp = saved;
}

recomp_func_t recomp_lookup(uint32_t xbox_va)
{
    return xbox_va == GAME_VA ? game : xbox_va == WORKER_VA ? worker : NULL;
}
recomp_func_t recomp_lookup_manual(uint32_t xbox_va) { (void)xbox_va; return NULL; }

int main(int argc, char **argv)
{
    void *ram = VirtualAlloc(NULL, XBOX_HEAP_TOP, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    int i;

    if (argc != 2 || (strcmp(argv[1], "early") && strcmp(argv[1], "reverse")))
        fail("expected early or reverse");
    s_reverse = !strcmp(argv[1], "reverse");
    if (!ram) fail("no memory for the guest");
    g_xbox_mem_offset = (ptrdiff_t)(uintptr_t)ram;
    xbox_HeapInit();
    BRIDGE_MEM32(XBOX_TLS_TEMPLATE + 4) = 0x12345678;
    if (xbox_RuntimeInit(0xFFFFFFFFu, TLS_SIZE) ||
        xbox_RuntimeInit(XBOX_MAIN_TLS_DATA - PAGE_BYTES, TLS_SIZE) ||
        xbox_RuntimeInit(IMAGE_END, XBOX_TLS_TEMPLATE_BYTES + 1) ||
        !xbox_RuntimeInit(IMAGE_END, TLS_SIZE))
        fail("runtime layout bounds");
    for (i = 0; i < 8; i++) {
        stacks[i] = xbox_AllocThreadStack();
        if (!stacks[i] || stacks[i] >= XBOX_MAIN_TLS_DATA ||
            stacks[i] + 16 < IMAGE_END + PAGE_BYTES + STACK_SIZE ||
            (i && stacks[i] - stacks[i - 1] != PAGE_BYTES + STACK_SIZE))
            fail("worker stack overlaps image, guard or TLS");
        if (!guard_present(stacks[i])) fail("worker stack lacks a guard page");
    }
    /* Contention on a just-started worker asks for a 256-word backtrace
     * with only 27 words left. Keep the last valid caller, including
     * when the diagnostic starts a word below the stack or in a guard. */
    {
        uint32_t end = stacks[3] + 16, low = end - STACK_SIZE;
        uint32_t callers[16];
        int at[16];
        g_xbox_code_lo = 0x11000;
        g_xbox_code_hi = 0x12000;
        BRIDGE_MEM8(0x11010) = 0xE8;
        BRIDGE_MEM32(end - 4) = 0x11015;
        BRIDGE_MEM32(low) = 0x11015;
        if (xbox_guest_callers(end - 108, 0, 256, callers, at, 16) != 1 ||
            at[0] != 26 || callers[0] != 0x11015 ||
            xbox_guest_callers(end - 108, 32, 32, callers, at, 16) ||
            xbox_guest_callers(end, 0, 256, callers, at, 16) ||
            xbox_guest_callers(low, -1, 2, callers, at, 16) != 1 || at[0] != 0)
            fail("backtrace crossed worker stack guard");
        g_xbox_code_lo = g_xbox_code_hi = 0;
    }
    for (i = 0; i < 10; i++) {
        tibs[i] = xbox_AllocThreadTib();
        if (tibs[i] < stacks[7] + 16 || tibs[i] >= XBOX_MAIN_TLS_DATA ||
            (i && tibs[i] - tibs[i - 1] != 2 * PAGE_BYTES))
            fail("bad TIB placement");
        check_tib(tibs[i]);
    }
    if (xbox_LaunchDataPage() < tibs[9] + 2 * PAGE_BYTES ||
        xbox_LaunchDataPage() + 2 * PAGE_BYTES > XBOX_MAIN_TLS_DATA)
        fail("launch data outside runtime region");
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
    for (i = 0; i < 8; i++) {
        if (xbox_AllocThreadStack() != stacks[i] || BRIDGE_MEM32(stacks[i] + 16 - STACK_SIZE))
            fail("stack not released and cleared");
        if (xbox_AllocThreadTib() != tibs[i + 2]) fail("TIB not released");
        check_tib(tibs[i + 2]);
    }
    check_tib(tibs[0]);
    check_tib(tibs[1]);
#ifdef _WIN32
    VirtualFree(ram, 0, MEM_RELEASE);
#else
    VirtualFree(ram, XBOX_HEAP_TOP, MEM_RELEASE);
#endif

    printf("guest addresses");
    for (i = 0; i < WORKERS; i++)
        printf(" %08X/%08X", s_workers[i].top, s_workers[i].tib);
    printf(" next=%08X\n", s_next);
    return 0;
}
