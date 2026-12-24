#include "capture.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

extern int xbox_capture_drain(void);
static char image_path[2048];
static int armed, images;
static FILE *audio;
static char audio_path[2048];
extern int apu_capture_start(void);
extern int apu_capture_pass(uint32_t tick, FILE *out);

static void fail(uint32_t tick, const char *why)
{
    fprintf(stderr, "[CAPTURE] tick %u: %s\n", tick, why);
    fflush(stderr);
    _Exit(EXIT_FAILURE);
}

/* JSRF_CAPTURE_STATE_ONLY=1: a checkpoint is the memory snapshot and the
 * sound, with no picture, so a pass that presents nothing, as most do while
 * a stage loads, can be one too. */
static int state_only(void)
{
    static int only = -1;
    if (only < 0) {
        const char *v = getenv("JSRF_CAPTURE_STATE_ONLY");
        only = v && !strcmp(v, "1");
    }
    return only;
}

void capture_begin(uint32_t tick)
{
    if (!xbox_capture_drain()) fail(tick, "GPU did not finish earlier commands");
    if (state_only()) return;
    int n = snprintf(image_path, sizeof image_path, "%s/%u.rgb", getenv("JSRF_CAPTURE_DIR"), tick);
    if (n < 0 || (size_t)n >= sizeof image_path) fail(tick, "capture path too long");
    images = 0;
    __atomic_store_n(&armed, 1, __ATOMIC_RELEASE);
}

void capture_audio_begin(uint32_t tick)
{
    if (tick == 0 && !apu_capture_start()) fail(tick, "no APU");
    if (!audio) {
        int n = snprintf(audio_path, sizeof audio_path, "%s/interval.partial", getenv("JSRF_CAPTURE_DIR"));
        if (n < 0 || (size_t)n >= sizeof audio_path || !(audio = fopen(audio_path, "wb")))
            fail(tick, "cannot open PCM interval");
    }
}

void capture_audio_end(uint32_t tick, int checkpoint)
{
    if (!apu_capture_pass(tick, audio)) fail(tick, "cannot write PCM");
    if (checkpoint) {
        char path[sizeof audio_path];
        int n = snprintf(path, sizeof path, "%s/%u.pcm", getenv("JSRF_CAPTURE_DIR"), tick);
        if (n < 0 || (size_t)n >= sizeof path || fclose(audio) || rename(audio_path, path))
            fail(tick, "cannot finish PCM interval");
        audio = NULL;
    }
}

/* On the render thread only. Multiple presents in one logic step are
 * ambiguous for this protocol; report them to the game thread. */
void capture_present(int (*write_rgb)(const char *))
{
    if (!__atomic_load_n(&armed, __ATOMIC_ACQUIRE)) return;
    if (images == 0 && !write_rgb(image_path)) images = -1;
    else if (images >= 0) images++;
}

void capture_end(uint32_t tick)
{
    if (!xbox_capture_drain()) fail(tick, "GPU did not finish this pass");
    if (state_only()) {
        fprintf(stderr, "[CAPTURE] tick %u: state captured\n", tick);
        return;
    }
    __atomic_store_n(&armed, 0, __ATOMIC_RELEASE);
    if (images != 1) fail(tick, "expected one complete 640x480 present");
    fprintf(stderr, "[CAPTURE] tick %u: RGB24 frame captured\n", tick);
}
