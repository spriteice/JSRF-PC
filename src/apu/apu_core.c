/*
 * MCPX APU Core - Standalone extraction from xemu
 *
 * Copyright (c) 2012 espes
 * Copyright (c) 2018-2019 Jannik Vogel
 * Copyright (c) 2019-2025 Matt Borgerson
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2 of the License, or (at your option) any later version.
 *
 * This library is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public
 * License along with this library; if not, see <http://www.gnu.org/licenses/>.
 */

#include "apu_state.h"
#include "platform/mmio_word.h"
#include "platform/switches.h"
#include <stdlib.h>
#include <string.h>
#include "apu.h"
#include "apu_xaudio2.h"
#include "fpconv.h"
#include "platform/recomp_log.h"
#include "apu_core.h"
#include "apu_mixer.h"
#include "apu_output.h"
#include "apu_pacing.h"

/* ============================================================
 * Globals
 * ============================================================ */

uint8_t *g_apu_ram_ptr = NULL;
/* RECOMP_APU_WINDOW_ALL=1 sends every physical read back through the
 * contiguous window, the way it worked before the two routes were told
 * apart -- for comparing the two on one run. */
int g_apu_window_only = 0;

static MCPXAPUState *g_state = NULL;

/* The APU port/main.c starts (mcpx_apu_init_standalone), whose registers
 * kernel_mmio.c sends it, and whose state the reports print. */
MCPXAPUState *g_apu_state = NULL;

struct McpxApuDebug g_dbg;
struct McpxApuDebug g_dbg_cache;
int g_dbg_voice_monitor = -1;
uint64_t g_dbg_muted_voices[4] = { 0 };

/* ============================================================
 * Interrupt status and the timer's interrupt-line query
 * ============================================================ */

/* Notifications latch until acknowledged. A front-end trap is a level,
 * present for exactly the TRAPPED mode (HALTED shares one of its bits).
 * Derive the summary from the enabled sources on every read and timer
 * poll so an acknowledgement or enable change cannot leave a stale IRQ. */
static uint32_t apu_interrupt_status(MCPXAPUState *d)
{
    uint32_t mode = qatomic_read(&d->regs[NV_PAPU_FECTL]) & NV_PAPU_FECTL_FEMETHMODE;
    uint32_t ien = qatomic_read(&d->regs[NV_PAPU_IEN]);
    uint32_t status = qatomic_read(&d->regs[NV_PAPU_ISTS]) & ~NV_PAPU_ISTS_GINTSTS;
    if (mode == NV_PAPU_FECTL_FEMETHMODE_TRAPPED)
        status |= NV_PAPU_ISTS_FETINTSTS;
    if ((ien & NV_PAPU_ISTS_GINTSTS) && (ien & status))
        status |= NV_PAPU_ISTS_GINTSTS;
    return status;
}

/* The timer thread delivers vector 5. DirectSound uses that ISR to
 * retire voices and refill streaming buffers. */
int mcpx_apu_irq_pending(MCPXAPUState *d)
{
    return d && (apu_interrupt_status(d) & NV_PAPU_ISTS_GINTSTS);
}

/* One line of APU state for whoever is diagnosing a stall, in a form that
 * needs none of this file's types: written whole to f, after prefix, by one
 * fprintf, so no caller's buffer can cut it short (the reports' 256 and 320
 * bytes once cut every one at 255 or 319 characters, losing the voice counts
 * at its end) and another thread's line can't land inside it. IEN and ISTS
 * say whether the hardware is asking for its interrupt and whether the title
 * has enabled the source; the two counters say whether there was ever
 * anything to ask about. */
/* The music watchdog's highest count in the last ten seconds, for the line
 * below (row 12b's check 10, the log check's L5): the sound library's
 * watchdog count at +0x68 of each ADX handle, which stops the music at 300
 * (known bug 6), given by port/overrides/sound.c's hook each time the check
 * runs. Kept by the second in ten slots, so whichever report prints the line
 * gets the last ten seconds. A slot's second starts far in the past, so
 * one never filled is never in the last ten. */
static struct { int64_t sec; int peak; } s_watchdog[10] = {
    { -100, 0 }, { -100, 0 }, { -100, 0 }, { -100, 0 }, { -100, 0 },
    { -100, 0 }, { -100, 0 }, { -100, 0 }, { -100, 0 }, { -100, 0 },
};
void mcpx_apu_music_watchdog(int count);
void mcpx_apu_music_watchdog(int count)
{
    int64_t sec = qemu_clock_get_ms(QEMU_CLOCK_REALTIME) / 1000;
    int k = (int)(sec % 10);
    if (__atomic_load_n(&s_watchdog[k].sec, __ATOMIC_RELAXED) != sec) {
        __atomic_store_n(&s_watchdog[k].peak, count, __ATOMIC_RELAXED);
        __atomic_store_n(&s_watchdog[k].sec, sec, __ATOMIC_RELAXED);
    } else if (count > __atomic_load_n(&s_watchdog[k].peak, __ATOMIC_RELAXED)) {
        __atomic_store_n(&s_watchdog[k].peak, count, __ATOMIC_RELAXED);
    }
}
/* Whether the check ran in the last ten seconds, and its highest count. */
static int music_watchdog_peak(int *peak)
{
    int64_t sec = qemu_clock_get_ms(QEMU_CLOCK_REALTIME) / 1000;
    int k, ran = 0;
    for (k = 0; k < 10; k++) {
        int p = __atomic_load_n(&s_watchdog[k].peak, __ATOMIC_RELAXED);
        if (sec - __atomic_load_n(&s_watchdog[k].sec, __ATOMIC_RELAXED) >= 10) continue;
        if (!ran || p > *peak) *peak = p;
        ran = 1;
    }
    return ran;
}

void mcpx_apu_debug_print(const char *group, const char *prefix);
void mcpx_apu_debug_print(const char *group, const char *prefix)
{
    extern MCPXAPUState *g_apu_state;
    extern unsigned long g_apu_notifies, g_apu_voice_offs;
    extern unsigned g_apu_fe_on, g_apu_fe_off, g_apu_fe_total;
    extern unsigned long g_apu_seg_done, g_apu_notify_ssl, g_apu_notify_persist;
    extern unsigned long g_apu_voices_seen, g_apu_stream_voices, g_apu_voices_paused;
    MCPXAPUState *d = g_apu_state;
    char watchdog[48];
    int peak = 0, xcnt;
    uint32_t fectl, mode;
    if (!d) { recomp_log_text(RL_INFO, APU, "%sno APU\n", prefix); return; }
    /* The front end's mode is a field, not flags: TRAPPED (0xE0) holds
     * HALTED's bit (0x80). And a trapped front end leaves the pipeline
     * running, as the frame loop below runs it. */
    xcnt = (int)GET_MASK(qatomic_read(&d->regs[NV_PAPU_SECTL]), NV_PAPU_SECTL_XCNTMODE);
    fectl = qatomic_read(&d->regs[NV_PAPU_FECTL]);
    mode = fectl & NV_PAPU_FECTL_FEMETHMODE;
    if (music_watchdog_peak(&peak)) snprintf(watchdog, sizeof watchdog, "at most %d", peak);
    else snprintf(watchdog, sizeof watchdog, "not run");
    unsigned voice_on = qatomic_read(&g_apu_fe_on);
    unsigned voice_off = qatomic_read(&g_apu_fe_off);
    unsigned methods = qatomic_read(&g_apu_fe_total);
    unsigned long notifications = qatomic_read(&g_apu_notifies);
    unsigned long stopped = qatomic_read(&g_apu_voice_offs);
    unsigned long segments = qatomic_read(&g_apu_seg_done);
    unsigned long ssl = qatomic_read(&g_apu_notify_ssl);
    unsigned long persist = qatomic_read(&g_apu_notify_persist);
    unsigned long voices = qatomic_read(&g_apu_voices_seen);
    unsigned long streaming = qatomic_read(&g_apu_stream_voices);
    unsigned long paused = qatomic_read(&g_apu_voices_paused);
    recomp_report_write(group, RC_VALUES(RC(voice_on, voice_on), RC(voice_off, voice_off),
                                  RC(methods, methods), RC(notifications, notifications),
                                  RC(stopped, stopped), RC(segments, segments), RC(ssl, ssl),
                                  RC(persist, persist), RC(voices, voices), RC(streaming, streaming),
                                  RC(paused, paused)), "",
            "%sSECTL=0x%08X(xcnt=%u) FECTL=0x%08X%s%s -> pipeline %s; "
            "IEN=0x%08X ISTS=0x%08X -- %lu notifications raised, %lu voices "
            "turned off; the music's watchdog %s in the last 10 s; "
            "the title has sent %u methods (%u VOICE_ON, "
            "%u VOICE_OFF); streaming: %lu segments finished, %lu SSL "
            "notifications, %lu persist notifications; voices processed "
            "%lu (%lu in stream format, %lu paused)\n",
            prefix,
            (unsigned)qatomic_read(&d->regs[NV_PAPU_SECTL]),
            (unsigned)GET_MASK(qatomic_read(&d->regs[NV_PAPU_SECTL]),
                               NV_PAPU_SECTL_XCNTMODE),
            (unsigned)fectl,
            mode == NV_PAPU_FECTL_FEMETHMODE_TRAPPED ? " TRAPPED" : "",
            mode == NV_PAPU_FECTL_FEMETHMODE_HALTED ? " HALTED" : "",
            (xcnt != NV_PAPU_SECTL_XCNTMODE_OFF
             && (mode == NV_PAPU_FECTL_FEMETHMODE_FREE_RUNNING
                 || mode == NV_PAPU_FECTL_FEMETHMODE_TRAPPED)) ? "RUNNING" : "STOPPED",
            (unsigned)qatomic_read(&d->regs[NV_PAPU_IEN]),
            (unsigned)apu_interrupt_status(d),
            notifications, stopped, watchdog, methods, voice_on, voice_off,
            segments, ssl, persist, voices, streaming, paused);
}

/* The kernel does not know the APU's types: a plain query on the global. */
int mcpx_apu_irq_pending_global(void)
{
    extern MCPXAPUState *g_apu_state;
    return mcpx_apu_irq_pending(g_apu_state);
}

/* ============================================================
 * MMIO Read / Write
 * ============================================================ */

/* Offsets in the main bank index d->regs by byte address. The PIO
 * region issues VP methods, except for its free-space word. */
#define APU_PIO_BASE 0x20000u
#define APU_WINDOW_END 0x30000u
uint64_t mcpx_apu_vp_read(void *opaque, hwaddr addr, unsigned int size);
void mcpx_apu_vp_write(void *opaque, hwaddr addr, uint64_t val, unsigned int size);
void mcpx_apu_vp_fedecparam_read(MCPXAPUState *d, uint32_t value);

enum apu_kind {
    APU_RW, APU_DECODE, APU_STATUS, APU_COUNTER, APU_CONTROL, APU_NOTIFY, APU_FIFO_SPACE
};
struct apu_register {
    uint32_t offset, mask;
    enum apu_kind kind;
};

static const struct apu_register apu_registers[] = {
    { NV_PAPU_ISTS,       ~(uint32_t)NV_PAPU_ISTS_GINTSTS, APU_STATUS },
    { NV_PAPU_IEN,        UINT32_MAX, APU_RW },
    { NV_PAPU_FECTL,      UINT32_MAX, APU_CONTROL },
    { NV_PAPU_SECTL,      UINT32_MAX, APU_CONTROL },
    { NV_PAPU_FEDECMETH,  0, APU_DECODE },
    { NV_PAPU_FEDECPARAM, 0, APU_DECODE },
    { NV_PAPU_FEMEMADDR,  UINT32_MAX, APU_RW },
    { NV_PAPU_FEMEMDATA,  UINT32_MAX, APU_NOTIFY },
    { NV_PAPU_XGSLIM,     UINT32_MAX, APU_COUNTER },
    { NV_PAPU_XGSCNT,     UINT32_MAX, APU_COUNTER },
    { APU_PIO_BASE + NV1BA0_PIO_FREE, 0, APU_FIFO_SPACE },
};

static const struct apu_register *apu_register_at(uint32_t offset)
{
    for (size_t i = 0; i < sizeof apu_registers / sizeof apu_registers[0]; i++)
        if (apu_registers[i].offset == offset)
            return &apu_registers[i];
    return NULL;
}

static uint32_t apu_read_word(void *opaque, uint32_t off)
{
    MCPXAPUState *d = opaque;
    if (off >= APU_WINDOW_END) return 0;
    if (off >= APU_PIO_BASE) return (uint32_t)mcpx_apu_vp_read(d, off - APU_PIO_BASE, 4);
    const struct apu_register *r = apu_register_at(off);
    if (r && r->kind == APU_STATUS)
        return apu_interrupt_status(d);
    if (r && r->kind == APU_DECODE) {
        /* The handler check also samples the voice word. Keep the same
         * lock order as the frame and guest control writes. */
        if (off == NV_PAPU_FEDECPARAM) qemu_mutex_lock(&d->lock);
        qemu_mutex_lock(&d->decode_lock);
        uint32_t value = qatomic_read(&d->regs[off]);
        if (off == NV_PAPU_FEDECPARAM)
            mcpx_apu_vp_fedecparam_read(d, value);
        qemu_mutex_unlock(&d->decode_lock);
        if (off == NV_PAPU_FEDECPARAM) qemu_mutex_unlock(&d->lock);
        return value;
    }
    return qatomic_read(&d->regs[off]);
}

void mcpx_apu_voice_owner(uint32_t voice, uint32_t owner)
{
    MCPXAPUState *d = g_apu_state;
    if (!d || voice >= MCPX_HW_MAX_VOICES) return;
    qemu_mutex_lock(&d->lock);
    if ((qatomic_read(&d->regs[NV_PAPU_FECTL]) & NV_PAPU_FECTL_FEMETHMODE) ==
            NV_PAPU_FECTL_FEMETHMODE_TRAPPED &&
        qatomic_read(&d->regs[NV_PAPU_FEDECMETH]) == SE2FE_IDLE_VOICE &&
        qatomic_read(&d->regs[NV_PAPU_FEDECPARAM]) == voice)
        recomp_log(RL_INFO, VOICE, " handler v=%u gen=%u owner=%08X\n",
                   voice, d->vp.generation[voice], owner);
    qemu_mutex_unlock(&d->lock);
}

static void apu_write_control(MCPXAPUState *d, uint32_t off, uint32_t bits, uint32_t lanes)
{
    /* The frame thread tests pause_requested and waits under this lock.
     * Publish the change and wake it in the same critical section. */
    qemu_mutex_lock(&d->lock);
    qemu_mutex_lock(&d->decode_lock);
    uint32_t before = qatomic_read(&d->regs[NV_PAPU_SECTL]);
    uint32_t value = mmio_replace(&d->regs[off], bits, lanes);
    qemu_mutex_unlock(&d->decode_lock);
    uint32_t sectl = off == NV_PAPU_SECTL ? value : before;
    if (off == NV_PAPU_SECTL && sw_given(SW_RECOMP_APU_STATS)) {
        bool was_on = (before & NV_PAPU_SECTL_XCNTMODE) != 0;
        bool is_on = (sectl & NV_PAPU_SECTL_XCNTMODE) != 0;
        if (was_on && !is_on) d->sequencer_stats.stops++;
        if (!was_on && is_on) d->sequencer_stats.starts++;
    }
    uint32_t fectl = qatomic_read(&d->regs[NV_PAPU_FECTL]);
    uint32_t mode = fectl & NV_PAPU_FECTL_FEMETHMODE;
    if (off == NV_PAPU_FECTL && mode == NV_PAPU_FECTL_FEMETHMODE_FREE_RUNNING)
        mcpx_apu_vp_drain(d);
    if (d->pause_requested &&
        (sectl & NV_PAPU_SECTL_XCNTMODE) != NV_PAPU_SECTL_XCNTMODE_OFF &&
        (mode == NV_PAPU_FECTL_FEMETHMODE_FREE_RUNNING ||
         mode == NV_PAPU_FECTL_FEMETHMODE_TRAPPED)) {
        d->pause_requested = false;
        recomp_log(RL_INFO, APU, " started by the title (SECTL=%08X FECTL=%08X)\n", sectl, fectl);
    }
    qemu_cond_broadcast(&d->cond);
    qemu_mutex_unlock(&d->lock);
}

static void apu_write_word(void *opaque, uint32_t off, uint32_t bits, uint32_t lanes)
{
    MCPXAPUState *d = opaque;
    if (off >= APU_WINDOW_END) return;
    const struct apu_register *r = apu_register_at(off);
    if (!r && off >= APU_PIO_BASE) {
        mcpx_apu_vp_write(d, off - APU_PIO_BASE, bits, 4);
        return;
    }
    /* Trace guest programming separately from frame-driven updates. */
    if ((off == NV_PAPU_XGSLIM || off == NV_PAPU_XGSCNT) && sw_given(SW_RECOMP_APU_STATS)) {
        static unsigned writes[2];
        unsigned *count = &writes[off == NV_PAPU_XGSCNT];
        if (__atomic_fetch_add(count, 1, __ATOMIC_RELAXED) < 4)
            recomp_log(RL_INFO, APU, " sequencer write 0x%04X data 0x%08X mask 0x%08X SECTL 0x%08X\n",
                       off, bits, lanes, qatomic_read(&d->regs[NV_PAPU_SECTL]));
    }
    if (r) lanes &= r->mask;
    switch (r ? r->kind : APU_RW) {
    case APU_DECODE:
    case APU_FIFO_SPACE:
        return;
    case APU_COUNTER:
        /* Serialize guest resets and limit changes with a whole VP step. */
        qemu_mutex_lock(&d->lock);
        mmio_replace(&d->regs[off], bits, lanes);
        if (off == NV_PAPU_XGSCNT && sw_given(SW_RECOMP_APU_STATS))
            d->sequencer_stats.count_writes++;
        qemu_mutex_unlock(&d->lock);
        return;
    case APU_STATUS:
        qatomic_and(&d->regs[off], ~(bits & lanes));
        qemu_cond_broadcast(&d->cond);
        return;
    case APU_CONTROL:
        apu_write_control(d, off, bits, lanes);
        return;
    case APU_NOTIFY: {
        /* DirectSound's completion write targets guest RAM. */
        uint32_t data = mmio_replace(&d->regs[off], bits, lanes);
        stl_le_phys(address_space_memory, qatomic_read(&d->regs[NV_PAPU_FEMEMADDR]), data);
        return;
    }
    case APU_RW:
        mmio_replace(&d->regs[off], bits, lanes);
        return;
    }
}

/* ============================================================
 * Public API: Init / Shutdown
 * ============================================================ */

static void start_output(MCPXAPUState *d)
{
    /* Init monitor (waveOut output) */
    Error *local_err = NULL;
    mcpx_apu_monitor_init(d, &local_err);
    if (local_err) {
        warn_reportf_err(local_err, "mcpx_apu_monitor_init failed: ");
    }

    /* Start background frame thread */
    qemu_thread_create(&d->apu_thread, "mcpx.apu_thread",
                       mcpx_apu_frame_thread, d, QEMU_THREAD_JOINABLE);
#if defined(_WIN32)
    /* It makes the sound the device plays, a millisecond or so at a time
     * (throttle), and sleeps in between: above the game's own threads, so
     * that a busy moment delays the picture rather than the music (SDL's
     * device thread, which takes what it makes, is at TIME_CRITICAL
     * already). */
    SetThreadPriority(d->apu_thread.thread, THREAD_PRIORITY_HIGHEST);
#endif
}

MCPXAPUState *mcpx_apu_init_standalone(uint8_t *ram_ptr)
{
    MCPXAPUState *d = (MCPXAPUState *)calloc(1, sizeof(MCPXAPUState));
    if (!d) {
        recomp_log(RL_ERROR, APU, " Failed to allocate MCPXAPUState\n");
        return NULL;
    }

    g_apu_ram_ptr = ram_ptr;
    g_apu_window_only = sw_given(SW_RECOMP_APU_WINDOW_ALL);
    g_state = d;
    d->ram_ptr = ram_ptr;

    d->exiting = false;
    d->is_idle = false;
    d->pause_requested = true;

    qemu_mutex_init(&d->lock);
    qemu_mutex_lock(&d->lock);
    qemu_cond_init(&d->cond);
    qemu_cond_init(&d->idle_cond);

    /* Init VP (voice processor) */
    mcpx_apu_vp_init(d);

    /* Init DSP (GP/EP - stubbed) */
    mcpx_apu_dsp_init(d);

    /* Init software mixer for DirectSound bridge */
    apu_mixer_init();

    start_output(d);
    mcpx_apu_wait_for_idle(d);
    /* On hosts without MMIO trapping nothing will ever resume the APU from
     * the register path, and a paused frame thread cannot answer the DSP
     * doorbell. Run it from the start unless a trap-capable host says not to. */
    if (!sw_given(SW_RECOMP_APU_START_PAUSED))
        mcpx_apu_resume(d);
    qemu_mutex_unlock(&d->lock);

    recomp_log(RL_INFO, APU, " MCPX APU initialized (standalone)\n");
    recomp_log(RL_INFO, APU, "   RAM pointer: %p\n", (void *)ram_ptr);
    recomp_log(RL_INFO, APU, "   MMIO base: 0xFE800000 (512KB)\n");
    recomp_log(RL_INFO, APU, "   VP: %d max voices, %d samples/frame\n",
            MCPX_HW_MAX_VOICES, NUM_SAMPLES_PER_FRAME);
    return d;
}

static void stop_output(MCPXAPUState *d)
{
    if (!d) return;
    qemu_mutex_lock(&d->lock);
    if (qatomic_read(&d->exiting)) {
        qemu_mutex_unlock(&d->lock);
        return;
    }
    qatomic_set(&d->exiting, true);
    qemu_cond_broadcast(&d->cond);
    qemu_mutex_unlock(&d->lock);
    qemu_thread_join(&d->apu_thread);
    mcpx_apu_monitor_finalize(d);
    mcpx_apu_capture_end();
}

void mcpx_apu_stop_output(void)
{
    stop_output(g_state);
}

void mcpx_apu_restore_output(void)
{
    MCPXAPUState *d = g_state;
    if (!d || !qatomic_read(&d->exiting)) return;
    qemu_mutex_lock(&d->lock);
    qatomic_set(&d->exiting, false);
    d->next_frame_thirds = 0;
    start_output(d);
    qemu_mutex_unlock(&d->lock);
}

void mcpx_apu_shutdown(MCPXAPUState *d)
{
    if (!d) return;
    stop_output(d);
    mcpx_apu_vp_finalize(d);
    free(d->gp.dsp);
    free(d->ep.dsp);
    qemu_cond_destroy(&d->idle_cond);
    qemu_cond_destroy(&d->cond);
    qemu_mutex_destroy(&d->lock);
    if (g_apu_state == d) g_apu_state = NULL;
    free(d);
    g_state = NULL;
    recomp_log(RL_INFO, APU, " Shutdown complete\n");
}

/* The frame thread woken, if the APU is running, under its lock: the
 * mixer's call when it starts a voice (apu_mixer_play). The frame thread
 * takes the APU lock before the mixer lock, so the mixer calls this after
 * giving its own up. */
void mcpx_apu_wake(void)
{
    if (g_state) {
        qemu_mutex_lock(&g_state->lock);
        mcpx_apu_resume(g_state);
        qemu_mutex_unlock(&g_state->lock);
    }
}

/* Public MMIO offsets are relative to 0xFE800000. */
uint64_t mcpx_apu_mmio_read(MCPXAPUState *d, uint64_t addr, unsigned int size)
{
    if (!d || addr >= APU_WINDOW_END) return 0;
    return mmio_load(d, (uint32_t)addr, size, apu_read_word);
}

void mcpx_apu_mmio_write(MCPXAPUState *d, uint64_t addr, uint64_t val, unsigned int size)
{
    if (d && addr < APU_WINDOW_END)
        mmio_store(d, (uint32_t)addr, (uint32_t)val, size, apu_write_word);
}

