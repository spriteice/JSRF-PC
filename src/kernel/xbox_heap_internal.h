/* Shared by the virtual and contiguous allocators. Hold the heap lock
 * across lookup, protection and changes to the allocation tables. */
#pragma once

#include <stdint.h>
#include "platform/xbox_winnt.h"

#define VM_PAGE_BYTES 4096u

/* Guest code runs through the recompiler. Never make the backing executable. */
static inline DWORD host_access(uint32_t p)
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

typedef struct {
    uint32_t base, size, initial;
    uint32_t protection[];   /* zero for reserved, PAGE_* for committed */
} XboxVirtualRegion;

void xbox_heap_lock(void);
void xbox_heap_unlock(void);
uint32_t xbox_heap_reserve(XboxVirtualRegion *region);
XboxVirtualRegion *xbox_heap_region(uint32_t va);
void xbox_heap_release(XboxVirtualRegion *region);
void xbox_heap_invalid_release(uint32_t va);
uint32_t xbox_heap_page_run(uint32_t page, int *occupied);
struct _XBOX_MM_STATISTICS;
void xbox_heap_statistics(struct _XBOX_MM_STATISTICS *stats);
uint32_t xbox_runtime_stack_bytes(void);

uint32_t xbox_pool_size(uint32_t va);
uint32_t xbox_vm_protection(uint32_t va);
int xbox_vm_writable(uint32_t va, uint32_t bytes, const char *call);
uint32_t xbox_vm_protect(uint32_t base, uint32_t size, uint32_t protection);
