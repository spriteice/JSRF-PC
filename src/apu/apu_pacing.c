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

/* The APU's frame thread and its pacing. Moved from apu_core.c as it was. */

#include "apu_state.h"
#include "platform/switches.h"
#include <stdlib.h>
#include <string.h>
#include "apu.h"
#include "apu_xaudio2.h"
#include "fpconv.h"
#include "platform/recomp_log.h"
#include "apu_mixer.h"
#include "apu_output.h"
#include "apu_pacing.h"

/* ============================================================
 * Debug frame markers (minimal stubs)
 * ============================================================ */

static void mcpx_debug_begin_frame(void) {}
static void mcpx_debug_end_frame(void) {}

/* ============================================================
 * Throttle (timing control for frame pacing)
 * ============================================================ */

/*
 * How much output to keep queued ahead of the speaker, in frames.
 *
 * The APU used to be paced by the wall clock alone, and the output ring
 * between it and the audio device held about 11 ms. Any stretch in which the
 * APU could not run -- its front end trapped, waiting for the title's
 * interrupt handler, which here waits for the guest lock -- therefore had
 * nothing to fall back on; the frame thread filled the gap by sending the
 * previous 5 ms again (a stutter), and a trap lasts up to 30 ms. Now the
 * frame thread keeps the ring at this level (RECOMP_APU_RING_MS, default
 * 40 ms): it produces whenever the ring is below it and waits when it is
 * above, so the APU runs on the device's clock, a trap drains the ring
 * instead of repeating sound, and the frames are made up at once when it
 * clears. With no ring (XAudio2 had none), or nothing pulling from it, the
 * frame thread is paced by the wall clock (throttle).
 */
static int ring_target_frames(void)
{
    int ms = sw_int(SW_RECOMP_APU_RING_MS);
    return (ms > 0 ? ms : 40) * 48;
}

/* The device plays 48 frames a millisecond, at 48 kHz, and the encode
 * processor sends the voice processor's frames eight at a time. */
#define FRAMES_PER_MS           48
#define VP_FRAMES_PER_EP_FRAME  8

/*
 * What the device has yet to play of what this thread has made, in frames:
 * the ring, the voice processor frames made since the encode processor last
 * sent eight of them (mcpx_apu_monitor_frame), less what the device has
 * played of its last pull. It takes a buffer at a time (512 frames, 10.7 ms,
 * from SDL) but plays it at 48 frames a millisecond, so between pulls the
 * ring alone overstates what is left.
 */
static int ring_ahead(MCPXAPUState *d, int ms_since_pull)
{
    int played = ms_since_pull * FRAMES_PER_MS;
    int pull = xa2_get_buffer_size();
    if (pull > 0 && played > pull) played = pull;
    return xa2_ring_level()
         + (d->ep_frame_div % VP_FRAMES_PER_EP_FRAME) * NUM_SAMPLES_PER_FRAME - played;
}

/*
 * One voice processor frame at a time, when the console would make it.
 *
 * The voice processor runs a frame every 32 samples, two thirds of a
 * millisecond, and DirectSound waits on it: to restart a sound it turns the
 * voice off, then spins (sub_001A308E, inlined in sub_001A3E58) until a frame
 * has found the voice idle and the APU interrupt handler has retired it. This
 * thread used to pace eight frames at a time, and with the ring it made
 * sixteen at each pull of the device, every 10.7 ms; a restart then waited
 * 5 ms or so, against under one on the console. In Shibuya Terminal one sound
 * is restarted two to four times a frame, and the game fell to 30 fps there.
 * So every frame is paced: with the ring, made once the device has played
 * enough to want it (ring_ahead); on the wall clock, at its eighth of the
 * encode frame. The waits are still whole milliseconds, so frames come one or
 * two at a time.
 */
static void throttle(MCPXAPUState *d)
{
    int64_t now_us = qemu_clock_get_us(QEMU_CLOCK_REALTIME);

    if (xa2_ring_level() >= 0) {
        for (;;) {
            int since;
            if (ring_ahead(d, 0) < ring_target_frames()) break;   /* room: produce */
            if (d->pause_requested) break;
            since = xa2_ms_since_pull();
            /* Nothing is pulling (the device stopped): fall back to the
             * wall clock rather than stop the title's audio time. */
            if (since < 0 || since > 60) goto wall_clock;
            /* ... or room once the device has played part of its pull */
            if (ring_ahead(d, since) < ring_target_frames()) break;
            qemu_cond_timedwait(&d->cond, &d->lock, 1);
        }
        d->next_frame_time_us = 0;
        d->sleep_acc_us += (int)(qemu_clock_get_us(QEMU_CLOCK_REALTIME) - now_us);
        return;
    }

wall_clock:
    {
        int64_t due;
        /* this frame's eighth of the encode frame */
        int j = d->ep_frame_div % VP_FRAMES_PER_EP_FRAME;

        if (j == 0) {
            if (d->next_frame_time_us == 0 ||
                now_us - d->next_frame_time_us > EP_FRAME_US) {
                /* RECOMP_APU_STATS: how often the thread fell behind and gave
                 * up the time it had lost (each is up to 8 frames never
                 * produced). */
                extern int g_apu_throttle_resets; extern int64_t g_apu_throttle_lost_us;
                if (d->next_frame_time_us) {
                    g_apu_throttle_resets++;
                    g_apu_throttle_lost_us += now_us - d->next_frame_time_us;
                }
                d->next_frame_time_us = now_us;
            }
            due = d->next_frame_time_us;
            d->next_frame_time_us += EP_FRAME_US;
        } else {
            due = d->next_frame_time_us - EP_FRAME_US + j * EP_FRAME_US / VP_FRAMES_PER_EP_FRAME;
        }

        while (!d->pause_requested) {
            now_us = qemu_clock_get_us(QEMU_CLOCK_REALTIME);
            int64_t remaining_ms = (due - now_us) / 1000;
            if (remaining_ms > 0) {
                qemu_cond_timedwait(&d->cond, &d->lock, (int)remaining_ms);
            } else {
                break;
            }
        }
    }

    d->sleep_acc_us += (int)(qemu_clock_get_us(QEMU_CLOCK_REALTIME) - now_us);
}

/* ============================================================
 * se_frame - Process one audio frame (VP -> GP -> EP pipeline)
 * ============================================================ */

static void se_frame(MCPXAPUState *d)
{
    mcpx_apu_update_dsp_preference(d);
    mcpx_debug_begin_frame();
    g_dbg.gp_realtime = d->gp.realtime;
    g_dbg.ep_realtime = d->ep.realtime;

    int64_t now_ms = qemu_clock_get_ms(QEMU_CLOCK_REALTIME);
    int64_t elapsed_ms = now_ms - d->frame_count_time_ms;
    if (elapsed_ms >= 1000) {
        g_dbg.utilization = 1.0f - d->sleep_acc_us / (elapsed_ms * 1000.0f);
        g_dbg.frames_processed = (int)(d->frame_count * 1000.0 / elapsed_ms + 0.5);
        if (sw_given(SW_RECOMP_APU_STATS)) {
            int na = 0, i;
            for (i = 0; i < 256; i++) na += g_dbg.vp.v[i].active ? 1 : 0;
            recomp_log(RL_INFO, APU, " %d frames/s, %d voices active\n",
                    g_dbg.frames_processed, na);
        }
        d->frame_count_time_ms = now_ms;
        d->frame_count = 0;
        d->sleep_acc_us = 0;
    }
    d->frame_count++;

    /* Buffer for all mixbins for this frame */
    float mixbins[NUM_MIXBINS][NUM_SAMPLES_PER_FRAME];
    memset(mixbins, 0, sizeof(mixbins));

    if (!sw_given(SW_RECOMP_APU_NO_VP)) mcpx_apu_vp_frame(d, mixbins);
    mcpx_apu_dsp_frame(d, mixbins);
    mcpx_apu_monitor_frame(d);

    d->ep_frame_div++;

    mcpx_debug_end_frame();
}

/* ============================================================
 * APU frame thread (background processing)
 * ============================================================ */

int g_apu_throttle_resets; int64_t g_apu_throttle_lost_us;

void *mcpx_apu_frame_thread(void *arg)
{
    MCPXAPUState *d = MCPX_APU_DEVICE(arg);
    /* RECOMP_APU_STATS: what the loop did each second -- frames through
     * the whole pipeline, and frames where the APU was not running (counter
     * mode off, front end halted), which re-send the previous output (see
     * the lightweight branch). A trapped front end runs the pipeline. */
    int st_on = sw_given(SW_RECOMP_APU_STATS);
    struct report_window stats = REPORT_WINDOW(1000, REPORT_DELAY);
    int st_full = 0, st_off = 0, st_halt = 0,
            st_run = 0, st_longest = 0;
    int64_t st_halt_us = 0, st_run_us = 0, st_longest_us = 0;
    int st_ran_trapped = 0;
    /* The gaps between voice processor frames (row 12b's G8 and check 11):
     * from one se_frame to the next, the longest in the second and how many
     * were over 5 ms; a gap with the front end halted, the counter off or
     * the thread paused in it is counted apart, as nothing was asked then. */
    int64_t st_gap_last_us = 0, st_gap_longest_us = 0, st_gap_idle_longest_us = 0;
    int st_gap_over = 0, st_gap_idle = 0, st_gap_was_idle = 0;
    qemu_mutex_lock(&d->lock);

    while (!qatomic_read(&d->exiting)) {
        if (d->pause_requested && !apu_test_tone_on()
                && !apu_mixer_playing()) {
            d->is_idle = true;
            qemu_cond_signal(&d->idle_cond);
            qemu_cond_wait(&d->cond, &d->lock);
            d->is_idle = false;
            st_gap_was_idle = 1;
            continue;
        }

        /*
         * The front end trapped or halted, with the counter running.
         *
         * A trap is the front end asking the title's interrupt handler to
         * do something -- above all, retire a voice that went idle -- and
         * here that handler runs only once it gets the guest lock: traps
         * of 10 to 60 ms are ordinary. The whole pipeline used to stop for
         * them (as in xemu) and fall into the lightweight branch below,
         * which re-sends the previous output frame: the same 5 ms of sound
         * over and over for as long as the trap lasted, heard as a stutter
         * or a pop -- every time a sound effect ended.
         *
         * On the console only the front end stops; the setup engine and the
         * voice processor keep running and their messages to the front end
         * queue up. So a TRAPPED front end now leaves the pipeline running
         * (the voice processor holds its idle-voice reports until the trap
         * clears, apu_vp.c). HALTED is the title stopping the front end on
         * purpose, and waits: nothing is produced until it resumes (the
         * output ring covers the gap and the throttle makes the frames up),
         * instead of repeats.
         */
        {
            int xm = GET_MASK(qatomic_read(&d->regs[NV_PAPU_SECTL]),
                              NV_PAPU_SECTL_XCNTMODE);
            uint32_t fc = qatomic_read(&d->regs[NV_PAPU_FECTL]);
            uint32_t mode = fc & NV_PAPU_FECTL_FEMETHMODE;
            if (xm != NV_PAPU_SECTL_XCNTMODE_OFF
                && mode != NV_PAPU_FECTL_FEMETHMODE_FREE_RUNNING
                && mode != NV_PAPU_FECTL_FEMETHMODE_TRAPPED
                && !apu_test_tone_on() && !apu_mixer_playing()) {
                extern void mcpx_apu_dsp_ack_tick(MCPXAPUState *d);
                int64_t t0 = qemu_clock_get_us(QEMU_CLOCK_REALTIME);
                mcpx_apu_dsp_ack_tick(d);
                qemu_cond_timedwait(&d->cond, &d->lock, 1);
                st_gap_was_idle = 1;
                if (st_on) {
                    int64_t w = qemu_clock_get_us(QEMU_CLOCK_REALTIME) - t0;
                    st_halt_us += w;
                    st_run_us += w;
                    if (st_run_us > st_longest_us) st_longest_us = st_run_us;
                }
                continue;
            }
        }

        /* Always run the audio output loop — the software mixer and test tone
         * need continuous frame delivery regardless of APU register state.
         * The VP/DSP pipeline (se_frame) only runs when registers allow it. */
        throttle(d);

        int xcntmode = GET_MASK(qatomic_read(&d->regs[NV_PAPU_SECTL]),
                                NV_PAPU_SECTL_XCNTMODE);
        uint32_t fectl = qatomic_read(&d->regs[NV_PAPU_FECTL]);
        uint32_t femode = fectl & NV_PAPU_FECTL_FEMETHMODE;
        bool apu_active = (xcntmode != NV_PAPU_SECTL_XCNTMODE_OFF) &&
                          (femode == NV_PAPU_FECTL_FEMETHMODE_FREE_RUNNING ||
                           femode == NV_PAPU_FECTL_FEMETHMODE_TRAPPED);
        if (apu_active) st_run_us = 0;
        if (st_on && apu_active && femode == NV_PAPU_FECTL_FEMETHMODE_TRAPPED)
            st_ran_trapped++;

        if (st_on) {
            long long now = recomp_report_tick();
            if (!now) now = qemu_clock_get_ms(QEMU_CLOCK_REALTIME);
            if (apu_active) { st_full++; st_run = 0; }
            else {
                if (xcntmode == NV_PAPU_SECTL_XCNTMODE_OFF) st_off++;
                else st_halt++;
                if (++st_run > st_longest) st_longest = st_run;
            }
            if (recomp_report_due(&stats, now)) {
                recomp_report(RC_FIELDS(loop, RC(full, st_full), RC(trapped, st_ran_trapped),
                                        RC(off, st_off), RC(halt, st_halt), RC(longest, st_longest),
                                        RC(halt_us, st_halt_us), RC(max_halt_us, st_longest_us),
                                        RC(resets, g_apu_throttle_resets), RC(lost_us, g_apu_throttle_lost_us)),
                        APU, " loop: %d full (%d of them trapped), %d re-sent (off %d, "
                        "halted %d; longest %d frames); waited out halts %.1f ms "
                        "(longest %.1f ms); %d throttle resets losing %.1f ms; "
                        "ring %d frames\n",
                        st_full, st_ran_trapped, st_off + st_halt, st_off,
                        st_halt, st_longest, st_halt_us / 1000.0,
                        st_longest_us / 1000.0, g_apu_throttle_resets,
                        g_apu_throttle_lost_us / 1000.0, xa2_ring_level());
                recomp_report(RC_FIELDS(gaps, RC(max_us, st_gap_longest_us), RC(over, st_gap_over),
                                        RC(idle, st_gap_idle), RC(max_idle_us, st_gap_idle_longest_us)),
                        APU, " gaps between voice processor frames: the longest "
                        "%.1f ms, %d over 5 ms; %d across a halt, the counter off or a "
                        "pause (the longest %.1f ms)\n",
                        st_gap_longest_us / 1000.0, st_gap_over, st_gap_idle,
                        st_gap_idle_longest_us / 1000.0);
                st_gap_longest_us = st_gap_idle_longest_us = 0;
                st_gap_over = st_gap_idle = 0;
                st_full = st_off = st_halt = st_longest = 0; st_ran_trapped = 0;
                st_halt_us = st_longest_us = 0;
                g_apu_throttle_resets = 0; g_apu_throttle_lost_us = 0;
            }
        }
        if (apu_active && !apu_test_tone_on()) {
            if (st_on) {
                int64_t now_us = qemu_clock_get_us(QEMU_CLOCK_REALTIME);
                if (st_gap_last_us) {
                    int64_t gap = now_us - st_gap_last_us;
                    if (st_gap_was_idle) {
                        st_gap_idle++;
                        if (gap > st_gap_idle_longest_us) st_gap_idle_longest_us = gap;
                    } else {
                        if (gap > st_gap_longest_us) st_gap_longest_us = gap;
                        if (gap > 5000) st_gap_over++;
                    }
                }
                st_gap_last_us = now_us;
                st_gap_was_idle = 0;
            }
            /* Full pipeline: VP voices → DSP → monitor → waveOut */
            se_frame(d);
        } else {
            /* Lightweight: just monitor frame (test tone + software mixer) */
            extern void mcpx_apu_dsp_ack_tick(MCPXAPUState *d);
            mcpx_apu_dsp_ack_tick(d);
            mcpx_apu_monitor_frame(d);
            d->ep_frame_div++;
            st_gap_was_idle = 1;
        }
    }

    qemu_mutex_unlock(&d->lock);
    return NULL;
}

/* ============================================================
 * Wait for idle / resume helpers
 * ============================================================ */

void mcpx_apu_wait_for_idle(MCPXAPUState *d)
{
    d->pause_requested = true;
    qemu_cond_signal(&d->cond);
    while (!d->is_idle) {
        qemu_cond_wait(&d->idle_cond, &d->lock);
    }
}

void mcpx_apu_resume(MCPXAPUState *d)
{
    d->pause_requested = false;
    qemu_cond_signal(&d->cond);
}

/* ============================================================
 * Reset
 * ============================================================ */

static void mcpx_apu_reset_locked(MCPXAPUState *d)
{
    memset(d->regs, 0, sizeof(d->regs));
    mcpx_apu_vp_reset(d);

    if (d->gp.dsp) {
        memset((void *)d->gp.dsp->core.pram_opcache, 0,
               sizeof(d->gp.dsp->core.pram_opcache));
    }
    if (d->ep.dsp) {
        memset((void *)d->ep.dsp->core.pram_opcache, 0,
               sizeof(d->ep.dsp->core.pram_opcache));
    }
    d->set_irq = false;
}
