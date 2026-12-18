/*
 * MCPX APU DSP (GP/EP) - Stub implementation
 *
 * The DSP Global Processor (GP) and Encode Processor (EP) handle effects
 * processing (reverb, chorus, etc.) and final output encoding. The full
 * DSP is ~3000 lines of DSP56300 emulation code.
 *
 * For initial audio, we bypass the DSP entirely:
 * - VP mixbins are passed directly to the EP output
 * - GP effects processing is skipped
 * - The EP just copies mixbin 0/1 (front L/R) to the monitor buffer
 *
 * This gives us basic voice playback without effects. The DSP can be
 * connected later for reverb, EQ, and other processing.
 *
 * Copyright (c) 2012 espes
 * Copyright (c) 2019-2025 Matt Borgerson
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2 of the License, or (at your option) any later version.
 */

#include "apu_state.h"
#include "platform/switches.h"
#include "fpconv.h"
#include "apu_channels.h"
#include "apu_gpfx.h"

#include <stdio.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include "platform/recomp_log.h"

/* ── DSP command doorbell acknowledgement ────────────────────────────────
 *
 * DirectSound does not stop at creating the device. It hands the audio DSP a
 * command block in guest RAM, writes a command word, and spins until the DSP
 * writes zero back. On real hardware the GP runs a DSP56300 program that does
 * that. Without an acknowledgement JSRF stalls in DirectSound initialisation
 * before the first frame.
 *
 * GPSADDR and the entries in its table carry the contiguous window
 * tag. The first page contains the command block.
 * RECOMP_APU_DSP_ACK=<addr>[,<addr>...] supplies addresses for diagnostics.
 * RECOMP_WATCHDOG_SECS shows the spin at ebx plus the poll offset.
 *
 * Each frame, dsp_ack_frame passes pending commands to apu_gpfx_command
 * before clearing the doorbell. This tracks effect image and state loads
 * for guest readback without executing the DSP program.
 */
#define APU_DSP_ACK_MAX 8
static uint32_t s_dsp_ack[APU_DSP_ACK_MAX];
static int s_dsp_ack_count = -1;

static void dsp_ack_init(void)
{
    const char *spec = sw_text(SW_RECOMP_APU_DSP_ACK);
    char buf[256], *p, *end;

    s_dsp_ack_count = 0;
    if (!spec || !*spec)
        return;
    strncpy(buf, spec, sizeof buf - 1);
    buf[sizeof buf - 1] = 0;
    for (p = buf; *p && s_dsp_ack_count < APU_DSP_ACK_MAX; ) {
        unsigned long v = strtoul(p, &end, 0);
        if (end == p)
            break;
        if (v)
            s_dsp_ack[s_dsp_ack_count++] = (uint32_t)v;
        p = (*end == ',') ? end + 1 : end;
    }
    if (s_dsp_ack_count)
        recomp_log(RL_INFO, APU, " DSP doorbell ack: %d address(es), first 0x%08X\n",
                s_dsp_ack_count, s_dsp_ack[0]);
}

static void dsp_command(MCPXAPUState *d, uint32_t addr)
{
    static unsigned shown;
    if ((addr & 3) || addr < GPFX_DOORBELL || addr > XBOX_CONTIG_SIZE - 4) return;
    uint32_t *slot = (uint32_t *)(d->ram_ptr + addr);
    uint32_t command = __atomic_load_n(slot, __ATOMIC_ACQUIRE);
    if (!command) return;
    if (shown < 3) {
        shown++;
        recomp_log(RL_INFO, APU, " DSP doorbell 0x%08X: command 0x%08X acknowledged\n",
                   addr, command);
    }
    apu_gpfx_command(d->ram_ptr, XBOX_CONTIG_SIZE, addr);
    __atomic_store_n(slot, 0, __ATOMIC_RELEASE);
}

static void dsp_ack_frame(MCPXAPUState *d)
{
    if (!d->ram_ptr) return;
    if (s_dsp_ack_count < 0) dsp_ack_init();
    for (int i = 0; i < s_dsp_ack_count; i++)
        dsp_command(d, s_dsp_ack[i]);

    /* GP scratch resides in the contiguous allocation. Validate both
     * tags before removing them, without aliasing arbitrary guest RAM. */
    uint32_t table = qatomic_read(&d->regs[NV_PAPU_GPSADDR]) - XBOX_CONTIG_BASE;
    if ((table & 7) || table > XBOX_CONTIG_SIZE - 8) return;
    uint32_t first = __atomic_load_n((uint32_t *)(d->ram_ptr + table), __ATOMIC_ACQUIRE);
    uint32_t page = first - XBOX_CONTIG_BASE;
    if ((page & (TARGET_PAGE_SIZE - 1)) || page >= XBOX_CONTIG_SIZE) return;
    dsp_command(d, page + GPFX_DOORBELL);
}

/* Doorbell ack independent of the APU register state: on hosts without MMIO
 * trapping the APU never sees the title's register writes, so it never looks
 * "active", but the DSP handshake the title spins on still has to be answered. */
void mcpx_apu_dsp_ack_tick(MCPXAPUState *d)
{
    dsp_ack_frame(d);
}

void mcpx_apu_dsp_init(MCPXAPUState *d)
{
    /* Allocate minimal DSP state for GP and EP.
     * We need these to exist so reset doesn't crash,
     * but they won't actually run DSP programs. */
    d->gp.dsp = (DSPState *)calloc(1, sizeof(DSPState));
    d->ep.dsp = (DSPState *)calloc(1, sizeof(DSPState));

    if (d->gp.dsp) d->gp.dsp->is_gp = true;
    if (d->ep.dsp) d->ep.dsp->is_gp = false;

    d->gp.realtime = false;
    d->ep.realtime = false;

    recomp_log(RL_INFO, APU, " DSP GP/EP initialized (STUBBED - passthrough mode)\n");
}

void mcpx_apu_update_dsp_preference(MCPXAPUState *d)
{
    /* In the real xemu, this reads settings to decide whether
     * GP/EP should run in realtime or cached mode. We ignore it. */
    (void)d;
}

/* The diagnostic raw mix is 192 kB/s. Buffer over a second of frames,
 * and never hold the queue lock during file I/O. A full queue loses
 * diagnostic frames, never speaker samples or producer time. */
enum { CAPTURE_FRAMES = 2048 };
typedef int16_t CaptureFrame[NUM_SAMPLES_PER_FRAME][2];
static struct {
    pthread_mutex_t lock;
    pthread_cond_t ready;
    pthread_t thread;
    int tried, running, stop;
    unsigned head, count, dropped;
    CaptureFrame frames[CAPTURE_FRAMES];
} capture = { .lock = PTHREAD_MUTEX_INITIALIZER, .ready = PTHREAD_COND_INITIALIZER };

static void *write_capture(void *unused)
{
    (void)unused;
    const char *path = sw_text(SW_RECOMP_APU_WAV);
    /* A failed exec resumes the same process and capture. */
    static int append;
    FILE *raw = fopen(path, append ? "ab" : "wb");
    if (raw) append = 1;
    if (raw) recomp_log_i(RL_INFO, APU, " writing raw 48 kHz stereo s16 to %s\n", path);
    else recomp_log(RL_ERROR, APU, " cannot open raw mix capture\n");
    for (;;) {
        CaptureFrame batch[32];
        unsigned n = 0;
        pthread_mutex_lock(&capture.lock);
        while (!capture.count && !capture.stop)
            pthread_cond_wait(&capture.ready, &capture.lock);
        while (capture.count && n < sizeof batch / sizeof batch[0]) {
            memcpy(batch[n++], capture.frames[capture.head], sizeof(CaptureFrame));
            capture.head = (capture.head + 1) % CAPTURE_FRAMES;
            capture.count--;
        }
        pthread_mutex_unlock(&capture.lock);
        if (!n) break;
        if (raw && fwrite(batch, sizeof(CaptureFrame), n, raw) != n) {
            recomp_log(RL_ERROR, APU, " raw mix write failed\n");
            fclose(raw);
            raw = NULL;
        }
    }
    if (raw && fclose(raw)) recomp_log(RL_ERROR, APU, " raw mix close failed\n");
    return NULL;
}

static void capture_frame(const int16_t samples[][2])
{
    if (!capture.tried) {
        capture.tried = 1;
        if (sw_text(SW_RECOMP_APU_WAV)) {
            capture.running = !pthread_create(&capture.thread, NULL, write_capture, NULL);
            if (!capture.running) recomp_log(RL_ERROR, APU, " cannot start raw mix writer\n");
        }
    }
    if (!capture.running) return;
    pthread_mutex_lock(&capture.lock);
    if (capture.count == CAPTURE_FRAMES) {
        capture.dropped++;
    } else {
        unsigned tail = (capture.head + capture.count) % CAPTURE_FRAMES;
        memcpy(capture.frames[tail], samples, sizeof(CaptureFrame));
        if (++capture.count == 32) pthread_cond_signal(&capture.ready);
    }
    pthread_mutex_unlock(&capture.lock);
}

/* Called after the producer has exited. Flush even a partial batch. */
void mcpx_apu_capture_end(void)
{
    if (!capture.running) return;
    pthread_mutex_lock(&capture.lock);
    capture.stop = 1;
    pthread_cond_signal(&capture.ready);
    pthread_mutex_unlock(&capture.lock);
    pthread_join(capture.thread, NULL);
    if (capture.dropped)
        recomp_log(RL_WARN, APU, " raw mix omitted %u VP frames\n", capture.dropped);
    capture.running = capture.tried = capture.stop = 0;
    capture.dropped = 0;
}

void mcpx_apu_dsp_frame(MCPXAPUState *d,
                         float mixbins[NUM_MIXBINS][NUM_SAMPLES_PER_FRAME])
{
    /* Bypass DSP: take mixbin 0 (front-left) and mixbin 1 (front-right)
     * and write them directly to the monitor frame buffer as the final
     * EP output.
     *
     * The Xbox DirectSound typically routes:
     *   Mixbin 0 = Front Left
     *   Mixbin 1 = Front Right
     *   Mixbin 2 = Center (often unused in stereo)
     *   Mixbin 3 = LFE
     *   Mixbin 4-5 = Rear L/R
     *
     * For stereo output, bins 0 and 1 are what we want.
     */

    int off = (d->ep_frame_div % 8) * NUM_SAMPLES_PER_FRAME;

    dsp_ack_frame(d);

    /* Which mixbins is the title actually using?
     *
     * RECOMP_APU_BINS=1 reports the per-second peak of every one of the 32
     * mixbins. The fold-down below takes only bins 0 and 1, which is right
     * for a title that mixes straight to front-left/front-right and wrong
     * for one that routes through the DSP: JSRF's title screen lands in 0/1
     * and plays, and from the first level on it sends everything to the
     * submix bins dsstdfx would process, which this stub then throws away --
     * eight voices decoding into a silence the log reports as "encode
     * processor peak 0". Naming the bins turns "the DSP is stubbed" into a
     * routing that can be written down. */
    {
        static float peak[NUM_MIXBINS];
        static int64_t last;
        int b, i;
        if (sw_given(SW_RECOMP_APU_BINS)) {
            int64_t now = qemu_clock_get_ms(QEMU_CLOCK_REALTIME);
            for (b = 0; b < NUM_MIXBINS; b++)
                for (i = 0; i < NUM_SAMPLES_PER_FRAME; i++) {
                    float a = mixbins[b][i] < 0 ? -mixbins[b][i] : mixbins[b][i];
                    if (a > peak[b]) peak[b] = a;
                }
            if (!last) last = now;
            if (now - last >= 1000) {
                char line[NUM_MIXBINS * 12 + 64];
                int n = snprintf(line, sizeof line, "[" RL_TAG_APU "] mixbin peaks:");
                for (b = 0; b < NUM_MIXBINS; b++)
                    if (peak[b] > 0.0005f)
                        n += snprintf(line + n, sizeof line - n, " %d=%.3f", b, peak[b]);
                recomp_log_text(RL_INFO, APU, "%s\n", line);
                memset(peak, 0, sizeof peak);
                last = now;
            }
        }
    }

    /* The fold-down to stereo.
     *
     * Bins 0/1 alone were enough for the title screen and nothing after it:
     * from the tutorial on, JSRF plays its sound effects as 3D voices into
     * the crosstalk bins (6/7 front, 8/9 back), which dsstdfx's crosstalk
     * effect turns into speaker output on the console, plus the I3DL2 reverb
     * send (10). With no DSP here they were dropped, and the tutorial's
     * effects were silent. The crosstalk bins arrive hot -- a busy moment
     * peaks at full scale in 6/7 while the music sits near 0.25 in 0/1 --
     * so they come in at xtlk_gain (0.35, RECOMP_APU_XTLK_GAIN), the back
     * pair and the centre a further -3 dB; the reverb and FX sends are left
     * out: a dry mix. */

    if (d->monitor.point != MCPX_APU_DEBUG_MON_VP) {
        /* Audio > Audio effects (RECOMP_APU_GPFX): our own effects on the
         * mixbins first (apu_gpfx.c): the reverb the game sets for a place,
         * from the reverb send into the 3D bins, then a limiter of their own
         * for the 3D bins, so a pile-up of sound effects is turned down by
         * itself, before the limiter below would turn the music down with
         * it. */
        apu_gpfx_frame(&mixbins[0][0], NUM_MIXBINS, NUM_SAMPLES_PER_FRAME);
        for (int i = 0; i < NUM_SAMPLES_PER_FRAME; i++) {
            /* Clamp to [-1, 1] range */
            float left = mixbins[0][i];
            float right = mixbins[1][i];
            {
                const float xg = (float)sw_num(SW_RECOMP_APU_XTLK_GAIN);   /* 0.35 unless set */
                const float k = 0.70710678f;
                left  += k * (mixbins[4][i] + mixbins[2][i])
                       + xg * (mixbins[6][i] + k * mixbins[8][i]);
                right += k * (mixbins[5][i] + mixbins[2][i])
                       + xg * (mixbins[7][i] + k * mixbins[9][i]);
            }
            /*
             * A limiter where there used to be only the clamp below.
             *
             * With the crosstalk bins folded in, a busy moment adds up to more
             * than full scale -- a player's session: bins 6/7 at 2.7, the
             * output pinned at 32767 in six seconds of play -- and the clamp
             * then squares the tops of the waveform off, which is heard as
             * crackle and pops over the loud moments. The gain now drops at
             * once to whatever keeps the peak under the ceiling (-0.5 dB) and
             * comes back to unity over ~150 ms, so a loud moment is a little
             * quieter instead of distorted. Linked: both channels take the
             * same gain, so the stereo image does not move.
             */
            {
                static float g = 1.0f;
                const float ceil = 0.944f;              /* -0.5 dBFS */
                float al = left < 0 ? -left : left;
                float ar = right < 0 ? -right : right;
                float pk = al > ar ? al : ar;
                if (pk * g > ceil) g = ceil / pk;       /* attack: at once */
                else g += (1.0f - g) * 0.00015f;        /* release: ~150 ms */
                left *= g;
                right *= g;
            }
            if (left > 1.0f) left = 1.0f;
            if (left < -1.0f) left = -1.0f;
            if (right > 1.0f) right = 1.0f;
            if (right < -1.0f) right = -1.0f;

            /* Convert to 16-bit and write (not accumulate) into frame buffer.
             * Each of the 8 sub-frames writes its own 32-sample slice. */
            d->monitor.frame_buf[off + i][0] = (int16_t)(left * 32767.0f);
            d->monitor.frame_buf[off + i][1] = (int16_t)(right * 32767.0f);
        }
    }
    /* RECOMP_APU_CHANNELS: the two sides, as the device gets them, from the
     * fold above or from the voices themselves (RECOMP_APU_MIX=xemu). */
    apu_ch_frame(&d->monitor.frame_buf[off], mixbins);

    capture_frame(&d->monitor.frame_buf[off]);

    /* RECOMP_APU_STATS: is the encode processor producing anything?
     *
     * Separate from the output-side peak in apu_output.c on purpose. "The APU is
     * making sound" and "the sound is reaching the device" are different
     * claims, and when they disagree the difference names the bug -- which is
     * exactly how the memset that erased this buffer was found. */
    {
        static int64_t last_ms;
        static int peak;
        int i;
        if (sw_given(SW_RECOMP_APU_STATS)) {
            int64_t now = qemu_clock_get_ms(QEMU_CLOCK_REALTIME);
            for (i = 0; i < NUM_SAMPLES_PER_FRAME; i++) {
                int a = d->monitor.frame_buf[off + i][0];
                if (a < 0) a = -a;
                if (a > peak) peak = a;
            }
            if (!last_ms) last_ms = now;
            if (now - last_ms >= 1000) {
                recomp_log(RL_INFO, APU, " encode processor peak %d/32767\n", peak);
                last_ms = now; peak = 0;
            }
        }
    }

    g_dbg.gp.cycles = 0;
    g_dbg.ep.cycles = 0;
}
