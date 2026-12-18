/* Run with: python tests/apu_backend_line/run.py
 *
 * The [APU] line that says which sound back end opened, written by
 * src/apu/apu_output.c's mcpx_apu_monitor_init. The back end is apu_sdl.c,
 * which needs SDL: this file stands in for it, and opens or not as the
 * command line says ("open" or "fail"). run.py checks the line.
 */
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "apu_state.h"

void mcpx_apu_monitor_init(MCPXAPUState *d, Error **errp);

static int s_open, lost, closes, attempts, available;

int xa2_init(void) { attempts++; return s_open = available; }
void xa2_shutdown(void) { closes++; s_open = lost = 0; }
int xa2_lost(void) { return lost; }
void mcpx_apu_monitor_service(MCPXAPUState *d, int64_t now);
int xa2_is_active(void) { return s_open; }
int xa2_submit_samples(const int16_t *samples, int num_samples) { (void)samples; return num_samples; }
int xa2_target_frames(void) { return 0; }
int xa2_fill_error(void) { return 0; }
int xa2_get_buffer_size(void) { return 0; }
int xa2_ring_level(void) { return 0; }
int xa2_ms_since_pull(void) { return 0; }
int xa2_muted(void) { return 0; }

int main(int argc, char **argv)
{
    static MCPXAPUState d;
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
