/* Run the production guest bridges over a synthetic primary mapping. */
#include "../common/memory_fixture.h"

static uint32_t allocate(uint32_t base, uint32_t size, uint32_t type)
{
    BRIDGE_MEM32(BASE) = base;
    BRIDGE_MEM32(SIZE_VA) = size;
    ARG(0) = BASE; ARG(1) = 0; ARG(2) = SIZE_VA; ARG(3) = type; ARG(4) = RW;
    bridge_NtAllocateVirtualMemory();
    if (g_eax) {
        CHECK_VM(BRIDGE_MEM32(BASE) == base && BRIDGE_MEM32(SIZE_VA) == size);
        return 0;
    }
    return BRIDGE_MEM32(BASE);
}

static uint32_t release(uint32_t base, uint32_t size, uint32_t type)
{
    BRIDGE_MEM32(BASE) = base;
    BRIDGE_MEM32(SIZE_VA) = size;
    ARG(0) = BASE; ARG(1) = SIZE_VA; ARG(2) = type;
    bridge_NtFreeVirtualMemory();
    if (g_eax) CHECK_VM(BRIDGE_MEM32(BASE) == base && BRIDGE_MEM32(SIZE_VA) == size);
    return g_eax;
}

static uint32_t protect(uint32_t base, uint32_t size, uint32_t p)
{
    BRIDGE_MEM32(BASE) = base;
    BRIDGE_MEM32(SIZE_VA) = size;
    BRIDGE_MEM32(OLD) = 0;
    ARG(0) = BASE; ARG(1) = SIZE_VA; ARG(2) = p; ARG(3) = OLD;
    bridge_NtProtectVirtualMemory();
    if (g_eax) CHECK_VM(!BRIDGE_MEM32(OLD));
    return BRIDGE_MEM32(OLD);
}

static void check_run(uint32_t address, uint32_t base, uint32_t size,
                      uint32_t state, uint32_t p)
{
    XBOX_MEMORY_BASIC_INFORMATION info;
    ARG(0) = address; ARG(1) = INFO;
    bridge_NtQueryVirtualMemory();
    CHECK_VM(!g_eax);
    memcpy(&info, XBOX_TO_NATIVE_NONNULL(INFO), sizeof info);
    CHECK_VM(info.BaseAddress == (address & ~(P - 1u)));
    CHECK_VM(info.AllocationBase == base && info.RegionSize == size);
    CHECK_VM(info.State == state && info.Protect == p);
    CHECK_VM(info.AllocationProtect == (base ? RW : 0));
    CHECK_VM(info.Type == (base ? 0x20000u : 0));
}

/* Eight bytes either side of a whole page. Neither sliver belongs to it. */
static void alignment(void)
{
    uint32_t left = xbox_HeapAlloc(P - 8, 4, XBOX_HEAP_POOL);
    uint32_t gap = xbox_HeapAlloc(P + 16, 4, XBOX_HEAP_POOL);
    uint32_t right = xbox_HeapAlloc(16, 4, XBOX_HEAP_POOL);
    CHECK_VM(gap == left + P - 8 && right == gap + P + 16);
    xbox_HeapFree(gap, XBOX_HEAP_POOL);
    uint32_t a = allocate(0, 380, MEM_COMMIT);
    CHECK_VM(a == left + P && BRIDGE_MEM32(SIZE_VA) == P && xbox_HeapBlockSize(a) == P);
    CHECK_VM(!release(a, 0, MEM_RELEASE));
    xbox_HeapFree(right, XBOX_HEAP_POOL);
    xbox_HeapFree(left, XBOX_HEAP_POOL);
}

static void page_states(void)
{
    uint32_t a = allocate(0, 4 * P - 1, MEM_RESERVE);
    CHECK_VM(a == XBOX_HEAP_BASE && BRIDGE_MEM32(SIZE_VA) == 4 * P);
    uint32_t b = allocate(0, 380, MEM_RESERVE | MEM_COMMIT);
    CHECK_VM(b == a + 4 * P && BRIDGE_MEM32(SIZE_VA) == P);
    check_run(a + 1, a, 4 * P, MEM_RESERVE, 0);
    CHECK_VM(host_page(a) == PAGE_NOACCESS);
    CHECK_VM(allocate(a + 2 * P - 1, 2, MEM_COMMIT) == a + P && BRIDGE_MEM32(SIZE_VA) == 2 * P);
    check_run(a, a, P, MEM_RESERVE, 0);
    check_run(a + P + 8, a, 2 * P, MEM_COMMIT, RW);
    CHECK_VM(!protect(a, 2 * P, RO) && host_page(a + P) == RW);
    BRIDGE_MEM32(a + P) = 55;
    BRIDGE_MEM32(a + 2 * P) = 66;
    BRIDGE_MEM32(BASE) = a + P;
    BRIDGE_MEM32(SIZE_VA) = P;
    ARG(0) = BASE; ARG(1) = SIZE_VA; ARG(2) = RO; ARG(3) = 0;
    bridge_NtProtectVirtualMemory();
    CHECK_VM(g_eax == 0xC0000005u && host_page(a + P) == RW);
    CHECK_VM(protect(a + P + 1, 1, RO) == RW && host_page(a + P) == RO);
    CHECK_VM(BRIDGE_MEM32(BASE) == a + P && BRIDGE_MEM32(SIZE_VA) == P);
    CHECK_VM(allocate(a, 4 * P, MEM_COMMIT) == a);
    CHECK_VM(host_page(a + P) == RO && BRIDGE_MEM32(a + P) == 55);
    check_run(a + P, a, P, MEM_COMMIT, RO);
    check_run(a + 2 * P, a, 2 * P, MEM_COMMIT, RW);
    ARG(0) = a + P;
    bridge_MmQueryAddressProtect();
    CHECK_VM(g_eax == RO);
    CHECK_VM(protect(a + P, P, RW) == RO);
    CHECK_VM(!release(a + P + 1, 1, MEM_DECOMMIT));
    CHECK_VM(BRIDGE_MEM32(BASE) == a + P && BRIDGE_MEM32(SIZE_VA) == P);
    CHECK_VM(host_page(a + P) == PAGE_NOACCESS);
    check_run(a + P, a, P, MEM_RESERVE, 0);
    CHECK_VM(allocate(a + P, 2 * P, MEM_COMMIT) == a + P);
    CHECK_VM(!BRIDGE_MEM32(a + P) && BRIDGE_MEM32(a + 2 * P) == 66);
    check_run(a, a, 4 * P, MEM_COMMIT, RW);
    CHECK_VM(!allocate(b - P, 2 * P, MEM_COMMIT));
    CHECK_VM(!allocate(a, P, MEM_RESERVE));
    CHECK_VM(!protect(b - 1, 2, RO) && host_page(b) == RW);
    CHECK_VM(release(a + 1, 0, MEM_RELEASE) == 0xC00000A0u);
    CHECK_VM(release(a + P, 0, MEM_RELEASE) == 0xC00000A0u);
    CHECK_VM(release(b - 1, 2, MEM_DECOMMIT) && host_page(b - 1) == RW);
    CHECK_VM(!release(a, 0, MEM_DECOMMIT));
    CHECK_VM(!release(a, 0, MEM_RELEASE));
    CHECK_VM(!BRIDGE_MEM32(BASE) && BRIDGE_MEM32(SIZE_VA) == 4 * P);
    CHECK_VM(release(a, 0, MEM_RELEASE) == 0xC00000A0u);
    check_run(a, 0, 4 * P, 0x10000, 0);
    CHECK_VM(!release(b, 0, MEM_RELEASE));
}

static void pool_and_bounds(void)
{
    uint32_t a = allocate(0, 380, MEM_RESERVE | MEM_COMMIT);
    CHECK_VM(a && !(a & (P - 1)));
    ARG(0) = 17;
    bridge_ExAllocatePool();
    uint32_t pool = g_eax;
    CHECK_VM(pool && !(pool & 15) && (pool < a || pool >= a + P));
    BRIDGE_MEM32(pool) = 99;
    ARG(0) = a;
    bridge_ExFreePool();
    bridge_ExQueryPoolBlockSize();
    CHECK_VM(!g_eax);
    CHECK_VM(release(pool, 0, MEM_RELEASE) == 0xC00000A0u);
    CHECK_VM(!allocate(pool, P, MEM_COMMIT));
    CHECK_VM(!protect(pool, 1, RO));
    CHECK_VM(!release(a, P, MEM_DECOMMIT));
    CHECK_VM(host_page(pool) == RW && BRIDGE_MEM32(pool) == 99);
    ARG(0) = pool;
    bridge_ExQueryPoolBlockSize();
    CHECK_VM(g_eax == 32);
    bridge_ExFreePool();
    CHECK_VM(!release(a, 0, MEM_RELEASE));

    uint32_t fixed = XBOX_HEAP_TOP - 2 * P;
    CHECK_VM(allocate(fixed + 1, P, MEM_RESERVE) == fixed && BRIDGE_MEM32(SIZE_VA) == 2 * P);
    CHECK_VM(allocate(fixed, P, MEM_COMMIT) == fixed);
    check_run(fixed + P, fixed, P, MEM_RESERVE, 0);
    CHECK_VM(!allocate(fixed, 3 * P, MEM_COMMIT));
    CHECK_VM(!allocate(0, 0, MEM_RESERVE));
    CHECK_VM(!allocate(XBOX_HEAP_BASE - 1, P, MEM_RESERVE));
    CHECK_VM(!allocate(XBOX_HEAP_TOP, P, MEM_RESERVE));
    CHECK_VM(!allocate(0xFFFFF000u, 2 * P, MEM_COMMIT));
    CHECK_VM(!allocate(0, UINT32_MAX, MEM_RESERVE));
    CHECK_VM(!allocate(0, XBOX_HEAP_TOP - XBOX_HEAP_BASE, MEM_RESERVE));
    CHECK_VM(!release(fixed, 0, MEM_RELEASE));
    CHECK_VM(allocate(fixed, P, MEM_RESERVE) == fixed);
    CHECK_VM(!release(fixed, 0, MEM_RELEASE));

    ARG(0) = 4097; ARG(1) = 0;
    bridge_ExAllocatePoolWithTag();
    pool = g_eax;
    CHECK_VM(pool && !(pool & (P - 1)) && !BRIDGE_MEM32(pool));
    ARG(0) = pool;
    bridge_ExQueryPoolBlockSize();
    CHECK_VM(g_eax == 2 * P);
    bridge_ExFreePool();
}

static void stats_are(unsigned reserved, unsigned committed, unsigned used,
                      unsigned pool, unsigned extra_stack)
{
    ARG(0) = INFO;
    bridge_MmQueryStatistics();
    XBOX_MM_STATISTICS s;
    memcpy(&s, XBOX_TO_NATIVE_NONNULL(INFO), sizeof s);
    CHECK_VM(!g_eax && s.Length == sizeof s);
    CHECK_VM(s.TotalPhysicalPages == 16384 && s.ImagePagesCommitted == 19);
    CHECK_VM(s.AvailablePages == (xbox_guest_ram() - XBOX_HEAP_BASE) / P - used);
    CHECK_VM(s.VirtualMemoryBytesReserved == reserved * P);
    CHECK_VM(s.VirtualMemoryBytesCommitted == committed * P);
    CHECK_VM(s.PoolPagesCommitted == pool && !s.CachePagesCommitted);
    CHECK_VM(s.StackPagesCommitted == XBOX_STACK_SIZE / P + extra_stack);
}

static void statistics(void)
{
    CHECK_VM(xbox_RuntimeInit(g_xbox_image_hi, 0));
    stats_are(0, 0, 0, 0, 0);
    uint32_t a = allocate(0, 3 * P, MEM_RESERVE);
    CHECK_VM(a && allocate(a + P, P, MEM_COMMIT) == a + P);
    CHECK_VM(protect(a + P, P, PAGE_NOACCESS) == RW);
    stats_are(3, 1, 1, 0, 0);
    ARG(0) = a + P;
    bridge_MmQueryStatistics();
    CHECK_VM(g_eax == (uint32_t)STATUS_INVALID_PARAMETER);
    uint32_t b = xbox_PoolAlloc(16, XBOX_HEAP_POOL);
    uint32_t c = xbox_PoolAlloc(32, XBOX_HEAP_DEVICE);
    CHECK_VM(b && c && b / P == c / P);
    uint32_t stack = xbox_AllocThreadStack();
    CHECK_VM(stack);
    stats_are(3, 1, 2, 1, xbox_ThreadStackSize() / P);
    xbox_FreeThreadStack(stack);
    xbox_HeapFree(b, XBOX_HEAP_POOL);
    CHECK_VM(!release(a + P, P, MEM_DECOMMIT));
    stats_are(3, 0, 1, 1, 0);
    xbox_HeapFree(c, XBOX_HEAP_DEVICE);
    CHECK_VM(!release(a, 0, MEM_RELEASE));
    uint32_t high = XBOX_HEAP_TOP - P;
    CHECK_VM(allocate(high, P, MEM_RESERVE | MEM_COMMIT) == high);
    stats_are(1, 1, 0, 0, 0);
    CHECK_VM(!release(high, 0, MEM_RELEASE));
    stats_are(0, 0, 0, 0, 0);
}

int main(void)
{
    void *ram = VirtualAlloc(NULL, g_xbox_map_size, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    CHECK_VM(ram);
    g_xbox_mem_offset = (ptrdiff_t)(uintptr_t)ram;
    g_esp = 0x3000;
    xbox_HeapInit();
    alignment();
    page_states();
    pool_and_bounds();
    statistics();
#ifdef _WIN32
    VirtualFree(ram, 0, MEM_RELEASE);
#else
    VirtualFree(ram, g_xbox_map_size, MEM_RELEASE);
#endif
    printf("virtual_memory: guard %s: all cases pass\n", xbox_HeapGuardOn() ? "on" : "off");
    return 0;
}
