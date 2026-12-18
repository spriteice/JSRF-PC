/**
 * The sound back end: what the APU calls to play its mix. apu_sdl.c answers
 * it, with SDL2's audio, on Linux and Windows. The names are those of the
 * XAudio2 back end it was first written for, which went with Windows'
 * Direct3D 11 path.
 */
#ifndef APU_XAUDIO2_H
#define APU_XAUDIO2_H

#include <stdint.h>

/* Open the sound device. Returns 1 on success, 0 on failure. */
int xa2_init(void);

/* Close it and release all resources. */
void xa2_shutdown(void);

/* Returns 1 if the device is open. */
int xa2_is_active(void);
int xa2_lost(void);

/* Submit interleaved stereo 16-bit samples. Returns 1 if accepted. */
int xa2_submit_samples(const int16_t *samples, int num_samples);

/* Get the preferred buffer size in samples. */
int xa2_get_buffer_size(void);
/* Fill error at the last pull, in 48 kHz stereo frames. */
int xa2_fill_error(void);
int xa2_target_frames(void);

/* Frames waiting in the output ring, or -1 if this backend has no ring the
 * APU can pace itself on. */
int xa2_ring_level(void);

/* Milliseconds since the device last pulled from the ring, or -1. */
int xa2_ms_since_pull(void);

/* Audio > Mute (port/audio.c): muted (1) or not (0). Muted, the device
 * plays silence in place of what it takes from the ring, and takes it at
 * its own pace as ever, so the APU, which paces itself on those pulls, and
 * the game run the same either way. Any time, from any thread, before the
 * device opens too. */
void xa2_set_mute(int on);

/* Whether it is muted: for an output that doesn't pull from the ring, as
 * apu_output.c's waveOut fallback on Windows, to play silence too. */
int xa2_muted(void);

#endif /* APU_XAUDIO2_H */
