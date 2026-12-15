/* The GPU's semaphores and the fences the title waits on: the semaphore
 * methods the executor hands it, the waits, and their lines of the report.
 * Split from nv2a_pb_exec.c; its header is nv2a_pb_fence.h. */

#include <stdint.h>
#include "kernel.h"   /* KIRQL */
#include "xbox_memory_layout.h"
#include "platform/switches.h"
#include "platform/host_info.h"
#include "platform/recomp_log.h"
#include "../xemu/nv2a_regs.h"
#include "nv2a_pb_exec.h"
#include "nv2a_pb_fence.h"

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
static uint32_t s_sem_offset, s_sem_handle, s_sem_base;
static int s_sem_base_known;

/* The physical base of a DMA object, by its handle, through the RAMHT the
 * title's driver built in instance memory (xemu pfifo.c ramht_lookup and
 * nv2a.c nv_dma_load). The NV2A aperture is plain memory in this runtime, so
 * the hash table and the objects are there to be read. Returns 0 and clears
 * *ok when the entry is not the one asked for. */
static uint32_t dma_object_base(uint32_t handle, int *ok)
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

/*
 * A guest thread waiting for a fence, asleep until the walk writes it.
 *
 * D3D numbers the work it hands the GPU, and its fences write those numbers
 * back to one word. It waits for room in the push buffer by spinning on that
 * word until it holds the number it needs (JSRF's sub_00191440, in
 * port/overrides/gpu.c), as the console's GPU gets there in microseconds.
 * Here the GPU is this walk, on a thread paced to the frame rate, and the
 * title queues a frame or more ahead of it: the spin lasted until the walk
 * came back from frame pacing's sleep. On the Ally X it was 55 to 71% of
 * the game thread's time in the garage and the menus.
 *
 * nv2a_pb_wait_fence gives up the guest lock and sleeps instead, and the
 * walk wakes it when it writes a number that ends the wait. No wake-up is
 * lost: the waiter arms, then reads the word; the walk writes the word, then
 * looks for a waiter; with a full barrier on each side, one of them sees the
 * other, and the event keeps a wake-up that comes before the waiter sleeps.
 * One waiter at a time. Anyone else spins as before (it returns 0): a second
 * thread, a thread at raised IRQL, every thread until the walk has written a
 * fence, and everyone with RECOMP_FENCE_WAIT=0.
 */
struct PbFenceWait {
    int busy, armed;
    uint32_t top, time;
    HANDLE wake;
    unsigned long slept, spun;      /* for the report: waits asleep and spun, */
    unsigned long long us, longest_us;  /* and the time asleep */
};
static struct PbFenceWait s_fw;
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

struct PbLongWaits {
    unsigned long n, early, unseen;
    unsigned long long us, longest_us, ahead, bytes, early_us, early_most_us;
};
static struct PbLongWaits s_lw;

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
    __atomic_fetch_add(&s_lw.n, 1, __ATOMIC_RELAXED);
    __atomic_fetch_add(&s_lw.us, (unsigned long long)waited, __ATOMIC_RELAXED);
    if ((unsigned long long)waited > __atomic_load_n(&s_lw.longest_us, __ATOMIC_RELAXED))
        __atomic_store_n(&s_lw.longest_us, (unsigned long long)waited, __ATOMIC_RELAXED);
    __atomic_fetch_add(&s_lw.ahead, (unsigned long long)(time - word), __ATOMIC_RELAXED);
    __atomic_fetch_add(&s_lw.bytes, (unsigned long long)behind, __ATOMIC_RELAXED);
    if (reached < 0) {
        __atomic_fetch_add(&s_lw.unseen, 1, __ATOMIC_RELAXED);
    } else {
        unsigned long long before = (unsigned long long)(t1_us - reached);
        __atomic_fetch_add(&s_lw.early_us, before, __ATOMIC_RELAXED);
        if (before > __atomic_load_n(&s_lw.early_most_us, __ATOMIC_RELAXED))
            __atomic_store_n(&s_lw.early_most_us, before, __ATOMIC_RELAXED);
        if (before > 1000) __atomic_fetch_add(&s_lw.early, 1, __ATOMIC_RELAXED);
    }
}

/* The walk wrote `value` to a fence. */
static void fence_written(uint32_t value)
{
    uint32_t top;
    {   unsigned i = s_fence_times_next;
        s_fence_times[i % FENCE_TIMES].value = value;
        s_fence_times[i % FENCE_TIMES].us = host_info_us();
        __atomic_store_n(&s_fence_times_next, i + 1, __ATOMIC_RELEASE); }
    if (!__atomic_load_n(&s_fences_written, __ATOMIC_RELAXED))
        __atomic_store_n(&s_fences_written, 1, __ATOMIC_RELEASE);
    __atomic_thread_fence(__ATOMIC_SEQ_CST);   /* the write, then the look */
    if (!__atomic_load_n(&s_fw.armed, __ATOMIC_SEQ_CST))
        return;
    top = __atomic_load_n(&s_fw.top, __ATOMIC_RELAXED);
    if (top - value <= top - __atomic_load_n(&s_fw.time, __ATOMIC_RELAXED)
        && __atomic_exchange_n(&s_fw.armed, 0, __ATOMIC_SEQ_CST))
        SetEvent(s_fw.wake);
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
        || __atomic_exchange_n(&s_fw.busy, 1, __ATOMIC_ACQUIRE)) {
        if (on) __atomic_fetch_add(&s_fw.spun, 1, __ATOMIC_RELAXED);
        return 0;
    }
    if (!s_fw.wake) s_fw.wake = CreateEventW(NULL, FALSE, FALSE, NULL);
    if (!s_fw.wake) {
        __atomic_store_n(&s_fw.busy, 0, __ATOMIC_RELEASE);
        return 0;
    }
    __atomic_store_n(&s_fw.top, top, __ATOMIC_RELAXED);
    __atomic_store_n(&s_fw.time, time, __ATOMIC_RELAXED);
    __atomic_store_n(&s_fw.armed, 1, __ATOMIC_SEQ_CST);
    if (top - __atomic_load_n(word, __ATOMIC_SEQ_CST) > top - time) {
        QueryPerformanceCounter(&t0);
        held = xbox_guest_lock_drop();
        do {
            WaitForSingleObject(s_fw.wake, INFINITE);
            __atomic_store_n(&s_fw.armed, 1, __ATOMIC_SEQ_CST);
        } while (top - __atomic_load_n(word, __ATOMIC_SEQ_CST) > top - time);
        __atomic_store_n(&s_fw.armed, 0, __ATOMIC_SEQ_CST);
        xbox_guest_lock_retake(held);
        QueryPerformanceCounter(&t1);
        QueryPerformanceFrequency(&hz);
        us = (unsigned long long)(t1.QuadPart - t0.QuadPart) * 1000000ull
           / (unsigned long long)hz.QuadPart;
        __atomic_fetch_add(&s_fw.slept, 1, __ATOMIC_RELAXED);
        __atomic_fetch_add(&s_fw.us, us, __ATOMIC_RELAXED);
        if (us > __atomic_load_n(&s_fw.longest_us, __ATOMIC_RELAXED))
            __atomic_store_n(&s_fw.longest_us, us, __ATOMIC_RELAXED);
    }
    __atomic_store_n(&s_fw.armed, 0, __ATOMIC_SEQ_CST);
    __atomic_store_n(&s_fw.busy, 0, __ATOMIC_RELEASE);
    return 1;
}

/* The GPU's semaphores: where the next release goes, and the release
 * itself, written as the walk reaches it (nv2a_pb_fence.c's model). */
void nv2a_pb_fence_method(uint32_t subch, uint32_t method, uint32_t param)
{
    if (subch == 0 && (method == NV097_SET_SEMAPHORE_OFFSET
                    || method == NV097_BACK_END_WRITE_SEMAPHORE_RELEASE
                    || method == NV097_SET_CONTEXT_DMA_SEMAPHORE)) {
        static int shown;
        const int lg = sw_given(SW_RECOMP_PB_SEMLOG);
        if (method == NV097_SET_SEMAPHORE_OFFSET) s_sem_offset = param;
        if (method == NV097_SET_CONTEXT_DMA_SEMAPHORE) { s_sem_handle = param; s_sem_base_known = 0; }
        if (lg && shown < 60) { shown++;
            recomp_log("  [SEM] %s = 0x%08X\n",
                    method == NV097_SET_SEMAPHORE_OFFSET ? "SET_SEMAPHORE_OFFSET"
                  : method == NV097_BACK_END_WRITE_SEMAPHORE_RELEASE ? "BACK_END_WRITE_SEMAPHORE_RELEASE"
                  : "SET_CONTEXT_DMA_SEMAPHORE", param); }
        if (method == NV097_BACK_END_WRITE_SEMAPHORE_RELEASE) {
            /* Execute the fence: the GPU has reached this point in the
             * stream -- every draw before it has been issued -- so the value
             * goes into the semaphore now and not a tick earlier. */
            if (!sw_given(SW_RECOMP_PB_NOSEM)) {
                uint32_t va;
                if (!s_sem_base_known) { int ok; uint32_t b = dma_object_base(s_sem_handle, &ok);
                    s_sem_base = ok ? b : 0; s_sem_base_known = 1;
                    recomp_log("  [SEM] semaphore DMA handle 0x%08X -> physical base 0x%08X%s\n",
                            s_sem_handle, s_sem_base, ok ? "" : " (RAMHT lookup failed, assuming 0)"); }
                va = nv2a_dma_resolve(s_sem_base + s_sem_offset);
                if (va >= 0x1000u && va + 4 <= 0xFFFFFFFCu) {
                    *(volatile uint32_t *)((uint8_t *)xbox_GetMemoryOffset() + va) = param;
                    fence_written(param);
                }
            }
        }
    }
}

/* The short waits for a fence since the last report (nv2a_pb_wait_fence). */
void nv2a_pb_fence_wait_report(void)
{
    unsigned long slept = __atomic_exchange_n(&s_fw.slept, 0, __ATOMIC_RELAXED);
    unsigned long spun = __atomic_exchange_n(&s_fw.spun, 0, __ATOMIC_RELAXED);
    unsigned long long us = __atomic_exchange_n(&s_fw.us, 0, __ATOMIC_RELAXED);
    unsigned long long most = __atomic_exchange_n(&s_fw.longest_us, 0, __ATOMIC_RELAXED);
    if (slept || spun)
        recomp_log("  [NV2A] waits for a fence: %lu asleep, %.0f ms in all, the longest "
                "%.1f ms; %lu spun\n", slept, us / 1000.0, most / 1000.0, spun);
}

/* D3D's long waits, beside the short ones (nv2a_pb_long_wait). */
void nv2a_pb_long_wait_report(void)
{
    unsigned long n = __atomic_exchange_n(&s_lw.n, 0, __ATOMIC_RELAXED);
    unsigned long early = __atomic_exchange_n(&s_lw.early, 0, __ATOMIC_RELAXED);
    unsigned long unseen = __atomic_exchange_n(&s_lw.unseen, 0, __ATOMIC_RELAXED);
    unsigned long long us = __atomic_exchange_n(&s_lw.us, 0, __ATOMIC_RELAXED);
    unsigned long long most = __atomic_exchange_n(&s_lw.longest_us, 0, __ATOMIC_RELAXED);
    unsigned long long ahead = __atomic_exchange_n(&s_lw.ahead, 0, __ATOMIC_RELAXED);
    unsigned long long bytes = __atomic_exchange_n(&s_lw.bytes, 0, __ATOMIC_RELAXED);
    unsigned long long before = __atomic_exchange_n(&s_lw.early_us, 0, __ATOMIC_RELAXED);
    unsigned long long before_most = __atomic_exchange_n(&s_lw.early_most_us, 0, __ATOMIC_RELAXED);
    if (n)
        recomp_log("  [NV2A] D3D's long waits, to NOP(5): %lu, %.0f ms in all, the longest "
                "%.1f ms; each for a number %.1f ahead of the walk's and %.0f KB of the push "
                "buffer, on average; that number written %.1f ms before the wait ended, on "
                "average (the most %.1f ms, %lu of them over 1 ms), %lu not seen\n",
                n, us / 1000.0, most / 1000.0, (double)ahead / n, bytes / 1024.0 / n,
                n > unseen ? before / 1000.0 / (double)(n - unseen) : 0.0,
                before_most / 1000.0, early, unseen);
}
