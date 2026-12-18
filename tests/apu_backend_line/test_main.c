/* Run with: python tests/apu_backend_line/run.py
 *
 * The [APU] line that says which sound back end opened, written by
 * src/apu/apu_output.c's mcpx_apu_monitor_init. The back end is apu_sdl.c,
 * which needs SDL: this file stands in for it, and opens or not as the
 * command line says ("open" or "fail"). run.py checks the line.
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "apu_state.h"
#include "apu.h"
#include "apu_output.h"
#include "apu_pacing.h"

static int s_open, lost, closes, attempts, available;

int xa2_init(void) { attempts++; return s_open = available; }
void xa2_shutdown(void) { closes++; s_open = lost = 0; }
int xa2_lost(void) { return lost; }
int xa2_is_active(void) { return s_open; }
static int16_t submitted[256][2];
static int batches;
static MCPXAPUState *stop_after_submit;
int xa2_submit_samples(const int16_t *samples, int num_samples)
{
    if (num_samples != 256) abort();
    memcpy(submitted, samples, sizeof submitted);
    batches++;
    if (stop_after_submit) qatomic_set(&stop_after_submit->exiting, true);
    return num_samples;
}
int xa2_target_frames(void) { return 0; }
int xa2_fill_error(void) { return 0; }
int xa2_get_buffer_size(void) { return 0; }
int xa2_ring_level(void) { return 0; }
int xa2_ms_since_pull(void) { return 0; }
int xa2_muted(void) { return 0; }

/* Consecutive batches reuse the same storage. Drive every combination
 * of running/stopped slots, with the real software mixer contributing a
 * distinct sample to each channel. A stale slot adds the old mix again. */
static int slots(MCPXAPUState *d)
{
    static const int16_t pcm[] = { 13, -17 };
    int voice = apu_mixer_alloc_voice();
    APUMixerVoice *v = apu_mixer_get_voice(voice);
    if (!v) return 1;
    v->pcm_data = pcm;
    v->pcm_bytes = sizeof pcm;
    v->sample_rate = 48000;
    apu_mixer_play(voice, 1);
    s_open = 1;
    d->monitor.next_check_ms = INT64_MAX;
    qemu_mutex_init(&d->lock);
    qemu_mutex_lock(&d->lock);
    struct apu_sequencer seq = {0};
    unsigned expected_count = 0;
    memset(d->monitor.frame_buf, 0x55, sizeof d->monitor.frame_buf);
    for (int mask = 0; mask < 256; mask++) {
        for (int slot = 0; slot < 8; slot++) {
            bool on = (mask & (1 << slot)) != 0;
            d->regs[NV_PAPU_SECTL] = on ? 0xf : 0;
            enum apu_frame_path path = apu_sequencer_step(d, &seq, d->ep_frame_div * 667,
                                                          false, true);
            if (path != (on ? APU_FRAME_RUN : APU_FRAME_OUTPUT)) return 2;
            if (on) {
                expected_count += NUM_SAMPLES_PER_FRAME;
                for (int j = 0; j < NUM_SAMPLES_PER_FRAME; j++) {
                    int i = slot * NUM_SAMPLES_PER_FRAME + j;
                    d->monitor.frame_buf[i][0] = 1000 + i;
                    d->monitor.frame_buf[i][1] = -2000 - i;
                }
            }
            mcpx_apu_monitor_frame(d, path == APU_FRAME_RUN);
            d->ep_frame_div++;
            if (batches != mask + (slot == 7)) return 3;
        }
        if (d->regs[NV_PAPU_XGSCNT] != expected_count) return 4;
        for (int i = 0; i < 256; i++) {
            bool on = (mask & (1 << (i / NUM_SAMPLES_PER_FRAME))) != 0;
            if (submitted[i][0] != pcm[0] + (on ? 1000 + i : 0) ||
                submitted[i][1] != pcm[1] + (on ? -2000 - i : 0)) {
                fprintf(stderr, "batch mask %02x sample %d got %d %d\n", mask, i,
                        submitted[i][0], submitted[i][1]);
                return 5;
            }
        }
    }
    qemu_mutex_unlock(&d->lock);
    apu_mixer_free_voice(voice);

    /* The last batch was all audio. Exercise the worker's own OFF path
     * with no mixer. The fake sink ends the loop at the next submission. */
    d->regs[NV_PAPU_SECTL] = 0;
    qemu_cond_init(&d->cond);
    stop_after_submit = d;
    mcpx_apu_frame_thread(d);
    stop_after_submit = NULL;
    qemu_cond_destroy(&d->cond);
    qemu_mutex_destroy(&d->lock);
    if (batches != 257 || d->regs[NV_PAPU_XGSCNT] != expected_count) return 6;
    for (int i = 0; i < 256; i++)
        if (submitted[i][0] || submitted[i][1]) return 7;
    return 0;
}

int main(int argc, char **argv)
{
    static MCPXAPUState d;
    if (argc > 1 && !strcmp(argv[1], "slots")) return slots(&d);
    if (argc > 1 && !strcmp(argv[1], "recover")) {
        mcpx_apu_monitor_service(&d, 1000);
        available = 1;
        mcpx_apu_monitor_service(&d, 1500);
        if (s_open || attempts != 1) return 1;
        mcpx_apu_monitor_service(&d, 2000);
        if (!s_open || attempts != 2) return 2;
        lost = 1;
        mcpx_apu_monitor_service(&d, 3000);
        if (lost || !s_open || attempts != 3 || closes != 1) return 3;
        mcpx_apu_monitor_service(&d, 4000);
        return attempts != 3;
    }
    available = argc > 1 && !strcmp(argv[1], "open");
    mcpx_apu_monitor_init(&d, NULL);
    fflush(stderr);
    return 0;
}
