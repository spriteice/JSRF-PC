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
#include <stdlib.h>
#include <string.h>
#include "apu.h"
#include "apu_xaudio2.h"
#include "fpconv.h"

/* ============================================================
 * Globals
 * ============================================================ */

uint8_t *g_apu_ram_ptr = NULL;
/* RECOMP_APU_WINDOW_ALL=1 sends every physical read back through the
 * contiguous window, the way it worked before the two routes were told
 * apart -- for comparing the two on one run. */
int g_apu_window_only = 0;

MCPXAPUState *g_state = NULL;

/* The APU port/main.c starts (mcpx_apu_init_standalone), whose registers
 * kernel_mmio.c sends it, and whose state the reports print. */
MCPXAPUState *g_apu_state = NULL;

/* Forward declarations for software mixer */
static void mixer_init(void);
static void mixer_render(int16_t frame_buf[][2], int num_samples);
static APUMixerVoice g_mixer_voices[APU_MIXER_MAX_VOICES];
static volatile int g_mixer_active_count = 0;
static CRITICAL_SECTION g_mixer_cs;
static bool g_mixer_initialized = false;
struct McpxApuDebug g_dbg;
struct McpxApuDebug g_dbg_cache;
int g_dbg_voice_monitor = -1;
uint64_t g_dbg_muted_voices[4] = { 0 };

/* Global audio mute — disables all AWD/mixer sound playback */
volatile int g_audio_muted = 0;  /* 0 = audio enabled */

/* ============================================================
 * Debug frame markers (minimal stubs)
 * ============================================================ */

void mcpx_debug_begin_frame(void) {}
void mcpx_debug_end_frame(void) {}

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
void mcpx_apu_debug_print(FILE *f, const char *prefix);
void mcpx_apu_debug_print(FILE *f, const char *prefix)
{
    extern MCPXAPUState *g_apu_state;
    extern unsigned long g_apu_notifies, g_apu_voice_offs;
    extern unsigned g_apu_fe_on, g_apu_fe_off, g_apu_fe_total;
    extern unsigned long g_apu_seg_done, g_apu_notify_ssl, g_apu_notify_persist;
    extern unsigned long g_apu_voices_seen, g_apu_stream_voices, g_apu_voices_paused;
    MCPXAPUState *d = g_apu_state;
    if (!d) { fprintf(f, "%sno APU\n", prefix); return; }
    fprintf(f,
            "%sSECTL=0x%08X(xcnt=%u) FECTL=0x%08X%s%s -> pipeline %s; "
            "IEN=0x%08X ISTS=0x%08X -- %lu notifications raised, %lu voices "
            "turned off; the title has sent %u methods (%u VOICE_ON, "
            "%u VOICE_OFF); streaming: %lu segments finished, %lu SSL "
            "notifications, %lu persist notifications; voices processed "
            "%lu (%lu in stream format, %lu paused)\n",
            prefix,
            (unsigned)qatomic_read(&d->regs[NV_PAPU_SECTL]),
            (unsigned)GET_MASK(qatomic_read(&d->regs[NV_PAPU_SECTL]),
                               NV_PAPU_SECTL_XCNTMODE),
            (unsigned)qatomic_read(&d->regs[NV_PAPU_FECTL]),
            (qatomic_read(&d->regs[NV_PAPU_FECTL])
             & NV_PAPU_FECTL_FEMETHMODE_TRAPPED) ? " TRAPPED" : "",
            (qatomic_read(&d->regs[NV_PAPU_FECTL])
             & NV_PAPU_FECTL_FEMETHMODE_HALTED) ? " HALTED" : "",
            ((GET_MASK(qatomic_read(&d->regs[NV_PAPU_SECTL]),
                       NV_PAPU_SECTL_XCNTMODE) != NV_PAPU_SECTL_XCNTMODE_OFF)
             && !(qatomic_read(&d->regs[NV_PAPU_FECTL])
                  & NV_PAPU_FECTL_FEMETHMODE_TRAPPED)
             && !(qatomic_read(&d->regs[NV_PAPU_FECTL])
                  & NV_PAPU_FECTL_FEMETHMODE_HALTED)) ? "RUNNING" : "STOPPED",
            (unsigned)qatomic_read(&d->regs[NV_PAPU_IEN]),
            (unsigned)qatomic_read(&d->regs[NV_PAPU_ISTS]),
            g_apu_notifies, g_apu_voice_offs,
            g_apu_fe_total, g_apu_fe_on, g_apu_fe_off,
            g_apu_seg_done, g_apu_notify_ssl, g_apu_notify_persist,
            g_apu_voices_seen, g_apu_stream_voices, g_apu_voices_paused);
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
        break;
    }

    /* Uncomment for register tracing:
     * fprintf(stderr, "[APU] read  [0x%05llX] size=%u -> 0x%08llX\n",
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
     * fprintf(stderr, "[APU] write [0x%05llX] size=%u <- 0x%08llX\n",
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
                fprintf(stderr, "[APU] started by the title"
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
 * Test tone state (used by monitor and test tone functions)
 * ============================================================ */

static struct {
    bool active;
    double phase;
    double phase_inc;
    int16_t amplitude;
} g_test_tone = { false, 0.0, 0.0, 0 };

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
        fprintf(stderr, "[APU] Sound back end open (apu_sdl.c)\n");
        return;
    }
    fprintf(stderr, "[APU] Sound back end (apu_sdl.c) didn't open, falling back to waveOut\n");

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
        fprintf(stderr, "[APU] waveOutOpen failed (error %u)\n", mr);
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

    fprintf(stderr, "[APU] waveOut audio output initialized (48kHz stereo 16-bit, %d buffers)\n",
            WAVEOUT_NUM_BUFS);
}

void mcpx_apu_monitor_finalize(MCPXAPUState *d)
{
    (void)d;
    if (xa2_is_active()) {
        xa2_shutdown();
        return;
    }
    if (!g_waveout.initialized) return;

    waveOutReset(g_waveout.hwo);
    for (int i = 0; i < WAVEOUT_NUM_BUFS; i++) {
        waveOutUnprepareHeader(g_waveout.hwo, &g_waveout.hdrs[i], sizeof(WAVEHDR));
    }
    waveOutClose(g_waveout.hwo);
    g_waveout.initialized = false;
    fprintf(stderr, "[APU] waveOut audio output shut down (%d frames written)\n",
            g_waveout.frames_written);
}

/* In a reference capture the guest's logic clock owns sample production.
 * The worker and the game thread transfer ownership under the APU lock. */
static int capture_clock;
/* The APU has made a frame once its 32 samples' time has passed, so a
 * pass's guest code finds the frames due by its step and never one made
 * ahead of it; what it reads of the APU's progress, such as a voice's
 * offset, depends on the step alone. The sound written is one frame behind,
 * after a first frame of silence, as a step's interval ends inside a frame
 * not yet made.
 * At 48 kHz a nominal NTSC step of 1001/60000 s can write at most
 * ceil(48000 * 1001 / 60000) samples, which end at most one frame more than
 * they hold whole. */
enum {
    CAPTURE_RATE = 48000,
    CAPTURE_STEP_NUM = 1001,
    CAPTURE_STEP_DEN = 60000,
    CAPTURE_MAX_SAMPLES = (CAPTURE_RATE * CAPTURE_STEP_NUM + CAPTURE_STEP_DEN - 1) / CAPTURE_STEP_DEN,
    CAPTURE_MAX_FRAMES = CAPTURE_MAX_SAMPLES / NUM_SAMPLES_PER_FRAME + 1
};
typedef int16_t CaptureBlock[NUM_SAMPLES_PER_FRAME][2]; /* stereo */
static CaptureBlock capture_block, capture_fifo[CAPTURE_MAX_FRAMES];
static size_t capture_held;
static size_t capture_left;
static uint64_t capture_samples, capture_due, capture_made; /* samples written, and to write by the pass's end; frames */
static uint32_t capture_tick;
/* Asked for by a guest VOICE_OFF, for the next IRQL drop of the thread that
 * wrote it (apu_capture_early_frame). Thread-local, so another thread that
 * lowers IRQL in between can't take it: the frame comes at the same point of
 * the stopping thread's own code, however the threads interleave. */
static _Thread_local int capture_requested;

/* Under the APU lock, as every frame is made. */
int apu_capture_clocked(void)
{
    return capture_clock;
}

void mcpx_apu_monitor_frame(MCPXAPUState *d)
{
    if (capture_clock) return; /* capture mixes each DSP slice, before device mute */
    if ((d->ep_frame_div + 1) % 8) {
        return;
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
     * on top rather than in place of it. mixer_render already accumulates.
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
        { static int mute = -1;
          /* The VALUE, not merely the presence of the variable.
           *
           * This used to mute whenever RECOMP_MUTE was set at all, so the
           * documented way to turn sound on -- RECOMP_MUTE=0 -- muted exactly
           * as hard as RECOMP_MUTE=1 did, and every measurement taken while
           * "unmuted" was taken on a silenced output. */
          if (mute < 0) { const char *v = getenv("RECOMP_MUTE");
                          mute = v ? atoi(v) : 0; }
          g_audio_muted = mute; }

        if (g_audio_muted)
            memset(d->monitor.frame_buf, 0, sizeof(d->monitor.frame_buf));
        else
            mixer_render(d->monitor.frame_buf, chunk);

        /* RECOMP_APU_STATS says whether anything is actually in it. "The
         * audio device opened" and "the audio device is playing sound" are
         * different claims and only one of them is worth making. */
        { static int stats = -1; static int64_t last_ms; static int peak;
          int i;
          if (stats < 0) stats = getenv("RECOMP_APU_STATS") ? 1 : 0;
          if (stats) {
              int64_t now = qemu_clock_get_ms(QEMU_CLOCK_REALTIME);
              for (i = 0; i < chunk; i++) {
                  int a = d->monitor.frame_buf[i][0];
                  if (a < 0) a = -a;
                  if (a > peak) peak = a;
              }
              if (!last_ms) last_ms = now;
              if (now - last_ms >= 1000) {
                  fprintf(stderr, "[APU] output peak %d/32767 (%s)\n", peak,
                          peak ? "audible" : "SILENT");
                  fflush(stderr);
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
            mixer_render(d->monitor.frame_buf, chunk);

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
    static int t = -1;
    if (t < 0) {
        const char *v = getenv("RECOMP_APU_RING_MS");
        int ms = v ? atoi(v) : 0;
        t = (ms > 0 ? ms : 40) * 48;
    }
    return t;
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
        if (getenv("RECOMP_APU_STATS")) {
            int na = 0, i;
            for (i = 0; i < 256; i++) na += g_dbg.vp.v[i].active ? 1 : 0;
            fprintf(stderr, "[APU] %d frames/s, %d voices active\n",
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

    { static int no_vp = -1; if (no_vp < 0) no_vp = getenv("RECOMP_APU_NO_VP") ? 1 : 0;
      if (!no_vp) mcpx_apu_vp_frame(d, mixbins); }
    mcpx_apu_dsp_frame(d, mixbins);
    mcpx_apu_monitor_frame(d);

    d->ep_frame_div++;

    mcpx_debug_end_frame();
}

static uint64_t capture_end(uint32_t tick)
{
    return ((uint64_t)tick + 1) * CAPTURE_RATE * CAPTURE_STEP_NUM / CAPTURE_STEP_DEN;
}

int apu_capture_start(void)
{
    MCPXAPUState *d = g_apu_state;
    if (!d) return 0;
    qemu_mutex_lock(&d->lock);
    capture_tick = 0;
    capture_due = capture_end(capture_tick);
    capture_samples = capture_made = capture_held = 0;
    memset(capture_block, 0, sizeof capture_block);
    capture_left = NUM_SAMPLES_PER_FRAME;
    capture_requested = 0;
    capture_clock = 1;
    qemu_cond_signal(&d->cond);
    qemu_mutex_unlock(&d->lock);
    return 1;
}

/* The guest lock serializes VOICE_OFF, the IRQL drop and the end of the
 * pass. Most drops have nothing to do, even in capture. Keep that check
 * to one load without taking the APU lock. */
void apu_capture_request_frame(void)
{
    if (capture_clock) capture_requested = 1;
}

int apu_capture_armed(void)
{
    return capture_requested;
}

void apu_capture_disarm(void)
{
    capture_requested = 0;
}

/* Mix exactly one VP slice, before device mute, wherever in the pass
 * the guest needs it. se_frame advances the encode processor's index. */
static void capture_frame(MCPXAPUState *d, CaptureBlock block)
{
    uint32_t counter = GET_MASK(qatomic_read(&d->regs[NV_PAPU_SECTL]), NV_PAPU_SECTL_XCNTMODE);
    uint32_t mode = qatomic_read(&d->regs[NV_PAPU_FECTL]) & NV_PAPU_FECTL_FEMETHMODE;
    if (counter != NV_PAPU_SECTL_XCNTMODE_OFF &&
        (mode == NV_PAPU_FECTL_FEMETHMODE_FREE_RUNNING || mode == NV_PAPU_FECTL_FEMETHMODE_TRAPPED)) {
        unsigned offset = (d->ep_frame_div % VP_FRAMES_PER_EP_FRAME) * NUM_SAMPLES_PER_FRAME;
        se_frame(d);
        memcpy(block, &d->monitor.frame_buf[offset], sizeof(CaptureBlock));
    } else {
        extern void mcpx_apu_dsp_ack_tick(MCPXAPUState *);
        mcpx_apu_dsp_ack_tick(d);
        memset(block, 0, sizeof(CaptureBlock));
        d->ep_frame_div++;
    }
    mixer_render(block, NUM_SAMPLES_PER_FRAME);
    capture_made++;
}

/* As in port/capture.c, a failed capture must never finish its interval. */
static void capture_fail(uint32_t tick, const char *why)
{
    fprintf(stderr, "[CAPTURE] tick %u: %s\n", tick, why);
    fflush(stderr);
    _Exit(EXIT_FAILURE);
}

int apu_capture_early_frame(void)
{
    extern bool mcpx_apu_vp_has_idle_voice(MCPXAPUState *);
    MCPXAPUState *d = g_apu_state;
    if (!apu_capture_armed()) return 0;
    qemu_mutex_lock(&d->lock);
    if (!capture_clock ||
        GET_MASK(d->regs[NV_PAPU_SECTL], NV_PAPU_SECTL_XCNTMODE) == NV_PAPU_SECTL_XCNTMODE_OFF ||
        (d->regs[NV_PAPU_FECTL] & NV_PAPU_FECTL_FEMETHMODE) != NV_PAPU_FECTL_FEMETHMODE_FREE_RUNNING ||
        !(d->regs[NV_PAPU_FETFORCE1] & NV_PAPU_FETFORCE1_SE2FE_IDLE_VOICE) ||
        !mcpx_apu_vp_has_idle_voice(d)) {
        apu_capture_disarm();
        qemu_mutex_unlock(&d->lock);
        return 0;
    }
    /* A trap holds one report. The guest can clear it and ask again,
     * but it must never make any of the next pass's frames. */
    if (capture_made >= capture_due / NUM_SAMPLES_PER_FRAME)
        capture_fail(capture_tick, "idle voice report due but no whole APU frame fits");
    capture_frame(d, capture_fifo[capture_held++]);
    qemu_mutex_unlock(&d->lock);
    return 1;
}

/* Makes the frames due by the pass's end, less those its guest code asked
 * for early. Keep the fractional sample and the unwritten rest of a frame
 * across pass boundaries. */
int apu_capture_pass(uint32_t tick, FILE *out)
{
    MCPXAPUState *d = g_apu_state;
    size_t next = 0;
    int ok = 1;
    qemu_mutex_lock(&d->lock);
    if (tick != capture_tick)
        capture_fail(tick, "nonconsecutive audio pass");
    while (capture_samples < capture_due && ok) {
        size_t remaining = (size_t)(capture_due - capture_samples);
        size_t count = remaining < capture_left ? remaining : capture_left;
        ok = fwrite(capture_block + NUM_SAMPLES_PER_FRAME - capture_left, sizeof capture_block[0], count, out) == count;
        capture_samples += count;
        capture_left -= count;
        if (!capture_left) {
            if (next < capture_held)
                memcpy(capture_block, capture_fifo[next++], sizeof capture_block);
            else
                capture_frame(d, capture_block);
            capture_left = NUM_SAMPLES_PER_FRAME;
        }
    }
    capture_held = 0;
    capture_due = capture_end(++capture_tick);
    qemu_mutex_unlock(&d->lock);
    return ok;
}

/* ============================================================
 * APU frame thread (background processing)
 * ============================================================ */

int g_apu_throttle_resets; int64_t g_apu_throttle_lost_us;

static void *mcpx_apu_frame_thread(void *arg)
{
    MCPXAPUState *d = MCPX_APU_DEVICE(arg);
    /* RECOMP_APU_STATS: what the loop did each second -- frames through
     * the whole pipeline, and frames where the APU was not running (counter
     * mode off, front end trapped or halted), which re-send the previous
     * output (see the lightweight branch). */
    int st_on = getenv("RECOMP_APU_STATS") ? 1 : 0;
    int64_t st_last = 0; int st_full = 0, st_off = 0, st_trap = 0, st_halt = 0,
            st_run = 0, st_longest = 0;
    int64_t st_trap_us = 0, st_halt_us = 0, st_run_us = 0, st_longest_us = 0;
    int st_ran_trapped = 0;
    qemu_mutex_lock(&d->lock);

    while (!qatomic_read(&d->exiting)) {
        if (capture_clock || (d->pause_requested && !g_test_tone.active && !g_mixer_active_count)) {
            d->is_idle = true;
            qemu_cond_signal(&d->idle_cond);
            qemu_cond_wait(&d->cond, &d->lock);
            d->is_idle = false;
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
                && !g_test_tone.active && !g_mixer_active_count) {
                extern void mcpx_apu_dsp_ack_tick(MCPXAPUState *d);
                int64_t t0 = qemu_clock_get_us(QEMU_CLOCK_REALTIME);
                mcpx_apu_dsp_ack_tick(d);
                qemu_cond_timedwait(&d->cond, &d->lock, 1);
                if (st_on) {
                    int64_t w = qemu_clock_get_us(QEMU_CLOCK_REALTIME) - t0;
                    if (mode == NV_PAPU_FECTL_FEMETHMODE_TRAPPED) st_trap_us += w;
                    else st_halt_us += w;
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
        if (capture_clock) continue; /* ownership changed while throttle released the lock */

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
            int64_t now = qemu_clock_get_ms(QEMU_CLOCK_REALTIME);
            if (apu_active) { st_full++; st_run = 0; }
            else {
                if (xcntmode == NV_PAPU_SECTL_XCNTMODE_OFF) st_off++;
                else if (femode == NV_PAPU_FECTL_FEMETHMODE_TRAPPED) st_trap++;
                else st_halt++;
                if (++st_run > st_longest) st_longest = st_run;
            }
            if (!st_last) st_last = now;
            if (now - st_last >= 1000) {
                fprintf(stderr, "[APU] loop: %d full (%d of them trapped), %d re-sent (off %d, "
                        "trapped %d, halted %d; longest %d frames); waited out traps %.1f ms, "
                        "halts %.1f ms (longest %.1f ms); %d throttle resets losing %.1f ms; "
                        "ring %d frames\n",
                        st_full, st_ran_trapped, st_off + st_trap + st_halt, st_off, st_trap,
                        st_halt, st_longest, st_trap_us / 1000.0, st_halt_us / 1000.0,
                        st_longest_us / 1000.0, g_apu_throttle_resets,
                        g_apu_throttle_lost_us / 1000.0, xa2_ring_level());
                st_full = st_off = st_trap = st_halt = st_longest = 0; st_ran_trapped = 0;
                st_trap_us = st_halt_us = st_longest_us = 0;
                g_apu_throttle_resets = 0; g_apu_throttle_lost_us = 0;
                st_last = now;
            }
        }
        if (apu_active && !g_test_tone.active) {
            /* Full pipeline: VP voices → DSP → monitor → waveOut */
            se_frame(d);
        } else {
            /* Lightweight: just monitor frame (test tone + software mixer) */
            extern void mcpx_apu_dsp_ack_tick(MCPXAPUState *d);
            mcpx_apu_dsp_ack_tick(d);
            mcpx_apu_monitor_frame(d);
            d->ep_frame_div++;
        }
    }

    qemu_mutex_unlock(&d->lock);
    return NULL;
}

/* ============================================================
 * Wait for idle / resume helpers
 * ============================================================ */

static void mcpx_apu_wait_for_idle(MCPXAPUState *d)
{
    d->pause_requested = true;
    qemu_cond_signal(&d->cond);
    while (!d->is_idle) {
        qemu_cond_wait(&d->idle_cond, &d->lock);
    }
}

static void mcpx_apu_resume(MCPXAPUState *d)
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

/* ============================================================
 * Public API: Init / Shutdown
 * ============================================================ */

MCPXAPUState *mcpx_apu_init_standalone(uint8_t *ram_ptr)
{
    MCPXAPUState *d = (MCPXAPUState *)calloc(1, sizeof(MCPXAPUState));
    if (!d) {
        fprintf(stderr, "[APU] Failed to allocate MCPXAPUState\n");
        return NULL;
    }

    g_apu_ram_ptr = ram_ptr;
    g_apu_window_only = getenv("RECOMP_APU_WINDOW_ALL") ? 1 : 0;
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
    mixer_init();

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
    if (!getenv("RECOMP_APU_START_PAUSED"))
        mcpx_apu_resume(d);
    qemu_mutex_unlock(&d->lock);

    fprintf(stderr, "[APU] MCPX APU initialized (standalone)\n");
    fprintf(stderr, "[APU]   RAM pointer: %p\n", (void *)ram_ptr);
    fprintf(stderr, "[APU]   MMIO base: 0xFE800000 (512KB)\n");
    fprintf(stderr, "[APU]   VP: %d max voices, %d samples/frame\n",
            MCPX_HW_MAX_VOICES, NUM_SAMPLES_PER_FRAME);
    return d;
}

void mcpx_apu_shutdown(MCPXAPUState *d)
{
    if (!d) return;

    fprintf(stderr, "[APU] Shutting down MCPX APU...\n");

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
    fprintf(stderr, "[APU] Shutdown complete\n");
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
        fprintf(stderr, "[APU-TEST] No APU state\n");
        return;
    }

    if (g_test_tone.active) {
        /* Toggle off */
        g_test_tone.active = false;
        fprintf(stderr, "[APU-TEST] Test tone OFF\n");
        return;
    }

    /* 440Hz at 48kHz sample rate */
    g_test_tone.phase = 0.0;
    g_test_tone.phase_inc = 2.0 * M_PI * 440.0 / 48000.0;
    g_test_tone.amplitude = 6000;  /* ~18% of full scale */
    g_test_tone.active = true;

    /* Make sure waveOut is running - enable SECTL and resume APU thread */
    qemu_mutex_lock(&d->lock);
    d->regs[NV_PAPU_SECTL] = NV_PAPU_SECTL_XCNTMODE & ~NV_PAPU_SECTL_XCNTMODE_OFF;
    d->regs[NV_PAPU_FECTL] = NV_PAPU_FECTL_FEMETHMODE_FREE_RUNNING;
    /* Initialize empty voice lists so VP frame doesn't crash */
    d->regs[NV_PAPU_TVL2D] = 0xFFFF;
    d->regs[NV_PAPU_TVL3D] = 0xFFFF;
    d->regs[NV_PAPU_TVLMP] = 0xFFFF;
    mcpx_apu_resume(d);
    qemu_mutex_unlock(&d->lock);

    fprintf(stderr, "[APU-TEST] Test tone ON - 440Hz sine, amplitude=%d\n",
            g_test_tone.amplitude);
}

/* ============================================================
 * Software mixer - mixes DirectSound buffers to waveOut
 *
 * This bypasses the VP hardware voice pipeline entirely.
 * DirectSound buffers register PCM data here, and the APU
 * frame thread mixes them into the monitor frame_buf.
 * ============================================================ */

static void mixer_init(void)
{
    if (g_mixer_initialized) return;
    InitializeCriticalSection(&g_mixer_cs);
    memset(g_mixer_voices, 0, sizeof(g_mixer_voices));
    g_mixer_initialized = true;
}

int apu_mixer_alloc_voice(void)
{
    if (!g_mixer_initialized) mixer_init();
    EnterCriticalSection(&g_mixer_cs);
    for (int i = 0; i < APU_MIXER_MAX_VOICES; i++) {
        if (!g_mixer_voices[i].active && !g_mixer_voices[i].pcm_data) {
            g_mixer_voices[i].volume = 1.0f;
            g_mixer_voices[i].sample_rate = 44100;
            g_mixer_voices[i].num_channels = 2;
            LeaveCriticalSection(&g_mixer_cs);
            return i;
        }
    }
    LeaveCriticalSection(&g_mixer_cs);
    return -1;
}

void apu_mixer_free_voice(int slot)
{
    if (slot < 0 || slot >= APU_MIXER_MAX_VOICES) return;
    EnterCriticalSection(&g_mixer_cs);
    apu_mixer_stop(slot);
    g_mixer_voices[slot].pcm_data = NULL;
    g_mixer_voices[slot].pcm_bytes = 0;
    g_mixer_voices[slot].play_offset = 0;
    LeaveCriticalSection(&g_mixer_cs);
}

APUMixerVoice *apu_mixer_get_voice(int slot)
{
    if (slot < 0 || slot >= APU_MIXER_MAX_VOICES) return NULL;
    return &g_mixer_voices[slot];
}

int apu_mixer_set_position(int slot, uint32_t byte_offset)
{
    if (slot < 0 || slot >= APU_MIXER_MAX_VOICES) return 0;
    EnterCriticalSection(&g_mixer_cs);
    APUMixerVoice *v = &g_mixer_voices[slot];
    uint32_t frame_bytes = v->num_channels * sizeof(int16_t);
    int valid = (v->num_channels == 1 || v->num_channels == 2) &&
                byte_offset < v->pcm_bytes &&
                byte_offset / frame_bytes < v->pcm_bytes / frame_bytes;
    if (valid) v->play_offset = ((uint64_t)(byte_offset / frame_bytes)) << 16;
    LeaveCriticalSection(&g_mixer_cs);
    return valid;
}

void apu_mixer_get_state(int slot, uint32_t *byte_offset, int *active, int *looping)
{
    if (byte_offset) *byte_offset = 0;
    if (active) *active = 0;
    if (looping) *looping = 0;
    if (slot < 0 || slot >= APU_MIXER_MAX_VOICES) return;
    EnterCriticalSection(&g_mixer_cs);
    APUMixerVoice *v = &g_mixer_voices[slot];
    if (byte_offset) *byte_offset = (uint32_t)(v->play_offset >> 16) *
                                    v->num_channels * sizeof(int16_t);
    if (active) *active = v->active;
    if (looping) *looping = v->active && v->looping;
    LeaveCriticalSection(&g_mixer_cs);
}

void apu_mixer_play(int slot, int looping)
{
    if (g_audio_muted) return;
    if (slot < 0 || slot >= APU_MIXER_MAX_VOICES) return;
    EnterCriticalSection(&g_mixer_cs);
    APUMixerVoice *v = &g_mixer_voices[slot];
    if (!v->pcm_data || (v->num_channels != 1 && v->num_channels != 2) ||
        v->pcm_bytes < v->num_channels * sizeof(int16_t)) {
        LeaveCriticalSection(&g_mixer_cs);
        return;
    }
    v->looping = looping;
    if (!v->active) InterlockedIncrement((volatile LONG *)&g_mixer_active_count);
    v->active = 1;

    static int play_log_count = 0;
    if (play_log_count < 20) {
        fprintf(stderr, "[APU-MIX] Play voice %d: %u bytes, %u ch, %u Hz, vol=%.2f, loop=%d\n",
                slot, v->pcm_bytes, v->num_channels, v->sample_rate, v->volume, looping);
        play_log_count++;
    }
    LeaveCriticalSection(&g_mixer_cs);

    /* The frame thread takes the APU lock before the mixer lock. */
    extern MCPXAPUState *g_state;
    if (g_state) {
        qemu_mutex_lock(&g_state->lock);
        g_state->pause_requested = false;
        qemu_cond_signal(&g_state->cond);
        qemu_mutex_unlock(&g_state->lock);
    }
}

void apu_mixer_stop(int slot)
{
    if (slot < 0 || slot >= APU_MIXER_MAX_VOICES) return;
    EnterCriticalSection(&g_mixer_cs);
    if (g_mixer_voices[slot].active) {
        g_mixer_voices[slot].active = 0;
        InterlockedDecrement((volatile LONG *)&g_mixer_active_count);
    }
    LeaveCriticalSection(&g_mixer_cs);
}

/* Mix all active voices into frame_buf. Called from mcpx_apu_monitor_frame.
 * Keep 16 fractional bits in a wide offset so buffers can exceed 65536 frames. */
static void mixer_render(int16_t frame_buf[][2], int num_samples)
{
    if (!g_mixer_initialized) return;
    EnterCriticalSection(&g_mixer_cs);

    for (int v = 0; v < APU_MIXER_MAX_VOICES; v++) {
        APUMixerVoice *voice = &g_mixer_voices[v];
        if (!voice->active || !voice->pcm_data || voice->pcm_bytes == 0)
            continue;

        uint32_t total_frames = voice->pcm_bytes / sizeof(int16_t);
        if (voice->num_channels == 2) total_frames /= 2;
        if (total_frames == 0) continue;

        /* Fixed-point 16.16 increment per output sample */
        uint64_t inc = ((uint64_t)voice->sample_rate << 16) / 48000;
        uint64_t pos = voice->play_offset;
        uint64_t end = (uint64_t)total_frames << 16;
        float vol = voice->volume;

        for (int i = 0; i < num_samples; i++) {
            uint32_t src_frame = pos >> 16;

            if (src_frame >= total_frames) {
                if (voice->looping) {
                    pos %= end;
                    src_frame = (uint32_t)(pos >> 16);
                } else {
                    pos = 0;
                    voice->active = 0;
                    InterlockedDecrement((volatile LONG *)&g_mixer_active_count);
                    break;
                }
            }

            int32_t left, right;
            if (voice->num_channels >= 2) {
                left  = (int32_t)(voice->pcm_data[src_frame * 2] * vol);
                right = (int32_t)(voice->pcm_data[src_frame * 2 + 1] * vol);
            } else {
                left = right = (int32_t)(voice->pcm_data[src_frame] * vol);
            }

            /* Accumulate (mix) into frame_buf with clamping */
            int32_t mixed_l = frame_buf[i][0] + left;
            int32_t mixed_r = frame_buf[i][1] + right;
            if (mixed_l > 32767) mixed_l = 32767;
            if (mixed_l < -32768) mixed_l = -32768;
            if (mixed_r > 32767) mixed_r = 32767;
            if (mixed_r < -32768) mixed_r = -32768;
            frame_buf[i][0] = (int16_t)mixed_l;
            frame_buf[i][1] = (int16_t)mixed_r;

            pos += inc;
        }

        voice->play_offset = pos;
        uint32_t end_frame = pos >> 16;
        if (end_frame >= total_frames) {
            if (voice->looping) {
                voice->play_offset = pos % end;
            } else if (voice->active) {
                voice->play_offset = 0;
                voice->active = 0;
                InterlockedDecrement((volatile LONG *)&g_mixer_active_count);
            }
        }
    }
    LeaveCriticalSection(&g_mixer_cs);
}
