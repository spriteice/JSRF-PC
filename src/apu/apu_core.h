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

/* What apu_core.c gives the APU's other units: the frame thread woken from
 * the mixer. Its public side (start, shutdown, the registers) is apu.h. */

#ifndef APU_CORE_H
#define APU_CORE_H

/* Resume the frame thread of the running APU, if there is one, under the
 * APU's lock (apu_mixer_play, once a voice is playing). */
void mcpx_apu_wake(void);

#endif /* APU_CORE_H */
