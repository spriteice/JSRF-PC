/* Exercise the production handlers with real stores, including an APU
 * writer thread, and an OS read that cannot rely on a userspace fault. */
#define _GNU_SOURCE 1
#include "../common/memory_fixture.h"
#include "xbox_watch_fault.h"
#include "apu/apu_shim.h"

#define START_VA XBOX_CONTIG_BASE

uint8_t *g_apu_ram_ptr;
int g_apu_window_only;
XboxMirrorProbe xbox_mirrors[XBOX_NUM_MIRRORS];

#ifndef _WIN32
#include <unistd.h>
static void on_fault(int sig, siginfo_t *si, void *ctx)
{
    if (!xbox_watch_signal(sig, si, ctx)) _exit(100);
}
#endif

static void install(void)
{
#ifdef _WIN32
    CHECK_VM(AddVectoredExceptionHandler(1, xbox_watch_exception));
#else
    struct sigaction sa = {0};
    sa.sa_sigaction = on_fault;
    sa.sa_flags = SA_SIGINFO;
    sigemptyset(&sa.sa_mask);
    CHECK_VM(!sigaction(SIGSEGV, &sa, NULL));
#endif
}

static void mirror_access(void)
{
    volatile uint8_t *p = XBOX_TO_NATIVE_NONNULL(0x80000);
    XboxMirrorProbe *m = xbox_mirrors;
    p[5] = 7;
    CHECK_VM(xbox_mirror_arm(m, (void *)p, P));
    CHECK_VM(xbox_mirror_arm(m + 1, (void *)(p + P), P));
    CHECK_VM(xbox_mirror_arm(m + 2, (void *)(p + 2 * P), P));
    CHECK_VM(!xbox_mirror_touch((uintptr_t)p - 1, 1, 0));
    CHECK_VM(!xbox_mirror_touch((uintptr_t)p + 3 * P, 0, 0));
    CHECK_VM(p[5] == 7);
    CHECK_VM(__atomic_load_n(&m->state, __ATOMIC_ACQUIRE) == MIRROR_OPEN);
    CHECK_VM(!m->write && m->first == 5 && m->pc);
    p[6] = 9;
    CHECK_VM(!m->write && m->first == 5);
    CHECK_VM(__atomic_load_n(&m[1].state, __ATOMIC_ACQUIRE) == MIRROR_PENDING);
    p[P + 3] = 42;
    CHECK_VM(__atomic_load_n(&m[1].state, __ATOMIC_ACQUIRE) == MIRROR_OPEN);
    CHECK_VM(p[P + 3] == 42 && m[1].write && m[1].first == 3 && m[1].pc);
    xbox_mirror_io((uintptr_t)p + 2 * P - 1, 2, 1);
    CHECK_VM(__atomic_load_n(&m[2].state, __ATOMIC_ACQUIRE) == MIRROR_OPEN);
    CHECK_VM(m[2].write && !m[2].first && !m[2].pc);
    CHECK_VM(host_page(0x80000 + 2 * P) == RW);
}

static void addresses(void)
{
    uint32_t a = 0x001A77B0, tagged = START_VA + a;
    ARG(0) = a;
    bridge_MmGetPhysicalAddress();
    CHECK_VM(g_eax == a && xbox_MmGetPhysicalAddress(XBOX_TO_NATIVE(a)) == a);
    ARG(0) = tagged;
    bridge_MmGetPhysicalAddress();
    CHECK_VM(g_eax == tagged && xbox_MmGetPhysicalAddress(window + a) == tagged);
    CHECK_VM(xbox_phys_resolve(XBOX_PHYS_DMA, a, a + 1, 0) == tagged);
    CHECK_VM(xbox_phys_resolve(XBOX_PHYS_DMA, a, a, 0) == a);
    CHECK_VM(xbox_phys_resolve(XBOX_PHYS_DMA, a, 0, 1) == tagged);
    CHECK_VM(xbox_phys_resolve(XBOX_PHYS_DMA, tagged, a, 1) == tagged);
    CHECK_VM(xbox_phys_resolve(XBOX_PHYS_DMA, XBOX_CONTIG_SIZE, 0, 1) == XBOX_CONTIG_SIZE);
    CHECK_VM(apu_phys_ptr(a) == (uint8_t *)((uintptr_t)window - START_VA + a));
    CHECK_VM(apu_phys_ptr(tagged + XBOX_CONTIG_SIZE) == window + a);
    g_apu_window_only = 1;
    CHECK_VM(apu_phys_ptr(a) == window + a);
    g_apu_window_only = 0;
}

typedef struct { volatile unsigned n[3][3]; } Counts;
static void track(void *ctx, uint32_t va, enum xbox_watch_event event)
{
    Counts *counts = ctx;
    __atomic_fetch_add(&counts->n[event][(va - START_VA) / P], 1, __ATOMIC_RELAXED);
}

static HANDLE start;
static DWORD WINAPI apu_store(LPVOID param)
{
    CHECK_VM(WaitForSingleObject(start, 15000) == WAIT_OBJECT_0);
    stl_le_phys(address_space_memory, START_VA + P + (uintptr_t)param, 0x12345678);
    return 0;
}

static void stores(void)
{
    Counts counts = {0};
    XboxMemWatch w = {track, &counts, 0, 0}, other = w;
    CHECK_VM(!xbox_mem_watch(XBOX_HEAP_BASE, P, &w));
    CHECK_VM(!xbox_mem_watch(START_VA, 0, &w));
    CHECK_VM(!xbox_mem_watch(START_VA, UINT32_MAX, &w));
    CHECK_VM(!xbox_mem_watch(START_VA + 3 * P - 1, 2, &w));
    CHECK_VM(xbox_mem_watch(START_VA + P - 1, 2, &w));
    CHECK_VM(!xbox_mem_watch(START_VA + 2 * P, 1, &w));
    CHECK_VM(!xbox_mem_watch(START_VA + P, 2 * P, &other));
    CHECK_VM(host_page(START_VA) == RO && host_page(START_VA + P) == RO);
    CHECK_VM(host_page(START_VA + 2 * P) == RW);
    CHECK_VM(!xbox_mem_watch_fault((uintptr_t)(window + 2 * P)));
    CHECK_VM(!xbox_mem_watch_fault((uintptr_t)g_xbox_mem_offset));
    ARG(0) = START_VA;
    bridge_MmQueryAddressProtect();
    CHECK_VM(g_eax == 0x404 && !counts.n[XBOX_WATCH_WRITE][0]);
    volatile uint8_t *p = window;
    p[0] = 5;
    p[P - 1] = 7;
    CHECK_VM(p[0] == 5 && p[P - 1] == 7 && counts.n[XBOX_WATCH_WRITE][0] == 1);
    CHECK_VM(host_page(START_VA) == RW && host_page(START_VA + P) == RO);

    start = CreateEventA(NULL, TRUE, FALSE, NULL);
    CHECK_VM(start);
    HANDLE a = CreateThread(NULL, 0, apu_store, NULL, 0, NULL);
    HANDLE b = CreateThread(NULL, 0, apu_store, (void *)(uintptr_t)4, 0, NULL);
    CHECK_VM(a && b && SetEvent(start));
    CHECK_VM(WaitForSingleObject(a, 15000) == WAIT_OBJECT_0);
    CHECK_VM(WaitForSingleObject(b, 15000) == WAIT_OBJECT_0);
    CloseHandle(a);
    CloseHandle(b);
    CloseHandle(start);
    CHECK_VM(ldl_le_phys(NULL, START_VA + P) == 0x12345678);
    CHECK_VM(ldl_le_phys(NULL, START_VA + P + 4) == 0x12345678);
    CHECK_VM(counts.n[XBOX_WATCH_WRITE][1] == 1 && host_page(START_VA + P) == RW);
    CHECK_VM(xbox_mem_unwatch(&w));
}

static void read_into_window(void)
{
    Counts counts = {0};
    XboxMemWatch w = {track, &counts, 0, 0};
    uint32_t va = START_VA + P - 1;
    CHECK_VM(xbox_mem_watch(START_VA, 3 * P, &w));
    CHECK_VM(xbox_mem_host_write_begin(va, 2));
    CHECK_VM(counts.n[XBOX_WATCH_WRITE][0] == 1 && counts.n[XBOX_WATCH_WRITE][1] == 1);
    CHECK_VM(host_page(START_VA) == RW && host_page(START_VA + P) == RW);
    CHECK_VM(host_page(START_VA + 2 * P) == RO && !counts.n[XBOX_WATCH_WRITE][2]);
#ifdef _WIN32
    HANDLE reader, writer;
    DWORD n;
    CHECK_VM(CreatePipe(&reader, &writer, NULL, 0));
    CHECK_VM(WriteFile(writer, "ab", 2, &n, NULL) && n == 2);
    CHECK_VM(ReadFile(reader, window + P - 1, 2, &n, NULL) && n == 2);
    CloseHandle(reader);
    CloseHandle(writer);
#else
    int fd[2];
    CHECK_VM(!pipe(fd) && write(fd[1], "ab", 2) == 2);
    CHECK_VM(read(fd[0], window + P - 1, 2) == 2);
    close(fd[0]);
    close(fd[1]);
#endif
    CHECK_VM(!memcmp(window + P - 1, "ab", 2));
    CHECK_VM(xbox_mem_unwatch(&w) && host_page(START_VA + 2 * P) == RW);
    CHECK_VM(!xbox_mem_watch(va, 1, &w));
    xbox_mem_host_write_end(va, 2);
    CHECK_VM(xbox_mem_watch(va, 1, &w) && xbox_mem_unwatch(&w));
    CHECK_VM(counts.n[XBOX_WATCH_WRITE][0] == 1);
}

static void retire(void)
{
    Counts counts = {0};
    XboxMemWatch w = {track, &counts, 0, 0}, other = w;
    CHECK_VM(xbox_mem_watch(START_VA, 2 * P, &w));
    CHECK_VM(xbox_ContiguousProtect(START_VA, P, RO));
    CHECK_VM(counts.n[XBOX_WATCH_PROTECT][0] == 1);
    CHECK_VM(!xbox_mem_watch_fault((uintptr_t)window));
    CHECK_VM(!xbox_mem_watch(START_VA, 1, &other));
    CHECK_VM(xbox_ContiguousFree(START_VA) == 3 * P);
    CHECK_VM(counts.n[XBOX_WATCH_FREE][1] == 1 && !counts.n[XBOX_WATCH_FREE][0]);
    CHECK_VM(xbox_ContiguousAlloc(P, P) == START_VA && !window[0]);
    CHECK_VM(xbox_mem_watch(START_VA, P, &other));
    CHECK_VM(xbox_mem_unwatch(&w) && host_page(START_VA) == RO);
    CHECK_VM(xbox_mem_unwatch(&other) && host_page(START_VA) == RW);
    CHECK_VM(xbox_ContiguousFree(START_VA) == P);
}

int main(void)
{
    void *ram = VirtualAlloc(NULL, g_xbox_map_size, MEM_RESERVE | MEM_COMMIT, RW);
    window = VirtualAlloc(NULL, XBOX_CONTIG_SIZE, MEM_RESERVE | MEM_COMMIT, RW);
    CHECK_VM(ram && window);
    g_apu_ram_ptr = window;
    g_xbox_mem_offset = (ptrdiff_t)(uintptr_t)ram;
    g_esp = 0x3000;
    xbox_HeapInit();
    install();
    mirror_access();
    addresses();
    CHECK_VM(xbox_ContiguousAllocEx(3 * P, 0, UINT32_MAX, P, 0x404) == START_VA);
    stores();
    read_into_window();
    retire();
#ifdef _WIN32
    VirtualFree(window, 0, MEM_RELEASE);
    VirtualFree(ram, 0, MEM_RELEASE);
#else
    VirtualFree(window, XBOX_CONTIG_SIZE, MEM_RELEASE);
    VirtualFree(ram, g_xbox_map_size, MEM_RELEASE);
#endif
    puts("mm_protect: all cases pass");
    return 0;
}
