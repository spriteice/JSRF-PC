#ifndef NV2A_PRESENT_H
#define NV2A_PRESENT_H

#include "nv2a_gl_platform.h"

#if defined(NV2A_GL_USE_SDL)
/* ---- the presenter: frames reach the screen from a thread of their own ---
 *
 * Presenting straight from the GPU thread at the flip cannot wait for the
 * display. That thread also answers the title's vblank interrupt while it
 * paces the frame (frame_pace), and the title holds the guest lock until it
 * does: blocked in a synchronised swap, every guest thread would wait with
 * it. So the swap was never synchronised (interval 0) and a frame reached the
 * screen whenever it was finished. On Windows, where the compositor shows the
 * newest frame at each refresh, the game's own 60 Hz clock and the display's
 * drift against each other, and every so often a frame is shown twice and the
 * next not at all -- a stutter; in full screen, tearing as well.
 *
 * Now it goes as the Mac's Metal renderer did. The flip only hands
 * the frame over: a copy on the GPU into one of three textures, and a fence.
 * A presenter thread, with a context of its own that shares those textures,
 * puts the newest one on screen with the swap synchronised to the display,
 * for as long as that takes; nothing else waits on it. It also measures the
 * display's refresh, and frame_pace then paces the game at that rate (or at a
 * whole fraction of it, when that is within 3% of 60 Hz) and lands each frame
 * half a refresh before the next one, so that each is shown exactly once.
 *
 * On by default on Windows. RECOMP_GL_PRESENTER=1 turns it on elsewhere
 * (Linux, with GLX), 0 off -- the swap at the flip, as before.
 */
#define NV2A_SDL_PRESENTER 1

void pres_start(void);        /* the presenter, below */
void sdl_show_minimized(void);  /* --minimized's window, below */
double pres_lock(double base, double *ref, double *refresh);
void sdl_show(GLuint fbo, int w, int h, float shape);
double nv2a_pump_at(void);
double nv2a_pump_before(void);
int presenter_running(void);
void presenter_report(void);
#endif

void nv2a_present(int is_frame);

#endif /* NV2A_PRESENT_H */
