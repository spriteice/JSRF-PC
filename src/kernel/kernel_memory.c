/*
 * kernel_memory.c - Xbox Memory Management
 *
 * Implements Mm* and NtAllocateVirtualMemory/NtFreeVirtualMemory/NtQueryVirtualMemory
 * using Win32 VirtualAlloc/VirtualFree/VirtualQuery.
 *
 * Xbox contiguous memory (MmAllocateContiguousMemory) is used for GPU-accessible
 * buffers. The GPU's own resources are the renderer's (nv2a_gl); these
 * allocations just need to return valid CPU-accessible memory.
 *
 * The exports' bridges are here too, each beside the function it calls:
 * kernel_bridge.c routes the game's kernel calls to them, and
 * kernel_bridge.h declares them under this file.
 */

#include "kernel.h"
#include <string.h>
#if defined(_WIN32)
/* _aligned_malloc/_aligned_free; POSIX gets them from win32_compat.h */
#include <malloc.h>
#include "xbox_memory_layout.h"   /* the guest view, for MEM_DECOMMIT */
#endif
#include "platform/switches.h"
#include <stdio.h>
#include "platform/recomp_log.h"
#include "guest_callers.h"
#include "kernel_bridge.h"

/* ============================================================================
 * Helper: Xbox protect flags → Win32 protect flags
 * ============================================================================ */

static DWORD xbox_protect_to_win32(ULONG xbox_protect)
{
    /* Xbox uses the same PAGE_* constants as Windows NT */
    switch (xbox_protect & 0xFF) {
        case 0x01: return PAGE_NOACCESS;
        case 0x02: return PAGE_READONLY;
        case 0x04: return PAGE_READWRITE;
        case 0x08: return PAGE_WRITECOPY;
        case 0x10: return PAGE_EXECUTE;
        case 0x20: return PAGE_EXECUTE_READ;
        case 0x40: return PAGE_EXECUTE_READWRITE;
        default:   return PAGE_READWRITE;
    }
}

/* ============================================================================
 * Memory Query & Protection
 * ============================================================================ */

NTSTATUS __stdcall xbox_MmQueryStatistics(PXBOX_MM_STATISTICS MemoryStatistics)
{
    MEMORYSTATUSEX ms;
    ms.dwLength = sizeof(ms);

    if (!MemoryStatistics)
        return STATUS_INVALID_PARAMETER;

    if (!GlobalMemoryStatusEx(&ms))
        return STATUS_UNSUCCESSFUL;

    memset(MemoryStatistics, 0, sizeof(XBOX_MM_STATISTICS));
    MemoryStatistics->Length = sizeof(XBOX_MM_STATISTICS);

    /* Xbox has 64MB RAM. Report plausible values. */
    ULONG page_size = 4096;
    MemoryStatistics->TotalPhysicalPages = 64 * 1024 * 1024 / page_size; /* 16384 pages */
    MemoryStatistics->AvailablePages = (ULONG)(ms.ullAvailPhys / page_size);
    if (MemoryStatistics->AvailablePages > MemoryStatistics->TotalPhysicalPages)
        MemoryStatistics->AvailablePages = MemoryStatistics->TotalPhysicalPages / 2;

    return STATUS_SUCCESS;
}

VOID __stdcall xbox_MmUnmapIoSpace(PVOID BaseAddress, ULONG NumberOfBytes)
{
    XBOX_TRACE(XBOX_LOG_MEM, "MmUnmapIoSpace(%p, %u)", BaseAddress, NumberOfBytes);
    if (BaseAddress)
        VirtualFree(BaseAddress, 0, MEM_RELEASE);
}

ULONG_PTR __stdcall xbox_MmGetPhysicalAddress(PVOID BaseAddress)
{
    /* No physical address translation on Windows - return the VA as a placeholder */
    return (ULONG_PTR)BaseAddress;
}

ULONG __stdcall xbox_MmQueryAddressProtect(PVOID VirtualAddress)
{
    MEMORY_BASIC_INFORMATION mbi;
    if (VirtualQuery(VirtualAddress, &mbi, sizeof(mbi))) {
        /* Return the Xbox-equivalent protection */
        return mbi.Protect;
    }
    return PAGE_NOACCESS;
}

VOID __stdcall xbox_MmSetAddressProtect(PVOID BaseAddress, ULONG NumberOfBytes, ULONG NewProtect)
{
    DWORD old_protect;
    VirtualProtect(BaseAddress, NumberOfBytes, xbox_protect_to_win32(NewProtect), &old_protect);
    XBOX_TRACE(XBOX_LOG_MEM, "MmSetAddressProtect(%p, %u, 0x%X)", BaseAddress, NumberOfBytes, NewProtect);
}

ULONG __stdcall xbox_MmQueryAllocationSize(PVOID BaseAddress)
{
    MEMORY_BASIC_INFORMATION mbi;
    if (VirtualQuery(BaseAddress, &mbi, sizeof(mbi))) {
        return (ULONG)mbi.RegionSize;
    }
    return 0;
}

VOID __stdcall xbox_MmLockUnlockBufferPages(PVOID BaseAddress, ULONG NumberOfBytes, BOOLEAN UnlockPages)
{
    /* Page locking is not meaningful in user mode. No-op. */
    XBOX_TRACE(XBOX_LOG_MEM, "MmLockUnlockBufferPages(%p, %u, %d) - stub", BaseAddress, NumberOfBytes, UnlockPages);
}

VOID __stdcall xbox_MmLockUnlockPhysicalPage(ULONG_PTR PhysicalAddress, BOOLEAN UnlockPage)
{
    XBOX_TRACE(XBOX_LOG_MEM, "MmLockUnlockPhysicalPage(0x%08X, %d) - stub", (ULONG)PhysicalAddress, UnlockPage);
}

/* ============================================================================
 * Virtual Memory (Nt API)
 * ============================================================================ */

NTSTATUS __stdcall xbox_NtFreeVirtualMemory(
    PVOID* BaseAddress,
    PSIZE_T RegionSize,
    ULONG FreeType)
{
    if (!BaseAddress || !*BaseAddress)
        return STATUS_INVALID_PARAMETER;

    SIZE_T size = (FreeType & MEM_RELEASE) ? 0 : (RegionSize ? *RegionSize : 0);

#if defined(_WIN32)
    /* Guest RAM is one view of a section (xbox_memory_layout.c), and
     * VirtualFree decommits only what VirtualAlloc made: on a view it fails
     * with ERROR_INVALID_PARAMETER, every time -- 7,229 times in a 110 s run
     * of JSRF, each one a warning below. Do what the POSIX shim's VirtualFree
     * does instead: take access away from the whole pages inside the range.
     * Committing them again (NtAllocateVirtualMemory with MEM_COMMIT, or the
     * MEM_RELEASE of a heap block) already gives it back. */
    if ((FreeType & MEM_DECOMMIT) && !(FreeType & MEM_RELEASE)) {
        uintptr_t view = (uintptr_t)xbox_GetMemoryBase();
        uintptr_t a = (uintptr_t)*BaseAddress;
        if (view && a >= view && a + size <= view + xbox_GetMappedSize()) {
            uintptr_t lo = (a + 0xFFF) & ~(uintptr_t)0xFFF;
            uintptr_t hi = (a + size) & ~(uintptr_t)0xFFF;
            DWORD old;
            if (hi > lo && !VirtualProtect((void *)lo, hi - lo, PAGE_NOACCESS, &old)) {
                xbox_log(XBOX_LOG_WARN, XBOX_LOG_MEM,
                    "NtFreeVirtualMemory: decommit of %p (%u bytes) in the guest view failed: err=%u",
                    *BaseAddress, (ULONG)size, GetLastError());
                return STATUS_UNSUCCESSFUL;
            }
            XBOX_TRACE(XBOX_LOG_MEM, "NtFreeVirtualMemory(%p, 0x%X) in the guest view",
                *BaseAddress, FreeType);
            return STATUS_SUCCESS;
        }
    }
#endif

    if (!VirtualFree(*BaseAddress, size, FreeType)) {
        xbox_log(XBOX_LOG_WARN, XBOX_LOG_MEM,
            "NtFreeVirtualMemory failed: base=%p type=0x%X err=%u",
            *BaseAddress, FreeType, GetLastError());
        return STATUS_UNSUCCESSFUL;
    }

    XBOX_TRACE(XBOX_LOG_MEM, "NtFreeVirtualMemory(%p, 0x%X)", *BaseAddress, FreeType);

    if (FreeType & MEM_RELEASE)
        *BaseAddress = NULL;

    return STATUS_SUCCESS;
}

NTSTATUS __stdcall xbox_NtQueryVirtualMemory(
    PVOID BaseAddress,
    PVOID MemoryInformation,
    ULONG MemoryInformationLength,
    PULONG ReturnLength)
{
    MEMORY_BASIC_INFORMATION mbi;

    if (!VirtualQuery(BaseAddress, &mbi, sizeof(mbi)))
        return STATUS_INVALID_PARAMETER;

    /*
     * Xbox NtQueryVirtualMemory returns a MEMORY_BASIC_INFORMATION-like struct.
     * Copy what fits into the caller's buffer.
     */
    ULONG copy_size = (MemoryInformationLength < sizeof(mbi)) ? MemoryInformationLength : (ULONG)sizeof(mbi);
    memcpy(MemoryInformation, &mbi, copy_size);

    if (ReturnLength)
        *ReturnLength = copy_size;

    return STATUS_SUCCESS;
}

/* RECOMP_CONTIG_LOG=1: every contiguous allocation and free, with the guest
 * callers found on the stack (guest_callers.c) -- which title component owns
 * a block. */
static void contig_trace(const char *what, uint32_t va, uint32_t size)
{
    char buf[256]; int len = 0, n, k;
    uint32_t caller[5];
    if (!sw_given(SW_RECOMP_CONTIG_LOG)) return;
    len += snprintf(buf + len, sizeof buf - len, "[" RL_TAG_CONTIGLOG "] %s %08X %u |", what, va, size);
    n = xbox_guest_callers(g_esp, -1, 25, caller, NULL, 5);
    for (k = 0; k < n; k++)
        len += snprintf(buf + len, sizeof buf - len, " %08X", caller[k]);
    recomp_log_text(RL_INFO, CONTIGLOG, "%s\n", buf);
}

/* ── MmAllocateContiguousMemory (ordinal 165) ─────────────
 * PVOID MmAllocateContiguousMemory(ULONG NumberOfBytes)
 */
void bridge_MmAllocateContiguousMemory(void)
{
    uint32_t size = STACK_ARG(0);

    /* From the contiguous window, not the general heap: the caller is
     * entitled to assume (VA & 0x0FFFFFFF) | 0x80000000 == VA, because that
     * is how a driver converts between the address it holds and the one it
     * hands the hardware. See xbox_ContiguousAlloc. */
    uint32_t xbox_va = xbox_ContiguousAlloc(size, 4096);

    contig_trace("alloc", xbox_va, size);
    if (xbox_mmtrace_on()) xbox_mmtrace("MmAllocateContiguousMemory", size, 4096, xbox_va);
    if (KERNEL_LOG_ON_HALF()) {
        recomp_log_i(RL_INFO, KERNEL, " MmAllocateContiguousMemory: size=%u → Xbox VA 0x%08X\n",
                size, xbox_va);
    }

    g_eax = xbox_va;
}

/* ── MmAllocateSystemMemory (ordinal 167) ─────────────────
 * PVOID MmAllocateSystemMemory(ULONG NumberOfBytes, ULONG Protect)
 *
 * The kernel's own page allocator: whole pages, not the title's heap, and not
 * required to be physically contiguous. Titles use it for large buffers they
 * intend to keep -- Half-Life 2 takes one while loading a level, right after
 * it opens the .bsp.
 *
 * Unbridged this returned 0, and a NULL from an allocator is not a failure the
 * caller checks for here; it carried the pointer into graphics setup and hung
 * touching the NV2A aperture with it. Page-aligned out of the ordinary heap is
 * the right answer: the distinction the console draws between system memory
 * and the title heap is about which pool the pages come from, and there is one
 * pool here.
 *
 * Zeroed, because the console hands out zeroed pages and callers assume it.
 */
void bridge_MmAllocateSystemMemory(void)
{
    uint32_t size = STACK_ARG(0);
    uint32_t prot = STACK_ARG(1);
    uint32_t xbox_va;

    (void)prot;
    if (!size) {
        g_eax = 0;
        return;
    }
    xbox_va = xbox_HeapAlloc(size, 4096, XBOX_HEAP_SYSTEM);
    if (xbox_va)
        memset((void *)((uintptr_t)xbox_va + g_xbox_mem_offset), 0, size);
    else
        recomp_log_i(RL_ERROR, KERNEL, " MmAllocateSystemMemory: %u bytes REFUSED\n",
                size);
    g_eax = xbox_va;
}

/* ── MmAllocateContiguousMemoryEx (ordinal 166) ───────────
 * PVOID MmAllocateContiguousMemoryEx(SIZE_T size, ULONG_PTR low, ULONG_PTR high,
 *                                     ULONG alignment, ULONG protect)
 */
/* Contiguous memory is addressed through the physical-memory mirror: physical
 * page P is visible at 0x80000000 + P. Titles that pin buffers at fixed
 * physical addresses check the returned pointer against that, so the address
 * has to be honoured rather than satisfied from the general heap. */
#define XBOX_PHYSICAL_MIRROR_BASE 0x80000000u

void bridge_MmAllocateContiguousMemoryEx(void)
{
    uint32_t size = STACK_ARG(0);
    uint32_t low = STACK_ARG(1);
    uint32_t high = STACK_ARG(2);
    uint32_t align = STACK_ARG(3);
    uint32_t prot = STACK_ARG(4);
    uint32_t xbox_va;

    (void)prot;

    /*
     * A caller that constrains the range to exactly one allocation's worth is
     * demanding a specific physical address, not expressing a preference.
     * Halo does this for its two big pools and asserts on the result
     * (physical_memory_map.c:46) - XPhysicalAlloc passes lowest = the address
     * it wants and highest = lowest + size - 1, then requires
     * 0x80000000 | lowest back. Satisfying that from the heap fails the assert
     * and leaves its whole memory map wrong.
     */
    if (low && high >= low && (high - low + 1) <= size + 0x1000) {
        xbox_va = XBOX_PHYSICAL_MIRROR_BASE + low;

        /* The console hands out zeroed pages here, and titles rely on it:
         * pool headers and free-list roots are assumed clear, so whatever the
         * backing view happened to contain shows up later as structures that
         * are "allocated" but full of garbage. */
        memset((void *)((uintptr_t)xbox_va + g_xbox_mem_offset), 0, size);
        if (xbox_mmtrace_on())
            xbox_mmtrace("MmAllocateContiguousMemoryEx (a fixed address)", size, 0, xbox_va);

        if (KERNEL_LOG_ON_HALF()) {
            recomp_log_i(RL_INFO, KERNEL, " MmAllocateContiguousMemoryEx: size=%u "
                    "pinned phys 0x%08X -> Xbox VA 0x%08X (zeroed)\n",
                    size, low, xbox_va);
        }
        g_eax = xbox_va;
        return;
    }

    if (align < 4096) align = 4096;
    xbox_va = xbox_ContiguousAlloc(size, align);
    contig_trace("allocEx", xbox_va, size);
    if (xbox_mmtrace_on()) xbox_mmtrace("MmAllocateContiguousMemoryEx", size, align, xbox_va);

    if (KERNEL_LOG_ON_HALF()) {
        recomp_log_i(RL_INFO, KERNEL, " MmAllocateContiguousMemoryEx: size=%u align=%u → Xbox VA 0x%08X\n",
                size, align, xbox_va);
    }

    g_eax = xbox_va;
}

/* ── MmFreeContiguousMemory (ordinal 171) ─────────────────
 * VOID MmFreeContiguousMemory(PVOID BaseAddress)
 */
void bridge_MmFreeContiguousMemory(void)
{
    uint32_t addr = STACK_ARG(0);
    uint32_t size = xbox_ContiguousBlockSize(addr);
    contig_trace("free", addr, size);
    /* Contiguous blocks go back to the contiguous allocator. This used to call
     * the general heap's free, which does not know these addresses and
     * silently kept every one of them: JSRF's D3D frees its textures here on
     * every stage change, and after the tutorial the window was full. */
    if (!xbox_ContiguousFree(addr))
        xbox_HeapFree(addr, XBOX_HEAP_CONTIGUOUS);   /* its own [MMTRACE] line */
    else if (xbox_mmtrace_on())
        xbox_mmtrace("MmFreeContiguousMemory", size, 0, addr);
    g_eax = 0;
}

/* ── NtAllocateVirtualMemory (ordinal 184) ────────────────
 * NTSTATUS NtAllocateVirtualMemory(PVOID *BaseAddress, ULONG ZeroBits,
 *     PULONG AllocationSize, ULONG AllocationType, ULONG Protect)
 */
void bridge_NtAllocateVirtualMemory(void)
{
    uint32_t base_ptr = STACK_ARG(0);  /* PVOID* in Xbox VA */
    uint32_t zero_bits = STACK_ARG(1);
    uint32_t size_ptr = STACK_ARG(2);  /* PULONG in Xbox VA */
    uint32_t alloc_type = STACK_ARG(3);
    uint32_t protect = STACK_ARG(4);

    /* Read the requested size from Xbox memory */
    uint32_t size = size_ptr ? BRIDGE_MEM32(size_ptr) : 0;
    /* Read the base address hint (0 = let kernel choose) */
    uint32_t base_hint = base_ptr ? BRIDGE_MEM32(base_ptr) : 0;

    if (KERNEL_LOG_ON()) {
        recomp_log_i(RL_INFO, KERNEL, " NtAllocateVirtualMemory: base=0x%08X size=%u type=0x%X prot=0x%X\n",
                base_hint, size, alloc_type, protect);
    }

    if (size == 0) {
        g_eax = 0xC0000045u; /* STATUS_INVALID_PAGE_PROTECTION */
        return;
    }

    /*
     * Xbox NtAllocateVirtualMemory supports two modes:
     * - MEM_RESERVE (0x2000): Reserve virtual address space
     * - MEM_COMMIT  (0x1000): Commit pages within a reserved region
     * - MEM_RESERVE|MEM_COMMIT (0x3000): Both in one call
     *
     * Our Xbox heap (bump allocator) always commits memory immediately,
     * so MEM_COMMIT on an already-reserved region is a no-op.
     * Only allocate new memory when MEM_RESERVE is requested.
     */
    /* An address above physical RAM is not free memory -- it aliases.
     *
     * The runtime maps 64 MB and then mirrors it at 64 MB intervals,
     * because real Xbox RAM wraps on a 26-bit address bus. So a guest that
     * sub-allocates past the top of RAM does not get fresh pages, it gets
     * low memory that something else already owns, and the two quietly
     * share storage. Half-Life 2 put a CUtlRBTree element array at
     * 0x0CB80000, which aliases 0x00B80000; other regions it took land
     * inside the live heap (0x05B80000 -> 0x01B80000).
     *
     * Real hardware wraps *physical* addresses while translating virtual
     * ones, so this never happens there. Modelling every guest address as
     * physical is the gap, and that is a bigger change than a bridge fix.
     * Until then, say so: silent aliasing surfaces as corrupted data
     * structures far from here, which is the worst way to find it.
     */
    if (base_hint >= (g_xbox_map_size ? g_xbox_map_size : g_xbox_total_ram)) {
        static unsigned warned;
        if (warned++ < 8)
            recomp_log_i(RL_WARN, KERNEL,
                    " WARNING: allocation at 0x%08X is above "
                    "%u MB mapped; it aliases 0x%08X\n",
                    base_hint,
                    (unsigned)((g_xbox_map_size ? g_xbox_map_size
                                                : g_xbox_total_ram)
                               / (1024 * 1024)),
                    (uint32_t)(base_hint % (g_xbox_map_size
                                            ? g_xbox_map_size
                                            : g_xbox_total_ram)));
    }

    if (base_hint != 0 && (alloc_type & 0x2000) == 0) {
        /* MEM_COMMIT only, on an already-reserved region.
         * The memory is already committed by our bump allocator.
         * Don't change the base address - just return success. */
        if (KERNEL_LOG_ON()) {
            recomp_log_i(RL_INFO, KERNEL, " → MEM_COMMIT on existing region 0x%08X, no-op\n", base_hint);
        }
        /* Not quite a no-op: a range the title decommitted earlier
         * (NtFreeVirtualMemory MEM_DECOMMIT is mprotect PROT_NONE here) has
         * to become accessible again, or the heap's next segment growth
         * faults on the first byte it writes. Page-align and restore RW. */
        if (size) {
            uint32_t lo = base_hint & ~0xFFFu;
            uint32_t hi = (base_hint + size + 0xFFFu) & ~0xFFFu;
            DWORD old;
            VirtualProtect((void *)XBOX_TO_NATIVE(lo), hi - lo, PAGE_READWRITE, &old);
            /* the caller expects the rounded base/size back */
            if (base_ptr) BRIDGE_MEM32(base_ptr) = lo;
            if (size_ptr) BRIDGE_MEM32(size_ptr) = hi - lo;
        }
        g_eax = 0; /* STATUS_SUCCESS */
        return;
    }

    /* Allocate from Xbox heap (MEM_RESERVE or MEM_RESERVE|MEM_COMMIT).
     *
     * A pure MEM_RESERVE costs no RAM on real hardware -- it takes address
     * space out of a 4 GB range, not pages out of the 64 MB of memory -- so
     * titles reserve far more than the console physically has and commit a
     * fraction of it. Our heap is a bump allocator that commits everything it
     * hands out, so a large reserve asks for RAM that does not exist.
     *
     * Half-Life 2's XBE header sets PeHeapReserve to 128 MB, and its CRT
     * reserves exactly that during RtlCreateHeap. Failing it returned
     * STATUS_NO_MEMORY, RtlCreateHeap returned 0, and CRT init aborted before
     * main -- on a console with 64 MB, asking for 128 MB is normal, not an
     * error.
     *
     * So a reserve that does not fit is clamped to what the heap can actually
     * back, and the caller is told the real size through the IN/OUT RegionSize
     * parameter, which is where the API already reports the rounded figure.
     *
     * ponytail: the honest fix is a reserve that costs nothing and a commit
     * that backs pages on demand, which needs the allocator to separate the
     * two. This clamp is enough for a title that reserves generously and
     * commits little, and it fails loudly and later rather than silently and
     * at startup if one does not. */
    uint32_t xbox_va = xbox_HeapAlloc(size, 4096, XBOX_HEAP_VIRTUAL);
    if (!xbox_va && (alloc_type & 0x2000) && !(alloc_type & 0x1000)) {
        /* A pure reservation too big for the heap. Take it from the mapped
         * space above RAM, where it costs no heap and the pages are distinct.
         *
         * Clamping instead -- handing back a fraction of what was asked for --
         * is what broke Half-Life 2. It reserves 128 MB and then 200 MB, got
         * 32 MB and 12.5 MB, and then sub-allocated across the range it
         * believed it owned. That walks past the top of RAM, where the mirrors
         * alias low memory, so its containers quietly shared storage with the
         * live heap. Granting the full range is both more honest and less
         * damaging. Returns 0 unless the title asked for a mapping larger than
         * RAM, so nothing changes for titles that did not. */
        xbox_va = xbox_ReserveAlloc(size, 4096);
        if (xbox_va) {
            recomp_log_i(RL_INFO, KERNEL, " NtAllocateVirtualMemory: reserve of %u"
                            " granted at 0x%08X above RAM\n", size, xbox_va);
        }
    }
    if (!xbox_va && (alloc_type & 0x2000) && !(alloc_type & 0x1000)) {
        uint32_t want = size;
        while (want > 0x10000 && !xbox_va) {
            want /= 2;
            xbox_va = xbox_HeapAlloc(want, 4096, XBOX_HEAP_VIRTUAL);
        }
        if (xbox_va) {
            recomp_log_i(RL_INFO, KERNEL, " NtAllocateVirtualMemory: reserve of %u "
                            "clamped to %u (heap cannot back the full range)\n",
                    size, want);
            size = want;
        }
    }
    if (!xbox_va) {
        g_eax = 0xC0000017u; /* STATUS_NO_MEMORY */
        return;
    }

    /* Write back the allocated address and actual size */
    if (base_ptr) BRIDGE_MEM32(base_ptr) = xbox_va;
    if (size_ptr) BRIDGE_MEM32(size_ptr) = size;

    g_eax = 0; /* STATUS_SUCCESS */
}

/* ── NtFreeVirtualMemory (ordinal 199) ────────────────────
 * NTSTATUS NtFreeVirtualMemory(PVOID *BaseAddress, PULONG FreeSize,
 *     ULONG FreeType)
 */
/* -- NtQueryVirtualMemory (ordinal 217, 2 args = 8 bytes) --------------
 *
 * Xbox takes two arguments, not NT's four:
 *
 *     NTSTATUS NtQueryVirtualMemory(PVOID BaseAddress,
 *                                   PMEMORY_BASIC_INFORMATION Info);
 *
 * This has to be a guest-side answer. The existing xbox_NtQueryVirtualMemory
 * in kernel_memory.c calls the host VirtualQuery and memcpy's a host
 * MEMORY_BASIC_INFORMATION into guest memory, whose pointer fields are 64-bit
 * on an x64 build -- so every field after BaseAddress lands in the wrong place.
 *
 * It also has to exist at all. Without a bridge entry the thunk is left
 * unbridged, and a title's CRT heap creation calls this to probe its heap
 * region: RtlCreateHeap does
 *
 *     call NtQueryVirtualMemory ; test eax,eax ; jl fail
 *     cmp  mbi.BaseAddress, requested ; jne fail
 *     cmp  mbi.State, MEM_FREE        ; je  fail
 *
 * and returns 0 on any of those. On Half-Life 2 that null heap propagated
 * silently through the rest of CRT init.
 *
 * The guest is one flat committed mapping, so that is what we report: any
 * address inside it is MEM_COMMIT / PAGE_READWRITE / MEM_PRIVATE, and anything
 * outside is MEM_FREE rather than an error, which is the honest answer and the
 * one that lets a caller distinguish the two.
 */
void bridge_NtQueryVirtualMemory(void)
{
    uint32_t base_va = STACK_ARG(0);
    uint32_t info_va = STACK_ARG(1);
    uint32_t page_base = base_va & ~0xFFFu;

    if (!info_va) {
        g_eax = 0xC000000Du;               /* STATUS_INVALID_PARAMETER */
        return;
    }

    BRIDGE_FIELD32(info_va, XBOX_MEMORY_BASIC_INFORMATION, BaseAddress) = page_base;
    BRIDGE_FIELD32(info_va, XBOX_MEMORY_BASIC_INFORMATION, AllocationBase) = page_base;
    BRIDGE_FIELD32(info_va, XBOX_MEMORY_BASIC_INFORMATION, AllocationProtect) = 0x04; /* PAGE_READWRITE */
    BRIDGE_FIELD32(info_va, XBOX_MEMORY_BASIC_INFORMATION, Protect) = 0x04;
    BRIDGE_FIELD32(info_va, XBOX_MEMORY_BASIC_INFORMATION, Type) = 0x20000; /* MEM_PRIVATE */

    if (page_base >= g_xbox_code_lo && page_base < XBOX_TOTAL_RAM) {
        BRIDGE_FIELD32(info_va, XBOX_MEMORY_BASIC_INFORMATION, RegionSize) = XBOX_TOTAL_RAM - page_base;
        BRIDGE_FIELD32(info_va, XBOX_MEMORY_BASIC_INFORMATION, State) = 0x1000; /* MEM_COMMIT */
    } else {
        BRIDGE_FIELD32(info_va, XBOX_MEMORY_BASIC_INFORMATION, RegionSize) = 0x1000;
        BRIDGE_FIELD32(info_va, XBOX_MEMORY_BASIC_INFORMATION, State) = 0x10000; /* MEM_FREE */
        BRIDGE_FIELD32(info_va, XBOX_MEMORY_BASIC_INFORMATION, AllocationProtect) = 0;
        BRIDGE_FIELD32(info_va, XBOX_MEMORY_BASIC_INFORMATION, Type) = 0;
    }

    if (KERNEL_LOG_ON()) {
        recomp_log_i(RL_INFO, KERNEL, " NtQueryVirtualMemory: base=0x%08X -> "
                        "state=0x%X size=%u\n", base_va,
                        BRIDGE_FIELD32(info_va, XBOX_MEMORY_BASIC_INFORMATION, State),
                        BRIDGE_FIELD32(info_va, XBOX_MEMORY_BASIC_INFORMATION, RegionSize));
    }
    g_eax = 0;                                          /* STATUS_SUCCESS */
}

void bridge_NtFreeVirtualMemory(void)
{
    uint32_t base_ptr = STACK_ARG(0);
    uint32_t size_ptr = STACK_ARG(1);
    uint32_t free_type = STACK_ARG(2);
    /* The guest's PVOID* and PSIZE_T are 32-bit slots: widen them here
     * rather than handing the HLE a pointer it would read 8 bytes through.
     * Read as 64-bit, *RegionSize picked up the neighbouring dword and a
     * MEM_DECOMMIT of 0x80010007F000 bytes took the top of guest RAM
     * PROT_NONE -- JSRF's next heap growth then faulted inside RtlFreeHeap. */
    uint32_t base = base_ptr ? BRIDGE_MEM32(base_ptr) : 0;
    uint32_t size = size_ptr ? BRIDGE_MEM32(size_ptr) : 0;
    PVOID  nbase = base ? (PVOID)XBOX_TO_NATIVE(base) : NULL;
    SIZE_T nsize = size;

    if (!base) { g_eax = 0xC000000Du; return; }   /* STATUS_INVALID_PARAMETER */
    if (free_type & 0x8000u) {                       /* MEM_RELEASE */
        /* The region came from xbox_HeapAlloc (NtAllocateVirtualMemory
         * above), so give the block back to that allocator. Nothing did
         * before: the host VirtualFree cannot carve a sub-range out of the
         * one flat guest mapping, so every VirtualAlloc/VirtualFree pair a
         * title made leaked its block. JSRF's cache builder reads each disc
         * file into a fresh VirtualAlloc'd buffer and releases it after the
         * write -- 44 files in, the 48 MB heap was gone and the copy loop
         * spun forever on STATUS_NO_MEMORY. A decommitted block is PROT_NONE;
         * make it writable again before the allocator zero-fills it. */
        uint32_t blk = xbox_HeapBlockSize(base);
        if (blk) {
            DWORD old;
            VirtualProtect((void *)XBOX_TO_NATIVE(base), blk, PAGE_READWRITE, &old);
            xbox_HeapFree(base, XBOX_HEAP_VIRTUAL);
            if (base_ptr) BRIDGE_MEM32(base_ptr) = 0;
            if (size_ptr) BRIDGE_MEM32(size_ptr) = blk;
            g_eax = 0;
            return;
        }
        /* Heap space no live block holds: the title released it already.
         * The console fails the second call, and a title that ignores the
         * result carries on. The host must not see it: Windows cannot
         * release part of the guest view (error 487), and the POSIX shim's
         * VirtualFree says yes to anything. Neither this nor the console can
         * tell a pointer kept after its release from a block handed out
         * again since, so a title's own double releases are fixed in its
         * code (JSRF's in port/resource_load.c). The heap is still told: it
         * ignores the release, but with RECOMP_HEAP_GUARD on it says where
         * this one and the first came from. */
        if (xbox_HeapIsFreeSpace(base)) {
            if (KERNEL_LOG_ON())
                recomp_log_i(RL_INFO, KERNEL, " NtFreeVirtualMemory: MEM_RELEASE of 0x%08X,"
                                " %s\n", base, xbox_HeapDescribe(base));
            xbox_HeapFree(base, XBOX_HEAP_VIRTUAL);
            g_eax = 0xC00000A0u;   /* STATUS_MEMORY_NOT_ALLOCATED */
            return;
        }
    }
    g_eax = (uint32_t)xbox_NtFreeVirtualMemory(&nbase, &nsize, free_type);
    if (g_eax == 0 && base_ptr && (free_type & 0x8000u))   /* MEM_RELEASE */
        BRIDGE_MEM32(base_ptr) = 0;
}

/* -- NtProtectVirtualMemory (ordinal 204, 4 args = 16 bytes) -----------
 *
 *     NTSTATUS NtProtectVirtualMemory(PVOID *BaseAddress, PSIZE_T RegionSize,
 *                                     ULONG NewProtect, PULONG OldProtect);
 *
 * XAPI's VirtualProtect. JSRF calls it to make a buffer PAGE_READWRITE before
 * it fills the buffer and PAGE_READONLY after. Unbridged, the fallback
 * returned success and never wrote *OldProtect.
 *
 * The change is accepted and not applied. The guest is one flat committed
 * read-write mapping, which is what NtQueryVirtualMemory reports, so the old
 * protection is PAGE_READWRITE. Applying it would change nothing a correct
 * title does, and could fault the runtime's own writes into guest memory.
 * The kernel would also round *BaseAddress and *RegionSize to whole pages;
 * they are left as passed, and VirtualProtect discards them.
 */
void bridge_NtProtectVirtualMemory(void)
{
    uint32_t old_ptr = STACK_ARG(3);

    if (!bridge_out_ok(old_ptr, 4, "NtProtectVirtualMemory")) {
        g_eax = 0xC0000005u;                /* STATUS_ACCESS_VIOLATION */
        return;
    }
    BRIDGE_MEM32(old_ptr) = 0x04; /* PAGE_READWRITE */
    g_eax = 0;                              /* STATUS_SUCCESS */
}

/* ── FscGetCacheSize (35) / FscSetCacheSize (37) ───────────
 *
 * The Xbox filesystem cache, sized in 4 KB pages. A title that streams from a
 * pack file resizes it around the work: Half-Life 2's pack scanner
 * (sub_0041E650) reads the current size, sets 1 MB for the scan, and puts the
 * old value back when it is done.
 *
 * There is no cache here -- reads go to the host filesystem, which has its
 * own -- so the size is only ever a number the title stores and restores.
 * Keeping it is still worth doing: unbridged, the getter returned 0, and a
 * title that saves that and restores it later is restoring a cache size of
 * zero pages. 64 KB is the console's own default.
 */
#define XBOX_FSCACHE_DEFAULT_PAGES 16u      /* 64 KB in 4 KB pages */

static uint32_t g_fscache_pages = XBOX_FSCACHE_DEFAULT_PAGES;

void bridge_FscGetCacheSize(void)
{
    g_eax = g_fscache_pages;
}

void bridge_FscSetCacheSize(void)
{
    uint32_t pages = STACK_ARG(0);

    /* The kernel rejects a request it cannot satisfy and leaves the current
     * size alone; the caller checks for a negative status. Nothing here can
     * fail, so accept it and remember what was asked for. */
    g_fscache_pages = pages;
    g_eax = STATUS_SUCCESS;
}

/* ── ExAllocatePool / ExAllocatePoolWithTag (ordinals 15, 16) ─
 * Must allocate from Xbox heap so the returned pointer is an Xbox VA
 * that can be accessed via MEM32(). Native HeapAlloc returns 64-bit
 * pointers that get truncated and produce garbage Xbox VAs.
 */
void bridge_ExAllocatePool(void)
{
    uint32_t size = STACK_ARG(0);
    uint32_t xbox_va = xbox_HeapAlloc(size, 16, XBOX_HEAP_POOL);

    if (KERNEL_LOG_ON()) {
        recomp_log_i(RL_INFO, KERNEL, " ExAllocatePool: size=%u → Xbox VA 0x%08X\n",
                size, xbox_va);
    }

    g_eax = xbox_va;
}

void bridge_ExAllocatePoolWithTag(void)
{
    uint32_t size = STACK_ARG(0);
    uint32_t tag = STACK_ARG(1);
    uint32_t xbox_va = xbox_HeapAlloc(size, 16, XBOX_HEAP_POOL);

    if (KERNEL_LOG_ON()) {
        recomp_log_i(RL_INFO, KERNEL, " ExAllocatePoolWithTag: size=%u tag='%c%c%c%c' → Xbox VA 0x%08X\n",
                size,
                (char)(tag & 0xFF), (char)((tag >> 8) & 0xFF),
                (char)((tag >> 16) & 0xFF), (char)((tag >> 24) & 0xFF),
                xbox_va);
    }

    g_eax = xbox_va;
}

/* ── MmQueryStatistics (ordinal 181) ─────────────────────── */
void bridge_MmQueryStatistics(void)
{
    uint32_t stats_ptr = STACK_ARG(0);
    g_eax = (uint32_t)xbox_MmQueryStatistics(XBOX_TO_NATIVE(stats_ptr));
}

/* ── MmQueryAddressProtect (ordinal 179) ─────────────────── */
/*
 * Takes an Xbox VA, so the native pointer has to be formed before the query --
 * an unbridged 0 return reads as PAGE_NOACCESS. Halo walks all 22 MB of its
 * physical memory map asserting every page is PAGE_READWRITE
 * (physical_memory_map.c:77), so a zero here stops startup on the first page.
 */
void bridge_MmQueryAddressProtect(void)
{
    uint32_t address = STACK_ARG(0);

    g_eax = address ? (uint32_t)xbox_MmQueryAddressProtect(XBOX_TO_NATIVE(address))
                    : 0;
}

/* ── MmGetPhysicalAddress (ordinal 173) ──────────────────── */
void bridge_MmGetPhysicalAddress(void)
{
    uint32_t addr = STACK_ARG(0);
    /* Xbox uses identity mapping (physical == virtual) for the lower 64MB.
     * Just return the Xbox VA as-is. Don't call xbox_MmGetPhysicalAddress
     * which would return a native pointer. */
    g_eax = addr;
}

/* ── MmSetAddressProtect (ordinal 182) ───────────────────── */
void bridge_MmSetAddressProtect(void)
{
    uint32_t addr = STACK_ARG(0);
    uint32_t size = STACK_ARG(1);
    uint32_t prot = STACK_ARG(2);

    xbox_MmSetAddressProtect(XBOX_TO_NATIVE(addr), size, prot);
    g_eax = 0;
}

/* ── MmClaimGpuInstanceMemory (ordinal 168) ───────────────
 * PVOID MmClaimGpuInstanceMemory(SIZE_T NumberOfBytes, SIZE_T *Padding)
 *
 * Reserves the GPU instance memory the NV2A keeps its object context in. On
 * hardware it sits at the very top of physical RAM, so the returned address is
 * the end of the contiguous window minus the request. D3D8 stores this and
 * indexes off it, so returning 0 (the unbridged default) had it building
 * pointers from a null base.
 *
 * MAXULONG_PTR means "claim everything left"; the console answers with the
 * default instance size rather than the whole of RAM.
 */
void bridge_MmClaimGpuInstanceMemory(void)
{
    uint32_t bytes      = STACK_ARG(0);
    uint32_t padding_va = STACK_ARG(1);

    if (bytes == 0xFFFFFFFFu) {
        bytes = XBOX_GPU_INSTANCE_DEFAULT;
    }
    if (padding_va) {
        BRIDGE_MEM32(padding_va) = 0;
    }
    g_eax = XBOX_CONTIG_BASE + XBOX_CONTIG_SIZE - bytes;
}

/* ── ExQueryPoolBlockSize (ordinal 24) ────────────────────
 * ULONG ExQueryPoolBlockSize(PVOID PoolBlock)
 *
 * Returns the size of a pool memory block.
 * Since we use HeapAlloc, we can query the Windows heap.
 */
void bridge_ExQueryPoolBlockSize(void)
{
    /* Pool blocks come from xbox_HeapAlloc, so the block table has the real
     * answer. It used to return a literal 0 on the theory that this is only
     * ever used for stats -- which is a guess about the caller, and a title
     * that sizes a copy from it copies nothing. */
    g_eax = xbox_HeapBlockSize(STACK_ARG(0));
}

/* ── MmMapIoSpace (ordinal 177) ──────────────────────────
 * PVOID MmMapIoSpace(ULONG_PTR PhysicalAddress, ULONG NumberOfBytes, ULONG Protect)
 *
 * Maps physical I/O memory (GPU registers, etc.) into virtual address space.
 * Allocate from Xbox heap so the returned pointer is a valid Xbox VA.
 */
void bridge_MmMapIoSpace(void)
{
    uint32_t phys_addr = STACK_ARG(0);
    uint32_t num_bytes = STACK_ARG(1);
    uint32_t protect = STACK_ARG(2);
    uint32_t xbox_va = xbox_HeapAlloc(num_bytes, 4096, XBOX_HEAP_IO_SPACE);

    recomp_log_i(RL_INFO, KERNEL, " MmMapIoSpace: phys=0x%08X size=%u → Xbox VA 0x%08X\n",
            phys_addr, num_bytes, xbox_va);

    g_eax = xbox_va;
}

/* ── MmPersistContiguousMemory (ordinal 178) ─────────────
 * VOID MmPersistContiguousMemory(PVOID BaseAddress, ULONG NumberOfBytes, BOOLEAN Persist)
 *
 * Marks contiguous memory as persistent across reboots (for save data).
 * No-op for recompilation.
 */
void bridge_MmPersistContiguousMemory(void)
{
    /* No-op stub */
    g_eax = 0;
}

/* ── ExFreePool (ordinal 17, 1 arg)
 * Was resolving to a DATA address before the kernel_data_va_for_ordinal fix,
 * so the title was calling into kernel data. Even after that it was an
 * unbridged no-op, which leaks every pool block the title ever frees.
 *
 * Every pool block reaches the title as a guest VA from xbox_HeapAlloc, so
 * only the guest heap can release it, never the host's. xbox_HeapFree answers
 * through the block table and takes the raw 32-bit guest VA. */
void bridge_ExFreePool(void)
{
    xbox_HeapFree(STACK_ARG(0), XBOX_HEAP_POOL);
    g_eax = 0;
}

/* ── MmLockUnlockBufferPages (ordinal 175, 3 args) */
void bridge_MmLockUnlockBufferPages(void)
{
    xbox_MmLockUnlockBufferPages(XBOX_TO_NATIVE(STACK_ARG(0)),
                                 STACK_ARG(1), (BOOLEAN)STACK_ARG(2));
    g_eax = 0;
}

/* ── MmQueryAllocationSize (ordinal 180, 1 arg)
 *
 * Answered from the guest heap's block table, NOT from xbox_MmQueryAllocationSize.
 * That one calls VirtualQuery, which on a translated guest address reports the
 * size of the whole 64 MB guest mapping -- a confidently wrong answer where the
 * title expects the size of the block it allocated. This is the memory-model
 * check the parked-bridge list below asks for, done: the question is about
 * guest memory, so only the guest allocator can answer it.
 */
void bridge_MmQueryAllocationSize(void)
{
    /* XPhysicalAlloc/XPhysicalFree ask this about contiguous blocks to keep
     * D3D's running total (and XPhysicalAlloc zeroes that many bytes), so
     * the contiguous table answers first. */
    uint32_t a = STACK_ARG(0);
    uint32_t n = xbox_ContiguousBlockSize(a);
    g_eax = n ? n : xbox_HeapBlockSize(a);
}

/* ── MmUnmapIoSpace (ordinal 183, 2 args)
 *
 * Deliberately does NOT call xbox_MmUnmapIoSpace: that one VirtualFrees its
 * argument, but the mapping coming back out of bridge_MmMapIoSpace was carved
 * from the guest heap, so only the guest heap can release it. xbox_HeapFree
 * matches against the block table and takes the raw 32-bit guest VA. */
void bridge_MmUnmapIoSpace(void)
{
    xbox_HeapFree(STACK_ARG(0), XBOX_HEAP_IO_SPACE);
    g_eax = 0;
}

/* ── MmLockUnlockPhysicalPage (ordinal 176, 2 args)
 * Page locking is a no-op in user mode; the physical address is a value,
 * never dereferenced. */
void bridge_MmLockUnlockPhysicalPage(void)
{
    xbox_MmLockUnlockPhysicalPage(STACK_ARG(0), (BOOLEAN)STACK_ARG(1));
    g_eax = 0;
}

/* ── MmFreeSystemMemory (ordinal 172, 2 args)
 * Guest-heap twin of the allocator above; nothing on the host heap has ever
 * seen this address. */
void bridge_MmFreeSystemMemory(void)
{
    xbox_HeapFree(STACK_ARG(0), XBOX_HEAP_SYSTEM);
    g_eax = 0;
}

/* ── MmCreateKernelStack / MmDeleteKernelStack (169 / 170, 2 args)
 *
 * Same memory model as the pair above. The Xbox convention is that
 * MmCreateKernelStack returns the TOP of the stack and the delete call
 * receives (StackBase=top, StackLimit=base). Both halves of that come from the
 * guest heap here: create returns base+size, delete frees the base (arg 1). */
void bridge_MmCreateKernelStack(void)
{
    uint32_t size = STACK_ARG(0);
    uint32_t base_va = xbox_HeapAlloc(size, 16, XBOX_HEAP_KERNEL_STACK);

    g_eax = base_va ? base_va + size : 0;
}

void bridge_MmDeleteKernelStack(void)
{
    xbox_HeapFree(STACK_ARG(1), XBOX_HEAP_KERNEL_STACK);
    g_eax = 0;
}
