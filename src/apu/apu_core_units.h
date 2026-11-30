/*
 * MCPX APU Core - Standalone extraction from xemu
 *
 * Copyright (c) 2012 espes
 * Copyright (c) 2018-2019 Jannik Vogel
 * Copyright (c) 2019-2025 Matt Borgerson
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2 of the License, or (at your option) any later version.
 *
 * This library is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public
 * License along with this library; if not, see <http://www.gnu.org/licenses/>.
 */

/* What apu_core.c and the units split from it share: apu_output.c (the
 * sound's output and the test tone), apu_pacing.c (the frame thread and its
 * pacing) and apu_mixer.c (the software mixer). Moved as it was. */

#ifndef APU_CORE_UNITS_H
#define APU_CORE_UNITS_H

#include "apu_state.h"
#include "platform/switches.h"
#include <stdlib.h>
#include <string.h>
#include "apu.h"
#include "apu_xaudio2.h"
#include "fpconv.h"
#include "platform/recomp_log.h"

/* Forward declarations for software mixer */
void mixer_init(void);
void mixer_render(int16_t frame_buf[][2], int num_samples);

struct apu_test_tone {
    bool active;
    double phase;
    double phase_inc;
    int16_t amplitude;
};

/* Shared between the units since the split. */
extern MCPXAPUState *g_state;
extern APUMixerVoice g_mixer_voices[APU_MIXER_MAX_VOICES];
extern volatile int g_mixer_active_count;
extern CRITICAL_SECTION g_mixer_cs;
extern bool g_mixer_initialized;
extern struct McpxApuDebug g_dbg;
extern volatile int g_audio_muted;
void mcpx_debug_begin_frame(void);
void mcpx_debug_end_frame(void);
extern struct apu_test_tone g_test_tone;
void mcpx_apu_monitor_init(MCPXAPUState *d, Error **errp);
void mcpx_apu_monitor_finalize(MCPXAPUState *d);
void mcpx_apu_monitor_frame(MCPXAPUState *d);
void *mcpx_apu_frame_thread(void *arg);
void mcpx_apu_wait_for_idle(MCPXAPUState *d);
void mcpx_apu_resume(MCPXAPUState *d);

#endif /* APU_CORE_UNITS_H */
