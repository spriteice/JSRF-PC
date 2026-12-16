/* The allocator over the contiguous window at XBOX_CONTIG_BASE. Moved from
 * xbox_memory_layout.c as it was. */

#include "xbox_memory_layout.h"
#include "platform/switches.h"
#include <stdlib.h>
#include <unistd.h>
#include "kernel.h"
#include <stdio.h>
#include <time.h>
#include <string.h>
#include <setjmp.h>
#include <signal.h>
#include "platform/recomp_log.h"

/* Allocator over the contiguous window mapped at XBOX_CONTIG_BASE.
 *
 * MmAllocateContiguousMemory hands back physical memory, and on Xbox physical
 * page P is visible at 0x80000000 + P. Drivers rely on that being an exact
 * round trip: Xbox D3D writes its pushbuffer position to the NV2A as
 * `VA & 0x0FFFFFFF` and reads the GPU's position back as `GET | 0x80000000`,
 * then compares the two. That holds for any address in this window and for
 * nothing in the general heap, whose position depends on what the title
 * reserved first -- Half-Life 2 reserves 128 MB and then 200 MB before D3D
 * allocates its pushbuffer, which put the buffer at 0x15782000 and left the
 * engine comparing 0x857844C0 against it forever.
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
 * Same shape as the heap: an address-ordered block table, best fit, and
 * coalescing on free. Whole pages, because that is what the console hands
 * out and what MmQueryAllocationSize reports. */
#define XBOX_CONTIG_MAX_BLOCKS 16384
static struct { uint32_t addr, size, serial; uint8_t free; }
    g_contig_blocks[XBOX_CONTIG_MAX_BLOCKS];
static uint32_t g_contig_serial;   /* numbers each allocation, see BlockSerial */
static int      g_contig_block_count = 0;
static uint32_t g_contig_next = XBOX_CONTIG_BASE;   /* bump pointer          */
static uint32_t g_contig_high = XBOX_CONTIG_BASE;   /* never moves back down */
static uint32_t g_contig_live = 0;                  /* bytes handed out now  */
static uint32_t g_contig_peak = 0;                  /* the most live at once */
static uint32_t g_contig_nalloc, g_contig_nfree, g_contig_nreuse;

static void contig_insert(int idx, uint32_t addr, uint32_t size, int is_free)
{
    if (g_contig_block_count >= XBOX_CONTIG_MAX_BLOCKS) return;
    memmove(&g_contig_blocks[idx + 1], &g_contig_blocks[idx],
            (size_t)(g_contig_block_count - idx) * sizeof g_contig_blocks[0]);
    g_contig_blocks[idx].addr = addr;
    g_contig_blocks[idx].size = size;
    g_contig_blocks[idx].free = (uint8_t)is_free;
    g_contig_blocks[idx].serial = is_free ? 0 : ++g_contig_serial;
    g_contig_block_count++;
}

static void contig_remove(int idx)
{
    memmove(&g_contig_blocks[idx], &g_contig_blocks[idx + 1],
            (size_t)(g_contig_block_count - idx - 1) * sizeof g_contig_blocks[0]);
    g_contig_block_count--;
}

/* Index of the block containing va, or -1. Blocks are in address order. */
static int contig_find(uint32_t va)
{
    int lo = 0, hi = g_contig_block_count - 1;
    while (lo <= hi) {
        int mid = (lo + hi) / 2;
        uint32_t a = g_contig_blocks[mid].addr;
        if (va < a) hi = mid - 1;
        else if (va >= a + g_contig_blocks[mid].size) lo = mid + 1;
        else return mid;
    }
    return -1;
}

static void contig_log(const char *what, uint32_t va, uint32_t size)
{
    uint32_t n = g_contig_nalloc + g_contig_nfree;
    if (n <= 24 || (n % 512) == 0) {
        recomp_log_i(RL_INFO, CONTIG, " %s 0x%08X %u bytes -- live %u KB, high-water %u KB,"
                        " %u allocs (%u reused) %u frees, %d blocks\n",
                what, va, size, g_contig_live / 1024,
                (g_contig_high - XBOX_CONTIG_BASE) / 1024,
                g_contig_nalloc, g_contig_nreuse, g_contig_nfree,
                g_contig_block_count);
    }
}

uint32_t xbox_ContiguousAlloc(uint32_t size, uint32_t alignment)
{
    uint32_t result, limit;
    int i, best = -1;
    uint32_t best_waste = 0xFFFFFFFFu;

    if (alignment < 4096) alignment = 4096;
    if (alignment & (alignment - 1)) alignment = 4096;   /* not a power of two */
    if (!size) size = 1;
    if (size > XBOX_CONTIG_SIZE) {
        recomp_log_i(RL_ERROR, CONTIG, " refused %u bytes: larger than the window\n", size);
        return 0;
    }
    size = (size + 4095u) & ~4095u;

    /* Best fit over the freed blocks first. */
    for (i = 0; i < g_contig_block_count; i++) {
        uint32_t a, e, start, waste;
        if (!g_contig_blocks[i].free) continue;
        a = g_contig_blocks[i].addr;
        e = a + g_contig_blocks[i].size;
        start = (a + alignment - 1) & ~(alignment - 1);
        if (start < a || start >= e || e - start < size) continue;
        waste = g_contig_blocks[i].size - size;
        if (waste < best_waste) { best_waste = waste; best = i; if (!waste) break; }
    }
    if (best >= 0 && g_contig_block_count + 2 <= XBOX_CONTIG_MAX_BLOCKS) {
        uint32_t a = g_contig_blocks[best].addr;
        uint32_t e = a + g_contig_blocks[best].size;
        uint32_t start = (a + alignment - 1) & ~(alignment - 1);
        int idx = best;
        if (start > a) {                 /* leading slack stays free */
            g_contig_blocks[best].size = start - a;
            contig_insert(best + 1, start, e - start, 1);
            idx = best + 1;
        }
        if (e - start > size)            /* trailing remainder stays free */
            contig_insert(idx + 1, start + size, e - start - size, 1);
        g_contig_blocks[idx].addr = start;
        g_contig_blocks[idx].size = size;
        g_contig_blocks[idx].free = 0;
        g_contig_blocks[idx].serial = ++g_contig_serial;
        g_contig_live += size;
        if (g_contig_live > g_contig_peak) g_contig_peak = g_contig_live;
        g_contig_nalloc++; g_contig_nreuse++;
        memset((void *)((uintptr_t)start + xbox_GetMemoryOffset()), 0, size);
        contig_log("alloc (reused)", start, size);
        return start;
    }

    /* Otherwise from the top. */
    result = (g_contig_next + alignment - 1) & ~(alignment - 1);
    limit = XBOX_CONTIG_BASE + XBOX_CONTIG_SIZE - XBOX_GPU_INSTANCE_DEFAULT;
    if (result < g_contig_next || result > limit || limit - result < size
     || g_contig_block_count + 2 > XBOX_CONTIG_MAX_BLOCKS) {
        recomp_log_i(RL_INFO, CONTIG, " arena exhausted (%u requested, %u of %u used;"
                        " %u KB live, %u allocs %u frees, %d blocks)\n",
                size, g_contig_next - XBOX_CONTIG_BASE,
                (unsigned)XBOX_CONTIG_SIZE, g_contig_live / 1024,
                g_contig_nalloc, g_contig_nfree, g_contig_block_count);
        return 0;
    }
    /* The alignment gap in front of an aligned block becomes a free block of
     * its own, so a later small allocation can use it, where the old bump
     * allocator left gaps unused. (For a while this defaulted to unused, on
     * the suspicion that the audio side wrote past its blocks into the gaps
     * and silenced the tutorial; the silence came from a file-size query
     * failing -- see xbox_dir_context_release -- and happened with the gaps
     * unused too.) */
    if (result > g_contig_next)
        contig_insert(g_contig_block_count, g_contig_next, result - g_contig_next, 1);
    contig_insert(g_contig_block_count, result, size, 0);
    g_contig_next = result + size;
    if (g_contig_next > g_contig_high) g_contig_high = g_contig_next;
    g_contig_live += size;
    if (g_contig_live > g_contig_peak) g_contig_peak = g_contig_live;
    g_contig_nalloc++;
    memset((void *)((uintptr_t)result + xbox_GetMemoryOffset()), 0, size);
    contig_log("alloc", result, size);
    return result;
}

/* Give a block back. Returns 1 if va is a block this allocator handed out
 * (and it is now free), 0 if it is not one of ours -- the caller then knows
 * to try the general heap. */
int xbox_ContiguousFree(uint32_t va)
{
    int i;
    uint32_t size;

    if (va < XBOX_CONTIG_BASE || va >= XBOX_CONTIG_BASE + XBOX_CONTIG_SIZE)
        return 0;
    i = contig_find(va);
    if (i < 0 || g_contig_blocks[i].free || g_contig_blocks[i].addr != va) {
        static int said;
        if (said++ < 16)
            recomp_log_i(RL_INFO, CONTIG, " free of 0x%08X: not the start of a live block\n", va);
        return i >= 0;   /* inside the window: not the heap's either */
    }
    size = g_contig_blocks[i].size;
    g_contig_blocks[i].free = 1;
    g_contig_blocks[i].serial = 0;
    g_contig_live -= size;
    g_contig_nfree++;
    if (i + 1 < g_contig_block_count && g_contig_blocks[i + 1].free
     && g_contig_blocks[i].addr + g_contig_blocks[i].size == g_contig_blocks[i + 1].addr) {
        g_contig_blocks[i].size += g_contig_blocks[i + 1].size;
        contig_remove(i + 1);
    }
    if (i > 0 && g_contig_blocks[i - 1].free
     && g_contig_blocks[i - 1].addr + g_contig_blocks[i - 1].size == g_contig_blocks[i].addr) {
        g_contig_blocks[i - 1].size += g_contig_blocks[i].size;
        contig_remove(i);
        i--;
    }
    /* A free block at the very top gives its space back to the bump pointer. */
    if (i == g_contig_block_count - 1
     && g_contig_blocks[i].addr + g_contig_blocks[i].size == g_contig_next) {
        g_contig_next = g_contig_blocks[i].addr;
        contig_remove(i);
    }
    contig_log("free", va, size);
    return 1;
}

/* For the minute's [MEM] line (kernel_sched.c): the bytes live now, the
 * most live at once, how far into the window anything has gone, and the
 * blocks live. Read without a lock, as a log line's figures: a moment apart
 * at worst, and the allocator is never stopped for them. */
void xbox_ContiguousUsage(uint32_t *live, uint32_t *peak, uint32_t *high, uint32_t *blocks)
{
    *live = g_contig_live;
    *peak = g_contig_peak;
    *high = g_contig_high - XBOX_CONTIG_BASE;
    *blocks = g_contig_nalloc - g_contig_nfree;
}

/* Which allocation the address belongs to right now: a number no other
 * allocation has had, or 0 for memory nobody holds. A GPU backend that
 * cached something about this memory -- a render target it drew into --
 * keeps the number, and a different one later means the title freed that
 * memory and it now holds something else. */
uint32_t xbox_ContiguousBlockSerial(uint32_t va)
{
    int i = contig_find(va);
    if (i < 0 || g_contig_blocks[i].free) return 0;
    return g_contig_blocks[i].serial;
}

/* Bytes from va to the end of its live block (MmQueryAllocationSize), or 0. */
uint32_t xbox_ContiguousBlockSize(uint32_t va)
{
    int i = contig_find(va);
    if (i < 0 || g_contig_blocks[i].free) return 0;
    return g_contig_blocks[i].size - (va - g_contig_blocks[i].addr);
}

/* How far into the window anything has ever been handed out.
 *
 * Lets a caller holding a physical address decide whether it names contiguous
 * memory this runtime allocated. The pushbuffer executor needs exactly that:
 * a surface offset is physical, and only the window makes it addressable.
 * A high-water mark rather than the current top, so an address stays
 * classified the same way after the block around it is freed. */
uint32_t xbox_ContiguousAllocatedBytes(void)
{
    return g_contig_high - XBOX_CONTIG_BASE;
}
