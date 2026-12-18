/* Single-mapping contiguous pages only. RAM has writable aliases. */
#pragma once
#include <stdint.h>

enum xbox_watch_event { XBOX_WATCH_WRITE, XBOX_WATCH_PROTECT, XBOX_WATCH_FREE };

/* Zero-initialize before first use. Keep this object and its context live
 * until unwatch succeeds. The callback can run in a fault handler on any
 * thread or under the allocator lock. Only update lock-free host state.
 * Do not log, allocate, access guest data or call back into the manager. */
typedef struct {
    void (*notify)(void *context, uint32_t page_va, enum xbox_watch_event event);
    void *context;
    uint32_t first, end;   /* private, one active registration per object */
} XboxMemWatch;

/* Watch before reading the data. One write notification per page, before
 * it becomes writable. Protection changes and frees retire affected pages.
 * Synchronize registration and teardown with the lifetime of the data. */
int xbox_mem_watch(uint32_t va, uint32_t bytes, XboxMemWatch *watch);
int xbox_mem_unwatch(XboxMemWatch *watch);

/* A system call writing guest memory cannot resume via our fault handler.
 * Pair a successful begin with end on every path, even on a short read. */
int xbox_mem_host_write_begin(uint32_t va, uint32_t bytes);
void xbox_mem_host_write_end(uint32_t va, uint32_t bytes);

/* Called only for a native write access violation. */
int xbox_mem_watch_fault(uintptr_t address);
