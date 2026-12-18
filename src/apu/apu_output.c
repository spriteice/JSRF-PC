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

/* The APU's sound output: the back end, waveOut as a fallback, and the test
 * tone. Moved from apu_core.c as it was. */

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
 * Test tone state (used by monitor and test tone functions)
 * ============================================================ */

static struct {
    bool active;
    double phase;
    double phase_inc;
    int16_t amplitude;
} g_test_tone = { false, 0.0, 0.0, 0 };

/* Global audio mute — disables all AWD/mixer sound playback */
static volatile int g_audio_muted = 0;  /* 0 = audio enabled */

bool apu_test_tone_on(void)
{
    return g_test_tone.active;
}

int apu_output_muted(void)
{
    return g_audio_muted;
}

/* ============================================================
 * Monitor - Audio output (the sound back end, waveOut as a fallback)
 * ============================================================ */

#if defined(_WIN32)
#include <mmsystem.h>
#pragma comment(lib, "winmm.lib")
#endif
/* On Linux, waveOut* are inert stubs from win32_compat.h: the APU's
 * waveOut fallback path stays inactive and never produces audio. */

/* Ring of waveOut buffers for double-buffering */
#define WAVEOUT_NUM_BUFS 4
#define WAVEOUT_BUF_SAMPLES 2048  /* ~42.7ms at 48kHz, matches 8-frame delivery rate */
#define MIXER_FRAME_SAMPLES 256  /* Internal mixing frame size (matches frame_buf) */

typedef struct {
    HWAVEOUT hwo;
    WAVEHDR  hdrs[WAVEOUT_NUM_BUFS];
    int16_t  bufs[WAVEOUT_NUM_BUFS][WAVEOUT_BUF_SAMPLES][2];
    int      next_buf;
    bool     initialized;
    int      frames_written;
} WaveOutState;

static WaveOutState g_waveout = { 0 };

void mcpx_apu_monitor_init(MCPXAPUState *d, Error **errp)
{
    (void)errp;
    d->monitor.stream = NULL;
    d->monitor.queued_bytes_low = 1024;
    d->monitor.queued_bytes_high = 3072;

    /* The sound back end first (apu_xaudio2.h: SDL2's audio, apu_sdl.c),
     * named in the log as what it is, not as the toolkit's XAudio2 */
    if (xa2_init()) {
        recomp_log(RL_INFO, APU, " Sound back end open (apu_sdl.c)\n");
        return;
    }
    recomp_log(RL_INFO, APU, " Sound back end (apu_sdl.c) didn't open, falling back to waveOut\n");

    WAVEFORMATEX wfx = { 0 };
    wfx.wFormatTag      = WAVE_FORMAT_PCM;
    wfx.nChannels       = 2;
    wfx.nSamplesPerSec  = 48000;
    wfx.wBitsPerSample  = 16;
    wfx.nBlockAlign     = wfx.nChannels * wfx.wBitsPerSample / 8;
    wfx.nAvgBytesPerSec = wfx.nSamplesPerSec * wfx.nBlockAlign;

    MMRESULT mr = waveOutOpen(&g_waveout.hwo, WAVE_MAPPER, &wfx,
                               0, 0, CALLBACK_NULL);
    if (mr != MMSYSERR_NOERROR) {
        recomp_log(RL_ERROR, APU, " waveOutOpen failed (error %u)\n", mr);
        g_waveout.initialized = false;
        return;
    }

    /* Prepare all headers */
    for (int i = 0; i < WAVEOUT_NUM_BUFS; i++) {
        memset(&g_waveout.hdrs[i], 0, sizeof(WAVEHDR));
        g_waveout.hdrs[i].lpData = (LPSTR)g_waveout.bufs[i];
        g_waveout.hdrs[i].dwBufferLength = WAVEOUT_BUF_SAMPLES * 2 * sizeof(int16_t);
        waveOutPrepareHeader(g_waveout.hwo, &g_waveout.hdrs[i], sizeof(WAVEHDR));
    }

    g_waveout.next_buf = 0;
    g_waveout.initialized = true;
    g_waveout.frames_written = 0;

    recomp_log(RL_INFO, APU, " waveOut audio output initialized (48kHz stereo 16-bit, %d buffers)\n",
            WAVEOUT_NUM_BUFS);
}

static void close_waveout(void)
{
    if (!g_waveout.initialized) return;

    waveOutReset(g_waveout.hwo);
    for (int i = 0; i < WAVEOUT_NUM_BUFS; i++) {
        waveOutUnprepareHeader(g_waveout.hwo, &g_waveout.hdrs[i], sizeof(WAVEHDR));
    }
    waveOutClose(g_waveout.hwo);
    g_waveout.initialized = false;
    recomp_log(RL_INFO, APU, " waveOut audio output shut down (%d frames written)\n",
            g_waveout.frames_written);
}

void mcpx_apu_monitor_finalize(MCPXAPUState *d)
{
    (void)d;
    xa2_shutdown();
    close_waveout();
}

/* SDL can keep issuing callbacks after disconnect. The frame thread
 * checks device status independently of callback cadence. */
void mcpx_apu_monitor_service(MCPXAPUState *d, int64_t now)
{
    static unsigned losses;
    if (now < d->monitor.next_check_ms) return;
    d->monitor.next_check_ms = now + 1000;
    if (xa2_is_active()) {
        if (!xa2_lost()) return;
        recomp_log(RL_WARN, APU, " audio device lost (%u total)\n", ++losses);
        xa2_shutdown();
    }
    if (xa2_init()) {
        close_waveout();
        d->next_frame_thirds = 0;
        recomp_log(RL_INFO, APU, " audio output recovered\n");
    }
}

void mcpx_apu_monitor_frame(MCPXAPUState *d)
{
    if ((d->ep_frame_div + 1) % 8) {
        return;
    }

    int64_t now = qemu_clock_get_ms(QEMU_CLOCK_REALTIME);
    if (now >= d->monitor.next_check_ms) {
        /* Opening the default device can block in the host driver. */
        qemu_mutex_unlock(&d->lock);
        mcpx_apu_monitor_service(d, now);
        qemu_mutex_lock(&d->lock);
    }

    /* The sound back end's path: submit the frame the APU just finished.
     *
     * This used to memset frame_buf before filling it -- which erased the
     * only thing in it that the title had actually produced. The voice
     * processor decodes JSRF's four active voices into mixbins, the encode
     * processor writes those mixbins into frame_buf across its eight
     * sub-frames, and this function then ran a moment later and zeroed all 256
     * samples of it before submitting them. What reached the speakers was the
     * software mixer alone, which serves the DirectSound shim and is empty for
     * a title that drives the hardware APU: the emulated console was making
     * sound correctly and every sample of it was being thrown away.
     *
     * So: submit what is there, and add the test tone and the software mixer
     * on top rather than in place of it. apu_mixer_render already accumulates.
     *
     * The length is the frame the encode processor fills, not the output
     * device's buffer size -- submitting 512 samples from a 256-sample buffer
     * sent the second half twice. */
    if (xa2_is_active()) {
        int chunk = MIXER_FRAME_SAMPLES;

        if (g_test_tone.active && !g_audio_muted) {
            for (int i = 0; i < chunk; i++) {
                int16_t s = (int16_t)(sin(g_test_tone.phase) * g_test_tone.amplitude);
                int32_t l = d->monitor.frame_buf[i][0] + s;
                int32_t r = d->monitor.frame_buf[i][1] + s;
                d->monitor.frame_buf[i][0] = (int16_t)(l > 32767 ? 32767 : l < -32768 ? -32768 : l);
                d->monitor.frame_buf[i][1] = (int16_t)(r > 32767 ? 32767 : r < -32768 ? -32768 : r);
                g_test_tone.phase += g_test_tone.phase_inc;
                if (g_test_tone.phase >= 2.0 * M_PI)
                    g_test_tone.phase -= 2.0 * M_PI;
            }
        }

        /* RECOMP_MUTE=1 silences the output.
         *
         * The voice processor is decoding something wrongly -- one voice, a
         * peak of exactly 9882 every second on two different machines, which
         * is a waveform repeating rather than a mix -- and until that is fixed
         * the sound is worse than no sound. The APU keeps running: muting here
         * rather than at the source keeps the timing the title sees identical,
         * so this changes nothing except what reaches the speakers. */
        { /* The VALUE, not merely the presence of the variable.
           *
           * This used to mute whenever RECOMP_MUTE was set at all, so the
           * documented way to turn sound on -- RECOMP_MUTE=0 -- muted exactly
           * as hard as RECOMP_MUTE=1 did, and every measurement taken while
           * "unmuted" was taken on a silenced output. */
          g_audio_muted = sw_int(SW_RECOMP_MUTE); }

        if (g_audio_muted)
            memset(d->monitor.frame_buf, 0, sizeof(d->monitor.frame_buf));
        else
            apu_mixer_render(d->monitor.frame_buf, chunk);

        /* RECOMP_APU_STATS says whether anything is actually in it. "The
         * audio device opened" and "the audio device is playing sound" are
         * different claims and only one of them is worth making. */
        { static int64_t last_ms; static int peak;
          int i;
          if (sw_given(SW_RECOMP_APU_STATS)) {
              int64_t now = qemu_clock_get_ms(QEMU_CLOCK_REALTIME);
              for (i = 0; i < chunk; i++) {
                  int a = d->monitor.frame_buf[i][0];
                  if (a < 0) a = -a;
                  if (a > peak) peak = a;
              }
              if (!last_ms) last_ms = now;
              if (now - last_ms >= 1000) {
                  recomp_log(RL_INFO, APU, " output peak %d/32767 (%s)\n", peak,
                          peak ? "audible" : "SILENT");
                  last_ms = now; peak = 0;
              }
          } }

        xa2_submit_samples((const int16_t *)d->monitor.frame_buf, chunk);
        return;
    }

    if (!g_waveout.initialized) return;

    int idx = g_waveout.next_buf;
    WAVEHDR *hdr = &g_waveout.hdrs[idx];

    /* Wait if this buffer is still playing (with timeout) */
    int wait_loops = 0;
    while (!(hdr->dwFlags & WHDR_DONE) && (hdr->dwFlags & WHDR_INQUEUE)) {
        qemu_mutex_unlock(&d->lock);
        Sleep(1);
        qemu_mutex_lock(&d->lock);
        if (++wait_loops > 50) break;
    }

    /* Fill the large waveOut buffer by rendering multiple 256-sample frames */
    int16_t *out = (int16_t *)g_waveout.bufs[idx];
    int remaining = WAVEOUT_BUF_SAMPLES;
    int out_offset = 0;

    while (remaining > 0) {
        int chunk = (remaining < MIXER_FRAME_SAMPLES) ? remaining : MIXER_FRAME_SAMPLES;

        memset(d->monitor.frame_buf, 0, sizeof(d->monitor.frame_buf));

        /* Test tone (skip if muted) */
        if (g_test_tone.active && !g_audio_muted) {
            for (int i = 0; i < chunk; i++) {
                int16_t s = (int16_t)(sin(g_test_tone.phase) * g_test_tone.amplitude);
                d->monitor.frame_buf[i][0] = s;
                d->monitor.frame_buf[i][1] = s;
                g_test_tone.phase += g_test_tone.phase_inc;
                if (g_test_tone.phase >= 2.0 * M_PI)
                    g_test_tone.phase -= 2.0 * M_PI;
            }
        }

        /* Mix software voices (skip if muted) */
        if (!g_audio_muted)
            apu_mixer_render(d->monitor.frame_buf, chunk);

        /* Copy to waveOut buffer: silence while Audio > Mute is on, as the
         * sound back end plays (apu_xaudio2.h, xa2_muted) */
        if (xa2_muted())
            memset(out + out_offset * 2, 0, chunk * 2 * sizeof(int16_t));
        else
            memcpy(out + out_offset * 2, d->monitor.frame_buf, chunk * 2 * sizeof(int16_t));
        out_offset += chunk;
        remaining -= chunk;
    }

    /* Submit to waveOut */
    hdr->dwFlags &= ~WHDR_DONE;
    waveOutWrite(g_waveout.hwo, hdr, sizeof(WAVEHDR));

    g_waveout.next_buf = (idx + 1) % WAVEOUT_NUM_BUFS;
    g_waveout.frames_written++;
}

/* ============================================================
 * APU Test Tone - Direct waveOut sine generator
 *
 * Bypasses the VP pipeline entirely and writes a 440Hz sine wave
 * directly to the monitor frame_buf. This verifies that waveOut
 * output works correctly.
 * ============================================================ */

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

void mcpx_apu_play_test_tone(MCPXAPUState *d)
{
    if (!d) {
        recomp_log(RL_INFO, APU_TEST, " No APU state\n");
        return;
    }

    if (g_test_tone.active) {
        /* Toggle off */
        g_test_tone.active = false;
        recomp_log(RL_INFO, APU_TEST, " Test tone OFF\n");
        return;
    }

    /* 440Hz at 48kHz sample rate */
    g_test_tone.phase = 0.0;
    g_test_tone.phase_inc = 2.0 * M_PI * 440.0 / 48000.0;
    g_test_tone.amplitude = 6000;  /* ~18% of full scale */
    g_test_tone.active = true;

    /* Make sure waveOut is running - enable SECTL and resume APU thread */
    qemu_mutex_lock(&d->lock);
    qatomic_set(&d->regs[NV_PAPU_SECTL], NV_PAPU_SECTL_XCNTMODE & ~NV_PAPU_SECTL_XCNTMODE_OFF);
    qatomic_set(&d->regs[NV_PAPU_FECTL], NV_PAPU_FECTL_FEMETHMODE_FREE_RUNNING);
    /* Initialize empty voice lists so VP frame doesn't crash */
    qatomic_set(&d->regs[NV_PAPU_TVL2D], 0xFFFF);
    qatomic_set(&d->regs[NV_PAPU_TVL3D], 0xFFFF);
    qatomic_set(&d->regs[NV_PAPU_TVLMP], 0xFFFF);
    mcpx_apu_resume(d);
    qemu_mutex_unlock(&d->lock);

    recomp_log(RL_INFO, APU_TEST, " Test tone ON - 440Hz sine, amplitude=%d\n",
            g_test_tone.amplitude);
}
