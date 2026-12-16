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
 * IRQ handling (stubbed - no PCI bus in standalone)
 * ============================================================ */

static void update_irq(MCPXAPUState *d)
{
    if (d->regs[NV_PAPU_FECTL] & NV_PAPU_FECTL_FEMETHMODE_TRAPPED) {
        qatomic_or(&d->regs[NV_PAPU_ISTS], NV_PAPU_ISTS_FETINTSTS);
    }
    if ((d->regs[NV_PAPU_IEN] & NV_PAPU_ISTS_GINTSTS) &&
        ((d->regs[NV_PAPU_ISTS] & ~NV_PAPU_ISTS_GINTSTS) &
         d->regs[NV_PAPU_IEN])) {
        qatomic_or(&d->regs[NV_PAPU_ISTS], NV_PAPU_ISTS_GINTSTS);
        /* In standalone mode we don't raise a PCI IRQ; the game's kernel
         * stub will poll ISTS directly or we'll signal via a flag. */
        pci_irq_assert(PCI_DEVICE(d));
    } else {
        qatomic_and(&d->regs[NV_PAPU_ISTS], ~NV_PAPU_ISTS_GINTSTS);
        pci_irq_deassert(PCI_DEVICE(d));
    }
}

/* Is the APU asking for its interrupt line?
 *
 * Asked by the kernel's timer thread once a millisecond, which is what
 * delivers it: the standalone build has no PCI bus, pci_irq_assert() is a
 * no-op, and until now nothing ever called the routine DirectSound connects
 * to vector 5. DirectSound retires voices, clears its "stop pending" flags
 * and refills streaming buffers from that ISR, so without it the title's
 * main thread spins forever waiting for a voice to retire (pressing Start on
 * the title screen), the ADX streamer never learns a buffer was consumed
 * (music decays to silence), and its retry loop hammers the CRT heap lock.
 *
 * Same gate as update_irq(): the global enable, and at least one enabled
 * source pending. GINTSTS is set here for the ISR to find, exactly as the
 * hardware would present it. */
int mcpx_apu_irq_pending(MCPXAPUState *d)
{
    uint32_t ien, ists;
    if (!d) return 0;

    /* A trapped front end asserts its interrupt for as long as it is trapped.
     *
     * update_irq() sets FETINTSTS from FECTL, but update_irq only runs when a
     * register is written. So when the title puts the front end into TRAPPED
     * mode and then waits for the interrupt that says so, nothing ever writes
     * a register again, ISTS stays zero, no interrupt is raised, the driver
     * never services the trap, and the front end stays trapped forever. The
     * measurement that found it: FECTL reading TRAPPED HALTED with ISTS
     * exactly zero, the whole voice pipeline stopped, not one buffer segment
     * finished in a hundred seconds -- and a DirectSound thread spinning on a
     * voice stop that only that interrupt could have retired.
     *
     * A level-triggered line is asserted by the condition, not by the edge
     * that created it. Re-derive it here, where the condition is actually
     * being asked about. */
    if (qatomic_read(&d->regs[NV_PAPU_FECTL]) & NV_PAPU_FECTL_FEMETHMODE_TRAPPED)
        qatomic_or(&d->regs[NV_PAPU_ISTS], NV_PAPU_ISTS_FETINTSTS);

    ien  = qatomic_read(&d->regs[NV_PAPU_IEN]);
    ists = qatomic_read(&d->regs[NV_PAPU_ISTS]);
    if (!(ien & NV_PAPU_ISTS_GINTSTS)) return 0;
    if (!(ists & ~NV_PAPU_ISTS_GINTSTS & ien)) return 0;
    qatomic_or(&d->regs[NV_PAPU_ISTS], NV_PAPU_ISTS_GINTSTS);
    return 1;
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
    unsigned voice_on = g_apu_fe_on, voice_off = g_apu_fe_off, methods = g_apu_fe_total;
    unsigned long notifications = g_apu_notifies, stopped = g_apu_voice_offs;
    unsigned long segments = g_apu_seg_done, ssl = g_apu_notify_ssl, persist = g_apu_notify_persist;
    unsigned long voices = g_apu_voices_seen, streaming = g_apu_stream_voices, paused = g_apu_voices_paused;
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
            (unsigned)qatomic_read(&d->regs[NV_PAPU_ISTS]),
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

uint64_t mcpx_apu_read(void *opaque, hwaddr addr, unsigned int size)
{
    MCPXAPUState *d = (MCPXAPUState *)opaque;
    uint64_t r = 0;

    switch (addr) {
    case NV_PAPU_XGSCNT:
        r = (uint64_t)(qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) / 100);
        break;
    default:
        if (addr < 0x20000) {
            r = qatomic_read(&d->regs[addr]);
        }
        /* The title's handler reading the trap's voice (apu_vp.c, G1). */
        if (addr == NV_PAPU_FEDECPARAM) {
            extern void mcpx_apu_vp_fedecparam_read(MCPXAPUState *d, uint32_t value);
            mcpx_apu_vp_fedecparam_read(d, (uint32_t)r);
        }
        break;
    }

    /* Uncomment for register tracing:
     * recomp_log(RL_INFO, APU, " read  [0x%05llX] size=%u -> 0x%08llX\n",
     *         (unsigned long long)addr, size, (unsigned long long)r);
     */
    (void)size;
    return r;
}

void mcpx_apu_write(void *opaque, hwaddr addr, uint64_t val,
                     unsigned int size)
{
    MCPXAPUState *d = (MCPXAPUState *)opaque;

    /* Uncomment for register tracing:
     * recomp_log(RL_INFO, APU, " write [0x%05llX] size=%u <- 0x%08llX\n",
     *         (unsigned long long)addr, size, (unsigned long long)val);
     */
    (void)size;

    switch (addr) {
    case NV_PAPU_ISTS:
        qatomic_and(&d->regs[NV_PAPU_ISTS], ~(uint32_t)val);
        update_irq(d);
        qemu_cond_broadcast(&d->cond);
        break;
    case NV_PAPU_FECTL:
    case NV_PAPU_SECTL:
        qatomic_set(&d->regs[addr], (uint32_t)val);
        /* Starting the APU has to start the frame thread.
         *
         * The thread idles on pause_requested, which init sets and only the
         * test tone ever cleared -- so a title that enabled the APU through
         * these registers got an APU that stayed asleep. Nothing then advanced
         * the front end, and a title waiting on a notify completion (the
         * FEMEMDATA magic write, which is how completion reaches guest memory)
         * waited forever. Wreckless hangs exactly there during DirectSound
         * init, and because it initialises its whole engine behind a
         * successful DirectSound create, that hang is not confined to audio.
         *
         * Resume whenever the write is not switching the block off; the thread
         * re-checks FECTL itself and idles again if it is halted or trapped. */
        {
            uint32_t sectl = qatomic_read(&d->regs[NV_PAPU_SECTL]);
            uint32_t fectl = qatomic_read(&d->regs[NV_PAPU_FECTL]);
            bool running =
                ((sectl & NV_PAPU_SECTL_XCNTMODE) != NV_PAPU_SECTL_XCNTMODE_OFF)
                && ((fectl & NV_PAPU_FECTL_FEMETHMODE)
                    != NV_PAPU_FECTL_FEMETHMODE_HALTED);
            if (running && d->pause_requested) {
                d->pause_requested = false;
                recomp_log(RL_INFO, APU, " started by the title"
                                " (SECTL=%08X FECTL=%08X)\n", sectl, fectl);
            }
        }
        qemu_cond_broadcast(&d->cond);
        break;
    case NV_PAPU_FEMEMDATA:
        /* 'magic write' - value written to FEMEMADDR on notify completion */
        stl_le_phys(address_space_memory, d->regs[NV_PAPU_FEMEMADDR], (uint32_t)val);
        qatomic_set(&d->regs[addr], (uint32_t)val);
        break;
    default:
        if (addr < 0x20000) {
            qatomic_set(&d->regs[addr], (uint32_t)val);
        }
        break;
    }
}

/* ============================================================
 * Public API: Init / Shutdown
 * ============================================================ */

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

    d->set_irq = false;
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

void mcpx_apu_shutdown(MCPXAPUState *d)
{
    if (!d) return;

    recomp_log(RL_INFO, APU, " Shutting down MCPX APU...\n");

    qemu_mutex_lock(&d->lock);
    mcpx_apu_wait_for_idle(d);
    qatomic_set(&d->exiting, true);
    qemu_cond_signal(&d->cond);
    qemu_mutex_unlock(&d->lock);

    qemu_thread_join(&d->apu_thread);
    mcpx_apu_vp_finalize(d);
    mcpx_apu_monitor_finalize(d);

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

/* ============================================================
 * VP MMIO handlers (sub-region at +0x20000)
 *
 * These are called when the game writes to the VP PIO registers
 * to configure voices, SSL, etc.
 * ============================================================ */

uint64_t mcpx_apu_vp_read(void *opaque, hwaddr addr, unsigned int size);
void mcpx_apu_vp_write(void *opaque, hwaddr addr, uint64_t val, unsigned int size);

/* Dispatch a VP-region access (offset 0x20000-0x2FFFF from APU base) */
void mcpx_apu_dispatch_mmio(MCPXAPUState *d, hwaddr addr, uint64_t val,
                             unsigned int size, bool is_write)
{
    if (addr >= 0x20000 && addr < 0x30000) {
        /* VP region */
        hwaddr vp_addr = addr - 0x20000;
        if (is_write) {
            mcpx_apu_vp_write(d, vp_addr, val, size);
        }
        /* VP reads handled by caller if needed */
    } else if (addr < 0x20000) {
        /* Main APU registers */
        if (is_write) {
            mcpx_apu_write(d, addr, val, size);
        }
    }
    /* GP (0x30000) and EP (0x50000) regions ignored for now */
}

/* ============================================================
 * Public MMIO API (called from VEH or MMIO hook)
 * addr is offset from APU base (0xFE800000)
 * ============================================================ */

uint64_t mcpx_apu_mmio_read(MCPXAPUState *d, uint64_t addr, unsigned int size)
{
    if (!d) return 0;
    if (addr >= 0x20000 && addr < 0x30000) {
        return mcpx_apu_vp_read(d, addr - 0x20000, size);
    } else if (addr < 0x20000) {
        return mcpx_apu_read(d, (hwaddr)addr, size);
    }
    return 0;
}

void mcpx_apu_mmio_write(MCPXAPUState *d, uint64_t addr, uint64_t val, unsigned int size)
{
    if (!d) return;
    mcpx_apu_dispatch_mmio(d, (hwaddr)addr, val, size, true);
}

