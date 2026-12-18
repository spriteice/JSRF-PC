/* Run with: python tests/apu_debug_line/run.py
 *
 * The APU's line in the [APU], [LOCK] and [FROZEN] reports, at its longest:
 * every counter at its largest and every register's bits on (the front end
 * reads TRAPPED, its longest mode, and the pipeline RUNNING), written by
 * src/apu/apu_core.c's mcpx_apu_debug_print to the log after each prefix
 * given on the command line, which run.py takes from the three reports in
 * src/kernel/kernel_bridge.c and kernel_sched.c. run.py checks each line is
 * there whole. The first line says what the largest counter is; the music
 * watchdog's count is given as its widest, -32768.
 */
#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include "apu_state.h"
#include "platform/recomp_log.h"

void mcpx_apu_debug_print(const char *group, const char *prefix);
void mcpx_apu_music_watchdog(int count);

/* apu_output.c's sound output, apu_sdl.c, which needs SDL: none here. */
int xa2_lost(void) { return 0; }
int xa2_init(void) { return 0; }
void xa2_shutdown(void) {}
int xa2_is_active(void) { return 0; }
int xa2_submit_samples(const int16_t *samples, int num_samples) { (void)samples; return num_samples; }
int xa2_target_frames(void) { return 0; }
int xa2_fill_error(void) { return 0; }
int xa2_get_buffer_size(void) { return 0; }
int xa2_ring_level(void) { return 0; }
int xa2_ms_since_pull(void) { return 0; }
int xa2_muted(void) { return 0; }

extern MCPXAPUState *g_apu_state;
extern unsigned long g_apu_notifies, g_apu_voice_offs;
extern unsigned g_apu_fe_on, g_apu_fe_off, g_apu_fe_total;
extern unsigned long g_apu_seg_done, g_apu_notify_ssl, g_apu_notify_persist;
extern unsigned long g_apu_voices_seen, g_apu_stream_voices, g_apu_voices_paused;

int main(int argc, char **argv)
{
    static MCPXAPUState d;
    int i;

    /* Each register the line shows, all ones: both FECTL flags, and the
     * widest hex. */
    d.regs[NV_PAPU_SECTL] = 0xFFFFFFFFu;
    d.regs[NV_PAPU_FECTL] = 0xFFFFFFFFu;
    d.regs[NV_PAPU_IEN] = 0xFFFFFFFFu;
    d.regs[NV_PAPU_ISTS] = 0xFFFFFFFFu;
    g_apu_notifies = g_apu_voice_offs = ULONG_MAX;
    g_apu_fe_on = g_apu_fe_off = g_apu_fe_total = UINT_MAX;
    g_apu_seg_done = g_apu_notify_ssl = g_apu_notify_persist = ULONG_MAX;
    g_apu_voices_seen = g_apu_stream_voices = g_apu_voices_paused = ULONG_MAX;
    mcpx_apu_music_watchdog(-32768);   /* the watchdog's count, an int16, at its widest */

    recomp_log_text(RL_INFO, TEST, "max %lu %u\n", ULONG_MAX, UINT_MAX);
    mcpx_apu_debug_print("audio", "no state: ");
    g_apu_state = &d;
    for (i = 1; i < argc; i++)
        mcpx_apu_debug_print("audio", argv[i]);
    return 0;
}
