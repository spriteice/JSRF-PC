/* Private interface between the virtual memory manager and its backing
 * allocator. Hold the heap lock across lookup, protection and writeback. */
#pragma once

#include <stdint.h>

#define VM_PAGE_BYTES 4096u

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

uint32_t xbox_pool_size(uint32_t va);
uint32_t xbox_vm_protection(uint32_t va);
uint32_t xbox_vm_protect(uint32_t base, uint32_t size, uint32_t protection);
