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

/* What apu_output.c, the sound's output and the test tone, gives the APU's
 * other units. */

#ifndef APU_OUTPUT_H
#define APU_OUTPUT_H

#include <stdbool.h>
#include "apu_state.h"

void mcpx_apu_monitor_init(MCPXAPUState *d, Error **errp);
void mcpx_apu_monitor_finalize(MCPXAPUState *d);
void mcpx_apu_monitor_service(MCPXAPUState *d, int64_t now);
/* Complete one output slot. Only a DSP frame supplies fresh samples. */
void mcpx_apu_monitor_frame(MCPXAPUState *d, bool dsp_written);
/* Whether the test tone plays (apu.h's mcpx_apu_play_test_tone): the frame
 * thread doesn't pause while it does. */
bool apu_test_tone_on(void);
/* Whether the output is muted (RECOMP_MUTE, read each frame of output): the
 * mixer starts no voice then. */
int apu_output_muted(void);

#endif /* APU_OUTPUT_H */
