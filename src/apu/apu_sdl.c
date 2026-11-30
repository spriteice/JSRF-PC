/**
 * SDL2 audio output backend, for Linux and Windows.
 *
 * The entry points apu_xaudio2.h declares, in this shape: the device pulls,
 * the emulated APU pushes on the timing of the guest's own frame delivery,
 * and a ring between them absorbs the difference. Underrun plays silence rather than stalling the guest. The
 * ring level and the time since the device last pulled are what the APU
 * paces itself on (apu_pacing.c, throttle), so the game's audio runs on the
 * sound card's clock rather than drifting against it. Audio > Mute
 * (xa2_set_mute) plays silence in place of each pull, which still takes
 * from the ring, so the pacing is the same muted or not. The ring is
 * apu_ring.c, which builds without SDL.
 */

#include "apu_xaudio2.h"
#include "platform/switches.h"
#include "apu_device_line.h"
#include "apu_ring.h"

#include <SDL.h>
#include <stdatomic.h>
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include <pthread.h>
#include "platform/recomp_log.h"

static SDL_AudioDeviceID g_dev;

static void sa_callback(void *user, Uint8 *stream, int len)
{
    (void)user;
    sa_pull((int16_t (*)[SA_CHANNELS])stream,
            (uint32_t)len / (uint32_t)sizeof sa_ring[0]);
}

int xa2_init(void)
{
    SDL_AudioSpec want, have;

    if (sa_active) return 1;
    atomic_store(&sa_wr, 0);
    atomic_store(&sa_rd, 0);

    if (sw_given(SW_RECOMP_APU_FAKE_SINK)) {
        if (pthread_create(&sa_fake_thread, NULL, sa_fake_sink, NULL) != 0) {
            recomp_log("[APU] fake sink: no thread\n");
            return 0;
        }
        sa_active = 1;
        recomp_log("[APU] RECOMP_APU_FAKE_SINK: a thread pulls %d frames every %.2f ms, "
                "no device\n", SA_BUF_FRAMES, SA_BUF_FRAMES * 1000.0 / SA_RATE);
        return 1;
    }

    if (!SDL_WasInit(SDL_INIT_AUDIO) && SDL_InitSubSystem(SDL_INIT_AUDIO) != 0) {
        recomp_log("[APU] SDL audio unavailable: %s\n", SDL_GetError());
        return 0;
    }
    memset(&want, 0, sizeof want);
    want.freq     = SA_RATE;
    want.format   = AUDIO_S16SYS;
    want.channels = SA_CHANNELS;
    want.samples  = SA_BUF_FRAMES;
    want.callback = sa_callback;
    /* Whatever the device really runs at, SDL converts: the ring and the
     * APU's pacing stay in 48 kHz stereo frames. */
    g_dev = SDL_OpenAudioDevice(NULL, 0, &want, &have, 0);
    if (!g_dev) {
        recomp_log("[APU] SDL_OpenAudioDevice failed: %s\n", SDL_GetError());
        return 0;
    }
    SDL_PauseAudioDevice(g_dev, 0);
    sa_active = 1;
    recomp_log("[APU] SDL audio output (%s): %d Hz stereo, %d-frame pulls\n",
            SDL_GetCurrentAudioDriver() ? SDL_GetCurrentAudioDriver() : "?",
            SA_RATE, (int)have.samples);
    /* What the device itself mixes at, beside what SDL hands the ring
     * (apu_device_line.h): the default device's, as the one opened is. */
    {   char line[400];
        SDL_AudioSpec dev;
        int known = 0;
        memset(&dev, 0, sizeof dev);
#if SDL_VERSION_ATLEAST(2, 24, 0)
        {   char *name = NULL;
            known = SDL_GetDefaultAudioInfo(&name, &dev, 0) == 0;
            SDL_free(name); }
#endif
        apu_device_line(line, sizeof line, SDL_GetCurrentAudioDriver(), have.freq,
                        have.channels, have.format, have.samples, have.size, known,
                        dev.freq, dev.channels, dev.format, dev.samples);
        recomp_log("%s\n", line); }
    return 1;
}

void xa2_shutdown(void)
{
    if (!sa_active) return;
    if (g_dev) {
        SDL_CloseAudioDevice(g_dev);
        g_dev = 0;
    }
    sa_active = 0;
    recomp_log("[APU] SDL audio output stopped (%u underruns)\n",
            (unsigned)atomic_load(&sa_underruns));
}

int xa2_is_active(void) { return sa_active; }
