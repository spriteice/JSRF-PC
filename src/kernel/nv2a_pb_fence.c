/* The GPU's semaphores and the fences the title waits on. Moved from
 * nv2a_pb_exec.c as it was. */

#include "nv2a_pb_units.h"

/*
 * GPU semaphores -- the fences the title waits on.
 *
 * D3D ends a batch with NV097_SET_SEMAPHORE_OFFSET + BACK_END_WRITE_SEMAPHORE_
 * RELEASE: when the GPU reaches that point it writes the value into the
 * semaphore block, and the title's IsFencePending compares the block against
 * the fence it handed out. Nothing here executed the write; what kept the
 * title moving was the fence mirror in nv2a_device.c copying the CPU
 * put pointer into the block every tick, i.e. answering every fence "done"
 * the moment it was issued. The GPU work behind the fence -- a dynamic
 * vertex buffer the title is about to rewrite, the pushbuffer segment it is
 * about to reuse -- had not been read yet, and this executor read it a few
 * milliseconds later, after the title had moved on. RECOMP_PB_SEMLOG=1 logs
 * the offsets and values so the block can be identified.
 */
uint32_t pb_sem_offset, pb_sem_handle, pb_sem_base;
int pb_sem_base_known;

/* The physical base of a DMA object, by its handle, through the RAMHT the
 * title's driver built in instance memory (xemu pfifo.c ramht_lookup and
 * nv2a.c nv_dma_load). The NV2A aperture is plain memory in this runtime, so
 * the hash table and the objects are there to be read. Returns 0 and clears
 * *ok when the entry is not the one asked for. */
uint32_t dma_object_base(uint32_t handle, int *ok)
{
    const uint8_t *mem = (const uint8_t *)xbox_GetMemoryOffset();
    const uint32_t nv2a = 0xFD000000u;
    uint32_t ramht = *(const uint32_t *)(mem + nv2a + 0x002210);
    uint32_t push1 = *(const uint32_t *)(mem + nv2a + 0x003204);
    uint32_t size = 1u << (((ramht >> 16) & 3u) + 12u);
    unsigned bits = 0; while (!((size >> bits) & 1u)) bits++; bits--;   /* ctz - 1 */
    uint32_t hash = 0, h = handle, chid = push1 & 0x1Fu;
    uint32_t base, ectx, ehandle, inst, flags, frame;
    *ok = 0;
    while (h) { hash ^= h & ((1u << bits) - 1u); h >>= bits; }
    hash ^= chid << (bits - 4);
    if (hash * 8 >= size) return 0;
    base = ((ramht & 0x1F0u) << 12) + hash * 8;
    ehandle = *(const uint32_t *)(mem + nv2a + 0x700000 + base);
    ectx    = *(const uint32_t *)(mem + nv2a + 0x700000 + base + 4);
    if (ehandle != handle || !(ectx & 0x80000000u)) return 0;
    inst  = (ectx & 0xFFFFu) << 4;
    flags = *(const uint32_t *)(mem + nv2a + 0x700000 + inst);
    frame = *(const uint32_t *)(mem + nv2a + 0x700000 + inst + 8);
    *ok = 1;
    return (frame & 0xFFFFF000u) | ((flags >> 20) & 0xFFFu);
}

struct PbFenceWait pb_fw;
static int s_fences_written;

/* D3D's long waits (b3's baseline, the performance review's M5). Where its
 * point is 32 KB or more of the push buffer ahead of the walk, sub_00191440
 * leaves the wait to the game's own code, which sleeps until the walk raises
 * NOP(5) there. The port times each one (nv2a_pb_long_wait), and the walk
 * keeps when it wrote each of its last fences, so the report can say how
 * long before the wait ended the number it waited for had been written: the
 * point D3D asked for, reached long before the NOP(5) that ends the wait.
 * The ring is the walk's to write and is read without a lock: a fence
 * overwritten while read gives that wait's figure a fence late at worst. */
#define FENCE_TIMES 64
static struct { uint32_t value; long long us; } s_fence_times[FENCE_TIMES];
static unsigned s_fence_times_next;
struct PbLongWaits pb_lw;

/* A long wait the port timed: from t0_us to t1_us, for the number `time`
 * (top D3D's newest when it ended), with `word` the fences' word when it
 * began and `behind` the bytes of the push buffer from the walk to its fence. */
void nv2a_pb_long_wait(uint32_t top, uint32_t time, uint32_t word, uint32_t behind,
                       long long t0_us, long long t1_us)
{
    unsigned end = __atomic_load_n(&s_fence_times_next, __ATOMIC_ACQUIRE), i;
    long long reached = -1, waited = t1_us > t0_us ? t1_us - t0_us : 0;
    for (i = end > FENCE_TIMES ? end - FENCE_TIMES : 0; i < end; i++) {
        uint32_t v = s_fence_times[i % FENCE_TIMES].value;
        long long us = s_fence_times[i % FENCE_TIMES].us;
        if (us >= t0_us && us <= t1_us && top - v <= top - time) { reached = us; break; }
    }
    __atomic_fetch_add(&pb_lw.n, 1, __ATOMIC_RELAXED);
    __atomic_fetch_add(&pb_lw.us, (unsigned long long)waited, __ATOMIC_RELAXED);
    if ((unsigned long long)waited > __atomic_load_n(&pb_lw.longest_us, __ATOMIC_RELAXED))
        __atomic_store_n(&pb_lw.longest_us, (unsigned long long)waited, __ATOMIC_RELAXED);
    __atomic_fetch_add(&pb_lw.ahead, (unsigned long long)(time - word), __ATOMIC_RELAXED);
    __atomic_fetch_add(&pb_lw.bytes, (unsigned long long)behind, __ATOMIC_RELAXED);
    if (reached < 0) {
        __atomic_fetch_add(&pb_lw.unseen, 1, __ATOMIC_RELAXED);
    } else {
        unsigned long long before = (unsigned long long)(t1_us - reached);
        __atomic_fetch_add(&pb_lw.early_us, before, __ATOMIC_RELAXED);
        if (before > __atomic_load_n(&pb_lw.early_most_us, __ATOMIC_RELAXED))
            __atomic_store_n(&pb_lw.early_most_us, before, __ATOMIC_RELAXED);
        if (before > 1000) __atomic_fetch_add(&pb_lw.early, 1, __ATOMIC_RELAXED);
    }
}

/* The walk wrote `value` to a fence. */
void fence_written(uint32_t value)
{
    uint32_t top;
    {   unsigned i = s_fence_times_next;
        s_fence_times[i % FENCE_TIMES].value = value;
        s_fence_times[i % FENCE_TIMES].us = host_info_us();
        __atomic_store_n(&s_fence_times_next, i + 1, __ATOMIC_RELEASE); }
    if (!__atomic_load_n(&s_fences_written, __ATOMIC_RELAXED))
        __atomic_store_n(&s_fences_written, 1, __ATOMIC_RELEASE);
    __atomic_thread_fence(__ATOMIC_SEQ_CST);   /* the write, then the look */
    if (!__atomic_load_n(&pb_fw.armed, __ATOMIC_SEQ_CST))
        return;
    top = __atomic_load_n(&pb_fw.top, __ATOMIC_RELAXED);
    if (top - value <= top - __atomic_load_n(&pb_fw.time, __ATOMIC_RELAXED)
        && __atomic_exchange_n(&pb_fw.armed, 0, __ATOMIC_SEQ_CST))
        SetEvent(pb_fw.wake);
}

/* Until the word at guest address `va` has reached `time`, as D3D compares
 * them: top - word <= top - time, where `top` is the newest number handed
 * out. 1 once it has, 0 if this thread spins instead. */
int nv2a_pb_wait_fence(uint32_t va, uint32_t top, uint32_t time)
{
    extern KIRQL xbox_KeCurrentIrql(void);
    extern int xbox_guest_lock_drop(void);
    extern void xbox_guest_lock_retake(int held);
    const int on = sw_int(SW_RECOMP_FENCE_WAIT) != 0;   /* on unless =0 */
    volatile uint32_t *word = (volatile uint32_t *)((uint8_t *)xbox_GetMemoryOffset() + va);
    LARGE_INTEGER t0, t1, hz;
    unsigned long long us;
    int held;

    if (!on || !__atomic_load_n(&s_fences_written, __ATOMIC_ACQUIRE)
        || xbox_KeCurrentIrql() >= DISPATCH_LEVEL
        || __atomic_exchange_n(&pb_fw.busy, 1, __ATOMIC_ACQUIRE)) {
        if (on) __atomic_fetch_add(&pb_fw.spun, 1, __ATOMIC_RELAXED);
        return 0;
    }
    if (!pb_fw.wake) pb_fw.wake = CreateEventW(NULL, FALSE, FALSE, NULL);
    if (!pb_fw.wake) {
        __atomic_store_n(&pb_fw.busy, 0, __ATOMIC_RELEASE);
        return 0;
    }
    __atomic_store_n(&pb_fw.top, top, __ATOMIC_RELAXED);
    __atomic_store_n(&pb_fw.time, time, __ATOMIC_RELAXED);
    __atomic_store_n(&pb_fw.armed, 1, __ATOMIC_SEQ_CST);
    if (top - __atomic_load_n(word, __ATOMIC_SEQ_CST) > top - time) {
        QueryPerformanceCounter(&t0);
        held = xbox_guest_lock_drop();
        do {
            WaitForSingleObject(pb_fw.wake, INFINITE);
            __atomic_store_n(&pb_fw.armed, 1, __ATOMIC_SEQ_CST);
        } while (top - __atomic_load_n(word, __ATOMIC_SEQ_CST) > top - time);
        __atomic_store_n(&pb_fw.armed, 0, __ATOMIC_SEQ_CST);
        xbox_guest_lock_retake(held);
        QueryPerformanceCounter(&t1);
        QueryPerformanceFrequency(&hz);
        us = (unsigned long long)(t1.QuadPart - t0.QuadPart) * 1000000ull
           / (unsigned long long)hz.QuadPart;
        __atomic_fetch_add(&pb_fw.slept, 1, __ATOMIC_RELAXED);
        __atomic_fetch_add(&pb_fw.us, us, __ATOMIC_RELAXED);
        if (us > __atomic_load_n(&pb_fw.longest_us, __ATOMIC_RELAXED))
            __atomic_store_n(&pb_fw.longest_us, us, __ATOMIC_RELAXED);
    }
    __atomic_store_n(&pb_fw.armed, 0, __ATOMIC_SEQ_CST);
    __atomic_store_n(&pb_fw.busy, 0, __ATOMIC_RELEASE);
    return 1;
}
