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

/* A VP frame spans 32 samples at 48 kHz, exactly 2000 thirds of a
 * microsecond. Correct drift over many frames using the fill measured
 * at a pull, never the sawtooth level between pulls. Limit the correction
 * to 0.5% so a stalled or disconnected sink cannot drive guest time. */
int apu_frame_step(void)
{
    int trim = xa2_fill_error() / 32;
    if (trim < -10) trim = -10;
    if (trim > 10) trim = 10;
    return 2000 + trim;
}

static int64_t throttle(MCPXAPUState *d)
{
    int64_t start = qemu_clock_get_us(QEMU_CLOCK_REALTIME);
    int64_t now = start;
    if (d->next_frame_thirds && now * 3 - d->next_frame_thirds > 600000) {
        extern int g_apu_throttle_resets;
        extern int64_t g_apu_throttle_lost_us;
        g_apu_throttle_resets++;
        g_apu_throttle_lost_us += now - d->next_frame_thirds / 3;
        d->next_frame_thirds = 0;
    }
    if (!d->next_frame_thirds) {
        /* Prime once. Thereafter each deadline advances independently
         * of the device period, including across a stopped device. */
        int level = xa2_ring_level();
        int prime = level < 0 ? 0 : xa2_target_frames() - level;
        if (prime < 0) prime = 0;
        d->next_frame_thirds = now * 3 - (int64_t)prime * 3000000 / 48000;
    }
    while (!d->pause_requested && !qatomic_read(&d->exiting) &&
           now * 3 < d->next_frame_thirds) {
        qemu_cond_timedwait(&d->cond, &d->lock, 1);
        now = qemu_clock_get_us(QEMU_CLOCK_REALTIME);
    }
    d->sleep_acc_us += (int)(now - start);
    return now;
}

/* Decide after throttle releases and reacquires the lock. Even a short
 * counter stop can straddle that wait. By default OFF takes effect on
 * the first due frame. Only the hold experiment reserves it for resume. */
enum apu_frame_path apu_sequencer_step(MCPXAPUState *d, struct apu_sequencer *seq,
                                       int64_t now_us, bool tone, bool mixer)
{
    bool enabled = (qatomic_read(&d->regs[NV_PAPU_SECTL]) & NV_PAPU_SECTL_XCNTMODE) != 0;
    uint32_t mode = qatomic_read(&d->regs[NV_PAPU_FECTL]) & NV_PAPU_FECTL_FEMETHMODE;
    bool running = mode == NV_PAPU_FECTL_FEMETHMODE_FREE_RUNNING ||
                   mode == NV_PAPU_FECTL_FEMETHMODE_TRAPPED;
    if (tone || !enabled || !running) {
        if (!tone && !mixer) {
            if (enabled) return APU_FRAME_WAIT; /* HALTED */
            if (seq->hold_until_us && now_us < seq->hold_until_us) {
                seq->off_waits++;
                return APU_FRAME_WAIT;
            }
        }
        seq->hold_until_us = 0;
        return APU_FRAME_OUTPUT;
    }

    /* Use the last real frame as the bound. Wakes cannot renew a hold. */
    seq->hold_until_us = sw_given(SW_RECOMP_APU_SEQUENCER_HOLD) ? now_us + 5000 : 0;
    uint32_t limit = qatomic_read(&d->regs[NV_PAPU_XGSLIM]);
    uint64_t next = (uint64_t)qatomic_read(&d->regs[NV_PAPU_XGSCNT]) + NUM_SAMPLES_PER_FRAME;
    bool wrap = limit && next >= limit;
    if (wrap) next %= limit;
    qatomic_set(&d->regs[NV_PAPU_XGSCNT], (uint32_t)next);
    if (wrap) {
        seq->wraps++;
        /* JSRF's bit 3 service reinitializes the DSPs. Periodic delivery
         * is an experiment. IEN and W1C use the normal latched source. */
        if (sw_given(SW_RECOMP_APU_SAMPLE_IRQ))
            qatomic_or(&d->regs[NV_PAPU_ISTS], NV_PAPU_ISTS_SSLINTSTS);
    }
    return APU_FRAME_RUN;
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
    struct apu_sequencer seq = {0};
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
        int64_t due_us = throttle(d);
        if (qatomic_read(&d->exiting)) break;
        bool tone = apu_test_tone_on();
        bool mixer = apu_mixer_playing();
        if (d->pause_requested && !tone && !mixer) continue;
        enum apu_frame_path path = apu_sequencer_step(d, &seq, due_us, tone, mixer);
        int xcntmode = GET_MASK(qatomic_read(&d->regs[NV_PAPU_SECTL]),
                                NV_PAPU_SECTL_XCNTMODE);
        if (path == APU_FRAME_WAIT) {
            mcpx_apu_dsp_ack_tick(d);
            qemu_cond_timedwait(&d->cond, &d->lock, 1);
            st_gap_was_idle = 1;
            if (st_on && xcntmode != NV_PAPU_SECTL_XCNTMODE_OFF) {
                int64_t w = qemu_clock_get_us(QEMU_CLOCK_REALTIME) - due_us;
                st_halt_us += w;
                st_run_us += w;
                if (st_run_us > st_longest_us) st_longest_us = st_run_us;
            }
            continue;
        }
        d->next_frame_thirds += apu_frame_step();
        bool apu_active = path == APU_FRAME_RUN;
        uint32_t femode = qatomic_read(&d->regs[NV_PAPU_FECTL]) & NV_PAPU_FECTL_FEMETHMODE;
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
                recomp_log(RL_INFO, APU, " sequencer count %u limit %u wraps %u off waits %u hold %s sample IRQ %s\n",
                           qatomic_read(&d->regs[NV_PAPU_XGSCNT]), qatomic_read(&d->regs[NV_PAPU_XGSLIM]),
                           seq.wraps, seq.off_waits,
                           sw_given(SW_RECOMP_APU_SEQUENCER_HOLD) ? "on" : "off",
                           sw_given(SW_RECOMP_APU_SAMPLE_IRQ) ? "on" : "off");
                seq.wraps = seq.off_waits = 0;
                st_gap_longest_us = st_gap_idle_longest_us = 0;
                st_gap_over = st_gap_idle = 0;
                st_full = st_off = st_halt = st_longest = 0; st_ran_trapped = 0;
                st_halt_us = st_longest_us = 0;
                g_apu_throttle_resets = 0; g_apu_throttle_lost_us = 0;
            }
        }
        if (apu_active) {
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
}
