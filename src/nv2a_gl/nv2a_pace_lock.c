/* Frame pacing in step with the display: the next frame's deadline
 * (nv2a_pace_lock.h). Drawn out of frame_pace as it was. */

#include "nv2a_pace_lock.h"
#include "nv2a_display_clock.h"

#include <math.h>

int nv2a_pace_lock_to_display(double *deadline, double period, double now,
                              double lp, double ref, double refresh)
{
    /* In step with the display, when the presenter has measured one that
     * runs at the game's rate or a whole multiple of it (pres_lock): its
     * period, and each frame handed over half a refresh before the one that
     * will show it -- as far as can be from either, so that each is shown
     * exactly once. Eased towards, a fifth of the way each frame. */
    double at = 0.5;
    int by_display = 0;
#if defined(NV2A_DISPLAY_CLOCK)
    /* Or, on Linux, the display's refreshes as the kernel counts them, each
     * frame handed over early in one (nv2a_display_clock.c). */
    if (lp <= 0.0 && (lp = nv2a_dclock_lock(period, now, &ref, &refresh, &at)) > 0.0)
        by_display = 1;
#endif
    if (lp > 0.0) {
        *deadline += lp;
        if (ref > 0.0 && now - ref < 0.25) {
            /* How far past the point in the refresh it aims at, from half a
             * refresh before it to half after. */
            double ph = fmod(*deadline - ref - at * refresh, refresh);
            if (ph < 0.0) ph += refresh;
            if (ph >= 0.5 * refresh) ph -= refresh;
            *deadline -= ph * 0.2;
        }
    } else {
        *deadline += period;
    }
    return by_display;
}
