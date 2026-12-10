/* Reference capture API. The game owns the pass; the GPU owns readback. */
#ifndef JSRF_CAPTURE_H
#define JSRF_CAPTURE_H
#include <stdint.h>
int playback_capture_due(uint32_t *tick);
int playback_capture_clock(uint32_t *tick);
void capture_audio_begin(uint32_t tick);
void capture_audio_end(uint32_t tick, int checkpoint);
void capture_begin(uint32_t tick);
void capture_end(uint32_t tick);
#endif
