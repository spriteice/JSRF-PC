/*
 * The title's flip (nv2a_flip.c): at FLIP_STALL, which surface the window
 * shows for the frame, and whether there is a frame to show or the flip is
 * held and paced. gl_method asks at each flip, and does as it says;
 * nv2a_present() shows the surface it chose.
 *
 * Plain C, with nothing of GL's or SDL's, so a test builds it
 * (tests/flip_load).
 */
#ifndef NV2A_FLIP_H
#define NV2A_FLIP_H

#include <stdint.h>
#include "nv2a_surface.h"

#ifdef __cplusplus
extern "C" {
#endif

/* What the flip reads of the registers (struct Nv2aRegs), as they are when
 * the title flips. */
struct Nv2aFlipRegs {
    uint32_t color_offset, clip_w, clip_h;  /* the surface bound, and its size */
    uint32_t surf_format;                   /* SET_SURFACE_FORMAT */
    uint32_t draws, since_present;          /* draws so far, and since the last present */
    uint32_t clear_color;                   /* the last clear's */
};

/* At the title's flip, with the surfaces' cache as it is (nv2a_gl_surf):
 * chooses the surface the window shows (nv2a_flip_slot), and says whether
 * there is a frame to show, 1, or nothing has been drawn since the last flip,
 * not even a copy into a display buffer, 0: that flip is held, and paced. */
int nv2a_flip(const struct Nv2aSurf surf[SURF_CACHE], const struct Nv2aFlipRegs *r);

/* The surface the window shows, a slot of the surfaces' cache, as the last
 * flip chose it: -1 before the first. */
int nv2a_flip_slot(void);

#ifdef __cplusplus
}
#endif

#endif
