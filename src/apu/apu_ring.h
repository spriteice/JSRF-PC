/**
 * The sound output's ring (apu_ring.c), shared with SDL's side of the
 * output (apu_sdl.c).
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

extern int               g_active;
extern int16_t          g_ring[SA_RING_FRAMES][SA_CHANNELS];
extern _Atomic uint32_t g_wr, g_rd;
extern _Atomic uint32_t g_underruns;
extern pthread_t g_fake_thread;

void sa_pull(int16_t (*out)[SA_CHANNELS], uint32_t want);
void *sa_fake_sink(void *arg);

#endif /* XBOX_APU_RING_H */
