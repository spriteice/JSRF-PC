/* Run with: python tests/apu_mix/run.py
 *
 * One stereo voice through src/apu/apu_vp.c and apu_dsp.c as they are: voice
 * 68 in the format of JSRF's music (16-bit stereo, looped), a constant on
 * each side (left 0.5, right -0.25), its channels at full volume into two
 * mixbins and the other six off. Twenty frames, two and a half times round
 * the eight sub-frames of the encode processor's frame, then the last sample
 * the device would get. The argument is the mixbin the right channel goes
 * to: 1 (front right), or 10 (the reverb send, which the fold to stereo
 * leaves out). run.py runs each with the fold and with RECOMP_APU_MIX=xemu.
 *
 * With "lock" in place of the mixbin, the right channel starts in 10, and on
 * the twentieth frame another thread does what the title does to change a
 * voice: locks it with VOICE_LOCK, moves the right channel to 1 with
 * SET_VOICE_CFG_VBIN, and unlocks it. The voice is locked before the frame
 * starts and changed only once the frame has begun; the frame must wait
 * for the unlock (the thread finds it waiting, not finished) and mix the
 * channel into 1.
 *
 * With "hrtf", voice 5 is a mono 3D voice with an HRTF setting for a sound
 * on the left: the right ear's taps a quarter the size of the left's, and
 * the delay on the left, the louder ear. Its four volumes are full into the
 * HRTF submixes, the crosstalk bins, listed as DirectSound lists them:
 * front left, back left, front right, back right. With Audio > Audio
 * effects (RECOMP_APU_GPFX), the voice is placed from its setting, and
 * each ear goes to its own side, so the right side is down by three
 * quarters of a quarter's 12 dB, 9 dB, and the left is as loud as with no
 * setting; without, both sides are the same.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "apu_state.h"

uint8_t *g_apu_ram_ptr;
int g_apu_window_only = 1;
struct McpxApuDebug g_dbg;
int g_dbg_voice_monitor = -1;

void mcpx_apu_vp_write(void *opaque, hwaddr addr, uint64_t val, unsigned int size);

#define VOICES 0x100000u            /* the voice array */
#define SGE    0x200000u            /* the page table the voice's buffer goes through */
#define DATA   0x300000u            /* the buffer */
#define FRAMES 4096                 /* stereo frames in it */

static void put(uint32_t addr, uint32_t value)
{
    memcpy(g_apu_ram_ptr + addr, &value, 4);
}

/* The title's side of the "lock" case, and what the two threads share */
static struct {
    MCPXAPUState *d;
    QemuCond cond;                  /* with d->lock */
    int locked, frame_started, in_frame, waited, stop, reuse;
} t;

static void *title_thread(void *arg)
{
    (void)arg;
    mcpx_apu_vp_write(t.d, NV1BA0_PIO_SET_CURRENT_VOICE, 68, 4);
    mcpx_apu_vp_write(t.d, NV1BA0_PIO_VOICE_LOCK, 1, 4);
    qemu_mutex_lock(&t.d->lock);
    t.locked = 1;
    qemu_cond_signal(&t.cond);
    /* d->lock is free again only while the frame waits, or once it is done */
    while (!t.frame_started)
        qemu_cond_wait(&t.cond, &t.d->lock);
    t.waited = t.in_frame;
    qemu_mutex_unlock(&t.d->lock);
    if (t.stop) {
        mcpx_apu_vp_write(t.d, NV1BA0_PIO_VOICE_OFF, 68, 4);
        if (t.reuse) {
            qatomic_set(&t.d->regs[NV_PAPU_TVL2D], 0xffff);
            mcpx_apu_vp_write(t.d, NV1BA0_PIO_SET_ANTECEDENT_VOICE,
                              NV1BA0_PIO_SET_ANTECEDENT_VOICE_LIST_2D_TOP << 16, 4);
            mcpx_apu_vp_write(t.d, NV1BA0_PIO_VOICE_ON, 68, 4);
            mcpx_apu_vp_write(t.d, NV1BA0_PIO_SET_VOICE_BUF_CBO, 37, 4);
        }
    } else
        mcpx_apu_vp_write(t.d, NV1BA0_PIO_SET_VOICE_CFG_VBIN, 0 | 1 << 5, 4);
    mcpx_apu_vp_write(t.d, NV1BA0_PIO_VOICE_LOCK, 0, 4);
    return NULL;
}

/* The "hrtf" case: voice 5, mono, placed by its HRTF setting. */
#define HRTF_VOICE   5u
#define HRTF_ENTRY   3u
#define UNHEARD_BIN  20u            /* a bin the fold leaves out, for the voice's other four */
#define EAR_FULL     124            /* an HRIR tap, a signed byte of 128ths */
#define EAR_QUARTER  31
#define EAR_LATE     (4 << 9)       /* the delay, in samples to 9 bits: 4, on the left */

static int hrtf_case(MCPXAPUState *d)
{
    uint32_t voice = VOICES + HRTF_VOICE * NV_PAVS_SIZE;
    float mixbins[NUM_MIXBINS][NUM_SAMPLES_PER_FRAME];
    const int16_t sample = 16384;
    int i, last;

    for (i = 0; i < 2 * FRAMES; i++)
        memcpy(g_apu_ram_ptr + DATA + 2 * i, &sample, 2);
    d->regs[NV_PAPU_TVL2D] = 0xFFFF;
    d->regs[NV_PAPU_TVL3D] = HRTF_VOICE;
    put(voice + NV_PAVS_VOICE_CFG_VBIN, UNHEARD_BIN << 21 | UNHEARD_BIN << 26);
    put(voice + NV_PAVS_VOICE_CFG_FMT, 0x5201E000 | UNHEARD_BIN | UNHEARD_BIN << 5);
    put(voice + NV_PAVS_VOICE_PAR_STATE, NV_PAVS_VOICE_PAR_STATE_ACTIVE_VOICE);
    put(voice + NV_PAVS_VOICE_PAR_NEXT, 2 * FRAMES - 1);
    put(voice + NV_PAVS_VOICE_TAR_VOLA, 0x000F000F);            /* the HRTF submixes full */
    put(voice + NV_PAVS_VOICE_TAR_VOLB, 0x000F000F);
    put(voice + NV_PAVS_VOICE_TAR_VOLC, 0xFFFFFFFF);            /* the other four off */
    put(voice + NV_PAVS_VOICE_TAR_PITCH_LINK, 0x0000FFFF);

    mcpx_apu_dsp_init(d);
    mcpx_apu_vp_write(d, NV1BA0_PIO_SET_HRTF_SUBMIXES, 6 | 8 << 8 | 7 << 16 | 9 << 24, 4);
    mcpx_apu_vp_write(d, NV1BA0_PIO_SET_HRTF_HEADROOM, 0, 4);
    mcpx_apu_vp_write(d, NV1BA0_PIO_SET_CURRENT_HRTF_ENTRY, HRTF_ENTRY, 4);
    mcpx_apu_vp_write(d, NV1BA0_PIO_SET_HRIR,                     /* left, then right */
                      (uint32_t)EAR_FULL | (uint32_t)EAR_QUARTER << 8, 4);
    for (i = 1; i < 15; i++)
        mcpx_apu_vp_write(d, NV1BA0_PIO_SET_HRIR + 4 * (uint32_t)i, 0, 4);
    mcpx_apu_vp_write(d, NV1BA0_PIO_SET_HRIR_X, (uint32_t)EAR_LATE << 16, 4);
    mcpx_apu_vp_write(d, NV1BA0_PIO_SET_CURRENT_VOICE, HRTF_VOICE, 4);
    mcpx_apu_vp_write(d, NV1BA0_PIO_SET_VOICE_TAR_HRTF, HRTF_ENTRY, 4);
    for (i = 0; i < 20; i++) {
        memset(mixbins, 0, sizeof mixbins);
        mcpx_apu_vp_frame(d, mixbins);
        mcpx_apu_dsp_frame(d, mixbins);
        d->ep_frame_div++;
    }
    last = (int)((d->ep_frame_div - 1) % 8) * NUM_SAMPLES_PER_FRAME + NUM_SAMPLES_PER_FRAME - 1;
    printf("hrtf: left %d, right %d\n", d->monitor.frame_buf[last][0],
           d->monitor.frame_buf[last][1]);
    return 0;
}

/* Frees what main allocates, the DSP state included, and returns status:
 * every return goes through it, so the leak check finds nothing. */
static int done(MCPXAPUState *d, int status)
{
    if (d) {
        mcpx_apu_capture_end();
        if (g_apu_ram_ptr) {
            mcpx_apu_vp_finalize(d);
            qemu_cond_destroy(&d->cond);
            qemu_mutex_destroy(&d->lock);
        }
        free(d->gp.dsp);
        free(d->ep.dsp);
        free(d);
    }
    free(g_apu_ram_ptr);
    g_apu_ram_ptr = NULL;
    return status;
}

int main(int argc, char **argv)
{
    t.reuse = argc > 1 && !strcmp(argv[1], "reuse");
    t.stop = t.reuse || (argc > 1 && !strcmp(argv[1], "stop"));
    int lock = t.stop || (argc > 1 && !strcmp(argv[1], "lock"));
    int capture = argc > 1 && !strcmp(argv[1], "capture");
    unsigned right_bin = lock ? 10 : 1;
    if (!lock && !capture && argc > 1 && strcmp(argv[1], "ends"))
        right_bin = (unsigned)atoi(argv[1]);
    MCPXAPUState *d = calloc(1, sizeof *d);
    float mixbins[NUM_MIXBINS][NUM_SAMPLES_PER_FRAME];
    uint32_t voice = VOICES + 68 * NV_PAVS_SIZE;
    const int16_t frame[2] = { 16384, -8192 };
    int i, last;

    g_apu_ram_ptr = calloc(1, 64u << 20);
    if (!d || !g_apu_ram_ptr) return done(d, 1);
    qemu_mutex_init(&d->lock);
    qemu_cond_init(&d->cond);
    mcpx_apu_vp_init(d);
    d->ram_ptr = g_apu_ram_ptr;
    for (i = 0; i < FRAMES; i++)
        memcpy(g_apu_ram_ptr + DATA + 4 * i, frame, 4);
    for (i = 0; i < FRAMES * 4 / 4096; i++)
        put(SGE + 8 * i, DATA + 4096 * i);

    d->regs[NV_PAPU_VPVADDR] = VOICES;
    d->regs[NV_PAPU_VPSGEADDR] = SGE;
    if (argc > 1 && !strcmp(argv[1], "hrtf"))
        return done(d, hrtf_case(d));
    d->regs[NV_PAPU_TVL2D] = 68;
    d->regs[NV_PAPU_TVL3D] = 0xFFFF;
    d->regs[NV_PAPU_TVLMP] = 0xFFFF;

    put(voice + NV_PAVS_VOICE_CFG_VBIN, 0 | right_bin << 5);   /* left into 0 */
    put(voice + NV_PAVS_VOICE_CFG_FMT, 0x5A01E000);
    put(voice + NV_PAVS_VOICE_CFG_HRTF_TARGET, 0xFFFF);
    put(voice + NV_PAVS_VOICE_PAR_STATE, NV_PAVS_VOICE_PAR_STATE_ACTIVE_VOICE);
    put(voice + NV_PAVS_VOICE_PAR_NEXT, FRAMES - 1);            /* the end of the buffer */
    put(voice + NV_PAVS_VOICE_TAR_VOLA, 0x000F000F);            /* 0 and 1 full, 6 and 7 off */
    put(voice + NV_PAVS_VOICE_TAR_VOLB, 0xFFFFFFFF);            /* 2 and 3 off */
    put(voice + NV_PAVS_VOICE_TAR_VOLC, 0xFFFFFFFF);            /* 4 and 5 off */
    put(voice + NV_PAVS_VOICE_TAR_PITCH_LINK, 0x0000FFFF);      /* 48 kHz, the last voice */

    if (argc > 1 && !strcmp(argv[1], "ends")) {
        const unsigned sizes[] = {1, 31, 32, 33, 127, 128, 129};
        unsigned state = voice + NV_PAVS_VOICE_PAR_STATE;
        unsigned active = NV_PAVS_VOICE_PAR_STATE_ACTIVE_VOICE;
        for (unsigned k = 0; k < sizeof sizes / sizeof sizes[0]; k++) {
            unsigned n = sizes[k];
            memset(g_apu_ram_ptr + DATA, 0, 4 * (n - 1));
            memcpy(g_apu_ram_ptr + DATA + 4 * (n - 1), frame, 4);
            put(voice + NV_PAVS_VOICE_CFG_FMT, 0x5A01E000 & ~NV_PAVS_VOICE_CFG_FMT_LOOP);
            put(voice + NV_PAVS_VOICE_PAR_NEXT, n - 1);
            d->regs[NV_PAPU_TVL2D] = 0xffff;
            mcpx_apu_vp_write(d, NV1BA0_PIO_SET_ANTECEDENT_VOICE,
                              NV1BA0_PIO_SET_ANTECEDENT_VOICE_LIST_2D_TOP << 16, 4);
            mcpx_apu_vp_write(d, NV1BA0_PIO_VOICE_ON, 68, 4);
            for (unsigned pos = 0; pos < n; pos += NUM_SAMPLES_PER_FRAME) {
                memset(mixbins, 0, sizeof mixbins);
                mcpx_apu_vp_frame(d, mixbins);
                for (unsigned j = 0; j < NUM_SAMPLES_PER_FRAME; j++)
                    if (mixbins[0][j] != (pos + j == n - 1 ? 0.5f : 0.0f))
                        return done(d, 2);
                if (!!(ldl_le_phys(NULL, state) & active) != (pos + NUM_SAMPLES_PER_FRAME < n))
                    return done(d, 3);
            }
        }
        /* The same impulse at EBO 128 must repeat once per 129 samples
         * when looping, even though each source fetch holds only 128. */
        put(voice + NV_PAVS_VOICE_CFG_FMT, 0x5A01E000);
        put(voice + NV_PAVS_VOICE_PAR_NEXT, 128);
        d->regs[NV_PAPU_TVL2D] = 0xffff;
        mcpx_apu_vp_write(d, NV1BA0_PIO_VOICE_ON, 68, 4);
        for (int pos = 0; pos < 258; pos += NUM_SAMPLES_PER_FRAME) {
            memset(mixbins, 0, sizeof mixbins);
            mcpx_apu_vp_frame(d, mixbins);
            for (int j = 0; j < NUM_SAMPLES_PER_FRAME; j++)
                if (mixbins[0][j] != ((pos + j) % 129 == 128 ? 0.5f : 0.0f))
                    return done(d, 4);
            if (!(ldl_le_phys(NULL, state) & active)) return done(d, 5);
        }
        return done(d, 0);
    }
    mcpx_apu_dsp_init(d);
    for (i = 0; i < (capture ? 100 : 20); i++) {
        memset(mixbins, 0, sizeof mixbins);
        if (lock && i == 19) {
            QemuThread thread;
            qemu_cond_init(&t.cond);
            t.d = d;
            qemu_mutex_lock(&d->lock);
            qemu_thread_create(&thread, "title", title_thread, NULL,
                               QEMU_THREAD_JOINABLE);
            while (!t.locked)
                qemu_cond_wait(&t.cond, &d->lock);
            g_dbg.vp.v[68].active = false;
            t.frame_started = t.in_frame = 1;
            qemu_cond_signal(&t.cond);
            mcpx_apu_vp_frame(d, mixbins);       /* as the frame thread, under d->lock */
            t.in_frame = 0;
            qemu_mutex_unlock(&d->lock);
            qemu_thread_join(&thread);
            printf("lock: the frame %s, right channel in bin 1 %.4f, bin 10 %.4f\n",
                   t.waited ? "waited for the unlock" : "did not wait",
                   mixbins[1][NUM_SAMPLES_PER_FRAME - 1],
                   mixbins[10][NUM_SAMPLES_PER_FRAME - 1]);
            qemu_cond_destroy(&t.cond);
            if (t.stop) {
                /* OFF arrived after list traversal. The stale queue entry
                 * must not enter voice_process or contribute any audio. */
                int active = !!(ldl_le_phys(NULL, voice + NV_PAVS_VOICE_PAR_STATE) &
                                NV_PAVS_VOICE_PAR_STATE_ACTIVE_VOICE);
                if (!t.waited || g_dbg.vp.v[68].active || active != t.reuse) return done(d, 6);
                for (int j = 0; j < NUM_SAMPLES_PER_FRAME; j++)
                    if (mixbins[0][j] != 0.0f) return done(d, 7);
                if (t.reuse) {
                    if ((ldl_le_phys(NULL, voice + NV_PAVS_VOICE_PAR_OFFSET) &
                         NV_PAVS_VOICE_PAR_OFFSET_CBO) != 37) return done(d, 8);
                    mcpx_apu_vp_frame(d, mixbins);
                    if (!g_dbg.vp.v[68].active || mixbins[0][0] != 0.5f) return done(d, 9);
                }
            }
            return done(d, 0);
        }
        mcpx_apu_vp_frame(d, mixbins);
        mcpx_apu_dsp_frame(d, mixbins);
        d->ep_frame_div++;
    }
    last = (int)((d->ep_frame_div - 1) % 8) * NUM_SAMPLES_PER_FRAME + NUM_SAMPLES_PER_FRAME - 1;
    printf("right channel into bin %u: left %d, right %d\n", right_bin,
           d->monitor.frame_buf[last][0], d->monitor.frame_buf[last][1]);
    return done(d, 0);
}
