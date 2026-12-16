/* Run with: python3 tests/settings_reset/run.py
 *
 * File > Presets > Reset's start without the game: what port/main.c calls
 * first (nv_window_reset_at_start in nv2a_settings.c). run.py writes
 * the settings file and its neighbours. Check whether File > Restart
 * would carry the reset request over to a later start.
 */
#include <stdio.h>
#include <stdlib.h>

#include "platform/switches.h"
#include "nv2a_gl/nv2a_settings.h"

int main(void)
{
    const char *e;
    nv_window_reset_at_start();
    e = switch_restart_change(SW_RECOMP_RESET_SETTINGS);
    if (!e) e = getenv("RECOMP_RESET_SETTINGS");
    if (sw_given(SW_RECOMP_RESET_SETTINGS) && !getenv("RECOMP_RESET_SETTINGS")) return 1;
    fprintf(stderr, "after: RECOMP_RESET_SETTINGS=%s\n", e && *e ? e : "-");
    return 0;
}
