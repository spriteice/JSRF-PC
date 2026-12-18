/* Guest Nt virtual memory. The primary view is a shared mapping on both
 * hosts. Protect its pages in place. Never unmap part of it or use the
 * host's VirtualQuery as a guest allocation record. */
#include "kernel.h"
#include "kernel_bridge.h"
#include "xbox_heap_internal.h"
#include "platform/recomp_log.h"
#include <stdlib.h>
#include <string.h>

#define PAGE_MASK (VM_PAGE_BYTES - 1u)
#define VM_NOT_ALLOCATED 0xC00000A0u
#define VM_NOT_COMMITTED 0xC000002Du
#define VM_INVALID_PROTECT 0xC0000045u
#define VM_BAD_POINTER 0xC0000005u
#define VM_CONFLICT 0xC0000018u
#define VM_FREE 0x10000u
#define VM_PRIVATE 0x20000u

/* Round both ends before narrowing. No operation may follow a RAM mirror. */
static int page_range(uint32_t *base, uint32_t *size)
{
    uint64_t end = ((uint64_t)*base + *size + PAGE_MASK) & ~(uint64_t)PAGE_MASK;
    uint32_t start = *base & ~PAGE_MASK;
    if (!*size || (*base && start < XBOX_HEAP_BASE) || end > XBOX_HEAP_TOP ||
        end - start > XBOX_HEAP_TOP - XBOX_HEAP_BASE)
        return 0;
    *base = start;
    *size = (uint32_t)end - start;
    return 1;
}

/* Guest code runs through the recompiler. Never make the backing executable. */
static DWORD host_access(uint32_t p)
{
    switch (p & 0xFF) {
    case PAGE_NOACCESS: return PAGE_NOACCESS;
    case PAGE_READONLY:
    case PAGE_EXECUTE:
    case PAGE_EXECUTE_READ: return PAGE_READONLY;
    case PAGE_READWRITE:
    case PAGE_EXECUTE_READWRITE: return PAGE_READWRITE;
    default: return 0;
    }
}

static int access_pages(uint32_t base, uint32_t size, DWORD access)
{
    DWORD old;
    return VirtualProtect(XBOX_TO_NATIVE_NONNULL(base), size, access, &old);
}

static int contains(const XboxVirtualRegion *r, uint32_t base, uint32_t size)
{
    return r && base >= r->base && base + size <= r->base + r->size;
}

/* Repeated commits must preserve both the data and protection of live
 * pages. Only publish metadata once all previously reserved runs succeed. */
static uint32_t commit(XboxVirtualRegion *r, uint32_t base, uint32_t size, uint32_t p)
{
    uint32_t *pages = r->protection + (base - r->base) / VM_PAGE_BYTES;
    uint32_t count = size / VM_PAGE_BYTES;
    DWORD access = host_access(p);
    for (uint32_t i = 0; i < count; ) {
        if (pages[i]) { i++; continue; }
        uint32_t first = i;
        while (i < count && !pages[i]) i++;
        uint32_t a = base + first * VM_PAGE_BYTES, bytes = (i - first) * VM_PAGE_BYTES;
        if (!access_pages(a, bytes, PAGE_READWRITE)) goto undo;
        memset(XBOX_TO_NATIVE_NONNULL(a), 0, bytes);
        if (access != PAGE_READWRITE && !access_pages(a, bytes, access)) goto undo;
    }
    for (uint32_t i = 0; i < count; i++)
        if (!pages[i]) pages[i] = p;
    return STATUS_SUCCESS;
undo:
    for (uint32_t i = 0; i < count; i++)
        if (!pages[i]) access_pages(base + i * VM_PAGE_BYTES, VM_PAGE_BYTES, PAGE_NOACCESS);
    return STATUS_UNSUCCESSFUL;
}

static uint32_t allocate(uint32_t *base, uint32_t *size, uint32_t type, uint32_t p)
{
    if (!(type & (MEM_COMMIT | MEM_RESERVE)) || !page_range(base, size))
        return STATUS_INVALID_PARAMETER;
    if (!host_access(p)) return VM_INVALID_PROTECT;
    if (*base && !(type & MEM_RESERVE)) {
        XboxVirtualRegion *r = xbox_heap_region(*base);
        if (!contains(r, *base, *size)) return VM_CONFLICT;
        return commit(r, *base, *size, p);
    }

    XboxVirtualRegion *r = calloc(1, sizeof *r + (*size / VM_PAGE_BYTES) * sizeof(uint32_t));
    if (!r) return STATUS_NO_MEMORY;
    r->size = *size;
    r->initial = p;
    r->base = *base;
    uint32_t va = xbox_heap_reserve(r);
    if (!va) {
        free(r);
        return *base ? VM_CONFLICT : (uint32_t)STATUS_NO_MEMORY;
    }
    r->base = va;
    uint32_t status = STATUS_SUCCESS;
    if (type & MEM_COMMIT)
        status = commit(r, va, *size, p);
    else if (!access_pages(va, *size, PAGE_NOACCESS))
        status = STATUS_UNSUCCESSFUL;
    if (status) {
        access_pages(va, *size, PAGE_READWRITE);
        xbox_heap_release(r);
        return status;
    }
    *base = va;
    return STATUS_SUCCESS;
}

/* A zero protection entry denotes reserved space. PAGE_NOACCESS is a
 * distinct committed protection. Decommit can cover either state. */
static uint32_t change(uint32_t base, uint32_t size, uint32_t p, uint32_t *old)
{
    XboxVirtualRegion *r = xbox_heap_region(base);
    if (!contains(r, base, size)) return VM_NOT_ALLOCATED;
    uint32_t *pages = r->protection + (base - r->base) / VM_PAGE_BYTES;
    uint32_t count = size / VM_PAGE_BYTES;
    if (old) {
        if (!host_access(p)) return VM_INVALID_PROTECT;
        for (uint32_t i = 0; i < count; i++)
            if (!pages[i]) return VM_NOT_COMMITTED;
        *old = pages[0];
    }
    if (!access_pages(base, size, old ? host_access(p) : PAGE_NOACCESS))
        return STATUS_UNSUCCESSFUL;
    for (uint32_t i = 0; i < count; i++) pages[i] = p;
    return STATUS_SUCCESS;
}

static XBOX_MEMORY_BASIC_INFORMATION query(uint32_t address)
{
    uint32_t page = address & ~PAGE_MASK;
    XBOX_MEMORY_BASIC_INFORMATION info = {0};
    info.BaseAddress = page;
    info.RegionSize = VM_PAGE_BYTES;
    info.State = VM_FREE;
    if (page < g_xbox_code_lo || page >= XBOX_HEAP_TOP) return info;

    if (page < XBOX_HEAP_BASE) {
        info.RegionSize = XBOX_HEAP_BASE - page;
    } else {
        XboxVirtualRegion *r = xbox_heap_region(page);
        if (r) {
            uint32_t i = (page - r->base) / VM_PAGE_BYTES;
            uint32_t p = r->protection[i];
            info.AllocationBase = r->base;
            info.AllocationProtect = r->initial;
            info.State = p ? MEM_COMMIT : MEM_RESERVE;
            info.Protect = p;
            info.Type = VM_PRIVATE;
            while (++i < r->size / VM_PAGE_BYTES && r->protection[i] == p)
                info.RegionSize += VM_PAGE_BYTES;
            return info;
        }
        int occupied;
        info.RegionSize = xbox_heap_page_run(page, &occupied);
        if (!occupied) return info;
    }
    info.AllocationBase = page;
    info.AllocationProtect = info.Protect = PAGE_READWRITE;
    info.State = MEM_COMMIT;
    info.Type = VM_PRIVATE;
    return info;
}

uint32_t xbox_vm_protection(uint32_t va)
{
    xbox_heap_lock();
    uint32_t p = query(va).Protect;
    xbox_heap_unlock();
    return p ? p : PAGE_NOACCESS;
}

uint32_t xbox_vm_protect(uint32_t base, uint32_t size, uint32_t p)
{
    uint32_t old;
    if (!page_range(&base, &size)) return STATUS_INVALID_PARAMETER;
    xbox_heap_lock();
    uint32_t status = change(base, size, p, &old);
    xbox_heap_unlock();
    return status;
}

/* The guest's pointers and sizes are 32-bit slots, even on a 64-bit host.
 * Check output pages before reading slots or changing their protections. */
static int writable(uint32_t va, uint32_t bytes, const char *call)
{
    if (!bridge_out_ok(va, bytes, call)) return 0;
    for (uint32_t page = va & ~PAGE_MASK; page < va + bytes; page += VM_PAGE_BYTES) {
        if (page >= XBOX_HEAP_BASE && host_access(query(page).Protect) != PAGE_READWRITE)
            return 0;
    }
    return 1;
}

static int inside(uint32_t slot, uint32_t base, uint32_t size)
{
    return slot >= base && slot - base < size;
}

void bridge_NtAllocateVirtualMemory(void)
{
    uint32_t b = STACK_ARG(0), s = STACK_ARG(2), type = STACK_ARG(3), p = STACK_ARG(4);
    xbox_heap_lock();
    if (!writable(b, 4, "NtAllocateVirtualMemory") || !writable(s, 4, "NtAllocateVirtualMemory")) {
        g_eax = VM_BAD_POINTER;
        xbox_heap_unlock();
        return;
    }
    uint32_t base = BRIDGE_MEM32(b), size = BRIDGE_MEM32(s);
    int reserve = !base || (type & MEM_RESERVE);
    g_eax = allocate(&base, &size, type, p);
    if (!g_eax) {
        BRIDGE_MEM32(b) = base;
        BRIDGE_MEM32(s) = size;
    }
    xbox_heap_unlock();
    if (KERNEL_LOG_ON())
        recomp_log_i(RL_INFO, KERNEL, " NtAllocateVirtualMemory: base=0x%08X size=%u type=0x%X prot=0x%X status=0x%08X\n",
                     base, size, type, p, g_eax);
    if (reserve && xbox_mmtrace_on())
        xbox_mmtrace("NtAllocateVirtualMemory", size, VM_PAGE_BYTES, g_eax ? 0 : base);
}

void bridge_NtFreeVirtualMemory(void)
{
    uint32_t b = STACK_ARG(0), s = STACK_ARG(1), type = STACK_ARG(2);
    uint32_t base = 0, size = 0;
    xbox_heap_lock();
    if (!writable(b, 4, "NtFreeVirtualMemory") || !writable(s, 4, "NtFreeVirtualMemory")) {
        g_eax = VM_BAD_POINTER;
        goto done;
    }
    base = BRIDGE_MEM32(b);
    size = BRIDGE_MEM32(s);
    XboxVirtualRegion *r = xbox_heap_region(base);
    g_eax = STATUS_INVALID_PARAMETER;
    if (type == MEM_RELEASE) {
        if (!r || r->base != base) {
            xbox_heap_invalid_release(base);
            g_eax = VM_NOT_ALLOCATED;
            goto done;
        }
        if (size && size != r->size) goto done;
        size = r->size;
        if (inside(b, base, size) || inside(s, base, size)) goto done;
        /* Restore access before handing this range to the guard or pool. */
        if (!access_pages(base, size, PAGE_READWRITE)) {
            g_eax = STATUS_UNSUCCESSFUL;
            goto done;
        }
        xbox_heap_release(r);
        g_eax = STATUS_SUCCESS;
        BRIDGE_MEM32(b) = 0;
        BRIDGE_MEM32(s) = size;
    } else if (type == MEM_DECOMMIT) {
        if (!size && r && r->base == base) size = r->size;
        if (!page_range(&base, &size) || inside(b, base, size) || inside(s, base, size))
            goto done;
        g_eax = change(base, size, 0, NULL);
        if (!g_eax) {
            BRIDGE_MEM32(b) = base;
            BRIDGE_MEM32(s) = size;
        }
    }
done:
    xbox_heap_unlock();
    if (type == MEM_RELEASE && base && xbox_mmtrace_on())
        xbox_mmtrace("NtFreeVirtualMemory", g_eax ? 0 : size, 0, base);
}

void bridge_NtProtectVirtualMemory(void)
{
    uint32_t b = STACK_ARG(0), s = STACK_ARG(1), p = STACK_ARG(2), out = STACK_ARG(3);
    xbox_heap_lock();
    if (!writable(b, 4, "NtProtectVirtualMemory") || !writable(s, 4, "NtProtectVirtualMemory") ||
        !writable(out, 4, "NtProtectVirtualMemory")) {
        g_eax = VM_BAD_POINTER;
        goto done;
    }
    uint32_t base = BRIDGE_MEM32(b), size = BRIDGE_MEM32(s), old;
    g_eax = STATUS_INVALID_PARAMETER;
    if (!page_range(&base, &size) || inside(b, base, size) ||
        inside(s, base, size) || inside(out, base, size)) goto done;
    g_eax = change(base, size, p, &old);
    if (!g_eax) {
        BRIDGE_MEM32(b) = base;
        BRIDGE_MEM32(s) = size;
        BRIDGE_MEM32(out) = old;
    }
done:
    xbox_heap_unlock();
}

void bridge_NtQueryVirtualMemory(void)
{
    uint32_t address = STACK_ARG(0), out = STACK_ARG(1);
    xbox_heap_lock();
    if (writable(out, sizeof(XBOX_MEMORY_BASIC_INFORMATION), "NtQueryVirtualMemory")) {
        XBOX_MEMORY_BASIC_INFORMATION info = query(address);
        memcpy(XBOX_TO_NATIVE_NONNULL(out), &info, sizeof info);
        g_eax = STATUS_SUCCESS;
    } else {
        g_eax = VM_BAD_POINTER;
    }
    xbox_heap_unlock();
}
