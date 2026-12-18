/**
 * The sound output's ring (apu_ring.c), as SDL's side of the output
 * (apu_sdl.c) calls it. The ring and its counts are apu_ring.c's own.
 */
#ifndef XBOX_APU_RING_H
#define XBOX_APU_RING_H

#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>

#define SA_RATE        48000
#define SA_CHANNELS    2
#define SA_BUF_FRAMES  512            /* ~10.7 ms per device pull */
#define SA_RING_FRAMES 8192           /* power of two, ~170 ms of slack */
#define SA_FRAME_BYTES (SA_CHANNELS * sizeof(int16_t))  /* one stereo frame */

/* One device pull: want frames out of the ring, silence for any it lacks. */
void sa_pull(int16_t (*out)[SA_CHANNELS], uint32_t want);
/* The ring emptied, before the output opens (xa2_init). */
void sa_reset(void);
void sa_set_period(int frames);
void sa_stop_fake_sink(void);
/* Whether the output is open, which the ring's counts depend on: set by
 * apu_sdl.c as it opens and shuts the device, read by xa2_is_active. */
void sa_set_active(int on);
/* RECOMP_APU_FAKE_SINK's thread started, which pulls as a device would:
 * 1, or 0 if it couldn't be. */
int sa_start_fake_sink(void);
/* The pulls that found the ring short, since the start. */
uint32_t sa_underrun_count(void);

#endif /* XBOX_APU_RING_H */
