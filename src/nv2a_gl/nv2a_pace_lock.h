/*
 * Frame pacing in step with the display (nv2a_pace_lock.c): the next frame's
 * deadline, a period on from this one's, or in step with a display that a
 * lock has measured, the presenter's (pres_lock) or, on Linux, the display's
 * refreshes as the kernel counts them (nv2a_display_clock.h). frame_pace
 * calls it at each frame.
 *
 * Plain C, with nothing of GL's or SDL's, so a test builds it
 * (tests/display_clock).
 */
#ifndef NV2A_PACE_LOCK_H
#define NV2A_PACE_LOCK_H

#ifdef __cplusplus
extern "C" {
#endif

/* Moves *deadline on to the next frame's. period is the game's; now is
 * mono_now(). lp, ref and refresh are the presenter's lock as pres_lock gave
 * them: the period to pace at (0 for none), the time of a refresh and its
 * length. Without one, the display's refreshes as the kernel counts them are
 * asked, where they are built (NV2A_DISPLAY_CLOCK). 1 when it was those that
 * paced it, 0 otherwise. */
int nv2a_pace_lock_to_display(double *deadline, double period, double now,
                              double lp, double ref, double refresh);

#ifdef __cplusplus
}
#endif

#endif
