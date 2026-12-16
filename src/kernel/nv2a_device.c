/* The NV2A device's side of the memory layout: the kick, the register queue,
 * the fence, counter and frame-counter mirrors, the framebuffer probe and
 * the acknowledgement thread. Moved from xbox_memory_layout.c as it was. */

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
#include "nv2a_device.h"

static HANDLE g_nv2a_ack_thread = NULL;
static volatile LONG g_nv2a_ack_stop = 0;

/*
 * Waking the "GPU" when the title kicks it.
 *
 * The ack thread below is the GPU: it clears D3D's handshake bits and runs
 * the pushbuffer. It used to find work by polling every 200 us, and on this
 * host a 200 us nanosleep is 200-1000 us. D3D's KickOff sets the write-
 * combine flush bit (0x100410, 0x10000) and spins until it clears, so every
 * kickoff cost the game thread up to a whole sleep: sampled in the DJ K
 * scene, the game thread spent 84% of its time in that spin (sub_001912A0)
 * while the ack thread slept 65% of its time -- two threads waiting on each
 * other. The scene ran at 42-56 fps instead of 60, and it is timed in
 * frames, so DJ K's mouth fell behind his voice.
 *
 * The title's side, a wrapper on KickOff in the port's manual overrides,
 * calls xbox_nv2a_hurry(1) on the way in and (0) on the way out: while it is
 * set the ack thread polls without sleeping. With the queue off this
 * answers the flush. On the way out it calls xbox_nv2a_kick() for the new
 * DMA_PUT. Otherwise the ack thread waits on a condition variable with the
 * old period as its timeout, so a kick is served in microseconds and nothing
 * else changes. RECOMP_NV2A_KICK=0 turns both off (polling only, as before).
 */
#include <pthread.h>
#include <sched.h>
/* RECOMP_NV2A_KICK, on unless =0. */
static int kick_on(void) { return sw_int(SW_RECOMP_NV2A_KICK) != 0; }
static volatile int s_hurry;
#if defined(_WIN32)
/* On Windows the wait is Windows' own: an auto-reset event for the kick and a
 * high-resolution waitable timer (Windows 10 1803 on; a plain one before) for
 * the timeout.
 *
 * pthread_cond_timedwait there is winpthreads': it waits whole milliseconds,
 * then waits again until GetTickCount64, which moves in 15.6 ms steps, says
 * the time is up. Measured on Windows 11, a 200 us wait that timed out took
 * 12 ms on average and up to 17.5, and this thread's work, when it isn't
 * kicked, waited that long. */
static HANDLE s_kick_ev, s_kick_timer;
static void nv2a_kick_open(void)
{
    s_kick_ev = CreateEventW(NULL, FALSE, FALSE, NULL);
    s_kick_timer = CreateWaitableTimerExW(NULL, NULL, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,
                                          TIMER_ALL_ACCESS);
    if (!s_kick_timer) s_kick_timer = CreateWaitableTimerExW(NULL, NULL, 0, TIMER_ALL_ACCESS);
}
static void nv2a_kick_signal(void)
{
    if (s_kick_ev) SetEvent(s_kick_ev);
}
/* Sleep up to us microseconds, or until kicked. Returns 1 if kicked. */
static int nv2a_ack_wait(long us)
{
    HANDLE h[2];
    LARGE_INTEGER due;
    due.QuadPart = -(LONGLONG)us * 10;          /* relative, in 100 ns */
    if (!s_kick_ev || !s_kick_timer || !SetWaitableTimer(s_kick_timer, &due, 0, NULL, NULL, FALSE)) {
        Sleep(1);                               /* no handles: never spin */
        return 0;
    }
    h[0] = s_kick_ev;
    h[1] = s_kick_timer;
    return WaitForMultipleObjects(2, h, FALSE, INFINITE) == WAIT_OBJECT_0;
}
#else
static pthread_mutex_t s_kick_mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t  s_kick_cv = PTHREAD_COND_INITIALIZER;
static int s_kick_pending;
static void nv2a_kick_signal(void)
{
    pthread_mutex_lock(&s_kick_mu);
    s_kick_pending = 1;
    pthread_cond_signal(&s_kick_cv);
    pthread_mutex_unlock(&s_kick_mu);
}
/* Sleep up to us microseconds, or until kicked. Returns 1 if kicked. */
static int nv2a_ack_wait(long us)
{
    struct timespec ts;
    int kicked;
    clock_gettime(CLOCK_REALTIME, &ts);
    ts.tv_nsec += us * 1000L;
    while (ts.tv_nsec >= 1000000000L) { ts.tv_nsec -= 1000000000L; ts.tv_sec++; }
    pthread_mutex_lock(&s_kick_mu);
    if (!s_kick_pending)
        pthread_cond_timedwait(&s_kick_cv, &s_kick_mu, &ts);
    kicked = s_kick_pending;
    s_kick_pending = 0;
    pthread_mutex_unlock(&s_kick_mu);
    return kicked;
}
#endif
void xbox_nv2a_kick(void)
{
    if (!kick_on()) return;
    nv2a_kick_signal();
}
void xbox_nv2a_hurry(int on)
{
    if (!kick_on()) return;
    s_hurry = on;
    if (on) xbox_nv2a_kick();   /* out of its sleep now, not at the end of it */
}

/*
 * NV2A busy-bit acknowledgement.
 *
 * D3D8 talks to the GPU through set-a-bit / wait-for-hardware-to-clear-it
 * handshakes. Against plain RAM the bit is set and nothing ever clears it, so
 * the title spins forever. Halo hangs in the push-buffer kick at 0x001EF930:
 *
 *     mov  [eax+0x100410], edx     ; set 0x10000
 *   L: test [eax+0x100410], 0x10000
 *     jne  L                       ; wait for the GPU
 *
 * Clearing those bits from a thread is not a hack around the handshake, it is
 * the handshake: on hardware the GPU clears them asynchronously, which is
 * exactly what this does. Work that would have been submitted is being done by
 * the renderer instead, so acknowledging immediately is honest.
 *
 * Only registers listed here are touched. Blanket-zeroing the aperture would
 * also wipe registers holding real state.
 *
 * ponytail: table-driven, extend as more handshakes turn up. A spin on a bit
 * that is not listed still hangs -- run the title and the watchdog sample will
 * name the register.
 */
#define NV2A_PFB_WBC       0x100410u
#define NV2A_PFB_WBC_FLUSH 0x00010000u

static const struct { uint32_t offset; uint32_t busy_mask; } NV2A_ACK[] = {
    { NV2A_PFB_WBC, NV2A_PFB_WBC_FLUSH },  /* PFB flush kick, Halo 0x001EF930 */
    /* The interrupt status registers aren't here: they clear at the title's
     * write, as the console's do (nv2a_intr.c). */
};

/*
 * Bits that must always read as SET. The mirror image of the table above:
 * where an interrupt-pending bit is false because nothing raises interrupts,
 * a queue-empty bit is true because nothing is queued.
 *
 * Halo's CMiniport::TilingUpdateIdle spins until the PFIFO caches report
 * empty (0x001F5CD1). Zeroed RAM says "not empty" forever, so tile setup
 * during CDevice::InitializeFrameBuffers never completes.
 *
 * Note 0x003220 is deliberately absent -- that one exits on the bit being
 * CLEAR, which zeroed memory already gives.
 */
static const struct { uint32_t offset; uint32_t idle_mask; } NV2A_IDLE[] = {
    { 0x002400, 0x00000010u },  /* PFIFO_RUNOUT_STATUS  LOW_MARK (empty) */
    { 0x003214, 0x00000010u },  /* PFIFO_CACHE1_STATUS  LOW_MARK (empty) */
};

/*
 * PFIFO channel DMA pointers. Software writes DMA_PUT and spins until the GPU
 * advances DMA_GET to match -- "you have consumed everything I submitted".
 * Halo's wait is at 0x001F3948:
 *
 *   L: call BusyLoop
 *      ecx = [[dev+0x2304] + 0x44]   ; DMA_GET
 *      edx = [dev]                   ; DMA_PUT
 *      test (edx ^ ecx), 0xfffffff
 *      jne L
 *
 * [dev+0x2304] is 0xFD800000, so the channel's USER area sits at aperture
 * offset 0x800000 and the two pointers are at +0x40 / +0x44. Copying PUT to
 * GET is the acknowledgement; the commands are not executed from the push
 * buffer here -- the renderer draws -- so reporting them consumed is the
 * truthful answer.
 *
 * This was written once, removed, and restored. It was removed because
 * [dev+0x2304] read as 0x0080F7FF, i.e. no register to acknowledge -- but that
 * garbage was a downstream symptom of ordinal 47 having no stdcall arg size,
 * which walked esp 8 bytes off and made D3D initialise the DMA channel with
 * `this` = 1. With that fixed the pointer is correct and so is this.
 */
#define NV2A_USER_DMA_PUT 0x800040u
#define NV2A_USER_DMA_GET 0x800044u

/*
 * The title running ahead of the GPU thread, as it runs ahead of the GPU.
 *
 * D3D's KickOff (JSRF's sub_001912A0) asks PFB for a write-combine flush --
 * 0x10000 in 0x100410 -- and spins until the bit clears; only then does it
 * write DMA_PUT. With the queue off the ack thread clears it at the top
 * of its loop. When the pushbuffer executor runs, that thread also renders.
 * It reaches the top of its loop only between walks and never while
 * frame pacing sleeps at a flip. So the title could never be more than one
 * kick ahead of the renderer. The two took turns, and a frame cost the game's
 * work plus the renderer's rather than the larger of the two. Profiled in
 * Shibuya Terminal's crowd on a ROG Xbox Ally X, the game's thread spent
 * 43-67% of its time in that spin, while the game's own work was about a
 * third of a core and the renderer's about half.
 *
 * So the title runs ahead, in two parts that only work together
 * (RECOMP_NV2A_QUEUE=0 for the old way, to compare):
 *
 *   - The flush is complete at the write. Nothing here buffers writes, so
 *     there is never one to wait for; xemu answers the same (its NV_PFB_WBC
 *     always reads "flush not pending"). The device window in recomp_types.h
 *     takes in the NV2A for this, and kernel_mmio.c hands each write there
 *     to xbox_Nv2aRegisterWritten, after the write.
 *   - DMA_GET says how far the walk has read. Setting it to DMA_PUT before
 *     the walk claimed every command read before any was; harmless while the
 *     flush kept the title a kick behind, but once it no longer does, GET is
 *     what keeps D3D from writing over commands not yet read -- as on the
 *     console, where D3D waits on GET for room in the ring and on the fences
 *     the executor writes before reusing a buffer. It moves with the walk,
 *     command by command (nv2a_pb_scan.c), not once a walk has ended: D3D
 *     also patches a NOP ahead of GET to be woken when the GPU reaches it,
 *     and with GET a whole walk behind, the walk had sometimes read that NOP
 *     already and the game slept for good. For the same reason GET is
 *     published before each command is read, and the flush below is a full
 *     barrier: nv2a_pb_scan.c says why.
 *
 * The title may then queue a frame or two, as it does on the console.
 * Without the executor nothing walks, so GET is set to PUT as before.
 */

/* On unless RECOMP_NV2A_QUEUE=0. */
static int nv2a_queue_on(void)
{
    return sw_int(SW_RECOMP_NV2A_QUEUE) != 0;
}

/* What the queue did, for the report every ten seconds. */
static unsigned long s_queue_flushes;  /* guest writes, GPU takes */
static struct {
    unsigned long walks, wraps;
    uint64_t bytes;
    uint32_t most;
} s_queue;

void xbox_Nv2aRegisterWritten(uint32_t addr, unsigned size)
{
    uint32_t off = addr - XBOX_NV2A_BASE;
    if (off >= XBOX_NV2A_SIZE || !xbox_GetNv2aMemory() || !nv2a_queue_on())
        return;
    if (off < NV2A_PFB_WBC + 4u && off + size > NV2A_PFB_WBC) {
        volatile uint32_t *wbc =
            (volatile uint32_t *)((char *)xbox_GetNv2aMemory() + NV2A_PFB_WBC);
        if (*wbc & NV2A_PFB_WBC_FLUSH) {
            /* What the flush promises: every write before it is where the
             * GPU will read it, before the title reads anything back. A
             * full barrier, on the title's thread (see nv2a_pb_scan.c). */
            __atomic_thread_fence(__ATOMIC_SEQ_CST);
            *wbc &= ~NV2A_PFB_WBC_FLUSH;
            __atomic_fetch_add(&s_queue_flushes, 1, __ATOMIC_RELAXED);
        }
    }
}

uint32_t xbox_Nv2aDmaPut(void)
{
    char *regs = xbox_GetNv2aMemory();
    if (!regs) return 0;
    return *(volatile uint32_t *)(regs + NV2A_USER_DMA_PUT) & 0x0FFFFFFFu;
}

static void nv2a_queue_report(void)
{
    static int said_stale;
    unsigned long flushes = RC_TAKE(s_queue_flushes);
    recomp_report_i(RC_FIELDS(queue, RC(flushes, flushes), RC(walks, s_queue.walks),
                              RC(bytes, s_queue.bytes), RC(max_bytes, s_queue.most),
                              RC(wraps, s_queue.wraps)), NV2A, " queue: %lu flushes complete at the write; %lu walks, "
            "%.0f KB on average, the most %.0f KB at once; %lu across the ring's end\n",
            flushes, s_queue.walks,
            s_queue.walks ? (double)s_queue.bytes / s_queue.walks / 1024.0 : 0.0,
            s_queue.most / 1024.0, s_queue.wraps);
    /* With the queue on, every flush must reach the MMIO write handler. */
    if (!flushes && s_queue.walks && !said_stale) {
        said_stale = 1;
        recomp_log_i(RL_INFO, NV2A, " queue: no flush reached the register model; the "
                "generated recomp_types.h predates the NV2A in the device window "
                "(delete it and generate it again)\n");
    }
    memset(&s_queue, 0, sizeof s_queue);
}

/*
 * Free-running counters in the MCPX aperture.
 *
 * Some hardware registers are clocks, not flags: software reads them and waits
 * until the value passes a target. Against zeroed RAM the value never moves and
 * the wait is forever. DirectSound's CMcpxCore::SetupVoiceProcessor spins on
 * the APU sample counter at 0xFE820010 exactly this way, which is where Halo
 * stopped once input initialisation started working.
 *
 * Ticking it is the honest model: on hardware this counter advances on its own
 * whether or not anything is listening.
 *
 * ponytail: the rate is "as fast as this thread loops", not 48 kHz. Nothing
 * paces audio off it yet. Derive it from a real clock if timing starts to
 * matter.
 */
static const uint32_t MCPX_COUNTERS[] = {
    0x020010,   /* APU GP sample counter, DirectSound SetupVoiceProcessor */
};

/*
 * GPU completion fences the title waits on in guest memory rather than in the
 * aperture. See xbox_Nv2aMirrorFence in the header for why this is the same
 * acknowledgement the NV2A_ACK table makes, and why the address has to be
 * followed through the device struct instead of being a constant.
 */
#define XBOX_MAX_FENCE_MIRRORS 4

static struct {
    uint32_t device_ptr_va;
    uint32_t put_off;
    uint32_t get_ptr_off;
} g_fence_mirrors[XBOX_MAX_FENCE_MIRRORS];
static int g_fence_mirror_count = 0;

int xbox_Nv2aMirrorFence(uint32_t device_ptr_va,
                         uint32_t put_off, uint32_t get_ptr_off)
{
    if (g_fence_mirror_count >= XBOX_MAX_FENCE_MIRRORS)
        return -1;
    g_fence_mirrors[g_fence_mirror_count].device_ptr_va = device_ptr_va;
    g_fence_mirrors[g_fence_mirror_count].put_off = put_off;
    g_fence_mirrors[g_fence_mirror_count].get_ptr_off = get_ptr_off;
    g_fence_mirror_count++;
    recomp_log_text(RL_INFO, NV2A, "  NV2A fence mirror: device at 0x%08X,"
            " PUT +0x%X -> *(GET +0x%X)\n",
            device_ptr_va, put_off, get_ptr_off);
    return 0;
}

/* A guest address is usable only once the window is mapped and it lands
 * inside it; the chain is followed fresh every poll because the title may not
 * have built it yet. */
static int fence_readable(uint32_t va, uint32_t bytes)
{
    /* Page zero is unmapped, so the bound is the first mapped page rather than
     * just "not null": the device pointer is zero until the title creates the
     * device, and this thread polls from before that. Rejecting only 0 let
     * dev + get_ptr_off through as 0x34 and faulted on the very first tick. */
    if (xbox_GetMemoryBase() == NULL || va < XBOX_FS_BASE)
        return 0;
    /* The contiguous window is mapped separately and sits far above the main
     * range, so a size check against the mapped size rejects it. The fence a
     * title waits on is exactly the kind of block that lives there --
     * MmAllocateContiguousMemory is where a GPU-written semaphore comes
     * from -- so a chain ending in that window has to be followed, not
     * discarded. */
    if (va >= XBOX_CONTIG_BASE
            && (uint64_t)va + bytes <= (uint64_t)XBOX_CONTIG_BASE + XBOX_CONTIG_SIZE)
        return xbox_GetContiguousMemory() != NULL;
    return (size_t)va + bytes <= xbox_GetMappedSize();
}

/*
 * Two counters inside the device, one of which the GPU owns.
 *
 * D3D's swap throttle is a pair: the title bumps "frames submitted" itself and
 * waits for "frames completed", which on hardware only the GPU moves. The Xbox
 * dashboard's is exactly that, at guest 0x000AF121 --
 *
 *     eax = [esi+0x2518]        ; completed
 *     ecx = [esi+0x2B60]        ; submitted
 *     ecx = ecx - eax
 *     if (ecx < 2) proceed      ; else spin on a 400-iteration delay loop
 *
 * -- and with nothing moving completed it spins there forever once two frames
 * are outstanding. That delay loop was 99.8 million of the dashboard's calls,
 * against 35 thousand for the next function down.
 *
 * This differs from xbox_Nv2aFrameCounter, which advances a counter on a 60 Hz
 * clock, in the way that matters for this pair: a free-running counter can
 * pass submitted, and then submitted - completed underflows to about four
 * billion, which is >= 2, and the spin never ends again. Mirroring cannot do
 * that, because completed is only ever whatever submitted already is.
 *
 * It is also simply true here. The pushbuffer is executed at submit, so by the
 * time the title asks whether the frame is finished, it is.
 */
#define XBOX_MAX_COUNTER_MIRRORS 4

static struct {
    uint32_t device_ptr_va;
    uint32_t src_off, dst_off;
} g_counter_mirrors[XBOX_MAX_COUNTER_MIRRORS];
static int g_counter_mirror_count = 0;

int xbox_Nv2aMirrorCounter(uint32_t device_ptr_va,
                           uint32_t src_off, uint32_t dst_off)
{
    if (g_counter_mirror_count >= XBOX_MAX_COUNTER_MIRRORS)
        return -1;
    g_counter_mirrors[g_counter_mirror_count].device_ptr_va = device_ptr_va;
    g_counter_mirrors[g_counter_mirror_count].src_off = src_off;
    g_counter_mirrors[g_counter_mirror_count].dst_off = dst_off;
    g_counter_mirror_count++;
    recomp_log_text(RL_INFO, NV2A, "  NV2A counter mirror: device at 0x%08X,"
            " +0x%X -> +0x%X\n", device_ptr_va, src_off, dst_off);
    return 0;
}

static void counter_mirrors_tick(void)
{
    for (int i = 0; i < g_counter_mirror_count; i++) {
        uint32_t dev;

        if (!fence_readable(g_counter_mirrors[i].device_ptr_va, 4))
            continue;
        dev = *(volatile uint32_t *)((uintptr_t)g_counter_mirrors[i].device_ptr_va
                                     + xbox_GetMemoryOffset());
        if (!fence_readable(dev + g_counter_mirrors[i].src_off, 4)
                || !fence_readable(dev + g_counter_mirrors[i].dst_off, 4))
            continue;
        {
            volatile uint32_t *dst =
                (volatile uint32_t *)((uintptr_t)(dev + g_counter_mirrors[i].dst_off)
                                      + xbox_GetMemoryOffset());
            uint32_t src =
                *(volatile uint32_t *)((uintptr_t)(dev + g_counter_mirrors[i].src_off)
                                       + xbox_GetMemoryOffset());
            if (*dst != src)
                *dst = src;
        }
    }
}

/*
 * Frame counters the title polls to pace itself.
 *
 * D3D keeps a swap count inside the device and bumps it once per presented
 * frame; a title that wants to wait a frame reads it and spins until it moves.
 * Wreckless does exactly that at guest 0x000DC5E0 -- "loop while the counter
 * has advanced by less than 2" -- so a counter that never moves is not a
 * dropped frame, it is a hang with a full asset load behind it.
 *
 * Nothing here presents, so nothing would ever move it. Advancing it on a
 * clock is what makes the wait terminate, and 60 Hz is the rate the title
 * expects the display to run at. Followed through the device pointer for the
 * same reason the fence is: the device is allocated at runtime.
 */
#define XBOX_MAX_FRAME_COUNTERS 4
#define XBOX_FRAME_PERIOD_MS    16      /* ~60 Hz */

static struct {
    uint32_t device_ptr_va;
    uint32_t counter_off;
} g_frame_counters[XBOX_MAX_FRAME_COUNTERS];
static int   g_frame_counter_count = 0;
static DWORD g_frame_counter_last_ms = 0;

int xbox_Nv2aFrameCounter(uint32_t device_ptr_va, uint32_t counter_off)
{
    if (g_frame_counter_count >= XBOX_MAX_FRAME_COUNTERS)
        return -1;
    g_frame_counters[g_frame_counter_count].device_ptr_va = device_ptr_va;
    g_frame_counters[g_frame_counter_count].counter_off   = counter_off;
    g_frame_counter_count++;
    recomp_log_text(RL_INFO, NV2A, "  Frame counter: device at 0x%08X, count +0x%X @ %d Hz\n",
            device_ptr_va, counter_off, 1000 / XBOX_FRAME_PERIOD_MS);
    return 0;
}

static void frame_counters_tick(void)
{
    DWORD now = GetTickCount();
    int i;

    if (!g_frame_counter_count)
        return;
    if (g_frame_counter_last_ms
            && (now - g_frame_counter_last_ms) < XBOX_FRAME_PERIOD_MS)
        return;
    g_frame_counter_last_ms = now;

    for (i = 0; i < g_frame_counter_count; i++) {
        uint32_t dev;

        if (!fence_readable(g_frame_counters[i].device_ptr_va, 4))
            continue;
        dev = *(volatile uint32_t *)((uintptr_t)g_frame_counters[i].device_ptr_va
                                     + xbox_GetMemoryOffset());
        if (!fence_readable(dev + g_frame_counters[i].counter_off, 4))
            continue;
        *(volatile uint32_t *)((uintptr_t)(dev + g_frame_counters[i].counter_off)
                               + xbox_GetMemoryOffset()) += 1;
    }
}

static void fence_mirrors_tick(void)
{
    /* RECOMP_FENCE_MIRROR=0: leave the fence block to the pushbuffer
     * executor, which writes BACK_END_WRITE_SEMAPHORE_RELEASE values into it
     * when it reaches them. Mirroring PUT on top of that would answer every
     * fence "done" before the work behind it had been read -- which is what
     * let JSRF rewrite its dynamic buffers under the renderer. */
    /* Off by default whenever the executor is running (RECOMP_PB_EXEC, on
     * unless =0): it writes the real semaphores. On for a run without it,
     * where nothing else would ever complete a fence. */
    if (!(sw_given(SW_RECOMP_FENCE_MIRROR) ? sw_int(SW_RECOMP_FENCE_MIRROR)
                                           : sw_int(SW_RECOMP_PB_EXEC) == 0))
        return;
    for (int i = 0; i < g_fence_mirror_count; i++) {
        uint32_t dev, get_ptr;

        if (!fence_readable(g_fence_mirrors[i].device_ptr_va, 4))
            continue;
        dev = *(volatile uint32_t *)((uintptr_t)g_fence_mirrors[i].device_ptr_va
                                     + xbox_GetMemoryOffset());
        if (!fence_readable(dev + g_fence_mirrors[i].get_ptr_off, 4)
                || !fence_readable(dev + g_fence_mirrors[i].put_off, 4))
            continue;
        get_ptr = *(volatile uint32_t *)((uintptr_t)(dev + g_fence_mirrors[i].get_ptr_off)
                                         + xbox_GetMemoryOffset());
        if (!fence_readable(get_ptr, 4))
            continue;
        {
            volatile uint32_t *fence =
                (volatile uint32_t *)((uintptr_t)get_ptr + xbox_GetMemoryOffset());
            uint32_t put =
                *(volatile uint32_t *)((uintptr_t)(dev + g_fence_mirrors[i].put_off)
                                       + xbox_GetMemoryOffset());
            /* RECOMP_PB_SEMLOG=1: where the block is and what is in it,
             * so the semaphore offsets the executor logs can be matched
             * against it. Once a second. */
            { static DWORD last;
              if (sw_given(SW_RECOMP_PB_SEMLOG) && GetTickCount() - last > 1000) { int k; last = GetTickCount();
                  recomp_log_i(RL_INFO, SEM, " fence block at VA 0x%08X (dev 0x%08X put 0x%08X):", get_ptr, dev, put);
                  for (k = 0; k < 24; k++) recomp_log_more(" %08X", fence[k]);
                  recomp_log_more("\n"); } }
            if (*fence != put)
                *fence = put;
        }
    }
}

static int s_nv2a_trace = 0;

void nv2a_device_set_trace(int on)
{
    s_nv2a_trace = on;
}

/* The display framebuffer, as reported by AvSetDisplayMode. Checksummed once a
 * second so a run can answer the only question that matters before building a
 * presenter: is the guest putting pixels anywhere at all, and do they change
 * from frame to frame. */
static uint32_t s_fb_va, s_fb_pitch, s_fb_height = 480;

void xbox_SetDisplayFramebuffer(uint32_t fb_va, uint32_t pitch)
{
    s_fb_va = fb_va;
    s_fb_pitch = pitch;
}

/* Where the title last said its framebuffer is, for anything that wants to read
 * guest pixels directly. There was only a setter, so every such reader carried
 * its own hardcoded address instead -- and a title that moves its framebuffer
 * (which is most of them, once it owns one) left that constant pointing at
 * uninitialised memory. A dump taken there is not empty, it is noise, which
 * reads as "the title drew garbage" rather than "you read the wrong page".
 *
 * This is the resolved address, not the physical one AvSetDisplayMode states:
 * the caller resolves before storing, because a physical framebuffer address
 * read directly lands in the loaded image. Getting that wrong is the same bug
 * twice over -- once in the probe below, once in a caller of this. */
uint32_t xbox_GetDisplayFramebuffer(uint32_t *pitch)
{
    if (pitch)
        *pitch = s_fb_pitch;
    return s_fb_va;
}

static void framebuffer_probe_tick(void)
{
    static DWORD last_ms;
    static uint32_t last_sum;
    DWORD now = GetTickCount();
    uint32_t sum = 0, nonzero = 0, i, n;
    const uint32_t *p;

    if (!s_nv2a_trace || !s_fb_va || !s_fb_pitch)
        return;
    if (last_ms && (now - last_ms) < 1000)
        return;
    last_ms = now;
    if ((size_t)s_fb_va + s_fb_pitch * s_fb_height > xbox_GetMappedSize())
        return;
    p = (const uint32_t *)((uintptr_t)s_fb_va + xbox_GetMemoryOffset());
    n = (s_fb_pitch * s_fb_height) / 4;
    for (i = 0; i < n; i++) {
        sum = sum * 33u + p[i];
        if (p[i]) nonzero++;
    }
    recomp_log_i(RL_INFO, FB, " 0x%08X sum=%08X nonzero=%u/%u %s\n",
            s_fb_va, sum, nonzero, n,
            sum != last_sum ? "CHANGED" : "same");
    last_sum = sum;
}

static DWORD WINAPI nv2a_ack_thread(LPVOID param)
{
    volatile uint32_t *regs = (volatile uint32_t *)param;
    const int queued = nv2a_queue_on();
    if (queued) {
        extern void nv2a_pb_scan_keep_get(volatile uint32_t *get);
        nv2a_pb_scan_keep_get((volatile uint32_t *)((char *)regs + NV2A_USER_DMA_GET));
    }
    while (!InterlockedCompareExchange(&g_nv2a_ack_stop, 0, 0)) {
        for (size_t i = 0; i < sizeof(NV2A_ACK) / sizeof(NV2A_ACK[0]); i++) {
            /* With the queue on, xbox_Nv2aRegisterWritten owns the flush.
             * Even polling the word races its clear. Clearing it here first
             * could also make the guest skip the fence before reading GET. */
            if (queued && NV2A_ACK[i].offset == NV2A_PFB_WBC)
                continue;
            volatile uint32_t *r =
                (volatile uint32_t *)((char *)regs + NV2A_ACK[i].offset);
            uint32_t mask = NV2A_ACK[i].busy_mask;
            if (*r & mask) {
                __atomic_fetch_and(r, ~mask, __ATOMIC_SEQ_CST);
            }
        }
        for (size_t i = 0; i < sizeof(NV2A_IDLE) / sizeof(NV2A_IDLE[0]); i++) {
            volatile uint32_t *r =
                (volatile uint32_t *)((char *)regs + NV2A_IDLE[i].offset);
            if ((*r & NV2A_IDLE[i].idle_mask) != NV2A_IDLE[i].idle_mask) {
                *r |= NV2A_IDLE[i].idle_mask;
            }
        }
        {
            volatile uint32_t *put =
                (volatile uint32_t *)((char *)regs + NV2A_USER_DMA_PUT);
            volatile uint32_t *get =
                (volatile uint32_t *)((char *)regs + NV2A_USER_DMA_GET);
            /* With the queue on and the pushbuffer walked, the walk below
             * sets GET, once it has read up to it. */
            if (*get != *put && !(queued && s_nv2a_trace)) {
                *get = *put;
            }
        }
        fence_mirrors_tick();
        counter_mirrors_tick();
        frame_counters_tick();
        framebuffer_probe_tick();

        /* Which framebuffer the display would be scanning out.
         *
         * PCRTC_START holds the address the CRTC reads pixels from, so
         * whatever the title last set there is the frame it believes is on
         * screen. Nothing here scans out, so this is the one place that says
         * whether the guest is producing an image at all -- and where it is.
         * Gated, because it is a bring-up question, not a runtime one. */
        if (s_nv2a_trace) {
            /* Is the title submitting GPU work at all? PUT is where the
             * title's pushbuffer writer has got to; if it never moves, nothing
             * is being drawn and the missing piece is upstream of the GPU. */
            static DWORD  last_put_ms;
            static uint32_t last_put;
            DWORD now_ms = GetTickCount();
            uint32_t put = *(volatile uint32_t *)((char *)regs + NV2A_USER_DMA_PUT);
            if (put != last_put || (now_ms - last_put_ms) > 2000) {
                int idle = put == last_put, reported = 0;
                /* Survey the segment the title just submitted, once. */
                {
                    extern uint32_t nv2a_pb_scan(uint32_t, uint32_t);
                    extern void nv2a_pb_scan_report(void);
                    static struct report_window gpu = REPORT_WINDOW(REPORT_NORMAL_MS, REPORT_UPTIME);

                    /* DMA_PUT holds a PHYSICAL address -- Xbox D3D writes
                     * `VA & 0x0FFFFFFF` and reads the GPU's position back as
                     * `GET | 0x80000000`. nv2a_pb_scan reads guest VAs, so
                     * handing it the raw register value pointed it at low
                     * memory: for the Xbox Dashboard, whose pushbuffer is at
                     * 0x80001000, PUT reads 0x1000 and the survey walked the
                     * fake TIB. It reported a plausible-looking inventory of
                     * nothing, which is worse than reporting none -- the
                     * conclusion drawn was "the title submits no methods"
                     * while it was submitting them the whole time.
                     *
                     * The contiguous window IS the physical-address view, so
                     * OR-ing its base is the documented round trip, not a
                     * guess. */
                    if (last_put && put > last_put) {
                        nv2a_pb_scan(XBOX_CONTIG_BASE | (last_put & 0x0FFFFFFFu),
                                     XBOX_CONTIG_BASE | (put      & 0x0FFFFFFFu));
                        s_queue.walks++;
                        s_queue.bytes += put - last_put;
                        if (put - last_put > s_queue.most) s_queue.most = put - last_put;
                    } else if (last_put && put < last_put) {
                        /* The ring wrapped: PUT went back to its start.
                         * The tail from the old PUT to the jump used to be
                         * skipped outright, and with it whatever the title
                         * had written there -- at worst the fence it was
                         * about to wait on. Walk the tail up to the jump,
                         * then from the jump's target to the new PUT.
                         *
                         * Up to the jump however far it is: the tail is as
                         * long as the title got ahead of the walk, which with
                         * RECOMP_NV2A_QUEUE can be most of the ring. Walking
                         * at most 128 KB of it, as this did, left the rest
                         * unread -- the fence D3D then slept on among it --
                         * and the game froze. nv2a_pb_scan bounds a walk
                         * itself. */
                        uint32_t from = XBOX_CONTIG_BASE | (last_put & 0x0FFFFFFFu);
                        uint32_t to   = XBOX_CONTIG_BASE | (put      & 0x0FFFFFFFu);
                        uint32_t j = nv2a_pb_scan(from, UINT32_MAX);
                        if (j) {
                            j = XBOX_CONTIG_BASE | (j & 0x0FFFFFFFu);
                            if (j < to) nv2a_pb_scan(j, to);
                        }
                        s_queue.wraps++;
                    }
                    /* Periodic, because what the title submits at init is not
                     * what it submits once it is drawing a menu, and the
                     * question the survey answers is about the latter. */
                    if (recomp_report_due(&gpu, recomp_report_at32(&gpu, now_ms))) {
                        nv2a_pb_scan_report();
                        if (queued) nv2a_queue_report();
                        reported = 1;
                    }
                }
                last_put = put; last_put_ms = now_ms;
                /* Read up to here: the room behind it is D3D's again. */
                if (queued)
                    *(volatile uint32_t *)((char *)regs + NV2A_USER_DMA_GET) = put;
                /* GET as well as PUT. A title that stops submitting has either
                 * finished or is spinning on the GPU catching up, and only GET
                 * tells those apart -- D3D waits for GET to reach PUT before it
                 * reuses the buffer, so GET stuck behind PUT is the shape of a
                 * pushbuffer-full hang. Also show the same pair as the Xbox
                 * Dashboard reads them: its D3D holds a register-block pointer
                 * in its device struct rather than assuming 0xFD800000, and
                 * mirroring the wrong block leaves it spinning on a GET that
                 * never moves.
                 *
                 * Not at every kick: a title kicks a couple of thousand times
                 * a second, and one line each was 97% of a player's log (145
                 * of 150 MB in twenty minutes) and a formatted write on the
                 * GPU's own thread every time. Now with the periodic report,
                 * when nothing has been submitted for two seconds (the case
                 * the pair is for), or at every kick with RECOMP_NV2A_TRACE. */
                {
                    uint32_t g = *(volatile uint32_t *)
                                 ((char *)regs + NV2A_USER_DMA_GET);
                    if (sw_given(SW_RECOMP_NV2A_TRACE) || idle || reported) {
                        recomp_log_i(RL_INFO, NV2A, " DMA_PUT = 0x%08X  DMA_GET = "
                                "0x%08X%s\n", put, g,
                                g == put ? "" : "  (GPU behind)");
                    }
                }
            }
        }
        if (s_nv2a_trace) {
            static uint32_t last_start = 0xFFFFFFFFu;
            uint32_t start = *(volatile uint32_t *)((char *)regs + 0x600800);
            if (start != last_start) {
                last_start = start;
                recomp_log_i(RL_INFO, NV2A, " PCRTC_START = 0x%08X\n", start);
            }
        }

        for (size_t i = 0; i < sizeof(MCPX_COUNTERS) / sizeof(MCPX_COUNTERS[0]); i++) {
            volatile uint32_t *c = (volatile uint32_t *)
                xbox_McpxPlainAt(XBOX_MCPX_BASE + MCPX_COUNTERS[i], sizeof *c);
            if (c) *c += 1;
        }

        /* Yield -- or actually sleep, on a host with fewer cores than the
         * runtime has busy threads. RECOMP_ACK_SLEEP_US=<n> (default 200 on
         * POSIX) keeps this thread from eating a whole core; the pushbuffer
         * ack latency it adds is well under a frame. */
        {
            const int us = sw_int(SW_RECOMP_ACK_SLEEP_US);   /* 200 unless set */
            if (us > 0) {
                if (kick_on() && s_hurry) sched_yield();
                else if (kick_on()) nv2a_ack_wait(us);
                else { struct timespec ts = { 0, (long)us * 1000L }; nanosleep(&ts, NULL); }
            }
            else Sleep(0);
        }
    }
    return 0;
}

int xbox_Nv2aAckStart(void)
{
    g_nv2a_ack_stop = 0;
#if defined(_WIN32)
    nv2a_kick_open();
#endif
    g_nv2a_ack_thread = CreateThread(NULL, 0, nv2a_ack_thread,
                                     xbox_GetNv2aMemory(), 0, NULL);
    if (g_nv2a_ack_thread) {
        recomp_log_text(RL_INFO, NV2A, "  NV2A busy-bit ack: %zu register(s) acknowledged\n",
                sizeof(NV2A_ACK) / sizeof(NV2A_ACK[0]));
    }
    return g_nv2a_ack_thread != NULL;
}

void xbox_Nv2aAckStop(void)
{
    if (g_nv2a_ack_thread) {
        InterlockedExchange(&g_nv2a_ack_stop, 1);
        WaitForSingleObject(g_nv2a_ack_thread, 1000);
        CloseHandle(g_nv2a_ack_thread);
        g_nv2a_ack_thread = NULL;
    }
}
