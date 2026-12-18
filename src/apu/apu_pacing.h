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

/* What apu_pacing.c, the frame thread and its pacing, gives the APU's other
 * units. */

#ifndef APU_PACING_H
#define APU_PACING_H

#include "apu_state.h"

/* VP interval in thirds of a microsecond. */
int apu_frame_step(void);

/* The frame thread (apu_core.c starts it). */
void *mcpx_apu_frame_thread(void *arg);
/* Ask the frame thread to pause, and wait until it has; the APU's lock is
 * held. */
void mcpx_apu_wait_for_idle(MCPXAPUState *d);
/* Let it run again; the APU's lock is held. */
void mcpx_apu_resume(MCPXAPUState *d);

#endif /* APU_PACING_H */
