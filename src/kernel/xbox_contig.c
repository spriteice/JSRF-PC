/* The allocator over the contiguous window at XBOX_CONTIG_BASE. */
#include "kernel.h"
#include "xbox_memory_layout.h"
#include "xbox_heap_internal.h"
#include "xbox_watch.h"
#ifndef _WIN32
#include <errno.h>
#include <sys/mman.h>
#include <unistd.h>
#endif
#include "platform/recomp_log.h"
#include <string.h>

/* Allocator over the contiguous window mapped at XBOX_CONTIG_BASE.
 *
 * MmAllocateContiguousMemory hands back physical memory, and on Xbox physical
 * page P is visible at 0x80000000 + P. Drivers rely on that being an exact
 * round trip: Xbox D3D writes its pushbuffer position to the NV2A as
 * `VA & 0x0FFFFFFF` and reads the GPU's position back as `GET | 0x80000000`,
 * then compares the two. That holds for any address in this window and for
 * nothing in the general heap, whose position depends on what the title
 * reserved first. An arbitrary heap VA can leave a push-buffer wait comparing
 * addresses in different windows forever.
 *
 * Grows up from the base; XBOX_GPU_INSTANCE_DEFAULT is carved off the top by
 * the GPU-instance bridge, so the two do not meet until the window is full.
 *
 * It used to be a bump pointer that never gave anything back, on the theory
 * that contiguous blocks are framebuffers and pushbuffers a title allocates
 * once. JSRF's D3D allocates every texture and vertex buffer here
 * (XPhysicalAlloc, sub_001A0E3E) and releases them on every stage change
 * (XPhysicalFree, sub_001A0E8B, nine MmFreeContiguousMemory call sites) --
 * and MmFreeContiguousMemory went to the general heap's free, which did not
 * know these addresses and dropped them. After the tutorial the stage reload
 * found the whole 64 MB spent: 373 allocations refused, every texture and
 * vertex buffer of the next scene missing, and the DJ K scene drew one quad a
 * frame on a black screen.
 *
 * Keep only live intervals, in physical offset order. Gaps include alignment
 * slack and coalesce automatically on removal. Search them by best fit before
 * extending the top. Even a pinned request goes through this table. */
#define PAGE_COUNT (XBOX_CONTIG_SIZE / VM_PAGE_BYTES)
#define PAGE_BITS (VM_PAGE_BYTES - 1u)

typedef struct { uint32_t offset, size; } Block;
typedef struct {
    uint32_t live, peak, allocs, frees, reused;
} Usage;

static Block blocks[PAGE_COUNT];
static uint32_t count, serial;
static Usage usage;
static uint32_t instance = XBOX_GPU_INSTANCE_DEFAULT;
static uint32_t protection[PAGE_COUNT];

/* Renderer lookups run without the allocator lock. Publish a serial only
 * once the contents and protection are ready. Zero denotes a free page. */
static uint32_t page_serial[PAGE_COUNT], high_water;

static uint32_t top(void)
{
    return count ? blocks[count - 1].offset + blocks[count - 1].size : 0;
}

static Block *find_block(uint32_t offset)
{
    uint32_t lo = 0, hi = count;
    while (lo < hi) {
        uint32_t mid = lo + (hi - lo) / 2;
        Block *b = &blocks[mid];
        if (offset < b->offset) hi = mid;
        else if (offset >= b->offset + b->size) lo = mid + 1;
        else return b;
    }
    return NULL;
}

/* Only the fault path runs outside the heap lock. Publish the owner
 * before arming. A fault takes exclusive responsibility for notification
 * and restoring access, without taking locks the writer might hold. */
enum { WATCH_OFF, WATCH_ARMING, WATCH_ARMED, WATCH_OPENING, WATCH_WRITTEN };
typedef struct {
    uint32_t state, host_writers;
    XboxMemWatch *owner;
} WatchPage;

static WatchPage watches[PAGE_COUNT];

static int watch_access(uint32_t first, uint32_t end, int writable)
{
    uint8_t *addr = (uint8_t *)xbox_GetContiguousMemory() + first * VM_PAGE_BYTES;
    size_t length = (end - first) * VM_PAGE_BYTES;
#ifdef _WIN32
    DWORD old;
    return VirtualProtect(addr, length, writable ? PAGE_READWRITE : PAGE_READONLY, &old);
#else
    /* The compatibility layer can log. Keep it out of a signal handler. */
    return mprotect(addr, length, writable ? PROT_READ | PROT_WRITE : PROT_READ) == 0;
#endif
}

static void notify_page(uint32_t i, enum xbox_watch_event event)
{
    XboxMemWatch *w = watches[i].owner;
    w->notify(w->context, XBOX_CONTIG_BASE + i * VM_PAGE_BYTES, event);
}

/* A second writer can have a pending fault even after the first writer
 * restored access. Resume both stores, with one notification. */
static int open_page(uint32_t i, int writing)
{
    WatchPage *p = &watches[i];
    for (;;) {
        uint32_t state = __atomic_load_n(&p->state, __ATOMIC_ACQUIRE);
        if (state == WATCH_OFF) return 0;
        if (state == WATCH_WRITTEN) return 1;
        if (state == WATCH_ARMED &&
            __atomic_compare_exchange_n(&p->state, &state, WATCH_OPENING, 0,
                                        __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE))
            break;
    }
    if (writing) notify_page(i, XBOX_WATCH_WRITE);
    int ok = watch_access(i, i + 1, 1);
    __atomic_store_n(&p->state, ok ? WATCH_WRITTEN : WATCH_ARMED, __ATOMIC_RELEASE);
    return ok;
}

int xbox_mem_watch_fault(uintptr_t address)
{
    uintptr_t base = (uintptr_t)xbox_GetContiguousMemory();
    if (!base || address - base >= XBOX_CONTIG_SIZE) return 0;
#ifdef _WIN32
    DWORD saved = GetLastError();
#else
    int saved = errno;
#endif
    int handled = open_page((uint32_t)(address - base) / VM_PAGE_BYTES, 1);
#ifdef _WIN32
    SetLastError(saved);
#else
    errno = saved;
#endif
    return handled;
}

int xbox_mem_watch(uint32_t va, uint32_t bytes, XboxMemWatch *w)
{
    uint32_t offset = va - XBOX_CONTIG_BASE;
    if (!w || !w->notify || !bytes || offset >= XBOX_CONTIG_SIZE) return 0;
#if !defined(_WIN32)
#if defined(__linux__) && defined(__x86_64__)
    if (sysconf(_SC_PAGESIZE) != VM_PAGE_BYTES) return 0;
#else
    return 0; /* no write-fault decoder on this host */
#endif
#endif
    int ok = 0;
    xbox_heap_lock();
    Block *b = find_block(offset);
    if (w->end || !b || bytes > b->size - (offset - b->offset)) goto done;
    uint32_t first = offset / VM_PAGE_BYTES, end = (offset + bytes + PAGE_BITS) / VM_PAGE_BYTES;
    for (uint32_t i = first; i < end; i++)
        if (watches[i].owner || watches[i].host_writers || host_access(protection[i]) != PAGE_READWRITE)
            goto done;
    for (uint32_t i = first; i < end; i++) {
        watches[i].owner = w;
        __atomic_store_n(&watches[i].state, WATCH_ARMING, __ATOMIC_RELEASE);
    }
    ok = watch_access(first, end, 0);
    if (ok) {
        w->first = first;
        w->end = end;
    }
    for (uint32_t i = first; i < end; i++) {
        if (!ok) watches[i].owner = NULL;
        __atomic_store_n(&watches[i].state, ok ? WATCH_ARMED : WATCH_OFF, __ATOMIC_RELEASE);
    }
done:
    xbox_heap_unlock();
    return ok;
}

/* Called under the heap lock. Wait for an in-flight notification before
 * detaching its owner. A later unwatch must leave a new occupant alone. */
static int retire_pages(uint32_t first, uint32_t end, XboxMemWatch *only,
                        enum xbox_watch_event event)
{
    for (uint32_t i = first; i < end; i++) {
        WatchPage *p = &watches[i];
        if (!p->owner || (only && p->owner != only)) continue;
        if (!open_page(i, 0)) return 0;
        if (!only) notify_page(i, event);
        __atomic_store_n(&p->state, WATCH_OFF, __ATOMIC_RELEASE);
        p->owner = NULL;
    }
    return 1;
}

int xbox_mem_unwatch(XboxMemWatch *w)
{
    if (!w) return 0;
    xbox_heap_lock();
    int ok = retire_pages(w->first, w->end, w, XBOX_WATCH_WRITE);
    if (ok) w->first = w->end = 0;
    xbox_heap_unlock();
    return ok;
}

/* Pin the intersecting pages against rearming during the system call.
 * Reads into ordinary RAM do not need the heap lock. */
static int host_write(uint32_t va, uint32_t bytes, int begin)
{
    uint64_t limit = (uint64_t)va + bytes;
    if (!bytes || limit <= XBOX_CONTIG_BASE || va >= XBOX_CONTIG_BASE + XBOX_CONTIG_SIZE)
        return 1;
    uint32_t first = va <= XBOX_CONTIG_BASE ? 0 : (va - XBOX_CONTIG_BASE) / VM_PAGE_BYTES;
    uint32_t end = limit >= XBOX_CONTIG_BASE + XBOX_CONTIG_SIZE ? PAGE_COUNT
                 : (uint32_t)(limit - XBOX_CONTIG_BASE + PAGE_BITS) / VM_PAGE_BYTES;
    int ok = 1;
    xbox_heap_lock();
    if (begin) {
        for (uint32_t i = first; i < end; i++) {
            if (watches[i].owner && !open_page(i, 1)) {
                ok = 0;
                break;
            }
        }
    }
    if (ok) {
        for (uint32_t i = first; i < end; i++) {
            if (begin) watches[i].host_writers++;
            else watches[i].host_writers--;
        }
    }
    xbox_heap_unlock();
    return ok;
}

int xbox_mem_host_write_begin(uint32_t va, uint32_t bytes) { return host_write(va, bytes, 1); }
void xbox_mem_host_write_end(uint32_t va, uint32_t bytes) { host_write(va, bytes, 0); }

/* Snapshot while locked. Logging can take locks of its own. */
static void finish(const char *what, uint32_t offset, uint32_t size)
{
    Usage u = usage;
    uint32_t high = xbox_ContiguousAllocatedBytes(), n = u.allocs + u.frees;
    xbox_heap_unlock();
    if (n <= 24 || n % 512 == 0)
        recomp_log_i(RL_INFO, CONTIG, " %s 0x%08X %u bytes -- live %u KB, high-water %u KB,"
                     " %u allocs (%u reused) %u frees, %u blocks\n",
                     what, XBOX_CONTIG_BASE + offset, size, u.live / 1024, high / 1024,
                     u.allocs, u.reused, u.frees, u.allocs - u.frees);
}

/* Restrict each candidate to the caller's inclusive physical bounds. The
 * exclusive end is first clipped to the window, so UINT32_MAX is safe. */
static int place(uint32_t size, uint32_t low, uint32_t high, uint32_t alignment,
                 uint32_t *offset)
{
    uint32_t limit = XBOX_CONTIG_SIZE - instance;
    if (high < limit) limit = high + 1;
    if (low >= limit || size > limit - low) return -1;
    int best = -1;
    uint32_t smallest = UINT32_MAX, previous = 0;
    for (uint32_t i = 0; i <= count && previous < limit; i++) {
        if (i == count && best >= 0) break;  /* prefer an existing gap */
        uint32_t end = i < count && blocks[i].offset < limit ? blocks[i].offset : limit;
        uint32_t start = previous < low ? low : previous;
        start = (start + alignment - 1) & ~(alignment - 1);
        if (start < end && size <= end - start && end - previous < smallest) {
            best = (int)i;
            smallest = end - previous;
            *offset = start;
            if (smallest == size) break;
        }
        if (i == count || end == limit) break;
        previous = blocks[i].offset + blocks[i].size;
    }
    return best;
}

static int set_access(uint32_t offset, uint32_t size, DWORD access)
{
    DWORD old;
    uint8_t *window = xbox_GetContiguousMemory();
    return window && VirtualProtect(window + offset, size, access, &old);
}

uint32_t xbox_ContiguousAllocEx(uint32_t size, uint32_t low, uint32_t high,
                                uint32_t alignment, uint32_t prot)
{
    uint8_t *window = xbox_GetContiguousMemory();
    DWORD access = host_access(prot);
    if (!window || !size || size > XBOX_CONTIG_SIZE || !access) return 0;
    if (alignment < VM_PAGE_BYTES) alignment = VM_PAGE_BYTES;
    if (alignment & (alignment - 1)) return 0;
    size = (size + PAGE_BITS) & ~PAGE_BITS;

    xbox_heap_lock();
    uint32_t offset = 0;
    int idx = place(size, low, high, alignment, &offset);
    if (idx < 0 || count == PAGE_COUNT) {
        uint32_t used = top();
        Usage u = usage;
        xbox_heap_unlock();
        recomp_log_i(RL_INFO, CONTIG, " no fit for %u bytes at 0x%08X..0x%08X aligned to %u"
                     " (%u used, %u KB live, %u allocs %u frees)\n",
                     size, low, high, alignment, used, u.live / 1024, u.allocs, u.frees);
        return 0;
    }

    /* A freed range may include read-only or inaccessible pages, even
     * when it was at the top. Restore access before the first host write. */
    uint32_t high_before = xbox_ContiguousAllocatedBytes();
    if (offset < high_before && !set_access(offset, size, PAGE_READWRITE)) {
        xbox_heap_unlock();
        return 0;
    }
    memset(window + offset, 0, size);
    if (access != PAGE_READWRITE && !set_access(offset, size, access)) {
        xbox_heap_unlock();
        return 0;
    }

    int reused = (uint32_t)idx < count;
    memmove(&blocks[idx + 1], &blocks[idx], (count - idx) * sizeof blocks[0]);
    blocks[idx] = (Block){offset, size};
    count++;
    usage.live += size;
    if (usage.live > usage.peak) usage.peak = usage.live;
    usage.allocs++;
    if (reused) usage.reused++;
    if (++serial == 0) serial++;
    if (offset + size > high_before)
        __atomic_store_n(&high_water, offset + size, __ATOMIC_RELEASE);
    for (uint32_t i = offset / VM_PAGE_BYTES; i < (offset + size) / VM_PAGE_BYTES; i++) {
        protection[i] = prot;
        __atomic_store_n(&page_serial[i], serial, __ATOMIC_RELEASE);
    }
    finish(reused ? "alloc (reused)" : "alloc", offset, size);
    return XBOX_CONTIG_BASE + offset;
}

uint32_t xbox_ContiguousAlloc(uint32_t size, uint32_t alignment)
{
    return xbox_ContiguousAllocEx(size, 0, UINT32_MAX, alignment, PAGE_READWRITE);
}

uint32_t xbox_ContiguousFree(uint32_t va)
{
    uint32_t offset = va - XBOX_CONTIG_BASE;
    xbox_heap_lock();
    Block *b = find_block(offset);
    if (!b || b->offset != offset) {
        static unsigned said;
        int report = said < 16;
        if (report) said++;
        xbox_heap_unlock();
        if (report)
            recomp_log_i(RL_INFO, CONTIG, " free of 0x%08X: not the start of a live block\n", va);
        return 0;
    }
    uint32_t size = b->size;
    if (!retire_pages(offset / VM_PAGE_BYTES, (offset + size) / VM_PAGE_BYTES,
                      NULL, XBOX_WATCH_FREE)) {
        xbox_heap_unlock();
        return 0;
    }
    for (uint32_t i = offset / VM_PAGE_BYTES; i < (offset + size) / VM_PAGE_BYTES; i++) {
        __atomic_store_n(&page_serial[i], 0, __ATOMIC_RELEASE);
        protection[i] = 0;
    }
    count--;
    memmove(b, b + 1, (count - (b - blocks)) * sizeof *b);
    usage.live -= size;
    usage.frees++;
    finish("free", offset, size);
    return size;
}

/* Keep at least the default GPU carve-out across claims. A larger claim
 * can extend down only into unused pages. Return the exact requested tail. */
uint32_t xbox_ClaimGpuInstance(uint32_t bytes)
{
    if (bytes == UINT32_MAX) bytes = XBOX_GPU_INSTANCE_DEFAULT;
    if (!bytes || bytes > XBOX_CONTIG_SIZE || !xbox_GetContiguousMemory()) return 0;
    uint32_t rounded = (bytes + PAGE_BITS) & ~PAGE_BITS;
    xbox_heap_lock();
    uint32_t va = 0;
    if (rounded <= XBOX_CONTIG_SIZE - top() &&
        (rounded <= instance || set_access(XBOX_CONTIG_SIZE - rounded,
                                           rounded - instance, PAGE_READWRITE))) {
        if (rounded > instance) instance = rounded;
        va = XBOX_CONTIG_BASE + XBOX_CONTIG_SIZE - bytes;
    }
    xbox_heap_unlock();
    return va;
}

/* Track the guest flags, including JSRF's write-combine bit, separately
 * from host page permissions. A change cannot span two live blocks. */
int xbox_ContiguousProtect(uint32_t va, uint32_t bytes, uint32_t prot)
{
    uint32_t offset = va - XBOX_CONTIG_BASE;
    DWORD access = host_access(prot);
    if (!bytes || offset >= XBOX_CONTIG_SIZE || !access) return 0;
    xbox_heap_lock();
    Block *b = find_block(offset);
    int ok = 0;
    if (b && bytes <= b->size - (offset - b->offset)) {
        uint32_t lo = offset & ~PAGE_BITS;
        uint32_t hi = (offset + bytes + PAGE_BITS) & ~PAGE_BITS;
        if (retire_pages(lo / VM_PAGE_BYTES, hi / VM_PAGE_BYTES, NULL, XBOX_WATCH_PROTECT) &&
            set_access(lo, hi - lo, access)) {
            for (uint32_t i = lo / VM_PAGE_BYTES; i < hi / VM_PAGE_BYTES; i++)
                protection[i] = prot;
            ok = 1;
        }
    }
    xbox_heap_unlock();
    return ok;
}

uint32_t xbox_ContiguousProtection(uint32_t va)
{
    uint32_t offset = va - XBOX_CONTIG_BASE;
    if (offset >= XBOX_CONTIG_SIZE) return PAGE_NOACCESS;
    xbox_heap_lock();
    uint32_t prot = protection[offset / VM_PAGE_BYTES];
    if (offset >= XBOX_CONTIG_SIZE - instance) prot = PAGE_READWRITE;
    xbox_heap_unlock();
    return prot ? prot : PAGE_NOACCESS;
}

void xbox_ContiguousUsage(uint32_t *live, uint32_t *peak, uint32_t *high, uint32_t *n)
{
    xbox_heap_lock();
    *live = usage.live;
    *peak = usage.peak;
    *high = xbox_ContiguousAllocatedBytes();
    *n = count;
    xbox_heap_unlock();
}

uint32_t xbox_ContiguousBlockSerial(uint32_t va)
{
    uint32_t offset = va - XBOX_CONTIG_BASE;
    if (offset >= XBOX_CONTIG_SIZE) return 0;
    return __atomic_load_n(&page_serial[offset / VM_PAGE_BYTES], __ATOMIC_ACQUIRE);
}

uint32_t xbox_ContiguousBlockSize(uint32_t va)
{
    uint32_t offset = va - XBOX_CONTIG_BASE;
    if (offset >= XBOX_CONTIG_SIZE) return 0;
    xbox_heap_lock();
    Block *b = find_block(offset);
    uint32_t size = b ? b->size - (offset - b->offset) : 0;
    xbox_heap_unlock();
    return size;
}

/* DMA consumers classify offsets by the furthest allocation ever made,
 * including a block that has since been released. */
uint32_t xbox_ContiguousAllocatedBytes(void)
{
    return __atomic_load_n(&high_water, __ATOMIC_ACQUIRE);
}
