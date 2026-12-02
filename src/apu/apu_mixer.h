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

/* What apu_mixer.c, the software mixer, gives the APU's other units: its
 * start, its mix into each frame of output, and whether any voice plays.
 * DirectSound's side of it is apu.h's apu_mixer_* calls. */

#ifndef APU_MIXER_H
#define APU_MIXER_H

#include <stdint.h>

/* Ready the voices and their lock (apu_core.c, at the APU's start). */
void apu_mixer_init(void);
/* Add every playing voice into one frame of output (apu_output.c). */
void apu_mixer_render(int16_t frame_buf[][2], int num_samples);
/* How many voices are playing: the frame thread doesn't pause while any
 * is (apu_pacing.c). */
int apu_mixer_playing(void);

#endif /* APU_MIXER_H */
