/* Exercise physical offsets through the actual kernel bridges. A separate
 * window lets us check for accidental writes to low guest RAM. */
#include "../common/memory_fixture.h"

#define START_VA XBOX_CONTIG_BASE
#define GPU_OFFSET (XBOX_CONTIG_SIZE - XBOX_GPU_INSTANCE_DEFAULT)
#define WRITE_COMBINE_RW 0x404u

static uint32_t request(uint32_t bytes, uint32_t low, uint32_t high,
                        uint32_t alignment, uint32_t prot)
{
    ARG(0) = bytes; ARG(1) = low; ARG(2) = high; ARG(3) = alignment; ARG(4) = prot;
    bridge_MmAllocateContiguousMemoryEx();
    return g_eax;
}

static uint32_t protection(uint32_t va)
{
    ARG(0) = va;
    bridge_MmQueryAddressProtect();
    return g_eax;
}

static uint32_t protect(uint32_t va, uint32_t bytes, uint32_t prot)
{
    ARG(0) = va; ARG(1) = bytes; ARG(2) = prot;
    bridge_MmSetAddressProtect();
    return g_eax;
}

static void release(uint32_t va)
{
    ARG(0) = va;
    bridge_MmFreeContiguousMemory();
    CHECK_VM(!g_eax);
}

static void usage_is(uint32_t expected, uint32_t n)
{
    uint32_t live, peak, high, blocks;
    xbox_ContiguousUsage(&live, &peak, &high, &blocks);
    CHECK_VM(live == expected && blocks == n && peak >= live);
    CHECK_VM(high == xbox_ContiguousAllocatedBytes() && high >= live);
}

/* The first six placements in JSRF's archived stage loads. */
static void startup(void)
{
    uint32_t a[6];
    a[0] = request(96, 0, 0x07FFFFFF, 0, RW);
    a[1] = request(524288, 0, 0x07FFFFFF, 128, WRITE_COMBINE_RW);
    a[2] = request(622592, 0, 0x07FFFFFF, 16384, WRITE_COMBINE_RW);
    a[3] = request(1228800, 0, 0x07FFFFFF, 16384, WRITE_COMBINE_RW);
    a[4] = request(1228800, 0, 0x07FFFFFF, 16384, WRITE_COMBINE_RW);
    ARG(0) = 8192;
    bridge_MmAllocateContiguousMemory();
    a[5] = g_eax;
    CHECK_VM(a[0] == START_VA && a[1] == START_VA + 0x1000);
    CHECK_VM(a[2] == START_VA + 0x84000 && a[3] == START_VA + 0x11C000);
    CHECK_VM(a[4] == START_VA + 0x248000 && a[5] == START_VA + 0x81000);
    CHECK_VM(protection(a[1]) == WRITE_COMBINE_RW && host_page(a[1]) == RW);
    ARG(0) = a[1];
    bridge_MmQueryStatistics();
    XBOX_MM_STATISTICS stats;
    memcpy(&stats, window + (a[1] - START_VA), sizeof stats);
    CHECK_VM(!g_eax && stats.AvailablePages == (xbox_guest_ram() - XBOX_HEAP_BASE) / P);
    ARG(0) = a[1] - 4;
    bridge_MmQueryStatistics();
    CHECK_VM(g_eax == (uint32_t)STATUS_INVALID_PARAMETER);
    CHECK_VM(xbox_ContiguousAllocatedBytes() == 0x374000);
    usage_is(3532 * 1024, 6);
    ARG(0) = a[0] + 96;
    bridge_MmQueryAllocationSize();
    CHECK_VM(g_eax == P - 96);
    for (int i = 0; i < 6; i++) release(a[i]);
    usage_is(0, 0);
    CHECK_VM(xbox_ContiguousAllocatedBytes() == 0x374000);
}

static void limits_and_reuse(void)
{
    uint32_t at = 4 * P;
    BRIDGE_MEM32(at) = 0xFEED;
    uint32_t fixed = request(2 * P - 1, at, at + 2 * P - 1, P, RW);
    CHECK_VM(fixed == START_VA + at && BRIDGE_MEM32(at) == 0xFEED);
    uint32_t serial = xbox_ContiguousBlockSerial(fixed);
    CHECK_VM(serial && xbox_ContiguousBlockSerial(fixed + 2 * P - 1) == serial);
    window[at] = 42;
    window[at + P] = 43;
    CHECK_VM(!request(P, at, at + P - 1, P, RW) && window[at] == 42);
    CHECK_VM(!request(2 * P, at - P, at + P - 1, P, RW));
    CHECK_VM(!request(1, 1, P - 1, 0, RW));
    CHECK_VM(!request(P, P, 2 * P - 1, 2 * P, RW));
    CHECK_VM(!request(P, 2 * P, P, P, RW));
    CHECK_VM(!request(UINT32_MAX, 0, UINT32_MAX, P, RW));
    CHECK_VM(!request(P, UINT32_MAX - 1, UINT32_MAX, P, RW));
    CHECK_VM(!request(P, 0, UINT32_MAX, 3 * P, RW));
    CHECK_VM(!request(P, 0, UINT32_MAX, P, 0x03));
    uint32_t low = request(P, 0, UINT32_MAX, P, RO);
    CHECK_VM(low == START_VA && protection(low) == RO && host_page(low) == RO);
    uint32_t last = request(P, at + 2 * P, UINT32_MAX, P, RW);
    CHECK_VM(last == fixed + 2 * P);
    release(fixed + P);
    CHECK_VM(xbox_ContiguousBlockSerial(fixed) == serial);
    CHECK_VM(protect(fixed + 2 * P - 1, 2, RO) && host_page(last) == RW);
    CHECK_VM(protect(fixed, UINT32_MAX, RO) && protection(fixed) == RW);
    CHECK_VM(!protect(fixed + 1, 1, RO));
    CHECK_VM(host_page(fixed) == RO && host_page(fixed + P) == RW);
    CHECK_VM(!protect(fixed + P, P, PAGE_NOACCESS));
    CHECK_VM(host_page(fixed + P) == PAGE_NOACCESS && protection(fixed + P) == PAGE_NOACCESS);
    release(fixed);
    CHECK_VM(!xbox_ContiguousBlockSerial(fixed) && !xbox_ContiguousBlockSize(fixed));
    CHECK_VM(!xbox_ContiguousFree(fixed) && !xbox_ContiguousProtect(fixed, P, RW));
    usage_is(2 * P, 2);
    CHECK_VM(request(2 * P, at, at + 2 * P - 1, P, RW) == fixed);
    CHECK_VM(xbox_ContiguousBlockSerial(fixed) && xbox_ContiguousBlockSerial(fixed) != serial);
    CHECK_VM(host_page(fixed) == RW && host_page(fixed + P) == RW);
    CHECK_VM(!window[at] && !window[at + P]);
    release(last);
    release(fixed);
    release(low);
    CHECK_VM(xbox_ContiguousAlloc(P, P) == START_VA && host_page(START_VA) == RW);
    release(START_VA);
    uint32_t pool = xbox_PoolAlloc(64, XBOX_HEAP_POOL);
    release(pool);
    CHECK_VM(pool && xbox_HeapBlockSize(pool) == 64);
    xbox_HeapFree(pool, XBOX_HEAP_POOL);
    usage_is(0, 0);
}

enum { N_WORKERS = 4, N_LIVE = 32 };
static struct {
    HANDLE ready;
    uint32_t addresses[N_LIVE];
} workers[N_WORKERS];
static HANDLE finish;

static DWORD WINAPI allocate_worker(LPVOID arg)
{
    unsigned n = (unsigned)(uintptr_t)arg;
    for (int i = 0; i < N_LIVE; i++) {
        uint32_t va = xbox_ContiguousAlloc(P, P);
        CHECK_VM(va && xbox_ContiguousBlockSerial(va));
        workers[n].addresses[i] = va;
        window[va - START_VA] = (uint8_t)(n + 1);
        /* The renderer can read the serial while another worker changes
         * the table. These lookups also run under the thread sanitizer. */
        (void)xbox_ContiguousBlockSerial(START_VA + i * P);
        CHECK_VM(xbox_ContiguousAllocatedBytes() >= va - START_VA + P);
    }
    CHECK_VM(SetEvent(workers[n].ready));
    CHECK_VM(WaitForSingleObject(finish, 15000) == WAIT_OBJECT_0);
    for (int i = N_LIVE - 1; i >= 0; i--) {
        uint32_t va = workers[n].addresses[i];
        CHECK_VM(window[va - START_VA] == n + 1);
        CHECK_VM(xbox_ContiguousFree(va) == P);
        (void)xbox_ContiguousBlockSerial(START_VA + i * P);
    }
    return 0;
}

static void concurrent(void)
{
    HANDLE threads[N_WORKERS];
    finish = CreateEventA(NULL, TRUE, FALSE, NULL);
    CHECK_VM(finish);
    for (unsigned i = 0; i < N_WORKERS; i++) {
        workers[i].ready = CreateEventA(NULL, FALSE, FALSE, NULL);
        CHECK_VM(workers[i].ready);
        threads[i] = CreateThread(NULL, 0, allocate_worker, (void *)(uintptr_t)i, 0, NULL);
        CHECK_VM(threads[i]);
    }
    for (int i = 0; i < N_WORKERS; i++)
        CHECK_VM(WaitForSingleObject(workers[i].ready, 15000) == WAIT_OBJECT_0);
    usage_is(N_WORKERS * N_LIVE * P, N_WORKERS * N_LIVE);
    for (int i = 0; i < N_WORKERS * N_LIVE; i++) {
        uint32_t va = START_VA + i * P;
        CHECK_VM(xbox_ContiguousBlockSerial(va) && xbox_ContiguousBlockSize(va) == P);
    }
    CHECK_VM(SetEvent(finish));
    for (int i = 0; i < N_WORKERS; i++) {
        CHECK_VM(WaitForSingleObject(threads[i], 15000) == WAIT_OBJECT_0);
        CloseHandle(threads[i]);
        CloseHandle(workers[i].ready);
    }
    CloseHandle(finish);
    usage_is(0, 0);
}

static void gpu_tail(void)
{
    ARG(0) = 0x5000; ARG(1) = BASE;
    BRIDGE_MEM32(BASE) = UINT32_MAX;
    bridge_MmClaimGpuInstanceMemory();
    CHECK_VM(g_eax == START_VA + XBOX_CONTIG_SIZE - 0x5000 && !BRIDGE_MEM32(BASE));
    CHECK_VM(xbox_ClaimGpuInstance(UINT32_MAX) == START_VA + GPU_OFFSET);
    CHECK_VM(!request(P, GPU_OFFSET, UINT32_MAX, P, RW));
    uint32_t last = request(P, GPU_OFFSET - P, GPU_OFFSET - 1, P, RO);
    CHECK_VM(last == START_VA + GPU_OFFSET - P);
    CHECK_VM(!xbox_ClaimGpuInstance(XBOX_GPU_INSTANCE_DEFAULT + 1));
    CHECK_VM(!xbox_ClaimGpuInstance(XBOX_CONTIG_SIZE + 1));
    release(last);
    CHECK_VM(xbox_ClaimGpuInstance(XBOX_GPU_INSTANCE_DEFAULT + P) == last);
    CHECK_VM(host_page(last) == RW && !request(P, GPU_OFFSET - P, UINT32_MAX, P, RW));
    CHECK_VM(xbox_ContiguousAllocatedBytes() == GPU_OFFSET);
    usage_is(0, 0);
}

int main(void)
{
    void *ram = VirtualAlloc(NULL, g_xbox_map_size, MEM_RESERVE | MEM_COMMIT, RW);
    CHECK_VM(ram);
    g_xbox_mem_offset = (ptrdiff_t)(uintptr_t)ram;
    g_esp = 0x3000;
    xbox_HeapInit();
    CHECK_VM(!xbox_ContiguousAlloc(P, P));
    window = VirtualAlloc(NULL, XBOX_CONTIG_SIZE, MEM_RESERVE | MEM_COMMIT, RW);
    CHECK_VM(window);
    startup();
    limits_and_reuse();
    concurrent();
    gpu_tail();
#ifdef _WIN32
    VirtualFree(window, 0, MEM_RELEASE);
    VirtualFree(ram, 0, MEM_RELEASE);
#else
    VirtualFree(window, XBOX_CONTIG_SIZE, MEM_RELEASE);
    VirtualFree(ram, g_xbox_map_size, MEM_RELEASE);
#endif
    printf("contiguous_memory: all cases pass\n");
    return 0;
}
